#include <doctest/doctest.h>

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorNavigation.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/SceneCursor.h"
#include "Editor/SceneView.h"
#include "Editor/ViewportRenderer.h"
#include "Editor/ViewportToolSettings.h"
#include "Panels/ViewportGizmoTool.h"
#include "Panels/ViewportPanel.h"
#include "Renderer/GPUTestUtils.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/GraphicsDevice.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// An editor at 1600 x 900 in a new empty project, its frames inside device frames (so the views render and their
	// readbacks finish), with real mouse and key input.
	class SelectEditor
	{
	public:
		SelectEditor(GPUContext& gpu, const char* name)
			: m_GPU(gpu), Editor({ ImVec2(1600.0f, 900.0f), 1.0f })
		{
			Frames(1);
			Editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory(name) / name) }, { "name", name } });
			Frames(2);
			Panel = Editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
			REQUIRE(Panel);
		}

		void Frames(int count)
		{
			for (int frame = 0; frame < count; frame++)
			{
				REQUIRE(m_GPU.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				Editor.Frames(1);
				m_GPU.GetDevice().EndFrame();
			}
		}

		// By the clock: readbacks finish frames later.
		bool FramesUntil(const std::function<bool()>& condition)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			while (std::chrono::steady_clock::now() < deadline)
			{
				if (condition())
					return true;
				Frames(1);
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
			}
			return condition();
		}

		// A unit cube at `position`.
		UUID AddCube(const char* name, const glm::vec3& position)
		{
			const nlohmann::json id = Editor.Run("entity.create", { { "name", name }, { "components", {
				{ "Transform", { { "Translation", { position.x, position.y, position.z } } } },
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } })["id"];
			return *UUIDFromJson(id);
		}

		// View `slot` looks at the origin from +Z, `distance` away.
		void LookFromFront(float distance, uint32_t slot = 1)
		{
			Editor.Run("camera.set", { { "view", slot }, { "position", { 0.0, 0.0, distance } }, { "target", { 0.0, 0.0, 0.0 } } });
			Frames(4);
		}

		glm::vec2 ToScreen(const glm::vec3& point, uint32_t slot = 1)
		{
			const ViewportImageArea& image = Panel->GetImageArea(slot);
			const SceneCamera camera = Editor.Context().GetViewport().GetView(slot).GetCamera().GetSceneCamera(image.Size.x / image.Size.y);
			const glm::vec4 clip = camera.Projection * camera.View * glm::vec4(point, 1.0f);
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return image.Min + glm::vec2((ndc.x * 0.5f + 0.5f) * image.Size.x, (0.5f - ndc.y * 0.5f) * image.Size.y);
		}

		void Hold(ImGuiKey key, bool down)
		{
			if (key == ImGuiKey_None)
				return;
			Editor.Harness.SetKey(key, down);
			Frames(1);
		}

		void Click(const glm::vec2& at, ImGuiKey modifier = ImGuiKey_None)
		{
			Editor.Harness.MoveMouse(ImVec2(at.x, at.y));
			Frames(2);
			Hold(modifier, true);
			Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			Frames(1);
			Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			Frames(1);
			Hold(modifier, false);
			// Past the double-click time, so the next click is one of its own.
			Frames(20);
		}

		// A left drag from `from` to `to` over several frames, with a modifier held around it. `whileDragging` runs at its
		// end, before the release.
		void Drag(const glm::vec2& from, const glm::vec2& to, ImGuiKey modifier = ImGuiKey_None, const std::function<void()>& whileDragging = {})
		{
			Editor.Harness.MoveMouse(ImVec2(from.x, from.y));
			Frames(2);
			Hold(modifier, true);
			Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			Frames(1);
			for (int step = 1; step <= 6; step++)
			{
				const glm::vec2 at = from + (to - from) * (static_cast<float>(step) / 6.0f);
				Editor.Harness.MoveMouse(ImVec2(at.x, at.y));
				Frames(1);
			}
			if (whileDragging)
				whileDragging();
			Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			Frames(1);
			Hold(modifier, false);
			Frames(2);
		}

		// A key pressed and released with the mouse over `at` (keys go to the view under the mouse).
		void Press(ImGuiKey key, const glm::vec2& at, ImGuiKey modifier = ImGuiKey_None)
		{
			Editor.Harness.MoveMouse(ImVec2(at.x, at.y));
			Frames(2);
			Hold(modifier, true);
			Editor.Harness.SetKey(key, true);
			Frames(1);
			Editor.Harness.SetKey(key, false);
			Frames(1);
			Hold(modifier, false);
			Frames(1);
		}

		// Clicks what the last frame recorded under a probe key (inside device frames, as Click does).
		bool ClickProbe(std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			if (!item || item->Duplicate || !item->Enabled)
				return false;
			const ImVec2 center = item->GetCenter();
			Click(glm::vec2(center.x, center.y));
			return true;
		}

		std::vector<UUID> Selection() { return Editor.Context().GetSelection(); }

		bool SelectionIs(std::vector<UUID> expected)
		{
			std::vector<UUID> selection = Selection();
			std::sort(selection.begin(), selection.end());
			std::sort(expected.begin(), expected.end());
			return selection == expected;
		}

		const EditorVisibility& Visibility() { return Editor.Context().GetViewport().GetVisibility(); }

		// A command through the editor's runner, with device frames until it completed (box readbacks need them).
		EditorCommandResult RunUntilDone(std::string_view name, const nlohmann::json& parameters)
		{
			auto completed = std::make_shared<std::optional<EditorCommandResult>>();
			Editor.Layer->GetCommandRunner().Run(Editor.Context(), Editor.Layer->GetCommands(), name, parameters,
				[completed](const EditorCommandResult& result) { *completed = result; });
			REQUIRE(FramesUntil([&]() { return completed->has_value(); }));
			return **completed;
		}

		// The entities view `slot` tinted in its last frame (the hover's tint; SceneRendererStats::TintedEntities).
		uint32_t Tinted(uint32_t slot = 1)
		{
			ViewportRenderer* renderer = Editor.Context().GetViewport().GetView(slot).FindRenderer();
			return renderer ? renderer->GetSceneRenderer().GetStats().TintedEntities : 0;
		}

		// A point of the screen as a pixel of view `slot`'s image (selection.box's rect).
		glm::vec2 ToViewPixel(const glm::vec2& screen, uint32_t slot = 1)
		{
			const ViewportImageArea& image = Panel->GetImageArea(slot);
			return (screen - image.Min) * image.PixelScale;
		}

		// How many vertices of the Scene view's window are drawn in `color` within `tolerance` pixels of a corner of the box
		// from `a` to `b`.
		size_t CountCornerVertices(const glm::vec2& a, const glm::vec2& b, ImU32 color, float tolerance)
		{
			const ImGuiWindow* window = Editor.FindPanelWindow(EditorPanels::c_Viewport);
			REQUIRE(window);
			const glm::vec2 min = glm::min(a, b);
			const glm::vec2 max = glm::max(a, b);
			size_t count = 0;
			for (const ImDrawVert& vertex : window->DrawList->VtxBuffer)
			{
				if (vertex.col != color)
					continue;
				for (const glm::vec2 corner : { min, max, glm::vec2(min.x, max.y), glm::vec2(max.x, min.y) })
				{
					if (glm::distance(glm::vec2(vertex.pos.x, vertex.pos.y), corner) <= tolerance)
					{
						count++;
						break;
					}
				}
			}
			return count;
		}

	private:
		GPUContext& m_GPU;
	public:
		HarnessEditor Editor;
		ViewportPanel* Panel = nullptr;
	};

}

