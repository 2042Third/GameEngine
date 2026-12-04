#include <doctest/doctest.h>

#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorPreferences.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/ViewportKeys.h"
#include "Editor/ViewportToolSettings.h"
#include "EditorLayer.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapWindow.h"

#include <Strata/Core/SettingsRegistry.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	void ChoosePreset(HarnessEditor& editor, const char* preset)
	{
		editor.Run("preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection }, { "value", { { EditorKeymapSettings::c_PresetField, preset } } } });
	}

	// The chords of an action as the table draws them: joined, or "Unbound".
	std::string JoinShown(const nlohmann::json& chords)
	{
		std::string text;
		for (const nlohmann::json& chord : chords)
			text += (text.empty() ? "" : ", ") + chord.get<std::string>();
		return text.empty() ? std::string("Unbound") : text;
	}

	// Checks that a table's rows are the command's actions, in its order, and that the rows drawn in the last frame show
	// their chords. Returns how many rows were drawn.
	size_t CheckTable(const KeymapTable* table, const nlohmann::json& listed, std::string_view prefix)
	{
		if (table)
		{
			REQUIRE(table->GetRows().size() == listed["actions"].size());
			for (size_t index = 0; index < table->GetRows().size(); index++)
			{
				const EditorKeymapSettings::Binding& row = table->GetRows()[index];
				const nlohmann::json& action = listed["actions"][index];
				INFO(row.Id);
				CHECK(row.Id == action["id"].get<std::string>());
				CHECK(row.Name == action["name"].get<std::string>());
				CHECK(row.Area == action["area"].get<std::string>());
				CHECK(nlohmann::json(row.Chords) == action["chords"]);
				CHECK(nlohmann::json(row.Keys) == action["keys"]);
			}
		}
		size_t drawn = 0;
		for (const nlohmann::json& action : listed["actions"])
		{
			const std::optional<UI::ItemProbe::Item> row = UI::ItemProbe::Find(std::string(prefix) + ".Row." + action["id"].get<std::string>());
			if (!row)
				continue;
			INFO(action["id"].get<std::string>());
			CHECK(row->Text == JoinShown(action["chords"]));
			drawn++;
		}
		return drawn;
	}

}

