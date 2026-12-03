// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_StateConditions.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/StateConditionNodes.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/StateMachineNode.h"
#include "Strata/Core/Assert.h"

#include <cmath>

namespace Strata
{

	namespace
	{

		// Esoterica's Math::IsNearZero and IsNearEqual tolerance.
		constexpr float c_TimeEpsilon = 1.0e-6f;

		bool PrepareInStateMachine(const AnimationNodePreparation& preparation, Ref<const AnimationNodeSharedData>&, std::string& outError)
		{
			return StateConditionSource::CheckInStateMachine(preparation, outError);
		}

	}

	////////////////////////////////////////////////////////////////////////////////
	// StateConditionSource
	////////////////////////////////////////////////////////////////////////////////

	StateConditionSource::StateConditionSource(const AnimationNodeInstantiation& instantiation)
	{
		const AnimationNodeOwner& owner = instantiation.Node.Owner;
		const std::span<const AnimationStateMachineDefinition> machines = instantiation.Graph.GetStateMachines();
		if (owner.StateMachine < 0 || static_cast<size_t>(owner.StateMachine) >= machines.size())
			return;
		const AnimationStateMachineDefinition& machine = machines[static_cast<size_t>(owner.StateMachine)];
		m_MachineNode = machine.Node;
		if (owner.Transition >= 0 && static_cast<size_t>(owner.Transition) < machine.Transitions.size())
		{
			m_Transition = owner.Transition;
			m_State = machine.Transitions[static_cast<size_t>(owner.Transition)].From;
		}
		else if (owner.State >= 0)
		{
			m_State = owner.State;
		}
	}

	bool StateConditionSource::CheckInStateMachine(const AnimationNodePreparation& preparation, std::string& outError)
	{
		if (preparation.Node.Owner.StateMachine >= 0)
			return true;
		outError = "it reads the state it belongs to: place it in a state or a transition of a StateMachine node";
		return false;
	}

	const StateMachineNode* StateConditionSource::FindMachine(const GraphContext& context) const
	{
		if (!m_Machine && m_MachineNode != c_NoGraphNode)
			m_Machine = dynamic_cast<const StateMachineNode*>(context.GetNode(m_MachineNode));
		return m_Machine;
	}

	const StateMachineState* StateConditionSource::FindState(const GraphContext& context) const
	{
		const StateMachineNode* machine = FindMachine(context);
		if (!machine)
			return nullptr;
		if (m_State < 0)
			return machine->GetActiveStateNode();
		return static_cast<uint32_t>(m_State) < machine->GetStateCount() ? &machine->GetState(static_cast<uint32_t>(m_State)) : nullptr;
	}

	const StateMachineTransition* StateConditionSource::FindTransition(const GraphContext& context) const
	{
		const StateMachineNode* machine = FindMachine(context);
		if (!machine || m_Transition < 0 || static_cast<uint32_t>(m_Transition) >= machine->GetTransitionCount())
			return nullptr;
		return &machine->GetTransition(static_cast<uint32_t>(m_Transition));
	}

	////////////////////////////////////////////////////////////////////////////////
	// StateCompletedConditionNode
	////////////////////////////////////////////////////////////////////////////////

