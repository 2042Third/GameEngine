#pragma once

#include "Strata/Animation/AnimationTypes.h"
#include "Strata/Animation/Skeleton.h"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <span>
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

	inline void CheckNear(const glm::vec3& actual, const glm::vec3& expected, float tolerance)
	{
		INFO("actual (", actual.x, ", ", actual.y, ", ", actual.z, "), expected (", expected.x, ", ", expected.y, ", ", expected.z, ")");
		CHECK(glm::distance(actual, expected) < tolerance);
	}

}
