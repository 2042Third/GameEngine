// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_Definition.h,
// Code/EngineTools/Animation/ToolsGraph/Animation_ToolsGraph_Compilation.h
#include "stpch.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"

#include "Strata/Animation/Graph/PoseTask.h"

#include <algorithm>
#include <unordered_map>

namespace Strata
{

	namespace
	{

		// The node block of an instance stays far below this; a document that needs more is refused.
		constexpr uint64_t c_MaxInstanceSize = uint64_t(1) << 28;

		std::string Join(std::string_view prefix, std::string_view id)
		{
			if (prefix.empty())
				return std::string(id);
			return std::string(prefix) + "/" + std::string(id);
		}

		std::string LinkKey(std::string_view node, std::string_view pin)
		{
			std::string key(node);
			key += '\n';
			key += pin;
			return key;
		}

		std::vector<int32_t> ResolveReferences(const AnimationGraphData& data, std::span<const AnimationNodePropertyDescriptor> descriptors, const std::vector<PropertyValue>& values)
		{
			std::vector<int32_t> references(values.size(), -1);
			for (size_t index = 0; index < descriptors.size() && index < values.size(); index++)
			{
				const std::string* name = std::get_if<std::string>(&values[index]);
				if (!name || name->empty())
					continue;
				if (descriptors[index].Role == AnimationPropertyRole::Parameter)
					references[index] = data.FindParameter(*name);
				else if (descriptors[index].Role == AnimationPropertyRole::BoneMask)
					references[index] = data.FindBoneMask(*name);
			}
			return references;
		}

	}

	// Lays the nodes the root graph's result reaches out in dependency order (inputs and the results of a state machine's
	// graphs before the node), as Esoterica's GraphCompilationContext::GetDefinition does, without recursion: documents are
	// untrusted, and a long chain of nodes must not exhaust the stack.
	class AnimationGraphCompiler
	{
	public:
		AnimationGraphCompiler(const AnimationGraphData& data, const AnimationNodeRegistry& registry, AnimationGraphDefinition& definition)
			: m_Data(data), m_Registry(registry), m_Definition(definition)
		{
		}

		bool Compile()
		{
			IndexGraphs();
			for (const AnimationGraphParameter& parameter : m_Data.Parameters)
			{
				AnimationParameterDefinition compiled;
				compiled.Name = parameter.Name;
				compiled.ID = MakeAnimationID(parameter.Name);
				compiled.Type = parameter.Type;
				compiled.Default.Float = parameter.DefaultFloat;
				compiled.Default.Bool = parameter.Type == GraphParameterType::Bool && parameter.DefaultBool;
				compiled.Default.ID = MakeAnimationID(parameter.DefaultID);
				compiled.Default.Vector = parameter.DefaultVector;
				m_Definition.m_Parameters.push_back(std::move(compiled));
			}

			const auto root = m_Graphs[0].Sources.find(LinkKey(AnimationGraphData::c_ResultNode, AnimationGraphData::c_RootResult));
			if (root == m_Graphs[0].Sources.end())
				return Fail(std::string(AnimationGraphData::c_ResultNode), fmt::format("the graph's {} result is not connected", AnimationGraphData::c_RootResult));
			if (!CompileFrom(0, root->second))
				return false;
			m_Definition.m_RootNode = m_Graphs[0].Compiled[root->second];

			uint64_t offset = 0;
			uint32_t alignment = 1;
			uint32_t tasks = 0;
			uint32_t poses = 0;
			for (AnimationNodeDefinition& node : m_Definition.m_Nodes)
			{
				const uint32_t nodeAlignment = node.Descriptor->InstanceAlignment;
				offset = (offset + nodeAlignment - 1) / nodeAlignment * nodeAlignment;
				node.InstanceOffset = static_cast<uint32_t>(offset);
				offset += node.Descriptor->InstanceSize;
				if (offset > c_MaxInstanceSize)
					return Fail(node.Path, "the graph's nodes need too much memory");
				alignment = std::max(alignment, nodeAlignment);
				tasks += node.Descriptor->MaxTasksPerUpdate;
				if (node.Descriptor->Output == GraphValueType::Pose)
					poses++;
				if (node.Descriptor->Persistent)
					m_Definition.m_PersistentNodes.push_back(node.Index);
			}
			m_Definition.m_InstanceAlignment = alignment;
			m_Definition.m_InstanceSize = static_cast<uint32_t>((offset + alignment - 1) / alignment * alignment);
			m_Definition.m_TaskCapacity = std::clamp(tasks, 1u, PoseTaskList::c_MaxTasks);
			// Every pose node's result may be held at once (a pose tree executes depth first), plus a task's temporaries.
			m_Definition.m_PoseBufferCount = std::clamp(poses + 2, 2u, PoseBufferPool::c_MaxBuffers);

			for (const AnimationNodeDefinition& node : m_Definition.m_Nodes)
			{
				if (!node.Descriptor->Prepare)
					continue;
				const AnimationStateMachineDefinition* machine = node.StateMachine >= 0 ? &m_Definition.m_StateMachines[static_cast<size_t>(node.StateMachine)] : nullptr;
				const AnimationNodePreparation preparation { m_Definition, node, machine };
				Ref<const AnimationNodeSharedData> shared;
				std::string error;
				if (!node.Descriptor->Prepare(preparation, shared, error))
					return Fail(node.Path, error.empty() ? std::string("the node cannot be prepared") : error);
				m_Definition.m_Nodes[static_cast<size_t>(node.Index)].Shared = std::move(shared);
			}
			return true;
		}

