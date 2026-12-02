// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Blend1D.cpp,
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Transition.cpp
#pragma once

#include "Strata/Animation/AnimationBlender.h"
#include "Strata/Animation/AnimatorInstance.h"
#include "Strata/Animation/Graph/GraphNode.h"

namespace Strata
{

	// How root motion and events go through the graph. A pose node's result carries its update's root motion
	// (PoseNodeResult::RootMotionDelta: a move in the plane in the frame the animator faced at the update's start and a
	// turn about +Y) and the range of the events it and its inputs sampled. A node that blends two inputs (blends,
	// transitions, layers) combines both the way its pose is combined: the deltas through AnimationBlender's
	// BlendRootMotionDeltas with the node's RootMotionBlendMode (Blend, Additive, IgnoreSource, IgnoreTarget), the events by
	// scaling their weights (SampledEventBuffer::BlendEventRanges); events of a branch being left are marked inactive
	// (MarkInactiveBranch) and events of a layer that ignores its events are ignored (MarkIgnored). The root's result is
	// the animator's: its RootMotionDelta, through ToRootMotionDelta, is what AnimationSystem::ApplyRootMotion applies.
	namespace PoseNodeResults
	{

		// The result of a node blending `source` towards `target` by `weight` (sanitized: AnimationBlender::SanitizeWeight)
		// whose blend task is `task`: root motion by `mode`, events blended (source's range first, then target's: update the
		// inputs in that order), Task = `task`.
		PoseNodeResult Blend(GraphContext& context, const PoseNodeResult& source, const PoseNodeResult& target, float weight, RootMotionBlendMode mode,
			PoseTaskIndex task);

		// The animator's root motion delta of a graph's root motion: the move in the plane and the heading of the turn
		// (RootMotionMath::GetYaw, within (-pi, pi]). A graph playing one clip reports the delta of a version 1 state playing
		// it (the yaw to within float rounding).
		RootMotionDelta ToRootMotionDelta(const AnimationTransform& delta);

	}

}
