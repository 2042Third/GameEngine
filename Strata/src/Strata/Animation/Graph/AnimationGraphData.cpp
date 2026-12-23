#include "stpch.h"
#include "Strata/Animation/Graph/AnimationGraphData.h"

#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Reflection/PropertyJson.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <unordered_map>
#include <unordered_set>

namespace Strata
{

	namespace
	{

		const std::vector<AnimationPinDescriptor>& GetRootResults()
		{
			static const std::vector<AnimationPinDescriptor> s_Results = { AnimationPinDescriptor { std::string(AnimationGraphData::c_RootResult), GraphValueType::Pose, true,
				"The pose the graph produces" } };
			return s_Results;
		}

		std::string Join(std::string_view prefix, std::string_view id)
		{
			if (prefix.empty())
				return std::string(id);
			std::string path(prefix);
			path += '/';
			path += id;
			return path;
		}

		bool IsValidId(std::string_view id)
		{
			if (id.empty() || id.size() > AnimationGraphData::c_MaxIdLength)
				return false;
			return std::all_of(id.begin(), id.end(), [](char character)
			{
				return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') || character == '_' || character == '-';
			});
		}

		bool HasControlCharacters(std::string_view text)
		{
			return std::any_of(text.begin(), text.end(), [](char character) { return static_cast<unsigned char>(character) < 0x20; });
		}

		bool IsValidName(std::string_view name)
		{
			return !name.empty() && name.size() <= AnimationGraphData::c_MaxNameLength && !HasControlCharacters(name);
		}

		bool IsFiniteCoordinate(float value)
		{
			return std::isfinite(value) && std::abs(value) <= AnimationGraphData::c_MaxCoordinate;
		}

		bool IsFinitePosition(const glm::vec2& position)
		{
			return IsFiniteCoordinate(position.x) && IsFiniteCoordinate(position.y);
		}

		nlohmann::json Vec2ToJson(const glm::vec2& value)
		{
			return nlohmann::json::array({ FloatToJson(value.x), FloatToJson(value.y) });
		}

		const AnimationNodeDescriptor* FindMachineDescriptor(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t machine)
		{
			if (machine >= data.StateMachines.size())
				return nullptr;
			const AnimationGraphNode* node = data.FindNode(data.StateMachines[machine].Node);
			return node ? registry.Find(node->Type) : nullptr;
		}

		// Reads the JSON form into the data, checking the form (members, JSON types, known node types and properties); the
		// rules between parts are Validate's.
		class GraphReader
		{
		public:
			GraphReader(const AnimationNodeRegistry& registry, AnimationGraphData& data)
				: m_Registry(registry), m_Data(data)
			{
			}

			bool Read(const nlohmann::json& content)
			{
				if (!content.is_object())
					return Fail({}, "the content must be an object");
				if (!CheckMembers(content, { "Parameters", "BoneMasks", "Graph" }, {}, "The graph document"))
					return false;
				m_Data.Graphs.clear();
				m_Data.StateMachines.clear();
				if (const nlohmann::json* parameters = JsonUtils::Find(content, "Parameters"))
				{
					if (!parameters->is_array())
						return Fail("Parameters", "must be an array");
					if (parameters->size() > AnimationGraphData::c_MaxParameters)
						return Fail("Parameters", fmt::format("a graph has at most {} parameters", AnimationGraphData::c_MaxParameters));
					for (size_t index = 0; index < parameters->size(); index++)
					{
						if (!ReadParameter((*parameters)[index], index))
							return false;
					}
				}
				if (const nlohmann::json* masks = JsonUtils::Find(content, "BoneMasks"))
				{
					if (!masks->is_array())
						return Fail("BoneMasks", "must be an array");
					if (masks->size() > AnimationGraphData::c_MaxBoneMasks)
						return Fail("BoneMasks", fmt::format("a graph has at most {} bone masks", AnimationGraphData::c_MaxBoneMasks));
					for (size_t index = 0; index < masks->size(); index++)
					{
						if (!ReadBoneMask((*masks)[index], index))
							return false;
					}
				}
				const nlohmann::json* graph = JsonUtils::Find(content, "Graph");
				if (!graph)
					return Fail({}, "the document needs a \"Graph\" object");
				uint32_t root = 0;
				return ReadGraph(*graph, AnimationGraphRole::Root, -1, {}, 0, root);
			}

			const AnimationGraphProblem& GetProblem() const { return m_Problem; }
		private:
			bool Fail(std::string path, std::string message)
			{
				m_Problem = AnimationGraphProblem { std::move(path), std::move(message) };
				return false;
			}

			bool CheckMembers(const nlohmann::json& object, std::initializer_list<std::string_view> allowed, const std::string& path, std::string_view what)
			{
				if (!object.is_object())
					return Fail(path, fmt::format("{} must be an object", what));
				for (const auto& [key, value] : object.items())
				{
					if (std::find(allowed.begin(), allowed.end(), key) == allowed.end())
						return Fail(path, fmt::format("{} has an unknown member \"{}\"", what, key));
				}
				return true;
			}

			bool ReadString(const nlohmann::json& object, std::string_view key, bool required, std::string& out, const std::string& path)
			{
				const nlohmann::json* value = JsonUtils::Find(object, key);
				if (!value)
					return !required || Fail(path, fmt::format("needs a \"{}\" string", key));
				if (!value->is_string())
					return Fail(path, fmt::format("\"{}\" must be a string", key));
				out = value->get<std::string>();
				return true;
			}

			bool ReadNumber(const nlohmann::json& value, float& out, const std::string& path, std::string_view key)
			{
				if (!value.is_number())
					return Fail(path, fmt::format("\"{}\" must be a number", key));
				const double number = value.get<double>();
				if (!std::isfinite(number) || std::abs(number) > 1.0e30)
					return Fail(path, fmt::format("\"{}\" must be a finite number", key));
				out = static_cast<float>(number);
				return true;
			}

			bool ReadVector(const nlohmann::json& object, std::string_view key, float* out, size_t count, const std::string& path)
			{
				const nlohmann::json* value = JsonUtils::Find(object, key);
				if (!value)
					return true;
				if (!value->is_array() || value->size() != count)
					return Fail(path, fmt::format("\"{}\" must be an array of {} numbers", key, count));
				for (size_t index = 0; index < count; index++)
				{
					if (!ReadNumber((*value)[index], out[index], path, key))
						return false;
				}
				return true;
			}

			bool ReadVec2(const nlohmann::json& object, std::string_view key, glm::vec2& out, const std::string& path)
			{
				return ReadVector(object, key, &out.x, 2, path);
			}

			bool ReadParameter(const nlohmann::json& item, size_t index)
			{
				std::string path = fmt::format("Parameters/{}", index);
				if (!CheckMembers(item, { "Name", "Type", "Default", "Group", "Fill" }, path, "A parameter"))
					return false;
				AnimationGraphParameter parameter;
				if (!ReadString(item, "Name", true, parameter.Name, path))
					return false;
				if (IsValidName(parameter.Name))
					path = "Parameters/" + parameter.Name;
				std::string type;
				if (!ReadString(item, "Type", true, type, path))
					return false;
				const std::optional<GraphParameterType> parsed = GraphParameterTypeFromString(type);
				if (!parsed)
					return Fail(path, fmt::format("\"{}\" is no parameter type (Float, Bool, Trigger, ID, Vector or Target)", type));
				parameter.Type = *parsed;
				if (!ReadString(item, "Group", false, parameter.Group, path))
					return false;
				std::string fill = GraphParameterFillToString(GraphParameterFill::None);
				if (!ReadString(item, "Fill", false, fill, path))
					return false;
				const std::optional<GraphParameterFill> parsedFill = GraphParameterFillFromString(fill);
				if (!parsedFill)
					return Fail(path, fmt::format("\"{}\" is nothing a parameter fills itself with (None, ForwardSpeed, SidewaysSpeed or Speed)", fill));
				parameter.Fill = *parsedFill;
				if (const nlohmann::json* value = JsonUtils::Find(item, "Default"))
				{
					switch (parameter.Type)
					{
						case GraphParameterType::Float:
							if (!ReadNumber(*value, parameter.DefaultFloat, path, "Default"))
								return false;
							break;
						case GraphParameterType::Bool:
							if (!value->is_boolean())
								return Fail(path, "\"Default\" must be true or false");
							parameter.DefaultBool = value->get<bool>();
							break;
						case GraphParameterType::ID:
							if (!value->is_string())
								return Fail(path, "\"Default\" must be a string");
							parameter.DefaultID = value->get<std::string>();
							break;
						case GraphParameterType::Vector:
							if (!ReadVector(item, "Default", &parameter.DefaultVector.x, 3, path))
								return false;
							break;
						case GraphParameterType::Trigger:
							return Fail(path, "a trigger has no \"Default\": it starts cleared");
						case GraphParameterType::Target:
							return Fail(path, "a target has no \"Default\": it starts unset");
					}
				}
				m_Data.Parameters.push_back(std::move(parameter));
				return true;
			}