TEST_SUITE("GPU.Editor.Select")
{
	TEST_CASE("A left drag over three of five crates selects those three, Shift adds, Ctrl removes, and a drag on the gizmo moves it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SelectEditor editor(gpu, "BoxSelect");
		std::vector<UUID> crates;
		for (int index = 0; index < 5; index++)
			crates.push_back(editor.AddCube(fmt::format("Crate {}", index).c_str(), glm::vec3(-6.0f + 3.0f * static_cast<float>(index), 0.0f, 0.0f)));
		editor.LookFromFront(16.0f);
		const auto corner = [&](int index, float sx, float sy)
		{
			return editor.ToScreen(glm::vec3(-6.0f + 3.0f * static_cast<float>(index) + sx, sy, 0.6f));
		};

		// From above-left of the first to below-right of the third: those three. The rectangle draws in the accent color
		// while the drag runs, and is gone after it.
		const glm::vec2 from = corner(0, -1.0f, 1.0f);
		const glm::vec2 to = corner(2, 1.0f, -1.0f);
		const ImU32 accent = UI::ToColorU32(UI::GetThemeColors().Accent);
		const float tolerance = ImGui::GetFontSize() * 0.25f + 2.0f;
		editor.Drag(from, to, ImGuiKey_None, [&]() { CHECK(editor.CountCornerVertices(from, to, accent, tolerance) >= 4); });
		CHECK(editor.CountCornerVertices(from, to, accent, tolerance) == 0);
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection().size() == 3; }));
		CHECK(editor.SelectionIs({ crates[0], crates[1], crates[2] }));

		// Shift adds the fourth; Ctrl removes the first.
		editor.Drag(corner(3, -1.0f, 1.0f), corner(3, 1.0f, -1.0f), ImGuiMod_Shift);
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection().size() == 4; }));
		CHECK(editor.SelectionIs({ crates[0], crates[1], crates[2], crates[3] }));
		editor.Drag(corner(0, -1.0f, 1.0f), corner(0, 1.0f, -1.0f), ImGuiMod_Ctrl);
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection().size() == 3; }));
		CHECK(editor.SelectionIs({ crates[1], crates[2], crates[3] }));

		// selection.box without through reads the same image: its rect in view pixels, replace and then remove.
		const auto boxRect = [&](int first, int last)
		{
			const glm::vec2 min = editor.ToViewPixel(corner(first, -1.0f, 1.0f));
			const glm::vec2 max = editor.ToViewPixel(corner(last, 1.0f, -1.0f));
			return nlohmann::json { { "x", min.x }, { "y", min.y }, { "width", max.x - min.x }, { "height", max.y - min.y } };
		};
		const auto ids = [](const nlohmann::json& list)
		{
			std::vector<UUID> result;
			for (const nlohmann::json& id : list)
				result.push_back(*UUIDFromJson(id));
			std::sort(result.begin(), result.end());
			return result;
		};
		const auto sorted = [](std::vector<UUID> list)
		{
			std::sort(list.begin(), list.end());
			return list;
		};
		EditorCommandResult box = editor.RunUntilDone("selection.box", { { "view", 1 }, { "rect", boxRect(2, 4) } });
		INFO(box.Error);
		REQUIRE(box.Success);
		CHECK(ids(box.Value["found"]) == sorted({ crates[2], crates[3], crates[4] }));
		CHECK(editor.SelectionIs({ crates[2], crates[3], crates[4] }));
		box = editor.RunUntilDone("selection.box", { { "view", 1 }, { "rect", boxRect(3, 3) }, { "mode", "remove" } });
		REQUIRE(box.Success);
		CHECK(ids(box.Value["found"]) == std::vector<UUID> { crates[3] });
		CHECK(editor.SelectionIs({ crates[2], crates[4] }));
		// A box whose image belongs to the scene play.start replaced fails, changing nothing.
		auto pending = std::make_shared<std::optional<EditorCommandResult>>();
		editor.Editor.Layer->GetCommandRunner().Run(editor.Editor.Context(), editor.Editor.Layer->GetCommands(), "selection.box",
			{ { "view", 1 }, { "rect", boxRect(0, 4) } }, [pending](const EditorCommandResult& result) { *pending = result; });
		editor.Editor.Run("play.start");
		REQUIRE(editor.FramesUntil([&]() { return pending->has_value(); }));
		CHECK_FALSE((*pending)->Success);
		CHECK((*pending)->Error.find("another scene") != std::string::npos);
		editor.Editor.Run("play.stop");
		editor.Frames(4);

		// A drag that starts on the gizmo's X arrow moves the entity, and the selection stays.
		editor.Editor.Run("selection.set", { { "entities", { UUIDToJson(crates[4]) } } });
		editor.Editor.Context().GetViewport().GetToolSettings().Gizmo = GizmoOperation::Translate;
		editor.Frames(4);
		const glm::vec3 position(6.0f, 0.0f, 0.0f);
		const glm::vec2 center = editor.ToScreen(position);
		const glm::vec2 along = glm::normalize(editor.ToScreen(position + glm::vec3(1.0f, 0.0f, 0.0f)) - center);
		const glm::vec2 grab = center + along * (0.6f * ViewportGizmoTool::c_GizmoPixels);
		editor.Drag(grab, grab + along * 90.0f);
		editor.Frames(6);
		const Entity moved = editor.Editor.Context().GetEditScene()->GetEntityByUUID(crates[4]);
		CHECK(moved.GetComponent<TransformComponent>().Translation.x > position.x + 0.5f);
		CHECK(editor.Selection() == std::vector<UUID> { crates[4] });

		// Blender's B: a box armed by the key starts wherever it is pressed (on a crate too) and adds; Escape disarms it, so a
		// drag is a plain box again.
		editor.Editor.Context().GetViewport().GetToolSettings().Gizmo = GizmoOperation::None;
		editor.Editor.Run("preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection },
			{ "value", { { EditorKeymapSettings::c_PresetField, EditorKeymap::c_BlenderPreset } } } });
		editor.Editor.Run("selection.set", { { "entities", { UUIDToJson(crates[0]) } } });
		const glm::vec2 onCrate = editor.ToScreen(glm::vec3(0.0f, 0.0f, 0.5f));
		editor.Press(ImGuiKey_B, onCrate);
		editor.Drag(onCrate, corner(2, 0.6f, -0.6f));
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection().size() == 2; }));
		CHECK(editor.SelectionIs({ crates[0], crates[2] }));
		editor.Press(ImGuiKey_B, onCrate);
		editor.Press(ImGuiKey_Escape, onCrate);
		editor.Drag(corner(1, -1.0f, 1.0f), corner(1, 1.0f, -1.0f));
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection().size() == 1; }));
		CHECK(editor.Selection() == std::vector<UUID> { crates[1] });
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Select Through boxes what hides behind, a click on a locked wall picks the crate behind and two clicks cycle")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SelectEditor editor(gpu, "SelectThrough");
		// No gizmo: its handles at the selection's center would take the clicks.
		editor.Editor.Context().GetViewport().GetToolSettings().Gizmo = GizmoOperation::None;
		const UUID wall = editor.AddCube("Wall", glm::vec3(0.0f, 0.0f, 0.0f));
		const UUID crate = editor.AddCube("Crate", glm::vec3(0.0f, 0.0f, -3.0f));
		editor.LookFromFront(10.0f);
		const glm::vec2 a = editor.ToScreen(glm::vec3(-0.4f, 0.4f, 0.5f));
		const glm::vec2 b = editor.ToScreen(glm::vec3(0.4f, -0.4f, 0.5f));

		// What the image shows: the wall alone.
		editor.Drag(a, b);
		REQUIRE(editor.FramesUntil([&]() { return !editor.Selection().empty(); }));
		CHECK(editor.Selection() == std::vector<UUID> { wall });
		// Select Through: both.
		editor.Editor.Context().GetViewport().GetView(1).GetSettings().SelectThrough = true;
		editor.Drag(a, b);
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection().size() == 2; }));
		editor.Editor.Context().GetViewport().GetView(1).GetSettings().SelectThrough = false;

		// Two clicks at one spot: the wall, then the crate behind it, then the wall again.
		const glm::vec2 middle = editor.ToScreen(glm::vec3(0.0f, 0.0f, 0.5f));
		editor.Click(middle);
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection() == std::vector<UUID> { wall }; }));
		editor.Click(middle);
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection() == std::vector<UUID> { crate }; }));
		editor.Click(middle);
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection() == std::vector<UUID> { wall }; }));
		// A click a few pixels from the last one is a click of its own: the wall stays. The next at that spot cycles (the
		// radius counts from the last click).
		const glm::vec2 beside = middle + glm::vec2(10.0f, 0.0f);
		editor.Click(beside);
		CHECK(editor.Selection() == std::vector<UUID> { wall });
		editor.Click(beside);
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection() == std::vector<UUID> { crate }; }));
		editor.Click(beside);
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection() == std::vector<UUID> { wall }; }));
		// Ctrl+click (Strata's toggle) at that spot toggles what is under the mouse (the wall, off), it does not cycle (to the
		// crate).
		editor.Click(beside, ImGuiMod_Ctrl);
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection() != std::vector<UUID> { wall }; }));
		CHECK(editor.Selection().empty());

		// Locked, the wall lets the click through to the crate; the Hierarchy still selects it.
		editor.Editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		editor.Editor.Run("viewport.lock", { { "entities", { UUIDToJson(wall) } } });
		editor.Click(middle + glm::vec2(12.0f, 0.0f));
		REQUIRE(editor.FramesUntil([&]() { return !editor.Selection().empty(); }));
		CHECK(editor.Selection() == std::vector<UUID> { crate });
		// A box skips it too.
		editor.Drag(a, b);
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection() != std::vector<UUID> { crate }; }));
		CHECK(editor.Selection().empty());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("H over the view hides the selection, Alt+H reveals, Shift+H hides the rest, and the 3D cursor goes through hidden")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SelectEditor editor(gpu, "HideKeys");
		editor.Editor.Context().GetViewport().GetToolSettings().Gizmo = GizmoOperation::None;
		const UUID wall = editor.AddCube("Wall", glm::vec3(0.0f, 0.0f, 0.0f));
		const UUID crate = editor.AddCube("Crate", glm::vec3(0.0f, 0.0f, -3.0f));
		const UUID other = editor.AddCube("Other", glm::vec3(4.0f, 0.0f, 0.0f));
		editor.LookFromFront(12.0f);
		const glm::vec2 middle = editor.ToScreen(glm::vec3(0.0f, 0.0f, 0.5f));

		editor.Click(middle);
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection() == std::vector<UUID> { wall }; }));
		editor.Press(ImGuiKey_H, middle);
		CHECK(editor.Visibility().IsHidden(wall));
		CHECK(editor.Selection().empty());
		// A click where the wall was picks the crate behind it now.
		editor.Click(middle);
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection() == std::vector<UUID> { crate }; }));

		// Shift and a right click put the 3D cursor on the crate, through the hidden wall.
		editor.Editor.Harness.MoveMouse(ImVec2(middle.x, middle.y));
		editor.Frames(2);
		editor.Hold(ImGuiMod_Shift, true);
		editor.Editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(1);
		editor.Hold(ImGuiMod_Shift, false);
		editor.Frames(2);
		const nlohmann::json cursor = editor.Editor.Run("viewport.getCursor");
		INFO(cursor.dump());
		CHECK(cursor["position"][2].get<double>() == doctest::Approx(-2.5).epsilon(0.02));

		editor.Press(ImGuiKey_H, middle, ImGuiMod_Alt);
		CHECK(editor.Visibility().GetHidden().empty());
		editor.Editor.Run("selection.set", { { "entities", { UUIDToJson(other) } } });
		editor.Press(ImGuiKey_H, middle, ImGuiMod_Shift);
		CHECK(editor.Visibility().IsHidden(wall));
		CHECK(editor.Visibility().IsHidden(crate));
		CHECK_FALSE(editor.Visibility().IsHidden(other));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Numpad / over view 3 of the quad isolates the selection there only, and the label says Local")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SelectEditor editor(gpu, "LocalViewKeys");
		const UUID a = editor.AddCube("A", glm::vec3(0.0f));
		const UUID b = editor.AddCube("B", glm::vec3(4.0f, 0.0f, 0.0f));
		editor.Editor.Run("viewport.setLayout", { { "layout", "quad" } });
		editor.Editor.Run("selection.set", { { "entities", { UUIDToJson(a) } } });
		editor.Frames(4);
		const ViewportImageArea& image = editor.Panel->GetImageArea(3);
		const glm::vec2 inside = image.Min + image.Size * 0.5f;
		editor.Press(ImGuiKey_KeypadDivide, inside);
		CHECK(editor.Visibility().IsLocalView(3));
		for (uint32_t slot : { 1u, 2u, 4u })
			CHECK_FALSE(editor.Visibility().IsLocalView(slot));
		const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find("Viewport.Label.3");
		REQUIRE(label.has_value());
		CHECK(label->Text.find("Local") != std::string::npos);

		// What view 3 shows and picks is A alone: a click where B is there picks nothing; the same click in view 1 picks B.
		editor.Editor.Context().GetViewport().GetToolSettings().Gizmo = GizmoOperation::None;
		for (const uint32_t slot : { 1u, 3u })
			editor.Editor.Run("camera.set", { { "view", slot }, { "position", { 2.0, 0.0, 14.0 } }, { "target", { 2.0, 0.0, 0.0 } } });
		editor.Frames(4);
		editor.Click(editor.ToScreen(glm::vec3(4.0f, 0.0f, 0.5f), 3));
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection().empty(); }));
		editor.Click(editor.ToScreen(glm::vec3(4.0f, 0.0f, 0.5f), 1));
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection() == std::vector<UUID> { b }; }));
		// A click on A in view 3 picks it.
		editor.Click(editor.ToScreen(glm::vec3(0.0f, 0.0f, 0.5f), 3));
		REQUIRE(editor.FramesUntil([&]() { return editor.Selection() == std::vector<UUID> { a }; }));
		CHECK(editor.Visibility().IsLocalView(3));
		editor.Press(ImGuiKey_KeypadDivide, inside);
		CHECK_FALSE(editor.Visibility().IsLocalView(3));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Blender's Alt+click lists what is under the mouse while Alt+drag orbits, and Shift+G selects the similar")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SelectEditor editor(gpu, "SelectMenu");
		editor.Editor.Context().GetViewport().GetToolSettings().Gizmo = GizmoOperation::None;
		editor.Editor.Run("preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection },
			{ "value", { { EditorKeymapSettings::c_PresetField, EditorKeymap::c_BlenderPreset } } } });
		const UUID wall = editor.AddCube("Wall", glm::vec3(0.0f, 0.0f, 0.0f));
		const UUID crate = editor.AddCube("Crate", glm::vec3(0.0f, 0.0f, -3.0f));
		const UUID far = editor.AddCube("Far", glm::vec3(5.0f, 0.0f, -3.0f));
		editor.LookFromFront(10.0f);
		REQUIRE(editor.Editor.Context().GetKeymap().GetPreset() == EditorKeymap::c_BlenderPreset);
		const glm::vec2 middle = editor.ToScreen(glm::vec3(0.0f, 0.0f, 0.5f));

		// Alt+left drag orbits: no list.
		const float yaw = editor.Editor.Context().GetViewport().GetView(1).GetCamera().GetYaw();
		editor.Drag(middle, middle + glm::vec2(60.0f, 0.0f), ImGuiMod_Alt);
		CHECK(editor.Editor.Context().GetViewport().GetView(1).GetCamera().GetYaw() != doctest::Approx(yaw));
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.SelectMenu.Crate").has_value());
		editor.LookFromFront(10.0f);

		// Alt+click lists both along the ray; choosing the crate selects it.
		editor.Click(middle, ImGuiMod_Alt);
		REQUIRE(UI::ItemProbe::Find("Viewport.SelectMenu.Wall").has_value());
		REQUIRE(UI::ItemProbe::Find("Viewport.SelectMenu.Crate").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.SelectMenu.Far").has_value());
		REQUIRE(editor.ClickProbe("Viewport.SelectMenu.Crate"));
		editor.Frames(2);
		CHECK(editor.Selection() == std::vector<UUID> { crate });

		// Shift+G, Mesh: every cube.
		editor.Press(ImGuiKey_G, middle, ImGuiMod_Shift);
		REQUIRE(editor.ClickProbe("Viewport.SimilarMenu.Mesh"));
		editor.Frames(2);
		CHECK(editor.SelectionIs({ wall, crate, far }));
		CHECK(editor.Selection().back() == crate);

		// A locked entity is not listed.
		editor.Editor.Run("viewport.lock", { { "entities", { UUIDToJson(crate) } } });
		editor.Editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		editor.Click(middle, ImGuiMod_Alt);
		REQUIRE(UI::ItemProbe::Find("Viewport.SelectMenu.Wall").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.SelectMenu.Crate").has_value());
		editor.Press(ImGuiKey_Escape, middle);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Hover picking tints what a click would pick only while nothing is dragged, and never a locked entity")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SelectEditor editor(gpu, "HoverPick");
		// The preference is off by default (Blender has no hover tint): with it off nothing is asked or tinted.
		const UUID wall = editor.AddCube("Wall", glm::vec3(0.0f));
		editor.LookFromFront(10.0f);
		{
			const glm::vec2 over = editor.ToScreen(glm::vec3(0.0f, 0.0f, 0.5f));
			editor.Editor.Harness.MoveMouse(ImVec2(over.x, over.y));
			const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
			editor.FramesUntil([&]() { return std::chrono::steady_clock::now() > until; });
			CHECK(editor.Panel->GetHoverRequestCount() == 0);
			CHECK_FALSE(editor.Panel->GetHoverTarget().IsValid());
		}
		editor.Editor.Run("preferences.set", { { "section", EditorNavigation::c_SettingsSection },
			{ "value", { { EditorNavigation::c_HoverHighlightField, true } } } });
		editor.LookFromFront(10.0f);
		const glm::vec2 middle = editor.ToScreen(glm::vec3(0.0f, 0.0f, 0.5f));
		editor.Editor.Harness.MoveMouse(ImVec2(middle.x, middle.y));
		REQUIRE(editor.FramesUntil([&]() { return editor.Panel->GetHoverTarget() == wall; }));
		// The view draws the tint.
		REQUIRE(editor.FramesUntil([&]() { return editor.Tinted() == 1; }));

		// While a box is dragged: none.
		editor.Drag(middle, middle + glm::vec2(80.0f, 80.0f), ImGuiKey_None, [&]()
		{
			CHECK_FALSE(editor.Panel->GetHoverTarget().IsValid());
			CHECK(editor.Tinted() == 0);
		});
		editor.Editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		editor.Editor.Harness.MoveMouse(ImVec2(middle.x, middle.y));
		REQUIRE(editor.FramesUntil([&]() { return editor.Panel->GetHoverTarget() == wall && editor.Tinted() == 1; }));
		// Selected, it has its outline: no tint over it.
		editor.Editor.Run("selection.set", { { "entities", { UUIDToJson(wall) } } });
		REQUIRE(editor.FramesUntil([&]() { return editor.Tinted() == 0; }));
		CHECK(editor.Panel->GetHoverTarget() == wall);
		editor.Editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		REQUIRE(editor.FramesUntil([&]() { return editor.Tinted() == 1; }));

		// The preference off: no readback, no target, no tint, for several of its intervals (by the clock).
		editor.Editor.Run("preferences.set", { { "section", EditorNavigation::c_SettingsSection },
			{ "value", { { EditorNavigation::c_HoverHighlightField, false } } } });
		const uint64_t requests = editor.Panel->GetHoverRequestCount();
		const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
		editor.FramesUntil([&]()
		{
			editor.Editor.Harness.MoveMouse(ImVec2(middle.x + static_cast<float>(editor.Panel->GetHoverRequestCount() % 2), middle.y));
			return std::chrono::steady_clock::now() > until;
		});
		CHECK_FALSE(editor.Panel->GetHoverTarget().IsValid());
		CHECK(editor.Tinted() == 0);
		CHECK(editor.Panel->GetHoverRequestCount() == requests);
		editor.Editor.Run("preferences.set", { { "section", EditorNavigation::c_SettingsSection },
			{ "value", { { EditorNavigation::c_HoverHighlightField, true } } } });
		REQUIRE(editor.FramesUntil([&]() { return editor.Panel->GetHoverTarget() == wall; }));
		// At rest, the mouse asks nothing more once it knows.
		editor.Frames(2);
		const uint64_t resting = editor.Panel->GetHoverRequestCount();
		const auto restUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
		editor.FramesUntil([&]() { return std::chrono::steady_clock::now() > restUntil; });
		CHECK(editor.Panel->GetHoverRequestCount() == resting);

		editor.Editor.Run("viewport.lock", { { "entities", { UUIDToJson(wall) } } });
		REQUIRE(editor.FramesUntil([&]() { return !editor.Panel->GetHoverTarget().IsValid(); }));
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
