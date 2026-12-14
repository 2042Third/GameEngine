#include "Editor/AssetFileAction.h"
#include "Editor/CommandUtils.h"
#include "Editor/DocumentSaver.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/ParticleSystemEdit.h"
#include "Editor/SceneEdit.h"
#include "Editor/VFXPreview.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/Property.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/VFX/ParticleModules.h>
#include <Strata/VFX/ParticleWorld.h>
#include <Strata/VFX/VFXComponents.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The vfx.* commands that make and change particle effects (".stparticles"): documents saved in the background through the
// DocumentSaver (ParticleSystemEdit), one undo step each, never marking the scene unsaved.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		// A new effect document being written (vfx.create, vfx.addPreset): the saver's completion sets it.
		struct CreateState
		{
			AssetHandle Asset = UUID::Null();
			std::string Path; // Reserved for it, relative to the asset directory
			bool Finished = false;
			bool Written = false;
			std::string Error;
		};

		// Reserves `path` for a new effect, whose document SubmitCreate hands to the saver: null with the reason when the path is
		// taken.
		Ref<CreateState> ReserveCreate(EditorAssetManager& assets, const std::string& path, std::string* outError)
		{
			const AssetHandle handle = assets.ReserveNativeAsset(path, UUID::Null(), outError);
			if (!handle.IsValid())
				return nullptr;
			const Ref<CreateState> state = CreateRef<CreateState>();
			state->Asset = handle;
			state->Path = assets.GetReservedPath(handle);
			return state;
		}

		// Hands a reserved effect's document to the DocumentSaver, which writes it in the background and never over a file;
		// false with the reason (the reservation released) when the saver refuses.
		bool SubmitCreate(EditorContext& context, EditorAssetManager& assets, const Ref<CreateState>& state, std::string document, std::string* outError)
		{
			DocumentSaveRequest request;
			DocumentSaveItem& item = request.Items.emplace_back();
			item.Asset = state->Asset;
			item.NewPath = state->Path;
			item.Document = std::move(document);
			request.Label = state->Path;
			request.Kind = DocumentSaveKind::AssetEdit;
			std::string error;
			const uint64_t save = context.GetDocumentSaver().Submit(std::move(request), [state](const DocumentSaveStatus& status)
			{
				state->Finished = true;
				state->Written = status.State == DocumentSaveState::Done;
				state->Error = status.Error;
			}, &error);
			if (save == 0)
			{
				assets.ReleaseNativeAssetReservation(state->Asset);
				if (outError)
					*outError = fmt::format("'{}' cannot be saved: {}", state->Path, error);
				return false;
			}
			return true;
		}

		// Reserves `path` for a new effect and hands its document to the saver: null with the reason when the path is taken or
		// the saver refuses.
		Ref<CreateState> BeginCreate(EditorContext& context, EditorAssetManager& assets, const std::string& path, std::string document, std::string* outError)
		{
			const Ref<CreateState> state = ReserveCreate(assets, path, outError);
			if (!state || !SubmitCreate(context, assets, state, std::move(document), outError))
				return nullptr;
			return state;
		}

		// A file a preset copy brought into the project (a flipbook) and where it went.
		struct CopiedFile
		{
			AssetHandle Asset = UUID::Null();
			std::string Path;
		};

		// The undo step of what a preset copy brought (the folders its import created, the flipbooks, and the effect when given):
		// one step, whose undo moves them all to the trash (the effect first) and removes the folders that are empty then, and
		// whose redo brings them back with their handles. Its serial, 0 when there was nothing to record.
		uint64_t RecordCreated(EditorContext& context, EditorAssetManager& assets, std::string name, const std::vector<std::string>& folders,
			const std::vector<CopiedFile>& copied, const CreateState* effect)
		{
			if (copied.empty() && folders.empty())
			{
				if (!effect)
					return 0;
				context.GetUndoStack().Record(CreateScope<AssetCreateAction>(assets, std::move(name), effect->Asset, effect->Path));
				return context.GetUndoStack().GetLastRecordedSerial();
			}
			Scope<EditorActionGroup> step = CreateScope<EditorActionGroup>(name);
			for (const std::string& folder : folders)
				step->Add(CreateScope<AssetFolderCreateAction>(assets, folder, true));
			for (const CopiedFile& file : copied)
				step->Add(CreateScope<AssetCreateAction>(assets, fmt::format("Create {}", file.Path), file.Asset, file.Path));
			if (effect)
				step->Add(CreateScope<AssetCreateAction>(assets, fmt::format("Create {}", effect->Path), effect->Asset, effect->Path));
			context.GetUndoStack().Record(std::move(step));
			return context.GetUndoStack().GetLastRecordedSerial();
		}

		// A create's outcome once its document is written: nullopt while it is not, a failure, or Ok (null) with its undo step
		// recorded: the effect's (AssetCreateAction).
		std::optional<EditorCommandResult> FinishCreate(EditorContext& context, const CreateState& state)
		{
			if (!state.Finished)
				return std::nullopt;
			if (!state.Written)
				return EditorCommandResult::Fail(fmt::format("'{}' could not be written: {}", state.Path, state.Error));
			// The project was closed (or another opened) since: its history is gone, so no step is recorded.
			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets || !assets->GetMetadata(state.Asset))
				return EditorCommandResult::Fail(fmt::format("The project was closed after '{}' was written", state.Path), EditorCommandError::Cancelled);
			RecordCreated(context, *assets, fmt::format("Create {}", state.Path), {}, {}, &state);
			return EditorCommandResult::Ok();
		}

		// Where the flipbooks of presets go in a project, shared by every effect copied from a preset.
		constexpr std::string_view c_PresetFlipbookDirectory = "Effects/Flipbooks";

		// An import of preset flipbooks in flight (PresetCopy). The copies of vfx.create and vfx.addPreset share them: a copy
		// that needs a flipbook another one is importing waits for that import rather than importing it again (whose copy would
		// get a new handle, as the project has the preset's by then).
		struct FlipbookImport
		{
			std::weak_ptr<AssetManagerBase> Assets;
			std::vector<AssetHandle> Handles;
			Ref<ExternalImport> Import;
		};

		// The presets as read from the presets directory (the first command that asks for one reads its document and its
		// flipbooks' .meta files; later ones read memory), and the flipbook imports in flight. vfx.create and vfx.addPreset
		// share it. Main thread only.
		struct PresetState
		{
			struct Preset
			{
				nlohmann::json Content; // Canonical (MakePresetContent's)
				std::vector<ParticleSystemEdit::PresetFlipbook> Flipbooks;
			};

			std::filesystem::path Directory; // Whose presets Presets holds
			std::map<std::string, Preset, std::less<>> Presets;
			std::vector<Ref<FlipbookImport>> InFlight;

			// A preset (by its own name) of the context's presets directory: null with the reason when it does not read (not
			// kept, so that a repaired presets folder is read again).
			const Preset* Find(EditorContext& context, const std::string& name, std::string* outError)
			{
				const std::filesystem::path& directory = context.GetPresetsDirectory();
				if (directory != Directory)
				{
					Presets.clear();
					Directory = directory;
				}
				if (const auto found = Presets.find(name); found != Presets.end())
					return &found->second;
				std::optional<nlohmann::json> content = ParticleSystemEdit::MakePresetContent(directory, name, outError);
				if (!content)
					return nullptr;
				std::optional<std::vector<ParticleSystemEdit::PresetFlipbook>> flipbooks = ParticleSystemEdit::FindPresetFlipbooks(directory, *content, outError);
				if (!flipbooks)
					return nullptr;
				return &Presets.emplace(name, Preset { std::move(*content), std::move(*flipbooks) }).first->second;
			}

			// Drops the imports that finished, and those of other projects.
			void PruneImports()
			{
				std::erase_if(InFlight, [](const Ref<FlipbookImport>& import) { return import->Import->IsFinished() || import->Assets.expired(); });
			}
		};

		// A preset being copied into the project (vfx.create {preset}, vfx.addPreset): first the flipbooks it draws that the
		// project lacks, imported in the background with the presets' .meta files (so with the handles the preset references and
		// their import settings: the flipbook grid, usage and wrap), then its effect document, written by the DocumentSaver at a
		// path reserved at the start. The flipbooks and the effect are one undo step. Without a document it brings only the
		// flipbooks back for an effect the project holds (vfx.addPreset reusing it).
		struct PresetCopy
		{
			std::weak_ptr<AssetManagerBase> Assets;
			std::string Name;                          // The preset's, for the step's name
			std::string Document;                      // Empty: flipbooks only
			std::vector<AssetHandle> Flipbooks;        // Every texture the effect draws
			Ref<FlipbookImport> Import;                // The flipbooks this copy imports (null: none)
			std::vector<Ref<FlipbookImport>> Awaited;  // Other copies' imports of flipbooks it draws
			std::vector<CopiedFile> Copied;            // What its import brought, once done
			std::vector<std::string> Folders;          // The folders its import created that hold what it brought
			Ref<CreateState> Create;                   // The effect, reserved at the start (null: flipbooks only)
			bool Submitted = false;                    // Its document went to the saver
			uint64_t Step = 0;                         // The undo step it recorded (0: none)
		};

		// Whether the project holds every flipbook a preset draws.
		bool HasFlipbooks(const EditorAssetManager& assets, const PresetState::Preset& preset)
		{
			return std::all_of(preset.Flipbooks.begin(), preset.Flipbooks.end(), [&assets](const ParticleSystemEdit::PresetFlipbook& flipbook)
			{
				const std::optional<AssetMetadata> metadata = assets.GetMetadata(flipbook.Handle);
				return metadata && metadata->Type == AssetType::Texture;
			});
		}

		// Starts copying a preset to `path` (empty: only the flipbooks the project lacks): null with the reason when the path is
		// taken, a flipbook's handle is another kind of asset in the project or the import cannot start; nothing is left behind
		// then.
		Ref<PresetCopy> StartPresetCopy(EditorAssetManager& assets, PresetState& presets, const std::string& name, const PresetState::Preset& preset,
			const std::string& path, std::string* outError)
		{
			std::string error;
			Ref<PresetCopy> copy = CreateRef<PresetCopy>();
			if (!path.empty())
			{
				const std::optional<std::string> document = ParticleSystemEdit::BuildDocument(preset.Content, &error);
				if (!document)
				{
					if (outError)
						*outError = fmt::format("The preset does not bake: {}", error);
					return nullptr;
				}
				copy->Document = *document;
			}
			const std::weak_ptr<AssetManagerBase> manager = assets.weak_from_this();
			presets.PruneImports();
			copy->Assets = manager;
			copy->Name = name;
			std::vector<std::filesystem::path> files;
			std::vector<AssetHandle> handles;
			for (const ParticleSystemEdit::PresetFlipbook& flipbook : preset.Flipbooks)
			{
				copy->Flipbooks.push_back(flipbook.Handle);
				if (const std::optional<AssetMetadata> metadata = assets.GetMetadata(flipbook.Handle))
				{
					if (metadata->Type != AssetType::Texture)
					{
						if (outError)
							*outError = fmt::format("The preset's flipbook {} is a {} in this project ('{}'), not a texture", flipbook.Handle.ToString(),
								AssetTypeToString(metadata->Type), metadata->Path);
						return nullptr;
					}
					continue; // The project's copy of it
				}
				const auto importing = std::find_if(presets.InFlight.begin(), presets.InFlight.end(), [&flipbook, &manager](const Ref<FlipbookImport>& import)
				{
					const bool sameProject = !import->Assets.owner_before(manager) && !manager.owner_before(import->Assets);
					return sameProject && std::find(import->Handles.begin(), import->Handles.end(), flipbook.Handle) != import->Handles.end();
				});
				if (importing != presets.InFlight.end())
				{
					if (std::find(copy->Awaited.begin(), copy->Awaited.end(), *importing) == copy->Awaited.end())
						copy->Awaited.push_back(*importing);
					continue;
				}
				files.push_back(flipbook.File);
				handles.push_back(flipbook.Handle);
			}
			if (!path.empty())
			{
				copy->Create = ReserveCreate(assets, path, outError);
				if (!copy->Create)
					return nullptr;
			}
			if (!files.empty())
			{
				ExternalImportRequest request;
				request.Files = std::move(files);
				request.TargetDirectory = std::string(c_PresetFlipbookDirectory);
				request.KeepMetaFiles = true;
				const Ref<ExternalImport> import = assets.ImportExternal(request, &error);
				if (!import)
				{
					if (copy->Create)
						assets.ReleaseNativeAssetReservation(copy->Create->Asset);
					if (outError)
						*outError = fmt::format("The preset's flipbooks cannot be copied: {}", error);
					return nullptr;
				}
				copy->Import = CreateRef<FlipbookImport>(FlipbookImport { manager, std::move(handles), import });
				presets.InFlight.push_back(copy->Import);
			}
			return copy;
		}

		// A preset copy's outcome: nullopt while its flipbooks import or its effect is written, a failure (naming what it
		// copied, which then stays as an undo step of its own), or Ok (null) with its one undo step recorded (copy.Step).
		std::optional<EditorCommandResult> PollPresetCopy(EditorContext& context, PresetState& presets, PresetCopy& copy)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			const Ref<AssetManagerBase> manager = copy.Assets.lock();
			if (!assets || manager.get() != assets)
				return EditorCommandResult::Fail("The project was closed before the preset was copied", EditorCommandError::Cancelled);
			const std::string target = copy.Create ? copy.Create->Path : fmt::format("the {} preset", copy.Name);
			// What it brought stays as a step of its own when the effect is not made.
			auto keepCopied = [&](std::string message)
			{
				if (!copy.Copied.empty())
				{
					copy.Step = RecordCreated(context, *assets, fmt::format("Copy the flipbooks of {}", target), copy.Folders, copy.Copied, nullptr);
					message += " (the flipbooks it copied stay; undo removes them)";
				}
				return EditorCommandResult::Fail(std::move(message));
			};
			if (!copy.Submitted)
			{
				if ((copy.Import && !copy.Import->Import->IsFinished())
					|| std::any_of(copy.Awaited.begin(), copy.Awaited.end(), [](const Ref<FlipbookImport>& other) { return !other->Import->IsFinished(); }))
					return std::nullopt;
				auto fail = [&](std::string message)
				{
					if (copy.Create)
						assets->ReleaseNativeAssetReservation(copy.Create->Asset);
					return keepCopied(std::move(message));
				};
				presets.PruneImports();
				if (copy.Import)
				{
					const ExternalImport& import = *copy.Import->Import;
					// A failed import took its files back (no KeepOnFailure).
					if (!import.GetError().empty())
						return fail(fmt::format("The preset's flipbooks could not be copied: {}", import.GetError()));
					// Every item that came in is the step's, also those after one that failed (a failed item alone is rolled back).
					std::string firstError;
					for (const ExternalImportItem& item : import.GetItems())
					{
						if (!item.Error.empty() && firstError.empty())
							firstError = fmt::format("The preset's flipbook '{}' could not be imported: {}", FileSystem::ToUTF8(item.Source.filename()), item.Error);
						if (!item.Assets.empty())
							copy.Copied.push_back({ item.Assets.front(), item.Path });
					}
					for (const std::string& folder : import.GetCreatedFolders())
					{
						if (assets->HasFolder(folder))
							copy.Folders.push_back(folder);
					}
					if (!firstError.empty())
						return fail(std::move(firstError));
				}
				for (const AssetHandle flipbook : copy.Flipbooks)
				{
					const std::optional<AssetMetadata> metadata = assets->GetMetadata(flipbook);
					if (!metadata || metadata->Type != AssetType::Texture)
						return fail(fmt::format("The preset's flipbook {} is not in the project (another copy of it failed)", flipbook.ToString()));
				}
				if (!copy.Create)
				{
					copy.Step = RecordCreated(context, *assets, fmt::format("Copy the flipbooks of {}", target), copy.Folders, copy.Copied, nullptr);
					return EditorCommandResult::Ok();
				}
				std::string error;
				if (!SubmitCreate(context, *assets, copy.Create, std::move(copy.Document), &error))
					return keepCopied(std::move(error));
				copy.Submitted = true;
				return std::nullopt;
			}
			const CreateState& state = *copy.Create;
			if (!state.Finished)
				return std::nullopt;
			if (!state.Written)
				return keepCopied(fmt::format("'{}' could not be written: {}", state.Path, state.Error));
			// The project was closed (or another opened) since: its history is gone, so no step is recorded.
			if (!assets->GetMetadata(state.Asset))
				return EditorCommandResult::Fail(fmt::format("The project was closed after '{}' was written", state.Path), EditorCommandError::Cancelled);
			copy.Step = RecordCreated(context, *assets, fmt::format("Create {}", state.Path), copy.Folders, copy.Copied, &state);
			return EditorCommandResult::Ok();
		}

		nlohmann::json CopiedPaths(const PresetCopy& copy)
		{
			nlohmann::json paths = nlohmann::json::array();
			for (const CopiedFile& file : copy.Copied)
				paths.push_back(file.Path);
			return paths;
		}

		// An entity playing `effect` at `translation` (under `parent`, when valid), with the preset's light as its child when it
		// has one, one undo step: vfx.addPreset's. `made` names the asset this call wrote before (empty when it reused one), so
		// that a failure here says it stays.
		EditorCommandResult AddEffectEntity(EditorContext& context, Scene& scene, AssetHandle effect, const std::string& name, const glm::vec3& translation,
			UUID parentId, nlohmann::json result, const std::string& made)
		{
			const auto fail = [&made, &result](std::string message)
			{
				EditorCommandResult failed = EditorCommandResult::Fail(made.empty() ? message : fmt::format("{} ('{}' was made and stays)", message, made));
				failed.Value = result;
				return failed;
			};
			std::string error;
			if (!context.CheckSceneEditable(&error))
				return fail(error);
			Entity parent;
			if (parentId.IsValid())
			{
				parent = scene.GetEntityByUUID(parentId);
				if (!parent)
					return fail("The parent was deleted before the effect was ready: no entity was added");
			}
			SceneEditTransaction transaction(scene, fmt::format("Add {}", name), {});
			Entity entity = parent ? scene.CreateChildEntity(parent, name) : scene.CreateEntity(name);
			if (!entity)
			{
				EditorCommandResult failed = RollBackEdit(transaction, fmt::format("The scene is full: it holds at most {} entities{}", Scene::c_MaxEntities,
					made.empty() ? std::string() : fmt::format(" ('{}' was made and stays)", made)), EditorCommandError::Failed);
				failed.Value = result;
				return failed;
			}
			transaction.TrackCreated(entity.GetUUID());
			// Added directly, made with its effect, so that what observes its construction (the preview, the Effects system) sees
			// it.
			ParticleSystemComponent component;
			component.Effect = effect;
			entity.AddComponent<ParticleSystemComponent>(component);
			TransformComponent& transform = entity.GetComponent<TransformComponent>();
			transform.Translation = translation;
			entity.MarkModified<TransformComponent>();
			SceneEdit::MakeNameUnique(scene, entity);
			result["id"] = UUIDToJson(entity.GetUUID());
			if (const ParticleSystemEdit::PresetLight* light = ParticleSystemEdit::FindPresetLight(name))
			{
				Entity child = scene.CreateChildEntity(entity, std::string(light->Name));
				if (!child)
				{
					EditorCommandResult failed = RollBackEdit(transaction, fmt::format("The scene is full: it holds at most {} entities{}", Scene::c_MaxEntities,
						made.empty() ? std::string() : fmt::format(" ('{}' was made and stays)", made)), EditorCommandError::Failed);
					result.erase("id");
					failed.Value = result;
					return failed;
				}
				transaction.TrackCreated(child.GetUUID());
				child.AddComponent<PointLightComponent>(light->Light);
				child.GetComponent<TransformComponent>().Translation = light->Translation;
				child.MarkModified<TransformComponent>();
				result["light"] = UUIDToJson(child.GetUUID());
			}
			return FinishEdit(context, transaction, std::move(result));
		}

		// A string parameter of a fixed set of values.
		nlohmann::json EnumSchema(std::string description, const std::vector<std::string>& values)
		{
			nlohmann::json schema = StringSchema(std::move(description));
			schema["enum"] = values;
			return schema;
		}

		std::vector<std::string> GetPresetList()
		{
			std::vector<std::string> presets;
			for (const std::string_view preset : ParticleSystemEdit::GetPresetNames())
				presets.emplace_back(preset);
			return presets;
		}

		ParticleSystemEdit::AssetResolver MakeAssetResolver()
		{
			return [](std::string_view reference, AssetType type, std::string* outError) -> std::optional<AssetHandle>
			{
				const std::optional<FoundAsset> found = FindAsset(reference);
				if (!found)
				{
					if (outError)
						*outError = fmt::format("there is no asset '{}'", reference);
					return std::nullopt;
				}
				if (type != AssetType::None && found->Type != type)
				{
					if (outError)
						*outError = fmt::format("'{}' is a {}, not a {}", reference, AssetTypeToString(found->Type), AssetTypeToString(type));
					return std::nullopt;
				}
				return found->Handle;
			};
		}

		// Reads the effect's content, changes it and writes it with one undo step named `name`: the command's result, with the
		// effect's description (vfx.get's, without module schemas) and `extra` merged in.
		EditorCommandResult EditEffect(EditorContext& context, AssetHandle effect, const std::string& name, bool save,
			const std::function<bool(nlohmann::json& content, std::string* outError)>& change, nlohmann::json extra = nlohmann::json::object())
		{
			std::string error;
			EditorCommandError kind = EditorCommandError::Failed;
			std::vector<std::string> dropped;
			std::optional<nlohmann::json> content = ParticleSystemEdit::ReadContent(context, effect, &error, &kind, &dropped);
			if (!content)
				return EditorCommandResult::Fail(error, kind);
			if (!change(*content, &error))
				return EditorCommandResult::InvalidParameters(error);
			ParticleSystemEdit::Edit edit;
			edit.Name = name;
			edit.Preview = !save;
			if (!ParticleSystemEdit::WriteContent(context, effect, *content, edit, &error, &kind))
				return EditorCommandResult::Fail(error, kind);
			nlohmann::json result = ParticleSystemEdit::Describe(context, effect, *content);
			// What the document held that this engine does not know is gone from it once saved: said, not dropped silently.
			if (save)
			{
				for (std::string& line : dropped)
					result["warnings"].push_back(std::move(line));
			}
			result.update(extra);
			return EditorCommandResult::Ok(std::move(result));
		}

		nlohmann::json DescribeModuleTypes(bool withSchemas)
		{
			const ParticleModuleRegistry& registry = ParticleModuleRegistry::GetProcessRegistry();
			nlohmann::json types = nlohmann::json::array();
			for (const ParticleModuleDescriptor* descriptor : registry.GetAll())
			{
				nlohmann::json type = { { "type", descriptor->Type }, { "displayName", descriptor->DisplayName }, { "description", descriptor->Description },
					{ "section", descriptor->Section } };
				if (withSchemas)
					type["schema"] = registry.GetModuleSchema(*descriptor);
				types.push_back(std::move(type));
			}
			return types;
		}

		const char* InstanceStateToString(ParticleInstanceState state)
		{
			switch (state)
			{
				case ParticleInstanceState::Stopped: return "Stopped";
				case ParticleInstanceState::Playing: return "Playing";
				case ParticleInstanceState::Paused: return "Paused";
			}
			return "Stopped";
		}

		const char* PreviewStateToString(VFXPreview::State state)
		{
			switch (state)
			{
				case VFXPreview::State::Playing: return "Playing";
				case VFXPreview::State::Paused: return "Paused";
				case VFXPreview::State::Stopped: return "Stopped";
			}
			return "Playing";
		}

		// Spawns per emitter; null for an emitter that only sub-emitter events spawn: the GPU spawns those, and the CPU counts
		// nothing of them (they may well be alive and drawn).
		nlohmann::json DescribeSpawnCounts(const std::vector<uint64_t>& counts, AssetManagerBase* assets, AssetHandle effect)
		{
			const Ref<ParticleSystemAsset> asset = assets ? assets->PeekLoadedAsset<ParticleSystemAsset>(effect) : nullptr;
			nlohmann::json spawned = nlohmann::json::array();
			for (size_t emitter = 0; emitter < counts.size(); emitter++)
			{
				const bool child = asset && emitter < asset->GetEmitterSpawns().size() && asset->GetEmitterSpawns()[emitter].Child;
				spawned.push_back(child ? nlohmann::json(nullptr) : nlohmann::json(counts[emitter]));
			}
			return spawned;
		}

		// What vfx.preview answers: the preview's state and its effects.
		nlohmann::json DescribePreview(const VFXPreview& preview, AssetManagerBase* assets)
		{
			nlohmann::json pinned = nlohmann::json::array();
			for (const UUID entity : preview.GetPinned())
				pinned.push_back(UUIDToJson(entity));
			nlohmann::json effects = nlohmann::json::array();
			for (const VFXPreview::EffectStatus& status : preview.GetStatus())
			{
				effects.push_back({ { "entity", UUIDToJson(status.Entity) }, { "effect", UUIDToJson(status.Effect) }, { "time", status.Time },
					{ "state", InstanceStateToString(status.InstanceState) }, { "loaded", status.Loaded }, { "alive", status.Alive },
					{ "capacity", status.Capacity }, { "spawned", DescribeSpawnCounts(status.SpawnCounts, assets, status.Effect) }, { "refused", status.Instance == 0 } });
			}
			return { { "state", PreviewStateToString(preview.GetState()) }, { "speed", preview.GetSpeed() }, { "all", preview.GetPlayAll() },
				{ "bounds", preview.GetShowBounds() }, { "pinned", std::move(pinned) }, { "effects", std::move(effects) } };
		}

		nlohmann::json EmitterSchema(std::string description)
		{
			return StringSchema(std::move(description) + ": its name, or its index (\"0\" is the first)");
		}

		nlohmann::json ModuleSchema(std::string description)
		{
			std::string types;
			for (const ParticleModuleDescriptor* descriptor : ParticleModuleRegistry::GetProcessRegistry().GetAll())
				types += (types.empty() ? "" : ", ") + descriptor->Type;
			return StringSchema(fmt::format("{} ({})", description, types));
		}

	}

	void RegisterVFXCommands(EditorCommandRegistry& registry)
	{
		// The presets as read, and their flipbooks being imported, which the two commands that copy presets share.
		const Ref<PresetState> presets = CreateRef<PresetState>();

		registry.Register(MayDefer({ "vfx.create",
			"Creates a particle effect asset (.stparticles) from a preset or given content; answers once its file is written (in the background, "
			"never overwriting a file). Presets: " + ParticleSystemEdit::ListPresets() + " (Empty: one emitter with a spawn rate, a shape and its "
			"initial values). A preset's flipbook textures that the project lacks are copied into Effects/Flipbooks first (with their import "
			"settings and handles) and imported. One undo step for the effect and its flipbooks (edit.undo moves them to the trash). Place it "
			"with asset.place; vfx.get describes it, vfx.set changes it. Returns {asset, path, warnings, flipbooks (the paths it copied)}.",
			ObjectSchema({
				{ "path", StringSchema("Path relative to the asset directory, e.g. \"Effects/Torch.stparticles\" (the extension is added when missing)") },
				{ "preset", EnumSchema("The preset it starts from (default Empty)", GetPresetList()) },
				{ "content", AnyObjectSchema("The effect's content instead of a preset: the \"ParticleSystem\" object of a document, as vfx.get's "
					"content shows it") } }, { "path" }),
			[presets](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				std::string path = arguments.GetString("path");
				const std::string preset = arguments.GetString("preset", "Empty");
				const nlohmann::json* given = arguments.FindObject("content");
				if (!arguments.IsValid())
					return arguments.Fail();
				if (given && arguments.Has("preset"))
					return EditorCommandResult::InvalidParameters("Give a preset or content, not both");
				const std::string extension = StringUtils::ToLower(FileSystem::ToUTF8(FileSystem::FromUTF8(path).extension()));
				if (extension.empty())
					path += ".stparticles";
				else if (extension != ".stparticles")
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'path': '{}' is no particle effect file (.stparticles)", path));
				if (!given && ParticleSystemEdit::FindPresetName(preset).empty())
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'preset': there is no preset \"{}\" ({})", preset, ParticleSystemEdit::ListPresets()));
				std::string error;
				if (!given)
				{
					const std::string name = ParticleSystemEdit::FindPresetName(preset);
					const PresetState::Preset* found = presets->Find(context, name, &error);
					if (!found)
						return EditorCommandResult::Fail(error);
					const Ref<PresetCopy> copy = StartPresetCopy(*assets, *presets, name, *found, path, &error);
					if (!copy)
						return EditorCommandResult::Fail(error);
					return EditorCommandResult::Defer([copy, presets](EditorContext& context) -> std::optional<EditorCommandResult>
					{
						std::optional<EditorCommandResult> finished = PollPresetCopy(context, *presets, *copy);
						if (finished && finished->Success)
						{
							finished->Value = { { "asset", UUIDToJson(copy->Create->Asset) }, { "path", copy->Create->Path },
								{ "warnings", nlohmann::json::array() }, { "flipbooks", CopiedPaths(*copy) } };
						}
						return finished;
					});
				}
				std::optional<nlohmann::json> content = *given;
				std::vector<std::string> warnings;
				const std::optional<std::string> document = ParticleSystemEdit::BuildDocument(*content, &error, &warnings);
				if (!document)
					return EditorCommandResult::InvalidParameters(fmt::format("Invalid particle effect: {}", error));

				const Ref<CreateState> state = BeginCreate(context, *assets, path, *document, &error);
				if (!state)
					return EditorCommandResult::Fail(error);
				return EditorCommandResult::Defer([state, warnings](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					std::optional<EditorCommandResult> finished = FinishCreate(context, *state);
					if (finished && finished->Success)
					{
						finished->Value = { { "asset", UUIDToJson(state->Asset) }, { "path", state->Path }, { "warnings", warnings },
							{ "flipbooks", nlohmann::json::array() } };
					}
					return finished;
				});
			} }));

		registry.Register(MayDefer({ "vfx.addPreset",
			"Adds an entity playing a preset particle effect (the Scene view's Shift+A > Effects): the project's Effects/<Preset>.stparticles while "
			"it still holds the preset as made, else a fresh copy of the preset (Effects/<Preset> 2.stparticles, ...), so a placed preset always "
			"looks as the preset does and edits of one effect never change another's. A new asset is written in the background, with the "
			"preset's flipbook textures the project lacks copied into Effects/Flipbooks and imported first (also for a reused effect whose "
			"flipbooks were removed); one another call is still writing is waited for and shared. The entity's origin goes at translation (an "
			"effect plays around its origin). Fire comes with a child \"Fire Light\" (a warm point light with shadows, 1.2 m up), as particles "
			"light nothing around them. One undo step for the entity (and its light) with what was copied for it. Returns {id, asset, path, "
			"created, flipbooks (the paths it copied), light (Fire's light entity)}; a failure after the asset was made names it in its message "
			"and returns {asset, path}.",
			ObjectSchema({
				{ "preset", EnumSchema("The preset (case is ignored)", GetPresetList()) },
				{ "translation", Vec3Schema("Where its origin goes, in world space (or under parent; default [0, 0, 0])") },
				{ "parent", OptionalEntitySchema("Parent of the new entity; null or omitted for the top level") } }, { "preset" }),
			[presets](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				const Ref<Scene> scene = context.GetActiveScene();
				CommandArguments arguments(parameters);
				const std::string preset = arguments.GetString("preset");
				const Entity parent = arguments.FindEntity(*scene, "parent");
				glm::vec3 translation(0.0f);
				if (arguments.Has("translation"))
				{
					const std::optional<glm::vec3> given = ReadVec3(parameters["translation"]);
					if (!given)
						arguments.SetError("Parameter 'translation' must be three finite numbers");
					else
						translation = *given;
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				const std::string name = ParticleSystemEdit::FindPresetName(preset);
				if (name.empty())
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'preset': there is no preset \"{}\" ({})", preset, ParticleSystemEdit::ListPresets()));
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(error);
				const PresetState::Preset* made = presets->Find(context, name, &error);
				if (!made)
					return EditorCommandResult::Fail(error);

				const UUID parentId = parent ? parent.GetUUID() : UUID::Null();
				const std::weak_ptr<Scene> target = scene;
				// Adds the entity once `copy` (the effect and its flipbooks, or only flipbooks) is done, its step joining the
				// entity's: Shift+A is one undo step, whatever it copied.
				const auto placeAfter = [presets, target, name, translation, parentId](const Ref<PresetCopy>& copy, AssetHandle reused, std::string reusedPath)
				{
					return EditorCommandResult::Defer([presets, copy, reused, reusedPath, target, name, translation, parentId](EditorContext& context)
						-> std::optional<EditorCommandResult>
					{
						std::optional<EditorCommandResult> finished = PollPresetCopy(context, *presets, *copy);
						if (!finished || !finished->Success)
							return finished;
						const bool created = copy->Create != nullptr;
						const AssetHandle effect = created ? copy->Create->Asset : reused;
						const std::string path = created ? copy->Create->Path : reusedPath;
						const nlohmann::json made = { { "asset", UUIDToJson(effect) }, { "path", path }, { "created", created },
							{ "flipbooks", CopiedPaths(*copy) } };
						const Ref<Scene> scene = target.lock();
						if (!scene || scene != context.GetActiveScene())
						{
							EditorCommandResult failed = EditorCommandResult::Fail(fmt::format("{} the active scene changed (play started or stopped, or another "
								"scene opened) before the entity was added", created ? fmt::format("'{}' was made and stays, but", path)
								: std::string("The flipbooks were copied and stay, but")));
							failed.Value = made;
							return failed;
						}
						EditorCommandResult added = AddEffectEntity(context, *scene, effect, name, translation, parentId, made, created ? path : std::string());
						if (added.Success && copy->Step != 0)
							context.GetUndoStack().CombineLatest(copy->Step, fmt::format("Add {}", name));
						return added;
					});
				};

				// The first of Effects/<Preset>.stparticles, "<Preset> 2", ... that holds the preset as made (reused), is being written
				// by another call (waited for, then reused: it was made from the preset) or is free (made).
				constexpr uint32_t c_MaxCopies = 1000;
				for (uint32_t number = 1; number <= c_MaxCopies; number++)
				{
					const std::string path = number == 1 ? fmt::format("Effects/{}.stparticles", name) : fmt::format("Effects/{} {}.stparticles", name, number);
					if (const std::optional<FoundAsset> found = FindAsset(path))
					{
						if (found->Type != AssetType::ParticleSystem || !ParticleSystemEdit::MatchesPresetContent(context, found->Handle, made->Content))
							continue;
						if (HasFlipbooks(*assets, *made))
						{
							return AddEffectEntity(context, *scene, found->Handle, name, translation, parentId,
								{ { "asset", UUIDToJson(found->Handle) }, { "path", path }, { "created", false }, { "flipbooks", nlohmann::json::array() } }, {});
						}
						// Its flipbooks were removed since (trashed, or deleted outside the editor): they come back first.
						const Ref<PresetCopy> copy = StartPresetCopy(*assets, *presets, name, *made, {}, &error);
						if (!copy)
							return EditorCommandResult::Fail(fmt::format("The {} preset's flipbooks cannot be copied: {}", name, error));
						return placeAfter(copy, found->Handle, path);
					}
					if (const AssetHandle writing = assets->FindReservedAsset(path); writing.IsValid())
					{
						return EditorCommandResult::Defer([writing, path, target, name, translation, parentId](EditorContext& context) -> std::optional<EditorCommandResult>
						{
							EditorAssetManager* assets = context.GetAssetManager();
							if (!assets)
								return EditorCommandResult::Fail("The project was closed before the effect was written", EditorCommandError::Cancelled);
							if (assets->FindReservedAsset(path) == writing)
								return std::nullopt;
							if (!assets->GetMetadata(writing))
								return EditorCommandResult::Fail(fmt::format("'{}', which another call was making, was not written", path));
							const Ref<Scene> scene = target.lock();
							if (!scene || scene != context.GetActiveScene())
								return EditorCommandResult::Fail("The active scene changed (play started or stopped, or another scene opened) before the entity was added");
							return AddEffectEntity(context, *scene, writing, name, translation, parentId,
								{ { "asset", UUIDToJson(writing) }, { "path", path }, { "created", false }, { "flipbooks", nlohmann::json::array() } }, {});
						});
					}
					if (FileSystem::Exists(assets->GetAssetDirectory() / FileSystem::FromUTF8(path)))
						continue; // A file the registry does not list (yet): never written over
					const Ref<PresetCopy> copy = StartPresetCopy(*assets, *presets, name, *made, path, &error);
					if (!copy)
						return EditorCommandResult::Fail(fmt::format("The {} preset cannot be copied: {}", name, error));
					return placeAfter(copy, UUID::Null(), {});
				}
				return EditorCommandResult::Fail(fmt::format("Effects/ holds {} copies of the {} preset that differ from it: rename or remove some", c_MaxCopies, name));
			} }));

		registry.Register({ "vfx.get",
			"A particle effect asset: its content (the \"ParticleSystem\" object: Seed, Bounds, LODDistance, CullDistance, Parameters, Emitters with "
			"their Simulation, Modules and Renderer), each emitter's capacity (derived from its spawn settings, or its override) and modules, the "
			"modules it may add, warnings (also what the file holds that this engine does not know, which a saved edit drops), and whether the loaded effect is saved (false while values previewed with vfx.set {save: false} are not). "
			"moduleTypes lists every module type with its description; modules: true adds each one's fields (types, ranges, units, descriptions).",
			ObjectSchema({
				{ "asset", AssetSchema("Particle effect: handle or path") },
				{ "modules", BoolSchema("Add every module type's field schemas to moduleTypes (default false)") } }, { "asset" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::ParticleSystem);
				const bool schemas = arguments.GetBool("modules", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				std::string error;
				EditorCommandError kind = EditorCommandError::Failed;
				std::vector<std::string> dropped;
				const std::optional<nlohmann::json> content = ParticleSystemEdit::ReadContent(context, handle, &error, &kind, &dropped);
				if (!content)
					return EditorCommandResult::Fail(error, kind);
				nlohmann::json result = ParticleSystemEdit::Describe(context, handle, *content);
				for (std::string& line : dropped)
					result["warnings"].push_back(std::move(line));
				result["moduleTypes"] = DescribeModuleTypes(schemas);
				return EditorCommandResult::Ok(std::move(result));
			}, EditorCommandKind::Query, EditorCommandResults::Content, true });

		registry.Register({ "vfx.set",
			"Changes values of a particle effect asset; effects playing it follow in the same frame. Without emitter: the effect's Seed, Bounds "
			"{Center, Extents}, LODDistance, CullDistance. With emitter and no module: its Name (sub-emitters follow), Enabled, Capacity (0: derived). "
			"With module: that module's fields and Enabled (Simulation and Renderer are sections every emitter has; add other modules with "
			"vfx.addModule). Values are read as documents read them: numbers clamped to their field's range; values take a number, {\"Range\": [a, b]}, "
			"{\"Curve\": [[t, v], ...]} or {\"CurveRange\": [curve, curve]}, with \"Parameter\": name; colors [r, g, b, a] or {\"Gradient\" | "
			"\"RandomFromGradient\": {\"Colors\": [[t, r, g, b]], \"Alphas\": [[t, a]]}} or {\"Temperature\": value in kelvin}; textures a handle or "
			"path. By default it saves (in the background; one undo step); save: false only previews the values in the loaded effect. Returns the "
			"effect as vfx.get describes it.",
			ObjectSchema({
				{ "asset", AssetSchema("Particle effect") },
				{ "emitter", EmitterSchema("The emitter whose values change (none: the effect's own)") },
				{ "module", ModuleSchema("The emitter's module whose fields change") },
				{ "properties", AnyObjectSchema("The values, by name, e.g. {\"Rate\": 40} for Spawn or {\"Emission\": 15000, \"Blend\": 1} for Renderer") },
				{ "save", BoolSchema("Save the effect and record an undo step (default true); false previews the values without saving") } },
				{ "asset", "properties" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::ParticleSystem);
				const std::string emitter = arguments.GetString("emitter", "");
				const std::string module = arguments.GetString("module", "");
				const nlohmann::json& properties = arguments.GetObject("properties");
				const bool save = arguments.GetBool("save", true);
				if (!arguments.IsValid())
					return arguments.Fail();
				const ParticleSystemEdit::AssetResolver resolver = MakeAssetResolver();
				// One value names its step ("Set Rate Over Distance"), several their place.
				std::string name = module.empty() ? (emitter.empty() ? "Edit Particle Effect" : fmt::format("Edit Emitter {}", emitter))
					: fmt::format("Edit {}", module);
				if (properties.size() == 1)
					name = fmt::format("Set {}", Utils::PascalCaseToDisplayName(properties.begin().key()));
				return EditEffect(context, handle, name, save, [&](nlohmann::json& content, std::string* outError)
				{
					return ParticleSystemEdit::SetValues(content, emitter, module, properties, resolver, outError);
				});
			} });

		registry.Register({ "vfx.addEmitter",
			"Adds an emitter to a particle effect: a copy of the emitter copyOf names, else a plain one (a spawn rate, a shape and initial values). "
			"One undo step. Returns the effect as vfx.get describes it, with emitter: the new emitter's name.",
			ObjectSchema({
				{ "asset", AssetSchema("Particle effect") },
				{ "name", StringSchema("Its name, unique in the effect (default: \"Emitter\" or the copied one's, numbered)") },
				{ "copyOf", EmitterSchema("An emitter to copy") } }, { "asset" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::ParticleSystem);
				const std::string name = arguments.GetString("name", "");
				const std::string copyOf = arguments.GetString("copyOf", "");
				if (!arguments.IsValid())
					return arguments.Fail();
				std::string added;
				EditorCommandResult result = EditEffect(context, handle, "Add Emitter", true, [&](nlohmann::json& content, std::string* outError)
				{
					const std::optional<std::string> made = ParticleSystemEdit::AddEmitter(content, name, copyOf, outError);
					if (made)
						added = *made;
					return made.has_value();
				});
				if (result.Success)
					result.Value["emitter"] = added;
				return result;
			} });

		registry.Register({ "vfx.removeEmitter",
			"Removes an emitter from a particle effect, with the sub-emitter entries that spawned it (an effect keeps one emitter). One undo step. "
			"Returns the effect as vfx.get describes it.",
			ObjectSchema({ { "asset", AssetSchema("Particle effect") }, { "emitter", EmitterSchema("The emitter") } }, { "asset", "emitter" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::ParticleSystem);
				const std::string emitter = arguments.GetString("emitter");
				if (!arguments.IsValid())
					return arguments.Fail();
				return EditEffect(context, handle, fmt::format("Remove Emitter {}", emitter), true, [&](nlohmann::json& content, std::string* outError)
				{
					return ParticleSystemEdit::RemoveEmitter(content, emitter, outError);
				});
			} });

		registry.Register({ "vfx.addModule",
			"Adds a module to an emitter of a particle effect, at its default values, where modules are ordered (an emitter has each type once; "
			"vfx.get lists the modules it may add). One undo step. Returns the effect as vfx.get describes it.",
			ObjectSchema({ { "asset", AssetSchema("Particle effect") }, { "emitter", EmitterSchema("The emitter") },
				{ "module", ModuleSchema("The module type") } }, { "asset", "emitter", "module" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::ParticleSystem);
				const std::string emitter = arguments.GetString("emitter");
				const std::string module = arguments.GetString("module");
				if (!arguments.IsValid())
					return arguments.Fail();
				return EditEffect(context, handle, fmt::format("Add {}", module), true, [&](nlohmann::json& content, std::string* outError)
				{
					return ParticleSystemEdit::AddModule(content, emitter, module, outError);
				});
			} });

		registry.Register({ "vfx.removeModule",
			"Removes a module from an emitter of a particle effect (the Simulation and Renderer sections stay). One undo step. Returns the effect as "
			"vfx.get describes it.",
			ObjectSchema({ { "asset", AssetSchema("Particle effect") }, { "emitter", EmitterSchema("The emitter") },
				{ "module", ModuleSchema("The module type") } }, { "asset", "emitter", "module" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::ParticleSystem);
				const std::string emitter = arguments.GetString("emitter");
				const std::string module = arguments.GetString("module");
				if (!arguments.IsValid())
					return arguments.Fail();
				return EditEffect(context, handle, fmt::format("Remove {}", module), true, [&](nlohmann::json& content, std::string* outError)
				{
					return ParticleSystemEdit::RemoveModule(content, emitter, module, outError);
				});
			} });

		registry.Register({ "vfx.setParameter",
			"Adds or changes a user parameter of a particle effect (what scripts set while it plays, ParticleSystem.SetParameter): a Float multiplies "
			"the values that name it (\"Parameter\": name), a Color the colors. rename renames it and its uses; remove removes it (refused while values "
			"name it). One undo step. Returns the effect as vfx.get describes it.",
			ObjectSchema({
				{ "asset", AssetSchema("Particle effect") },
				{ "name", StringSchema("The parameter's name") },
				{ "type", EnumSchema("Its type (a new parameter: Float)", { "Float", "Vector3", "Color" }) },
				{ "default", nlohmann::json { { "description", "Its default: a number (Float), or [x, y, z] or [x, y, z, w] (Vector3, Color)" },
					{ "type", nlohmann::json::array({ "number", "array" }) }, { "items", { { "type", "number" } } }, { "minItems", 3 }, { "maxItems", 4 } } },
				{ "rename", StringSchema("A new name for it and its uses") },
				{ "remove", BoolSchema("Remove it (default false)") } }, { "asset", "name" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::ParticleSystem);
				ParticleSystemEdit::ParameterChange change;
				change.Name = arguments.GetString("name");
				change.Type = arguments.GetString("type", "");
				change.Rename = arguments.GetString("rename", "");
				change.Remove = arguments.GetBool("remove", false);
				if (arguments.Has("default"))
					change.Default = parameters["default"];
				if (!arguments.IsValid())
					return arguments.Fail();
				if (change.Remove && (!change.Type.empty() || change.Default || !change.Rename.empty()))
					return EditorCommandResult::InvalidParameters("remove takes no type, default or rename");
				const std::string name = change.Remove ? fmt::format("Remove Parameter {}", change.Name) : fmt::format("Set Parameter {}", change.Name);
				return EditEffect(context, handle, name, true, [&](nlohmann::json& content, std::string* outError)
				{
					return ParticleSystemEdit::SetParameter(content, change, outError);
				});
			} });

		registry.Register(MayDefer({ "vfx.preview",
			"Plays particle effects in the Scene views while the scene is edited, without changing it (in Play and Simulate effects play by "
			"themselves): with all: true (the default) every effect of the scene; with all: false the selection's effects and the entities "
			"given here (pinned: they play whatever is selected; [] clears them). action: play, pause, stop (removes the particles), restart, "
			"or seek (re-simulates from the start to time in the scene's fixed steps, a budget of them per frame, and pauses there: the same "
			"steps and spawns every run; waits for the effects' assets, and fails when another action or a change of the previewed effects "
			"interrupts it). speed multiplies their time; bounds draws their bounds. Returns the preview's state and each previewed effect: "
			"its time, state, capacity and spawns per emitter (null for an emitter only sub-emitter events spawn: those spawn on the GPU).",
			ObjectSchema({
				{ "entities", EntityArraySchema("Entities with a ParticleSystem component to preview whatever is selected; [] clears them") },
				{ "all", BoolSchema("Preview every effect of the scene (the Scene view's Play All, on by default); false: the selection's and the pinned ones") },
				{ "action", EnumSchema("What the preview does (none: only the other options change)", { "play", "pause", "stop", "restart", "seek" }) },
				{ "time", NumberRangeSchema("seek: seconds of preview time from the start", 0.0, VFXPreview::c_MaxSeekSeconds) },
				{ "speed", NumberRangeSchema("Multiplies the effects' time", 0.0, ParticleWorld::c_MaxSpeed) },
				{ "bounds", BoolSchema("Draw the previewed effects' bounds") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const std::string action = arguments.GetString("action", "");
				const bool hasAll = arguments.Has("all");
				const bool all = arguments.GetBool("all", false);
				const bool hasBounds = arguments.Has("bounds");
				const bool bounds = arguments.GetBool("bounds", false);
				// Read as doubles and range-checked before any narrowing (a double beyond float's range is no float).
				std::optional<double> time;
				std::optional<double> speed;
				for (const char* name : { "time", "speed" })
				{
					const auto value = parameters.find(name);
					if (value == parameters.end())
						continue;
					if (!value->is_number() || !std::isfinite(value->get<double>()))
					{
						arguments.SetError(fmt::format("Parameter '{}' must be a number", name));
						continue;
					}
					(std::string_view(name) == "time" ? time : speed) = value->get<double>();
				}
				std::optional<std::vector<UUID>> pinned;
				if (const auto value = parameters.find("entities"); value != parameters.end())
				{
					pinned.emplace();
					if (!value->is_array())
						arguments.SetError("Parameter 'entities' must be an array of entity UUIDs");
					else
					{
						for (const nlohmann::json& item : *value)
						{
							const std::optional<UUID> id = UUIDFromJson(item);
							const Entity entity = id ? context.GetEditScene()->GetEntityByUUID(*id) : Entity();
							if (!entity)
							{
								arguments.SetError(fmt::format("Parameter 'entities': {} is no entity of the edited scene", item.dump()));
								break;
							}
							if (!entity.HasComponent<ParticleSystemComponent>())
							{
								arguments.SetError(fmt::format("Parameter 'entities': '{}' has no ParticleSystem component", entity.GetName()));
								break;
							}
							pinned->push_back(*id);
						}
					}
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!action.empty() && action != "play" && action != "pause" && action != "stop" && action != "restart" && action != "seek")
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'action': \"{}\" is none of play, pause, stop, restart, seek", action));
				if (action == "seek" && !time)
					return EditorCommandResult::InvalidParameters("seek needs time");
				if (time && action != "seek")
					return EditorCommandResult::InvalidParameters("time is for action seek");
				if (time && (*time < 0.0 || *time > VFXPreview::c_MaxSeekSeconds))
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'time' must be between 0 and {}", VFXPreview::c_MaxSeekSeconds));
				if (speed && (*speed < 0.0 || *speed > static_cast<double>(ParticleWorld::c_MaxSpeed)))
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'speed' must be between 0 and {}", ParticleWorld::c_MaxSpeed));
				VFXPreview* preview = context.FindVFXPreview();
				if (!preview || context.IsPlaying())
					return EditorCommandResult::Fail("The preview plays while the scene is edited: in Play and Simulate effects play by themselves (vfx.stats)");

				if (pinned)
					preview->SetPinned(std::move(*pinned));
				if (hasAll)
					preview->SetPlayAll(all);
				if (hasBounds)
					preview->SetShowBounds(bounds);
				if (speed)
					preview->SetSpeed(static_cast<float>(*speed));
				// The previewed set as of now, so that the action reaches effects named in this call.
				preview->Update(0.0f, context.GetSelection());
				if (action == "play")
					preview->Play();
				else if (action == "pause")
					preview->Pause();
				else if (action == "stop")
					preview->Stop();
				else if (action == "restart")
					preview->Restart();
				if (action != "seek")
					return EditorCommandResult::Ok(DescribePreview(*preview, context.GetAssetManager()));
				// Seek waits for the effects' assets, then steps a budget of steps per frame until it reaches the time.
				struct SeekState
				{
					double Seconds = 0.0;
					std::optional<uint64_t> Seek;
				};
				const Ref<SeekState> state = CreateRef<SeekState>();
				state->Seconds = *time;
				return EditorCommandResult::Defer([state](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					VFXPreview* preview = context.FindVFXPreview();
					if (!preview || context.IsPlaying())
						return EditorCommandResult::Fail("The preview ended before the seek did (the edited scene changed, or Play started)");
					std::string error;
					uint64_t seek = 0;
					const VFXPreview::SeekResult result = state->Seek ? preview->ContinueSeek(*state->Seek, &error) : preview->Seek(state->Seconds, &error, &seek);
					if (!state->Seek && result != VFXPreview::SeekResult::Waiting && result != VFXPreview::SeekResult::Failed)
						state->Seek = seek;
					switch (result)
					{
						case VFXPreview::SeekResult::Done:
							return EditorCommandResult::Ok(DescribePreview(*preview, context.GetAssetManager()));
						case VFXPreview::SeekResult::Failed:
							return EditorCommandResult::Fail(error);
						case VFXPreview::SeekResult::Waiting:
						case VFXPreview::SeekResult::Stepping:
							break;
					}
					return std::nullopt;
				});
			}, EditorCommandKind::Session }));

		registry.Register({ "vfx.stats",
			"The particle effects of the scene in view (the running copy in Play and Simulate, else the edited scene's preview): instances, those "
			"waiting for their assets, pool slots allocated and the pool's size, instances refused for want of room, and each instance's entity, "
			"effect, time, state and spawns per emitter. Particles alive need the GPU simulation: this counts what was spawned. An emitter that only "
			"sub-emitter events spawn (a fire's embers) spawns on the GPU: its count is null, not 0, and its particles may well be alive and drawn.",
			ObjectSchema({}),
			[](EditorContext& context, const nlohmann::json&)
			{
				const Ref<Scene>& scene = context.GetActiveScene();
				const ParticleWorld* world = scene ? ParticleWorld::Find(*scene) : nullptr;
				nlohmann::json result = { { "mode", context.IsPlaying() ? "play" : "edit" }, { "instances", 0 }, { "pending", 0 }, { "allocatedParticles", 0 },
					{ "poolSize", 0 }, { "refused", 0 }, { "effects", nlohmann::json::array() } };
				if (!world)
					return EditorCommandResult::Ok(std::move(result));
				result["instances"] = world->GetInstanceCount();
				result["pending"] = world->GetPendingCount();
				result["allocatedParticles"] = world->GetAllocatedParticles();
				result["poolSize"] = world->GetPoolSize();
				result["refused"] = world->GetRefusedCount();
				nlohmann::json& effects = result["effects"];
				AssetManagerBase* assets = scene->GetAssetManager();
				for (const EffectInstanceID instance : world->GetInstances())
				{
					const ParticleInstanceSettings* settings = world->GetInstanceSettings(instance);
					if (!settings)
						continue;
					std::vector<uint64_t> spawned;
					if (const Ref<ParticleSystemAsset> asset = assets ? assets->PeekLoadedAsset<ParticleSystemAsset>(settings->Effect) : nullptr)
					{
						for (uint32_t emitter = 0; emitter < asset->GetData().Emitters.size(); emitter++)
							spawned.push_back(world->GetSpawnCount(instance, emitter));
					}
					effects.push_back({ { "entity", settings->Entity.IsValid() ? UUIDToJson(settings->Entity) : nlohmann::json(nullptr) },
						{ "effect", UUIDToJson(settings->Effect) }, { "time", world->GetTime(instance) }, { "state", InstanceStateToString(world->GetState(instance)) },
						{ "loaded", world->IsLoaded(instance) }, { "alive", world->IsAlive(instance) }, { "spawned", DescribeSpawnCounts(spawned, assets, settings->Effect) } });
				}
				return EditorCommandResult::Ok(std::move(result));
			}, EditorCommandKind::Query, EditorCommandResults::Session });
	}

}