		const AnimationGraphProblem& GetProblem() const { return m_Problem; }
	private:
		struct GraphInfo
		{
			std::string Path;
			std::unordered_map<std::string_view, uint32_t> Nodes;
			std::unordered_map<std::string, uint32_t> Sources; // LinkKey(to, pin) -> the linked node's index in the graph
			std::vector<GraphNodeIndex> Compiled;
			std::vector<uint8_t> Visiting;
		};

		// A node of a graph the compile reaches.
		struct Dependency
		{
			uint32_t Graph = 0;
			uint32_t Node = 0;
		};

		struct Frame
		{
			Dependency Item;
			std::vector<Dependency> Dependencies;
			size_t Next = 0;
		};

		bool Fail(std::string path, std::string message)
		{
			m_Problem = AnimationGraphProblem { std::move(path), std::move(message) };
			return false;
		}

		void IndexGraphs()
		{
			m_Graphs.resize(m_Data.Graphs.size());
			for (size_t graphIndex = 0; graphIndex < m_Data.Graphs.size(); graphIndex++)
			{
				const AnimationFlowGraph& graph = m_Data.Graphs[graphIndex];
				GraphInfo& info = m_Graphs[graphIndex];
				for (uint32_t index = 0; index < graph.Nodes.size(); index++)
					info.Nodes.emplace(graph.Nodes[index].Id, index);
				for (const AnimationGraphLink& link : graph.Links)
				{
					// Validation made every link start at a node of its graph.
					if (const auto from = info.Nodes.find(link.From); from != info.Nodes.end())
						info.Sources.emplace(LinkKey(link.To, link.Pin), from->second);
				}
				info.Compiled.assign(graph.Nodes.size(), c_NoGraphNode);
				info.Visiting.assign(graph.Nodes.size(), 0);
			}
			// Paths: a state's or transition's graph lies below its machine's node (validation made the graphs a tree).
			std::vector<uint32_t> pending = { 0 };
			while (!pending.empty())
			{
				const uint32_t graphIndex = pending.back();
				pending.pop_back();
				for (const AnimationGraphNode& node : m_Data.Graphs[graphIndex].Nodes)
				{
					if (node.StateMachine < 0)
						continue;
					const std::string nodePath = Join(m_Graphs[graphIndex].Path, node.Id);
					const AnimationStateMachine& machine = m_Data.StateMachines[static_cast<size_t>(node.StateMachine)];
					for (const AnimationGraphState& state : machine.States)
					{
						m_Graphs[state.Graph].Path = Join(nodePath, state.Id);
						pending.push_back(state.Graph);
					}
					for (const AnimationGraphTransition& transition : machine.Transitions)
					{
						m_Graphs[transition.Graph].Path = Join(nodePath, transition.Id);
						pending.push_back(transition.Graph);
					}
				}
			}
		}

