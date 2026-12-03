// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Events.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/EventConditionNodes.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/StateMachineNode.h"
#include "Strata/Core/Assert.h"

#include <algorithm>
#include <array>

namespace Strata
{

	namespace
	{

		// Properties every event condition has, first.
		constexpr uint32_t c_LimitSearchProperty = 0;
		constexpr uint32_t c_IgnoreInactiveProperty = 1;
		// Then per type.
		constexpr uint32_t c_OperatorProperty = 2;
		constexpr uint32_t c_SearchProperty = 3;
		constexpr uint32_t c_RuleProperty = 2;
		constexpr uint32_t c_RequiredIDProperty = 3;
		constexpr uint32_t c_PhaseProperty = 2;
		constexpr uint32_t c_EventsList = 0;

		// Bound on the ids an And condition tracks (the list's MaxItems).
		constexpr uint32_t c_MaxConditionItems = 32;

		EventSearchRules ReadRules(const AnimationNodeDefinition& node)
		{
			return EventSearchRules { node.GetBool(c_LimitSearchProperty), node.GetBool(c_IgnoreInactiveProperty) };
		}

		// The events a condition searches (Esoterica's CalculateSearchRange): the source state's, or every event of the update.
		std::span<SampledEvent> GetSearchedEvents(const GraphContext& context, const StateConditionSource& source, const EventSearchRules& rules)
		{
			if (!context.Events)
				return {};
			SampledEventRange range { 0, static_cast<uint16_t>(context.Events->GetCount()) };
			if (rules.LimitSearchToSourceState)
			{
				if (const StateMachineState* state = source.FindState(context))
					range = state->GetSampledEventRange();
			}
			return context.Events->GetEvents(range);
		}

		bool IsSearched(const SampledEvent& event, const EventSearchRules& rules)
		{
			return !event.IsIgnored && (!rules.IgnoreInactiveEvents || event.IsFromActiveBranch);
		}

		template<typename T>
		T ReadEnum(const AnimationNodeDefinition& node, uint32_t property, T last, T fallback)
		{
			const int32_t value = node.GetInt(property);
			return value >= 0 && value <= static_cast<int32_t>(last) ? static_cast<T>(value) : fallback;
		}

		void AddSearchRules(AnimationNodeDescriptor& descriptor)
		{
			descriptor.Properties.push_back(AnimationNodeProperty::Bool("LimitSearchToSourceState", false,
				"Only the events of the state the transition leaves (or the state holding it); else every event of the update"));
			descriptor.Properties.push_back(AnimationNodeProperty::Bool("IgnoreInactiveEvents", false, "Skip events of the branch being left"));
		}

		void Register(AnimationNodeRegistry& registry, AnimationNodeDescriptor descriptor)
		{
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			ST_CORE_VERIFY(registered, "{}", error);
		}

	}

	////////////////////////////////////////////////////////////////////////////////
	// IDEventConditionNode
	////////////////////////////////////////////////////////////////////////////////

