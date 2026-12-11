#include "stpch.h"
#include "Strata/Math/Math.h"

#include <glm/gtc/matrix_transform.hpp>

namespace Strata::Math
{

	bool DecomposeTransform(const glm::mat4& transform, glm::vec3& outTranslation, glm::quat& outRotation, glm::vec3& outScale)
	{
		// Outputs are only written on success, so callers keep their previous values for degenerate input.
		for (int column = 0; column < 4; column++)
		{
			for (int row = 0; row < 4; row++)
			{
				if (!std::isfinite(transform[column][row]))
					return false;
			}
		}

		glm::mat4 localMatrix(transform);
		if (glm::abs(localMatrix[3][3]) < glm::epsilon<float>())
			return false;

		// Normalize so the homogeneous coordinate is 1. Projective components are ignored.
		if (glm::abs(localMatrix[3][3] - 1.0f) > glm::epsilon<float>())
			localMatrix /= localMatrix[3][3];

		const glm::vec3 translation = glm::vec3(localMatrix[3]);
		glm::vec3 columns[3] = { glm::vec3(localMatrix[0]), glm::vec3(localMatrix[1]), glm::vec3(localMatrix[2]) };
		glm::vec3 scale(glm::length(columns[0]), glm::length(columns[1]), glm::length(columns[2]));
		if (scale.x < glm::epsilon<float>() || scale.y < glm::epsilon<float>() || scale.z < glm::epsilon<float>())
			return false;

		columns[0] /= scale.x;
		columns[1] /= scale.y;
		columns[2] /= scale.z;

		// A left-handed basis means an odd number of negative scale axes; fold the reflection into X.
		if (glm::dot(columns[0], glm::cross(columns[1], columns[2])) < 0.0f)
		{
			scale.x = -scale.x;
			columns[0] = -columns[0];
		}

		const glm::quat rotation = glm::normalize(glm::quat_cast(glm::mat3(columns[0], columns[1], columns[2])));
		if (!std::isfinite(rotation.x) || !std::isfinite(rotation.y) || !std::isfinite(rotation.z) || !std::isfinite(rotation.w))
			return false;

		outTranslation = translation;
		outRotation = rotation;
		outScale = scale;
		return true;
	}

	glm::mat4 ComposeTransform(const glm::vec3& translation, const glm::quat& rotation, const glm::vec3& scale)
	{
		glm::mat4 result = glm::mat4_cast(rotation);
		result[0] *= scale.x;
		result[1] *= scale.y;
		result[2] *= scale.z;
		result[3] = glm::vec4(translation, 1.0f);
		return result;
	}

	glm::mat4 ComposeWorldTransform(const glm::mat4& parentWorld, const glm::mat4& local)
	{
		return parentWorld * local;
	}

	glm::mat4 PerspectiveReverseZ(float verticalFov, float aspectRatio, float nearClip, float farClip)
	{
		// A standard [0, 1] depth projection with near and far swapped maps near -> 1 and far -> 0.
		return glm::perspectiveRH_ZO(verticalFov, aspectRatio, farClip, nearClip);
	}

	glm::mat4 PerspectiveReverseZInfinite(float verticalFov, float aspectRatio, float nearClip)
	{
		const float focalLength = 1.0f / glm::tan(verticalFov * 0.5f);
		glm::mat4 result(0.0f);
		result[0][0] = focalLength / aspectRatio;
		result[1][1] = focalLength;
		result[2][3] = -1.0f;
		result[3][2] = nearClip; // depth = near / -z_view
		return result;
	}

	glm::mat4 OrthographicReverseZ(float left, float right, float bottom, float top, float nearClip, float farClip)
	{
		return glm::orthoRH_ZO(left, right, bottom, top, farClip, nearClip);
	}

	glm::quat EulerDegreesToQuat(const glm::vec3& eulerDegrees)
	{
		return glm::quat(glm::radians(eulerDegrees));
	}

	namespace
	{

		// Below this cosine of the yaw (about 0.0006 degrees from +-90) the pitch and the roll turn about one axis: a float
		// quaternion's rounding (about 1e-7 in each matrix element) would split them at random, so the pitch takes all of it.
		// A larger threshold would steady the split further from 90, but giving the roll to the pitch changes the rotation by
		// up to the yaw's distance from 90 times the roll (here at most 3e-5 radians): the angles must still give the rotation.
		constexpr double c_GimbalCosine = 1e-5;

