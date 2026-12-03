// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/IK/TwoBoneIK.cpp
#include "stpch.h"
#include "Strata/Animation/IK/TwoBoneIK.h"

#include "Strata/Animation/Skeleton.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace Strata
{

	namespace
	{

		// Shorter bones, and targets closer to the root, have no direction to solve with.
		constexpr float c_MinLength = 1.0e-5f;
		// Below this sine of the middle joint's angle a chain counts as straight: the plane it bends in comes from elsewhere
		// (Esoterica: the angle's cosine within 1e-5 of -1, a sine of about 4.5e-3).
		constexpr float c_StraightSine = 4.5e-3f;
		// Below this sine a nearly straight chain bent against its rest hinge (a knee animated slightly hyperextended, as
		// mocap and retargeted clips are) bends the rest pose's way: else it would bend further backwards, and the knee would
		// flip where the sine crosses c_StraightSine.
		constexpr float c_RestSideSine = 0.1f;

		float Length(const glm::vec3& vector)
		{
			return std::sqrt(glm::dot(vector, vector));
		}

		bool IsFinite(const glm::vec3& vector)
		{
			return std::isfinite(vector.x) && std::isfinite(vector.y) && std::isfinite(vector.z);
		}

		bool IsFinite(const glm::quat& rotation)
		{
			return std::isfinite(rotation.x) && std::isfinite(rotation.y) && std::isfinite(rotation.z) && std::isfinite(rotation.w);
		}

		// A unit axis across the unit vector `direction`: its cross product with the coordinate axis least aligned with it.
		glm::vec3 AnyPerpendicular(const glm::vec3& direction)
		{
			const glm::vec3 magnitude = glm::abs(direction);
			glm::vec3 axis(0.0f, 0.0f, 1.0f);
			if (magnitude.x <= magnitude.y && magnitude.x <= magnitude.z)
				axis = glm::vec3(1.0f, 0.0f, 0.0f);
			else if (magnitude.y <= magnitude.z)
				axis = glm::vec3(0.0f, 1.0f, 0.0f);
			return glm::normalize(glm::cross(direction, axis));
		}

		// Turns the chain's transforms from index `first` on about `pivot` by `rotation`.
		void RotateChain(std::array<AnimationTransform, 3>& chain, size_t first, const glm::vec3& pivot, const glm::quat& rotation)
		{
			for (size_t index = first; index < chain.size(); index++)
			{
				chain[index].Translation = pivot + rotation * (chain[index].Translation - pivot);
				chain[index].Rotation = AnimationMath::Normalize(rotation * chain[index].Rotation);
			}
		}

		// The frame of a joint relative to its parent (its transform as a frame).
		IKFrame LocalFrame(const JointPose& local)
		{
			return IKFrame().Child(local);
		}

		// `outer` applied after `inner`: the frame `inner` describes relative to `outer`, made absolute.
		IKFrame Compose(const IKFrame& outer, const IKFrame& inner)
		{
			IKFrame frame;
			frame.Position = outer.Position + outer.Linear * inner.Position;
			frame.Rotation = AnimationMath::Normalize(outer.Rotation * inner.Rotation);
			frame.Linear = outer.Linear * inner.Linear;
			return frame;
		}

	}

	IKFrame IKFrame::Child(const JointPose& local) const
	{
		glm::mat3 rotationScale = glm::mat3_cast(local.Rotation);
		rotationScale[0] *= local.Scale.x;
		rotationScale[1] *= local.Scale.y;
		rotationScale[2] *= local.Scale.z;
		IKFrame frame;
		frame.Position = Position + Linear * local.Translation;
		frame.Rotation = AnimationMath::Normalize(Rotation * local.Rotation);
		frame.Linear = Linear * rotationScale;
		return frame;
	}

	namespace TwoBoneIK
	{

		std::optional<TwoBoneIKChain> FindChain(const Skeleton& skeleton, JointIndex effector)
		{
			if (effector >= skeleton.GetJointCount())
				return std::nullopt;
			const JointIndex middle = skeleton.GetParent(effector);
			if (middle == c_NoJoint)
				return std::nullopt;
			const JointIndex root = skeleton.GetParent(middle);
			if (root == c_NoJoint)
				return std::nullopt;
			return TwoBoneIKChain { root, middle, effector };
		}

		std::optional<TwoBoneIKChain> FindDetachedChain(const Skeleton& skeleton, JointIndex effector, JointIndex middle)
		{
			const uint32_t jointCount = skeleton.GetJointCount();
			if (effector >= jointCount || middle >= jointCount)
				return std::nullopt;
			const JointIndex root = skeleton.GetParent(middle);
			if (root == c_NoJoint || effector == middle || IsBelow(skeleton, middle, effector))
				return std::nullopt;
			// The middle joint's own child is an ordinary chain's effector: nothing to place, the turns carry it.
			if (skeleton.GetParent(effector) == middle)
				return TwoBoneIKChain { root, middle, effector, false };
			return TwoBoneIKChain { root, middle, effector, true };
		}

		bool IsBelow(const Skeleton& skeleton, JointIndex joint, JointIndex ancestor)
		{
			const uint32_t jointCount = skeleton.GetJointCount();
			if (joint >= jointCount || ancestor >= jointCount)
				return false;
			// The bound keeps a malformed hierarchy from looping.
			JointIndex parent = skeleton.GetParent(joint);
			for (uint32_t step = 0; parent != c_NoJoint && parent < jointCount && step <= jointCount; step++)
			{
				if (parent == ancestor)
					return true;
				parent = skeleton.GetParent(parent);
			}
			return false;
		}

		JointIndex FindJoint(const Skeleton& skeleton, AnimationID id)
		{
			if (id == c_NoAnimationID)
				return c_NoJoint;
			const std::vector<std::string>& names = skeleton.GetJointNames();
			for (size_t index = 0; index < names.size(); index++)
			{
				if (MakeAnimationID(names[index]) == id)
					return static_cast<JointIndex>(index);
			}
			return c_NoJoint;
		}

		IKFrame ComputeFrame(const Skeleton& skeleton, std::span<const JointPose> pose, JointIndex joint)
		{
			const uint32_t jointCount = skeleton.GetJointCount();
			if (joint >= jointCount || pose.size() < jointCount)
				return IKFrame();
			// Up the parents, composing each parent's frame outside what is composed so far (no storage for the path). The
			// step bound keeps a malformed hierarchy from looping.
			IKFrame frame = LocalFrame(pose[joint]);
			JointIndex parent = skeleton.GetParent(joint);
			for (uint32_t step = 0; parent != c_NoJoint && parent < jointCount && step < jointCount; step++)
			{
				frame = Compose(LocalFrame(pose[parent]), frame);
				parent = skeleton.GetParent(parent);
			}
			return frame;
		}

		glm::vec3 ComputeRestHinge(const Skeleton& skeleton, const TwoBoneIKChain& chain)
		{
			const std::span<const JointPose> rest = skeleton.GetRestPose();
			const IKFrame root = ComputeFrame(skeleton, rest, chain.Root);
			const IKFrame middle = ComputeFrame(skeleton, rest, chain.Middle);
			const IKFrame effector = ComputeFrame(skeleton, rest, chain.Effector);
			const glm::vec3 upper = middle.Position - root.Position;
			const glm::vec3 lower = effector.Position - middle.Position;
			const float upperLength = Length(upper);
			const float lowerLength = Length(lower);
			if (upperLength < c_MinLength || lowerLength < c_MinLength)
				return glm::vec3(0.0f);
			const glm::vec3 cross = glm::cross(lower / lowerLength, upper / upperLength);
			const float sine = Length(cross);
			if (!(sine >= c_StraightSine))
				return glm::vec3(0.0f);
			return glm::conjugate(middle.Rotation) * (cross / sine);
		}

		glm::quat RotationBetween(const glm::vec3& from, const glm::vec3& to)
		{
			const float fromLength = Length(from);
			const float toLength = Length(to);
			if (!(fromLength > 1.0e-12f) || !(toLength > 1.0e-12f) || !std::isfinite(fromLength) || !std::isfinite(toLength))
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			const glm::vec3 a = from / fromLength;
			const glm::vec3 b = to / toLength;
			const float cosine = glm::dot(a, b);
			const glm::vec3 cross = glm::cross(a, b);
			const float sine = Length(cross);
			// The angle from atan2 is accurate near 0 and near a half turn (1 + cos is not, in floats).
			if (!(sine > 1.0e-12f))
				return cosine > 0.0f ? glm::quat(1.0f, 0.0f, 0.0f, 0.0f) : glm::angleAxis(glm::pi<float>(), AnyPerpendicular(a));
			return AnimationMath::Normalize(glm::angleAxis(std::atan2(sine, cosine), cross / sine));
		}

		bool Solve(std::array<AnimationTransform, 3>& chain, const AnimationTransform& target, const TwoBoneIKSettings& settings)
		{
			const glm::vec3 root = chain[0].Translation;
			const glm::vec3 middle = chain[1].Translation;
			const glm::vec3 upper = middle - root;
			const glm::vec3 lower = chain[2].Translation - middle;
			const float upperLength = Length(upper);
			const float lowerLength = Length(lower);
			if (!(upperLength >= c_MinLength) || !(lowerLength >= c_MinLength) || !std::isfinite(upperLength) || !std::isfinite(lowerLength)
				|| !IsFinite(target.Translation))
				return false;
			const glm::quat animatedEffector = chain[2].Rotation;
			const glm::vec3 upperDirection = upper / upperLength;
			const glm::vec3 lowerDirection = lower / lowerLength;
			const glm::vec3 toTarget = target.Translation - root;
			const float targetDistance = Length(toTarget);

			// The middle joint's inner angle now (atan2: accurate near straight and folded) and the one the target's distance
			// needs (law of cosines; clamped, so unreachable targets stretch or fold the chain fully).
			const glm::vec3 cross = glm::cross(lowerDirection, upperDirection);
			const float sine = Length(cross);
			float angle = std::atan2(sine, -glm::dot(upperDirection, lowerDirection));
			const float desiredCosine = std::clamp((upperLength * upperLength + lowerLength * lowerLength - targetDistance * targetDistance)
				/ (2.0f * upperLength * lowerLength), -1.0f, 1.0f);
			const float desiredAngle = std::acos(desiredCosine);

			// The hinge: the axis across both bones, or for a straight chain the rest pose's (Esoterica), made to cross the
			// upper bone; any axis across it when there is none. A nearly straight chain bent against the rest hinge turns
			// about the opposite axis, its angle measured past straight, so it bends the rest pose's way.
			const bool straight = !(sine >= c_StraightSine);
			glm::vec3 hinge(0.0f);
			if (!straight)
			{
				hinge = cross / sine;
				const glm::vec3 restHinge = chain[1].Rotation * settings.RestHinge;
				if (sine < c_RestSideSine && glm::dot(upperDirection, lowerDirection) > 0.0f && glm::dot(hinge, restHinge) < 0.0f)
				{
					hinge = -hinge;
					angle = 2.0f * glm::pi<float>() - angle;
				}
			}
			else
			{
				hinge = chain[1].Rotation * settings.RestHinge;
				hinge -= glm::dot(hinge, upperDirection) * upperDirection;
				const float hingeLength = Length(hinge);
				hinge = hingeLength >= 1.0e-3f && std::isfinite(hingeLength) ? hinge / hingeLength : AnyPerpendicular(upperDirection);
			}
			RotateChain(chain, 1, middle, glm::angleAxis(desiredAngle - angle, hinge));

			// The root turns the effector onto the line to the target.
			const glm::vec3 toEffector = chain[2].Translation - root;
			if (targetDistance >= c_MinLength && Length(toEffector) >= c_MinLength)
				RotateChain(chain, 0, root, RotationBetween(toEffector, toTarget));

			// The pole (or, for a straight chain, the bend direction) turns the chain about the root-to-effector line: the
			// middle joint goes to the pole's side of it.
			std::optional<glm::vec3> pole = settings.Pole;
			if (!pole && straight && Length(settings.BendDirection) >= c_MinLength)
				pole = root + settings.BendDirection;
			if (pole && IsFinite(*pole))
			{
				const glm::vec3 axis = chain[2].Translation - root;
				const float axisLength = Length(axis);
				if (axisLength >= c_MinLength)
				{
					const glm::vec3 direction = axis / axisLength;
					glm::vec3 bend = chain[1].Translation - root;
					bend -= glm::dot(bend, direction) * direction;
					glm::vec3 wanted = *pole - root;
					wanted -= glm::dot(wanted, direction) * direction;
					if (Length(bend) >= c_MinLength && Length(wanted) >= c_MinLength)
					{
						const float twist = std::atan2(glm::dot(glm::cross(bend, wanted), direction), glm::dot(bend, wanted));
						RotateChain(chain, 0, root, glm::angleAxis(twist, direction));
					}
				}
			}

			switch (settings.EffectorRotation)
			{
				// A target rotation that is not finite (bad data) keeps the animation's.
				case IKEffectorRotation::Target: chain[2].Rotation = IsFinite(target.Rotation) ? AnimationMath::Normalize(target.Rotation) : animatedEffector; break;
				case IKEffectorRotation::Animated: chain[2].Rotation = animatedEffector; break;
				case IKEffectorRotation::Chain: break;
			}
			return true;
		}

		bool SolvePose(const Skeleton& skeleton, std::span<JointPose> pose, const TwoBoneIKChain& chain, const AnimationTransform& target, const TwoBoneIKSettings& settings)
		{
			const uint32_t jointCount = skeleton.GetJointCount();
			if (pose.size() < jointCount || chain.Effector >= jointCount || chain.Middle >= jointCount || chain.Root >= jointCount
				|| skeleton.GetParent(chain.Middle) != chain.Root)
				return false;
			if (chain.DetachedEffector ? !FindDetachedChain(skeleton, chain.Effector, chain.Middle) : skeleton.GetParent(chain.Effector) != chain.Middle)
				return false;
			const float weight = std::isfinite(settings.Weight) ? std::clamp(settings.Weight, 0.0f, 1.0f) : 0.0f;
			if (weight <= 0.0f)
				return false;

			const IKFrame parent = ComputeFrame(skeleton, pose, skeleton.GetParent(chain.Root));
			const IKFrame root = parent.Child(pose[chain.Root]);
			const IKFrame middle = root.Child(pose[chain.Middle]);
			const IKFrame effector = chain.DetachedEffector ? ComputeFrame(skeleton, pose, chain.Effector) : middle.Child(pose[chain.Effector]);
			// A detached effector is placed in its parent's space; turns keep that space's scale, so it is checked now.
			const JointIndex effectorParent = skeleton.GetParent(chain.Effector);
			if (chain.DetachedEffector && !(std::abs(glm::determinant(ComputeFrame(skeleton, pose, effectorParent).Linear)) > 1.0e-12f))
				return false;
			std::array<AnimationTransform, 3> transforms = { root.ToTransform(), middle.ToTransform(), effector.ToTransform() };

			AnimationTransform goal = target;
			if (!IsFinite(target.Rotation))
				goal.Rotation = effector.Rotation;
			if (settings.BlendMode == IKBlendMode::Effector && weight < 1.0f)
			{
				goal.Translation = effector.Position + (target.Translation - effector.Position) * weight;
				goal.Rotation = AnimationMath::Slerp(effector.Rotation, AnimationMath::Normalize(goal.Rotation), weight);
			}
			if (!Solve(transforms, goal, settings))
				return false;

			// Back to rotations relative to the parents (the solve turned the joints; their translations stay).
			const bool blendPose = settings.BlendMode == IKBlendMode::Pose && weight < 1.0f;
			glm::quat rootRotation = AnimationMath::Normalize(glm::conjugate(parent.Rotation) * transforms[0].Rotation);
			glm::quat middleRotation = AnimationMath::Normalize(glm::conjugate(transforms[0].Rotation) * transforms[1].Rotation);
			if (blendPose)
			{
				rootRotation = AnimationMath::Slerp(pose[chain.Root].Rotation, rootRotation, weight);
				middleRotation = AnimationMath::Slerp(pose[chain.Middle].Rotation, middleRotation, weight);
			}
			pose[chain.Root].Rotation = rootRotation;
			pose[chain.Middle].Rotation = middleRotation;
			if (!chain.DetachedEffector)
			{
				glm::quat effectorRotation = AnimationMath::Normalize(glm::conjugate(transforms[1].Rotation) * transforms[2].Rotation);
				if (blendPose)
					effectorRotation = AnimationMath::Slerp(pose[chain.Effector].Rotation, effectorRotation, weight);
				pose[chain.Effector].Rotation = effectorRotation;
				return true;
			}

			// The detached effector goes where the chain's tip went, in its parent's space as the turns left it (its parent may
			// hang below the root).
			const IKFrame placed = ComputeFrame(skeleton, pose, effectorParent);
			glm::vec3 translation = glm::inverse(placed.Linear) * (transforms[2].Translation - placed.Position);
			glm::quat rotation = AnimationMath::Normalize(glm::conjugate(placed.Rotation) * transforms[2].Rotation);
			if (blendPose)
			{
				translation = pose[chain.Effector].Translation + (translation - pose[chain.Effector].Translation) * weight;
				rotation = AnimationMath::Slerp(pose[chain.Effector].Rotation, rotation, weight);
			}
			if (IsFinite(translation) && IsFinite(rotation))
			{
				pose[chain.Effector].Translation = translation;
				pose[chain.Effector].Rotation = rotation;
			}
			return true;
		}

	}

}
