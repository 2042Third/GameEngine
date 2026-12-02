#pragma once

#include "Strata/Animation/Graph/GraphNode.h"
#include "Strata/Animation/Graph/PoseTask.h"

namespace Strata
{

	class AnimationNodeRegistry;

	// The task that writes the skeleton's rest pose.
	struct ReferencePoseTask
	{
		static constexpr const char* c_Name = "ReferencePose";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;
		static bool Execute(const ReferencePoseTask& task, PoseTaskExecution& execution);
	};

	// "ReferencePose": the skeleton's rest pose, without time (a duration of 0 and the default sync track), root motion or
	// events. What a graph shows before it has anything to play, and the smallest graph there is.
	class ReferencePoseNode : public PoseNode
	{
	public:
		static constexpr const char* c_TypeName = "ReferencePose";

		explicit ReferencePoseNode(const AnimationNodeInstantiation& instantiation)
			: PoseNode(instantiation)
		{
		}

		const SyncTrack& GetSyncTrack() const override { return SyncTrack::GetDefault(); }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;
	};

	// Registers the ReferencePose node type.
	void RegisterReferencePoseNode(AnimationNodeRegistry& registry);

}
