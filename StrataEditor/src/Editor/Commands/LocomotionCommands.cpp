#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/LocomotionStart.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// animgraph.startLocomotion: a character that came with clips stands, walks and runs (Editor/LocomotionStart).

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		// A clip by its name in the model, else any clip or clip setup by handle or path.
		AssetHandle FindClip(const EditorAssetManager& assets, const std::vector<LocomotionStart::ModelClip>& clips, const std::string& reference, std::string& outError)
		{
			for (const bool exact : { true, false })
			{
				const auto clip = std::find_if(clips.begin(), clips.end(), [&](const LocomotionStart::ModelClip& item)
				{
					return exact ? item.Name == reference : StringUtils::EqualsIgnoreCase(item.Name, reference);
				});
				if (clip != clips.end())
					return clip->Clip;
			}
			const std::optional<FoundAsset> found = FindAsset(reference);
			const AssetType type = found ? assets.GetAssetType(found->Handle) : AssetType::None;
			if (type == AssetType::AnimationClip || type == AssetType::AnimationClipSetup)
				return found->Handle;
			outError = fmt::format("'{}' is no clip of the model, nor another animation clip or clip setup", reference);
			return UUID::Null();
		}

		nlohmann::json ClipSchema(std::string description)
		{
			return { { "type", { "string", "null" } }, { "description", std::move(description) } };
		}

		EditorCommandResult StartLocomotion(EditorContext& context, const nlohmann::json& parameters)
		{
			const EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return EditorCommandResult::Fail("No project is open (project.open or project.create)");
			CommandArguments arguments(parameters);
			LocomotionStart::Request request;
			request.Model = ResolveAsset(context, arguments, "model", AssetType::Model);
			if (arguments.Has("controller"))
				request.Controller = ResolveAsset(context, arguments, "controller", AssetType::AnimationController);
			request.Path = arguments.GetString("path", "");
			if (arguments.Has("scale"))
			{
				const nlohmann::json& scale = parameters["scale"];
				request.Scale = scale.is_number() ? scale.get<float>() : 0.0f;
				if (!(request.Scale > 0.0f))
					return EditorCommandResult::InvalidParameters("Parameter 'scale' must be a number more than 0");
			}
			if (const nlohmann::json* speeds = arguments.FindObject("speeds"))
			{
				for (const auto& [name, speed] : speeds->items())
				{
					const auto use = std::find_if(LocomotionStart::c_Uses.begin(), LocomotionStart::c_Uses.end(), [&name = name](LocomotionStart::Use item) { return name == LocomotionStart::UseToString(item); });
					if (use == LocomotionStart::c_Uses.end() || *use == LocomotionStart::Use::Idle)
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'speeds' takes walk, run, left, right and back, not '{}'", name));
					const float value = speed.is_number() ? speed.get<float>() : 0.0f;
					if (!(value > 0.0f))
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'speeds': '{}' must be a number of metres per second", name));
					request.Speeds[static_cast<size_t>(*use)] = value;
				}
			}
			if (!arguments.IsValid())
				return arguments.Fail();

			const std::vector<LocomotionStart::ModelClip> clips = LocomotionStart::FindClips(*assets, request.Model);
			std::vector<std::string> names;
			for (const LocomotionStart::ModelClip& clip : clips)
				names.push_back(clip.Name);
			const LocomotionStart::PerUse<std::optional<size_t>> guess = LocomotionStart::Guess(names);
			std::string error;
			for (const LocomotionStart::Use use : LocomotionStart::c_Uses)
			{
				const size_t slot = static_cast<size_t>(use);
				const char* name = LocomotionStart::UseToString(use);
				const auto given = parameters.find(name);
				if (given == parameters.end())
				{
					// A clip named for another use is not guessed for this one too.
					request.Clips[slot] = guess[slot] ? clips[*guess[slot]].Clip : UUID::Null();
					continue;
				}
				if (given->is_null())
					continue;
				const std::string reference = arguments.GetString(name);
				if (!arguments.IsValid())
					return arguments.Fail();
				request.Clips[slot] = FindClip(*assets, clips, reference, error);
				if (!error.empty())
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter '{}': {}", name, error));
			}
			for (const std::string& reference : arguments.GetStringArray("others"))
			{
				request.Others.push_back(FindClip(*assets, clips, reference, error));
				if (!error.empty())
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'others': {}", error));
			}
			if (!arguments.IsValid())
				return arguments.Fail();
			for (const LocomotionStart::Use use : LocomotionStart::c_Uses)
			{
				AssetHandle& clip = request.Clips[static_cast<size_t>(use)];
				if (!clip.IsValid() || parameters.contains(LocomotionStart::UseToString(use)))
					continue;
				const bool taken = std::find(request.Others.begin(), request.Others.end(), clip) != request.Others.end()
					|| std::any_of(LocomotionStart::c_Uses.begin(), LocomotionStart::c_Uses.end(), [&](LocomotionStart::Use other)
					{
						return parameters.contains(LocomotionStart::UseToString(other)) && request.Clips[static_cast<size_t>(other)] == clip;
					});
				if (taken)
					clip = UUID::Null();
			}

			// Who plays it, unless the caller says (or gives the size of one that is not there): the one that plays the graph to fill, else
			// the only one that has none yet.
			if (const Ref<Scene>& scene = context.GetEditScene())
			{
				if (parameters.contains("entity"))
				{
					// Null: nobody.
					const Entity entity = arguments.FindEntity(*scene, "entity");
					if (!arguments.IsValid())
						return arguments.Fail();
					request.Character = entity ? entity.GetUUID() : UUID::Null();
				}
				else if (!context.IsPlaying() && request.Scale == 0.0f)
				{
					size_t waiting = 0;
					for (const Entity character : LocomotionStart::FindCharacters(*scene, LocomotionStart::FindSkeleton(*assets, request.Model)))
					{
						const AssetHandle plays = character.GetComponent<AnimatorComponent>().Controller;
						if (request.Controller.IsValid() && plays == request.Controller)
						{
							request.Character = character.GetUUID();
							waiting = 1;
							break;
						}
						if (plays.IsValid())
							continue;
						if (waiting++ == 0)
							request.Character = character.GetUUID();
					}
					if (waiting != 1)
						request.Character = UUID::Null();
				}
			}
			return LocomotionStart::Run(context, request);
		}

	}

	void RegisterLocomotionCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "animgraph.startLocomotion",
			"Makes a character that came with animation clips stand, walk, run and step to the side and back: builds its first animation graph from the "
			"clips of its model. Idle plays in the center of a blend by direction and speed, every other clip where its feet go at the speed they cover "
			"(measured, as clip.analyze does) or at the one in speeds, with its feet matched to the ground there and in step with the others. The blend's two parameters, "
			"Side and Forward, fill themselves with the character's speed to its right and ahead (metres per second): a script only has to move it. Give the speeds "
			"that script moves it at: a stride shorter than the speed needs slides or shows the run. Clips "
			"left out are guessed from their names; null leaves one out for sure. A clip that came without marks of its steps plays through an animation "
			"clip setup that holds them and a Footstep event per landing foot (made beside the graph, unless the project has one). Each clip of others gets "
			"a state that a trigger of its name starts from any state and that goes back when it is done. The graph is a new asset (path; default: beside "
			"the model, named after it), or controller, a graph without nodes. One undo step. Refused: a walk or run whose feet step back or aside (the "
			"model faces the wrong way), clips for another model, two clips that step the same way at nearly the same speed, a run less than a quarter faster than the walk. Returns {controller, path, "
			"entity (who plays it now, null: nobody), replaced (the controller it played before), scale (the size it was made for), state, idle: {clip, name}, clips: [{use "
			"(\"walk\"...), clip, name, node, direction, side, forward, playingSpeed}], parameters: {side, forward} (the names), actions: [{clip, name, state, trigger}], setups: [{clip, "
			"name, setup, path}], notes (what a person should know or do), details, script (what the character's script must do so that steps to the side "
			"and back show), compiles, problem}. animation.preview with those parameters shows it walk without playing.",
			ObjectSchema({ { "model", AssetSchema("The character's model: handle or path") },
				{ "idle", ClipSchema("The clip it stands with: its name in the model, or a clip or clip setup by handle or path") },
				{ "walk", ClipSchema("The clip it walks forward with, as idle") },
				{ "run", ClipSchema("The clip it runs forward with, as idle") },
				{ "left", ClipSchema("A step to its left, as idle") },
				{ "right", ClipSchema("A step to its right, as idle") },
				{ "back", ClipSchema("A step backward, as idle") },
				{ "others", { { "type", "array" }, { "items", StringSchema("A clip, as idle") }, { "description", "Clips it does once when a trigger is set: a "
					"wave, a hit (default: none)" } } },
				{ "speeds", { { "type", "object" }, { "properties", { { "walk", NumberSchema("Forward, walking") }, { "run", NumberSchema("Forward, running") }, { "left", NumberSchema("To its left") },
					{ "right", NumberSchema("To its right") }, { "back", NumberSchema("Backward") } } }, { "additionalProperties", false },
					{ "description", "How fast the game moves the character, in metres per second, e.g. {\"walk\": 1.7, \"run\": 5}: each clip plays faster or slower so that its feet "
						"fit (playingSpeed tells how much). Default: the speeds the feet cover by themselves" } } },
				{ "controller", AssetSchema("An animation graph without nodes to fill, instead of making one") },
				{ "path", StringSchema("Where to make the graph, relative to the asset directory, e.g. \"Characters/Hero.stanimator\"") },
				{ "entity", OptionalEntitySchema("The entity with an Animator that plays the graph from now on; its size and skeleton are what the clips are "
					"measured on. Default: the one that plays controller, else the only one in the scene with the model's skeleton that has no controller; "
					"null: nobody") },
				{ "scale", NumberSchema("Without an entity that plays it: the scale of the character it is for, on which the clips are measured (default 1)") } },
				{ "model" }),
			&StartLocomotion });
	}

}
