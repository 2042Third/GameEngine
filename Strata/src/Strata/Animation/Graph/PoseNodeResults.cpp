// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Blend1D.cpp,
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Transition.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/PoseNodeResults.h"

#include "Strata/Animation/RootMotion.h"

namespace Strata
{

	namespace PoseNodeResults
	{

		PoseNodeResult Blend(GraphContext& context, const PoseNodeResult& source, const PoseNodeResult& target, float weight, RootMotionBlendMode mode,
			PoseTaskIndex task)
		{
			const float sanitized = AnimationBlender::SanitizeWeight(weight);
			PoseNodeResult result;
			result.Task = task;
			result.RootMotionDelta = AnimationBlender::BlendRootMotionDeltas(source.RootMotionDelta, target.RootMotionDelta, sanitized, mode);
			result.Events = context.Events ? context.Events->BlendEventRanges(source.Events, target.Events, sanitized) : context.GetEmptySampledEventRange();
			return result;
		}

		RootMotionDelta ToRootMotionDelta(const AnimationTransform& delta)
		{
			RootMotionDelta result;
			result.Translation = glm::vec3(delta.Translation.x, 0.0f, delta.Translation.z);
			result.Yaw = RootMotionMath::GetYaw(delta.Rotation);
			return result;
		}

	}

}