			bool ReadBoneMask(const nlohmann::json& item, size_t index)
			{
				std::string path = fmt::format("BoneMasks/{}", index);
				if (!CheckMembers(item, { "Name", "Default", "Weights" }, path, "A bone mask"))
					return false;
				AnimationGraphBoneMask mask;
				if (!ReadString(item, "Name", true, mask.Name, path))
					return false;
				if (IsValidName(mask.Name))
					path = "BoneMasks/" + mask.Name;
				if (const nlohmann::json* value = JsonUtils::Find(item, "Default"); value && !ReadNumber(*value, mask.DefaultWeight, path, "Default"))
					return false;
				if (const nlohmann::json* weights = JsonUtils::Find(item, "Weights"))
				{
					if (!weights->is_array())
						return Fail(path, "\"Weights\" must be an array");
					if (weights->size() > AnimationGraphData::c_MaxBoneMaskWeights)
						return Fail(path, fmt::format("a bone mask has at most {} weights", AnimationGraphData::c_MaxBoneMaskWeights));
					for (const nlohmann::json& entry : *weights)
					{
						if (!CheckMembers(entry, { "Joint", "Weight" }, path, "A bone mask weight"))
							return false;
						AnimationGraphBoneMaskWeight weight;
						if (!ReadString(entry, "Joint", true, weight.Joint, path))
							return false;
						const nlohmann::json* value = JsonUtils::Find(entry, "Weight");
						if (!value)
							return Fail(path, fmt::format("the weight of joint '{}' needs a \"Weight\" number", weight.Joint));
						if (!ReadNumber(*value, weight.Weight, path, "Weight"))
							return false;
						mask.Weights.push_back(std::move(weight));
					}
				}
				m_Data.BoneMasks.push_back(std::move(mask));
				return true;
			}

			// Reads an object of property values by name (those left out keep their defaults); keys that name a list read its
			// items (lists may be empty spans: field objects have none).
			bool ReadPropertyObject(const nlohmann::json& properties, std::span<const AnimationNodePropertyDescriptor> descriptors,
				std::span<const AnimationNodeListDescriptor> lists, std::vector<PropertyValue>& out, std::vector<AnimationGraphList>& outLists, const std::string& path,
				std::string_view what)
			{
				out.clear();
				for (const AnimationNodePropertyDescriptor& descriptor : descriptors)
					out.push_back(descriptor.Default);
				outLists.assign(lists.size(), AnimationGraphList());
				if (!properties.is_object())
					return Fail(path, fmt::format("the properties of {} must be an object", what));
				for (const auto& [key, value] : properties.items())
				{
					size_t index = 0;
					while (index < descriptors.size() && descriptors[index].Info.Name != key)
						index++;
					if (index < descriptors.size())
					{
						std::string error;
						std::optional<PropertyValue> parsed = PropertyValueFromJson(descriptors[index].Info, value, &error);
						if (!parsed)
							return Fail(path, fmt::format("property '{}': {}", key, error));
						out[index] = std::move(*parsed);
						continue;
					}
					size_t list = 0;
					while (list < lists.size() && lists[list].Name != key)
						list++;
					if (list < lists.size())
					{
						if (!ReadList(value, lists[list], outLists[list], path))
							return false;
						continue;
					}
					std::string known;
					for (const AnimationNodePropertyDescriptor& descriptor : descriptors)
						known += (known.empty() ? "" : ", ") + descriptor.Info.Name;
					for (const AnimationNodeListDescriptor& descriptor : lists)
						known += (known.empty() ? "" : ", ") + descriptor.Name;
					return Fail(path, fmt::format("{} has no property \"{}\" ({})", what, key, known.empty() ? std::string("it has none") : "its properties: " + known));
				}
				return true;
			}

			bool ReadList(const nlohmann::json& value, const AnimationNodeListDescriptor& list, AnimationGraphList& out, const std::string& path)
			{
				if (!value.is_array())
					return Fail(path, fmt::format("list '{}' must be an array", list.Name));
				if (value.size() > list.MaxItems)
					return Fail(path, fmt::format("list '{}' has at most {} items", list.Name, list.MaxItems));
				for (size_t item = 0; item < value.size(); item++)
				{
					std::vector<PropertyValue> fields;
					std::vector<AnimationGraphList> nested;
					if (!ReadPropertyObject(value[item], list.Fields, {}, fields, nested, path, fmt::format("item {} of list '{}'", item, list.Name)))
						return false;
					out.Items.push_back(std::move(fields));
				}
				return true;
			}

			bool ReadProperties(const nlohmann::json& object, std::span<const AnimationNodePropertyDescriptor> descriptors, std::span<const AnimationNodeListDescriptor> lists,
				std::vector<PropertyValue>& out, std::vector<AnimationGraphList>& outLists, const std::string& path, std::string_view what)
			{
				static const nlohmann::json s_NoProperties = nlohmann::json::object();
				const nlohmann::json* properties = JsonUtils::Find(object, "Properties");
				return ReadPropertyObject(properties ? *properties : s_NoProperties, descriptors, lists, out, outLists, path, what);
			}

			// "DynamicInputs": a count (every input with the default properties) or an array of each input's properties.
			bool ReadDynamicInputs(const nlohmann::json& value, const AnimationDynamicPins& dynamic, AnimationGraphNode& node, const std::string& path)
			{
				const uint32_t maxInputs = AnimationNodeRegistry::c_MaxDynamicInputs;
				if (value.is_array())
				{
					if (value.size() > maxInputs)
						return Fail(path, fmt::format("\"DynamicInputs\" has at most {} inputs", maxInputs));
					node.DynamicInputs = static_cast<uint32_t>(value.size());
					node.DynamicInputProperties.clear();
					for (size_t index = 0; index < value.size(); index++)
					{
						std::vector<PropertyValue> values;
						std::vector<AnimationGraphList> lists;
						if (!ReadPropertyObject(value[index], dynamic.Properties, {}, values, lists, path, fmt::format("input '{}'", dynamic.GetPinName(static_cast<uint32_t>(index)))))
							return false;
						if (!dynamic.Properties.empty())
							node.DynamicInputProperties.push_back(std::move(values));
					}
					return true;
				}
				if (!value.is_number_integer() || value.get<int64_t>() < 0 || value.get<int64_t>() > static_cast<int64_t>(maxInputs))
					return Fail(path, fmt::format("\"DynamicInputs\" must be a whole number from 0 to {}, or an array of the inputs' properties", maxInputs));
				node.DynamicInputs = static_cast<uint32_t>(value.get<int64_t>());
				node.DynamicInputProperties.clear();
				if (!dynamic.Properties.empty())
				{
					std::vector<PropertyValue> defaults;
					for (const AnimationNodePropertyDescriptor& property : dynamic.Properties)
						defaults.push_back(property.Default);
					node.DynamicInputProperties.assign(node.DynamicInputs, defaults);
				}
				return true;
			}