TEST_SUITE("Editor.Keymap.Commands")
{
	TEST_CASE("editor.shortcuts lists every action of a preset with its chords, the active preset and no conflicts")
	{
		HarnessEditor editor;
		editor.Frames(1);
		const EditorKeymap& keymap = editor.Context().GetKeymap();
		const nlohmann::json strata = editor.Run("editor.shortcuts", nlohmann::json::object());
		CHECK(strata["preset"] == EditorKeymap::c_StrataPreset);
		CHECK(strata["active"] == EditorKeymap::c_StrataPreset);
		CHECK(strata["presets"] == nlohmann::json({ EditorKeymap::c_StrataPreset, EditorKeymap::c_BlenderPreset }));
		CHECK(strata["conflicts"].empty());
		REQUIRE(strata["actions"].size() == keymap.GetActions().size());
		for (const nlohmann::json& action : strata["actions"])
		{
			INFO(action.dump());
			CHECK(action["chords"].size() == action["keys"].size());
			CHECK_FALSE(action["name"].get<std::string>().empty());
			CHECK_FALSE(action["area"].get<std::string>().empty());
			// The keys read back as the chords they name.
			for (size_t index = 0; index < action["keys"].size(); index++)
			{
				const std::optional<KeyChord> chord = KeyChord::Parse(action["keys"][index].get<std::string>());
				REQUIRE(chord.has_value());
				CHECK(chord->ToDisplayString() == action["chords"][index].get<std::string>());
			}
		}

		// Another preset lists its chords without becoming the active one; search narrows the list.
		const nlohmann::json blender = editor.Run("editor.shortcuts", { { "preset", EditorKeymap::c_BlenderPreset }, { "search", "TOGGLE SNAPPING" } });
		CHECK(blender["preset"] == EditorKeymap::c_BlenderPreset);
		CHECK(blender["active"] == EditorKeymap::c_StrataPreset);
		REQUIRE(blender["actions"].size() == 1);
		CHECK(blender["actions"][0]["id"] == KeymapActions::c_ToggleSnap);
		CHECK(blender["actions"][0]["chords"] == nlohmann::json({ "Shift+Tab" }));
		CHECK(blender["actions"][0]["keys"] == nlohmann::json({ "Shift+Tab" }));
		CHECK(blender["actions"][0]["scope"] == "viewport");
		CHECK(editor.Run("editor.shortcuts", { { "search", "Shift+Tab" } })["actions"].empty());

		// A preference set just before is the active preset.
		ChoosePreset(editor, EditorKeymap::c_BlenderPreset);
		CHECK(editor.Run("editor.shortcuts", nlohmann::json::object())["active"] == EditorKeymap::c_BlenderPreset);
		CHECK(keymap.GetPreset() == EditorKeymap::c_BlenderPreset);

		// Refused without a change: a preset that does not exist.
		const EditorCommandResult missing = editor.Layer->GetCommands().Execute(editor.Context(), "editor.shortcuts", { { "preset", "Maya" } });
		CHECK(missing.ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(keymap.GetPreset() == EditorKeymap::c_BlenderPreset);
	}

	TEST_CASE("The Editor.Keymap preference chooses the preset: Strata until set, a stored one applies, an unknown one is refused")
	{
		SettingsRegistry registry;
		EditorPreferences::RegisterSections(registry);
		EditorPreferences preferences(registry);
		EditorKeymap keymap = EditorKeymap::CreateDefault();
		CHECK_FALSE(EditorKeymapSettings::IsChosen(preferences));
		CHECK(EditorKeymapSettings::GetPreset(preferences) == EditorKeymap::c_StrataPreset);
		CHECK_FALSE(EditorKeymapSettings::ApplyPreset(preferences, keymap));

		std::string error;
		REQUIRE(preferences.Set(EditorKeymapSettings::c_SettingsSection, { { EditorKeymapSettings::c_PresetField, EditorKeymap::c_BlenderPreset } }, &error));
		CHECK(EditorKeymapSettings::IsChosen(preferences));
		CHECK(EditorKeymapSettings::ApplyPreset(preferences, keymap));
		CHECK(keymap.GetPreset() == EditorKeymap::c_BlenderPreset);
		CHECK_FALSE(EditorKeymapSettings::ApplyPreset(preferences, keymap));

		CHECK_FALSE(preferences.Set(EditorKeymapSettings::c_SettingsSection, { { EditorKeymapSettings::c_PresetField, "Maya" } }, &error));
		CHECK_FALSE(error.empty());
		CHECK(EditorKeymapSettings::GetPreset(preferences) == EditorKeymap::c_BlenderPreset);
	}
}

TEST_SUITE("Editor.UI.Keymap.Blender")
{
	TEST_CASE("Blender's Shift+Tab toggles snapping over the Scene view and Shift+Space opens the tool menu; Strata's keys leave both alone")
	{
		ViewportKeys view;
		ViewportToolSettings& tools = view.GetContext().GetViewport().GetToolSettings();
		const bool snap = tools.Snap;
		view.Tap(ImGuiKey_Tab, { ImGuiMod_Shift });
		CHECK(tools.Snap == snap);
		view.Tap(ImGuiKey_Space, { ImGuiMod_Shift });
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.ToolMenu.Move").has_value());

		// Chosen in the preferences, the preset applies from the next frame.
		ChoosePreset(view.GetEditor(), EditorKeymap::c_BlenderPreset);
		view.GetEditor().Frames(1);
		CHECK(view.GetContext().GetKeymap().GetPreset() == EditorKeymap::c_BlenderPreset);
		view.Tap(ImGuiKey_Tab, { ImGuiMod_Shift });
		CHECK(tools.Snap != snap);
		view.Tap(ImGuiKey_Tab, { ImGuiMod_Shift });
		CHECK(tools.Snap == snap);

		// The tool menu opens at the mouse and picks the gizmo.
		tools.Gizmo = GizmoOperation::None;
		view.Tap(ImGuiKey_Space, { ImGuiMod_Shift });
		REQUIRE(UI::ItemProbe::Find("Viewport.ToolMenu.Rotate").has_value());
		REQUIRE(view.GetEditor().Click("Viewport.ToolMenu.Rotate"));
		view.GetEditor().Frames(2);
		CHECK(tools.Gizmo == GizmoOperation::Rotate);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.ToolMenu.Rotate").has_value());

		// The keys are the view's: with the mouse over another panel, Shift+Tab does nothing there.
		ImGuiWindow* hierarchy = view.GetEditor().FindPanelWindow(EditorPanels::c_Hierarchy);
		REQUIRE(hierarchy);
		view.GetEditor().Harness.MoveMouse(ImVec2(hierarchy->Pos.x + hierarchy->Size.x * 0.5f, hierarchy->Pos.y + hierarchy->Size.y * 0.5f));
		view.GetEditor().Frames(2);
		view.Tap(ImGuiKey_Tab, { ImGuiMod_Shift });
		CHECK(tools.Snap == snap);
	}

	TEST_CASE("The launcher asks once which editor the hands know: Blender chooses its keys, Unity and Godot Strata's")
	{
		for (const char* answer : { "Blender", "Unity", "Godot" })
		{
			INFO(answer);
			HarnessEditor editor;
			editor.Frames(2);
			REQUIRE(editor.Layer->IsLauncherShown());
			REQUIRE(UI::ItemProbe::Find("Welcome.Keymap").has_value());
			REQUIRE(editor.Click(std::string("Welcome.Keymap.") + answer));
			editor.Frames(2);
			const std::string expected = std::string(answer) == "Blender" ? EditorKeymap::c_BlenderPreset : EditorKeymap::c_StrataPreset;
			CHECK(editor.Context().GetKeymap().GetPreset() == expected);
			CHECK(EditorKeymapSettings::IsChosen(editor.Context().GetPreferences()));
			CHECK(EditorKeymapSettings::GetPreset(editor.Context().GetPreferences()) == expected);
			// Answered: never asked again.
			CHECK_FALSE(UI::ItemProbe::Find("Welcome.Keymap").has_value());
		}
	}

	TEST_CASE("Help > Keyboard Shortcuts and the Keymap preferences page list what editor.shortcuts lists, and switch the preset at once")
	{
		ViewportKeys view;
		HarnessEditor& editor = view.GetEditor();
		REQUIRE(editor.Click("Menu.Help"));
		editor.Frames(1);
		REQUIRE(editor.Click("Menu.Help.KeyboardShortcuts"));
		REQUIRE(editor.FramesUntil([&editor]() { return editor.Layer->GetKeymapWindow().IsOpen(); }));
		editor.Frames(2);
		const KeymapTable& table = editor.Layer->GetKeymapWindow().GetTable();
		nlohmann::json listed = editor.Run("editor.shortcuts", nlohmann::json::object());
		CHECK(CheckTable(&table, listed, "Keymap") > 10);
		CHECK(UI::ItemProbe::Find("Keymap.Preset")->Text == EditorKeymap::c_StrataPreset);

		// The dialog's preset choice runs preferences.set; the table follows in the next frame.
		REQUIRE(editor.Click("Keymap.Preset"));
		editor.Frames(1);
		REQUIRE(editor.Click("Keymap.Preset.Blender"));
		editor.Frames(2);
		CHECK(EditorKeymapSettings::GetPreset(editor.Context().GetPreferences()) == EditorKeymap::c_BlenderPreset);
		CHECK(editor.Context().GetKeymap().GetPreset() == EditorKeymap::c_BlenderPreset);
		listed = editor.Run("editor.shortcuts", nlohmann::json::object());
		editor.Frames(1);
		CHECK(CheckTable(&table, listed, "Keymap") > 10);

		// The search narrows the rows to the actions whose name, area or chords hold it.
		REQUIRE(editor.ReplaceText("Keymap.Search", "shift+tab"));
		editor.Frames(2);
		REQUIRE(table.GetRows().size() == 1);
		CHECK(table.GetRows()[0].Id == KeymapActions::c_ToggleSnap);
		CHECK(UI::ItemProbe::Find(std::string("Keymap.Row.") + KeymapActions::c_ToggleSnap)->Text == "Shift+Tab");
		REQUIRE(editor.Click("Keymap.Close"));
		editor.Frames(2);
		CHECK_FALSE(editor.Layer->GetKeymapWindow().IsOpen());

		// The preferences page: the same chords, no conflicts, and the preset choice.
		CHECK(editor.Run("editor.showDialog", { { "dialog", "preferences" }, { "section", EditorKeymapSettings::c_SettingsSection } })["section"]
			== EditorKeymapSettings::c_SettingsSection);
		REQUIRE(editor.FramesUntil([&editor]() { return editor.Layer->GetPreferencesDialog().IsOpen(); }));
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Preferences.Keymap.Conflicts")->Text == "0");
		CHECK(UI::ItemProbe::Find("Preferences.Keymap.Preset")->Text == EditorKeymap::c_BlenderPreset);
		CHECK(CheckTable(nullptr, listed, "Preferences.Keymap") >= 3);
		REQUIRE(editor.Click("Preferences.Keymap.Preset"));
		editor.Frames(1);
		REQUIRE(editor.Click("Preferences.Keymap.Preset.Strata"));
		editor.Frames(2);
		CHECK(editor.Context().GetKeymap().GetPreset() == EditorKeymap::c_StrataPreset);
		listed = editor.Run("editor.shortcuts", nlohmann::json::object());
		editor.Frames(1);
		CHECK(CheckTable(nullptr, listed, "Preferences.Keymap") >= 3);

		// editor.showDialog opens the shortcuts too.
		editor.Run("editor.showDialog", { { "dialog", "shortcuts" } });
		CHECK(editor.FramesUntil([&editor]() { return editor.Layer->GetKeymapWindow().IsOpen(); }));
	}
}
