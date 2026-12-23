#pragma once

#include "Editor/AnimationGraphEdit.h"

#include <Strata/Animation/AnimationTypes.h>
#include <Strata/Animation/ClipFacts.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>
#include <Strata/Scene/Entity.h>

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorContext;

	// Puts clips that step into an animation graph so that they play while the character moves their way (animgraph.useClip
	// with as: "Moving"), without a project: the command measures the clips and commits the edit.
	namespace AnimationGraphMovement
	{

		struct Clip
		{
			AssetHandle Asset = UUID::Null(); // A clip or a clip setup, as a Clip node names it
			std::string Name;
			Ref<const ClipFacts> Facts; // Null: no steps
			std::string Reason;         // Then why
			std::vector<AnimationID> SyncEvents; // Of its sync track, in order
		};

		struct Request
		{
			std::vector<Clip> Clips;
			std::string State;            // Id or name; "": the first state that blends by speed or direction, entry states before others
			float CharacterScale = 0.0f;  // Of the entity that plays the graph; 0: not known, read off the graph's own speeds
			// What the graph's Clip nodes name; nothing for what does not load.
			std::function<std::optional<Clip>(AssetHandle)> Measure;
		};

		// A state understood is a Blend1D whose sources are Clip nodes, at most one of them (Idle) without steps and that one at 0,
		// or a blend this edit made. The first becomes a Blend2D: Idle in the center, each other clip where its feet go
		// (x: to the character's right, y: forward, metres per second) and with Match Ground Speed, by two parameters that fill
		// themselves with the character's motion. The new clips join it at the walk's pace (the slowest clip ahead), but
		// at most twice and at least half their own, or take the place of a clip that already goes there. Any other graph stays as it is: the
		// clips get a state of their own ("Moving"), or without a state machine a new one, and Value says so in "notes".
		//
		// Value: {state, added (false: a state of its own), clips: [{clip, name, node, direction, side, forward, playingSpeed,
		// replaces?}], parameters?: {side, forward}, notes: [text]}.
		AnimationGraphEdit::Result Use(const AnimationGraphData& data, const AnimationNodeRegistry& registry, const Request& request);

		// The first animator of a scene that plays the controller (invalid: none does), and its size (0).
		Entity FindCharacter(Scene& scene, AssetHandle controller);
		float FindCharacterScale(Scene& scene, AssetHandle controller);
		// The animation graphs that characters of the edited scene play with the skeleton of the clip's model, in the scene's
		// order, each once: where a clip can be used.
		std::vector<AssetHandle> FindControllers(const EditorContext& context, AssetHandle clip);

		// Where a clip that goes with `groundVelocity` (ClipFacts) sits at a pace: a direction within 15 degrees of an axis is on it.
		glm::vec2 GetBlendPoint(const glm::vec2& groundVelocity, float pace);

	}

}
