// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/TaskSystem/Tasks/Animation_Task_Blend.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/BlendTasks.h"

#include "Strata/Animation/AnimationBlender.h"
#include "Strata/Animation/Graph/BoneMaskTask.h"
#include "Strata/Animation/Skeleton.h"

#include <algorithm>
#include <optional>

namespace Strata
{

	namespace
	{

		JointPose MakeZeroJoint()
		{
			return JointPose { glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(0.0f) };
		}

		// The mask a task names, evaluated on the stage's binding: none (no list, or an empty one: every joint fully), or the
		// weights. False for a list naming masks the binding lacks.
		bool ResolveMask(const BoneMaskTaskList* list, const PoseTaskExecution& execution, std::optional<BoneMaskWeights>& outWeights)
		{
			if (!list || !list->HasTasks())
				return true;
			outWeights.emplace(*list, execution.GetBinding());
			return outWeights->IsValid();
		}

		void WriteRest(const Skeleton& skeleton, PoseBuffer& buffer)
		{
			const std::vector<JointPose>& rest = skeleton.GetRestPose();
			std::copy_n(rest.begin(), std::min(rest.size(), buffer.Joints.size()), buffer.Joints.begin());
			buffer.State = PoseState::Reference;
		}

		// A buffer without a pose filled with what it stands for: the zero pose beside an additive pose, the rest pose
		// otherwise.
		void FillUnset(const Skeleton& skeleton, PoseBuffer& buffer, bool additive)
		{
			if (additive)
			{
				std::fill(buffer.Joints.begin(), buffer.Joints.end(), MakeZeroJoint());
				buffer.State = PoseState::Zero;
			}
			else
			{
				WriteRest(skeleton, buffer);
			}
		}

		// The target's joints to read: its pose, or (without one) the rest pose or a temporary zero pose (outTemporary, to
		// release). False when the pool is exhausted.
		bool ResolveTarget(PoseTaskExecution& execution, const PoseBuffer& target, bool additive, std::span<const JointPose>& outJoints, int16_t& outTemporary)
		{
			outTemporary = -1;
			if (IsPoseSet(target.State))
			{
				outJoints = target.Joints;
				return true;
			}
			if (!additive)
			{
				outJoints = execution.GetSkeleton().GetRestPose();
				return true;
			}
			PoseBuffer* zero = execution.GetTemporaryPoseBuffer(outTemporary);
			if (!zero)
				return false;
			FillUnset(execution.GetSkeleton(), *zero, true);
			outJoints = zero->Joints;
			return true;
		}

		bool SizesMatch(const PoseBuffer& a, const PoseBuffer& b, const Skeleton& skeleton)
		{
			return a.Joints.size() == skeleton.GetJointCount() && b.Joints.size() == skeleton.GetJointCount();
		}

		// Blend and Overlay differ only in how the target is laid on.
		template<typename Task>
		bool ExecuteParentSpaceBlend(const Task& task, PoseTaskExecution& execution, bool isOverlay)
		{
			PoseBuffer* source = execution.TransferDependencyPoseBuffer(0);
			const PoseBuffer* target = execution.AccessDependencyPoseBuffer(1);
			if (!source || !target)
				return false;
			const Skeleton& skeleton = execution.GetSkeleton();
			if (!SizesMatch(*source, *target, skeleton))
				return false;
			const bool sourceSet = IsPoseSet(source->State);
			const bool targetSet = IsPoseSet(target->State);
			// Nothing to blend (an overlay without a target changes nothing).
			if ((!sourceSet && !targetSet) || (isOverlay && !targetSet))
			{
				execution.ReleaseDependencyPoseBuffer(1);
				return true;
			}
			if (sourceSet && targetSet && IsAdditivePose(source->State) != IsAdditivePose(target->State))
			{
				WriteRest(skeleton, *source);
				execution.ReleaseDependencyPoseBuffer(1);
				return true;
			}
			std::optional<BoneMaskWeights> mask;
			if (!ResolveMask(task.Mask, execution, mask))
				return false;
			const bool additive = (sourceSet && IsAdditivePose(source->State)) || (targetSet && IsAdditivePose(target->State));
			if (!sourceSet)
				FillUnset(skeleton, *source, additive);
			std::span<const JointPose> targetJoints;
			int16_t temporary = -1;
			if (!ResolveTarget(execution, *target, additive, targetJoints, temporary))
				return false;
			const BoneMaskWeights* weights = mask ? &*mask : nullptr;
			if (isOverlay)
				AnimationBlender::OverlayBlend(source->Joints, targetJoints, task.Weight, weights, source->Joints);
			else
				AnimationBlender::Blend(source->Joints, targetJoints, task.Weight, weights, source->Joints);
			source->State = additive ? PoseState::Additive : PoseState::Pose;
			if (temporary >= 0)
				execution.ReleaseTemporaryPoseBuffer(temporary);
			execution.ReleaseDependencyPoseBuffer(1);
			return true;
		}

	}

	BlendTask BlendTask::Make(float weight, const BoneMaskTaskList* mask)
	{
		return BlendTask { mask, AnimationBlender::SanitizeWeight(weight) };
	}

