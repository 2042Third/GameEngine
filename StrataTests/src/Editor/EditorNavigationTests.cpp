#include <doctest/doctest.h>

#include "Editor/EditorCamera.h"
#include "Editor/EditorNavigation.h"
#include "Editor/EditorPreferences.h"
#include "TestHelpers.h"

#include <Strata/Core/SettingsRegistry.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <cmath>
#include <filesystem>
#include <limits>
#include <string>

using namespace Strata;

namespace
{

	// Pixel position of a world point in a viewport of the given size (origin top-left, +Y down).
	glm::vec2 Project(const EditorCamera& camera, const glm::vec3& point, const glm::vec2& viewport)
	{
		const glm::vec4 clip = camera.GetProjectionMatrix(viewport.x / viewport.y) * camera.GetViewMatrix() * glm::vec4(point, 1.0f);
		const glm::vec2 ndc = glm::vec2(clip) / clip.w;
		return glm::vec2((ndc.x * 0.5f + 0.5f) * viewport.x, (0.5f - ndc.y * 0.5f) * viewport.y);
	}

	// The point at the target's depth under a pixel (what panning keeps under the mouse).
	glm::vec3 Unproject(const EditorCamera& camera, const glm::vec2& pixel, const glm::vec2& viewport)
	{
		const glm::vec2 ndc(pixel.x / viewport.x * 2.0f - 1.0f, 1.0f - pixel.y / viewport.y * 2.0f);
		const float halfHeight = camera.GetOrthographicHeight() * 0.5f;
		return camera.GetTarget() + camera.GetRight() * (ndc.x * halfHeight * viewport.x / viewport.y) + camera.GetUp() * (ndc.y * halfHeight);
	}

	glm::vec2 ToNDC(const glm::vec2& pixel, const glm::vec2& viewport)
	{
		return glm::vec2(pixel.x / viewport.x * 2.0f - 1.0f, 1.0f - pixel.y / viewport.y * 2.0f);
	}

	bool NearPixel(const glm::vec2& a, const glm::vec2& b)
	{
		return glm::length(a - b) < 0.05f;
	}

	// A camera looking at a point off the origin from an angle, as people leave it.
	EditorCamera MakeCamera(CameraProjection projection)
	{
		EditorCamera camera;
		camera.SetTarget(glm::vec3(3.0f, 1.0f, -2.0f));
		camera.SetOrientation(35.0f, -25.0f);
		camera.SetDistance(12.0f);
		camera.SetProjection(projection);
		return camera;
	}

}

