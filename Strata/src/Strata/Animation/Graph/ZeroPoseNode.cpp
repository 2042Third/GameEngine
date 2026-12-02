// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/TaskSystem/Tasks/Animation_Task_DefaultPose.cpp,
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Pose.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/ZeroPoseNode.h"

#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Core/Assert.h"

#include <algorithm>

namespace Strata
{

	bool ZeroPoseTask::Execute(const ZeroPoseTask&, PoseTaskExecution& execution)
	{
		PoseBuffer* buffer = execution.GetNewPoseBuffer();
		if (!buffer)
			return false;
		const JointPose zero { glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(0.0f) };
		std::fill(buffer->Joints.begin(), buffer->Joints.end(), zero);
		buffer->State = PoseState::Zero;
		return true;
	}

	PoseNodeResult ZeroPoseNode::Update(GraphContext& context, const SyncTrackTimeRange*)
	{
		MarkNodeActive(context);
		PoseNodeResult result;
		result.Task = context.Tasks->Register(GetNodeIndex(), ZeroPoseTask {});
		result.Events = context.GetEmptySampledEventRange();
		return result;
	}

	void RegisterZeroPoseNode(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<ZeroPoseNode>(ZeroPoseNode::c_TypeName, "Pose", GraphValueType::Pose,
			"The zero pose: an additive pose that adds nothing (no time, root motion or events)");
		descriptor.MaxTasksPerUpdate = 1;
		std::string error;
		const bool registered = registry.Register(std::move(descriptor), &error);
		ST_CORE_VERIFY(registered, "{}", error);
	}

}
