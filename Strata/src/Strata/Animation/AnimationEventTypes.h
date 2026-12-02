// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Events/AnimationEvent_Foot.h,
// Code/Engine/Animation/Events/AnimationEvent_Transition.h
#pragma once

#include <cstdint>

namespace Strata
{

	// The kinds of events clips carry (sampled into a graph's event buffer): what an event means beyond its id.
	enum class AnimationEventType : uint8_t
	{
		ID = 0,    // A named moment or span (a footstep sound, a hit frame): only its id matters
		Foot,      // The foot phase of a locomotion clip (FootPhase): foot IK locks feet by it, transitions match it
		Transition // Where transitions out of the state may happen (TransitionRule)
	};

	// Esoterica's foot phases: which foot is planted or passing. None marks spans with no clear foot phase.
	enum class FootPhase : uint8_t
	{
		LeftFootDown = 0,
		RightFootPassing,
		RightFootDown,
		LeftFootPassing,
		None
	};

	// What a transition marker allows while it is sampled: any transition, those whose transition allows conditional
	// markers, or none.
	enum class TransitionRule : uint8_t
	{
		AllowTransition = 0,
		ConditionallyAllowTransition,
		BlockTransition
	};

}
