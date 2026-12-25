#include "stpch.h"
#include "Strata/Asset/GltfImporter.h"

#include "Strata/Animation/AnimationTypes.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Asset/ModelClipFiles.h"
#include "Strata/Asset/PartNumbers.h"
#include "Strata/Asset/ResampledClipCheck.h"
#include "Strata/Asset/RestPoseCheck.h"
#include "Strata/Asset/TextureImporter.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Core/StringUtils.h"
#include "Strata/Math/Math.h"
#include "Strata/Reflection/PropertyOptions.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Prefab.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneSerializer.h"

#if ST_WITH_ANIMATION
	#include "Strata/Animation/AnimationClip.h"
	#include "Strata/Animation/AnimationComponents.h"
	#include "Strata/Animation/ClipAnalysis.h"
	#include "Strata/Animation/ClipDerivation.h"
	#include "Strata/Animation/ClipMirror.h"
	#include "Strata/Animation/Skeleton.h"
#endif

#include <cgltf.h>
#include <glm/gtc/type_ptr.hpp>
#include <meshoptimizer.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <unordered_set>

namespace Strata
{

	namespace
	{

		// Extensions the importer reads. EXT_meshopt_compression's buffer views are decoded with meshoptimizer's decoders before
		// anything reads them (GltfImport::DecodeCompressedViews); KHR_mesh_quantization's normalized and integer accessors
		// are read by cgltf's unpacking.
		constexpr const char* c_SupportedExtensions[] = {
			"KHR_lights_punctual", "KHR_materials_emissive_strength", "KHR_materials_unlit", "KHR_materials_clearcoat", "KHR_materials_transmission",
			"KHR_materials_volume", "KHR_materials_ior", "KHR_materials_specular", "KHR_texture_transform", "KHR_mesh_quantization", "EXT_meshopt_compression"
		};
		// The largest index of refraction a material takes (MaterialProperties::IOR's range).
		constexpr float c_MaxImportedIOR = 3.0f;

		// What a model's compressed buffer views may decode to, in all: hostile files must not exhaust memory.
		constexpr uint64_t c_MaxDecodedBytes = 1ull << 30;

		// Limits that keep hostile or broken files from exhausting memory, time or the stack. The geometry an import
		// expands (vertices plus triangle corners over all primitives) is limited relative to the loaded buffers:
		// accessors can describe far more data than a file holds (zero-filled accessors, accessors shared by many
		// primitives).
		constexpr uint64_t c_MaxAccessorElements = 1ull << 30;
		constexpr uint64_t c_MinGeometryBudget = 1ull << 22;  // Elements every file may expand to
		constexpr uint64_t c_GeometryBudgetPerBufferByte = 4; // Elements per loaded buffer byte beyond that
		constexpr uint64_t c_MaxGeometryBudget = 1ull << 28;
		constexpr uint32_t c_MaxHierarchyDepth = 1024;

		constexpr uint32_t c_MaxLODCount = 8;

		struct ImportSettings
		{
			float Scale = 1.0f;
			bool GenerateLODs = true;
			uint32_t LODCount = 3;
			bool OptimizeMeshes = true;
			bool ImportMaterials = true;
			bool BaseColorFactorsAreSRGB = false; // The file's base color factors hold sRGB-encoded values: converted to linear
			bool ImportCameras = true;
			bool ImportLights = true;
			bool ClipSteps = false;      // The model's own clips carry what their feet do, as those from Blender always do
			std::string LeftFoot;        // The joints that are the feet; empty: found by their names
			std::string RightFoot;
			bool KeepPartNumbers = true; // Known parts of a file whose order changed keep their numbers (PartNumbers)
			uint32_t MaxTextureSize = 0;
			TextureCompression Compression = TextureCompression::Auto; // Of the model's textures
			TextureQuality Quality = TextureQuality::High;
			std::vector<std::string> IncludeNodes; // GltfImporter::SelectNodes
			std::vector<std::string> ExcludeNodes;
		};

		// The patterns of a node list setting; a value that is no string reads as none (with a warning when asked for).
		std::vector<std::string> ReadNodePatterns(const nlohmann::json& settings, const char* key, std::vector<std::string>* warnings)
		{
			const nlohmann::json* value = JsonUtils::Find(settings, key);
			if (!value)
				return {};
			if (!value->is_string())
			{
				if (warnings)
					warnings->push_back(fmt::format("{} must be node names separated by commas; ignored", key));
				return {};
			}
			bool ignored = false;
			std::vector<std::string> patterns = GltfImporter::ParseNodePatterns(value->get_ref<const std::string&>(), &ignored);
			if (ignored && warnings)
			{
				warnings->push_back(fmt::format("{}: only the first {} names of at most {} characters are used", key, GltfImporter::c_MaxNodePatterns,
					GltfImporter::c_MaxNodePatternLength));
			}
			return patterns;
		}

		ImportSettings ReadSettings(const nlohmann::json& json, std::vector<std::string>& warnings)
		{
			ImportSettings settings;
			const float scale = JsonUtils::GetFloat(json, "Scale", settings.Scale);
			if (std::isfinite(scale) && scale > 0.0f)
				settings.Scale = scale;
			else
				warnings.push_back("Scale must be a positive number; using 1");
			settings.GenerateLODs = JsonUtils::GetBool(json, "GenerateLODs", settings.GenerateLODs);
			settings.LODCount = static_cast<uint32_t>(std::min<uint64_t>(JsonUtils::GetUInt(json, "LODCount", settings.LODCount), c_MaxLODCount));
			settings.OptimizeMeshes = JsonUtils::GetBool(json, "OptimizeMeshes", settings.OptimizeMeshes);
			settings.ImportMaterials = JsonUtils::GetBool(json, "ImportMaterials", settings.ImportMaterials);
			settings.BaseColorFactorsAreSRGB = JsonUtils::GetBool(json, "BaseColorFactorsAreSRGB", settings.BaseColorFactorsAreSRGB);
			settings.ImportCameras = JsonUtils::GetBool(json, "ImportCameras", settings.ImportCameras);
			settings.ImportLights = JsonUtils::GetBool(json, "ImportLights", settings.ImportLights);
			settings.KeepPartNumbers = JsonUtils::GetBool(json, "KeepPartNumbers", settings.KeepPartNumbers);
			settings.ClipSteps = JsonUtils::GetBool(json, "ClipSteps", settings.ClipSteps);
			settings.LeftFoot = JsonUtils::GetString(json, "LeftFoot");
			settings.RightFoot = JsonUtils::GetString(json, "RightFoot");
			settings.MaxTextureSize = static_cast<uint32_t>(std::min<uint64_t>(JsonUtils::GetUInt(json, "MaxTextureSize", 0), TextureImporter::c_MaxImageDimension));
			if (const nlohmann::json* compression = JsonUtils::Find(json, "TextureCompression"))
			{
				const std::optional<TextureCompression> value = compression->is_string() ? TextureCompressionFromString(compression->get<std::string>()) : std::nullopt;
				if (value)
					settings.Compression = *value;
				else
					warnings.push_back("TextureCompression must be Auto or Uncompressed; using Auto");
			}
			if (const nlohmann::json* quality = JsonUtils::Find(json, "TextureQuality"))
			{
				const std::optional<TextureQuality> value = quality->is_string() ? TextureQualityFromString(quality->get<std::string>()) : std::nullopt;
				if (value)
					settings.Quality = *value;
				else
					warnings.push_back("TextureQuality must be High or Fast; using High");
			}
			settings.IncludeNodes = ReadNodePatterns(json, "IncludeNodes", &warnings);
			settings.ExcludeNodes = ReadNodePatterns(json, "ExcludeNodes", &warnings);
			return settings;
		}

		const char* ResultToString(cgltf_result result)
		{
			switch (result)
			{
				case cgltf_result_success:         return "success";
				case cgltf_result_data_too_short:  return "data too short";
				case cgltf_result_unknown_format:  return "unknown format";
				case cgltf_result_invalid_json:    return "invalid JSON";
				case cgltf_result_invalid_gltf:    return "invalid glTF";
				case cgltf_result_invalid_options: return "invalid options";
				case cgltf_result_file_not_found:  return "file not found";
				case cgltf_result_io_error:        return "I/O error";
				case cgltf_result_out_of_memory:   return "out of memory";
				case cgltf_result_legacy_gltf:     return "glTF 1.0 is not supported";
				default:                           return "unknown error";
			}
		}

		// Checked arithmetic for sizes declared by the file.
		bool CheckedMultiplyAdd(uint64_t a, uint64_t b, uint64_t c, uint64_t& outResult)
		{
			if (b != 0 && a > (std::numeric_limits<uint64_t>::max() - c) / b)
				return false;
			outResult = a * b + c;
			return true;
		}

		bool IsSupportedImageData(const std::vector<uint8_t>& data)
		{
			// glTF images are PNG or JPEG; other decoders are not exposed to model files.
			static constexpr uint8_t c_PNGSignature[] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
			const bool png = data.size() >= sizeof(c_PNGSignature) && std::memcmp(data.data(), c_PNGSignature, sizeof(c_PNGSignature)) == 0;
			const bool jpeg = data.size() >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF;
			return png || jpeg;
		}

		// cgltf reads external buffers through these callbacks: paths are UTF-8 and must stay inside the asset
		// directory (also through symbolic links), so a model cannot pull arbitrary files into the project.
		struct FileReadContext
		{
			const ImportContext* Context = nullptr;
			ImportResult* Result = nullptr;
		};

		cgltf_result ReadFile(const cgltf_memory_options*, const cgltf_file_options* fileOptions, const char* path, cgltf_size* size, void** outData)
		{
			// No exception may cross cgltf's C frames.
			try
			{
				const auto* context = static_cast<const FileReadContext*>(fileOptions->user_data);
				if (!context->Context)
					return cgltf_result_file_not_found; // A document that may name no files (the keys of a clip)
				std::optional<std::vector<uint8_t>> bytes = ReadImportDependency(*context->Context, *context->Result, FileSystem::FromUTF8(path));
				if (!bytes)
					return cgltf_result_file_not_found;

				// cgltf asks for the declared byte length (0 or no size = whole file) and trusts the result: a shorter
				// file fails.
				const size_t requested = size ? *size : 0;
				if (requested > bytes->size())
					return cgltf_result_data_too_short;
				const size_t count = requested != 0 ? requested : bytes->size();
				void* data = std::malloc(std::max<size_t>(count, 1));
				if (!data)
					return cgltf_result_out_of_memory;
				if (count != 0)
					std::memcpy(data, bytes->data(), count);
				if (size)
					*size = count;
				*outData = data;
				return cgltf_result_success;
			}
			catch (...)
			{
				return cgltf_result_io_error;
			}
		}

		void ReleaseFile(const cgltf_memory_options*, const cgltf_file_options*, void* data)
		{
			std::free(data);
		}

		// A node's name as its entity is named.
		std::string GetNodeName(const char* name, cgltf_size index)
		{
			return name && name[0] ? std::string(name) : fmt::format("Node{}", index);
		}

		// The nodes the model's hierarchy starts from: the scene's (or, without one, every node without a parent).
		std::vector<const cgltf_node*> FindRootNodes(const cgltf_data& data)
		{
			std::vector<const cgltf_node*> roots;
			const cgltf_scene* gltfScene = data.scene ? data.scene : (data.scenes_count > 0 ? &data.scenes[0] : nullptr);
			if (gltfScene)
			{
				for (cgltf_size index = 0; index < gltfScene->nodes_count; index++)
					roots.push_back(gltfScene->nodes[index]);
			}
			else
			{
				for (cgltf_size index = 0; index < data.nodes_count; index++)
				{
					if (!data.nodes[index].parent)
						roots.push_back(&data.nodes[index]);
				}
			}
			return roots;
		}

		// The hierarchy in the order the import walks it (GltfImport::AddHierarchy): depth first from the roots, each node once
		// (a node listed again is skipped), no deeper than c_MaxHierarchyDepth levels (deeper files fail to import).
		std::vector<GltfNodeInfo> ListNodes(const cgltf_data& data)
		{
			struct PendingNode
			{
				const cgltf_node* Node;
				uint32_t Parent;
				uint32_t Depth;
			};
			std::vector<GltfNodeInfo> nodes;
			std::vector<PendingNode> stack;
			const std::vector<const cgltf_node*> roots = FindRootNodes(data);
			for (auto it = roots.rbegin(); it != roots.rend(); ++it)
				stack.push_back(PendingNode { *it, GltfNodeInfo::c_NoParent, 0 });
			std::vector<uint8_t> visited(data.nodes_count, 0);
			while (!stack.empty())
			{
				const PendingNode pending = stack.back();
				stack.pop_back();
				const cgltf_size index = cgltf_node_index(&data, pending.Node);
				if (index >= data.nodes_count || visited[index] || pending.Depth >= c_MaxHierarchyDepth)
					continue;
				visited[index] = 1;
				const cgltf_node& node = *pending.Node;
				GltfNodeInfo& info = nodes.emplace_back();
				info.Name = GetNodeName(node.name, index);
				info.Index = static_cast<uint32_t>(index);
				info.Parent = pending.Parent;
				info.Depth = pending.Depth;
				info.Mesh = node.mesh != nullptr;
				info.Camera = node.camera != nullptr;
				info.Light = node.light != nullptr;
				const uint32_t row = static_cast<uint32_t>(nodes.size() - 1);
				for (cgltf_size child = node.children_count; child > 0; child--)
					stack.push_back(PendingNode { node.children[child - 1], row, pending.Depth + 1 });
			}
			return nodes;
		}

#if ST_WITH_ANIMATION
		// A file's clips with their keys: an animation's name where only one has it, else its index.
		std::vector<ModelOwnClip> ListClips(const cgltf_data& data)
		{
			std::map<std::string_view, uint32_t> nameCounts;
			for (cgltf_size index = 0; index < data.animations_count; index++)
			{
				if (const char* name = data.animations[index].name; name && name[0])
					nameCounts[name]++;
			}
			std::vector<ModelOwnClip> clips;
			clips.reserve(data.animations_count);
			for (cgltf_size index = 0; index < data.animations_count; index++)
			{
				const char* name = data.animations[index].name;
				const bool named = name && name[0];
				ModelOwnClip clip;
				clip.Key = named && nameCounts[name] == 1 ? std::string(name) : std::to_string(index);
				clip.Name = named ? std::string(name) : fmt::format("Animation{}", index);
				clips.push_back(std::move(clip));
			}
			return clips;
		}
#endif

		struct CgltfDataDeleter
		{
			void operator()(cgltf_data* data) const { cgltf_free(data); }
		};

		TextureWrap ToTextureWrap(cgltf_wrap_mode mode)
		{
			switch (mode)
			{
				case cgltf_wrap_mode_clamp_to_edge:   return TextureWrap::Clamp;
				case cgltf_wrap_mode_mirrored_repeat: return TextureWrap::Mirror;
				default:                              return TextureWrap::Repeat;
			}
		}

		class GltfImport
		{
			// An imported mesh: its handle, and whether it was imported with a skin.
			struct MeshImport
			{
				AssetHandle Handle = UUID::Null();
				bool Skinned = false;
			};

#if ST_WITH_ANIMATION
			// A clip the model has, and what became of it (null: left out).
			struct ImportedClip
			{
				const ModelClipFile::ListedClip* Listed;
				Ref<AnimationClip> Clip;
				ModelClipOrigin Origin; // What it was made from: the model's own animation where Blender's keys could not be used
			};
#endif
		public:
			GltfImport(const ImportContext& context, ImportResult& result)
				: m_Context(context), m_Result(result)
			{
			}

			bool Run(std::string* outError)
			{
				m_Settings = ReadSettings(m_Context.Settings, m_Result.Warnings);
				if (!Load(outError))
					return false;
				NumberParts();

				// A cancelled import stops between a model's materials (whose textures take the longest) and meshes.
				if (m_Settings.ImportMaterials)
				{
					for (cgltf_size index = 0; index < m_Data->materials_count; index++)
					{
						if (m_Context.IsCancelled())
							return Fail(outError, "cancelled");
						ImportMaterial(index);
					}
				}

#if ST_WITH_ANIMATION
				// The skeleton first: skinned meshes bind to its joints.
				ImportSkeleton();
#endif

				for (cgltf_size index = 0; index < m_Data->meshes_count; index++)
				{
					if (m_Context.IsCancelled())
						return Fail(outError, "cancelled");
					if (m_MeshLeftOut[index])
						continue;
					// One mesh per skin it is drawn with (glTF lets nodes draw a mesh with different skins, or without one).
					const std::vector<const cgltf_skin*>& skins = m_MeshSkins[index];
					const uint32_t number = m_Parts->Get(ModelPartKind::Mesh, index);
					for (size_t use = 0; use < skins.size(); use++)
					{
						const std::string key = use == 0 ? fmt::format("Mesh/{}", number)
							: fmt::format("Mesh/{}/{}", number, skins[use] ? fmt::format("Skin/{}", cgltf_skin_index(m_Data.get(), skins[use])) : std::string("Rigid"));
						ImportMesh(index, skins[use], key);
					}
				}

#if ST_WITH_ANIMATION
				if (m_Context.IsCancelled())
					return Fail(outError, "cancelled");
				ImportAnimations();
#endif

				if (m_Context.IsCancelled())
					return Fail(outError, "cancelled");
				if (!BuildModel(outError))
					return false;
				m_Result.Details = m_Parts->GetDetails();
				m_Result.PartNumbers = m_Parts->GetTable();
				if (std::string warning = m_Parts->GetWarning(); !warning.empty())
					m_Result.Warnings.push_back(std::move(warning));
#if ST_WITH_ANIMATION
				if (m_Skeleton)
				{
					CheckRestPose();
					CheckClipLengths();
					CheckStrayMeshes();
				}
#endif

				for (const std::string& feature : m_SkippedFeatures)
					m_Result.Warnings.push_back(fmt::format("Not imported: {}", feature));
				return true;
			}

#if ST_WITH_ANIMATION
			// Whether Blender cut the clips to its scene's frames (ResampledClipCheck).
			void CheckClipLengths()
			{
				std::vector<ResampledClipCheck::ModelClip> clips;
				for (const auto& [key, clip] : m_OwnClips)
					clips.push_back({ clip->GetName(), clip.get() });
				if (std::string warning = ResampledClipCheck::Run(*m_Skeleton, clips, m_Data->asset.generator ? m_Data->asset.generator : ""); !warning.empty())
					Warn(warning);
			}