TEST_SUITE("Editor.Navigation")
{
	TEST_CASE("Zoom to Mouse Position keeps the point under the cursor in place, in perspective and orthographic views")
	{
		const glm::vec2 viewport(1280.0f, 720.0f);
		for (CameraProjection projection : { CameraProjection::Perspective, CameraProjection::Orthographic })
		{
			CAPTURE(CameraProjectionToString(projection));
			for (const glm::vec2 pixel : { glm::vec2(1100.0f, 150.0f), glm::vec2(90.0f, 600.0f), glm::vec2(640.0f, 360.0f) })
			{
				CAPTURE(pixel.x);
				CAPTURE(pixel.y);
				EditorCamera camera = MakeCamera(projection);
				const glm::vec3 point = Unproject(camera, pixel, viewport);
				REQUIRE(NearPixel(Project(camera, point, viewport), pixel));
				for (float steps : { 2.0f, -3.5f, 1.0f })
				{
					const float distance = camera.GetDistance();
					camera.DollyToward(steps, ToNDC(pixel, viewport), viewport.x / viewport.y);
					CHECK(camera.GetDistance() == doctest::Approx(distance * std::pow(EditorCamera::c_DollyPerStep, steps)).epsilon(1e-4));
					CHECK(NearPixel(Project(camera, point, viewport), pixel));
				}
			}
		}

		// At the center it is the plain dolly; at the distance limit nothing moves.
		EditorCamera centered = MakeCamera(CameraProjection::Perspective);
		EditorCamera plain = centered;
		centered.DollyToward(3.0f, glm::vec2(0.0f), 16.0f / 9.0f);
		plain.Dolly(3.0f);
		CHECK(glm::length(centered.GetTarget() - plain.GetTarget()) < 1e-4f);
		CHECK(centered.GetDistance() == doctest::Approx(plain.GetDistance()));
		EditorCamera limited = MakeCamera(CameraProjection::Perspective);
		limited.SetDistance(EditorCamera::c_MinDistance);
		const glm::vec3 target = limited.GetTarget();
		limited.DollyToward(5.0f, glm::vec2(0.8f, -0.6f), 16.0f / 9.0f);
		CHECK(glm::length(limited.GetTarget() - target) < 1e-5f);

		// Invalid input changes nothing.
		EditorCamera invalid = MakeCamera(CameraProjection::Perspective);
		const EditorCamera before = invalid;
		invalid.DollyToward(1.0f, glm::vec2(std::numeric_limits<float>::quiet_NaN(), 0.0f), 1.5f);
		invalid.DollyToward(1.0f, glm::vec2(0.5f), 0.0f);
		invalid.DollyToward(std::numeric_limits<float>::infinity(), glm::vec2(0.5f), 1.5f);
		CHECK(invalid == before);

		// Update takes the wheel toward ZoomPoint when it is given.
		EditorCamera updated = MakeCamera(CameraProjection::Perspective);
		const glm::vec3 point = Unproject(updated, glm::vec2(1100.0f, 150.0f), viewport);
		EditorCameraInput input;
		input.Scroll = 2.0f;
		input.ZoomPoint = ToNDC(glm::vec2(1100.0f, 150.0f), viewport);
		updated.Update(input, 1.0f / 60.0f, viewport);
		CHECK(NearPixel(Project(updated, point, viewport), glm::vec2(1100.0f, 150.0f)));
	}

	TEST_CASE("Orbit Around Selection turns around the pivot, which keeps its place in the view")
	{
		const glm::vec2 viewport(1280.0f, 720.0f);
		const glm::vec3 pivot(-4.0f, 0.5f, 6.0f);
		for (CameraProjection projection : { CameraProjection::Perspective, CameraProjection::Orthographic })
		{
			CAPTURE(CameraProjectionToString(projection));
			EditorCamera camera = MakeCamera(projection);
			const glm::vec2 pixel = Project(camera, pivot, viewport);
			const float eyeToPivot = glm::length(camera.GetPosition() - pivot);
			// Pitch far enough to reach the limit: the clamped turn still keeps the pivot in place.
			for (const glm::vec2 delta : { glm::vec2(40.0f, 0.0f), glm::vec2(-15.0f, 25.0f), glm::vec2(0.0f, -900.0f) })
			{
				const float yaw = camera.GetYaw();
				camera.OrbitAround(delta, pivot);
				CHECK(NearPixel(Project(camera, pivot, viewport), pixel));
				CHECK(glm::length(camera.GetPosition() - pivot) == doctest::Approx(eyeToPivot).epsilon(1e-4));
				if (delta.x != 0.0f)
					CHECK(camera.GetYaw() != doctest::Approx(yaw));
			}
			CHECK(camera.GetPitch() == doctest::Approx(EditorCamera::c_MaxPitch));
		}

		// Around the target it is the plain orbit; an axis view leaves its axis as an orbit does.
		EditorCamera around = MakeCamera(CameraProjection::Perspective);
		EditorCamera plain = around;
		around.OrbitAround(glm::vec2(30.0f, -10.0f), around.GetTarget());
		plain.Orbit(glm::vec2(30.0f, -10.0f));
		CHECK(glm::length(around.GetTarget() - plain.GetTarget()) < 1e-4f);
		CHECK(glm::length(around.GetPosition() - plain.GetPosition()) < 1e-4f);
		EditorCamera axis = MakeCamera(CameraProjection::Perspective);
		axis.SetAxisView(SceneViewAxis::Front, true);
		axis.OrbitAround(glm::vec2(10.0f, 0.0f), pivot);
		CHECK(axis.GetAxis() == SceneViewAxis::Free);
		CHECK_FALSE(axis.IsOrthographic());

		// Invalid pivots and deltas change nothing.
		EditorCamera invalid = MakeCamera(CameraProjection::Perspective);
		const EditorCamera before = invalid;
		invalid.OrbitAround(glm::vec2(10.0f, 0.0f), glm::vec3(std::numeric_limits<float>::infinity()));
		invalid.OrbitAround(glm::vec2(std::numeric_limits<float>::quiet_NaN(), 0.0f), pivot);
		CHECK(invalid == before);

		// Update turns around OrbitPivot when it is given.
		EditorCamera updated = MakeCamera(CameraProjection::Perspective);
		const glm::vec2 before2 = Project(updated, pivot, viewport);
		EditorCameraInput input;
		input.Orbit = true;
		input.MouseDelta = glm::vec2(25.0f, 12.0f);
		input.OrbitPivot = pivot;
		updated.Update(input, 1.0f / 60.0f, viewport);
		CHECK(NearPixel(Project(updated, pivot, viewport), before2));
	}

	TEST_CASE("Without Auto Perspective an axis view keeps the projection")
	{
		EditorCamera camera = MakeCamera(CameraProjection::Perspective);
		camera.SetAxisView(SceneViewAxis::Top, false);
		CHECK(camera.GetAxis() == SceneViewAxis::Top);
		CHECK_FALSE(camera.IsOrthographic());
		camera.Orbit(glm::vec2(10.0f, 10.0f));
		CHECK_FALSE(camera.IsOrthographic());
		camera.SetAxisView(SceneViewAxis::Right, true);
		CHECK(camera.IsOrthographic());
	}

	TEST_CASE("The navigation section is a user section with Blender's defaults, and round trips through the preferences file")
	{
		SettingsRegistry registry;
		EditorPreferences::RegisterSections(registry);
		registry.Freeze();
		const SettingsSection* section = registry.Find(EditorNavigation::c_SettingsSection);
		REQUIRE(section);
		CHECK(section->Scope == SettingsScope::User);
		CHECK(section->GetDefault() == nlohmann::json { { "ZoomToMousePosition", false }, { "OrbitAroundSelection", false }, { "AutoPerspective", true },
			{ "HoverHighlight", false }, { "NavigationGizmo", true }, { "EmulateNumpad", false } });

		const std::filesystem::path file = Tests::CreateTemporaryDirectory("NavigationPreferences") / "Strata" / "Preferences.json";
		// Every option away from its default (the hover tint and the numpad's emulation on, the navigation gizmo off).
		const EditorNavigation::Options chosen { true, true, false, true, false, true };
		{
			EditorPreferences preferences(registry, file);
			CHECK(EditorNavigation::GetOptions(preferences) == EditorNavigation::Options());
			REQUIRE(preferences.Set(EditorNavigation::c_SettingsSection,
				{ { "ZoomToMousePosition", true }, { "OrbitAroundSelection", true }, { "AutoPerspective", false },
					{ EditorNavigation::c_HoverHighlightField, true }, { EditorNavigation::c_NavigationGizmoField, false },
					{ EditorNavigation::c_EmulateNumpadField, true } }));
			CHECK(EditorNavigation::GetOptions(preferences) == chosen);
			// An invalid value changes nothing.
			std::string error;
			CHECK_FALSE(preferences.Set(EditorNavigation::c_SettingsSection,
				{ { "ZoomToMousePosition", "yes" }, { "OrbitAroundSelection", true }, { "AutoPerspective", false },
					{ EditorNavigation::c_HoverHighlightField, false } }, &error));
			CHECK_FALSE(error.empty());
			CHECK(EditorNavigation::GetOptions(preferences) == chosen);
		}
		{
			// The destructor wrote the file: a new editor reads the same options.
			const EditorPreferences preferences(registry, file);
			CHECK(EditorNavigation::GetOptions(preferences) == chosen);
		}
		{
			EditorPreferences preferences(registry, file);
			REQUIRE(preferences.Reset(EditorNavigation::c_SettingsSection));
			CHECK(EditorNavigation::GetOptions(preferences) == EditorNavigation::Options());
		}
		const EditorPreferences reset(registry, file);
		CHECK(EditorNavigation::GetOptions(reset) == EditorNavigation::Options());
	}
}
