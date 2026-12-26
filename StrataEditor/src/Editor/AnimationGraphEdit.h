// Derived from Esoterica (MIT, c99a946): Code/EngineTools/NodeGraph/NodeGraph_FlowGraph.cpp (link rules),
// Code/EngineTools/NodeGraph/NodeGraph_StateMachineGraph.cpp (transition rules), Code/EngineTools/NodeGraph/NodeGraph_View.cpp
// (copy and paste)
#pragma once

#include "Editor/EditorCommands.h"

#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	// Edits of animation graph documents (AnimationGraphData: controllers of version 2) as the animgraph.* commands make them,
	// without a project: an action takes the document and its JSON parameters, checks them and returns the edited document,
	// validated against the node registry (AnimationGraphData::FromJson), or the reason and nothing changed. The commands
	// (EditorAnimationGraphCommands.cpp) wrap the actions with the controller asset and one undo step each; the graph canvas
	// (UI/AnimationGraphCanvas) asks CheckLink before it offers a link and edits through the commands.
	//
	// Graphs are named by their owner: "" (or no parameter) for the root graph, a state's or a transition's id for its graph
	// (ids are unique in the whole document). Links follow Esoterica's flow graphs: no link from a node to itself, types
	// equal, no cycle; a link into an input replaces the input's link, and a pose or layer output (they feed one input) moves
	// to the new input. Transitions follow its state machine graphs: none from a state to itself and at most one per pair (or
	// per target from any state).
	namespace AnimationGraphEdit
	{

		// The canvases' geometry in canvas units (AnimationGraphCanvas::c_UnitsPerText to a line of text): a flow graph's node is a
		// title bar over a row per input, at least c_MinNodeWidth wide; a state is a box of one line.
		constexpr float c_NodeTitleHeight = 24.0f;
		constexpr float c_NodeRowHeight = 20.0f;
		constexpr float c_NodePadding = 10.0f;
		constexpr float c_MinNodeWidth = 120.0f;
		constexpr float c_StateHeight = 40.0f;
		constexpr float c_StatePadding = 14.0f;
		constexpr float c_MinStateWidth = 120.0f;
		constexpr float c_EntryStripWidth = 6.0f;
		// The width of a node whose title and longest input label are this wide (canvas units), as the canvas lays it out.
		float GetNodeWidth(float titleWidth, float labelsWidth);
		// The size of a node (or of a graph's results: title "Result" over their pins) and of a state, estimated without
		// measuring text and a little generously: addNode and addState put an item asked for without a position there, clear of
		// the others by a gap (agents build graphs through commands; the canvases measure exactly).
		glm::vec2 EstimateNodeSize(std::string_view title, std::span<const std::string> inputs);
		glm::vec2 EstimateStateSize(std::string_view name);
		// Tidy layouts (animgraph.layout, the graph editor's Tidy button), from the estimated sizes. A state machine's states go
		// in columns by the fewest transitions from the entry state (transitions from any state count none); a state the entry
		// state does not reach goes a column before the first state it leads to (the first column at least: a jump's start,
		// a hit), and one that leads nowhere in the machine (a death) in a column after the others. Each column's states are
		// stacked in the order of the mean row of the states they share transitions with (fewer crossings), the entry state at
		// the top-left corner the states took. Arrows that would still pass through a state are routed around it by the
		// canvas. Positions are in States' order.
		std::vector<glm::vec2> LayOutStateMachine(const AnimationStateMachine& machine);
		// A flow graph's nodes in columns left of its results by the longest chain of links to them, each column centered on
		// the results and ordered as the nodes it feeds; nodes that feed no result go in a column of their own, leftmost. The
		// results and comments stay. Positions are in Nodes' order (none for a graph that does not exist).
		std::vector<glm::vec2> LayOutFlowGraph(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t graph);

		// An edit: its name (the command is "animgraph.<name>") and what it does, for agents.
		struct Action
		{
			const char* Name;
			const char* Description;
		};
		// Every edit action, in the commands' order.
		std::span<const Action> GetActions();
		const Action* FindAction(std::string_view name);
		// The JSON Schema of an action's parameter object (the commands add their "controller"), with the registry's node type
		// names where an action takes one. Null for an unknown action.
		nlohmann::json GetParameterSchema(std::string_view action, const AnimationNodeRegistry& registry);

		struct Result
		{
			bool Success = false;
			EditorCommandError ErrorKind = EditorCommandError::None;
			std::string Error;
			// What the command answers about the edit (the ids it made, the links it replaced).
			nlohmann::json Value = nlohmann::json::object();
			// The undo step's name ("Add node 'Walk'").
			std::string Description;
			// The edited document (set on success).
			std::optional<AnimationGraphData> Data;
		};
		// Applies an action to a copy of `data`. Parameters the action's schema does not name, missing required ones and values
		// it cannot use fail with InvalidParameters and the reason; so does an edit that would leave a document FromJson
		// refuses (the reason names the part with its path).
		Result Apply(const AnimationGraphData& data, const AnimationNodeRegistry& registry, std::string_view action, const nlohmann::json& parameters);

		// The graph a state or transition id owns ("": the root graph, 0), or none.
		std::optional<uint32_t> FindGraph(const AnimationGraphData& data, std::string_view owner);
		// The id of the state or transition that owns a graph ("" for the root graph and graphs that do not exist).
		std::string GetGraphOwner(const AnimationGraphData& data, uint32_t graph);
		// The results of a graph: the root graph's Pose, a state's graph its machine type's StateResults, a transition's graph
		// its TransitionResults (empty for graphs that do not exist).
		std::span<const AnimationPinDescriptor> GetGraphResults(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t graph);
		// Whether a link from the output of node `from` to the input `pin` of node `to` (or to the result `pin` when `to` is
		// AnimationGraphData::c_ResultNode) of the graph may be made: nothing when it may, else the reason. A link that exists
		// already may be made again (it changes nothing).
		std::optional<std::string> CheckLink(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t graph, std::string_view from,
			std::string_view to, std::string_view pin);
		// The input a new node of this type takes a link of `type` into (Esoterica's node made from a dragged output): its
		// first fixed input of the type, else its first dynamic input when those are of the type (addNode gives the node one
		// then); none when no input takes the type. A new node of a type whose Output is `type` feeds a dragged input.
		std::optional<std::string> FindCompatibleInput(const AnimationNodeDescriptor& descriptor, GraphValueType type);
		// The state machine (index into AnimationGraphData::StateMachines) the node with this id holds, or none.
		std::optional<uint32_t> FindStateMachine(const AnimationGraphData& data, std::string_view node);
		// Whether a transition from state `from` ("": from any state) to state `to` of a machine may be made: nothing when it
		// may, else the reason (Esoterica's StateMachineGraph::CanCreateTransitionConduit: none to the state it leaves, one per
		// pair of states or per target from any state).
		std::optional<std::string> CheckTransition(const AnimationGraphData& data, uint32_t machine, std::string_view from, std::string_view to);
		// The nodes and comments of a graph with these ids, and the links among those nodes, in the form animgraph.paste takes
		// ({"Nodes", "Links", "Comments"}; state machines with their states and transitions). Unknown ids are left out.
		nlohmann::json Copy(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t graph, std::span<const std::string> ids);
		// A property that names a parameter or bone mask (the roles AnimationPropertyRole::Parameter and BoneMask).
		struct Reference
		{
			std::string Owner;    // The id of the node, state or transition
			std::string Property; // Its path in the owner: "Mask", "Source1/Weight" (a dynamic input's), "Events/0/ID" (a list item's)
			bool Required = true; // The property needs a name: clearing it is refused (AnimationNodePropertyDescriptor::AllowEmpty)
		};
		// The properties of nodes, states and transitions with `role` that name `name`, in document order (what the Parameters
		// and Bone Masks views ask before a removal; setParameters' clearUses and setBoneMask's clear them).
		std::vector<Reference> FindReferences(const AnimationGraphData& data, const AnimationNodeRegistry& registry, AnimationPropertyRole role, std::string_view name);
		// An id no node, state, transition or comment of the document has: `base` with what ids may not hold replaced, and a
		// number appended when it is taken ("Walk", "Walk2"...).
		std::string MakeUniqueId(const AnimationGraphData& data, std::string_view base);
		// A name states, nodes and parameters may have, of a name from a file (clips may have longer ones): cut between two
		// characters with room for a number after it, control characters as spaces; "Clip" for an empty one.
		std::string MakeName(std::string_view name);

	}

}
