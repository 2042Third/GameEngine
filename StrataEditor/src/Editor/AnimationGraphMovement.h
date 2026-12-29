#pragma once

#include "Editor/AnimationGraphEdit.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationTypes.h>
#include <Strata/Animation/ClipFacts.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>
#include <Strata/Scene/Entity.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class AnimationClip;
	class EditorAssetManager;
	class EditorContext;
	class Skeleton;

	// Puts clips into an animation graph (animgraph.useClip), without a project: clips that step so that they play while the
	// character moves their way, others as something it stays in, does once or does with its upper body alone (Purpose). The
	// command measures the clips and commits the edit.
	namespace AnimationGraphMovement
	{

		constexpr float c_SamePace = 1.25f; // Two clips of one direction whose paces are nearer than this take each other's place

		struct Clip
		{
			AssetHandle Asset = UUID::Null();  // A clip or a clip setup, as a Clip node names it
			AssetHandle Played = UUID::Null(); // The clip itself: Asset, or what the setup plays
			std::string Name;                  // The clip's
			std::string Setup;                 // The clip setup's; "" for a bare clip
			Ref<const ClipFacts> Facts; // Null: no steps
			std::string Reason;         // Then why
			bool Guessed = false;       // Facts are what clips of its use mostly do: its own steps cannot be measured (a start's clips)
			// Where in the blend it plays (x to the right, y ahead, length 1), though its feet go a little another way: a start's clips
			// play the way they are named for. Unset: where its feet go.
			std::optional<glm::vec2> Way;
			float Pace = 0.0f;          // How fast the character goes with it, in metres per second (a start's clips); 0: as its feet go by themselves
			bool Travels = false;       // It carries the character along (the root joint goes somewhere over the clip)
			bool Closes = true;         // It ends in the pose it starts in, so that it can play over and over
			float Duration = 0.0f;      // Seconds
			std::vector<AnimationID> SyncEvents; // Of its sync track, in order
			std::vector<std::string> Events;     // The names scripts hear while it plays, each once
			// Of the joints it moves, how many there are and those the character does not have.
			size_t JointCount = 0;
			std::vector<std::string> UnknownJoints;
		};

		// What a clip is for.
		enum class Purpose : uint8_t
		{
			Moving = 0, // It plays while the character moves the way its feet step
			Staying,    // While a Bool parameter is true: over and over, or once and then its last pose when it does not close: a dance, sitting down
			Once,       // Once when a trigger is set: a kick, a hit
			Gesture     // Once when a trigger is set, on the upper body alone, over whatever else the character does: a wave
		};
		const char* PurposeToString(Purpose purpose);
		std::optional<Purpose> PurposeFromString(std::string_view text);

		// From where a script reaches the animator of a character: the scripts that move it are often on an entity above.
		struct ScriptReach
		{
			std::string Entity; // The nearest entity with a script and a character controller or body, else with a script, else the character; empty: no character is known
			UUID ID = UUID::Null(); // Of that entity
			std::string Animator = "GetEntity().GetAnimator()"; // What gives a script on it the animator
		};
		ScriptReach FindScriptReach(const Scene& scene, Entity character);

		struct Request
		{
			std::vector<Clip> Clips;
			Purpose As = Purpose::Moving;
			std::string State;            // Id or name; "": the first state that blends by speed or direction, entry states before others.
			                              // Staying and Once: the state the character goes back to; "": the one its machine starts in
			std::string Parameter;        // Staying: the Bool, Once and Gesture: the Trigger that starts the clip; "": one named like it
			std::string Joint;            // Gesture: it moves this joint and those below; "": the upper body (FindUpperBody)
			const Skeleton* Character = nullptr; // Gesture: whose upper body
			bool Strafes = false;         // The character's script moves it aside without turning it, while the player aims (PlayerStrafe)
			bool Beside = false;          // A clip to the side or back leaves the one that steps that way already, at another pace
			ScriptReach Reach;            // For the lines that start Staying, Once and Gesture, and to name whose speed a short stride asks for
			float CharacterScale = 0.0f;  // Of the entity that plays the graph; 0: not known, read off the graph's own speeds
			// What a character does from nothing (animgraph.startLocomotion): the graph must be empty, the clips get the entry state,
			// each at its Pace, Idle (when given) plays in their center and each action has a state that a trigger starts.
			bool Start = false;
			std::optional<Clip> Idle;
			std::vector<Clip> Actions;
			// What the graph's Clip nodes name; nothing for what does not load.
			std::function<std::optional<Clip>(AssetHandle)> Measure;
		};

		// A state understood is a Blend1D whose sources are Clip nodes, at most one of them (Idle) without steps and that one at 0,
		// or a blend this edit made. The first becomes a Blend2D: Idle in the center, each other clip where its feet go
		// (x: to the character's right, y: forward, metres per second) and with Match Ground Speed, by two parameters that fill
		// themselves with the character's motion. The first clip of a direction joins at the walk's pace (the slowest clip ahead),
		// but at most twice and at least half its own. One that steps the way others do takes the place of the one whose own pace
		// is within a quarter of its own, else it gets a place among them by its own pace: a jog between the walk and the run. To
		// the side and back, where one clip steps already, a new one takes its place at any pace (Request::Beside keeps both). In
		// a blend by direction the other clips keep what the person set. Any other graph stays as it is: the clips get a state of
		// their own ("Moving") with such a blend, which the next clips join, in the first state machine or a new one.
		// Refused: clips without steps, for another model (most joints they move are not the character's), already there.
		//
		// Value: {state, added (false: a state of its own), reached (false: no transition leads to the state), clips: [{clip,
		// name, node, direction, side, forward, playingSpeed, replaces?}], parameters: {side, forward}, notes: [what a person
		// should know or do], slides (true when a clip's stride is too short for the pace asked for), details: [what else changed], script: what the character's script must do for them, actions (with
		// Request::Start): [{clip, name, state, trigger}]}.
		// An action goes back to the clips' state when it is done, and starts out of any state but itself.
		//
		// The other purposes give each clip a state of its own, which its parameter starts (a trigger out of any other state, Staying's
		// Bool out of the state it goes back to): in the machine that poses the character (Staying, Once), else in a machine of its own that nothing plays yet (added: false), or in a layer
		// over the character's pose (Gesture), in the one the graph has for gestures already or a new one under its foot IK. What the
		// graph had stays as it is. Refused: a clip that has such a state already, a single pose to do once, a gesture without a pose
		// to lay it over. Value: {state, added, reached, clips: [{clip, name, node, state, parameter, loops, returns (the state it
		// goes back to; "" for none)}], notes, details, script: the lines that start them, for the end of a script's OnUpdate}.
		AnimationGraphEdit::Result Use(const AnimationGraphData& data, const AnimationNodeRegistry& registry, const Request& request);

		// The joint of a character above which its legs hang: the first of its spine, whose part of the body does not walk. Found by the
		// joints of its two sides (ClipMirror's names) that reach the ground at rest. c_NoJoint for a skeleton without legs or anything above them.
		JointIndex FindUpperBody(const Skeleton& skeleton);

		// A clip or clip setup as Use takes it, measured on the skeleton of the character that plays it (null: on its own); nothing,
		// with the reason, for what does not load.
		std::optional<Clip> Measure(const EditorAssetManager& assets, AssetHandle clip, const Skeleton* character, std::string* outError = nullptr);
		// Whether a clip carries the character along: its root joint ends somewhere else over the ground than it starts, by a fair
		// part of the figure's size.
		bool Travels(const AnimationClip& clip, const Skeleton& skeleton);
		// Whether a clip ends in the pose it starts in, wherever it carries the character: no joint is more than a small part of the
		// figure's size away. A clip that sits down does not.
		bool Closes(const AnimationClip& clip, const Skeleton& skeleton);

		// The clips a graph blends by the character's own motion, but for the one in the center.
		struct Step
		{
			AssetHandle Clip = UUID::Null(); // A clip or a clip setup; null for another pose
			glm::vec2 Point = glm::vec2(0.0f); // To the character's right and ahead, metres per second
		};
		std::vector<Step> FindSteps(const AnimationGraphData& data);
		// Whether some of them go to the side or back.
		bool StepsAside(const AnimationGraphData& data);
		// How fast the character may move aside without its feet sliding: the slowest of those; 0 without any.
		float FindAsideReach(const AnimationGraphData& data);
		// Whether one of them goes this way already, as a new clip there would.
		bool StepsToward(const AnimationGraphData& data, const glm::vec2& way);

		// The first animator of a scene that plays the controller (invalid: none does). Walks the scene's animators.
		Entity FindCharacter(Scene& scene, AssetHandle controller);
		// The same for views that ask every frame: it remembers whom it found and walks the animators again only when that one
		// went, or while there is none, when entities came or went and twice a second. One per view.
		class CharacterFinder
		{
		public:
			Entity FindByController(Scene& scene, AssetHandle controller) { return Find(scene, controller, &AnimatorComponent::Controller); }
			Entity FindBySkeleton(Scene& scene, AssetHandle skeleton) { return Find(scene, skeleton, &AnimatorComponent::Skeleton); }
			// How often it walked the animators, for tests.
			uint64_t GetSearchCount() const { return m_Searches; }
		private:
			static constexpr std::chrono::milliseconds c_Interval { 500 };

			Entity Find(Scene& scene, AssetHandle asset, AssetHandle AnimatorComponent::* member);
		private:
			const Scene* m_Scene = nullptr; // Only compared
			AssetHandle m_Asset = UUID::Null();
			AssetHandle AnimatorComponent::* m_Member = nullptr;
			entt::entity m_Found = entt::null;
			uint64_t m_HierarchyVersion = 0;
			std::chrono::steady_clock::time_point m_Next;
			uint64_t m_Searches = 0;
		};
		// Where a clip can be used: the animation graphs that characters of the edited scene play, those with the skeleton of
		// the clip's model first, then those whose skeleton has the joints the clip moves (clips name their joints: one from a
		// file of its own plays too). Each once.
		std::vector<AssetHandle> FindControllers(const EditorContext& context, AssetHandle clip);

		// Where a clip that goes with `groundVelocity` (ClipFacts) sits at a pace: a direction within 15 degrees of an axis is on it.
		glm::vec2 GetBlendPoint(const glm::vec2& groundVelocity, float pace);

	}

}
