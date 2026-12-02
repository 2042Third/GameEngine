#include "stpch.h"
#include "Strata/Animation/Graph/ReferencePoseNode.h"

#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Core/Assert.h"

#include <algorithm>

namespace Strata
{

	bool ReferencePoseTask::Execute(const ReferencePoseTask&, PoseTaskExecution& execution)
	{
		PoseBuffer* buffer = execution.GetNewPoseBuffer();
		if (!buffer)
			return false;
		const std::vector<JointPose>& rest = execution.GetSkeleton().GetRestPose();
		if (rest.size() != buffer->Joints.size())
			return false;
		std::copy(rest.begin(), rest.end(), buffer->Joints.begin());
		buffer->State = PoseState::Reference;
		return true;
	}

	PoseNodeResult ReferencePoseNode::Update(GraphContext& context, const SyncTrackTimeRange*)
	{
		MarkNodeActive(context);
		PoseNodeResult result;
		result.Task = context.Tasks->Register(GetNodeIndex(), ReferencePoseTask {});
		result.Events = context.GetEmptySampledEventRange();
		return result;
	}

	void RegisterReferencePoseNode(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<ReferencePoseNode>(ReferencePoseNode::c_TypeName, "Pose", GraphValueType::Pose,
			"The skeleton's rest pose (no time, root motion or events)");
		descriptor.MaxTasksPerUpdate = 1;
		std::string error;
		const bool registered = registry.Register(std::move(descriptor), &error);
		ST_CORE_VERIFY(registered, "{}", error);
	}

}