			bool ReadGraph(const nlohmann::json& object, AnimationGraphRole role, int32_t machine, const std::string& prefix, uint32_t depth, uint32_t& outIndex)
			{
				const std::string path = prefix;
				if (!CheckMembers(object, { "Nodes", "Links", "Comments", "ResultPosition" }, path, "A graph"))
					return false;
				if (m_Data.Graphs.size() >= AnimationGraphData::c_MaxGraphs)
					return Fail(path, fmt::format("a document has at most {} graphs", AnimationGraphData::c_MaxGraphs));
				if (depth > AnimationGraphData::c_MaxDepth)
					return Fail(path, fmt::format("state machines nest at most {} deep", AnimationGraphData::c_MaxDepth));
				outIndex = static_cast<uint32_t>(m_Data.Graphs.size());
				m_Data.Graphs.emplace_back();
				m_Data.Graphs[outIndex].Role = role;
				m_Data.Graphs[outIndex].StateMachine = machine;
				glm::vec2 resultPosition(0.0f);
				if (!ReadVec2(object, "ResultPosition", resultPosition, Join(path, AnimationGraphData::c_ResultNode)))
					return false;
				m_Data.Graphs[outIndex].ResultPosition = resultPosition;

				if (const nlohmann::json* nodes = JsonUtils::Find(object, "Nodes"))
				{
					if (!nodes->is_array())
						return Fail(path, "\"Nodes\" must be an array");
					for (const nlohmann::json& node : *nodes)
					{
						if (!ReadNode(node, outIndex, path, depth))
							return false;
					}
				}
				if (const nlohmann::json* links = JsonUtils::Find(object, "Links"))
				{
					if (!links->is_array())
						return Fail(path, "\"Links\" must be an array");
					if (links->size() > AnimationGraphData::c_MaxLinks)
						return Fail(path, fmt::format("a graph has at most {} links", AnimationGraphData::c_MaxLinks));
					for (const nlohmann::json& item : *links)
					{
						if (!CheckMembers(item, { "From", "To", "Pin" }, path, "A link"))
							return false;
						AnimationGraphLink link;
						if (!ReadString(item, "From", true, link.From, path) || !ReadString(item, "To", true, link.To, path) || !ReadString(item, "Pin", true, link.Pin, path))
							return false;
						m_Data.Graphs[outIndex].Links.push_back(std::move(link));
					}
				}
				if (const nlohmann::json* comments = JsonUtils::Find(object, "Comments"))
				{
					if (!comments->is_array())
						return Fail(path, "\"Comments\" must be an array");
					if (comments->size() > AnimationGraphData::c_MaxComments)
						return Fail(path, fmt::format("a graph has at most {} comments", AnimationGraphData::c_MaxComments));
					for (const nlohmann::json& item : *comments)
					{
						if (!CheckMembers(item, { "Id", "Text", "Position", "Size" }, path, "A comment"))
							return false;
						AnimationGraphComment comment;
						if (!ReadString(item, "Id", true, comment.Id, path))
							return false;
						const std::string commentPath = Join(path, comment.Id);
						if (!ReadString(item, "Text", false, comment.Text, commentPath) || !ReadVec2(item, "Position", comment.Position, commentPath)
							|| !ReadVec2(item, "Size", comment.Size, commentPath))
							return false;
						m_Data.Graphs[outIndex].Comments.push_back(std::move(comment));
					}
				}
				return true;
			}

			bool ReadNode(const nlohmann::json& object, uint32_t graph, const std::string& prefix, uint32_t depth)
			{
				if (!CheckMembers(object, { "Id", "Type", "Name", "Position", "Properties", "DynamicInputs", "StateMachine" }, prefix, "A node"))
					return false;
				if (++m_NodeCount > AnimationGraphData::c_MaxNodes)
					return Fail(prefix, fmt::format("a document has at most {} nodes", AnimationGraphData::c_MaxNodes));
				AnimationGraphNode node;
				if (!ReadString(object, "Id", true, node.Id, prefix))
					return false;
				const std::string path = Join(prefix, node.Id);
				if (!ReadString(object, "Type", true, node.Type, path) || !ReadString(object, "Name", false, node.Name, path) || !ReadVec2(object, "Position", node.Position, path))
					return false;
				const AnimationNodeDescriptor* descriptor = m_Registry.Find(node.Type);
				if (!descriptor)
					return Fail(path, fmt::format("unknown node type '{}'", node.Type));
				if (!ReadProperties(object, descriptor->Properties, descriptor->Lists, node.Properties, node.Lists, path, fmt::format("A {} node", node.Type)))
					return false;
				const nlohmann::json* dynamic = JsonUtils::Find(object, "DynamicInputs");
				if (dynamic && !descriptor->DynamicInputs)
					return Fail(path, fmt::format("a {} node has no dynamic inputs", node.Type));
				if (descriptor->DynamicInputs)
				{
					const nlohmann::json initial = descriptor->DynamicInputs->GetInitialCount();
					if (!ReadDynamicInputs(dynamic ? *dynamic : initial, *descriptor->DynamicInputs, node, path))
						return false;
				}
				const nlohmann::json* machine = JsonUtils::Find(object, "StateMachine");
				if (descriptor->IsStateMachine && !machine)
					return Fail(path, fmt::format("a {} node needs a \"StateMachine\" object", node.Type));
				if (!descriptor->IsStateMachine && machine)
					return Fail(path, fmt::format("a {} node is no state machine", node.Type));
				if (machine && !ReadStateMachine(*machine, *descriptor, node, path, depth))
					return false;
				m_Data.Graphs[graph].Nodes.push_back(std::move(node));
				return true;
			}

