// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_Definition.h,
// Code/EngineTools/Animation/ToolsGraph/Animation_ToolsGraph_Compilation.h
#pragma once

#include "Strata/Animation/AnimationTypes.h"
#include "Strata/Animation/Graph/AnimationGraphData.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/GraphContext.h"
#include "Strata/Asset/Asset.h"
#include "Strata/Core/Base.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class AnimationGraphBinding;
	class GraphNode;
	class Skeleton;

	// Property values as compiled (a node's, a dynamic input's, a list item's, a state's or a transition's), with what the
	// compile resolved for them: per property the index of the parameter, bone mask or resource (an asset property's
	// handle in the definition's resources) it names, or -1. Typed getters return the fallback for an index out of range or
	// a value of another type (the descriptor fixes each type).
	struct AnimationPropertyValues
	{
		std::vector<PropertyValue> Values;
		std::vector<int32_t> References;

		bool GetBool(uint32_t property) const;
		int32_t GetInt(uint32_t property) const; // Int and Enum
		float GetFloat(uint32_t property) const;
		glm::vec3 GetVector(uint32_t property) const;
		const std::string& GetString(uint32_t property) const;
		AssetHandle GetAsset(uint32_t property) const;
		int32_t GetReference(uint32_t property) const { return property < References.size() ? References[property] : -1; }
	};

	// Where a node sits: the state machine (the definition's index), and the state or transition whose graph holds it (-1
	// for nodes of the root graph). A transition's condition nodes find the state they leave through it
	// (AnimationTransitionDefinition::From; -1 for transitions from any state: the machine's current state).
	struct AnimationNodeOwner
	{
		int32_t StateMachine = -1;
		int32_t State = -1;
		int32_t Transition = -1;
	};

	// A node as compiled: its type, its inputs as node indices (fixed pins, then dynamic ones; c_NoGraphNode where an
	// optional input is unconnected), its property values, lists and per-input values with what the compile resolved for
	// them, and where it sits. Every input's index is below the node's own: nodes are in dependency order, the root last.
	struct AnimationNodeDefinition
	{
		const AnimationNodeDescriptor* Descriptor = nullptr;
		std::string Id;
		std::string Path; // The ids from the root graph ("Locomotion/Walk/Clip")
		GraphNodeIndex Index = c_NoGraphNode;
		uint32_t InstanceOffset = 0;
		std::vector<GraphNodeIndex> Inputs;
		uint32_t DynamicInputCount = 0;
		AnimationPropertyValues Properties;
		std::vector<AnimationPropertyValues> DynamicInputProperties; // Per dynamic input, when its type gives them properties
		std::vector<std::vector<AnimationPropertyValues>> Lists;     // Per list of the type, its items
		AnimationNodeOwner Owner;
		int32_t StateMachine = -1; // State machine types: index into the definition's state machines
		Ref<const AnimationNodeSharedData> Shared;

		// The node's typed property values (AnimationPropertyValues).
		bool GetBool(uint32_t property) const { return Properties.GetBool(property); }
		int32_t GetInt(uint32_t property) const { return Properties.GetInt(property); }
		float GetFloat(uint32_t property) const { return Properties.GetFloat(property); }
		glm::vec3 GetVector(uint32_t property) const { return Properties.GetVector(property); }
		const std::string& GetString(uint32_t property) const { return Properties.GetString(property); }
		AssetHandle GetAsset(uint32_t property) const { return Properties.GetAsset(property); }
		int32_t GetReference(uint32_t property) const { return Properties.GetReference(property); }
		GraphNodeIndex GetInput(uint32_t pin) const { return pin < Inputs.size() ? Inputs[pin] : c_NoGraphNode; }
		// A dynamic input's values (empty values for an index out of range or a type without them).
		const AnimationPropertyValues& GetDynamicInputProperties(uint32_t input) const;
	};

	struct AnimationStateDefinition
	{
		std::string Id;
		std::string Name;
		AnimationPropertyValues Properties;
		std::vector<std::vector<AnimationPropertyValues>> Lists;
		std::vector<GraphNodeIndex> Results; // Per state result pin of the machine's type (c_NoGraphNode: optional, unconnected)
	};

	struct AnimationTransitionDefinition
	{
		std::string Id;
		int32_t From = -1; // State index; -1: any state
		int32_t To = 0;
		AnimationPropertyValues Properties;
		std::vector<std::vector<AnimationPropertyValues>> Lists;
		std::vector<GraphNodeIndex> Results; // Per transition result pin of the machine's type
	};

	struct AnimationStateMachineDefinition
	{
		GraphNodeIndex Node = c_NoGraphNode;
		uint32_t EntryState = 0;
		std::vector<AnimationStateDefinition> States;
		std::vector<AnimationTransitionDefinition> Transitions;
	};

	// An asset the graph's nodes name (a clip), once per handle: instances get the loaded assets in this order. Type is the
	// filter of the property that names it; the asset may be of any type the registry accepts for that filter
	// (AnimationNodeRegistry::AcceptsAssetType: a clip document where a clip is asked for), so load resources by handle and
	// check the loaded type with AcceptsAssetType, never with Type alone.
	struct AnimationGraphResource
	{
		AssetHandle Handle;
		AssetType Type = AssetType::None; // The filter of the property naming it (None: any type)
	};

	struct AnimationParameterDefinition
	{
		std::string Name;
		AnimationID ID = c_NoAnimationID;
		GraphParameterType Type = GraphParameterType::Float;
		GraphParameterValue Default;
		GraphParameterFill Fill = GraphParameterFill::None;
	};

	// A graph as it runs, compiled from its document: the nodes the root reaches in dependency order with the layout of an
	// instance's node block (offsets and alignment, as Esoterica's compiler lays it out), the parameters and their
	// defaults, the state machines with their states' and transitions' result nodes, the assets the nodes name, and the
	// bounds an instance sizes its task list, probe buffer and pose pool by. Immutable and shared by all instances; it
	// points at the registry's descriptors, so the registry outlives it.
	class AnimationGraphDefinition
	{
	public:
		// Compiles valid data (it validates again). Refused, with the first problem and its path: a result or required
		// input left unconnected in what the root reaches, a node type's Prepare failing.
		static Ref<const AnimationGraphDefinition> Compile(const AnimationGraphData& data, const AnimationNodeRegistry& registry, AnimationGraphProblem* outProblem = nullptr);
		// The same, sharing the data (a controller keeps it whether it compiles or not).
		static Ref<const AnimationGraphDefinition> Compile(Ref<const AnimationGraphData> data, const AnimationNodeRegistry& registry, AnimationGraphProblem* outProblem = nullptr);

		const AnimationGraphData& GetData() const { return *m_Data; }
		const Ref<const AnimationGraphData>& GetSharedData() const { return m_Data; }
		std::span<const AnimationNodeDefinition> GetNodes() const { return m_Nodes; }
		const AnimationNodeDefinition& GetNode(GraphNodeIndex index) const { return m_Nodes[static_cast<size_t>(index)]; }
		GraphNodeIndex GetRootNode() const { return m_RootNode; }
		// The compiled node with a document id, or c_NoGraphNode (not compiled: the root does not reach it).
		GraphNodeIndex FindNode(std::string_view id) const;
		std::span<const GraphNodeIndex> GetPersistentNodes() const { return m_PersistentNodes; }

		std::span<const AnimationParameterDefinition> GetParameters() const { return m_Parameters; }
		// Whether a parameter fills itself with the character's motion (AnimationParameterDefinition::Fill).
		bool FillsParameters() const { return m_FillsParameters; }
		int32_t FindParameter(std::string_view name) const;
		std::span<const AnimationGraphBoneMask> GetBoneMasks() const { return m_Data->BoneMasks; }
		std::span<const AnimationStateMachineDefinition> GetStateMachines() const { return m_StateMachines; }
		// The assets the compiled nodes, states and transitions name, each handle once (asset properties' references index
		// it). Instances are made with them loaded, in this order.
		std::span<const AnimationGraphResource> GetResources() const { return m_Resources; }

		uint32_t GetInstanceSize() const { return m_InstanceSize; }
		uint32_t GetInstanceAlignment() const { return m_InstanceAlignment; }
		// The pose tasks an update registers at most, the probes it requests at most, and the pool buffers its execution
		// needs at most.
		uint32_t GetTaskCapacity() const { return m_TaskCapacity; }
		uint32_t GetProbeCapacity() const { return m_ProbeCapacity; }
		// The cached poses an instance holds at once at most (CachedPoseStore).
		uint32_t GetCachedPoseCapacity() const { return m_CachedPoseCapacity; }
		uint32_t GetPoseBufferCount() const { return m_PoseBufferCount; }
		uint64_t GetMemoryUsage() const;
	private:
		AnimationGraphDefinition() = default;
		friend class AnimationGraphCompiler;
	private:
		Ref<const AnimationGraphData> m_Data;
		std::vector<AnimationNodeDefinition> m_Nodes;
		GraphNodeIndex m_RootNode = c_NoGraphNode;
		std::vector<GraphNodeIndex> m_PersistentNodes;
		std::vector<AnimationParameterDefinition> m_Parameters;
		bool m_FillsParameters = false;
		std::vector<AnimationStateMachineDefinition> m_StateMachines;
		std::vector<AnimationGraphResource> m_Resources;
		uint32_t m_InstanceSize = 0;
		uint32_t m_InstanceAlignment = 1;
		uint32_t m_TaskCapacity = 1;
		uint32_t m_ProbeCapacity = 0;
		uint32_t m_CachedPoseCapacity = 0;
		uint32_t m_PoseBufferCount = 2;
	};

	// What a node type's instantiate function gets: the definition, the node's compiled form, the nodes made so far (every
	// input of the node is among them), the skeleton with its binding (joints and bone masks by name) and the loaded
	// resources.
	struct AnimationNodeInstantiation
	{
		const AnimationGraphDefinition& Graph;
		const AnimationNodeDefinition& Node;
		std::span<GraphNode* const> Nodes;
		const Skeleton& AnimatedSkeleton;
		const AnimationGraphBinding& Binding;
		std::span<const Ref<Asset>> Resources; // Parallel to Graph.GetResources(); null where an asset is missing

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

		// A resource by the reference of the property that names it (AnimationPropertyValues::GetReference): null for no
		// reference, a missing asset or one of another class than T (properties that accept several types, as the Clip
		// node's does, find their interface with dynamic_cast on Resources instead).
		template<typename T>
		const T* GetResource(int32_t reference) const
		{
			if (reference < 0 || static_cast<size_t>(reference) >= Resources.size() || !Resources[static_cast<size_t>(reference)])
				return nullptr;
			const Ref<Asset>& asset = Resources[static_cast<size_t>(reference)];
			return asset->GetType() == T::GetStaticType() ? static_cast<const T*>(asset.get()) : nullptr;
		}
		// The joint a node property of role Joint names, or c_NoJoint (empty, or a joint the skeleton does not have).
		JointIndex GetJoint(uint32_t property) const;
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
