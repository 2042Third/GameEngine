// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp
// (the graph editor's shared state, navigation and breadcrumbs)
#pragma once

#include "Editor/AnimationDebugger.h"
#include "Editor/AnimationGraphNavigation.h"
#include "UI/AnimationGraphCanvas.h"
#include "UI/AnimationStateMachineCanvas.h"

#include <Strata/Animation/Graph/AnimationGraphTypes.h>
#include <Strata/Asset/Asset.h>
#include <Strata/Core/UUID.h>

#include <glm/glm.hpp>
#include <imgui.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Strata
{

	class AnimationNodeRegistry;
	struct AnimationGraphData;

	// Whether no link reaches the root graph's Result yet (a new graph): it is unfinished rather than broken, and the editor
	// says what to do next ("Connect a pose to Result") instead of why it does not compile.
	bool IsAwaitingRootPose(const AnimationGraphData& data);

	// The document the graph editor's views draw this frame: the data, the node types, a version that changes whenever the
	// document does, and the function that runs an edit (an AnimationGraphEdit action; the editor runs animgraph.* commands,
	// tests apply the action to their own document).
	struct AnimationGraphDocument
	{
		const AnimationGraphData* Data = nullptr;
		const AnimationNodeRegistry* Registry = nullptr;
		uint64_t Version = 0;
		AnimationGraphCanvas::EditFunction Edit;
	};

	// A value the Parameters view gives a parameter to preview the graph with (Esoterica's preview values): kept in the
	// editor, never in the document, so that the preview of an animator (AnimationPreview) can run the edited graph with
	// them. Triggers are set until the preview consumes them.
	struct AnimationGraphPreviewValue
	{
		std::string Name;
		GraphParameterType Type = GraphParameterType::Float;
		float Float = 0.0f;
		bool Bool = false;
		std::string ID;
		glm::vec3 Vector = glm::vec3(0.0f); // Vector and Target parameters
	};

	// What the Bone Masks view shows in the viewport: the weights (0 to 1, feathered) of the mask it edits by joint name,
	// which the Scene view draws on the selected animator's joints.
	struct AnimationBoneMaskOverlay
	{
		bool Enabled = false;
		std::string Mask;
		std::unordered_map<std::string, float> Weights;
		float DefaultWeight = 0.0f; // Joints the skeleton the view used does not have
		uint64_t Version = 0;
	};

	// What the graph editor's panels share (the Graph, Parameters, Properties, Validation, Bone Masks and Debugger panels):
	// the controller shown, where the Graph view looks (AnimationGraphNavigation::Location), the selection there, the preview
	// values, the bone mask overlay and the debugger's target with the update the views show of it. Plain state without
	// ImGui calls; main thread only.
	class AnimationGraphEditorState
	{
	public:
		using Location = AnimationGraphNavigation::Location;

		AssetHandle GetController() const { return m_Controller; }
		// Shows another controller from the root graph, without a selection or preview values.
		void SetController(AssetHandle controller);
		// The asset the inspector showed when the panels last followed it.
		AssetHandle GetFollowedInspection() const { return m_FollowedInspection; }
		void SetFollowedInspection(AssetHandle asset) { m_FollowedInspection = asset; }

		const Location& GetLocation() const { return m_Location; }
		// Looks elsewhere, without a selection (a breadcrumb then selects the item it came out of).
		void SetLocation(Location location);
		// Looks where an item is, selects it and centers the view on it (the Validation view's links, breadcrumbs).
		void Navigate(const AnimationGraphNavigation::Target& target);

		// The selected items of the location: node ids in a flow graph, state and transition ids in a state machine.
		const std::vector<std::string>& GetSelection() const { return m_Selection; }
		void SetSelection(std::vector<std::string> selection);
		// Changes whenever the selection does.
		uint64_t GetSelectionVersion() const { return m_SelectionVersion; }
		// The item the Graph view centers on when it draws next ("" for none), once.
		std::string TakeCenterRequest() { return std::exchange(m_CenterOn, std::string()); }

		// Counts a new document (another controller, or the controller edited, undone or reloaded) so that the views rebuild
		// what they cache.
		uint64_t GetDocumentVersion() const { return m_DocumentVersion; }
		void BumpDocumentVersion() { m_DocumentVersion++; }
		// Counts a new document when `data` is not the document seen last (a controller is replaced whenever its document
		// changes: edits, undo, reloads). Only compared: the state keeps nothing loaded.
		void TrackDocument(const Ref<const AnimationGraphData>& data);

		// The preview values, one per parameter of the document in its order: SyncPreviewValues keeps the values of
		// parameters that stay (by name and type) and gives new ones their defaults.
		void SyncPreviewValues(const AnimationGraphData& data);
		const std::vector<AnimationGraphPreviewValue>& GetPreviewValues() const { return m_PreviewValues; }
		AnimationGraphPreviewValue* FindPreviewValue(std::string_view name);
		// Changes whenever a preview value does (the preview hookup compares it).
		uint64_t GetPreviewVersion() const { return m_PreviewVersion; }
		void MarkPreviewChanged() { m_PreviewVersion++; }

		// The bone mask the Bone Masks view edits ("" for none) and the skeleton it shows the mask on.
		const std::string& GetBoneMask() const { return m_BoneMask; }
		void SetBoneMask(std::string mask) { m_BoneMask = std::move(mask); }
		AssetHandle GetMaskSkeleton() const { return m_MaskSkeleton; }
		void SetMaskSkeleton(AssetHandle skeleton) { m_MaskSkeleton = skeleton; }
		const AnimationBoneMaskOverlay& GetBoneMaskOverlay() const { return m_Overlay; }
		AnimationBoneMaskOverlay& GetBoneMaskOverlay() { return m_Overlay; }

		// The animator the debugger shows (Null: none): one playing the controller shown, by entity, or one recorded playing it
		// (also once it is gone: spawned by the game).
		UUID GetDebugTarget() const { return m_DebugTarget; }
		void SetDebugTarget(UUID entity) { m_DebugTarget = entity; }
		// The selection the debug target last followed: a newly selected animator that plays the controller becomes the
		// target, one chosen otherwise (a recording) stays while the selection does not change.
		UUID GetFollowedSelection() const { return m_FollowedSelection; }
		void SetFollowedSelection(UUID entity) { m_FollowedSelection = entity; }
		// The recorded update the views show (an index into the target's recording, oldest first), or -1: the live one while
		// the game plays, the newest recorded one after.
		int32_t GetReviewIndex() const { return m_ReviewIndex; }
		void SetReviewIndex(int32_t index) { m_ReviewIndex = index; }
		// The update the canvases show in debug mode (nothing shown: no debug mode), resolved by each panel before it draws
		// (it points into the running scene or a recording).
		const AnimationGraphDebugView& GetDebugView() const { return m_DebugView; }
		AnimationGraphDebugView& GetDebugView() { return m_DebugView; }
	private:
		AssetHandle m_Controller = UUID::Null();
		AssetHandle m_FollowedInspection = UUID::Null();
		Location m_Location;
		std::vector<std::string> m_Selection;
		uint64_t m_SelectionVersion = 0;
		std::string m_CenterOn;
		uint64_t m_DocumentVersion = 0;
		std::weak_ptr<const AnimationGraphData> m_Document;
		std::vector<AnimationGraphPreviewValue> m_PreviewValues;
		uint64_t m_PreviewVersion = 0;
		std::string m_BoneMask;
		AssetHandle m_MaskSkeleton = UUID::Null();
		AnimationBoneMaskOverlay m_Overlay;
		UUID m_DebugTarget = UUID::Null();
		UUID m_FollowedSelection = UUID::Null();
		int32_t m_ReviewIndex = -1;
		AnimationGraphDebugView m_DebugView;
	};

	// The Graph panel's contents: the breadcrumbs from the root graph to where the editor looks (each leads back there, as
	// Esoterica's navigation bar does) over the flow canvas (AnimationGraphCanvas) or, in a state machine, the state machine
	// canvas (AnimationStateMachineCanvas). A double-click on a state machine node opens its states, on a state or
	// transition its graph; graph.upLevel and graph.enterOrLeave do both with the keyboard. The canvases' selections are the
	// state's.
	class AnimationGraphView
	{
	public:
		void Draw(AnimationGraphEditorState& state, const AnimationGraphDocument& document, const ImVec2& size = ImVec2(0.0f, 0.0f));
		bool IsInteracting() const { return m_Canvas.IsInteracting() || m_Machine.IsInteracting(); }

		AnimationGraphCanvas& GetCanvas() { return m_Canvas; }
		AnimationStateMachineCanvas& GetStateMachineCanvas() { return m_Machine; }
		const AnimationGraphCanvas& GetCanvas() const { return m_Canvas; }
		const AnimationStateMachineCanvas& GetStateMachineCanvas() const { return m_Machine; }
		// The breadcrumbs drawn last (tests click them through their probe keys "AnimationGraph.Crumb.<index>").
		const std::vector<AnimationGraphNavigation::Crumb>& GetBreadcrumbs() const { return m_Crumbs; }
	private:
		void DrawBreadcrumbs(AnimationGraphEditorState& state);
		// Where the person went: its canvas takes the keyboard in the next frame, for their next key.
		void ShowLevel(AnimationGraphEditorState& state, AnimationGraphNavigation::Location location);
		// Up to the level of a breadcrumb, with the machine node, state or transition the person came out of selected.
		void LeadUpTo(AnimationGraphEditorState& state, size_t crumb);
		void HandleLevelKeys(AnimationGraphEditorState& state, const AnimationGraphData& data);
	private:
		AnimationGraphCanvas m_Canvas;
		AnimationStateMachineCanvas m_Machine;
		std::vector<AnimationGraphNavigation::Crumb> m_Crumbs;
		uint64_t m_CrumbsVersion = ~0ull;
		AnimationGraphNavigation::Location m_CrumbsLocation;
		bool m_FocusCanvas = false;
	};

}
