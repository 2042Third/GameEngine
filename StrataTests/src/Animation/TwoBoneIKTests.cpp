#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/IKTestUtils.h"
#include "Strata/Animation/IK/TwoBoneIK.h"

#include <glm/gtc/quaternion.hpp>

#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// A small deterministic generator (the standard distributions differ between standard libraries).
	class ChainRandom
	{
	public:
		explicit ChainRandom(uint32_t seed)
			: m_State(seed)
		{
		}
		float Next(float min, float max)
		{
			m_State = m_State * 1664525u + 1013904223u;
			return min + (max - min) * static_cast<float>(m_State >> 8) / static_cast<float>(1u << 24);
		}
		glm::vec3 Direction()
		{
			for (;;)
			{
				const glm::vec3 vector(Next(-1.0f, 1.0f), Next(-1.0f, 1.0f), Next(-1.0f, 1.0f));
				const float length = glm::length(vector);
				if (length > 0.1f && length <= 1.0f)
					return vector / length;
			}
		}
		glm::quat Rotation() { return glm::angleAxis(Next(-3.0f, 3.0f), Direction()); }
	private:
		uint32_t m_State = 0;
	};

	std::array<AnimationTransform, 3> ChainOf(const glm::vec3& root, const glm::vec3& middle, const glm::vec3& effector)
	{
		return { AnimationTransform { root, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) }, AnimationTransform { middle, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
			AnimationTransform { effector, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) } };
	}

	float BoneLength(const std::array<AnimationTransform, 3>& chain, size_t bone)
	{
		return glm::distance(chain[bone].Translation, chain[bone + 1].Translation);
	}

}