	StateCompletedConditionNode::StateCompletedConditionNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation), m_Source(instantiation)
	{
	}

	void StateCompletedConditionNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			const StateMachineState* state = m_Source.FindState(context);
			if (!state)
			{
				m_Result = false;
			}
			else
			{
				float transitionDuration = 0.0f;
				if (const StateMachineTransition* transition = m_Source.FindTransition(context))
				{
					transitionDuration = transition->GetDurationSetting();
					if (FloatValueNode* durationOverride = transition->GetDurationOverride())
					{
						durationOverride->Initialize(context);
						const float value = durationOverride->GetValue<float>(context);
						durationOverride->Shutdown(context);
						if (std::isfinite(value))
							transitionDuration = std::max(value, 0.0f);
					}
				}
				const float stateDuration = state->GetDuration();
				if (stateDuration <= 0.0f)
					m_Result = true;
				else if (transitionDuration <= c_TimeEpsilon)
					m_Result = std::abs(state->GetCurrentTime() - 1.0f) <= c_TimeEpsilon || state->GetCurrentTime() < state->GetPreviousTime();
				else
					m_Result = state->GetCurrentTime() >= 1.0f - transitionDuration / stateDuration;
			}
		}
		*static_cast<bool*>(outValue) = m_Result;
	}

	////////////////////////////////////////////////////////////////////////////////
	// TimeConditionNode
	////////////////////////////////////////////////////////////////////////////////

	TimeConditionNode::TimeConditionNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation), m_Source(instantiation)
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_Value = instantiation.GetInput<FloatValueNode>(c_ValueInput);
		const int32_t type = node.GetInt(c_TypeProperty);
		m_Type = type >= 0 && type <= static_cast<int32_t>(ComparisonType::ElapsedTime) ? static_cast<ComparisonType>(type) : ComparisonType::PercentageThroughState;
		const int32_t comparison = node.GetInt(c_OperatorProperty);
		m_Operator = comparison >= 0 && comparison <= static_cast<int32_t>(Operator::GreaterThanEqual) ? static_cast<Operator>(comparison) : Operator::LessThan;
		const float comparand = node.GetFloat(c_ComparandProperty);
		m_Comparand = std::isfinite(comparand) ? comparand : 0.0f;
	}

	void TimeConditionNode::InitializeInternal(GraphContext& context)
	{
		BoolValueNode::InitializeInternal(context);
		if (m_Value)
			m_Value->Initialize(context);
	}

	void TimeConditionNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Value)
			m_Value->Shutdown(context);
		BoolValueNode::ShutdownInternal(context);
	}

	void TimeConditionNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			const float comparand = m_Value ? m_Value->GetValue<float>(context) : m_Comparand;
			const StateMachineState* state = m_Source.FindState(context);
			if (!state || !std::isfinite(comparand))
			{
				m_Result = false;
			}
			else
			{
				float time = 0.0f;
				switch (m_Type)
				{
					case ComparisonType::PercentageThroughState:
						time = state->GetCurrentTime();
						break;
					case ComparisonType::PercentageThroughSyncEvent:
						time = state->GetSyncTrack().GetTime(state->GetCurrentTime()).PercentageThrough;
						break;
					case ComparisonType::ElapsedTime:
						time = state->GetDuration() * state->GetCurrentTime();
						break;
				}
				switch (m_Operator)
				{
					case Operator::LessThan:         m_Result = time < comparand; break;
					case Operator::LessThanEqual:    m_Result = time <= comparand; break;
					case Operator::GreaterThan:      m_Result = time > comparand; break;
					case Operator::GreaterThanEqual: m_Result = time >= comparand; break;
				}
			}
		}
		*static_cast<bool*>(outValue) = m_Result;
	}

	////////////////////////////////////////////////////////////////////////////////
	// ParameterConditionsNode
	////////////////////////////////////////////////////////////////////////////////

	ParameterConditionsNode::ParameterConditionsNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation), m_Source(instantiation)
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_UseExitTime = node.GetBool(c_UseExitTimeProperty);
		const float exitTime = node.GetFloat(c_ExitTimeProperty);
		m_ExitTime = std::isfinite(exitTime) ? std::max(exitTime, 0.0f) : 0.0f;
		if (c_ConditionsList < node.Lists.size())
		{
			for (const AnimationPropertyValues& item : node.Lists[c_ConditionsList])
			{
				Condition condition;
				condition.Parameter = item.GetReference(c_ParameterField);
				const int32_t mode = item.GetInt(c_ModeField);
				condition.TestMode = mode >= 0 && mode <= static_cast<int32_t>(Mode::Set) ? static_cast<Mode>(mode) : Mode::Greater;
				const float threshold = item.GetFloat(c_ThresholdField);
				condition.Threshold = std::isfinite(threshold) ? threshold : 0.0f;
				m_Conditions.push_back(condition);
			}
		}
	}

	bool ParameterConditionsNode::ExitTimeReached(const GraphContext& context) const
	{
		const StateMachineState* state = m_Source.FindState(context);
		if (!state)
			return false;
		const double normalized = state->GetNormalizedTime();
		const double previous = state->GetPreviousNormalizedTime();
		const double exitTime = m_ExitTime;
		if (state->IsLooping() && exitTime < 1.0)
		{
			// Every loop at that point: the update passed exitTime + k for some whole k.
			return std::floor(normalized - exitTime) > std::floor(previous - exitTime) || (previous == 0.0 && normalized >= exitTime && exitTime == 0.0);
		}
		return normalized >= exitTime;
	}

	void ParameterConditionsNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		bool holds = !m_UseExitTime || ExitTimeReached(context);
		for (size_t index = 0; holds && index < m_Conditions.size(); index++)
		{
			const Condition& condition = m_Conditions[index];
			if (condition.Parameter < 0 || static_cast<size_t>(condition.Parameter) >= context.Parameters.size())
			{
				holds = false;
				break;
			}
			// Parameters as version 1 numbers: a Float its value, a Bool or Trigger 1 when set.
			const GraphParameterValue& parameter = context.Parameters[static_cast<size_t>(condition.Parameter)];
			const bool isFloat = context.Definition && static_cast<size_t>(condition.Parameter) < context.Definition->GetParameters().size()
				&& context.Definition->GetParameters()[static_cast<size_t>(condition.Parameter)].Type == GraphParameterType::Float;
			const float value = isFloat ? parameter.Float : (parameter.Bool ? 1.0f : 0.0f);
			switch (condition.TestMode)
			{
				case Mode::Greater: holds = value > condition.Threshold; break;
				case Mode::Less:    holds = value < condition.Threshold; break;
				case Mode::True:
				case Mode::Set:     holds = value != 0.0f; break;
				case Mode::False:   holds = value == 0.0f; break;
			}
		}
		*static_cast<bool*>(outValue) = holds;
	}

	void ParameterConditionsNode::ConsumeTriggers(GraphContext& context) const
	{
		for (const Condition& condition : m_Conditions)
		{
			if (condition.TestMode != Mode::Set || condition.Parameter < 0 || static_cast<size_t>(condition.Parameter) >= context.Parameters.size())
				continue;
			GraphParameterValue& parameter = context.Parameters[static_cast<size_t>(condition.Parameter)];
			parameter.Bool = false;
			parameter.Float = 0.0f;
		}
	}

	////////////////////////////////////////////////////////////////////////////////
	// Registration
	////////////////////////////////////////////////////////////////////////////////

	void RegisterStateConditionNodes(AnimationNodeRegistry& registry)
	{
		std::string error;
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<StateCompletedConditionNode>(StateCompletedConditionNode::c_TypeName, "Values/Bool/States",
				GraphValueType::Bool, "True once the state the transition leaves is done, early enough for the transition to end with it: from "
				"(1 - transition duration / state duration) of the state on (with no duration: when the state reaches its end or loops). "
				"In a transition's graph (or a state's)");
			descriptor.Prepare = PrepareInStateMachine;
			const bool registered = registry.Register(std::move(descriptor), &error);
			ST_CORE_VERIFY(registered, "{}", error);
		}
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<TimeConditionNode>(TimeConditionNode::c_TypeName, "Values/Bool/States", GraphValueType::Bool,
				"Compares the time of the state the transition leaves (or the state holding it) with Value (or Comparand): its fraction through the "
				"state, through its current sync event, or its seconds into the current loop");
			descriptor.Inputs.push_back({ "Value", GraphValueType::Float, false, "The value compared with (else Comparand)" });
			descriptor.Properties.push_back(AnimationNodeProperty::Enum("Type", { "PercentageThroughState", "PercentageThroughSyncEvent", "ElapsedTime" }, 0,
				"What of the state's time is compared"));
			descriptor.Properties.push_back(AnimationNodeProperty::Enum("Operator", { "LessThan", "LessThanEqual", "GreaterThan", "GreaterThanEqual" }, 0,
				"The comparison (the state's time on the left)"));
			descriptor.Properties.push_back(AnimationNodeProperty::Float("Comparand", 0.0f, -3600.0f, 3600.0f, "The value compared with when Value is unconnected"));
			descriptor.Prepare = PrepareInStateMachine;
			const bool registered = registry.Register(std::move(descriptor), &error);
			ST_CORE_VERIFY(registered, "{}", error);
		}
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<ParameterConditionsNode>(ParameterConditionsNode::c_TypeName, "Values/Bool/States",
				GraphValueType::Bool, "Version 1 transition conditions: true when every test holds (Float parameters Greater or Less than Threshold, "
				"Bool parameters True or False, Trigger parameters Set) and, with UseExitTime, the state reached its exit time (its loops plus "
				"its fraction; a looping state passes ExitTime + k for every loop when ExitTime is below 1). Triggers it tests with Set are "
				"consumed when its transition fires");
			descriptor.Properties.push_back(AnimationNodeProperty::Bool("UseExitTime", false, "Also wait for ExitTime"));
			descriptor.Properties.push_back(AnimationNodeProperty::Float("ExitTime", 1.0f, 0.0f, 1000.0f,
				"The state's normalized time (loops plus the fraction through it) the transition waits for"));
			descriptor.Properties.back().InactiveReason = [](const AnimationNodePropertyView& node)
			{
				return node.Get<bool>("UseExitTime", false) ? std::string() : std::string("UseExitTime is off");
			};
			AnimationNodeListDescriptor conditions;
			conditions.Name = "Conditions";
			conditions.Description = "Tests that must all hold";
			conditions.Fields.push_back(AnimationNodeProperty::Parameter("Parameter",
				GraphParameterTypeBit(GraphParameterType::Float) | GraphParameterTypeBit(GraphParameterType::Bool) | GraphParameterTypeBit(GraphParameterType::Trigger),
				false, "The parameter tested"));
			conditions.Fields.push_back(AnimationNodeProperty::Enum("Mode", { "Greater", "Less", "True", "False", "Set" }, 0,
				"Greater or Less than Threshold (Float), True or False (Bool), Set (Trigger, consumed when the transition fires)"));
			conditions.Fields.push_back(AnimationNodeProperty::Float("Threshold", 0.0f, -1.0e6f, 1.0e6f, "What Greater and Less compare with"));
			descriptor.Lists.push_back(std::move(conditions));
			descriptor.Prepare = PrepareInStateMachine;
			const bool registered = registry.Register(std::move(descriptor), &error);
			ST_CORE_VERIFY(registered, "{}", error);
		}
	}

}
