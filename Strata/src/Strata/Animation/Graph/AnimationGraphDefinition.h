// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_Definition.h,
// Code/EngineTools/Animation/ToolsGraph/Animation_ToolsGraph_Compilation.h
#pragma once

#include "Strata/Animation/Graph/AnimationGraphData.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/GraphContext.h"
#include "Strata/Core/Base.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class GraphNode;

	// A node as compiled: its type, its inputs as node indices (fixed pins, then dynamic ones; c_NoGraphNode where an
	// optional input is unconnected), its property values and what the compile resolved for them. Every input's index is
	// below the node's own: nodes are in dependency order, the root last.
	struct AnimationNodeDefinition
	{
		const AnimationNodeDescriptor* Descriptor = nullptr;
		std::string Id;
		std::string Path; // The ids from the root graph ("Locomotion/Walk/Clip")
		GraphNodeIndex Index = c_NoGraphNode;
		uint32_t InstanceOffset = 0;
		std::vector<GraphNodeIndex> Inputs;
		uint32_t DynamicInputCount = 0;
		std::vector<PropertyValue> Properties;
		// Per property: the index of the parameter or bone mask it names, or -1.
		std::vector<int32_t> References;
		int32_t StateMachine = -1; // Index into the definition's state machines
		Ref<const AnimationNodeSharedData> Shared;

		// Typed property values (the descriptor fixes each type; a wrong type gives the fallback).
		bool GetBool(uint32_t property) const;
		int32_t GetInt(uint32_t property) const; // Int and Enum
		float GetFloat(uint32_t property) const;
		glm::vec3 GetVector(uint32_t property) const;
		const std::string& GetString(uint32_t property) const;
		AssetHandle GetAsset(uint32_t property) const;
		int32_t GetReference(uint32_t property) const;
		GraphNodeIndex GetInput(uint32_t pin) const { return pin < Inputs.size() ? Inputs[pin] : c_NoGraphNode; }
	};

	struct AnimationStateDefinition
	{
		std::string Id;
		std::string Name;
		std::vector<PropertyValue> Properties;
		std::vector<int32_t> References;
		std::vector<GraphNodeIndex> Results; // Per state result pin of the machine's type (c_NoGraphNode: optional, unconnected)
	};

	struct AnimationTransitionDefinition
	{
		std::string Id;
		int32_t From = -1; // State index; -1: any state
		int32_t To = 0;
		std::vector<PropertyValue> Properties;
		std::vector<int32_t> References;
		std::vector<GraphNodeIndex> Results; // Per transition result pin of the machine's type
	};

	struct AnimationStateMachineDefinition
	{
		GraphNodeIndex Node = c_NoGraphNode;
		uint32_t EntryState = 0;
		std::vector<AnimationStateDefinition> States;
		std::vector<AnimationTransitionDefinition> Transitions;
	};

	struct AnimationParameterDefinition
	{
		std::string Name;
		AnimationID ID = c_NoAnimationID;
		GraphParameterType Type = GraphParameterType::Float;
		GraphParameterValue Default;
	};

	// A graph as it runs, compiled from its document: the nodes the root reaches in dependency order with the layout of an
	// instance's node block (offsets and alignment, as Esoterica's compiler lays it out), the parameters and their
	// defaults, the state machines with their states' and transitions' result nodes, and the bounds an instance sizes its
	// task list and the pose pool by. Immutable and shared by all instances; it points at the registry's descriptors, so
	// the registry outlives it.
	class AnimationGraphDefinition
	{
	public:
		// Compiles valid data (it validates again). Refused, with the first problem and its path: a result or required
		// input left unconnected in what the root reaches, a node type's Prepare failing.
		static Ref<const AnimationGraphDefinition> Compile(const AnimationGraphData& data, const AnimationNodeRegistry& registry, AnimationGraphProblem* outProblem = nullptr);

		const AnimationGraphData& GetData() const { return m_Data; }
		std::span<const AnimationNodeDefinition> GetNodes() const { return m_Nodes; }
		const AnimationNodeDefinition& GetNode(GraphNodeIndex index) const { return m_Nodes[static_cast<size_t>(index)]; }
		GraphNodeIndex GetRootNode() const { return m_RootNode; }
		// The compiled node with a document id, or c_NoGraphNode (not compiled: the root does not reach it).
		GraphNodeIndex FindNode(std::string_view id) const;
		std::span<const GraphNodeIndex> GetPersistentNodes() const { return m_PersistentNodes; }

		std::span<const AnimationParameterDefinition> GetParameters() const { return m_Parameters; }
		int32_t FindParameter(std::string_view name) const;
		std::span<const AnimationGraphBoneMask> GetBoneMasks() const { return m_Data.BoneMasks; }
		std::span<const AnimationStateMachineDefinition> GetStateMachines() const { return m_StateMachines; }

		uint32_t GetInstanceSize() const { return m_InstanceSize; }
		uint32_t GetInstanceAlignment() const { return m_InstanceAlignment; }
		// The pose tasks an update registers at most, and the pool buffers its execution needs at most.
		uint32_t GetTaskCapacity() const { return m_TaskCapacity; }
		uint32_t GetPoseBufferCount() const { return m_PoseBufferCount; }
		uint64_t GetMemoryUsage() const;
	private:
		AnimationGraphDefinition() = default;
		friend class AnimationGraphCompiler;
	private:
		AnimationGraphData m_Data;
		std::vector<AnimationNodeDefinition> m_Nodes;
		GraphNodeIndex m_RootNode = c_NoGraphNode;
		std::vector<GraphNodeIndex> m_PersistentNodes;
		std::vector<AnimationParameterDefinition> m_Parameters;
		std::vector<AnimationStateMachineDefinition> m_StateMachines;
		uint32_t m_InstanceSize = 0;
		uint32_t m_InstanceAlignment = 1;
		uint32_t m_TaskCapacity = 1;
		uint32_t m_PoseBufferCount = 2;
	};

	// What a node type's instantiate function gets: the definition, the node's compiled form and the nodes made so far
	// (every input of the node is among them).
	struct AnimationNodeInstantiation
	{
		const AnimationGraphDefinition& Graph;
		const AnimationNodeDefinition& Node;
		std::span<GraphNode* const> Nodes;

		// The node an input pin reads (null when unconnected), as the class its output type implies (PoseNode,
		// FloatValueNode...).
		template<typename T>
		T* GetInput(uint32_t pin) const { return GetNode<T>(Node.GetInput(pin)); }
		template<typename T>
		T* GetNode(GraphNodeIndex index) const
		{
			if (index < 0 || static_cast<size_t>(index) >= Nodes.size())
				return nullptr;
			return static_cast<T*>(Nodes[static_cast<size_t>(index)]);
		}
	};

	// What a node type's Prepare function gets: the node, its state machine when it is one, and the definition being
	// compiled (every node is compiled and laid out; Prepare runs once all are).
	struct AnimationNodePreparation
	{
		const AnimationGraphDefinition& Graph;
		const AnimationNodeDefinition& Node;
		const AnimationStateMachineDefinition* StateMachine = nullptr;
	};

}
