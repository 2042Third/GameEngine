#pragma once

#include "Strata/Animation/AnimationClipSetup.h"
#include "Strata/Animation/AnimationController.h"

#include <cstdint>
#include <span>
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
	//
	// Graphs read events from clip setups (".stclip", AnimationClipSetup), not from controllers: a state with events by time
	// gets a clip setup of its clip carrying them (one ID track, "Events", an immediate event per version 1 event with its
	// name as id and its time), and its Clip node plays the setup. Upgrading is two steps, because the setups are assets the
	// graph names by handle: PlanClipSetups says which setups the states need, the caller makes them (the editor writes them
	// next to the controller), and Upgrade writes the graph that plays them.
	namespace AnimationControllerUpgrade
	{

		// The clip setup a state with events needs.
		struct StateClipSetup
		{
			uint32_t State = 0;          // Index of the state in the version 1 controller
			AnimationClipSetupData Data; // Its clip, loop setting, root motion and the state's events as one ID track
		};

		// The track the events of a state go to.
		inline constexpr const char* c_EventTrackName = "Events";

		// The setups the states of `data` (a valid version 1 controller, as AnimationController::Create accepts) need, in
		// state order: one per state that has events and a clip (a state without a clip plays the reference pose, which has
		// no events; such events are listed in the notes Upgrade writes).
		std::vector<StateClipSetup> PlanClipSetups(const AnimationControllerData& data);

		struct Result
		{
			std::string Document;           // The version 2 document (".stanimator"), JSON text
			std::vector<std::string> Notes; // Where the graph plays differently from the version 1 controller (for people)
		};

		// The graph of `data`. `clipSetups` holds the handle of each of PlanClipSetups' setups, in its order: those states'
		// Clip nodes play the setups. A state whose setup has no valid handle (or is past the span's end) plays its bare clip
		// and its events are dropped (said in the notes). The notes also list cross-fades of a state into itself (the graph
		// restarts the state and fades it in over a frozen pose of what played, where version 1 keeps the old copy moving)
		// and cross-fades longer than a transition's longest duration (shortened).
		Result Upgrade(const AnimationControllerData& data, std::span<const AssetHandle> clipSetups);

	}

}