		// The nodes a graph's results read; false when a required one is unconnected.
		bool AddResults(uint32_t graph, std::span<const AnimationPinDescriptor> results, std::vector<Dependency>& outDependencies)
		{
			for (const AnimationPinDescriptor& result : results)
			{
				const auto source = m_Graphs[graph].Sources.find(LinkKey(AnimationGraphData::c_ResultNode, result.Name));
				if (source != m_Graphs[graph].Sources.end())
					outDependencies.push_back(Dependency { graph, source->second });
				else if (result.Required)
					return Fail(Join(m_Graphs[graph].Path, AnimationGraphData::c_ResultNode), fmt::format("the result '{}' is not connected", result.Name));
			}
			return true;
		}

		bool GatherDependencies(const Dependency& item, std::vector<Dependency>& outDependencies)
		{
			const AnimationGraphNode& node = m_Data.Graphs[item.Graph].Nodes[item.Node];
			const AnimationNodeDescriptor& descriptor = *m_Registry.Find(node.Type);
			const GraphInfo& info = m_Graphs[item.Graph];
			for (uint32_t pin = 0; pin < descriptor.GetInputCount(node.DynamicInputs); pin++)
			{
				const std::string name = descriptor.GetInputName(pin);
				const auto source = info.Sources.find(LinkKey(node.Id, name));
				if (source != info.Sources.end())
				{
					outDependencies.push_back(Dependency { item.Graph, source->second });
					continue;
				}
				const bool required = pin >= descriptor.Inputs.size() || descriptor.Inputs[pin].Required;
				if (required)
					return Fail(Join(info.Path, node.Id), fmt::format("the input '{}' is not connected", name));
			}
			if (node.StateMachine >= 0)
			{
				const AnimationStateMachine& machine = m_Data.StateMachines[static_cast<size_t>(node.StateMachine)];
				for (const AnimationGraphState& state : machine.States)
				{
					if (!AddResults(state.Graph, descriptor.StateResults, outDependencies))
						return false;
				}
				for (const AnimationGraphTransition& transition : machine.Transitions)
				{
					if (!AddResults(transition.Graph, descriptor.TransitionResults, outDependencies))
						return false;
				}
			}
			return true;
		}

		GraphNodeIndex FindCompiled(uint32_t graph, std::string_view to, std::string_view pin) const
		{
			const auto source = m_Graphs[graph].Sources.find(LinkKey(to, pin));
			return source != m_Graphs[graph].Sources.end() ? m_Graphs[graph].Compiled[source->second] : c_NoGraphNode;
		}

