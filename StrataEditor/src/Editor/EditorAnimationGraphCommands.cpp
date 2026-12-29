#include "Editor/AnimationGraphEdit.h"
#include "Editor/AnimationGraphMovement.h"
#include "Editor/AnimationGraphValidation.h"
#include "Editor/AssetEdit.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/PlayerStrafe.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Graph/AnimationGraphDefinition.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		const char* GetRoleName(AnimationPropertyRole role)
		{
			switch (role)
			{
				case AnimationPropertyRole::Value: return "Value";
				case AnimationPropertyRole::Parameter: return "Parameter";
				case AnimationPropertyRole::BoneMask: return "BoneMask";
				case AnimationPropertyRole::Joint: return "Joint";
				case AnimationPropertyRole::EventID: return "EventID";
			}
			return "Value";
		}

		const char* GetGraphRoleName(AnimationGraphRole role)
		{
			switch (role)
			{
				case AnimationGraphRole::Root: return "Root";
				case AnimationGraphRole::State: return "State";
				case AnimationGraphRole::Transition: return "Transition";
			}
			return "Root";
		}

		nlohmann::json DescribePins(std::span<const AnimationPinDescriptor> pins)
		{
			nlohmann::json list = nlohmann::json::array();
			for (const AnimationPinDescriptor& pin : pins)
			{
				list.push_back({ { "name", pin.Name }, { "type", GraphValueTypeToString(pin.Type) }, { "required", pin.Required },
					{ "description", pin.Description } });
			}
			return list;
		}

		nlohmann::json DescribeProperties(std::span<const AnimationNodePropertyDescriptor> properties)
		{
			nlohmann::json list = nlohmann::json::array();
			for (const AnimationNodePropertyDescriptor& property : properties)
			{
				nlohmann::json described = DescribeProperty(property.Info);
				described["default"] = PropertyValueToJson(property.Info, property.Default);
				described["role"] = GetRoleName(property.Role);
				if (property.Role != AnimationPropertyRole::Value)
					described["allowEmpty"] = property.AllowEmpty;
				list.push_back(std::move(described));
			}
			return list;
		}

		nlohmann::json DescribeLists(std::span<const AnimationNodeListDescriptor> lists)
		{
			nlohmann::json list = nlohmann::json::array();
			for (const AnimationNodeListDescriptor& descriptor : lists)
			{
				list.push_back({ { "name", descriptor.Name }, { "displayName", descriptor.DisplayName }, { "description", descriptor.Description },
					{ "maxItems", descriptor.MaxItems }, { "fields", DescribeProperties(descriptor.Fields) } });
			}
			return list;
		}

		// A node type as agents and the graph editor read it from the registry.
		nlohmann::json DescribeNodeType(const AnimationNodeDescriptor& descriptor)
		{
			nlohmann::json type = { { "name", descriptor.Name }, { "displayName", descriptor.DisplayName }, { "category", descriptor.Category },
				{ "description", descriptor.Description }, { "output", GraphValueTypeToString(descriptor.Output) }, { "inputs", DescribePins(descriptor.Inputs) },
				{ "properties", DescribeProperties(descriptor.Properties) }, { "lists", DescribeLists(descriptor.Lists) },
				{ "isStateMachine", descriptor.IsStateMachine } };
			if (descriptor.DynamicInputs)
			{
				const AnimationDynamicPins& dynamic = *descriptor.DynamicInputs;
				type["dynamicInputs"] = { { "prefix", dynamic.Prefix }, { "type", GraphValueTypeToString(dynamic.Type) }, { "min", dynamic.Min }, { "max", dynamic.Max },
					{ "required", dynamic.Required }, { "description", dynamic.Description }, { "properties", DescribeProperties(dynamic.Properties) } };
			}
			if (descriptor.IsStateMachine)
			{
				type["stateProperties"] = DescribeProperties(descriptor.StateProperties);
				type["stateLists"] = DescribeLists(descriptor.StateLists);
				type["stateResults"] = DescribePins(descriptor.StateResults);
				type["transitionProperties"] = DescribeProperties(descriptor.TransitionProperties);
				type["transitionLists"] = DescribeLists(descriptor.TransitionLists);
				type["transitionResults"] = DescribePins(descriptor.TransitionResults);
			}
			return type;
		}

		// One graph of a document as the canvas shows it: its results and its nodes with their pins and the links into them.
		nlohmann::json DescribeGraph(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t graph)
		{
			const AnimationFlowGraph& flow = data.Graphs[graph];
			nlohmann::json nodes = nlohmann::json::array();
			for (const AnimationGraphNode& node : flow.Nodes)
			{
				const AnimationNodeDescriptor* descriptor = registry.Find(node.Type);
				nlohmann::json inputs = nlohmann::json::array();
				if (descriptor)
				{
					for (uint32_t index = 0; index < descriptor->GetInputCount(node.DynamicInputs); index++)
					{
						const std::string pin = descriptor->GetInputName(index);
						const std::optional<AnimationNodeDescriptor::ResolvedPin> resolved = descriptor->FindInput(pin, node.DynamicInputs);
						nlohmann::json link = nullptr;
						for (const AnimationGraphLink& item : flow.Links)
						{
							if (item.To == node.Id && item.Pin == pin)
								link = item.From;
						}
						inputs.push_back({ { "pin", pin }, { "type", resolved ? GraphValueTypeToString(resolved->Type) : "Unknown" },
							{ "required", resolved && resolved->Required }, { "from", std::move(link) } });
					}
				}
				nodes.push_back({ { "id", node.Id }, { "type", node.Type }, { "name", node.Name.empty() && descriptor ? descriptor->DisplayName : node.Name },
					{ "position", { node.Position.x, node.Position.y } }, { "output", descriptor ? GraphValueTypeToString(descriptor->Output) : "Unknown" },
					{ "inputs", std::move(inputs) }, { "isStateMachine", node.StateMachine >= 0 } });
			}
			nlohmann::json results = nlohmann::json::array();
			for (const AnimationPinDescriptor& result : AnimationGraphEdit::GetGraphResults(data, registry, graph))
			{
				nlohmann::json link = nullptr;
				for (const AnimationGraphLink& item : flow.Links)
				{
					if (item.To == AnimationGraphData::c_ResultNode && item.Pin == result.Name)
						link = item.From;
				}
				results.push_back({ { "pin", result.Name }, { "type", GraphValueTypeToString(result.Type) }, { "required", result.Required }, { "from", std::move(link) } });
			}
			return { { "owner", AnimationGraphEdit::GetGraphOwner(data, graph) }, { "role", GetGraphRoleName(flow.Role) }, { "nodes", std::move(nodes) },
				{ "results", std::move(results) }, { "resultPosition", { flow.ResultPosition.x, flow.ResultPosition.y } }, { "comments", flow.Comments.size() } };
		}

		// What every graph command answers about the controller: whether its graph compiles, and why not.
		void DescribeCompilation(const AnimationController& controller, nlohmann::json& out)
		{
			out["compiles"] = controller.GetGraph() != nullptr;
			out["problem"] = controller.GetGraphProblem();
			out["nodeCount"] = controller.GetGraphData() ? controller.GetGraphData()->GetNodeCount() : 0;
		}

		// The graph controller a command names (InvalidParameters for a version 1 controller).
		Ref<AnimationController> LoadGraphController(EditorContext& context, CommandArguments& arguments, AssetHandle& outHandle, std::optional<EditorCommandResult>& outFailure)
		{
			outHandle = ResolveAsset(context, arguments, "controller", AssetType::AnimationController);
			if (!arguments.IsValid())
			{
				outFailure = arguments.Fail();
				return nullptr;
			}
			Ref<AnimationController> controller = AssetManager::LoadAssetSync<AnimationController>(outHandle);
			if (!controller)
			{
				const Ref<AssetManagerBase>& manager = AssetManager::GetActive();
				outFailure = EditorCommandResult::Fail(fmt::format("Loading the controller failed: {}", manager ? manager->GetAssetError(outHandle) : "no asset manager"));
				return nullptr;
			}
			if (!controller->IsGraph())
			{
				outFailure = EditorCommandResult::InvalidParameters("The controller is a state machine of version 1, not an animation graph: animation.setController edits it, "
					"animgraph.create makes a graph controller");
				return nullptr;
			}
			return controller;
		}

		// Writes an edit as one undo step and answers what it did.
		EditorCommandResult CommitGraphEdit(EditorContext& context, AssetHandle handle, const AnimationController& controller, AnimationGraphEdit::Result edit)
		{
			if (!edit.Success)
				return EditorCommandResult::Fail(edit.Error, edit.ErrorKind);
			const AnimationNodeRegistry& registry = AnimationNodeRegistry::GetProcessRegistry();
			// Assets the edit names anew must exist and be of a type their property takes (a clip setup where a clip is asked
			// for: AnimationNodeRegistry::AcceptsAssetType); references it keeps as they were are left to the Validation panel.
			const std::vector<AnimationGraphAssetReference> before = AnimationGraphValidation::FindAssetReferences(*controller.GetGraphData(), registry);
			for (const AnimationGraphAssetReference& reference : AnimationGraphValidation::FindAssetReferences(*edit.Data, registry))
			{
				if (std::find(before.begin(), before.end(), reference) != before.end())
					continue;
				const std::string problem = AnimationGraphValidation::CheckAssetReference(reference, registry, *context.GetAssetManager());
				if (!problem.empty())
					return EditorCommandResult::Fail(fmt::format("{}: {}", reference.Path, problem), EditorCommandError::InvalidParameters);
			}
			const std::optional<AssetMetadata> metadata = context.GetAssetManager()->GetMetadata(handle);
			const std::string name = fmt::format("{} in {}", edit.Description, metadata ? metadata->Name : handle.ToString());
			std::string error;
			EditorCommandError kind = EditorCommandError::Failed;
			if (!AssetEdit::SetControllerGraph(context, handle, *edit.Data, registry, name, &error, &kind))
				return EditorCommandResult::Fail(error, kind);
			Ref<AnimationController> edited = AssetManager::LoadAssetSync<AnimationController>(handle);
			if (!edited)
				return EditorCommandResult::Fail(fmt::format("Loading the controller failed: {}", context.GetAssetManager()->GetAssetError(handle)));
			nlohmann::json value = std::move(edit.Value);
			value["controller"] = UUIDToJson(handle);
			DescribeCompilation(*edited, value);
			return EditorCommandResult::Ok(std::move(value));
		}

		EditorCommandResult RunGraphEdit(EditorContext& context, std::string_view action, const nlohmann::json& parameters)
		{
			if (!context.GetAssetManager())
				return EditorCommandResult::Fail("No project is open (project.open or project.create)");
			CommandArguments arguments(parameters);
			AssetHandle handle;
			std::optional<EditorCommandResult> failure;
			Ref<AnimationController> controller = LoadGraphController(context, arguments, handle, failure);
			if (!controller)
				return *failure;
			nlohmann::json actionParameters = parameters;
			actionParameters.erase("controller");
			const AnimationNodeRegistry& registry = AnimationNodeRegistry::GetProcessRegistry();
			return CommitGraphEdit(context, handle, *controller, AnimationGraphEdit::Apply(*controller->GetGraphData(), registry, action, actionParameters));
		}

		EditorCommandResult UseClip(EditorContext& context, const nlohmann::json& parameters)
		{
			if (!context.GetAssetManager())
				return EditorCommandResult::Fail("No project is open (project.open or project.create)");
			const EditorAssetManager& assets = *context.GetAssetManager();
			CommandArguments arguments(parameters);
			AssetHandle handle;
			std::optional<EditorCommandResult> failure;
			const Ref<AnimationController> controller = LoadGraphController(context, arguments, handle, failure);
			if (!controller)
				return *failure;
			AnimationGraphMovement::Request request;
			// The clips play on the character's skeleton: those of another file (animations without a mesh) name the same joints.
			Ref<Skeleton> skeleton;
			if (const Ref<Scene>& scene = context.GetEditScene())
			{
				if (const Entity character = AnimationGraphMovement::FindCharacter(*scene, handle))
				{
					request.Reach = AnimationGraphMovement::FindScriptReach(*scene, character);
					request.CharacterScale = AnimationMath::GetUniformScale(scene->GetWorldTransform(character));
					const AssetHandle joints = character.GetComponent<AnimatorComponent>().Skeleton;
					skeleton = joints.IsValid() ? AssetManager::LoadAssetSync<Skeleton>(joints) : nullptr;
				}
			}
			const std::string use = arguments.GetString("as");
			const std::optional<AnimationGraphMovement::Purpose> purpose = AnimationGraphMovement::PurposeFromString(use);
			if (arguments.IsValid() && !purpose)
				return EditorCommandResult::InvalidParameters(fmt::format("Clips cannot be used as \"{}\": as takes \"Moving\", \"Staying\", \"Once\" or \"Gesture\"", use));
			request.As = purpose.value_or(AnimationGraphMovement::Purpose::Moving);
			request.State = arguments.GetString("state", "");
			request.Parameter = arguments.GetString("parameter", "");
			request.Joint = arguments.GetString("joint", "");
			if (request.As == AnimationGraphMovement::Purpose::Moving ? !request.Parameter.empty() || !request.Joint.empty()
				: !request.Joint.empty() && request.As != AnimationGraphMovement::Purpose::Gesture)
				return EditorCommandResult::InvalidParameters("'parameter' starts clips used as \"Staying\", \"Once\" or \"Gesture\", and 'joint' says what a \"Gesture\" moves");
			if (request.As == AnimationGraphMovement::Purpose::Gesture && !request.State.empty())
				return EditorCommandResult::InvalidParameters("A \"Gesture\" lies over whatever state plays: 'state' is for the other uses");
			request.Character = skeleton.get();
			request.Beside = arguments.GetBool("beside", false);
			const nlohmann::json& clips = parameters.contains("clips") ? parameters["clips"] : nlohmann::json::array();
			for (size_t index = 0; clips.is_array() && index < clips.size(); index++)
			{
				const nlohmann::json one = { { "clips", clips[index] } };
				CommandArguments item(one);
				const AssetHandle clip = ResolveAsset(context, item, "clips", AssetType::None);
				if (!item.IsValid())
					return item.Fail();
				const AssetType type = assets.GetAssetType(clip);
				if (type != AssetType::AnimationClip && type != AssetType::AnimationClipSetup)
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'clips' names a {}, not an animation clip or clip setup", AssetTypeToString(type)));
				std::string error;
				std::optional<AnimationGraphMovement::Clip> measured = AnimationGraphMovement::Measure(assets, clip, skeleton.get(), &error);
				if (!measured)
					return EditorCommandResult::Fail(error);
				request.Clips.push_back(std::move(*measured));
			}
			if (!arguments.IsValid())
				return arguments.Fail();
			const PlayerStrafe strafe = PlayerStrafe::Find(context, handle);
			request.Strafes = strafe.Strafes && strafe.HasAimAction;
			request.Measure = [&assets, &skeleton](AssetHandle clip) { return AnimationGraphMovement::Measure(assets, clip, skeleton.get()); };
			return CommitGraphEdit(context, handle, *controller, AnimationGraphMovement::Use(*controller->GetGraphData(), AnimationNodeRegistry::GetProcessRegistry(), request));
		}

	}

	void RegisterAnimationGraphCommands(EditorCommandRegistry& registry)
	{
		const AnimationNodeRegistry& nodes = AnimationNodeRegistry::GetProcessRegistry();

		registry.Register({ "animgraph.create",
			"Creates an animation graph controller asset (.stanimator version 2): an empty graph to build with the other animgraph.* commands, which an "
			"Animator component plays (its Controller property). Returns the new asset.",
			ObjectSchema({ { "path", StringSchema("Path relative to the asset directory, e.g. \"Animations/Hero.stanimator\"") },
				{ "parameters", { { "type", "array" }, { "items", { { "type", "object" } } }, { "description", "Parameters: [{\"Name\", \"Type\": \"Float\" | \"Bool\" | "
					"\"Trigger\" | \"ID\" | \"Vector\" | \"Target\", \"Default\", \"Group\", \"Fill\" (a Float that fills itself with the character's motion while the "
					"game sets no value: \"ForwardSpeed\", \"SidewaysSpeed\" (right positive) or \"Speed\", metres per second)}]" } } },
				{ "boneMasks", { { "type", "array" }, { "items", { { "type", "object" } } }, { "description", "Bone masks: [{\"Name\", \"Default\", \"Weights\": "
					"[{\"Joint\", \"Weight\"}]}]" } } } },
				{ "path" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				const std::string path = arguments.GetString("path");
				if (!arguments.IsValid())
					return arguments.Fail();
				nlohmann::json content = { { "Parameters", parameters.value("parameters", nlohmann::json::array()) },
					{ "BoneMasks", parameters.value("boneMasks", nlohmann::json::array()) }, { "Graph", { { "ResultPosition", { 320.0, 0.0 } } } } };
				const AnimationNodeRegistry& registry = AnimationNodeRegistry::GetProcessRegistry();
				AnimationGraphProblem problem;
				const std::optional<AnimationGraphData> data = AnimationGraphData::FromJson(content, registry, &problem);
				if (!data)
					return EditorCommandResult::InvalidParameters(fmt::format("Invalid animation graph: {}", problem.ToString()));
				std::string error;
				const std::optional<std::string> document = AssetEdit::BuildGraphDocument(*data, registry, &error);
				if (!document)
					return EditorCommandResult::InvalidParameters(fmt::format("Invalid animation graph: {}", error));
				const AssetHandle handle = assets->CreateNativeAsset(path, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(document->data()), document->size()), &error);
				if (!handle.IsValid())
					return EditorCommandResult::Fail(error);
				Ref<AnimationController> controller = AssetManager::LoadAssetSync<AnimationController>(handle);
				if (!controller)
					return EditorCommandResult::Fail(fmt::format("Loading the controller failed: {}", assets->GetAssetError(handle)));
				nlohmann::json value = { { "controller", UUIDToJson(handle) } };
				DescribeCompilation(*controller, value);
				return EditorCommandResult::Ok(std::move(value));
			} });

		for (const AnimationGraphEdit::Action& action : AnimationGraphEdit::GetActions())
		{
			nlohmann::json schema = AnimationGraphEdit::GetParameterSchema(action.Name, nodes);
			schema["properties"]["controller"] = AssetSchema("The animation graph controller (version 2): handle or path");
			schema["required"].push_back("controller");
			const std::string name = action.Name;
			registry.Register({ fmt::format("animgraph.{}", action.Name),
				fmt::format("{} One undo step; animators and previews use the changed graph at once. Answers whether the graph compiles now.", action.Description),
				std::move(schema),
				[name](EditorContext& context, const nlohmann::json& parameters) { return RunGraphEdit(context, name, parameters); } });
		}

		registry.Register({ "animgraph.useClip",
			"Uses clips (from Blender or a model) in an animation graph. As \"Moving\" clips that step play while the character moves their way: the state "
			"that blends clips by speed becomes a blend by direction: Idle stays in the center, every other clip goes where its feet go (clip.analyze), its feet "
			"match the ground at any stride (Clip nodes' MatchGroundSpeed) and all start on the same foot. Two parameters, Side and Forward, fill themselves "
			"with the character's speed to its right and ahead (metres per second); a value the game sets wins. A clip that steps the same way as another at "
			"nearly the same pace takes its place, and so does a clip setup of a clip that is there; one of another pace gets a place of its own. To the "
			"side and back a new clip takes the place of the one that steps there at any pace, unless beside is true. A graph "
			"without such a state stays as it is and gets the clips in a state of their own (added: false), which later clips join. The nodes of the graph "
			"changed are laid out anew unless it has comments. The clips must move the character's joints (clips of a file of their own do, when the joints "
			"have the same names); its size and skeleton are read from an animator of the edited scene that plays the controller. As \"Staying\" a "
			"clip plays while a Bool parameter is true, over and over (a dance) or, when it ends in another pose than it starts in, once, and the character stays in the last pose (sitting down), out of `state` (default: the one the character starts in) and back to it; as \"Once\" one time when a "
			"trigger is set (a kick), out of any state and back to `state`; as \"Gesture\" one time when a trigger is set, on the upper body alone over whatever the character "
			"does (a wave while it walks). Each gets a state of its own and nothing else changes; the answer's script has the lines that start them, for the end of OnUpdate in the character's script. "
			"One undo step. Returns "
			"{controller, state, added, reached (false: no transition leads to the state yet), clips: [{clip, name, node, direction, side, forward, "
			"playingSpeed, replaces (the clip it took the place of)}], parameters: {side, forward} (the names), slides (true when a character that moves as fast as the others' pace slides), notes (what is missing or slides, and "
			"what to do about it), details (what else changed), script (for clips to the side and back: what the character's script must do so that they "
			"show; script.strafe tells whether it does), compiles, problem, nodeCount}. For the other uses clips are [{clip, name, node, state, parameter, loops, returns "
			"(the state it goes back to)}], without parameters, side and forward.",
			ObjectSchema({ { "controller", AssetSchema("The animation graph controller (version 2): handle or path") },
				{ "clips", { { "type", "array" }, { "minItems", 1 }, { "items", AssetSchema("An animation clip, or a clip setup of one; Moving takes those that step") },
					{ "description", "The clips to use, e.g. a step to the left and its mirror image" } } },
				{ "beside", BoolSchema("A clip to the side or back is added beside the one that steps that way already at another pace, instead of taking its place "
					"(default false)") },
				{ "as", { { "type", "string" }, { "enum", { "Moving", "Staying", "Once", "Gesture" } }, { "description", "What the clips are for. Moving: they play "
					"while the character moves their way. Staying: while a Bool is true. Once: one time at a trigger. Gesture: one time at a trigger, on the "
					"upper body alone" } } },
				{ "state", StringSchema("Moving: the state (id or name) whose blend takes them; default: the first that blends clips by speed or direction. Staying and "
					"Once: the state to go back to; default: the one the character starts in") },
				{ "parameter", StringSchema("With one clip, for all but Moving: the Bool (Staying) or Trigger that starts it, made when the graph has none of that name; "
					"default: a new one named like the clip") },
				{ "joint", StringSchema("Gesture: it moves this joint and those below it; default: the upper body, found by the joints' names") } },
				{ "controller", "clips", "as" }),
			&UseClip });

		registry.Register({ "animgraph.info",
			"Describes an animation graph controller (its document, whether it compiles and why not; with graph, that graph's nodes, pins, links and "
			"results) and, with nodeTypes, the node types the graphs may use (pins, properties with defaults and ranges, categories), or with nodeType one of them.",
			ObjectSchema({ { "controller", AssetSchema("An animation graph controller: handle or path") },
				{ "graph", StringSchema("A graph to describe in detail: \"\" for the root graph, or a state's or transition's id") },
				{ "nodeTypes", BoolSchema("List the registered node types") },
				{ "nodeType", StringSchema("Describe only this registered node type (instead of nodeTypes; its pins, properties and category)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const bool nodeTypes = arguments.GetBool("nodeTypes", false);
				const std::string nodeType = arguments.GetString("nodeType", "");
				const bool hasGraph = parameters.contains("graph") && !parameters["graph"].is_null();
				const std::string owner = hasGraph ? arguments.GetString("graph") : std::string();
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!arguments.Has("controller") && !nodeTypes && nodeType.empty())
					return EditorCommandResult::InvalidParameters("Name a controller, or ask for the node types (nodeTypes: true, or nodeType)");
				const AnimationNodeRegistry& registry = AnimationNodeRegistry::GetProcessRegistry();
				nlohmann::json value = nlohmann::json::object();
				if (arguments.Has("controller"))
				{
					AssetHandle handle;
					std::optional<EditorCommandResult> failure;
					Ref<AnimationController> controller = LoadGraphController(context, arguments, handle, failure);
					if (!controller)
						return *failure;
					const AnimationGraphData& data = *controller->GetGraphData();
					value["controller"] = UUIDToJson(handle);
					value["document"] = data.ToJson(registry);
					DescribeCompilation(*controller, value);
					if (hasGraph)
					{
						const std::optional<uint32_t> graph = AnimationGraphEdit::FindGraph(data, owner);
						if (!graph)
							return EditorCommandResult::InvalidParameters(fmt::format("No state or transition '{}' owns a graph", owner));
						value["graph"] = DescribeGraph(data, registry, *graph);
					}
				}
				else if (hasGraph)
				{
					return EditorCommandResult::InvalidParameters("Parameter 'graph' needs a controller");
				}
				if (!nodeType.empty())
				{
					const AnimationNodeDescriptor* descriptor = registry.Find(nodeType);
					if (!descriptor)
						return EditorCommandResult::InvalidParameters(fmt::format("No node type '{}' is registered (nodeTypes: true lists them)", nodeType));
					value["nodeTypes"] = nlohmann::json::array({ DescribeNodeType(*descriptor) });
				}
				else if (nodeTypes)
				{
					nlohmann::json types = nlohmann::json::array();
					for (const AnimationNodeDescriptor* descriptor : registry.GetAll())
						types.push_back(DescribeNodeType(*descriptor));
					value["nodeTypes"] = std::move(types);
				}
				return EditorCommandResult::Ok(std::move(value));
			}, EditorCommandKind::Query, EditorCommandResults::Content, true });
	}

}