			// Whether a character came with a mesh that is none of it, as the cube every new scene of Blender starts with: a mesh at the
			// top of the file that no bone moves, no clip and no skin. A file with many of them is a scene, not a character.
			void CheckStrayMeshes()
			{
				constexpr size_t c_MostStrays = 3;
				bool character = false;
				std::vector<uint8_t> moved(m_Data->nodes_count, 0); // By an animation, or a joint
				for (cgltf_size index = 0; index < m_Data->nodes_count; index++)
				{
					const cgltf_node& node = m_Data->nodes[index];
					character = character || (node.mesh && node.skin && m_NodeSelection[index] == GltfNodeSelection::Imported && HasSkinAttributes(*node.mesh));
				}
				if (!character)
					return;
				for (const cgltf_skin& skin : std::span(m_Data->skins, m_Data->skins_count))
				{
					for (cgltf_size joint = 0; joint < skin.joints_count; joint++)
						moved[cgltf_node_index(m_Data.get(), skin.joints[joint])] = 1;
				}
				for (const cgltf_animation& animation : std::span(m_Data->animations, m_Data->animations_count))
				{
					for (cgltf_size channel = 0; channel < animation.channels_count; channel++)
					{
						if (const cgltf_node* target = animation.channels[channel].target_node)
							moved[cgltf_node_index(m_Data.get(), target)] = 1;
					}
				}
				std::vector<std::string> strays;
				for (const cgltf_node* root : GetRootNodes())
				{
					if (!root->mesh || GetSelection(*root) != GltfNodeSelection::Imported)
						continue;
					bool alone = true;
					std::vector<const cgltf_node*> open { root };
					for (size_t index = 0; index < open.size() && alone; index++)
					{
						const cgltf_node& node = *open[index];
						alone = !node.skin && !moved[cgltf_node_index(m_Data.get(), &node)] && open.size() <= m_Data->nodes_count;
						open.insert(open.end(), node.children, node.children + node.children_count);
					}
					if (alone)
						strays.push_back(StringUtils::MakeValidUTF8(GetNodeName(root->name, cgltf_node_index(m_Data.get(), root))));
				}
				if (strays.empty() || strays.size() > c_MostStrays)
					return;
				for (const std::string& stray : strays)
				{
					const bool cube = stray == "Cube";
					Warn(fmt::format("'{}' is a mesh beside the armature and no part of the character, but comes into every scene with it{}. Delete it in Blender and export again, or write "
						"{} into Exclude Nodes", stray, cube ? ": it looks like the cube a new scene in Blender starts with" : "", stray));
				}
			}

			// Whether the bones are in the pose they were in (RestPoseCheck).
			void CheckRestPose()
			{
				std::vector<RestPoseCheck::ModelClip> clips;
				for (const auto& [key, clip] : m_OwnClips)
					clips.push_back({ key, clip.get() });
				RestPoseCheck::Import import;
				import.Joints = m_Skeleton.get();
				import.Scale = m_Settings.Scale;
				import.Generator = m_Data->asset.generator ? m_Data->asset.generator : "";
				import.Clips = clips;
				import.Last = m_Context.LastDetails && m_Context.LastDetails->is_object() ? JsonUtils::Find(*m_Context.LastDetails, "RestPose") : nullptr;
				import.ReadLastSubAsset = m_Context.ReadLastSubAsset;
				import.Accept = m_Context.SameFileRequested;
				std::string warning;
				m_Result.Details["RestPose"] = RestPoseCheck::Run(import, warning);
				if (!warning.empty())
					m_Result.Warnings.push_back(std::move(warning));
			}
#endif

			// Only the clips (AssetImporter::ImportCompanions).
			bool RunClips(std::string* outError)
			{
				m_Settings = ReadSettings(m_Context.Settings, m_Result.Warnings);
				if (!Load(outError))
					return false;
				NumberParts();
#if ST_WITH_ANIMATION
				ImportSkeleton(); // The clips' joints
				m_Result.SubAssets.clear();
				ImportAnimations();
#endif
				return !m_Context.IsCancelled() || Fail(outError, "cancelled");
			}

#if ST_WITH_ANIMATION
			// The clip in a .glb that Blender exported, its channels named after the file's nodes (GltfImporter::ReadClip).
			Ref<AnimationClip> RunClip(std::span<const uint8_t> glb, const std::string& action, std::string* outError)
			{
				m_FileData.assign(glb.begin(), glb.end());
				std::string reason;
				if (!Parse(reason))
				{
					Fail(outError, reason);
					return nullptr;
				}
				if (m_Data->animations_count == 0)
				{
					Fail(outError, "it has no animation");
					return nullptr;
				}
				std::vector<JointIndex> nodeJoints(m_Data->nodes_count, c_NoJoint);
				for (cgltf_size node = 0; node < m_Data->nodes_count && node < c_NoJoint; node++)
				{
					if (!m_Data->nodes[node].name)
						continue;
					nodeJoints[node] = static_cast<JointIndex>(m_JointNames.size());
					m_JointNames.emplace_back(m_Data->nodes[node].name);
				}
				Ref<AnimationClip> clip = CreateClip(action, *m_Data, FindAction(action), nodeJoints);
				if (!clip)
					Fail(outError, m_Warnings->empty() ? std::string("its animation cannot be used") : m_Warnings->back());
				return clip;
			}
#endif
		private:
			bool Load(std::string* outError)
			{
				std::optional<std::vector<uint8_t>> fileData = ReadImportSource(m_Context);
				if (!fileData)
					return Fail(outError, "cannot read the file");
				// cgltf references the binary chunk of .glb files in place: the bytes must outlive the parsed data.
				m_FileData = std::move(*fileData);
				m_FileContext.Context = &m_Context;
				std::string reason;
				return Parse(reason) || Fail(outError, reason);
			}

			// Parses and validates m_FileData, which may name other files only when m_FileContext has a context.
			bool Parse(std::string& outReason)
			{
				auto fail = [&outReason](std::string reason)
				{
					outReason = std::move(reason);
					return false;
				};
				m_FileContext.Result = &m_Result;
				cgltf_options options = {};
				options.file.read = ReadFile;
				options.file.release = ReleaseFile;
				options.file.user_data = &m_FileContext;

				cgltf_data* data = nullptr;
				cgltf_result result = cgltf_parse(&options, m_FileData.data(), m_FileData.size(), &data);
				m_Data.reset(data);
				if (result != cgltf_result_success)
					return fail(fmt::format("parsing failed ({})", ResultToString(result)));

				for (cgltf_size index = 0; index < m_Data->extensions_required_count; index++)
				{
					const std::string_view extension = m_Data->extensions_required[index];
					if (std::find(std::begin(c_SupportedExtensions), std::end(c_SupportedExtensions), extension) == std::end(c_SupportedExtensions))
						return fail(fmt::format("requires the unsupported extension {}", extension));
				}
				for (cgltf_size index = 0; index < m_Data->extensions_used_count; index++)
				{
					const std::string_view extension = m_Data->extensions_used[index];
					if (std::find(std::begin(c_SupportedExtensions), std::end(c_SupportedExtensions), extension) == std::end(c_SupportedExtensions))
						m_SkippedFeatures.insert(fmt::format("extension {}", extension));
				}

				const std::string sourcePath = FileSystem::ToUTF8(m_Context.SourcePath);
				result = cgltf_load_buffers(&options, m_Data.get(), sourcePath.c_str());
				if (result != cgltf_result_success)
					return fail(fmt::format("loading buffers failed ({}); referenced files must be inside the asset directory", ResultToString(result)));

				// cgltf_validate trusts declared sizes in its own (unchecked) arithmetic and walks every node's parent
				// chain: check the layout and bound the hierarchy first. Compressed views are decoded before anything reads them.
				std::string structureError;
				if (!DecodeCompressedViews(structureError) || !ValidateLayout(structureError))
					return fail(structureError);
				SelectNodes();
				CollectMeshSkins();
				if (!ValidateGeometryBudget(structureError) || !ValidateHierarchy(structureError))
					return fail(structureError);

				result = cgltf_validate(m_Data.get());
				if (result != cgltf_result_success)
					return fail(fmt::format("validation failed ({})", ResultToString(result)));

				m_Options = options;
				return true;
			}

			// The numbers the parts' handles are made from: the file's order, or by name what they were before (PartNumbers).
			void NumberParts()
			{
				const nlohmann::json last = m_Context.LastDetails.value_or(nlohmann::json());
				const PartNumbers::Sources sources = { last, !m_Context.LastDetails, m_Context.PartNumbers, m_Context.PartNumbersPulled,
					m_Data->asset.generator ? m_Data->asset.generator : "" };
				m_Parts.emplace(sources, m_Settings.KeepPartNumbers);
				const auto assign = [this](ModelPartKind kind, cgltf_size count, const auto& getName)
				{
					std::vector<std::string> names(count);
					for (cgltf_size index = 0; index < count; index++)
						names[index] = getName(index);
					m_Parts->Assign(kind, std::move(names));
				};
				const auto text = [](const char* name) { return std::string(name ? name : ""); };
				assign(ModelPartKind::Mesh, m_Data->meshes_count, [&](cgltf_size index) { return text(m_Data->meshes[index].name); });
				assign(ModelPartKind::Material, m_Data->materials_count, [&](cgltf_size index) { return text(m_Data->materials[index].name); });
				assign(ModelPartKind::Animation, m_Data->animations_count, [&](cgltf_size index) { return text(m_Data->animations[index].name); });
				assign(ModelPartKind::Image, m_Data->images_count, [&](cgltf_size index)
				{
					// An image without a name is known by its file's.
					const cgltf_image& image = m_Data->images[index];
					std::string name = text(image.name);
					if (name.empty() && image.uri && !std::string_view(image.uri).starts_with("data:"))
					{
						name = image.uri;
						name.resize(cgltf_decode_uri(name.data()));
						name = name.substr(name.find_last_of("/\\") + 1);
					}
					// Blender names an image by its file, and writes the name without the extension: only one of these, since what follows a
					// dot is otherwise a part of the name ("Wood.Normal", "Wood.001").
					for (const std::string_view extension : { ".png", ".jpg", ".jpeg", ".webp", ".ktx2" })
					{
						if (name.size() > extension.size() && StringUtils::ToLower(std::string_view(name).substr(name.size() - extension.size())) == extension)
						{
							name.resize(name.size() - extension.size());
							break;
						}
					}
					return name;
				});

				std::vector<uint8_t> joints(m_Data->nodes_count, 0);
				for (cgltf_size skin = 0; skin < m_Data->skins_count; skin++)
				{
					for (cgltf_size joint = 0; joint < m_Data->skins[skin].joints_count; joint++)
						joints[cgltf_node_index(m_Data.get(), m_Data->skins[skin].joints[joint])] = 1;
				}
				assign(ModelPartKind::Node, m_Data->nodes_count, [&](cgltf_size index)
				{
					const cgltf_node& node = m_Data->nodes[index];
					return fmt::format("{} {}", node.mesh ? "Mesh" : joints[index] ? "Joint" : "Node", text(node.name));
				});
			}

			// EXT_meshopt_compression: a view's data is stored compressed in another buffer (the view's own buffer is then only
			// a fallback, often without data). Each is checked against what the extension allows (meshoptimizer's decoders
			// assert on anything else) and decoded with meshoptimizer's decoders and filters into data of the view's own
			// (cgltf_buffer_view::data, which cgltf frees with the document and its accessors read instead of the buffer's).
			bool DecodeCompressedViews(std::string& outError)
			{
				uint64_t decodedBytes = 0;
				for (cgltf_size index = 0; index < m_Data->buffer_views_count; index++)
				{
					cgltf_buffer_view& view = m_Data->buffer_views[index];
					if (!view.has_meshopt_compression)
						continue;
					const cgltf_meshopt_compression& compression = view.meshopt_compression;
					uint64_t end = 0;
					if (!compression.buffer || !compression.buffer->data || !CheckedMultiplyAdd(compression.offset, 1, compression.size, end)
						|| end > compression.buffer->size)
					{
						outError = fmt::format("buffer view {} is compressed into data outside its buffer", index);
						return false;
					}
					uint64_t size = 0;
					if (!CheckedMultiplyAdd(compression.count, compression.stride, 0, size) || size != view.size || size == 0)
					{
						outError = fmt::format("buffer view {}: its compressed elements ({} of {} bytes) do not fill its {} bytes", index, compression.count,
							compression.stride, view.size);
						return false;
					}
					const bool indices = compression.mode == cgltf_meshopt_compression_mode_triangles || compression.mode == cgltf_meshopt_compression_mode_indices;
					bool valid = compression.mode == cgltf_meshopt_compression_mode_attributes || indices;
					if (compression.mode == cgltf_meshopt_compression_mode_attributes)
						valid = compression.stride % 4 == 0 && compression.stride <= 256;
					if (indices)
						valid = (compression.stride == 2 || compression.stride == 4) && compression.filter == cgltf_meshopt_compression_filter_none;
					if (compression.mode == cgltf_meshopt_compression_mode_triangles)
						valid = valid && compression.count % 3 == 0;
					if (compression.filter == cgltf_meshopt_compression_filter_octahedral)
						valid = valid && (compression.stride == 4 || compression.stride == 8);
					else if (compression.filter == cgltf_meshopt_compression_filter_quaternion)
						valid = valid && compression.stride == 8;
					else if (compression.filter == cgltf_meshopt_compression_filter_exponential)
						valid = valid && compression.stride % 4 == 0;
					else if (compression.filter != cgltf_meshopt_compression_filter_none)
						valid = false;
					if (!valid)
					{
						outError = fmt::format("buffer view {} is compressed with a mode, filter or element size EXT_meshopt_compression does not allow", index);
						return false;
					}
					decodedBytes += size;
					if (decodedBytes > c_MaxDecodedBytes)
					{
						outError = fmt::format("the compressed buffer views decode to more than {} MiB", c_MaxDecodedBytes >> 20);
						return false;
					}

					void* decoded = std::malloc(static_cast<size_t>(size));
					if (!decoded)
					{
						outError = fmt::format("out of memory decoding buffer view {}", index);
						return false;
					}
					view.data = decoded; // Freed by cgltf_free with the document (its default free function)
					const auto* source = static_cast<const unsigned char*>(compression.buffer->data) + compression.offset;
					const size_t count = static_cast<size_t>(compression.count);
					const size_t stride = static_cast<size_t>(compression.stride);
					const size_t sourceSize = static_cast<size_t>(compression.size);
					int status = -1;
					switch (compression.mode)
					{
						case cgltf_meshopt_compression_mode_attributes: status = meshopt_decodeVertexBuffer(decoded, count, stride, source, sourceSize); break;
						case cgltf_meshopt_compression_mode_triangles:  status = meshopt_decodeIndexBuffer(decoded, count, stride, source, sourceSize); break;
						case cgltf_meshopt_compression_mode_indices:    status = meshopt_decodeIndexSequence(decoded, count, stride, source, sourceSize); break;
						default: break;
					}
					if (status != 0)
					{
						outError = fmt::format("buffer view {} could not be decoded (EXT_meshopt_compression data is corrupt or of an unknown version)", index);
						return false;
					}
					switch (compression.filter)
					{
						case cgltf_meshopt_compression_filter_octahedral:  meshopt_decodeFilterOct(decoded, count, stride); break;
						case cgltf_meshopt_compression_filter_quaternion:  meshopt_decodeFilterQuat(decoded, count, stride); break;
						case cgltf_meshopt_compression_filter_exponential: meshopt_decodeFilterExp(decoded, count, stride); break;
						default: break;
					}
				}
				return true;
			}

			// Overflow-safe bounds checks of every buffer view and accessor against the loaded data.
			bool ValidateLayout(std::string& outError) const
			{
				// A buffer without data is only a compressed view's fallback (EXT_meshopt_compression) when every view on it was
				// decoded into data of its own.
				std::vector<bool> readFromBuffer(m_Data->buffers_count, false);
				for (cgltf_size index = 0; index < m_Data->buffer_views_count; index++)
				{
					const cgltf_buffer_view& view = m_Data->buffer_views[index];
					if (view.buffer && !view.data)
						readFromBuffer[cgltf_buffer_index(m_Data.get(), view.buffer)] = true;
				}
				for (cgltf_size index = 0; index < m_Data->buffers_count; index++)
				{
					const cgltf_buffer& buffer = m_Data->buffers[index];
					if (buffer.size > 0 && !buffer.data && readFromBuffer[index])
					{
						outError = fmt::format("buffer {} has no data", index);
						return false;
					}
				}

				for (cgltf_size index = 0; index < m_Data->buffer_views_count; index++)
				{
					const cgltf_buffer_view& view = m_Data->buffer_views[index];
					uint64_t end = 0;
					if (!view.buffer || !CheckedMultiplyAdd(view.offset, 1, view.size, end) || end > view.buffer->size)
					{
						outError = fmt::format("buffer view {} lies outside its buffer", index);
						return false;
					}
					if (view.stride != 0 && (view.stride < 4 || view.stride > 252 || view.stride % 4 != 0))
					{
						outError = fmt::format("buffer view {} has an invalid byte stride {}", index, view.stride);
						return false;
					}
				}

				auto fits = [](const cgltf_buffer_view* view, uint64_t offset, uint64_t stride, uint64_t count, uint64_t elementSize)
				{
					if (!view)
						return true;
					if (count == 0)
						return offset <= view->size;
					uint64_t extent = 0;
					return CheckedMultiplyAdd(stride, count - 1, elementSize, extent) && extent <= view->size && offset <= view->size - extent;
				};

				for (cgltf_size index = 0; index < m_Data->accessors_count; index++)
				{
					const cgltf_accessor& accessor = m_Data->accessors[index];
					const uint64_t elementSize = cgltf_calc_size(accessor.type, accessor.component_type);
					if (elementSize == 0 || accessor.count > c_MaxAccessorElements)
					{
						outError = fmt::format("accessor {} has an invalid type or too many elements ({})", index, accessor.count);
						return false;
					}

					const uint64_t stride = accessor.buffer_view && accessor.buffer_view->stride != 0 ? accessor.buffer_view->stride : elementSize;
					if (!fits(accessor.buffer_view, accessor.offset, stride, accessor.count, elementSize))
					{
						outError = fmt::format("accessor {} reads past the end of its buffer view", index);
						return false;
					}

					if (accessor.is_sparse)
					{
						// cgltf steps through the sparse values with the stride of the base view, while they are packed.
						if (stride != elementSize)
						{
							outError = fmt::format("sparse accessor {} on an interleaved buffer view is not supported", index);
							return false;
						}
						const cgltf_accessor_sparse& sparse = accessor.sparse;
						const uint64_t indexSize = cgltf_component_size(sparse.indices_component_type);
						if (sparse.count > accessor.count || indexSize == 0 || !sparse.indices_buffer_view || !sparse.values_buffer_view
							|| !fits(sparse.indices_buffer_view, sparse.indices_byte_offset, indexSize, sparse.count, indexSize)
							|| !fits(sparse.values_buffer_view, sparse.values_byte_offset, elementSize, sparse.count, elementSize))
						{
							outError = fmt::format("sparse accessor {} is out of range", index);
							return false;
						}
					}
				}
				return true;
			}

