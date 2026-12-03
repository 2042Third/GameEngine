#include "stpch.h"
#include "Strata/Animation/AnimationControllerUpgrade.h"

#include "Strata/Animation/Graph/StateMachineNode.h"

#include <string>

namespace Strata
{

	namespace AnimationControllerUpgrade
	{

		namespace
		{

			// States sit in a grid in editors.
			constexpr uint32_t c_StatesPerRow = 4;
			constexpr float c_StateSpacingX = 240.0f;
			constexpr float c_StateSpacingY = 160.0f;

			std::string StateId(uint32_t state)
			{
				return fmt::format("State{}", state);
			}

			nlohmann::json ParameterJson(const AnimationParameter& parameter)
			{
				nlohmann::json json = { { "Name", parameter.Name }, { "Type", AnimationParameterTypeToString(parameter.Type) } };
				if (parameter.Type == AnimationParameterType::Float)
					json["Default"] = parameter.DefaultFloat;
				else if (parameter.Type == AnimationParameterType::Bool)
					json["Default"] = parameter.DefaultBool;
				return json;
			}

			nlohmann::json StateJson(const AnimationState& state, uint32_t index)
			{
				const std::string id = StateId(index);
				nlohmann::json node;
				if (state.Clip.IsValid())
				{
					node = { { "Id", id + "Clip" }, { "Type", "Clip" },
						{ "Properties", { { "Clip", state.Clip.ToString() }, { "Speed", state.Speed }, { "Loop", state.Loop } } } };
				}
				else
				{
					node = { { "Id", id + "Pose" }, { "Type", "ReferencePose" } };
				}
				const nlohmann::json link = { { "From", node["Id"] }, { "To", "$Result" }, { "Pin", "Pose" } };
				const nlohmann::json position = { static_cast<float>(index % c_StatesPerRow) * c_StateSpacingX, static_cast<float>(index / c_StatesPerRow) * c_StateSpacingY };
				return { { "Id", id }, { "Name", state.Name }, { "Position", position },
					{ "Graph", { { "Nodes", nlohmann::json::array({ std::move(node) }) }, { "Links", nlohmann::json::array({ link }) } } } };
			}

			nlohmann::json TransitionJson(const AnimationControllerData& data, const AnimationTransition& transition, uint32_t index, std::vector<std::string>& notes)
			{
				nlohmann::json conditions = nlohmann::json::array();
				for (const AnimationCondition& condition : transition.Conditions)
				{
					const std::string& parameter = condition.Parameter < data.Parameters.size() ? data.Parameters[condition.Parameter].Name : std::string();
					conditions.push_back({ { "Parameter", parameter }, { "Mode", AnimationConditionModeToString(condition.Mode) }, { "Threshold", condition.Threshold } });
				}
				nlohmann::json properties = { { "Conditions", std::move(conditions) }, { "UseExitTime", transition.ExitTime.has_value() } };
				if (transition.ExitTime)
					properties["ExitTime"] = *transition.ExitTime;
				const std::string id = fmt::format("Transition{}", index);
				const nlohmann::json node = { { "Id", id + "Conditions" }, { "Type", "ParameterConditions" }, { "Properties", std::move(properties) } };
				const nlohmann::json link = { { "From", id + "Conditions" }, { "To", "$Result" }, { "Pin", "Condition" } };

				const bool fromAny = transition.From == AnimationTransition::c_AnyState;
				const std::string from = fromAny ? std::string("any state") : data.States[transition.From].Name;
				const std::string& to = data.States[transition.To].Name;
				float duration = transition.Duration;
				if (duration > StateMachineNode::c_MaxTransitionDuration)
				{
					notes.push_back(fmt::format("The cross-fade from {} to {} takes {} s: transitions take at most {} s", from, to, duration,
						StateMachineNode::c_MaxTransitionDuration));
					duration = StateMachineNode::c_MaxTransitionDuration;
				}
				const bool toSelf = fromAny ? transition.CanTransitionToSelf : transition.From == transition.To;
				if (toSelf && duration > 0.0f)
					notes.push_back(fmt::format("The transition from {} to {} restarts {} at once (version 1 cross-fades a state into itself)", from, to, to));

				// Version 1 starts a state at its start and moves it from the next update on.
				nlohmann::json transitionProperties = { { "Duration", duration }, { "TimeMatch", "OffsetTimeInSeconds" }, { "TimeOffset", 0.0f } };
				if (fromAny)
					transitionProperties["CanTransitionToSelf"] = transition.CanTransitionToSelf;
				nlohmann::json json = { { "Id", id }, { "To", StateId(transition.To) }, { "Properties", std::move(transitionProperties) },
					{ "Graph", { { "Nodes", nlohmann::json::array({ node }) }, { "Links", nlohmann::json::array({ link }) } } } };
				if (fromAny)
					json["AnyState"] = true;
				else
					json["From"] = StateId(transition.From);
				return json;
			}

		}

		Result Upgrade(const AnimationControllerData& data)
		{
			Result result;
			nlohmann::json parameters = nlohmann::json::array();
			for (const AnimationParameter& parameter : data.Parameters)
				parameters.push_back(ParameterJson(parameter));

			nlohmann::json states = nlohmann::json::array();
			for (uint32_t index = 0; index < data.States.size(); index++)
			{
				const AnimationState& state = data.States[index];
				states.push_back(StateJson(state, index));
				if (!state.Events.empty())
				{
					result.EventsDropped.push_back(DroppedEvents { state.Name, static_cast<uint32_t>(state.Events.size()) });
					result.Notes.push_back(fmt::format("The {} events of state {} are dropped: graphs read events from clip documents (sync and "
						"animation events), not from controllers", state.Events.size(), state.Name));
				}
			}
			nlohmann::json transitions = nlohmann::json::array();
			for (uint32_t index = 0; index < data.Transitions.size(); index++)
				transitions.push_back(TransitionJson(data, data.Transitions[index], index, result.Notes));

			const uint32_t entry = data.DefaultState < data.States.size() ? data.DefaultState : 0;
			nlohmann::json machine = { { "Id", "StateMachine" }, { "Type", StateMachineNode::c_TypeName }, { "Properties", { { "GlobalTransitionsFirst", true } } },
				{ "StateMachine", { { "EntryState", StateId(entry) }, { "States", std::move(states) }, { "Transitions", std::move(transitions) } } } };
			const nlohmann::json link = { { "From", "StateMachine" }, { "To", "$Result" }, { "Pin", "Pose" } };
			result.Content = { { "Parameters", std::move(parameters) },
				{ "Graph", { { "Nodes", nlohmann::json::array({ std::move(machine) }) }, { "Links", nlohmann::json::array({ link }) } } } };
			return result;
		}

		nlohmann::json MakeDocument(nlohmann::json content)
		{
			return { { "Strata", { { "Format", "AnimationController" }, { "Version", AnimationController::c_GraphFormatVersion } } },
				{ "AnimationController", std::move(content) } };
		}

	}

}
