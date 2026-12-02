#pragma once

#include "UI/AnimationGraphCanvas.h"
#include "UI/EditorPanelRegistry.h"

#include <Strata/Asset/Asset.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace Strata
{

	class AnimationController;

	// The animation graph editor: the node canvas (UI/AnimationGraphCanvas) of an animation graph controller (".stanimator"
	// version 2). It follows the asset the inspector shows while that is a graph controller and keeps the last one
	// otherwise (SetController opens one), draws its name and whether its graph compiles above the canvas, and edits only
	// through the animgraph.* commands, run as the person's (one undo step each, a drag one step when it ends).
	//
	// The canvas shows one graph of the document at a time, the root graph unless SetGraph chose a state's or a transition's;
	// the state machine view, the breadcrumbs and the side panels build on these.
	class AnimationGraphPanel : public EditorPanel
	{
	public:
		void OnImGuiRender(EditorPanelContext& context) override;
		bool IsAnimating() const override { return m_Canvas.IsInteracting(); }

		// Shows a controller (a graph controller of the project; others show why they cannot be edited here).
		void SetController(AssetHandle controller);
		AssetHandle GetController() const { return m_Controller; }
		// Shows the graph a state or transition owns ("": the root graph). A graph that does not exist shows the root graph.
		void SetGraph(std::string owner) { m_GraphOwner = std::move(owner); }
		const std::string& GetGraph() const { return m_GraphOwner; }
		AnimationGraphCanvas& GetCanvas() { return m_Canvas; }
		// Changes whenever the shown document does (another controller, or the controller edited, undone or reloaded).
		uint64_t GetDocumentVersion() const { return m_Version; }
	private:
		AnimationGraphCanvas m_Canvas;
		AssetHandle m_Controller = UUID::Null();
		AssetHandle m_FollowedInspection = UUID::Null(); // The inspected asset last followed
		std::string m_GraphOwner;
		// The loaded controller the version was counted for (only compared: the panel keeps no asset loaded).
		std::weak_ptr<AnimationController> m_Source;
		uint64_t m_Version = 0;
	};

}
