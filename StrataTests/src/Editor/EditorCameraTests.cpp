#include <doctest/doctest.h>

#include "Editor/EditorCamera.h"

#include <Strata/Math/Math.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

using namespace Strata;

namespace
{

	constexpr float c_Epsilon = 1e-4f;

	bool Near(const glm::vec3& a, const glm::vec3& b, float epsilon = c_Epsilon)
	{
		return Math::IsNearlyEqual(a, b, epsilon);
	}

	// Pixel position of a world point in a viewport of the given size (origin top-left, +Y down).
	glm::vec2 Project(const EditorCamera& camera, const glm::vec3& point, const glm::vec2& viewport)
	{
		const glm::vec4 clip = camera.GetProjectionMatrix(viewport.x / viewport.y) * camera.GetViewMatrix() * glm::vec4(point, 1.0f);
		const glm::vec2 ndc = glm::vec2(clip) / clip.w;
		return glm::vec2((ndc.x * 0.5f + 0.5f) * viewport.x, (0.5f - ndc.y * 0.5f) * viewport.y);
	}

}

TEST_SUITE("Editor.Camera")
{
	TEST_CASE("The default view looks at the origin from above at an angle")
	{
		EditorCamera camera;
		CHECK(Near(camera.GetTarget(), glm::vec3(0.0f)));
		CHECK(camera.GetDistance() == doctest::Approx(10.0f));
		CHECK(Near(camera.GetPosition(), camera.GetTarget() - camera.GetForward() * 10.0f));
		CHECK(camera.GetPosition().x > 0.0f);
		CHECK(camera.GetPosition().y > 0.0f);
		CHECK(camera.GetPosition().z > 0.0f);

		// The view matrix puts the target straight ahead (-Z) at the distance; the projection is reversed-Z.
		const glm::vec4 viewTarget = camera.GetViewMatrix() * glm::vec4(camera.GetTarget(), 1.0f);
		CHECK(Near(glm::vec3(viewTarget), glm::vec3(0.0f, 0.0f, -10.0f)));
		const glm::mat4 projection = camera.GetProjectionMatrix(16.0f / 9.0f);
		const glm::vec4 nearPoint = projection * glm::vec4(0.0f, 0.0f, -camera.GetNear(), 1.0f);
		const glm::vec4 farPoint = projection * glm::vec4(0.0f, 0.0f, -camera.GetFar(), 1.0f);
		CHECK(nearPoint.z / nearPoint.w == doctest::Approx(1.0f));
		CHECK(farPoint.z / farPoint.w == doctest::Approx(0.0f).epsilon(1e-4));

		const SceneCamera scene = camera.GetSceneCamera(2.0f);
		CHECK(Near(scene.Position, camera.GetPosition()));
		CHECK(scene.VerticalFOV == doctest::Approx(glm::radians(camera.GetFOV())));
		CHECK(scene.Near == camera.GetNear());
		CHECK(scene.Far == camera.GetFar());
		CHECK_FALSE(scene.Orthographic);
		CHECK(scene.View == camera.GetViewMatrix());
		CHECK(scene.Projection == camera.GetProjectionMatrix(2.0f));
	}

	TEST_CASE("Yaw and pitch follow the documented directions")
	{
		EditorCamera camera;
		camera.SetOrientation(0.0f, 0.0f);
		CHECK(Near(camera.GetForward(), glm::vec3(0.0f, 0.0f, -1.0f)));
		CHECK(Near(camera.GetRight(), glm::vec3(1.0f, 0.0f, 0.0f)));
		camera.SetOrientation(90.0f, 0.0f);
		CHECK(Near(camera.GetForward(), glm::vec3(-1.0f, 0.0f, 0.0f)));
		camera.SetOrientation(0.0f, 30.0f);
		CHECK(camera.GetForward().y == doctest::Approx(0.5f));
		camera.SetOrientation(0.0f, 120.0f);
		CHECK(camera.GetPitch() == doctest::Approx(EditorCamera::c_MaxPitch));
		camera.SetOrientation(540.0f, -200.0f);
		CHECK(camera.GetYaw() == doctest::Approx(-180.0f));
		CHECK(camera.GetPitch() == doctest::Approx(-EditorCamera::c_MaxPitch));
	}

	TEST_CASE("Orbiting turns around the target, looking turns in place")
	{
		EditorCamera camera;
		camera.SetTarget(glm::vec3(1.0f, 2.0f, 3.0f));
		const float yaw = camera.GetYaw();
		const float pitch = camera.GetPitch();

		// Dragging right and down: the view turns right and looks further down, as if dragging the scene.
		camera.Orbit(glm::vec2(10.0f, 5.0f));
		CHECK(camera.GetYaw() == doctest::Approx(yaw - 10.0f * EditorCamera::c_RotationPerPixel));
		CHECK(camera.GetPitch() == doctest::Approx(pitch - 5.0f * EditorCamera::c_RotationPerPixel));
		CHECK(Near(camera.GetTarget(), glm::vec3(1.0f, 2.0f, 3.0f)));
		CHECK(glm::distance(camera.GetPosition(), camera.GetTarget()) == doctest::Approx(10.0f));

		// The pitch stops short of straight down, so the view never flips.
		camera.Orbit(glm::vec2(0.0f, 10000.0f));
		CHECK(camera.GetPitch() == doctest::Approx(-EditorCamera::c_MaxPitch));
		CHECK(std::isfinite(camera.GetViewMatrix()[0][0]));

		const glm::vec3 position = camera.GetPosition();
		camera.Look(glm::vec2(-50.0f, -40.0f));
		CHECK(Near(camera.GetPosition(), position, 1e-3f));
		CHECK_FALSE(Near(camera.GetTarget(), glm::vec3(1.0f, 2.0f, 3.0f), 1e-3f));
		CHECK(camera.GetDistance() == doctest::Approx(10.0f));
	}

	TEST_CASE("Panning keeps the point at the target's depth under the mouse")
	{
		EditorCamera camera;
		const glm::vec2 viewport(1600.0f, 900.0f);
		const glm::vec3 point = camera.GetTarget() + camera.GetRight() * 0.5f;
		const glm::vec2 before = Project(camera, point, viewport);
		camera.Pan(glm::vec2(120.0f, -45.0f), viewport.y);
		const glm::vec2 after = Project(camera, point, viewport);
		CHECK(after.x - before.x == doctest::Approx(120.0f).epsilon(1e-3));
		CHECK(after.y - before.y == doctest::Approx(-45.0f).epsilon(1e-3));
		CHECK(camera.GetDistance() == doctest::Approx(10.0f));

		// Nothing happens without a viewport height.
		const glm::vec3 target = camera.GetTarget();
		camera.Pan(glm::vec2(100.0f, 100.0f), 0.0f);
		CHECK(Near(camera.GetTarget(), target));
	}

	TEST_CASE("The wheel dollies toward the target within limits")
	{
		EditorCamera camera;
		camera.Dolly(1.0f);
		CHECK(camera.GetDistance() == doctest::Approx(10.0f * EditorCamera::c_DollyPerStep));
		camera.Dolly(-2.0f);
		CHECK(camera.GetDistance() == doctest::Approx(10.0f / EditorCamera::c_DollyPerStep));
		camera.Dolly(1000.0f);
		CHECK(camera.GetDistance() == doctest::Approx(EditorCamera::c_MinDistance));
		camera.Dolly(-100000.0f);
		CHECK(camera.GetDistance() == doctest::Approx(EditorCamera::c_MaxDistance));
		CHECK(Near(camera.GetTarget(), glm::vec3(0.0f)));

		// The fly speed has limits too.
		camera.AdjustFlySpeed(100000.0f);
		CHECK(camera.GetFlySpeed() == doctest::Approx(EditorCamera::c_MaxFlySpeed));
		camera.AdjustFlySpeed(-1.0e6f);
		CHECK(camera.GetFlySpeed() == doctest::Approx(EditorCamera::c_MinFlySpeed));
	}

	TEST_CASE("Input maps to orbit, pan, zoom drags, dolly and fly mode")
	{
		const glm::vec2 viewport(800.0f, 600.0f);
		EditorCamera camera;
		EditorCameraInput input;
		input.Orbit = true;
		input.MouseDelta = glm::vec2(10.0f, 0.0f);
		camera.Update(input, 0.016f, viewport);
		CHECK(camera.GetYaw() == doctest::Approx(45.0f - 10.0f * EditorCamera::c_RotationPerPixel));
		CHECK(Near(camera.GetTarget(), glm::vec3(0.0f)));

		input = {};
		input.Pan = true;
		input.MouseDelta = glm::vec2(30.0f, 0.0f);
		camera.Update(input, 0.016f, viewport);
		CHECK_FALSE(Near(camera.GetTarget(), glm::vec3(0.0f)));

		input = {};
		input.Scroll = 2.0f;
		camera.Update(input, 0.016f, viewport);
		CHECK(camera.GetDistance() == doctest::Approx(10.0f * EditorCamera::c_DollyPerStep * EditorCamera::c_DollyPerStep));

		// A zoom drag dollies by the mouse's vertical movement (up: closer), turning and moving nothing else.
		const float yaw = camera.GetYaw();
		const glm::vec3 target = camera.GetTarget();
		const float distance = camera.GetDistance();
		input = {};
		input.Zoom = true;
		input.MouseDelta = glm::vec2(40.0f, -1.0f / EditorCamera::c_ZoomStepsPerPixel);
		camera.Update(input, 0.016f, viewport);
		CHECK(camera.GetDistance() == doctest::Approx(distance * EditorCamera::c_DollyPerStep));
		CHECK(camera.GetYaw() == yaw);
		CHECK(Near(camera.GetTarget(), target));
		input.MouseDelta = glm::vec2(0.0f, 1.0f / EditorCamera::c_ZoomStepsPerPixel);
		camera.Update(input, 0.016f, viewport);
		CHECK(camera.GetDistance() == doctest::Approx(distance));

		// Fly mode: the wheel changes the speed instead, and the keys move camera and target together.
		camera.Reset();
		camera.SetOrientation(0.0f, 0.0f);
		input = {};
		input.Fly = true;
		input.Scroll = 1.0f;
		camera.Update(input, 0.0f, viewport);
		CHECK(camera.GetDistance() == doctest::Approx(10.0f));
		CHECK(camera.GetFlySpeed() == doctest::Approx(5.0f * EditorCamera::c_FlySpeedPerStep));
		camera.SetFlySpeed(2.0f);

		input = {};
		input.Fly = true;
		input.MoveForward = true;
		glm::vec3 position = camera.GetPosition();
		camera.Update(input, 0.5f, viewport);
		CHECK(Near(camera.GetPosition() - position, glm::vec3(0.0f, 0.0f, -1.0f)));
		CHECK(camera.GetDistance() == doctest::Approx(10.0f));

		// Diagonals are as fast as straight lines; shift is faster; up and down follow the world axis.
		input.MoveRight = true;
		position = camera.GetPosition();
		camera.Update(input, 0.5f, viewport);
		CHECK(glm::distance(camera.GetPosition(), position) == doctest::Approx(1.0f));
		input = {};
		input.Fly = true;
		input.MoveUp = true;
		input.Fast = true;
		position = camera.GetPosition();
		camera.Update(input, 0.5f, viewport);
		CHECK(Near(camera.GetPosition() - position, glm::vec3(0.0f, EditorCamera::c_FastFlyMultiplier, 0.0f)));

		// Looking in fly mode turns in place.
		input = {};
		input.Fly = true;
		input.MouseDelta = glm::vec2(20.0f, 10.0f);
		position = camera.GetPosition();
		camera.Update(input, 0.016f, viewport);
		CHECK(Near(camera.GetPosition(), position, 1e-3f));
		CHECK(camera.GetYaw() == doctest::Approx(-20.0f * EditorCamera::c_RotationPerPixel));
	}

	TEST_CASE("Focusing frames bounds without changing the orientation")
	{
		const float aspect = 16.0f / 9.0f;
		const glm::vec2 viewport(1600.0f, 900.0f);
		for (const float fov : { 30.0f, 60.0f, 100.0f })
		{
			CAPTURE(fov);
			EditorCamera camera;
			camera.SetFOV(fov);
			const float yaw = camera.GetYaw();
			const float pitch = camera.GetPitch();
			const AABB bounds(glm::vec3(4.0f, -1.0f, 2.0f), glm::vec3(10.0f, 3.0f, 3.0f));
			REQUIRE(camera.Focus(bounds, aspect));
			CHECK(Near(camera.GetTarget(), bounds.GetCenter()));
			CHECK(camera.GetYaw() == doctest::Approx(yaw));
			CHECK(camera.GetPitch() == doctest::Approx(pitch));

			// Every corner is in view, and the framing is tight: the bounding sphere touches the narrower view edge
			// within the margin.
			for (int corner = 0; corner < 8; corner++)
			{
				const glm::vec3 point((corner & 1) ? bounds.Max.x : bounds.Min.x, (corner & 2) ? bounds.Max.y : bounds.Min.y, (corner & 4) ? bounds.Max.z : bounds.Min.z);
				const glm::vec2 pixel = Project(camera, point, viewport);
				CHECK(pixel.x >= 0.0f);
				CHECK(pixel.x <= viewport.x);
				CHECK(pixel.y >= 0.0f);
				CHECK(pixel.y <= viewport.y);
			}
			const float radius = glm::length(bounds.GetExtents());
			const float halfAngle = glm::radians(fov) * 0.5f; // Vertical is narrower for a wide aspect ratio
			CHECK(camera.GetDistance() == doctest::Approx(radius * EditorCamera::c_FocusMargin / std::sin(halfAngle)));
		}

		// Tall viewports fit horizontally; tiny bounds still get a minimum radius; invalid bounds change nothing.
		EditorCamera camera;
		REQUIRE(camera.Focus(AABB(glm::vec3(-1.0f), glm::vec3(1.0f)), 0.5f));
		const float halfHorizontal = std::atan(std::tan(glm::radians(camera.GetFOV()) * 0.5f) * 0.5f);
		CHECK(camera.GetDistance() == doctest::Approx(std::sqrt(3.0f) * EditorCamera::c_FocusMargin / std::sin(halfHorizontal)));
		REQUIRE(camera.Focus(AABB(glm::vec3(2.0f), glm::vec3(2.0f)), 1.0f));
		CHECK(camera.GetDistance() == doctest::Approx(EditorCamera::c_MinFocusRadius * EditorCamera::c_FocusMargin / std::sin(glm::radians(camera.GetFOV()) * 0.5f)));
		const glm::vec3 target = camera.GetTarget();
		CHECK_FALSE(camera.Focus(AABB(), 1.0f));
		CHECK(Near(camera.GetTarget(), target));

		// Bounds reaching past the far plane move it out, so the framed content stays visible.
		const float farClip = camera.GetFar();
		REQUIRE(camera.Focus(AABB(glm::vec3(-5000.0f), glm::vec3(5000.0f)), 1.0f));
		CHECK(camera.GetFar() > camera.GetDistance() + glm::length(glm::vec3(5000.0f)));
		CHECK(camera.GetFar() > farClip);
		CHECK(camera.GetNear() < camera.GetFar());
	}

	TEST_CASE("Fitting bounds frames their box tightly without changing the orientation")
	{
		const glm::vec2 viewport(1600.0f, 900.0f);
		const float aspect = viewport.x / viewport.y;
		// A tall, flat box like a game board, seen from the front and from the default angle.
		const AABB bounds(glm::vec3(-1.5f, -1.5f, -1.0f), glm::vec3(16.0f, 20.5f, 0.5f));
		for (const float yaw : { 0.0f, 45.0f })
		{
			CAPTURE(yaw);
			EditorCamera camera;
			camera.SetOrientation(yaw, yaw == 0.0f ? 0.0f : -30.0f);
			const float pitch = camera.GetPitch();
			REQUIRE(camera.FitBounds(bounds, aspect));
			CHECK(Near(camera.GetTarget(), bounds.GetCenter()));
			CHECK(camera.GetYaw() == doctest::Approx(yaw));
			CHECK(camera.GetPitch() == doctest::Approx(pitch));

			// Every corner is in view, and at least one comes close to an edge: the box fills the view as much as its
			// shape allows, with the focus margin around it.
			glm::vec2 minimum(std::numeric_limits<float>::max());
			glm::vec2 maximum(std::numeric_limits<float>::lowest());
			for (int corner = 0; corner < 8; corner++)
			{
				const glm::vec3 point((corner & 1) ? bounds.Max.x : bounds.Min.x, (corner & 2) ? bounds.Max.y : bounds.Min.y, (corner & 4) ? bounds.Max.z : bounds.Min.z);
				const glm::vec2 pixel = Project(camera, point, viewport);
				minimum = glm::min(minimum, pixel);
				maximum = glm::max(maximum, pixel);
			}
			CHECK(minimum.x >= 0.0f);
			CHECK(minimum.y >= 0.0f);
			CHECK(maximum.x <= viewport.x);
			CHECK(maximum.y <= viewport.y);
			const glm::vec2 covered = (maximum - minimum) / viewport;
			CAPTURE(covered);
			CHECK(std::max(covered.x, covered.y) > 0.85f);

			// The bounding sphere fit of Focus stands further back.
			EditorCamera focused = camera;
			REQUIRE(focused.Focus(bounds, aspect));
			CHECK(focused.GetDistance() > camera.GetDistance());
		}

		// A flat box seen edge-on and tiny bounds keep a distance beyond the near plane; invalid bounds change nothing.
		EditorCamera camera;
		camera.SetOrientation(0.0f, 0.0f);
		REQUIRE(camera.FitBounds(AABB(glm::vec3(-5.0f, 0.0f, -5.0f), glm::vec3(5.0f, 0.0f, 5.0f)), aspect));
		CHECK(camera.GetDistance() > 5.0f + camera.GetNear());
		REQUIRE(camera.FitBounds(AABB(glm::vec3(2.0f), glm::vec3(2.0f)), aspect));
		CHECK(camera.GetDistance() >= EditorCamera::c_MinFocusRadius);
		const EditorCamera before = camera;
		CHECK_FALSE(camera.FitBounds(AABB(), aspect));
		CHECK_FALSE(camera.FitBounds(AABB(glm::vec3(0.0f), glm::vec3(std::numeric_limits<float>::infinity())), aspect));
		CHECK(camera == before);
	}

	TEST_CASE("LookAt, positions and settings")
	{
		EditorCamera camera;
		REQUIRE(camera.LookAt(glm::vec3(3.0f, 4.0f, 5.0f), glm::vec3(-1.0f, 0.0f, 2.0f)));
		CHECK(Near(camera.GetPosition(), glm::vec3(3.0f, 4.0f, 5.0f), 1e-3f));
		CHECK(Near(camera.GetTarget(), glm::vec3(-1.0f, 0.0f, 2.0f)));
		CHECK(Near(camera.GetForward(), glm::normalize(glm::vec3(-4.0f, -4.0f, -3.0f))));
		CHECK_FALSE(camera.LookAt(glm::vec3(1.0f), glm::vec3(1.0f)));
		CHECK_FALSE(camera.LookAt(glm::vec3(std::nanf("")), glm::vec3(1.0f)));
		CHECK_FALSE(camera.LookAt(glm::vec3(0.0f), glm::vec3(2.0f * EditorCamera::c_MaxDistance, 0.0f, 0.0f))); // Too far to represent
		CHECK(Near(camera.GetTarget(), glm::vec3(-1.0f, 0.0f, 2.0f)));

		// Straight down is limited to the maximum pitch.
		REQUIRE(camera.LookAt(glm::vec3(0.0f, 10.0f, 0.0f), glm::vec3(0.0f)));
		CHECK(camera.GetPitch() == doctest::Approx(-EditorCamera::c_MaxPitch));

		// Moving the camera keeps the orientation and distance.
		const glm::vec3 forward = camera.GetForward();
		camera.SetPosition(glm::vec3(7.0f, 8.0f, 9.0f));
		CHECK(Near(camera.GetPosition(), glm::vec3(7.0f, 8.0f, 9.0f), 1e-3f));
		CHECK(Near(camera.GetForward(), forward));
		camera.SetTarget(glm::vec3(1.0f, 1.0f, 1.0f));
		CHECK(Near(camera.GetPosition(), glm::vec3(1.0f) - forward * camera.GetDistance(), 1e-3f));

		camera.SetFOV(500.0f);
		CHECK(camera.GetFOV() == EditorCamera::c_MaxFOV);
		CHECK(camera.SetClipPlanes(0.5f, 50.0f));
		CHECK_FALSE(camera.SetClipPlanes(5.0f, 5.0f));
		CHECK_FALSE(camera.SetClipPlanes(0.0f, 5.0f));
		CHECK_FALSE(camera.SetClipPlanes(1.0f, 1.0e9f));
		CHECK(camera.GetNear() == 0.5f);
		CHECK(camera.GetFar() == 50.0f);
		camera.SetFlySpeed(0.0f);
		CHECK(camera.GetFlySpeed() == EditorCamera::c_MinFlySpeed);
	}

	TEST_CASE("The camera round trips through JSON and rejects invalid documents")
	{
		EditorCamera camera;
		REQUIRE(camera.LookAt(glm::vec3(-3.0f, 2.0f, 8.0f), glm::vec3(1.0f, 0.5f, -2.0f)));
		camera.SetFOV(75.0f);
		REQUIRE(camera.SetClipPlanes(0.05f, 500.0f));
		camera.SetFlySpeed(12.0f);

		EditorCamera restored;
		std::string error;
		REQUIRE_MESSAGE(restored.FromJson(camera.ToJson(), &error), error);
		CHECK(restored.ToJson() == camera.ToJson());
		CHECK(Near(restored.GetPosition(), camera.GetPosition()));

		// Partial documents keep the other values.
		REQUIRE(restored.FromJson({ { "FOV", 40.0 } }, &error));
		CHECK(restored.GetFOV() == 40.0f);
		CHECK(restored.GetFlySpeed() == 12.0f);

		const nlohmann::json before = restored.ToJson();
		const nlohmann::json invalid[] = {
			nlohmann::json::array(),
			{ { "Target", { 1, 2 } } },
			{ { "Target", { 1, 2, "x" } } },
			{ { "Target", { 1, 2, 1e30 } } },
			{ { "Distance", 0.0 } },
			{ { "Pitch", 95.0 } },
			{ { "FOV", "wide" } },
			{ { "Near", 10.0 }, { "Far", 5.0 } },
			{ { "Far", 1e12 } },
			{ { "FlySpeed", -1.0 } },
			{ { "FOV", 1e300 } },          // Beyond the float range
			{ { "Target", { 1e300, 0, 0 } } },
			{ { "FOV", 70.0 }, { "Yaw", true } } // A valid value next to an invalid one changes nothing either
		};
		for (const nlohmann::json& document : invalid)
		{
			CAPTURE(document.dump());
			error.clear();
			CHECK_FALSE(restored.FromJson(document, &error));
			CHECK_FALSE(error.empty());
			CHECK(restored.ToJson() == before);
		}
	}
}

