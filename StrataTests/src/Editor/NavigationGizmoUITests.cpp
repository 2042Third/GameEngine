#include <doctest/doctest.h>

#include "Editor/EditorCamera.h"
#include "Editor/EditorNavigation.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/SceneView.h"
#include "Editor/ViewportKeys.h"
#include "Panels/ViewportNavigationGizmo.h"
#include "Panels/ViewportPanel.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"

#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <ImGuizmo.h>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <array>
#include <cmath>
#include <optional>
#include <string>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	std::optional<UI::ItemProbe::Item> FindProbe(uint32_t slot, std::string_view part = {})
	{
		const std::string key = part.empty() ? fmt::format("Viewport.NavGizmo.{}", slot) : fmt::format("Viewport.NavGizmo.{}.{}", slot, part);
		return UI::ItemProbe::Find(key);
	}

	ImVec2 GetCenter(uint32_t slot, std::string_view part = {})
	{
		const std::optional<UI::ItemProbe::Item> item = FindProbe(slot, part);
		REQUIRE_MESSAGE(item, part);
		return item->GetCenter();
	}

	// A left drag from `from` by `offset` in six steps.
	void Drag(HarnessEditor& editor, const ImVec2& from, const ImVec2& offset)
	{
		editor.Harness.MoveMouse(from);
		editor.Frames(2);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		for (int step = 1; step <= 6; step++)
		{
			const float t = static_cast<float>(step) / 6.0f;
			editor.Harness.MoveMouse(ImVec2(from.x + offset.x * t, from.y + offset.y * t));
			editor.Frames(1);
		}
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
	}

	void ClickAt(HarnessEditor& editor, const ImVec2& point)
	{
		editor.Harness.MoveMouse(point);
		editor.Frames(2);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
	}

	// A point of the ball that no disc covers.
	ImVec2 FindBareBall(uint32_t slot)
	{
		const std::optional<UI::ItemProbe::Item> ball = FindProbe(slot);
		REQUIRE(ball);
		const ImVec2 center = ball->GetCenter();
		const float radius = (ball->Max.x - ball->Min.x) * 0.5f;
		for (int ring = 1; ring <= 3; ring++)
		{
			for (int step = 0; step < 16; step++)
			{
				const float angle = static_cast<float>(step) * glm::two_pi<float>() / 16.0f;
				const float distance = radius * 0.25f * static_cast<float>(ring);
				const ImVec2 point(center.x + std::cos(angle) * distance, center.y + std::sin(angle) * distance);
				bool covered = false;
				for (const char* view : { "Top", "Bottom", "Front", "Back", "Right", "Left" })
				{
					const std::optional<UI::ItemProbe::Item> disc = FindProbe(slot, view);
					REQUIRE(disc);
					const float discRadius = (disc->Max.x - disc->Min.x) * 0.5f;
					const ImVec2 discCenter = disc->GetCenter();
					covered = covered || std::hypot(point.x - discCenter.x, point.y - discCenter.y) <= discRadius + 2.0f;
				}
				if (!covered)
					return point;
			}
		}
		FAIL("Every point of the ball is under a disc");
		return center;
	}

	void SetNavigation(HarnessEditor& editor, const nlohmann::json& value)
	{
		editor.Run("preferences.set", { { "section", EditorNavigation::c_SettingsSection }, { "value", value } });
		editor.Frames(2);
	}

}

