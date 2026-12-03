// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/AnimationBlender.h, AnimationBlender.cpp
#include "stpch.h"
#include "Strata/Animation/AnimationBlender.h"

#include "Strata/Animation/Graph/BoneMaskTask.h"

#include <algorithm>
#include <cmath>

namespace Strata
{

	namespace
	{

		// Esoterica's Math::Epsilon: weights this close to 1 count as 1, so that blends skip the work.
		constexpr float c_WeightEpsilon = 1.0e-6f;

		void CopyPose(std::span<const JointPose> source, std::span<JointPose> result)
		{
			if (source.data() != result.data())
				std::copy(source.begin(), source.end(), result.begin());
		}

		bool SameSizes(size_t a, size_t b, size_t c)
		{
			return a == b && b == c;
		}

	}

	glm::quat AnimationBlender::BlendRotation(const glm::quat& from, const glm::quat& to, float weight)
	{
		return AnimationMath::Slerp(from, to, weight);
	}

	glm::quat AnimationBlender::AddRotation(const glm::quat& base, const glm::quat& additive, float weight)
	{
		// Esoterica's additive rotation (quat1 * quat0 in its order of application): the additive turns the joint in its own
		// frame, by the weight's share.
		return AnimationMath::Slerp(base, AnimationMath::Normalize(base * additive), weight);
	}

	JointPose AnimationBlender::BlendJoint(const JointPose& from, const JointPose& to, float weight)
	{
		JointPose result;
		result.Translation = BlendVector(from.Translation, to.Translation, weight);
		result.Rotation = BlendRotation(from.Rotation, to.Rotation, weight);
		result.Scale = BlendVector(from.Scale, to.Scale, weight);
		return result;
	}

	JointPose AnimationBlender::AddJoint(const JointPose& base, const JointPose& additive, float weight)
	{
		JointPose result;
		result.Translation = AddVector(base.Translation, additive.Translation, weight);
		result.Rotation = AddRotation(base.Rotation, additive.Rotation, weight);
		result.Scale = AddVector(base.Scale, additive.Scale, weight);
		return result;
	}

	float AnimationBlender::SanitizeWeight(float weight)
	{
		if (!std::isfinite(weight) || weight <= 0.0f)
			return 0.0f;
		if (weight >= 1.0f || std::abs(weight - 1.0f) <= c_WeightEpsilon)
			return 1.0f;
		return weight;
	}

	void AnimationBlender::ParentSpaceBlend(std::span<const JointPose> source, std::span<const JointPose> target, float weight, const BoneMaskWeights* mask,
		std::span<JointPose> result, bool isLayered)
	{
		if (!SameSizes(source.size(), target.size(), result.size()))
			return;
		weight = SanitizeWeight(weight);
		if (weight == 0.0f)
		{
			CopyPose(source, result);
			return;
		}
		// Fully in the target: without layering on top of a pose, the blend is the target.
		if (!isLayered && weight == 1.0f)
		{
			CopyPose(target, result);
			return;
		}
		for (size_t joint = 0; joint < result.size(); joint++)
		{
			const float jointWeight = mask ? SanitizeWeight(weight * mask->GetWeight(static_cast<JointIndex>(joint))) : weight;
			if (jointWeight == 0.0f)
				result[joint] = source[joint];
			else if (!isLayered && jointWeight == 1.0f)
				result[joint] = target[joint];
			else
				result[joint] = BlendJoint(source[joint], target[joint], jointWeight);
		}
	}

	void AnimationBlender::Blend(std::span<const JointPose> source, std::span<const JointPose> target, float weight, const BoneMaskWeights* mask,
		std::span<JointPose> result)
	{
		ParentSpaceBlend(source, target, weight, mask, result, false);
	}

	void AnimationBlender::OverlayBlend(std::span<const JointPose> source, std::span<const JointPose> target, float weight, const BoneMaskWeights* mask,
		std::span<JointPose> result)
	{
		ParentSpaceBlend(source, target, weight, mask, result, true);
	}

	void AnimationBlender::AdditiveBlend(std::span<const JointPose> source, std::span<const JointPose> additive, float weight, const BoneMaskWeights* mask,
		std::span<JointPose> result)
	{
		if (!SameSizes(source.size(), additive.size(), result.size()))
			return;
		weight = SanitizeWeight(weight);
		if (weight == 0.0f)
		{
			CopyPose(source, result);
			return;
		}
		for (size_t joint = 0; joint < result.size(); joint++)
		{
			const float jointWeight = mask ? SanitizeWeight(weight * mask->GetWeight(static_cast<JointIndex>(joint))) : weight;
			result[joint] = jointWeight == 0.0f ? source[joint] : AddJoint(source[joint], additive[joint], jointWeight);
		}
	}

