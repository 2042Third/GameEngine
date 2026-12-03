// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp
// (navigation through state machines and child graphs)
#include "Editor/AnimationGraphNavigation.h"

#include "Editor/AnimationGraphEdit.h"

#include <Strata/Animation/Graph/AnimationNodeRegistry.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>

namespace Strata
{

	namespace
	{

		// Where a state or transition id is: its machine and whether it is a state.
		struct MachineItem
		{
			uint32_t Machine = 0;
			const AnimationGraphState* State = nullptr;
			const AnimationGraphTransition* Transition = nullptr;
		};

		std::optional<MachineItem> FindMachineItem(const AnimationGraphData& data, std::string_view id)
		{
			if (id.empty())
				return std::nullopt;
			for (uint32_t machine = 0; machine < data.StateMachines.size(); machine++)
			{
				for (const AnimationGraphState& state : data.StateMachines[machine].States)
				{
					if (state.Id == id)
						return MachineItem { machine, &state, nullptr };
				}
				for (const AnimationGraphTransition& transition : data.StateMachines[machine].Transitions)
				{
					if (transition.Id == id)
						return MachineItem { machine, nullptr, &transition };
				}
			}
			return std::nullopt;
		}

		const AnimationGraphState* FindState(const AnimationStateMachine& machine, std::string_view id)
		{
			const auto state = std::find_if(machine.States.begin(), machine.States.end(), [id](const AnimationGraphState& item) { return item.Id == id; });
			return state != machine.States.end() ? &*state : nullptr;
		}

		std::string GetNodeLabel(const AnimationGraphNode& node, const AnimationNodeRegistry& registry)
		{
			if (!node.Name.empty())
				return node.Name;
			const AnimationNodeDescriptor* descriptor = registry.Find(node.Type);
			return descriptor && !descriptor->DisplayName.empty() ? descriptor->DisplayName : node.Id;
		}

		std::string GetTransitionLabel(const AnimationStateMachine& machine, const AnimationGraphTransition& transition)
		{
			const AnimationGraphState* from = FindState(machine, transition.From);
			const AnimationGraphState* to = FindState(machine, transition.To);
			return fmt::format("{} -> {}", transition.From.empty() ? std::string("Any state") : from ? from->Name : transition.From, to ? to->Name : transition.To);
		}

		// The location of the flow graph with this index.
		AnimationGraphNavigation::Location GetGraphLocation(const AnimationGraphData& data, uint32_t graph)
		{
			return { AnimationGraphEdit::GetGraphOwner(data, graph), {} };
		}

	}

	namespace AnimationGraphNavigation
	{

		bool Exists(const AnimationGraphData& data, const Location& location)
		{
			if (location.IsStateMachine())
				return location.Graph.empty() && AnimationGraphEdit::FindStateMachine(data, location.Machine).has_value();
			return AnimationGraphEdit::FindGraph(data, location.Graph).has_value();
		}

		std::optional<uint32_t> GetFlowGraph(const AnimationGraphData& data, const Location& location)
		{
			if (location.IsStateMachine())
				return std::nullopt;
			return AnimationGraphEdit::FindGraph(data, location.Graph);
		}

		Location GetParent(const AnimationGraphData& data, const Location& location)
		{
			if (location.IsStateMachine())
			{
				// The graph that holds the machine's node.
				uint32_t graph = 0;
				if (!data.FindNode(location.Machine, &graph))
					return {};
				return GetGraphLocation(data, graph);
			}
			if (const std::optional<MachineItem> item = FindMachineItem(data, location.Graph))
				return { {}, data.StateMachines[item->Machine].Node };
			return {};
		}

		std::vector<Crumb> GetBreadcrumbs(const AnimationGraphData& data, const AnimationNodeRegistry& registry, const Location& location)
		{
			std::vector<Crumb> crumbs;
			if (!Exists(data, location))
				return { { "Graph", {} } };
			// Up from the location to the root graph; documents nest at most c_MaxDepth machines, two steps each.
			Location current = location;
			for (uint32_t step = 0; step <= AnimationGraphData::c_MaxDepth * 2 + 1; step++)
			{
				if (current.IsStateMachine())
				{
					const AnimationGraphNode* node = data.FindNode(current.Machine);
					crumbs.push_back({ node ? GetNodeLabel(*node, registry) : current.Machine, current });
				}
				else if (current.Graph.empty())
				{
					crumbs.push_back({ "Graph", current });
					break;
				}
				else if (const std::optional<MachineItem> item = FindMachineItem(data, current.Graph))
				{
					crumbs.push_back({ item->State ? item->State->Name : GetTransitionLabel(data.StateMachines[item->Machine], *item->Transition), current });
				}
				current = GetParent(data, current);
			}
			std::reverse(crumbs.begin(), crumbs.end());
			return crumbs;
		}