			bool ReadStateMachine(const nlohmann::json& object, const AnimationNodeDescriptor& descriptor, AnimationGraphNode& node, const std::string& path, uint32_t depth)
			{
				if (!CheckMembers(object, { "EntryState", "States", "Transitions" }, path, "A state machine"))
					return false;
				const int32_t machineIndex = static_cast<int32_t>(m_Data.StateMachines.size());
				node.StateMachine = machineIndex;
				m_Data.StateMachines.emplace_back();
				m_Data.StateMachines[machineIndex].Node = node.Id;
				std::string entry;
				if (!ReadString(object, "EntryState", true, entry, path))
					return false;
				m_Data.StateMachines[machineIndex].EntryState = entry;

				const nlohmann::json* states = JsonUtils::Find(object, "States");
				if (!states || !states->is_array())
					return Fail(path, "a state machine needs a \"States\" array");
				if (states->size() > AnimationGraphData::c_MaxStates)
					return Fail(path, fmt::format("a state machine has at most {} states", AnimationGraphData::c_MaxStates));
				for (const nlohmann::json& item : *states)
				{
					if (!CheckMembers(item, { "Id", "Name", "Position", "Properties", "Graph" }, path, "A state"))
						return false;
					AnimationGraphState state;
					if (!ReadString(item, "Id", true, state.Id, path))
						return false;
					const std::string statePath = Join(path, state.Id);
					if (!ReadString(item, "Name", true, state.Name, statePath) || !ReadVec2(item, "Position", state.Position, statePath)
						|| !ReadProperties(item, descriptor.StateProperties, descriptor.StateLists, state.Properties, state.Lists, statePath, "A state"))
						return false;
					const nlohmann::json* graph = JsonUtils::Find(item, "Graph");
					if (!graph)
						return Fail(statePath, "a state needs a \"Graph\" object");
					if (!ReadGraph(*graph, AnimationGraphRole::State, machineIndex, statePath, depth + 1, state.Graph))
						return false;
					m_Data.StateMachines[machineIndex].States.push_back(std::move(state));
				}

				if (const nlohmann::json* transitions = JsonUtils::Find(object, "Transitions"))
				{
					if (!transitions->is_array())
						return Fail(path, "\"Transitions\" must be an array");
					if (transitions->size() > AnimationGraphData::c_MaxTransitions)
						return Fail(path, fmt::format("a state machine has at most {} transitions", AnimationGraphData::c_MaxTransitions));
					for (const nlohmann::json& item : *transitions)
					{
						if (!CheckMembers(item, { "Id", "From", "AnyState", "To", "Properties", "Graph" }, path, "A transition"))
							return false;
						AnimationGraphTransition transition;
						if (!ReadString(item, "Id", true, transition.Id, path))
							return false;
						const std::string transitionPath = Join(path, transition.Id);
						const nlohmann::json* anyState = JsonUtils::Find(item, "AnyState");
						if (anyState && !anyState->is_boolean())
							return Fail(transitionPath, "\"AnyState\" must be true or false");
						const bool fromAny = anyState && anyState->get<bool>();
						if (fromAny && JsonUtils::Find(item, "From"))
							return Fail(transitionPath, "a transition from any state has no \"From\"");
						if (!ReadString(item, "From", !fromAny, transition.From, transitionPath) || !ReadString(item, "To", true, transition.To, transitionPath)
							|| !ReadProperties(item, descriptor.TransitionProperties, descriptor.TransitionLists, transition.Properties, transition.Lists, transitionPath, "A transition"))
							return false;
						if (!fromAny && transition.From.empty())
							return Fail(transitionPath, "\"From\" names no state (a transition from any state sets \"AnyState\": true)");
						const nlohmann::json* graph = JsonUtils::Find(item, "Graph");
						if (!graph)
							return Fail(transitionPath, "a transition needs a \"Graph\" object");
						if (!ReadGraph(*graph, AnimationGraphRole::Transition, machineIndex, transitionPath, depth + 1, transition.Graph))
							return false;
						m_Data.StateMachines[machineIndex].Transitions.push_back(std::move(transition));
					}
				}
				return true;
			}
		private:
			const AnimationNodeRegistry& m_Registry;
			AnimationGraphData& m_Data;
			AnimationGraphProblem m_Problem;
			uint32_t m_NodeCount = 0;
		};

		// The rules between the parts of a document.
		class GraphValidator
		{
		public:
			GraphValidator(const AnimationNodeRegistry& registry, const AnimationGraphData& data)
				: m_Registry(registry), m_Data(data)
			{
			}

			bool Validate()
			{
				if (m_Data.Graphs.empty() || m_Data.Graphs.size() > AnimationGraphData::c_MaxGraphs)
					return Fail({}, fmt::format("a document has 1 to {} graphs", AnimationGraphData::c_MaxGraphs));
				if (m_Data.GetNodeCount() > AnimationGraphData::c_MaxNodes)
					return Fail({}, fmt::format("a document has at most {} nodes", AnimationGraphData::c_MaxNodes));
				if (!ValidateParameters() || !ValidateBoneMasks())
					return false;
				const AnimationFlowGraph& root = m_Data.Graphs[0];
				if (root.Role != AnimationGraphRole::Root || root.StateMachine != -1)
					return Fail({}, "the first graph must be the root graph");
				m_GraphSeen.assign(m_Data.Graphs.size(), 0);
				m_MachineSeen.assign(m_Data.StateMachines.size(), 0);
				if (!ValidateGraph(0, {}, GetRootResults(), 0))
					return false;
				for (size_t index = 0; index < m_GraphSeen.size(); index++)
				{
					if (!m_GraphSeen[index])
						return Fail({}, fmt::format("graph {} belongs to no state or transition", index));
				}
				for (size_t index = 0; index < m_MachineSeen.size(); index++)
				{
					if (!m_MachineSeen[index])
						return Fail({}, fmt::format("state machine {} belongs to no node", index));
				}
				return true;
			}

			const AnimationGraphProblem& GetProblem() const { return m_Problem; }
		private:
			bool Fail(std::string path, std::string message)
			{
				m_Problem = AnimationGraphProblem { std::move(path), std::move(message) };
				return false;
			}

			bool ClaimId(const std::string& id, const std::string& path, std::string_view what)
			{
				if (!IsValidId(id))
					return Fail(path, fmt::format("{} id '{}' must have 1 to {} letters, digits, '_' and '-'", what, id, AnimationGraphData::c_MaxIdLength));
				if (!m_Ids.insert(id).second)
					return Fail(path, fmt::format("the id '{}' is used twice in the document", id));
				return true;
			}

			bool ValidateParameters()
			{
				if (m_Data.Parameters.size() > AnimationGraphData::c_MaxParameters)
					return Fail("Parameters", fmt::format("a graph has at most {} parameters", AnimationGraphData::c_MaxParameters));
				std::unordered_set<std::string> names;
				for (size_t index = 0; index < m_Data.Parameters.size(); index++)
				{
					const AnimationGraphParameter& parameter = m_Data.Parameters[index];
					if (!IsValidName(parameter.Name))
						return Fail(fmt::format("Parameters/{}", index), fmt::format("a parameter needs a name of 1 to {} printable characters", AnimationGraphData::c_MaxNameLength));
					const std::string path = "Parameters/" + parameter.Name;
					if (!names.insert(parameter.Name).second)
						return Fail(path, "the parameter name is used twice");
					if (static_cast<uint32_t>(parameter.Type) > static_cast<uint32_t>(GraphParameterType::Target))
						return Fail(path, "the parameter has no valid type");
					if (static_cast<uint32_t>(parameter.Fill) > static_cast<uint32_t>(GraphParameterFill::Speed))
						return Fail(path, "the parameter has no valid \"Fill\"");
					if (parameter.Fill != GraphParameterFill::None && parameter.Type != GraphParameterType::Float)
						return Fail(path, "only a Float parameter fills itself with the character's motion");
					if (!std::isfinite(parameter.DefaultFloat) || !std::isfinite(parameter.DefaultVector.x) || !std::isfinite(parameter.DefaultVector.y)
						|| !std::isfinite(parameter.DefaultVector.z))
						return Fail(path, "the default must be finite");
					if (parameter.DefaultID.size() > AnimationGraphData::c_MaxNameLength || HasControlCharacters(parameter.DefaultID)
						|| parameter.Group.size() > AnimationGraphData::c_MaxNameLength || HasControlCharacters(parameter.Group))
						return Fail(path, fmt::format("the default id and the group have at most {} printable characters", AnimationGraphData::c_MaxNameLength));
				}
				return true;
			}

			bool ValidateBoneMasks()
			{
				if (m_Data.BoneMasks.size() > AnimationGraphData::c_MaxBoneMasks)
					return Fail("BoneMasks", fmt::format("a graph has at most {} bone masks", AnimationGraphData::c_MaxBoneMasks));
				std::unordered_set<std::string> names;
				for (size_t index = 0; index < m_Data.BoneMasks.size(); index++)
				{
					const AnimationGraphBoneMask& mask = m_Data.BoneMasks[index];
					if (!IsValidName(mask.Name))
						return Fail(fmt::format("BoneMasks/{}", index), fmt::format("a bone mask needs a name of 1 to {} printable characters", AnimationGraphData::c_MaxNameLength));
					const std::string path = "BoneMasks/" + mask.Name;
					if (!names.insert(mask.Name).second)
						return Fail(path, "the bone mask name is used twice");
					if (!(mask.DefaultWeight >= 0.0f && mask.DefaultWeight <= 1.0f))
						return Fail(path, "the default weight must be between 0 and 1");
					if (mask.Weights.size() > AnimationGraphData::c_MaxBoneMaskWeights)
						return Fail(path, fmt::format("a bone mask has at most {} weights", AnimationGraphData::c_MaxBoneMaskWeights));
					std::unordered_set<std::string> joints;
					for (const AnimationGraphBoneMaskWeight& weight : mask.Weights)
					{
						if (!IsValidName(weight.Joint))
							return Fail(path, "every weight names a joint");
						if (!joints.insert(weight.Joint).second)
							return Fail(path, fmt::format("joint '{}' is weighted twice", weight.Joint));
						if (!((weight.Weight >= 0.0f && weight.Weight <= 1.0f) || weight.Weight == AnimationGraphBoneMaskWeight::c_Feather))
							return Fail(path, fmt::format("joint '{}' needs a weight between 0 and 1, or -1 to feather", weight.Joint));
					}
				}
				return true;
			}