	void AnimationBlender::ApplyAdditiveToReferencePose(std::span<const JointPose> restPose, std::span<const JointPose> additive, float weight,
		const BoneMaskWeights* mask, std::span<JointPose> result)
	{
		AdditiveBlend(restPose, additive, weight, mask, result);
	}

	void AnimationBlender::ModelSpaceBlend(std::span<const JointIndex> parents, std::span<const JointPose> base, std::span<const JointPose> layer, float weight,
		const BoneMaskWeights* mask, std::span<JointPose> result, std::span<JointPose> scratch0, std::span<JointPose> scratch1)
	{
		const size_t joints = result.size();
		if (!SameSizes(base.size(), layer.size(), joints) || parents.size() != joints || scratch0.size() != joints || scratch1.size() != joints
			|| base.data() == result.data())
			return;
		weight = SanitizeWeight(weight);
		if (weight == 0.0f)
		{
			CopyPose(base, result);
			return;
		}

		// The model-space rotations of both poses (scale left out, as Esoterica's): scratch0 holds the base's, scratch1 the
		// layer's and then, joint by joint, the result's (a joint's own layer rotation is read before it is replaced, and
		// its children need only the result's).
		for (size_t joint = 0; joint < joints; joint++)
		{
			const JointIndex parent = parents[joint];
			const bool isRoot = parent == c_NoJoint || parent >= joint;
			scratch0[joint].Rotation = isRoot ? base[joint].Rotation : scratch0[parent].Rotation * base[joint].Rotation;
			scratch1[joint].Rotation = isRoot ? layer[joint].Rotation : scratch1[parent].Rotation * layer[joint].Rotation;
		}

		for (size_t joint = 0; joint < joints; joint++)
		{
			const JointIndex parent = parents[joint];
			const bool isRoot = parent == c_NoJoint || parent >= joint;
			const float jointWeight = mask ? SanitizeWeight(mask->GetWeight(static_cast<JointIndex>(joint))) : 1.0f;
			const JointPose baseJoint = base[joint];
			const JointPose layerJoint = layer[joint];
			if (jointWeight == 0.0f)
			{
				// Masked out: the base's transform, under the result's parent (whose model rotation its blended children read).
				// (Esoterica leaves a masked-out root at the layer's and records the base's model rotation for other joints,
				// which turns masked-in joints below a gap in the mask against the wrong parent.)
				result[joint] = baseJoint;
				scratch1[joint].Rotation = isRoot ? baseJoint.Rotation : scratch1[parent].Rotation * baseJoint.Rotation;
				continue;
			}
			result[joint].Translation = BlendVector(baseJoint.Translation, layerJoint.Translation, jointWeight);
			result[joint].Scale = BlendVector(baseJoint.Scale, layerJoint.Scale, jointWeight);
			if (isRoot)
			{
				// Roots blend in parent space (their model rotation is their own).
				result[joint].Rotation = BlendRotation(baseJoint.Rotation, layerJoint.Rotation, jointWeight);
				scratch1[joint].Rotation = result[joint].Rotation;
				continue;
			}
			const glm::quat modelRotation = BlendRotation(scratch0[joint].Rotation, scratch1[joint].Rotation, jointWeight);
			result[joint].Rotation = AnimationMath::Normalize(glm::inverse(scratch1[parent].Rotation) * modelRotation);
			scratch1[joint].Rotation = modelRotation;
		}

		// The model-space result laid over the base by the layer's weight.
		ParentSpaceBlend(base, result, weight, nullptr, result, false);
	}

	AnimationTransform AnimationBlender::BlendRootMotionDeltas(const AnimationTransform& source, const AnimationTransform& target, float weight,
		RootMotionBlendMode mode)
	{
		if (!std::isfinite(weight))
			weight = 0.0f;
		if (weight <= 0.0f || mode == RootMotionBlendMode::IgnoreTarget)
			return source;
		if (weight >= 1.0f || mode == RootMotionBlendMode::IgnoreSource)
			return target;
		AnimationTransform result;
		if (mode == RootMotionBlendMode::Additive)
		{
			result.Rotation = AddRotation(source.Rotation, target.Rotation, weight);
			result.Translation = AddVector(source.Translation, target.Translation, weight);
		}
		else
		{
			result.Rotation = BlendRotation(source.Rotation, target.Rotation, weight);
			result.Translation = BlendVector(source.Translation, target.Translation, weight);
		}
		return result;
	}

}