TEST_SUITE("Editor.UI.Views.Navigation")
{
	TEST_CASE("A click on an axis disc of the navigation gizmo looks along it, from the disc's side, as Blender's does")
	{
		ViewportKeys keys;
		HarnessEditor& editor = keys.GetEditor();
		EditorCamera& camera = keys.GetCamera();
		REQUIRE(FindProbe(1));

		ClickAt(editor, GetCenter(1, "Top"));
		CHECK(camera.GetAxis() == SceneViewAxis::Top);
		// Auto Perspective, as the numpad's keys.
		CHECK(camera.IsOrthographic());
		// Looking down, the Top disc faces the viewer; the Front disc shows below the center (the Top view's screen up is -Z).
		CHECK(FindProbe(1, "Top")->Text == "1.000");
		CHECK(GetCenter(1, "Front").y > GetCenter(1).y);

		ClickAt(editor, GetCenter(1, "Front"));
		CHECK(camera.GetAxis() == SceneViewAxis::Front);
		ClickAt(editor, GetCenter(1, "Right"));
		CHECK(camera.GetAxis() == SceneViewAxis::Right);
		// The negative discs give the opposite views.
		ClickAt(editor, GetCenter(1, "Back"));
		CHECK(camera.GetAxis() == SceneViewAxis::Back);
		// No click on the gizmo picks or clears: the selection stays.
		CHECK(editor.Context().GetSelection().size() == 1);

		// Leaving the game's camera: a disc turns the editor camera and shows it.
		ViewportSettings& settings = editor.Context().GetViewport().GetSettings();
		settings.PilotGameCamera = true;
		editor.Frames(2);
		ClickAt(editor, GetCenter(1, "Top"));
		CHECK_FALSE(settings.PilotGameCamera);
		CHECK(camera.GetAxis() == SceneViewAxis::Top);
	}

	TEST_CASE("A drag of the ball orbits; the buttons zoom and pan while dragged and switch the projection and the game camera")
	{
		ViewportKeys keys;
		HarnessEditor& editor = keys.GetEditor();
		EditorCamera& camera = keys.GetCamera();
		const size_t selected = editor.Context().GetSelection().size();

		const float yaw = camera.GetYaw();
		const float pitch = camera.GetPitch();
		Drag(editor, FindBareBall(1), ImVec2(-60.0f, 25.0f));
		CHECK(camera.GetYaw() != doctest::Approx(yaw));
		CHECK(camera.GetPitch() != doctest::Approx(pitch));
		CHECK(camera.GetAxis() == SceneViewAxis::Free);
		// No box selection or pick came of it.
		CHECK(editor.Context().GetSelection().size() == selected);

		const float distance = camera.GetDistance();
		Drag(editor, GetCenter(1, "Zoom"), ImVec2(0.0f, 60.0f));
		CHECK(camera.GetDistance() != doctest::Approx(distance));

		const glm::vec3 target = camera.GetTarget();
		const float turnedYaw = camera.GetYaw();
		Drag(editor, GetCenter(1, "Pan"), ImVec2(50.0f, 20.0f));
		CHECK(glm::length(camera.GetTarget() - target) > 0.01f);
		CHECK(camera.GetYaw() == doctest::Approx(turnedYaw));

		const bool orthographic = camera.IsOrthographic();
		ClickAt(editor, GetCenter(1, "Projection"));
		CHECK(camera.IsOrthographic() != orthographic);
		CHECK(FindProbe(1, "Projection")->Text == (orthographic ? "off" : "on"));

		ViewportSettings& settings = editor.Context().GetViewport().GetSettings();
		REQUIRE_FALSE(settings.PilotGameCamera);
		ClickAt(editor, GetCenter(1, "Camera"));
		CHECK(settings.PilotGameCamera);
		CHECK(FindProbe(1, "Camera")->Text == "on");
		ClickAt(editor, GetCenter(1, "Camera"));
		CHECK_FALSE(settings.PilotGameCamera);
		CHECK(editor.Context().GetSelection().size() == selected);
	}

	TEST_CASE("In the quad view's locked views the gizmo is a pan button: its drag pans, never turning the view")
	{
		ViewportKeys keys;
		HarnessEditor& editor = keys.GetEditor();
		EditorViewport& viewport = editor.Context().GetViewport();
		editor.Run("viewport.setLayout", { { "layout", "quad" } });
		editor.Frames(3);
		const EditorCamera& locked = viewport.GetView(3).GetCamera();
		REQUIRE(locked.IsRotationLocked());

		CHECK_FALSE(FindProbe(3).has_value());
		CHECK_FALSE(FindProbe(3, "Top").has_value());
		CHECK_FALSE(FindProbe(3, "Zoom").has_value());
		const EditorCamera before = locked;
		Drag(editor, GetCenter(3, "Pan"), ImVec2(40.0f, -30.0f));
		CHECK(locked.GetAxis() == before.GetAxis());
		CHECK(locked.GetYaw() == before.GetYaw());
		CHECK(locked.GetPitch() == before.GetPitch());
		const glm::vec3 moved = locked.GetTarget() - before.GetTarget();
		CHECK(glm::length(moved) > 0.01f);
		CHECK(std::abs(glm::dot(moved, locked.GetForward())) < 1e-3f);

		// The perspective view keeps its ball, and the views' gizmos are their own.
		REQUIRE(FindProbe(1));
		const SceneViewAxis axis = viewport.GetView(1).GetCamera().GetAxis();
		ClickAt(editor, GetCenter(2, "Pan"));
		CHECK(viewport.GetView(1).GetCamera().GetAxis() == axis);
	}

	TEST_CASE("The navigation gizmo takes the mouse in its corner before the transform gizmo, whose handles there are inert")
	{
		ViewportKeys keys;
		HarnessEditor& editor = keys.GetEditor();
		EditorContext& context = editor.Context();
		EditorCamera& camera = keys.GetCamera();
		context.GetViewport().GetToolSettings().Gizmo = GizmoOperation::Translate;
		const ViewportImageArea image = keys.GetPanel().GetImageArea();
		const std::optional<UI::ItemProbe::Item> ball = FindProbe(1);
		REQUIRE(ball);
		const ImVec2 ballCenter = ball->GetCenter();
		const float ballRadius = (ball->Max.x - ball->Min.x) * 0.5f;

		// The selected entity where the ball is: its gizmo's handles reach across the ball.
		const glm::mat4 viewProjection = camera.GetProjectionMatrix(image.Size.x / image.Size.y) * camera.GetViewMatrix();
		const glm::vec4 targetClip = viewProjection * glm::vec4(camera.GetTarget(), 1.0f);
		const glm::vec2 ndc((ballCenter.x - image.Min.x) / image.Size.x * 2.0f - 1.0f, 1.0f - (ballCenter.y - image.Min.y) / image.Size.y * 2.0f);
		const glm::vec4 world = glm::inverse(viewProjection) * glm::vec4(ndc, targetClip.z / targetClip.w, 1.0f);
		const glm::vec3 position = glm::vec3(world) / world.w;
		editor.Run("component.set", { { "entity", keys.GetEntity() }, { "component", "Transform" },
			{ "values", { { "Translation", { position.x, position.y, position.z } } } } });
		editor.Frames(2);
		const std::optional<UUID> id = UUIDFromJson(keys.GetEntity());
		REQUIRE(id);
		Entity entity = context.GetActiveScene()->GetEntityByUUID(*id);
		REQUIRE(entity);

		// Without the navigation gizmo, find a point of the ball (inside its edge) over a handle of the transform gizmo.
		SetNavigation(editor, { { EditorNavigation::c_NavigationGizmoField, false } });
		REQUIRE_FALSE(FindProbe(1).has_value());
		std::optional<ImVec2> handle;
		for (int y = -36; y <= 36 && !handle; y += 4)
		{
			for (int x = -36; x <= 36 && !handle; x += 4)
			{
				const ImVec2 point(ballCenter.x + static_cast<float>(x), ballCenter.y + static_cast<float>(y));
				if (std::hypot(static_cast<float>(x), static_cast<float>(y)) > ballRadius * 0.85f)
					continue;
				editor.Harness.MoveMouse(point);
				editor.Frames(2);
				if (ImGuizmo::IsOver())
					handle = point;
			}
		}
		REQUIRE(handle);

		// With it, a drag from there turns the view and moves nothing.
		SetNavigation(editor, { { EditorNavigation::c_NavigationGizmoField, true } });
		REQUIRE(FindProbe(1));
		const glm::vec3 before = entity.GetComponent<TransformComponent>().Translation;
		const EditorCamera untouched = camera;
		Drag(editor, *handle, ImVec2(-40.0f, 30.0f));
		CHECK(entity.GetComponent<TransformComponent>().Translation == before);
		CHECK(camera.GetViewMatrix() != untouched.GetViewMatrix());

		// And without it the same drag from the same view moves the entity: the handle was there.
		camera = untouched;
		SetNavigation(editor, { { EditorNavigation::c_NavigationGizmoField, false } });
		Drag(editor, *handle, ImVec2(-40.0f, 30.0f));
		CHECK(entity.GetComponent<TransformComponent>().Translation != before);
	}

	TEST_CASE("Emulate Numpad turns the view with the top row's digits; off by default, the digits turn nothing")
	{
		ViewportKeys keys;
		HarnessEditor& editor = keys.GetEditor();
		EditorCamera& camera = keys.GetCamera();
		REQUIRE(camera.GetAxis() == SceneViewAxis::Free);
		keys.Tap(ImGuiKey_1);
		keys.Tap(ImGuiKey_7);
		CHECK(camera.GetAxis() == SceneViewAxis::Free);

		SetNavigation(editor, { { EditorNavigation::c_EmulateNumpadField, true } });
		keys.Hover();
		keys.Tap(ImGuiKey_1);
		CHECK(camera.GetAxis() == SceneViewAxis::Front);
		keys.Tap(ImGuiKey_7);
		CHECK(camera.GetAxis() == SceneViewAxis::Top);
		keys.Tap(ImGuiKey_3, { ImGuiMod_Ctrl });
		CHECK(camera.GetAxis() == SceneViewAxis::Left);
		const bool orthographic = camera.IsOrthographic();
		keys.Tap(ImGuiKey_5);
		CHECK(camera.IsOrthographic() != orthographic);
		// The numpad itself still works.
		keys.Tap(ImGuiKey_Keypad1);
		CHECK(camera.GetAxis() == SceneViewAxis::Front);

		// Only over the Scene view: a digit typed elsewhere turns nothing.
		const ImGuiWindow* hierarchy = editor.FindPanelWindow(EditorPanels::c_Hierarchy);
		REQUIRE(hierarchy);
		editor.Harness.MoveMouse(ImVec2(hierarchy->Pos.x + hierarchy->Size.x * 0.5f, hierarchy->Pos.y + hierarchy->Size.y * 0.5f));
		editor.Frames(2);
		editor.Harness.SetKey(ImGuiKey_7, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_7, false);
		editor.Frames(2);
		CHECK(camera.GetAxis() == SceneViewAxis::Front);
	}

	TEST_CASE("Turned off in the preferences, the gizmo neither shows nor takes the mouse")
	{
		ViewportKeys keys;
		HarnessEditor& editor = keys.GetEditor();
		const ImVec2 top = GetCenter(1, "Top");
		SetNavigation(editor, { { EditorNavigation::c_NavigationGizmoField, false } });
		CHECK_FALSE(FindProbe(1).has_value());
		ClickAt(editor, top);
		CHECK(keys.GetCamera().GetAxis() == SceneViewAxis::Free);
	}
}

