#pragma once

#include "UI/AnimationBoneMaskView.h"
#include "UI/AnimationGraphEditor.h"
#include "UI/AnimationGraphPreview.h"
#include "UI/AnimationGraphViews.h"
#include "UI/EditorPanelRegistry.h"

#include <Strata/Asset/Asset.h>

#include <cstdint>
#include <string>

namespace Strata
{

	// The animation graph editor's panels, sharing one AnimationGraphEditorState (EditorLayer makes it and gives it to each,
	// and to the Scene view for the bone mask colors). They show the graph controller (".stanimator" version 2) the Asset tab
	// inspects, keeping the last one otherwise, and edit only through the animgraph.* commands, run as the person's (one
	// undo step each; a drag one step when it ends).
	namespace AnimationGraphPanels
	{

		constexpr const char* c_Graph = "AnimationGraph";                // AnimationGraphPanel (EditorPanels::c_AnimationGraph)
		constexpr const char* c_Parameters = "AnimationGraphParameters"; // AnimationGraphParametersPanel
		constexpr const char* c_Properties = "AnimationGraphProperties"; // AnimationGraphPropertiesPanel
		constexpr const char* c_Validation = "AnimationGraphValidation"; // AnimationGraphValidationPanel
		constexpr const char* c_BoneMasks = "AnimationBoneMasks";        // AnimationBoneMasksPanel

	}

	// The graph (panel id "AnimationGraph"): the controller's name and whether its graph compiles over the breadcrumbs and
	// the canvas of where the editor looks (AnimationGraphView), with buttons that show the other panels.
	class AnimationGraphPanel : public EditorPanel
	{
	public:
		explicit AnimationGraphPanel(Ref<AnimationGraphEditorState> state = CreateRef<AnimationGraphEditorState>());

		void OnImGuiRender(EditorPanelContext& context) override;
		bool IsAnimating() const override { return m_View.IsInteracting(); }

		// Shows a controller (a graph controller of the project; others show why they cannot be edited here).
		void SetController(AssetHandle controller) { m_State->SetController(controller); }
		AssetHandle GetController() const { return m_State->GetController(); }
		// Shows the graph a state or transition owns ("": the root graph). A graph that does not exist shows the root graph.
		void SetGraph(std::string owner) { m_State->SetLocation({ std::move(owner), {} }); }
		const std::string& GetGraph() const { return m_State->GetLocation().Graph; }
		AnimationGraphCanvas& GetCanvas() { return m_View.GetCanvas(); }
		AnimationGraphView& GetView() { return m_View; }
		AnimationGraphEditorState& GetState() { return *m_State; }
		// Changes whenever the shown document does (another controller, or the controller edited, undone or reloaded).
		uint64_t GetDocumentVersion() const { return m_State->GetDocumentVersion(); }
	private:
		Ref<AnimationGraphEditorState> m_State;
		AnimationGraphView m_View;
	};

	// The parameters with their preview values (panel id AnimationGraphPanels::c_Parameters), and the preview that runs the
	// graph with them on the selected animator while the panel shows (AnimationGraphPreviewLink).
	class AnimationGraphParametersPanel : public EditorPanel
	{
	public:
		explicit AnimationGraphParametersPanel(Ref<AnimationGraphEditorState> state) : m_State(std::move(state)) {}
		void OnImGuiRender(EditorPanelContext& context) override;
		// Closed, the panel ends its preview (behind another tab the graph goes on running).
		void OnClosed(EditorPanelContext& context) override;
		AnimationGraphPreviewLink& GetPreview() { return m_Preview; }
	private:
		Ref<AnimationGraphEditorState> m_State;
		AnimationGraphParametersView m_View;
		AnimationGraphPreviewLink m_Preview;
	};

	// The selected node's, state's or transition's properties (panel id AnimationGraphPanels::c_Properties).
	class AnimationGraphPropertiesPanel : public EditorPanel
	{
	public:
		explicit AnimationGraphPropertiesPanel(Ref<AnimationGraphEditorState> state) : m_State(std::move(state)) {}
		void OnImGuiRender(EditorPanelContext& context) override;
	private:
		Ref<AnimationGraphEditorState> m_State;
		AnimationGraphPropertiesView m_View;
	};

	// The validation log (panel id AnimationGraphPanels::c_Validation).
	class AnimationGraphValidationPanel : public EditorPanel
	{
	public:
		explicit AnimationGraphValidationPanel(Ref<AnimationGraphEditorState> state) : m_State(std::move(state)) {}
		void OnImGuiRender(EditorPanelContext& context) override;
		const AnimationGraphValidationView& GetView() const { return m_View; }
	private:
		Ref<AnimationGraphEditorState> m_State;
		AnimationGraphValidationView m_View;
	};

	// The bone masks on a skeleton (panel id AnimationGraphPanels::c_BoneMasks): the one chosen in the panel, else the
	// selected animator's. While it is hidden, the Scene view shows no mask.
	class AnimationBoneMasksPanel : public EditorPanel
	{
	public:
		explicit AnimationBoneMasksPanel(Ref<AnimationGraphEditorState> state) : m_State(std::move(state)) {}
		void OnImGuiRender(EditorPanelContext& context) override;
		void OnHidden(EditorPanelContext& context) override;
	private:
		Ref<AnimationGraphEditorState> m_State;
		AnimationBoneMaskView m_View;
	};

}