			// Limits the geometry the import expands: each primitive unpacks its accessors again (shared ones included)
			// and may unweld its triangles, so the vertices and triangle corners of all primitives are counted, once per skin a
			// mesh is drawn with (each is a mesh of its own).
			bool ValidateGeometryBudget(std::string& outError) const
			{
				uint64_t bufferBytes = 0;
				for (cgltf_size index = 0; index < m_Data->buffers_count; index++)
					bufferBytes += m_Data->buffers[index].size; // Loaded in memory, so the sum cannot overflow
				const uint64_t budget = std::min(c_MaxGeometryBudget, std::max(c_MinGeometryBudget, bufferBytes * c_GeometryBudgetPerBufferByte));

				uint64_t elements = 0;
				for (cgltf_size meshIndex = 0; meshIndex < m_Data->meshes_count; meshIndex++)
				{
					if (m_MeshLeftOut[meshIndex])
						continue;
					const cgltf_mesh& mesh = m_Data->meshes[meshIndex];
					// At most one per skin plus one without: bounded by the file's skins, so the product cannot overflow.
					const uint64_t uses = m_MeshSkins[meshIndex].size();
					if (uses > budget)
					{
						outError = fmt::format("a mesh is drawn with more skins than the file's data supports (limit {})", budget);
						return false;
					}
					for (cgltf_size primitiveIndex = 0; primitiveIndex < mesh.primitives_count; primitiveIndex++)
					{
						const cgltf_primitive& primitive = mesh.primitives[primitiveIndex];
						uint64_t vertexCount = 0;
						for (cgltf_size attribute = 0; attribute < primitive.attributes_count; attribute++)
						{
							if (primitive.attributes[attribute].type == cgltf_attribute_type_position && primitive.attributes[attribute].data)
								vertexCount = primitive.attributes[attribute].data->count;
						}
						const uint64_t indexCount = primitive.indices ? primitive.indices->count : vertexCount;
						// Strips and fans become lists: up to three corners per index.
						const uint64_t corners = primitive.type == cgltf_primitive_type_triangles ? indexCount : indexCount * 3;
						elements += (vertexCount + corners) * uses; // Each term is below 2^32 times the skins: no overflow before the check
						if (elements > budget)
						{
							outError = fmt::format("the meshes expand to more geometry than the file's data supports (limit {} vertices and corners)", budget);
							return false;
						}
					}
				}

				// Animation channels unpack their sampler's keys again (samplers may be shared), and skins their joints.
				for (cgltf_size animationIndex = 0; animationIndex < m_Data->animations_count; animationIndex++)
				{
					const cgltf_animation& animation = m_Data->animations[animationIndex];
					for (cgltf_size channelIndex = 0; channelIndex < animation.channels_count; channelIndex++)
					{
						const cgltf_animation_sampler* sampler = animation.channels[channelIndex].sampler;
						if (!sampler || !sampler->input || !sampler->output)
							continue;
						elements += sampler->input->count + sampler->output->count;
						if (elements > budget)
						{
							outError = fmt::format("the animations expand to more keys than the file's data supports (limit {} vertices, corners and keys)", budget);
							return false;
						}
					}
				}
				for (cgltf_size skinIndex = 0; skinIndex < m_Data->skins_count; skinIndex++)
				{
					elements += m_Data->skins[skinIndex].joints_count;
					if (elements > budget)
					{
						outError = fmt::format("the skins list more joints than the file's data supports (limit {})", budget);
						return false;
					}
				}
				return true;
			}

			// Rejects more nodes than the model's scene can hold (an entity per node below the model's root) and parent chains
			// deeper than the hierarchy limit, which includes cycles (depths are memoized: linear).
			bool ValidateHierarchy(std::string& outError) const
			{
				if (m_Data->nodes_count >= Scene::c_MaxEntities)
				{
					outError = fmt::format("the file has {} nodes; a model holds at most {}", m_Data->nodes_count, Scene::c_MaxEntities - 1);
					return false;
				}

				std::vector<uint32_t> depths(m_Data->nodes_count, 0); // 0 = not known yet
				std::vector<cgltf_size> chain;
				for (cgltf_size index = 0; index < m_Data->nodes_count; index++)
				{
					chain.clear();
					uint32_t depth = 0;
					for (const cgltf_node* node = &m_Data->nodes[index]; node; node = node->parent)
					{
						const cgltf_size nodeIndex = cgltf_node_index(m_Data.get(), node);
						if (depths[nodeIndex] != 0)
						{
							depth = depths[nodeIndex];
							break;
						}
						chain.push_back(nodeIndex);
						if (chain.size() > c_MaxHierarchyDepth)
						{
							outError = fmt::format("the node hierarchy is cyclic or deeper than {} levels", c_MaxHierarchyDepth);
							return false;
						}
					}

					for (auto it = chain.rbegin(); it != chain.rend(); ++it)
						depths[*it] = ++depth;
					if (depth > c_MaxHierarchyDepth)
					{
						outError = fmt::format("the node hierarchy is cyclic or deeper than {} levels", c_MaxHierarchyDepth);
						return false;
					}
				}
				return true;
			}

			bool Fail(std::string* outError, const std::string& message) const
			{
				if (outError)
					*outError = fmt::format("{}: {}", FileSystem::ToUTF8(m_Context.SourcePath.filename()), message);
				return false;
			}

			void Warn(const std::string& message)
			{
				m_Warnings->push_back(message);
			}

			std::string GetName(const char* name, std::string_view kind, cgltf_size index) const
			{
				return name && name[0] ? std::string(name) : fmt::format("{}{}", kind, index);
			}

			////////////////////////////////////////////////////////////////////////////////
			// Textures and materials
			////////////////////////////////////////////////////////////////////////////////

			bool ReadImage(const cgltf_image& image, std::vector<uint8_t>& outData, std::string& outError)
			{
				if (image.buffer_view)
				{
					const cgltf_buffer_view& view = *image.buffer_view;
					const uint8_t* begin = cgltf_buffer_view_data(&view); // Range validated in ValidateLayout
					if (!begin)
					{
						outError = "image's buffer view has no data";
						return false;
					}
					outData.assign(begin, begin + view.size);
				}
				else if (!image.uri)
				{
					outError = "image has neither a URI nor a buffer view";
					return false;
				}
				else if (std::string_view uri = image.uri; uri.rfind("data:", 0) == 0)
				{
					const size_t comma = uri.find(',');
					if (comma == std::string_view::npos || uri.substr(0, comma).find(";base64") == std::string_view::npos)
					{
						outError = "only base64 data URIs are supported";
						return false;
					}
					const std::string_view base64 = uri.substr(comma + 1);
					size_t padding = 0;
					if (!base64.empty() && base64.back() == '=')
						padding = base64.size() >= 2 && base64[base64.size() - 2] == '=' ? 2 : 1;
					const size_t size = base64.size() / 4 * 3 - std::min(padding, base64.size() / 4 * 3);
					void* decoded = nullptr;
					if (size == 0 || cgltf_load_buffer_base64(&m_Options, size, base64.data(), &decoded) != cgltf_result_success)
					{
						outError = "invalid base64 image data";
						return false;
					}
					const uint8_t* begin = static_cast<const uint8_t*>(decoded);
					outData.assign(begin, begin + size);
					std::free(decoded);
				}
				else
				{
					if (uri.find("://") != std::string_view::npos)
					{
						outError = fmt::format("image URI '{}' is not a relative file path", uri);
						return false;
					}

					std::string decodedUri(uri);
					decodedUri.resize(cgltf_decode_uri(decodedUri.data()));
					const std::filesystem::path path = m_Context.SourcePath.parent_path() / FileSystem::FromUTF8(decodedUri);
					std::optional<std::vector<uint8_t>> bytes = ReadImportDependency(m_Context, m_Result, path);
					if (!bytes)
					{
						outError = fmt::format("image '{}' is missing, unreadable or outside the asset directory", decodedUri);
						return false;
					}
					outData = std::move(*bytes);
				}

				if (!IsSupportedImageData(outData))
				{
					outError = "image is not PNG or JPEG";
					return false;
				}
				return true;
			}

			// Decodes the texture of a material slot (once per image, usage and sampler) and returns its handle.
			AssetHandle ImportTexture(const cgltf_texture_view& view, TextureUsage usage, std::string_view slot, const std::string& materialName)
			{
				if (!view.texture)
					return UUID::Null();
				const cgltf_texture& texture = *view.texture;
				// KHR_texture_transform may select another coordinate set than the texture view itself.
				const cgltf_int texCoordSet = view.has_transform && view.transform.has_texcoord ? view.transform.texcoord : view.texcoord;
				if (texCoordSet != 0)
				{
					// Only TEXCOORD_0 is imported: sampling with the wrong coordinates would look broken.
					Warn(fmt::format("Material '{}': {} texture uses TEXCOORD_{}, which is not imported; texture skipped", materialName, slot, texCoordSet));
					return UUID::Null();
				}
				if (!texture.image)
				{
					Warn(fmt::format("Material '{}': {} texture has no image (KHR_texture_basisu and EXT_texture_webp images are not supported)", materialName, slot));
					return UUID::Null();
				}

				const cgltf_size imageIndex = cgltf_image_index(m_Data.get(), texture.image);
				TextureImportSettings settings;
				settings.Usage = usage;
				settings.MaxSize = m_Settings.MaxTextureSize;
				settings.Compression = m_Settings.Compression;
				settings.Quality = m_Settings.Quality;
				if (texture.sampler)
				{
					settings.Wrap = ToTextureWrap(texture.sampler->wrap_s);
					if (texture.sampler->wrap_t != texture.sampler->wrap_s)
						m_SkippedFeatures.insert("different horizontal and vertical texture wrap modes");
					settings.Filter = texture.sampler->mag_filter == cgltf_filter_type_nearest ? TextureFilter::Nearest : TextureFilter::Linear;
				}

				const std::string key = fmt::format("Texture/{}/{}/{}{}", m_Parts->Get(ModelPartKind::Image, imageIndex), TextureUsageToString(usage),
					static_cast<int>(settings.Wrap), static_cast<int>(settings.Filter));
				auto existing = m_TextureHandles.find(key);
				if (existing != m_TextureHandles.end())
					return existing->second;

				std::vector<uint8_t> encoded;
				std::string error;
				Ref<Texture> decoded;
				const std::string imageName = GetName(texture.image->name, "Image", imageIndex);
				if (ReadImage(*texture.image, encoded, error))
					decoded = TextureImporter::Decode(encoded, settings, imageName, &error, m_Context.Cancel);
				if (!decoded && m_Context.IsCancelled())
					return UUID::Null(); // Run fails the import before anything uses the slot
				if (!decoded)
				{
					Warn(fmt::format("Material '{}': {} texture '{}' skipped: {}", materialName, slot, imageName, error));
					m_TextureHandles[key] = UUID::Null();
					return UUID::Null();
				}

				ImportedSubAsset subAsset;
				subAsset.Key = key;
				subAsset.Name = fmt::format("{} ({})", imageName, TextureUsageToString(usage));
				subAsset.Type = AssetType::Texture;
				subAsset.Data = decoded->Serialize();
				m_Result.SubAssets.push_back(std::move(subAsset));

				const AssetHandle handle = DeriveSubAssetHandle(m_Context.Handle, key);
				m_TextureHandles[key] = handle;
				return handle;
			}

			void ImportMaterial(cgltf_size index)
			{
				const cgltf_material& source = m_Data->materials[index];
				const std::string name = GetName(source.name, "Material", index);
				MaterialProperties properties;

				if (source.has_pbr_specular_glossiness && !source.has_pbr_metallic_roughness)
					Warn(fmt::format("Material '{}' uses the specular-glossiness workflow, which is not supported; using metallic-roughness defaults", name));

				const cgltf_pbr_metallic_roughness& pbr = source.pbr_metallic_roughness;
				properties.BaseColor = glm::make_vec4(pbr.base_color_factor);
				// Some exporters (Kenney's kits among them) write sRGB-encoded bytes where glTF expects linear factors: the setting
				// decodes them (the alpha is linear either way).
				if (m_Settings.BaseColorFactorsAreSRGB)
				{
					for (int channel = 0; channel < 3; channel++)
					{
						const float encoded = std::clamp(properties.BaseColor[channel], 0.0f, 1.0f);
						properties.BaseColor[channel] = encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
					}
				}
				properties.Metallic = std::clamp(pbr.metallic_factor, 0.0f, 1.0f);
				properties.Roughness = std::clamp(pbr.roughness_factor, 0.0f, 1.0f);
				properties.EmissiveColor = glm::make_vec3(source.emissive_factor);
				properties.EmissiveIntensity = source.has_emissive_strength ? source.emissive_strength.emissive_strength : 1.0f;
				properties.DoubleSided = source.double_sided;
				properties.Unlit = source.unlit;
				switch (source.alpha_mode)
				{
					case cgltf_alpha_mode_mask:  properties.AlphaMode = MaterialAlphaMode::Mask; break;
					case cgltf_alpha_mode_blend: properties.AlphaMode = MaterialAlphaMode::Blend; break;
					default:                     properties.AlphaMode = MaterialAlphaMode::Opaque; break;
				}
				properties.AlphaCutoff = std::clamp(source.alpha_cutoff, 0.0f, 1.0f);

				properties.BaseColorMap = ImportTexture(pbr.base_color_texture, TextureUsage::Color, "base color", name);
				// glTF packs roughness in green and metallic in blue: the maps' default channels (occlusion's is red).
				properties.RoughnessMap = ImportTexture(pbr.metallic_roughness_texture, TextureUsage::Data, "metallic-roughness", name);
				properties.MetallicMap = properties.RoughnessMap;
				properties.NormalMap = ImportTexture(source.normal_texture, TextureUsage::NormalMap, "normal", name);
				if (source.normal_texture.texture)
					properties.NormalScale = source.normal_texture.scale;
				properties.OcclusionMap = ImportTexture(source.occlusion_texture, TextureUsage::Data, "occlusion", name);
				if (source.occlusion_texture.texture)
					properties.OcclusionStrength = std::clamp(source.occlusion_texture.scale, 0.0f, 1.0f);
				properties.EmissiveMap = ImportTexture(source.emissive_texture, TextureUsage::Color, "emissive", name);
				ImportClearcoatAndTransmission(source, name, properties);

				// Strata materials have one UV transform; it comes from the base color texture (the common case).
				const cgltf_texture_view& transformSource = pbr.base_color_texture.texture ? pbr.base_color_texture : source.normal_texture;
				if (transformSource.has_transform)
				{
					properties.UVTiling = glm::make_vec2(transformSource.transform.scale);
					properties.UVOffset = glm::make_vec2(transformSource.transform.offset);
					if (transformSource.transform.rotation != 0.0f)
						m_SkippedFeatures.insert("texture coordinate rotation (KHR_texture_transform)");
				}

				const std::string key = fmt::format("Material/{}", m_Parts->Get(ModelPartKind::Material, index));
				ImportedSubAsset subAsset;
				subAsset.Key = key;
				subAsset.Name = name;
				subAsset.Type = AssetType::Material;
				const std::string document = JsonUtils::Dump(Material::Create(properties)->Serialize(), 1, '\t');
				subAsset.Data.assign(document.begin(), document.end());
				m_Result.SubAssets.push_back(std::move(subAsset));
				m_MaterialHandles[&source] = DeriveSubAssetHandle(m_Context.Handle, key);
			}

			// KHR_materials_clearcoat, _transmission, _volume and _ior: the coat's factors and maps (strength in red, roughness in
			// green, a normal map), transmission with its map (red), the volume's thickness and attenuation and the index of
			// refraction.
			void ImportClearcoatAndTransmission(const cgltf_material& source, const std::string& name, MaterialProperties& properties)
			{
				if (source.has_clearcoat)
				{
					const cgltf_clearcoat& coat = source.clearcoat;
					properties.Clearcoat = std::clamp(coat.clearcoat_factor, 0.0f, 1.0f);
					properties.ClearcoatRoughness = std::clamp(coat.clearcoat_roughness_factor, 0.0f, 1.0f);
					properties.ClearcoatMap = ImportTexture(coat.clearcoat_texture, TextureUsage::Data, "clearcoat", name);
					properties.ClearcoatRoughnessMap = ImportTexture(coat.clearcoat_roughness_texture, TextureUsage::Data, "clearcoat roughness", name);
					properties.ClearcoatNormalMap = ImportTexture(coat.clearcoat_normal_texture, TextureUsage::NormalMap, "clearcoat normal", name);
					// The coat's normal map is read at its full strength.
					if (coat.clearcoat_normal_texture.texture && coat.clearcoat_normal_texture.scale != 1.0f)
						m_SkippedFeatures.insert("clearcoat normal texture scale (KHR_materials_clearcoat)");
				}
				if (source.has_transmission)
				{
					properties.Transmission = std::clamp(source.transmission.transmission_factor, 0.0f, 1.0f);
					properties.TransmissionMap = ImportTexture(source.transmission.transmission_texture, TextureUsage::Data, "transmission", name);
				}
				if (source.has_volume)
				{
					const cgltf_volume& volume = source.volume;
					properties.Thickness = std::isfinite(volume.thickness_factor) ? std::max(volume.thickness_factor, 0.0f) : 0.0f;
					if (volume.thickness_texture.texture)
						m_SkippedFeatures.insert("thickness texture (KHR_materials_volume)");
					properties.AttenuationColor = glm::clamp(glm::make_vec3(volume.attenuation_color), glm::vec3(0.0f), glm::vec3(1.0f));
					// glTF's default distance is infinite: nothing absorbed, which Strata writes as 0.
					const float distance = volume.attenuation_distance;
					properties.AttenuationDistance = std::isfinite(distance) && distance > 0.0f && distance < c_Unbounded ? distance : 0.0f;
				}
				if (source.has_ior)
				{
					// 0 is glTF's value for a specular reflectance of 1, which the material model has no index for.
					const float ior = source.ior.ior;
					if (std::isfinite(ior) && ior >= 1.0f)
					{
						properties.IOR = std::min(ior, c_MaxImportedIOR);
						if (ior > c_MaxImportedIOR)
							m_SkippedFeatures.insert(fmt::format("index of refraction {} (KHR_materials_ior; {} is used)", ior, c_MaxImportedIOR));
					}
					else
						m_SkippedFeatures.insert(fmt::format("index of refraction {} (KHR_materials_ior; 1 to {} are imported)", ior, c_MaxImportedIOR));
				}
				if (source.has_specular)
					ImportSpecular(source.specular, properties);
			}

			// KHR_materials_specular scales the dielectric's F0 by its color and its factor the whole specular lobe: Specular
			// takes their product (the color by its luminance), which keeps the head-on reflectance. Its maps and a tint, which
			// change what one sees, are named as skipped; the factor's darkening of grazing angles is not modeled either, but
			// is not named: Blender writes a factor for any Specular IOR Level, and the head-on reflectance, what that level
			// sets, comes through.
			void ImportSpecular(const cgltf_specular& specular, MaterialProperties& properties)
			{
				const glm::vec3 color = glm::make_vec3(specular.specular_color_factor);
				const float factor = specular.specular_factor;
				if (!std::isfinite(factor) || !std::isfinite(color.r) || !std::isfinite(color.g) || !std::isfinite(color.b) || factor < 0.0f
					|| glm::any(glm::lessThan(color, glm::vec3(0.0f))))
				{
					m_SkippedFeatures.insert("specular factors that are not finite or negative (KHR_materials_specular)");
					return;
				}
				const float luminance = glm::dot(color, glm::vec3(0.2126f, 0.7152f, 0.0722f));
				properties.Specular = std::min(factor * luminance, 25.0f);
				if (color.r != color.g || color.g != color.b)
					m_SkippedFeatures.insert("specular color tint (KHR_materials_specular; its luminance is used)");
				if (specular.specular_texture.texture || specular.specular_color_texture.texture)
					m_SkippedFeatures.insert("specular textures (KHR_materials_specular)");
			}

			AssetHandle GetMaterialHandle(const cgltf_material* material) const
			{
				if (!material)
					return BuiltinAssets::DefaultMaterial;
				auto it = m_MaterialHandles.find(material);
				return it != m_MaterialHandles.end() ? it->second : BuiltinAssets::DefaultMaterial;
			}

