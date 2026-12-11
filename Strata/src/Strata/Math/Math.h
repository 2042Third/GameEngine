#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace Strata::Math
{

	// Engine conventions: right-handed coordinates, +Y up, -Z forward (glTF). Clip space follows the
	// D3D convention NVRHI exposes on every backend: NDC +Y up, depth in [0, 1], and Strata uses
	// reversed Z, so the near plane maps to depth 1 and the far plane (or infinity) to depth 0.

	// Splits a transform into translation, rotation and scale. Returns false (leaving the outputs untouched) for
	// degenerate or non-finite matrices.
	bool DecomposeTransform(const glm::mat4& transform, glm::vec3& outTranslation, glm::quat& outRotation, glm::vec3& outScale);
	glm::mat4 ComposeTransform(const glm::vec3& translation, const glm::quat& rotation, const glm::vec3& scale);
	// `parentWorld * local`: the world matrix of a child whose local transform is `local`. Compiled once, here, and used by
	// every path whose world matrices must agree bit for bit (the scene's cached transforms, their recomputation and the
	// validation, drawn transforms composed under a parent): a compiler that fuses multiply-adds (GCC with -mfma does so
	// across statements by default) may round the same product differently where it is inlined into different callers.
	glm::mat4 ComposeWorldTransform(const glm::mat4& parentWorld, const glm::mat4& local);

	// Reversed-Z perspective projection. verticalFov is in radians.
	glm::mat4 PerspectiveReverseZ(float verticalFov, float aspectRatio, float nearClip, float farClip);
	// Reversed-Z perspective projection with the far plane at infinity (best depth precision).
	glm::mat4 PerspectiveReverseZInfinite(float verticalFov, float aspectRatio, float nearClip);
	// Reversed-Z orthographic projection; nearClip/farClip are distances along -Z in view space.
	glm::mat4 OrthographicReverseZ(float left, float right, float bottom, float top, float nearClip, float farClip);

	// Euler angles in degrees (pitch about X, yaw about Y, roll about Z), composed as glm's quaternion constructor does.
	glm::quat EulerDegreesToQuat(const glm::vec3& eulerDegrees);
	// The angles of a rotation, each within (-180, 180] (a half turn reads 180): of its two sets, the one that turns least
	// about X and Z (a yaw of 135 reads (0, 135, 0), not (180, 45, 180)); at a yaw of +-90 degrees the roll is 0. For float
	// quaternions the yaw is accurate to about 1e-4 degrees, and so are pitch and roll away from a yaw of +-90. Near it only
	// pitch - roll (at -90: pitch + roll) is well defined: the split between them follows the quaternion's rounding (0.008
	// degrees at a yaw of 89.9, more closer to 90), while the rotation the angles give stays right. Angles that must read back
	// as entered are kept beside the rotation (the editor's RotationHints).
	glm::vec3 QuatToEulerDegrees(const glm::quat& rotation);

	inline glm::vec3 GetForwardDirection(const glm::quat& rotation) { return rotation * glm::vec3(0.0f, 0.0f, -1.0f); }
	inline glm::vec3 GetRightDirection(const glm::quat& rotation) { return rotation * glm::vec3(1.0f, 0.0f, 0.0f); }
	inline glm::vec3 GetUpDirection(const glm::quat& rotation) { return rotation * glm::vec3(0.0f, 1.0f, 0.0f); }

	// Rotation that makes -Z point along direction (normalized internally), keeping `up` as close to +Y as possible.
	glm::quat LookRotation(const glm::vec3& direction, const glm::vec3& up = glm::vec3(0.0f, 1.0f, 0.0f));

	inline bool IsNearlyEqual(float a, float b, float epsilon = 1e-5f)
	{
		return glm::abs(a - b) <= epsilon;
	}

	inline bool IsNearlyEqual(const glm::vec3& a, const glm::vec3& b, float epsilon = 1e-5f)
	{
		return glm::all(glm::lessThanEqual(glm::abs(a - b), glm::vec3(epsilon)));
	}

	// Quaternions q and -q describe the same rotation.
	inline bool IsNearlyEqual(const glm::quat& a, const glm::quat& b, float epsilon = 1e-5f)
	{
		return glm::abs(glm::abs(glm::dot(a, b)) - 1.0f) <= epsilon;
	}

}