			bool ValidateProperties(std::span<const AnimationNodePropertyDescriptor> descriptors, const std::vector<PropertyValue>& values, const std::string& path)
			{
				if (values.size() != descriptors.size())
					return Fail(path, fmt::format("has {} property values for {} properties", values.size(), descriptors.size()));
				for (size_t index = 0; index < descriptors.size(); index++)
				{
					const AnimationNodePropertyDescriptor& descriptor = descriptors[index];
					std::string error;
					if (!CheckAnimationPropertyValue(descriptor, values[index], error))
						return Fail(path, fmt::format("property '{}' {}", descriptor.Info.Name, error));
					if (descriptor.Role == AnimationPropertyRole::Value || descriptor.Role == AnimationPropertyRole::EventID)
						continue;
					const std::string& name = std::get<std::string>(values[index]);
					if (name.empty())
					{
						if (!descriptor.AllowEmpty)
							return Fail(path, fmt::format("property '{}' must name a {}", descriptor.Info.Name,
								descriptor.Role == AnimationPropertyRole::Parameter ? "parameter" : descriptor.Role == AnimationPropertyRole::BoneMask ? "bone mask" : "joint"));
						continue;
					}
					if (descriptor.Role == AnimationPropertyRole::Parameter)
					{
						const int32_t parameter = m_Data.FindParameter(name);
						if (parameter < 0)
							return Fail(path, fmt::format("property '{}' names the parameter '{}', which the graph does not have", descriptor.Info.Name, name));
						const GraphParameterType type = m_Data.Parameters[static_cast<size_t>(parameter)].Type;
						if ((descriptor.ParameterTypes & GraphParameterTypeBit(type)) == 0)
							return Fail(path, fmt::format("property '{}' names '{}', a {} parameter, which it does not take", descriptor.Info.Name, name, GraphParameterTypeToString(type)));
					}
					else if (descriptor.Role == AnimationPropertyRole::BoneMask && m_Data.FindBoneMask(name) < 0)
					{
						return Fail(path, fmt::format("property '{}' names the bone mask '{}', which the graph does not have", descriptor.Info.Name, name));
					}
				}
				return true;
			}

			bool ValidateLists(std::span<const AnimationNodeListDescriptor> descriptors, const std::vector<AnimationGraphList>& lists, const std::string& path)
			{
				if (lists.size() != descriptors.size())
					return Fail(path, fmt::format("has {} lists for {} list properties", lists.size(), descriptors.size()));
				for (size_t index = 0; index < descriptors.size(); index++)
				{
					const AnimationNodeListDescriptor& descriptor = descriptors[index];
					if (lists[index].Items.size() > descriptor.MaxItems)
						return Fail(path, fmt::format("list '{}' has at most {} items", descriptor.Name, descriptor.MaxItems));
					for (size_t item = 0; item < lists[index].Items.size(); item++)
					{
						if (!ValidateProperties(descriptor.Fields, lists[index].Items[item], Join(path, fmt::format("{}/{}", descriptor.Name, item))))
							return false;
					}
				}
				return true;
			}