			////////////////////////////////////////////////////////////////////////////////
			// Skeleton and skins
			////////////////////////////////////////////////////////////////////////////////

			std::vector<const cgltf_node*> GetRootNodes() const
			{
				return FindRootNodes(*m_Data);
			}

			// What IncludeNodes and ExcludeNodes make of each node of the file (GltfImporter::SelectNodes); nodes outside the
			// hierarchy are imported, as before the settings existed.
			void SelectNodes()
			{
				std::vector<GltfNodeInfo> nodes = ListNodes(*m_Data);
				for (const std::string& pattern : GltfImporter::SelectNodes(nodes, m_Settings.IncludeNodes, m_Settings.ExcludeNodes))
					Warn(fmt::format("Include Nodes and Exclude Nodes: \"{}\" matches no node", pattern));
				m_NodeSelection.assign(m_Data->nodes_count, GltfNodeSelection::Imported);
				bool anyImported = nodes.empty();
				for (const GltfNodeInfo& node : nodes)
				{
					m_NodeSelection[node.Index] = node.Selection;
					anyImported = anyImported || node.Selection == GltfNodeSelection::Imported;
				}
				if (!anyImported)
					Warn("Include Nodes and Exclude Nodes leave out every node: the model is empty");
			}

			GltfNodeSelection GetSelection(const cgltf_node& node) const
			{
				return m_NodeSelection[cgltf_node_index(m_Data.get(), &node)];
			}

			static bool HasSkinAttributes(const cgltf_mesh& mesh)
			{
				for (cgltf_size primitive = 0; primitive < mesh.primitives_count; primitive++)
				{
					for (cgltf_size attribute = 0; attribute < mesh.primitives[primitive].attributes_count; attribute++)
					{
						if (mesh.primitives[primitive].attributes[attribute].type == cgltf_attribute_type_joints)
							return true;
					}
				}
				return false;
			}

			// Per mesh, the skins nodes draw it with, in node order (null: without a skin); one null entry for a mesh no node
			// draws. Meshes without joint attributes are always drawn without one. One pass over the nodes.
			void CollectMeshSkins()
			{
				m_MeshSkins.assign(m_Data->meshes_count, {});
				// A mesh that only nodes left out draw is not imported (one that no node draws still is).
				m_MeshLeftOut.assign(m_Data->meshes_count, 0);
				std::vector<int8_t> skinnable(m_Data->meshes_count, -1); // -1: not known yet
				for (cgltf_size index = 0; index < m_Data->nodes_count; index++)
				{
					const cgltf_node& node = m_Data->nodes[index];
					if (!node.mesh)
						continue;
					const cgltf_size meshIndex = cgltf_mesh_index(m_Data.get(), node.mesh);
					if (m_NodeSelection[index] != GltfNodeSelection::Imported)
					{
						m_MeshLeftOut[meshIndex] = m_MeshSkins[meshIndex].empty() ? 1 : 0;
						continue;
					}
					m_MeshLeftOut[meshIndex] = 0;
					if (skinnable[meshIndex] < 0)
						skinnable[meshIndex] = HasSkinAttributes(*node.mesh) ? 1 : 0;
#if ST_WITH_ANIMATION
					const cgltf_skin* skin = skinnable[meshIndex] ? node.skin : nullptr;
#else
					// Without the animation module skinned meshes are imported rigid, at their bind pose.
					if (skinnable[meshIndex] && node.skin)
						m_SkippedFeatures.insert("skins (the engine has no animation module)");
					const cgltf_skin* skin = nullptr;
#endif
					std::vector<const cgltf_skin*>& skins = m_MeshSkins[meshIndex];
					if (std::find(skins.begin(), skins.end(), skin) == skins.end())
						skins.push_back(skin);
				}
				for (std::vector<const cgltf_skin*>& skins : m_MeshSkins)
				{
					if (skins.empty())
						skins.push_back(nullptr);
				}
			}

			// A joint's rest transform, its translation in the model's units (the import scale is baked into the content).
			JointPose GetNodePose(const cgltf_node& node, cgltf_size nodeIndex)
			{
				JointPose pose;
				if (node.has_matrix)
				{
					if (!Math::DecomposeTransform(glm::make_mat4(node.matrix), pose.Translation, pose.Rotation, pose.Scale))
					{
						Warn(fmt::format("Node {} has a transform matrix that cannot be decomposed; its joint uses identity", nodeIndex));
						return JointPose();
					}
					pose.Translation *= m_Settings.Scale;
					return pose;
				}
				if (node.has_translation)
					pose.Translation = glm::make_vec3(node.translation) * m_Settings.Scale;
				if (node.has_rotation)
					pose.Rotation = AnimationMath::Normalize(glm::quat(node.rotation[3], node.rotation[0], node.rotation[1], node.rotation[2]));
				if (node.has_scale)
					pose.Scale = glm::make_vec3(node.scale);
				return pose;
			}

#if ST_WITH_ANIMATION
			// The model's skeleton ("Skeleton"): the joints of every skin and the nodes the animations move, with their ancestors
			// (whose transforms carry them), parents first in the order of the node hierarchy. Then each skin's joints in it and
			// its inverse bind matrices.
			void ImportSkeleton()
			{
				std::vector<uint8_t> inSkeleton(m_Data->nodes_count, 0);
				bool any = false;
				for (cgltf_size skinIndex = 0; skinIndex < m_Data->skins_count; skinIndex++)
				{
					const cgltf_skin& skin = m_Data->skins[skinIndex];
					for (cgltf_size joint = 0; joint < skin.joints_count; joint++)
					{
						inSkeleton[cgltf_node_index(m_Data.get(), skin.joints[joint])] = 1;
						any = true;
					}
				}
				for (cgltf_size animationIndex = 0; animationIndex < m_Data->animations_count; animationIndex++)
				{
					const cgltf_animation& animation = m_Data->animations[animationIndex];
					for (cgltf_size channel = 0; channel < animation.channels_count; channel++)
					{
						const cgltf_animation_channel& source = animation.channels[channel];
						if (source.target_node && source.target_path != cgltf_animation_path_type_weights && source.target_path != cgltf_animation_path_type_invalid)
						{
							inSkeleton[cgltf_node_index(m_Data.get(), source.target_node)] = 1;
							any = true;
						}
					}
				}
				if (!any)
					return;
				// Ancestors carry their descendants' transforms: they are joints too (ValidateHierarchy bounded the chains).
				for (cgltf_size index = 0; index < m_Data->nodes_count; index++)
				{
					if (!inSkeleton[index])
						continue;
					for (const cgltf_node* parent = m_Data->nodes[index].parent; parent; parent = parent->parent)
					{
						uint8_t& marked = inSkeleton[cgltf_node_index(m_Data.get(), parent)];
						if (marked)
							break;
						marked = 1;
					}
				}

				// Parents first: a walk of the hierarchy from the model's roots, then from the other parentless nodes (skins may
				// name nodes outside the scene).
				m_NodeJoints.assign(m_Data->nodes_count, c_NoJoint);
				std::vector<std::string> names;
				std::vector<JointIndex> parents;
				std::vector<JointPose> restPose;
				std::unordered_set<std::string> usedNames;
				std::vector<uint8_t> visited(m_Data->nodes_count, 0);
				std::vector<const cgltf_node*> starts = GetRootNodes();
				for (cgltf_size index = 0; index < m_Data->nodes_count; index++)
				{
					if (!m_Data->nodes[index].parent)
						starts.push_back(&m_Data->nodes[index]);
				}
				std::vector<const cgltf_node*> stack;
				for (const cgltf_node* start : starts)
				{
					stack.push_back(start);
					while (!stack.empty())
					{
						const cgltf_node* node = stack.back();
						stack.pop_back();
						const cgltf_size nodeIndex = cgltf_node_index(m_Data.get(), node);
						if (visited[nodeIndex])
							continue;
						visited[nodeIndex] = 1;
						if (!inSkeleton[nodeIndex])
							continue; // Below a node outside the skeleton nothing is in it (ancestors of joints are joints)
						if (names.size() >= Skeleton::c_MaxJoints)
						{
							Warn(fmt::format("The model's skeleton has more than {} joints; skins and animations are not imported", Skeleton::c_MaxJoints));
							m_NodeJoints.clear();
							return;
						}
						// Joint names are unique: clips bind to joints by name.
						std::string name = GetName(node->name, "Node", nodeIndex);
						if (!usedNames.insert(name).second)
						{
							name = fmt::format("{}_{}", name, m_Parts->Get(ModelPartKind::Node, nodeIndex));
							while (!usedNames.insert(name).second)
								name += "_";
						}
						m_NodeJoints[nodeIndex] = static_cast<JointIndex>(names.size());
						names.push_back(std::move(name));
						parents.push_back(node->parent ? m_NodeJoints[cgltf_node_index(m_Data.get(), node->parent)] : c_NoJoint);
						restPose.push_back(GetNodePose(*node, nodeIndex));
						for (cgltf_size child = node->children_count; child > 0; child--)
							stack.push_back(node->children[child - 1]);
					}
				}

				// Root motion moves the entity by the topmost joint of a skin (a character's hips or root bone).
				JointIndex rootMotionJoint = c_NoJoint;
				for (cgltf_size skinIndex = 0; skinIndex < m_Data->skins_count; skinIndex++)
				{
					const cgltf_skin& skin = m_Data->skins[skinIndex];
					for (cgltf_size joint = 0; joint < skin.joints_count; joint++)
						rootMotionJoint = std::min(rootMotionJoint, m_NodeJoints[cgltf_node_index(m_Data.get(), skin.joints[joint])]);
				}

				std::string error;
				m_JointNames = names; // Channels name their joints
				// Where each joint rests relative to the model's root: entities attached to joints start there.
				m_JointRestModel.assign(names.size(), glm::mat4(1.0f));
				for (size_t joint = 0; joint < names.size(); joint++)
				{
					const glm::mat4 local = AnimationMath::ToMatrix(restPose[joint]);
					m_JointRestModel[joint] = parents[joint] == c_NoJoint ? local : AnimationMath::MultiplyAffine(m_JointRestModel[parents[joint]], local);
				}
				Ref<Skeleton> skeleton = Skeleton::Create(std::move(names), std::move(parents), std::move(restPose), rootMotionJoint, &error);
				if (!skeleton)
				{
					Warn(fmt::format("The model's skeleton was not imported ({}); skins and animations are not imported", error));
					m_NodeJoints.clear();
					m_JointRestModel.clear();
					return;
				}
				NameFeet(*skeleton);
				ImportedSubAsset subAsset;
				subAsset.Key = "Skeleton";
				subAsset.Name = "Skeleton";
				subAsset.Type = AssetType::Skeleton;
				subAsset.Data = skeleton->Serialize();
				m_Result.SubAssets.push_back(std::move(subAsset));
				m_Skeleton = std::move(skeleton);
				m_SkeletonHandle = DeriveSubAssetHandle(m_Context.Handle, "Skeleton");

				for (cgltf_size skinIndex = 0; skinIndex < m_Data->skins_count; skinIndex++)
					m_Skins[&m_Data->skins[skinIndex]] = ReadSkin(m_Data->skins[skinIndex], skinIndex);
			}
#endif

			// A skin's joints in the skeleton and its inverse bind matrices; empty joints when it cannot be used.
			MeshSkinBinding ReadSkin(const cgltf_skin& skin, cgltf_size skinIndex)
			{
				MeshSkinBinding binding;
				const std::string name = GetName(skin.name, "Skin", skinIndex);
				if (skin.joints_count == 0 || skin.joints_count > MeshSkinBinding::c_MaxJoints)
				{
					Warn(fmt::format("Skin '{}' has {} joints (1 to {} are supported); its meshes are imported without skinning", name, skin.joints_count, MeshSkinBinding::c_MaxJoints));
					return binding;
				}
				std::vector<glm::mat4> matrices(skin.joints_count, glm::mat4(1.0f));
				if (skin.inverse_bind_matrices && !ReadFloats(skin.inverse_bind_matrices, cgltf_type_mat4, skin.joints_count, matrices))
				{
					Warn(fmt::format("Skin '{}' has unreadable inverse bind matrices; its meshes are imported without skinning", name));
					return binding;
				}
				for (glm::mat4& matrix : matrices)
				{
					// Affine transforms only; a fourth row a writer rounded is set to exactly (0, 0, 0, 1).
					bool finite = true;
					for (int column = 0; column < 4; column++)
					{
						for (int row = 0; row < 4; row++)
							finite = finite && std::isfinite(matrix[column][row]);
					}
					const bool affine = std::abs(matrix[0][3]) < 1e-4f && std::abs(matrix[1][3]) < 1e-4f && std::abs(matrix[2][3]) < 1e-4f && std::abs(matrix[3][3] - 1.0f) < 1e-4f;
					if (!finite || !affine)
					{
						Warn(fmt::format("Skin '{}' has an inverse bind matrix that is not a finite affine transform; its meshes are imported without skinning", name));
						return binding;
					}
					matrix[0][3] = 0.0f;
					matrix[1][3] = 0.0f;
					matrix[2][3] = 0.0f;
					matrix[3][3] = 1.0f;
					// The import scale S baked into the vertices and the joints: S * IBM * S^-1, whose translation scales.
					matrix[3] = glm::vec4(glm::vec3(matrix[3]) * m_Settings.Scale, 1.0f);
				}
				binding.Joints.reserve(skin.joints_count);
				for (cgltf_size joint = 0; joint < skin.joints_count; joint++)
					binding.Joints.push_back(m_NodeJoints[cgltf_node_index(m_Data.get(), skin.joints[joint])]);
				binding.InverseBindMatrices = std::move(matrices);
				return binding;
			}

			// The skin vertices of a primitive: the four strongest of up to eight influences (JOINTS_0/1, WEIGHTS_0/1),
			// normalized and quantized to sixteen bits that add up to 65535. False when the primitive has no usable skinning.
			bool ReadSkinVertices(const cgltf_primitive& primitive, size_t vertexCount, uint32_t jointCount, const std::string& primitiveName,
				std::vector<MeshSkinVertex>& outVertices)
			{
				std::array<const cgltf_accessor*, 2> jointAccessors = {};
				std::array<const cgltf_accessor*, 2> weightAccessors = {};
				for (cgltf_size attributeIndex = 0; attributeIndex < primitive.attributes_count; attributeIndex++)
				{
					const cgltf_attribute& attribute = primitive.attributes[attributeIndex];
					if (attribute.index < 0 || attribute.index > 1)
					{
						if (attribute.type == cgltf_attribute_type_joints || attribute.type == cgltf_attribute_type_weights)
							m_SkippedFeatures.insert("skin influences beyond eight per vertex");
						continue;
					}
					if (attribute.type == cgltf_attribute_type_joints)
						jointAccessors[static_cast<size_t>(attribute.index)] = attribute.data;
					else if (attribute.type == cgltf_attribute_type_weights)
						weightAccessors[static_cast<size_t>(attribute.index)] = attribute.data;
				}

				struct Influence
				{
					uint32_t Joint = 0;
					float Weight = 0.0f;
				};
				std::vector<std::array<Influence, 8>> influences(vertexCount);
				uint32_t sets = 0;
				for (size_t set = 0; set < 2; set++)
				{
					const cgltf_accessor* joints = jointAccessors[set];
					const cgltf_accessor* weights = weightAccessors[set];
					if (!joints && !weights)
						continue;
					std::vector<glm::vec4> weightValues;
					if (!joints || !weights || joints->type != cgltf_type_vec4 || joints->count != vertexCount
						|| !ReadFloats(weights, cgltf_type_vec4, vertexCount, weightValues))
					{
						Warn(fmt::format("Primitive '{}' has unreadable skin influences (JOINTS_{} / WEIGHTS_{})", primitiveName, set, set));
						return false;
					}
					for (size_t vertex = 0; vertex < vertexCount; vertex++)
					{
						cgltf_uint indices[4] = {};
						if (!cgltf_accessor_read_uint(joints, vertex, indices, 4))
						{
							Warn(fmt::format("Primitive '{}' has unreadable joint indices", primitiveName));
							return false;
						}
						for (size_t influence = 0; influence < 4; influence++)
						{
							const float weight = weightValues[vertex][static_cast<int>(influence)];
							// A weight for a joint the skin does not have, or a negative or non-finite one, counts as none.
							const bool valid = std::isfinite(weight) && weight > 0.0f && indices[influence] < jointCount;
							influences[vertex][set * 4 + influence] = Influence { valid ? indices[influence] : 0u, valid ? weight : 0.0f };
						}
					}
					sets++;
				}
				if (sets == 0)
					return false;
				if (sets > 1)
					m_SkippedFeatures.insert("skin influences beyond the four strongest of a vertex");

				outVertices.resize(vertexCount);
				bool unweighted = false;
				for (size_t vertex = 0; vertex < vertexCount; vertex++)
				{
					std::array<Influence, 8>& candidates = influences[vertex];
					std::stable_sort(candidates.begin(), candidates.end(), [](const Influence& a, const Influence& b) { return a.Weight > b.Weight; });
					const float total = candidates[0].Weight + candidates[1].Weight + candidates[2].Weight + candidates[3].Weight;
					MeshSkinVertex& skin = outVertices[vertex];
					if (!(total > 0.0f))
					{
						// No influence at all: the vertex follows the skin's first joint.
						unweighted = true;
						skin = MeshSkinVertex();
						continue;
					}
					uint32_t sum = 0;
					for (int influence = 0; influence < 4; influence++)
					{
						skin.Joints[influence] = static_cast<uint16_t>(candidates[static_cast<size_t>(influence)].Joint);
						skin.Weights[influence] = static_cast<uint16_t>(std::lround(candidates[static_cast<size_t>(influence)].Weight / total * 65535.0f));
						sum += skin.Weights[influence];
					}
					// Rounding leaves the sum a few units off: the strongest influence takes the difference.
					skin.Weights[0] = static_cast<uint16_t>(static_cast<int64_t>(skin.Weights[0]) + 65535 - static_cast<int64_t>(sum));
					for (int influence = 0; influence < 4; influence++)
					{
						if (skin.Weights[influence] == 0)
							skin.Joints[influence] = 0;
					}
				}
				if (unweighted)
					Warn(fmt::format("Primitive '{}' has vertices without skin weights; they follow the skin's first joint", primitiveName));
				return true;
			}

			////////////////////////////////////////////////////////////////////////////////
			// Meshes
			////////////////////////////////////////////////////////////////////////////////

			// Triangle list indices of a primitive (strips and fans are converted), or false when it has no triangles.
			bool ReadTriangleIndices(const cgltf_primitive& primitive, size_t vertexCount, std::vector<uint32_t>& outIndices)
			{
				std::vector<uint32_t> indices;
				if (primitive.indices)
				{
					indices.resize(primitive.indices->count);
					if (cgltf_accessor_unpack_indices(primitive.indices, indices.data(), sizeof(uint32_t), indices.size()) != indices.size())
						return false;
				}
				else
				{
					indices.resize(vertexCount);
					for (size_t index = 0; index < vertexCount; index++)
						indices[index] = static_cast<uint32_t>(index);
				}

				outIndices.clear();
				switch (primitive.type)
				{
					case cgltf_primitive_type_triangles:
						outIndices.assign(indices.begin(), indices.begin() + static_cast<std::ptrdiff_t>(indices.size() / 3 * 3));
						break;
					case cgltf_primitive_type_triangle_strip:
						for (size_t index = 2; index < indices.size(); index++)
						{
							// Every other triangle of a strip is wound in reverse.
							const bool even = index % 2 == 0;
							outIndices.insert(outIndices.end(), { indices[index - 2], even ? indices[index - 1] : indices[index], even ? indices[index] : indices[index - 1] });
						}
						break;
					case cgltf_primitive_type_triangle_fan:
						for (size_t index = 2; index < indices.size(); index++)
							outIndices.insert(outIndices.end(), { indices[0], indices[index - 1], indices[index] });
						break;
					default:
						return false;
				}

				for (uint32_t index : outIndices)
				{
					if (index >= vertexCount)
						return false;
				}
				return !outIndices.empty();
			}

