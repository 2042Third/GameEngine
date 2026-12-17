#include <doctest/doctest.h>

#include "Editor/HarnessEditor.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorNotifications.h"
#include "Editor/UndoStack.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Material.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <string>
#include <string_view>

using namespace Strata;

namespace
{

	// An editor with a project holding the material "Materials/Glass.stmat" on an entity, inspected in the Asset tab.
	struct MaterialUndoEditor : Tests::HarnessEditor
	{
		AssetHandle Glass = UUID::Null();

		MaterialUndoEditor()
			: HarnessEditor({ ImVec2(1600.0f, 900.0f), 1.0f })
		{
			Layer->DismissLauncher();
			Frames(2);
			const std::filesystem::path root = Tests::CreateTemporaryDirectory("MaterialUndoUI");
			Run("project.create", { { "directory", FileSystem::ToUTF8(root / "Game") }, { "name", "Game" } });
			Glass = *UUIDFromJson(Run("material.create", { { "path", "Materials/Glass.stmat" }, { "properties", { { "IOR", 1.5 } } } })["asset"]);
			Run("entity.create", { { "name", "Pane" }, { "components", { { "MeshRenderer", { { "Material", UUIDToJson(Glass) } } } } } });
			Context().SetInspectedAsset(Glass);
			Run("editor.showPanel", { { "panel", "AssetInspector" } });
			Frames(4);
		}

		UI::ItemProbe::Item Probe(std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key), " in the last frame");
			return *item;
		}

		MaterialProperties Loaded()
		{
			const Ref<Material> material = AssetManager::GetAsset<Material>(Glass);
			REQUIRE(material);
			return material->GetProperties();
		}

		// Scrolls the Asset tab with the wheel, as a person does, until the field lies within it; returns its center.
		ImVec2 ScrollTo(std::string_view probeKey)
		{
			ImGuiWindow* panel = FindPanelWindow(EditorPanels::c_AssetInspector);
			REQUIRE(panel);
			for (int attempt = 0; attempt < 40; attempt++)
			{
				const UI::ItemProbe::Item field = Probe(probeKey);
				if (field.Min.y >= panel->InnerRect.Min.y && field.Max.y <= panel->InnerRect.Max.y)
					return ImVec2((field.Min.x + field.Max.x) * 0.5f, (field.Min.y + field.Max.y) * 0.5f);
				Harness.MoveMouse(ImVec2((panel->InnerRect.Min.x + panel->InnerRect.Max.x) * 0.5f, (panel->InnerRect.Min.y + panel->InnerRect.Max.y) * 0.5f));
				Frames(1);
				Harness.ScrollMouse(field.Min.y < panel->InnerRect.Min.y ? 1.0f : -1.0f);
				Frames(2);
			}
			FAIL("The Asset tab did not scroll ", std::string(probeKey), " into view");
			return {};
		}

		// Drags the field to the right by `pixels` over `steps` frames, one press and one release.
		void Drag(std::string_view probeKey, float pixels, int steps)
		{
			const ImVec2 start = ScrollTo(probeKey);
			Harness.MoveMouse(start);
			Frames(2);
			Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			Frames(1);
			for (int step = 1; step <= steps; step++)
			{
				Harness.MoveMouse(ImVec2(start.x + pixels * static_cast<float>(step) / static_cast<float>(steps), start.y));
				Frames(1);
			}
			Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			Frames(2);
		}

		// Clicks the field (a click without movement types into it), types the text in place of its value and presses Enter.
		void Type(std::string_view probeKey, std::string_view text)
		{
			ClickAt(ScrollTo(probeKey));
			Harness.SetKey(ImGuiMod_Ctrl, true);
			Harness.SetKey(ImGuiKey_A, true);
			Frames(1);
			Harness.SetKey(ImGuiKey_A, false);
			Harness.SetKey(ImGuiMod_Ctrl, false);
			Frames(1);
			Harness.TypeText(text);
			Frames(1);
			Harness.SetKey(ImGuiKey_Enter, true);
			Frames(1);
			Harness.SetKey(ImGuiKey_Enter, false);
			Frames(2);
		}

		void PressChord(ImGuiKey key, bool shift = false)
		{
			Harness.SetKey(ImGuiMod_Ctrl, true);
			if (shift)
				Harness.SetKey(ImGuiMod_Shift, true);
			Harness.SetKey(key, true);
			Frames(1);
			Harness.SetKey(key, false);
			if (shift)
				Harness.SetKey(ImGuiMod_Shift, false);
			Harness.SetKey(ImGuiMod_Ctrl, false);
			Frames(2);
		}

		// Opens the Edit menu and clicks its Undo or Redo item, which must be enabled and name the step.
		void ClickEditMenu(std::string_view item, std::string_view label)
		{
			REQUIRE(Click("Menu.Edit"));
			Frames(1);
			const UI::ItemProbe::Item probe = Probe(item);
			CHECK(probe.Enabled);
			CHECK(probe.Text == label);
			REQUIRE(Click(item));
			Frames(2);
		}

		size_t HistorySize() { return Context().GetUndoStack().GetHistory().size(); }

		// A drag of the IOR and a typed Metallic: one step each, which Ctrl+Z takes back and Ctrl+Y redoes, at once.
		void CheckDragAndTypedEdits()
		{
			const size_t history = HistorySize();
			const float ior = Loaded().IOR;
			Drag("AssetInspector.Material.IOR", 120.0f, 12);
			const float dragged = Loaded().IOR;
			INFO("IOR before ", ior, ", after the drag ", dragged);
			CHECK(dragged > ior);
			CHECK(HistorySize() == history + 1);
			CHECK(Context().GetUndoStack().GetUndoName() == "Edit Glass IOR");
			CHECK(Context().CanUndo());

			PressChord(ImGuiKey_Z);
			CHECK(Loaded().IOR == ior);
			CHECK(Probe("AssetInspector.Material.IOR").Text == "1.5");
			PressChord(ImGuiKey_Y);
			CHECK(Loaded().IOR == dragged);

			Type("AssetInspector.Material.Metallic", "0.75");
			CHECK(Loaded().Metallic == 0.75f);
			CHECK(HistorySize() == history + 2);
			CHECK(Context().GetUndoStack().GetUndoName() == "Edit Glass Metallic");
			PressChord(ImGuiKey_Z);
			CHECK(Loaded().Metallic == 0.0f);
			CHECK(Loaded().IOR == dragged);
			PressChord(ImGuiKey_Z);
			CHECK(Loaded().IOR == ior);
			PressChord(ImGuiKey_Y);
			PressChord(ImGuiKey_Y);
			CHECK(Loaded().IOR == dragged);
			CHECK(Loaded().Metallic == 0.75f);
			CHECK(HistorySize() == history + 2);
		}
	};

}