		std::optional<Target> FindItem(const AnimationGraphData& data, std::string_view id)
		{
			if (id.empty())
				return std::nullopt;
			for (uint32_t graph = 0; graph < data.Graphs.size(); graph++)
			{
				const AnimationFlowGraph& flow = data.Graphs[graph];
				const bool hasNode = std::any_of(flow.Nodes.begin(), flow.Nodes.end(), [id](const AnimationGraphNode& node) { return node.Id == id; });
				const bool hasComment = std::any_of(flow.Comments.begin(), flow.Comments.end(), [id](const AnimationGraphComment& comment) { return comment.Id == id; });
				if (hasNode || hasComment)
					return Target { GetGraphLocation(data, graph), std::string(id) };
			}
			if (const std::optional<MachineItem> item = FindMachineItem(data, id))
				return Target { { {}, data.StateMachines[item->Machine].Node }, std::string(id) };
			return std::nullopt;
		}

		std::optional<Location> ResolveView(const AnimationGraphData& data, const std::optional<std::string>& graph, const std::optional<std::string>& machine,
			std::span<const std::string> select, std::string& outError)
		{
			Location location;
			if (graph && machine)
			{
				outError = "Name a flow graph (graph) or a state machine's states (machine), not both";
				return std::nullopt;
			}
			if (machine)
			{
				if (!AnimationGraphEdit::FindStateMachine(data, *machine))
				{
					outError = fmt::format("No state machine node '{}' in the document (machine: the id of a StateMachine node)", *machine);
					return std::nullopt;
				}
				location.Machine = *machine;
			}
			else if (graph)
			{
				if (!AnimationGraphEdit::FindGraph(data, *graph))
				{
					outError = fmt::format("No state or transition '{}' owns a graph (graph: \"\" for the root graph, or a state's or transition's id)", *graph);
					return std::nullopt;
				}
				location.Graph = *graph;
			}
			else if (!select.empty() && select[0] != AnimationGraphData::c_ResultNode)
			{
				const std::optional<Target> first = FindItem(data, select[0]);
				if (!first)
				{
					outError = fmt::format("No node, comment, state or transition '{}' in the document", select[0]);
					return std::nullopt;
				}
				location = first->Where;
			}
			for (const std::string& id : select)
			{
				if (id == AnimationGraphData::c_ResultNode)
				{
					if (location.IsStateMachine())
					{
						outError = "A state machine's view has no results: select them in a flow graph (graph)";
						return std::nullopt;
					}
					continue;
				}
				const std::optional<Target> item = FindItem(data, id);
				if (!item)
				{
					outError = fmt::format("No node, comment, state or transition '{}' in the document", id);
					return std::nullopt;
				}
				if (!(item->Where == location))
				{
					outError = fmt::format("'{}' is not shown there: it is in {}", id, item->Where.IsStateMachine()
						? fmt::format("the states of machine '{}' (machine)", item->Where.Machine)
						: item->Where.Graph.empty() ? std::string("the root graph (graph: \"\")") : fmt::format("the graph of '{}' (graph)", item->Where.Graph));
					return std::nullopt;
				}
			}
			return location;
		}

		std::optional<Target> ResolvePath(const AnimationGraphData& data, std::string_view path)
		{
			std::vector<std::string_view> segments;
			while (!path.empty())
			{
				const size_t separator = path.find('/');
				segments.push_back(path.substr(0, separator));
				path = separator == std::string_view::npos ? std::string_view() : path.substr(separator + 1);
			}
			// Parameters and bone masks are no items of a graph ("Parameters/Speed" names the parameter, whatever its name).
			if (!segments.empty() && (segments[0] == "Parameters" || segments[0] == "BoneMasks") && !FindItem(data, segments[0]))
				return std::nullopt;
			for (size_t index = segments.size(); index-- > 0;)
			{
				if (segments[index] == AnimationGraphData::c_ResultNode)
				{
					// The results of the graph the segments before name: the nearest state or transition, else the root graph.
					for (size_t owner = index; owner-- > 0;)
					{
						if (FindMachineItem(data, segments[owner]))
							return Target { { std::string(segments[owner]), {} }, std::string(AnimationGraphData::c_ResultNode) };
					}
					return Target { {}, std::string(AnimationGraphData::c_ResultNode) };
				}
				if (std::optional<Target> target = FindItem(data, segments[index]))
					return target;
			}
			return std::nullopt;
		}

	}

}