			bool ValidateGraph(uint32_t graphIndex, const std::string& prefix, std::span<const AnimationPinDescriptor> results, uint32_t depth)
			{
				if (depth > AnimationGraphData::c_MaxDepth)
					return Fail(prefix, fmt::format("state machines nest at most {} deep", AnimationGraphData::c_MaxDepth));
				if (m_GraphSeen[graphIndex])
					return Fail(prefix, fmt::format("graph {} belongs to two states or transitions", graphIndex));
				m_GraphSeen[graphIndex] = 1;
				const AnimationFlowGraph& graph = m_Data.Graphs[graphIndex];
				if (graph.Links.size() > AnimationGraphData::c_MaxLinks)
					return Fail(prefix, fmt::format("a graph has at most {} links", AnimationGraphData::c_MaxLinks));
				if (graph.Comments.size() > AnimationGraphData::c_MaxComments)
					return Fail(prefix, fmt::format("a graph has at most {} comments", AnimationGraphData::c_MaxComments));
				if (!IsFinitePosition(graph.ResultPosition))
					return Fail(Join(prefix, AnimationGraphData::c_ResultNode), "the position must be finite");

				std::unordered_map<std::string_view, uint32_t> nodes;
				std::vector<const AnimationNodeDescriptor*> descriptors(graph.Nodes.size(), nullptr);
				for (uint32_t index = 0; index < graph.Nodes.size(); index++)
				{
					const AnimationGraphNode& node = graph.Nodes[index];
					const std::string path = Join(prefix, node.Id);
					if (!ClaimId(node.Id, path, "the node"))
						return false;
					nodes.emplace(node.Id, index);
					if (node.Name.size() > AnimationGraphData::c_MaxNameLength || HasControlCharacters(node.Name))
						return Fail(path, fmt::format("the name has at most {} printable characters", AnimationGraphData::c_MaxNameLength));
					if (!IsFinitePosition(node.Position))
						return Fail(path, "the position must be finite");
					const AnimationNodeDescriptor* descriptor = m_Registry.Find(node.Type);
					if (!descriptor)
						return Fail(path, fmt::format("unknown node type '{}'", node.Type));
					descriptors[index] = descriptor;
					if (!ValidateProperties(descriptor->Properties, node.Properties, path) || !ValidateLists(descriptor->Lists, node.Lists, path))
						return false;
					if (descriptor->DynamicInputs)
					{
						const AnimationDynamicPins& dynamic = *descriptor->DynamicInputs;
						if (node.DynamicInputs < dynamic.Min || node.DynamicInputs > dynamic.Max)
							return Fail(path, fmt::format("a {} node has {} to {} '{}' inputs, not {}", node.Type, dynamic.Min, dynamic.Max, dynamic.Prefix, node.DynamicInputs));
						const size_t rows = dynamic.Properties.empty() ? 0 : node.DynamicInputs;
						if (node.DynamicInputProperties.size() != rows)
							return Fail(path, fmt::format("has properties for {} '{}' inputs, not {}", node.DynamicInputProperties.size(), dynamic.Prefix, rows));
						for (uint32_t pin = 0; pin < node.DynamicInputProperties.size(); pin++)
						{
							if (!ValidateProperties(dynamic.Properties, node.DynamicInputProperties[pin], Join(path, dynamic.GetPinName(pin))))
								return false;
						}
					}
					else if (node.DynamicInputs != 0 || !node.DynamicInputProperties.empty())
					{
						return Fail(path, fmt::format("a {} node has no dynamic inputs", node.Type));
					}
					if (descriptor->IsStateMachine)
					{
						if (node.StateMachine < 0 || static_cast<size_t>(node.StateMachine) >= m_Data.StateMachines.size())
							return Fail(path, fmt::format("a {} node needs its state machine", node.Type));
						if (!ValidateStateMachine(static_cast<uint32_t>(node.StateMachine), node, *descriptor, path, depth))
							return false;
					}
					else if (node.StateMachine != -1)
					{
						return Fail(path, fmt::format("a {} node is no state machine", node.Type));
					}
				}

				for (const AnimationGraphComment& comment : graph.Comments)
				{
					const std::string path = Join(prefix, comment.Id);
					if (!ClaimId(comment.Id, path, "the comment"))
						return false;
					if (comment.Text.size() > AnimationGraphData::c_MaxCommentLength)
						return Fail(path, fmt::format("a comment has at most {} bytes", AnimationGraphData::c_MaxCommentLength));
					if (!IsFinitePosition(comment.Position) || !IsFinitePosition(comment.Size) || comment.Size.x < 0.0f || comment.Size.y < 0.0f)
						return Fail(path, "the position and size must be finite (and the size not negative)");
				}

				// Links: from a node of this graph, to a pin of a node of this graph or to a result, of the pin's type; one per
				// input; a pose or layer feeds one input only (pose nodes keep time: two parents would update them twice).
				std::unordered_set<std::string> linkedInputs;
				std::unordered_set<std::string_view> linkedPoses;
				std::vector<std::vector<uint32_t>> consumers(graph.Nodes.size());
				std::vector<uint32_t> incoming(graph.Nodes.size(), 0);
				for (const AnimationGraphLink& link : graph.Links)
				{
					const bool toResult = link.To == AnimationGraphData::c_ResultNode;
					const std::string path = Join(prefix, link.To.empty() ? std::string_view("(no node)") : std::string_view(link.To));
					const auto from = nodes.find(link.From);
					if (from == nodes.end())
						return Fail(path, fmt::format("a link to pin '{}' comes from '{}', which is no node of this graph", link.Pin, link.From));
					const GraphValueType outputType = descriptors[from->second]->Output;
					GraphValueType pinType = GraphValueType::Unknown;
					uint32_t toIndex = 0;
					if (toResult)
					{
						const auto result = std::find_if(results.begin(), results.end(), [&link](const AnimationPinDescriptor& pin) { return pin.Name == link.Pin; });
						if (result == results.end())
							return Fail(path, fmt::format("the graph has no result '{}'", link.Pin));
						pinType = result->Type;
					}
					else
					{
						const auto to = nodes.find(link.To);
						if (to == nodes.end())
							return Fail(path, fmt::format("a link from '{}' goes to '{}', which is no node of this graph", link.From, link.To));
						toIndex = to->second;
						const std::optional<AnimationNodeDescriptor::ResolvedPin> pin = descriptors[toIndex]->FindInput(link.Pin, graph.Nodes[toIndex].DynamicInputs);
						if (!pin)
							return Fail(path, fmt::format("a {} node has no input '{}'", graph.Nodes[toIndex].Type, link.Pin));
						pinType = pin->Type;
					}
					if (pinType != outputType)
						return Fail(path, fmt::format("'{}' takes a {}, but '{}' gives a {}", link.Pin, GraphValueTypeToString(pinType), link.From, GraphValueTypeToString(outputType)));
					if (!linkedInputs.insert(link.To + '\n' + link.Pin).second)
						return Fail(path, fmt::format("'{}' has two links", link.Pin));
					if ((outputType == GraphValueType::Pose || outputType == GraphValueType::Layer) && !linkedPoses.insert(link.From).second)
						return Fail(Join(prefix, link.From), fmt::format("a {} feeds one input only", outputType == GraphValueType::Pose ? "pose" : "layer"));
					if (!toResult)
					{
						consumers[from->second].push_back(toIndex);
						incoming[toIndex]++;
					}
				}

				// No cycles: every node can be ordered after the nodes it reads.
				std::vector<uint32_t> ready;
				for (uint32_t index = 0; index < graph.Nodes.size(); index++)
				{
					if (incoming[index] == 0)
						ready.push_back(index);
				}
				uint32_t ordered = 0;
				while (!ready.empty())
				{
					const uint32_t node = ready.back();
					ready.pop_back();
					ordered++;
					for (uint32_t consumer : consumers[node])
					{
						if (--incoming[consumer] == 0)
							ready.push_back(consumer);
					}
				}
				if (ordered != graph.Nodes.size())
				{
					for (uint32_t index = 0; index < graph.Nodes.size(); index++)
					{
						if (incoming[index] > 0)
							return Fail(Join(prefix, graph.Nodes[index].Id), "the node is part of a cycle of links");
					}
				}
				return true;
			}

			bool ValidateStateMachine(uint32_t machineIndex, const AnimationGraphNode& node, const AnimationNodeDescriptor& descriptor, const std::string& path, uint32_t depth)
			{
				if (m_MachineSeen[machineIndex])
					return Fail(path, fmt::format("state machine {} belongs to two nodes", machineIndex));
				m_MachineSeen[machineIndex] = 1;
				const AnimationStateMachine& machine = m_Data.StateMachines[machineIndex];
				if (machine.Node != node.Id)
					return Fail(path, fmt::format("the state machine names '{}' as its node", machine.Node));
				if (machine.States.empty() || machine.States.size() > AnimationGraphData::c_MaxStates)
					return Fail(path, fmt::format("a state machine has 1 to {} states", AnimationGraphData::c_MaxStates));
				if (machine.Transitions.size() > AnimationGraphData::c_MaxTransitions)
					return Fail(path, fmt::format("a state machine has at most {} transitions", AnimationGraphData::c_MaxTransitions));

				std::unordered_set<std::string_view> stateIds;
				std::unordered_set<std::string_view> stateNames;
				for (const AnimationGraphState& state : machine.States)
				{
					const std::string statePath = Join(path, state.Id);
					if (!ClaimId(state.Id, statePath, "the state"))
						return false;
					stateIds.insert(state.Id);
					if (!IsValidName(state.Name))
						return Fail(statePath, fmt::format("a state needs a name of 1 to {} printable characters", AnimationGraphData::c_MaxNameLength));
					if (!stateNames.insert(state.Name).second)
						return Fail(statePath, fmt::format("the state name '{}' is used twice in the machine", state.Name));
					if (!IsFinitePosition(state.Position))
						return Fail(statePath, "the position must be finite");
					if (!ValidateProperties(descriptor.StateProperties, state.Properties, statePath) || !ValidateLists(descriptor.StateLists, state.Lists, statePath))
						return false;
					if (!ValidateChildGraph(state.Graph, AnimationGraphRole::State, machineIndex, statePath))
						return false;
					if (!ValidateGraph(state.Graph, statePath, descriptor.StateResults, depth + 1))
						return false;
				}
				if (!stateIds.contains(machine.EntryState))
					return Fail(path, fmt::format("the entry state '{}' is no state of the machine", machine.EntryState));

				for (const AnimationGraphTransition& transition : machine.Transitions)
				{
					const std::string transitionPath = Join(path, transition.Id);
					if (!ClaimId(transition.Id, transitionPath, "the transition"))
						return false;
					if (!transition.From.empty() && !stateIds.contains(transition.From))
						return Fail(transitionPath, fmt::format("the transition leaves '{}', which is no state of the machine", transition.From));
					if (!stateIds.contains(transition.To))
						return Fail(transitionPath, fmt::format("the transition goes to '{}', which is no state of the machine", transition.To));
					if (!ValidateProperties(descriptor.TransitionProperties, transition.Properties, transitionPath) || !ValidateLists(descriptor.TransitionLists, transition.Lists, transitionPath))
						return false;
					if (!ValidateChildGraph(transition.Graph, AnimationGraphRole::Transition, machineIndex, transitionPath))
						return false;
					if (!ValidateGraph(transition.Graph, transitionPath, descriptor.TransitionResults, depth + 1))
						return false;
				}
				return true;
			}

