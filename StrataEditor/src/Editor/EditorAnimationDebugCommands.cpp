#include "Editor/AnimationDebugger.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/AnimationSystem.h>
#include <Strata/Animation/Graph/AnimationGraphDebug.h>
#include <Strata/Animation/Graph/AnimationGraphDefinition.h>
#include <Strata/Animation/Graph/AnimationGraphInstance.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		// The animator of the scene the commands act on (the running copy while playing), or the reason there is none.
		Entity ReadAnimator(EditorContext& context, CommandArguments& arguments, std::string& outError)
		{
			const Entity entity = arguments.GetEntity(*context.GetActiveScene(), "entity");
			if (!arguments.IsValid())
				return {};
			if (!entity.HasComponent<AnimatorComponent>())
			{
				outError = fmt::format("'{}' has no Animator component", entity.GetName());
				return {};
			}
			return entity;
		}

		// An animator whose recording is read: one of the active scene, or one that is gone (spawned by the game, which
		// stopped since, or destroyed) with a recording the debugger kept.
		struct RecordedAnimator
		{
			Entity Animator; // Null once it is gone
			UUID ID = UUID::Null();
			std::string Name;
		};

		RecordedAnimator ReadRecordedAnimator(EditorContext& context, CommandArguments& arguments, std::string& outError)
		{
			RecordedAnimator result;
			result.ID = arguments.GetUUID("entity");
			if (!arguments.IsValid() || !result.ID.IsValid())
				return result;
			if (context.GetActiveScene()->GetEntityByUUID(result.ID))
			{
				result.Animator = ReadAnimator(context, arguments, outError);
				result.Name = result.Animator ? result.Animator.GetName() : std::string();
				return result;
			}
			const AnimationDebugger::Recording* recording = context.GetAnimationDebugger().FindRecordingEntry(result.ID);
			if (!recording)
			{
				arguments.SetError(fmt::format("Parameter 'entity': no entity {} in the scene, and no recording of one", result.ID.ToString()));
				return result;
			}
			result.Name = recording->Name;
			return result;
		}

		AnimationSystem* FindRunningAnimation(EditorContext& context)
		{
			return context.IsPlaying() ? context.GetActiveScene()->GetSystem<AnimationSystem>() : nullptr;
		}

		// A value for a graph parameter of the type from JSON: Float a number, Bool a boolean, Trigger a boolean (true sets it,
		// false resets it), ID a name or a hash ("#" and 16 hex digits, as animation.debug and animation.info report ids), Vector [x, y, z], Target {"position": [x, y, z]} or null (unset).
		bool ReadGraphValue(GraphParameterType type, const nlohmann::json& json, GraphParameterValue& outValue)
		{
			const auto readVector = [](const nlohmann::json& array, glm::vec3& outVector)
			{
				if (!array.is_array() || array.size() != 3 || !array[0].is_number() || !array[1].is_number() || !array[2].is_number())
					return false;
				outVector = glm::vec3(array[0].get<float>(), array[1].get<float>(), array[2].get<float>());
				// Numbers beyond a float's range (1e39) become infinite.
				return std::isfinite(outVector.x) && std::isfinite(outVector.y) && std::isfinite(outVector.z);
			};
			switch (type)
			{
				case GraphParameterType::Float:
					if (!json.is_number())
						return false;
					outValue.Float = json.get<float>();
					return std::isfinite(outValue.Float);
				case GraphParameterType::Bool:
				case GraphParameterType::Trigger:
					if (!json.is_boolean())
						return false;
					outValue.Bool = json.get<bool>();
					return true;
				case GraphParameterType::ID:
					if (!json.is_string())
						return false;
				{
					const std::string text = json.get<std::string>();
					const std::optional<AnimationID> hash = ParseGraphIDHash(text);
					outValue.ID = hash ? *hash : (text.empty() ? c_NoAnimationID : MakeAnimationID(text));
					return true;
				}
				case GraphParameterType::Vector:
					return readVector(json, outValue.Vector);
				case GraphParameterType::Target:
					if (json.is_null())
					{
						outValue.Target = AnimationTarget();
						return true;
					}
					if (!json.is_object() || !json.contains("position") || !readVector(json["position"], outValue.Target.Transform.Translation))
						return false;
					outValue.Target.TargetKind = AnimationTarget::Kind::Transform;
					return true;
			}
			return false;
		}

		const char* DescribeExpectedValue(GraphParameterType type)
		{
			switch (type)
			{
				case GraphParameterType::Float: return "a number";
				case GraphParameterType::Bool: return "a boolean";
				case GraphParameterType::Trigger: return "a boolean (true sets the trigger, false resets it)";
				case GraphParameterType::ID: return "a name, or an id's hash (\"#\" and 16 hex digits)";
				case GraphParameterType::Vector: return "a vector [x, y, z]";
				case GraphParameterType::Target: return "a target {\"position\": [x, y, z]} or null";
			}
			return "a value";
		}

		// A state machine of version 1's parameter by its type (the animation system's IAnimatorControl).
		EditorCommandResult SetStateMachineParameter(AnimationSystem& system, Entity entity, const std::string& name, const nlohmann::json& value)
		{
			const std::vector<AnimatorParameterValue> parameters = system.GetParameters(entity);
			const auto parameter = std::find_if(parameters.begin(), parameters.end(), [&name](const AnimatorParameterValue& item) { return item.Name == name; });
			if (parameter == parameters.end())
				return EditorCommandResult::InvalidParameters(fmt::format("The controller of '{}' has no parameter '{}'", entity.GetName(), name));
			bool set = false;
			switch (parameter->Type)
			{
				case AnimationParameterType::Float:
					if (!value.is_number() || !std::isfinite(value.get<float>()))
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter '{}' is a Float: give a number", name));
					set = system.SetFloat(entity, name, value.get<float>());
					break;
				case AnimationParameterType::Bool:
					if (!value.is_boolean())
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter '{}' is a Bool: give a boolean", name));
					set = system.SetBool(entity, name, value.get<bool>());
					break;
				case AnimationParameterType::Trigger:
					if (!value.is_boolean())
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter '{}' is a Trigger: give a boolean", name));
					set = value.get<bool>() ? system.SetTrigger(entity, name) : system.ResetTrigger(entity, name);
					break;
			}
			if (!set)
				return EditorCommandResult::InvalidParameters(fmt::format("Parameter '{}' refuses the value {}", name, value.dump()));
			return EditorCommandResult::Ok({ { "entity", UUIDToJson(entity.GetUUID()) }, { "parameter", name },
				{ "type", AnimationParameterTypeToString(parameter->Type) }, { "value", value } });
		}

	}

	void RegisterAnimationDebugCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "animation.setParameter",
			"Sets a parameter of an animator in the running game (play mode): what a script's SetFloat, SetBool and SetTrigger do, for "
			"every parameter type of an animation graph. The value's form follows the parameter's type: a number (Float), a boolean (Bool; "
			"Trigger: true sets it, false resets it), a name or an id's hash as animation.debug reports it (ID), [x, y, z] (Vector), {\"position\": [x, y, z]} or null (Target). The "
			"running game takes it at its next update; play.stop discards it with the game. Outside play mode, animation.preview takes "
			"parameter values.",
			ObjectSchema({ { "entity", EntitySchema("An entity with an Animator component, in the running game") },
							   { "parameter", StringSchema("The name of a parameter of the animator's controller") },
							   { "value", { { "description", "The value, in the form of the parameter's type (see the command's description)" },
											  { "type", nlohmann::json::array({ "number", "boolean", "string", "array", "object", "null" }) } } } },
				{ "entity", "parameter", "value" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				std::string error;
				const Entity entity = ReadAnimator(context, arguments, error);
				const std::string name = arguments.GetString("parameter");
				// Not Has(), which takes null for missing: null clears a Target.
				if (!parameters.is_object() || !parameters.contains("value"))
					arguments.SetError("Missing parameter 'value'");
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!error.empty())
					return EditorCommandResult::InvalidParameters(std::move(error));
				AnimationSystem* system = FindRunningAnimation(context);
				if (!system)
					return EditorCommandResult::Fail("The scene is not playing: parameters are set in the running game (play.start first; animation.preview "
						"shows a graph with parameter values while editing)");
				const nlohmann::json& value = parameters["value"];
				const AnimationGraphInstance* graph = system->FindGraphInstance(entity);
				if (!graph)
				{
					const AnimatorComponent& animator = entity.GetComponent<AnimatorComponent>();
					AssetManagerBase* manager = context.GetActiveScene()->GetAssetManager();
					const Ref<AnimationController> controller = manager && animator.Controller.IsValid() ? manager->GetAsset<AnimationController>(animator.Controller) : nullptr;
					if (!controller)
						return EditorCommandResult::Fail(fmt::format("The animation controller of '{}' is not loaded (or it has none)", entity.GetName()));
					if (controller->IsGraph())
						return EditorCommandResult::Fail(fmt::format("The animation graph of '{}' is not running yet (inactive, or its assets are loading)", entity.GetName()));
					return SetStateMachineParameter(*system, entity, name, value);
				}
				const AnimationGraphDefinition& definition = graph->GetDefinition();
				const int32_t index = definition.FindParameter(name);
				if (index < 0)
					return EditorCommandResult::InvalidParameters(fmt::format("The graph of '{}' has no parameter '{}'", entity.GetName(), name));
				const GraphParameterType type = definition.GetParameters()[static_cast<size_t>(index)].Type;
				GraphParameterValue graphValue;
				if (!ReadGraphValue(type, value, graphValue))
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter '{}' is {} {}: give {}", name,
						type == GraphParameterType::ID ? "an" : "a", GraphParameterTypeToString(type), DescribeExpectedValue(type)));
				if (!system->SetGraphParameterValue(entity, name, type, graphValue))
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter '{}' refuses the value {}", name, value.dump()));
				return EditorCommandResult::Ok({ { "entity", UUIDToJson(entity.GetUUID()) }, { "parameter", name }, { "type", GraphParameterTypeToString(type) },
					{ "value", DescribeGraphValue(type, graph->GetParameters()[static_cast<size_t>(index)]) } });
			}, EditorCommandKind::Session });

		registry.Register({ "animation.record",
			fmt::format("Records the updates of an animator's animation graph in the running game (the graph debugger's recorder): action start "
				"keeps the last `updates` updates (each: the nodes that ran with their weights and times, the state machines, the parameters, the "
				"pose tasks with their times and the events), replacing an earlier recording of the animator; stop ends it. Large graphs keep "
				"fewer updates (a recording takes at most {} MiB: the answer's capacity and bytes say what it got); up to {} recordings are kept, "
				"within {} MiB, stopped ones dropped oldest first, and start fails while recordings under way leave no room. A recording stays "
				"after play stops, until the project closes, also of an animator the game spawned: animation.debug reads its updates by the "
				"entity's id, and the Graph Debugger panel scrubs them.", AnimationGraphRecording::c_MaxBytes >> 20, AnimationDebugger::c_MaxRecordings,
				AnimationDebugger::c_MaxBytes >> 20),
			ObjectSchema({ { "entity", EntitySchema("An entity with an Animator component whose controller is an animation graph") },
							   { "action", { { "type", "string" }, { "enum", nlohmann::json::array({ "start", "stop" }) },
											   { "description", "start or stop recording" } } },
							   { "updates", IntegerSchema("start: how many of the latest updates the recording keeps (default 600)", 1,
												AnimationGraphRecording::c_MaxCapacity) } },
				{ "entity", "action" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				std::string error;
				const std::string action = arguments.GetString("action");
				const int64_t updates = arguments.GetInt("updates", AnimationGraphRecording::c_DefaultCapacity, 1, AnimationGraphRecording::c_MaxCapacity);
				if (arguments.IsValid() && action != "start" && action != "stop")
					arguments.SetError(fmt::format("Parameter 'action' must be \"start\" or \"stop\", not \"{}\"", action));
				// Stopping also reaches animators that are gone (spawned by the game) through their recordings.
				RecordedAnimator animator;
				if (arguments.IsValid() && action == "stop")
					animator = ReadRecordedAnimator(context, arguments, error);
				else
					animator.Animator = ReadAnimator(context, arguments, error);
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!error.empty())
					return EditorCommandResult::InvalidParameters(std::move(error));
				AnimationDebugger& debugger = context.GetAnimationDebugger();
				if (action == "start")
				{
					const Entity entity = animator.Animator;
					if (!FindRunningAnimation(context))
						return EditorCommandResult::Fail("The scene is not playing: animators are recorded in the running game (play.start first)");
					const Ref<AnimationGraphRecording> recording = debugger.StartRecording(*context.GetActiveScene(), entity, static_cast<uint32_t>(updates), error);
					if (!recording)
						return EditorCommandResult::Fail(std::move(error));
					return EditorCommandResult::Ok({ { "entity", UUIDToJson(entity.GetUUID()) }, { "recording", true }, { "capacity", recording->GetCapacity() },
						{ "bytes", recording->GetMemoryBytes() }, { "allRecordingsBytes", debugger.GetMemoryBytes() } });
				}
				// Stopped by play.stop already (or with its animator), the recording is kept: stopping answers what it has.
				Ref<AnimationGraphRecording> recording = animator.Animator && FindRunningAnimation(context)
					? debugger.StopRecording(*context.GetActiveScene(), animator.Animator) : nullptr;
				if (!recording)
					recording = debugger.FindRecording(animator.ID);
				if (!recording)
					return EditorCommandResult::Fail(fmt::format("'{}' is not being recorded (animation.record with action start first)", animator.Name));
				recording->SetActive(false);
				return EditorCommandResult::Ok({ { "entity", UUIDToJson(animator.ID) }, { "recording", false }, { "updates", recording->GetCount() },
					{ "recorded", recording->GetRecordedCount() }, { "capacity", recording->GetCapacity() } });
			}, EditorCommandKind::Session });

		registry.Register({ "animation.debug",
			"What an animator's animation graph did in an update (the graph debugger's view): the parameters as the update began, with "
			"consumedTriggers naming the Triggers it consumed (set as it began, reset by a transition or a clip's reset), the nodes that ran "
			"(id as animgraph.* takes it, path, type, weight: their share of the pose, time, duration and syncTime {event, percent} for pose "
			"nodes, value for value nodes), the state machines (active state, time in it, the states' weights, transitions under way with "
			"progress), the pose tasks with their times, the events (status Entered, Continued or Exited), rootMotion and worldTransform "
			"(translation, rotation as a quaternion [x, y, z, w]). Without update: the running game's latest update (play mode; "
			"currentUpdate is the animation system's, to compare with the snapshot's update). With update: an update of the animator's "
			"recording (animation.record), also after play stopped and of an animator the game spawned: 0 the oldest kept, -1 the newest.",
			ObjectSchema({ { "entity", EntitySchema("An entity with an Animator component whose controller is an animation graph (with update: also "
								"the id of one that is gone, recorded while the game ran)") },
				{ "update", IntegerSchema("An update of the animator's recording: 0 the oldest kept, negative counts from the newest (-1)", -static_cast<int64_t>(AnimationGraphRecording::c_MaxCapacity),
								static_cast<int64_t>(AnimationGraphRecording::c_MaxCapacity) - 1) } },
				{ "entity" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				std::string error;
				const bool recorded = arguments.Has("update");
				const int64_t update = arguments.GetInt("update", -1, -static_cast<int64_t>(AnimationGraphRecording::c_MaxCapacity),
					static_cast<int64_t>(AnimationGraphRecording::c_MaxCapacity) - 1);
				// A recorded update is also read of an animator that is gone (spawned by the game).
				RecordedAnimator animator;
				if (recorded)
					animator = ReadRecordedAnimator(context, arguments, error);
				else
				{
					animator.Animator = ReadAnimator(context, arguments, error);
					animator.ID = animator.Animator ? animator.Animator.GetUUID() : UUID::Null();
					animator.Name = animator.Animator ? animator.Animator.GetName() : std::string();
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!error.empty())
					return EditorCommandResult::InvalidParameters(std::move(error));
				const Entity entity = animator.Animator;
				const nlohmann::json id = UUIDToJson(animator.ID);
				if (recorded)
				{
					const Ref<AnimationGraphRecording> recording = context.GetAnimationDebugger().FindRecording(animator.ID);
					if (!recording || recording->GetCount() == 0)
						return EditorCommandResult::InvalidParameters(fmt::format("'{}' has no recorded updates (animation.record with action start, then let the "
							"game run)", animator.Name));
					const int64_t count = recording->GetCount();
					const int64_t index = update < 0 ? count + update : update;
					if (index < 0 || index >= count)
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'update' must be from {} to {}: the recording keeps {} updates",
							-count, count - 1, count));
					nlohmann::json result = DescribeGraphSnapshot(recording->Get(static_cast<uint32_t>(index)));
					result["entity"] = id;
					result["recording"] = { { "index", index }, { "count", count }, { "active", recording->IsActive() } };
					return EditorCommandResult::Ok(std::move(result));
				}
				AnimationSystem* system = FindRunningAnimation(context);
				if (!system)
					return EditorCommandResult::Fail("The scene is not playing: the latest update is the running game's (play.start first; a recording's "
						"updates stay readable with update)");
				// A debugged animator's snapshot of its update, else one taken now of what its update left (task times only for
				// debugged animators).
				nlohmann::json result;
				if (const AnimationGraphSnapshot* snapshot = system->FindGraphSnapshot(entity))
					result = DescribeGraphSnapshot(*snapshot);
				else
				{
					AnimationGraphSnapshot captured;
					if (!system->CaptureGraphSnapshot(entity, captured))
						return EditorCommandResult::Fail(fmt::format("'{}' plays no animation graph (its Animator has no graph controller, is inactive, or its "
							"graph is still loading)", entity.GetName()));
					result = DescribeGraphSnapshot(captured);
				}
				// The animation system's latest update, for agents to compare with the snapshot's own ("update").
				result["currentUpdate"] = system->GetUpdateIndex();
				result["entity"] = id;
				return EditorCommandResult::Ok(std::move(result));
			}, EditorCommandKind::Query, EditorCommandResults::Session });
	}

}