			// Reads a float accessor fully; false when it has no data or the wrong shape.
			template<typename T>
			static bool ReadFloats(const cgltf_accessor* accessor, cgltf_type type, size_t expectedCount, std::vector<T>& outValues)
			{
				constexpr size_t components = sizeof(T) / sizeof(float);
				if (!accessor || accessor->type != type || accessor->count != expectedCount)
					return false;
				outValues.resize(expectedCount);
				return cgltf_accessor_unpack_floats(accessor, reinterpret_cast<float*>(outValues.data()), expectedCount * components) == expectedCount * components;
			}

			// Imports a mesh as drawn with `skin` (null: without one) under `key`.
			void ImportMesh(cgltf_size meshIndex, const cgltf_skin* skin, const std::string& key)
			{
				const cgltf_mesh& source = m_Data->meshes[meshIndex];
				const std::string meshName = GetName(source.name, "Mesh", meshIndex);
				// A skin that could not be read (or a model whose skeleton could not be) leaves the mesh rigid in its bind pose.
				const MeshSkinBinding* binding = nullptr;
				if (skin)
				{
					auto found = m_Skins.find(skin);
					if (found != m_Skins.end() && !found->second.Joints.empty())
						binding = &found->second;
				}

				std::vector<glm::vec3> positions;
				std::vector<MeshVertexAttributes> attributes;
				std::vector<MeshSkinVertex> skinVertices;
				std::vector<uint32_t> indices;
				std::vector<Submesh> submeshes;

				for (cgltf_size primitiveIndex = 0; primitiveIndex < source.primitives_count; primitiveIndex++)
				{
					// A cancelled import stops here; Run then fails it.
					if (m_Context.IsCancelled())
						return;
					const cgltf_primitive& primitive = source.primitives[primitiveIndex];
					const std::string primitiveName = source.primitives_count > 1 ? fmt::format("{}/{}", meshName, primitiveIndex) : meshName;
					if (primitive.targets_count > 0)
						m_SkippedFeatures.insert("morph targets");

					const cgltf_accessor* positionAccessor = nullptr;
					const cgltf_accessor* normalAccessor = nullptr;
					const cgltf_accessor* tangentAccessor = nullptr;
					const cgltf_accessor* texCoordAccessor = nullptr;
					for (cgltf_size attributeIndex = 0; attributeIndex < primitive.attributes_count; attributeIndex++)
					{
						const cgltf_attribute& attribute = primitive.attributes[attributeIndex];
						switch (attribute.type)
						{
							case cgltf_attribute_type_position: positionAccessor = attribute.data; break;
							case cgltf_attribute_type_normal:   normalAccessor = attribute.data; break;
							case cgltf_attribute_type_tangent:  tangentAccessor = attribute.data; break;
							case cgltf_attribute_type_texcoord:
								if (attribute.index == 0)
									texCoordAccessor = attribute.data;
								break;
							case cgltf_attribute_type_color: m_SkippedFeatures.insert("vertex colors"); break;
							default: break; // Joints and weights: ReadSkinVertices, for meshes drawn with a skin
						}
					}

					// An optional Draco extension comes with uncompressed fallback data, which is what gets imported.
					if (primitive.has_draco_mesh_compression && (!positionAccessor || !positionAccessor->buffer_view))
					{
						Warn(fmt::format("Primitive '{}' only has Draco-compressed data, which is not supported; skipped", primitiveName));
						continue;
					}
					if (primitive.type != cgltf_primitive_type_triangles && primitive.type != cgltf_primitive_type_triangle_strip
						&& primitive.type != cgltf_primitive_type_triangle_fan)
					{
						Warn(fmt::format("Primitive '{}' is not made of triangles (points or lines); skipped", primitiveName));
						continue;
					}

					const size_t vertexCount = positionAccessor ? positionAccessor->count : 0;
					std::vector<glm::vec3> primitivePositions;
					if (vertexCount == 0 || !ReadFloats(positionAccessor, cgltf_type_vec3, vertexCount, primitivePositions))
					{
						Warn(fmt::format("Primitive '{}' has no readable positions; skipped", primitiveName));
						continue;
					}
					if (std::any_of(primitivePositions.begin(), primitivePositions.end(), [](const glm::vec3& p) { return !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z); }))
					{
						Warn(fmt::format("Primitive '{}' has non-finite positions; skipped", primitiveName));
						continue;
					}
					// The import scale is part of the mesh, before LODs and bounds are made from it: simplification errors and
					// recorded bounds are in the model's final units.
					if (m_Settings.Scale != 1.0f)
					{
						for (glm::vec3& position : primitivePositions)
							position *= m_Settings.Scale;
					}

					std::vector<uint32_t> primitiveIndices;
					if (!ReadTriangleIndices(primitive, vertexCount, primitiveIndices))
					{
						Warn(fmt::format("Primitive '{}' has invalid indices; skipped", primitiveName));
						continue;
					}

					// Every primitive of a skinned mesh is skinned; one without influences follows the skin's first joint.
					std::vector<MeshSkinVertex> primitiveSkin;
					if (binding && !ReadSkinVertices(primitive, vertexCount, static_cast<uint32_t>(binding->Joints.size()), primitiveName, primitiveSkin))
					{
						Warn(fmt::format("Primitive '{}' of a skinned mesh has no skin influences; it follows the skin's first joint", primitiveName));
						primitiveSkin.assign(vertexCount, MeshSkinVertex());
					}

					std::vector<MeshVertexAttributes> primitiveAttributes(vertexCount);
					std::vector<glm::vec2> texCoords;
					const bool hasTexCoords = ReadFloats(texCoordAccessor, cgltf_type_vec2, vertexCount, texCoords);
					if (hasTexCoords)
					{
						for (size_t vertex = 0; vertex < vertexCount; vertex++)
							primitiveAttributes[vertex].TexCoord = texCoords[vertex];
					}

					std::vector<glm::vec3> normals;
					bool hasNormals = ReadFloats(normalAccessor, cgltf_type_vec3, vertexCount, normals);
					for (size_t vertex = 0; hasNormals && vertex < vertexCount; vertex++)
					{
						const float length = glm::length(normals[vertex]);
						if (!std::isfinite(length) || length < 1e-6f)
							hasNormals = false;
						else
							primitiveAttributes[vertex].Normal = normals[vertex] / length;
					}
					if (normalAccessor && !hasNormals)
						Warn(fmt::format("Primitive '{}' has unusable normals; flat normals are computed", primitiveName));

					// glTF: without normals, flat normals are computed and provided tangents are ignored.
					std::vector<glm::vec4> tangents;
					bool hasTangents = hasNormals && ReadFloats(tangentAccessor, cgltf_type_vec4, vertexCount, tangents);
					for (size_t vertex = 0; hasTangents && vertex < vertexCount; vertex++)
					{
						const glm::vec3 tangent = glm::vec3(tangents[vertex]);
						const float length = glm::length(tangent);
						if (!std::isfinite(length) || length < 1e-6f)
							hasTangents = false;
						else
							primitiveAttributes[vertex].Tangent = glm::vec4(tangent / length, tangents[vertex].w < 0.0f ? -1.0f : 1.0f);
					}

					if (!hasTangents && hasTexCoords)
					{
						// Exact per-corner MikkTSpace tangents (also creates the flat normals when needed).
						if (!MeshUtils::GenerateSeamTangents(primitivePositions, primitiveAttributes, primitiveIndices, !hasNormals, binding ? &primitiveSkin : nullptr))
						{
							Warn(fmt::format("Primitive '{}': tangent generation failed", primitiveName));
							continue;
						}
					}
					else if (!hasTangents)
					{
						if (!hasNormals)
						{
							// Flat normals without texture coordinates: unwelded triangles with their face normals.
							std::vector<glm::vec3> flatPositions;
							std::vector<MeshVertexAttributes> flatAttributes;
							std::vector<MeshSkinVertex> flatSkin;
							for (size_t corner = 0; corner < primitiveIndices.size(); corner += 3)
							{
								const glm::vec3& a = primitivePositions[primitiveIndices[corner]];
								const glm::vec3& b = primitivePositions[primitiveIndices[corner + 1]];
								const glm::vec3& c = primitivePositions[primitiveIndices[corner + 2]];
								const glm::vec3 faceNormal = glm::cross(b - a, c - a);
								const float length = glm::length(faceNormal);
								MeshVertexAttributes attribute;
								attribute.Normal = length > 1e-12f ? faceNormal / length : glm::vec3(0.0f, 1.0f, 0.0f);
								for (size_t vertex = 0; vertex < 3; vertex++)
								{
									flatPositions.push_back(primitivePositions[primitiveIndices[corner + vertex]]);
									flatAttributes.push_back(attribute);
									if (binding)
										flatSkin.push_back(primitiveSkin[primitiveIndices[corner + vertex]]);
								}
							}
							primitivePositions = std::move(flatPositions);
							primitiveAttributes = std::move(flatAttributes);
							primitiveSkin = std::move(flatSkin);
							for (size_t corner = 0; corner < primitiveIndices.size(); corner++)
								primitiveIndices[corner] = static_cast<uint32_t>(corner);
						}
						// Without texture coordinates any tangent perpendicular to the normal is as good as another.
						for (MeshVertexAttributes& attribute : primitiveAttributes)
						{
							const glm::vec3 reference = std::abs(attribute.Normal.y) < 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
							attribute.Tangent = glm::vec4(glm::normalize(glm::cross(reference, attribute.Normal)), 1.0f);
						}
					}

					const size_t primitiveVertexCount = primitivePositions.size();
					Submesh submesh;
					submesh.Name = primitiveName;
					submesh.BaseVertex = static_cast<uint32_t>(positions.size());
					submesh.VertexCount = static_cast<uint32_t>(primitiveVertexCount);
					submesh.Material = GetMaterialHandle(primitive.material);
					submesh.Bounds = MeshUtils::ComputeBounds(primitivePositions);

					if (m_Settings.OptimizeMeshes)
						MeshUtils::OptimizeIndices(primitiveIndices, primitiveVertexCount);
					std::vector<std::vector<uint32_t>> levels = { primitiveIndices };
					std::vector<float> levelErrors = { 0.0f }; // MeshLOD::Error of each level (full detail: none)
					// Simplifying a large primitive into its levels of detail takes the longest of a mesh.
					if (m_Context.IsCancelled())
						return;
					if (m_Settings.GenerateLODs && m_Settings.LODCount > 0)
					{
						for (MeshUtils::GeneratedLOD& level : MeshUtils::GenerateLODs(primitivePositions, primitiveAttributes, primitiveIndices, m_Settings.LODCount))
						{
							levelErrors.push_back(level.Error);
							levels.push_back(std::move(level.Indices));
						}
					}
					for (size_t level = 0; level < levels.size(); level++)
					{
						submesh.LODs.push_back(MeshLOD { static_cast<uint32_t>(indices.size()), static_cast<uint32_t>(levels[level].size()), levelErrors[level] });
						indices.insert(indices.end(), levels[level].begin(), levels[level].end());
					}

					positions.insert(positions.end(), primitivePositions.begin(), primitivePositions.end());
					attributes.insert(attributes.end(), primitiveAttributes.begin(), primitiveAttributes.end());
					skinVertices.insert(skinVertices.end(), primitiveSkin.begin(), primitiveSkin.end());
					submeshes.push_back(std::move(submesh));
				}

				if (submeshes.empty())
				{
					Warn(fmt::format("Mesh '{}' has no importable primitives", meshName));
					return;
				}

				std::string error;
				Ref<Mesh> mesh = binding
					? Mesh::CreateSkinned(std::move(positions), std::move(attributes), std::move(indices), std::move(submeshes), std::move(skinVertices), *binding, &error)
					: Mesh::Create(std::move(positions), std::move(attributes), std::move(indices), std::move(submeshes), &error);
				if (!mesh)
				{
					Warn(fmt::format("Mesh '{}' skipped: {}", meshName, error));
					return;
				}

				ImportedSubAsset subAsset;
				subAsset.Key = key;
				subAsset.Name = meshName;
				subAsset.Type = AssetType::Mesh;
				subAsset.Data = mesh->Serialize();
				// What the cooked mesh does not show as a document: its submeshes' default materials, and its bounds, so that
				// packs can prefetch the materials with the mesh and culling can place the mesh before it loads.
				for (const Submesh& submesh : mesh->GetSubmeshes())
				{
					if (submesh.Material.IsValid() && std::find(subAsset.References.begin(), subAsset.References.end(), submesh.Material) == subAsset.References.end())
						subAsset.References.push_back(submesh.Material);
				}
				subAsset.Bounds = mesh->GetBounds();
				m_Result.SubAssets.push_back(std::move(subAsset));
				m_MeshHandles[{ &source, skin }] = MeshImport { DeriveSubAssetHandle(m_Context.Handle, key), binding != nullptr };
			}

#if ST_WITH_ANIMATION
			////////////////////////////////////////////////////////////////////////////////
			// Animations
			////////////////////////////////////////////////////////////////////////////////

			// The model's clips: one per animation of its file ("Animation/<name>", or "Animation/<index>" for animations without a
			// unique name) and those kept beside it (ModelClipFile), of the channels that move nodes of the skeleton; keys
			// interpolation reproduces are reduced.
			void ImportAnimations()
			{
				m_Warnings = &m_Result.CompanionWarnings;
				// Read first, whatever the model is: the import depends on it from then on, also while there is none.
				const ModelClipFile clipFile = ReadClipFile();
				if (!clipFile.Blend.empty())
					m_Result.CompanionDetails["Blend"] = clipFile.Blend;
				if (m_NodeJoints.empty())
				{
					// No skeleton: nothing an animation could move was imported.
					if (std::any_of(clipFile.Clips.begin(), clipFile.Clips.end(), [](const ModelClip& clip) { return clip.Origin != ModelClipOrigin::Model; }))
						Warn(fmt::format("The clips in '{}' were not imported: the model has no joints they could move", GetClipFileName()));
					m_Warnings = &m_Result.Warnings;
					return;
				}
				const std::vector<ModelOwnClip> own = ListClips(*m_Data);
				nlohmann::json ownClips = nlohmann::json::array();
				for (const ModelOwnClip& clip : own)
					ownClips.push_back({ { "Key", StringUtils::MakeValidUTF8(clip.Key) }, { "Name", StringUtils::MakeValidUTF8(clip.Name) } });
				m_Result.CompanionDetails["OwnClips"] = std::move(ownClips);
				m_Result.CompanionDetails["Bones"] = m_Data->skins_count > 0;
				for (cgltf_size index = 0; index < m_Data->animations_count; index++)
				{
					const cgltf_animation& animation = m_Data->animations[index];
					if (std::any_of(animation.channels, animation.channels + animation.channels_count,
							[](const cgltf_animation_channel& channel) { return channel.target_path == cgltf_animation_path_type_weights; }))
						m_SkippedFeatures.insert("morph target animation");
				}
				for (cgltf_size index = 0; index < m_Data->nodes_count; index++)
				{
					const cgltf_node& node = m_Data->nodes[index];
					if (m_NodeSelection[index] == GltfNodeSelection::Imported && ((node.camera && m_Settings.ImportCameras) || (node.light && m_Settings.ImportLights)))
						m_Result.CompanionDetails["CamerasOrLights"] = true;
				}

				const std::vector<ModelClipFile::ListedClip> list = clipFile.List(own);
				std::vector<ImportedClip> clips;
				clips.reserve(list.size());
				for (size_t index = 0; index < list.size(); index++)
				{
					const ModelClipFile::ListedClip& listed = list[index];
					// The model's own clips come first, in the file's order.
					const cgltf_animation* animation = index < own.size() ? &m_Data->animations[index] : nullptr;
					Ref<AnimationClip> clip;
					ModelClipOrigin origin = listed.Origin;
					if (listed.Origin == ModelClipOrigin::Blender)
						clip = ReadClipKeys(*listed.Entry);
					if (!clip && animation && !m_Context.IsCancelled())
					{
						clip = CreateClip(listed.Name, *m_Data, *animation, m_NodeJoints);
						origin = ModelClipOrigin::Model;
						if (clip && listed.Origin == ModelClipOrigin::Blender)
							Warn(fmt::format("The model's own clip plays as '{}' instead", listed.Name));
					}
					if (m_Context.IsCancelled())
						return; // Run fails the import
					clips.push_back({ &listed, std::move(clip), origin });
				}
				DraftClips(clips);
				MirrorClips(clips);
				MeasureClips(clips);
				if (m_Context.IsCancelled())
					return;

				// The animator plays the first clip of the model's own file, whatever lies beside it: the model never depends on it.
				// First is what was first when the file was imported first.
				for (const size_t index : m_Parts->GetOrder(ModelPartKind::Animation))
				{
					if (m_DefaultClip.IsValid())
						break;
					bool imports = clips[index].Clip != nullptr;
					if (imports && clips[index].Origin != ModelClipOrigin::Model)
					{
						std::vector<std::string> ignored;
						m_Warnings = &ignored;
						imports = CreateClip(list[index].Name, *m_Data, m_Data->animations[index], m_NodeJoints) != nullptr;
						m_Warnings = &m_Result.CompanionWarnings;
					}
					if (imports)
						m_DefaultClip = DeriveSubAssetHandle(m_Context.Handle, fmt::format("{}{}", ModelClipFile::c_SubAssetPrefix, own[index].Key));
				}

				nlohmann::json origins = nlohmann::json::object(); // Of the clips that are not the model's own
				nlohmann::json sources = nlohmann::json::object(); // What the mirrored and drafted ones were made from
				nlohmann::json drafts = nlohmann::json::object();
				for (const ImportedClip& clip : clips)
				{
					if (!clip.Clip)
						continue;
					ImportedSubAsset subAsset;
					subAsset.Key = fmt::format("{}{}", ModelClipFile::c_SubAssetPrefix, clip.Listed->Key);
					subAsset.Name = clip.Listed->Name;
					subAsset.Type = AssetType::AnimationClip;
					subAsset.Data = clip.Clip->Serialize();
					if (clip.Origin == ModelClipOrigin::Model)
						m_OwnClips.emplace_back(subAsset.Key, clip.Clip);
					m_Result.SubAssets.push_back(std::move(subAsset));
					if (clip.Origin != ModelClipOrigin::Model)
						origins[StringUtils::MakeValidUTF8(clip.Listed->Key)] = ModelClipOriginToString(clip.Origin);
					if (clip.Origin == ModelClipOrigin::Mirror || clip.Origin == ModelClipOrigin::Draft)
						sources[StringUtils::MakeValidUTF8(clip.Listed->Key)] = StringUtils::MakeValidUTF8(clip.Listed->Entry->GetSource());
					if (clip.Origin == ModelClipOrigin::Draft)
					{
						const ClipDraftSettings& draft = clip.Listed->Entry->Draft;
						drafts[StringUtils::MakeValidUTF8(clip.Listed->Key)] = { { "Turn", draft.Turn }, { "Stride", draft.Stride }, { "HipTurn", draft.HipTurn } };
					}
				}
				m_Result.CompanionDetails["Origins"] = std::move(origins);
				if (!sources.empty())
					m_Result.CompanionDetails["Sources"] = std::move(sources);
				if (!drafts.empty())
					m_Result.CompanionDetails["Drafts"] = std::move(drafts);
				m_Warnings = &m_Result.Warnings;
			}

