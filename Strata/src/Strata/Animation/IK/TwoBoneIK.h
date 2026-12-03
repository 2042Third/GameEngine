// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/IK/TwoBoneIK.h, Code/Engine/Animation/IK/IK.h,
// Code/Base/Math/BlendWeight.h
#pragma once

#include "Strata/Animation/AnimationTypes.h"
#include "Strata/Animation/Graph/AnimationGraphTypes.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>

namespace Strata
{

	class Skeleton;

	// How an IK result is weighed in when its weight is below 1 (Esoterica's IKBlendMode): by moving the target from where
	// the effector is towards where it should be (cheap, and the chain stays solved for the moved target), or by blending
	// the joints' rotations before and after a full solve.
	enum class IKBlendMode : uint8_t
	{
		Effector = 0,
		Pose
	};

	// What the effector's rotation becomes: the target's (Esoterica), what the animation gave it in character space (a
	// hand keeps its orientation while the arm reaches), or what the chain's turn gives it (it keeps its rotation relative
	// to the lower bone).
	enum class IKEffectorRotation : uint8_t
	{
		Target = 0,
		Animated,
		Chain
	};

	// A joint's place in character space (relative to the animator's entity): where it is, the product of the rotations
	// from the root down, and the linear part of its transform (rotations and scales), which places its children.
	struct IKFrame
	{
		glm::vec3 Position = glm::vec3(0.0f);
		glm::quat Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		glm::mat3 Linear = glm::mat3(1.0f);

		// The frame of a child joint whose transform relative to this one is `local`.
		IKFrame Child(const JointPose& local) const;
		AnimationTransform ToTransform() const { return AnimationTransform { Position, Rotation }; }
	};

	// The three joints of a two-bone chain: the effector (a hand, a foot), its parent (the middle joint: elbow, knee) and
	// that one's parent (the root: shoulder, hip). A detached effector is no child of the middle joint but a control joint
	// the lower bone's tip follows, as rigs exported with IK controls have them (Blender's: the foot hangs from the root
	// and the lower leg ends where it is): the middle joint's distance to it in the pose being solved is the lower bone (so
	// whatever moves the chain before a solve moves the control with it), and a solve places it where the chain's tip went.
	struct TwoBoneIKChain
	{
		JointIndex Root = c_NoJoint;
		JointIndex Middle = c_NoJoint;
		JointIndex Effector = c_NoJoint;
		bool DetachedEffector = false;

		bool IsValid() const { return Effector != c_NoJoint; }
	};

	// What a solve needs beyond the chain and target. Positions and directions are in character space.
	struct TwoBoneIKSettings
	{
		IKEffectorRotation EffectorRotation = IKEffectorRotation::Target;
		IKBlendMode BlendMode = IKBlendMode::Effector;
		float Weight = 1.0f; // 0 to 1
		// Where the middle joint points: the chain turns about the root-to-target line so that the middle joint lies in the
		// plane of the root, the target and the pole, on the pole's side. Without a pole the chain bends in the plane it is
		// in.
		std::optional<glm::vec3> Pole;
		// A straight chain has no plane to bend in. It bends about RestHinge (an axis in the middle joint's space, from the
		// skeleton's rest pose: TwoBoneIK::ComputeRestHinge; zero when the rest pose is straight too), else about any axis
		// across it; with a BendDirection (zero: none) the middle joint then goes that way. A nearly straight chain bent
		// against RestHinge (a knee animated slightly hyperextended) bends RestHinge's way too.
		glm::vec3 RestHinge = glm::vec3(0.0f);
		glm::vec3 BendDirection = glm::vec3(0.0f);
	};

	// The weight of an IK node that is turned on and off: it moves linearly to 1 over BlendInTime seconds while on and to
	// 0 over BlendOutTime while off, from wherever it is (Esoterica's BlendWeight with a time each way; a time of 0 jumps).
	struct IKWeight
	{
		float Value = 0.0f;

