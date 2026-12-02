// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/TaskSystem/Tasks/Animation_Task_DefaultPose.h,
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Pose.h
#pragma once

#include "Strata/Animation/Graph/GraphNode.h"
#include "Strata/Animation/Graph/PoseTask.h"

namespace Strata
{

	class AnimationNodeRegistry;

	// The task that writes the zero pose: the additive that adds nothing (identity rotations, zero translations and
	// scales), state Zero.
	struct ZeroPoseTask
	{
		static constexpr const char* c_Name = "ZeroPose";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;
		static bool Execute(const ZeroPoseTask& task, PoseTaskExecution& execution);
	};

	// "ZeroPose": the zero pose, an additive pose that adds nothing (what an additive input shows before it has anything to
	// add), without time, root motion or events.
	class ZeroPoseNode : public PoseNode
	{
	public:
		static constexpr const char* c_TypeName = "ZeroPose";

		explicit ZeroPoseNode(const AnimationNodeInstantiation& instantiation)
			: PoseNode(instantiation)
		{
		}

		const SyncTrack& GetSyncTrack() const override { return SyncTrack::GetDefault(); }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;
	};

	// Registers the ZeroPose node type.
	void RegisterZeroPoseNode(AnimationNodeRegistry& registry);

}
