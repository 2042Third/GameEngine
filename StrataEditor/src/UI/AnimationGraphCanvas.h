// Derived from Esoterica (MIT, c99a946): Code/EngineTools/NodeGraph/NodeGraph_View.cpp
#pragma once

#include <Strata/Animation/Graph/AnimationGraphTypes.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/UUID.h>

#include <glm/glm.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Strata
{

	class AnimationGraphDebugView;
	class AnimationNodeRegistry;
	struct AnimationNodeDescriptor;
	struct AnimationGraphData;
	struct AnimationGraphNodeDebug;

	// The node canvas of the animation graph editor: one flow graph of a document (the root graph, or a state's or
	// transition's), drawn with ImDrawList as Esoterica's NodeGraph_View draws its flow graphs: a grid that pans (right
	// or middle drag) and zooms around the mouse (wheel), nodes laid out from their types' registry descriptors (title,
	// typed input pins on the left, the output on the right; the graph's results as one more node), links as bezier
	// curves in the color of their type. Left clicks select (Ctrl or Shift toggles), a left drag on empty canvas
	// selects by a box, a drag on a node moves the selection, a drag from a pin draws a link that turns green over a
	// pin it may join and red otherwise (AnimationGraphEdit::CheckLink) and, let go on empty canvas, opens the menu of
	// the node types with a pin it may join (Esoterica's auto-connect menu: a type picked is added there, linked to the
	// pin, in one addNode), Alt and a click removes the link under the mouse or into the pin, Delete removes the
	// selection, F frames the graph (ResetView), Ctrl+C copies the selection to the clipboard (a JSON fragment:
	// AnimationGraphEdit::Copy) and Ctrl+V pastes a fragment at the mouse (the paste action), a double click on a state
	// machine node asks to open it (TakeOpenRequest), and a right click opens a menu of node types by category (with a
	// search field, Paste and Add comment) or of the node clicked (Open states, Copy). Comments are boxes behind the
	// nodes (Esoterica's comment nodes): their title bar selects and drags them, and a drag of a comment moves the
	// nodes inside it too; they copy and delete with the nodes.
	//
	// The canvas never changes the document: it asks for edits, AnimationGraphEdit actions with their parameters (the
	// controller left out), through the function it is given, which runs the animgraph.* commands in the editor. A drag
	// shows its nodes moving and asks for one moveNodes when it ends, so a drag is one undo step. Edits run after the canvas
	// is drawn, at most one per frame. Its geometry (node sizes, pins, links) is cached per document version, graph and
	// font size; a frame draws the nodes and links in view. Sizes are canvas units, c_UnitsPerText to a line of text, so the
	// layout follows the UI scale.
	//
	// In debug mode (SetDebugView: an update of a running or recorded graph is shown, Esoterica's graph debugging) the nodes
	// the update ran are lit and the others dimmed, pose links carry the share of the pose that came through them and value
	// links the values, and pose nodes show a bar of their time. Main thread only.
	class AnimationGraphCanvas
	{
	public:
		static constexpr float c_UnitsPerText = 16.0f; // Canvas units per text height at zoom 1
		static constexpr float c_MinZoom = 0.2f;       // Esoterica's range
		static constexpr float c_MaxZoom = 2.0f;
		static constexpr float c_ZoomStep = 0.1f;     // Per notch of the mouse wheel
		static constexpr const char* c_EmptyGraphHint = "Right-click or Shift+A to add a node";
		static constexpr float c_FitMinZoom = 0.5f;   // A graph is fitted into view zoomed out to at most this

		// Runs an edit: an AnimationGraphEdit action ("addNode", "connect"...) with its parameters. Returns what the edit
		// answered, or nothing when it was refused.
		using EditFunction = std::function<std::optional<nlohmann::json>(std::string_view action, const nlohmann::json& parameters)>;

		// Draws graph `graph` of `data` in a child region of `size` (0: the rest of the window's space) and handles its input.
		// `version` must change whenever the document does (the cached geometry is rebuilt then).
		void Draw(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t graph, uint64_t version, const EditFunction& edit,
			const ImVec2& size = ImVec2(0.0f, 0.0f));

		// The selected node ids (AnimationGraphData::c_ResultNode for the graph's results).
		const std::vector<std::string>& GetSelection() const { return m_Selection; }
		void SetSelection(std::vector<std::string> ids);
		// A drag is in progress (the editor keeps drawing at its full rate).
		bool IsInteracting() const { return m_Drag != DragMode::None; }
		// Whether the canvas has the keyboard and nothing is dragged in it: it reads its keys.
		bool TakesKeys() const { return m_Focused && m_Drag == DragMode::None; }
		// The view of the graph drawn last: its zoom and the canvas position at the canvas' top-left corner. Views are kept
		// per graph (by its owner's id), so a graph left and shown again keeps its view.
		float GetZoom() const;
		glm::vec2 GetViewOffset() const;
		// Fits the graph into the canvas when it is drawn next (FitBox): what a graph shown the first time gets, and Frame all
		// (the F key on the canvas, the Graph panel's button).
		void ResetView();
		// Lays the graph's nodes out in columns left of its results (animgraph.layout, one undo step) and fits them into the view.
		void Tidy();
		// Centers the view on a canvas position at a zoom (within c_MinZoom and c_MaxZoom) when the graph is drawn next.
		void SetView(const glm::vec2& center, float zoom);
		// The update debug mode shows (null, or a view that shows nothing: off). The view must outlive the next Draw. Each node
		// drawn records the probe "AnimationGraph.Debug.Node.<id>" with the text "active <weight>" (pose and layer nodes),
		// "active <value>" (value nodes) or "inactive".
		void SetDebugView(const AnimationGraphDebugView* view) { m_Debug = view; }
		// Draws the menu items of the asset a node plays (a Clip node's clip), at the top of the node's menu. Unset: none.
		void SetAssetMenu(std::function<void(AssetHandle asset)> menu) { m_AssetMenu = std::move(menu); }

		// Where the latest frame drew things, in screen coordinates (tests drive the canvas with real input through these).
		ImVec2 CanvasToScreen(const glm::vec2& position) const;
		glm::vec2 ScreenToCanvas(const ImVec2& position) const;
		std::optional<ImVec2> FindNodeTitle(std::string_view id) const;      // The middle of a node's title bar
		std::optional<ImVec2> FindInputPin(std::string_view id, std::string_view pin) const; // c_ResultNode: a result
		std::optional<ImVec2> FindOutputPin(std::string_view id) const;
		// A node's box (c_ResultNode: the results'), its top-left and bottom-right corners.
		std::optional<std::pair<ImVec2, ImVec2>> FindNodeRect(std::string_view id) const;
		// What a node without inputs shows in its row (the parameter it reads; "" for none), or null for no such node.
		const std::string* FindNodeDetail(std::string_view id) const;
		const std::string* FindNodeTitleText(std::string_view id) const; // What a node's title bar shows
		// The canvas' rectangle in the latest frame.
		ImVec2 GetCanvasMin() const { return m_CanvasMin; }
		ImVec2 GetCanvasMax() const { return m_CanvasMax; }
		// Nodes and links drawn in the latest frame (the others are out of view).
		uint32_t GetDrawnNodeCount() const { return m_DrawnNodes; }
		uint32_t GetDrawnLinkCount() const { return m_DrawnLinks; }
		// How often the geometry was built (once per document version, graph and font size; never per frame otherwise).
		uint64_t GetLayoutBuildCount() const { return m_LayoutBuilds; }

		// The state machine node whose states a double-click (or its menu's Open) asked to show since the last call ("" for
		// none).
		std::string TakeOpenRequest() { return std::exchange(m_OpenRequest, std::string()); }
		// Centers the view on a node (or the results) when the graph is drawn next.
		void CenterOn(std::string id) { m_CenterOn = std::move(id); }

		// The view that shows the canvas box [min, max] whole and centered in a canvas of `canvasSize` pixels, at `unit` pixels
		// per canvas unit at zoom 1: its zoom (at most 1, zoomed out to at least c_FitMinZoom: a larger graph opens centered with
		// its edges out of view) and its offset, the canvas position at the top-left corner. Both canvases fit with it.
		static void FitBox(const glm::vec2& min, const glm::vec2& max, const glm::vec2& canvasSize, float unit, glm::vec2& outOffset, float& outZoom);

		// The canvas background with Esoterica's grid for a view at `offset` (canvas units
		// at the top-left corner) and `scale` (screen pixels per canvas unit); the state machine canvas shares it.
		static void DrawCanvasGrid(ImDrawList& drawList, const ImVec2& min, const ImVec2& max, const glm::vec2& offset, float scale);
	private:
		struct PinLayout
		{
			std::string Name;
			GraphValueType Type = GraphValueType::Unknown;
			bool Required = true;
			bool Linked = false;
			float LabelWidth = 0.0f; // Canvas units
		};

		struct NodeLayout
		{
			std::string Id;
			std::string Title;
			std::string Type;
			glm::vec2 Position = glm::vec2(0.0f);
			glm::vec2 Size = glm::vec2(0.0f);
			GraphValueType Output = GraphValueType::Unknown;
			bool HasOutput = true;
			bool IsResult = false;
			uint32_t DynamicInputs = 0;
			bool HasDynamicInputs = false;
			bool IsStateMachine = false;
			bool IsComment = false; // A comment box: Title is its text's first line, Text the rest
			std::string Text;
			std::string Detail; // A node without inputs: the parameter it reads, in its row (shortened to fit)
			// A node of a type that plays an asset (a Clip node's clip) and has no name of its own shows the asset's name after
			// its type's: "Clip · Walking_A", shortened to fit the title bar (RefreshAssetTitles).
			std::string BaseTitle;
			UUID TitleAsset = UUID::Null();
			UUID Asset = UUID::Null(); // The asset it plays, whether or not it has a name of its own
			std::vector<PinLayout> Inputs;
			std::string DebugProbe; // "AnimationGraph.Debug.Node.<id>"
		};

		struct LinkLayout
		{
			uint32_t From = 0;
			uint32_t To = 0;
			uint32_t Pin = 0;
			GraphValueType Type = GraphValueType::Unknown;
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
			Nodes,
			Link,
			Box
		};

		// A pin under the mouse: a node and its input (or ~0u: its output).
		struct PinHit
		{
			int32_t Node = -1;
			uint32_t Input = ~0u;
			bool IsOutput() const { return Input == ~0u; }
		};

		struct PendingEdit
		{
			std::string Action;
			nlohmann::json Parameters;
			bool SelectResult = false; // Select the node the edit made (its "id"), or the nodes a paste made
		};

		void RebuildLayout(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t graph);
		// Gives the nodes that show an asset its current name (NodeLayout::TitleAsset): after a layout, and when the asset
		// registry's names change (a rename, a scan that finished).
		void RefreshAssetTitles();
		void FitView(View& view, const glm::vec2& canvasSize) const;
		glm::vec2 GetNodePosition(size_t node) const;
		glm::vec2 GetInputPosition(size_t node, uint32_t input) const;
		glm::vec2 GetOutputPosition(size_t node) const;
		void UpdateHover(const ImVec2& mouse);
		// Ends a press or drag without what its release would do (no edit, no selection change).
		void CancelInteraction();
		void HandleInput(const AnimationGraphData& data, const AnimationNodeRegistry& registry, bool hovered, const ImVec2& mouse);
		void DrawGrid(ImDrawList& drawList) const;
		// While the graph holds nothing but its Result: "Right-click or Shift+A to add a node" in the canvas's middle.
		void DrawEmptyHint(ImDrawList& drawList) const;
		void DrawLinks(ImDrawList& drawList);
		void DrawNodes(ImDrawList& drawList);
		// Debug mode: what the shown update did with each node of the layout (null where nothing: off, or not compiled).
		void ResolveDebug();
		void DrawNodeDebug(ImDrawList& drawList, size_t node, const ImVec2& min, const ImVec2& max);
		void DrawDragPreview(ImDrawList& drawList, const AnimationGraphData& data, const AnimationNodeRegistry& registry, const ImVec2& mouse);
		void DrawContextMenu(const AnimationNodeRegistry& registry);
		// The menu of the node types a link dropped on empty canvas may join: picking one adds it there, linked (addNode with
		// connect).
		void DrawLinkMenu(const AnimationNodeRegistry& registry);
		void OpenLinkMenu(const PinHit& pin, const ImVec2& mouse);
		// The node types of the registry as the menu lists them: by category (a menu per level), or those whose names hold the
		// search text; only those `fits` takes.
		void DrawNodeTypes(const AnimationNodeRegistry& registry, const std::function<bool(const AnimationNodeDescriptor&)>& fits,
			const std::function<void(const AnimationNodeDescriptor&)>& item);
		void Request(std::string action, nlohmann::json parameters, bool selectResult = false);
		// The link a drag from `start` to `end` would make: from, to and pin; none for two pins of one direction.
		bool ResolveLink(const PinHit& start, const PinHit& end, std::string& outFrom, std::string& outTo, std::string& outPin) const;
		void DeleteSelection();
		void AddComment();
		// Puts the selected nodes (AnimationGraphEdit::Copy's fragment) on the clipboard, and pastes such a fragment at a canvas
		// position through animgraph.paste (Esoterica's CopySelectedNodes and PasteNodes).
		void CopySelection(const AnimationGraphData& data, const AnimationNodeRegistry& registry);
		void PasteClipboard(const glm::vec2& position);
		View& CurrentView();
		const View* FindCurrentView() const;
		float GetScale() const; // Screen pixels per canvas unit
	private:
		// The geometry of the graph drawn, and what it was built for.
		std::vector<NodeLayout> m_Nodes;
		std::unordered_map<std::string, size_t> m_NodeIndex;
		std::vector<LinkLayout> m_Links;
		uint64_t m_LayoutVersion = 0;
		uint32_t m_LayoutGraph = ~0u;
		float m_LayoutFontSize = 0.0f;
		const AnimationNodeRegistry* m_LayoutRegistry = nullptr;
		const AnimationGraphData* m_LayoutData = nullptr;
		uint64_t m_TitleAssetsVersion = 0; // The asset metadata version the asset titles were made with
		std::string m_Owner; // The graph's owner id ("": the root graph)

		std::unordered_map<std::string, View> m_Views; // By the graph owner's id
		std::vector<std::string> m_Selection;
		bool m_SelectionGiven = false; // SetSelection since the last Draw: made for the graph drawn next, its results too

		// The latest frame's canvas.
		ImVec2 m_CanvasMin = ImVec2(0.0f, 0.0f);
		ImVec2 m_CanvasMax = ImVec2(0.0f, 0.0f);
		float m_Unit = 1.0f; // Screen pixels per canvas unit at zoom 1 (the font's)
		uint32_t m_DrawnNodes = 0;
		uint32_t m_DrawnLinks = 0;
		bool m_Focused = false;

		// The mouse this frame.
		int32_t m_HoveredNode = -1;
		PinHit m_HoveredPin;
		int32_t m_HoveredLink = -1;

		// Interaction.
		int m_InputFrame = -1; // The ImGui frame whose input the canvas handled last
		DragMode m_Drag = DragMode::None;
		bool m_LeftPressed = false;  // A left press on the canvas waits to become a click or a drag
		bool m_OtherPressed = false; // A right or middle press, the same
		int32_t m_PressedNode = -1;
		PinHit m_PressedPin;
		ImVec2 m_PressPosition = ImVec2(0.0f, 0.0f);
		glm::vec2 m_DragStartOffset = glm::vec2(0.0f); // View drags: the view's offset when it began
		glm::vec2 m_DragOffset = glm::vec2(0.0f);      // Node drags: how far the dragged nodes moved, in canvas units
		std::unordered_set<size_t> m_DraggedNodes;

		// The context menu: where it opened and for which node (its id, so that a layout rebuilt while it is open cannot point it
		// at another node; "": the canvas).
		bool m_OpenMenu = false;
		std::string m_MenuNode;
		glm::vec2 m_MenuPosition = glm::vec2(0.0f);
		std::string m_MenuFilter;
		// A menu opened by a link let go on empty canvas: the pin dragged from (its node's id, its input's name or "" for its
		// output, its type), and whether the menu showed in the latest frame (the link is drawn to it meanwhile).
		bool m_MenuForLink = false;
		std::string m_MenuLinkNode;
		std::string m_MenuLinkPin;
		GraphValueType m_MenuLinkType = GraphValueType::Unknown;
		bool m_LinkMenuShown = false;

		std::optional<PendingEdit> m_Pending;
		std::string m_OpenRequest;
		std::string m_CenterOn;
		std::optional<std::pair<glm::vec2, float>> m_RequestedView; // SetView's center and zoom
		uint64_t m_LayoutBuilds = 0;

		const AnimationGraphDebugView* m_Debug = nullptr;
		std::function<void(AssetHandle)> m_AssetMenu;
		std::vector<const AnimationGraphNodeDebug*> m_NodeDebug; // Per layout node, this frame (empty: debug mode off)
	};

}
