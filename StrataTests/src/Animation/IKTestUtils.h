#pragma once

#include "Strata/Animation/AnimationTypes.h"
#include "Strata/Animation/Skeleton.h"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <span>
#include <string>
#include <vector>

namespace Strata::Tests
{

	// Whether every component is finite.
	inline bool AllFinite(const glm::vec3& vector)
	{
		return std::isfinite(vector.x) && std::isfinite(vector.y) && std::isfinite(vector.z);
	}

	inline bool AllFinite(const glm::quat& rotation)
	{
		return std::isfinite(rotation.x) && std::isfinite(rotation.y) && std::isfinite(rotation.z) && std::isfinite(rotation.w);
	}

	inline std::vector<glm::mat4> ModelTransforms(const Skeleton& skeleton, std::span<const JointPose> pose)
	{
		std::vector<glm::mat4> model(skeleton.GetJointCount());
		skeleton.ComputeModelTransforms(pose, model);
		return model;
	}

	inline glm::vec3 ModelPosition(const Skeleton& skeleton, std::span<const JointPose> pose, JointIndex joint)
	{
		return glm::vec3(ModelTransforms(skeleton, pose)[joint][3]);
	}

	// The joint's +Y axis in character space.
	inline glm::vec3 ModelUp(const Skeleton& skeleton, std::span<const JointPose> pose, JointIndex joint)
	{
		return glm::normalize(glm::vec3(ModelTransforms(skeleton, pose)[joint][1]));
	}

	// Two legs under a pelvis 1 m above the root: hips 0.1 m to the sides, knees 0.45 m below them and 0.15 m forward (+Z),
	// ankles 0.45 m below the knees, 0.1 m above the ground (the character's origin).
	inline Ref<Skeleton> CreateLegsSkeleton()
	{
		std::vector<JointPose> rest(8);
		rest[1].Translation = glm::vec3(0.0f, 1.0f, 0.0f);
		for (const size_t side : { size_t(0), size_t(1) })
		{
			const size_t hip = 2 + side * 3;
			rest[hip].Translation = glm::vec3(side == 0 ? 0.1f : -0.1f, 0.0f, 0.0f);
			rest[hip + 1].Translation = glm::vec3(0.0f, -0.45f, 0.15f);
			rest[hip + 2].Translation = glm::vec3(0.0f, -0.45f, -0.15f);
		}
		std::string error;
		Ref<Skeleton> skeleton = Skeleton::Create({ "Root", "Pelvis", "UpperLeg.L", "LowerLeg.L", "Foot.L", "UpperLeg.R", "LowerLeg.R", "Foot.R" },
			{ c_NoJoint, 0, 1, 2, 3, 1, 5, 6 }, rest, c_NoJoint, &error);
		REQUIRE_MESSAGE(skeleton, error);
		return skeleton;
	}

	inline void CheckNear(const glm::vec3& actual, const glm::vec3& expected, float tolerance)
	{
		INFO("actual (", actual.x, ", ", actual.y, ", ", actual.z, "), expected (", expected.x, ", ", expected.y, ", ", expected.z, ")");
		CHECK(glm::distance(actual, expected) < tolerance);
	}

}
