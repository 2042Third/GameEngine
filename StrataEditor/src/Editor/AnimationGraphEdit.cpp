// Derived from Esoterica (MIT, c99a946): Code/EngineTools/NodeGraph/NodeGraph_FlowGraph.cpp,
// Code/EngineTools/NodeGraph/NodeGraph_StateMachineGraph.cpp, Code/EngineTools/NodeGraph/NodeGraph_View.cpp
#include "Editor/AnimationGraphEdit.h"

#include "Editor/CommandUtils.h"

#include <Strata/Core/JsonUtils.h>

#include <glm/glm.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace Strata
{

	namespace
	{

		using IdSet = std::unordered_set<std::string>;
		constexpr std::string_view c_Result = AnimationGraphData::c_ResultNode;

		const std::vector<AnimationPinDescriptor>& GetRootResults()
		{
			static const std::vector<AnimationPinDescriptor> s_Results = { { std::string(AnimationGraphData::c_RootResult), GraphValueType::Pose, true,
				"The pose the graph produces" } };
			return s_Results;
		}

		constexpr AnimationGraphEdit::Action c_Actions[] = {
			{ "addNode", "Adds a node of a registered type (animgraph.info {nodeTypes: true} lists them with their pins and properties) to a graph of an "
				"animation graph controller (version 2). A state machine node starts with one state, its entry state; with connect it is linked in the same "
				"step. Returns the node's id." },
			{ "removeNodes", "Deletes nodes, comments, states or transitions of an animation graph controller by id, with the links, transitions and "
				"nested graphs that belong to them." },
			{ "setNodeProperties", "Sets property values, the name or the number of dynamic inputs of a node, or the name or properties of a state, "
				"of an animation graph controller (the properties not given keep their values)." },
			{ "connect", "Links a node's output to an input of a node of the same graph, or to a result of the graph (to: \"$Result\"). Types must "
				"match and links make no cycle; the input's earlier link goes, and a pose output moves from the input it fed." },
			{ "disconnect", "Removes the link into a node's input, or into a result of a graph (to: \"$Result\", with graph)." },
			{ "moveNodes", "Moves nodes, comments, states or a graph's results (\"$Result\", with graph) to positions on the graph's canvas." },
			{ "layout", "Tidies a layout as the graph editor's Tidy button does. With machine: the state machine's states in columns from its entry "
				"state, one per transition step (transitions from any state count none; a state the entry state does not reach goes a column before "
				"the first state it leads to, or after the others when it leads nowhere), each column ordered to cut crossings. With "
				"graph (or neither: the root graph): the graph's nodes in columns left of its results by the longest chain of links to them. "
				"Returns the new positions by id." },
			{ "addState", "Adds a state, with an empty graph of its own, to a state machine node. Returns the state's id." },
			{ "addTransition", "Adds a transition between two states of a state machine node (or from any state to one), with an empty condition "
				"graph of its own. Returns the transition's id." },
			{ "setTransition", "Changes a transition's properties, the state it leaves (or any state) or the state it goes to." },
			{ "setEntryState", "Makes a state the entry state of its state machine." },
			{ "setParameters", "Replaces the parameters of an animation graph controller (the values games set: IAnimatorControl and scripts). "
				"With renamed, the properties that name a renamed parameter name its new name; with clearUses, those that name a parameter that "
				"goes are cleared (refused where a property needs a parameter)." },
			{ "setBoneMask", "Adds, replaces or (mask: null) removes a named bone mask of an animation graph controller: per-joint weights masked "
				"blends and layers use. Removing a mask in use is refused unless clearUses clears the properties that name it." },
			{ "renameBoneMask", "Renames a bone mask of an animation graph controller, and with it every property of a node, state or transition "
				"that names it." },
			{ "addComment", "Adds a comment box to a graph of an animation graph controller (the graph editor draws it behind the nodes; dragging "
				"it by its title moves the nodes inside). Returns its id." },
			{ "setComment", "Changes the text or the size of a comment box of an animation graph controller." },
			{ "paste", "Pastes nodes, links and comments (the form of a graph in the document, as the graph editor copies them) into a graph of an "
				"animation graph controller, with new ids; links that leave the pasted nodes are left out, except a pasted node's links into the graph's "
				"results (To: \"$Result\"), which replace the result's link (a whole state machine and its link to Result in one undo step). Returns the "
				"ids it gave them." } };

		nlohmann::json GraphOwnerSchema()
		{
			return CommandUtils::StringSchema("The graph: the id of the state or transition that owns it (default: the root graph)");
		}

		nlohmann::json PositionSchema(std::string description)
		{
			return { { "type", "array" }, { "items", { { "type", "number" } } }, { "minItems", 2 }, { "maxItems", 2 }, { "description", std::move(description) } };
		}

		nlohmann::json IdArraySchema(std::string description)
		{
			return { { "type", "array" }, { "items", { { "type", "string" } } }, { "minItems", 1 }, { "description", std::move(description) } };
		}

		nlohmann::json MakeObjectSchema(nlohmann::json properties, std::vector<std::string> required)
		{
			nlohmann::json schema = { { "type", "object" }, { "properties", std::move(properties) }, { "additionalProperties", false } };
			if (!required.empty())
				schema["required"] = std::move(required);
			return schema;
		}

		nlohmann::json NodeTypeSchema(const AnimationNodeRegistry& registry)
		{
			nlohmann::json schema = CommandUtils::StringSchema("The node type (animgraph.info {nodeTypes: true} lists them)");
			nlohmann::json names = nlohmann::json::array();
			for (const AnimationNodeDescriptor* descriptor : registry.GetAll())
				names.push_back(descriptor->Name);
			if (!names.empty())
				schema["enum"] = std::move(names);
			return schema;
		}

		nlohmann::json DynamicInputsSchema()
		{
			return { { "description", "Types with dynamic inputs: how many (a count), or an array with an object of each input's properties" },
				{ "oneOf", { { { "type", "integer" }, { "minimum", 0 }, { "maximum", AnimationNodeRegistry::c_MaxDynamicInputs } },
					{ { "type", "array" }, { "items", { { "type", "object" } } }, { "maxItems", AnimationNodeRegistry::c_MaxDynamicInputs } } } } };
		}

		AnimationGraphEdit::Result Fail(std::string message)
		{
			AnimationGraphEdit::Result result;
			result.ErrorKind = EditorCommandError::InvalidParameters;
			result.Error = std::move(message);
			return result;
		}

		std::string SanitizeId(std::string_view base)
		{
			std::string id;
			for (const char character : base)
			{
				const bool allowed = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9')
					|| character == '_' || character == '-';
				id.push_back(allowed ? character : '_');
			}
			if (id.empty())
				id = "Node";
			// Room for a number after it.
			const size_t limit = AnimationGraphData::c_MaxIdLength - 8;
			if (id.size() > limit)
				id.resize(limit);
			return id;
		}

		std::string MakeUniqueIdIn(const IdSet& ids, std::string_view base)
		{
			const std::string sanitized = SanitizeId(base);
			if (!ids.contains(sanitized))
				return sanitized;
			for (uint32_t number = 2;; number++)
			{
				std::string candidate = sanitized + std::to_string(number);
				if (!ids.contains(candidate))
					return candidate;
			}
		}

		// Every graph object of a document's JSON form (the root graph first), states' and transitions' graphs included.
		void ForEachGraph(nlohmann::json& graph, const std::function<void(nlohmann::json&)>& visit)
		{
			if (!graph.is_object())
				return;
			visit(graph);
			const auto nodes = graph.find("Nodes");
			if (nodes == graph.end() || !nodes->is_array())
				return;
			for (nlohmann::json& node : *nodes)
			{
				const auto machine = node.is_object() ? node.find("StateMachine") : node.end();
				if (!node.is_object() || machine == node.end() || !machine->is_object())
					continue;
				for (const char* list : { "States", "Transitions" })
				{
					const auto items = machine->find(list);
					if (items == machine->end() || !items->is_array())
						continue;
					for (nlohmann::json& item : *items)
					{
						if (item.is_object() && item.contains("Graph"))
							ForEachGraph(item["Graph"], visit);
					}
				}
			}
		}

		bool HasId(const nlohmann::json& object, std::string_view id)
		{
			const auto value = object.find("Id");
			return value != object.end() && value->is_string() && value->get_ref<const std::string&>() == id;
		}

		// An item of an array member of a JSON object: the array and the index.
		struct ArrayItem
		{
			nlohmann::json* Owner = nullptr; // The object holding the array (a graph, or a node's "StateMachine")
			nlohmann::json* Array = nullptr;
			size_t Index = 0;

			nlohmann::json& Get() const { return (*Array)[Index]; }
		};

		std::optional<ArrayItem> FindInGraphs(nlohmann::json& root, std::string_view member, std::string_view id)
		{
			std::optional<ArrayItem> found;
			ForEachGraph(root, [&](nlohmann::json& graph)
			{
				const auto items = graph.find(member);
				if (found || items == graph.end() || !items->is_array())
					return;
				for (size_t index = 0; index < items->size(); index++)
				{
					if ((*items)[index].is_object() && HasId((*items)[index], id))
					{
						found = ArrayItem { &graph, &*items, index };
						return;
					}
				}
			});
			return found;
		}

		std::optional<ArrayItem> FindNodeJson(nlohmann::json& root, std::string_view id) { return FindInGraphs(root, "Nodes", id); }
		std::optional<ArrayItem> FindCommentJson(nlohmann::json& root, std::string_view id) { return FindInGraphs(root, "Comments", id); }

		// A state ("States") or transition ("Transitions") of any state machine: the owner is the node's "StateMachine" object.
		std::optional<ArrayItem> FindMachineItem(nlohmann::json& root, std::string_view list, std::string_view id)
		{
			std::optional<ArrayItem> found;
			ForEachGraph(root, [&](nlohmann::json& graph)
			{
				const auto nodes = graph.find("Nodes");
				if (found || nodes == graph.end() || !nodes->is_array())
					return;
				for (nlohmann::json& node : *nodes)
				{
					const auto machine = node.is_object() ? node.find("StateMachine") : node.end();
					if (!node.is_object() || machine == node.end() || !machine->is_object())
						continue;
					const auto items = machine->find(list);
					if (items == machine->end() || !items->is_array())
						continue;
					for (size_t index = 0; index < items->size(); index++)
					{
						if ((*items)[index].is_object() && HasId((*items)[index], id))
						{
							found = ArrayItem { &*machine, &*items, index };
							return;
						}
					}
				}
			});
			return found;
		}

		nlohmann::json* FindGraphJson(nlohmann::json& root, std::string_view owner)
		{
			if (owner.empty())
				return &root;
			for (const char* list : { "States", "Transitions" })
			{
				if (std::optional<ArrayItem> item = FindMachineItem(root, list, owner))
				{
					nlohmann::json& object = item->Get();
					return object.contains("Graph") ? &object["Graph"] : nullptr;
				}
			}
			return nullptr;
		}

		void CollectIds(nlohmann::json& root, IdSet& ids)
		{
			ForEachGraph(root, [&ids](nlohmann::json& graph)
			{
				for (const char* member : { "Nodes", "Comments" })
				{
					const auto items = graph.find(member);
					if (items == graph.end() || !items->is_array())
						continue;
					for (const nlohmann::json& item : *items)
					{
						if (item.is_object() && item.contains("Id") && item["Id"].is_string())
							ids.insert(item["Id"].get<std::string>());
						const auto machine = item.is_object() ? item.find("StateMachine") : item.end();
						if (!item.is_object() || machine == item.end() || !machine->is_object())
							continue;
						for (const char* list : { "States", "Transitions" })
						{
							const auto entries = machine->find(list);
							if (entries == machine->end() || !entries->is_array())
								continue;
							for (const nlohmann::json& entry : *entries)
							{
								if (entry.is_object() && entry.contains("Id") && entry["Id"].is_string())
									ids.insert(entry["Id"].get<std::string>());
							}
						}
					}
				}
			});
		}

		// Two finite numbers.
		bool IsPosition(const nlohmann::json& value)
		{
			if (!value.is_array() || value.size() != 2)
				return false;
			return std::all_of(value.begin(), value.end(), [](const nlohmann::json& number)
			{
				return number.is_number() && std::isfinite(number.get<double>()) && std::abs(number.get<double>()) <= AnimationGraphData::c_MaxCoordinate;
			});
		}

		// Placement of items asked for without a position (canvas units): a gap kept free around an item placed, and the room
		// between a node and the one it links to, for the link.
		constexpr float c_PlacementGap = 40.0f;
		constexpr float c_LinkGap = 80.0f;
		// A generous width of a character of the editor's font at a line of text of AnimationGraphCanvas::c_UnitsPerText.
		constexpr float c_EstimatedCharacterWidth = 9.5f;

		struct PlacedBox
		{
			glm::vec2 Min = glm::vec2(0.0f);
			glm::vec2 Max = glm::vec2(0.0f);
		};

		glm::vec2 ReadPositionOf(const nlohmann::json& object)
		{
			const auto position = object.find("Position");
			if (position == object.end() || !IsPosition(*position))
				return glm::vec2(0.0f);
			return glm::vec2((*position)[0].get<float>(), (*position)[1].get<float>());
		}

		// The boxes of a flow graph's nodes (none for `skip`) and, last, of its results.
		std::vector<PlacedBox> GetGraphBoxes(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t graph, std::string_view skip = {})
		{
			std::vector<PlacedBox> boxes;
			const AnimationFlowGraph& flow = data.Graphs[graph];
			std::vector<std::string> inputs;
			for (const AnimationGraphNode& node : flow.Nodes)
			{
				if (node.Id == skip)
					continue;
				inputs.clear();
				const AnimationNodeDescriptor* descriptor = registry.Find(node.Type);
				if (descriptor)
				{
					for (uint32_t input = 0; input < descriptor->GetInputCount(node.DynamicInputs); input++)
						inputs.push_back(descriptor->GetInputName(input));
				}
				const std::string& title = !node.Name.empty() ? node.Name : descriptor ? descriptor->DisplayName : node.Type;
				boxes.push_back({ node.Position, node.Position + AnimationGraphEdit::EstimateNodeSize(title, inputs) });
			}
			inputs.clear();
			for (const AnimationPinDescriptor& result : AnimationGraphEdit::GetGraphResults(data, registry, graph))
				inputs.push_back(result.Name);
			boxes.push_back({ flow.ResultPosition, flow.ResultPosition + AnimationGraphEdit::EstimateNodeSize("Result", inputs) });
			return boxes;
		}

		// Whether a box of `size` at `at`, with the placement gap around it, overlaps `box` (touching is no overlap).
		bool OverlapsPlaced(const PlacedBox& box, const glm::vec2& at, const glm::vec2& size)
		{
			const glm::vec2 min = at - glm::vec2(c_PlacementGap);
			const glm::vec2 max = at + size + glm::vec2(c_PlacementGap);
			return min.x < box.Max.x && max.x > box.Min.x && min.y < box.Max.y && max.y > box.Min.y;
		}

		// The first spot at or below `at` where a box of `size` keeps the gap to every box taken. Each step moves below a box it
		// overlapped, which it never meets again, so the search ends. Whole numbers, within the document's coordinates (where
		// nothing fits, `at` itself).
		glm::vec2 FindFreeSpot(std::span<const PlacedBox> taken, glm::vec2 at, const glm::vec2& size)
		{
			at = glm::round(at);
			const glm::vec2 preferred = at;
			for (size_t step = 0; step <= taken.size(); step++)
			{
				float below = std::numeric_limits<float>::lowest();
				for (const PlacedBox& box : taken)
				{
					if (OverlapsPlaced(box, at, size))
						below = std::max(below, box.Max.y);
				}
				if (below == std::numeric_limits<float>::lowest())
					break;
				at.y = std::ceil(below + c_PlacementGap);
			}
			const float limit = AnimationGraphData::c_MaxCoordinate;
			return glm::clamp(std::abs(at.y) <= limit ? at : preferred, glm::vec2(-limit), glm::vec2(limit));
		}

		void EraseLinks(nlohmann::json& graph, const std::function<bool(const nlohmann::json& link)>& predicate, nlohmann::json* outRemoved = nullptr)
		{
			const auto links = graph.find("Links");
			if (links == graph.end() || !links->is_array())
				return;
			for (size_t index = links->size(); index-- > 0;)
			{
				if (!predicate((*links)[index]))
					continue;
				if (outRemoved)
					outRemoved->push_back((*links)[index]);
				links->erase(index);
			}
		}

		std::string LinkString(const nlohmann::json& link, std::string_view key)
		{
			const auto value = link.find(key);
			return value != link.end() && value->is_string() ? value->get<std::string>() : std::string();
		}

		// The name a node, state or result goes by in step names and messages.
		std::string DescribeNode(const nlohmann::json& node, const AnimationNodeRegistry& registry)
		{
			if (node.contains("Name") && node["Name"].is_string() && !node["Name"].get_ref<const std::string&>().empty())
				return node["Name"].get<std::string>();
			if (node.contains("Type") && node["Type"].is_string())
			{
				if (const AnimationNodeDescriptor* descriptor = registry.Find(node["Type"].get_ref<const std::string&>()))
					return descriptor->DisplayName;
			}
			return LinkString(node, "Id");
		}

		std::string DescribeTarget(std::string_view to)
		{
			return to == c_Result ? std::string("the result") : fmt::format("'{}'", to);
		}

		std::string DescribeDocumentItem(nlohmann::json& root, const AnimationNodeRegistry& registry, std::string_view id)
		{
			if (std::optional<ArrayItem> node = FindNodeJson(root, id))
				return fmt::format("'{}'", DescribeNode(node->Get(), registry));
			if (std::optional<ArrayItem> state = FindMachineItem(root, "States", id))
				return fmt::format("state '{}'", LinkString(state->Get(), "Name"));
			if (FindMachineItem(root, "Transitions", id))
				return fmt::format("transition '{}'", id);
			return fmt::format("comment '{}'", id);
		}

		// Calls visit(name, descriptor, owner, property) for every string property with `role` of the document's nodes (their
		// properties, the properties of their dynamic inputs and their lists' fields), states and transitions: the name it holds
		// (writable when `data` is), its descriptor, the id of the node, state or transition and the property's path in it
		// ("Mask", "Source1/Parameter", "Events/0/Parameter"). Data is AnimationGraphData or const AnimationGraphData.
		template<typename Data, typename Visit>
		void VisitReferences(Data& data, const AnimationNodeRegistry& registry, AnimationPropertyRole role, Visit&& visit)
		{
			auto properties = [&](auto& values, std::span<const AnimationNodePropertyDescriptor> descriptors, const std::string& owner, const std::string& prefix)
			{
				for (size_t index = 0; index < descriptors.size() && index < values.size(); index++)
				{
					if (descriptors[index].Role != role)
						continue;
					if (auto* name = std::get_if<std::string>(&values[index]))
						visit(*name, descriptors[index], owner, prefix + descriptors[index].Info.Name);
				}
			};
			auto lists = [&](auto& values, std::span<const AnimationNodeListDescriptor> descriptors, const std::string& owner)
			{
				for (size_t list = 0; list < descriptors.size() && list < values.size(); list++)
				{
					for (size_t item = 0; item < values[list].Items.size(); item++)
						properties(values[list].Items[item], descriptors[list].Fields, owner, fmt::format("{}/{}/", descriptors[list].Name, item));
				}
			};
			for (auto& graph : data.Graphs)
			{
				for (auto& node : graph.Nodes)
				{
					const AnimationNodeDescriptor* descriptor = registry.Find(node.Type);
					if (!descriptor)
						continue;
					properties(node.Properties, descriptor->Properties, node.Id, {});
					if (descriptor->DynamicInputs)
					{
						for (size_t input = 0; input < node.DynamicInputProperties.size(); input++)
							properties(node.DynamicInputProperties[input], descriptor->DynamicInputs->Properties, node.Id,
								descriptor->DynamicInputs->GetPinName(static_cast<uint32_t>(input)) + "/");
					}
					lists(node.Lists, descriptor->Lists, node.Id);
				}
			}
			for (auto& machine : data.StateMachines)
			{
				const AnimationGraphNode* holder = data.FindNode(machine.Node);
				const AnimationNodeDescriptor* descriptor = holder ? registry.Find(holder->Type) : nullptr;
				if (!descriptor)
					continue;
				for (auto& state : machine.States)
				{
					properties(state.Properties, descriptor->StateProperties, state.Id, {});
					lists(state.Lists, descriptor->StateLists, state.Id);
				}
				for (auto& transition : machine.Transitions)
				{
					properties(transition.Properties, descriptor->TransitionProperties, transition.Id, {});
					lists(transition.Lists, descriptor->TransitionLists, transition.Id);
				}
			}
		}

		// One edit in progress: the document's JSON form being changed and what the action answers.
		struct EditContext
		{
			const AnimationGraphData& Data;
			const AnimationNodeRegistry& Registry;
			const nlohmann::json& Parameters;
			nlohmann::json& Content;
			nlohmann::json& Root; // Content["Graph"]
			AnimationGraphEdit::Result& Out;

			bool Fail(std::string message)
			{
				Out.ErrorKind = EditorCommandError::InvalidParameters;
				Out.Error = std::move(message);
				return false;
			}

			bool Has(std::string_view key) const
			{
				const auto value = Parameters.find(key);
				return value != Parameters.end() && !value->is_null();
			}

			// A string parameter (required or optional: false only on a wrong type or a missing required one).
			bool ReadString(std::string_view key, bool required, std::string& out)
			{
				const auto value = Parameters.find(key);
				if (value == Parameters.end() || value->is_null())
					return !required || Fail(fmt::format("Missing parameter '{}'", key));
				if (!value->is_string())
					return Fail(fmt::format("Parameter '{}' must be a string", key));
				out = value->get<std::string>();
				return true;
			}

			// An optional bool parameter (out keeps its value when it is not given).
			bool ReadBool(std::string_view key, bool& out)
			{
				const auto value = Parameters.find(key);
				if (value == Parameters.end() || value->is_null())
					return true;
				if (!value->is_boolean())
					return Fail(fmt::format("Parameter '{}' must be true or false", key));
				out = value->get<bool>();
				return true;
			}

			bool ReadPosition(std::string_view key, nlohmann::json& out)
			{
				const auto value = Parameters.find(key);
				if (value == Parameters.end() || value->is_null())
					return true;
				if (!IsPosition(*value))
					return Fail(fmt::format("Parameter '{}' must be two finite numbers [x, y] within {}", key, AnimationGraphData::c_MaxCoordinate));
				out = *value;
				return true;
			}

			bool ReadObject(std::string_view key, const nlohmann::json*& out)
			{
				const auto value = Parameters.find(key);
				out = nullptr;
				if (value == Parameters.end() || value->is_null())
					return true;
				if (!value->is_object())
					return Fail(fmt::format("Parameter '{}' must be an object", key));
				out = &*value;
				return true;
			}

			bool ReadGraph(nlohmann::json*& out, std::string& outOwner)
			{
				if (!ReadString("graph", false, outOwner))
					return false;
				out = FindGraphJson(Root, outOwner);
				if (!out)
					return Fail(fmt::format("No state or transition '{}' owns a graph (graph: a state's or transition's id, or none for the root graph)", outOwner));
				return true;
			}

			// The id an item gets: the "id" parameter (which must be free) or a new one from `base`.
			bool ReadNewId(std::string_view base, IdSet& ids, std::string& out)
			{
				std::string requested;
				if (!ReadString("id", false, requested))
					return false;
				if (requested.empty())
				{
					out = MakeUniqueIdIn(ids, base);
				}
				else
				{
					if (ids.contains(requested))
						return Fail(fmt::format("The id '{}' is taken: ids are unique in the whole document", requested));
					out = requested;
				}
				ids.insert(out);
				return true;
			}

			// A state machine node by id: its "StateMachine" object.
			nlohmann::json* ReadMachine(std::string_view key)
			{
				std::string id;
				if (!ReadString(key, true, id))
					return nullptr;
				std::optional<ArrayItem> node = FindNodeJson(Root, id);
				if (!node)
				{
					Fail(fmt::format("No node '{}' in the document", id));
					return nullptr;
				}
				nlohmann::json& object = node->Get();
				if (!object.contains("StateMachine") || !object["StateMachine"].is_object())
				{
					Fail(fmt::format("'{}' is a {} node, no state machine", id, LinkString(object, "Type")));
					return nullptr;
				}
				return &object["StateMachine"];
			}
		};

		const nlohmann::json* FindStateIn(const nlohmann::json& machine, std::string_view id)
		{
			const auto states = machine.find("States");
			if (states == machine.end() || !states->is_array())
				return nullptr;
			for (const nlohmann::json& state : *states)
			{
				if (state.is_object() && HasId(state, id))
					return &state;
			}
			return nullptr;
		}

		// Esoterica's rule for transitions (StateMachineGraph::CanCreateTransitionConduit): none to the state it leaves, and one
		// per pair of states (or per target from any state). `ignore` is the transition being changed.
		bool CheckTransitionEnds(EditContext& edit, const nlohmann::json& machine, const std::string& from, const std::string& to, std::string_view ignore)
		{
			if (!FindStateIn(machine, to))
				return edit.Fail(fmt::format("'{}' is no state of the machine", to));
			if (!from.empty() && !FindStateIn(machine, from))
				return edit.Fail(fmt::format("'{}' is no state of the machine", from));
			if (from == to)
				return edit.Fail("A state does not transition to itself");
			for (const nlohmann::json& transition : machine["Transitions"])
			{
				if (HasId(transition, ignore))
					continue;
				if (LinkString(transition, "To") == to && LinkString(transition, "From") == from)
				{
					return edit.Fail(from.empty() ? fmt::format("A transition from any state to '{}' exists already ('{}')", to, LinkString(transition, "Id"))
												  : fmt::format("A transition from '{}' to '{}' exists already ('{}')", from, to, LinkString(transition, "Id")));
				}
			}
			return true;
		}

		// "from" or "anyState": true (exactly one when `required`); outFrom "" for any state. Unchanged when neither is given.
		bool ReadTransitionSource(EditContext& edit, bool required, std::optional<std::string>& outFrom)
		{
			std::string from;
			if (!edit.ReadString("from", false, from))
				return false;
			bool anyState = false;
			if (edit.Has("anyState"))
			{
				const nlohmann::json& value = edit.Parameters["anyState"];
				if (!value.is_boolean())
					return edit.Fail("Parameter 'anyState' must be true or false");
				anyState = value.get<bool>();
			}
			if (!from.empty() && anyState)
				return edit.Fail("A transition leaves a state (from) or any state (anyState: true), not both");
			if (anyState)
				outFrom = std::string();
			else if (!from.empty())
				outFrom = from;
			else if (required)
				return edit.Fail("Name the state the transition leaves (from), or set anyState: true");
			return true;
		}

		void SetTransitionSource(nlohmann::json& transition, const std::string& from)
		{
			transition.erase("From");
			transition.erase("AnyState");
			if (from.empty())
				transition["AnyState"] = true;
			else
				transition["From"] = from;
		}

		bool MergeProperties(EditContext& edit, nlohmann::json& object)
		{
			const nlohmann::json* properties = nullptr;
			if (!edit.ReadObject("properties", properties))
				return false;
			if (!properties)
				return true;
			nlohmann::json& target = object["Properties"];
			if (!target.is_object())
				target = nlohmann::json::object();
			for (const auto& [key, value] : properties->items())
				target[key] = value;
			return true;
		}

		// The index of a dynamic pin's name ("Source3": 3), or none.
		std::optional<uint32_t> ParseDynamicPin(std::string_view pin, std::string_view prefix)
		{
			if (pin.size() <= prefix.size() || pin.substr(0, prefix.size()) != prefix)
				return std::nullopt;
			uint32_t index = 0;
			const std::string_view digits = pin.substr(prefix.size());
			const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), index);
			if (error != std::errc() || end != digits.data() + digits.size())
				return std::nullopt;
			return index;
		}

		bool Connect(EditContext& edit); // addNode links the node it makes through it

		// Where addNode puts a node asked for without a position, clear of the graph's nodes and results: right of the node
		// that feeds it, left of the node (or results) it feeds, left of the results in a graph without nodes, else below the
		// graph's nodes (agents build graphs through commands, mostly without positions).
		nlohmann::json PlaceNode(const EditContext& edit, std::string_view owner, const AnimationNodeDescriptor& descriptor, const nlohmann::json& node,
			const nlohmann::json& link)
		{
			const std::optional<uint32_t> graph = AnimationGraphEdit::FindGraph(edit.Data, owner);
			if (!graph)
				return nlohmann::json::array({ 0.0, 0.0 });
			uint32_t dynamicInputs = descriptor.DynamicInputs ? descriptor.DynamicInputs->GetInitialCount() : 0;
			if (const auto value = node.find("DynamicInputs"); value != node.end())
			{
				if (value->is_number_unsigned())
					dynamicInputs = value->get<uint32_t>();
				else if (value->is_array())
					dynamicInputs = static_cast<uint32_t>(value->size());
			}
			std::vector<std::string> inputs;
			for (uint32_t input = 0; input < descriptor.GetInputCount(dynamicInputs); input++)
				inputs.push_back(descriptor.GetInputName(input));
			const auto name = node.find("Name");
			const glm::vec2 size = AnimationGraphEdit::EstimateNodeSize(name != node.end() && name->is_string() ? name->get<std::string>() : descriptor.DisplayName, inputs);

			const std::vector<PlacedBox> boxes = GetGraphBoxes(edit.Data, edit.Registry, *graph);
			const AnimationFlowGraph& flow = edit.Data.Graphs[*graph];
			auto findBox = [&](const std::string& id) -> const PlacedBox*
			{
				if (id == c_Result)
					return &boxes.back();
				for (size_t index = 0; index < flow.Nodes.size(); index++)
				{
					if (flow.Nodes[index].Id == id)
						return &boxes[index];
				}
				return nullptr; // Not of this graph: the link is refused anyway
			};
			const std::string newId = LinkString(node, "Id");
			glm::vec2 at = glm::vec2(0.0f);
			const PlacedBox* feeding = link.is_object() && LinkString(link, "to") == newId ? findBox(LinkString(link, "from")) : nullptr;
			const PlacedBox* fed = link.is_object() && LinkString(link, "from") == newId ? findBox(LinkString(link, "to")) : nullptr;
			if (feeding)
				at = glm::vec2(feeding->Max.x + c_LinkGap, feeding->Min.y);
			else if (fed)
				at = glm::vec2(fed->Min.x - c_LinkGap - size.x, fed->Min.y);
			else if (flow.Nodes.empty())
				at = glm::vec2(boxes.back().Min.x - c_LinkGap - size.x, boxes.back().Min.y);
			else
			{
				float left = std::numeric_limits<float>::max();
				float bottom = std::numeric_limits<float>::lowest();
				for (size_t index = 0; index + 1 < boxes.size(); index++)
				{
					left = std::min(left, boxes[index].Min.x);
					bottom = std::max(bottom, boxes[index].Max.y);
				}
				at = glm::vec2(left, bottom + c_PlacementGap);
			}
			const glm::vec2 placed = FindFreeSpot(boxes, at, size);
			return nlohmann::json::array({ placed.x, placed.y });
		}

		bool AddNode(EditContext& edit)
		{
			nlohmann::json* graph = nullptr;
			std::string owner;
			std::string type;
			if (!edit.ReadGraph(graph, owner) || !edit.ReadString("type", true, type))
				return false;
			const AnimationNodeDescriptor* descriptor = edit.Registry.Find(type);
			if (!descriptor)
				return edit.Fail(fmt::format("Unknown node type '{}' (animgraph.info {{nodeTypes: true}} lists them)", type));
			IdSet ids;
			CollectIds(edit.Root, ids);
			std::string id;
			if (!edit.ReadNewId(type, ids, id))
				return false;
			nlohmann::json node = { { "Id", id }, { "Type", type } };
			std::string name;
			if (!edit.ReadString("name", false, name))
				return false;
			if (!name.empty())
				node["Name"] = name;
			nlohmann::json position = nlohmann::json::array({ 0.0, 0.0 });
			if (!edit.ReadPosition("position", position))
				return false;
			node["Position"] = position;
			const nlohmann::json* properties = nullptr;
			if (!edit.ReadObject("properties", properties))
				return false;
			if (properties)
				node["Properties"] = *properties;
			if (edit.Has("dynamicInputs"))
			{
				if (!descriptor->DynamicInputs)
					return edit.Fail(fmt::format("A {} node has no dynamic inputs", type));
				node["DynamicInputs"] = edit.Parameters["dynamicInputs"];
			}
			// The link the node is made with (Esoterica's node made from a dragged pin): checked as connect checks it, once the
			// node is in the document.
			const nlohmann::json* connect = nullptr;
			if (!edit.ReadObject("connect", connect))
				return false;
			nlohmann::json link;
			if (connect)
			{
				for (const auto& [key, value] : connect->items())
				{
					if (key != "from" && key != "to" && key != "pin")
						return edit.Fail(fmt::format("Parameter 'connect' takes 'from', 'to' and 'pin', not '{}'", key));
					if (!value.is_string())
						return edit.Fail(fmt::format("Parameter 'connect.{}' must be a string", key));
				}
				const bool hasFrom = connect->contains("from");
				const bool hasTo = connect->contains("to");
				if (hasFrom == hasTo)
					return edit.Fail("Parameter 'connect' names either 'from' (a node whose output feeds the new node) or 'to' with 'pin' (an input the new node feeds)");
				if (hasTo)
				{
					if (!connect->contains("pin"))
						return edit.Fail("Parameter 'connect' with 'to' needs 'pin': the input (or result) the new node feeds");
					link = { { "from", id }, { "to", (*connect)["to"] }, { "pin", (*connect)["pin"] } };
				}
				else
				{
					const std::string from = (*connect)["from"].get<std::string>();
					const AnimationGraphNode* source = edit.Data.FindNode(from);
					if (!source)
						return edit.Fail(fmt::format("No node '{}' in the document", from));
					const AnimationNodeDescriptor* sourceType = edit.Registry.Find(source->Type);
					std::string pin;
					if (connect->contains("pin"))
						pin = (*connect)["pin"].get<std::string>();
					else if (const std::optional<std::string> compatible = sourceType ? AnimationGraphEdit::FindCompatibleInput(*descriptor, sourceType->Output) : std::nullopt)
						pin = *compatible;
					else
						return edit.Fail(fmt::format("A {} node has no input that takes the output of '{}'", type, from));
					// A dynamic input linked into: the node has it (one, unless dynamicInputs says how many).
					const uint32_t inputs = descriptor->DynamicInputs ? descriptor->DynamicInputs->GetInitialCount() : 0;
					if (!edit.Has("dynamicInputs") && !descriptor->FindInput(pin, inputs) && descriptor->FindInput(pin, 1))
						node["DynamicInputs"] = 1;
					link = { { "from", from }, { "to", id }, { "pin", std::move(pin) } };
				}
			}
			if (!edit.Has("position"))
				node["Position"] = PlaceNode(edit, owner, *descriptor, node, link);
			if (descriptor->IsStateMachine)
			{
				// A machine has at least one state: it starts with its entry state.
				const std::string state = MakeUniqueIdIn(ids, "State");
				node["StateMachine"] = { { "EntryState", state },
					{ "States", { { { "Id", state }, { "Name", "State" }, { "Position", nlohmann::json::array({ 0.0, 0.0 }) }, { "Graph", nlohmann::json::object() } } } },
					{ "Transitions", nlohmann::json::array() } };
				edit.Out.Value["entryState"] = state;
			}
			if (!(*graph)["Nodes"].is_array())
				(*graph)["Nodes"] = nlohmann::json::array();
			(*graph)["Nodes"].push_back(std::move(node));
			const std::string description = fmt::format("Add node '{}'", name.empty() ? descriptor->DisplayName : name);
			if (!link.is_null())
			{
				AnimationGraphProblem problem;
				const std::optional<AnimationGraphData> added = AnimationGraphData::FromJson(edit.Content, edit.Registry, &problem);
				if (!added)
					return edit.Fail(fmt::format("The edit would make the graph invalid: {}", problem.ToString()));
				EditContext linking { *added, edit.Registry, link, edit.Content, edit.Root, edit.Out };
				if (!Connect(linking))
					return false;
			}
			edit.Out.Value["id"] = id;
			edit.Out.Description = link.is_null() ? description : fmt::format("{} and connect it", description);
			return true;
		}

		bool RemoveNodes(EditContext& edit)
		{
			const auto list = edit.Parameters.find("nodes");
			if (list == edit.Parameters.end() || !list->is_array() || list->empty())
				return edit.Fail("Parameter 'nodes' must be an array of at least one id");
			std::vector<std::string> ids;
			for (const nlohmann::json& value : *list)
			{
				if (!value.is_string())
					return edit.Fail("Parameter 'nodes' must hold ids (strings)");
				ids.push_back(value.get<std::string>());
			}
			// Everything named must exist before anything goes (a node's removal takes what it holds with it).
			for (const std::string& id : ids)
			{
				if (!FindNodeJson(edit.Root, id) && !FindCommentJson(edit.Root, id) && !FindMachineItem(edit.Root, "States", id)
					&& !FindMachineItem(edit.Root, "Transitions", id))
					return edit.Fail(fmt::format("No node, comment, state or transition '{}' in the document", id));
			}
			edit.Out.Description = ids.size() == 1 ? fmt::format("Delete {}", DescribeDocumentItem(edit.Root, edit.Registry, ids[0]))
												   : fmt::format("Delete {} items", ids.size());
			for (const std::string& id : ids)
			{
				if (std::optional<ArrayItem> node = FindNodeJson(edit.Root, id))
				{
					node->Array->erase(node->Index);
					EraseLinks(*node->Owner, [&id](const nlohmann::json& link) { return LinkString(link, "From") == id || LinkString(link, "To") == id; });
				}
				else if (std::optional<ArrayItem> comment = FindCommentJson(edit.Root, id))
				{
					comment->Array->erase(comment->Index);
				}
				else if (std::optional<ArrayItem> state = FindMachineItem(edit.Root, "States", id))
				{
					nlohmann::json& machine = *state->Owner;
					state->Array->erase(state->Index);
					nlohmann::json& transitions = machine["Transitions"];
					for (size_t index = transitions.size(); index-- > 0;)
					{
						if (LinkString(transitions[index], "From") == id || LinkString(transitions[index], "To") == id)
							transitions.erase(index);
					}
					// The machine enters its first remaining state (a machine without states is refused when the document is read).
					if (LinkString(machine, "EntryState") == id)
						machine["EntryState"] = !state->Array->empty() ? LinkString((*state->Array)[0], "Id") : std::string();
				}
				else if (std::optional<ArrayItem> transition = FindMachineItem(edit.Root, "Transitions", id))
				{
					transition->Array->erase(transition->Index);
				}
			}
			edit.Out.Value["removed"] = ids;
			return true;
		}

		bool SetNodeProperties(EditContext& edit)
		{
			std::string id;
			if (!edit.ReadString("node", true, id))
				return false;
			std::optional<ArrayItem> node = FindNodeJson(edit.Root, id);
			std::optional<ArrayItem> state = node ? std::nullopt : FindMachineItem(edit.Root, "States", id);
			if (!node && !state)
				return edit.Fail(fmt::format("No node or state '{}' in the document", id));
			nlohmann::json& object = node ? node->Get() : state->Get();
			if (edit.Has("name"))
			{
				std::string name;
				if (!edit.ReadString("name", false, name))
					return false;
				if (state && name.empty())
					return edit.Fail("A state needs a name");
				object["Name"] = name;
			}
			if (!MergeProperties(edit, object))
				return false;
			if (edit.Has("dynamicInputs"))
			{
				if (state)
					return edit.Fail("States have no dynamic inputs");
				const AnimationNodeDescriptor* descriptor = edit.Registry.Find(LinkString(object, "Type"));
				if (!descriptor || !descriptor->DynamicInputs)
					return edit.Fail(fmt::format("A {} node has no dynamic inputs", LinkString(object, "Type")));
				const nlohmann::json& value = edit.Parameters["dynamicInputs"];
				uint32_t count = 0;
				if (value.is_array())
				{
					count = static_cast<uint32_t>(value.size());
					object["DynamicInputs"] = value;
				}
				else if (value.is_number_integer() && value.get<int64_t>() >= 0 && value.get<int64_t>() <= AnimationNodeRegistry::c_MaxDynamicInputs)
				{
					count = static_cast<uint32_t>(value.get<int64_t>());
					nlohmann::json& current = object["DynamicInputs"];
					if (current.is_array())
					{
						// Inputs with properties of their own keep theirs; new ones get the defaults.
						while (current.size() > count)
							current.erase(current.size() - 1);
						while (current.size() < count)
							current.push_back(nlohmann::json::object());
					}
					else
					{
						current = count;
					}
				}
				else
				{
					return edit.Fail(fmt::format("Parameter 'dynamicInputs' must be a count from 0 to {} or an array of the inputs' properties",
						AnimationNodeRegistry::c_MaxDynamicInputs));
				}
				// Links into inputs that are gone go with them (Esoterica's DestroyDynamicPin).
				const std::string prefix = descriptor->DynamicInputs->Prefix;
				EraseLinks(*node->Owner, [&](const nlohmann::json& link)
				{
					if (LinkString(link, "To") != id)
						return false;
					const std::optional<uint32_t> index = ParseDynamicPin(LinkString(link, "Pin"), prefix);
					return index && *index >= count && !descriptor->FindInput(LinkString(link, "Pin"), 0);
				});
			}
			edit.Out.Description = node ? fmt::format("Edit node '{}'", DescribeNode(object, edit.Registry)) : fmt::format("Edit state '{}'", LinkString(object, "Name"));
			return true;
		}

		// The first link into a graph's results moves them right of the node it comes from when they lie under a node or not right
		// of that node (a graph built through commands starts its results at the origin, where nodes added without a position
		// may go or pass), so the flow reads left to right.
		void MoveResultsClear(EditContext& edit, nlohmann::json& graph, uint32_t graphIndex, std::string_view from)
		{
			const auto links = graph.find("Links");
			if (links != graph.end() && links->is_array()
				&& std::any_of(links->begin(), links->end(), [](const nlohmann::json& item) { return LinkString(item, "To") == c_Result; }))
				return;
			std::vector<PlacedBox> nodes = GetGraphBoxes(edit.Data, edit.Registry, graphIndex);
			const PlacedBox results = nodes.back();
			nodes.pop_back();
			const bool covered = std::any_of(nodes.begin(), nodes.end(), [&results](const PlacedBox& box)
			{
				return box.Min.x < results.Max.x && box.Max.x > results.Min.x && box.Min.y < results.Max.y && box.Max.y > results.Min.y;
			});
			const AnimationFlowGraph& flow = edit.Data.Graphs[graphIndex];
			const auto source = std::find_if(flow.Nodes.begin(), flow.Nodes.end(), [from](const AnimationGraphNode& node) { return node.Id == from; });
			if (source == flow.Nodes.end())
				return;
			const PlacedBox& box = nodes[static_cast<size_t>(source - flow.Nodes.begin())];
			if (!covered && results.Min.x >= box.Max.x)
				return;
			const glm::vec2 placed = FindFreeSpot(nodes, glm::vec2(box.Max.x + c_LinkGap, box.Min.y), results.Max - results.Min);
			graph["ResultPosition"] = { placed.x, placed.y };
			edit.Out.Value["resultPosition"] = { placed.x, placed.y };
		}

		bool Connect(EditContext& edit)
		{
			std::string from;
			std::string to;
			std::string pin;
			if (!edit.ReadString("from", true, from) || !edit.ReadString("to", true, to) || !edit.ReadString("pin", true, pin))
				return false;
			uint32_t graphIndex = 0;
			if (!edit.Data.FindNode(from, &graphIndex))
				return edit.Fail(fmt::format("No node '{}' in the document", from));
			if (const std::optional<std::string> problem = AnimationGraphEdit::CheckLink(edit.Data, edit.Registry, graphIndex, from, to, pin))
				return edit.Fail(*problem);
			std::optional<ArrayItem> source = FindNodeJson(edit.Root, from);
			nlohmann::json& graph = *source->Owner;
			const nlohmann::json link = { { "From", from }, { "To", to }, { "Pin", pin } };
			const std::string target = to == c_Result ? fmt::format("result '{}'", pin) : fmt::format("'{}'.{}", DescribeNode(FindNodeJson(edit.Root, to)->Get(), edit.Registry), pin);
			edit.Out.Description = fmt::format("Connect '{}' to {}", DescribeNode(source->Get(), edit.Registry), target);
			edit.Out.Value["link"] = link;
			nlohmann::json replaced = nlohmann::json::array();
			const bool exists = graph.contains("Links") && std::any_of(graph["Links"].begin(), graph["Links"].end(), [&link](const nlohmann::json& item) { return item == link; });
			if (!exists && to == c_Result)
				MoveResultsClear(edit, graph, graphIndex, from);
			if (!exists)
			{
				EraseLinks(graph, [&](const nlohmann::json& item) { return LinkString(item, "To") == to && LinkString(item, "Pin") == pin; }, &replaced);
				// A pose (or layer) output feeds one input: it moves (Esoterica's pins without multiple out connections).
				const AnimationNodeDescriptor* descriptor = edit.Registry.Find(edit.Data.FindNode(from)->Type);
				if (descriptor && (descriptor->Output == GraphValueType::Pose || descriptor->Output == GraphValueType::Layer))
					EraseLinks(graph, [&from](const nlohmann::json& item) { return LinkString(item, "From") == from; }, &replaced);
				if (!graph["Links"].is_array())
					graph["Links"] = nlohmann::json::array();
				graph["Links"].push_back(link);
			}
			edit.Out.Value["replaced"] = std::move(replaced);
			return true;
		}

		bool Disconnect(EditContext& edit)
		{
			std::string to;
			std::string pin;
			if (!edit.ReadString("to", true, to) || !edit.ReadString("pin", true, pin))
				return false;
			nlohmann::json* graph = nullptr;
			if (to == c_Result)
			{
				std::string owner;
				if (!edit.ReadGraph(graph, owner))
					return false;
			}
			else
			{
				std::optional<ArrayItem> node = FindNodeJson(edit.Root, to);
				if (!node)
					return edit.Fail(fmt::format("No node '{}' in the document", to));
				graph = node->Owner;
			}
			nlohmann::json removed = nlohmann::json::array();
			EraseLinks(*graph, [&](const nlohmann::json& link) { return LinkString(link, "To") == to && LinkString(link, "Pin") == pin; }, &removed);
			if (removed.empty())
				return edit.Fail(fmt::format("No link goes into {}.{}", DescribeTarget(to), pin));
			edit.Out.Value["removed"] = std::move(removed);
			edit.Out.Description = fmt::format("Disconnect {}.{}", DescribeTarget(to), pin);
			return true;
		}

		bool MoveNodes(EditContext& edit)
		{
			const auto positions = edit.Parameters.find("positions");
			if (positions == edit.Parameters.end() || !positions->is_object() || positions->empty())
				return edit.Fail("Parameter 'positions' must be an object of at least one id with its position [x, y]");
			nlohmann::json* resultGraph = nullptr;
			std::string owner;
			if (!edit.ReadGraph(resultGraph, owner))
				return false;
			for (const auto& [id, position] : positions->items())
			{
				if (!IsPosition(position))
					return edit.Fail(fmt::format("The position of '{}' must be two finite numbers [x, y] within {}", id, AnimationGraphData::c_MaxCoordinate));
				if (id == c_Result)
				{
					(*resultGraph)["ResultPosition"] = position;
					continue;
				}
				std::optional<ArrayItem> item = FindNodeJson(edit.Root, id);
				if (!item)
					item = FindCommentJson(edit.Root, id);
				if (!item)
					item = FindMachineItem(edit.Root, "States", id);
				if (!item)
					return edit.Fail(fmt::format("No node, comment or state '{}' in the document (\"$Result\" moves the results of the graph named by graph)", id));
				item->Get()["Position"] = position;
			}
			edit.Out.Description = positions->size() == 1 ? fmt::format("Move {}", positions->begin().key() == c_Result ? std::string("the result")
																			: DescribeDocumentItem(edit.Root, edit.Registry, positions->begin().key()))
														  : fmt::format("Move {} items", positions->size());
			return true;
		}

		bool AddState(EditContext& edit)
		{
			nlohmann::json* machine = edit.ReadMachine("machine");
			std::string name;
			if (!machine || !edit.ReadString("name", true, name))
				return false;
			IdSet ids;
			CollectIds(edit.Root, ids);
			std::string id;
			if (!edit.ReadNewId(name, ids, id))
				return false;
			nlohmann::json position = nlohmann::json::array({ 0.0, 0.0 });
			if (!edit.ReadPosition("position", position))
				return false;
			if (!edit.Has("position"))
			{
				// Right of the machine's states, in the row of the rightmost one, clear of them all.
				std::vector<PlacedBox> boxes;
				glm::vec2 at = glm::vec2(0.0f);
				float right = std::numeric_limits<float>::lowest();
				const auto states = machine->find("States");
				for (const nlohmann::json& existing : states != machine->end() && states->is_array() ? *states : nlohmann::json::array())
				{
					const glm::vec2 corner = ReadPositionOf(existing);
					boxes.push_back({ corner, corner + AnimationGraphEdit::EstimateStateSize(LinkString(existing, "Name")) });
					if (boxes.back().Max.x > right)
					{
						right = boxes.back().Max.x;
						at = glm::vec2(right + c_LinkGap, corner.y);
					}
				}
				const glm::vec2 placed = FindFreeSpot(boxes, at, AnimationGraphEdit::EstimateStateSize(name));
				position = { placed.x, placed.y };
			}
			nlohmann::json state = { { "Id", id }, { "Name", name }, { "Position", position }, { "Graph", nlohmann::json::object() } };
			if (!MergeProperties(edit, state))
				return false;
			(*machine)["States"].push_back(std::move(state));
			edit.Out.Value["id"] = id;
			edit.Out.Description = fmt::format("Add state '{}'", name);
			return true;
		}

		bool AddTransition(EditContext& edit)
		{
			nlohmann::json* machine = edit.ReadMachine("machine");
			std::string to;
			if (!machine || !edit.ReadString("to", true, to))
				return false;
			std::optional<std::string> from;
			if (!ReadTransitionSource(edit, true, from) || !CheckTransitionEnds(edit, *machine, *from, to, {}))
				return false;
			IdSet ids;
			CollectIds(edit.Root, ids);
			std::string id;
			if (!edit.ReadNewId(from->empty() ? "AnyTo" + to : *from + "To" + to, ids, id))
				return false;
			nlohmann::json transition = { { "Id", id }, { "To", to }, { "Graph", nlohmann::json::object() } };
			SetTransitionSource(transition, *from);
			if (!MergeProperties(edit, transition))
				return false;
			(*machine)["Transitions"].push_back(std::move(transition));
			edit.Out.Value["id"] = id;
			const std::string toName = LinkString(*FindStateIn(*machine, to), "Name");
			edit.Out.Description = from->empty() ? fmt::format("Add transition from any state to '{}'", toName)
												 : fmt::format("Add transition from '{}' to '{}'", LinkString(*FindStateIn(*machine, *from), "Name"), toName);
			return true;
		}

		bool SetTransition(EditContext& edit)
		{
			std::string id;
			if (!edit.ReadString("transition", true, id))
				return false;
			std::optional<ArrayItem> item = FindMachineItem(edit.Root, "Transitions", id);
			if (!item)
				return edit.Fail(fmt::format("No transition '{}' in the document", id));
			nlohmann::json& transition = item->Get();
			std::optional<std::string> from;
			std::string to = LinkString(transition, "To");
			if (!ReadTransitionSource(edit, false, from) || !edit.ReadString("to", false, to))
				return false;
			if (to.empty())
				to = LinkString(transition, "To");
			const std::string source = from ? *from : LinkString(transition, "From");
			if (!CheckTransitionEnds(edit, *item->Owner, source, to, id) || !MergeProperties(edit, transition))
				return false;
			SetTransitionSource(transition, source);
			transition["To"] = to;
			edit.Out.Description = fmt::format("Edit transition '{}'", id);
			return true;
		}

		bool SetEntryState(EditContext& edit)
		{
			std::string id;
			if (!edit.ReadString("state", true, id))
				return false;
			std::optional<ArrayItem> state = FindMachineItem(edit.Root, "States", id);
			if (!state)
				return edit.Fail(fmt::format("No state '{}' in the document", id));
			(*state->Owner)["EntryState"] = id;
			edit.Out.Description = fmt::format("Enter state '{}' first", LinkString(state->Get(), "Name"));
			return true;
		}

		// Rewrites the names the document's properties of `role` (Parameter or BoneMask) hold, as Esoterica's graph editor
		// follows a renamed control parameter: rewrite(name) answers the new name ("" clears the property) or nothing to keep
		// it. Fails, changing nothing, where a property that needs a name would be cleared. Call it before the action changes
		// the graphs' JSON (it writes them again from the rewritten document). outCount: the properties changed.
		bool RewriteReferences(EditContext& edit, AnimationPropertyRole role, const std::function<std::optional<std::string>(const std::string&)>& rewrite,
			uint32_t& outCount)
		{
			const char* kind = role == AnimationPropertyRole::Parameter ? "parameter" : "bone mask";
			AnimationGraphData copy = edit.Data;
			outCount = 0;
			std::string blocked;
			VisitReferences(copy, edit.Registry, role, [&](std::string& name, const AnimationNodePropertyDescriptor& descriptor, const std::string& owner,
				const std::string& property)
			{
				if (name.empty() || !blocked.empty())
					return;
				std::optional<std::string> changed = rewrite(name);
				if (!changed || *changed == name)
					return;
				if (changed->empty() && !descriptor.AllowEmpty)
				{
					blocked = fmt::format("'{}' needs the {} '{}' (its property '{}'): delete it, or have it name another {}, first", owner, kind, name,
						property, kind);
					return;
				}
				name = std::move(*changed);
				outCount++;
			});
			if (!blocked.empty())
				return edit.Fail(std::move(blocked));
			if (outCount > 0)
			{
				nlohmann::json content = copy.ToJson(edit.Registry);
				edit.Root = std::move(content["Graph"]);
			}
			return true;
		}

		// How many properties of the document name a parameter or bone mask, and the first of them ("'Blend' (its property
		// 'Mask')"), for the reason a removal is refused.
		uint32_t CountReferences(const EditContext& edit, AnimationPropertyRole role, const std::string& name, std::string& outFirst)
		{
			uint32_t count = 0;
			VisitReferences(edit.Data, edit.Registry, role, [&](const std::string& value, const AnimationNodePropertyDescriptor&, const std::string& owner,
				const std::string& property)
			{
				if (value != name)
					return;
				if (count++ == 0)
					outFirst = fmt::format("'{}' (its property '{}')", owner, property);
			});
			return count;
		}

		bool SetParameters(EditContext& edit)
		{
			const auto parameters = edit.Parameters.find("parameters");
			if (parameters == edit.Parameters.end() || !parameters->is_array())
				return edit.Fail("Parameter 'parameters' must be an array");
			const nlohmann::json* renamed = nullptr;
			bool clearUses = false;
			if (!edit.ReadObject("renamed", renamed) || !edit.ReadBool("clearUses", clearUses))
				return false;
			std::unordered_set<std::string> names;
			for (const nlohmann::json& parameter : *parameters)
			{
				if (parameter.is_object() && parameter.contains("Name") && parameter["Name"].is_string())
					names.insert(parameter["Name"].get<std::string>());
			}
			std::unordered_map<std::string, std::string> renames;
			if (renamed)
			{
				for (const auto& item : renamed->items())
				{
					if (!item.value().is_string())
						return edit.Fail("Parameter 'renamed' maps old names to new names (strings)");
					const std::string& to = item.value().get_ref<const std::string&>();
					if (edit.Data.FindParameter(item.key()) < 0)
						return edit.Fail(fmt::format("'renamed' names '{}', which is no parameter of the graph", item.key()));
					if (!names.contains(to))
						return edit.Fail(fmt::format("'renamed' renames '{}' to '{}', which the new parameters do not have", item.key(), to));
					renames.emplace(item.key(), to);
				}
			}
			// Each property is rewritten once, so renames may swap names.
			uint32_t uses = 0;
			const bool rewritten = RewriteReferences(edit, AnimationPropertyRole::Parameter, [&](const std::string& name) -> std::optional<std::string>
			{
				if (const auto rename = renames.find(name); rename != renames.end())
					return rename->second;
				if (clearUses && !names.contains(name))
					return std::string();
				return std::nullopt;
			}, uses);
			if (!rewritten)
				return false;
			edit.Content["Parameters"] = *parameters;
			edit.Out.Value["changedUses"] = uses;
			edit.Out.Description = renames.size() == 1 ? fmt::format("Rename parameter '{}' to '{}'", renames.begin()->first, renames.begin()->second)
													   : std::string("Edit parameters");
			return true;
		}

		bool SetBoneMask(EditContext& edit)
		{
			std::string name;
			bool clearUses = false;
			if (!edit.ReadString("name", true, name) || !edit.ReadBool("clearUses", clearUses))
				return false;
			const auto mask = edit.Parameters.find("mask");
			if (mask == edit.Parameters.end())
				return edit.Fail("Missing parameter 'mask' (an object {Default, Weights}, or null to remove the mask)");
			if (mask->is_null())
			{
				if (edit.Data.FindBoneMask(name) < 0)
					return edit.Fail(fmt::format("No bone mask '{}' in the document", name));
				std::string first;
				const uint32_t uses = CountReferences(edit, AnimationPropertyRole::BoneMask, name, first);
				if (uses > 0 && !clearUses)
				{
					return edit.Fail(fmt::format("The bone mask '{}' is in use by {}{}: clearUses clears the properties that name it", name, first,
						uses > 1 ? fmt::format(" and {} more", uses - 1) : std::string()));
				}
				uint32_t cleared = 0;
				if (!RewriteReferences(edit, AnimationPropertyRole::BoneMask, [&name](const std::string& value) -> std::optional<std::string>
					{
						return value == name ? std::optional<std::string>(std::string()) : std::nullopt;
					}, cleared))
					return false;
				nlohmann::json& masks = edit.Content["BoneMasks"];
				const auto existing = std::find_if(masks.begin(), masks.end(), [&name](const nlohmann::json& item) { return LinkString(item, "Name") == name; });
				if (existing != masks.end())
					masks.erase(existing);
				edit.Out.Value["changedUses"] = cleared;
				edit.Out.Description = fmt::format("Remove bone mask '{}'", name);
				return true;
			}
			if (clearUses)
				return edit.Fail("Parameter 'clearUses' goes with mask: null (a removal)");
			nlohmann::json& masks = edit.Content["BoneMasks"];
			if (!masks.is_array())
				masks = nlohmann::json::array();
			const auto existing = std::find_if(masks.begin(), masks.end(), [&name](const nlohmann::json& item) { return LinkString(item, "Name") == name; });
			if (!mask->is_object())
				return edit.Fail("Parameter 'mask' must be an object {Default, Weights} or null");
			if (mask->contains("Name"))
				return edit.Fail("Parameter 'mask' takes Default and Weights; the mask's name is the parameter 'name'");
			nlohmann::json value = *mask;
			value["Name"] = name;
			edit.Out.Description = fmt::format("{} bone mask '{}'", existing == masks.end() ? "Add" : "Edit", name);
			if (existing == masks.end())
				masks.push_back(std::move(value));
			else
				*existing = std::move(value);
			return true;
		}

		bool AddComment(EditContext& edit)
		{
			nlohmann::json* graph = nullptr;
			std::string owner;
			std::string text;
			if (!edit.ReadGraph(graph, owner) || !edit.ReadString("text", true, text))
				return false;
			IdSet ids;
			CollectIds(edit.Root, ids);
			std::string id;
			nlohmann::json position = nlohmann::json::array({ 0.0, 0.0 });
			nlohmann::json size = nlohmann::json::array({ 240.0, 120.0 });
			if (!edit.ReadNewId("Comment", ids, id) || !edit.ReadPosition("position", position) || !edit.ReadPosition("size", size))
				return false;
			if (size[0].get<double>() < 0.0 || size[1].get<double>() < 0.0)
				return edit.Fail("Parameter 'size' must not be negative");
			if (!(*graph)["Comments"].is_array())
				(*graph)["Comments"] = nlohmann::json::array();
			(*graph)["Comments"].push_back({ { "Id", id }, { "Text", text }, { "Position", position }, { "Size", size } });
			edit.Out.Value["id"] = id;
			edit.Out.Description = "Add comment";
			return true;
		}

		bool RenameBoneMask(EditContext& edit)
		{
			std::string name;
			std::string newName;
			if (!edit.ReadString("name", true, name) || !edit.ReadString("newName", true, newName))
				return false;
			if (edit.Data.FindBoneMask(name) < 0)
				return edit.Fail(fmt::format("No bone mask '{}' in the document", name));
			if (newName == name)
				return edit.Fail(fmt::format("The bone mask is named '{}' already", name));
			if (edit.Data.FindBoneMask(newName) >= 0)
				return edit.Fail(fmt::format("The graph has a bone mask '{}' already: mask names are unique", newName));
			uint32_t uses = 0;
			if (!RewriteReferences(edit, AnimationPropertyRole::BoneMask, [&](const std::string& value) -> std::optional<std::string>
				{
					return value == name ? std::optional<std::string>(newName) : std::nullopt;
				}, uses))
				return false;
			for (nlohmann::json& mask : edit.Content["BoneMasks"])
			{
				if (LinkString(mask, "Name") == name)
					mask["Name"] = newName;
			}
			edit.Out.Value["changedUses"] = uses;
			edit.Out.Description = fmt::format("Rename bone mask '{}' to '{}'", name, newName);
			return true;
		}

		bool SetComment(EditContext& edit)
		{
			std::string id;
			if (!edit.ReadString("comment", true, id))
				return false;
			std::optional<ArrayItem> comment = FindCommentJson(edit.Root, id);
			if (!comment)
				return edit.Fail(fmt::format("No comment '{}' in the document", id));
			if (!edit.Has("text") && !edit.Has("size"))
				return edit.Fail("Give the comment's new text, size or both");
			nlohmann::json& object = comment->Get();
			std::string text = LinkString(object, "Text");
			nlohmann::json size = object.contains("Size") ? object["Size"] : nlohmann::json::array({ 0.0, 0.0 });
			if (!edit.ReadString("text", false, text) || !edit.ReadPosition("size", size))
				return false;
			if (size[0].get<double>() < 0.0 || size[1].get<double>() < 0.0)
				return edit.Fail("Parameter 'size' must not be negative");
			object["Text"] = text;
			object["Size"] = size;
			edit.Out.Description = "Edit comment";
			return true;
		}

		// Gives every id a fragment defines a new one (`remap`: old to new), recursively, and renames the references to them.
		void CollectFragmentIds(const nlohmann::json& graph, std::vector<std::string>& outIds)
		{
			for (const char* member : { "Nodes", "Comments" })
			{
				const auto items = graph.find(member);
				if (items == graph.end() || !items->is_array())
					continue;
				for (const nlohmann::json& item : *items)
				{
					if (!item.is_object())
						continue;
					if (item.contains("Id") && item["Id"].is_string())
						outIds.push_back(item["Id"].get<std::string>());
					const auto machine = item.find("StateMachine");
					if (machine == item.end() || !machine->is_object())
						continue;
					for (const char* list : { "States", "Transitions" })
					{
						const auto entries = machine->find(list);
						if (entries == machine->end() || !entries->is_array())
							continue;
						for (const nlohmann::json& entry : *entries)
						{
							if (!entry.is_object())
								continue;
							if (entry.contains("Id") && entry["Id"].is_string())
								outIds.push_back(entry["Id"].get<std::string>());
							if (entry.contains("Graph"))
								CollectFragmentIds(entry["Graph"], outIds);
						}
					}
				}
			}
		}

		void RenameIds(nlohmann::json& graph, const std::unordered_map<std::string, std::string>& remap)
		{
			auto rename = [&remap](nlohmann::json& object, const char* key)
			{
				const auto value = object.find(key);
				if (value == object.end() || !value->is_string())
					return;
				if (const auto found = remap.find(value->get<std::string>()); found != remap.end())
					*value = found->second;
			};
			for (const char* member : { "Nodes", "Comments", "Links" })
			{
				const auto items = graph.find(member);
				if (items == graph.end() || !items->is_array())
					continue;
				for (nlohmann::json& item : *items)
				{
					if (!item.is_object())
						continue;
					rename(item, "Id");
					rename(item, "From");
					rename(item, "To");
					const auto machine = item.find("StateMachine");
					if (machine == item.end() || !machine->is_object())
						continue;
					rename(*machine, "EntryState");
					for (const char* list : { "States", "Transitions" })
					{
						const auto entries = machine->find(list);
						if (entries == machine->end() || !entries->is_array())
							continue;
						for (nlohmann::json& entry : *entries)
						{
							if (!entry.is_object())
								continue;
							rename(entry, "Id");
							rename(entry, "From");
							rename(entry, "To");
							if (entry.contains("Graph"))
								RenameIds(entry["Graph"], remap);
						}
					}
				}
			}
		}

		bool Paste(EditContext& edit)
		{
			nlohmann::json* graph = nullptr;
			std::string owner;
			const nlohmann::json* data = nullptr;
			if (!edit.ReadGraph(graph, owner) || !edit.ReadObject("data", data))
				return false;
			if (!data)
				return edit.Fail("Missing parameter 'data' (nodes, links and comments as a graph holds them)");
			for (const auto& [key, value] : data->items())
			{
				if (key != "Nodes" && key != "Links" && key != "Comments")
					return edit.Fail(fmt::format("Pasted data has an unknown member \"{}\" (it holds Nodes, Links and Comments)", key));
				if (!value.is_array())
					return edit.Fail(fmt::format("Pasted data's \"{}\" must be an array", key));
			}
			nlohmann::json fragment = *data;
			const size_t nodeCount = fragment.contains("Nodes") ? fragment["Nodes"].size() : 0;
			const size_t commentCount = fragment.contains("Comments") ? fragment["Comments"].size() : 0;
			if (nodeCount + commentCount == 0)
				return edit.Fail("Nothing to paste: the data holds no nodes or comments");

			// Only links among the pasted nodes come along (Esoterica's paste), and those of pasted nodes into the graph's results;
			// their ends are the fragment's own ids.
			IdSet pastedNodes;
			for (const nlohmann::json& node : fragment.value("Nodes", nlohmann::json::array()))
			{
				if (node.is_object() && node.contains("Id") && node["Id"].is_string())
					pastedNodes.insert(node["Id"].get<std::string>());
			}
			if (fragment.contains("Links"))
			{
				EraseLinks(fragment, [&pastedNodes](const nlohmann::json& link)
				{
					const std::string to = LinkString(link, "To");
					return !pastedNodes.contains(LinkString(link, "From")) || (to != AnimationGraphData::c_ResultNode && !pastedNodes.contains(to));
				});
			}

			// Fresh ids for everything the fragment defines.
			IdSet ids;
			CollectIds(edit.Root, ids);
			std::vector<std::string> defined;
			CollectFragmentIds(fragment, defined);
			std::unordered_map<std::string, std::string> remap;
			for (const std::string& id : defined)
			{
				if (remap.contains(id))
					return edit.Fail(fmt::format("Pasted data defines the id '{}' twice", id));
				std::string fresh = MakeUniqueIdIn(ids, id);
				ids.insert(fresh);
				remap.emplace(id, std::move(fresh));
			}
			RenameIds(fragment, remap);

			// The top-left corner of what is pasted lands at the position.
			nlohmann::json position;
			if (!edit.ReadPosition("position", position))
				return false;
			if (!position.is_null())
			{
				glm::vec2 minimum(std::numeric_limits<float>::max());
				for (const char* member : { "Nodes", "Comments" })
				{
					for (const nlohmann::json& item : fragment.value(member, nlohmann::json::array()))
					{
						const nlohmann::json corner = item.is_object() && item.contains("Position") && IsPosition(item["Position"]) ? item["Position"] : nlohmann::json::array({ 0.0, 0.0 });
						minimum = glm::min(minimum, glm::vec2(corner[0].get<float>(), corner[1].get<float>()));
					}
				}
				const glm::vec2 offset = glm::vec2(position[0].get<float>(), position[1].get<float>()) - minimum;
				for (const char* member : { "Nodes", "Comments" })
				{
					if (!fragment.contains(member))
						continue;
					for (nlohmann::json& item : fragment[member])
					{
						if (!item.is_object())
							continue;
						const nlohmann::json corner = item.contains("Position") && IsPosition(item["Position"]) ? item["Position"] : nlohmann::json::array({ 0.0, 0.0 });
						item["Position"] = { corner[0].get<float>() + offset.x, corner[1].get<float>() + offset.y };
					}
				}
			}

			// A pasted link into a result replaces the result's link, as a link into an input does.
			if (fragment.contains("Links") && graph->contains("Links") && (*graph)["Links"].is_array())
			{
				for (const nlohmann::json& link : fragment["Links"])
				{
					if (LinkString(link, "To") != AnimationGraphData::c_ResultNode)
						continue;
					const std::string pin = LinkString(link, "Pin");
					EraseLinks(*graph, [&pin](const nlohmann::json& existing)
					{
						return LinkString(existing, "To") == AnimationGraphData::c_ResultNode && LinkString(existing, "Pin") == pin;
					});
				}
			}
			for (const char* member : { "Nodes", "Links", "Comments" })
			{
				if (!fragment.contains(member))
					continue;
				if (!(*graph)[member].is_array())
					(*graph)[member] = nlohmann::json::array();
				for (nlohmann::json& item : fragment[member])
					(*graph)[member].push_back(std::move(item));
			}
			nlohmann::json mapping = nlohmann::json::object();
			for (const auto& [from, to] : remap)
				mapping[from] = to;
			edit.Out.Value["ids"] = std::move(mapping);
			edit.Out.Description = nodeCount + commentCount == 1 ? "Paste 1 item" : fmt::format("Paste {} items", nodeCount + commentCount);
			return true;
		}

		bool Layout(EditContext& edit)
		{
			if (edit.Has("machine") && edit.Has("graph"))
				return edit.Fail("Give machine (to tidy a state machine's states) or graph (to tidy a graph's nodes), not both");
			nlohmann::json positions = nlohmann::json::object();
			auto write = [&positions](nlohmann::json& item, const std::string& id, const glm::vec2& position)
			{
				const nlohmann::json value = nlohmann::json::array({ std::round(position.x), std::round(position.y) });
				item["Position"] = value;
				positions[id] = value;
			};
			if (edit.Has("machine"))
			{
				nlohmann::json* machine = edit.ReadMachine("machine");
				if (!machine)
					return false;
				const std::string node = edit.Parameters["machine"].get<std::string>();
				const std::optional<uint32_t> index = AnimationGraphEdit::FindStateMachine(edit.Data, node);
				if (!index)
					return edit.Fail(fmt::format("'{}' holds no state machine", node));
				const AnimationStateMachine& typed = edit.Data.StateMachines[*index];
				const std::vector<glm::vec2> placed = AnimationGraphEdit::LayOutStateMachine(typed);
				const auto states = machine->find("States");
				for (size_t state = 0; state < typed.States.size() && states != machine->end() && states->is_array(); state++)
				{
					for (nlohmann::json& item : *states)
					{
						if (item.is_object() && HasId(item, typed.States[state].Id))
							write(item, typed.States[state].Id, placed[state]);
					}
				}
				edit.Out.Description = fmt::format("Tidy the states of '{}'", node);
			}
			else
			{
				nlohmann::json* graph = nullptr;
				std::string owner;
				if (!edit.ReadGraph(graph, owner))
					return false;
				const std::optional<uint32_t> index = AnimationGraphEdit::FindGraph(edit.Data, owner);
				if (!index)
					return edit.Fail(fmt::format("No state or transition '{}' owns a graph", owner));
				const AnimationFlowGraph& flow = edit.Data.Graphs[*index];
				const std::vector<glm::vec2> placed = AnimationGraphEdit::LayOutFlowGraph(edit.Data, edit.Registry, *index);
				const auto nodes = graph->find("Nodes");
				for (size_t node = 0; node < flow.Nodes.size() && node < placed.size() && nodes != graph->end() && nodes->is_array(); node++)
				{
					for (nlohmann::json& item : *nodes)
					{
						if (item.is_object() && HasId(item, flow.Nodes[node].Id))
							write(item, flow.Nodes[node].Id, placed[node]);
					}
				}
				edit.Out.Description = owner.empty() ? std::string("Tidy the graph") : fmt::format("Tidy the graph of '{}'", owner);
			}
			edit.Out.Value["positions"] = std::move(positions);
			return true;
		}

		using ActionFunction = bool (*)(EditContext&);

		ActionFunction FindActionFunction(std::string_view action)
		{
			static const std::pair<std::string_view, ActionFunction> s_Functions[] = { { "addNode", &AddNode }, { "removeNodes", &RemoveNodes },
				{ "setNodeProperties", &SetNodeProperties }, { "connect", &Connect }, { "disconnect", &Disconnect }, { "moveNodes", &MoveNodes },
				{ "addState", &AddState }, { "addTransition", &AddTransition }, { "setTransition", &SetTransition }, { "setEntryState", &SetEntryState },
				{ "setParameters", &SetParameters }, { "setBoneMask", &SetBoneMask }, { "renameBoneMask", &RenameBoneMask }, { "addComment", &AddComment },
				{ "setComment", &SetComment }, { "paste", &Paste }, { "layout", &Layout } };
			for (const auto& [name, function] : s_Functions)
			{
				if (name == action)
					return function;
			}
			return nullptr;
		}

		const AnimationGraphNode* FindNodeInGraph(const AnimationFlowGraph& graph, std::string_view id)
		{
			for (const AnimationGraphNode& node : graph.Nodes)
			{
				if (node.Id == id)
					return &node;
			}
			return nullptr;
		}

	}

	namespace AnimationGraphEdit
	{

		std::span<const Action> GetActions()
		{
			return c_Actions;
		}

		const Action* FindAction(std::string_view name)
		{
			for (const Action& action : c_Actions)
			{
				if (name == action.Name)
					return &action;
			}
			return nullptr;
		}

		nlohmann::json GetParameterSchema(std::string_view action, const AnimationNodeRegistry& registry)
		{
			using namespace CommandUtils;
			const nlohmann::json properties = { { "type", "object" }, { "description", "Property values by name (lists as arrays of objects of their fields), as the "
				"document writes them; animgraph.info {nodeTypes: true} describes each type's" } };
			if (action == "addNode")
			{
				nlohmann::json connect = MakeObjectSchema({ { "from", StringSchema("A node of the graph whose output links into the new node") },
					{ "to", StringSchema("A node of the graph (or \"$Result\") whose input the new node's output links into") },
					{ "pin", StringSchema("With to: that input (or result). With from: the new node's input (default: its first that takes the output's "
						"type; a dynamic one is added)") } }, {});
				connect["description"] = "Links the new node in the same step (as the graph editor does when a pin is dragged onto empty canvas): from "
					"a node's output into it, or from it to an input";
				return MakeObjectSchema({ { "graph", GraphOwnerSchema() }, { "type", NodeTypeSchema(registry) },
					{ "id", StringSchema("The node's id (default: made from the type); 1 to 64 letters, digits, '_' and '-', unique in the document") },
					{ "name", StringSchema("What the editor shows (default: the type's name)") }, { "position", PositionSchema("Where it sits on the canvas [x, y]") },
					{ "properties", properties }, { "dynamicInputs", DynamicInputsSchema() }, { "connect", std::move(connect) } }, { "type" });
			}
			if (action == "removeNodes")
				return MakeObjectSchema({ { "nodes", IdArraySchema("Ids of nodes, comments, states or transitions") } }, { "nodes" });
			if (action == "setNodeProperties")
			{
				return MakeObjectSchema({ { "node", StringSchema("The node's (or state's) id") }, { "name", StringSchema("The new name (\"\": the type's name; states need one)") },
					{ "properties", properties }, { "dynamicInputs", DynamicInputsSchema() } }, { "node" });
			}
			if (action == "connect")
			{
				return MakeObjectSchema({ { "from", StringSchema("The node whose output links") },
					{ "to", StringSchema("The node whose input takes the link, or \"$Result\" for a result of the graph") },
					{ "pin", StringSchema("The input's name (dynamic inputs: prefix and index, \"Source0\"), or the result's (the root graph's: \"Pose\")") } },
					{ "from", "to", "pin" });
			}
			if (action == "disconnect")
			{
				return MakeObjectSchema({ { "to", StringSchema("The node whose input loses its link, or \"$Result\"") }, { "pin", StringSchema("The input's or result's name") },
					{ "graph", GraphOwnerSchema() } }, { "to", "pin" });
			}
			if (action == "layout")
			{
				return MakeObjectSchema({ { "machine", StringSchema("A state machine node's id: lays its states out") },
					{ "graph", GraphOwnerSchema() } }, {});
			}
			if (action == "moveNodes")
			{
				return MakeObjectSchema({ { "positions", { { "type", "object" }, { "additionalProperties", PositionSchema("[x, y]") },
					{ "description", "New positions by id (nodes, comments, states; \"$Result\": the results of the graph named by graph)" } } },
					{ "graph", GraphOwnerSchema() } }, { "positions" });
			}
			if (action == "addState")
			{
				return MakeObjectSchema({ { "machine", StringSchema("The state machine node's id") }, { "name", StringSchema("The state's name, unique in its machine") },
					{ "id", StringSchema("The state's id (default: made from the name)") }, { "position", PositionSchema("Where it sits in the machine's view [x, y]") },
					{ "properties", properties } }, { "machine", "name" });
			}
			if (action == "addTransition")
			{
				return MakeObjectSchema({ { "machine", StringSchema("The state machine node's id") }, { "from", StringSchema("The state it leaves (or anyState)") },
					{ "anyState", BoolSchema("A transition from whatever state the machine is in") }, { "to", StringSchema("The state it goes to") },
					{ "id", StringSchema("The transition's id (default: made from the states)") }, { "properties", properties } }, { "machine", "to" });
			}
			if (action == "setTransition")
			{
				return MakeObjectSchema({ { "transition", StringSchema("The transition's id") }, { "from", StringSchema("The state it leaves") },
					{ "anyState", BoolSchema("Leave whatever state the machine is in instead") }, { "to", StringSchema("The state it goes to") },
					{ "properties", properties } }, { "transition" });
			}
			if (action == "setEntryState")
				return MakeObjectSchema({ { "state", StringSchema("The state's id") } }, { "state" });
			if (action == "setParameters")
			{
				return MakeObjectSchema({ { "parameters", { { "type", "array" }, { "items", { { "type", "object" } } },
					{ "description", "Every parameter: [{\"Name\", \"Type\": \"Float\" | \"Bool\" | \"Trigger\" | \"ID\" | \"Vector\" | \"Target\", \"Default\", \"Group\", \"Fill\"}]; "
						"Fill makes a Float fill itself with the character's motion while the game sets no value: \"ForwardSpeed\", \"SidewaysSpeed\" (right "
						"positive) or \"Speed\", in metres per second; "
						"properties must not name parameters that go (see clearUses)" } } },
					{ "renamed", { { "type", "object" }, { "additionalProperties", { { "type", "string" } } },
						{ "description", "Renamed parameters, {\"old name\": \"new name\"}: the properties naming an old name name the new one" } } },
					{ "clearUses", BoolSchema("Clear the properties that name a parameter that goes (refused where a property needs one)") } },
					{ "parameters" });
			}
			if (action == "setBoneMask")
			{
				return MakeObjectSchema({ { "name", StringSchema("The mask's name") },
					{ "mask", { { "type", { "object", "null" } }, { "description", "{\"Default\": weight of joints not listed, \"Weights\": [{\"Joint\", \"Weight\": 0..1 or -1 "
						"(feather)}]}, or null to remove the mask" } } },
					{ "clearUses", BoolSchema("With mask: null, clear the properties that name the mask (refused where a property needs one)") } }, { "name", "mask" });
			}
			if (action == "renameBoneMask")
				return MakeObjectSchema({ { "name", StringSchema("The mask's name") }, { "newName", StringSchema("Its new name, free in the graph") } }, { "name", "newName" });
			if (action == "setComment")
			{
				return MakeObjectSchema({ { "comment", StringSchema("The comment's id") }, { "text", StringSchema("The new text") },
					{ "size", PositionSchema("The new width and height [w, h]") } }, { "comment" });
			}
			if (action == "addComment")
			{
				return MakeObjectSchema({ { "graph", GraphOwnerSchema() }, { "text", StringSchema("The comment") }, { "id", StringSchema("The comment's id (default: new)") },
					{ "position", PositionSchema("Its top-left corner [x, y]") }, { "size", PositionSchema("Its width and height [w, h] (default [240, 120])") } }, { "text" });
			}
			if (action == "paste")
			{
				return MakeObjectSchema({ { "graph", GraphOwnerSchema() },
					{ "data", { { "type", "object" }, { "description", "{\"Nodes\", \"Links\", \"Comments\"} in the document's graph form (Developer Guide, "
						"\"Animation graphs\")" } } },
					{ "position", PositionSchema("Where the top-left corner of the pasted items goes (default: where they were)") } }, { "data" });
			}
			return nullptr;
		}

		Result Apply(const AnimationGraphData& data, const AnimationNodeRegistry& registry, std::string_view action, const nlohmann::json& parameters)
		{
			const ActionFunction function = FindActionFunction(action);
			if (!function)
				return Fail(fmt::format("Unknown animation graph edit '{}'", action));
			EditorCommand command;
			command.Name = fmt::format("animgraph.{}", action);
			command.Parameters = GetParameterSchema(action, registry);
			if (std::optional<std::string> problem = EditorCommandRegistry::CheckParameters(command, parameters))
				return Fail(std::move(*problem));

			Result result;
			try
			{
				nlohmann::json content = data.ToJson(registry);
				EditContext edit { data, registry, parameters, content, content["Graph"], result };
				if (!function(edit))
					return result;
				AnimationGraphProblem problem;
				std::optional<AnimationGraphData> edited = AnimationGraphData::FromJson(content, registry, &problem);
				if (!edited)
					return Fail(fmt::format("The edit would make the graph invalid: {}", problem.ToString()));
				result.Data = std::move(*edited);
				result.Success = true;
				return result;
			}
			catch (const nlohmann::json::exception& exception)
			{
				return Fail(fmt::format("Invalid parameters for animgraph.{}: {}", action, exception.what()));
			}
		}

		std::optional<uint32_t> FindGraph(const AnimationGraphData& data, std::string_view owner)
		{
			if (owner.empty())
				return data.Graphs.empty() ? std::nullopt : std::optional<uint32_t>(0);
			for (const AnimationStateMachine& machine : data.StateMachines)
			{
				for (const AnimationGraphState& state : machine.States)
				{
					if (state.Id == owner)
						return state.Graph;
				}
				for (const AnimationGraphTransition& transition : machine.Transitions)
				{
					if (transition.Id == owner)
						return transition.Graph;
				}
			}
			return std::nullopt;
		}

		std::string GetGraphOwner(const AnimationGraphData& data, uint32_t graph)
		{
			if (graph == 0 || graph >= data.Graphs.size())
				return {};
			for (const AnimationStateMachine& machine : data.StateMachines)
			{
				for (const AnimationGraphState& state : machine.States)
				{
					if (state.Graph == graph)
						return state.Id;
				}
				for (const AnimationGraphTransition& transition : machine.Transitions)
				{
					if (transition.Graph == graph)
						return transition.Id;
				}
			}
			return {};
		}

		std::span<const AnimationPinDescriptor> GetGraphResults(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t graph)
		{
			if (graph >= data.Graphs.size())
				return {};
			const AnimationFlowGraph& flow = data.Graphs[graph];
			if (flow.Role == AnimationGraphRole::Root)
				return GetRootResults();
			if (flow.StateMachine < 0 || static_cast<size_t>(flow.StateMachine) >= data.StateMachines.size())
				return {};
			const AnimationGraphNode* node = data.FindNode(data.StateMachines[static_cast<size_t>(flow.StateMachine)].Node);
			const AnimationNodeDescriptor* descriptor = node ? registry.Find(node->Type) : nullptr;
			if (!descriptor)
				return {};
			return flow.Role == AnimationGraphRole::State ? std::span<const AnimationPinDescriptor>(descriptor->StateResults)
														  : std::span<const AnimationPinDescriptor>(descriptor->TransitionResults);
		}

		std::optional<std::string> CheckLink(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t graph, std::string_view from,
			std::string_view to, std::string_view pin)
		{
			if (graph >= data.Graphs.size())
				return std::string("The graph does not exist");
			const AnimationFlowGraph& flow = data.Graphs[graph];
			const AnimationGraphNode* source = FindNodeInGraph(flow, from);
			if (!source)
				return fmt::format("No node '{}' in the graph", from);
			const AnimationNodeDescriptor* sourceType = registry.Find(source->Type);
			if (!sourceType)
				return fmt::format("'{}' has an unknown type {}", from, source->Type);

			GraphValueType inputType = GraphValueType::Unknown;
			if (to == c_Result)
			{
				const std::span<const AnimationPinDescriptor> results = GetGraphResults(data, registry, graph);
				const auto result = std::find_if(results.begin(), results.end(), [pin](const AnimationPinDescriptor& descriptor) { return descriptor.Name == pin; });
				if (result == results.end())
				{
					std::string names;
					for (const AnimationPinDescriptor& descriptor : results)
						names += (names.empty() ? "" : ", ") + descriptor.Name;
					return fmt::format("The graph has no result '{}' (its results: {})", pin, names.empty() ? std::string("none") : names);
				}
				inputType = result->Type;
			}
			else
			{
				// Esoterica: a node never links to itself.
				if (to == from)
					return fmt::format("'{}' cannot link to itself", from);
				const AnimationGraphNode* target = FindNodeInGraph(flow, to);
				if (!target)
					return fmt::format("No node '{}' in the graph of '{}' (links stay within one graph)", to, from);
				const AnimationNodeDescriptor* targetType = registry.Find(target->Type);
				if (!targetType)
					return fmt::format("'{}' has an unknown type {}", to, target->Type);
				const std::optional<AnimationNodeDescriptor::ResolvedPin> input = targetType->FindInput(pin, target->DynamicInputs);
				if (!input)
				{
					std::string names;
					for (uint32_t index = 0; index < targetType->GetInputCount(target->DynamicInputs); index++)
						names += (names.empty() ? "" : ", ") + targetType->GetInputName(index);
					return fmt::format("'{}' has no input '{}' (its inputs: {})", to, pin, names.empty() ? std::string("none") : names);
				}
				inputType = input->Type;
			}
			if (sourceType->Output != inputType)
				return fmt::format("A {} output cannot feed the {} input '{}'", GraphValueTypeToString(sourceType->Output), GraphValueTypeToString(inputType), pin);
			if (to == c_Result)
				return std::nullopt;

			// Esoterica's cycle check: the target must not feed the source already, directly or through other nodes.
			std::vector<std::string_view> pending = { from };
			std::unordered_set<std::string_view> visited;
			while (!pending.empty())
			{
				const std::string_view current = pending.back();
				pending.pop_back();
				if (!visited.insert(current).second)
					continue;
				for (const AnimationGraphLink& link : flow.Links)
				{
					if (link.To != current)
						continue;
					if (link.From == to)
						return fmt::format("The link would make a cycle: '{}' feeds '{}' already", to, from);
					pending.push_back(link.From);
				}
			}
			return std::nullopt;
		}

		nlohmann::json Copy(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t graph, std::span<const std::string> ids)
		{
			nlohmann::json fragment = { { "Nodes", nlohmann::json::array() }, { "Links", nlohmann::json::array() }, { "Comments", nlohmann::json::array() } };
			if (graph >= data.Graphs.size())
				return fragment;
			nlohmann::json content = data.ToJson(registry);
			nlohmann::json* source = FindGraphJson(content["Graph"], GetGraphOwner(data, graph));
			if (!source)
				return fragment;
			const IdSet selected(ids.begin(), ids.end());
			IdSet copiedNodes;
			for (const nlohmann::json& node : (*source)["Nodes"])
			{
				if (selected.contains(LinkString(node, "Id")))
				{
					copiedNodes.insert(LinkString(node, "Id"));
					fragment["Nodes"].push_back(node);
				}
			}
			for (const nlohmann::json& comment : (*source)["Comments"])
			{
				if (selected.contains(LinkString(comment, "Id")))
					fragment["Comments"].push_back(comment);
			}
			for (const nlohmann::json& link : (*source)["Links"])
			{
				if (copiedNodes.contains(LinkString(link, "From")) && copiedNodes.contains(LinkString(link, "To")))
					fragment["Links"].push_back(link);
			}
			return fragment;
		}

		std::optional<std::string> FindCompatibleInput(const AnimationNodeDescriptor& descriptor, GraphValueType type)
		{
			if (type == GraphValueType::Unknown)
				return std::nullopt;
			for (const AnimationPinDescriptor& input : descriptor.Inputs)
			{
				if (input.Type == type)
					return input.Name;
			}
			if (descriptor.DynamicInputs && descriptor.DynamicInputs->Type == type && descriptor.DynamicInputs->Max > 0)
				return descriptor.DynamicInputs->GetPinName(0);
			return std::nullopt;
		}

		std::optional<uint32_t> FindStateMachine(const AnimationGraphData& data, std::string_view node)
		{
			for (uint32_t index = 0; index < data.StateMachines.size(); index++)
			{
				if (data.StateMachines[index].Node == node)
					return index;
			}
			return std::nullopt;
		}

		std::optional<std::string> CheckTransition(const AnimationGraphData& data, uint32_t machine, std::string_view from, std::string_view to)
		{
			if (machine >= data.StateMachines.size())
				return std::string("The state machine does not exist");
			const AnimationStateMachine& states = data.StateMachines[machine];
			auto has = [&states](std::string_view id)
			{
				return std::any_of(states.States.begin(), states.States.end(), [id](const AnimationGraphState& state) { return state.Id == id; });
			};
			if (!has(to))
				return fmt::format("'{}' is no state of the machine", to);
			if (!from.empty() && !has(from))
				return fmt::format("'{}' is no state of the machine", from);
			if (from == to)
				return std::string("A state does not transition to itself");
			for (const AnimationGraphTransition& transition : states.Transitions)
			{
				if (transition.From == from && transition.To == to)
				{
					return from.empty() ? fmt::format("A transition from any state to '{}' exists already ('{}')", to, transition.Id)
										: fmt::format("A transition from '{}' to '{}' exists already ('{}')", from, to, transition.Id);
				}
			}
			return std::nullopt;
		}

		std::vector<Reference> FindReferences(const AnimationGraphData& data, const AnimationNodeRegistry& registry, AnimationPropertyRole role, std::string_view name)
		{
			std::vector<Reference> references;
			VisitReferences(data, registry, role, [&](const std::string& value, const AnimationNodePropertyDescriptor& descriptor, const std::string& owner,
				const std::string& property)
			{
				if (!name.empty() && value == name)
					references.push_back({ owner, property, !descriptor.AllowEmpty });
			});
			return references;
		}

		float GetNodeWidth(float titleWidth, float labelsWidth)
		{
			return std::max({ c_MinNodeWidth, titleWidth + c_NodePadding * 3.0f, labelsWidth + c_NodePadding * 4.0f });
		}

		glm::vec2 EstimateNodeSize(std::string_view title, std::span<const std::string> inputs)
		{
			size_t longest = 0;
			for (const std::string& input : inputs)
				longest = std::max(longest, input.size());
			const float width = GetNodeWidth(static_cast<float>(title.size()) * c_EstimatedCharacterWidth, static_cast<float>(longest) * c_EstimatedCharacterWidth);
			const float rows = static_cast<float>(std::max<size_t>(1, inputs.size()));
			return glm::vec2(width, c_NodeTitleHeight + rows * c_NodeRowHeight + c_NodePadding * 0.5f);
		}

		glm::vec2 EstimateStateSize(std::string_view name)
		{
			const float width = static_cast<float>(name.size()) * c_EstimatedCharacterWidth + c_StatePadding * 2.0f + c_EntryStripWidth;
			return glm::vec2(std::max(c_MinStateWidth, width), c_StateHeight);
		}

		std::vector<glm::vec2> LayOutStateMachine(const AnimationStateMachine& machine)
		{
			const size_t count = machine.States.size();
			std::vector<glm::vec2> positions(count, glm::vec2(0.0f));
			if (count == 0)
				return positions;
			std::unordered_map<std::string_view, size_t> index;
			glm::vec2 origin(std::numeric_limits<float>::max());
			for (size_t state = 0; state < count; state++)
			{
				index.emplace(machine.States[state].Id, state);
				origin = glm::min(origin, machine.States[state].Position);
			}
			// Where each state leads, and what it shares a transition with (transitions from any state lead from nowhere in
			// particular: they set no column).
			std::vector<std::vector<size_t>> next(count);
			std::vector<std::vector<size_t>> neighbours(count);
			for (const AnimationGraphTransition& transition : machine.Transitions)
			{
				const auto from = transition.From.empty() ? index.end() : index.find(transition.From);
				const auto to = index.find(transition.To);
				if (from == index.end() || to == index.end() || from->second == to->second)
					continue;
				next[from->second].push_back(to->second);
				neighbours[from->second].push_back(to->second);
				neighbours[to->second].push_back(from->second);
			}

			// Columns: breadth first from the sources, so a state's column is its fewest steps from them. `placed` keeps the
			// order states got theirs, which their rows start from.
			std::vector<int32_t> column(count, -1);
			std::vector<size_t> placed;
			auto spread = [&](size_t source)
			{
				std::vector<size_t> queue = { source };
				for (size_t read = 0; read < queue.size(); read++)
				{
					for (size_t target : next[queue[read]])
					{
						if (column[target] >= 0)
							continue;
						column[target] = column[queue[read]] + 1;
						placed.push_back(target);
						queue.push_back(target);
					}
				}
			};
			const auto entryFound = index.find(machine.EntryState);
			const size_t entry = entryFound != index.end() ? entryFound->second : 0;
			column[entry] = 0;
			placed.push_back(entry);
			spread(entry);
			// States the entry state does not reach but that lead into the machine (those transitions from any state go to, such
			// as a jump's start or a hit): a column before the first state they lead to (the first column at least), so that
			// their arrows run forward into the machine instead of back across it.
			for (bool progress = true; progress;)
			{
				progress = false;
				for (size_t state = 0; state < count; state++)
				{
					if (column[state] >= 0)
						continue;
					int32_t first = std::numeric_limits<int32_t>::max();
					for (size_t target : next[state])
					{
						if (column[target] >= 0)
							first = std::min(first, column[target]);
					}
					if (first == std::numeric_limits<int32_t>::max())
						continue;
					column[state] = std::max(0, first - 1);
					placed.push_back(state);
					spread(state);
					progress = true;
				}
			}
			// What leads nowhere in the machine (a death): columns of their own after the last, from those no other such state
			// leads to, together; a ring of them from its first state.
			while (std::any_of(column.begin(), column.end(), [](int32_t value) { return value < 0; }))
			{
				const int32_t after = *std::max_element(column.begin(), column.end()) + 1;
				std::vector<bool> ledTo(count, false);
				for (size_t state = 0; state < count; state++)
				{
					if (column[state] >= 0)
						continue;
					for (size_t target : next[state])
						ledTo[target] = true;
				}
				std::vector<size_t> sources;
				for (size_t state = 0; state < count; state++)
				{
					if (column[state] < 0 && !ledTo[state])
						sources.push_back(state);
				}
				if (sources.empty())
					sources.push_back(static_cast<size_t>(std::find(column.begin(), column.end(), -1) - column.begin()));
				for (size_t source : sources)
				{
					column[source] = after;
					placed.push_back(source);
				}
				for (size_t source : sources)
					spread(source);
			}

			std::vector<std::vector<size_t>> columns(static_cast<size_t>(*std::max_element(column.begin(), column.end())) + 1);
			for (size_t state : placed)
				columns[static_cast<size_t>(column[state])].push_back(state);
			// Rows: each column ordered by the mean row of the states its states share transitions with in other columns (two
			// sweeps, a barycenter ordering), so that fewer arrows cross; ties keep the order reached, and the entry state stays
			// at the top of the first column.
			std::vector<float> row(count, 0.0f);
			auto number = [&](const std::vector<size_t>& states)
			{
				for (size_t at = 0; at < states.size(); at++)
					row[states[at]] = static_cast<float>(at);
			};
			for (const std::vector<size_t>& states : columns)
				number(states);
			for (int sweep = 0; sweep < 2; sweep++)
			{
				for (std::vector<size_t>& states : columns)
				{
					std::vector<std::pair<float, size_t>> keyed;
					keyed.reserve(states.size());
					for (size_t state : states)
					{
						float sum = 0.0f;
						uint32_t others = 0;
						for (size_t neighbour : neighbours[state])
						{
							if (column[neighbour] == column[state])
								continue;
							sum += row[neighbour];
							others++;
						}
						const float key = state == entry ? std::numeric_limits<float>::lowest() : (others > 0 ? sum / static_cast<float>(others) : row[state]);
						keyed.emplace_back(key, state);
					}
					std::stable_sort(keyed.begin(), keyed.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
					for (size_t at = 0; at < keyed.size(); at++)
						states[at] = keyed[at].second;
					number(states);
				}
			}

			float x = origin.x;
			for (const std::vector<size_t>& states : columns)
			{
				float width = 0.0f;
				for (size_t at = 0; at < states.size(); at++)
				{
					positions[states[at]] = glm::vec2(x, origin.y + static_cast<float>(at) * (c_StateHeight + c_PlacementGap));
					width = std::max(width, EstimateStateSize(machine.States[states[at]].Name).x);
				}
				x += width + c_LinkGap;
			}
			return positions;
		}

		std::vector<glm::vec2> LayOutFlowGraph(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t graph)
		{
			if (graph >= data.Graphs.size())
				return {};
			const AnimationFlowGraph& flow = data.Graphs[graph];
			const size_t count = flow.Nodes.size();
			const std::vector<PlacedBox> boxes = GetGraphBoxes(data, registry, graph);
			std::unordered_map<std::string_view, size_t> index;
			for (size_t node = 0; node < count; node++)
				index.emplace(flow.Nodes[node].Id, node);

			// The longest chain of links from each node to the results, from the results outwards: a node's column is known
			// once every node it feeds has its own (links make no cycle).
			std::vector<int32_t> column(count, -1);
			std::vector<uint32_t> waiting(count, 0);
			std::vector<std::vector<size_t>> feeders(count);
			for (const AnimationGraphLink& link : flow.Links)
			{
				const auto from = index.find(link.From);
				if (from == index.end())
					continue;
				if (link.To == AnimationGraphData::c_ResultNode)
				{
					column[from->second] = std::max(column[from->second], 0);
					continue;
				}
				const auto to = index.find(link.To);
				if (to == index.end())
					continue;
				waiting[from->second]++;
				feeders[to->second].push_back(from->second);
			}
			std::vector<size_t> ready;
			for (size_t node = 0; node < count; node++)
			{
				if (waiting[node] == 0)
					ready.push_back(node);
			}
			for (size_t read = 0; read < ready.size(); read++)
			{
				const size_t node = ready[read];
				for (size_t feeder : feeders[node])
				{
					if (column[node] >= 0)
						column[feeder] = std::max(column[feeder], column[node] + 1);
					if (--waiting[feeder] == 0)
						ready.push_back(feeder);
				}
			}
			int32_t columnCount = 0;
			for (int32_t value : column)
				columnCount = std::max(columnCount, value + 1);
			std::vector<std::vector<size_t>> columns(static_cast<size_t>(columnCount) + 1);
			for (size_t node = 0; node < count; node++)
				columns[column[node] >= 0 ? static_cast<size_t>(column[node]) : static_cast<size_t>(columnCount)].push_back(node);

			// Each column in the order of what its nodes feed (already placed: the column right of it, or the results).
			const PlacedBox& results = boxes.back();
			std::vector<glm::vec2> positions(count, glm::vec2(0.0f));
			std::vector<bool> placed(count, false);
			auto feedsAt = [&](size_t node)
			{
				float y = std::numeric_limits<float>::max();
				for (const AnimationGraphLink& link : flow.Links)
				{
					if (link.From != flow.Nodes[node].Id)
						continue;
					if (link.To == AnimationGraphData::c_ResultNode)
						y = std::min(y, results.Min.y);
					else if (const auto to = index.find(link.To); to != index.end() && placed[to->second])
						y = std::min(y, positions[to->second].y);
				}
				return y;
			};
			float right = results.Min.x;
			const float middle = (results.Min.y + results.Max.y) * 0.5f;
			for (std::vector<size_t>& nodes : columns)
			{
				if (nodes.empty())
					continue;
				std::vector<std::pair<float, size_t>> order;
				for (size_t node : nodes)
					order.emplace_back(feedsAt(node), node);
				std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
				float width = 0.0f;
				float height = 0.0f;
				for (const auto& [key, node] : order)
				{
					const glm::vec2 size = boxes[node].Max - boxes[node].Min;
					width = std::max(width, size.x);
					height += size.y;
				}
				height += c_PlacementGap * static_cast<float>(order.size() - 1);
				float y = middle - height * 0.5f;
				const float x = right - c_LinkGap - width;
				for (const auto& [key, node] : order)
				{
					positions[node] = glm::vec2(x, y);
					placed[node] = true;
					y += boxes[node].Max.y - boxes[node].Min.y + c_PlacementGap;
				}
				right = x;
			}
			return positions;
		}

		std::string MakeName(std::string_view name)
		{
			constexpr size_t c_NumberRoom = 8;
			size_t size = std::min(name.size(), static_cast<size_t>(AnimationGraphData::c_MaxNameLength) - c_NumberRoom);
			while (size > 0 && size < name.size() && (static_cast<unsigned char>(name[size]) & 0xC0) == 0x80)
				size--;
			std::string made(name.substr(0, size));
			std::replace_if(made.begin(), made.end(), [](char character) { return static_cast<unsigned char>(character) < 0x20; }, ' ');
			return made.empty() ? std::string("Clip") : made;
		}

		std::string MakeUniqueId(const AnimationGraphData& data, std::string_view base)
		{
			IdSet ids;
			for (const AnimationFlowGraph& graph : data.Graphs)
			{
				for (const AnimationGraphNode& node : graph.Nodes)
					ids.insert(node.Id);
				for (const AnimationGraphComment& comment : graph.Comments)
					ids.insert(comment.Id);
			}
			for (const AnimationStateMachine& machine : data.StateMachines)
			{
				for (const AnimationGraphState& state : machine.States)
					ids.insert(state.Id);
				for (const AnimationGraphTransition& transition : machine.Transitions)
					ids.insert(transition.Id);
			}
			return MakeUniqueIdIn(ids, base);
		}

	}

}