TEST_SUITE("Editor.Camera")
{
	TEST_CASE("An orthographic view shows what the perspective view shows at the target")
	{
		EditorCamera camera;
		REQUIRE(camera.LookAt(glm::vec3(4.0f, 3.0f, 9.0f), glm::vec3(1.0f, 0.0f, -1.0f)));
		const float aspect = 16.0f / 9.0f;
		const glm::vec2 viewport(1600.0f, 900.0f);
		// A point beside the target, at the target's depth, lands on the same pixel in both projections.
		const glm::vec3 beside = camera.GetTarget() + camera.GetRight() * 1.5f + camera.GetUp() * 0.75f;
		const glm::vec2 perspective = Project(camera, beside, viewport);

		camera.ToggleProjection();
		REQUIRE(camera.IsOrthographic());
		const float height = 2.0f * camera.GetDistance() * std::tan(glm::radians(camera.GetFOV()) * 0.5f);
		CHECK(camera.GetOrthographicHeight() == doctest::Approx(height));
		const glm::mat4 expected = Math::OrthographicReverseZ(-height * aspect * 0.5f, height * aspect * 0.5f, -height * 0.5f, height * 0.5f,
			camera.GetNear(), camera.GetFar());
		const glm::mat4 projection = camera.GetProjectionMatrix(aspect);
		for (int column = 0; column < 4; column++)
			CHECK(Near(glm::vec3(projection[column]), glm::vec3(expected[column])));
		const glm::vec2 orthographic = Project(camera, beside, viewport);
		CHECK(orthographic.x == doctest::Approx(perspective.x).epsilon(1e-3));
		CHECK(orthographic.y == doctest::Approx(perspective.y).epsilon(1e-3));
		// Parallel rays: a point twice as far as the target lands on the same pixel as one beside the target.
		CHECK(Project(camera, beside + camera.GetForward() * 3.0f, viewport).x == doctest::Approx(orthographic.x).epsilon(1e-3));

		const SceneCamera scene = camera.GetSceneCamera(aspect);
		CHECK(scene.Orthographic);
		CHECK(scene.VerticalFOV == doctest::Approx(height));

		// The wheel dollies the distance, which zooms the orthographic view by the same step.
		camera.Dolly(1.0f);
		CHECK(camera.GetOrthographicHeight() == doctest::Approx(height * EditorCamera::c_DollyPerStep));

		camera.ToggleProjection();
		CHECK_FALSE(camera.IsOrthographic());
		CHECK_FALSE(camera.GetSceneCamera(aspect).Orthographic);
	}

	TEST_CASE("Axis views look along the world axes, Top and Bottom straight down and up")
	{
		struct Expected
		{
			SceneViewAxis Axis;
			glm::vec3 Forward;
			glm::vec3 Up;
		};
		const Expected expected[] = {
			{ SceneViewAxis::Front, { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f } },
			{ SceneViewAxis::Back, { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f } },
			{ SceneViewAxis::Right, { -1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } },
			{ SceneViewAxis::Left, { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } },
			{ SceneViewAxis::Top, { 0.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, -1.0f } },
			{ SceneViewAxis::Bottom, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } }
		};
		for (const Expected& view : expected)
		{
			CAPTURE(SceneViewAxisToString(view.Axis));
			EditorCamera camera;
			camera.SetTarget(glm::vec3(2.0f, 1.0f, -3.0f));
			camera.SetAxisView(view.Axis);
			CHECK(camera.GetAxis() == view.Axis);
			CHECK(Near(camera.GetForward(), view.Forward));
			CHECK(Near(camera.GetUp(), view.Up));
			// The target and distance stay; Auto Perspective made the view orthographic.
			CHECK(Near(camera.GetTarget(), glm::vec3(2.0f, 1.0f, -3.0f)));
			CHECK(camera.GetDistance() == doctest::Approx(10.0f));
			CHECK(camera.IsOrthographic());
			CHECK(camera.IsAxisMadeOrthographic());
			CHECK(GetOppositeAxis(GetOppositeAxis(view.Axis)) == view.Axis);
			CHECK(SceneViewAxisFromString(SceneViewAxisToString(view.Axis)) == view.Axis);
		}

		// Only the axis views reach +-90: free views stay within c_MaxPitch.
		EditorCamera camera;
		camera.SetAxisView(SceneViewAxis::Top);
		CHECK(camera.GetPitch() == -90.0f);
		camera.SetOrientation(0.0f, -90.0f);
		CHECK(camera.GetPitch() == -EditorCamera::c_MaxPitch);
		CHECK(camera.GetAxis() == SceneViewAxis::Free);
		camera.SetAxisView(SceneViewAxis::Bottom);
		camera.SetAxisView(SceneViewAxis::Free);
		CHECK(camera.GetPitch() == EditorCamera::c_MaxPitch);
	}

	TEST_CASE("Leaving an axis view returns to perspective only when the axis made it orthographic")
	{
		// Auto Perspective: the axis key made the view orthographic, orbiting returns it.
		EditorCamera camera;
		camera.SetAxisView(SceneViewAxis::Front);
		camera.Orbit(glm::vec2(10.0f, 0.0f));
		CHECK(camera.GetAxis() == SceneViewAxis::Free);
		CHECK_FALSE(camera.IsOrthographic());

		// Flying away does the same.
		camera.SetAxisView(SceneViewAxis::Top);
		camera.Look(glm::vec2(0.0f, 10.0f));
		CHECK(camera.GetAxis() == SceneViewAxis::Free);
		CHECK_FALSE(camera.IsOrthographic());
		CHECK(camera.GetPitch() >= -EditorCamera::c_MaxPitch);

		// A view the person made orthographic (Numpad 5) stays orthographic.
		camera.ToggleProjection();
		camera.SetAxisView(SceneViewAxis::Right);
		CHECK_FALSE(camera.IsAxisMadeOrthographic());
		camera.Orbit(glm::vec2(10.0f, 0.0f));
		CHECK(camera.IsOrthographic());

		// Numpad 5 in an axis view makes the projection the person's: leaving keeps it.
		EditorCamera toggled;
		toggled.SetAxisView(SceneViewAxis::Front);
		toggled.ToggleProjection();
		toggled.ToggleProjection();
		CHECK(toggled.IsOrthographic());
		toggled.Orbit(glm::vec2(10.0f, 0.0f));
		CHECK(toggled.IsOrthographic());

		// Without Auto Perspective the projection never changes.
		EditorCamera manual;
		manual.SetAxisView(SceneViewAxis::Front, false);
		CHECK_FALSE(manual.IsOrthographic());
	}

	TEST_CASE("Orbit steps and the opposite side")
	{
		EditorCamera camera;
		camera.SetOrientation(10.0f, -20.0f);
		camera.OrbitStep(15.0f, -15.0f);
		CHECK(camera.GetYaw() == doctest::Approx(25.0f));
		CHECK(camera.GetPitch() == doctest::Approx(-35.0f));
		// A free view turns half a turn around the vertical and keeps looking down (Blender's Numpad 9), never up from below.
		camera.ShowOppositeSide();
		CHECK(camera.GetYaw() == doctest::Approx(-155.0f));
		CHECK(camera.GetPitch() == doctest::Approx(-35.0f));

		// An axis view shows its opposite axis, keeping how it projects.
		camera.SetAxisView(SceneViewAxis::Top);
		camera.ShowOppositeSide();
		CHECK(camera.GetAxis() == SceneViewAxis::Bottom);
		CHECK(Near(camera.GetForward(), glm::vec3(0.0f, 1.0f, 0.0f)));
		CHECK(camera.IsAxisMadeOrthographic());
		// A step leaves the axis view, back to perspective.
		camera.OrbitStep(0.0f, -15.0f);
		CHECK(camera.GetAxis() == SceneViewAxis::Free);
		CHECK_FALSE(camera.IsOrthographic());
		CHECK(camera.GetPitch() == doctest::Approx(75.0f));
	}

	TEST_CASE("Zooming an orthographic view keeps what stands above the target and the target itself within the clip planes")
	{
		// The depth of a point in front of the eye, along the view.
		const auto depthOf = [](const EditorCamera& camera, const glm::vec3& point) { return -(camera.GetViewMatrix() * glm::vec4(point, 1.0f)).z; };

		// Framing a 1 m crate, then Numpad 7: a 20 m tower beside it stays in front of the near plane, also wheeled in closely.
		EditorCamera camera;
		REQUIRE(camera.Focus(AABB(glm::vec3(-0.5f, 0.0f, -0.5f), glm::vec3(0.5f, 1.0f, 0.5f)), 1.5f));
		camera.SetAxisView(SceneViewAxis::Top);
		REQUIRE(camera.IsOrthographic());
		const glm::vec3 towerTop(3.0f, 20.0f, 0.0f);
		CHECK(depthOf(camera, towerTop) > camera.GetNear());
		camera.Dolly(30.0f);
		CHECK(camera.GetDistance() < 0.1f);
		CHECK(depthOf(camera, towerTop) > camera.GetNear());
		CHECK(camera.GetEyeDistance() == doctest::Approx(EditorCamera::c_MinOrthographicEyeDepth));
		// The sun's shadow, cast up to its default 80 m from the eye, still reaches the target.
		CHECK(camera.GetEyeDistance() < 80.0f);

		// Wheeled out to a view 5 km high with the default clip planes, the target stays between them: the ground and its grid
		// still show.
		EditorCamera top;
		top.SetAxisView(SceneViewAxis::Top);
		while (top.GetOrthographicHeight() < 5000.0f)
			top.Dolly(-1.0f);
		CHECK(top.GetDistance() > top.GetFar());
		const float targetDepth = depthOf(top, top.GetTarget());
		CHECK(targetDepth > top.GetNear());
		CHECK(targetDepth < top.GetFar());
		CHECK(targetDepth == doctest::Approx((top.GetNear() + top.GetFar()) * 0.5f));
		// Zooming changes the height only, never where the eye stands beyond those limits.
		const glm::vec3 eye = top.GetPosition();
		top.Dolly(-3.0f);
		CHECK(Near(top.GetPosition(), eye));

		// Perspective views keep the eye at the distance.
		EditorCamera perspective;
		perspective.Dolly(5.0f);
		CHECK(perspective.GetEyeDistance() == doctest::Approx(perspective.GetDistance()));
	}

	TEST_CASE("The orthographic eye stays in front of the framed bounds along every axis")
	{
		const AABB bounds(glm::vec3(-30.0f, -2.0f, -8.0f), glm::vec3(50.0f, 14.0f, 6.0f));
		for (SceneViewAxis axis : { SceneViewAxis::Top, SceneViewAxis::Bottom, SceneViewAxis::Front, SceneViewAxis::Back, SceneViewAxis::Right, SceneViewAxis::Left })
		{
			CAPTURE(SceneViewAxisToString(axis));
			for (bool fit : { true, false })
			{
				CAPTURE(fit);
				EditorCamera camera;
				camera.SetAxisView(axis);
				const bool framed = fit ? camera.FitBounds(bounds, 1.5f) : camera.Focus(bounds, 1.5f);
				REQUIRE(framed);
				const glm::mat4 view = camera.GetViewMatrix();
				const glm::mat4 viewProjection = camera.GetProjectionMatrix(1.5f) * view;
				for (int corner = 0; corner < 8; corner++)
				{
					const glm::vec3 point((corner & 1) ? bounds.Max.x : bounds.Min.x, (corner & 2) ? bounds.Max.y : bounds.Min.y,
						(corner & 4) ? bounds.Max.z : bounds.Min.z);
					// In front of the near plane, before the far plane, and inside the image.
					const float depth = -(view * glm::vec4(point, 1.0f)).z;
					CHECK(depth > camera.GetNear());
					CHECK(depth < camera.GetFar());
					const glm::vec4 clip = viewProjection * glm::vec4(point, 1.0f);
					CHECK(std::abs(clip.x / clip.w) <= 1.0f);
					CHECK(std::abs(clip.y / clip.w) <= 1.0f);
				}
				// The eye is not far beyond the content (cascades split by depth from the eye).
				CHECK(camera.GetEyeDistance() < glm::length(bounds.GetExtents()) * 2.0f + camera.GetDistance());
			}
		}
	}

	TEST_CASE("Projection, axis and lock round trip through JSON")
	{
		EditorCamera camera;
		camera.SetTarget(glm::vec3(1.0f, 2.0f, 3.0f));
		camera.SetAxisView(SceneViewAxis::Top);
		camera.SetRotationLocked(true);
		camera.SetOrthographicDepth(42.0f);
		const nlohmann::json json = camera.ToJson();
		CHECK(json["Projection"] == "orthographic");
		CHECK(json["Axis"] == "top");
		CHECK(json["Locked"] == true);
		EditorCamera restored;
		std::string error;
		REQUIRE_MESSAGE(restored.FromJson(json, &error), error);
		CHECK(restored == camera);

		// Documents from before the projection keys load as perspective free views.
		EditorCamera old;
		REQUIRE(old.FromJson({ { "Yaw", 30.0 }, { "Pitch", -20.0 }, { "Distance", 5.0 } }, &error));
		CHECK_FALSE(old.IsOrthographic());
		CHECK(old.GetAxis() == SceneViewAxis::Free);
		CHECK_FALSE(old.IsRotationLocked());

		// An axis view takes its axis's orientation.
		REQUIRE(old.FromJson({ { "Axis", "right" }, { "Yaw", 12.0 } }, &error));
		CHECK(Near(old.GetForward(), glm::vec3(-1.0f, 0.0f, 0.0f)));

		const nlohmann::json before = restored.ToJson();
		const nlohmann::json invalid[] = {
			{ { "Pitch", 90.0 }, { "Axis", "free" } }, // Straight down is the Top view's alone
			{ { "Pitch", 90.0 }, { "Axis", "front" }, { "Projection", "fisheye" } },
			{ { "Axis", "diagonal" } },
			{ { "Projection", 1 } },
			{ { "Locked", "yes" } },
			{ { "AxisMadeOrthographic", 0 } },
			{ { "OrthographicDepth", -1.0 } },
			{ { "Pitch", 91.0 }, { "Axis", "top" } }
		};
		for (const nlohmann::json& document : invalid)
		{
			CAPTURE(document.dump());
			error.clear();
			CHECK_FALSE(restored.FromJson(document, &error));
			CHECK_FALSE(error.empty());
			CHECK(restored.ToJson() == before);
		}
	}
}