			// The clips beside the model; none when there is no such file or it cannot be read.
			ModelClipFile ReadClipFile()
			{
				const std::optional<std::vector<uint8_t>> bytes = ReadImportCompanion(m_Context, m_Result, std::string(ModelClipFile::c_Extension));
				std::string error;
				std::optional<ModelClipFile> file = bytes ? ModelClipFile::Deserialize(*bytes, &error) : std::nullopt;
				if (bytes && !file)
				{
					Warn(fmt::format("The clips in '{}' were not imported: {}. The model has only the clips of its own file until this one is back from version control, "
						"or opened with the Strata that wrote it", GetClipFileName(), error));
				}
				return file ? std::move(*file) : ModelClipFile();
			}

			std::string GetClipFileName() const { return FileSystem::ToUTF8(GetModelClipFilePath(m_Context.SourcePath).filename()); }

			// A clip from the keys Blender exported for it; null, with a warning, when they cannot be used.
			Ref<AnimationClip> ReadClipKeys(const ModelClip& clip)
			{
				if (clip.Keys.empty())
				{
					Warn(fmt::format("The keys of the clip '{}' in '{}' are damaged and were not imported: bring the file back from version control", clip.Name, GetClipFileName()));
					return nullptr;
				}
				ImportResult ignored;
				GltfImport keys(m_Context, ignored);
				keys.m_FileData = clip.Keys;
				std::string reason;
				if (!keys.Parse(reason))
				{
					Warn(fmt::format("The keys of the clip '{}' from Blender were not imported: {}", clip.Name, reason));
					return nullptr;
				}
				if (keys.m_Data->animations_count == 0)
				{
					Warn(fmt::format("The clip '{}' from Blender has no animation", clip.Name));
					return nullptr;
				}

				// Its nodes are the model's joints by name, whatever their order.
				std::map<std::string_view, JointIndex> joints;
				for (size_t joint = 0; joint < m_JointNames.size(); joint++)
					joints.emplace(m_JointNames[joint], static_cast<JointIndex>(joint));
				std::vector<JointIndex> nodeJoints(keys.m_Data->nodes_count, c_NoJoint);
				for (cgltf_size node = 0; node < keys.m_Data->nodes_count; node++)
				{
					const auto joint = joints.find(keys.m_Data->nodes[node].name ? std::string_view(keys.m_Data->nodes[node].name) : std::string_view());
					if (joint != joints.end())
						nodeJoints[node] = joint->second;
				}
				const cgltf_animation& animation = keys.FindAction(clip.Action);
				std::vector<std::string> unknown;
				for (cgltf_size channel = 0; channel < animation.channels_count; channel++)
				{
					const cgltf_node* node = animation.channels[channel].target_node;
					if (!node || nodeJoints[cgltf_node_index(keys.m_Data.get(), node)] != c_NoJoint)
						continue;
					std::string name = node->name ? std::string(node->name) : std::string("(unnamed)");
					if (std::find(unknown.begin(), unknown.end(), name) == unknown.end())
						unknown.push_back(std::move(name));
				}
				if (!unknown.empty())
				{
					constexpr size_t c_MaxNamed = 3;
					std::string names;
					for (size_t index = 0; index < std::min(unknown.size(), c_MaxNamed); index++)
						names += fmt::format("{}'{}'", index > 0 ? ", " : "", unknown[index]);
					if (unknown.size() > c_MaxNamed)
						names += fmt::format(" and {} more", unknown.size() - c_MaxNamed);
					Warn(fmt::format("The clip '{}' from Blender moves {}, which are no joints of the model: left out", clip.Name, names));
				}
				return CreateClip(clip.Name, *keys.m_Data, animation, nodeJoints, true);
			}

			// The animation of an action, in a file that has one at least. Exporters may add other actions that move the same bones: the
			// one asked for goes by its name.
			const cgltf_animation& FindAction(const std::string& action) const
			{
				const cgltf_animation* const first = m_Data->animations;
				const cgltf_animation* const end = first + m_Data->animations_count;
				const cgltf_animation* const named = std::find_if(first, end, [&action](const cgltf_animation& candidate) { return candidate.name && action == candidate.name; });
				return named != end ? *named : *first;
			}

			// The clip that a mirrored or drafted one of the list follows; null, with a warning, when there is none to follow.
			const AnimationClip* FindFollowed(const std::vector<ImportedClip>& clips, const ModelClipFile::ListedClip& listed)
			{
				const char* verb = listed.Origin == ModelClipOrigin::Mirror ? "mirrors" : "is drafted from";
				const auto source = std::find_if(clips.begin(), clips.end(), [&](const ImportedClip& other)
				{
					// A draft can be mirrored, and nothing else can follow what follows another clip.
					return other.Listed->Key == listed.Entry->GetSource() && other.Listed->Origin != ModelClipOrigin::Mirror
						&& (other.Listed->Origin != ModelClipOrigin::Draft || listed.Origin == ModelClipOrigin::Mirror);
				});
				if (source == clips.end())
					Warn(fmt::format("The clip '{}' {} '{}', which the model does not have; left out", listed.Name, verb, listed.Entry->GetSource()));
				else if (!source->Clip)
					Warn(fmt::format("The clip '{}' is left out too, because it {} '{}'", listed.Name, verb, source->Listed->Name));
				return source != clips.end() ? source->Clip.get() : nullptr;
			}

			// A clip of baked channels, their keys reduced; null, with the reason, when they make none, and once cancelled.
			Ref<AnimationClip> CreateBaked(const std::string& name, std::optional<std::vector<AnimationChannelData>> channels, std::string& error)
			{
				for (size_t index = 0; channels && index < channels->size(); index++)
					AnimationClip::ReduceKeys((*channels)[index], [this]() { return m_Context.IsCancelled(); });
				return channels && !m_Context.IsCancelled() ? AnimationClip::Create(name, std::move(*channels), &error) : nullptr;
			}

			// Makes the drafts of the list from the clips they follow (ClipDerivation).
			void DraftClips(std::vector<ImportedClip>& clips)
			{
				std::optional<ClipDerivation> derivation;
				for (ImportedClip& clip : clips)
				{
					const ModelClipFile::ListedClip& listed = *clip.Listed;
					if (listed.Origin != ModelClipOrigin::Draft || clip.Clip)
						continue;
					const AnimationClip* source = FindFollowed(clips, listed);
					if (!source)
						continue;
					if (!derivation)
						derivation.emplace(*m_Skeleton);
					std::string error;
					clip.Clip = CreateBaked(listed.Name, derivation->Derive(*source, listed.Entry->Draft, [this]() { return m_Context.IsCancelled(); }, &error), error);
					if (m_Context.IsCancelled())
						return;
					if (!clip.Clip)
						Warn(fmt::format("The draft '{}' was not made: {}", listed.Name, error));
				}
			}

			// Makes the mirrored clips of the list from the clips they follow.
			void MirrorClips(std::vector<ImportedClip>& clips)
			{
				std::optional<ClipMirror> mirror;
				for (ImportedClip& clip : clips)
				{
					const ModelClipFile::ListedClip& listed = *clip.Listed;
					if (listed.Origin != ModelClipOrigin::Mirror || clip.Clip)
						continue;
					const AnimationClip* source = FindFollowed(clips, listed);
					if (!source)
						continue;
					if (!mirror)
						mirror.emplace(*m_Skeleton, CollectInverseBind());
					std::string error;
					clip.Clip = CreateBaked(listed.Name, mirror->Mirror(*source, [this]() { return m_Context.IsCancelled(); }, &error), error);
					if (m_Context.IsCancelled())
						return;
					if (!clip.Clip)
						Warn(fmt::format("The mirrored clip '{}' was not made: {}", listed.Name, error));
				}
			}

			// The feet that the settings name.
			void NameFeet(Skeleton& skeleton)
			{
				if (m_Settings.LeftFoot.empty() && m_Settings.RightFoot.empty())
					return;
				// Typed by hand: blanks around a name are not meant, unless a joint has them.
				const auto find = [&skeleton](const std::string& name)
				{
					const size_t first = name.find_first_not_of(' ');
					const JointIndex exact = skeleton.FindJoint(name);
					return exact != c_NoJoint || first == std::string::npos ? exact : skeleton.FindJoint(name.substr(first, name.find_last_not_of(' ') - first + 1));
				};
				const JointIndex left = find(m_Settings.LeftFoot);
				const JointIndex right = find(m_Settings.RightFoot);
				std::string error;
				if (m_Settings.LeftFoot.empty() || m_Settings.RightFoot.empty())
					error = fmt::format("{} is empty, and both have to be named", m_Settings.LeftFoot.empty() ? "Left Foot" : "Right Foot");
				else if (left == c_NoJoint || right == c_NoJoint)
					error = fmt::format("the model has no joint '{}'", left == c_NoJoint ? m_Settings.LeftFoot : m_Settings.RightFoot);
				if (!error.empty() || !skeleton.SetFeet(left, right, &error))
				{
					Warn(fmt::format("The settings Left Foot and Right Foot are not used ({}): {}", error, ClipAnalysis(skeleton).HasFeet() ? "the feet are found by the joints' names"
						: "and no joint is called foot or ankle, so the model's clips have no steps"));
				}
			}

			// Stores in the clips what their feet do (ClipAnalysis), so that they keep step with others. The model's own only with Clip
			// Steps, which files imported before there was the setting have off: a game that plays them would hear footsteps it never had.
			void MeasureClips(std::vector<ImportedClip>& clips)
			{
				std::optional<ClipAnalysis> analysis;
				for (ImportedClip& clip : clips)
				{
					if (!clip.Clip || (clip.Origin == ModelClipOrigin::Model && !m_Settings.ClipSteps))
						continue;
					if (!analysis)
						analysis.emplace(*m_Skeleton);
					std::optional<ClipFacts> facts = analysis->Analyze(*clip.Clip, nullptr, [this]() { return m_Context.IsCancelled(); });
					if (m_Context.IsCancelled())
						return;
					std::string error;
					if (facts && !clip.Clip->SetFacts(std::move(*facts), &error))
						Warn(fmt::format("The steps of the clip '{}' were not measured: {}", clip.Listed->Name, error));
				}
			}

			// Per joint the inverse bind matrix of the first skin that binds it.
			std::vector<std::optional<glm::mat4>> CollectInverseBind() const
			{
				std::vector<std::optional<glm::mat4>> matrices(m_JointNames.size());
				for (cgltf_size skin = 0; skin < m_Data->skins_count; skin++)
				{
					const auto binding = m_Skins.find(&m_Data->skins[skin]);
					for (size_t joint = 0; binding != m_Skins.end() && joint < binding->second.Joints.size(); joint++)
					{
						std::optional<glm::mat4>& matrix = matrices[binding->second.Joints[joint]];
						if (!matrix)
							matrix = binding->second.InverseBindMatrices[joint];
					}
				}
				return matrices;
			}

			// The clip of an animation of `data` (the model's file, or a clip's keys), whose nodes move the joints `nodeJoints` names;
			// null, with a warning, when nothing of it can be used, and once cancelled. `fromStart`: the first key moves to 0 and the
			// others with it (an action that starts at frame 1, or a hundred frames into the timeline).
			Ref<AnimationClip> CreateClip(const std::string& name, const cgltf_data& data, const cgltf_animation& animation, const std::vector<JointIndex>& nodeJoints,
				bool fromStart = false)
			{
				std::vector<AnimationChannelData> channels;
				std::set<std::pair<JointIndex, int>> animated;
				for (cgltf_size channelIndex = 0; channelIndex < animation.channels_count; channelIndex++)
				{
					// A long baked animation is seconds of unpacking and key reduction: checked per channel, and within the
					// reduction.
					if (m_Context.IsCancelled())
						return nullptr;
					const cgltf_animation_channel& source = animation.channels[channelIndex];
					if (source.target_path == cgltf_animation_path_type_weights)
						continue; // ImportAnimations says so of the model's own
					const JointIndex joint = source.target_node ? nodeJoints[cgltf_node_index(&data, source.target_node)] : c_NoJoint;
					std::optional<AnimationChannelData> channel = joint != c_NoJoint ? ReadChannel(source, m_JointNames[joint], name) : std::nullopt;
					if (!channel)
						continue;
					if (!animated.insert({ joint, static_cast<int>(channel->Path) }).second)
					{
						Warn(fmt::format("Animation '{}' animates the {} of '{}' twice; the first channel is kept", name, AnimationPathToString(channel->Path), channel->Target));
						continue;
					}
					if (!AnimationClip::ReduceKeys(*channel, [this]() { return m_Context.IsCancelled(); }))
						return nullptr;
					channels.push_back(std::move(*channel));
				}
				if (channels.empty())
				{
					Warn(fmt::format("Animation '{}' has no channel that moves a node; skipped", name));
					return nullptr;
				}
				if (fromStart)
				{
					float start = channels.front().Times.front();
					for (const AnimationChannelData& channel : channels)
						start = std::min(start, channel.Times.front());
					for (AnimationChannelData& channel : channels)
					{
						for (float& time : channel.Times)
							time -= start;
					}
				}
				std::string error;
				Ref<AnimationClip> clip = AnimationClip::Create(name, std::move(channels), &error);
				if (!clip)
					Warn(fmt::format("Animation '{}' skipped: {}", name, error));
				return clip;
			}

			// A channel that moves `joint`: its sampler's times and values (cubic splines: three per key).
			std::optional<AnimationChannelData> ReadChannel(const cgltf_animation_channel& source, const std::string& joint, const std::string& animationName)
			{
				const cgltf_animation_sampler* sampler = source.sampler;
				if (!sampler || !sampler->input || !sampler->output)
					return std::nullopt;
				AnimationChannelData channel;
				channel.Target = joint;
				cgltf_type valueType = cgltf_type_vec3;
				switch (source.target_path)
				{
					case cgltf_animation_path_type_translation: channel.Path = AnimationPath::Translation; break;
					case cgltf_animation_path_type_rotation:    channel.Path = AnimationPath::Rotation; valueType = cgltf_type_vec4; break;
					case cgltf_animation_path_type_scale:       channel.Path = AnimationPath::Scale; break;
					default: return std::nullopt;
				}
				switch (sampler->interpolation)
				{
					case cgltf_interpolation_type_step:         channel.Interpolation = AnimationInterpolation::Step; break;
					case cgltf_interpolation_type_cubic_spline: channel.Interpolation = AnimationInterpolation::CubicSpline; break;
					default:                                    channel.Interpolation = AnimationInterpolation::Linear; break;
				}
				const size_t keys = sampler->input->count;
				const size_t valuesPerKey = channel.Interpolation == AnimationInterpolation::CubicSpline ? 3 : 1;
				const size_t components = valueType == cgltf_type_vec4 ? 4 : 3;
				if (keys == 0 || sampler->input->type != cgltf_type_scalar || sampler->output->type != valueType || sampler->output->count != keys * valuesPerKey)
				{
					Warn(fmt::format("Animation '{}': the {} channel of '{}' has unreadable keys; skipped", animationName, AnimationPathToString(channel.Path), channel.Target));
					return std::nullopt;
				}
				channel.Times.resize(keys);
				channel.Values.resize(keys * valuesPerKey * components);
				if (cgltf_accessor_unpack_floats(sampler->input, channel.Times.data(), keys) != keys
					|| cgltf_accessor_unpack_floats(sampler->output, channel.Values.data(), channel.Values.size()) != channel.Values.size())
				{
					Warn(fmt::format("Animation '{}': the {} channel of '{}' has unreadable keys; skipped", animationName, AnimationPathToString(channel.Path), channel.Target));
					return std::nullopt;
				}
				// glTF: key times are not negative and strictly increasing; values are finite.
				for (size_t key = 0; key < keys; key++)
				{
					if (!std::isfinite(channel.Times[key]) || channel.Times[key] < 0.0f || (key > 0 && !(channel.Times[key] > channel.Times[key - 1])))
					{
						Warn(fmt::format("Animation '{}': the {} channel of '{}' has key times that are negative or not increasing; skipped", animationName,
							AnimationPathToString(channel.Path), channel.Target));
						return std::nullopt;
					}
				}
				if (std::any_of(channel.Values.begin(), channel.Values.end(), [](float value) { return !std::isfinite(value); }))
				{
					Warn(fmt::format("Animation '{}': the {} channel of '{}' has non-finite values; skipped", animationName, AnimationPathToString(channel.Path), channel.Target));
					return std::nullopt;
				}
				// Translations (and a cubic spline's tangents of them) in the model's units; rotations and scales keep theirs.
				if (channel.Path == AnimationPath::Translation && m_Settings.Scale != 1.0f)
				{
					for (float& value : channel.Values)
						value *= m_Settings.Scale;
				}
				AnimationClip::AlignRotationKeys(channel);
				return channel;
			}
#endif

			////////////////////////////////////////////////////////////////////////////////
			// Hierarchy
			////////////////////////////////////////////////////////////////////////////////

			// The mesh a node draws, as imported for the skin it draws it with; null when the mesh was not imported.
			const MeshImport* FindMeshImport(const cgltf_node& node) const
			{
				if (!node.mesh)
					return nullptr;
				auto mesh = m_MeshHandles.find({ node.mesh, HasSkinAttributes(*node.mesh) ? node.skin : nullptr });
				return mesh != m_MeshHandles.end() ? &mesh->second : nullptr;
			}