		void Reset(bool on) { Value = on ? 1.0f : 0.0f; }
		float Update(float deltaTime, bool on, float blendInTime, float blendOutTime)
		{
			const float step = std::isfinite(deltaTime) ? std::max(deltaTime, 0.0f) : 0.0f;
			if (on)
				Value = blendInTime > 0.0f ? std::min(Value + step / blendInTime, 1.0f) : 1.0f;
			else
				Value = blendOutTime > 0.0f ? std::max(Value - step / blendOutTime, 0.0f) : 0.0f;
			return Value;
		}
	};

	namespace TwoBoneIK
	{

		// The chain ending at `effector`, or none when the effector does not exist or has fewer than two parents.
		std::optional<TwoBoneIKChain> FindChain(const Skeleton& skeleton, JointIndex effector);
		// The chain of `middle` and its parent whose tip follows the control joint `effector` (a detached effector), or none
		// when a joint does not exist, the middle joint has no parent, or the effector is the middle joint or one of its
		// parents (turning the chain would move it). An effector that is the middle joint's child makes the ordinary chain
		// (FindChain's: DetachedEffector false), as a rig whose foot hangs from its shin gives it with the knee named.
		std::optional<TwoBoneIKChain> FindDetachedChain(const Skeleton& skeleton, JointIndex effector, JointIndex middle);
		// Whether `ancestor` is one of `joint`'s parents (false for the joint itself and for joints that do not exist).
		bool IsBelow(const Skeleton& skeleton, JointIndex joint, JointIndex ancestor);
		// The joint whose name hashes to `id` (MakeAnimationID), or c_NoJoint.
		JointIndex FindJoint(const Skeleton& skeleton, AnimationID id);

		// A joint's frame in a pose of the skeleton (relative to the animator's entity); the identity frame for c_NoJoint.
		IKFrame ComputeFrame(const Skeleton& skeleton, std::span<const JointPose> pose, JointIndex joint);

		// The axis the middle joint bends about in the rest pose, in the middle joint's space; zero when the rest pose's
		// chain is straight (or a bone has no length).
		glm::vec3 ComputeRestHinge(const Skeleton& skeleton, const TwoBoneIKChain& chain);

		// Esoterica's analytic two-bone solve, on character-space transforms of the root, middle joint and effector: the
		// middle joint turns until the root-to-effector distance is the root-to-target distance (clamped to what the chain
		// reaches: fully stretched towards targets too far, fully folded towards targets too close), then the root turns the
		// effector onto the line to the target, then, with a pole, about that line. Rotations only: bone lengths stay. The
		// effector's rotation follows settings.EffectorRotation (a target rotation that is not finite keeps the animated
		// one). False, with the chain unchanged, when a bone has no length or the target's position is not finite.
		// Weight and BlendMode are not applied here (SolvePose applies them).
		bool Solve(std::array<AnimationTransform, 3>& chain, const AnimationTransform& target, const TwoBoneIKSettings& settings);

		// Solves the chain in a pose of the skeleton (joint transforms relative to their parents) for a character-space
		// target, writing the three joints' rotations (a detached effector's translation too: it goes where the chain's tip
		// went), weighted by settings.Weight as settings.BlendMode says. False, with the pose unchanged, for an invalid
		// chain, a weight of 0 or a bone without length (or a detached effector whose parent's scale is 0). Exact for chains
		// whose root's parents and root have uniform scale (the middle joint and effector may have any), and for detached
		// effectors whose parents scale uniformly.
		bool SolvePose(const Skeleton& skeleton, std::span<JointPose> pose, const TwoBoneIKChain& chain, const AnimationTransform& target, const TwoBoneIKSettings& settings);

		// The shortest rotation turning direction `from` onto `to` (identity when either has no length; a half turn about an
		// axis across them when they are opposite).
		glm::quat RotationBetween(const glm::vec3& from, const glm::vec3& to);

	}

}
