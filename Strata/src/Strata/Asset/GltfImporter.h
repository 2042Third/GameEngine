#pragma once

#include "Strata/Animation/ClipDraft.h"
#include "Strata/Asset/AssetImporter.h"

#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	// What an import makes of a node of a glTF file under the IncludeNodes and ExcludeNodes settings (GltfImporter::SelectNodes).
	enum class GltfNodeSelection : uint8_t
	{
		Imported, // With what it holds: its mesh, camera and light
		Placed,   // Only its transform, which imported nodes under it are placed in
		LeftOut   // Neither it nor anything under it
	};

	// A node of a glTF file's hierarchy (GltfImporter::ReadNodes), in the order the import walks them: depth first from the
	// scene's roots, parents before their children, each node once.
	struct GltfNodeInfo
	{
		static constexpr uint32_t c_NoParent = std::numeric_limits<uint32_t>::max();

		std::string Name;             // As its entity is named: the node's name, or "Node<index>" without one
		uint32_t Index = 0;           // In the file's nodes
		uint32_t Parent = c_NoParent; // Its parent's position in the list
		uint32_t Depth = 0;           // 0 for the roots
		bool Mesh = false;
		bool Camera = false;
		bool Light = false;
		GltfNodeSelection Selection = GltfNodeSelection::Imported;
	};

	class AnimationClip;
	enum class ModelClipOrigin : uint8_t;
	struct ModelOwnClip;

	// Imports glTF 2.0 models (".gltf" with external or embedded buffers, and binary ".glb").
	//
	// The model asset is an entity hierarchy (one entity per node: transform, mesh renderer, camera, punctual light)
	// that instantiates into scenes. Sub-assets: "Mesh/<mesh index>" (one Mesh per glTF mesh, one submesh per
	// primitive, with LODs; a mesh that nodes draw with several skins, or with and without one, gets one more per use:
	// "Mesh/<mesh index>/Skin/<skin index>" or ".../Rigid"), "Material/<material index>" (PBR metallic-roughness),
	// "Texture/<image index>/<usage>/<sampler>" (cooked per use like TextureImporter's textures: base color and emissive
	// as color, the normal texture as a normal map, metallic-roughness and occlusion as data), "Skeleton" (the joints of
	// every skin and every node an animation moves, with their ancestors; see Skeleton) and "Animation/<name>" (one
	// AnimationClip per animation; "Animation/<index>" for animations without a unique name). Meshes drawn with a skin
	// carry its binding (Mesh::CreateSkinned: the four strongest influences per vertex, the skin's joints in the skeleton
	// and its inverse bind matrices) and are placed under the model's root, since glTF ignores the transform of the node
	// that draws them. glTF and Strata share conventions (right-handed, +Y up, counter-clockwise front faces, meters), so
	// no conversion is applied besides the optional uniform scale.
	//
	// Settings: { "Scale": 1.0, "GenerateLODs": true, "LODCount": 3, "OptimizeMeshes": true, "ImportMaterials": true,
	// "BaseColorFactorsAreSRGB": false, "ImportCameras": true, "ImportLights": true, "MaxTextureSize": 0, "TextureCompression":
	// "Auto", "TextureQuality": "High", "IncludeNodes": "", "ExcludeNodes": "", "KeepPartNumbers": true } (TextureCompression and TextureQuality as
	// TextureImportSettings' Compression and Quality; the node lists as SelectNodes reads them). Nodes left out make no
	// entities, and meshes only they draw are not imported; joints among them stay in the skeleton, which skins need.
	// Meshes, materials, images and nodes are known by numbers, the parts of their sub-assets' keys and entities' ids ("Mesh/3"): their
	// places in the file, or by name what they were when another version of the file had them in another order (PartNumbers).
	// Morph targets, their animation and vertex colors are not imported (a warning names what was skipped).
	// Clips made outside the model's file come from the file beside it ("<model file>.stkeys", ModelClipFile): Blender's keys for a
	// clip replace the model's own, further clips and mirrored ones (ClipMirror) are added, and names given in Strata are the
	// clips' names, while their keys, and so their handles, stay. A clip file that is unreadable, a clip with keys that are, and
	// joints the model does not have are left out with a warning. Only clips depend on that file, never the model's hierarchy
	// (its animator plays the first clip of the model's own file), so a change to it imports the clips alone (ImportCompanions).
	// Files referenced by the model must lie inside the asset directory; changing them re-imports the model. Buffer views
	// compressed with EXT_meshopt_compression are decoded with meshoptimizer's decoders and filters.
	class GltfImporter final : public AssetImporter
	{
	public:
		// The range of the Scale setting, which editors offer and asset.setImportSettings accepts (a .meta written by hand may
		// hold any positive scale, which imports).
		static constexpr float c_MinImportScale = 0.0001f;
		static constexpr float c_MaxImportScale = 10000.0f;

		AssetType GetType() const override { return AssetType::Model; }
		std::string GetName() const override { return "glTF"; }
		std::vector<std::string> GetExtensions() const override { return { ".gltf", ".glb" }; }
		// 6: skins, animations and skinned meshes; 7: buffer views compressed with EXT_meshopt_compression too.
		// 8: the import scale is baked into the content instead of the model root's scale.
		// 9: levels of detail are simplified with their normals and texture coordinates, with their errors (cooked meshes
		// version 3). 10: clear coat, transmission, volume and index of refraction (KHR_materials_clearcoat, _transmission,
		// _volume, _ior). 11: BaseColorFactorsAreSRGB. 12: separate roughness and metallic maps (material version 2); data
		// textures gray in their color channels stored as one channel. 13: KHR_materials_specular (the material's Specular).
		// 14: IncludeNodes and ExcludeNodes. 15: skinned meshes' renderers receive no decals (MeshRendererComponent::ReceiveDecals).
		// 16: clips beside the model (".stkeys"); cubic rotation keys on one side of the sphere.
		// 18: clips beside the model start at 0 and know what their feet do (cooked clips version 2).
		// 19: the record names the Blender file of the clips beside the model, and whether the model has bones.
		// 20: parts keep their numbers when the file lists them in another order (the record has their names); the record notes the rest pose.
		// 21: the record warns of stray meshes beside a character and of clips Blender cut to its frame rate.
		// 22: drafts among the clips beside the model.
		uint32_t GetVersion() const override { return 22; }
		bool KeepsPartNumbers() const override { return true; }
		bool ReadsExternalFiles() const override { return true; }
		// The URIs of the model's buffers and images that name files (data URIs and buffers in a .glb are no files); fails for
		// URLs and absolute paths.
		bool FindExternalFiles(std::span<const uint8_t> data, std::vector<std::string>& outRelativePaths, std::string* outError) const override;
		nlohmann::json GetDefaultSettings(const std::filesystem::path& sourcePath) const override;
		nlohmann::json GetNewFileSettings(const std::filesystem::path& sourcePath) const override;
		std::vector<PropertyInfo> GetSettingsProperties() const override;
		// LODCount needs GenerateLODs, the texture settings ImportMaterials, TextureQuality compressed textures.
		std::string GetInactiveReason(std::string_view setting, const nlohmann::json& settings) const override;
		bool Import(const ImportContext& context, ImportResult& result, std::string* outError) const override;
		// The clips beside the model (ModelClipFile): every clip is made again with them, and nothing else.
		std::vector<std::string> GetCompanionExtensions() const override;
		bool IsFromCompanions(std::string_view subAssetKey) const override;
		bool ImportCompanions(const ImportContext& context, ImportResult& result, std::string* outError) const override;
		// The link to the Blender file (ModelClipFile::Blend) goes on naming the file it named: that one is the person's, may be open
		// in Blender, and stays where it is when only the model moves.
		std::optional<std::vector<uint8_t>> MoveCompanion(std::string_view extension, std::span<const uint8_t> bytes, const std::filesystem::path& from,
			const std::filesystem::path& to, const std::function<std::filesystem::path(const std::filesystem::path&)>& findMoved) const override;
		// From the document (a .glb's JSON chunk, a .gltf; read past the head up to c_MaxEstimatedDocumentBytes): its buffers,
		// twice (read and converted), and its images, embedded or files beside it, by their headers as textures count
		// (TextureImporter::EstimateImageMemory); four times the source's size when the document cannot be read, or more.
		uint64_t EstimateImportMemory(const ImportEstimateSource& source, const nlohmann::json& settings) const override;
		// The longest JSON document (a .gltf, a .glb's JSON chunk) an estimate reads; a longer one counts by its file's size.
		static constexpr uint64_t c_MaxEstimatedDocumentBytes = 64ull << 20;

		// The most patterns a node list holds, and the longest pattern: further and longer ones are ignored (with a warning
		// on import), which keeps matching every node of a large file against them quick.
		static constexpr size_t c_MaxNodePatterns = 256;
		static constexpr size_t c_MaxNodePatternLength = 256;
		// The patterns of an IncludeNodes or ExcludeNodes setting: node names separated by commas, with the spaces around them
		// dropped, each once. `outIgnored` (when given) is set when patterns were ignored for the limits above.
		static std::vector<std::string> ParseNodePatterns(std::string_view list, bool* outIgnored = nullptr);
		// Whether a node's name matches a pattern: '*' stands for any run of characters, '?' for any one byte, and letters
		// match in either case ("*shield" matches "Round_Shield").
		static bool MatchNodePattern(std::string_view pattern, std::string_view name);
		// Sets each node's Selection: a node an `exclude` pattern matches is left out with everything under it. Without
		// `include` patterns every other node is imported; with them, nodes one matches are imported with everything under
		// them, their ancestors only placed, and the others left out. Returns the patterns that match no node, in their order.
		static std::vector<std::string> SelectNodes(std::span<GltfNodeInfo> nodes, std::span<const std::string> include, std::span<const std::string> exclude);
		// SelectNodes with the IncludeNodes and ExcludeNodes of import settings, read as an import reads them.
		static std::vector<std::string> SelectNodes(std::span<GltfNodeInfo> nodes, const nlohmann::json& settings);
		// The node hierarchy of a .gltf or .glb file (its document only: no buffer or image is read), every node Imported.
		// False, with the error, when the bytes are no glTF document. `fileData` may also be a .glb's JSON chunk alone
		// (ReadNodeDocument).
		static bool ReadNodes(std::span<const uint8_t> fileData, std::vector<GltfNodeInfo>& outNodes, std::string* outError = nullptr);
		// The bytes of a model's file ReadNodes needs: a .glb's JSON chunk only (its header says how long; the binary chunk,
		// the bulk of the file, is not read), or all of a .gltf. `read(offset, maxBytes)` reads at most maxBytes of the file from
		// offset on (fewer at its end), null when it cannot; so is the result.
		static std::optional<std::vector<uint8_t>> ReadNodeDocument(
			const std::function<std::optional<std::vector<uint8_t>>(uint64_t offset, uint64_t maxBytes)>& read);
		// The clips a model's own file has, whatever lies beside it, as its last import found them (EditorAssetManager::
		// GetImportRecord). None for a model without a skeleton, which can have no clips.
		static std::vector<ModelOwnClip> FindOwnClips(const nlohmann::json& importRecord);
		// Where the clip of a sub-asset ("Animation/<key>") came from at that import; Model for what is no clip, and for a clip
		// whose keys from Blender could not be used, so that the model's own plays.
		static ModelClipOrigin FindClipOrigin(const nlohmann::json& importRecord, std::string_view subAssetKey);
		// The key of the clip a mirrored or drafted clip was made from; empty for every other one.
		static std::string FindClipSource(const nlohmann::json& importRecord, std::string_view subAssetKey);
		// How a drafted clip was made; nothing for every other one.
		static std::optional<ClipDraftSettings> FindClipDraft(const nlohmann::json& importRecord, std::string_view subAssetKey);
		// Whether that import gave the model with clips cameras or lights: such a model is worth placing without any mesh.
		static bool HasCamerasOrLights(const nlohmann::json& importRecord);
		// Whether the model's file has a skin, and so bones a person can pose; an animation without one moves whole objects.
		static bool HasBones(const nlohmann::json& importRecord);
		// The Blender file the clips beside the model come from, as its clip file names it (ModelClipFile::Blend); empty without one.
		static std::string FindBlend(const nlohmann::json& importRecord);
		// The clip of an action in the .glb that Blender's exporter made of it (ModelClip::Keys), in the file's own units; its channels
		// name the file's nodes. Null, with the reason, when it holds none that can be used. Any thread.
		static Ref<AnimationClip> ReadClip(std::span<const uint8_t> glb, const std::string& action, std::string* outError = nullptr);
	};

}
