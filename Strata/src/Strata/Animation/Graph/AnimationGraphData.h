#pragma once

#include "Strata/Animation/Graph/AnimationGraphTypes.h"
#include "Strata/Asset/AssetTypes.h"
#include "Strata/Reflection/Property.h"

#include <glm/glm.hpp>
#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class AnimationNodeRegistry;
	struct AnimationNodeDescriptor;

	// The first problem found in a graph document: where (the path of ids from the root graph to the node, state,
	// transition or link: "Locomotion/Walk/Clip") and what.
	struct AnimationGraphProblem
	{
		std::string Path;
		std::string Message;

		std::string ToString() const { return Path.empty() ? Message : Path + ": " + Message; }
	};

	struct AnimationGraphParameter
	{
		std::string Name;
		GraphParameterType Type = GraphParameterType::Float;
		float DefaultFloat = 0.0f;
		bool DefaultBool = false; // Bool (triggers start cleared)
		std::string DefaultID;    // ID ("": none)
		glm::vec3 DefaultVector = glm::vec3(0.0f);
		std::string Group; // Where the editor lists it ("": no group)
		GraphParameterFill Fill = GraphParameterFill::None; // Float: its value while the game sets none

		bool operator==(const AnimationGraphParameter&) const = default;
	};

	// A joint's weight in a bone mask: 0 to 1, or c_Feather to interpolate between the nearest weighted ancestor and
	// descendants along the chain (Esoterica's feathering).
	struct AnimationGraphBoneMaskWeight
	{
		static constexpr float c_Feather = -1.0f;

		std::string Joint;
		float Weight = 1.0f;

		bool operator==(const AnimationGraphBoneMaskWeight&) const = default;
	};

	// A named set of per-joint weights (by joint name: the skeleton is the animator's) that masked blends and layers use.
	// Joints not listed have DefaultWeight.
	struct AnimationGraphBoneMask
	{
		std::string Name;
		float DefaultWeight = 0.0f;
		std::vector<AnimationGraphBoneMaskWeight> Weights;

		bool operator==(const AnimationGraphBoneMask&) const = default;
	};

	struct AnimationGraphComment
	{
		std::string Id;
		std::string Text;
		glm::vec2 Position = glm::vec2(0.0f);
		glm::vec2 Size = glm::vec2(0.0f);

		bool operator==(const AnimationGraphComment&) const = default;
	};

	// A link from a node's output to an input pin of a node of the same graph, or to a result of the graph (To is
	// AnimationGraphData::c_ResultNode, Pin the result's name).
	struct AnimationGraphLink
	{
		std::string From;
		std::string To;
		std::string Pin;

		bool operator==(const AnimationGraphLink&) const = default;
	};

	// The items of a list property (AnimationNodeListDescriptor): per item one value per field, in the fields' order.
	struct AnimationGraphList
	{
		std::vector<std::vector<PropertyValue>> Items;

		bool operator==(const AnimationGraphList&) const = default;
	};

	struct AnimationGraphNode
	{
		std::string Id;
		std::string Type;
		std::string Name; // What editors show ("": the type's display name)
		glm::vec2 Position = glm::vec2(0.0f);
		std::vector<PropertyValue> Properties; // One per property of the type, in the descriptor's order
		uint32_t DynamicInputs = 0;            // Types with dynamic inputs: how many
		// Types whose dynamic inputs have properties: per input its values (DynamicInputs rows); otherwise empty.
		std::vector<std::vector<PropertyValue>> DynamicInputProperties;
		std::vector<AnimationGraphList> Lists; // One per list of the type, in the descriptor's order
		int32_t StateMachine = -1;             // State machine types: index into AnimationGraphData::StateMachines

		bool operator==(const AnimationGraphNode&) const = default;
	};

	// Which results a graph has: the root graph a pose, a state's graph its machine's state results, a transition's graph
	// its transition results.
	enum class AnimationGraphRole : uint8_t
	{
		Root = 0,
		State,
		Transition
	};

	struct AnimationFlowGraph
	{
		AnimationGraphRole Role = AnimationGraphRole::Root;
		int32_t StateMachine = -1; // States' and transitions' graphs: the machine they belong to
		std::vector<AnimationGraphNode> Nodes;
		std::vector<AnimationGraphLink> Links;
		std::vector<AnimationGraphComment> Comments;
		glm::vec2 ResultPosition = glm::vec2(0.0f); // Where the editor draws the graph's results

		bool operator==(const AnimationFlowGraph&) const = default;
	};

	struct AnimationGraphState
	{
		std::string Id;
		std::string Name; // Unique in its machine: what IAnimatorControl::Play names
		glm::vec2 Position = glm::vec2(0.0f);
		std::vector<PropertyValue> Properties; // The machine type's StateProperties
		std::vector<AnimationGraphList> Lists; // The machine type's StateLists
		uint32_t Graph = 0;                    // Index into AnimationGraphData::Graphs

		bool operator==(const AnimationGraphState&) const = default;
	};

	struct AnimationGraphTransition
	{
		std::string Id;
		std::string From; // A state's id; "": from any state
		std::string To;
		std::vector<PropertyValue> Properties; // The machine type's TransitionProperties
		std::vector<AnimationGraphList> Lists; // The machine type's TransitionLists
		uint32_t Graph = 0;                    // Index into AnimationGraphData::Graphs

		bool operator==(const AnimationGraphTransition&) const = default;
	};

	struct AnimationStateMachine
	{
		std::string Node; // The id of the node that holds it
		std::string EntryState;
		std::vector<AnimationGraphState> States;
		std::vector<AnimationGraphTransition> Transitions;

		bool operator==(const AnimationStateMachine&) const = default;
	};

	// The content of an animation graph document (".stanimator" version 2) as plain data, as editors and commands edit it:
	// parameters, bone masks, the root graph and, flattened into lists, the graphs of states and transitions and the state
	// machines. The JSON form (FromJson/ToJson) nests them; its schema is in the Developer Guide, "Animation graphs".
	//
	// FromJson and Validate check what a document must hold to be edited (ids, types, properties, references, links,
	// cycles, limits); AnimationGraphDefinition::Compile adds what it must hold to run (connected results and required
	// inputs). Neither asserts: they return the first problem with its path.
	struct AnimationGraphData
	{
		static constexpr std::string_view c_ResultNode = "$Result";
		static constexpr std::string_view c_RootResult = "Pose";
		static constexpr uint32_t c_MaxIdLength = 64;
		static constexpr uint32_t c_MaxNameLength = 256;
		static constexpr uint32_t c_MaxCommentLength = 4096;
		static constexpr uint32_t c_MaxParameters = 256;
		static constexpr uint32_t c_MaxBoneMasks = 64;
		static constexpr uint32_t c_MaxBoneMaskWeights = 4096;
		static constexpr uint32_t c_MaxNodes = 4096;    // In the whole document
		static constexpr uint32_t c_MaxGraphs = 1024;
		static constexpr uint32_t c_MaxStates = 256;      // Per state machine
		static constexpr uint32_t c_MaxTransitions = 1024; // Per state machine
		static constexpr uint32_t c_MaxLinks = 8192;     // Per graph
		static constexpr uint32_t c_MaxComments = 1024;  // Per graph
		static constexpr uint32_t c_MaxDepth = 16;       // State machines within states
		static constexpr float c_MaxCoordinate = 1.0e6f;

		std::vector<AnimationGraphParameter> Parameters;
		std::vector<AnimationGraphBoneMask> BoneMasks;
		std::vector<AnimationFlowGraph> Graphs = std::vector<AnimationFlowGraph>(1); // [0]: the root graph
		std::vector<AnimationStateMachine> StateMachines;

		// Reads the "AnimationController" object of a version 2 document; none with the first problem.
		static std::optional<AnimationGraphData> FromJson(const nlohmann::json& content, const AnimationNodeRegistry& registry, AnimationGraphProblem* outProblem = nullptr);
		// The canonical JSON form (every property written; FromJson of it gives this data back).
		nlohmann::json ToJson(const AnimationNodeRegistry& registry) const;
		// Checks data built in code (commands) by the rules FromJson applies.
		bool Validate(const AnimationNodeRegistry& registry, AnimationGraphProblem* outProblem = nullptr) const;

		// A node with the default values of its type's properties (and its minimum of dynamic inputs, empty lists); none for
		// an unknown type.
		static std::optional<AnimationGraphNode> MakeNode(const AnimationNodeRegistry& registry, std::string id, std::string_view type);
		// Sets how many dynamic inputs a node has, keeping the properties of those that stay and giving new ones the
		// defaults. False (the node unchanged) for a type without dynamic inputs or a count outside its range.
		static bool SetDynamicInputCount(const AnimationNodeRegistry& registry, AnimationGraphNode& node, uint32_t count);
		// Gives a state or transition the default properties and empty lists of a machine type; false for a type that is no
		// state machine.
		static bool MakeStateDefaults(const AnimationNodeDescriptor& machine, AnimationGraphState& state);
		static bool MakeTransitionDefaults(const AnimationNodeDescriptor& machine, AnimationGraphTransition& transition);

		// The node with an id anywhere in the document (and the graph holding it), or null.
		const AnimationGraphNode* FindNode(std::string_view id, uint32_t* outGraph = nullptr) const;
		// Indices by name, or -1.
		int32_t FindParameter(std::string_view name) const;
		int32_t FindBoneMask(std::string_view name) const;
		// The assets the document's asset properties name (nodes, states and transitions), each valid handle once.
		std::vector<AssetHandle> CollectReferences(const AnimationNodeRegistry& registry) const;
		// The number of nodes in every graph.
		uint32_t GetNodeCount() const;
		// An estimate of the bytes the document holds.
		uint64_t GetMemoryUsage() const;

		bool operator==(const AnimationGraphData&) const = default;
	};

}