		// Angles this close to +-180 degrees read as 180: a float quaternion's rounding puts a typed 180 a hair to either side,
		// and -179.99999 would read as the opposite of what was typed (and narrow to -180.0f, outside (-180, 180]).
		constexpr double c_HalfTurnSnapDegrees = 1e-4;

		// An angle in degrees moved by whole turns into (-180, 180], without a negative zero.
		double WrapDegrees(double angle)
		{
			double wrapped = angle - 360.0 * std::round(angle / 360.0);
			if (wrapped <= -180.0)
				wrapped += 360.0;
			if (wrapped < -180.0 + c_HalfTurnSnapDegrees || wrapped > 180.0 - c_HalfTurnSnapDegrees)
				wrapped = 180.0;
			return wrapped + 0.0;
		}

	}

	glm::vec3 QuatToEulerDegrees(const glm::quat& rotation)
	{
		// In double and with atan2 forms only: glm::eulerAngles takes the yaw's asin, whose slope near 90 degrees turns a float
		// quaternion's rounding into 0.02 degrees (a yaw of 90 read back as 89.98).
		double w = rotation.w;
		double x = rotation.x;
		double y = rotation.y;
		double z = rotation.z;
		const double length = std::sqrt(w * w + x * x + y * y + z * z);
		if (!std::isfinite(length) || length < 1e-30)
			return glm::vec3(0.0f);
		w /= length;
		x /= length;
		y /= length;
		z /= length;

		// The rotation matrix's elements (row, column) the angles are read from; it is Rz(roll) * Ry(yaw) * Rx(pitch), the
		// order EulerDegreesToQuat (glm::quat's Euler constructor) composes.
		const double r00 = 1.0 - 2.0 * (y * y + z * z);
		const double r10 = 2.0 * (x * y + w * z);
		const double r20 = 2.0 * (x * z - w * y);
		const double r21 = 2.0 * (y * z + w * x);
		const double r22 = 1.0 - 2.0 * (x * x + y * y);
		const double cosYaw = std::sqrt(r00 * r00 + r10 * r10);
		const double yaw = std::atan2(-r20, cosYaw);
		double pitch = 0.0;
		double roll = 0.0;
		if (cosYaw > c_GimbalCosine)
		{
			pitch = std::atan2(r21, r22);
			roll = std::atan2(r10, r00);
		}
		else
		{
			// At a yaw of +-90 degrees only pitch - roll (or pitch + roll) is defined: the roll is 0 and the pitch takes it.
			const double r11 = 1.0 - 2.0 * (x * x + z * z);
			const double r12 = 2.0 * (y * z - w * x);
			pitch = std::atan2(-r12, r11);
		}

		// Every rotation has two sets of angles, (x, y, z) and (x + 180, 180 - y, z + 180). The one with the yaw within
		// [-90, 90] reads a yaw of 135 as (180, 45, 180); the one that turns least about X and Z is the one people type.
		const double degrees = 180.0 / glm::pi<double>();
		const glm::dvec3 first(WrapDegrees(pitch * degrees), WrapDegrees(yaw * degrees), WrapDegrees(roll * degrees));
		const glm::dvec3 second(WrapDegrees(first.x + 180.0), WrapDegrees(180.0 - first.y), WrapDegrees(first.z + 180.0));
		const bool secondTurnsLess = std::abs(second.x) + std::abs(second.z) < std::abs(first.x) + std::abs(first.z) - 1e-9;
		return glm::vec3(secondTurnsLess ? second : first);
	}

	glm::quat LookRotation(const glm::vec3& direction, const glm::vec3& up)
	{
		const float length = glm::length(direction);
		if (length < glm::epsilon<float>())
			return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

		const glm::vec3 forward = direction / length;
		glm::vec3 upHint = up;
		// Fall back to another up axis when looking (almost) straight along the hint.
		if (glm::abs(glm::dot(forward, glm::normalize(upHint))) > 0.9999f)
			upHint = glm::abs(forward.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(0.0f, 0.0f, 1.0f);

		const glm::vec3 right = glm::normalize(glm::cross(forward, upHint));
		const glm::vec3 orthogonalUp = glm::cross(right, forward);
		// Basis columns: +X = right, +Y = up, +Z = -forward.
		return glm::normalize(glm::quat_cast(glm::mat3(right, orthogonalUp, -forward)));
	}

}
