#pragma once

#include "Editor/EditorCommands.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorAssetManager;
	class EditorContext;
	class Scene;

	// The first animation graph of a character that came with clips (animgraph.startLocomotion, StartLocomotionDialog): it
	// stands, walks, runs and steps to the side and back by its own motion.
	namespace LocomotionStart
	{

		// What a clip is for.
		enum class Use : uint8_t
		{
			Idle = 0,
			Walk,
			Run,
			Left,
			Right,
			Back
		};
		constexpr size_t c_UseCount = 6;
		constexpr std::array<Use, c_UseCount> c_Uses = { Use::Idle, Use::Walk, Use::Run, Use::Left, Use::Right, Use::Back };
		// The command's parameter for it: "idle", "walk"...
		const char* UseToString(Use use);

		// One value per use, in Use's order.
		template<typename T>
		using PerUse = std::array<T, c_UseCount>;

		struct ModelClip
		{
			AssetHandle Clip = UUID::Null();
			std::string Name; // A clip whose name another one has gets a number: "Walk (2)"
		};
		// The clips imported with a model, in its order.
		std::vector<ModelClip> FindClips(const EditorAssetManager& assets, AssetHandle model);
		// The skeleton imported with a model; null without one.
		AssetHandle FindSkeleton(const EditorAssetManager& assets, AssetHandle model);

		// Which clip is for what, told by the names alone; none where no name says so. Words decide ("Walking_Strafe_Left",
		// "walkBack", "Run Forward"), whatever stands before them in every name counts for nothing, the plainest name wins ("Idle"
		// before "2H_Melee_Idle") and names of something else ("Jump_Idle", "WalkStart") are for nothing here.
		PerUse<std::optional<size_t>> Guess(std::span<const std::string> names);

		// What is wrong with a clip for its use, with the way out: a walk or run whose feet step back or aside. "" when nothing is.
		// `othersStepAhead`: another clip of the model steps forward, so the model faces the right way and the clip is the wrong one.
		std::string FindMisfit(Use use, const std::string& name, glm::vec2 groundVelocity, bool othersStepAhead);
		// Whether the feet go the way the use is for, or nearly (within 60 degrees); a clip that does not plays where its feet go.
		bool StepsAsMeant(Use use, glm::vec2 groundVelocity);
		// Whether the feet go forward rather than aside or back.
		bool StepsAhead(glm::vec2 groundVelocity);
		// Why a character cannot walk and run at these speeds (metres per second; 0: it does not), in one sentence; "" when it can.
		std::string FindSpeedProblem(float walk, float run);
		// How fast characters mostly go with a clip of this use, in metres per second: for steps that cannot be measured.
		float GetUsualSpeed(Use use);
		constexpr float c_SlowestSpeed = 0.05f; // Of Request::Speeds
		constexpr float c_FastestSpeed = 100.0f;

		// The model a skeleton was imported with, when it has clips to walk with; null otherwise. For a character that has no graph.
		AssetHandle FindModelWithClips(const EditorAssetManager& assets, AssetHandle skeleton);
		// The path a new graph of the model gets when none is given: beside it, named after it, with a number when that is taken.
		std::string MakeControllerPath(const EditorAssetManager& assets, AssetHandle model);

		// The animators of a scene with this skeleton. One that has no controller yet comes first.
		std::vector<Entity> FindCharacters(Scene& scene, AssetHandle skeleton);

		struct Request
		{
			AssetHandle Model = UUID::Null();
			AssetHandle Controller = UUID::Null(); // A graph without nodes, which is filled; null: a new one
			std::string Path;                      // Of the new one; "": beside the model, named after it
			UUID Character = UUID::Null();         // The animator that plays it from now on; null: none
			float Scale = 0.0f;                    // Without a Character: the size of the one it is for; 0: 1
			// Clips or clip setups; null: none.
			PerUse<AssetHandle> Clips = { UUID::Null(), UUID::Null(), UUID::Null(), UUID::Null(), UUID::Null(), UUID::Null() };
			// How fast the game moves the character with each clip, in metres per second; 0: as its feet go by themselves.
			PerUse<float> Speeds = {};
			std::vector<AssetHandle> Others;       // Done once when a trigger is set
		};
		// Makes the graph: Idle in the center of a blend by direction and speed, the others where their feet go at their speed
		// (Match Ground Speed keeps the feet on the ground there), by parameters that fill themselves. A clip without stored steps
		// plays through a clip setup that holds them (made beside the graph, unless the project has one), so that all keep step and
		// raise footsteps. One undo step; nothing stays of a failed one. Its answer is the command's.
		EditorCommandResult Run(EditorContext& context, const Request& request);

		// The other start, for what does not walk: a state machine with a state per clip (a Clip node playing it into the state's
		// Result; the first is the entry state) and no transitions, standing left of the graph's Result at `result` (canvas units)
		// and linked to it, in the form animgraph.paste takes.
		nlohmann::json MakeStatePerClip(std::span<const ModelClip> clips, const glm::vec2& result);

	}

}