		bool Emit(const Dependency& item)
		{
			if (m_Definition.m_Nodes.size() >= static_cast<size_t>(INT16_MAX))
				return Fail(m_Graphs[item.Graph].Path, "the graph has too many nodes");
			const AnimationGraphNode& node = m_Data.Graphs[item.Graph].Nodes[item.Node];
			const AnimationNodeDescriptor* descriptor = m_Registry.Find(node.Type);
			AnimationNodeDefinition compiled;
			compiled.Descriptor = descriptor;
			compiled.Id = node.Id;
			compiled.Path = Join(m_Graphs[item.Graph].Path, node.Id);
			compiled.Index = static_cast<GraphNodeIndex>(m_Definition.m_Nodes.size());
			compiled.DynamicInputCount = node.DynamicInputs;
			for (uint32_t pin = 0; pin < descriptor->GetInputCount(node.DynamicInputs); pin++)
				compiled.Inputs.push_back(FindCompiled(item.Graph, node.Id, descriptor->GetInputName(pin)));
			compiled.Properties = node.Properties;
			compiled.References = ResolveReferences(m_Data, descriptor->Properties, node.Properties);

			if (node.StateMachine >= 0)
			{
				const AnimationStateMachine& machine = m_Data.StateMachines[static_cast<size_t>(node.StateMachine)];
				AnimationStateMachineDefinition definition;
				definition.Node = compiled.Index;
				auto results = [this](uint32_t graph, std::span<const AnimationPinDescriptor> pins)
				{
					std::vector<GraphNodeIndex> indices;
					for (const AnimationPinDescriptor& pin : pins)
						indices.push_back(FindCompiled(graph, AnimationGraphData::c_ResultNode, pin.Name));
					return indices;
				};
				for (uint32_t stateIndex = 0; stateIndex < machine.States.size(); stateIndex++)
				{
					const AnimationGraphState& state = machine.States[stateIndex];
					if (state.Id == machine.EntryState)
						definition.EntryState = stateIndex;
					definition.States.push_back(AnimationStateDefinition { state.Id, state.Name, state.Properties,
						ResolveReferences(m_Data, descriptor->StateProperties, state.Properties), results(state.Graph, descriptor->StateResults) });
				}
				auto stateIndex = [&machine](const std::string& id)
				{
					for (size_t index = 0; index < machine.States.size(); index++)
					{
						if (machine.States[index].Id == id)
							return static_cast<int32_t>(index);
					}
					return -1;
				};
				for (const AnimationGraphTransition& transition : machine.Transitions)
				{
					definition.Transitions.push_back(AnimationTransitionDefinition { transition.Id, transition.From.empty() ? -1 : stateIndex(transition.From),
						stateIndex(transition.To), transition.Properties, ResolveReferences(m_Data, descriptor->TransitionProperties, transition.Properties),
						results(transition.Graph, descriptor->TransitionResults) });
				}
				compiled.StateMachine = static_cast<int32_t>(m_Definition.m_StateMachines.size());
				m_Definition.m_StateMachines.push_back(std::move(definition));
			}

			m_Graphs[item.Graph].Compiled[item.Node] = compiled.Index;
			m_Definition.m_Nodes.push_back(std::move(compiled));
			return true;
		}

		bool CompileFrom(uint32_t graph, uint32_t node)
		{
			std::vector<Frame> stack;
			stack.push_back(Frame { Dependency { graph, node }, {}, 0 });
			m_Graphs[graph].Visiting[node] = 1;
			if (!GatherDependencies(stack.back().Item, stack.back().Dependencies))
				return false;
			while (!stack.empty())
			{
				Frame& frame = stack.back();
				if (frame.Next < frame.Dependencies.size())
				{
					const Dependency next = frame.Dependencies[frame.Next++];
					GraphInfo& info = m_Graphs[next.Graph];
					if (info.Compiled[next.Node] != c_NoGraphNode)
						continue;
					if (info.Visiting[next.Node])
						return Fail(Join(info.Path, m_Data.Graphs[next.Graph].Nodes[next.Node].Id), "the node is part of a cycle of links");
					info.Visiting[next.Node] = 1;
					Frame child { next, {}, 0 };
					if (!GatherDependencies(next, child.Dependencies))
						return false;
					stack.push_back(std::move(child));
					continue;
				}
				const Dependency item = frame.Item;
				stack.pop_back();
				if (!Emit(item))
					return false;
			}
			return true;
		}
	private:
		const AnimationGraphData& m_Data;
		const AnimationNodeRegistry& m_Registry;
		AnimationGraphDefinition& m_Definition;
		std::vector<GraphInfo> m_Graphs;
		AnimationGraphProblem m_Problem;
	};

