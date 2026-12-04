#pragma once

#include "Editor/AudioPreview.h"
#include "Editor/ModelSize.h"
#include "UI/AnimationAssetViews.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/MaterialEditor.h"

#include <Strata/Asset/Asset.h>
#include <Strata/Core/Base.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>

namespace Strata
{

	class AssetImporter;
	class EditorAssetManager;
	class EditorContext;

	// The asset the editor inspects (EditorContext::GetInspectedAsset: clicked in the Content Browser, or selection.set
	// {asset}), in a panel tabbed with the Inspector that comes to the front when an asset is inspected:
	// - a header with the asset's type, name, path and handle (with a copy button), and its actions (open a scene, add a
	//   prefab or model to the scene, re-import);
	// - a material's properties, edited live (MaterialEditor: a drag previews and is one undo step);
	// - a skeleton's joints, an animation clip's channels, and an animation controller's parameters, states and transitions
	//   as editable tables (AnimationAssetViews: one undo step per edit);
	// - the import settings of an imported asset (texture, model, audio clip; fonts have none) as a draft: Apply runs
	//   asset.setImportSettings through the command runner (the import runs in the background and the panel shows it),
	//   Revert discards the draft;
	// - a texture's image; the thumbnail of a material, mesh, model or prefab, large; a model's summary (meshes, triangles,
	//   materials, levels of detail, sub-assets); an audio clip's duration and waveform, with Play and Stop on a preview voice;
	// - the asset's state and stored size;
	// - why its last import failed, and its warnings, under the actions.
	class AssetInspectorPanel : public EditorPanel
	{
	public:
		void OnImGuiRender(EditorPanelContext& context) override;
		void OnHidden(EditorPanelContext& context) override;
	private:
		void DrawHeader(const AssetMetadata& metadata);
		void DrawActions(EditorPanelContext& context, const AssetMetadata& metadata, const AssetImporter* importer);
		// Why the asset's last import failed, and its warnings, under the actions: what a person fixing it (sent here by an
		// import failure's toast) reads first, next to the settings they may change.
		void DrawImportOutcome(EditorAssetManager& assets, const AssetMetadata& metadata);
		void DrawImportSettings(EditorPanelContext& context, EditorAssetManager& assets, const AssetMetadata& metadata, const AssetImporter& importer);
		void DrawTexturePreview(AssetHandle handle);
		void DrawThumbnail(EditorContext& context, AssetHandle handle);
		// A model's sub-assets and triangles.
		void DrawModelSummary(EditorAssetManager& assets, const AssetMetadata& metadata);
		// A model's size and, where it looks like a mistake of units (ModelSize), the warning and a button that imports it again
		// with the Scale that fixes it (asset.setImportSettings).
		void DrawModelSize(EditorPanelContext& panelContext, EditorAssetManager& assets, const AssetMetadata& metadata);
		// What DrawModelSize shows of a model, measured again only when the asset manager's change or content version moves
		// (or while it measures).
		struct ModelSizeView
		{
			AssetHandle Handle = UUID::Null();
			uint64_t ChangeVersion = 0;
			uint64_t ContentVersion = 0;
			bool Pending = false;
			std::string SizeText;
			std::optional<ModelSize::Warning> Warning;
			std::string ButtonLabel;
			std::string ButtonTooltip;
		};
		const ModelSizeView& GetModelSize(EditorContext& context, EditorAssetManager& assets, AssetHandle handle);
		void DrawAudioPreview(AssetHandle handle);
		void DrawDetails(EditorAssetManager& assets, const AssetMetadata& metadata);
		// A World asset: its layers, its cells and what its cook measured.
		void DrawWorldSummary(EditorAssetManager& assets, const AssetMetadata& metadata);
	private:
		MaterialEditor m_MaterialEditor;
		AnimationAssetViews m_AnimationViews;
		AudioPreview m_AudioPreview;
		AssetHandle m_Shown = UUID::Null(); // The asset drawn last: the preview voice stops when another one is inspected

		// The import settings being edited: as the asset has them (Saved) and as edited (Edited).
		struct ImportDraft
		{
			AssetHandle Asset = UUID::Null();
			nlohmann::json Saved;
			nlohmann::json Edited;
		};
		ImportDraft m_Draft;
		// The last Apply, shared with the command's completion (the runner completes it in a later frame).
		struct ApplyState
		{
			bool Running = false;
			std::string Error;
		};
		Ref<ApplyState> m_Apply = CreateRef<ApplyState>();
		ModelSizeView m_ModelSize;
		// The last world.cook the Cook button started, shared with its completion.
		struct CookState
		{
			bool Running = false;
			AssetHandle World = UUID::Null();
			std::string Outcome; // What it found, or why it failed
			bool Failed = false;
		};
		Ref<CookState> m_Cook = CreateRef<CookState>();
	};

}
