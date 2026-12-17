#pragma once

#include "Editor/EditorCommands.h"
#include "Editor/UndoStack.h"

#include <Strata/Animation/AnimationController.h>
#include <Strata/Asset/Asset.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Asset/TextureImporter.h>
#include <Strata/Reflection/Property.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Strata
{

	class AnimationNodeRegistry;
	class AssetDocumentAction;
	class AssetManagerBase;
	class EditorAssetManager;
	class EditorContext;
	struct AnimationGraphData;
	struct MaterialProperties;

	// A texture in a material slot whose import usage does not fit the slot (AssetEdit::FindTextureUsageMismatches).
	struct TextureUsageMismatch
	{
		std::string Property;  // The slot: a material's map property, "NormalMap", "BaseColorMap", "ClearcoatMap"...
		AssetHandle Texture = UUID::Null();
		TextureUsage Usage = TextureUsage::Color;    // As the texture is imported
		TextureUsage Expected = TextureUsage::Color; // What the slot reads it as
	};

	// A grayscale texture in two or more of a material's roughness, metallic and occlusion maps whose factors let it show
	// (AssetEdit::FindGrayscaleSharedMaps): read as if it packed several values, each of those maps reads the same ones (the
	// roughness as metalness too).
	struct GrayscaleSharedMap
	{
		AssetHandle Texture = UUID::Null();
		std::vector<std::string> Properties; // The maps that read it, of "RoughnessMap", "MetallicMap" and "OcclusionMap", in that order
		std::string Keep;                    // The one of them it belongs in: what its name says it holds, else the first
		// The factors the fix puts back to their default with the maps it clears: a Roughness or Metallic of 1, which a map
		// given to the material set (AssetEdit::BuildMaterialDocument).
		std::vector<std::pair<std::string, float>> Resets;
	};

	// What FindGrayscaleSharedMaps found, and the textures it could not look at yet (they are not loaded; it requested them).
	struct GrayscaleSharedMapCheck
	{
		std::vector<GrayscaleSharedMap> Maps;
		std::vector<AssetHandle> Pending;
	};

	// Edits of engine-native asset documents (".stmat", ".stprefab", ".stscene", ".stanimator": JSON the engine writes itself)
	// with undo.
	// An edit publishes the new document as the loaded asset at once (AssetManagerBase::ReplaceLoadedAsset), so everything
	// that uses the asset shows the change in the same frame, and saves its file in the background through the editor's
	// DocumentSaver (SaveDocument), so that no edit writes a file in the frame; a preview only publishes it, for live edits
	// while a value is dragged. Undo and redo save through it too, and the commands that close the project or quit wait for
	// those saves (CommandUtils::AfterSaves).
	namespace AssetEdit
	{

		// The document as saved: the bytes of the asset's file. Fails for assets that are not documents of the project. Only
		// for code that runs once no save is in flight (the export); edits read with the context.
		bool ReadDocument(const EditorAssetManager& assets, AssetHandle handle, std::vector<uint8_t>& outDocument, std::string* outError = nullptr);
		// The document as it is being saved: the bytes the newest save in flight writes into the asset's file
		// (DocumentSaver::FindPendingDocument), else the file's. What an edit's undo step starts from. Fails as the form above
		// does, and while the edited scene's save writes the asset from its snapshot (no bytes to read yet).
		bool ReadDocument(const EditorContext& context, AssetHandle handle, std::vector<uint8_t>& outDocument, std::string* outError = nullptr);
		// Validates the document by the type's loader, publishes it as the loaded asset at once (also when the asset was not
		// loaded: until its file is written, a load would read the older one) and saves it into the asset's file in the
		// background (the context's DocumentSaver, a DocumentSaveKind::AssetEdit request whose ID goes to `outSave`;
		// editor.status lists the save). The published object stays loaded until the file is written, and an asset reloaded
		// meanwhile (from the older file) is reloaded again once it is. Fails, changing nothing, without a project, for assets
		// that are not documents of the project and for documents the loader refuses. When the write fails (and no newer save
		// of the asset is on its way, which then decides), the loaded asset follows the file again and a notification says
		// that the change was taken back, why and what to do.
		bool SaveDocument(EditorContext& context, AssetHandle handle, std::span<const uint8_t> document, std::string* outError = nullptr,
			uint64_t* outSave = nullptr);
		// SaveDocument for a document the engine made together with its object (a navigation bake serialized on its job): the
		// object is published as it is, without the loader reading the document again on the main thread. The caller
		// guarantees that the two agree. Fails, changing nothing, as SaveDocument does, and for an object of another type.
		bool SaveObject(EditorContext& context, AssetHandle handle, Ref<Asset> object, std::string document, std::string* outError = nullptr,
			uint64_t* outSave = nullptr);
		// Writes the document (validated by the type's loader) to the asset's file in the frame and publishes it as the
		// loaded asset when the asset is loaded or loading (an unloaded one reads the file when it is next requested). Only
		// for code that runs once no save is in flight (the export's cooked index) and tools; edits use SaveDocument.
		bool ApplyDocument(EditorAssetManager& assets, AssetHandle handle, std::span<const uint8_t> document, std::string* outError = nullptr);
		// Publishes the document as the loaded asset without writing the file: a live preview, until the next saved edit,
		// undo or reload of the file replaces it.
		bool PreviewDocument(EditorAssetManager& assets, AssetHandle handle, std::span<const uint8_t> document, std::string* outError = nullptr);

		// "AlphaCutoff, AlphaMode, BaseColor, ...": the properties of materials, for messages.
		std::string ListMaterialProperties();
		// A material document: `base` (a material's Material::Serialize) with the given property values applied, validated by
		// the loader and written in the canonical form (tabs, a final newline). Unknown properties fail with the list of known
		// ones and invalid values with the loader's message; both are InvalidParameters errors. "MetallicRoughnessMap" (glTF's
		// packed map, version 1 documents' slot) sets RoughnessMap and MetallicMap with their channels G and B and leaves the
		// factors as they are, as version 1 did. Otherwise a roughness or metallic map given to a material that had none sets
		// its factor (Roughness, Metallic) to 1 unless the values give the factor too: the map's values are then used as they
		// are, as a texture linked to an input is in Blender. Clearing the map puts a factor of 1 back to its default (Roughness
		// 0.5, Metallic 0), as unlinking the texture does there.
		std::optional<std::string> BuildMaterialDocument(const nlohmann::json& base, const nlohmann::json* properties, std::string* outError = nullptr,
			EditorCommandError* outErrorKind = nullptr);

		// How SetMaterialProperties applies a change.
		struct MaterialEdit
		{
			// Only the loaded material changes: no file is written and no undo step recorded (live edits while a value is
			// dragged). Otherwise the file is written, with what earlier previews changed, and one undo step is recorded whose
			// state before is the file as it was.
			bool Preview = false;
			// A saved edit merges into the previous undo step with the same key until UndoStack::BreakMerge (a drag that saves
			// every frame is one step). Empty: never merges, as each command is its own step.
			std::string MergeKey;
		};

		// Sets property values ({"BaseColor": [1, 0, 0, 1], ...}, in the forms material.set accepts) of a material of the open
		// project. The material is loaded if it is not (blocking: the edited asset must be at hand). Fails, changing nothing,
		// without a project, for built-in materials (they exist only in memory), unknown properties and invalid values;
		// `outErrorKind` tells requests that cannot be accepted (InvalidParameters) from edits that could not be carried out.
		bool SetMaterialProperties(EditorContext& context, AssetHandle material, const nlohmann::json& properties, const MaterialEdit& edit,
			std::string* outError = nullptr, EditorCommandError* outErrorKind = nullptr);
		// One property, as the asset inspector edits it: previews while `preview`, else saves with the merge key
		// "Material/<handle>/<property>", so a drag that saves every frame is one undo step.
		bool SetMaterialProperty(EditorContext& context, AssetHandle material, const PropertyInfo& property, const PropertyValue& value, bool preview,
			std::string* outError = nullptr);
		// Whether the loaded material shows what is saved (false while a preview is not saved): its file, or what a save in
		// flight writes into it. Loads nothing: an unloaded material is what its file holds.
		bool IsMaterialSaved(EditorContext& context, AssetHandle material);

		// The material's texture maps whose import usage does not fit their slot: the Normal Map slot reads normal maps
		// (NormalMap), Metal/Rough and Occlusion read linear data (a Color texture would be sRGB-decoded there), Base Color and
		// Emissive read color (a NormalMap or Data texture there is a mistake too). The usage comes from the texture's import
		// settings; textures a model's import made are left out (the importer chose their usage from the slot), as are
		// unknown ones. Empty without a project.
		std::vector<TextureUsageMismatch> FindTextureUsageMismatches(EditorContext& context, const MaterialProperties& properties);
		// What material.get, material.set and material.create report: [{property, texture, usage, expected, message, fix:
		// {command: "asset.setImportSettings", parameters: {asset, settings: {Usage}}}}].
		nlohmann::json DescribeTextureUsageMismatches(EditorContext& context, const std::vector<TextureUsageMismatch>& mismatches);
		// "aerial_rocks_02_nor_gl_1k is imported as Color: its normals will be wrong".
		std::string DescribeTextureUsageMismatch(EditorContext& context, const TextureUsageMismatch& mismatch);

		// The grayscale textures (TextureSpecification::Grayscale: one channel) the material names in two or more of its
		// roughness, metallic and occlusion maps, the mistake of a texture library's single map put where a packed map goes.
		// Maps whose factor is 0 (Metallic 0: no metal, whatever the map holds) and unlit materials show nothing of it and do not
		// count. Whether a texture is grayscale is known once it is loaded: those not loaded are requested and listed as pending;
		// handles the project does not know are skipped.
		GrayscaleSharedMapCheck FindGrayscaleSharedMaps(AssetManagerBase& assets, const MaterialProperties& properties);
		// The material.set parameters that fix it: {material, properties: {<the other maps>: null, <the factors in Resets>}}.
		nlohmann::json MakeGrayscaleSharedFix(AssetHandle material, const GrayscaleSharedMap& map);
		// What material.get, material.set and material.create report for them: [{kind: "grayscaleShared", property (the first map
		// it should leave), properties, texture, keep, message, fix: {command: "material.set", parameters (MakeGrayscaleSharedFix)}}].
		nlohmann::json DescribeGrayscaleSharedMaps(EditorContext& context, AssetHandle material, const std::vector<GrayscaleSharedMap>& maps);
		// "concrete_rough_1k is one grayscale map in Roughness Map and Metallic Map, so its bright areas look like metal. Keep it
		// only in Roughness Map (Metallic goes back to 0)".
		std::string DescribeGrayscaleSharedMap(EditorContext& context, const GrayscaleSharedMap& map);

		// An animation controller document (".stanimator") with `data` as its content, validated (AnimationController::Create)
		// and written in the canonical form (tabs, a final newline). Invalid content fails with the reason.
		std::optional<std::string> BuildControllerDocument(const AnimationControllerData& data, std::string* outError = nullptr);
		// Replaces the content of an animation controller of the open project: the file is saved (SaveDocument), the loaded
		// controller replaced (animators and previews follow) and one undo step named `name` recorded; consecutive edits with the same
		// non-empty merge key are one step. Fails, changing nothing, without a project, for assets that are not controllers of
		// the project (InvalidParameters) and for invalid content (InvalidParameters, with the reason).
		bool SetControllerData(EditorContext& context, AssetHandle controller, const AnimationControllerData& data, const std::string& name,
			const std::string& mergeKey = {}, std::string* outError = nullptr, EditorCommandError* outErrorKind = nullptr);
		// Saves a whole animation controller document (".stanimator", either version) over a controller of the open project
		// and publishes it, as SetControllerData does, and returns its undo step named `name` unrecorded, for the caller to
		// record alone or in a group (animation.upgradeController records it with the clip setups it creates); a document
		// equal to the file is not written and gives a step that changes nothing (IsNoOp). Fails (null), changing nothing,
		// without a project (Failed), for assets that are not controllers of the project and documents the loader refuses
		// (InvalidParameters, with the reason), and when the file cannot be read or the save cannot start (Failed).
		Scope<AssetDocumentAction> WriteControllerDocument(EditorContext& context, AssetHandle controller, std::string_view document, const std::string& name,
			const std::string& mergeKey = {}, std::string* outError = nullptr, EditorCommandError* outErrorKind = nullptr);
		// An animation graph controller document (".stanimator" version 2) with `data` as its graph, validated against the registry
		// (AnimationController::CreateGraph: data that does not compile is kept) and written in the canonical form.
		std::optional<std::string> BuildGraphDocument(const AnimationGraphData& data, const AnimationNodeRegistry& registry, std::string* outError = nullptr);
		// Replaces the graph of an animation graph controller of the open project, as SetControllerData does for version 1: the
		// file is saved, the loaded controller replaced and one undo step named `name` recorded (none when nothing changed).
		// Fails, changing nothing, without a project, for assets that are not controllers of the project and for invalid data.
		bool SetControllerGraph(EditorContext& context, AssetHandle controller, const AnimationGraphData& data, const AnimationNodeRegistry& registry,
			const std::string& name, std::string* outError = nullptr, EditorCommandError* outErrorKind = nullptr);

	}

	// Undo step of an edit of an asset document: the document's bytes before and after. Undo and redo publish them and
	// save them in the background (AssetEdit::SaveDocument); bytes the file already holds, with no save of the asset on its
	// way, are only published (the undo of an edit whose write failed writes nothing). The step does not change the scene,
	// so it never marks it unsaved. It refers to the project's asset manager weakly: once the project is closed (which clears the history anyway)
	// it does nothing.
	class AssetDocumentAction final : public EditorAction
	{
	public:
		// The context's project's asset.
		AssetDocumentAction(EditorContext& context, AssetHandle handle, std::string name, std::vector<uint8_t> before, std::vector<uint8_t> after,
			std::string mergeKey = {});

		const std::string& GetName() const override { return m_Name; }
		bool Execute(std::string* outError) override;
		bool Undo(std::string* outError) override;
		// Consecutive edits with the same non-empty key of the same asset: the step keeps its state before and takes the
		// next one's state after.
		bool MergeWith(const EditorAction& next) override;
		bool IsNoOp() const override { return m_Before == m_After; }
		bool ChangesScene() const override { return false; }
		// Undone and redone while playing for the documents the running game shows at once: materials, effects, animation
		// controllers and clip setups (not worlds or prefabs).
		bool AppliesWhilePlaying() const override;

		AssetHandle GetAsset() const { return m_Handle; }
		const std::vector<uint8_t>& GetBefore() const { return m_Before; }
		const std::vector<uint8_t>& GetAfter() const { return m_After; }
	private:
		bool Apply(const std::vector<uint8_t>& document, std::string* outError);
	private:
		EditorContext& m_Context; // Owns the history that owns this step
		std::weak_ptr<AssetManagerBase> m_Assets;
		AssetHandle m_Handle;
		std::string m_Name;
		std::vector<uint8_t> m_Before;
		std::vector<uint8_t> m_After;
		std::string m_MergeKey;
		AssetType m_Type = AssetType::None; // The asset's type when the step was made (AppliesWhilePlaying)
	};

}