TEST_SUITE("Editor.UI.AssetInspector.MaterialUndo")
{
	TEST_CASE("A drag and a typed value in a material's Asset tab are one undo step each, which Ctrl+Z takes back and Ctrl+Y redoes")
	{
		MaterialUndoEditor editor;
		editor.Run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		editor.CheckDragAndTypedEdits();
		// Asset steps never make the scene unsaved.
		CHECK_FALSE(editor.Context().IsSceneModified());
	}

	TEST_CASE("While the game plays, a material's edits are taken back by Ctrl+Z and redone by Ctrl+Y, and scene steps wait for play to stop")
	{
		MaterialUndoEditor editor;
		// The toolbar's Play, as the person starts the game: the Game view comes forward with the keyboard.
		REQUIRE(editor.Click("Toolbar.Play"));
		editor.Frames(2);
		REQUIRE(editor.Context().IsPlaying());
		const UndoStack& undo = editor.Context().GetUndoStack();

		// While the running game has the keyboard (Play gives it to the Game view), Ctrl+Z is the game's key: an agent's
		// material.set stays.
		editor.Run("material.set", { { "material", UUIDToJson(editor.Glass) }, { "properties", { { "Roughness", 0.9 } } } });
		editor.Frames(2);
		REQUIRE(editor.Context().IsGameInputActive());
		const size_t position = undo.GetPosition();
		editor.PressChord(ImGuiKey_Z);
		CHECK(editor.Loaded().Roughness == 0.9f);
		CHECK(undo.GetPosition() == position);
		// With the keyboard in the Scene view, Ctrl+Z takes the step back and Ctrl+Shift+Z (Blender's redo) puts it back.
		editor.Layer->GetPanels().Focus(EditorPanels::c_Viewport);
		editor.Frames(3);
		REQUIRE_FALSE(editor.Context().IsGameInputActive());
		editor.PressChord(ImGuiKey_Z);
		CHECK(editor.Loaded().Roughness == 0.5f);
		CHECK(undo.GetPosition() == position - 1);
		editor.PressChord(ImGuiKey_Z, true);
		CHECK(editor.Loaded().Roughness == 0.9f);
		CHECK(undo.GetPosition() == position);

		// A drag and a typed value in the Asset tab.
		editor.CheckDragAndTypedEdits();
		const float dragged = editor.Loaded().IOR;

		// The Edit menu names the step and takes it back and redoes it.
		editor.ClickEditMenu("Menu.Edit.Undo", "Undo Edit Glass Metallic");
		CHECK(editor.Loaded().Metallic == 0.0f);
		editor.ClickEditMenu("Menu.Edit.Redo", "Redo Edit Glass Metallic");
		CHECK(editor.Loaded().Metallic == 0.75f);
		CHECK(editor.Loaded().IOR == dragged);

		// Under the material's steps lies the pane's creation, a step of the edited scene: it waits until play stops.
		editor.PressChord(ImGuiKey_Z);
		editor.PressChord(ImGuiKey_Z);
		editor.PressChord(ImGuiKey_Z);
		CHECK(editor.Loaded().IOR == 1.5f);
		CHECK(editor.Loaded().Roughness == 0.5f);
		CHECK_FALSE(editor.Context().CanUndo());
		// Ctrl+Z for it says so, naming the step, instead of doing nothing.
		editor.Context().GetNotifications().Clear();
		editor.PressChord(ImGuiKey_Z);
		CHECK(static_cast<bool>(editor.Context().GetEditScene()->FindEntityByName("Pane")));
		REQUIRE(editor.Context().GetNotifications().GetActive().size() == 1);
		const EditorNotification& notice = editor.Context().GetNotifications().GetActive().front();
		CHECK(notice.Title == "Undo waits until you stop the game");
		CHECK(notice.Message.find("Undo of 'Create 'Pane'' waits until play stops") != std::string::npos);
		// The Edit menu shows it greyed.
		REQUIRE(editor.Click("Menu.Edit"));
		editor.Frames(1);
		CHECK_FALSE(editor.Probe("Menu.Edit.Undo").Enabled);
		CHECK(editor.Probe("Menu.Edit.Undo").Text == "Undo Create 'Pane'");
		CHECK(editor.Probe("Menu.Edit.Redo").Enabled);
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(2);

		editor.Run("play.stop");
		editor.Frames(2);
		// The material keeps what was undone in play.
		CHECK(editor.Loaded().IOR == 1.5f);
		editor.PressChord(ImGuiKey_Z);
		CHECK_FALSE(static_cast<bool>(editor.Context().GetEditScene()->FindEntityByName("Pane")));
	}
}
