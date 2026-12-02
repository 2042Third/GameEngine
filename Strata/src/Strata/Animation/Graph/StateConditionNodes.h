// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_StateConditions.h
#pragma once

#include "Strata/Animation/Graph/GraphNode.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Strata
{

	class AnimationNodeRegistry;
	class StateMachineNode;
	class StateMachineState;
	class StateMachineTransition;
	struct AnimationNodePreparation;

	// The state a condition node reads: in a transition's graph the state it leaves (for a transition from any state, the
	// machine's active state, which is the state it leaves whenever its condition is read), in a state's graph that state.
	// The machine is found when the node first reads it (it is made after the nodes of its graphs).
	class StateConditionSource
	{
	public:
		explicit StateConditionSource(const AnimationNodeInstantiation& instantiation);

		bool IsInStateMachine() const { return m_MachineNode != c_NoGraphNode; }
		// The state, or null (outside a state machine, before the machine starts).
		const StateMachineState* FindState(const GraphContext& context) const;
		// The transition whose graph holds the node, or null.
		const StateMachineTransition* FindTransition(const GraphContext& context) const;

		// Refuses (false with the reason) a node outside every StateMachine node's states and transitions.
		static bool CheckInStateMachine(const AnimationNodePreparation& preparation, std::string& outError);
	private:
		const StateMachineNode* FindMachine(const GraphContext& context) const;
	private:
		GraphNodeIndex m_MachineNode = c_NoGraphNode;
		int32_t m_State = -1;      // -1: the machine's active state
		int32_t m_Transition = -1; // The transition whose graph holds the node, or -1
		mutable const StateMachineNode* m_Machine = nullptr;
	};

	// "StateCompletedCondition" (Esoterica's StateCompletedConditionNode): true once the state is done, early enough for the
	// transition holding the node to finish at its end: from (1 - duration / the state's duration) of the state on, where
	// duration is the transition's (its DurationOverride when linked). With no duration: at the end of the state (its time
	// at 1, or it looped in the update). A state of no duration is completed at once.
	class StateCompletedConditionNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "StateCompletedCondition";

		explicit StateCompletedConditionNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		StateConditionSource m_Source;
		bool m_Result = false;
	};

	// "TimeCondition" (Esoterica's TimeConditionNode): compares the state's time with a value (the Value input when linked,
	// else Comparand): its fraction through the state, through its current sync event, or its time in seconds.
	class TimeConditionNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "TimeCondition";

		enum class ComparisonType : uint8_t
		{
			PercentageThroughState = 0,
			PercentageThroughSyncEvent,
			ElapsedTime // Seconds into the state's current loop (its duration times its fraction), as Esoterica's CurrentTime
		};
		enum class Operator : uint8_t
		{
			LessThan = 0,
			LessThanEqual,
			GreaterThan,
			GreaterThanEqual
		};

		static constexpr uint32_t c_TypeProperty = 0;
		static constexpr uint32_t c_OperatorProperty = 1;
		static constexpr uint32_t c_ComparandProperty = 2;
		static constexpr uint32_t c_ValueInput = 0;

		explicit TimeConditionNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		StateConditionSource m_Source;
		FloatValueNode* m_Value = nullptr;
		ComparisonType m_Type = ComparisonType::PercentageThroughState;
		Operator m_Operator = Operator::LessThan;
		float m_Comparand = 0.0f;
		bool m_Result = false;
	};

	// "ParameterConditions": a version 1 transition's conditions as one node, true when every test of its list holds (an
	// empty list holds): a Float parameter Greater or Less than its Threshold, a Bool True or False, a Trigger Set. With
	// UseExitTime it also waits for the state's exit time, as version 1 does: the state's normalized time (loops plus the
	// fraction through it) reaching ExitTime, or, for a looping state and an exit time below 1, passing ExitTime + k in the
	// update (every loop at that point). The triggers it tests are consumed when its transition fires
	// (animation.upgradeController makes one per transition).
	class ParameterConditionsNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "ParameterConditions";

		enum class Mode : uint8_t
		{
			Greater = 0,
			Less,
			True,
			False,
			Set
		};

		static constexpr uint32_t c_UseExitTimeProperty = 0;
		static constexpr uint32_t c_ExitTimeProperty = 1;
		static constexpr uint32_t c_ConditionsList = 0;
		// Fields of a condition.
		static constexpr uint32_t c_ParameterField = 0;
		static constexpr uint32_t c_ModeField = 1;
		static constexpr uint32_t c_ThresholdField = 2;

		explicit ParameterConditionsNode(const AnimationNodeInstantiation& instantiation);

		// Clears the Trigger parameters its Set conditions test (its transition fired).
		void ConsumeTriggers(GraphContext& context) const;
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		struct Condition
		{
			int32_t Parameter = -1;
			Mode TestMode = Mode::Greater;
			float Threshold = 0.0f;
		};
		bool ExitTimeReached(const GraphContext& context) const;
	private:
		StateConditionSource m_Source;
		std::vector<Condition> m_Conditions;
		bool m_UseExitTime = false;
		float m_ExitTime = 0.0f;
	};

	// Registers StateCompletedCondition, TimeCondition and ParameterConditions.
	void RegisterStateConditionNodes(AnimationNodeRegistry& registry);

}