TEST_SUITE("Animation.Graph.IK.Solver")
{
	TEST_CASE("The two-bone solver reaches reachable targets within 0.1 mm and keeps its bones")
	{
		ChainRandom random(7);
		TwoBoneIKSettings settings;
		settings.EffectorRotation = IKEffectorRotation::Target;
		for (int test = 0; test < 2000; test++)
		{
			CAPTURE(test);
			const float upperLength = random.Next(0.05f, 2.0f);
			const float lowerLength = random.Next(0.05f, 2.0f);
			const glm::vec3 root(random.Next(-5.0f, 5.0f), random.Next(-5.0f, 5.0f), random.Next(-5.0f, 5.0f));
			const glm::vec3 middle = root + random.Direction() * upperLength;
			const glm::vec3 effector = middle + random.Direction() * lowerLength;
			std::array<AnimationTransform, 3> chain = ChainOf(root, middle, effector);
			for (AnimationTransform& joint : chain)
				joint.Rotation = random.Rotation();
			const float minimum = std::abs(upperLength - lowerLength);
			const float maximum = upperLength + lowerLength;
			const float distance = random.Next(minimum + 0.002f * maximum, maximum * 0.998f);
			const AnimationTransform target { root + random.Direction() * distance, random.Rotation() };
			REQUIRE(TwoBoneIK::Solve(chain, target, settings));
			CHECK(glm::distance(chain[2].Translation, target.Translation) < 1.0e-4f);
			CHECK(chain[0].Translation == root);
			CHECK(BoneLength(chain, 0) == doctest::Approx(upperLength).epsilon(1.0e-4));
			CHECK(BoneLength(chain, 1) == doctest::Approx(lowerLength).epsilon(1.0e-4));
			CHECK(std::abs(glm::dot(chain[2].Rotation, target.Rotation)) == doctest::Approx(1.0f).epsilon(1.0e-5));
			for (const AnimationTransform& joint : chain)
				CHECK(glm::length(joint.Rotation) == doctest::Approx(1.0f).epsilon(1.0e-5));
		}
	}

	TEST_CASE("Unreachable targets stretch or fold the chain fully towards them, without NaN")
	{
		ChainRandom random(11);
		TwoBoneIKSettings settings;
		for (int test = 0; test < 500; test++)
		{
			CAPTURE(test);
			const glm::vec3 root(random.Next(-2.0f, 2.0f), random.Next(-2.0f, 2.0f), random.Next(-2.0f, 2.0f));
			const float upperLength = random.Next(0.2f, 1.0f);
			const float lowerLength = random.Next(0.2f, 1.0f);
			const glm::vec3 middle = root + random.Direction() * upperLength;
			std::array<AnimationTransform, 3> chain = ChainOf(root, middle, middle + random.Direction() * lowerLength);
			const bool beyondReach = test % 2 == 0;
			const float minimum = std::abs(upperLength - lowerLength);
			const float distance = beyondReach ? random.Next(upperLength + lowerLength + 0.01f, 100.0f) : random.Next(0.0f, std::max(minimum - 0.01f, 0.0f));
			const glm::vec3 direction = random.Direction();
			REQUIRE(TwoBoneIK::Solve(chain, AnimationTransform { root + direction * distance, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) }, settings));
			for (const AnimationTransform& joint : chain)
			{
				CHECK(AllFinite(joint.Translation));
				CHECK(AllFinite(joint.Rotation));
			}
			const glm::vec3 reach = chain[2].Translation - root;
			if (beyondReach)
			{
				CHECK(glm::length(reach) == doctest::Approx(upperLength + lowerLength).epsilon(1.0e-4));
				CHECK(glm::dot(glm::normalize(reach), direction) > 0.99999f);
			}
			else
			{
				CHECK(glm::length(reach) == doctest::Approx(minimum).epsilon(1.0e-3));
			}
		}

		// The target on the root: no direction to aim at, still no NaN.
		std::array<AnimationTransform, 3> chain = ChainOf(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 1.0f, 0.0f));
		REQUIRE(TwoBoneIK::Solve(chain, AnimationTransform {}, settings));
		for (const AnimationTransform& joint : chain)
			CHECK((AllFinite(joint.Translation) && AllFinite(joint.Rotation)));
		CHECK(glm::length(chain[2].Translation) < 1.0e-4f);
	}

	TEST_CASE("Bones without length are refused and leave the chain as it was")
	{
		TwoBoneIKSettings settings;
		for (const auto& [middle, effector] : { std::pair(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), std::pair(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
				 std::pair(glm::vec3(0.0f), glm::vec3(0.0f)) })
		{
			std::array<AnimationTransform, 3> chain = ChainOf(glm::vec3(0.0f), middle, effector);
			const std::array<AnimationTransform, 3> before = chain;
			CHECK_FALSE(TwoBoneIK::Solve(chain, AnimationTransform { glm::vec3(0.5f, 0.5f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f) }, settings));
			CHECK(chain == before);
		}

		// In a pose: a zero-length lower bone leaves every joint as it was.
		std::vector<JointPose> rest(3);
		rest[1].Translation = glm::vec3(0.0f, 1.0f, 0.0f);
		std::string error;
		const Ref<Skeleton> skeleton = Skeleton::Create({ "A", "B", "C" }, { c_NoJoint, 0, 1 }, rest, c_NoJoint, &error);
		REQUIRE(skeleton);
		std::vector<JointPose> pose = rest;
		CHECK_FALSE(TwoBoneIK::SolvePose(*skeleton, pose, TwoBoneIKChain { 0, 1, 2 }, AnimationTransform { glm::vec3(1.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f) }, settings));
		CHECK(pose == rest);
		// Not a chain of the skeleton, or no weight: refused too.
		CHECK_FALSE(TwoBoneIK::SolvePose(*skeleton, pose, TwoBoneIKChain { 1, 0, 2 }, AnimationTransform {}, settings));
		settings.Weight = 0.0f;
		CHECK_FALSE(TwoBoneIK::SolvePose(*CreateArmSkeleton(), pose, TwoBoneIKChain { 0, 1, 2 }, AnimationTransform {}, settings));
		CHECK(pose == rest);
	}

	TEST_CASE("Straight and folded chains bend about the rest hinge, the bend direction or any axis")
	{
		const AnimationTransform target { glm::vec3(0.0f, 1.2f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f) };
		// Straight up the Y axis: without a hinge any axis across it, and the target is reached.
		{
			std::array<AnimationTransform, 3> chain = ChainOf(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 2.0f, 0.0f));
			REQUIRE(TwoBoneIK::Solve(chain, target, TwoBoneIKSettings()));
			CHECK(glm::distance(chain[2].Translation, target.Translation) < 1.0e-4f);
			CHECK(glm::distance(chain[1].Translation, glm::vec3(0.0f, 0.6f, 0.0f)) == doctest::Approx(0.8f).epsilon(1.0e-4));
		}
		// The rest hinge (in the middle joint's space; here it is turned 90 degrees about Y) says which way: about +X the
		// middle joint leaves the line in the Y-Z plane.
		{
			std::array<AnimationTransform, 3> chain = ChainOf(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 2.0f, 0.0f));
			chain[1].Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
			TwoBoneIKSettings settings;
			settings.RestHinge = glm::vec3(0.0f, 0.0f, -1.0f); // Along X once the middle joint turns it
			REQUIRE(TwoBoneIK::Solve(chain, target, settings));
			CHECK(glm::distance(chain[2].Translation, target.Translation) < 1.0e-4f);
			CHECK(std::abs(chain[1].Translation.x) < 1.0e-5f);
			CHECK(std::abs(chain[1].Translation.z) == doctest::Approx(0.8f).epsilon(1.0e-4));
		}
		// A bend direction puts the middle joint on its side.
		for (const glm::vec3& direction : { glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(1.0f, 0.0f, 0.0f) })
		{
			std::array<AnimationTransform, 3> chain = ChainOf(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 2.0f, 0.0f));
			TwoBoneIKSettings settings;
			settings.BendDirection = direction;
			REQUIRE(TwoBoneIK::Solve(chain, target, settings));
			CHECK(glm::distance(chain[2].Translation, target.Translation) < 1.0e-4f);
			CheckNear(chain[1].Translation, glm::vec3(0.0f, 0.6f, 0.0f) + direction * 0.8f, 1.0e-4f);
		}
		// Folded back on itself: still reaches.
		{
			std::array<AnimationTransform, 3> chain = ChainOf(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.5f, 0.0f));
			const AnimationTransform side { glm::vec3(0.5f, 1.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f) };
			REQUIRE(TwoBoneIK::Solve(chain, side, TwoBoneIKSettings()));
			CHECK(glm::distance(chain[2].Translation, side.Translation) < 1.0e-4f);
		}
	}

	TEST_CASE("A pole turns the middle joint to its side of the root-to-target line")
	{
		ChainRandom random(3);
		for (int test = 0; test < 200; test++)
		{
			CAPTURE(test);
			std::array<AnimationTransform, 3> chain = ChainOf(glm::vec3(0.0f), random.Direction(), glm::vec3(0.0f));
			chain[2].Translation = chain[1].Translation + random.Direction();
			const glm::vec3 targetPosition = random.Direction() * random.Next(0.3f, 1.8f);
			TwoBoneIKSettings settings;
			settings.Pole = random.Direction() * 3.0f;
			REQUIRE(TwoBoneIK::Solve(chain, AnimationTransform { targetPosition, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) }, settings));
			CHECK(glm::distance(chain[2].Translation, targetPosition) < 1.0e-4f);
			// The middle joint, the pole and the line are in one plane, the middle joint on the pole's side.
			const glm::vec3 axis = glm::normalize(targetPosition);
			glm::vec3 bend = chain[1].Translation - glm::dot(chain[1].Translation, axis) * axis;
			glm::vec3 wanted = *settings.Pole - glm::dot(*settings.Pole, axis) * axis;
			if (glm::length(wanted) < 0.05f)
				continue;
			bend = glm::normalize(bend);
			wanted = glm::normalize(wanted);
			CHECK(glm::dot(bend, wanted) > 0.9999f);
		}
	}

	TEST_CASE("Effector rotations follow the target, the animation or the chain")
	{
		const glm::quat animated = glm::angleAxis(0.3f, glm::vec3(1.0f, 0.0f, 0.0f));
		const glm::quat targetRotation = glm::angleAxis(1.0f, glm::vec3(0.0f, 0.0f, 1.0f));
		const AnimationTransform target { glm::vec3(1.0f, 1.0f, 0.0f), targetRotation };
		auto solve = [&](IKEffectorRotation mode)
		{
			std::array<AnimationTransform, 3> chain = ChainOf(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 2.0f, 0.0f));
			chain[2].Rotation = animated;
			TwoBoneIKSettings settings;
			settings.EffectorRotation = mode;
			REQUIRE(TwoBoneIK::Solve(chain, target, settings));
			return chain;
		};
		CHECK(std::abs(glm::dot(solve(IKEffectorRotation::Target)[2].Rotation, targetRotation)) == doctest::Approx(1.0f));
		CHECK(solve(IKEffectorRotation::Animated)[2].Rotation == animated);
		// Chain: the effector keeps its rotation relative to the middle joint.
		const std::array<AnimationTransform, 3> chained = solve(IKEffectorRotation::Chain);
		const glm::quat relative = glm::conjugate(chained[1].Rotation) * chained[2].Rotation;
		CHECK(std::abs(glm::dot(relative, animated)) == doctest::Approx(1.0f));
	}

	TEST_CASE("A target rotation that is not finite keeps the animated effector's rotation")
	{
		const float notANumber = std::nanf("");
		const AnimationTransform target { glm::vec3(1.0f, 1.0f, 0.0f), glm::quat(notANumber, 0.0f, notANumber, 0.0f) };
		const glm::quat animated = glm::angleAxis(0.3f, glm::vec3(1.0f, 0.0f, 0.0f));
		TwoBoneIKSettings settings;
		settings.EffectorRotation = IKEffectorRotation::Target;
		std::array<AnimationTransform, 3> chain = ChainOf(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 2.0f, 0.0f));
		chain[2].Rotation = animated;
		REQUIRE(TwoBoneIK::Solve(chain, target, settings));
		CHECK(glm::distance(chain[2].Translation, target.Translation) < 1.0e-4f);
		CHECK(chain[2].Rotation == animated);

		// In a pose, at full and partial weights in both blend modes: rotations stay finite, and where the effector's
		// rotation is the goal's (moving the target, or at full weight) the wrist keeps its animated rotation.
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		for (const IKBlendMode mode : { IKBlendMode::Effector, IKBlendMode::Pose })
		{
			for (const float weight : { 1.0f, 0.5f })
			{
				CAPTURE(weight);
				settings.BlendMode = mode;
				settings.Weight = weight;
				std::vector<JointPose> pose = skeleton->GetRestPose();
				pose[2].Rotation = animated;
				REQUIRE(TwoBoneIK::SolvePose(*skeleton, pose, TwoBoneIKChain { 0, 1, 2 }, target, settings));
				for (const JointPose& joint : pose)
					CHECK(AllFinite(joint.Rotation));
				if (mode == IKBlendMode::Effector || weight == 1.0f)
				{
					const glm::mat4 wrist = ModelTransforms(*skeleton, pose)[2];
					CheckNear(glm::vec3(wrist[1]), animated * glm::vec3(0.0f, 1.0f, 0.0f), 1.0e-5f);
				}
			}
		}
	}

	TEST_CASE("Rotations between directions, opposite ones included")
	{
		const glm::vec3 x(1.0f, 0.0f, 0.0f);
		for (const glm::vec3& to : { glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(-1.0f, 0.0f, 0.0f), glm::vec3(-1.0f, 1.0e-4f, 0.0f), glm::vec3(1.0f, 2.0f, 3.0f), x })
		{
			const glm::quat rotation = TwoBoneIK::RotationBetween(x * 2.0f, to);
			CHECK(AllFinite(rotation));
			CheckNear(rotation * x, glm::normalize(to), 1.0e-5f);
		}
		CHECK(TwoBoneIK::RotationBetween(glm::vec3(0.0f), x) == glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
	}

	TEST_CASE("Solving in a pose writes rotations only and is exact under uniform scale")
	{
		// The arm under a parent scaled by 0.5 and turned: the wrist reaches the target in character space.
		std::vector<JointPose> rest(4);
		rest[0].Scale = glm::vec3(0.5f);
		rest[0].Rotation = glm::angleAxis(0.4f, glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f)));
		rest[0].Translation = glm::vec3(0.3f, 0.2f, 0.1f);
		rest[2].Translation = glm::vec3(0.0f, 1.0f, 0.2f);
		rest[3].Translation = glm::vec3(0.0f, 1.0f, -0.2f);
		std::string error;
		const Ref<Skeleton> skeleton = Skeleton::Create({ "Armature", "Shoulder", "Elbow", "Wrist" }, { c_NoJoint, 0, 1, 2 }, rest, c_NoJoint, &error);
		REQUIRE_MESSAGE(skeleton, error);
		const std::optional<TwoBoneIKChain> chain = TwoBoneIK::FindChain(*skeleton, 3);
		REQUIRE(chain);
		CHECK(chain->Root == 1);
		CHECK(chain->Middle == 2);
		CHECK_FALSE(TwoBoneIK::FindChain(*skeleton, 1));
		CHECK_FALSE(TwoBoneIK::FindChain(*skeleton, 9));
		CHECK(TwoBoneIK::FindJoint(*skeleton, MakeAnimationID("Elbow")) == 2);
		CHECK(TwoBoneIK::FindJoint(*skeleton, MakeAnimationID("Knee")) == c_NoJoint);

		// The frames agree with the skeleton's model transforms.
		const std::vector<glm::mat4> model = ModelTransforms(*skeleton, rest);
		for (JointIndex joint = 0; joint < 4; joint++)
			CheckNear(TwoBoneIK::ComputeFrame(*skeleton, rest, joint).Position, glm::vec3(model[joint][3]), 1.0e-6f);

		const glm::vec3 targetPosition = glm::vec3(model[1][3]) + glm::vec3(0.4f, 0.3f, -0.5f);
		TwoBoneIKSettings settings;
		settings.EffectorRotation = IKEffectorRotation::Animated;
		std::vector<JointPose> pose = rest;
		REQUIRE(TwoBoneIK::SolvePose(*skeleton, pose, *chain, AnimationTransform { targetPosition, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) }, settings));
		CheckNear(ModelPosition(*skeleton, pose, 3), targetPosition, 1.0e-4f);
		for (JointIndex joint = 0; joint < 4; joint++)
		{
			CHECK(pose[joint].Translation == rest[joint].Translation);
			CHECK(pose[joint].Scale == rest[joint].Scale);
		}
		CHECK(pose[0] == rest[0]);
		// Animated: the wrist's rotation in character space is the animation's.
		const glm::mat3 before = glm::mat3(model[3]) / 0.5f;
		const glm::mat3 after = glm::mat3(ModelTransforms(*skeleton, pose)[3]) / 0.5f;
		for (int axis = 0; axis < 3; axis++)
			CheckNear(after[axis], before[axis], 1.0e-5f);

		// The rest hinge is the rest pose's bend axis in the elbow's space.
		const glm::vec3 hinge = TwoBoneIK::ComputeRestHinge(*skeleton, *chain);
		CHECK(glm::length(hinge) == doctest::Approx(1.0f));
		CHECK(std::abs(hinge.x) == doctest::Approx(1.0f));
		CHECK(TwoBoneIK::ComputeRestHinge(*CreateArmSkeleton(), TwoBoneIKChain { 0, 1, 2 }) == glm::vec3(0.0f));
	}

	TEST_CASE("Partial weights move the target from the effector or blend the solved joints")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const std::vector<JointPose> rest = skeleton->GetRestPose();
		const AnimationTransform target { glm::vec3(1.0f, 1.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f) };
		TwoBoneIKSettings settings;
		settings.EffectorRotation = IKEffectorRotation::Animated;
		settings.Weight = 0.5f;
		std::vector<JointPose> effectorBlend = rest;
		REQUIRE(TwoBoneIK::SolvePose(*skeleton, effectorBlend, TwoBoneIKChain { 0, 1, 2 }, target, settings));
		CheckNear(ModelPosition(*skeleton, effectorBlend, 2), glm::vec3(0.5f, 1.5f, 0.0f), 1.0e-4f);

		settings.BlendMode = IKBlendMode::Pose;
		std::vector<JointPose> poseBlend = rest;
		REQUIRE(TwoBoneIK::SolvePose(*skeleton, poseBlend, TwoBoneIKChain { 0, 1, 2 }, target, settings));
		settings.Weight = 1.0f;
		std::vector<JointPose> full = rest;
		REQUIRE(TwoBoneIK::SolvePose(*skeleton, full, TwoBoneIKChain { 0, 1, 2 }, target, settings));
		for (JointIndex joint = 0; joint < 3; joint++)
		{
			const glm::quat halfway = AnimationMath::Slerp(rest[joint].Rotation, full[joint].Rotation, 0.5f);
			CHECK(std::abs(glm::dot(poseBlend[joint].Rotation, halfway)) == doctest::Approx(1.0f));
		}
		CHECK(glm::distance(ModelPosition(*skeleton, poseBlend, 2), target.Translation) > 0.1f);
	}

	TEST_CASE("A detached effector (an IK control) is followed by the lower bone's tip and placed where the chain ends")
	{
		// A leg exported with IK controls: the foot hangs from a control joint under the root (scaled by 2 and turned), and
		// the shin ends at it.
		std::vector<JointPose> rest(6);
		rest[0].Scale = glm::vec3(2.0f);
		rest[0].Rotation = glm::angleAxis(0.3f, glm::vec3(0.0f, 1.0f, 0.0f));
		rest[1].Translation = glm::vec3(0.0f, 1.0f, 0.0f);
		rest[2].Translation = glm::vec3(0.1f, 0.0f, 0.0f);
		rest[3].Translation = glm::vec3(0.0f, -0.45f, 0.15f);
		rest[5].Translation = glm::vec3(0.1f, 0.1f, 0.0f);
		std::string error;
		const Ref<Skeleton> skeleton = Skeleton::Create({ "Root", "Pelvis", "Thigh", "Shin", "Controls", "Foot" }, { c_NoJoint, 0, 1, 2, 0, 4 }, rest,
			c_NoJoint, &error);
		REQUIRE_MESSAGE(skeleton, error);
		constexpr JointIndex foot = 5;
		const float shinLength = glm::distance(ModelPosition(*skeleton, rest, 3), ModelPosition(*skeleton, rest, foot));
		const float thighLength = glm::distance(ModelPosition(*skeleton, rest, 2), ModelPosition(*skeleton, rest, 3));

		const std::optional<TwoBoneIKChain> chain = TwoBoneIK::FindDetachedChain(*skeleton, foot, 3);
		REQUIRE(chain);
		CHECK(chain->Root == 2);
		CHECK(chain->Middle == 3);
		CHECK(chain->Effector == foot);
		CHECK(chain->DetachedEffector);
		// The effector may not be the middle joint or above it, and the middle joint needs a parent.
		CHECK_FALSE(TwoBoneIK::FindDetachedChain(*skeleton, 3, 3));
		CHECK_FALSE(TwoBoneIK::FindDetachedChain(*skeleton, 2, 3));
		CHECK_FALSE(TwoBoneIK::FindDetachedChain(*skeleton, 0, 3));
		CHECK_FALSE(TwoBoneIK::FindDetachedChain(*skeleton, foot, 0));
		CHECK_FALSE(TwoBoneIK::FindDetachedChain(*skeleton, 9, 3));
		CHECK(TwoBoneIK::IsBelow(*skeleton, foot, 0));
		CHECK(TwoBoneIK::IsBelow(*skeleton, foot, 4));
		CHECK_FALSE(TwoBoneIK::IsBelow(*skeleton, foot, 1));
		CHECK_FALSE(TwoBoneIK::IsBelow(*skeleton, foot, foot));
		CHECK_FALSE(TwoBoneIK::IsBelow(*skeleton, 9, 0));
		// The foot is not the shin's child: as an attached chain it is refused.
		std::vector<JointPose> attached = rest;
		CHECK_FALSE(TwoBoneIK::SolvePose(*skeleton, attached, TwoBoneIKChain { 2, 3, foot },
			AnimationTransform { glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f) }, TwoBoneIKSettings {}));

		const glm::vec3 hip = ModelPosition(*skeleton, rest, 2);
		const glm::vec3 targetPosition = hip + glm::vec3(0.1f, -1.0f, 0.4f);
		const glm::quat targetRotation = glm::angleAxis(0.5f, glm::vec3(1.0f, 0.0f, 0.0f));
		std::vector<JointPose> pose = rest;
		REQUIRE(TwoBoneIK::SolvePose(*skeleton, pose, *chain, AnimationTransform { targetPosition, targetRotation }, TwoBoneIKSettings {}));
		// The foot is at the target with its rotation; the shin keeps its length to it, the thigh its own; the hip stays.
		CheckNear(ModelPosition(*skeleton, pose, foot), targetPosition, 1.0e-4f);
		const glm::vec3 shin = ModelPosition(*skeleton, pose, 3);
		CHECK(glm::distance(shin, ModelPosition(*skeleton, pose, foot)) == doctest::Approx(shinLength).epsilon(1.0e-4));
		CHECK(glm::distance(shin, hip) == doctest::Approx(thighLength).epsilon(1.0e-4));
		CheckNear(ModelPosition(*skeleton, pose, 2), hip, 1.0e-6f);
		CHECK(std::abs(glm::dot(TwoBoneIK::ComputeFrame(*skeleton, pose, foot).Rotation, targetRotation)) == doctest::Approx(1.0f));
		for (const JointIndex joint : { JointIndex(0), JointIndex(1), JointIndex(4) })
			CHECK(pose[joint] == rest[joint]);

		// Out of reach: the leg stretches towards the target and the foot hangs at its end.
		std::vector<JointPose> stretched = rest;
		const glm::vec3 far = hip + glm::vec3(0.0f, -5.0f, 0.0f);
		REQUIRE(TwoBoneIK::SolvePose(*skeleton, stretched, *chain, AnimationTransform { far, targetRotation }, TwoBoneIKSettings {}));
		CheckNear(ModelPosition(*skeleton, stretched, foot), hip + glm::vec3(0.0f, -(thighLength + shinLength), 0.0f), 1.0e-3f);

		// Pose blends move the foot halfway between where it was and where it went.
		TwoBoneIKSettings half;
		half.BlendMode = IKBlendMode::Pose;
		half.Weight = 0.5f;
		std::vector<JointPose> blended = rest;
		REQUIRE(TwoBoneIK::SolvePose(*skeleton, blended, *chain, AnimationTransform { targetPosition, targetRotation }, half));
		CheckNear(blended[foot].Translation, (rest[foot].Translation + pose[foot].Translation) * 0.5f, 1.0e-5f);

		// A control under a parent of scale 0 has no space to be placed in: refused, the pose unchanged.
		std::vector<JointPose> flat = rest;
		flat[4].Scale = glm::vec3(0.0f);
		const std::vector<JointPose> before = flat;
		CHECK_FALSE(TwoBoneIK::SolvePose(*skeleton, flat, *chain, AnimationTransform { targetPosition, targetRotation }, TwoBoneIKSettings {}));
		CHECK(flat == before);
	}

	TEST_CASE("An effector named with its own parent as the middle joint makes the ordinary chain")
	{
		// The legs' feet hang from their shins: naming a shin as the knee of its own foot is no detached chain.
		const Ref<Skeleton> skeleton = CreateLegsSkeleton();
		const std::optional<TwoBoneIKChain> chain = TwoBoneIK::FindDetachedChain(*skeleton, 4, 3);
		REQUIRE(chain);
		CHECK(chain->Root == 2);
		CHECK(chain->Middle == 3);
		CHECK(chain->Effector == 4);
		CHECK_FALSE(chain->DetachedEffector);
		// A joint further below the middle joint (the foot, with the thigh named as the knee) stays a control the solve places.
		const std::optional<TwoBoneIKChain> deeper = TwoBoneIK::FindDetachedChain(*skeleton, 4, 2);
		REQUIRE(deeper);
		CHECK(deeper->DetachedEffector);
	}

	TEST_CASE("IK weights blend in and out over their times")
	{
		IKWeight weight;
		weight.Reset(false);
		CHECK(weight.Update(0.1f, true, 0.4f, 0.2f) == doctest::Approx(0.25f));
		CHECK(weight.Update(0.1f, true, 0.4f, 0.2f) == doctest::Approx(0.5f));
		CHECK(weight.Update(0.05f, false, 0.4f, 0.2f) == doctest::Approx(0.25f));
		CHECK(weight.Update(1.0f, false, 0.4f, 0.2f) == 0.0f);
		CHECK(weight.Update(0.0f, true, 0.0f, 0.2f) == 1.0f);
		CHECK(weight.Update(std::nanf(""), false, 0.4f, 0.2f) == 1.0f);
		CHECK(weight.Update(-1.0f, false, 0.4f, 0.2f) == 1.0f);
		CHECK(weight.Update(0.016f, false, 0.4f, 0.0f) == 0.0f);
	}
}
