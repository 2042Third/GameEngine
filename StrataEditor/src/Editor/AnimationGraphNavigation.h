// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp
// (navigation through state machines and child graphs)
#pragma once

#include <Strata/Animation/Graph/AnimationGraphData.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class AnimationNodeRegistry;

	// Where the graph editor looks in an animation graph document, and how it gets there, as Esoterica's graph editor
	// navigates: the root graph, a state machine's states and transitions, the graph a state or transition owns, and so on
	// down. Plain data without UI, so the panels and the tests share it.
	namespace AnimationGraphNavigation
	{

		// A view of a document: a flow graph (Machine empty; Graph the id of the state or transition that owns it, "" for the
		// root graph), or the states and transitions of the state machine held by the node Machine.
		struct Location
		{
			std::string Graph;
			std::string Machine;

			bool IsStateMachine() const { return !Machine.empty(); }
			bool operator==(const Location&) const = default;
		};

		// A step of the path from the root graph to a location: what the breadcrumb bar shows and where it leads.
		struct Crumb
		{
			std::string Label;
			Location Where;
		};

		// Whether the location exists in the document.
		bool Exists(const AnimationGraphData& data, const Location& location);
		// The path from the root graph to the location (the root first, the location last): a state machine's node by its
		// name, a state by its name, a transition as "From -> To". Only the root graph for a location that does not exist.
		std::vector<Crumb> GetBreadcrumbs(const AnimationGraphData& data, const AnimationNodeRegistry& registry, const Location& location);
		// The location one step up (the root graph stays where it is).
		Location GetParent(const AnimationGraphData& data, const Location& location);

		// An item of a document with where it is shown: a node or comment in its flow graph (AnimationGraphData::c_ResultNode
		// for a graph's results), a state or transition in its state machine's view.
		struct Target
		{
			Location Where;
			std::string Item;
		};
		// The item with this id (ids are unique in a document), or none.
		std::optional<Target> FindItem(const AnimationGraphData& data, std::string_view id);
		// The deepest item a problem's path names ("Locomotion/Walk/Clip": the node Clip in the graph of the state Walk; a path
		// ending in "$Result" names the results of the graph before it), or none when it names no item ("Parameters/Speed",
		// "BoneMasks/Upper").
		std::optional<Target> ResolvePath(const AnimationGraphData& data, std::string_view path);
		// What animgraph.show asks to look at: a flow graph (`graph`: "" the root graph, else the id of the state or transition
		// that owns it), a state machine's states (`machine`: the node that holds it; not with graph), or neither: where the
		// first of `select` is (the root graph without a selection). The ids of `select` must be items of that location
		// (AnimationGraphData::c_ResultNode: a flow graph's results). The location, or nothing with the reason in outError.
		std::optional<Location> ResolveView(const AnimationGraphData& data, const std::optional<std::string>& graph, const std::optional<std::string>& machine,
			std::span<const std::string> select, std::string& outError);
		// The flow graph a location shows (index into AnimationGraphData::Graphs), or none for a state machine's view or a
		// location that does not exist.
		std::optional<uint32_t> GetFlowGraph(const AnimationGraphData& data, const Location& location);

	}

}