	bool AnimationNodeDefinition::GetBool(uint32_t property) const
	{
		const bool* value = property < Properties.size() ? std::get_if<bool>(&Properties[property]) : nullptr;
		return value ? *value : false;
	}

	int32_t AnimationNodeDefinition::GetInt(uint32_t property) const
	{
		const int32_t* value = property < Properties.size() ? std::get_if<int32_t>(&Properties[property]) : nullptr;
		return value ? *value : 0;
	}

	float AnimationNodeDefinition::GetFloat(uint32_t property) const
	{
		const float* value = property < Properties.size() ? std::get_if<float>(&Properties[property]) : nullptr;
		return value ? *value : 0.0f;
	}

	glm::vec3 AnimationNodeDefinition::GetVector(uint32_t property) const
	{
		const glm::vec3* value = property < Properties.size() ? std::get_if<glm::vec3>(&Properties[property]) : nullptr;
		return value ? *value : glm::vec3(0.0f);
	}

	const std::string& AnimationNodeDefinition::GetString(uint32_t property) const
	{
		static const std::string s_Empty;
		const std::string* value = property < Properties.size() ? std::get_if<std::string>(&Properties[property]) : nullptr;
		return value ? *value : s_Empty;
	}

	AssetHandle AnimationNodeDefinition::GetAsset(uint32_t property) const
	{
		const UUID* value = property < Properties.size() ? std::get_if<UUID>(&Properties[property]) : nullptr;
		return value ? *value : UUID::Null();
	}

	int32_t AnimationNodeDefinition::GetReference(uint32_t property) const
	{
		return property < References.size() ? References[property] : -1;
	}

	Ref<const AnimationGraphDefinition> AnimationGraphDefinition::Compile(const AnimationGraphData& data, const AnimationNodeRegistry& registry, AnimationGraphProblem* outProblem)
	{
		if (!data.Validate(registry, outProblem))
			return nullptr;
		Ref<AnimationGraphDefinition> definition(new AnimationGraphDefinition());
		definition->m_Data = data;
		AnimationGraphCompiler compiler(definition->m_Data, registry, *definition);
		if (!compiler.Compile())
		{
			if (outProblem)
				*outProblem = compiler.GetProblem();
			return nullptr;
		}
		return definition;
	}

	GraphNodeIndex AnimationGraphDefinition::FindNode(std::string_view id) const
	{
		for (const AnimationNodeDefinition& node : m_Nodes)
		{
			if (node.Id == id)
				return node.Index;
		}
		return c_NoGraphNode;
	}

	int32_t AnimationGraphDefinition::FindParameter(std::string_view name) const
	{
		for (size_t index = 0; index < m_Parameters.size(); index++)
		{
			if (m_Parameters[index].Name == name)
				return static_cast<int32_t>(index);
		}
		return -1;
	}

	uint64_t AnimationGraphDefinition::GetMemoryUsage() const
	{
		uint64_t bytes = sizeof(AnimationGraphDefinition) + m_Nodes.size() * sizeof(AnimationNodeDefinition) + m_Parameters.size() * sizeof(AnimationParameterDefinition);
		for (const AnimationNodeDefinition& node : m_Nodes)
			bytes += node.Path.capacity() + node.Inputs.size() * sizeof(GraphNodeIndex) + node.Properties.size() * sizeof(PropertyValue);
		for (const AnimationFlowGraph& graph : m_Data.Graphs)
			bytes += sizeof(AnimationFlowGraph) + graph.Nodes.size() * sizeof(AnimationGraphNode) + graph.Links.size() * sizeof(AnimationGraphLink);
		for (const AnimationStateMachineDefinition& machine : m_StateMachines)
			bytes += machine.States.size() * sizeof(AnimationStateDefinition) + machine.Transitions.size() * sizeof(AnimationTransitionDefinition);
		return bytes;
	}

}
