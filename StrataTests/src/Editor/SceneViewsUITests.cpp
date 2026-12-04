#include <doctest/doctest.h>

#include "Editor/CommandJournal.h"
#include "Editor/EditorCamera.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/SceneView.h"
#include "Editor/SceneViewActions.h"
#include "Editor/ViewportRenderer.h"
#include "Panels/ViewportModalTool.h"
#include "Panels/ViewportPanel.h"
#include "Panels/ViewportResizeTool.h"
#include "Panels/ViewportTool.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Input/Input.h>
#include <Strata/Math/Math.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <filesystem>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <vector>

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
		ViewportPanel& GetPanel() { return *m_Panel; }
		EditorViewport& GetViewport() { return m_Editor.Context().GetViewport(); }

		// The middle of view `slot`'s image.
		ImVec2 GetCenter(uint32_t slot) const
		{
			const ViewportImageArea& image = m_Panel->GetImageArea(slot);
			return ImVec2(image.Min.x + image.Size.x * 0.5f, image.Min.y + image.Size.y * 0.5f);
		}

		void Hover(uint32_t slot)
		{
			m_Editor.Harness.MoveMouse(GetCenter(slot));
			m_Editor.Frames(2);
		}

		void SetLayout(const nlohmann::json& parameters)
		{
			m_Editor.Run("viewport.setLayout", parameters);
			m_Editor.Frames(2);
		}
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

		// A drag from `start` by `offset` in six steps with `button`, `modifier` held around it (ImGuiKey_None: none).
		void Drag(ImVec2 start, ImVec2 offset, ImGuiMouseButton button, ImGuiKey modifier = ImGuiKey_None, const std::function<void()>& eachStep = {})
		{
			m_Editor.Harness.MoveMouse(start);
			if (modifier != ImGuiKey_None)
				m_Editor.Harness.SetKey(modifier, true);
			m_Editor.Frames(1);
			m_Editor.Harness.SetMouseButton(button, true);
			m_Editor.Frames(1);
			for (int step = 1; step <= 6; step++)
			{
				const float t = static_cast<float>(step) / 6.0f;
				m_Editor.Harness.MoveMouse(ImVec2(start.x + offset.x * t, start.y + offset.y * t));
				m_Editor.Frames(1);
				if (eachStep)
					eachStep();
			}
			m_Editor.Harness.SetMouseButton(button, false);
			if (modifier != ImGuiKey_None)
				m_Editor.Harness.SetKey(modifier, false);
			m_Editor.Frames(2);
		}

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

	bool HasProbe(const char* key)
	{
		return UI::ItemProbe::Find(key).has_value();
	}

	// View `slot`'s tool of type T (each view has its own set).
	template<typename T>
	T* FindTool(ViewportPanel& panel, uint32_t slot)
	{
		for (const Scope<ViewportTool>& tool : panel.GetTools(slot))
		{
			if (T* found = dynamic_cast<T*>(tool.get()))
				return found;
		}
		return nullptr;
	}

	// A tool that records what its view gave it in the last frame.
	class RecordingTool : public ViewportTool
	{
	public:
		struct Seen
		{
			bool Hovered = false;
			bool GizmoEnabled = false;
		};

		explicit RecordingTool(std::shared_ptr<Seen> seen)
			: m_Seen(std::move(seen))
		{
		}

		ViewportToolInput HandleInput(const ViewportToolContext& context) override
		{
			m_Seen->Hovered = context.Hovered;
			m_Seen->GizmoEnabled = context.GizmoEnabled;
			return {};
		}

		bool IsActive() const override { return false; }
		void Reset(EditorContext&) override {}
	private:
		std::shared_ptr<Seen> m_Seen;
	};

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

	TEST_CASE("Ctrl+Alt+Q shows four views and back, and the layout chip chooses a layout through viewport.setLayout")
	{
		SceneViews views;
		HarnessEditor& editor = views.GetEditor();
		EditorViewport& viewport = views.GetViewport();
		CHECK(HasProbe("Viewport.Image"));
		CHECK_FALSE(HasProbe("Viewport.Image.2"));

		views.Tap(ImGuiKey_Q, { ImGuiMod_Ctrl, ImGuiMod_Alt });
		CHECK(viewport.GetLayout() == SceneLayout::Quad);
		for (const char* probe : { "Viewport.Image", "Viewport.Image.2", "Viewport.Image.3", "Viewport.Image.4" })
		{
			CAPTURE(probe);
			CHECK(HasProbe(probe));
		}
		// Blender's quad: Top upper left, the perspective view upper right, Front lower left, Right lower right.
		const ViewportImageArea& first = views.GetPanel().GetImageArea(1);
		const ViewportImageArea& top = views.GetPanel().GetImageArea(2);
		const ViewportImageArea& front = views.GetPanel().GetImageArea(3);
		CHECK(top.Min.x < first.Min.x);
		CHECK(top.Min.y == first.Min.y);
		CHECK(front.Min.y > top.Min.y + top.Size.y);
		CHECK(viewport.GetView(2).GetCamera().GetAxis() == SceneViewAxis::Top);
		CHECK(viewport.GetView(4).GetCamera().GetAxis() == SceneViewAxis::Right);
		CHECK(viewport.GetView(4).GetCamera().IsRotationLocked());
		// The key ran the command as the person's.
		const auto& entries = views.GetContext().GetJournal().GetEntries();
		REQUIRE_FALSE(entries.empty());
		CHECK(entries.back().Command == "viewport.setLayout");
		CHECK(entries.back().Source == CommandSource::UI);

		views.HoverImage();
		views.Tap(ImGuiKey_Q, { ImGuiMod_Ctrl, ImGuiMod_Alt });
		CHECK(viewport.GetLayout() == SceneLayout::Single);
		CHECK(HasProbe("Viewport.Image"));
		CHECK_FALSE(HasProbe("Viewport.Image.2"));
		CHECK(views.GetPanel().GetImageArea(2).Size == glm::vec2(0.0f));

		// The chip's menu.
		REQUIRE(editor.Click("Viewport.Layout"));
		REQUIRE(editor.Click("Viewport.Layout.sideBySide"));
		editor.Frames(2);
		CHECK(viewport.GetLayout() == SceneLayout::SideBySide);
		CHECK(HasProbe("Viewport.Image.2"));
		CHECK_FALSE(HasProbe("Viewport.Image.3"));
		CHECK(entries.back().Command == "viewport.setLayout");
		// Quad, entered from Side by Side, returns there.
		views.Hover(1);
		views.Tap(ImGuiKey_Q, { ImGuiMod_Ctrl, ImGuiMod_Alt });
		CHECK(viewport.GetLayout() == SceneLayout::Quad);
		views.Hover(1);
		views.Tap(ImGuiKey_Q, { ImGuiMod_Ctrl, ImGuiMod_Alt });
		CHECK(viewport.GetLayout() == SceneLayout::SideBySide);
	}

	TEST_CASE("Ctrl+Space shows the view under the mouse alone and the next press returns to the layout")
	{
		SceneViews views;
		EditorViewport& viewport = views.GetViewport();
		views.SetLayout({ { "layout", "quad" } });
		const glm::vec2 quarter = views.GetPanel().GetImageArea(3).Size;

		views.Hover(3);
		views.Tap(ImGuiKey_Space, { ImGuiMod_Ctrl });
		CHECK(viewport.GetShownViews() == SceneViewSlots { 3 });
		CHECK(viewport.GetMaximizedFrom() == SceneLayout::Quad);
		CHECK(viewport.GetActiveViewSlot() == 3);
		CHECK(HasProbe("Viewport.Image.3"));
		CHECK_FALSE(HasProbe("Viewport.Image"));
		CHECK_FALSE(HasProbe("Viewport.Image.2"));
		CHECK(views.GetPanel().GetImageArea(3).Size.x > quarter.x * 1.9f);

		views.Hover(3);
		views.Tap(ImGuiKey_Space, { ImGuiMod_Ctrl });
		CHECK(viewport.GetLayout() == SceneLayout::Quad);
		CHECK_FALSE(viewport.GetMaximizedFrom());
		CHECK(HasProbe("Viewport.Image.2"));
		CHECK(views.GetPanel().GetImageArea(3).Size == quarter);
	}

	TEST_CASE("Keys go to the view under the mouse, a click makes a view the active one, and the chips show the active view's settings")
	{
		SceneViews views;
		HarnessEditor& editor = views.GetEditor();
		EditorViewport& viewport = views.GetViewport();
		views.SetLayout({ { "layout", "sideBySide" } });
		const EditorCamera first = viewport.GetView(1).GetCamera();

		views.Hover(2);
		views.Tap(ImGuiKey_Keypad1);
		CHECK(viewport.GetView(2).GetCamera().GetAxis() == SceneViewAxis::Front);
		CHECK(viewport.GetView(1).GetCamera() == first);
		views.Hover(1);
		views.Tap(ImGuiKey_Keypad7);
		CHECK(viewport.GetView(1).GetCamera().GetAxis() == SceneViewAxis::Top);
		CHECK(viewport.GetView(2).GetCamera().GetAxis() == SceneViewAxis::Front);
		CHECK(viewport.GetActiveViewSlot() == 1); // Hovering leaves the active view

		// A click in view 2 makes it the active one: the toolbar's chips change its settings.
		const ViewportImageArea& secondImage = views.GetPanel().GetImageArea(2);
		editor.ClickAt(ImVec2(secondImage.Min.x + secondImage.Size.x * 0.8f, secondImage.Min.y + secondImage.Size.y * 0.8f));
		CHECK(viewport.GetActiveViewSlot() == 2);
		REQUIRE(editor.Click("Viewport.Grid"));
		editor.Frames(2);
		CHECK_FALSE(viewport.GetView(2).GetSettings().ShowGrid);
		CHECK(viewport.GetView(1).GetSettings().ShowGrid);
		// Without a view under the mouse (over the panel's toolbar), the keys go to the active view while the panel has the focus.
		const std::optional<UI::ItemProbe::Item> chip = UI::ItemProbe::Find("Viewport.Grid");
		REQUIRE(chip);
		editor.Layer->GetPanels().Focus(EditorPanels::c_Viewport);
		editor.Harness.MoveMouse(chip->GetCenter());
		editor.Frames(2);
		views.Tap(ImGuiKey_Keypad3);
		CHECK(viewport.GetView(2).GetCamera().GetAxis() == SceneViewAxis::Right);
		CHECK(viewport.GetView(1).GetCamera().GetAxis() == SceneViewAxis::Top);
	}

	TEST_CASE("A camera drag that leaves its view stays with it, and only the hovered view's gizmo takes the mouse")
	{
		SceneViews views;
		HarnessEditor& editor = views.GetEditor();
		EditorViewport& viewport = views.GetViewport();
		views.SetLayout({ { "layout", "sideBySide" } });
		auto firstSeen = std::make_shared<RecordingTool::Seen>();
		auto secondSeen = std::make_shared<RecordingTool::Seen>();
		views.GetPanel().GetTools(1).push_back(CreateScope<RecordingTool>(firstSeen));
		views.GetPanel().GetTools(2).push_back(CreateScope<RecordingTool>(secondSeen));

		views.Hover(2);
		CHECK(secondSeen->Hovered);
		CHECK(secondSeen->GizmoEnabled);
		CHECK_FALSE(firstSeen->Hovered);
		CHECK_FALSE(firstSeen->GizmoEnabled); // A handle of view 1 reaching over the edge is never grabbed from view 2

		// A middle drag (pan) from view 1 into view 2 and beyond moves only view 1's camera.
		const EditorCamera second = viewport.GetView(2).GetCamera();
		const glm::vec3 target = viewport.GetView(1).GetCamera().GetTarget();
		const ImVec2 start = views.GetCenter(1);
		const ImVec2 end = views.GetCenter(2);
		editor.Harness.MoveMouse(start);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Middle, true);
		editor.Frames(1);
		for (int step = 1; step <= 8; step++)
		{
			const float t = static_cast<float>(step) / 8.0f;
			editor.Harness.MoveMouse(ImVec2(start.x + (end.x - start.x) * t, start.y + (end.y - start.y) * t));
			editor.Frames(1);
			// While view 1's drag runs, no view's gizmo takes the mouse, view 2's neither.
			CHECK_FALSE(secondSeen->GizmoEnabled);
		}
		editor.Harness.SetMouseButton(ImGuiMouseButton_Middle, false);
		editor.Frames(2);
		CHECK(glm::length(viewport.GetView(1).GetCamera().GetTarget() - target) > 0.01f);
		CHECK(viewport.GetView(2).GetCamera() == second);
	}

	TEST_CASE("The splitter moves the split, every view keeping at least 8 text heights")
	{
		SceneViews views;
		HarnessEditor& editor = views.GetEditor();
		EditorViewport& viewport = views.GetViewport();
		views.SetLayout({ { "layout", "quad" } });
		const std::optional<UI::ItemProbe::Item> column = UI::ItemProbe::Find("Viewport.Splitter.Column");
		const std::optional<UI::ItemProbe::Item> row = UI::ItemProbe::Find("Viewport.Splitter.Row");
		REQUIRE(column);
		REQUIRE(row);

		// Dragged far past the right edge: view 1 (upper right) keeps its minimum.
		const ImVec2 grab((column->Min.x + column->Max.x) * 0.5f, (column->Min.y + column->Max.y) * 0.25f);
		editor.Harness.MoveMouse(grab);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		editor.Harness.MoveMouse(ImVec2(5000.0f, grab.y));
		editor.Frames(2);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		const float minimum = ViewportPanel::c_MinSubViewInFontSizes * ImGui::GetFontSize();
		CHECK(viewport.GetSplit().x > 0.6f);
		CHECK(views.GetPanel().GetImageArea(1).Size.x >= minimum);
		CHECK(views.GetPanel().GetImageArea(4).Size.x >= minimum);

		// The row, dragged up past the top: the upper views keep theirs.
		const std::optional<UI::ItemProbe::Item> moved = UI::ItemProbe::Find("Viewport.Splitter.Row");
		REQUIRE(moved);
		const ImVec2 rowGrab((moved->Min.x + moved->Max.x) * 0.25f, (moved->Min.y + moved->Max.y) * 0.5f);
		editor.Harness.MoveMouse(rowGrab);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		editor.Harness.MoveMouse(ImVec2(rowGrab.x, -5000.0f));
		editor.Frames(2);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK(viewport.GetSplit().y < 0.4f);
		CHECK(views.GetPanel().GetImageArea(2).Size.y >= minimum);
		CHECK(views.GetPanel().GetImageArea(1).Size.y >= minimum);
		// Neither drag picked or cleared anything.
		CHECK(views.GetContext().GetSelection().size() == 1);
	}

	TEST_CASE("The canvas mode shows view 1 alone and keeps the layout")
	{
		SceneViews views;
		EditorViewport& viewport = views.GetViewport();
		views.SetLayout({ { "layout", "quad" }, { "activeView", 3 } });
		viewport.GetView(1).GetSettings().CanvasMode = true;
		views.GetEditor().Frames(2);
		CHECK(HasProbe("Viewport.Image"));
		CHECK_FALSE(HasProbe("Viewport.Image.2"));
		CHECK(viewport.GetActiveViewSlot() == 1);
		CHECK(viewport.GetLayout() == SceneLayout::Quad);
		// Ctrl+Alt+Q leaves the layout alone meanwhile.
		views.HoverImage();
		views.Tap(ImGuiKey_Q, { ImGuiMod_Ctrl, ImGuiMod_Alt });
		CHECK(viewport.GetLayout() == SceneLayout::Quad);
		viewport.GetView(1).GetSettings().CanvasMode = false;
		views.GetEditor().Frames(2);
		CHECK(HasProbe("Viewport.Image.4"));
	}

	TEST_CASE("The navigation preferences: the wheel zooms to the mouse, orbits turn around the selection, axis keys keep perspective")
	{
		SceneViews views;
		HarnessEditor& editor = views.GetEditor();
		EditorCamera& camera = views.GetCamera();
		const ViewportImageArea image = views.GetPanel().GetImageArea(1);
		const ImVec2 corner(image.Min.x + image.Size.x * 0.9f, image.Min.y + image.Size.y * 0.15f);
		const auto wheel = [&]()
		{
			editor.Harness.MoveMouse(corner);
			editor.Frames(2);
			editor.Harness.ScrollMouse(2.0f);
			editor.Frames(2);
		};

		// The defaults (Blender's): the wheel dollies toward the target, which stays.
		glm::vec3 target = camera.GetTarget();
		wheel();
		CHECK(glm::length(camera.GetTarget() - target) < 1e-4f);

		editor.Run("preferences.set", { { "section", "Editor.Navigation" },
			{ "value", { { "ZoomToMousePosition", true }, { "OrbitAroundSelection", true }, { "AutoPerspective", false } } } });
		editor.Frames(1);
		// Toward the point under the cursor: up and to the right of the view's center.
		target = camera.GetTarget();
		const float distance = camera.GetDistance();
		wheel();
		CHECK(camera.GetDistance() < distance);
		CHECK(glm::dot(camera.GetTarget() - target, camera.GetRight()) > 0.01f);
		CHECK(glm::dot(camera.GetTarget() - target, camera.GetUp()) > 0.01f);

		// An orbit drag (Alt + left) turns around the selected entity, which keeps its place in the view.
		editor.Run("camera.set", { { "target", { 2.0, 0.5, -3.0 } } });
		editor.Frames(1);
		const auto project = [&](const glm::vec3& point)
		{
			const glm::vec4 clip = camera.GetProjectionMatrix(image.Size.x / image.Size.y) * camera.GetViewMatrix() * glm::vec4(point, 1.0f);
			return glm::vec2(clip) / clip.w;
		};
		const glm::vec2 entity = project(views.GetEntityPosition());
		const float yaw = camera.GetYaw();
		const ImVec2 start = views.GetCenter(1);
		editor.Harness.MoveMouse(start);
		editor.Harness.SetKey(ImGuiMod_Alt, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		for (int step = 1; step <= 6; step++)
		{
			editor.Harness.MoveMouse(ImVec2(start.x + 12.0f * static_cast<float>(step), start.y + 4.0f * static_cast<float>(step)));
			editor.Frames(1);
		}
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Harness.SetKey(ImGuiMod_Alt, false);
		editor.Frames(2);
		CHECK(camera.GetYaw() != doctest::Approx(yaw));
		CHECK(glm::length(project(views.GetEntityPosition()) - entity) < 1e-3f);

		// Without Auto Perspective the Top view stays in perspective.
		views.Hover(1);
		views.Tap(ImGuiKey_Keypad7);
		CHECK(camera.GetAxis() == SceneViewAxis::Top);
		CHECK_FALSE(camera.IsOrthographic());
	}

	TEST_CASE("The quality chip names the GPU memory the active view's quality holds at its size")
	{
		SceneViews views;
		HarnessEditor& editor = views.GetEditor();
		EditorViewport& viewport = views.GetViewport();
		const auto expected = [&](RendererQualityPreset preset)
		{
			const glm::uvec2 size = viewport.GetActiveView().GetSize();
			const double mebibytes = static_cast<double>(GetQualityMemoryBytes(RendererQuality::GetPreset(preset), size)) / (1024.0 * 1024.0);
			return fmt::format("At {} this view holds about {:.0f} MiB", RendererQuality::PresetToString(preset), mebibytes);
		};
		editor.Run("viewport.setSettings", { { "quality", "medium" } });
		editor.Frames(2);
		CHECK(views.GetPanel().GetQualityTooltip().find(expected(RendererQualityPreset::Medium)) != std::string::npos);
		editor.Run("viewport.setSettings", { { "quality", "high" } });
		editor.Frames(2);
		CHECK(views.GetPanel().GetQualityTooltip().find(expected(RendererQualityPreset::High)) != std::string::npos);
		// Another view of another size: its own memory.
		views.SetLayout({ { "layout", "quad" }, { "activeView", 2 } });
		CHECK(viewport.GetActiveViewSlot() == 2);
		CHECK(views.GetPanel().GetQualityTooltip().find(expected(RendererQualityPreset::Medium)) != std::string::npos);
	}

	TEST_CASE("Numpad keys over a locked view zoom and pan it, and turn the first view that is not locked, as Blender's quad view does")
	{
		SceneViews views;
		EditorViewport& viewport = views.GetViewport();
		views.SetLayout({ { "layout", "quad" } });
		const EditorCamera front = viewport.GetView(3).GetCamera();
		REQUIRE(front.IsRotationLocked());
		REQUIRE(front.GetAxis() == SceneViewAxis::Front);
		const float firstYaw = viewport.GetView(1).GetCamera().GetYaw();

		// Numpad 4 over the locked Front view orbits view 1 (the perspective one), never the Front view.
		views.Hover(3);
		views.Tap(ImGuiKey_Keypad4);
		CHECK(viewport.GetView(3).GetCamera() == front);
		CHECK(viewport.GetView(1).GetCamera().GetYaw() == doctest::Approx(firstYaw + KeymapActions::c_OrbitStepDegrees));
		// Numpad 7, 5 and 9 too.
		views.Hover(3);
		views.Tap(ImGuiKey_Keypad7);
		CHECK(viewport.GetView(1).GetCamera().GetAxis() == SceneViewAxis::Top);
		views.Hover(3);
		views.Tap(ImGuiKey_Keypad9);
		CHECK(viewport.GetView(1).GetCamera().GetAxis() == SceneViewAxis::Bottom);
		CHECK(viewport.GetView(3).GetCamera() == front);

		// Zoom and pan steps move the locked view itself, keeping its axis.
		views.Hover(3);
		views.Tap(ImGuiKey_KeypadAdd);
		const EditorCamera& camera = viewport.GetView(3).GetCamera();
		CHECK(camera.GetDistance() == doctest::Approx(front.GetDistance() * EditorCamera::c_DollyPerStep));
		views.Tap(ImGuiKey_KeypadSubtract);
		CHECK(camera.GetDistance() == doctest::Approx(front.GetDistance()));
		views.Tap(ImGuiKey_Keypad4, { ImGuiMod_Ctrl });
		// Pan Left: the view moves left, by a tenth of its height.
		const float step = camera.GetOrthographicHeight() * KeymapActions::c_PanStepFraction;
		CHECK(glm::dot(camera.GetTarget() - front.GetTarget(), camera.GetRight()) == doctest::Approx(-step).epsilon(1e-3));
		views.Tap(ImGuiKey_Keypad8, { ImGuiMod_Ctrl });
		CHECK(glm::dot(camera.GetTarget() - front.GetTarget(), camera.GetUp()) == doctest::Approx(step).epsilon(1e-3));
		CHECK(camera.GetAxis() == SceneViewAxis::Front);
		CHECK(camera.IsRotationLocked());
		CHECK(camera.IsOrthographic());
	}

	TEST_CASE("In a view whose rotation is locked, orbit and fly drags pan it, never turning it nor taking the cursor")
	{
		SceneViews views;
		EditorViewport& viewport = views.GetViewport();
		views.SetLayout({ { "layout", "quad" } });
		const EditorCamera& camera = viewport.GetView(4).GetCamera();
		REQUIRE(camera.IsRotationLocked());
		const auto checkPanned = [&camera](const EditorCamera& before)
		{
			CHECK(camera.GetYaw() == before.GetYaw());
			CHECK(camera.GetPitch() == before.GetPitch());
			CHECK(camera.GetAxis() == SceneViewAxis::Right);
			CHECK(camera.IsOrthographic());
			const glm::vec3 moved = camera.GetTarget() - before.GetTarget();
			CHECK(glm::length(moved) > 0.01f);
			// Within the view's plane.
			CHECK(std::abs(glm::dot(moved, camera.GetForward())) < 1e-3f);
		};

		// Away from the selected entity's gizmo at the views' centers.
		const auto offCenter = [&views](uint32_t slot)
		{
			const ViewportImageArea& image = views.GetPanel().GetImageArea(slot);
			return ImVec2(image.Min.x + image.Size.x * 0.25f, image.Min.y + image.Size.y * 0.7f);
		};
		// Alt + left drag (orbit) pans.
		const EditorCamera beforeOrbit = camera;
		views.Drag(offCenter(4), ImVec2(60.0f, -30.0f), ImGuiMouseButton_Left, ImGuiMod_Alt);
		checkPanned(beforeOrbit);

		// A right drag (fly) pans too, and never locks the cursor as flying does.
		const EditorCamera beforeFly = camera;
		views.Drag(offCenter(4), ImVec2(50.0f, -40.0f), ImGuiMouseButton_Right, ImGuiKey_None,
			[]() { CHECK(Input::GetCursorMode() != CursorMode::Locked); });
		checkPanned(beforeFly);

		// The same drags turn a view that is not locked (the test sees what the lock changes).
		const float yaw = viewport.GetView(1).GetCamera().GetYaw();
		views.Drag(offCenter(1), ImVec2(60.0f, 0.0f), ImGuiMouseButton_Left, ImGuiMod_Alt);
		CHECK(viewport.GetView(1).GetCamera().GetYaw() != doctest::Approx(yaw));
	}

	TEST_CASE("The active view's name shows in the accent, and its label menu sets that view's own overlays")
	{
		SceneViews views;
		HarnessEditor& editor = views.GetEditor();
		EditorViewport& viewport = views.GetViewport();
		const ImU32 accent = ImGui::GetColorU32(UI::GetThemeColors().Accent);
		// One view alone is not marked.
		CHECK(UI::ItemProbe::Find("Viewport.Label.1")->Color != accent);

		views.SetLayout({ { "layout", "sideBySide" } });
		CHECK(UI::ItemProbe::Find("Viewport.Label.1")->Color == accent);
		CHECK(UI::ItemProbe::Find("Viewport.Label.2")->Color != accent);
		// A click in view 2 makes it the active one through viewport.setLayout, as the person's change.
		const ViewportImageArea& secondImage = views.GetPanel().GetImageArea(2);
		editor.ClickAt(ImVec2(secondImage.Min.x + secondImage.Size.x * 0.8f, secondImage.Min.y + secondImage.Size.y * 0.8f));
		editor.Frames(1);
		CHECK(viewport.GetActiveViewSlot() == 2);
		const auto& entries = views.GetContext().GetJournal().GetEntries();
		REQUIRE_FALSE(entries.empty());
		CHECK(entries.back().Command == "viewport.setLayout");
		CHECK(entries.back().Source == CommandSource::UI);
		CHECK(UI::ItemProbe::Find("Viewport.Label.2")->Color == accent);
		CHECK(UI::ItemProbe::Find("Viewport.Label.1")->Color != accent);

		// View 1's menu turns its grid off without making it the active view.
		REQUIRE(editor.Click("Viewport.Label.1"));
		REQUIRE(editor.Click("Viewport.ViewMenu.1.Grid"));
		editor.Frames(2);
		CHECK_FALSE(viewport.GetView(1).GetSettings().ShowGrid);
		CHECK(viewport.GetView(2).GetSettings().ShowGrid);
		REQUIRE(editor.Click("Viewport.Label.1"));
		REQUIRE(editor.Click("Viewport.ViewMenu.1.Stats"));
		editor.Frames(2);
		CHECK(viewport.GetView(1).GetSettings().ShowStats);
		CHECK_FALSE(viewport.GetView(2).GetSettings().ShowStats);
	}

	TEST_CASE("A maximized view says so in the layout chip, whose menu maximizes and restores")
	{
		SceneViews views;
		HarnessEditor& editor = views.GetEditor();
		EditorViewport& viewport = views.GetViewport();
		views.SetLayout({ { "layout", "quad" }, { "activeView", 3 } });
		CHECK(UI::ItemProbe::Find("Viewport.Layout")->Text == "Quad");

		REQUIRE(editor.Click("Viewport.Layout"));
		REQUIRE(editor.Click("Viewport.Layout.Maximize"));
		editor.Frames(2);
		CHECK(viewport.GetShownViews() == SceneViewSlots { 3 });
		CHECK(UI::ItemProbe::Find("Viewport.Layout")->Text == "Quad \xC2\xB7 maximized");
		REQUIRE(editor.Click("Viewport.Layout"));
		REQUIRE(editor.Click("Viewport.Layout.Maximize"));
		editor.Frames(2);
		CHECK_FALSE(viewport.GetMaximizedFrom());
		CHECK(viewport.GetLayout() == SceneLayout::Quad);
		CHECK(UI::ItemProbe::Find("Viewport.Layout")->Text == "Quad");

		// Nothing to maximize in Single.
		views.SetLayout({ { "layout", "single" } });
		REQUIRE(editor.Click("Viewport.Layout"));
		const std::optional<UI::ItemProbe::Item> maximize = UI::ItemProbe::Find("Viewport.Layout.Maximize");
		REQUIRE(maximize);
		CHECK_FALSE(maximize->Enabled);
	}

	TEST_CASE("With the mouse over no view the gizmos keep their colors, but a press there grabs no handle of any view")
	{
		SceneViews views;
		HarnessEditor& editor = views.GetEditor();
		views.SetLayout({ { "layout", "sideBySide" } });
		auto firstSeen = std::make_shared<RecordingTool::Seen>();
		auto secondSeen = std::make_shared<RecordingTool::Seen>();
		views.GetPanel().GetTools(1).push_back(CreateScope<RecordingTool>(firstSeen));
		views.GetPanel().GetTools(2).push_back(CreateScope<RecordingTool>(secondSeen));

		// Over the toolbar's background, right of its chips: no view is hovered.
		const ViewportImageArea& first = views.GetPanel().GetImageArea(1);
		const ViewportImageArea& second = views.GetPanel().GetImageArea(2);
		const ImVec2 toolbar(second.Min.x + second.Size.x - ImGui::GetFontSize(), first.Min.y - ImGui::GetFontSize() * 0.5f);
		editor.Harness.MoveMouse(toolbar);
		editor.Frames(2);
		REQUIRE_FALSE(firstSeen->Hovered);
		REQUIRE_FALSE(secondSeen->Hovered);
		CHECK(firstSeen->GizmoEnabled);
		CHECK(secondSeen->GizmoEnabled);
		// The press's frame: no gizmo can start a drag.
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		CHECK_FALSE(firstSeen->GizmoEnabled);
		CHECK_FALSE(secondSeen->GizmoEnabled);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK(firstSeen->GizmoEnabled);
	}

	TEST_CASE("Each view's drawing stays inside its rectangle: view 1's stats never reach into view 2")
	{
		SceneViews views;
		HarnessEditor& editor = views.GetEditor();
		views.SetLayout({ { "layout", "sideBySide" }, { "split", { 0.05, 0.5 } } });
		editor.Run("viewport.setSettings", { { "view", 1 }, { "stats", true } });
		views.HoverImage();
		editor.Frames(2);
		const ViewportImageArea& first = views.GetPanel().GetImageArea(1);
		const ViewportImageArea& second = views.GetPanel().GetImageArea(2);
		REQUIRE(first.Size.x < ImGui::GetFontSize() * 10.0f);
		ImGuiWindow* window = editor.FindPanelWindow(EditorPanels::c_Viewport);
		REQUIRE(window);
		// Every vertex that shows inside view 2 (but its edges: inside its command's clip rectangle, which the GPU scissors to)
		// belongs to a command clipped to view 2's rectangle.
		const ImVec2 min(second.Min.x + 1.0f, second.Min.y + 1.0f);
		const ImVec2 max(second.Min.x + second.Size.x - 1.0f, second.Min.y + second.Size.y - 1.0f);
		const ImDrawList& drawList = *window->DrawList;
		uint32_t checked = 0;
		uint32_t outside = 0;
		for (const ImDrawCmd& command : drawList.CmdBuffer)
		{
			const bool clippedToSecond = command.ClipRect.x >= second.Min.x - 0.5f && command.ClipRect.z <= second.Min.x + second.Size.x + 0.5f;
			for (unsigned int index = command.IdxOffset; index < command.IdxOffset + command.ElemCount; index++)
			{
				const ImVec2 position = drawList.VtxBuffer[static_cast<int>(drawList.IdxBuffer[static_cast<int>(index)] + command.VtxOffset)].pos;
				const bool shows = position.x >= command.ClipRect.x && position.x <= command.ClipRect.z && position.y >= command.ClipRect.y
					&& position.y <= command.ClipRect.w;
				if (shows && position.x > min.x && position.x < max.x && position.y > min.y && position.y < max.y)
				{
					checked++;
					outside += clippedToSecond ? 0 : 1;
				}
			}
		}
		CHECK(checked > 0);
		CHECK(outside == 0);
	}
}

