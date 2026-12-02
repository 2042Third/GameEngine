// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/AnimationBlender.h, AnimationBlender.cpp
#pragma once

#include "Strata/Animation/AnimationTypes.h"
#include "Strata/Animation/Graph/AnimationGraphTypes.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <span>

namespace Strata
{

	class BoneMaskWeights;

	// How two root motion deltas combine (a blend's or a transition's).
	enum class RootMotionBlendMode : uint8_t
	{
		Blend = 0,    // Interpolated by the weight
		Additive,     // The target added onto the source by the weight
		IgnoreSource, // The target's alone
		IgnoreTarget  // The source's alone
	};

	// Blends poses: per joint its transform relative to its parent (translation, rotation, non-uniform scale), every span
	// holding one transform per joint of the skeleton. Rotations interpolate spherically along the shorter arc,
	// translations and scales linearly per component (Esoterica's poses have uniform scale; Strata's keep three).
	//
	// An additive pose holds per joint what to add to a pose: a translation and a scale to add (differences) and a rotation
	// applied in the joint's frame (base * additive); the zero pose (identity rotation, zero translation and scale) adds
	// nothing. Weights are clamped to [0, 1] (not finite: 0); masks weigh each joint's weight by theirs. The result may be
	// the source (or, for ModelSpaceBlend, the layer): each joint is read before it is written.
	class AnimationBlender
	{
	public:
		static glm::quat BlendRotation(const glm::quat& from, const glm::quat& to, float weight);
		static glm::vec3 BlendVector(const glm::vec3& from, const glm::vec3& to, float weight) { return from + (to - from) * weight; }
		static glm::quat AddRotation(const glm::quat& base, const glm::quat& additive, float weight);
		static glm::vec3 AddVector(const glm::vec3& base, const glm::vec3& additive, float weight) { return base + additive * weight; }
		static JointPose BlendJoint(const JointPose& from, const JointPose& to, float weight);
		static JointPose AddJoint(const JointPose& base, const JointPose& additive, float weight);
		// A weight as blends read it: within [0, 1], 0 for values that are not finite, and 1 within 1e-6 of it (blends skip
		// work at 0 and 1).
		static float SanitizeWeight(float weight);

		// Blends source towards target by weight. Weight 1 gives the target's transforms as they are (also with a mask:
		// "fully in the target", as Esoterica's); with a mask, joints whose masked weight is 0 keep the source's and 1 take
		// the target's.
		static void Blend(std::span<const JointPose> source, std::span<const JointPose> target, float weight, const BoneMaskWeights* mask,
			std::span<JointPose> result);
		// The same laid over the source (a layer): every joint the masked weight reaches is interpolated, also at weight 1;
		// joints it leaves at 0 keep the source's transforms bit for bit.
		static void OverlayBlend(std::span<const JointPose> source, std::span<const JointPose> target, float weight, const BoneMaskWeights* mask,
			std::span<JointPose> result);
		// Adds an additive pose onto the source by weight (masked per joint).
		static void AdditiveBlend(std::span<const JointPose> source, std::span<const JointPose> additive, float weight, const BoneMaskWeights* mask,
			std::span<JointPose> result);
		// Adds an additive pose onto the rest pose (what an additive laid over no pose gives).
		static void ApplyAdditiveToReferencePose(std::span<const JointPose> restPose, std::span<const JointPose> additive, float weight,
			const BoneMaskWeights* mask, std::span<JointPose> result);
		// Lays the layer over the base in model space: masked joints take the layer's orientation in the model (rotations
		// accumulated down the hierarchy, scale ignored as Esoterica's), translations and scales blend in parent space, and
		// the result is then blended over the base by weight. Root joints blend in parent space. `parents` are the skeleton's
		// (parents before children); `scratch0` and `scratch1` are poses of the joint count the blend overwrites; the result
		// must not be the base. Without a mask every joint takes the layer fully.
		static void ModelSpaceBlend(std::span<const JointIndex> parents, std::span<const JointPose> base, std::span<const JointPose> layer, float weight,
			const BoneMaskWeights* mask, std::span<JointPose> result, std::span<JointPose> scratch0, std::span<JointPose> scratch1);

		// Combines two root motion deltas (weight 0: the source, 1: the target).
		static AnimationTransform BlendRootMotionDeltas(const AnimationTransform& source, const AnimationTransform& target, float weight,
			RootMotionBlendMode mode = RootMotionBlendMode::Blend);
	private:
		static void ParentSpaceBlend(std::span<const JointPose> source, std::span<const JointPose> target, float weight, const BoneMaskWeights* mask,
			std::span<JointPose> result, bool isLayered);
	};

}
