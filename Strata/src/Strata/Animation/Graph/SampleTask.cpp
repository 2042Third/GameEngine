// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/TaskSystem/Tasks/Animation_Task_Sample.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/SampleTask.h"

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/RootMotion.h"
#include "Strata/Animation/Skeleton.h"

#include <algorithm>
#include <cmath>

namespace Strata
{

	bool SampleTask::Execute(const SampleTask& task, PoseTaskExecution& execution)
	{
		if (!task.Clip || !task.Binding || !std::isfinite(task.Time))
			return false;
		PoseBuffer* buffer = execution.GetNewPoseBuffer();
		if (!buffer)
			return false;
		const Skeleton& skeleton = execution.GetSkeleton();
		const std::vector<JointPose>& rest = skeleton.GetRestPose();
		if (rest.size() != buffer->Joints.size())
			return false;
		std::copy(rest.begin(), rest.end(), buffer->Joints.begin());
		task.Clip->Sample(*task.Binding, task.Time, buffer->Joints);
		if (task.RootMotion && task.RootMotion->IsFor(skeleton) && task.Clip->GetDuration() > 0.0f)
		{
			const RootMotionSample start = RootMotionMath::Sample(*task.Clip, *task.Binding, skeleton, *task.RootMotion, 0.0f);
			const RootMotionSample now = RootMotionMath::Sample(*task.Clip, *task.Binding, skeleton, *task.RootMotion, task.Time);
			RootMotionMath::HoldLocal(buffer->Joints, *task.RootMotion, skeleton.GetRootMotionJoint(), start, now);
		}
		buffer->State = PoseState::Pose;
		return true;
	}

}