	IDEventConditionNode::IDEventConditionNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation), m_Source(instantiation)
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_Rules = ReadRules(node);
		m_Operator = ReadEnum(node, c_OperatorProperty, Operator::And, Operator::Or);
		m_Search = ReadEnum(node, c_SearchProperty, Search::GraphEvents, Search::AnimationAndGraphEvents);
		if (c_EventsList < node.Lists.size())
		{
			for (const AnimationPropertyValues& item : node.Lists[c_EventsList])
			{
				if (m_IDs.size() < c_MaxConditionItems)
					m_IDs.push_back(MakeAnimationID(item.GetString(0)));
			}
		}
	}

	void IDEventConditionNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		std::array<bool, c_MaxConditionItems> found {};
		bool result = false;
		const bool searchAnimation = m_Search != Search::GraphEvents;
		const bool searchGraph = m_Search != Search::AnimationEvents;
		for (const SampledEvent& event : GetSearchedEvents(context, m_Source, m_Rules))
		{
			if (!IsSearched(event, m_Rules) || event.ID == c_NoAnimationID)
				continue;
			if (event.IsGraphEvent ? !searchGraph : (!searchAnimation || event.EventType != AnimationEventType::ID))
				continue;
			for (size_t index = 0; index < m_IDs.size(); index++)
			{
				if (m_IDs[index] == event.ID)
					found[index] = true;
			}
			if (m_Operator == Operator::Or && std::any_of(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(m_IDs.size()), [](bool value) { return value; }))
			{
				result = true;
				break;
			}
		}
		if (m_Operator == Operator::And)
			result = !m_IDs.empty() && std::all_of(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(m_IDs.size()), [](bool value) { return value; });
		*static_cast<bool*>(outValue) = result;
	}

	////////////////////////////////////////////////////////////////////////////////
	// StateEventConditionNode
	////////////////////////////////////////////////////////////////////////////////

	StateEventConditionNode::StateEventConditionNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation), m_Source(instantiation)
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_Rules = ReadRules(node);
		m_Operator = ReadEnum(node, c_OperatorProperty, IDEventConditionNode::Operator::And, IDEventConditionNode::Operator::Or);
		if (c_EventsList < node.Lists.size())
		{
			for (const AnimationPropertyValues& item : node.Lists[c_EventsList])
			{
				if (m_Conditions.size() >= c_MaxConditionItems)
					break;
				const int32_t type = item.GetInt(1);
				m_Conditions.push_back(Condition { MakeAnimationID(item.GetString(0)), type >= 0 && type <= c_AnyType ? static_cast<uint8_t>(type) : c_AnyType });
			}
		}
	}

	void StateEventConditionNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		std::array<bool, c_MaxConditionItems> found {};
		bool result = false;
		for (const SampledEvent& event : GetSearchedEvents(context, m_Source, m_Rules))
		{
			if (!IsSearched(event, m_Rules) || !event.IsGraphEvent || event.ID == c_NoAnimationID)
				continue;
			for (size_t index = 0; index < m_Conditions.size(); index++)
			{
				const Condition& condition = m_Conditions[index];
				if (condition.ID == event.ID && (condition.Type == c_AnyType || condition.Type == static_cast<uint8_t>(event.GraphType)))
					found[index] = true;
			}
			if (m_Operator == IDEventConditionNode::Operator::Or
				&& std::any_of(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(m_Conditions.size()), [](bool value) { return value; }))
			{
				result = true;
				break;
			}
		}
		if (m_Operator == IDEventConditionNode::Operator::And)
			result = !m_Conditions.empty() && std::all_of(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(m_Conditions.size()), [](bool value) { return value; });
		*static_cast<bool*>(outValue) = result;
	}

	////////////////////////////////////////////////////////////////////////////////
	// TransitionEventConditionNode
	////////////////////////////////////////////////////////////////////////////////

	TransitionEventConditionNode::TransitionEventConditionNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation), m_Source(instantiation)
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_Rules = ReadRules(node);
		m_Condition = ReadEnum(node, c_RuleProperty, RuleCondition::Blocked, RuleCondition::AnyAllowed);
		m_RequiredID = MakeAnimationID(node.GetString(c_RequiredIDProperty));
	}

	void TransitionEventConditionNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		bool found = false;
		TransitionRule mostRestrictive = TransitionRule::AllowTransition;
		for (const SampledEvent& event : GetSearchedEvents(context, m_Source, m_Rules))
		{
			if (!IsSearched(event, m_Rules) || event.IsGraphEvent || event.EventType != AnimationEventType::Transition)
				continue;
			if (m_RequiredID != c_NoAnimationID && event.ID != m_RequiredID)
				continue;
			found = true;
			if (static_cast<uint8_t>(event.Rule) > static_cast<uint8_t>(mostRestrictive))
				mostRestrictive = event.Rule;
		}
		bool result = false;
		if (found)
		{
			switch (m_Condition)
			{
				case RuleCondition::AnyAllowed:           result = mostRestrictive != TransitionRule::BlockTransition; break;
				case RuleCondition::FullyAllowed:         result = mostRestrictive == TransitionRule::AllowTransition; break;
				case RuleCondition::ConditionallyAllowed: result = mostRestrictive == TransitionRule::ConditionallyAllowTransition; break;
				case RuleCondition::Blocked:              result = mostRestrictive == TransitionRule::BlockTransition; break;
			}
		}
		*static_cast<bool*>(outValue) = result;
	}

	////////////////////////////////////////////////////////////////////////////////
	// FootEventConditionNode
	////////////////////////////////////////////////////////////////////////////////

	FootEventConditionNode::FootEventConditionNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation), m_Source(instantiation)
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_Rules = ReadRules(node);
		m_Phase = ReadEnum(node, c_PhaseProperty, PhaseCondition::RightPhase, PhaseCondition::LeftFootDown);
	}

	void FootEventConditionNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		bool result = false;
		for (const SampledEvent& event : GetSearchedEvents(context, m_Source, m_Rules))
		{
			if (!IsSearched(event, m_Rules) || event.IsGraphEvent || event.EventType != AnimationEventType::Foot)
				continue;
			const FootPhase foot = event.Foot;
			switch (m_Phase)
			{
				case PhaseCondition::LeftFootDown:     result = foot == FootPhase::LeftFootDown; break;
				case PhaseCondition::RightFootDown:    result = foot == FootPhase::RightFootDown; break;
				case PhaseCondition::LeftFootPassing:  result = foot == FootPhase::LeftFootPassing; break;
				case PhaseCondition::RightFootPassing: result = foot == FootPhase::RightFootPassing; break;
				case PhaseCondition::LeftPhase:        result = foot == FootPhase::RightFootDown || foot == FootPhase::LeftFootPassing; break;
				case PhaseCondition::RightPhase:       result = foot == FootPhase::LeftFootDown || foot == FootPhase::RightFootPassing; break;
			}
			if (result)
				break;
		}
		*static_cast<bool*>(outValue) = result;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Registration
	////////////////////////////////////////////////////////////////////////////////

	void RegisterEventConditionNodes(AnimationNodeRegistry& registry)
	{
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<IDEventConditionNode>(IDEventConditionNode::c_TypeName, "Values/Bool/Events",
				GraphValueType::Bool, "True when the update sampled events with the ids of Events (Or: any of them, And: all), among animation events "
				"of type ID, graph events, or both");
			AddSearchRules(descriptor);
			descriptor.Properties.push_back(AnimationNodeProperty::Enum("Operator", { "Or", "And" }, 0, "Any of the ids (Or) or all of them (And)"));
			descriptor.Properties.push_back(AnimationNodeProperty::Enum("Search", { "AnimationAndGraphEvents", "AnimationEvents", "GraphEvents" }, 0,
				"Which events are searched"));
			AnimationNodeListDescriptor events;
			events.Name = "Events";
			events.Description = "The ids looked for";
			events.Fields.push_back(AnimationNodeProperty::EventID("EventID", "An event id"));
			events.MaxItems = c_MaxConditionItems;
			descriptor.Lists.push_back(std::move(events));
			Register(registry, std::move(descriptor));
		}
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<StateEventConditionNode>(StateEventConditionNode::c_TypeName, "Values/Bool/Events",
				GraphValueType::Bool, "True when the update sampled graph events of Conditions (Or: any, And: all): an id and the kind of event, a state's "
				"Entry, FullyInState (execute), Exit or Timed event, another node's Generic event, or Any");
			AddSearchRules(descriptor);
			descriptor.Properties.push_back(AnimationNodeProperty::Enum("Operator", { "Or", "And" }, 0, "Any of the conditions (Or) or all of them (And)"));
			AnimationNodeListDescriptor conditions;
			conditions.Name = "Conditions";
			conditions.Description = "The graph events looked for";
			conditions.Fields.push_back(AnimationNodeProperty::EventID("EventID", "The graph event's id"));
			conditions.Fields.push_back(AnimationNodeProperty::Enum("Type", { "Entry", "FullyInState", "Exit", "Timed", "Generic", "Any" },
				StateEventConditionNode::c_AnyType, "The kind of graph event"));
			conditions.MaxItems = c_MaxConditionItems;
			descriptor.Lists.push_back(std::move(conditions));
			Register(registry, std::move(descriptor));
		}
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<TransitionEventConditionNode>(TransitionEventConditionNode::c_TypeName,
				"Values/Bool/Events", GraphValueType::Bool, "Reads the transition markers (animation events of type Transition) the update sampled: "
				"true when the most restrictive one matches Rule (AnyAllowed: it does not block). False without a marker");
			AddSearchRules(descriptor);
			descriptor.Properties.push_back(AnimationNodeProperty::Enum("Rule", { "AnyAllowed", "FullyAllowed", "ConditionallyAllowed", "Blocked" }, 0,
				"What the most restrictive marker must say"));
			descriptor.Properties.push_back(AnimationNodeProperty::EventID("RequireRuleID", "Only markers with this id count (\"\": every marker)"));
			Register(registry, std::move(descriptor));
		}
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<FootEventConditionNode>(FootEventConditionNode::c_TypeName, "Values/Bool/Events",
				GraphValueType::Bool, "True when a foot phase event (animation event of type Foot) the update sampled matches Phase: a foot down or "
				"passing, or a side's phase (LeftPhase: the right foot down or the left passing; RightPhase the other way round)");
			AddSearchRules(descriptor);
			descriptor.Properties.push_back(AnimationNodeProperty::Enum("Phase",
				{ "LeftFootDown", "RightFootDown", "LeftFootPassing", "RightFootPassing", "LeftPhase", "RightPhase" }, 0, "The phase looked for"));
			Register(registry, std::move(descriptor));
		}
	}

}