			bool ValidateChildGraph(uint32_t graph, AnimationGraphRole role, uint32_t machine, const std::string& path)
			{
				if (graph == 0 || graph >= m_Data.Graphs.size())
					return Fail(path, fmt::format("graph {} does not exist", graph));
				const AnimationFlowGraph& child = m_Data.Graphs[graph];
				if (child.Role != role || child.StateMachine != static_cast<int32_t>(machine))
					return Fail(path, fmt::format("graph {} is not this {}'s", graph, role == AnimationGraphRole::State ? "state" : "transition"));
				return true;
			}
		private:
			const AnimationNodeRegistry& m_Registry;
			const AnimationGraphData& m_Data;
			AnimationGraphProblem m_Problem;
			std::unordered_set<std::string> m_Ids;
			std::vector<uint8_t> m_GraphSeen;
			std::vector<uint8_t> m_MachineSeen;
		};

		nlohmann::json PropertiesToJson(std::span<const AnimationNodePropertyDescriptor> descriptors, const std::vector<PropertyValue>& values,
			std::span<const AnimationNodeListDescriptor> lists = {}, std::span<const AnimationGraphList> listValues = {})
		{
			nlohmann::json properties = nlohmann::json::object();
			for (size_t index = 0; index < descriptors.size() && index < values.size(); index++)
				properties[descriptors[index].Info.Name] = PropertyValueToJson(descriptors[index].Info, values[index]);
			for (size_t index = 0; index < lists.size(); index++)
			{
				nlohmann::json items = nlohmann::json::array();
				if (index < listValues.size())
				{
					for (const std::vector<PropertyValue>& item : listValues[index].Items)
						items.push_back(PropertiesToJson(lists[index].Fields, item));
				}
				properties[lists[index].Name] = std::move(items);
			}
			return properties;
		}

		class GraphWriter
		{
		public:
			GraphWriter(const AnimationNodeRegistry& registry, const AnimationGraphData& data)
				: m_Registry(registry), m_Data(data)
			{
			}

			nlohmann::json WriteGraph(uint32_t graphIndex, uint32_t depth) const
			{
				nlohmann::json nodes = nlohmann::json::array();
				nlohmann::json links = nlohmann::json::array();
				nlohmann::json comments = nlohmann::json::array();
				if (graphIndex >= m_Data.Graphs.size() || depth > AnimationGraphData::c_MaxDepth)
					return { { "Nodes", std::move(nodes) }, { "Links", std::move(links) }, { "Comments", std::move(comments) }, { "ResultPosition", Vec2ToJson(glm::vec2(0.0f)) } };
				const AnimationFlowGraph& graph = m_Data.Graphs[graphIndex];
				for (const AnimationGraphNode& node : graph.Nodes)
					nodes.push_back(WriteNode(node, depth));
				for (const AnimationGraphLink& link : graph.Links)
					links.push_back({ { "From", link.From }, { "To", link.To }, { "Pin", link.Pin } });
				for (const AnimationGraphComment& comment : graph.Comments)
					comments.push_back({ { "Id", comment.Id }, { "Text", comment.Text }, { "Position", Vec2ToJson(comment.Position) }, { "Size", Vec2ToJson(comment.Size) } });
				return { { "Nodes", std::move(nodes) }, { "Links", std::move(links) }, { "Comments", std::move(comments) }, { "ResultPosition", Vec2ToJson(graph.ResultPosition) } };
			}
		private:
			nlohmann::json WriteNode(const AnimationGraphNode& node, uint32_t depth) const
			{
				nlohmann::json json = { { "Id", node.Id }, { "Type", node.Type }, { "Name", node.Name }, { "Position", Vec2ToJson(node.Position) } };
				const AnimationNodeDescriptor* descriptor = m_Registry.Find(node.Type);
				if (!descriptor)
					return json;
				json["Properties"] = PropertiesToJson(descriptor->Properties, node.Properties, descriptor->Lists, node.Lists);
				if (descriptor->DynamicInputs && descriptor->DynamicInputs->Properties.empty())
				{
					json["DynamicInputs"] = node.DynamicInputs;
				}
				else if (descriptor->DynamicInputs)
				{
					// Inputs with properties of their own are written one object each.
					nlohmann::json inputs = nlohmann::json::array();
					for (const std::vector<PropertyValue>& values : node.DynamicInputProperties)
						inputs.push_back(PropertiesToJson(descriptor->DynamicInputs->Properties, values));
					json["DynamicInputs"] = std::move(inputs);
				}
				if (descriptor->IsStateMachine && node.StateMachine >= 0 && static_cast<size_t>(node.StateMachine) < m_Data.StateMachines.size())
				{
					const AnimationStateMachine& machine = m_Data.StateMachines[static_cast<size_t>(node.StateMachine)];
					nlohmann::json states = nlohmann::json::array();
					for (const AnimationGraphState& state : machine.States)
					{
						states.push_back({ { "Id", state.Id }, { "Name", state.Name }, { "Position", Vec2ToJson(state.Position) },
							{ "Properties", PropertiesToJson(descriptor->StateProperties, state.Properties, descriptor->StateLists, state.Lists) }, { "Graph", WriteGraph(state.Graph, depth + 1) } });
					}
					nlohmann::json transitions = nlohmann::json::array();
					for (const AnimationGraphTransition& transition : machine.Transitions)
					{
						nlohmann::json item = { { "Id", transition.Id }, { "To", transition.To },
							{ "Properties", PropertiesToJson(descriptor->TransitionProperties, transition.Properties, descriptor->TransitionLists, transition.Lists) }, { "Graph", WriteGraph(transition.Graph, depth + 1) } };
						if (transition.From.empty())
							item["AnyState"] = true;
						else
							item["From"] = transition.From;
						transitions.push_back(std::move(item));
					}
					json["StateMachine"] = { { "EntryState", machine.EntryState }, { "States", std::move(states) }, { "Transitions", std::move(transitions) } };
				}
				return json;
			}
		private:
			const AnimationNodeRegistry& m_Registry;
			const AnimationGraphData& m_Data;
		};

	}

	std::optional<AnimationGraphData> AnimationGraphData::FromJson(const nlohmann::json& content, const AnimationNodeRegistry& registry, AnimationGraphProblem* outProblem)
	{
		AnimationGraphData data;
		GraphReader reader(registry, data);
		if (!reader.Read(content))
		{
			if (outProblem)
				*outProblem = reader.GetProblem();
			return std::nullopt;
		}
		if (!data.Validate(registry, outProblem))
			return std::nullopt;
		return data;
	}

	nlohmann::json AnimationGraphData::ToJson(const AnimationNodeRegistry& registry) const
	{
		nlohmann::json parameters = nlohmann::json::array();
		for (const AnimationGraphParameter& parameter : Parameters)
		{
			nlohmann::json item = { { "Name", parameter.Name }, { "Type", GraphParameterTypeToString(parameter.Type) }, { "Group", parameter.Group } };
			switch (parameter.Type)
			{
				case GraphParameterType::Float: item["Default"] = FloatToJson(parameter.DefaultFloat); break;
				case GraphParameterType::Bool: item["Default"] = parameter.DefaultBool; break;
				case GraphParameterType::ID: item["Default"] = parameter.DefaultID; break;
				case GraphParameterType::Vector:
					item["Default"] = nlohmann::json::array({ FloatToJson(parameter.DefaultVector.x), FloatToJson(parameter.DefaultVector.y), FloatToJson(parameter.DefaultVector.z) });
					break;
				case GraphParameterType::Trigger:
				case GraphParameterType::Target: break;
			}
			// Only where it is set: documents without it stay as they were.
			if (parameter.Fill != GraphParameterFill::None)
				item["Fill"] = GraphParameterFillToString(parameter.Fill);
			parameters.push_back(std::move(item));
		}
		nlohmann::json masks = nlohmann::json::array();
		for (const AnimationGraphBoneMask& mask : BoneMasks)
		{
			nlohmann::json weights = nlohmann::json::array();
			for (const AnimationGraphBoneMaskWeight& weight : mask.Weights)
				weights.push_back({ { "Joint", weight.Joint }, { "Weight", FloatToJson(weight.Weight) } });
			masks.push_back({ { "Name", mask.Name }, { "Default", FloatToJson(mask.DefaultWeight) }, { "Weights", std::move(weights) } });
		}
		const GraphWriter writer(registry, *this);
		return { { "Parameters", std::move(parameters) }, { "BoneMasks", std::move(masks) }, { "Graph", writer.WriteGraph(0, 0) } };
	}

