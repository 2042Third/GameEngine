#pragma once

#include "Strata/Animation/AnimationController.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Strata
{

	// Version 1 controllers (a state machine of clips, AnimatorInstance) as version 2 animation graphs: one StateMachine node
	// whose states play their clip with a Clip node (speed and loop kept; a state without a clip plays the reference pose)
	// and whose transitions carry the cross-fade as their duration and their conditions and exit time as one
	// ParameterConditions node (triggers it tests are consumed when it fires). Transitions from any state become transitions
	// from any state, tested before the state's own (GlobalTransitionsFirst), as version 1 does, and every transition starts
	// its target as version 1 starts a state (OffsetTimeInSeconds 0: at its start, moving from the next update). Parameters
	// keep their names, types and defaults. The graph uses only the core node types (StateMachine, Clip, ReferencePose,
	// ParameterConditions).
	namespace AnimationControllerUpgrade
	{

		// A state whose events by time the graph drops.
		struct DroppedEvents
		{
			std::string State;
			uint32_t Count = 0;
		};

		struct Result
		{
			nlohmann::json Content;                   // The "AnimationController" object of a version 2 document
			std::vector<std::string> Notes;           // Where the graph plays differently from the version 1 controller (for people)
			std::vector<DroppedEvents> EventsDropped; // The states whose events the graph does not emit (also in the notes)
		};

		// The graph of `data` (a valid version 1 controller, as AnimationController::Create accepts). What a graph cannot keep
		// is listed in the notes: events by time (clip documents carry events; EventsDropped names the states), cross-fades
		// of a state into itself (graphs restart the state at once) and cross-fades longer than a transition's longest
		// duration (shortened). A state entered again while it fades out keeps its time in the graph (version 1 fades in a
		// second copy from its start), which the state machine documents rather than the notes.
		Result Upgrade(const AnimationControllerData& data);

		// A whole version 2 document around `content`.
		nlohmann::json MakeDocument(nlohmann::json content);

	}

}
