#include "Editor/EditorCamera.h"

#include <Strata/Core/Log.h>
#include <Strata/Math/Math.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace Strata
{

	namespace
	{

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		// Keeps yaw in [-180, 180) so it never loses precision after many turns. Values in range stay exactly as they are.
		float WrapDegrees(float degrees)
		{
			if (degrees >= -180.0f && degrees < 180.0f)
				return degrees;
			const float wrapped = std::fmod(degrees + 180.0f, 360.0f);
			return (wrapped < 0.0f ? wrapped + 360.0f : wrapped) - 180.0f;
		}

		struct AxisInfo
		{
			SceneViewAxis Axis;
			const char* Id;
			const char* Name;
			float Yaw;
			float Pitch;
			SceneViewAxis Opposite;
		};

		// Yaw 0 looks along -Z, 90 along -X; the Top view's screen up is -Z, as in Blender.
		constexpr AxisInfo c_Axes[] = {
			{ SceneViewAxis::Free, "free", "Free", 0.0f, 0.0f, SceneViewAxis::Free },
			{ SceneViewAxis::Top, "top", "Top", 0.0f, -EditorCamera::c_AxisPitch, SceneViewAxis::Bottom },
			{ SceneViewAxis::Bottom, "bottom", "Bottom", 0.0f, EditorCamera::c_AxisPitch, SceneViewAxis::Top },
			{ SceneViewAxis::Front, "front", "Front", 0.0f, 0.0f, SceneViewAxis::Back },
			{ SceneViewAxis::Back, "back", "Back", -180.0f, 0.0f, SceneViewAxis::Front },
			{ SceneViewAxis::Right, "right", "Right", 90.0f, 0.0f, SceneViewAxis::Left },
			{ SceneViewAxis::Left, "left", "Left", -90.0f, 0.0f, SceneViewAxis::Right }
		};

		const AxisInfo& GetAxisInfo(SceneViewAxis axis)
		{
			for (const AxisInfo& info : c_Axes)
			{
				if (info.Axis == axis)
					return info;
			}
			return c_Axes[0];
		}

	}

	const char* CameraProjectionToString(CameraProjection projection)
	{
		return projection == CameraProjection::Orthographic ? "orthographic" : "perspective";
	}

	std::optional<CameraProjection> CameraProjectionFromString(std::string_view text)
	{
		if (text == "perspective")
			return CameraProjection::Perspective;
		if (text == "orthographic")
			return CameraProjection::Orthographic;
		return std::nullopt;
	}

	const char* SceneViewAxisToString(SceneViewAxis axis)
	{
		return GetAxisInfo(axis).Id;
	}

	std::optional<SceneViewAxis> SceneViewAxisFromString(std::string_view text)
	{
		for (const AxisInfo& info : c_Axes)
		{
			if (text == info.Id)
				return info.Axis;
		}
		return std::nullopt;
	}

	const char* GetSceneViewAxisName(SceneViewAxis axis)
	{
		return GetAxisInfo(axis).Name;
	}

	SceneViewAxis GetOppositeAxis(SceneViewAxis axis)
	{
		return GetAxisInfo(axis).Opposite;
	}

	void EditorCamera::Reset()
	{
		*this = EditorCamera();
	}

	////////////////////////////////////////////////////////////////////////////////
	// Controls
	////////////////////////////////////////////////////////////////////////////////

	void EditorCamera::Update(const EditorCameraInput& input, float timestep, const glm::vec2& viewportSize)
	{
		if (input.Fly)
		{
			Look(input.MouseDelta);
			AdjustFlySpeed(input.Scroll);
			const glm::vec3 direction(
				(input.MoveRight ? 1.0f : 0.0f) - (input.MoveLeft ? 1.0f : 0.0f),
				(input.MoveUp ? 1.0f : 0.0f) - (input.MoveDown ? 1.0f : 0.0f),
				(input.MoveForward ? 1.0f : 0.0f) - (input.MoveBackward ? 1.0f : 0.0f));
			if (glm::dot(direction, direction) > 0.0f && timestep > 0.0f)
			{
				// Diagonal movement is as fast as straight movement.
				const float speed = m_FlySpeed * (input.Fast ? c_FastFlyMultiplier : 1.0f);
				Move(glm::normalize(direction), speed * timestep);
			}
			return;
		}

		if (input.Orbit && input.OrbitPivot)
			OrbitAround(input.MouseDelta, *input.OrbitPivot);
		else if (input.Orbit)
			Orbit(input.MouseDelta);
		else if (input.Pan)
			Pan(input.MouseDelta, viewportSize.y);
		else if (input.Zoom)
			Dolly(-input.MouseDelta.y * c_ZoomStepsPerPixel);
		if (input.Scroll != 0.0f && input.ZoomPoint && viewportSize.x > 0.0f && viewportSize.y > 0.0f)
			DollyToward(input.Scroll, *input.ZoomPoint, viewportSize.x / viewportSize.y);
		else if (input.Scroll != 0.0f)
			Dolly(input.Scroll);
	}

	void EditorCamera::Orbit(const glm::vec2& deltaPixels)
	{
		// Dragging right turns the view to the right around the target, so the scene follows the mouse.
		OrbitStep(-deltaPixels.x * c_RotationPerPixel, -deltaPixels.y * c_RotationPerPixel);
	}

	void EditorCamera::OrbitAround(const glm::vec2& deltaPixels, const glm::vec3& pivot)
	{
		if (!std::isfinite(deltaPixels.x) || !std::isfinite(deltaPixels.y) || !IsFinite(pivot))
			return;
		// The turn the orientation makes (pitch clamped as Orbit clamps it), applied to the target about the pivot: the eye
		// turns about the pivot by the same rotation, so the pivot keeps its place in the view.
		const glm::quat before = GetOrientation();
		Orbit(deltaPixels);
		const glm::quat turn = GetOrientation() * glm::conjugate(before);
		const glm::vec3 target = pivot + turn * (m_Target - pivot);
		if (IsFinite(target))
			SetTarget(target);
	}

	void EditorCamera::OrbitStep(float yawDegrees, float pitchDegrees)
	{
		if (!std::isfinite(yawDegrees) || !std::isfinite(pitchDegrees))
			return;
		LeaveAxis();
		SetOrientation(m_Yaw + yawDegrees, m_Pitch + pitchDegrees);
	}

	void EditorCamera::ShowOppositeSide()
	{
		if (m_Axis != SceneViewAxis::Free)
		{
			// The projection stays as the axis view had it (an orthographic one Auto Perspective made still returns later).
			SetAxisView(GetOppositeAxis(m_Axis), false);
			return;
		}
		SetOrientation(m_Yaw + 180.0f, m_Pitch);
	}

	void EditorCamera::LeaveAxis()
	{
		if (m_Axis == SceneViewAxis::Free)
			return;
		if (m_AxisMadeOrthographic)
			m_Projection = CameraProjection::Perspective;
		m_AxisMadeOrthographic = false;
		m_Axis = SceneViewAxis::Free;
	}

	void EditorCamera::Look(const glm::vec2& deltaPixels)
	{
		LeaveAxis();
		// Turns about the pivot's eye, which is the eye in perspective: an orthographic eye set back behind it turns the same.
		const glm::vec3 position = GetPivotPosition();
		m_Yaw = WrapDegrees(m_Yaw - deltaPixels.x * c_RotationPerPixel);
		m_Pitch = std::clamp(m_Pitch - deltaPixels.y * c_RotationPerPixel, -c_MaxPitch, c_MaxPitch);
		m_Target = position + GetForward() * m_Distance;
	}

	void EditorCamera::Pan(const glm::vec2& deltaPixels, float viewportHeight)
	{
		if (!(viewportHeight > 0.0f))
			return;
		// World units per pixel at the target's depth.
		const float unitsPerPixel = 2.0f * m_Distance * std::tan(glm::radians(m_FOV) * 0.5f) / viewportHeight;
		SetTarget(m_Target - GetRight() * (deltaPixels.x * unitsPerPixel) + GetUp() * (deltaPixels.y * unitsPerPixel));
	}

	void EditorCamera::Dolly(float steps)
	{
		if (!std::isfinite(steps))
			return;
		// In double precision and clamped there: many steps overflow to infinity, which clamps to the limit.
		const double distance = static_cast<double>(m_Distance) * std::pow(static_cast<double>(c_DollyPerStep), static_cast<double>(steps));
		m_Distance = static_cast<float>(std::clamp(distance, static_cast<double>(c_MinDistance), static_cast<double>(c_MaxDistance)));
	}

	void EditorCamera::DollyToward(float steps, const glm::vec2& ndc, float aspectRatio)
	{
		if (!std::isfinite(steps) || !std::isfinite(ndc.x) || !std::isfinite(ndc.y) || !std::isfinite(aspectRatio) || !(aspectRatio > 0.0f))
			return;
		const float before = m_Distance;
		Dolly(steps);
		// The factor the distance actually changed by (the limits may have clamped it).
		const float factor = m_Distance / before;
		// The point under the cursor in the plane through the target facing the camera: the view there is as high in
		// perspective as the orthographic view is (GetOrthographicHeight). Scaling the camera about it keeps it on its pixel.
		const float halfHeight = before * std::tan(glm::radians(m_FOV) * 0.5f);
		const glm::vec3 point = m_Target + GetRight() * (ndc.x * halfHeight * aspectRatio) + GetUp() * (ndc.y * halfHeight);
		const glm::vec3 target = point + (m_Target - point) * factor;
		if (IsFinite(target))
			SetTarget(target);
	}

	void EditorCamera::Move(const glm::vec3& localDirection, float distance)
	{
		const glm::vec3 offset = (GetRight() * localDirection.x + glm::vec3(0.0f, 1.0f, 0.0f) * localDirection.y + GetForward() * localDirection.z) * distance;
		if (IsFinite(offset))
			SetTarget(m_Target + offset);
	}

	void EditorCamera::AdjustFlySpeed(float steps)
	{
		if (steps == 0.0f || !std::isfinite(steps))
			return;
		const double speed = static_cast<double>(m_FlySpeed) * std::pow(static_cast<double>(c_FlySpeedPerStep), static_cast<double>(steps));
		m_FlySpeed = static_cast<float>(std::clamp(speed, static_cast<double>(c_MinFlySpeed), static_cast<double>(c_MaxFlySpeed)));
	}

	bool EditorCamera::Focus(const AABB& bounds, float aspectRatio)
	{
		if (!bounds.IsValid() || !IsFinite(bounds.Min) || !IsFinite(bounds.Max))
			return false;
		// The bounding sphere fits inside the narrower of the vertical and horizontal fields of view.
		const float radius = std::max(glm::length(bounds.GetExtents()), c_MinFocusRadius);
		const float halfVertical = glm::radians(m_FOV) * 0.5f;
		const float aspect = aspectRatio > 0.0f && std::isfinite(aspectRatio) ? aspectRatio : 1.0f;
		const float halfHorizontal = std::atan(std::tan(halfVertical) * aspect);
		const float halfAngle = std::min(halfVertical, halfHorizontal);
		SetTarget(bounds.GetCenter());
		// An orthographic view's height does not shrink with distance: the sphere fits where the view is as high as it.
		SetDistance(radius * c_FocusMargin / (IsOrthographic() ? std::tan(halfAngle) : std::sin(halfAngle)));
		// The orthographic eye stays in front of the whole sphere.
		SetOrthographicDepth(radius * c_FocusMargin + m_Near * 2.0f);
		// Large bounds would end beyond the far plane: it moves out so everything framed stays visible.
		const float farthest = GetEyeDistance() + radius;
		if (farthest > m_Far)
			m_Far = std::min(farthest * c_FocusMargin, c_MaxFar);
		return true;
	}

	bool EditorCamera::FitBounds(const AABB& bounds, float aspectRatio)
	{
		if (!bounds.IsValid() || !IsFinite(bounds.Min) || !IsFinite(bounds.Max))
			return false;
		const float aspect = aspectRatio > 0.0f && std::isfinite(aspectRatio) ? aspectRatio : 1.0f;
		const float tanVertical = std::tan(glm::radians(m_FOV) * 0.5f);
		const float tanHorizontal = tanVertical * aspect;
		const glm::vec3 center = bounds.GetCenter();
		const glm::vec3 forward = GetForward();
		const glm::vec3 right = GetRight();
		const glm::vec3 up = GetUp();

		// A corner at (x, y) across the view and z along it (from the center) is inside the view, with the margin, once
		// the camera is far enough from the center: |x| <= tanHorizontal * (distance + z) / margin, likewise for y. It must
		// also stay beyond the near plane.
		// Orthographic views: the view's height at the target is what shows at every depth, so only x and y count, and the eye
		// sits behind the nearest corner instead.
		const bool orthographic = IsOrthographic();
		float distance = c_MinFocusRadius * c_FocusMargin / std::min(tanVertical, tanHorizontal);
		float farthest = 0.0f;
		float nearest = 0.0f; // How far the nearest corner lies in front of the center, toward the camera
		for (int corner = 0; corner < 8; corner++)
		{
			const glm::vec3 point((corner & 1) ? bounds.Max.x : bounds.Min.x, (corner & 2) ? bounds.Max.y : bounds.Min.y, (corner & 4) ? bounds.Max.z : bounds.Min.z);
			const glm::vec3 offset = point - center;
			const float x = std::abs(glm::dot(offset, right));
			const float y = std::abs(glm::dot(offset, up));
			const float z = glm::dot(offset, forward);
			if (orthographic)
				distance = std::max({ distance, c_FocusMargin * x / tanHorizontal, c_FocusMargin * y / tanVertical });
			else
				distance = std::max({ distance, c_FocusMargin * x / tanHorizontal - z, c_FocusMargin * y / tanVertical - z, m_Near * 2.0f - z });
			farthest = std::max(farthest, z);
			nearest = std::max(nearest, -z);
		}
		if (!std::isfinite(distance) || !std::isfinite(nearest))
			return false;
		SetTarget(center);
		SetDistance(distance);
		SetOrthographicDepth(nearest * c_FocusMargin + m_Near * 2.0f);
		if (GetEyeDistance() + farthest > m_Far)
			m_Far = std::min((GetEyeDistance() + farthest) * c_FocusMargin, c_MaxFar);
		return true;
	}

	bool EditorCamera::LookAt(const glm::vec3& position, const glm::vec3& target)
	{
		const glm::vec3 direction = target - position;
		const float distance = glm::length(direction);
		if (!IsFinite(position) || !IsFinite(target) || !std::isfinite(distance) || distance < c_MinDistance || distance > c_MaxDistance)
			return false;
		m_Yaw = WrapDegrees(glm::degrees(std::atan2(-direction.x, -direction.z)));
		m_Pitch = std::clamp(glm::degrees(std::asin(std::clamp(direction.y / distance, -1.0f, 1.0f))), -c_MaxPitch, c_MaxPitch);
		m_Axis = SceneViewAxis::Free;
		m_AxisMadeOrthographic = false;
		m_Target = glm::clamp(target, glm::vec3(-c_MaxCoordinate), glm::vec3(c_MaxCoordinate));
		SetDistance(distance);
		return true;
	}

	void EditorCamera::SetTarget(const glm::vec3& target)
	{
		if (IsFinite(target))
			m_Target = glm::clamp(target, glm::vec3(-c_MaxCoordinate), glm::vec3(c_MaxCoordinate));
	}

	void EditorCamera::SetPosition(const glm::vec3& position)
	{
		if (IsFinite(position))
			SetTarget(position + GetForward() * GetEyeDistance());
	}

	void EditorCamera::SetOrientation(float yawDegrees, float pitchDegrees)
	{
		if (!std::isfinite(yawDegrees) || !std::isfinite(pitchDegrees))
			return;
		m_Yaw = WrapDegrees(yawDegrees);
		m_Pitch = std::clamp(pitchDegrees, -c_MaxPitch, c_MaxPitch);
		m_Axis = SceneViewAxis::Free;
		m_AxisMadeOrthographic = false;
	}

	void EditorCamera::SetProjection(CameraProjection projection)
	{
		m_Projection = projection;
		m_AxisMadeOrthographic = false;
	}

	void EditorCamera::ToggleProjection()
	{
		SetProjection(IsOrthographic() ? CameraProjection::Perspective : CameraProjection::Orthographic);
	}

	void EditorCamera::SetAxisView(SceneViewAxis axis, bool autoPerspective)
	{
		if (axis == SceneViewAxis::Free)
		{
			m_Axis = SceneViewAxis::Free;
			m_AxisMadeOrthographic = false;
			// Only the Top and Bottom views look straight down or up.
			m_Pitch = std::clamp(m_Pitch, -c_MaxPitch, c_MaxPitch);
			return;
		}
		const AxisInfo& info = GetAxisInfo(axis);
		m_Yaw = WrapDegrees(info.Yaw);
		m_Pitch = info.Pitch;
		m_Axis = axis;
		if (autoPerspective && !IsOrthographic())
		{
			m_Projection = CameraProjection::Orthographic;
			m_AxisMadeOrthographic = true;
		}
	}

	float EditorCamera::GetOrthographicHeight() const
	{
		return 2.0f * m_Distance * std::tan(glm::radians(m_FOV) * 0.5f);
	}

	void EditorCamera::SetOrthographicDepth(float depth)
	{
		if (std::isfinite(depth))
			m_OrthographicDepth = std::clamp(depth, 0.0f, c_MaxDistance);
	}

	float EditorCamera::GetEyeDistance() const
	{
		if (!IsOrthographic())
			return m_Distance;
		// Zooming changes the distance: in, the eye keeps its least depth (what stands above the target stays in front of the
		// near plane); out, it stops at the middle of the clip range (the target stays before the far plane, the grid with it).
		const float eye = std::max({ m_Distance, m_OrthographicDepth, std::min(c_MinOrthographicEyeDepth, (m_Near + m_Far) * 0.5f) });
		return std::min(eye, std::max((m_Near + m_Far) * 0.5f, m_OrthographicDepth));
	}

	void EditorCamera::SetDistance(float distance)
	{
		if (std::isfinite(distance))
			m_Distance = std::clamp(distance, c_MinDistance, c_MaxDistance);
	}

	void EditorCamera::SetFOV(float degrees)
	{
		if (std::isfinite(degrees))
			m_FOV = std::clamp(degrees, c_MinFOV, c_MaxFOV);
	}

	bool EditorCamera::SetClipPlanes(float nearClip, float farClip)
	{
		if (!std::isfinite(nearClip) || !std::isfinite(farClip) || nearClip < c_MinNear || farClip > c_MaxFar || !(nearClip < farClip))
			return false;
		m_Near = nearClip;
		m_Far = farClip;
		return true;
	}

	void EditorCamera::SetFlySpeed(float speed)
	{
		if (std::isfinite(speed))
			m_FlySpeed = std::clamp(speed, c_MinFlySpeed, c_MaxFlySpeed);
	}

	////////////////////////////////////////////////////////////////////////////////
	// View
	////////////////////////////////////////////////////////////////////////////////

	glm::quat EditorCamera::GetOrientation() const
	{
		return glm::angleAxis(glm::radians(m_Yaw), glm::vec3(0.0f, 1.0f, 0.0f)) * glm::angleAxis(glm::radians(m_Pitch), glm::vec3(1.0f, 0.0f, 0.0f));
	}

	glm::vec3 EditorCamera::GetForward() const
	{
		return Math::GetForwardDirection(GetOrientation());
	}

	glm::vec3 EditorCamera::GetRight() const
	{
		return Math::GetRightDirection(GetOrientation());
	}

	glm::vec3 EditorCamera::GetUp() const
	{
		return Math::GetUpDirection(GetOrientation());
	}

	glm::vec3 EditorCamera::GetPosition() const
	{
		return m_Target - GetForward() * GetEyeDistance();
	}

	glm::vec3 EditorCamera::GetPivotPosition() const
	{
		return m_Target - GetForward() * m_Distance;
	}

	glm::mat4 EditorCamera::GetViewMatrix() const
	{
		// Inverse of the camera's world transform (a rotation followed by a translation).
		return glm::mat4_cast(glm::conjugate(GetOrientation())) * glm::translate(glm::mat4(1.0f), -GetPosition());
	}

	glm::mat4 EditorCamera::GetProjectionMatrix(float aspectRatio) const
	{
		const float aspect = aspectRatio > 0.0f && std::isfinite(aspectRatio) ? aspectRatio : 1.0f;
		if (IsOrthographic())
		{
			const float halfHeight = GetOrthographicHeight() * 0.5f;
			const float halfWidth = halfHeight * aspect;
			return Math::OrthographicReverseZ(-halfWidth, halfWidth, -halfHeight, halfHeight, m_Near, m_Far);
		}
		return Math::PerspectiveReverseZ(glm::radians(m_FOV), aspect, m_Near, m_Far);
	}

	SceneCamera EditorCamera::GetSceneCamera(float aspectRatio) const
	{
		SceneCamera camera;
		camera.View = GetViewMatrix();
		camera.Projection = GetProjectionMatrix(aspectRatio);
		camera.Position = GetPosition();
		camera.Near = m_Near;
		camera.Far = m_Far;
		// SceneCamera's VerticalFOV is the orthographic view's height in world units.
		camera.VerticalFOV = IsOrthographic() ? GetOrthographicHeight() : glm::radians(m_FOV);
		camera.Orthographic = IsOrthographic();
		return camera;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Persistence
	////////////////////////////////////////////////////////////////////////////////

	nlohmann::json EditorCamera::ToJson() const
	{
		return {
			{ "Target", { m_Target.x, m_Target.y, m_Target.z } },
			{ "Distance", m_Distance },
			{ "Yaw", m_Yaw },
			// The Top and Bottom views' +-90 within the +-89 older editors read (they reject the file beyond it): "Axis" puts it
			// back on load.
			{ "Pitch", std::clamp(m_Pitch, -c_MaxPitch, c_MaxPitch) },
			{ "FOV", m_FOV },
			{ "Near", m_Near },
			{ "Far", m_Far },
			{ "FlySpeed", m_FlySpeed },
			{ "Projection", CameraProjectionToString(m_Projection) },
			{ "Axis", SceneViewAxisToString(m_Axis) },
			{ "AxisMadeOrthographic", m_AxisMadeOrthographic },
			{ "OrthographicDepth", m_OrthographicDepth },
			{ "Locked", m_RotationLocked }
		};
	}

	bool EditorCamera::FromJson(const nlohmann::json& json, std::string* outError)
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};
		if (!json.is_object())
			return fail("the camera must be an object");

		// Every value is checked before anything changes.
		EditorCamera result = *this;
		auto readNumber = [&json](const char* key, float minimum, float maximum, float& outValue, std::string& outProblem)
		{
			const auto it = json.find(key);
			if (it == json.end())
				return true;
			// Read as double: converting a number beyond the float range to float is undefined.
			const double value = it->is_number() ? it->get<double>() : std::numeric_limits<double>::quiet_NaN();
			if (!std::isfinite(value) || value < minimum || value > maximum)
			{
				outProblem = fmt::format("'{}' must be a number between {} and {}", key, minimum, maximum);
				return false;
			}
			outValue = static_cast<float>(value);
			return true;
		};

		std::string problem;
		if (const auto target = json.find("Target"); target != json.end())
		{
			if (!target->is_array() || target->size() != 3 || !(*target)[0].is_number() || !(*target)[1].is_number() || !(*target)[2].is_number())
				return fail("'Target' must be an array of three numbers");
			const glm::dvec3 value((*target)[0].get<double>(), (*target)[1].get<double>(), (*target)[2].get<double>());
			if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z)
				|| glm::any(glm::greaterThan(glm::abs(value), glm::dvec3(c_MaxCoordinate))))
			{
				return fail(fmt::format("'Target' must be finite and within +-{}", c_MaxCoordinate));
			}
			result.m_Target = glm::vec3(value);
		}
		float nearClip = result.m_Near;
		float farClip = result.m_Far;
		if (!readNumber("Distance", c_MinDistance, c_MaxDistance, result.m_Distance, problem)
			|| !readNumber("Yaw", -1.0e6f, 1.0e6f, result.m_Yaw, problem)
			|| !readNumber("Pitch", -c_AxisPitch, c_AxisPitch, result.m_Pitch, problem)
			|| !readNumber("FOV", c_MinFOV, c_MaxFOV, result.m_FOV, problem)
			|| !readNumber("Near", c_MinNear, c_MaxFar, nearClip, problem)
			|| !readNumber("Far", c_MinNear, c_MaxFar, farClip, problem)
			|| !readNumber("FlySpeed", c_MinFlySpeed, c_MaxFlySpeed, result.m_FlySpeed, problem)
			|| !readNumber("OrthographicDepth", 0.0f, c_MaxDistance, result.m_OrthographicDepth, problem))
		{
			return fail(problem);
		}
		if (!result.SetClipPlanes(nearClip, farClip))
			return fail(fmt::format("'Near' ({}) must be below 'Far' ({})", nearClip, farClip));
		for (const auto& [key, flag] : { std::pair<const char*, bool*> { "AxisMadeOrthographic", &result.m_AxisMadeOrthographic },
			{ "Locked", &result.m_RotationLocked } })
		{
			if (const auto it = json.find(key); it != json.end())
			{
				if (!it->is_boolean())
					return fail(fmt::format("'{}' must be true or false", key));
				*flag = it->get<bool>();
			}
		}
		if (const auto it = json.find("Projection"); it != json.end())
		{
			const std::optional<CameraProjection> projection = it->is_string() ? CameraProjectionFromString(it->get<std::string>()) : std::nullopt;
			if (!projection)
				return fail("'Projection' must be \"perspective\" or \"orthographic\"");
			result.m_Projection = *projection;
		}
		if (const auto it = json.find("Axis"); it != json.end())
		{
			const std::optional<SceneViewAxis> axis = it->is_string() ? SceneViewAxisFromString(it->get<std::string>()) : std::nullopt;
			if (!axis)
				return fail("'Axis' must be \"free\", \"top\", \"bottom\", \"front\", \"back\", \"right\" or \"left\"");
			result.m_Axis = *axis;
		}
		// Only the Top and Bottom views look straight down or up; an axis view looks along its axis.
		if (result.m_Axis == SceneViewAxis::Free)
		{
			if (std::abs(result.m_Pitch) > c_MaxPitch)
				return fail(fmt::format("'Pitch' must be between {} and {} outside the top and bottom views", -c_MaxPitch, c_MaxPitch));
			result.m_AxisMadeOrthographic = false;
		}
		else
		{
			const AxisInfo& info = GetAxisInfo(result.m_Axis);
			result.m_Yaw = info.Yaw;
			result.m_Pitch = info.Pitch;
		}
		// Auto Perspective only ever turned a view orthographic.
		if (!result.IsOrthographic())
			result.m_AxisMadeOrthographic = false;
		result.m_Yaw = WrapDegrees(result.m_Yaw);
		*this = result;
		return true;
	}

}