	bool AnimationGraphData::Validate(const AnimationNodeRegistry& registry, AnimationGraphProblem* outProblem) const
	{
		GraphValidator validator(registry, *this);
		if (validator.Validate())
			return true;
		if (outProblem)
			*outProblem = validator.GetProblem();
		return false;
	}

	std::optional<AnimationGraphNode> AnimationGraphData::MakeNode(const AnimationNodeRegistry& registry, std::string id, std::string_view type)
	{
		const AnimationNodeDescriptor* descriptor = registry.Find(type);
		if (!descriptor)
			return std::nullopt;
		AnimationGraphNode node;
		node.Id = std::move(id);
		node.Type = descriptor->Name;
		for (const AnimationNodePropertyDescriptor& property : descriptor->Properties)
			node.Properties.push_back(property.Default);
		node.Lists.assign(descriptor->Lists.size(), AnimationGraphList());
		if (descriptor->DynamicInputs)
			SetDynamicInputCount(registry, node, descriptor->DynamicInputs->GetInitialCount());
		return node;
	}

	bool AnimationGraphData::SetDynamicInputCount(const AnimationNodeRegistry& registry, AnimationGraphNode& node, uint32_t count)
	{
		const AnimationNodeDescriptor* descriptor = registry.Find(node.Type);
		if (!descriptor || !descriptor->DynamicInputs || count < descriptor->DynamicInputs->Min || count > descriptor->DynamicInputs->Max)
			return false;
		const AnimationDynamicPins& dynamic = *descriptor->DynamicInputs;
		node.DynamicInputs = count;
		if (dynamic.Properties.empty())
		{
			node.DynamicInputProperties.clear();
			return true;
		}
		std::vector<PropertyValue> defaults;
		for (const AnimationNodePropertyDescriptor& property : dynamic.Properties)
			defaults.push_back(property.Default);
		node.DynamicInputProperties.resize(count, defaults);
		return true;
	}

	bool AnimationGraphData::MakeStateDefaults(const AnimationNodeDescriptor& machine, AnimationGraphState& state)
	{
		if (!machine.IsStateMachine)
			return false;
		state.Properties.clear();
		for (const AnimationNodePropertyDescriptor& property : machine.StateProperties)
			state.Properties.push_back(property.Default);
		state.Lists.assign(machine.StateLists.size(), AnimationGraphList());
		return true;
	}

	bool AnimationGraphData::MakeTransitionDefaults(const AnimationNodeDescriptor& machine, AnimationGraphTransition& transition)
	{
		if (!machine.IsStateMachine)
			return false;
		transition.Properties.clear();
		for (const AnimationNodePropertyDescriptor& property : machine.TransitionProperties)
			transition.Properties.push_back(property.Default);
		transition.Lists.assign(machine.TransitionLists.size(), AnimationGraphList());
		return true;
	}

	const AnimationGraphNode* AnimationGraphData::FindNode(std::string_view id, uint32_t* outGraph) const
	{
		for (uint32_t graph = 0; graph < Graphs.size(); graph++)
		{
			for (const AnimationGraphNode& node : Graphs[graph].Nodes)
			{
				if (node.Id == id)
				{
					if (outGraph)
						*outGraph = graph;
					return &node;
				}
			}
		}
		return nullptr;
	}

	int32_t AnimationGraphData::FindParameter(std::string_view name) const
	{
		for (size_t index = 0; index < Parameters.size(); index++)
		{
			if (Parameters[index].Name == name)
				return static_cast<int32_t>(index);
		}
		return -1;
	}

	int32_t AnimationGraphData::FindBoneMask(std::string_view name) const
	{
		for (size_t index = 0; index < BoneMasks.size(); index++)
		{
			if (BoneMasks[index].Name == name)
				return static_cast<int32_t>(index);
		}
		return -1;
	}

	std::vector<AssetHandle> AnimationGraphData::CollectReferences(const AnimationNodeRegistry& registry) const
	{
		std::vector<AssetHandle> references;
		auto add = [&references](std::span<const AnimationNodePropertyDescriptor> descriptors, const std::vector<PropertyValue>& values)
		{
			for (size_t index = 0; index < descriptors.size() && index < values.size(); index++)
			{
				if (descriptors[index].Info.Type != PropertyType::Asset)
					continue;
				const UUID* handle = std::get_if<UUID>(&values[index]);
				if (handle && handle->IsValid() && std::find(references.begin(), references.end(), *handle) == references.end())
					references.push_back(*handle);
			}
		};
		auto addLists = [&add](std::span<const AnimationNodeListDescriptor> descriptors, const std::vector<AnimationGraphList>& lists)
		{
			for (size_t index = 0; index < descriptors.size() && index < lists.size(); index++)
			{
				for (const std::vector<PropertyValue>& item : lists[index].Items)
					add(descriptors[index].Fields, item);
			}
		};
		for (const AnimationFlowGraph& graph : Graphs)
		{
			for (const AnimationGraphNode& node : graph.Nodes)
			{
				const AnimationNodeDescriptor* descriptor = registry.Find(node.Type);
				if (!descriptor)
					continue;
				add(descriptor->Properties, node.Properties);
				addLists(descriptor->Lists, node.Lists);
				if (descriptor->DynamicInputs)
				{
					for (const std::vector<PropertyValue>& values : node.DynamicInputProperties)
						add(descriptor->DynamicInputs->Properties, values);
				}
			}
		}
		for (uint32_t machine = 0; machine < StateMachines.size(); machine++)
		{
			const AnimationNodeDescriptor* descriptor = FindMachineDescriptor(*this, registry, machine);
			if (!descriptor)
				continue;
			for (const AnimationGraphState& state : StateMachines[machine].States)
			{
				add(descriptor->StateProperties, state.Properties);
				addLists(descriptor->StateLists, state.Lists);
			}
			for (const AnimationGraphTransition& transition : StateMachines[machine].Transitions)
			{
				add(descriptor->TransitionProperties, transition.Properties);
				addLists(descriptor->TransitionLists, transition.Lists);
			}
		}
		return references;
	}

	uint64_t AnimationGraphData::GetMemoryUsage() const
	{
		uint64_t bytes = sizeof(AnimationGraphData) + Parameters.size() * sizeof(AnimationGraphParameter) + BoneMasks.size() * sizeof(AnimationGraphBoneMask);
		for (const AnimationGraphBoneMask& mask : BoneMasks)
			bytes += mask.Weights.size() * sizeof(AnimationGraphBoneMaskWeight);
		for (const AnimationFlowGraph& graph : Graphs)
		{
			bytes += sizeof(AnimationFlowGraph) + graph.Links.size() * sizeof(AnimationGraphLink) + graph.Comments.size() * sizeof(AnimationGraphComment);
			for (const AnimationGraphNode& node : graph.Nodes)
				bytes += sizeof(AnimationGraphNode) + node.Properties.size() * sizeof(PropertyValue);
		}
		for (const AnimationStateMachine& machine : StateMachines)
			bytes += sizeof(AnimationStateMachine) + machine.States.size() * sizeof(AnimationGraphState) + machine.Transitions.size() * sizeof(AnimationGraphTransition);
		return bytes;
	}

	uint32_t AnimationGraphData::GetNodeCount() const
	{
		uint32_t count = 0;
		for (const AnimationFlowGraph& graph : Graphs)
			count += static_cast<uint32_t>(graph.Nodes.size());
		return count;
	}

}
