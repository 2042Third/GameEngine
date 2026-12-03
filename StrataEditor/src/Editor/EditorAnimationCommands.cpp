#include "Editor/AssetEdit.h"
#include "Editor/AssetFileAction.h"
#include "Editor/ClipSetupEdit.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/AnimationControllerUpgrade.h>
#include <Strata/Animation/AnimationPreview.h>
#include <Strata/Animation/AnimationSystem.h>
#include <Strata/Animation/Graph/AnimationGraphDefinition.h>
#include <Strata/Animation/Graph/AnimationGraphInstance.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		nlohmann::json ControllerSchemaProperties()
		{
			return {
				{ "parameters", { { "type", "array" }, { "description", "Parameters: [{\"Name\", \"Type\": \"Float\" | \"Bool\" | \"Trigger\", \"Default\": number or "
					"bool}]" } } },
				{ "states", { { "type", "array" }, { "description", "States: [{\"Name\", \"Clip\": animation clip handle (animation.info lists a model's clips) "
					"or null for the rest pose, \"Speed\" (default 1, negative plays backwards), \"Loop\" (default true), \"Events\": [{\"Name\", \"Time\": "
					"seconds into the clip}]}]" } } },
				{ "defaultState", StringSchema("The state the animator starts in (default: the first state)") },
				{ "transitions", { { "type", "array" }, { "description", "Transitions, tested after every update in order (from any state first): "
					"[{\"From\": state name, or \"AnyState\": true (with \"CanTransitionToSelf\"), \"To\", \"Conditions\": [{\"Parameter\", \"Mode\": "
					"\"Greater\" | \"Less\" (floats, with \"Threshold\") | \"True\" | \"False\" (bools) | \"Set\" (triggers, consumed when it fires)}], "
					"\"ExitTime\": the source state's normalized time to wait for (null: none), \"Duration\": cross-fade seconds}]" } } } };
		}

		// The content of a controller from command parameters over `base` (the sections the parameters leave out stay).
		std::optional<AnimationControllerData> ReadControllerParameters(const nlohmann::json& parameters, nlohmann::json base, std::string& outError)
		{
			const std::pair<const char*, const char*> names[] = { { "parameters", "Parameters" }, { "states", "States" }, { "defaultState", "DefaultState" },
				{ "transitions", "Transitions" } };
			for (const auto& [parameter, section] : names)
			{
				if (parameters.contains(parameter))
					base[section] = parameters[parameter];
			}
			if (!base.contains("Parameters"))
				base["Parameters"] = nlohmann::json::array();
			if (!base.contains("Transitions"))
				base["Transitions"] = nlohmann::json::array();
			if (!base.contains("DefaultState") && base.contains("States") && base["States"].is_array() && !base["States"].empty()
				&& base["States"][0].is_object() && base["States"][0].contains("Name"))
				base["DefaultState"] = base["States"][0]["Name"];
			return AnimationController::DataFromJson(base, &outError);
		}

		// Every state's clip must be an animation clip the asset manager knows.
		bool CheckStateClips(const AnimationControllerData& data, std::string& outError)
		{
			for (const AnimationState& state : data.States)
			{
				if (state.Clip.IsValid() && AssetManager::GetAssetType(state.Clip) != AssetType::AnimationClip)
				{
					outError = fmt::format("State '{}': {} is not an animation clip (animation.info lists a model's clips)", state.Name, state.Clip.ToString());
					return false;
				}
			}
			return true;
		}

		nlohmann::json DescribeSkeleton(AssetHandle handle, const Skeleton& skeleton)
		{
			nlohmann::json joints = nlohmann::json::array();
			for (uint32_t joint = 0; joint < skeleton.GetJointCount(); joint++)
			{
				const JointIndex parent = skeleton.GetParents()[joint];
				joints.push_back({ { "name", skeleton.GetJointNames()[joint] },
					{ "parent", parent == c_NoJoint ? nlohmann::json(nullptr) : nlohmann::json(skeleton.GetJointNames()[parent]) } });
			}
			return { { "asset", UUIDToJson(handle) }, { "type", "Skeleton" }, { "jointCount", skeleton.GetJointCount() },
				{ "rootMotionJoint", skeleton.GetJointNames()[skeleton.GetRootMotionJoint()] }, { "joints", std::move(joints) } };
		}

		nlohmann::json DescribeClip(AssetHandle handle, const AnimationClip& clip, bool channels)
		{
			nlohmann::json result = { { "asset", UUIDToJson(handle) }, { "type", "AnimationClip" }, { "name", clip.GetName() }, { "duration", clip.GetDuration() },
				{ "channelCount", clip.GetChannels().size() }, { "keyCount", clip.GetKeyCount() }, { "joints", clip.GetTargetNames() } };
			if (channels)
			{
				nlohmann::json list = nlohmann::json::array();
				for (const AnimationChannel& channel : clip.GetChannels())
				{
					list.push_back({ { "joint", clip.GetTargetNames()[channel.Target] }, { "path", AnimationPathToString(channel.Path) },
						{ "interpolation", AnimationInterpolationToString(channel.Interpolation) }, { "keys", channel.KeyCount } });
				}
				result["channels"] = std::move(list);
			}
			return result;
		}

		nlohmann::json DescribeController(AssetHandle handle, const AnimationController& controller)
		{
			if (controller.IsGraph())
			{
				// A graph that does not compile (being edited) is described with its problem; compiledNodeCount is then 0.
				const AnimationGraphData& data = *controller.GetGraphData();
				const Ref<const AnimationGraphDefinition>& graph = controller.GetGraph();
				return { { "asset", UUIDToJson(handle) }, { "type", "AnimationController" }, { "version", AnimationController::c_GraphFormatVersion },
					{ "graph", data.ToJson(AnimationNodeRegistry::GetProcessRegistry()) }, { "nodeCount", data.GetNodeCount() },
					{ "compiledNodeCount", graph ? graph->GetNodes().size() : 0 }, { "compiles", graph != nullptr },
					{ "problem", controller.GetGraphProblem() } };
			}
			nlohmann::json clips = nlohmann::json::array();
			for (const AnimationState& state : controller.GetStates())
			{
				nlohmann::json clip = { { "state", state.Name }, { "clip", state.Clip.IsValid() ? UUIDToJson(state.Clip) : nlohmann::json(nullptr) } };
				if (Ref<AnimationClip> loaded = state.Clip.IsValid() ? AssetManager::LoadAssetSync<AnimationClip>(state.Clip) : nullptr)
				{
					clip["name"] = loaded->GetName();
					clip["duration"] = loaded->GetDuration();
				}
				clips.push_back(std::move(clip));
			}
			return { { "asset", UUIDToJson(handle) }, { "type", "AnimationController" }, { "controller", AnimationController::DataToJson(controller.GetData()) },
				{ "clips", std::move(clips) } };
		}

		// A graph parameter's value as JSON: a number, a bool, an id (its hash as "#" and 16 hex digits: ids keep no names at
		// run time; animation.preview takes the same text back), a vector [x, y, z], or a target (null while unset).
		nlohmann::json DescribeGraphParameter(GraphParameterType type, const GraphParameterValue& value)
		{
			switch (type)
			{
				case GraphParameterType::Float: return value.Float;
				case GraphParameterType::Bool:
				case GraphParameterType::Trigger: return value.Bool;
				case GraphParameterType::ID: return value.ID == c_NoAnimationID ? nlohmann::json(nullptr) : nlohmann::json(fmt::format("#{:016X}", value.ID));
				case GraphParameterType::Vector: return nlohmann::json::array({ value.Vector.x, value.Vector.y, value.Vector.z });
				case GraphParameterType::Target:
				{
					if (!value.Target.IsSet())
						return nullptr;
					const glm::vec3& position = value.Target.Transform.Translation;
					nlohmann::json target = { { "position", { position.x, position.y, position.z } } };
					if (value.Target.TargetKind == AnimationTarget::Kind::Joint)
						target["joint"] = fmt::format("{:016X}", value.Target.Joint);
					return target;
				}
			}
			return nullptr;
		}

		// An id's hash as animation.info reports it ("#" and 16 hex digits).
		std::optional<AnimationID> ParseIDHash(std::string_view text)
		{
			if (text.size() != 17 || text[0] != '#')
				return std::nullopt;
			AnimationID id = 0;
			for (const char digit : text.substr(1))
			{
				uint64_t value = 0;
				if (digit >= '0' && digit <= '9')
					value = static_cast<uint64_t>(digit - '0');
				else if (digit >= 'A' && digit <= 'F')
					value = static_cast<uint64_t>(digit - 'A' + 10);
				else if (digit >= 'a' && digit <= 'f')
					value = static_cast<uint64_t>(digit - 'a' + 10);
				else
					return std::nullopt;
				id = (id << 4) | value;
			}
			return id;
		}

		// A preview's graph parameter values from a command's object {name: value}: numbers are Float, booleans Bool (also
		// for triggers), strings ID (a name, or a hash as animation.info reports it: "#" and 16 hex digits) and [x, y, z]
		// arrays Vector parameters. False with the reason for other values.
		bool ReadPreviewParameters(const nlohmann::json& values, std::vector<AnimationPreviewParameter>& outParameters, std::string& outError)
		{
			if (!values.is_object())
			{
				outError = "Parameter 'parameters' must be an object of parameter names and values";
				return false;
			}
			for (const auto& [name, value] : values.items())
			{
				AnimationPreviewParameter parameter;
				parameter.Name = name;
				if (value.is_boolean())
				{
					parameter.Type = GraphParameterType::Bool;
					parameter.Value.Bool = value.get<bool>();
				}
				else if (value.is_number())
				{
					parameter.Type = GraphParameterType::Float;
					parameter.Value.Float = value.get<float>();
				}
				else if (value.is_string())
				{
					parameter.Type = GraphParameterType::ID;
					const std::string text = value.get<std::string>();
					const std::optional<AnimationID> hash = ParseIDHash(text);
					parameter.Value.ID = hash ? *hash : MakeAnimationID(text);
				}
				else if (value.is_array() && value.size() == 3 && value[0].is_number() && value[1].is_number() && value[2].is_number())
				{
					parameter.Type = GraphParameterType::Vector;
					parameter.Value.Vector = glm::vec3(value[0].get<float>(), value[1].get<float>(), value[2].get<float>());
				}
				else
				{
					outError = fmt::format("Parameter 'parameters': '{}' must be a number, a boolean, an id (text) or a vector [x, y, z]", name);
					return false;
				}
				outParameters.push_back(std::move(parameter));
			}
			return true;
		}

		// An entity's Animator: its assets and, while the scene plays, what it plays.
		nlohmann::json DescribeAnimator(EditorContext& context, Entity entity)
		{
			const AnimatorComponent& component = entity.GetComponent<AnimatorComponent>();
			auto handleOrNull = [](AssetHandle handle) { return handle.IsValid() ? UUIDToJson(handle) : nlohmann::json(nullptr); };
			nlohmann::json result = { { "entity", UUIDToJson(entity.GetUUID()) }, { "skeleton", handleOrNull(component.Skeleton) },
				{ "controller", handleOrNull(component.Controller) }, { "clip", handleOrNull(component.Clip) }, { "playing", false } };
			AnimationSystem* system = context.GetActiveScene()->GetSystem<AnimationSystem>();
			if (!system || !system->FindInstance(entity))
				return result;
			result["playing"] = true;
			if (const AnimationGraphInstance* graph = system->FindGraphInstance(entity))
			{
				// A graph: every parameter with its value, and the nodes its latest update ran (by document id, in order).
				const AnimationGraphDefinition& definition = graph->GetDefinition();
				nlohmann::json parameters = nlohmann::json::object();
				for (size_t index = 0; index < definition.GetParameters().size(); index++)
					parameters[definition.GetParameters()[index].Name] = DescribeGraphParameter(definition.GetParameters()[index].Type, graph->GetParameters()[index]);
				nlohmann::json nodes = nlohmann::json::array();
				for (const GraphNodeIndex node : graph->GetActiveNodes())
					nodes.push_back(definition.GetNode(node).Path);
				result["graph"] = true;
				// A graph with a state machine reports the state of its outermost machine as version 1 controllers do.
				if (const std::optional<std::string> state = system->GetCurrentState(entity); state && !state->empty())
				{
					result["state"] = *state;
					result["normalizedTime"] = system->GetNormalizedTime(entity);
					result["inTransition"] = system->IsInTransition(entity);
				}
				result["parameters"] = std::move(parameters);
				result["activeNodes"] = std::move(nodes);
				result["events"] = graph->GetSampledEvents().GetCount();
				// Nodes that cannot do their work (a Clip node whose clip is missing plays nothing).
				nlohmann::json problems = nlohmann::json::array();
				for (const AnimationGraphNodeProblem& problem : graph->GetProblems())
					problems.push_back({ { "node", definition.GetNode(problem.Node).Path }, { "message", problem.Message } });
				result["problems"] = std::move(problems);
				return result;
			}
			const std::optional<std::string> state = system->GetCurrentState(entity);
			nlohmann::json parameters = nlohmann::json::object();
			for (const AnimatorParameterValue& parameter : system->GetParameters(entity))
				parameters[parameter.Name] = parameter.Type == AnimationParameterType::Float ? nlohmann::json(parameter.Value) : nlohmann::json(parameter.Value != 0.0f);
			result["state"] = state.value_or(std::string());
			result["normalizedTime"] = system->GetNormalizedTime(entity);
			result["inTransition"] = system->IsInTransition(entity);
			result["parameters"] = std::move(parameters);
			return result;
		}

	}

	void RegisterAnimationCommands(EditorCommandRegistry& registry)
	{
		nlohmann::json createProperties = ControllerSchemaProperties();
		createProperties["path"] = StringSchema("Path relative to the asset directory, e.g. \"Animations/Hero.stanimator\"");
		registry.Register({ "animation.createController",
			"Creates an animation controller asset (.stanimator): parameters, states (each plays an animation clip), transitions between them (conditions "
			"on parameters, exit times, cross-fades) and events, which an Animator component plays (its Controller property). Returns the new asset and "
			"its content as animation.info describes it.",
			{ { "type", "object" }, { "properties", std::move(createProperties) }, { "additionalProperties", false }, { "required", { "path", "states" } } },
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				const std::string path = arguments.GetString("path");
				if (!arguments.IsValid())
					return arguments.Fail();
				std::string error;
				const std::optional<AnimationControllerData> data = ReadControllerParameters(parameters, nlohmann::json::object(), error);
				if (!data)
					return EditorCommandResult::InvalidParameters(fmt::format("Invalid animation controller: {}", error));
				if (!CheckStateClips(*data, error))
					return EditorCommandResult::InvalidParameters(error);
				const std::optional<std::string> document = AssetEdit::BuildControllerDocument(*data, &error);
				if (!document)
					return EditorCommandResult::InvalidParameters(fmt::format("Invalid animation controller: {}", error));
				const AssetHandle handle = assets->CreateNativeAsset(path, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(document->data()), document->size()), &error);
				if (!handle.IsValid())
					return EditorCommandResult::Fail(error);
				Ref<AnimationController> controller = AssetManager::LoadAssetSync<AnimationController>(handle);
				if (!controller)
					return EditorCommandResult::Fail(fmt::format("Loading the controller failed: {}", assets->GetAssetError(handle)));
				return EditorCommandResult::Ok(DescribeController(handle, *controller));
			} });

		nlohmann::json setProperties = ControllerSchemaProperties();
		setProperties["controller"] = AssetSchema("The animation controller: handle or path");
		registry.Register({ "animation.setController",
			"Replaces parts of an animation controller asset of the project: the given sections (parameters, states, defaultState, transitions; each "
			"replaces the whole list) while the others stay. One undo step; animators and previews use the new controller at once. Returns its content.",
			{ { "type", "object" }, { "properties", std::move(setProperties) }, { "additionalProperties", false }, { "required", { "controller" } } },
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				if (!context.GetAssetManager())
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "controller", AssetType::AnimationController);
				if (!arguments.IsValid())
					return arguments.Fail();
				Ref<AnimationController> current = AssetManager::LoadAssetSync<AnimationController>(handle);
				if (!current)
					return EditorCommandResult::Fail(fmt::format("Loading the controller failed: {}", context.GetAssetManager()->GetAssetError(handle)));
				if (current->IsGraph())
					return EditorCommandResult::InvalidParameters("The controller is an animation graph (version 2): it has no states, transitions or parameters of version 1 to set");
				std::string error;
				const std::optional<AnimationControllerData> data = ReadControllerParameters(parameters, AnimationController::DataToJson(current->GetData()), error);
				if (!data)
					return EditorCommandResult::InvalidParameters(fmt::format("Invalid animation controller: {}", error));
				if (!CheckStateClips(*data, error))
					return EditorCommandResult::InvalidParameters(error);
				EditorCommandError kind = EditorCommandError::Failed;
				const std::string name = fmt::format("Edit {}", context.GetAssetManager()->GetMetadata(handle)->Name);
				if (!AssetEdit::SetControllerData(context, handle, *data, name, {}, &error, &kind))
					return EditorCommandResult::Fail(error, kind);
				Ref<AnimationController> controller = AssetManager::LoadAssetSync<AnimationController>(handle);
				if (!controller)
					return EditorCommandResult::Fail(fmt::format("Loading the controller failed: {}", context.GetAssetManager()->GetAssetError(handle)));
				return EditorCommandResult::Ok(DescribeController(handle, *controller));
			} });

		registry.Register({ "animation.upgradeController",
			"Turns a version 1 animation controller of the project (a state machine of clips) into a version 2 animation graph: one StateMachine "
			"node whose states play their clips (Clip nodes) and whose transitions keep their cross-fades, conditions, exit times and trigger "
			"consumption (ParameterConditions nodes); transitions from any state are tested first, as before. A state with events by time "
			"(footsteps scripts and sounds listen for) gets an animation clip setup (.stclip, next to the controller, named <controller>.<state>) "
			"carrying them as an ID track \"Events\", which its Clip node plays: the graph emits the same events. One undo step (the setups and the "
			"controller). Returns the controller as animation.info describes it, clipSetups ([{state, path, handle, events}]) and notes (what the "
			"graph plays differently: a state's cross-fade into itself fades it in over a frozen pose of what played, cross-fades are at most "
			"10 s, events past the end of their clip never played and are left out). Refuses controllers that are graphs already.",
			ObjectSchema({ { "controller", AssetSchema("The animation controller: handle or path") } }, { "controller" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "controller", AssetType::AnimationController);
				if (!arguments.IsValid())
					return arguments.Fail();
				const std::optional<AssetMetadata> metadata = assets->GetMetadata(handle);
				if (!metadata)
					return EditorCommandResult::InvalidParameters(fmt::format("{} is not an asset of the project", handle.ToString()));
				Ref<AnimationController> current = AssetManager::LoadAssetSync<AnimationController>(handle);
				if (!current)
					return EditorCommandResult::Fail(fmt::format("Loading the controller failed: {}", assets->GetAssetError(handle)));
				if (current->IsGraph())
					return EditorCommandResult::InvalidParameters("The controller is an animation graph (version 2) already");
				const AnimationControllerData& data = current->GetData();

				// The clip setups carrying the states' events, holding only what fits their clips (version 1 never reaches events
				// past a clip's end, and the setups' commands refuse them).
				std::vector<std::string> notes;
				std::vector<AnimationControllerUpgrade::StateClipSetup> setups = AnimationControllerUpgrade::PlanClipSetups(data);
				std::string error;
				EditorCommandError kind = EditorCommandError::Failed;
				for (AnimationControllerUpgrade::StateClipSetup& setup : setups)
				{
					const std::string& state = data.States[setup.State].Name;
					const std::optional<float> duration = ClipSetupEdit::GetClipDuration(setup.Data.Clip, &error, &kind);
					if (!duration)
						return EditorCommandResult::Fail(fmt::format("The clip of state {}: {}", state, error), kind);
					std::vector<AnimationClipEvent>& events = setup.Data.Tracks.front().Events;
					const size_t count = events.size();
					std::erase_if(events, [&](const AnimationClipEvent& event) { return event.StartTime > *duration; });
					if (events.size() != count)
					{
						notes.push_back(fmt::format("{} events of state {} lie past the end of its clip ({} s): version 1 never played them, and the "
							"clip setup leaves them out", count - events.size(), state, *duration));
					}
					if (!ClipSetupEdit::CheckEventTimes(setup.Data, *duration, &error))
						return EditorCommandResult::Fail(fmt::format("The events of state {}: {}", state, error));
				}

				// The setups first (the graph names them by handle), next to the controller; any failure takes them back.
				const std::string folder = metadata->Path.find('/') == std::string::npos ? std::string() : metadata->Path.substr(0, metadata->Path.rfind('/'));
				const std::string stem = FileSystem::ToUTF8(FileSystem::FromUTF8(metadata->Path).stem());
				std::vector<AssetHandle> created;
				std::vector<std::string> paths;
				auto discard = [&]()
				{
					for (const std::string& path : paths)
					{
						TrashedAssets trashed;
						std::string trashError;
						if (!assets->MoveToTrash(path, trashed, &trashError))
							ST_WARN("animation.upgradeController: '{}' stays in the project: {}", path, trashError);
					}
				};
				for (const AnimationControllerUpgrade::StateClipSetup& setup : setups)
				{
					const std::string& state = data.States[setup.State].Name;
					const std::optional<std::string> document = ClipSetupEdit::BuildDocument(setup.Data, &error);
					if (!document)
					{
						discard();
						return EditorCommandResult::Fail(fmt::format("The clip setup of state {}: {}", state, error));
					}
					const std::string path = MakeUniqueAssetPath(*assets, folder, fmt::format("{}.{}", stem, state), GetNativeAssetExtension(AssetType::AnimationClipSetup),
						fmt::format("{}.State{}", stem, setup.State));
					const AssetHandle setupHandle = assets->CreateNativeAsset(path, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(document->data()), document->size()), &error);
					if (!setupHandle.IsValid())
					{
						discard();
						return EditorCommandResult::Fail(error);
					}
					created.push_back(setupHandle);
					paths.push_back(path);
				}

				const AnimationControllerUpgrade::Result upgrade = AnimationControllerUpgrade::Upgrade(data, created);
				notes.insert(notes.end(), upgrade.Notes.begin(), upgrade.Notes.end());
				Ref<AnimationController> upgraded = AnimationController::Deserialize(
					std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(upgrade.Document.data()), upgrade.Document.size()), &error);
				if (!upgraded || !upgraded->GetGraph())
				{
					discard();
					return EditorCommandResult::Fail(fmt::format("The controller does not convert to a graph: {}", upgraded ? upgraded->GetGraphProblem() : error));
				}
				const std::string name = fmt::format("Upgrade {}", metadata->Name);
				Scope<AssetDocumentAction> controllerStep = AssetEdit::WriteControllerDocument(context, handle, upgrade.Document, name, {}, &error, &kind);
				if (!controllerStep)
				{
					discard();
					return EditorCommandResult::Fail(error, kind);
				}
				Scope<EditorActionGroup> step = CreateScope<EditorActionGroup>(name);
				for (size_t index = 0; index < created.size(); index++)
					step->Add(CreateScope<AssetCreateAction>(*assets, fmt::format("Create {}", paths[index]), created[index], paths[index]));
				step->Add(std::move(controllerStep));
				context.GetUndoStack().Record(std::move(step));

				Ref<AnimationController> controller = AssetManager::LoadAssetSync<AnimationController>(handle);
				if (!controller)
					return EditorCommandResult::Fail(fmt::format("Loading the controller failed: {}", assets->GetAssetError(handle)));
				nlohmann::json result = DescribeController(handle, *controller);
				nlohmann::json clipSetups = nlohmann::json::array();
				for (size_t index = 0; index < created.size(); index++)
				{
					clipSetups.push_back({ { "state", data.States[setups[index].State].Name }, { "path", paths[index] }, { "handle", created[index].ToString() },
						{ "events", setups[index].Data.Tracks.front().Events.size() } });
				}
				result["clipSetups"] = std::move(clipSetups);
				result["notes"] = std::move(notes);
				return EditorCommandResult::Ok(std::move(result));
			} });

		registry.Register({ "animation.info",
			"Describes animation data. asset: a model (its skeleton and animation clips with names, durations and joints), a skeleton (its joints and "
			"parents), an animation clip (duration and channels) or an animation controller (parameters, states with their clips, transitions). "
			"entity: an entity's Animator (its assets and, while the scene plays, the current state, normalized time, whether it blends and the "
			"parameter values; for an animation graph controller: graph true, every parameter's value, the nodes its latest update ran (activeNodes, "
			"by node path), how many events it sampled and its problems (nodes that cannot do their work, such as a Clip node whose clip is missing: "
			"node path and message)).",
			ObjectSchema({ { "asset", AssetSchema("A model, skeleton, animation clip or animation controller: handle or path") },
				{ "entity", EntitySchema("An entity with an Animator component (instead of asset)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				if (arguments.Has("entity"))
				{
					const Entity entity = arguments.GetEntity(*context.GetActiveScene(), "entity");
					if (!arguments.IsValid())
						return arguments.Fail();
					if (!entity.HasComponent<AnimatorComponent>())
						return EditorCommandResult::InvalidParameters(fmt::format("'{}' has no Animator component", entity.GetName()));
					return EditorCommandResult::Ok(DescribeAnimator(context, entity));
				}
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::None);
				if (!arguments.IsValid())
					return arguments.Fail();
				const AssetType type = AssetManager::GetAssetType(handle);
				const Ref<AssetManagerBase>& manager = AssetManager::GetActive();
				switch (type)
				{
					case AssetType::Skeleton:
						if (Ref<Skeleton> skeleton = AssetManager::LoadAssetSync<Skeleton>(handle))
							return EditorCommandResult::Ok(DescribeSkeleton(handle, *skeleton));
						break;
					case AssetType::AnimationClip:
						if (Ref<AnimationClip> clip = AssetManager::LoadAssetSync<AnimationClip>(handle))
							return EditorCommandResult::Ok(DescribeClip(handle, *clip, true));
						break;
					case AssetType::AnimationController:
						if (Ref<AnimationController> controller = AssetManager::LoadAssetSync<AnimationController>(handle))
							return EditorCommandResult::Ok(DescribeController(handle, *controller));
						break;
					case AssetType::Model:
					{
						// The model's own animation data: its sub-assets.
						nlohmann::json skeletons = nlohmann::json::array();
						nlohmann::json clips = nlohmann::json::array();
						for (const AssetMetadata& metadata : manager->GetAllMetadata())
						{
							if (metadata.Parent != handle)
								continue;
							if (metadata.Type == AssetType::Skeleton)
							{
								if (Ref<Skeleton> skeleton = AssetManager::LoadAssetSync<Skeleton>(metadata.Handle))
									skeletons.push_back(DescribeSkeleton(metadata.Handle, *skeleton));
							}
							else if (metadata.Type == AssetType::AnimationClip)
							{
								if (Ref<AnimationClip> clip = AssetManager::LoadAssetSync<AnimationClip>(metadata.Handle))
									clips.push_back(DescribeClip(metadata.Handle, *clip, false));
							}
						}
						return EditorCommandResult::Ok({ { "asset", UUIDToJson(handle) }, { "type", "Model" }, { "skeletons", std::move(skeletons) },
							{ "clips", std::move(clips) } });
					}
					default:
						return EditorCommandResult::InvalidParameters(fmt::format("{} is a {}, not a model, skeleton, animation clip or animation controller",
							handle.ToString(), AssetTypeToString(type)));
				}
				return EditorCommandResult::Fail(fmt::format("Loading {} failed: {}", handle.ToString(), manager ? manager->GetAssetError(handle) : "no asset manager"));
			}, EditorCommandKind::Query, EditorCommandResults::Content, true });

		registry.Register(MayDefer({ "animation.preview",
			"Shows an animator of the edited scene posed while the scene does not play (the viewport and viewport.capture show it, skinned meshes "
			"and the parts attached to joints alike), without changing the scene: a state of its controller, a clip, or what it plays on start, at a "
			"time in seconds. An animator whose controller is an animation graph plays the graph from its start for the time, with the parameter "
			"values given (the others at their defaults); live: true keeps it playing on from there at the editor's frame rate. Answers once this "
			"request's pose is shown (its assets loaded). stop: true ends the entity's preview (or every preview without an entity).",
			ObjectSchema({ { "entity", EntitySchema("An entity with an Animator component") },
				{ "state", StringSchema("A state of the animator's controller (default: what it plays on start)") },
				{ "clip", AssetSchema("An animation clip to show instead of a state") },
				{ "time", NumberSchema("Seconds into the state or clip (default 0)") },
				{ "parameters", { { "type", "object" },
					{ "description", "Animation graph controllers: parameter values by name (numbers for Float, booleans for Bool and Trigger, text for "
						"ID: a name, or \"#\" and 16 hex digits as animation.info reports an id; [x, y, z] for Vector parameters)" },
					{ "additionalProperties", { { "type", { "number", "boolean", "string", "array" } }, { "items", { { "type", "number" } } },
						{ "minItems", 3 }, { "maxItems", 3 } } } } },
				{ "live", BoolSchema("Animation graph controllers: after the pose at the time, keep playing the graph at the editor's frame rate (default false)") },
				{ "stop", BoolSchema("End the preview instead") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const bool stop = arguments.GetBool("stop", false);
				if (context.IsPlaying())
					return EditorCommandResult::Fail("The scene plays: previews pose the edited scene (play.stop first)");
				if (stop && !arguments.Has("entity"))
				{
					if (!arguments.IsValid())
						return arguments.Fail();
					if (AnimationPreview* preview = context.FindAnimationPreview())
						preview->ClearAll();
					return EditorCommandResult::Ok({ { "stopped", true } });
				}
				const Entity entity = arguments.GetEntity(*context.GetEditScene(), "entity");
				AnimationPreview::Request request;
				request.State = arguments.GetString("state", std::string());
				request.Live = arguments.GetBool("live", false);
				if (arguments.Has("clip"))
					request.Clip = ResolveAsset(context, arguments, "clip", AssetType::AnimationClip);
				if (const auto values = parameters.find("parameters"); values != parameters.end())
				{
					std::string error;
					if (!ReadPreviewParameters(*values, request.Parameters, error))
						arguments.SetError(error);
				}
				double time = 0.0;
				if (const auto value = parameters.find("time"); value != parameters.end())
				{
					if (!value->is_number())
						arguments.SetError("Parameter 'time' must be a number");
					else
						time = value->get<double>();
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				if (stop)
				{
					if (AnimationPreview* preview = context.FindAnimationPreview())
						preview->Clear(entity);
					return EditorCommandResult::Ok({ { "entity", UUIDToJson(entity.GetUUID()) }, { "stopped", true } });
				}
				if (!entity.HasComponent<AnimatorComponent>())
					return EditorCommandResult::InvalidParameters(fmt::format("'{}' has no Animator component", entity.GetName()));
				if (!std::isfinite(time) || time < 0.0)
					return EditorCommandResult::InvalidParameters("time must be finite and not negative");
				// A state the loaded controller lacks is refused before the preview changes (one still loading is checked once
				// it is in, below, as are graphs, which take no state).
				if (!request.State.empty())
				{
					const AnimatorComponent& component = entity.GetComponent<AnimatorComponent>();
					const Ref<AssetManagerBase>& manager = AssetManager::GetActive();
					const Ref<Asset> loaded = manager && component.Controller.IsValid() ? manager->PeekLoadedAsset(component.Controller) : nullptr;
					if (loaded && loaded->GetType() == AssetType::AnimationController)
					{
						const AnimationController& controller = static_cast<const AnimationController&>(*loaded);
						if (!controller.IsGraph() && controller.FindState(request.State) == ~0u)
						{
							return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'state': the controller has no state '{}' (its states: {})",
								request.State, AnimationPreview::DescribeStates(controller)));
						}
					}
				}
				request.Time = static_cast<float>(time);
				std::string error;
				AnimationPreview& preview = context.GetAnimationPreview();
				if (!preview.Set(entity, request, &error))
					return EditorCommandResult::InvalidParameters(error);
				const UUID id = entity.GetUUID();
				const std::string state = request.State;
				return EditorCommandResult::Defer([id, state, time](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					AnimationPreview* preview = context.FindAnimationPreview();
					const Entity target = context.GetEditScene()->GetEntityByUUID(id);
					if (!preview || !target)
						return EditorCommandResult::Fail("The preview ended (the edited scene changed)");
					std::string reason;
					bool requestInvalid = false;
					switch (preview->GetStatus(target, &reason, &requestInvalid))
					{
						case AnimationPreview::Status::Posed:
							return EditorCommandResult::Ok({ { "entity", UUIDToJson(id) }, { "state", state }, { "time", time }, { "posed", true } });
						case AnimationPreview::Status::Failed:
							// A request that names what the animator does not have is the caller's to correct, not the editor's state.
							if (requestInvalid)
								return EditorCommandResult::InvalidParameters(fmt::format("The preview cannot be shown: {}", reason));
							return EditorCommandResult::Fail(fmt::format("The preview cannot be shown: {}", reason));
						case AnimationPreview::Status::None:
							return EditorCommandResult::Fail("The preview was stopped");
						case AnimationPreview::Status::Waiting:
							break;
					}
					return std::nullopt;
				});
			}, EditorCommandKind::Session }));
	}

}