			// `content`: the node's mesh, camera and light too (an imported node), or only its transform (a placed one).
			void SetupEntity(Entity entity, const cgltf_node& node, bool content)
			{
				const MeshImport* mesh = content ? FindMeshImport(node) : nullptr;
				TransformComponent& transform = entity.GetComponent<TransformComponent>();
				if (mesh && mesh->Skinned)
				{
					// glTF ignores the transform of a node that draws a skinned mesh: its joints place the vertices, relative to the
					// model's root (AddHierarchy puts the entity there).
				}
				else if (node.has_matrix)
				{
					glm::vec3 translation;
					glm::quat rotation;
					glm::vec3 scale;
					if (Math::DecomposeTransform(glm::make_mat4(node.matrix), translation, rotation, scale))
					{
						transform.Translation = translation * m_Settings.Scale;
						transform.Rotation = rotation;
						transform.Scale = scale;
					}
					else
					{
						Warn(fmt::format("Node '{}' has a transform matrix that cannot be decomposed; using identity", entity.GetName()));
					}
				}
				else
				{
					// Translations in the model's units: the import scale is baked into the content, the root keeps scale 1.
					if (node.has_translation)
						transform.Translation = glm::make_vec3(node.translation) * m_Settings.Scale;
					if (node.has_rotation)
						transform.Rotation = glm::normalize(glm::quat(node.rotation[3], node.rotation[0], node.rotation[1], node.rotation[2]));
					if (node.has_scale)
						transform.Scale = glm::make_vec3(node.scale);
				}

				if (mesh)
					entity.AddComponent<MeshRendererComponent>().Mesh = mesh->Handle;
				if (content && node.has_mesh_gpu_instancing)
					m_SkippedFeatures.insert("GPU instancing (EXT_mesh_gpu_instancing)");

				// Distances in components are world units; the import scale applies to them like to the geometry.
				const float scale = m_Settings.Scale;
				if (content && node.camera && m_Settings.ImportCameras)
				{
					CameraComponent& camera = entity.AddComponent<CameraComponent>();
					camera.Primary = false; // The scene's camera stays in charge
					if (node.camera->type == cgltf_camera_type_perspective)
					{
						const cgltf_camera_perspective& perspective = node.camera->data.perspective;
						camera.Projection = ProjectionType::Perspective;
						camera.PerspectiveFOV = glm::clamp(glm::degrees(perspective.yfov), 1.0f, 179.0f);
						camera.PerspectiveNear = std::max(perspective.znear * scale, 0.001f);
						const float farClip = perspective.zfar * scale;
						camera.PerspectiveFar = perspective.has_zfar && farClip > camera.PerspectiveNear ? farClip
							: std::max(camera.PerspectiveFar, camera.PerspectiveNear * 1000.0f);
					}
					else if (node.camera->type == cgltf_camera_type_orthographic)
					{
						const cgltf_camera_orthographic& orthographic = node.camera->data.orthographic;
						camera.Projection = ProjectionType::Orthographic;
						camera.OrthographicSize = std::max(orthographic.ymag * 2.0f * scale, 0.001f);
						camera.OrthographicNear = orthographic.znear * scale;
						if (orthographic.zfar > orthographic.znear)
							camera.OrthographicFar = orthographic.zfar * scale;
					}
				}

				if (content && node.light && m_Settings.ImportLights)
					AddLight(entity, *node.light);
			}

			// Light intensities are imported 1:1: Strata interprets point and spot intensity like glTF candela
			// (inverse-square falloff) and directional intensity like lux, both relative to camera exposure.
			void AddLight(Entity entity, const cgltf_light& light)
			{
				const glm::vec3 color = glm::make_vec3(light.color);
				const float intensity = std::max(light.intensity, 0.0f);
				// glTF ranges are model distances and scale with the model. Without one (infinite), the light is cut off
				// where it drops below 1% of unit intensity; that distance is in world units, as intensities are not scaled.
				const float range = light.range > 0.0f ? light.range * m_Settings.Scale : std::max(10.0f * std::sqrt(intensity), 0.1f);
				switch (light.type)
				{
					case cgltf_light_type_directional:
					{
						DirectionalLightComponent& component = entity.AddComponent<DirectionalLightComponent>();
						component.Color = color;
						component.Intensity = intensity;
						break;
					}
					case cgltf_light_type_point:
					{
						PointLightComponent& component = entity.AddComponent<PointLightComponent>();
						component.Color = color;
						component.Intensity = intensity;
						component.Range = range;
						break;
					}
					case cgltf_light_type_spot:
					{
						SpotLightComponent& component = entity.AddComponent<SpotLightComponent>();
						component.Color = color;
						component.Intensity = intensity;
						component.Range = range;
						component.OuterConeAngle = glm::clamp(glm::degrees(light.spot_outer_cone_angle), 1.0f, 89.0f);
						component.InnerConeAngle = glm::clamp(glm::degrees(light.spot_inner_cone_angle), 0.0f, component.OuterConeAngle);
						break;
					}
					default:
						break;
				}
			}

			// The joint of the skeleton a node is (c_NoJoint for nodes outside it).
			JointIndex GetNodeJoint(const cgltf_node& node) const
			{
				return m_NodeJoints.empty() ? c_NoJoint : m_NodeJoints[cgltf_node_index(m_Data.get(), &node)];
			}

			// Whether a joint has something the scene needs as an entity: a rigid mesh, a camera or light that is imported, or a
			// child outside the skeleton (whose transform is relative to it) that is not left out. Joints without any are only
			// part of the pose.
			bool HasEntityContent(const cgltf_node& node) const
			{
				const bool imported = GetSelection(node) == GltfNodeSelection::Imported;
				if (imported && (node.mesh || (node.camera && m_Settings.ImportCameras) || (node.light && m_Settings.ImportLights)))
					return true;
				for (cgltf_size child = 0; child < node.children_count; child++)
				{
					const cgltf_node& childNode = *node.children[child];
					if (GetNodeJoint(childNode) == c_NoJoint && GetSelection(childNode) != GltfNodeSelection::LeftOut)
						return true;
				}
				return false;
			}

			// Builds the entity hierarchy iteratively (no recursion on deep files); fails above the depth limit. With a skeleton
			// the model's root is its animator: skinned meshes are placed under it with a Skin naming it, joints with content
			// become entities under it that follow their joint (AttachToJoint), and other joints are no entities at all (the
			// animator's pose holds them).
			bool AddHierarchy(Scene& scene, const std::vector<const cgltf_node*>& roots, Entity parent, std::string& outError)
			{
				struct PendingNode
				{
					const cgltf_node* Node;
					Entity Parent;
					uint32_t Depth;
				};
				std::vector<PendingNode> stack;
				for (auto it = roots.rbegin(); it != roots.rend(); ++it)
					stack.push_back(PendingNode { *it, parent, 1 });

				std::unordered_set<const cgltf_node*> visited;
				while (!stack.empty())
				{
					const PendingNode pending = stack.back();
					stack.pop_back();
					if (!visited.insert(pending.Node).second)
					{
						Warn(fmt::format("Node {} is listed more than once; the duplicate is ignored", cgltf_node_index(m_Data.get(), pending.Node)));
						continue;
					}
					if (pending.Depth > c_MaxHierarchyDepth)
					{
						outError = fmt::format("the node hierarchy is deeper than {} levels", c_MaxHierarchyDepth);
						return false;
					}

					const cgltf_node& node = *pending.Node;
					const cgltf_size nodeIndex = cgltf_node_index(m_Data.get(), &node);
					// Left out with everything under it (joints among them stay in the skeleton).
					const GltfNodeSelection selection = m_NodeSelection[nodeIndex];
					if (selection == GltfNodeSelection::LeftOut)
						continue;
					const bool content = selection == GltfNodeSelection::Imported;
					const MeshImport* mesh = content ? FindMeshImport(node) : nullptr;
					const bool skinned = mesh && mesh->Skinned;
					const JointIndex joint = skinned ? c_NoJoint : GetNodeJoint(node);
					if (joint != c_NoJoint && !HasEntityContent(node))
					{
						// Only a joint: its children are joints too, each placed on its own.
						for (cgltf_size child = node.children_count; child > 0; child--)
							stack.push_back(PendingNode { node.children[child - 1], parent, pending.Depth + 1 });
						continue;
					}
					// Entity ids derive from the model handle, so re-imports produce the same ids.
					const UUID id = DeriveSubAssetHandle(m_Context.Handle, fmt::format("Node/{}", m_Parts->Get(ModelPartKind::Node, nodeIndex)));
					Entity entity = scene.CreateEntityWithUUID(id, GetName(node.name, "Node", nodeIndex));
					if (!entity)
					{
						outError = "the model has more nodes than a scene can hold";
						return false;
					}
					// Skinned meshes are placed by their joints and joints by the pose, both relative to the model's root (the
					// animator), whatever their place in the file's hierarchy.
					scene.SetParent(entity, skinned || joint != c_NoJoint ? parent : pending.Parent, false);
					SetupEntity(entity, node, content);
					// Decals project in world space: on a mesh its joints move they would slide over it (a character walking through a
					// ground decal), so skinned meshes take none unless the person turns ReceiveDecals on.
					if (skinned)
					{
						if (MeshRendererComponent* renderer = entity.TryGetComponent<MeshRendererComponent>())
							renderer->ReceiveDecals = false;
					}
#if ST_WITH_ANIMATION
					if (skinned)
						entity.AddComponent<SkinComponent>().Animator = parent.GetUUID();
					if (joint != c_NoJoint)
					{
						// At the joint's rest pose until the animator poses it.
						AttachToJointComponent& attachment = entity.AddComponent<AttachToJointComponent>();
						attachment.Animator = parent.GetUUID();
						attachment.Joint = m_JointNames[joint];
						TransformComponent& transform = entity.GetComponent<TransformComponent>();
						glm::vec3 translation;
						glm::quat rotation;
						glm::vec3 scale;
						if (Math::DecomposeTransform(m_JointRestModel[joint], translation, rotation, scale))
						{
							transform.Translation = translation;
							transform.Rotation = rotation;
							transform.Scale = scale;
						}
					}
#endif

					for (cgltf_size child = node.children_count; child > 0; child--)
						stack.push_back(PendingNode { node.children[child - 1], entity, pending.Depth + 1 });
				}
				return true;
			}

			bool BuildModel(std::string* outError)
			{
				Scene scene;
				const std::string modelName = FileSystem::ToUTF8(m_Context.SourcePath.stem());
				// The root keeps scale 1: the import scale is part of the content (vertices, translations, joints, clips), so
				// instances placed before a change of the setting follow it, and their root transforms stay theirs.
				Entity root = scene.CreateEntityWithUUID(DeriveSubAssetHandle(m_Context.Handle, "Node/Root"), modelName);

				// Without a scene every root node is part of the model.
				const std::vector<const cgltf_node*> roots = GetRootNodes();
				if (m_Data->scenes_count > 1)
					m_SkippedFeatures.insert(fmt::format("{} additional scenes", m_Data->scenes_count - 1));

				std::string error;
				if (!AddHierarchy(scene, roots, root, error))
					return Fail(outError, error);
#if ST_WITH_ANIMATION
				if (m_SkeletonHandle.IsValid())
				{
					// The model's animator: its skeleton, playing the first animation (a controller can take over).
					AnimatorComponent& animator = root.AddComponent<AnimatorComponent>();
					animator.Skeleton = m_SkeletonHandle;
					animator.Clip = m_DefaultClip;
				}
#else
				if (m_Data->animations_count > 0)
					m_SkippedFeatures.insert("animations (the engine has no animation module)");
#endif

				Ref<Model> model = Model::CreateFromSnapshot(SceneSerializer::SerializeEntities(scene, { root }));
				if (!model)
					return Fail(outError, "building the model failed");
				const std::string document = JsonUtils::Dump(model->Serialize());
				m_Result.Data.assign(document.begin(), document.end());
				return true;
			}
		private:
			const ImportContext& m_Context;
			ImportResult& m_Result;
			std::vector<std::string>* m_Warnings = &m_Result.Warnings;
			ImportSettings m_Settings;
			std::vector<GltfNodeSelection> m_NodeSelection; // Per node of the file (SelectNodes)
			std::vector<uint8_t> m_MeshLeftOut;             // Per mesh: only nodes left out draw it (CollectMeshSkins)
			FileReadContext m_FileContext;
			cgltf_options m_Options = {};
			std::vector<uint8_t> m_FileData; // Declared before m_Data: destroyed after it
			std::unique_ptr<cgltf_data, CgltfDataDeleter> m_Data;

			std::optional<PartNumbers> m_Parts; // NumberParts

			std::map<std::string, AssetHandle> m_TextureHandles;
			std::map<const cgltf_material*, AssetHandle> m_MaterialHandles;
			std::map<std::pair<const cgltf_mesh*, const cgltf_skin*>, MeshImport> m_MeshHandles; // By mesh and the skin it is drawn with
			std::vector<std::vector<const cgltf_skin*>> m_MeshSkins; // CollectMeshSkins
			std::set<std::string> m_SkippedFeatures;

