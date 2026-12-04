#include <doctest/doctest.h>

#include "Editor/EditorCamera.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Panels/ViewportPanel.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"

#include <Strata/Core/FileSystem.h>

#include <glm/glm.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <initializer_list>
#include <optional>
#include <string>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// The Scene view of an editor at 1920 x 1080 in a new project with a selected entity at the camera's target, the mouse on
	// the image away from the entity's gizmo.
	class SceneViews
	{
	public:
		SceneViews()
			: m_Editor(ImGuiHarness::Specification { ImVec2(1920.0f, 1080.0f), 1.0f })
		{
			m_Editor.Frames(1);
			const std::filesystem::path directory = CreateTemporaryDirectory("SceneViews") / "Views";
			m_Editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Views" }, { "template", "basic3d" } });
			m_Editor.Frames(2);
			const glm::vec3 target = GetCamera().GetTarget();
			m_EntityPosition = target;
			const nlohmann::json created = m_Editor.Run("entity.create", { { "name", "ViewsTarget" },
				{ "components", { { "Transform", { { "Translation", { target.x, target.y, target.z } } } } } } });
			m_Entity = created["id"];
			m_Editor.Run("selection.set", { { "entities", nlohmann::json::array({ m_Entity }) } });
			m_Panel = m_Editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
			REQUIRE(m_Panel);
			m_Editor.Frames(2);
			HoverImage();
		}

		HarnessEditor& GetEditor() { return m_Editor; }
		EditorContext& GetContext() { return m_Editor.Context(); }
		EditorCamera& GetCamera() { return m_Editor.Context().GetViewport().GetCamera(); }

		void HoverImage()
		{
			const ViewportImageArea& image = m_Panel->GetImageArea();
			m_Editor.Harness.MoveMouse(ImVec2(image.Min.x + image.Size.x * 0.3f, image.Min.y + image.Size.y * 0.7f));
			m_Editor.Frames(2);
		}

		// Presses and releases a key, with modifiers held around it.
		void Tap(ImGuiKey key, std::initializer_list<ImGuiKey> modifiers = {})
		{
			for (ImGuiKey modifier : modifiers)
				m_Editor.Harness.SetKey(modifier, true);
			m_Editor.Harness.SetKey(key, true);
			m_Editor.Frames(1);
			m_Editor.Harness.SetKey(key, false);
			for (ImGuiKey modifier : modifiers)
				m_Editor.Harness.SetKey(modifier, false);
			m_Editor.Frames(2);
		}

		const glm::vec3& GetEntityPosition() const { return m_EntityPosition; }

		std::string GetLabel() const
		{
			const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find("Viewport.Label.1");
			REQUIRE(label);
			return label->Text;
		}

	private:
		HarnessEditor m_Editor;
		ViewportPanel* m_Panel = nullptr;
		nlohmann::json m_Entity;
		glm::vec3 m_EntityPosition { 0.0f };
	};

	bool IsNear(float a, float b)
	{
		return std::abs(a - b) < 1e-3f;
	}

}

