// Derived from Esoterica (MIT, c99a946): Code/EngineTools/NodeGraph/NodeGraph_View.cpp (state machine graphs)
#pragma once

#include "UI/AnimationGraphCanvas.h"

#include <glm/glm.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Strata
{

	struct AnimationGraphData;

	// The state machine view of the animation graph editor: the states of one state machine node as boxes and its
	// transitions as arrows between them, drawn with ImDrawList as Esoterica's NodeGraph_View draws state machine graphs.
	// Arrows run between the boxes' borders, offset to their left so that the transitions of a pair of states both show;
	// the entry state's title is marked; transitions from any state leave the "Any state" box above the states (Esoterica's
	// global transitions). It pans and zooms as the flow canvas does (AnimationGraphCanvas). Left clicks select states and
	// transitions (Ctrl or Shift toggles), a box selects states, a drag moves the selected states (one moveNodes when it
	// ends), Alt and a drag from a state (or any drag from the "Any state" box) draws a transition that turns green over a
	// state it may go to and red otherwise (AnimationGraphEdit::CheckTransition), a double-click on a state or transition asks
	// to open its graph, Delete removes the selection and a right click opens a menu (add a state; on a state: open, make it
	// the entry state, add a transition from any state, delete; on a transition: open, delete).
	//
	// As the flow canvas, it never changes the document: it asks for edits (AnimationGraphEdit actions) through the function
	// it is given, at most one per frame, and caches its geometry per document version, machine and font size.
	//
	// In debug mode (SetDebugView) the update shown lights the active state and the states that share the machine's pose with
	// their weights (the others dimmed), the active state's time as a bar, and the transitions under way with their progress.
	// Main thread only.
	class AnimationStateMachineCanvas
	{
	public:
		using EditFunction = AnimationGraphCanvas::EditFunction;
		// The id the "Any state" box answers to in hit tests and FindState.
		static constexpr std::string_view c_AnyState = "$AnyState";

		// Draws the states of the machine held by node `machine` (an index into AnimationGraphData::StateMachines) in a child
		// region of `size` (0: the rest of the window's space) and handles its input.
		void Draw(const AnimationGraphData& data, uint32_t machine, uint64_t version, const EditFunction& edit,
			const ImVec2& size = ImVec2(0.0f, 0.0f));

		// The selected state and transition ids.
		const std::vector<std::string>& GetSelection() const { return m_Selection; }
		void SetSelection(std::vector<std::string> ids) { m_Selection = std::move(ids); }
		bool IsInteracting() const { return m_Drag != DragMode::None; }
		// Whether the canvas has the keyboard and nothing is dragged in it: it reads its keys.
		bool TakesKeys() const { return m_Focused && m_Drag == DragMode::None; }
		float GetZoom() const;
		glm::vec2 GetViewOffset() const;
		// The state or transition whose graph a double-click (or the menu's Open) asked to show since the last call ("" for
		// none).
		std::string TakeOpenRequest() { return std::exchange(m_OpenRequest, std::string()); }
		// Centers the view on a state or transition when the machine is drawn next.
		void CenterOn(std::string id) { m_CenterOn = std::move(id); }
		// Fits the machine's states into the canvas when it is drawn next (AnimationGraphCanvas::FitBox): what a machine shown
		// the first time gets, and Frame all (the F key on the canvas, the Graph panel's button).
		void ResetView();
		// Lays the states out in layers from the entry state (animgraph.layout, one undo step) and fits them into the view.
		void Tidy();
		// The update debug mode shows (null, or a view that shows nothing: off); it must outlive the next Draw. States drawn
		// record the probes "AnimationGraph.Debug.State.<id>" (text "active <weight>", "<weight>" or "inactive"), transitions
		// "AnimationGraph.Debug.Transition.<id>" ("progress <fraction>" while under way, else "idle").
		void SetDebugView(const AnimationGraphDebugView* view) { m_Debug = view; }

		// Where the latest frame drew things, in screen coordinates (tests drive the canvas through these).
		ImVec2 CanvasToScreen(const glm::vec2& position) const;
		glm::vec2 ScreenToCanvas(const ImVec2& position) const;
		std::optional<ImVec2> FindState(std::string_view id) const; // The middle of a state's box (c_AnyState: the "Any state" box)
		std::optional<ImVec2> FindTransition(std::string_view id) const; // The middle of a transition's arrow
		std::vector<ImVec2> FindTransitionPath(std::string_view id) const; // The corners of a transition's route (empty: none)
		std::optional<std::pair<ImVec2, ImVec2>> FindStateBox(std::string_view id) const; // A state's box: its corners
		ImVec2 GetCanvasMin() const { return m_CanvasMin; }
		ImVec2 GetCanvasMax() const { return m_CanvasMax; }
		uint32_t GetDrawnStateCount() const { return m_DrawnStates; }
		uint32_t GetDrawnTransitionCount() const { return m_DrawnTransitions; }
	private:
		struct StateLayout
		{
			std::string Id;
			std::string Name;
			glm::vec2 Position = glm::vec2(0.0f);
			glm::vec2 Size = glm::vec2(0.0f);
			bool Entry = false;
			bool IsAnyState = false;
			std::string DebugProbe; // "AnimationGraph.Debug.State.<id>"
		};

		struct TransitionLayout
		{
			std::string Id;
			uint32_t From = 0; // Indices into m_States (the "Any state" box for global transitions)
			uint32_t To = 0;
			std::string DebugProbe; // "AnimationGraph.Debug.Transition.<id>"
		};

		struct View
		{
			glm::vec2 Offset = glm::vec2(0.0f);
			float Zoom = 1.0f;
			bool Placed = false; // Fitted to the graph once
			bool Fitted = false; // Fitted and not moved since: fitted again when the canvas changes size
			glm::vec2 Size = glm::vec2(0.0f); // The canvas's size when the view was last drawn
		};

		enum class DragMode : uint8_t
		{
			None = 0,
			View,
			States,
			Transition,
			Box
		};

		struct PendingEdit
		{
			std::string Action;
			nlohmann::json Parameters;
			bool SelectResult = false;
		};

		void RebuildLayout(const AnimationGraphData& data, uint32_t machine);
		void FitView(View& view, const glm::vec2& canvasSize) const;
		glm::vec2 GetStatePosition(size_t state) const;
		// The arrow of a transition between the borders of its states, in canvas units.
		void GetArrow(const TransitionLayout& transition, glm::vec2& outStart, glm::vec2& outEnd) const;
		// The route a transition is drawn along (canvas units), its head at the last point, so that it crosses no other state
		// (an arrow through a state would read as transitions that do not exist):
		//  - between two states, the arrow between their borders; where it would pass through a third state, a route beside
		//    both (a lane right, else left, of them), else out of the source's side, along a lane below every state and up
		//    beside the target (the arrow, when no route is clear);
		//  - from the "Any state" box, along a lane above the states and down into its target, beside the column when another
		//    state is above the target.
		// Routes are kept until a state moves (GetRoute). Returns how many points it has.
		static constexpr size_t c_MaxPathPoints = 6;
		size_t GetPath(const TransitionLayout& transition, std::array<glm::vec2, c_MaxPathPoints>& outPoints) const;
		size_t ComputePath(const TransitionLayout& transition, std::array<glm::vec2, c_MaxPathPoints>& outPoints) const;
		// Whether a route passes through a state other than `from` and `to` (touching a border does not count).
		bool CrossesOtherState(const std::array<glm::vec2, c_MaxPathPoints>& points, size_t count, uint32_t from, uint32_t to) const;
		// A route around the states for a transition whose arrow passes through one; 0 when no candidate is clear.
		size_t RouteAround(const TransitionLayout& transition, size_t ordinal, std::array<glm::vec2, c_MaxPathPoints>& outPoints) const;
		void UpdateHover(const ImVec2& mouse);
		// Ends a press or drag without what its release would do (no edit, no selection change).
		void CancelInteraction();
		void HandleInput(const AnimationGraphData& data, bool hovered, const ImVec2& mouse);
		void DrawTransitions(ImDrawList& drawList);
		void DrawStates(ImDrawList& drawList);
		void DrawStateDebug(ImDrawList& drawList, const StateLayout& state, const ImVec2& min, const ImVec2& max);
		void DrawDragPreview(ImDrawList& drawList, const AnimationGraphData& data, const ImVec2& mouse);
		void DrawContextMenu(const AnimationGraphData& data);
		void Request(std::string action, nlohmann::json parameters, bool selectResult = false);
		void DeleteSelection();
		bool IsSelected(std::string_view id) const;
		View& CurrentView();
		const View* FindCurrentView() const;
		float GetScale() const;
	private:
		std::vector<StateLayout> m_States; // The last one is the "Any state" box
		std::unordered_map<std::string, size_t> m_StateIndex;
		std::vector<TransitionLayout> m_Transitions;
		uint64_t m_LayoutVersion = 0;
		uint32_t m_LayoutMachine = ~0u;
		float m_LayoutFontSize = 0.0f;
		const AnimationGraphData* m_LayoutData = nullptr;
		std::string m_MachineNode; // The id of the node holding the machine

		std::unordered_map<std::string, View> m_Views; // By the machine node's id
		std::vector<std::string> m_Selection;

		ImVec2 m_CanvasMin = ImVec2(0.0f, 0.0f);
		ImVec2 m_CanvasMax = ImVec2(0.0f, 0.0f);
		float m_Unit = 1.0f;
		uint32_t m_DrawnStates = 0;
		uint32_t m_DrawnTransitions = 0;
		bool m_Focused = false;

		int32_t m_HoveredState = -1;
		int32_t m_HoveredTransition = -1;

		int m_InputFrame = -1; // The ImGui frame whose input the canvas handled last
		DragMode m_Drag = DragMode::None;
		bool m_LeftPressed = false;
		bool m_OtherPressed = false;
		bool m_PressedWithAlt = false;
		int32_t m_PressedState = -1;
		int32_t m_PressedTransition = -1;
		ImVec2 m_PressPosition = ImVec2(0.0f, 0.0f);
		glm::vec2 m_DragStartOffset = glm::vec2(0.0f);
		glm::vec2 m_DragOffset = glm::vec2(0.0f);
		std::vector<bool> m_Dragged; // Per state: moved by the drag

		struct Route
		{
			std::array<glm::vec2, c_MaxPathPoints> Points = {};
			size_t Count = 0;
		};
		// Each transition's route (ComputePath), made for the states' positions in m_RoutedPositions: made again when a state
		// moves (a drag, a layout), never per frame otherwise.
		mutable std::vector<Route> m_Routes;
		mutable std::vector<glm::vec2> m_RoutedPositions;

		bool m_OpenMenu = false;
		// What the menu opened on, by id (a layout rebuilt while it is open reorders the arrays): a state, or a transition.
		std::string m_MenuState;
		std::string m_MenuTransition;
		glm::vec2 m_MenuPosition = glm::vec2(0.0f);

		std::optional<PendingEdit> m_Pending;
		std::string m_OpenRequest;
		std::string m_CenterOn;
		const AnimationGraphDebugView* m_Debug = nullptr;
	};

}
