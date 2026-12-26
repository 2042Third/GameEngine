#pragma once

#include "Editor/AudioPreview.h"
#include "Editor/ModelSize.h"
#include "UI/AnimationAssetViews.h"
#include "UI/UseForMovement.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/MaterialEditor.h"
#include "UI/ParticleSystemEditor.h"

#include <Strata/Asset/Asset.h>
#include <Strata/Asset/GltfImporter.h>
#include <Strata/Core/Base.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	class AssetImporter;
	class EditorAssetManager;
	class EditorContext;
	class Skeleton;

	// The asset the editor inspects (EditorContext::GetInspectedAsset: clicked in the Content Browser, or selection.set
	// {asset}), in a panel tabbed with the Inspector that comes to the front when an asset is inspected:
	// - a header with the asset's type, name, path and handle (with a copy button), and its actions (open a scene, add a
	//   prefab or model to the scene, re-import);
	// - a material's properties, edited live (MaterialEditor: a drag previews and is one undo step);
	// - a particle effect's emitters and modules (ParticleSystemEditor: the same, and the Scene view's preview controls);
	// - a skeleton's joints, an animation clip's channels, and an animation controller's parameters, states and transitions
	//   as editable tables (AnimationAssetViews: one undo step per edit);
	// - the import settings of an imported asset (texture, model, audio clip; fonts have none) as a draft: Apply runs
	//   asset.setImportSettings through the command runner (the import runs in the background and the panel shows it),
	//   Revert discards the draft;
	// - a texture's image; the thumbnail of a material, mesh, model or prefab, large; a model's summary (meshes, triangles,
	//   materials, levels of detail, sub-assets) and its clips, each saying where it comes from; an audio clip's duration and waveform, with Play and Stop on a preview voice;
	// - the asset's state and stored size;
	// - why its last import failed, and its warnings, under the actions.
	class AssetInspectorPanel : public EditorPanel
	{
	public:
		void OnImGuiRender(EditorPanelContext& context) override;
		void OnHidden(EditorPanelContext& context) override;
	private:
		struct ClipsView;

		void DrawHeader(const AssetMetadata& metadata);
		void DrawActions(EditorPanelContext& context, const AssetMetadata& metadata, const AssetImporter* importer);
		// Why the asset's last import failed, and its warnings, under the actions: what a person fixing it (sent here by an
		// import failure's toast) reads first, next to the settings they may change.
		void DrawImportOutcome(EditorAssetManager& assets, const AssetMetadata& metadata);
		void DrawImportSettings(EditorPanelContext& context, EditorAssetManager& assets, const AssetMetadata& metadata, const AssetImporter& importer);
		void DrawTexturePreview(AssetHandle handle);
		void DrawThumbnail(EditorContext& context, AssetHandle handle);
		// A model's sub-assets and triangles.
		void DrawModelSummary(EditorAssetManager& assets, const AssetMetadata& metadata, const ClipsView& clips);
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
			bool Measured = false;   // Size holds what an instance draws
			glm::vec3 Size { 0.0f }; // At the import's Scale
			std::string SizeText;
			std::optional<ModelSize::Warning> Warning;
			std::string ButtonLabel;
			std::string ButtonTooltip;
		};
		// The clips of the inspected model, or where the inspected clip comes from: made again only when the asset manager's
		// change version moves.
		struct ClipsView
		{
			struct Row
			{
				AssetHandle Clip = UUID::Null();
				std::string Name;
				std::string Origin; // "from Blender", "mirrors StrafeLeft"; empty for the model's own
			};

			AssetHandle Handle = UUID::Null();
			uint64_t ChangeVersion = 0;
			// "Animations only: 15 clips" of a file without meshes (Mixamo's "without skin", clips exported alone); empty for others.
			std::string AnimationsOnly;
			std::string Count; // "16 (2 from Blender, 1 mirrored)"
			std::vector<Row> Rows;
			std::string Origin; // Of a clip kept beside its model: where it comes from and which file keeps it
			bool HasSkeleton = false;
			AssetHandle Animated = UUID::Null(); // The model, when it has bones or clips (BlenderActions::FindModel)
			std::string Unavailable;             // Why it cannot be edited in Blender (BlenderBridge::DescribeUnavailable)
			bool Follows = false;                // A clip made from another one
		};
		const ClipsView& GetClips(const EditorContext& context, EditorAssetManager& assets, const AssetMetadata& metadata);
		// Whether a model's file holds only animations: it has no size, no preview and nothing to add to a scene.
		bool IsAnimationsOnly(const EditorContext& context, EditorAssetManager& assets, const AssetMetadata& metadata);
		// What a file of clips alone is for, in place of the size of a model that draws something.
		void DrawAnimationsOnly(const ClipsView& clips);
		// A model's clips by name, each a link to the clip.
		void DrawClips(EditorPanelContext& panelContext, const ClipsView& clips);
		// What Blender offers a character, or a clip of one: buttons, and the notes that wait for the person (BlenderBridge).
		void DrawBlender(EditorPanelContext& panelContext, EditorAssetManager& assets, const AssetMetadata& metadata);
		const ModelSizeView& GetModelSize(EditorContext& context, EditorAssetManager& assets, AssetHandle handle);
		// The row under Scale in a model's import settings: its size at the edited Scale (what Apply would make of it).
		void DrawImportedSize(EditorContext& context, EditorAssetManager& assets, const AssetMetadata& metadata);
		// What an empty Left Foot or Right Foot stands for: the joint found by its name, or that none was. Empty: not known.
		const std::string& GetFootHint(const EditorAssetManager& assets, AssetHandle model, bool left);
		// The Parts list of a glTF model's import settings: its file's nodes with a check box each, which edits the draft's
		// Exclude Nodes.
		void DrawModelParts(EditorPanelContext& panelContext, EditorAssetManager& assets, const AssetMetadata& metadata);
		void DrawAudioPreview(AssetHandle handle);
		void DrawDetails(EditorAssetManager& assets, const AssetMetadata& metadata);
		// A World asset: its layers, its cells and what its cook measured.
		void DrawWorldSummary(EditorAssetManager& assets, const AssetMetadata& metadata);
	private:
		MaterialEditor m_MaterialEditor;
		ParticleSystemEditor m_EffectEditor;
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
		// The last Apply (or Reimport, or the Scale button), shared with the command's completion (the runner completes it in a later frame).
		struct ApplyState
		{
			bool Running = false;
			std::string Error;
			nlohmann::json Settings; // The asset's import settings after it: what Error is about
		};
		Ref<ApplyState> m_Apply = CreateRef<ApplyState>();
		ModelSizeView m_ModelSize;
		ClipsView m_Clips;
		// The size row's text, formatted again only when the size or the Scales change.
		struct ImportedSizeText
		{
			AssetHandle Handle = UUID::Null();
			std::string SizeText;
			float Saved = 0.0f;
			float Edited = 0.0f;
			bool PartsEdited = false;
			std::string Text;
		};
		ImportedSizeText m_ImportedSize;
		std::weak_ptr<const Skeleton> m_FeetOf;       // m_FootHints are read off
		std::array<std::string, 2> m_FootHints;
		// The Parts list: the nodes asset.modelNodes read from the model's file (again when its content stamp moves), what the
		// draft's node lists make of them (again when they change) and the rows shown (nodes without anything to draw under
		// them are not listed; a collapsed node hides what is under it). Shared with the command's completion.
		struct ModelParts
		{
			// Why a row has no check box (Unlistable): its name reads as a pattern, or other nodes share it.
			static constexpr uint8_t c_PatternName = 1;
			static constexpr uint8_t c_SharedName = 2;

			AssetHandle Asset = UUID::Null();
			uint64_t Stamp = 0;
			uint64_t Request = 0; // Completions of older requests are dropped
			bool Reading = false;
			std::string Error;
			std::vector<GltfNodeInfo> Nodes;
			std::vector<uint8_t> Listed;      // Per node: it or a node under it has a mesh, camera or light
			std::vector<uint8_t> HasChildren; // Per node: listed nodes under it
			std::vector<uint8_t> Collapsed;
			std::vector<uint8_t> Unlistable;     // Per node: 0, c_PatternName or c_SharedName
			std::vector<std::string> ProbeKeys;  // Per node: "AssetInspector.Parts.<name>"
			std::vector<uint32_t> Rows; // Positions in Nodes of the rows shown
			bool RowsStale = true;
			// The node lists the selections were made for, and Exclude Nodes' patterns.
			bool Selected = false;
			std::string IncludeFor;
			std::string ExcludeFor;
			std::vector<std::string> Excluded;
			std::string Summary;  // "<imported> of <parts>": the nodes that draw (a mesh, camera or light)
			std::string Problems; // Patterns that match no node, and lists that leave nothing; empty without
		};
		Ref<ModelParts> m_Parts = CreateRef<ModelParts>();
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