TEST_SUITE("Editor.UI.Views")
{
	TEST_CASE("The numpad turns the Scene view to the axes, steps its orbit and toggles its projection, as the label names it")
	{
		SceneViews views;
		EditorCamera& camera = views.GetCamera();
		CHECK(views.GetLabel() == "Perspective");

		// Numpad 7 looks down, orthographic (Auto Perspective); Ctrl+Numpad 7 up from below.
		views.Tap(ImGuiKey_Keypad7);
		CHECK(camera.GetAxis() == SceneViewAxis::Top);
		CHECK(camera.IsOrthographic());
		CHECK(views.GetLabel() == "Top \xC2\xB7 Orthographic");
		views.Tap(ImGuiKey_Keypad7, { ImGuiMod_Ctrl });
		CHECK(camera.GetAxis() == SceneViewAxis::Bottom);
		views.Tap(ImGuiKey_Keypad1);
		CHECK(camera.GetAxis() == SceneViewAxis::Front);
		CHECK(views.GetLabel() == "Front \xC2\xB7 Orthographic");
		views.Tap(ImGuiKey_Keypad1, { ImGuiMod_Ctrl });
		CHECK(camera.GetAxis() == SceneViewAxis::Back);
		views.Tap(ImGuiKey_Keypad3);
		CHECK(camera.GetAxis() == SceneViewAxis::Right);
		views.Tap(ImGuiKey_Keypad3, { ImGuiMod_Ctrl });
		CHECK(camera.GetAxis() == SceneViewAxis::Left);
		// Numpad 9 shows the other side.
		views.Tap(ImGuiKey_Keypad9);
		CHECK(camera.GetAxis() == SceneViewAxis::Right);

		// An orbit step leaves the axis and returns to perspective, 15 degrees on.
		const float yaw = camera.GetYaw();
		views.Tap(ImGuiKey_Keypad4);
		CHECK(camera.GetAxis() == SceneViewAxis::Free);
		CHECK_FALSE(camera.IsOrthographic());
		CHECK(IsNear(camera.GetYaw(), yaw + 15.0f));
		views.Tap(ImGuiKey_Keypad6);
		CHECK(IsNear(camera.GetYaw(), yaw));
		const float pitch = camera.GetPitch();
		views.Tap(ImGuiKey_Keypad8);
		CHECK(IsNear(camera.GetPitch(), pitch + 15.0f));
		views.Tap(ImGuiKey_Keypad2);
		CHECK(IsNear(camera.GetPitch(), pitch));
		CHECK(views.GetLabel() == "Perspective");

		// Numpad 5 toggles the projection, which an orbit step then keeps.
		views.Tap(ImGuiKey_Keypad5);
		CHECK(camera.IsOrthographic());
		CHECK(views.GetLabel() == "Orthographic");
		views.Tap(ImGuiKey_Keypad4);
		CHECK(camera.IsOrthographic());
		views.Tap(ImGuiKey_Keypad5);
		CHECK_FALSE(camera.IsOrthographic());

		// Numpad 0 is the game camera, as F8 is, and a view key returns to the editor camera.
		ViewportSettings& settings = views.GetContext().GetViewport().GetSettings();
		REQUIRE_FALSE(settings.PilotGameCamera);
		views.Tap(ImGuiKey_Keypad0);
		CHECK(settings.PilotGameCamera);
		views.Tap(ImGuiKey_Keypad7);
		CHECK_FALSE(settings.PilotGameCamera);
		CHECK(camera.GetAxis() == SceneViewAxis::Top);

		// Numpad . frames the selection, as F does.
		const glm::vec3 entity = views.GetEntityPosition();
		camera.SetTarget(entity + glm::vec3(50.0f, 0.0f, 0.0f));
		views.Tap(ImGuiKey_KeypadDecimal);
		CHECK(glm::length(camera.GetTarget() - entity) < 1.0f);
	}

	TEST_CASE("A numpad key while the mouse is over the Hierarchy turns no view, even when the Scene view had the keyboard")
	{
		SceneViews views;
		EditorCamera& camera = views.GetCamera();
		HarnessEditor& editor = views.GetEditor();
		// A click on the image gives the Scene view the keyboard focus.
		views.HoverImage();
		editor.Harness.SetMouseButton(ImGuiMouseButton_Middle, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Middle, false);
		editor.Frames(2);
		ImGuiWindow* hierarchy = editor.FindPanelWindow(EditorPanels::c_Hierarchy);
		REQUIRE(hierarchy);
		const ImVec2 inside(hierarchy->Pos.x + hierarchy->Size.x * 0.5f, hierarchy->Pos.y + hierarchy->Size.y * 0.6f);
		editor.Harness.MoveMouse(inside);
		editor.Frames(2);
		const float yaw = camera.GetYaw();
		views.Tap(ImGuiKey_Keypad7);
		views.Tap(ImGuiKey_Keypad4);
		views.Tap(ImGuiKey_Keypad5);
		CHECK(camera.GetAxis() == SceneViewAxis::Free);
		CHECK_FALSE(camera.IsOrthographic());
		CHECK(camera.GetYaw() == yaw);
		// Over the image the same key turns the view.
		views.HoverImage();
		views.Tap(ImGuiKey_Keypad7);
		CHECK(camera.GetAxis() == SceneViewAxis::Top);
	}

	TEST_CASE("The label's view menu turns the view without a numpad, and a click on the label neither picks nor clears")
	{
		SceneViews views;
		EditorCamera& camera = views.GetCamera();
		HarnessEditor& editor = views.GetEditor();
		EditorContext& context = views.GetContext();
		REQUIRE(context.GetSelection().size() == 1);

		// A click on the label opens the menu and keeps the selection (a click on empty image would clear it).
		REQUIRE(editor.Click("Viewport.Label.1"));
		editor.Frames(2);
		CHECK(context.GetSelection().size() == 1);
		REQUIRE(editor.Click("Viewport.ViewMenu.1.Right"));
		editor.Frames(2);
		CHECK(camera.GetAxis() == SceneViewAxis::Right);
		CHECK(camera.IsOrthographic());
		CHECK(context.GetSelection().size() == 1);
		CHECK(views.GetLabel() == "Right \xC2\xB7 Orthographic");

		REQUIRE(editor.Click("Viewport.Label.1"));
		REQUIRE(editor.Click("Viewport.ViewMenu.1.Perspective"));
		editor.Frames(2);
		CHECK_FALSE(camera.IsOrthographic());
		CHECK(camera.GetAxis() == SceneViewAxis::Right);
		CHECK(views.GetLabel() == "Right \xC2\xB7 Perspective");

		// Lock rotation: the label shows the lock.
		REQUIRE(editor.Click("Viewport.Label.1"));
		REQUIRE(editor.Click("Viewport.ViewMenu.1.Lock"));
		editor.Frames(2);
		CHECK(camera.IsRotationLocked());
		CHECK(views.GetLabel().find("Right") != std::string::npos);
		CHECK(views.GetLabel() != "Right \xC2\xB7 Perspective");

		// Frame Selection from the menu.
		const glm::vec3 entity = views.GetEntityPosition();
		camera.SetTarget(entity + glm::vec3(0.0f, 0.0f, 40.0f));
		REQUIRE(editor.Click("Viewport.Label.1"));
		REQUIRE(editor.Click("Viewport.ViewMenu.1.FrameSelection"));
		editor.Frames(2);
		CHECK(glm::length(camera.GetTarget() - entity) < 1.0f);
		CHECK(context.GetSelection().size() == 1);

		// The game camera from the menu.
		REQUIRE(editor.Click("Viewport.Label.1"));
		REQUIRE(editor.Click("Viewport.ViewMenu.1.GameCamera"));
		editor.Frames(2);
		CHECK(context.GetViewport().GetSettings().PilotGameCamera);
		// The menu's Game camera names the label.
		CHECK(views.GetLabel() == "Game camera");
		REQUIRE(editor.Click("Viewport.Label.1"));
		REQUIRE(editor.Click("Viewport.ViewMenu.1.GameCamera"));
		editor.Frames(2);
		CHECK_FALSE(context.GetViewport().GetSettings().PilotGameCamera);
		CHECK(context.GetSelection().size() == 1);
	}
}