	bool BlendTask::Execute(const BlendTask& task, PoseTaskExecution& execution)
	{
		return ExecuteParentSpaceBlend(task, execution, false);
	}

	OverlayBlendTask OverlayBlendTask::Make(float weight, const BoneMaskTaskList* mask)
	{
		return OverlayBlendTask { mask, AnimationBlender::SanitizeWeight(weight) };
	}

	bool OverlayBlendTask::Execute(const OverlayBlendTask& task, PoseTaskExecution& execution)
	{
		return ExecuteParentSpaceBlend(task, execution, true);
	}

	AdditiveBlendTask AdditiveBlendTask::Make(float weight, const BoneMaskTaskList* mask)
	{
		return AdditiveBlendTask { mask, AnimationBlender::SanitizeWeight(weight) };
	}

	bool AdditiveBlendTask::Execute(const AdditiveBlendTask& task, PoseTaskExecution& execution)
	{
		PoseBuffer* source = execution.TransferDependencyPoseBuffer(0);
		const PoseBuffer* target = execution.AccessDependencyPoseBuffer(1);
		if (!source || !target)
			return false;
		const Skeleton& skeleton = execution.GetSkeleton();
		if (!SizesMatch(*source, *target, skeleton))
			return false;
		// Nothing to add.
		if (!IsPoseSet(target->State) || target->State == PoseState::Zero)
		{
			execution.ReleaseDependencyPoseBuffer(1);
			return true;
		}
		if (!IsAdditivePose(target->State))
		{
			WriteRest(skeleton, *source);
			execution.ReleaseDependencyPoseBuffer(1);
			return true;
		}
		std::optional<BoneMaskWeights> mask;
		if (!ResolveMask(task.Mask, execution, mask))
			return false;
		const BoneMaskWeights* weights = mask ? &*mask : nullptr;
		if (IsPoseSet(source->State))
		{
			AnimationBlender::AdditiveBlend(source->Joints, target->Joints, task.Weight, weights, source->Joints);
			source->State = IsAdditivePose(source->State) ? PoseState::Additive : PoseState::Pose;
		}
		else
		{
			AnimationBlender::ApplyAdditiveToReferencePose(skeleton.GetRestPose(), target->Joints, task.Weight, weights, source->Joints);
			source->State = PoseState::Pose;
		}
		execution.ReleaseDependencyPoseBuffer(1);
		return true;
	}

	ModelSpaceBlendTask ModelSpaceBlendTask::Make(float weight, const BoneMaskTaskList* mask)
	{
		return ModelSpaceBlendTask { mask, AnimationBlender::SanitizeWeight(weight) };
	}

	bool ModelSpaceBlendTask::Execute(const ModelSpaceBlendTask& task, PoseTaskExecution& execution)
	{
		const PoseBuffer* base = execution.AccessDependencyPoseBuffer(0);
		PoseBuffer* layer = execution.TransferDependencyPoseBuffer(1);
		if (!base || !layer)
			return false;
		const Skeleton& skeleton = execution.GetSkeleton();
		if (!SizesMatch(*base, *layer, skeleton))
			return false;
		const bool baseSet = IsPoseSet(base->State);
		const bool layerSet = IsPoseSet(layer->State);
		if (!baseSet && !layerSet)
		{
			execution.ReleaseDependencyPoseBuffer(0);
			return true;
		}
		if ((baseSet && IsAdditivePose(base->State)) || (layerSet && IsAdditivePose(layer->State)))
		{
			WriteRest(skeleton, *layer);
			execution.ReleaseDependencyPoseBuffer(0);
			return true;
		}
		std::optional<BoneMaskWeights> mask;
		if (!ResolveMask(task.Mask, execution, mask))
			return false;
		if (!layerSet)
			WriteRest(skeleton, *layer);
		const std::span<const JointPose> baseJoints = baseSet ? std::span<const JointPose>(base->Joints) : std::span<const JointPose>(skeleton.GetRestPose());
		int16_t scratch0 = -1;
		int16_t scratch1 = -1;
		PoseBuffer* scratchBuffer0 = execution.GetTemporaryPoseBuffer(scratch0);
		PoseBuffer* scratchBuffer1 = scratchBuffer0 ? execution.GetTemporaryPoseBuffer(scratch1) : nullptr;
		if (!scratchBuffer0 || !scratchBuffer1)
		{
			if (scratchBuffer0)
				execution.ReleaseTemporaryPoseBuffer(scratch0);
			return false;
		}
		AnimationBlender::ModelSpaceBlend(skeleton.GetParents(), baseJoints, layer->Joints, task.Weight, mask ? &*mask : nullptr, layer->Joints,
			scratchBuffer0->Joints, scratchBuffer1->Joints);
		layer->State = PoseState::Pose;
		execution.ReleaseTemporaryPoseBuffer(scratch1);
		execution.ReleaseTemporaryPoseBuffer(scratch0);
		execution.ReleaseDependencyPoseBuffer(0);
		return true;
	}

}
