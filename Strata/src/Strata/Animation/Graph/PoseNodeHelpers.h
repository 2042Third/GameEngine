// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Blend1D.cpp,
// Code/Engine/Animation/Graph/Animation_RuntimeGraph_SampledEvents.cpp
#pragma once

#include "Strata/Animation/Graph/GraphNode.h"

namespace Strata
{

	class AnimationGraphDefinition;

	// What blend nodes share (Esoterica's inline steps of its blend and layer nodes).
	namespace PoseNodeHelpers
	{

		// The task that stands for an input that registered none: the zero pose inside an additive layer (it adds nothing),
		// the rest pose elsewhere. Blends need a task on both sides (a refused dependency would drop the blend).
		PoseTaskIndex RegisterDefaultPose(GraphContext& context, GraphNodeIndex node);

		// The events of two inputs a blend combined: their weights scaled by the inputs' shares (the first's by 1 - weight,
		// the second's by weight) and the range covering both. The second input updated right after the first, so its range
		// starts where the first's ends.
		SampledEventRange BlendEventRanges(GraphContext& context, SampledEventRange first, SampledEventRange second, float weight);

		// The range covering two ranges of which the second follows the first (a layer's events after its base's).
		SampledEventRange CombineEventRanges(SampledEventRange first, SampledEventRange second);

		// A fraction of a node's duration moved on by `delta` (Esoterica's Percentage::Clamp): wrapped into [0, 1) when the
		// node loops, clamped to [0, 1] otherwise; 0 for values that are not finite.
		float AdvancePercentage(float current, float delta, bool loop);

		// Whether the node at `index` of a compiled graph plays one clip at a time (its type's IsClipReference): what a Prepare
		// function checks of an input that must be a clip.
		bool IsClipReference(const AnimationGraphDefinition& graph, GraphNodeIndex index);

	}

}
