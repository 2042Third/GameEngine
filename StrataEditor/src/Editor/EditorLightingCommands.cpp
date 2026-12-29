#include "Editor/BakedProbeFiles.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/ProbeBake.h"
#include "Editor/RoomFit.h"
#include "Editor/RoomHaze.h"
#include "Editor/SceneEdit.h"
#include "Editor/UndoStack.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/HDRSun.h>
#include <Strata/Asset/TextureImporter.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Math/Math.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Atmosphere.h>
#include <Strata/Renderer/ImageWriter.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/RendererUploadContext.h>
#include <Strata/Renderer/SceneRenderData.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Renderer/SkyPresets.h>
#include <Strata/Renderer/Texture.h>
#include <Strata/Renderer/TextureReadback.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// lighting.bakeProbes: reflection probes' captures rendered from the edited scene (ProbeBake.h), with the light by place of
// those that are rooms, written as HDR textures of the project and set as the probes' Capture and RoomLight, in one undo
// step. lighting.extractSun: the sun of the sky's environment map (Asset/HDRSun.h) written as the scene's directional light,
// in one undo step. lighting.makeAreaLight: an emissive panel made a light (a child Rect Light on its face, the panel tagged
// LightSurface), in one undo step.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		// How long a bake renders its probes' views again while what they show is still loading (every level of every texture:
		// the bake's renderer streams nothing), shadow views or other probes' captures are pending, or animators lag their pose:
		// by the clock from the bake's start, since that (a fresh session's imports and loads among it) takes as long as it
		// takes whatever the frame rate. Probes whose views still wait then are baked as they are (complete: false).
		constexpr std::chrono::seconds c_MaxBakeWait { 120 };
		// A bake whose GPU readbacks have not finished after this long fails (a lost or hung device).
		constexpr std::chrono::seconds c_BakeReadbackTimeout { 30 };

		// A probe's capture on its way from the GPU to a file, or to memory (shared with the jobs that make it).
		struct BakeFile
		{
			std::array<ReadbackImage, 6> Faces;
			std::vector<float> Image;      // The equirectangular capture (ProbeBake::AssembleEquirect), until it is encoded
			Ref<Texture> Memory;           // A bake until settled's capture as a texture, while more bakes may follow (not yet uploaded)
			std::vector<uint8_t> Bytes;
			std::filesystem::path Staging; // The file the import copies from
			// A room's too: its views' depths and those of the open sky, and its light by place (ProbeBake::ComputeRoomLight).
			std::array<ReadbackImage, 6> Depths;
			std::array<ReadbackImage, 6> SkyFaces;
			std::vector<float> RoomLight;
			Ref<Texture> RoomLightMemory;
			std::vector<uint8_t> RoomLightBytes;
			std::filesystem::path RoomLightStaging;
			std::vector<float> Luminance;  // ProbeBake::SummarizeLuminance of the capture: what a bake until settled compares
			std::string Error;
		};

		struct BakeProbe
		{
			UUID Entity;
			std::string Name;
			glm::vec3 Position = glm::vec3(0.0f);
			bool Complete = true; // Its views waited for nothing after c_MaxBakeWait
			std::array<Scope<TextureReadback>, 6> Readbacks;
			std::optional<ReflectionProbeBox> RoomBox; // A room's: it gets a light by place (ProbeBake::GetRoomBox)
			std::array<Scope<TextureReadback>, 6> DepthReadbacks; // A room's
			std::array<Scope<TextureReadback>, 6> SkyReadbacks;   // A room's
			Ref<BakeFile> File;
			JobHandle Job; // Assembling its capture, then encoding it
			AssetHandle Capture = 0; // The imported texture
			std::string Path;
			AssetHandle RoomLight = 0; // The imported light by place, or none
			std::string RoomLightPath;
		};

		enum class BakeStage : uint8_t
		{
			Upload = 0, // The memory captures the views show the session's probes with (BakeState::Captures), uploaded in steps
			Render,     // A probe's six views per frame, until each probe's are complete
			Assemble,   // Readbacks, then the equirectangular images assembled on jobs
			Assembled,  // A bake until settled's: waits while its session decides whether these captures are the last
			Encode,     // The images encoded on jobs
			Write,      // The staging files written on an I/O job
			Import,     // Copied into the project and imported in the background (EditorAssetManager::ImportExternal)
		};

		struct BakeState
		{
			std::weak_ptr<Scene> EditScene; // The scene the bake renders and changes
			std::weak_ptr<AssetManagerBase> Assets;
			std::string TargetDirectory; // "Lighting/<scene>"
			std::filesystem::path StagingDirectory;
			Scope<SceneRenderer> Renderer;
			// With a room among the probes: the scene's sky alone (ProbeBake::CreateSkyScene) and the renderer of its views.
			Ref<Scene> SkyScene;
			Scope<SceneRenderer> SkyRenderer;
			float PreExposure = 1.0f;
			glm::vec4 ClearColor = glm::vec4(0.0f);
			std::vector<BakeProbe> Probes;
			size_t NextProbe = 0;
			std::chrono::steady_clock::time_point WaitDeadline; // The bake's start plus c_MaxBakeWait
			BakeStage Stage = BakeStage::Upload;
			// A bake of a bake until settled: its captures stop at BakeStage::Assembled, also as textures (BakeFile::Memory).
			bool Settling = false;
			// What the views show the session's probes with instead of their Capture: the captures of the bake before, in
			// memory (black for the first), never in the project.
			std::vector<ReflectionProbeCaptureOverride> Captures;
			std::chrono::steady_clock::time_point Submitted;
			JobHandle WriteJob;
			Ref<ExternalImport> Import;

			BakeState() = default;
			BakeState(const BakeState&) = delete;
			BakeState& operator=(const BakeState&) = delete;
			// Whatever ends the bake: its renderers and its staging files go with it (ReleaseBake).
			~BakeState();
		};

		// Every view is on its way back, or the bake ended: the targets go once the GPU is done with them.
		void ReleaseRenderers(BakeState& state)
		{
			for (Scope<SceneRenderer>* renderer : { &state.Renderer, &state.SkyRenderer })
			{
				if (*renderer)
					(*renderer)->SetViewportSize(0, 0);
				renderer->reset();
			}
			state.SkyScene = nullptr;
		}

		// Lets go of the bake's renderers and of its staging files, on an I/O job after
		// the job writing them (a bake cancelled while it writes) and the import's copy reading them. A bake that ends while its
		// import copies cancels it, so nothing of it reaches the project.
		void ReleaseBake(BakeState& state)
		{
			ReleaseRenderers(state);
			JobHandle reader;
			if (state.Import)
			{
				// The project's manager, while open, is the editor's (EditorAssetManager); closing it cancelled the import already.
				const Ref<AssetManagerBase> manager = state.Assets.lock();
				if (manager && !state.Import->IsFinished())
					static_cast<EditorAssetManager&>(*manager).CancelExternalImport(*state.Import);
				reader = state.Import->GetCopyJob();
			}
			if (!state.StagingDirectory.empty())
			{
				ProbeBake::RemoveStaging(state.StagingDirectory, state.WriteJob, reader);
				state.StagingDirectory.clear();
			}
		}

		BakeState::~BakeState()
		{
			ReleaseBake(*this);
		}

		// The folder of the scene's captures: "Lighting/<the scene file's name>", or its name until it is saved.
		std::string GetCaptureDirectory(EditorContext& context, const Scene& scene)
		{
			std::string name;
			if (const std::optional<AssetMetadata> metadata = context.GetAssetManager()->GetMetadata(context.GetSceneHandle()))
				name = FileSystem::ToUTF8(FileSystem::FromUTF8(metadata->Path).stem());
			if (name.empty())
			{
				for (const char character : scene.GetName())
				{
					const bool safe = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9')
						|| character == ' ' || character == '-' || character == '_';
					name.push_back(safe ? character : '_');
				}
			}
			return "Lighting/" + (name.empty() ? std::string("Scene") : name);
		}

		// What the file of a room's light by place is called after the probe's id, beside the capture's.
		constexpr const char* c_RoomLightSuffix = " light";

		// Whether `path` is a file an earlier bake made for the probe: "<directory>/<id><suffix>.hdr" or "<directory>/<id><suffix>
		// (n).hdr", with no suffix for a capture and c_RoomLightSuffix for a room's light by place.
		bool IsBakedFileOf(const std::string& path, const std::string& directory, const UUID& probe, const char* suffix)
		{
			const std::string prefix = directory + "/" + probe.ToString() + suffix;
			if (!path.starts_with(prefix) || !path.ends_with(".hdr"))
				return false;
			const std::string rest = path.substr(prefix.size(), path.size() - prefix.size() - 4);
			if (rest.empty())
				return true;
			if (rest.size() < 4 || !rest.starts_with(" (") || !rest.ends_with(")"))
				return false;
			for (size_t index = 2; index + 1 < rest.size(); index++)
			{
				if (rest[index] < '0' || rest[index] > '9')
					return false;
			}
			return true;
		}

		// The memory captures the views show (BakeState::Captures) made GPU textures, at most an upload step a frame each (their
		// uploads go through the renderer's queue as an asset's do); then the views render.
		std::optional<EditorCommandResult> UploadCaptures(BakeState& state)
		{
			RendererUploadContext& upload = Renderer::GetUploadContext();
			bool done = true;
			for (const ReflectionProbeCaptureOverride& capture : state.Captures)
			{
				for (const Ref<Texture>& texture : { capture.Capture, capture.RoomLight })
				{
					if (!texture || (texture->GetGPUTexture() && texture->GetResidentLevel() == 0))
						continue;
					AssetFinalizeContext finalize { &upload, nullptr };
					finalize.UploadBudget = c_AssetUploadStepBytes;
					upload.Begin();
					const AssetFinalizeResult result = texture->FinalizeOnMainThread(finalize);
					upload.Submit();
					if (result == AssetFinalizeResult::Failed)
						return EditorCommandResult::Fail("Uploading the captures of the bake before failed (the log says why)");
					done = done && result == AssetFinalizeResult::Done;
				}
			}
			if (done)
				state.Stage = BakeStage::Render;
			return std::nullopt;
		}

		// One view of a probe, on its way back; `complete` becomes false when it still waits for what it shows.
		std::optional<EditorCommandResult> RenderView(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options,
			const std::string& name, Scope<TextureReadback>& color, Scope<TextureReadback>* depth, bool& complete)
		{
			if (!renderer.Render(scene, camera, nullptr, options))
				return EditorCommandResult::Fail(fmt::format("Rendering what '{}' sees failed (the log says why)", name));
			const SceneRendererStats& stats = renderer.GetStats();
			complete = complete && stats.PendingAssets == 0 && stats.DeferredProxies == 0 && stats.LocalShadowViewsPending == 0
				&& stats.ReflectionProbesPending == 0 && stats.StalePoses == 0;
			std::string error;
			color = TextureReadback::Create(renderer.GetHDRTexture(), {}, &error);
			if (color && depth)
				*depth = TextureReadback::Create(renderer.GetDepthTexture(), {}, &error);
			if (!color || (depth && !*depth))
				return EditorCommandResult::Fail(fmt::format("Reading what '{}' sees back failed: {}", name, error));
			return std::nullopt;
		}

		// The six views of the next probe (a room's with their depths, and the sky's): complete, or rendered again on the next
		// frame while what they show loads.
		std::optional<EditorCommandResult> RenderNextProbe(BakeState& state, Scene& scene)
		{
			BakeProbe& probe = state.Probes[state.NextProbe];
			SceneRenderOptions options;
			options.HDROutput = true;
			options.PreExposure = state.PreExposure;
			options.ProbeCapture = true;
			options.ReflectionProbeCaptures = state.Captures;
			bool complete = true;
			for (uint32_t face = 0; face < 6; face++)
			{
				SceneCamera camera = ProbeBake::GetFaceCamera(probe.Position, face);
				camera.ClearColor = state.ClearColor;
				Scope<TextureReadback>* depth = probe.RoomBox ? &probe.DepthReadbacks[face] : nullptr;
				if (std::optional<EditorCommandResult> failure = RenderView(*state.Renderer, scene, camera, options, probe.Name, probe.Readbacks[face], depth, complete))
					return failure;
				if (!probe.RoomBox)
					continue;
				SceneRenderOptions skyOptions = options;
				skyOptions.ReflectionProbeCaptures = {};
				if (std::optional<EditorCommandResult> failure = RenderView(*state.SkyRenderer, *state.SkyScene, camera, skyOptions, probe.Name,
					probe.SkyReadbacks[face], nullptr, complete))
					return failure;
			}
			if (!complete && std::chrono::steady_clock::now() < state.WaitDeadline)
			{
				probe.Readbacks = {};
				probe.DepthReadbacks = {};
				probe.SkyReadbacks = {};
				return std::nullopt;
			}
			probe.Complete = complete;
			if (++state.NextProbe == state.Probes.size())
			{
				ReleaseRenderers(state);
				state.Stage = BakeStage::Assemble;
				state.Submitted = std::chrono::steady_clock::now();
			}
			return std::nullopt;
		}

		// The bytes of a probe's views (and a room's depths and skies) into its images, on a job; a failure in File.Error.
		void AssembleCapture(BakeFile& file, const std::optional<ReflectionProbeBox>& room, float scale, bool memory)
		{
			ProbeBake::RoomViews views;
			for (uint32_t face = 0; face < 6; face++)
			{
				std::optional<std::vector<float>> radiance = ProbeBake::UnpackRadiance(file.Faces[face]);
				std::optional<std::vector<float>> depth = room ? ProbeBake::UnpackDepth(file.Depths[face]) : std::vector<float>();
				std::optional<std::vector<float>> sky = room ? ProbeBake::UnpackRadiance(file.SkyFaces[face]) : std::vector<float>();
				if (!radiance || !depth || !sky)
				{
					file.Error = "a view came back in another format or size";
					return;
				}
				views.Radiance[face] = std::move(*radiance);
				views.Depth[face] = std::move(*depth);
				views.Sky[face] = std::move(*sky);
				file.Faces[face] = {};
				file.Depths[face] = {};
				file.SkyFaces[face] = {};
			}
			file.Image = ProbeBake::AssembleEquirect(views.Radiance, scale);
			file.Luminance = ProbeBake::SummarizeLuminance(file.Image);
			if (room)
				file.RoomLight = ProbeBake::ComputeRoomLight(views, *room, scale);
			if (!memory)
				return;
			std::string error;
			file.Memory = ProbeBake::CreateMemoryCapture(file.Image, &error);
			if (file.Memory && room)
				file.RoomLightMemory = ProbeBake::CreateMemoryRoomLight(file.RoomLight, &error);
			if (!file.Memory || (room && !file.RoomLightMemory))
				file.Error = error;
		}

		// The readbacks, then each probe's images assembled on a job (AssembleCapture): its capture with its summary and, in a
		// bake until settled, as a texture the next bake can show; a room's light by place the same way.
		std::optional<EditorCommandResult> AssembleCaptures(BakeState& state)
		{
			bool done = true;
			for (BakeProbe& probe : state.Probes)
			{
				if (probe.File)
				{
					done = done && probe.Job.IsComplete();
					continue;
				}
				done = false;
				bool ready = true;
				for (uint32_t face = 0; face < 6; face++)
				{
					ready = ready && probe.Readbacks[face]->IsReady()
						&& (!probe.RoomBox || (probe.DepthReadbacks[face]->IsReady() && probe.SkyReadbacks[face]->IsReady()));
				}
				if (!ready)
				{
					if (std::chrono::steady_clock::now() - state.Submitted > c_BakeReadbackTimeout)
						return EditorCommandResult::Fail(fmt::format("The GPU did not finish the bake within {} seconds", c_BakeReadbackTimeout.count()));
					continue;
				}
				Ref<BakeFile> file = CreateRef<BakeFile>();
				for (uint32_t face = 0; face < 6; face++)
				{
					if (!probe.Readbacks[face]->GetResult(file->Faces[face]) || (probe.RoomBox && (!probe.DepthReadbacks[face]->GetResult(file->Depths[face])
						|| !probe.SkyReadbacks[face]->GetResult(file->SkyFaces[face]))))
						return EditorCommandResult::Fail(fmt::format("Reading what '{}' sees back failed: the staging memory could not be mapped", probe.Name));
				}
				probe.Readbacks = {};
				probe.DepthReadbacks = {};
				probe.SkyReadbacks = {};
				probe.File = file;
				const float scale = 1.0f / state.PreExposure;
				probe.Job = JobSystem::Submit([file, room = probe.RoomBox, scale, memory = state.Settling]() { AssembleCapture(*file, room, scale, memory); });
			}
			if (!done)
				return std::nullopt;
			for (const BakeProbe& probe : state.Probes)
			{
				if (!probe.File->Error.empty())
					return EditorCommandResult::Fail(fmt::format("Assembling the capture of '{}' failed: {}", probe.Name, probe.File->Error));
			}
			state.Stage = BakeStage::Assembled;
			return std::nullopt;
		}

		// The assembled captures become files: each encoded on a job (ImageWriter::EncodeHDR).
		void EncodeCaptures(BakeState& state)
		{
			for (BakeProbe& probe : state.Probes)
			{
				probe.File->Memory = nullptr;
				probe.File->RoomLightMemory = nullptr;
				probe.Job = JobSystem::Submit([file = probe.File]()
				{
					std::string error;
					if (!file->RoomLight.empty())
					{
						std::optional<std::vector<uint8_t>> light = ImageWriter::EncodeHDR(RenderData::c_RoomLightWidth, RenderData::c_RoomLightHeight,
							file->RoomLight, &error);
						if (!light)
						{
							file->Error = error;
							return;
						}
						file->RoomLightBytes = std::move(*light);
						file->RoomLight = {};
					}
					std::optional<std::vector<uint8_t>> bytes = ImageWriter::EncodeHDR(ProbeBake::c_CaptureWidth, ProbeBake::c_CaptureHeight, file->Image, &error);
					if (!bytes)
						file->Error = error;
					else
						file->Bytes = std::move(*bytes);
					file->Image = {};
				});
			}
			state.Stage = BakeStage::Encode;
		}

		// Once encoded, the staging files, named after the probes (and, when that name is taken in the project or by a file of an
		// earlier bake that an undo can bring back, with a number), written on an I/O job.
		std::optional<EditorCommandResult> WriteCaptures(EditorContext& context, BakeState& state)
		{
			for (const BakeProbe& probe : state.Probes)
			{
				if (!probe.Job.IsComplete())
					return std::nullopt;
			}
			for (const BakeProbe& probe : state.Probes)
			{
				if (!probe.File->Error.empty())
					return EditorCommandResult::Fail(fmt::format("Encoding the capture of '{}' failed: {}", probe.Name, probe.File->Error));
			}
			std::vector<Ref<BakeFile>> files;
			const auto stage = [&](const std::string& stem)
			{
				return state.StagingDirectory / FileSystem::FromUTF8(context.GetBakedProbeFiles().MakeName(state.TargetDirectory, stem) + ".hdr");
			};
			for (BakeProbe& probe : state.Probes)
			{
				probe.File->Staging = stage(probe.Entity.ToString());
				if (!probe.File->RoomLightBytes.empty())
					probe.File->RoomLightStaging = stage(probe.Entity.ToString() + c_RoomLightSuffix);
				files.push_back(probe.File);
			}
			state.WriteJob = JobSystem::SubmitIO([files, directory = state.StagingDirectory]()
			{
				if (!FileSystem::CreateDirectories(directory))
				{
					for (const Ref<BakeFile>& file : files)
						file->Error = fmt::format("the folder '{}' could not be created", FileSystem::ToUTF8(directory));
					return;
				}
				for (const Ref<BakeFile>& file : files)
				{
					if (!FileSystem::WriteBytes(file->Staging, file->Bytes))
						file->Error = fmt::format("'{}' could not be written", FileSystem::ToUTF8(file->Staging));
					if (!file->RoomLightStaging.empty() && !FileSystem::WriteBytes(file->RoomLightStaging, file->RoomLightBytes))
						file->Error = fmt::format("'{}' could not be written", FileSystem::ToUTF8(file->RoomLightStaging));
					file->Bytes = {};
					file->RoomLightBytes = {};
				}
			});
			state.Stage = BakeStage::Write;
			return std::nullopt;
		}

		// Moves the files the import brought to the trash again (a bake that cannot be applied leaves nothing behind).
		void DiscardImported(EditorAssetManager& assets, const ExternalImport& import)
		{
			for (const ExternalImportItem& item : import.GetItems())
			{
				if (!item.Error.empty() || item.Path.empty() || !assets.GetMetadata(assets.FindAssetByPath(item.Path)))
					continue;
				TrashedAssets trashed;
				std::string error;
				if (!assets.MoveToTrash(item.Path, trashed, &error))
					ST_WARN("lighting.bakeProbes: '{}' stays in the project: {}", item.Path, error);
			}
		}

		// Whether a file is one an earlier bake made for the probe (IsBakedFileOf), which this bake replaced: it goes to the trash
		// with the save after which nothing uses it (BakedProbeFiles). Any other texture the probe named stays.
		bool FollowEarlierBake(EditorContext& context, const EditorAssetManager& assets, const std::string& directory, const UUID& probe, AssetHandle old,
			const char* suffix)
		{
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(old);
			if (!metadata || !IsBakedFileOf(metadata->Path, directory, probe, suffix))
				return false;
			context.GetBakedProbeFiles().Track(old);
			return true;
		}

		// The new textures become the probes' Capture and RoomLight (none for a probe that is no room: the light by place would
		// be the earlier box's): one undo step of the scene (a bake until settled's too: only its last bake reaches the project).
		// No file goes with the step: the scene on the disk names the earlier ones until it is saved (BakedProbeFiles).
		EditorCommandResult ApplyBake(EditorContext& context, BakeState& state, Scene& scene, EditorAssetManager& assets)
		{
			SceneEditTransaction transaction(scene, "Bake Reflection Probes", {});
			std::vector<AssetHandle> previous(state.Probes.size(), UUID::Null());
			std::vector<AssetHandle> previousLights(state.Probes.size(), UUID::Null());
			for (size_t index = 0; index < state.Probes.size(); index++)
			{
				const BakeProbe& probe = state.Probes[index];
				Entity entity = scene.GetEntityByUUID(probe.Entity);
				if (!entity || !entity.HasComponent<ReflectionProbeComponent>())
					continue; // Deleted while it baked: the next save finds its files unused
				transaction.Track(probe.Entity);
				ReflectionProbeComponent& component = entity.GetComponent<ReflectionProbeComponent>();
				previous[index] = component.Capture;
				component.Capture = probe.Capture;
				previousLights[index] = component.RoomLight;
				component.RoomLight = probe.RoomLight;
				entity.MarkModified<ReflectionProbeComponent>();
			}
			context.CommitEdit(transaction);

			nlohmann::json probes = nlohmann::json::array();
			for (size_t index = 0; index < state.Probes.size(); index++)
			{
				const BakeProbe& probe = state.Probes[index];
				context.GetBakedProbeFiles().Track(probe.Capture);
				context.GetBakedProbeFiles().Track(probe.RoomLight);
				nlohmann::json entry = { { "entity", UUIDToJson(probe.Entity) }, { "name", probe.Name }, { "capture", UUIDToJson(probe.Capture) },
					{ "path", probe.Path }, { "roomLight", nullptr }, { "complete", probe.Complete }, { "previous", nullptr }, { "previousBaked", false },
					{ "previousRoomLight", nullptr }, { "previousRoomLightBaked", false } };
				if (probe.RoomLight.IsValid())
					entry["roomLight"] = { { "asset", UUIDToJson(probe.RoomLight) }, { "path", probe.RoomLightPath } };
				if (previousLights[index].IsValid() && assets.GetMetadata(previousLights[index]))
				{
					entry["previousRoomLight"] = UUIDToJson(previousLights[index]);
					entry["previousRoomLightBaked"] = FollowEarlierBake(context, assets, state.TargetDirectory, probe.Entity, previousLights[index], c_RoomLightSuffix);
				}
				if (previous[index].IsValid() && assets.GetMetadata(previous[index]))
				{
					entry["previous"] = UUIDToJson(previous[index]);
					entry["previousBaked"] = FollowEarlierBake(context, assets, state.TargetDirectory, probe.Entity, previous[index], "");
				}
				probes.push_back(std::move(entry));
			}
			return EditorCommandResult::Ok({ { "directory", state.TargetDirectory }, { "probes", std::move(probes) } });
		}

		std::optional<EditorCommandResult> PollBake(EditorContext& context, BakeState& state)
		{
			const Ref<Scene> scene = state.EditScene.lock();
			const Ref<AssetManagerBase> manager = state.Assets.lock();
			EditorAssetManager* assets = context.GetAssetManager();
			const bool sameScene = scene && scene == context.GetEditScene() && manager && manager.get() == assets;
			// Until the import, nothing is in the project: a changed scene or Play ends the bake without a trace.
			if (state.Stage != BakeStage::Import && (!sameScene || context.IsPlaying()))
			{
				return EditorCommandResult::Fail(!sameScene ? "The scene changed before the bake finished; nothing was changed"
					: "Play started before the bake finished; nothing was changed (bake again once stopped)");
			}

			switch (state.Stage)
			{
				case BakeStage::Upload:
					return UploadCaptures(state);
				case BakeStage::Render:
					return RenderNextProbe(state, *scene);
				case BakeStage::Assemble:
					return AssembleCaptures(state);
				case BakeStage::Assembled:
					// A single bake's captures go on to their files; a bake until settled's wait for the session (PollBakeSession).
					if (!state.Settling)
						EncodeCaptures(state);
					return std::nullopt;
				case BakeStage::Encode:
					return WriteCaptures(context, state);
				case BakeStage::Write:
				{
					if (!state.WriteJob.IsComplete())
						return std::nullopt;
					ExternalImportRequest request;
					for (const BakeProbe& probe : state.Probes)
					{
						if (!probe.File->Error.empty())
							return EditorCommandResult::Fail(fmt::format("Writing the capture of '{}' failed: {}", probe.Name, probe.File->Error));
						request.Files.push_back(probe.File->Staging);
						if (!probe.File->RoomLightStaging.empty())
							request.Files.push_back(probe.File->RoomLightStaging);
					}
					request.TargetDirectory = state.TargetDirectory;
					std::string error;
					state.Import = assets->ImportExternal(request, &error);
					if (!state.Import)
						return EditorCommandResult::Fail(fmt::format("Importing the captures failed: {}", error));
					state.Stage = BakeStage::Import;
					return std::nullopt;
				}
				case BakeStage::Import:
				{
					if (!manager || manager.get() != assets)
						return EditorCommandResult::Fail("The project was closed before the bake finished");
					if (!state.Import->IsFinished())
						return std::nullopt;
					if (!state.Import->GetError().empty())
						return EditorCommandResult::Fail(fmt::format("Importing the captures failed: {}", state.Import->GetError()));
					const std::vector<ExternalImportItem>& items = state.Import->GetItems();
					std::string failure;
					// The items follow the request's files: each probe's capture, then a room's light by place.
					size_t next = 0;
					for (BakeProbe& probe : state.Probes)
					{
						for (const bool roomLight : { false, true })
						{
							if (roomLight && probe.File->RoomLightStaging.empty())
								continue;
							const ExternalImportItem* item = next < items.size() ? &items[next] : nullptr;
							next++;
							if (!item || !item->Error.empty() || item->Assets.empty())
							{
								if (failure.empty())
									failure = fmt::format("Importing the capture of '{}' failed: {}", probe.Name, item ? item->Error : std::string("it is missing"));
								continue;
							}
							(roomLight ? probe.RoomLight : probe.Capture) = item->Assets.front();
							(roomLight ? probe.RoomLightPath : probe.Path) = item->Path;
						}
					}
					std::string editable;
					if (failure.empty() && (!sameScene || context.IsPlaying() || !context.CheckSceneEditable(&editable)))
					{
						failure = !sameScene ? "The scene changed before the bake finished; nothing was changed"
							: (context.IsPlaying() ? "Play started before the bake finished; nothing was changed (bake again once stopped)" : editable);
					}
					if (!failure.empty())
					{
						DiscardImported(*assets, *state.Import);
						return EditorCommandResult::Fail(failure);
					}
					return ApplyBake(context, state, *scene, *assets);
				}
			}
			return EditorCommandResult::Fail("The bake is in an unknown state");
		}

		// A bake until settled (ProbeBake::JudgeSettling) bakes its probes again and again, each bake showing them with the captures
		// of the bake before, so the light bounces once more each time; only the last bake's captures are written into the project.
		// The first bake shows them black (ProbeBake::CreateBlackCapture), so the light grows toward where it settles and the result
		// does not depend on what the probes showed before: a probe without a capture, or one baked before its box was fitted to
		// the walls, shows the room lit by the open sky, several stops too bright, and that excess fades only by the walls' albedo
		// per bake (a white room kept 88% of it from bake to bake). From black, each bake leaves the light short by about the
		// albedo times the shortfall before: three to eight bakes for rooms of stone or plaster.
		struct MemoryCapture
		{
			Ref<Texture> Capture;
			AssetHandle Key; // ReflectionProbeCaptureOverride::Key: new for each texture
			Ref<Texture> RoomLight; // A room's light by place; null for the first bake's black capture, and for other probes
		};

		// lighting.bakeProbes on its way: one bake, or bakes until settled, each a BakeState started when the one before ended.
		struct BakeSession
		{
			bool UntilSettled = false;
			std::vector<UUID> Probes;        // As asked for (the probes deleted since are left out of later bakes)
			Ref<BakeState> Bake;             // The bake in progress
			uint32_t Bakes = 0;              // Bakes rendered and assembled
			bool Settled = false;            // The last bake's captures changed by less than ProbeBake::c_SettledChange
			std::vector<float> Changes;      // From the second bake on: the largest change of a probe's capture from the bake before
			std::unordered_map<UUID, std::vector<float>> Summaries; // Each probe's latest capture (ProbeBake::SummarizeLuminance)
			std::unordered_map<UUID, MemoryCapture> Captures;       // Each probe's latest capture, lighting the next bake
			Scope<ProbeBake::RunningBake> Running;                  // Its probes, as being baked
		};

		// A bake of the scene's probes (entities with a ReflectionProbe component) as they stand now; in a session until settled,
		// they are shown with its latest captures (black before the first). The caller checked that the project is open, the
		// scene editable, nothing playing and the renderer running.
		Ref<BakeState> CreateBake(EditorContext& context, const Ref<Scene>& scene, const std::vector<Entity>& entities, const BakeSession& session)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			Ref<BakeState> state = CreateRef<BakeState>();
			state->EditScene = scene;
			state->Assets = assets->weak_from_this();
			state->TargetDirectory = GetCaptureDirectory(context, *scene);
			state->StagingDirectory = context.GetProject()->GetIntermediateDirectory() / "Bake" / FileSystem::FromUTF8(UUID().ToString());
			state->PreExposure = ProbeBake::ChoosePreExposure(*scene);
			state->WaitDeadline = std::chrono::steady_clock::now() + c_MaxBakeWait;
			state->Settling = session.UntilSettled;
			// The background where nothing is drawn and no sky shows: the scene camera's, as the game shows it.
			const Entity camera = scene->GetPrimaryCameraEntity();
			state->ClearColor = camera ? SceneCamera::FromEntity(*scene, camera, 1.0f).ClearColor : SceneCamera().ClearColor;
			bool rooms = false;
			for (const Entity entity : entities)
			{
				BakeProbe probe;
				probe.Entity = entity.GetUUID();
				probe.Name = entity.GetName();
				// Where the probe stands now: the cached matrix follows only with the frame's update, and a command
				// of this frame may have moved the probe (a script that moves it and bakes it baked the old place).
				probe.Position = glm::vec3(scene->GetWorldTransform(entity)[3]);
				probe.RoomBox = ProbeBake::GetRoomBox(*scene, entity);
				rooms = rooms || probe.RoomBox;
				state->Probes.push_back(std::move(probe));
				if (session.UntilSettled)
				{
					const auto latest = session.Captures.find(entity.GetUUID());
					const MemoryCapture capture = latest != session.Captures.end() ? latest->second
						: MemoryCapture { ProbeBake::CreateBlackCapture(), AssetHandle(), nullptr };
					state->Captures.push_back(ReflectionProbeCaptureOverride { entity, capture.Capture, capture.Key, capture.RoomLight });
				}
			}
			state->Renderer = CreateScope<SceneRenderer>(SceneRendererSpecification::ForBake());
			state->Renderer->SetViewportSize(ProbeBake::c_FaceSize, ProbeBake::c_FaceSize);
			if (rooms)
			{
				state->SkyScene = ProbeBake::CreateSkyScene(*scene);
				state->SkyRenderer = CreateScope<SceneRenderer>(SceneRendererSpecification::ForBake());
				state->SkyRenderer->SetViewportSize(ProbeBake::c_FaceSize, ProbeBake::c_FaceSize);
			}
			return state;
		}

		// The session's next bake, of its probes that still exist; a failure when none does or the editor cannot bake now.
		std::optional<EditorCommandResult> StartNextBake(EditorContext& context, BakeSession& session)
		{
			const std::string done = fmt::format("after {} bake{}; nothing was changed", session.Bakes, session.Bakes == 1 ? "" : "s");
			std::string error;
			if (!context.GetAssetManager())
				return EditorCommandResult::Fail(fmt::format("The project was closed {}", done));
			if (context.IsPlaying())
				return EditorCommandResult::Fail(fmt::format("Play started {}", done));
			if (!context.CheckSceneEditable(&error))
				return EditorCommandResult::Fail(fmt::format("{} ({})", error, done));
			if (!Renderer::IsInitialized())
				return EditorCommandResult::Fail(fmt::format("The renderer stopped {}", done));
			const Ref<Scene>& scene = context.GetEditScene();
			std::vector<Entity> entities;
			for (const UUID id : session.Probes)
			{
				const Entity entity = scene->GetEntityByUUID(id);
				if (entity && entity.HasComponent<ReflectionProbeComponent>())
					entities.push_back(entity);
			}
			if (entities.empty())
				return EditorCommandResult::Fail(fmt::format("The probes were deleted {}", done));
			session.Bake = CreateBake(context, scene, entities, session);
			session.Running->SetBake(session.Bakes + 1);
			return std::nullopt;
		}

		// A bake until settled's result: the last bake's, with how the bakes went, and a warning when they did not settle.
		EditorCommandResult FinishSession(const BakeSession& session, nlohmann::json last)
		{
			last["bakes"] = session.Bakes;
			last["settled"] = session.Settled;
			last["changes"] = session.Changes;
			if (!session.Settled)
			{
				const float change = session.Changes.empty() ? 1.0f : session.Changes.back();
				last["warning"] = fmt::format("The light was still changing {:.1f}% per bake after {} bakes, so the room may read too dark: its "
					"surfaces reflect almost all the light (the default material is pure white). Give the walls, the floor and the ceiling real "
					"materials (base color 0.3 to 0.8) and bake until settled again", 100.0f * change, session.Bakes);
			}
			return EditorCommandResult::Ok(std::move(last));
		}

		Ref<BakeSession> CreateBakeSession(EditorContext& context, const Ref<Scene>& scene, const std::vector<Entity>& entities, bool untilSettled)
		{
			Ref<BakeSession> session = CreateRef<BakeSession>();
			session->UntilSettled = untilSettled;
			for (const Entity entity : entities)
				session->Probes.push_back(entity.GetUUID());
			session->Running = CreateScope<ProbeBake::RunningBake>(session->Probes, untilSettled ? ProbeBake::c_MaxSettleBakes : 1);
			session->Bake = CreateBake(context, scene, entities, *session);
			return session;
		}

		// Why lighting.bakeProbes cannot bake these probes now: one is being baked already (its result would be overwritten).
		std::optional<std::string> FindBakeConflict(const std::vector<Entity>& entities)
		{
			for (const Entity entity : entities)
			{
				if (const std::optional<ProbeBake::BakeProgress> running = ProbeBake::FindRunningBake(entity.GetUUID()))
				{
					return fmt::format("'{}' is being baked already (bake {} of up to {}): wait until that bake finishes", entity.GetName(),
						running->Bake, running->MaxBakes);
				}
			}
			return std::nullopt;
		}

		// Writes a fit into the probe, tracked by the caller's transaction: it moves to the box's center (its rotation and scale
		// kept), its Extents become the box's half sizes before its world scale, BlendDistance the fit's, BoxProjection and Room on: a fit
		// succeeds in closed rooms only.
		void ApplyRoomFit(Scene& scene, Entity probe, const RoomFit::BoxFit& box)
		{
			const glm::mat4 world = scene.GetWorldTransform(probe);
			const glm::vec3 scale(glm::length(glm::vec3(world[0])), glm::length(glm::vec3(world[1])), glm::length(glm::vec3(world[2])));
			ReflectionProbeComponent& component = probe.GetComponent<ReflectionProbeComponent>();
			component.Extents = glm::max(box.HalfSize / scale, glm::vec3(ReflectionProbeComponent::c_MinExtent));
			component.BlendDistance = box.BlendDistance;
			component.BoxProjection = true;
			component.Room = true;
			probe.MarkModified<ReflectionProbeComponent>();
			if (!probe.GetParent())
			{
				probe.GetComponent<TransformComponent>().Translation = box.Center;
				probe.MarkModified<TransformComponent>();
			}
			else
			{
				glm::mat4 moved = world;
				moved[3] = glm::vec4(box.Center, 1.0f);
				scene.SetWorldTransform(probe, moved);
			}
		}

		nlohmann::json DescribeRoomFit(Entity probe, const RoomFit::BoxFit& box)
		{
			const ReflectionProbeComponent& component = probe.GetComponent<ReflectionProbeComponent>();
			nlohmann::json faces = nlohmann::json::array();
			for (uint32_t face = 0; face < RoomFit::c_FaceCount; face++)
			{
				const RoomFit::FaceFit& fit = box.Faces[face];
				faces.push_back({ { "face", RoomFit::GetFaceName(face) }, { "distance", fit.Inner }, { "thickness", fit.Thickness }, { "rays", fit.Rays } });
			}
			return { { "entity", UUIDToJson(probe.GetUUID()) }, { "center", { box.Center.x, box.Center.y, box.Center.z } },
				{ "extents", { component.Extents.x, component.Extents.y, component.Extents.z } }, { "blendDistance", component.BlendDistance },
				{ "room", component.Room },
				{ "faces", std::move(faces) } };
		}

		std::optional<EditorCommandResult> PollBakeSession(EditorContext& context, BakeSession& session)
		{
			std::optional<EditorCommandResult> result = PollBake(context, *session.Bake);
			if (result)
			{
				if (!session.UntilSettled)
					return result;
				if (!result->Success)
				{
					result->Error = fmt::format("A bake until settled stopped after {} bake{}: {}", session.Bakes, session.Bakes == 1 ? "" : "s", result->Error);
					return result;
				}
				return FinishSession(session, std::move(result->Value));
			}
			if (!session.UntilSettled || session.Bake->Stage != BakeStage::Assembled)
				return std::nullopt;

			// A bake until settled's bake is assembled: how much its captures changed decides whether they are the last.
			session.Bakes++;
			float change = 0.0f;
			bool compared = false;
			for (const BakeProbe& probe : session.Bake->Probes)
			{
				std::vector<float>& previous = session.Summaries[probe.Entity];
				if (!previous.empty())
				{
					change = std::max(change, ProbeBake::CompareCaptures(previous, probe.File->Luminance));
					compared = true;
				}
				previous = probe.File->Luminance;
			}
			if (compared)
				session.Changes.push_back(change);
			const ProbeBake::SettleState state = ProbeBake::JudgeSettling(session.Changes, session.Bakes);
			if (state != ProbeBake::SettleState::Continue)
			{
				session.Settled = state == ProbeBake::SettleState::Settled;
				EncodeCaptures(*session.Bake);
				return std::nullopt;
			}
			// The captures light the next bake from memory; the finished bake's renderer and staging go with it.
			for (const BakeProbe& probe : session.Bake->Probes)
				session.Captures[probe.Entity] = MemoryCapture { probe.File->Memory, AssetHandle(), probe.File->RoomLightMemory };
			session.Bake.reset();
			if (std::optional<EditorCommandResult> failure = StartNextBake(context, session))
				return failure;
			return std::nullopt;
		}

		// lighting.extractSun on its way: the map's source read on an I/O job, decoded and searched on a background thread (long
		// work no frame waits for, as an import's).
		struct ExtractResult
		{
			std::vector<uint8_t> Bytes;
			std::optional<HDRSun::Sun> Sun;
			std::string Error;
		};

		struct ExtractState
		{
			std::weak_ptr<Scene> EditScene;
			std::weak_ptr<AssetManagerBase> Assets;
			UUID Sky;
			UUID Light; // Null: a new "Sun" is made
			AssetHandle Map = 0;
			std::string MapPath;
			bool FlipVertically = false;
			Ref<ExtractResult> Result = CreateRef<ExtractResult>();
			JobHandle ReadJob;
			JobHandle FindJob;
			bool Searching = false; // The find job was submitted (a job system that is not running runs it inline: no handle)
		};

		// The map's direction toward the sun in the world: the renderer samples the map at the world direction turned by the
		// sky's Rotation around +Y (RotateEnvironmentDirection), so the world direction is the map's turned back.
		glm::vec3 MapToWorldDirection(const glm::vec3& direction, float rotationDegrees, bool flipVertically)
		{
			const float radians = glm::radians(rotationDegrees);
			const float c = std::cos(radians);
			const float s = std::sin(radians);
			const float y = flipVertically ? -direction.y : direction.y;
			return glm::normalize(glm::vec3(c * direction.x - s * direction.z, y, s * direction.x + c * direction.z));
		}

		// The light the renderer uses (SceneRenderer's choice): the brightest active directional light that shines somewhere (its
		// world -Z axis has a length), the first one among equals.
		Entity FindSceneSun(Scene& scene)
		{
			Entity sun;
			float brightest = -1.0f;
			for (auto [entity, light, world] : scene.GetRegistry().view<DirectionalLightComponent, WorldTransformComponent>().each())
			{
				if (!world.ActiveInHierarchy || light.Intensity <= brightest)
					continue;
				if (!(glm::length(glm::vec3(world.Matrix * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f))) > 1e-6f))
					continue;
				brightest = light.Intensity;
				sun = Entity(entity, &scene);
			}
			return sun;
		}

		// The azimuth (degrees from +X toward +Z) of the direction toward the sun a directional light shines from: it shines along
		// its world -Z axis, away from the sun. None for a light pointing (nearly) straight up or down.
		// The world direction toward the sun a directional light shines from (along its world -Z axis); none when its transform
		// leaves it no direction.
		std::optional<glm::vec3> GetTowardSun(Scene& scene, Entity light)
		{
			const glm::vec3 shining = glm::vec3(scene.GetWorldTransform(light) * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f));
			const float length = glm::length(shining);
			if (!(length > 1e-6f))
				return std::nullopt;
			return -shining / length;
		}

		std::optional<float> GetSunAzimuth(Scene& scene, Entity light)
		{
			const std::optional<glm::vec3> towardSun = GetTowardSun(scene, light);
			if (!towardSun || !(std::hypot(towardSun->x, towardSun->z) > 1e-4f))
				return std::nullopt;
			return glm::degrees(std::atan2(towardSun->z, towardSun->x));
		}

		// Turns `light` to shine away from `towardSun` (world space) through its parent's inverse linear part, as
		// ApplyExtractedSun does; false (nothing changed) when its Z scale or its parent's transform leaves no direction.
		bool PointLightAwayFrom(Scene& scene, Entity light, const glm::vec3& towardSun)
		{
			const float scaleZ = light.GetComponent<TransformComponent>().Scale.z;
			if (!std::isfinite(scaleZ) || scaleZ == 0.0f)
				return false;
			glm::vec3 localDirection = scaleZ < 0.0f ? towardSun : -towardSun;
			if (const Entity parent = light.GetParent())
			{
				const glm::mat3 linear(scene.GetWorldTransform(parent));
				const float determinant = glm::determinant(linear);
				if (!std::isfinite(determinant) || std::abs(determinant) < 1.0e-12f)
					return false;
				localDirection = glm::normalize(glm::inverse(linear) * localDirection);
			}
			light.GetComponent<TransformComponent>().Rotation = Math::LookRotation(localDirection);
			light.MarkModified<TransformComponent>();
			return true;
		}

		// The automatic exposure's brightest metered level that leaves a real sun unclipped (lighting.applySkyPreset raises lower ones).
		constexpr float c_PresetAutoExposureMaxEV = 16.0f;
		constexpr float c_PresetAutoExposureRaiseBelow = 15.0f;
		constexpr float c_PresetDefaultAzimuth = 20.0f;
		// How far (the length of the difference of unit vectors, about radians) a light's direction toward the sun may be from the
		// preset's for it to keep its rotation: the azimuth read back from the rotation and the direction made again from it round
		// differently on each platform (its math library and fused multiply-adds), a few ulps off.
		constexpr float c_PresetDirectionTolerance = 1.0e-5f;

		EditorCommandResult ApplySkyPreset(EditorContext& context, const nlohmann::json& parameters)
		{
			std::string error;
			if (!context.CheckSceneEditable(&error))
				return EditorCommandResult::Fail(std::move(error));
			const Ref<Scene>& scenePointer = context.GetActiveScene();
			if (!scenePointer)
				return EditorCommandResult::Fail("No scene is open");
			Scene& scene = *scenePointer;
			CommandArguments arguments(parameters);
			const std::string presetName = arguments.GetString("preset");
			const std::optional<SkyPreset> preset = SkyPresetFromString(presetName);
			Entity sky = arguments.FindEntity(scene, "sky");
			Entity light = arguments.FindEntity(scene, "light");
			// The angles: numbers when given (null or absent: the defaults).
			const auto readAngle = [&parameters](const char* name, bool& invalid) -> std::optional<float>
			{
				const auto it = parameters.find(name);
				if (it == parameters.end() || it->is_null())
					return std::nullopt;
				if (!it->is_number())
				{
					invalid = true;
					return std::nullopt;
				}
				return static_cast<float>(it->get<double>());
			};
			bool invalidAngle = false;
			std::optional<float> elevation = readAngle("sunElevation", invalidAngle);
			std::optional<float> azimuth = readAngle("sunAzimuth", invalidAngle);
			if (!arguments.IsValid())
				return arguments.Fail();
			if (!preset)
				return EditorCommandResult::InvalidParameters("Parameter 'preset' must be \"Clear\", \"Hazy\", \"Overcast\" or \"GoldenHour\"");
			if (sky && !sky.HasComponent<SkyLightComponent>())
				return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'sky': '{}' has no SkyLight component", sky.GetName()));
			if (light && !light.HasComponent<DirectionalLightComponent>())
				return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'light': '{}' has no DirectionalLight component", light.GetName()));
			if (invalidAngle)
				return EditorCommandResult::InvalidParameters("Parameters 'sunElevation' and 'sunAzimuth' must be numbers");
			if (elevation && !(std::isfinite(*elevation) && *elevation >= -10.0f && *elevation <= 90.0f))
				return EditorCommandResult::InvalidParameters("Parameter 'sunElevation' must be a number from -10 to 90");
			if (azimuth && !(std::isfinite(*azimuth) && *azimuth >= -360.0f && *azimuth <= 360.0f))
				return EditorCommandResult::InvalidParameters("Parameter 'sunAzimuth' must be a number from -360 to 360");

			scene.UpdateWorldTransforms();
			if (!sky)
			{
				for (auto [handle, component, world] : scene.GetRegistry().view<SkyLightComponent, WorldTransformComponent>().each())
				{
					if (world.ActiveInHierarchy)
					{
						sky = Entity(handle, &scene);
						break;
					}
				}
			}
			if (!light)
				light = FindSceneSun(scene);
			if (!azimuth && light)
				azimuth = GetSunAzimuth(scene, light);
			const SkyPresetValues& values = GetSkyPresetValues(*preset);
			const glm::vec3 towardSun = GetSkyPresetSunDirection(elevation.value_or(values.SunElevation), azimuth.value_or(c_PresetDefaultAzimuth));

			SceneEditTransaction transaction(scene, "Apply Sky Preset", {});
			const bool createdSky = !sky;
			if (createdSky)
			{
				sky = scene.CreateEntity("Sky");
				sky.AddComponent<SkyLightComponent>();
				transaction.TrackCreated(sky.GetUUID());
			}
			else
			{
				transaction.Track(sky.GetUUID());
			}
			const bool createdLight = !light;
			if (createdLight)
			{
				light = scene.CreateEntity("Sun");
				light.AddComponent<DirectionalLightComponent>();
				transaction.TrackCreated(light.GetUUID());
			}
			else
			{
				transaction.Track(light.GetUUID());
			}

			// What the preset writes, to tell whether it changed anything (a preset applied twice records no step).
			const SkyLightComponent skyBefore = sky.GetComponent<SkyLightComponent>();
			const glm::quat rotationBefore = light.GetComponent<TransformComponent>().Rotation;
			const DirectionalLightComponent sunBefore = light.GetComponent<DirectionalLightComponent>();
			SkyLightComponent& skyLight = sky.GetComponent<SkyLightComponent>();
			skyLight.Source = values.Source;
			skyLight.Intensity = values.SkyIntensity;
			skyLight.SunSize = values.SunSize;
			if (values.Source == SkyLightSource::Atmosphere)
			{
				skyLight.AtmosphereDensity = values.AtmosphereDensity;
				skyLight.AtmosphereHaze = values.AtmosphereHaze;
				skyLight.GroundAlbedo = values.GroundAlbedo;
			}
			else
			{
				skyLight.ZenithColor = values.ZenithColor;
				skyLight.HorizonColor = values.HorizonColor;
				skyLight.GroundColor = values.GroundColor;
				skyLight.SunIntensity = values.SunDiskIntensity;
			}
			sky.MarkModified<SkyLightComponent>();

			// A light already pointing at the preset's sun keeps its rotation: one made again from its own azimuth can differ from it in
			// the last bits, and a preset applied twice would record a step that changes nothing visible.
			const std::optional<glm::vec3> currentTowardSun = createdLight ? std::nullopt : GetTowardSun(scene, light);
			const bool aimed = currentTowardSun && glm::length(*currentTowardSun - towardSun) < c_PresetDirectionTolerance;
			if (!aimed && !PointLightAwayFrom(scene, light, towardSun))
				return RollBackEdit(transaction, fmt::format("'{}' cannot point at the sun: its scale along Z, or its parent's transform, leaves it no "
					"direction", light.GetName()), EditorCommandError::Failed);
			DirectionalLightComponent& sun = light.GetComponent<DirectionalLightComponent>();
			sun.Intensity = values.SunIlluminance;
			sun.Color = values.SunColor;
			sun.ShadowSoftness = values.ShadowSoftness;
			light.MarkModified<DirectionalLightComponent>();

			// An exposure that would clip a real sun's scene to white: a manual one (meant for small values: 0 suits a 3 lux sun)
			// becomes automatic, from no compensation, and an automatic one that stops below a sunlit scene's level is raised to it.
			nlohmann::json postProcessEntity = nullptr;
			bool autoExposureTurnedOn = false;
			for (auto [handle, postProcess, world] : scene.GetRegistry().view<PostProcessComponent, WorldTransformComponent>().each())
			{
				if (!world.ActiveInHierarchy)
					continue;
				const bool manual = !postProcess.AutoExposure;
				if (manual || postProcess.AutoExposureMaxEV < c_PresetAutoExposureRaiseBelow)
				{
					const Entity entity(handle, &scene);
					transaction.Track(entity.GetUUID());
					if (manual)
					{
						postProcess.AutoExposure = true;
						postProcess.Exposure = 0.0f;
						autoExposureTurnedOn = true;
					}
					if (postProcess.AutoExposureMaxEV < c_PresetAutoExposureRaiseBelow)
						postProcess.AutoExposureMaxEV = c_PresetAutoExposureMaxEV;
					scene.GetRegistry().patch<PostProcessComponent>(handle);
					postProcessEntity = UUIDToJson(entity.GetUUID());
				}
				break; // The first active Post Process is the one that applies
			}

			// The light on a surface facing the sun at the ground: the atmosphere's transmittance applied for its presets.
			float groundIlluminance = values.SunIlluminance;
			if (values.Source == SkyLightSource::Atmosphere)
			{
				const Atmosphere::Medium medium = Atmosphere::GetMedium(values.AtmosphereDensity, values.AtmosphereHaze);
				const glm::dvec3 transmittance = Atmosphere::ComputeSunTransmittance(medium, glm::dvec3(towardSun), glm::radians(static_cast<double>(values.SunSize)) * 0.5);
				groundIlluminance = static_cast<float>(glm::dot(transmittance, glm::dvec3(0.2126, 0.7152, 0.0722))) * values.SunIlluminance;
			}
			const SkyLightComponent& skyAfter = sky.GetComponent<SkyLightComponent>();
			const DirectionalLightComponent& sunAfter = light.GetComponent<DirectionalLightComponent>();
			const bool changed = createdSky || createdLight || !postProcessEntity.is_null() || skyAfter.Source != skyBefore.Source
				|| skyAfter.Intensity != skyBefore.Intensity || skyAfter.SunSize != skyBefore.SunSize
				|| skyAfter.AtmosphereDensity != skyBefore.AtmosphereDensity || skyAfter.AtmosphereHaze != skyBefore.AtmosphereHaze
				|| skyAfter.GroundAlbedo != skyBefore.GroundAlbedo || skyAfter.ZenithColor != skyBefore.ZenithColor
				|| skyAfter.HorizonColor != skyBefore.HorizonColor || skyAfter.GroundColor != skyBefore.GroundColor
				|| skyAfter.SunIntensity != skyBefore.SunIntensity || light.GetComponent<TransformComponent>().Rotation != rotationBefore
				|| sunAfter.Intensity != sunBefore.Intensity || sunAfter.Color != sunBefore.Color || sunAfter.ShadowSoftness != sunBefore.ShadowSoftness;
			nlohmann::json result = { { "preset", SkyPresetToString(*preset) }, { "changed", changed }, { "sky", UUIDToJson(sky.GetUUID()) },
				{ "light", UUIDToJson(light.GetUUID()) }, { "createdSky", createdSky }, { "createdLight", createdLight },
				{ "sunDirection", { towardSun.x, towardSun.y, towardSun.z } }, { "sunIntensity", values.SunIlluminance },
				{ "groundIlluminance", groundIlluminance }, { "postProcess", std::move(postProcessEntity) }, { "autoExposureTurnedOn", autoExposureTurnedOn } };
			return FinishEdit(context, transaction, std::move(result));
		}

		// The sky as it is now (its Rotation and Intensity may have changed while the map was read).
		EditorCommandResult ApplyExtractedSun(EditorContext& context, ExtractState& state, Scene& scene, const SkyLightComponent& sky, const HDRSun::Sun& sun)
		{
			const glm::vec3 towardSun = MapToWorldDirection(sun.Direction, std::isfinite(sky.Rotation) ? sky.Rotation : 0.0f, state.FlipVertically);
			const glm::vec3 color = sun.Color;
			const float skyIntensity = std::isfinite(sky.Intensity) ? std::max(sky.Intensity, 0.0f) : 1.0f;
			const float intensity = std::max({ sun.Illuminance.r, sun.Illuminance.g, sun.Illuminance.b }) * skyIntensity;
			if (!std::isfinite(intensity) || !std::isfinite(towardSun.x) || !std::isfinite(towardSun.y) || !std::isfinite(towardSun.z))
				return EditorCommandResult::Fail(fmt::format("The sun of '{}' gives no finite light", state.MapPath));

			SceneEditTransaction transaction(scene, "Extract Sun", {});
			Entity light = state.Light.IsValid() ? scene.GetEntityByUUID(state.Light) : Entity();
			const bool created = !light;
			if (created)
			{
				light = scene.CreateEntity("Sun");
				light.AddComponent<DirectionalLightComponent>();
				transaction.TrackCreated(light.GetUUID());
			}
			else
			{
				transaction.Track(light.GetUUID());
			}
			// The light shines along its world -Z axis, away from the sun: the parent's linear part times its rotation times its own
			// scale along Z. Only its rotation changes (its translation and scale stay as stored): the rotation's -Z axis is the
			// direction the parent's linear part maps onto the world's, turned around by a negative Z scale (a mirrored light).
			const float scaleZ = light.GetComponent<TransformComponent>().Scale.z;
			if (!std::isfinite(scaleZ) || scaleZ == 0.0f)
			{
				transaction.Rollback();
				return EditorCommandResult::Fail(fmt::format("'{}' cannot point at the sun: its scale along Z is zero or not finite, so it shines nowhere", light.GetName()));
			}
			glm::vec3 localDirection = scaleZ < 0.0f ? towardSun : -towardSun;
			if (const Entity parent = light.GetParent())
			{
				const glm::mat3 linear(scene.GetWorldTransform(parent));
				const float determinant = glm::determinant(linear);
				if (!std::isfinite(determinant) || std::abs(determinant) < 1.0e-12f)
				{
					transaction.Rollback();
					return EditorCommandResult::Fail(fmt::format("'{}' cannot point at the sun: its parent's transform has no inverse", light.GetName()));
				}
				localDirection = glm::normalize(glm::inverse(linear) * localDirection);
			}
			light.GetComponent<TransformComponent>().Rotation = Math::LookRotation(localDirection);
			light.MarkModified<TransformComponent>();
			DirectionalLightComponent& component = light.GetComponent<DirectionalLightComponent>();
			component.Color = color;
			component.Intensity = intensity;
			light.MarkModified<DirectionalLightComponent>();
			// No step when the light already was the sun (extracted twice); none either, and the edit undone, while a scene opens.
			const bool recorded = context.CommitEdit(transaction);
			if (!recorded && (context.IsSceneLoading() || context.IsPlaying()))
				return EditorCommandResult::Fail("The scene could not be changed (it is being opened, or Play started)");

			nlohmann::json result = { { "light", UUIDToJson(light.GetUUID()) }, { "created", created }, { "changed", recorded }, { "map", UUIDToJson(state.Map) },
				{ "direction", { towardSun.x, towardSun.y, towardSun.z } }, { "color", { color.r, color.g, color.b } }, { "intensity", intensity },
				{ "illuminance", sun.Luminance }, { "angularDiameter", sun.AngularDiameter }, { "texels", sun.Region.size() }, { "clipped", sun.Clipped } };
			if (sun.Clipped)
			{
				result["warning"] = fmt::format("The sun of '{}' is clipped in the file (its brightest texels are all alike): its light is at least "
					"Intensity, probably more", state.MapPath);
			}
			return EditorCommandResult::Ok(std::move(result));
		}

		// lighting.makeAreaLight's request, which its poll keeps while the panel's mesh and material load. The poll re-checks the
		// scene and the panel every frame and allocates nothing while it waits.
		struct AreaLightRequest
		{
			std::weak_ptr<Scene> EditScene;
			UUID Panel;
			int Axis = -1;       // The face's local axis (0 X, 1 Y, 2 Z); -1: auto
			float Sign = 1.0f;   // Its outward direction along the axis
			bool TwoSided = false;
			bool CastShadows = true;
			float Offset = 0.001f;
		};

		constexpr float c_MaxAreaLightOffset = 0.1f;
		const std::array<const char*, 7> c_AreaLightSides = { "auto", "+X", "-X", "+Y", "-Y", "+Z", "-Z" };

		std::string GetSideName(int axis, float sign)
		{
			return fmt::format("{}{}", sign > 0.0f ? '+' : '-', static_cast<char>('X' + axis));
		}

		float MaxChannel(const glm::vec3& value)
		{
			return std::max({ value.r, value.g, value.b });
		}

		// The most emissive of the materials the panel draws (its override, else its submeshes'): null while one is loading.
		// Fails when one failed to load or none emits.
		std::optional<EditorCommandResult> FindPanelEmission(AssetManagerBase& manager, const MeshRendererComponent& renderer, const Mesh& mesh,
			const std::string& name, glm::vec3& outLuminance)
		{
			outLuminance = glm::vec3(0.0f);
			bool waiting = false;
			auto take = [&](AssetHandle handle) -> std::optional<EditorCommandResult>
			{
				if (!handle.IsValid())
					return std::nullopt; // The default material emits nothing
				const Ref<Material> material = manager.GetAsset<Material>(handle);
				if (!material)
				{
					if (manager.GetAssetState(handle) == AssetState::Failed || !manager.IsHandleValid(handle))
						return EditorCommandResult::Fail(fmt::format("'{}': its material {} could not be loaded: {}", name, handle.ToString(), manager.GetAssetError(handle)));
					waiting = true;
					return std::nullopt;
				}
				const MaterialProperties& properties = material->GetProperties();
				const glm::vec3 luminance = properties.EmissiveColor * properties.EmissiveIntensity;
				if (std::isfinite(luminance.r) && std::isfinite(luminance.g) && std::isfinite(luminance.b)
					&& MaxChannel(luminance) > MaxChannel(outLuminance))
					outLuminance = luminance;
				return std::nullopt;
			};
			if (renderer.Material.IsValid())
			{
				if (std::optional<EditorCommandResult> failure = take(renderer.Material))
					return failure;
			}
			else
			{
				for (const Submesh& submesh : mesh.GetSubmeshes())
				{
					if (std::optional<EditorCommandResult> failure = take(submesh.Material))
						return failure;
				}
			}
			if (waiting)
			{
				outLuminance = glm::vec3(0.0f); // Decided once every material is known
				return std::nullopt;
			}
			if (MaxChannel(outLuminance) <= 0.0f)
				return EditorCommandResult::Fail(fmt::format("'{}' is not emissive: its material's EmissiveColor x EmissiveIntensity is 0, so there is no "
					"light to make (give it an emissive material first)", name));
			return std::nullopt;
		}

		// Makes the light once the panel's mesh and material are loaded; nullopt while they load.
		std::optional<EditorCommandResult> PollMakeAreaLight(EditorContext& context, const AreaLightRequest& request)
		{
			const Ref<Scene> scene = request.EditScene.lock();
			if (!scene || scene != context.GetEditScene())
				return EditorCommandResult::Fail("The scene changed before the panel's mesh had loaded; nothing was changed");
			if (context.IsPlaying())
				return EditorCommandResult::Fail("Play started before the panel's mesh had loaded; nothing was changed (run it again once stopped)");
			std::string editable;
			if (!context.CheckSceneEditable(&editable))
				return EditorCommandResult::Fail(std::move(editable));
			Entity panel = scene->GetEntityByUUID(request.Panel);
			if (!panel)
				return EditorCommandResult::Fail("The panel was deleted before its mesh had loaded; nothing was changed");
			const std::string& name = panel.GetName();
			const MeshRendererComponent* renderer = panel.HasComponent<MeshRendererComponent>() ? &panel.GetComponent<MeshRendererComponent>() : nullptr;
			if (!renderer || !renderer->Mesh.IsValid())
				return EditorCommandResult::Fail(fmt::format("'{}' has no Mesh Renderer with a mesh: only a mesh can show a light's face", name));
			AssetManagerBase* manager = scene->GetAssetManager();
			if (!manager)
				return EditorCommandResult::Fail("The scene has no asset manager to load the panel's mesh from");
			const Ref<Mesh> mesh = manager->GetAsset<Mesh>(renderer->Mesh);
			if (!mesh)
			{
				if (manager->GetAssetState(renderer->Mesh) == AssetState::Failed || !manager->IsHandleValid(renderer->Mesh))
					return EditorCommandResult::Fail(fmt::format("'{}': its mesh {} could not be loaded: {}", name, renderer->Mesh.ToString(), manager->GetAssetError(renderer->Mesh)));
				return std::nullopt;
			}
			glm::vec3 luminance(0.0f);
			if (std::optional<EditorCommandResult> failure = FindPanelEmission(*manager, *renderer, *mesh, name, luminance))
				return failure;
			if (MaxChannel(luminance) <= 0.0f)
				return std::nullopt; // A material is still loading

			// The face, judged in the world: the mesh's local extents times the panel's world scale per axis (its world matrix's
			// column lengths), so a unit cube scaled to a panel is a panel.
			const AABB& bounds = mesh->GetBounds();
			if (!bounds.IsValid())
				return EditorCommandResult::Fail(fmt::format("'{}': its mesh has no bounds (no vertices)", name));
			const glm::mat3 world(scene->GetWorldTransform(panel));
			const glm::vec3 scale(glm::length(world[0]), glm::length(world[1]), glm::length(world[2]));
			const glm::vec3 localSize = bounds.Max - bounds.Min;
			const glm::vec3 worldSize = localSize * scale;
			for (int axis = 0; axis < 3; axis++)
			{
				if (!std::isfinite(worldSize[axis]) || !(scale[axis] > 0.0f))
					return EditorCommandResult::Fail(fmt::format("'{}' has a zero or infinite scale: it has no face to light from", name));
			}
			int axis = request.Axis;
			float sign = request.Sign;
			if (axis < 0)
			{
				std::array<int, 3> order = { 0, 1, 2 };
				std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return worldSize[a] < worldSize[b]; });
				axis = order[0];
				if (!(worldSize[axis] < 0.5f * worldSize[order[1]]))
				{
					return EditorCommandResult::InvalidParameters(fmt::format("'{}' is not a thin panel ({:.3g} x {:.3g} x {:.3g} m: no side under half "
						"of the next): pass side", name, worldSize.x, worldSize.y, worldSize.z));
				}
				// A ceiling panel shines down: of the axis' two faces the one whose outward normal points more downward, when the
				// axis is within 45 degrees of vertical. A wall panel has no "down".
				const glm::vec3 direction = world[axis] / scale[axis];
				if (std::abs(direction.y) < std::cos(glm::radians(45.0f)))
					return EditorCommandResult::InvalidParameters(fmt::format("'{}' is a panel standing more upright than 45 degrees, so the panel is "
						"symmetric: pass side (which face emits)", name));
				sign = direction.y > 0.0f ? -1.0f : 1.0f;
			}
			// X along the face's longer side in the world, Y the other.
			const int first = (axis + 1) % 3;
			const int second = (axis + 2) % 3;
			const int widthAxis = worldSize[first] >= worldSize[second] ? first : second;
			const int heightAxis = widthAxis == first ? second : first;
			const float width = localSize[widthAxis];
			const float height = localSize[heightAxis];
			// The light's Width and Height are the mesh's, before the scale the child inherits: they must lie in the component's
			// range, and the face in the world must be large enough to be drawn.
			const bool localFits = width >= RectLightComponent::c_MinSize && height >= RectLightComponent::c_MinSize
				&& width <= RectLightComponent::c_MaxSize && height <= RectLightComponent::c_MaxSize;
			if (!localFits || width * scale[widthAxis] < RectLightComponent::c_MinSize || height * scale[heightAxis] < RectLightComponent::c_MinSize)
			{
				return EditorCommandResult::Fail(fmt::format("'{}': its {} face ({:.4g} x {:.4g} in the mesh, {:.4g} x {:.4g} m in the world) is outside a "
					"Rect Light's sizes ({} m to {} before the scale, at least {} m in the world)", name, GetSideName(axis, sign), width, height,
					width * scale[widthAxis], height * scale[heightAxis], RectLightComponent::c_MinSize, RectLightComponent::c_MaxSize,
					RectLightComponent::c_MinSize));
			}
			glm::vec3 faceCenter = (bounds.Min + bounds.Max) * 0.5f;
			faceCenter[axis] = sign > 0.0f ? bounds.Max[axis] : bounds.Min[axis];

			// A Rect Light child already on that face (its center on the face's plane, within the offsets' range) is that light.
			for (const Entity child : panel.GetChildren())
			{
				if (!child.HasComponent<RectLightComponent>())
					continue;
				const glm::vec3& at = child.GetComponent<TransformComponent>().Translation;
				const float along = (at[axis] - faceCenter[axis]) * sign * scale[axis];
				const bool onFace = along >= -1.0e-4f && along <= c_MaxAreaLightOffset + 1.0e-4f
					&& std::abs(at[first] - faceCenter[first]) <= 0.5f * localSize[first] + 1.0e-4f
					&& std::abs(at[second] - faceCenter[second]) <= 0.5f * localSize[second] + 1.0e-4f;
				if (onFace)
					return EditorCommandResult::Fail(fmt::format("'{}' is already a light: {} lights its {} face", name, child.GetName(), GetSideName(axis, sign)));
			}

			// The light's axes in the panel's space: -Z the face's outward normal, X along its longer side.
			glm::vec3 normal(0.0f);
			normal[axis] = sign;
			glm::vec3 axisX(0.0f);
			axisX[widthAxis] = 1.0f;
			const glm::vec3 axisZ = -normal;
			const glm::vec3 axisY = glm::cross(axisZ, axisX);
			const glm::quat rotation = glm::normalize(glm::quat_cast(glm::mat3(axisX, axisY, axisZ)));
			const glm::vec3 translation = faceCenter + normal * (request.Offset / scale[axis]);

			RectLightComponent light;
			light.Intensity = MaxChannel(luminance);
			light.Color = luminance / light.Intensity;
			light.Units = AreaLightUnits::Nits;
			light.Width = width;
			light.Height = height;
			light.TwoSided = request.TwoSided;
			light.CastShadows = request.CastShadows;

			// A copy: creating the light's entity may move the names' storage.
			const std::string panelName = name;
			SceneEditTransaction transaction(*scene, fmt::format("Make {} an Area Light", SceneEdit::QuoteName(panelName)), {});
			transaction.Track(panel.GetUUID());
			Entity entity = scene->CreateChildEntity(panel, panelName + " Light");
			if (!entity)
				return RollBackEdit(transaction, fmt::format("The scene is full: it holds at most {} entities", Scene::c_MaxEntities), EditorCommandError::Failed);
			transaction.TrackCreated(entity.GetUUID());
			TransformComponent& transform = entity.GetComponent<TransformComponent>();
			transform.Translation = translation;
			transform.Rotation = rotation;
			entity.MarkModified<TransformComponent>();
			entity.AddComponent<RectLightComponent>(light);
			const bool tagged = !panel.HasComponent<LightSurfaceComponent>();
			if (tagged)
				panel.AddComponent<LightSurfaceComponent>();
			const float worldWidth = width * scale[widthAxis];
			const float worldHeight = height * scale[heightAxis];
			const float lumens = glm::pi<float>() * light.Intensity * worldWidth * worldHeight * (request.TwoSided ? 2.0f : 1.0f);
			return FinishEdit(context, transaction, { { "light", UUIDToJson(entity.GetUUID()) }, { "panel", UUIDToJson(panel.GetUUID()) },
				{ "side", GetSideName(axis, sign) }, { "size", { worldWidth, worldHeight } }, { "luminance", light.Intensity },
				{ "color", { light.Color.r, light.Color.g, light.Color.b } }, { "lumens", lumens }, { "tagged", tagged } });
		}

		std::optional<EditorCommandResult> PollExtract(EditorContext& context, ExtractState& state)
		{
			const Ref<Scene> scene = state.EditScene.lock();
			const Ref<AssetManagerBase> manager = state.Assets.lock();
			if (!scene || scene != context.GetEditScene() || !manager || manager.get() != context.GetAssetManager())
				return EditorCommandResult::Fail("The scene changed before the sun was found; nothing was changed");
			if (context.IsPlaying())
				return EditorCommandResult::Fail("Play started before the sun was found; nothing was changed (extract it again once stopped)");
			if (!state.ReadJob.IsComplete())
				return std::nullopt;
			if (!state.Searching)
			{
				if (!state.Result->Error.empty())
					return EditorCommandResult::Fail(state.Result->Error);
				state.Searching = true;
				state.FindJob = JobSystem::Submit([result = state.Result, path = state.MapPath]()
				{
					std::string error;
					const std::optional<HDRSun::Image> image = HDRSun::Decode(result->Bytes, &error);
					result->Bytes = {};
					if (!image)
					{
						result->Error = fmt::format("'{}' does not decode: {}", path, error);
						return;
					}
					result->Sun = HDRSun::Find(image->GetPixels(), image->Width, image->Height, &error);
					if (!result->Sun)
						result->Error = fmt::format("'{}' has no sun to extract: {}", path, error);
				}, JobPriority::Background);
				return std::nullopt;
			}
			if (!state.FindJob.IsComplete())
				return std::nullopt;
			if (!state.Result->Sun)
				return EditorCommandResult::Fail(state.Result->Error);
			std::string editable;
			if (!context.CheckSceneEditable(&editable))
				return EditorCommandResult::Fail(std::move(editable));
			const Entity sky = scene->GetEntityByUUID(state.Sky);
			if (!sky || !sky.HasComponent<SkyLightComponent>() || sky.GetComponent<SkyLightComponent>().EnvironmentMap != state.Map)
				return EditorCommandResult::Fail("The sky or its map changed before its sun was found; nothing was changed");
			if (state.Light.IsValid())
			{
				const Entity light = scene->GetEntityByUUID(state.Light);
				if (!light || !light.HasComponent<DirectionalLightComponent>())
					return EditorCommandResult::Fail("The light was deleted before the sun was found; nothing was changed");
			}
			return ApplyExtractedSun(context, state, *scene, sky.GetComponent<SkyLightComponent>(), *state.Result->Sun);
		}

		// lighting.keepHazeOut, once the probes are known: Room on, in one undo step (none when all have it).
		EditorCommandResult KeepHazeOut(EditorContext& context, std::vector<Entity> probes)
		{
			Scene& scene = *context.GetEditScene();
			// An entity of a cell that streamed out meanwhile is none.
			std::erase_if(probes, [](Entity probe) { return !probe || probe.GetComponent<ReflectionProbeComponent>().Room; });
			nlohmann::json changed = nlohmann::json::array();
			for (const Entity probe : probes)
				changed.push_back(UUIDToJson(probe.GetUUID()));
			const RoomHaze::OutdoorAir air = RoomHaze::FindOutdoorAir(scene);
			nlohmann::json value = { { "entities", std::move(changed) }, { "outdoorAir", { { "haze", air.Haze }, { "fog", air.Fog } } } };
			if (probes.empty())
				return EditorCommandResult::Ok(std::move(value));
			SceneEditTransaction transaction(scene, probes.size() == 1 ? fmt::format("Keep Haze Out of {}", SceneEdit::QuoteName(probes.front().GetName()))
				: fmt::format("Keep Haze Out of {} Rooms", probes.size()), {});
			for (Entity probe : probes)
			{
				transaction.Track(probe.GetUUID());
				probe.GetComponent<ReflectionProbeComponent>().Room = true;
				probe.MarkModified<ReflectionProbeComponent>();
			}
			return FinishEdit(context, transaction, std::move(value));
		}

	}

	void RegisterLightingCommands(EditorCommandRegistry& registry)
	{
		registry.Register(MayDefer({ "lighting.bakeProbes",
			"Bakes reflection probes: renders what each one sees from where it stands now (the edited scene as it is: lights, sky, fog and "
			"the probes' current captures, its own included, so every further bake adds a bounce) into a new equirectangular HDR texture, "
			"Assets/Lighting/<scene>/<probe id>.hdr (' (n)' added when the name is taken), and sets the probe's Capture to it. A probe with "
			"Room and BoxProjection on also gets its room's light by place, <probe id> light.hdr, set as its RoomLight: each wall is lit for "
			"where it stands instead of every wall like the room's middle; bake again after moving or resizing the box. No file "
			"goes away with a bake: the saved scene names the earlier ones, so leaving without saving keeps it whole. Once the scene is "
			"saved, files that bakes made for a probe and nothing uses any more go to the trash, and undoing past that save brings them "
			"back; any other texture Capture or RoomLight named stays. One undo step for the captures. "
			"With untilSettled it bakes again and again, each bake showing the probes with the captures "
			"of the bake before (black for the first), until no probe's capture changes by 1% or more from the bake before (each part of "
			"the picture compared with its own brightness; at least two bakes, at most twelve; a fitted room settles in three to eight, paler ones later), so "
			"the light settles from below whatever the probes showed before. Only the last bake's captures are written into the project, in "
			"one undo step; the earlier ones stay in memory, so a bake that fails or is cancelled changes nothing. Use it after Fit to Room "
			"(lighting.fitProbe). Answers once the textures are imported (a few frames a bake; the editor keeps running). Needs a GPU; "
			"refused while playing (it renders and writes from the edited scene) and for a probe a running bake holds. Returns {directory, "
			"probes: [{entity, name, capture, path, roomLight (null, or {asset, path}), complete (false when something it sees was still loading after two minutes), previous "
			"(the capture before, or null), previousBaked (whether an earlier bake made that one: it then goes to the trash with the save "
			"after which nothing uses it), previousRoomLight and previousRoomLightBaked (the same for the "
			"RoomLight before: a bake with Room or BoxProjection off clears RoomLight)}]}, with untilSettled also bakes (how many), settled (false: twelve bakes still changed "
			"the captures, with a warning) and changes (from the second bake on, the largest change of a capture from the bake before, "
			"0.01 being 1%).",
			ObjectSchema({ { "entities", EntityArraySchema("Probes to bake (entities with a ReflectionProbe component); default: every active "
				"probe of the scene") },
				{ "untilSettled", BoolSchema("Bake until the captures settle (default false: one bake)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				std::string error;
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				if (context.IsPlaying())
					return EditorCommandResult::Fail("Stop playing first: lighting.bakeProbes renders and writes from the edited scene");
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				const Ref<Scene>& scene = context.GetEditScene();
				CommandArguments arguments(parameters);
				const bool untilSettled = arguments.GetBool("untilSettled", false);
				std::vector<Entity> entities;
				if (arguments.Has("entities"))
				{
					// A probe named twice is baked once (twice would import its capture twice, and nothing would use the first copy).
					std::unordered_set<UUID> named;
					for (const Entity entity : arguments.GetEntities(*scene, "entities"))
					{
						if (arguments.IsValid() && !entity.HasComponent<ReflectionProbeComponent>())
							arguments.SetError(fmt::format("Parameter 'entities': '{}' has no ReflectionProbe component", entity.GetName()));
						if (named.insert(entity.GetUUID()).second)
							entities.push_back(entity);
					}
				}
				else
				{
					for (auto [handle, probe, world] : scene->GetRegistry().view<ReflectionProbeComponent, WorldTransformComponent>().each())
					{
						if (world.ActiveInHierarchy)
							entities.push_back(Entity(handle, scene.get()));
					}
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				if (entities.empty())
					return EditorCommandResult::Fail("The scene has no active reflection probe (add a ReflectionProbe component where a viewer stands)");
				if (!Renderer::IsInitialized())
					return EditorCommandResult::Fail("lighting.bakeProbes needs a GPU: the renderer is not running");
				if (std::optional<std::string> conflict = FindBakeConflict(entities))
					return EditorCommandResult::Fail(std::move(*conflict));

				Ref<BakeSession> session = CreateBakeSession(context, scene, entities, untilSettled);
				// The poll owns the session: the bake's renderer and staging files go with it, whatever ends it.
				return EditorCommandResult::Defer([session](EditorContext& pollContext) -> std::optional<EditorCommandResult>
				{
					return PollBakeSession(pollContext, *session);
				});
			} }));

		registry.Register({ "lighting.fitProbe",
			"Fit to Room: fits a reflection probe's box to the closed room it stands in, so the room is lit by the probe and not the sky. Rays "
			"from the probe along its box's axes and tilted toward each face's edges find the walls, the floor and the ceiling (the surface most "
			"rays of a face meet: a window, a doorway or furniture takes only a few); a ray back from beyond each hit measures the wall's "
			"thickness (at most 1 m; 0.2 m assumed when only other things are met; none for a plane or a one-sided mesh). Each face goes to "
			"its wall's far side, a margin short of it (the bottom face to the floor slab's underside, the top face to the ceiling's top), so "
			"what stands in a wall's thickness (a door, a doorway's jambs) takes the room's light and two rooms fitted through a doorway "
			"overlap; a face whose wall has no far side lies the blend beyond it. The probe moves to the box's center (keeping its "
			"rotation), BlendDistance becomes 80% of half the thinnest of the walls, the floor slab and the ceiling (at least 0.01 m), so the "
			"room's surfaces keep the probe's full weight, and BoxProjection and Room (no outdoor haze and fog inside the box) turn on. One undo "
			"step. Bake it afterwards "
			"(lighting.bakeProbes {entities, untilSettled: true}). Fails, "
			"changing nothing, when a face finds nothing within 50 m (not a closed room) or only surfaces sloped 26 to 60 degrees from it "
			"(a pitched roof: size such a box by hand), when the probe stands inside a solid or within 5 cm of a surface, or while a mesh "
			"around it is still loading; refused while playing. Returns {entity, center, extents (the component's, before the "
			"entity's scale), blendDistance, room (true), faces: [{face (+X, -X, +Y, -Y, +Z, -Z of the probe's axes), distance (meters from where the probe "
			"stood to the surface), thickness, rays}]}.",
			ObjectSchema({ { "entity", EntitySchema("The probe: an entity with a ReflectionProbe component, standing in the room") } }, { "entity" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				if (context.IsPlaying())
					return EditorCommandResult::Fail("Stop playing first: lighting.fitProbe changes the edited scene");
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				const Ref<Scene>& scene = context.GetEditScene();
				CommandArguments arguments(parameters);
				Entity probe = arguments.GetEntity(*scene, "entity");
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!probe.HasComponent<ReflectionProbeComponent>())
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'entity': '{}' has no ReflectionProbe component", probe.GetName()));
				const RoomFit::FitResult fit = RoomFit::FitProbe(*scene, probe);
				if (!fit.Box)
					return EditorCommandResult::Fail(fit.Error);
				SceneEditTransaction transaction(*scene, fmt::format("Fit {} to Room", SceneEdit::QuoteName(probe.GetName())), {});
				transaction.Track(probe.GetUUID());
				ApplyRoomFit(*scene, probe, *fit.Box);
				return FinishEdit(context, transaction, DescribeRoomFit(probe, *fit.Box));
			} });

		registry.Register(MayDefer({ "lighting.addRoomProbe",
			"Adds a Room Probe: a reflection probe at `position` (a point in the room's open space; the editor's Create menu puts it a meter "
			"off the surface under the mouse in the Scene view, else a meter above the 3D cursor, else a meter off the surface the view "
			"looks at), fitted to the room it stands in (lighting.fitProbe) in one undo step with its "
			"creation, then baked until settled (lighting.bakeProbes {untilSettled: true}, one more undo step) unless bake is false. Fails, "
			"creating nothing, where Fit to Room fails (not a closed room); refused while playing; baking needs a project and a GPU (checked "
			"before anything is made). A bake that fails leaves the fitted probe. Returns {entity, fit (as lighting.fitProbe's), bake (as "
			"lighting.bakeProbes's, or null)}.",
			ObjectSchema({ { "position", Vec3Schema("Where the probe stands, in the world [x, y, z]: inside the room, clear of its surfaces") },
				{ "name", StringSchema("The entity's name (default 'Room Probe', numbered as copies are when the scene has one: 'Room Probe (1)')") },
				{ "bake", BoolSchema("Bake it until settled once fitted (default true)") } }, { "position" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				if (context.IsPlaying())
					return EditorCommandResult::Fail("Stop playing first: lighting.addRoomProbe changes the edited scene");
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				const Ref<Scene>& scene = context.GetEditScene();
				CommandArguments arguments(parameters);
				const bool named = parameters.contains("name");
				const std::string name = arguments.GetString("name", "Room Probe");
				const bool bake = arguments.GetBool("bake", true);
				const auto positionIt = parameters.find("position");
				const std::optional<glm::vec3> position = positionIt != parameters.end() ? ReadVec3(*positionIt) : std::nullopt;
				if (arguments.IsValid() && !position)
					arguments.SetError("Parameter 'position': an array of three finite numbers [x, y, z]");
				if (!arguments.IsValid())
					return arguments.Fail();
				if (bake && !context.GetAssetManager())
					return EditorCommandResult::Fail("No project is open to bake into (project.open or project.create; or pass bake: false)");
				if (bake && !Renderer::IsInitialized())
					return EditorCommandResult::Fail("Baking needs a GPU: the renderer is not running (pass bake: false to only fit the probe)");

				SceneEditTransaction transaction(*scene, fmt::format("Create {}", SceneEdit::QuoteName(name)), {});
				Entity probe = scene->CreateEntity(name);
				if (!probe)
					return RollBackEdit(transaction, fmt::format("The scene is full: it holds at most {} entities", Scene::c_MaxEntities), EditorCommandError::Failed);
				transaction.TrackCreated(probe.GetUUID());
				// Rooms of their own names: a hint that lists them (RoomHaze::Describe) then says which it means.
				if (!named)
					SceneEdit::MakeNameUnique(*scene, probe);
				probe.GetComponent<TransformComponent>().Translation = *position;
				probe.MarkModified<TransformComponent>();
				probe.AddComponent<ReflectionProbeComponent>();
				const RoomFit::FitResult fit = RoomFit::FitProbe(*scene, probe);
				if (!fit.Box)
				{
					// The probe is not made: say where it was tried and what decides the place.
					return RollBackEdit(transaction, fmt::format("No Room Probe was made at ({:.2f}, {:.2f}, {:.2f}): {}. Put the 3D cursor on the "
						"room's floor (Shift+right-click), or point the mouse at the floor in the Scene view, and add the Room Probe again", position->x,
						position->y, position->z, fit.Error), EditorCommandError::Failed);
				}
				ApplyRoomFit(*scene, probe, *fit.Box);
				const UUID id = probe.GetUUID();
				nlohmann::json described = DescribeRoomFit(probe, *fit.Box);
				EditorCommandResult created = FinishEdit(context, transaction, nlohmann::json { { "entity", UUIDToJson(id) } });
				if (!created.Success)
					return created;
				nlohmann::json value = { { "entity", UUIDToJson(id) }, { "fit", std::move(described) }, { "bake", nullptr } };
				if (!bake)
					return EditorCommandResult::Ok(std::move(value));
				Ref<BakeSession> session = CreateBakeSession(context, scene, { scene->GetEntityByUUID(id) }, true);
				return EditorCommandResult::Defer([session, value](EditorContext& pollContext) -> std::optional<EditorCommandResult>
				{
					std::optional<EditorCommandResult> result = PollBakeSession(pollContext, *session);
					if (!result)
						return std::nullopt;
					if (!result->Success)
					{
						result->Error = fmt::format("The Room Probe was made and fitted, but its bake failed: {}", result->Error);
						return result;
					}
					nlohmann::json done = value;
					done["bake"] = std::move(result->Value);
					return EditorCommandResult::Ok(std::move(done));
				});
			} }));

		registry.Register(MayDefer({ "lighting.keepHazeOut",
			"Keep It Out: turns on Room for reflection probes, which keeps the outdoor haze (the sky light's Aerial Perspective) and the Height "
			"Fog out of their boxes, so a closed room is as clear as its own air while the view through its windows stays hazy. Without "
			"entities: every active probe with Room off whose box is a closed room, judged by rays to its walls, floor and ceiling (the rooms "
			"the Problems panel names; probes outdoors, in courtyards and porches are left alone). With entities: those probes, whatever they "
			"stand in. One undo step; no step when nothing changes. Rooms made by lighting.fitProbe and lighting.addRoomProbe have it already. "
			"A capture baked before still holds the haze's light: bake them again (lighting.bakeProbes {entities, untilSettled: true}). Fails "
			"while a mesh around a probe it judges is still loading, or when the scene is edited while it looks; refused while playing. Judging takes a "
			"few frames, given entities none; editor.batch refuses it as every command that may (there set Room with component.set). Returns {entities: [the probes changed], "
			"outdoorAir: {haze, fog} (what the scene has to keep out)}.",
			ObjectSchema({ { "entities", EntityArraySchema("The probes: entities with a ReflectionProbe component (default: every closed room with Room off)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				if (context.IsPlaying())
					return EditorCommandResult::Fail("Stop playing first: lighting.keepHazeOut changes the edited scene");
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				const Ref<Scene>& scene = context.GetEditScene();
				CommandArguments arguments(parameters);
				const bool given = parameters.contains("entities");
				std::vector<Entity> probes;
				for (const Entity probe : given ? arguments.GetEntities(*scene, "entities") : std::vector<Entity>())
				{
					// Each once, however often it is named.
					if (std::find(probes.begin(), probes.end(), probe) == probes.end())
						probes.push_back(probe);
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				for (const Entity probe : probes)
				{
					if (!probe.HasComponent<ReflectionProbeComponent>())
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'entities': '{}' has no ReflectionProbe component", probe.GetName()));
				}
				if (given)
					return KeepHazeOut(context, probes);

				scene->UpdateWorldTransforms();
				struct Looking
				{
					std::weak_ptr<Scene> EditScene; // Never what keeps a replaced scene alive (Scene::ReleaseInBackground)
					uint64_t Records;               // With the position what tells an edit, an undo and a redo, and not a save (GetVersion does)
					size_t Position;
					RoomHaze::Search Search;
				};
				const UndoStack& steps = context.GetUndoStack();
				const Ref<Looking> looking(new Looking { scene, steps.GetRecordCount(), steps.GetPosition(), RoomHaze::Search(*scene) });
				return EditorCommandResult::Defer([looking](EditorContext& pollContext) -> std::optional<EditorCommandResult>
				{
					std::string readOnly;
					if (!pollContext.CheckSceneEditable(&readOnly))
						return EditorCommandResult::Fail(std::move(readOnly));
					const Ref<Scene> scene = looking->EditScene.lock();
					const UndoStack& steps = pollContext.GetUndoStack();
					if (!scene || pollContext.IsPlaying() || pollContext.GetEditScene() != scene || steps.GetRecordCount() != looking->Records
						|| steps.GetPosition() != looking->Position)
						return EditorCommandResult::Fail("The scene changed while lighting.keepHazeOut looked for its closed rooms: run it again");
					if (!looking->Search.Update(*scene))
						return std::nullopt;
					if (looking->Search.IsUndecided())
						return EditorCommandResult::Fail("A mesh around a probe is still loading: try again once it loaded (editor.wait), or pass entities");
					std::vector<Entity> rooms;
					for (const UUID id : looking->Search.GetRooms())
						rooms.push_back(scene->GetEntityByUUID(id));
					return KeepHazeOut(pollContext, std::move(rooms));
				});
			} }));

		registry.Register({ "lighting.applySkyPreset",
			"Lights the scene with a sun and sky preset: Clear (the physical atmosphere, a 120,000 lux sun 40 degrees up: sunny, deep blue "
			"shadows), Hazy (thicker air, a paler sky and softer contrast), Overcast (an even gray sky of about 7,700 lux and a faint, very soft "
			"sun) or GoldenHour (the sun 6 degrees up, warm light and long shadows). Writes the sky light's source and settings and the "
			"directional light's rotation, intensity, color and shadow softness; keeps the light's azimuth unless sunAzimuth is given. A real "
			"sun clips to white under the active Post Process's manual exposure, so that turns automatic (Exposure compensation 0), and its "
			"AutoExposureMaxEV is raised to 16 when below 15. Creates 'Sky' or 'Sun' when the scene has none. One undo step; while playing it "
			"changes the running copy (warning). Returns {preset, changed, sky, light, createdSky, createdLight, sunDirection (toward the sun), "
			"sunIntensity (lux above the air), groundIlluminance (lux on a surface facing the sun at the ground), postProcess (the entity whose "
			"exposure was changed, or null), autoExposureTurnedOn (its manual exposure became automatic)}.",
			ObjectSchema({ { "preset", { { "type", "string" }, { "enum", { "Clear", "Hazy", "Overcast", "GoldenHour" } },
					{ "description", "The preset" } } },
				{ "sky", EntitySchema("The entity with the SkyLight to write; default: the scene's first active sky light, or a new 'Sky'") },
				{ "light", EntitySchema("The entity with the DirectionalLight to write; default: the brightest active one, or a new 'Sun'") },
				{ "sunElevation", { { "type", "number" }, { "minimum", -10.0 }, { "maximum", 90.0 },
					{ "description", "Degrees above the horizon (default: the preset's)" } } },
				{ "sunAzimuth", { { "type", "number" }, { "minimum", -360.0 }, { "maximum", 360.0 },
					{ "description", "Degrees from +X toward +Z of the direction toward the sun (default: the light's own, or 20)" } } } },
				{ "preset" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				return ApplySkyPreset(context, parameters);
			} });

		registry.Register(MayDefer({ "lighting.extractSun",
			"Makes the scene's directional light the sun of its sky's environment map: finds the map's sun in its source file (the "
			"brightest texel and the texels around it at least 4 times as bright as the sky there, at most 3 degrees across) and writes "
			"the light's rotation (pointing away from the sun as the sky shows it, the sky's Rotation applied), Color (the sun's color, "
			"its largest channel 1) and Intensity (the sun's illuminance in lux, times the sky's Intensity). The light is `light`, else "
			"the brightest active directional light, else a new entity 'Sun'. One undo step (none when the light already is that sun). Run asset.setImportSettings "
			"{\"RemoveSun\": true} on the map afterwards so the sun does not light the scene twice (the Sky section's Extract Sun does "
			"both). Reads the file in the background and answers in a few frames; refused while playing. Returns {light, created, changed, map, "
			"direction (toward the sun), color, intensity, illuminance (the sun's luminance per unit of the sky's Intensity), "
			"angularDiameter (degrees), texels, clipped (the file clipped the sun: its light is a lower bound, and warning says so)}.",
			ObjectSchema({ { "sky", EntitySchema("The entity with the SkyLight whose environment map holds the sun; default: the scene's "
					"first active sky light") },
				{ "light", EntitySchema("The entity with a DirectionalLight to write; default: the brightest active one, or a new 'Sun'") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				std::string error;
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				if (context.IsPlaying())
					return EditorCommandResult::Fail("Stop playing first: lighting.extractSun writes the edited scene's light");
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				const Ref<Scene>& scene = context.GetEditScene();
				CommandArguments arguments(parameters);
				Entity sky = arguments.FindEntity(*scene, "sky");
				Entity light = arguments.FindEntity(*scene, "light");
				if (!arguments.IsValid())
					return arguments.Fail();
				if (sky && !sky.HasComponent<SkyLightComponent>())
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'sky': '{}' has no SkyLight component", sky.GetName()));
				if (light && !light.HasComponent<DirectionalLightComponent>())
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'light': '{}' has no DirectionalLight component", light.GetName()));
				if (!sky)
				{
					for (auto [handle, component, world] : scene->GetRegistry().view<SkyLightComponent, WorldTransformComponent>().each())
					{
						if (world.ActiveInHierarchy)
						{
							sky = Entity(handle, scene.get());
							break;
						}
					}
					if (!sky)
						return EditorCommandResult::Fail("The scene has no active sky light (add a SkyLight with an environment map)");
				}
				const SkyLightComponent& skyLight = sky.GetComponent<SkyLightComponent>();
				if (skyLight.Source != SkyLightSource::EnvironmentMap)
					return EditorCommandResult::Fail(fmt::format("'{}' is a {} sky: only an environment map holds a sun to extract (the procedural "
						"sky and the atmosphere follow the directional light)", sky.GetName(), skyLight.Source == SkyLightSource::Procedural ? "procedural" : "atmosphere"));
				const std::optional<AssetMetadata> metadata = assets->GetMetadata(skyLight.EnvironmentMap);
				const std::filesystem::path source = assets->GetAbsolutePath(skyLight.EnvironmentMap);
				if (!metadata || metadata->Type != AssetType::Texture || metadata->Parent.IsValid() || source.empty())
					return EditorCommandResult::Fail(fmt::format("'{}' has no environment map of the project to read", sky.GetName()));
				if (!light)
					light = FindSceneSun(*scene);

				Ref<ExtractState> state = CreateRef<ExtractState>();
				state->EditScene = scene;
				state->Assets = assets->weak_from_this();
				state->Sky = sky.GetUUID();
				state->Light = light ? light.GetUUID() : UUID::Null();
				state->Map = skyLight.EnvironmentMap;
				state->MapPath = metadata->Path;
				state->FlipVertically = TextureImportSettings::FromJson(assets->GetImportSettings(skyLight.EnvironmentMap)).FlipVertically;
				state->ReadJob = JobSystem::SubmitIO([result = state->Result, source, path = metadata->Path]()
				{
					std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(source);
					if (bytes)
						result->Bytes = std::move(*bytes);
					else
						result->Error = fmt::format("'{}' could not be read", path);
				});
				return EditorCommandResult::Defer([state](EditorContext& pollContext) -> std::optional<EditorCommandResult>
				{
					return PollExtract(pollContext, *state);
				});
			} }));

		registry.Register(MayDefer({ "lighting.makeAreaLight",
			"Makes an emissive panel a real light: adds a child Rect Light on the panel's emitting face with the panel's luminance and size "
			"(Units Nits), and tags the panel Light Surface so its emission is not counted twice (screen-space reflections, probe captures and "
			"the light's own shadows leave it out). Use it on any thin emissive mesh (ceiling panels, signs, screens); the panel keeps its "
			"look. `side` auto takes the thinnest axis of the mesh's bounds times the panel's world scale when it is under half of the next, "
			"and of its two faces the lower one when that axis is within 45 degrees of vertical (a ceiling panel); pass side for wall panels. "
			"Waits while the mesh or material loads; fails, changing nothing, on an entity without a mesh, a material that emits nothing, a "
			"face that already has a Rect Light child, or while playing. One undo step removes the light and the tag. Returns {light, panel, "
			"side, size (meters in the world), luminance (nits), color, lumens (pi x luminance x area, twice for two-sided), tagged (the tag "
			"was added)}.",
			ObjectSchema({ { "entity", EntitySchema("The emissive panel: an entity with a MeshRenderer") },
				{ "side", { { "type", "string" }, { "enum", c_AreaLightSides }, { "description", "Which face of the mesh's local axes emits; default auto" } } },
				{ "twoSided", BoolSchema("The light emits from both faces (default false)") },
				{ "castShadows", BoolSchema("The light casts soft shadows (default true)") },
				{ "offset", { { "type", "number" }, { "minimum", 0.0 }, { "maximum", c_MaxAreaLightOffset },
					{ "description", "Meters in front of the face, along its outward normal (default 0.001): keeps the light off the panel's own surface" } } } },
				{ "entity" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				if (context.IsPlaying())
					return EditorCommandResult::Fail("Stop playing first: lighting.makeAreaLight changes the edited scene");
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				const Ref<Scene>& scene = context.GetEditScene();
				CommandArguments arguments(parameters);
				Entity panel = arguments.GetEntity(*scene, "entity");
				const std::string side = arguments.GetString("side", "auto");
				const bool twoSided = arguments.GetBool("twoSided", false);
				const bool castShadows = arguments.GetBool("castShadows", true);
				float offset = 0.001f;
				if (const auto value = parameters.find("offset"); value != parameters.end())
				{
					if (!value->is_number() || !std::isfinite(value->get<double>()) || value->get<double>() < 0.0 || value->get<double>() > c_MaxAreaLightOffset)
						arguments.SetError(fmt::format("Parameter 'offset': a number of meters from 0 to {}", c_MaxAreaLightOffset));
					else
						offset = static_cast<float>(value->get<double>());
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				const auto sideIt = std::find(c_AreaLightSides.begin(), c_AreaLightSides.end(), side);
				if (sideIt == c_AreaLightSides.end())
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'side': '{}' is none of auto, +X, -X, +Y, -Y, +Z, -Z", side));
				if (!panel.HasComponent<MeshRendererComponent>() || !panel.GetComponent<MeshRendererComponent>().Mesh.IsValid())
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'entity': '{}' has no Mesh Renderer with a mesh", panel.GetName()));

				AreaLightRequest request;
				request.EditScene = scene;
				request.Panel = panel.GetUUID();
				const int index = static_cast<int>(sideIt - c_AreaLightSides.begin());
				request.Axis = index == 0 ? -1 : (index - 1) / 2;
				request.Sign = index % 2 == 1 ? 1.0f : -1.0f;
				request.TwoSided = twoSided;
				request.CastShadows = castShadows;
				request.Offset = offset;
				if (std::optional<EditorCommandResult> result = PollMakeAreaLight(context, request))
					return std::move(*result);
				return EditorCommandResult::Defer([request](EditorContext& pollContext) -> std::optional<EditorCommandResult>
				{
					return PollMakeAreaLight(pollContext, request);
				});
			} }));
	}

}
