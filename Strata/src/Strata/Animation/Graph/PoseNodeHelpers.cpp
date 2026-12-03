// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Blend1D.cpp,
// Code/Engine/Animation/Graph/Animation_RuntimeGraph_SampledEvents.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/PoseNodeHelpers.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/ReferencePoseNode.h"
#include "Strata/Animation/Graph/ZeroPoseNode.h"

#include <algorithm>
#include <cmath>

namespace Strata
{

	namespace PoseNodeHelpers
	{

		PoseTaskIndex RegisterDefaultPose(GraphContext& context, GraphNodeIndex node)
		{
			if (context.Layer && context.Layer->IsAdditive)
				return context.Tasks->Register(node, ZeroPoseTask {});
			return context.Tasks->Register(node, ReferencePoseTask {});
		}

		SampledEventRange BlendEventRanges(GraphContext& context, SampledEventRange first, SampledEventRange second, float weight)
		{
			if (context.Events)
			{
				context.Events->ScaleWeights(first, 1.0f - weight);
				context.Events->ScaleWeights(second, weight);
			}
			return CombineEventRanges(first, second);
		}

		SampledEventRange CombineEventRanges(SampledEventRange first, SampledEventRange second)
		{
			if (first.IsEmpty())
				return second;
			if (second.IsEmpty())
				return first;
			return SampledEventRange { std::min(first.Start, second.Start), std::max(first.End, second.End) };
		}

		float AdvancePercentage(float current, float delta, bool loop)
		{
			const float value = current + delta;
			if (!std::isfinite(value))
				return 0.0f;
			if (loop)
			{
				// A tiny negative value rounds to 1 here: that is the start of the next loop.
				const float wrapped = value - std::floor(value);
				return wrapped < 1.0f ? wrapped : 0.0f;
			}
			return std::clamp(value, 0.0f, 1.0f);
		}

		bool IsClipReference(const AnimationGraphDefinition& graph, GraphNodeIndex index)
		{
			if (index < 0 || static_cast<size_t>(index) >= graph.GetNodes().size())
				return false;
			const AnimationNodeDescriptor* descriptor = graph.GetNode(index).Descriptor;
			return descriptor && descriptor->IsClipReference;
		}

	}

}