TEST_SUITE("Editor.Navigation")
{
	TEST_CASE("The navigation gizmo's layout: the ball at the image's top right, discs by depth, a pan button alone in a locked view")
	{
		ViewportImageArea image;
		image.Min = glm::vec2(100.0f, 50.0f);
		image.Size = glm::vec2(800.0f, 600.0f);
		const std::optional<NavigationGizmoLayout> layout = NavigationGizmoLayout::Compute(image, 16.0f, false);
		REQUIRE(layout);
		CHECK(layout->Ball);
		CHECK(layout->Center.x + layout->Radius < image.Min.x + image.Size.x);
		CHECK(layout->Center.y - layout->Radius > image.Min.y);
		CHECK(layout->Center.x > image.Min.x + image.Size.x * 0.8f);
		for (const std::optional<glm::vec2>& button : layout->Buttons)
		{
			REQUIRE(button);
			CHECK(button->y > layout->Center.y + layout->Radius);
		}

		// Looking along -Z (the Front view): +Z faces the viewer at the center, +X to the right, +Y up the screen.
		const glm::mat4 front = glm::lookAt(glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		const std::array<NavigationGizmoLayout::Disc, 6> discs = layout->GetDiscs(front);
		CHECK(discs.back().Axis == 2);
		CHECK(discs.back().Sign == 1.0f);
		CHECK(discs.front().Axis == 2);
		CHECK(discs.front().Sign == -1.0f);
		for (const NavigationGizmoLayout::Disc& disc : discs)
		{
			if (disc.Axis == 0 && disc.Sign > 0.0f)
				CHECK(disc.Position.x > layout->Center.x + layout->Radius * 0.5f);
			if (disc.Axis == 1 && disc.Sign > 0.0f)
				CHECK(disc.Position.y < layout->Center.y - layout->Radius * 0.5f);
		}
		// The nearest disc wins where two overlap: +Z over -Z at the center.
		const NavigationGizmoLayout::Hit hit = layout->Find(layout->Center, discs);
		REQUIRE(hit.Disc);
		CHECK(discs[*hit.Disc].Sign == 1.0f);
		CHECK(GetNavigationDiscView(discs[*hit.Disc].Axis, discs[*hit.Disc].Sign) == SceneViewAxis::Front);
		CHECK(GetNavigationDiscView(1, 1.0f) == SceneViewAxis::Top);
		CHECK(GetNavigationDiscView(1, -1.0f) == SceneViewAxis::Bottom);
		CHECK(GetNavigationDiscView(0, -1.0f) == SceneViewAxis::Left);

		// A locked view: only the pan button, in the corner.
		const std::optional<NavigationGizmoLayout> locked = NavigationGizmoLayout::Compute(image, 16.0f, true);
		REQUIRE(locked);
		CHECK_FALSE(locked->Ball);
		CHECK(locked->Buttons[static_cast<size_t>(NavigationButton::Pan)].has_value());
		CHECK_FALSE(locked->Buttons[static_cast<size_t>(NavigationButton::Zoom)].has_value());
		CHECK_FALSE(locked->Find(locked->Center, locked->GetDiscs(front)).Disc.has_value());

		// A tiny view keeps its picture.
		image.Size = glm::vec2(200.0f, 120.0f);
		CHECK_FALSE(NavigationGizmoLayout::Compute(image, 16.0f, false).has_value());
	}
}
