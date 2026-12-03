// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Events.h
#pragma once

#include "Strata/Animation/AnimationEventTypes.h"
#include "Strata/Animation/Graph/StateConditionNodes.h"

#include <cstdint>
#include <vector>

namespace Strata
{

	class AnimationNodeRegistry;

	// The search rules every event condition has (Esoterica's EventConditionRules): look only at the events of the state the
	// condition reads (StateConditionSource; outside a state machine every event of the update), and skip events from the
	// branch being left.
	struct EventSearchRules
	{
		bool LimitSearchToSourceState = false;
		bool IgnoreInactiveEvents = false;
	};

	// "IDEventCondition" (Esoterica's IDEventConditionNode): true when the update sampled events with the ids of its list
	// (Operator Or: any of them; And: all), searching animation events, graph events or both. Events marked ignored never
	// count.
	class IDEventConditionNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "IDEventCondition";

		enum class Operator : uint8_t
		{
			Or = 0,
			And
		};
		enum class Search : uint8_t
		{
			AnimationAndGraphEvents = 0,
			AnimationEvents,
			GraphEvents
		};

		explicit IDEventConditionNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		StateConditionSource m_Source;
		EventSearchRules m_Rules;
		Operator m_Operator = Operator::Or;
		Search m_Search = Search::AnimationAndGraphEvents;
		std::vector<AnimationID> m_IDs;
	};

	// "StateEventCondition" (Esoterica's GraphEventConditionNode): true when the update sampled graph events of its list,
	// each an id and the kind of event (a state's Entry, FullyInState, Exit or Timed event, a Generic one, or Any).
	class StateEventConditionNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "StateEventCondition";

		// GraphEventType's values, plus Any.
		static constexpr uint8_t c_AnyType = 5;

		explicit StateEventConditionNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		struct Condition
		{
			AnimationID ID = c_NoAnimationID;
			uint8_t Type = c_AnyType;
		};
	private:
		StateConditionSource m_Source;
		EventSearchRules m_Rules;
		IDEventConditionNode::Operator m_Operator = IDEventConditionNode::Operator::Or;
		std::vector<Condition> m_Conditions;
	};

	// "TransitionEventCondition" (Esoterica's TransitionEventConditionNode): reads the transition markers (animation events
	// of type Transition) the update sampled and compares the most restrictive one with its rule: AnyAllowed (a marker that
	// does not block), FullyAllowed, ConditionallyAllowed or Blocked. False without a marker. With RequireRuleID only
	// markers of that id count. Linked to a transition's Condition (or combined with other conditions), markers in the
	// source's clips allow, conditionally allow or block it.
	class TransitionEventConditionNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "TransitionEventCondition";

		enum class RuleCondition : uint8_t
		{
			AnyAllowed = 0,
			FullyAllowed,
			ConditionallyAllowed,
			Blocked
		};

		explicit TransitionEventConditionNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		StateConditionSource m_Source;
		EventSearchRules m_Rules;
		RuleCondition m_Condition = RuleCondition::AnyAllowed;
		AnimationID m_RequiredID = c_NoAnimationID;
	};

	// "FootEventCondition" (Esoterica's FootEventConditionNode): true when the foot phase events (animation events of type
	// Foot) the update sampled match its phase: one foot down or passing, or a side's phase (LeftPhase: the right foot down
	// or the left passing; RightPhase the other way round).
	class FootEventConditionNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "FootEventCondition";

		enum class PhaseCondition : uint8_t
		{
			LeftFootDown = 0,
			RightFootDown,
			LeftFootPassing,
			RightFootPassing,
			LeftPhase,
			RightPhase
		};

		explicit FootEventConditionNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		StateConditionSource m_Source;
		EventSearchRules m_Rules;
		PhaseCondition m_Phase = PhaseCondition::LeftFootDown;
	};

	// Registers IDEventCondition, StateEventCondition, TransitionEventCondition and FootEventCondition.
	void RegisterEventConditionNodes(AnimationNodeRegistry& registry);

}