TEST_SUITE("Editor.UI.Views.Tools")
{
	TEST_CASE("Every tool works in the quad view's second view: a resize drag, G, Shift+A, a right click's menu and Shift+right click")
	{
		SceneViews views;
		HarnessEditor& editor = views.GetEditor();
		EditorContext& context = views.GetContext();
		// Blender's keys: G is its modal move.
		editor.Run("preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection }, { "value", { { EditorKeymapSettings::c_PresetField, EditorKeymap::c_BlenderPreset } } } });
		// A box 2 m along X at the views' target, selected.
		const glm::vec3 target = views.GetEntityPosition();
		const nlohmann::json created = editor.Run("entity.create", { { "name", "Box" },
			{ "components", { { "Transform", { { "Translation", { target.x, target.y, target.z } }, { "Scale", { 2.0, 1.0, 1.0 } } } },
				{ "BoxCollider", { { "HalfExtents", { 0.5, 0.5, 0.5 } } } } } } });
		const std::optional<UUID> id = UUIDFromJson(created["id"]);
		REQUIRE(id);
		editor.Run("selection.set", { { "entities", { created["id"] } } });
		views.SetLayout({ { "layout", "quad" } });
		REQUIRE(views.GetViewport().GetLayout() == SceneLayout::Quad);
		auto box = [&context, &id]() { return context.GetActiveScene()->GetEntityByUUID(*id); };
		ViewportResizeTool* resize2 = FindTool<ViewportResizeTool>(views.GetPanel(), 2);
		ViewportResizeTool* resize1 = FindTool<ViewportResizeTool>(views.GetPanel(), 1);
		ViewportModalTool* modal1 = FindTool<ViewportModalTool>(views.GetPanel(), 1);
		ViewportModalTool* modal2 = FindTool<ViewportModalTool>(views.GetPanel(), 2);
		REQUIRE(resize2);
		REQUIRE(resize1);
		REQUIRE(modal1);
		REQUIRE(modal2);
		context.GetViewport().GetToolSettings().Snap = false;
		// A point of view 2's image away from the box (at its center).
		auto aside = [&views]()
		{
			const ViewportImageArea& image = views.GetPanel().GetImageArea(2);
			return ImVec2(image.Min.x + image.Size.x * 0.2f, image.Min.y + image.Size.y * 0.8f);
		};
		auto hoverAside = [&]()
		{
			editor.Harness.MoveMouse(aside());
			editor.Frames(2);
		};

		// T over view 2 chooses the Resize tool; a drag of a face's handle there moves that face only, the opposite one
		// stays, one undo step; view 1's tool takes no part.
		hoverAside();
		views.Tap(ImGuiKey_T);
		REQUIRE(context.GetViewport().GetToolSettings().Gizmo == GizmoOperation::Resize);
		editor.Frames(2);
		const ViewportImageArea& image2 = views.GetPanel().GetImageArea(2);
		// The tool's hint shows once, in view 2 (the view that takes the keys), naming the chord back.
		{
			const std::optional<UI::ItemProbe::Item> hint = UI::ItemProbe::Find("Viewport.ResizeHint");
			REQUIRE(hint);
			CHECK_FALSE(hint->Duplicate);
			CHECK(hint->Min.x >= image2.Min.x);
			CHECK(hint->Max.y <= image2.Min.y + image2.Size.y);
			CHECK(hint->Min.y >= image2.Min.y);
			CHECK(hint->Min.x <= image2.Min.x + image2.Size.x);
			CHECK(hint->Text.find("(T: back to Move)") != std::string::npos);
		}
		// With the mouse over no view, it shows once still, in the active view.
		{
			editor.Harness.MoveMouse(ImVec2(2.0f, 2.0f));
			editor.Frames(2);
			const std::optional<UI::ItemProbe::Item> hint = UI::ItemProbe::Find("Viewport.ResizeHint");
			REQUIRE(hint);
			CHECK_FALSE(hint->Duplicate);
			const ViewportImageArea& active = views.GetPanel().GetImageArea(context.GetViewport().GetActiveViewSlot());
			CHECK(hint->Min.x >= active.Min.x);
			CHECK(hint->Min.x <= active.Min.x + active.Size.x);
			CHECK(hint->Min.y >= active.Min.y);
			CHECK(hint->Max.y <= active.Min.y + active.Size.y);
			hoverAside();
		}
		std::optional<ViewportResizeTool::Handle> taken;
		for (const ViewportResizeTool::Handle& handle : resize2->GetHandles())
		{
			const bool inside = handle.Screen.x > image2.Min.x && handle.Screen.y > image2.Min.y && handle.Screen.x < image2.Min.x + image2.Size.x
				&& handle.Screen.y < image2.Min.y + image2.Size.y;
			if (handle.Visible && handle.Enabled && !handle.Covered && inside && (!taken || handle.Axis < taken->Axis))
				taken = handle;
		}
		REQUIRE(taken);
		auto face = [&](float sign)
		{
			glm::vec3 local(0.0f);
			local[taken->Axis] = sign * 0.5f;
			return glm::vec3(context.GetActiveScene()->GetWorldTransform(box()) * glm::vec4(local, 1.0f));
		};
		const float keptSign = taken->Side == BoxResize::Side::Max ? -1.0f : 1.0f;
		const glm::vec3 kept = face(keptSign);
		const float length = glm::length(face(1.0f) - face(-1.0f));
		context.GetUndoStack().Clear();
		// Outward on screen: from the middle of view 2 (where it shows the box's center) toward the handle.
		const ImVec2 handleScreen(taken->Screen.x, taken->Screen.y);
		const glm::vec2 offset = taken->Screen - glm::vec2(views.GetCenter(2).x, views.GetCenter(2).y);
		const float reach = glm::length(offset);
		REQUIRE(reach > 1.0f);
		const ImVec2 outward(offset.x / reach * 40.0f, offset.y / reach * 40.0f);
		views.Drag(handleScreen, outward, ImGuiMouseButton_Left, ImGuiKey_None,
			[&]() { CHECK(resize2->IsActive()); CHECK_FALSE(resize1->IsActive()); });
		CHECK(Math::IsNearlyEqual(face(keptSign), kept, 1e-3f));
		CHECK(glm::length(face(1.0f) - face(-1.0f)) > length + 0.1f);
		CHECK(context.GetUndoStack().GetHistory().size() == 1);
		hoverAside();
		views.Tap(ImGuiKey_T);
		REQUIRE(context.GetViewport().GetToolSettings().Gizmo != GizmoOperation::Resize);

		// G X 2 Enter over view 2 moves the box with view 2's modal tool; view 1's stays idle.
		hoverAside();
		const glm::vec3 before = box().GetComponent<TransformComponent>().Translation;
		views.Tap(ImGuiKey_G);
		CHECK(modal2->IsActive());
		CHECK_FALSE(modal1->IsActive());
		views.Tap(ImGuiKey_X);
		editor.Harness.TypeText("2");
		editor.Frames(2);
		views.Tap(ImGuiKey_Enter);
		CHECK_FALSE(modal2->IsActive());
		CHECK(box().GetComponent<TransformComponent>().Translation.x == doctest::Approx(before.x + 2.0f));

		// A right click without a move in view 2 opens the selection's menu there; Esc closes it.
		hoverAside();
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(2);
		CHECK(HasProbe("ViewportMenu.Duplicate"));
		views.Tap(ImGuiKey_Escape);
		CHECK_FALSE(HasProbe("ViewportMenu.Duplicate"));
		CHECK(context.GetPrimarySelection());

		// Shift+right click places the 3D cursor where view 2 shows the ground, and opens no menu.
		CHECK_FALSE(context.GetSceneCursor().Visible);
		hoverAside();
		editor.Harness.SetKey(ImGuiMod_Shift, true);
		editor.Harness.SetKey(ImGuiKey_LeftShift, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_LeftShift, false);
		editor.Harness.SetKey(ImGuiMod_Shift, false);
		editor.Frames(2);
		REQUIRE(context.GetSceneCursor().Visible);
		CHECK_FALSE(HasProbe("ViewportMenu.Duplicate"));
		CHECK_FALSE(HasProbe("Create.Cube"));
		// Under the mouse in view 2: through view 2's camera the cursor shows where the click was.
		{
			const ViewportImageArea& image = views.GetPanel().GetImageArea(2);
			const glm::uvec2 pixels = image.GetPixelSize();
			const std::optional<ViewportView> view2 = ResolveSceneView(context, static_cast<float>(pixels.x) / static_cast<float>(pixels.y), 2);
			REQUIRE(view2);
			const glm::vec4 clip = view2->Camera.Projection * view2->Camera.View * glm::vec4(context.GetSceneCursor().Position, 1.0f);
			REQUIRE(clip.w > 0.0f);
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			const glm::vec2 shown = image.Min + glm::vec2((ndc.x * 0.5f + 0.5f) * image.Size.x, (0.5f - ndc.y * 0.5f) * image.Size.y);
			CHECK(glm::length(shown - glm::vec2(aside().x, aside().y)) < 2.0f);
		}

		// Shift+S over view 2 opens one cursor menu (view 2's: the views that do not take the keys open none), and its
		// World Origin item moves the cursor once.
		hoverAside();
		views.Tap(ImGuiKey_S, { ImGuiMod_Shift, ImGuiKey_LeftShift });
		const std::optional<UI::ItemProbe::Item> toOrigin = UI::ItemProbe::Find("Viewport.CursorMenu.ToOrigin");
		REQUIRE(toOrigin);
		CHECK_FALSE(toOrigin->Duplicate);
		const glm::vec3 placed = context.GetSceneCursor().Position;
		REQUIRE(editor.Click("Viewport.CursorMenu.ToOrigin"));
		editor.Frames(2);
		CHECK(context.GetSceneCursor().Position == glm::vec3(0.0f));
		CHECK_FALSE(HasProbe("Viewport.CursorMenu.ToOrigin"));
		REQUIRE(editor.Run("viewport.setCursor", { { "position", { placed.x, placed.y, placed.z } } })["visible"] == true);

		// Shift+A over view 2 opens the Create menu; its Cube rests on the 3D cursor, one undo step.
		const glm::vec3 cursor = context.GetSceneCursor().Position;
		CHECK(views.GetViewport().GetActiveViewSlot() == 2);
		const size_t steps = context.GetUndoStack().GetHistory().size();
		hoverAside();
		views.Tap(ImGuiKey_A, { ImGuiMod_Shift, ImGuiKey_LeftShift });
		REQUIRE(HasProbe("Create.Cube"));
		REQUIRE(editor.Click("Create.Cube"));
		editor.Frames(2);
		const Entity cube = context.GetPrimarySelection();
		REQUIRE(cube);
		CHECK(cube.GetName() == "Cube");
		CHECK(context.GetUndoStack().GetHistory().size() == steps + 1);
		// Its bottom on the cursor, aligned to the world.
		CHECK(Math::IsNearlyEqual(cube.GetComponent<TransformComponent>().Translation, cursor + glm::vec3(0.0f, 0.5f, 0.0f), 1e-3f));
	}

	TEST_CASE("The status bar's keys follow the view under the mouse: a locked view's drags pan, a resize drag in view 2 shows its keys")
	{
		SceneViews views;
		HarnessEditor& editor = views.GetEditor();
		const auto hints = []()
		{
			const std::optional<UI::ItemProbe::Item> line = UI::ItemProbe::Find("Status.KeyHints");
			return line ? line->Text : std::string();
		};
		views.SetLayout({ { "layout", "quad" } });
		EditorViewport& viewport = views.GetViewport();
		uint32_t locked = 0;
		uint32_t free = 0;
		for (uint32_t slot = 1; slot <= EditorViewport::c_MaxViews; slot++)
		{
			if (viewport.GetView(slot).GetCamera().IsRotationLocked())
				locked = locked == 0 ? slot : locked;
			else
				free = free == 0 ? slot : free;
		}
		REQUIRE(locked != 0);
		REQUIRE(free != 0);
		views.Hover(free);
		CHECK(hints().starts_with("Left click Select   Alt+Left drag Orbit"));
		views.Hover(locked);
		CHECK(hints().starts_with("Left click Select   Alt+Left drag/Middle drag/Right drag Pan"));
		CHECK(hints().find("Orbit") == std::string::npos);

		// A drag of the Resize tool's handle in view 2: its keys while it runs, wherever the mouse goes.
		const nlohmann::json created = editor.Run("entity.create", { { "name", "Crate" },
			{ "components", { { "Transform", { { "Translation", { views.GetEntityPosition().x, views.GetEntityPosition().y, views.GetEntityPosition().z } } } },
				{ "BoxCollider", { { "HalfExtents", { 0.5, 0.5, 0.5 } } } } } } });
		editor.Run("selection.set", { { "entities", { created["id"] } } });
		editor.Run("viewport.setSettings", { { "gizmo", "Resize" } });
		views.Hover(2);
		ViewportResizeTool* resize = FindTool<ViewportResizeTool>(views.GetPanel(), 2);
		REQUIRE(resize);
		std::optional<ViewportResizeTool::Handle> handle;
		for (const ViewportResizeTool::Handle& candidate : resize->GetHandles())
		{
			if (candidate.Visible && candidate.Enabled && !candidate.Covered && !handle)
				handle = candidate;
		}
		REQUIRE(handle);
		bool shown = false;
		views.Drag(ImVec2(handle->Screen.x, handle->Screen.y), ImVec2(0.0f, 30.0f), ImGuiMouseButton_Left, ImGuiKey_None,
			[&]() { shown = shown || (resize->IsActive() && hints().starts_with("Escape Cancel")); });
		CHECK(shown);
		CHECK_FALSE(resize->IsActive());
	}
}
