#pragma once

#include "Strata/Animation/AnimationEventTypes.h"

#include <glm/glm.hpp>

#include <vector>

namespace Strata
{

	// A moment of a walking clip: a foot lands, or the swinging foot passes the planted one.
	struct ClipFootMark
	{
		float Time = 0.0f; // Seconds from the clip's start
		FootPhase Phase = FootPhase::LeftFootDown;

		bool operator==(const ClipFootMark&) const = default;
	};

	// What ClipAnalysis measures of a clip whose feet step: when they land and pass, and the ground they cover.
	struct ClipFacts
	{
		// In time order, all four phases once per stride (a clip may hold several strides), each lasting until the next.
		std::vector<ClipFootMark> Feet;
		// How the character has to move over the ground for its planted feet not to slide: x and z of the model's space, in its
		// units per second at the clip's own speed. A model faces +z (glTF), so its left is +x.
		glm::vec2 GroundVelocity = glm::vec2(0.0f);

		float GetGroundSpeed() const { return glm::length(GroundVelocity); }

		bool operator==(const ClipFacts&) const = default;
	};

}