			// The skeleton: each node's joint (c_NoJoint for nodes outside it; empty without a skeleton) and the joints' names.
			std::vector<JointIndex> m_NodeJoints;
			std::vector<std::string> m_JointNames;
			std::vector<glm::mat4> m_JointRestModel; // Per joint, its rest transform relative to the model's root
			AssetHandle m_SkeletonHandle = UUID::Null();
			std::map<const cgltf_skin*, MeshSkinBinding> m_Skins; // Empty joints: the skin cannot be used
#if ST_WITH_ANIMATION
			AssetHandle m_DefaultClip = UUID::Null(); // What the model's animator plays
			Ref<Skeleton> m_Skeleton;
			std::vector<std::pair<std::string, Ref<AnimationClip>>> m_OwnClips; // Of the model's own animations, by their sub-assets' keys
#endif
		};

	}

	nlohmann::json GltfImporter::GetDefaultSettings(const std::filesystem::path&) const
	{
		return {
			{ "Scale", 1.0f },
			{ "GenerateLODs", true },
			{ "LODCount", 3 },
			{ "OptimizeMeshes", true },
			{ "ImportMaterials", true },
			{ "BaseColorFactorsAreSRGB", false },
			{ "ImportCameras", true },
			{ "ImportLights", true },
			{ "KeepPartNumbers", true },
			{ "ClipSteps", false },
			{ "LeftFoot", "" },
			{ "RightFoot", "" },
			{ "MaxTextureSize", 0 },
			{ "TextureCompression", TextureCompressionToString(TextureCompression::Auto) },
			{ "TextureQuality", TextureQualityToString(TextureQuality::High) },
			{ "IncludeNodes", "" },
			{ "ExcludeNodes", "" }
		};
	}

	nlohmann::json GltfImporter::GetNewFileSettings(const std::filesystem::path& sourcePath) const
	{
		nlohmann::json settings = GetDefaultSettings(sourcePath);
		settings["ClipSteps"] = true;
		return settings;
	}

	std::string GltfImporter::GetInactiveReason(std::string_view setting, const nlohmann::json& settings) const
	{
		std::vector<std::string> warnings;
		const ImportSettings values = ReadSettings(settings, warnings);
		if (setting == "LODCount" && !values.GenerateLODs)
			return "Simplified versions are made only with Generate LODs";
		const bool textureSetting = setting == "MaxTextureSize" || setting == "TextureCompression" || setting == "TextureQuality";
		if (textureSetting && !values.ImportMaterials)
			return "The model's textures are imported with its materials: Import Materials is off";
		if (setting == "BaseColorFactorsAreSRGB" && !values.ImportMaterials)
			return "The base color factors belong to the model's materials: Import Materials is off";
		if (setting == "TextureQuality" && values.Compression == TextureCompression::Uncompressed)
			return "Quality only chooses how block compression encodes; with Texture Compression Uncompressed every texel is kept exact";
		return {};
	}

	std::vector<PropertyInfo> GltfImporter::GetSettingsProperties() const
	{
		const ImportSettings defaults;
		std::vector<PropertyInfo> properties;
		ImportSettingsBuilder(properties)
			.Float("Scale", defaults.Scale, GltfImporter::c_MinImportScale, GltfImporter::c_MaxImportScale).Speed(0.01f)
				.Tooltip("Uniform scale baked into the model (glTF uses meters, like Strata): its meshes, node positions, skeleton and "
					"animations, imported cameras' and lights' ranges. The model's root keeps scale 1, so instances already placed follow a change")
			.Bool("GenerateLODs", defaults.GenerateLODs).DisplayName("Generate LODs")
				.Tooltip("Generate simplified versions of every mesh, drawn when it covers less of the screen")
			.UInt("LODCount", defaults.LODCount, c_MaxLODCount).DisplayName("LOD Count")
				.Tooltip("Simplified versions per mesh besides the original")
			.UInt("MaxTextureSize", defaults.MaxTextureSize, TextureImporter::c_MaxImageDimension).PowerOfTwoLimit()
				.Tooltip("Longest side of the model's textures in pixels: larger images are scaled down. No limit (0): only the engine's limit")
			.Enum("TextureCompression", { "Auto", "Uncompressed" }, TextureCompressionToString(defaults.Compression))
				.Tooltip("The model's textures, as a texture's Compression: Auto block-compresses each in the format its use in the "
					"materials needs; Uncompressed keeps every texel exact")
			.Enum("TextureQuality", { "High", "Fast" }, TextureQualityToString(defaults.Quality))
				.Tooltip("The model's textures, as a texture's Quality: High searches every BC7 mode; Fast stores opaque color as BC1 and "
					"imports large textures several times faster")
			.Bool("OptimizeMeshes", defaults.OptimizeMeshes)
				.Tooltip("Reorder vertices and triangles for the GPU's caches")
			.Bool("ImportMaterials", defaults.ImportMaterials)
				.Tooltip("Import the model's materials and textures; without them, meshes use the default material")
			.Bool("BaseColorFactorsAreSRGB", defaults.BaseColorFactorsAreSRGB).DisplayName("Base Color Factors Are sRGB")
				.Tooltip("The file's base color factors hold sRGB-encoded values (some exporters write them so, e.g. Kenney's kits): convert "
					"them to linear, as glTF expects. Off reads them as glTF specifies")
			.Bool("ImportCameras", defaults.ImportCameras)
				.Tooltip("Import the model's cameras as camera components")
			.Bool("ImportLights", defaults.ImportLights)
				.Tooltip("Import the model's punctual lights (KHR_lights_punctual) as light components")
			.String("IncludeNodes", "").DisplayName("Include Nodes")
				.Tooltip("Import only these nodes, with everything under them (their parents keep only their transforms): node names "
					"separated by commas, * for any run of characters and ? for one, in either case. Empty: every node")
			.String("ExcludeNodes", "").DisplayName("Exclude Nodes")
				.Tooltip("Leave these nodes out, with everything under them (e.g. a character's spare weapons): node names separated by "
					"commas, * for any run of characters and ? for one, in either case. Meshes only they draw are not imported")
			.Bool("ClipSteps", defaults.ClipSteps)
				.Tooltip("The model's walks and runs carry when each foot lands: animation graphs keep them in step with other clips, and scripts hear a "
					"Footstep event there. On for new files; a model imported before 0.11.0 has it off, so that its games hear nothing new. Clips "
					"from Blender always carry it")
			.String("LeftFoot", "")
				.Tooltip("The joint that is the left foot, where the joints' names do not say it (clip.setBody lists and checks them). Empty: found by "
					"the names")
			.String("RightFoot", "")
				.Tooltip("The joint that is the right foot; see Left Foot")
			.Bool("KeepPartNumbers", defaults.KeepPartNumbers).DisplayName("Keep Parts in Place")
				.Tooltip("When the file is exported again and lists its meshes, materials and nodes in another order, as Blender may write them, "
					"find each by its name: what scenes and prefabs use stays the same part. Off takes the order of the file as it is now");
		return properties;
	}

	std::vector<std::string> GltfImporter::ParseNodePatterns(std::string_view list, bool* outIgnored)
	{
		std::vector<std::string> patterns;
		bool ignored = false;
		size_t start = 0;
		while (start <= list.size())
		{
			const size_t comma = list.find(',', start);
			const size_t end = comma == std::string_view::npos ? list.size() : comma;
			std::string_view pattern = list.substr(start, end - start);
			start = end + 1;
			const size_t first = pattern.find_first_not_of(" \t\r\n");
			if (first == std::string_view::npos)
				continue;
			pattern = pattern.substr(first, pattern.find_last_not_of(" \t\r\n") - first + 1);
			if (std::find(patterns.begin(), patterns.end(), pattern) != patterns.end())
				continue;
			if (pattern.size() > c_MaxNodePatternLength || patterns.size() >= c_MaxNodePatterns)
			{
				ignored = true;
				continue;
			}
			patterns.emplace_back(pattern);
		}
		if (outIgnored)
			*outIgnored = ignored;
		return patterns;
	}

	bool GltfImporter::MatchNodePattern(std::string_view pattern, std::string_view name)
	{
		auto lower = [](char character)
		{
			return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character;
		};
		// Greedy, going back only to the last '*': a later star covers whatever an earlier one's other choices would, so the
		// match takes at most the product of the lengths.
		size_t patternAt = 0;
		size_t nameAt = 0;
		size_t star = std::string_view::npos;
		size_t starName = 0;
		while (nameAt < name.size())
		{
			if (patternAt < pattern.size() && pattern[patternAt] == '*')
			{
				star = patternAt++;
				starName = nameAt;
			}
			else if (patternAt < pattern.size() && (pattern[patternAt] == '?' || lower(pattern[patternAt]) == lower(name[nameAt])))
			{
				patternAt++;
				nameAt++;
			}
			else if (star != std::string_view::npos)
			{
				patternAt = star + 1;
				nameAt = ++starName;
			}
			else
			{
				return false;
			}
		}
		while (patternAt < pattern.size() && pattern[patternAt] == '*')
			patternAt++;
		return patternAt == pattern.size();
	}

	std::vector<std::string> GltfImporter::SelectNodes(std::span<GltfNodeInfo> nodes, std::span<const std::string> include, std::span<const std::string> exclude)
	{
		std::vector<uint8_t> matched(include.size() + exclude.size(), 0);
		auto matches = [&](std::span<const std::string> patterns, size_t first, std::string_view name)
		{
			bool any = false;
			for (size_t index = 0; index < patterns.size(); index++)
			{
				if (MatchNodePattern(patterns[index], name))
				{
					matched[first + index] = 1;
					any = true;
				}
			}
			return any;
		};

		// Parents come before their children, so a node's state follows from its parent's.
		std::vector<uint8_t> excluded(nodes.size(), 0);
		std::vector<uint8_t> included(nodes.size(), 0);
		for (size_t row = 0; row < nodes.size(); row++)
		{
			GltfNodeInfo& node = nodes[row];
			const bool hasParent = node.Parent < row;
			const bool excludedHere = matches(exclude, include.size(), node.Name);
			const bool includedHere = matches(include, 0, node.Name);
			excluded[row] = excludedHere || (hasParent && excluded[node.Parent]);
			included[row] = include.empty() || includedHere || (hasParent && included[node.Parent]);
			node.Selection = !excluded[row] && included[row] ? GltfNodeSelection::Imported : GltfNodeSelection::LeftOut;
		}
		// The ancestors of what is kept are placed (children come after their parents, so backwards each is final when seen),
		// unless they are excluded, which leaves out everything under them anyway.
		for (size_t row = nodes.size(); row > 0; row--)
		{
			const GltfNodeInfo& node = nodes[row - 1];
			if (node.Selection == GltfNodeSelection::LeftOut || node.Parent >= row - 1)
				continue;
			GltfNodeInfo& parent = nodes[node.Parent];
			if (parent.Selection == GltfNodeSelection::LeftOut && !excluded[node.Parent])
				parent.Selection = GltfNodeSelection::Placed;
		}

		std::vector<std::string> unmatched;
		for (size_t index = 0; index < matched.size(); index++)
		{
			const std::string& pattern = index < include.size() ? include[index] : exclude[index - include.size()];
			if (!matched[index] && std::find(unmatched.begin(), unmatched.end(), pattern) == unmatched.end())
				unmatched.push_back(pattern);
		}
		return unmatched;
	}

	std::vector<std::string> GltfImporter::SelectNodes(std::span<GltfNodeInfo> nodes, const nlohmann::json& settings)
	{
		const std::vector<std::string> include = ReadNodePatterns(settings, "IncludeNodes", nullptr);
		const std::vector<std::string> exclude = ReadNodePatterns(settings, "ExcludeNodes", nullptr);
		return SelectNodes(nodes, include, exclude);
	}

	bool GltfImporter::ReadNodes(std::span<const uint8_t> fileData, std::vector<GltfNodeInfo>& outNodes, std::string* outError)
	{
		// Parsing reads no other file and decodes no buffer (cgltf_load_buffers would).
		cgltf_options options = {};
		cgltf_data* parsed = nullptr;
		const cgltf_result result = cgltf_parse(&options, fileData.data(), fileData.size(), &parsed);
		const std::unique_ptr<cgltf_data, CgltfDataDeleter> document(parsed);
		if (result != cgltf_result_success)
		{
			if (outError)
				*outError = fmt::format("the file is no glTF model: parsing failed ({})", ResultToString(result));
			return false;
		}
		outNodes = ListNodes(*document);
		return true;
	}

	std::optional<std::vector<uint8_t>> GltfImporter::ReadNodeDocument(
		const std::function<std::optional<std::vector<uint8_t>>(uint64_t offset, uint64_t maxBytes)>& read)
	{
		// A .glb: 12 bytes of header, then the JSON chunk's length and type, then its bytes. cgltf parses the JSON alone as
		// it parses a .gltf; one shorter than its length says fails to parse there.
		constexpr uint64_t c_GlbJsonStart = 20;
		const std::optional<std::vector<uint8_t>> head = read(0, c_GlbJsonStart);
		if (!head)
			return std::nullopt;
		if (head->size() == c_GlbJsonStart && std::memcmp(head->data(), "glTF", 4) == 0 && std::memcmp(head->data() + 16, "JSON", 4) == 0)
		{
			uint32_t jsonLength = 0;
			std::memcpy(&jsonLength, head->data() + 12, sizeof(jsonLength));
			return read(c_GlbJsonStart, jsonLength);
		}
		return read(0, std::numeric_limits<uint64_t>::max());
	}

	bool GltfImporter::Import(const ImportContext& context, ImportResult& result, std::string* outError) const
	{
		GltfImport import(context, result);
		return import.Run(outError);
	}

	std::vector<std::string> GltfImporter::GetCompanionExtensions() const
	{
		return { std::string(ModelClipFile::c_Extension) };
	}

	bool GltfImporter::IsFromCompanions(std::string_view subAssetKey) const
	{
		return subAssetKey.starts_with(ModelClipFile::c_SubAssetPrefix);
	}

	std::optional<std::vector<uint8_t>> GltfImporter::MoveCompanion(std::string_view extension, std::span<const uint8_t> bytes, const std::filesystem::path& from,
		const std::filesystem::path& to, const std::function<std::filesystem::path(const std::filesystem::path&)>& findMoved) const
	{
		if (extension != ModelClipFile::c_Extension)
			return std::nullopt;
		std::vector<std::string> damaged;
		std::optional<ModelClipFile> file = ModelClipFile::Deserialize(bytes, nullptr, &damaged);
		// Written again, clips whose keys are damaged would lose them for good.
		if (!file || file->Blend.empty() || !damaged.empty())
			return std::nullopt;
		const std::filesystem::path before = ModelClipFile::ResolveLink(file->Blend, from.parent_path());
		if (before.empty())
			return std::nullopt;
		const std::filesystem::path folder = to.parent_path().lexically_normal();
		const std::string link = FileSystem::ToUTF8(findMoved(before).lexically_relative(folder));
		if (link == file->Blend || ModelClipFile::ResolveLink(link, folder).empty())
			return std::nullopt;
		file->Blend = link;
		return file->Serialize();
	}

	bool GltfImporter::ImportCompanions(const ImportContext& context, ImportResult& result, std::string* outError) const
	{
		return GltfImport(context, result).RunClips(outError);
	}

	ModelClipOrigin GltfImporter::FindClipOrigin(const nlohmann::json& importRecord, std::string_view subAssetKey)
	{
		const nlohmann::json* details = JsonUtils::Find(importRecord, "CompanionDetails");
		const nlohmann::json* origins = details && details->is_object() ? JsonUtils::Find(*details, "Origins") : nullptr;
		if (!origins || !origins->is_object() || !subAssetKey.starts_with(ModelClipFile::c_SubAssetPrefix))
			return ModelClipOrigin::Model;
		const std::string text = JsonUtils::GetString(*origins, std::string(subAssetKey.substr(ModelClipFile::c_SubAssetPrefix.size())));
		return ModelClipOriginFromString(text).value_or(ModelClipOrigin::Model);
	}

	std::string GltfImporter::FindClipSource(const nlohmann::json& importRecord, std::string_view subAssetKey)
	{
		const nlohmann::json* details = JsonUtils::Find(importRecord, "CompanionDetails");
		const nlohmann::json* sources = details && details->is_object() ? JsonUtils::Find(*details, "Sources") : nullptr;
		if (!sources || !sources->is_object() || !subAssetKey.starts_with(ModelClipFile::c_SubAssetPrefix))
			return {};
		return JsonUtils::GetString(*sources, std::string(subAssetKey.substr(ModelClipFile::c_SubAssetPrefix.size())));
	}

	std::optional<ClipDraftSettings> GltfImporter::FindClipDraft(const nlohmann::json& importRecord, std::string_view subAssetKey)
	{
		const nlohmann::json* details = JsonUtils::Find(importRecord, "CompanionDetails");
		const nlohmann::json* drafts = details && details->is_object() ? JsonUtils::Find(*details, "Drafts") : nullptr;
		const nlohmann::json* draft = drafts && drafts->is_object() && subAssetKey.starts_with(ModelClipFile::c_SubAssetPrefix)
			? JsonUtils::Find(*drafts, subAssetKey.substr(ModelClipFile::c_SubAssetPrefix.size())) : nullptr;
		if (!draft || !draft->is_object())
			return std::nullopt;
		ClipDraftSettings settings;
		settings.Turn = JsonUtils::GetFloat(*draft, "Turn", settings.Turn);
		settings.Stride = JsonUtils::GetFloat(*draft, "Stride", settings.Stride);
		settings.HipTurn = JsonUtils::GetFloat(*draft, "HipTurn", settings.HipTurn);
		return settings.IsValid() ? std::optional(settings) : std::nullopt;
	}

	bool GltfImporter::HasBones(const nlohmann::json& importRecord)
	{
		const nlohmann::json* details = JsonUtils::Find(importRecord, "CompanionDetails");
		return details && details->is_object() && JsonUtils::GetBool(*details, "Bones", false);
	}

	std::string GltfImporter::FindBlend(const nlohmann::json& importRecord)
	{
		const nlohmann::json* details = JsonUtils::Find(importRecord, "CompanionDetails");
		std::string link = details && details->is_object() ? JsonUtils::GetString(*details, "Blend") : std::string();
		return ModelClipFile::IsLink(link) ? link : std::string(); // The record lies in the project's folder
	}

	Ref<AnimationClip> GltfImporter::ReadClip(std::span<const uint8_t> glb, const std::string& action, std::string* outError)
	{
#if ST_WITH_ANIMATION
		const ImportContext context;
		ImportResult ignored;
		return GltfImport(context, ignored).RunClip(glb, action, outError);
#else
		(void)glb;
		(void)action;
		if (outError)
			*outError = "Strata was built without animation";
		return nullptr;
#endif
	}

	bool GltfImporter::HasCamerasOrLights(const nlohmann::json& importRecord)
	{
		const nlohmann::json* details = JsonUtils::Find(importRecord, "CompanionDetails");
		return details && details->is_object() && JsonUtils::GetBool(*details, "CamerasOrLights", false);
	}

	std::vector<ModelOwnClip> GltfImporter::FindOwnClips(const nlohmann::json& importRecord)
	{
		std::vector<ModelOwnClip> clips;
		const nlohmann::json* details = JsonUtils::Find(importRecord, "CompanionDetails");
		const nlohmann::json* own = details && details->is_object() ? JsonUtils::Find(*details, "OwnClips") : nullptr;
		if (!own || !own->is_array())
			return clips;
		for (const nlohmann::json& clip : *own)
		{
			if (clip.is_object())
				clips.push_back({ JsonUtils::GetString(clip, "Key"), JsonUtils::GetString(clip, "Name") });
		}
		return clips;
	}

	uint64_t GltfImporter::EstimateImportMemory(const ImportEstimateSource& source, const nlohmann::json& settings) const
	{
		const uint64_t fallback = AssetImporter::EstimateImportMemory(source, settings);
		// The document: a .glb's JSON chunk (after 12 bytes of header and the chunk's length and type; its binary chunk
		// follows), or all of a .gltf, read beyond the head when it is longer.
		const std::span<const uint8_t> head = source.Head;
		std::span<const uint8_t> document = head;
		std::optional<std::vector<uint8_t>> read;
		const auto readDocument = [&](uint64_t offset, uint64_t length)
		{
			if (length > c_MaxEstimatedDocumentBytes)
				return false;
			read = ReadEstimateBytes(source, source.Path, offset, length);
			if (!read || read->size() != length)
				return false;
			document = *read;
			return true;
		};
		std::optional<uint64_t> binaryChunk; // Where a .glb's binary chunk's bytes start
		if (head.size() >= 20 && std::memcmp(head.data(), "glTF", 4) == 0)
		{
			uint32_t jsonLength = 0;
			std::memcpy(&jsonLength, head.data() + 12, sizeof(jsonLength));
			if (std::memcmp(head.data() + 16, "JSON", 4) != 0)
				return fallback;
			binaryChunk = 20ull + jsonLength + 8;
			if (jsonLength <= head.size() - 20)
				document = head.subspan(20, jsonLength);
			else if (!readDocument(20, jsonLength))
				return fallback;
		}
		else if (head.size() < source.Size && !readDocument(0, source.Size))
		{
			return fallback;
		}
		const std::optional<nlohmann::json> json = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(document.data()), document.size()));
		if (!json || !json->is_object())
			return fallback;
		// The document is the file's word: lengths a crafted file makes huge saturate instead of wrapping around.
		uint64_t estimate = 0;
		const auto add = [&estimate](uint64_t length, uint64_t factor)
		{
			const uint64_t bytes = length > UINT64_MAX / factor ? UINT64_MAX : length * factor;
			estimate = bytes > UINT64_MAX - estimate ? UINT64_MAX : estimate + bytes;
		};
		const nlohmann::json* buffers = JsonUtils::Find(*json, "buffers");
		if (buffers && buffers->is_array())
		{
			for (const nlohmann::json& buffer : *buffers)
				add(JsonUtils::GetUInt(buffer, "byteLength", 0), 2);
		}

		// Images by their headers (TextureImporter::EstimateImageMemory: they are cooked like textures), wherever they are:
		// files beside the model, or buffer views of the .glb's binary chunk or of a buffer file. Images in data URIs and
		// those whose bytes cannot be read count by their size (their import reads them, or fails).
		const std::filesystem::path folder = source.Path.parent_path();
		// The file a relative URI names; null for data and other URIs.
		const auto findFile = [&folder](const nlohmann::json& object) -> std::optional<std::filesystem::path>
		{
			const nlohmann::json* uri = JsonUtils::Find(object, "uri");
			if (!uri || !uri->is_string())
				return std::nullopt;
			std::string decoded = uri->get<std::string>();
			if (decoded.starts_with("data:") || decoded.find("://") != std::string::npos)
				return std::nullopt;
			decoded.resize(cgltf_decode_uri(decoded.data()));
			return folder / FileSystem::FromUTF8(decoded);
		};
		const nlohmann::json* views = JsonUtils::Find(*json, "bufferViews");
		const nlohmann::json* images = JsonUtils::Find(*json, "images");
		if (!images || !images->is_array())
			return std::max(estimate, fallback);
		for (const nlohmann::json& image : *images)
		{
			if (!image.is_object())
				continue;
			const uint64_t viewIndex = JsonUtils::GetUInt(image, "bufferView", UINT64_MAX);
			if (views && views->is_array() && viewIndex < views->size())
			{
				const nlohmann::json& view = (*views)[static_cast<size_t>(viewIndex)];
				const uint64_t length = JsonUtils::GetUInt(view, "byteLength", 0);
				const uint64_t offset = JsonUtils::GetUInt(view, "byteOffset", 0);
				const uint64_t bufferIndex = JsonUtils::GetUInt(view, "buffer", UINT64_MAX);
				std::optional<std::filesystem::path> file;
				uint64_t start = 0;
				if (buffers && buffers->is_array() && bufferIndex < buffers->size())
				{
					const nlohmann::json& buffer = (*buffers)[static_cast<size_t>(bufferIndex)];
					if (buffer.is_object() && !buffer.contains("uri") && bufferIndex == 0 && binaryChunk)
					{
						file = source.Path;
						start = *binaryChunk;
					}
					else if (buffer.is_object())
					{
						file = findFile(buffer);
					}
				}
				if (file && offset <= UINT64_MAX - start)
					add(TextureImporter::EstimateImageMemory(source, *file, start + offset, length), 1);
				else
					add(length, TextureImporter::c_UnknownImageFactor);
				continue;
			}
			if (const std::optional<std::filesystem::path> file = findFile(image))
			{
				if (const std::optional<uint64_t> size = GetEstimateFileSize(source, *file))
					add(TextureImporter::EstimateImageMemory(source, *file, 0, *size), 1);
				continue; // A missing image fails the import
			}
			// A data URI holds its bytes in base64: three for every four characters.
			if (const nlohmann::json* uri = JsonUtils::Find(image, "uri"); uri && uri->is_string())
				add(uri->get_ref<const std::string&>().size() / 4 * 3, TextureImporter::c_UnknownImageFactor);
		}
		return std::max(estimate, fallback);
	}

	bool GltfImporter::FindExternalFiles(std::span<const uint8_t> data, std::vector<std::string>& outRelativePaths, std::string* outError) const
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};

		// Parsing reads no other file (cgltf_load_buffers would): the document only names them.
		cgltf_options options = {};
		cgltf_data* parsed = nullptr;
		const cgltf_result result = cgltf_parse(&options, data.data(), data.size(), &parsed);
		const std::unique_ptr<cgltf_data, CgltfDataDeleter> document(parsed);
		if (result != cgltf_result_success)
			return fail(fmt::format("parsing failed ({})", ResultToString(result)));

		std::set<std::string> listed;
		auto add = [&](const char* uri, std::string_view kind) -> bool
		{
			if (!uri)
				return true;
			const std::string_view text = uri;
			if (text.rfind("data:", 0) == 0)
				return true; // Inside the file
			if (text.find("://") != std::string_view::npos)
				return fail(fmt::format("the {} '{}' is a URL, not a file beside the model", kind, text));
			std::string decoded(text);
			decoded.resize(cgltf_decode_uri(decoded.data()));
			std::replace(decoded.begin(), decoded.end(), '\\', '/');
			if (decoded.empty() || decoded.front() == '/' || decoded.find(':') != std::string::npos)
				return fail(fmt::format("the {} '{}' is no relative file path", kind, text));
			if (listed.insert(decoded).second)
				outRelativePaths.push_back(std::move(decoded));
			return true;
		};
		for (cgltf_size index = 0; index < document->buffers_count; index++)
		{
			if (!add(document->buffers[index].uri, "buffer"))
				return false;
		}
		for (cgltf_size index = 0; index < document->images_count; index++)
		{
			if (!add(document->images[index].uri, "image"))
				return false;
		}
		return true;
	}

}
