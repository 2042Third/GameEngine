#include <doctest/doctest.h>

#include "Editor/CommandJournal.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorPreferences.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/KeymapHints.h"
#include "Editor/ViewportKeys.h"
#include "Editor/ViewportToolSettings.h"
#include "EditorLayer.h"
#include "Panels/ViewportPanel.h"
#include "TestHelpers.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapWindow.h"
#include "UI/PreferencesDialog.h"
#include "UI/Theme.h"

#include <Strata/Core/SettingsRegistry.h>
#include <Strata/Math/Math.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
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
			// The action's name fits its cell: no name is cut.
			const std::optional<UI::ItemProbe::Item> name = UI::ItemProbe::Find(std::string(prefix) + ".Action." + action["id"].get<std::string>());
			REQUIRE(name);
			CHECK(name->Text == action["name"].get<std::string>());
			CHECK(ImGui::CalcTextSize(name->Text.c_str()).x <= name->Max.x - name->Min.x + 0.5f);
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
		CHECK_FALSE(blender.contains("markdown"));
		// markdown adds the manual's table of the whole preset.
		const nlohmann::json table = editor.Run("editor.shortcuts", { { "preset", EditorKeymap::c_BlenderPreset }, { "markdown", true } });
		CHECK(table["markdown"] == EditorKeymapSettings::FormatMarkdownTable(keymap, EditorKeymap::c_BlenderPreset));

		// A preference set just before is the active preset; the query changes nothing (the next frame applies the choice).
		ChoosePreset(editor, EditorKeymap::c_BlenderPreset);
		const uint64_t version = keymap.GetVersion();
		CHECK(editor.Run("editor.shortcuts", nlohmann::json::object())["active"] == EditorKeymap::c_BlenderPreset);
		CHECK(keymap.GetVersion() == version);
		CHECK(keymap.GetPreset() == EditorKeymap::c_StrataPreset);
		editor.Frames(1);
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
			// Answered: never asked again, and the launcher says what the answer chose.
			CHECK_FALSE(UI::ItemProbe::Find("Welcome.Keymap").has_value());
			const std::optional<UI::ItemProbe::Item> note = UI::ItemProbe::Find("Welcome.Keymap.Answer");
			REQUIRE(note.has_value());
			CHECK(note->Text.starts_with(expected == EditorKeymap::c_BlenderPreset ? "Blender keys are on" : "Strata's keys are on"));
		}
	}

	TEST_CASE("The Preferences dialog opens large enough for a dozen keymap rows with whole names at 100% and 150%, and resizes")
	{
		for (const ImGuiHarness::Specification& specification : { ImGuiHarness::Specification { ImVec2(1920.0f, 1080.0f), 1.0f },
			ImGuiHarness::Specification { ImVec2(2400.0f, 1350.0f), 1.5f }, ImGuiHarness::Specification { ImVec2(1280.0f, 720.0f), 1.5f } })
		{
			INFO("UI scale ", specification.ContentScale, " at ", specification.DisplaySize.x, " x ", specification.DisplaySize.y);
			// A small window at 150% has no room for a dozen rows: there the dialog only has to fit, its Close button inside.
			const bool roomy = specification.DisplaySize.y >= 1080.0f;
			ViewportKeys view(specification);
			HarnessEditor& editor = view.GetEditor();
			editor.Run("editor.showDialog", { { "dialog", "preferences" }, { "section", EditorKeymapSettings::c_SettingsSection } });
			REQUIRE(editor.FramesUntil([&editor]() { return editor.Layer->GetPreferencesDialog().IsOpen(); }));
			editor.Frames(2);
			const nlohmann::json listed = editor.Run("editor.shortcuts", nlohmann::json::object());
			editor.Frames(1);
			const size_t rows = CheckTable(nullptr, listed, "Preferences.Keymap");
			if (roomy)
				CHECK(rows >= 12);
			const ImGuiWindow* window = ImGui::FindWindowByName(PreferencesDialog::c_Popup);
			REQUIRE(window);
			const ImGuiViewport* viewport = ImGui::GetMainViewport();
			const auto checkInside = [&]()
			{
				CHECK(window->Pos.x >= viewport->WorkPos.x - 0.5f);
				CHECK(window->Pos.y >= viewport->WorkPos.y - 0.5f);
				CHECK(window->Pos.x + window->Size.x <= viewport->WorkPos.x + viewport->WorkSize.x + 0.5f);
				CHECK(window->Pos.y + window->Size.y <= viewport->WorkPos.y + viewport->WorkSize.y + 0.5f);
				const std::optional<UI::ItemProbe::Item> close = UI::ItemProbe::Find("Preferences.Close");
				REQUIRE(close);
				CHECK(close->Min.x >= window->Pos.x);
				CHECK(close->Min.y >= window->Pos.y);
				CHECK(close->Max.x <= window->Pos.x + window->Size.x);
				CHECK(close->Max.y <= window->Pos.y + window->Size.y);
			};
			checkInside();
			// Only the table scrolls: the page around it fits the dialog, so there is one scrollbar, not two.
			if (roomy)
			{
				for (const ImGuiWindow* child : ImGui::GetCurrentContext()->Windows)
				{
					// The page's own child, not the table's inside it (whose name continues after the page's).
					const std::string_view name(child->Name);
					const size_t page = name.find("/##Page_");
					if (child->RootWindow == window && child->Active && page != std::string_view::npos && name.find('/', page + 1) == std::string_view::npos)
						CHECK(child->ScrollMax.y < 1.0f);
				}
			}

			// Its bottom right corner resizes it: a drag up and left shows fewer rows, a drag past its smallest size stops there.
			const ImVec2 size = window->Size;
			const ImVec2 corner(window->Pos.x + window->Size.x - 2.0f, window->Pos.y + window->Size.y - 2.0f);
			const auto dragCorner = [&](const ImVec2& from, const ImVec2& by)
			{
				editor.Harness.MoveMouse(from);
				editor.Frames(2);
				editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
				editor.Frames(1);
				for (int step = 1; step <= 4; step++)
				{
					editor.Harness.MoveMouse(ImVec2(from.x + by.x * 0.25f * static_cast<float>(step), from.y + by.y * 0.25f * static_cast<float>(step)));
					editor.Frames(1);
				}
				editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
				editor.Frames(2);
			};
			if (roomy)
			{
				dragCorner(corner, ImVec2(-160.0f, -160.0f));
				CHECK(window->Size.x < size.x - 100.0f);
				CHECK(window->Size.y < size.y - 100.0f);
				CHECK(CheckTable(nullptr, listed, "Preferences.Keymap") < rows);
			}
			const ImVec2 resized = window->Size;
			const ImGuiStyle& style = ImGui::GetStyle();
			// The body text's height, as the dialog measures it in its frame.
			const float fontSize = style.FontSizeBase * style.FontScaleMain * style.FontScaleDpi;
			dragCorner(ImVec2(window->Pos.x + window->Size.x - 2.0f, window->Pos.y + window->Size.y - 2.0f), ImVec2(-window->Size.x, -window->Size.y));
			// The smallest size is the content's 46 x 26 text heights plus the frame, or the whole work area when that is smaller.
			CHECK(window->Size.x >= std::min(46.0f * fontSize, viewport->WorkSize.x) - 0.5f);
			CHECK(window->Size.y >= std::min(26.0f * fontSize, viewport->WorkSize.y) - 0.5f);
			checkInside();

			// Closed and opened again, it keeps the size the person gave it.
			const ImVec2 smallest = window->Size;
			if (roomy)
				CHECK(smallest.x < resized.x);
			REQUIRE(editor.Click("Preferences.Close"));
			editor.Frames(2);
			REQUIRE_FALSE(editor.Layer->GetPreferencesDialog().IsOpen());
			editor.Run("editor.showDialog", { { "dialog", "preferences" }, { "section", EditorKeymapSettings::c_SettingsSection } });
			REQUIRE(editor.FramesUntil([&editor]() { return editor.Layer->GetPreferencesDialog().IsOpen(); }));
			editor.Frames(2);
			const ImGuiWindow* reopened = ImGui::FindWindowByName(PreferencesDialog::c_Popup);
			REQUIRE(reopened);
			CHECK(reopened->Size.x == doctest::Approx(smallest.x));
			CHECK(reopened->Size.y == doctest::Approx(smallest.y));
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
		// Most of the window's height: a couple of dozen rows at 1080p, not a dozen.
		CHECK(CheckTable(&table, listed, "Keymap") >= 24);
		CHECK(UI::ItemProbe::Find("Keymap.Preset")->Text == EditorKeymap::c_StrataPreset);
		// Blender's axes belong to its preset: Strata's offers no such choice.
		CHECK_FALSE(UI::ItemProbe::Find("Keymap.BlenderAxisKeys").has_value());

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
		// The dialog opens large enough for a dozen rows at least, every name whole.
		CHECK(CheckTable(nullptr, listed, "Preferences.Keymap") >= 12);

		// Blender's axes are on by default with its preset; the page turns them off through preferences.set.
		const EditorPreferences& preferences = editor.Context().GetPreferences();
		CHECK(EditorKeymapSettings::UsesBlenderAxisKeys(preferences, editor.Context().GetKeymap()));
		CHECK(UI::ItemProbe::Find("Preferences.Keymap.BlenderAxisKeys")->Text == "on");
		// Beside it, in view without hovering: what the box does not change.
		const std::optional<UI::ItemProbe::Item> note = UI::ItemProbe::Find("Preferences.Keymap.BlenderAxisKeys.Note");
		REQUIRE(note.has_value());
		CHECK(note->Text == "Inspector and gizmo stay Y-up");
		REQUIRE(editor.Click("Preferences.Keymap.BlenderAxisKeys"));
		editor.Frames(2);
		CHECK_FALSE(EditorKeymapSettings::UsesBlenderAxisKeys(preferences, editor.Context().GetKeymap()));
		CHECK(UI::ItemProbe::Find("Preferences.Keymap.BlenderAxisKeys")->Text == "off");
		CHECK(UI::ItemProbe::Find("Preferences.Keymap.BlenderAxisKeys.Note")->Text == "G Y lifts, as in Strata");
		CHECK(editor.Run("preferences.get", { { "section", EditorKeymapSettings::c_SettingsSection } })["sections"][0]["value"]
			== nlohmann::json({ { EditorKeymapSettings::c_PresetField, EditorKeymap::c_BlenderPreset }, { EditorKeymapSettings::c_BlenderAxisKeysField, false } }));

		// Choosing another preset keeps the choice for when Blender's comes back.
		REQUIRE(editor.Click("Preferences.Keymap.Preset"));
		editor.Frames(1);
		REQUIRE(editor.Click("Preferences.Keymap.Preset.Strata"));
		editor.Frames(2);
		CHECK(editor.Context().GetKeymap().GetPreset() == EditorKeymap::c_StrataPreset);
		CHECK_FALSE(UI::ItemProbe::Find("Preferences.Keymap.BlenderAxisKeys").has_value());
		CHECK(editor.Run("preferences.get", { { "section", EditorKeymapSettings::c_SettingsSection } })["sections"][0]["value"]
			== nlohmann::json({ { EditorKeymapSettings::c_PresetField, EditorKeymap::c_StrataPreset }, { EditorKeymapSettings::c_BlenderAxisKeysField, false } }));
		listed = editor.Run("editor.shortcuts", nlohmann::json::object());
		editor.Frames(1);
		CHECK(CheckTable(nullptr, listed, "Preferences.Keymap") >= 12);

		// editor.showDialog opens the shortcuts too.
		editor.Run("editor.showDialog", { { "dialog", "shortcuts" } });
		CHECK(editor.FramesUntil([&editor]() { return editor.Layer->GetKeymapWindow().IsOpen(); }));
	}
}

namespace
{

	// The Scene view of ViewportKeys with Blender's keys, and the target entity's transform.
	class BlenderView
	{
	public:
		BlenderView()
		{
			ChoosePreset(m_View.GetEditor(), EditorKeymap::c_BlenderPreset);
			m_View.GetEditor().Frames(1);
			REQUIRE(m_View.GetContext().GetKeymap().GetPreset() == EditorKeymap::c_BlenderPreset);
			m_View.Hover();
		}

		ViewportKeys& GetView() { return m_View; }
		HarnessEditor& GetEditor() { return m_View.GetEditor(); }
		EditorContext& GetContext() { return m_View.GetContext(); }

		Entity GetEntity()
		{
			const std::optional<UUID> id = UUIDFromJson(m_View.GetEntity());
			REQUIRE(id.has_value());
			Entity entity = GetContext().GetActiveScene()->GetEntityByUUID(*id);
			REQUIRE(entity);
			return entity;
		}

		TransformComponent GetTransform() { return GetEntity().GetComponent<TransformComponent>(); }

		// The header strip's text in the last frame; empty when no transform runs.
		std::string GetHeader()
		{
			const std::optional<UI::ItemProbe::Item> header = UI::ItemProbe::Find("Viewport.ModalHeader");
			return header ? header->Text : std::string();
		}

		size_t GetUndoCount() { return GetContext().GetUndoStack().GetHistory().size(); }

		void Type(std::string_view text)
		{
			GetEditor().Harness.TypeText(text);
			GetEditor().Frames(2);
		}

		void MoveBy(const glm::vec2& offset)
		{
			const ImVec2 point = m_View.GetPoint();
			GetEditor().Harness.MoveMouse(ImVec2(point.x + offset.x, point.y + offset.y));
			GetEditor().Frames(2);
		}

		void Press(ImGuiMouseButton button)
		{
			GetEditor().Harness.SetMouseButton(button, true);
			GetEditor().Frames(1);
			GetEditor().Harness.SetMouseButton(button, false);
			GetEditor().Frames(2);
		}
	private:
		ViewportKeys m_View;
	};

	// How many times the editor's journal recorded the command.
	size_t CountRuns(HarnessEditor& editor, std::string_view command)
	{
		const std::deque<CommandJournalEntry>& entries = editor.Context().GetJournal().GetEntries();
		return static_cast<size_t>(std::count_if(entries.begin(), entries.end(), [command](const CommandJournalEntry& entry) { return entry.Command == command; }));
	}

	// How many vertices of the Scene view's window are drawn in the color and lie outside the view's image.
	size_t CountVerticesOutsideImage(HarnessEditor& editor, ViewportPanel& panel, const ImVec4& color)
	{
		const ImGuiWindow* window = editor.FindPanelWindow(EditorPanels::c_Viewport);
		REQUIRE(window);
		const ImU32 packed = ImGui::GetColorU32(color);
		const ViewportImageArea& image = panel.GetImageArea();
		size_t count = 0;
		for (const ImDrawVert& vertex : window->DrawList->VtxBuffer)
		{
			const bool outside = vertex.pos.x < image.Min.x || vertex.pos.y < image.Min.y || vertex.pos.x > image.Min.x + image.Size.x
				|| vertex.pos.y > image.Min.y + image.Size.y;
			if (vertex.col == packed && outside)
				count++;
		}
		return count;
	}

}

TEST_SUITE("Editor.UI.Gizmo.Modal")
{
	TEST_CASE("G X 2 Enter moves the selection two along X with the header strip saying so; Strata's keys start nothing")
	{
		BlenderView blender;
		ViewportKeys& view = blender.GetView();
		const glm::vec3 start = blender.GetTransform().Translation;
		const size_t steps = blender.GetUndoCount();

		view.Tap(ImGuiKey_G);
		CHECK(blender.GetHeader() == "Move: Strata X 0, Y (up) 0, Z 0 m");
		view.Tap(ImGuiKey_X);
		CHECK(blender.GetHeader() == "Move X: 0 m");
		blender.Type("2");
		CHECK(blender.GetHeader() == "Move X: 2 m");
		CHECK(blender.GetTransform().Translation.x == doctest::Approx(start.x + 2.0f));
		view.Tap(ImGuiKey_Enter);
		CHECK(blender.GetHeader().empty());
		CHECK(blender.GetTransform().Translation.x == doctest::Approx(start.x + 2.0f));
		CHECK(blender.GetTransform().Translation.y == doctest::Approx(start.y));
		CHECK(blender.GetUndoCount() == steps + 1);

		// R Z 90 turns it a quarter about the vertical (Blender's Z is Strata's Y); S 0.5 halves it; each is one step.
		view.Tap(ImGuiKey_R);
		view.Tap(ImGuiKey_Z);
		blender.Type("90");
		CHECK(blender.GetHeader() == "Rotate Z (up) = Strata Y: 90\xc2\xb0");
		view.Tap(ImGuiKey_KeypadEnter);
		CHECK(Math::IsNearlyEqual(blender.GetTransform().Rotation * glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f), 1e-4f));
		view.Tap(ImGuiKey_S);
		blender.Type("0.5");
		view.Tap(ImGuiKey_Enter);
		CHECK(Math::IsNearlyEqual(blender.GetTransform().Scale, glm::vec3(0.5f), 1e-5f));
		CHECK(blender.GetUndoCount() == steps + 3);

		// Shift+Z keeps a mouse move at its height: Blender's XY plane, Strata's XZ.
		const glm::vec3 before = blender.GetTransform().Translation;
		view.Tap(ImGuiKey_G);
		view.Tap(ImGuiKey_Z, { ImGuiMod_Shift });
		CHECK(blender.GetHeader().starts_with("Move XY = Strata X and -Z: "));
		blender.MoveBy(glm::vec2(80.0f, 50.0f));
		view.Tap(ImGuiKey_Enter);
		CHECK(blender.GetTransform().Translation.y == doctest::Approx(before.y));
		const glm::vec3 slid = blender.GetTransform().Translation - before;
		CHECK(glm::length(glm::vec2(slid.x, slid.z)) > 0.01f);

		// Strata's keys have no modal transform: G does nothing there.
		ChoosePreset(blender.GetEditor(), EditorKeymap::c_StrataPreset);
		view.Hover();
		REQUIRE(blender.GetContext().GetKeymap().GetPreset() == EditorKeymap::c_StrataPreset);
		view.Tap(ImGuiKey_G);
		CHECK(blender.GetHeader().empty());
	}

	TEST_CASE("R R turns the selection with the trackball about both of the view's axes, R again turns about one; Esc puts it back")
	{
		BlenderView blender;
		ViewportKeys& view = blender.GetView();
		const glm::quat start = blender.GetTransform().Rotation;
		const glm::vec3 right = view.GetCamera().GetRight();
		const glm::vec3 up = view.GetCamera().GetUp();

		view.Tap(ImGuiKey_R);
		CHECK(blender.GetHeader().starts_with("Rotate"));
		view.Tap(ImGuiKey_R);
		CHECK(blender.GetHeader().starts_with("Trackball (the mouse turns it): 0"));
		// Across and down: turns about the view's vertical and its horizontal, both.
		blender.MoveBy(glm::vec2(40.0f, 30.0f));
		CHECK(blender.GetHeader() == "Trackball (the mouse turns it): 20\xc2\xb0, 15\xc2\xb0");
		const glm::quat turned = blender.GetTransform().Rotation * glm::inverse(start);
		const glm::quat expected = glm::angleAxis(glm::radians(15.0f), right) * glm::angleAxis(glm::radians(20.0f), up);
		CHECK(Math::IsNearlyEqual(turned, expected, 1e-3f));
		// R again: a rotation about the view's axis, as before; Esc puts everything back.
		view.Tap(ImGuiKey_R);
		CHECK(blender.GetHeader().starts_with("Rotate"));
		view.Tap(ImGuiKey_R);
		CHECK(blender.GetHeader().starts_with("Trackball"));
		view.Tap(ImGuiKey_Escape);
		CHECK(blender.GetHeader().empty());
		CHECK(Math::IsNearlyEqual(blender.GetTransform().Rotation, start));

		// Confirmed, it is one undo step.
		const size_t steps = blender.GetUndoCount();
		view.Hover();
		view.Tap(ImGuiKey_R);
		view.Tap(ImGuiKey_R);
		blender.MoveBy(glm::vec2(-30.0f, 0.0f));
		view.Tap(ImGuiKey_Enter);
		CHECK(blender.GetUndoCount() == steps + 1);
		CHECK_FALSE(Math::IsNearlyEqual(blender.GetTransform().Rotation, start));
	}

	TEST_CASE("In the quad view at 150%, the header of the longest Blender-axis move stays clear of every view's name label and inside its view")
	{
		ViewportKeys view(ImGuiHarness::Specification { ImVec2(2400.0f, 1350.0f), 1.5f });
		HarnessEditor& editor = view.GetEditor();
		ChoosePreset(editor, EditorKeymap::c_BlenderPreset);
		editor.Run("viewport.setLayout", { { "layout", "quad" } });
		editor.Frames(3);
		for (uint32_t slot = 1; slot <= 4; slot++)
		{
			CAPTURE(slot);
			const ViewportImageArea image = view.GetPanel().GetImageArea(slot);
			REQUIRE(image.Size.x > 0.0f);
			editor.Harness.MoveMouse(ImVec2(image.Min.x + image.Size.x * 0.6f, image.Min.y + image.Size.y * 0.6f));
			editor.Frames(2);
			// G, Shift+Z twice (the selection's own ground plane) and a typed amount: "Move Local XY = Strata Local X and -Z: -1.25 m".
			view.Tap(ImGuiKey_G);
			view.Tap(ImGuiKey_Z, { ImGuiMod_Shift });
			view.Tap(ImGuiKey_Z, { ImGuiMod_Shift });
			editor.Harness.TypeText("-1.25");
			editor.Frames(2);
			const std::optional<UI::ItemProbe::Item> header = UI::ItemProbe::Find("Viewport.ModalHeader");
			REQUIRE(header.has_value());
			CHECK(header->Text.starts_with("Move Local XY = Strata Local X and -Z: "));
			const std::optional<UI::ItemProbe::Item> text = UI::ItemProbe::Find("Viewport.ModalHeaderText");
			const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find(fmt::format("Viewport.Label.{}", slot));
			REQUIRE(text.has_value());
			REQUIRE(label.has_value());
			// Beside the label or on a line below it, never under it, and whole within the view.
			CHECK((text->Min.x >= label->Max.x || text->Min.y >= label->Max.y));
			CHECK(text->Min.x >= image.Min.x);
			CHECK(text->Max.x <= image.Min.x + image.Size.x);
			view.Tap(ImGuiKey_Escape);
			CHECK_FALSE(UI::ItemProbe::Find("Viewport.ModalHeader").has_value());
		}
	}

	TEST_CASE("In the orthographic Front view Blender's G Z follows the mouse up the screen; with Blender's axes off, Z is Strata's")
	{
		BlenderView blender;
		ViewportKeys& view = blender.GetView();
		HarnessEditor& editor = blender.GetEditor();
		view.GetCamera().SetAxisView(SceneViewAxis::Front);
		editor.Frames(2);
		REQUIRE(view.GetCamera().IsOrthographic());
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const glm::vec3 start = blender.GetTransform().Translation;

		// G Z, then the mouse up the screen: the selection goes up with it, along the green (Strata's Y) line.
		view.Hover();
		view.Tap(ImGuiKey_G);
		view.Tap(ImGuiKey_Z);
		CHECK(blender.GetHeader().starts_with("Move Z (up) = Strata Y: "));
		// The header's text clears the view's name and menu in its top left corner.
		const std::optional<UI::ItemProbe::Item> headerText = UI::ItemProbe::Find("Viewport.ModalHeaderText");
		const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find("Viewport.Label.1");
		REQUIRE(headerText.has_value());
		REQUIRE(label.has_value());
		CHECK(headerText->Min.x > label->Max.x);
		CHECK(CountVerticesOutsideImage(editor, view.GetPanel(), colors.AxisY) > 0);
		CHECK(CountVerticesOutsideImage(editor, view.GetPanel(), colors.AxisZ) == 0);
		blender.MoveBy(glm::vec2(0.0f, -80.0f));
		view.Tap(ImGuiKey_Enter);
		const glm::vec3 lifted = blender.GetTransform().Translation;
		CHECK(lifted.y > start.y + 0.1f);
		CHECK(lifted.x == doctest::Approx(start.x));
		CHECK(lifted.z == doctest::Approx(start.z));

		// Turned off, the keys name Strata's axes as before: Z looks along the view, so the mouse moves nothing.
		const EditorPreferences& preferences = editor.Context().GetPreferences();
		editor.Run("preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection },
			{ "value", EditorKeymapSettings::WithField(preferences, EditorKeymapSettings::c_BlenderAxisKeysField, false) } });
		editor.Frames(1);
		REQUIRE(blender.GetContext().GetKeymap().GetPreset() == EditorKeymap::c_BlenderPreset);
		view.Hover();
		view.Tap(ImGuiKey_G);
		view.Tap(ImGuiKey_Z);
		CHECK(blender.GetHeader() == "Move Z (front): 0 m");
		blender.MoveBy(glm::vec2(0.0f, -80.0f));
		CHECK(blender.GetHeader() == "Move Z (front): 0 m");
		view.Tap(ImGuiKey_Escape);
		CHECK(blender.GetTransform().Translation == lifted);
	}

	TEST_CASE("A running move writes nothing while the mouse holds still, and its lines cross the whole view")
	{
		BlenderView blender;
		ViewportKeys& view = blender.GetView();
		HarnessEditor& editor = blender.GetEditor();
		const Scene& scene = *blender.GetContext().GetActiveScene();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		CHECK(CountVerticesOutsideImage(editor, view.GetPanel(), colors.AxisX) == 0);

		view.Tap(ImGuiKey_G);
		view.Tap(ImGuiKey_X);
		blender.MoveBy(glm::vec2(70.0f, 20.0f));
		const uint64_t transforms = scene.GetTransformsVersion();
		const size_t steps = blender.GetUndoCount();
		const glm::vec3 moved = blender.GetTransform().Translation;
		editor.Frames(6);
		CHECK(scene.GetTransformsVersion() == transforms);
		CHECK(blender.GetUndoCount() == steps);
		CHECK(blender.GetTransform().Translation == moved);

		// X's line runs through the pivot across the whole view (its ends lie beyond the image, which clips it); the header
		// strip spans the image's width.
		CHECK(CountVerticesOutsideImage(editor, view.GetPanel(), colors.AxisX) > 0);
		CHECK(CountVerticesOutsideImage(editor, view.GetPanel(), colors.AxisY) == 0);
		const std::optional<UI::ItemProbe::Item> header = UI::ItemProbe::Find("Viewport.ModalHeader");
		REQUIRE(header.has_value());
		const ViewportImageArea& image = view.GetPanel().GetImageArea();
		CHECK(header->Min.x == doctest::Approx(image.Min.x));
		CHECK(header->Max.x == doctest::Approx(image.Min.x + image.Size.x));
		CHECK(header->Min.y == doctest::Approx(image.Min.y));

		// Shift+Z: the ground plane's two lines (Blender's XY), in Strata's colors: X and Z.
		view.Tap(ImGuiKey_Z, { ImGuiMod_Shift });
		CHECK(CountVerticesOutsideImage(editor, view.GetPanel(), colors.AxisX) > 0);
		CHECK(CountVerticesOutsideImage(editor, view.GetPanel(), colors.AxisY) == 0);
		CHECK(CountVerticesOutsideImage(editor, view.GetPanel(), colors.AxisZ) > 0);
		view.Tap(ImGuiKey_Escape);
		CHECK(CountVerticesOutsideImage(editor, view.GetPanel(), colors.AxisX) == 0);
	}

	TEST_CASE("With the pointer over the Inspector, G and X do nothing to the selection though the Scene view has the keyboard")
	{
		BlenderView blender;
		ViewportKeys& view = blender.GetView();
		HarnessEditor& editor = blender.GetEditor();
		// A middle click gives the Scene view the keyboard focus without picking.
		view.Click(ImGuiMouseButton_Middle);
		const size_t entities = view.CountEntities();
		const glm::vec3 start = blender.GetTransform().Translation;
		const ImGuiWindow* inspector = editor.FindPanelWindow(EditorPanels::c_Inspector);
		REQUIRE(inspector);
		editor.Harness.MoveMouse(ImVec2(inspector->Pos.x + inspector->Size.x * 0.5f, inspector->Pos.y + inspector->Size.y * 0.6f));
		editor.Frames(2);
		view.Tap(ImGuiKey_G);
		CHECK(blender.GetHeader().empty());
		view.Tap(ImGuiKey_X);
		CHECK(view.CountEntities() == entities);
		CHECK_FALSE(view.HasRun("entity.delete"));
		CHECK(blender.GetTransform().Translation == start);

		// Over the view, X deletes.
		view.Hover();
		view.Tap(ImGuiKey_X);
		CHECK(view.CountEntities() == entities - 1);
	}

	TEST_CASE("A modal transform holds still while the mouse is outside the window and goes on when it comes back")
	{
		BlenderView blender;
		ViewportKeys& view = blender.GetView();
		const size_t steps = blender.GetUndoCount();

		view.Tap(ImGuiKey_G);
		blender.MoveBy(glm::vec2(60.0f, 30.0f));
		const glm::vec3 moved = blender.GetTransform().Translation;
		const std::string header = blender.GetHeader();
		REQUIRE(header.starts_with("Move: "));
		// The window lost the mouse (ImGui has no position for it then): nothing moves, the transform keeps running.
		blender.GetEditor().Harness.MoveMouse(ImVec2(-FLT_MAX, -FLT_MAX));
		blender.GetEditor().Frames(3);
		CHECK(Math::IsNearlyEqual(blender.GetTransform().Translation, moved, 1e-4f));
		CHECK(blender.GetHeader() == header);
		// Back where it left, it is where it was; then it follows the mouse again.
		blender.MoveBy(glm::vec2(60.0f, 30.0f));
		CHECK(Math::IsNearlyEqual(blender.GetTransform().Translation, moved, 1e-4f));
		blender.MoveBy(glm::vec2(90.0f, 30.0f));
		CHECK(glm::length(blender.GetTransform().Translation - moved) > 0.01f);
		view.Tap(ImGuiKey_Enter);
		CHECK(blender.GetUndoCount() == steps + 1);

		// A turn as well: the angle stays what it was.
		view.Tap(ImGuiKey_R);
		blender.MoveBy(glm::vec2(40.0f, -50.0f));
		const glm::quat turned = blender.GetTransform().Rotation;
		blender.GetEditor().Harness.MoveMouse(ImVec2(-FLT_MAX, -FLT_MAX));
		blender.GetEditor().Frames(3);
		const glm::quat outside = blender.GetTransform().Rotation;
		CHECK(std::abs(glm::dot(outside, turned)) == doctest::Approx(1.0f).epsilon(1e-5));
		blender.MoveBy(glm::vec2(40.0f, -50.0f));
		view.Tap(ImGuiKey_Enter);
		CHECK(std::abs(glm::dot(blender.GetTransform().Rotation, turned)) == doctest::Approx(1.0f).epsilon(1e-5));
		CHECK(blender.GetUndoCount() == steps + 2);
	}

	TEST_CASE("Ctrl+Z during a modal move constrains it to Z, as Ctrl snaps meanwhile; the editor's shortcuts wait until it ends")
	{
		BlenderView blender;
		ViewportKeys& view = blender.GetView();
		// An earlier step the undo key could take back.
		view.Tap(ImGuiKey_G);
		view.Tap(ImGuiKey_X);
		blender.Type("1");
		view.Tap(ImGuiKey_Enter);
		const glm::vec3 moved = blender.GetTransform().Translation;
		const size_t steps = blender.GetUndoCount();
		REQUIRE(steps > 0);

		view.Tap(ImGuiKey_G);
		view.Tap(ImGuiKey_Z, { ImGuiMod_Ctrl });
		CHECK(blender.GetHeader().rfind("Move Z", 0) == 0);
		CHECK_FALSE(view.HasRun("edit.undo"));
		CHECK(blender.GetUndoCount() == steps);
		blender.Type("2");
		view.Tap(ImGuiKey_Enter);
		// Blender's Z: Strata's up.
		CHECK(blender.GetTransform().Translation.y == doctest::Approx(moved.y + 2.0f));
		CHECK(blender.GetUndoCount() == steps + 1);

		// Once it ended, Ctrl+Z undoes again: the move along Z first.
		view.Tap(ImGuiKey_Z, { ImGuiMod_Ctrl });
		CHECK(view.HasRun("edit.undo"));
		CHECK(blender.GetTransform().Translation.y == doctest::Approx(moved.y));
	}

	TEST_CASE("Esc or a right click cancels a modal move exactly; a left click confirms it and picks nothing")
	{
		BlenderView blender;
		ViewportKeys& view = blender.GetView();
		const TransformComponent start = blender.GetTransform();
		const size_t steps = blender.GetUndoCount();

		view.Tap(ImGuiKey_G);
		blender.MoveBy(glm::vec2(60.0f, 30.0f));
		CHECK(blender.GetTransform().Translation != start.Translation);
		view.Tap(ImGuiKey_Escape);
		CHECK(blender.GetHeader().empty());
		CHECK(blender.GetTransform().Translation == start.Translation);
		CHECK(blender.GetUndoCount() == steps);

		view.Hover();
		view.Tap(ImGuiKey_G);
		blender.MoveBy(glm::vec2(-40.0f, 20.0f));
		CHECK(blender.GetHeader().rfind("Move", 0) == 0);
		CHECK(blender.GetTransform().Translation != start.Translation);
		blender.Press(ImGuiMouseButton_Right);
		CHECK(blender.GetHeader().empty());
		CHECK(blender.GetTransform().Translation == start.Translation);
		CHECK(blender.GetUndoCount() == steps);

		view.Hover();
		view.Tap(ImGuiKey_G);
		blender.MoveBy(glm::vec2(50.0f, 0.0f));
		const glm::vec3 moved = blender.GetTransform().Translation;
		CHECK(moved != start.Translation);
		blender.Press(ImGuiMouseButton_Left);
		CHECK(blender.GetHeader().empty());
		CHECK(blender.GetTransform().Translation == moved);
		CHECK(blender.GetUndoCount() == steps + 1);
		// The click that confirmed picked nothing: the entity stays selected alone.
		CHECK(blender.GetContext().GetSelection().size() == 1);
		CHECK(blender.GetContext().IsSelected(blender.GetEntity().GetUUID()));
	}

	// G X, then the mouse moved from the view's center to `x`: the distance moved along X for the distance the mouse went.
	struct WrapRun
	{
		BlenderView Blender;
		float Y = 0.0f;
		float Center = 0.0f;
		float Right = 0.0f; // The image's right edge
		float Left = 0.0f;
		float Start = 0.0f;
		float PerPixel = 0.0f; // World units along X per pixel of the mouse along the screen's X

		explicit WrapRun(bool platformPlacesCursor)
		{
			ImGuiIO& io = ImGui::GetIO();
			if (platformPlacesCursor)
				io.BackendFlags |= ImGuiBackendFlags_HasSetMousePos;
			else
				io.BackendFlags &= ~ImGuiBackendFlags_HasSetMousePos;
			const ViewportImageArea& image = Blender.GetView().GetPanel().GetImageArea();
			Y = image.Min.y + image.Size.y * 0.5f;
			Center = image.Min.x + image.Size.x * 0.5f;
			Right = image.Min.x + image.Size.x;
			Left = image.Min.x;
			MoveTo(Center);
			Start = Blender.GetTransform().Translation.x;
			Blender.GetView().Tap(ImGuiKey_G);
			Blender.GetView().Tap(ImGuiKey_X);
			// A move along X is linear in the mouse's movement: measured inside the image.
			MoveTo(Right - 5.0f);
			PerPixel = (Blender.GetTransform().Translation.x - Start) / (Right - 5.0f - Center);
			REQUIRE(PerPixel > 0.0f);
		}

		void MoveTo(float x)
		{
			Blender.GetEditor().Harness.MoveMouse(ImVec2(x, Y));
			Blender.GetEditor().Frames(2);
		}

		// The move expected for the mouse having gone `pixels` from the center in all.
		void CheckMoved(float pixels)
		{
			CHECK(Blender.GetTransform().Translation.x - Start == doctest::Approx(PerPixel * pixels).epsilon(1e-3));
		}
	};

	TEST_CASE("A modal move wraps the cursor around the view's edges and goes on by what the mouse moved")
	{
		WrapRun run(true);
		// Past the right edge, the cursor is sent to the left one, and the move goes on from where it was.
		run.MoveTo(run.Right + 20.0f);
		const ImVec2 wrapped = ImGui::GetIO().MousePos;
		CHECK(wrapped.x == doctest::Approx(run.Left + 20.0f));
		run.CheckMoved(run.Right + 20.0f - run.Center);
		// The system's next positions are near where the cursor was sent: 40 more pixels move 40 pixels' worth.
		run.MoveTo(wrapped.x + 40.0f);
		run.CheckMoved(run.Right + 60.0f - run.Center);
		// Back across the left edge, it comes back at the right one.
		run.MoveTo(run.Left - 10.0f);
		CHECK(ImGui::GetIO().MousePos.x == doctest::Approx(run.Right - 10.0f));
		run.CheckMoved(run.Right - 10.0f - run.Center);
		run.Blender.GetView().Tap(ImGuiKey_Enter);
		CHECK(run.Blender.GetHeader().empty());
	}

	TEST_CASE("Positions from before a wrap took effect, or from a system that never moved the cursor, are no jump")
	{
		WrapRun run(true);
		run.MoveTo(run.Right + 20.0f);
		run.CheckMoved(run.Right + 20.0f - run.Center);
		// The system did not move the cursor (or reports moves made before it did): its positions go on from where the
		// cursor was, and the move follows them exactly, without a view's width per event.
		run.MoveTo(run.Right + 50.0f);
		run.CheckMoved(run.Right + 50.0f - run.Center);
		run.MoveTo(run.Right + 90.0f);
		run.CheckMoved(run.Right + 90.0f - run.Center);
		run.MoveTo(run.Right - 30.0f);
		run.CheckMoved(run.Right - 30.0f - run.Center);
		run.Blender.GetView().Tap(ImGuiKey_Enter);
		CHECK(run.Blender.GetHeader().empty());
	}

	TEST_CASE("Where the platform cannot place the cursor, a modal move follows the mouse past the view's edge")
	{
		WrapRun run(false);
		run.MoveTo(run.Right + 20.0f);
		CHECK(ImGui::GetIO().MousePos.x == doctest::Approx(run.Right + 20.0f));
		run.CheckMoved(run.Right + 20.0f - run.Center);
		run.MoveTo(run.Right + 60.0f);
		run.CheckMoved(run.Right + 60.0f - run.Center);
		run.Blender.GetView().Tap(ImGuiKey_Escape);
		CHECK(run.Blender.GetTransform().Translation.x == doctest::Approx(run.Start));
	}

	TEST_CASE("Shift+D duplicates and moves the copy in one undo step; Esc leaves the copy where it was made")
	{
		BlenderView blender;
		ViewportKeys& view = blender.GetView();
		const Entity original = blender.GetEntity();
		const glm::vec3 start = blender.GetTransform().Translation;
		const size_t entities = view.CountEntities();
		const size_t steps = blender.GetUndoCount();

		view.Tap(ImGuiKey_D, { ImGuiMod_Shift });
		CHECK(view.HasRun("entity.duplicate"));
		CHECK(view.CountEntities() == entities + 1);
		CHECK(blender.GetHeader() == "Move: Strata X 0, Y (up) 0, Z 0 m");
		const Entity copy = blender.GetContext().GetPrimarySelection();
		REQUIRE(copy);
		CHECK(copy != original);
		blender.MoveBy(glm::vec2(70.0f, 0.0f));
		CHECK(copy.GetComponent<TransformComponent>().Translation != start);
		CHECK(original.GetComponent<TransformComponent>().Translation == start);
		view.Tap(ImGuiKey_Escape);
		CHECK(view.CountEntities() == entities + 1);
		CHECK(copy.GetComponent<TransformComponent>().Translation == start);
		CHECK(blender.GetUndoCount() == steps + 1);
		REQUIRE(blender.GetContext().Undo());
		CHECK(view.CountEntities() == entities);

		// Confirmed, the copy stays where it was moved, and the duplicate and the move are one step, as in Blender: one undo
		// takes the copy away, one redo brings it back where it was moved. (The undone copy was the selection: the original is
		// selected again.)
		blender.GetEditor().Run("selection.set", { { "entities", nlohmann::json::array({ view.GetEntity() }) } });
		view.Hover();
		view.Tap(ImGuiKey_D, { ImGuiMod_Shift });
		const std::string duplicated = blender.GetContext().GetUndoStack().GetUndoName();
		blender.MoveBy(glm::vec2(70.0f, 0.0f));
		view.Tap(ImGuiKey_X);
		blender.Type("2");
		view.Tap(ImGuiKey_Enter);
		const Entity moved = blender.GetContext().GetPrimarySelection();
		REQUIRE(moved);
		CHECK(moved != original);
		const UUID movedId = moved.GetUUID();
		CHECK(moved.GetComponent<TransformComponent>().Translation == start + glm::vec3(2.0f, 0.0f, 0.0f));
		CHECK(blender.GetUndoCount() == steps + 1);
		CHECK(blender.GetContext().GetUndoStack().GetUndoName() == duplicated + " and Move");
		REQUIRE(blender.GetContext().Undo());
		CHECK(view.CountEntities() == entities);
		REQUIRE(blender.GetContext().Redo());
		CHECK(view.CountEntities() == entities + 1);
		const Entity redone = blender.GetContext().GetActiveScene()->GetEntityByUUID(movedId);
		REQUIRE(redone);
		CHECK(redone.GetComponent<TransformComponent>().Translation == start + glm::vec3(2.0f, 0.0f, 0.0f));

		// A G move after it is a step of its own.
		blender.GetEditor().Run("selection.set", { { "entities", nlohmann::json::array({ UUIDToJson(movedId) }) } });
		view.Hover();
		view.Tap(ImGuiKey_G);
		view.Tap(ImGuiKey_X);
		blender.Type("1");
		view.Tap(ImGuiKey_Enter);
		CHECK(blender.GetUndoCount() == steps + 2);

		// A step something else records during the move (an agent's command) keeps the three apart: the duplicate, the move
		// (recorded as the pointer moved, before the agent's step) and that step, so that undoing never takes the agent's edit
		// with the duplicate.
		const size_t beforeAgent = blender.GetUndoCount();
		view.Tap(ImGuiKey_D, { ImGuiMod_Shift });
		const std::string copied = blender.GetContext().GetUndoStack().GetUndoName();
		blender.MoveBy(glm::vec2(70.0f, 0.0f));
		blender.GetEditor().Run("entity.create", { { "name", "AgentEdit" } });
		CHECK_FALSE(blender.GetHeader().empty());
		view.Tap(ImGuiKey_Enter);
		CHECK(blender.GetHeader().empty());
		const std::vector<std::string> history = blender.GetContext().GetUndoStack().GetHistory();
		REQUIRE(history.size() == beforeAgent + 3);
		CHECK(history[beforeAgent] == copied);
		CHECK(history[beforeAgent + 1] == "Move Entity");
		CHECK(history[beforeAgent + 2].find("AgentEdit") != std::string::npos);
	}

	TEST_CASE("Alt+G, Alt+R and Alt+S clear the selection's position, rotation and scale, one component.set each")
	{
		BlenderView blender;
		ViewportKeys& view = blender.GetView();
		blender.GetEditor().Run("component.set", { { "entity", view.GetEntity() }, { "component", "Transform" },
			{ "values", { { "Translation", { 1.0f, 2.0f, 3.0f } }, { "Rotation", { 10.0f, 20.0f, 30.0f } }, { "Scale", { 2.0f, 3.0f, 4.0f } } } } });
		blender.GetEditor().Frames(1);
		const size_t steps = blender.GetUndoCount();

		view.Tap(ImGuiKey_G, { ImGuiMod_Alt });
		CHECK(blender.GetTransform().Translation == glm::vec3(0.0f));
		CHECK(blender.GetTransform().Scale == glm::vec3(2.0f, 3.0f, 4.0f));
		CHECK(blender.GetHeader().empty());
		CHECK(blender.GetUndoCount() == steps + 1);
		view.Tap(ImGuiKey_R, { ImGuiMod_Alt });
		CHECK(Math::IsNearlyEqual(blender.GetTransform().Rotation, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
		CHECK(blender.GetUndoCount() == steps + 2);
		view.Tap(ImGuiKey_S, { ImGuiMod_Alt });
		CHECK(blender.GetTransform().Scale == glm::vec3(1.0f));
		CHECK(blender.GetUndoCount() == steps + 3);
		REQUIRE(blender.GetContext().Undo());
		CHECK(blender.GetTransform().Scale == glm::vec3(2.0f, 3.0f, 4.0f));
	}
}

TEST_SUITE("Editor.UI.Gizmo.Pivot")
{
	TEST_CASE("The toolbar's dropdown and Blender's period menu choose the pivot the modal transform turns around")
	{
		BlenderView blender;
		ViewportKeys& view = blender.GetView();
		ViewportToolSettings& tools = blender.GetContext().GetViewport().GetToolSettings();
		CHECK(tools.Pivot == TransformPivot::Median);

		// The toolbar's dropdown.
		size_t settingsRuns = CountRuns(blender.GetEditor(), "viewport.setSettings");
		REQUIRE(blender.GetEditor().Click("Toolbar.Pivot"));
		REQUIRE(UI::ItemProbe::Find("Toolbar.Pivot.ActiveElement").has_value());
		REQUIRE(blender.GetEditor().Click("Toolbar.Pivot.ActiveElement"));
		blender.GetEditor().Frames(2);
		CHECK(tools.Pivot == TransformPivot::ActiveElement);
		// Through the command, as every change of the tool settings from the UI.
		CHECK(CountRuns(blender.GetEditor(), "viewport.setSettings") == ++settingsRuns);
		CHECK(blender.GetEditor().Run("viewport.getSettings")["pivot"] == "ActiveElement");

		// The period menu, at the mouse over the view.
		view.Hover();
		view.Tap(ImGuiKey_Period);
		REQUIRE(UI::ItemProbe::Find("Viewport.PivotMenu.IndividualOrigins").has_value());
		REQUIRE(blender.GetEditor().Click("Viewport.PivotMenu.IndividualOrigins"));
		blender.GetEditor().Frames(2);
		CHECK(tools.Pivot == TransformPivot::IndividualOrigins);
		CHECK(CountRuns(blender.GetEditor(), "viewport.setSettings") == ++settingsRuns);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.PivotMenu.IndividualOrigins").has_value());

		// Two entities 4 apart along X: R Z 90 (about the vertical) turns each in place with individual origins, both around
		// their median with Median.
		const Entity first = blender.GetEntity();
		const glm::vec3 start = first.GetComponent<TransformComponent>().Translation;
		const nlohmann::json created = blender.GetEditor().Run("entity.create", { { "name", "Second" },
			{ "components", { { "Transform", { { "Translation", { start.x + 4.0f, start.y, start.z } } } } } } });
		blender.GetEditor().Run("selection.set", { { "entities", { view.GetEntity(), created["id"] } } });
		blender.GetEditor().Frames(2);
		const Entity second = blender.GetContext().GetActiveScene()->GetEntityByUUID(*UUIDFromJson(created["id"]));
		REQUIRE(second);
		const auto turnQuarter = [&]()
		{
			view.Hover();
			view.Tap(ImGuiKey_R);
			view.Tap(ImGuiKey_Z);
			blender.Type("90");
			view.Tap(ImGuiKey_Enter);
		};
		turnQuarter();
		CHECK(Math::IsNearlyEqual(first.GetComponent<TransformComponent>().Translation, start, 1e-4f));
		CHECK(Math::IsNearlyEqual(second.GetComponent<TransformComponent>().Translation, start + glm::vec3(4.0f, 0.0f, 0.0f), 1e-4f));
		CHECK(Math::IsNearlyEqual(second.GetComponent<TransformComponent>().Rotation * glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f), 1e-4f));
		REQUIRE(blender.GetContext().Undo());

		view.Hover();
		view.Tap(ImGuiKey_Period);
		REQUIRE(blender.GetEditor().Click("Viewport.PivotMenu.Median"));
		blender.GetEditor().Frames(2);
		CHECK(tools.Pivot == TransformPivot::Median);
		turnQuarter();
		CHECK(Math::IsNearlyEqual(first.GetComponent<TransformComponent>().Translation, start + glm::vec3(2.0f, 0.0f, 2.0f), 1e-4f));
		CHECK(Math::IsNearlyEqual(second.GetComponent<TransformComponent>().Translation, start + glm::vec3(2.0f, 0.0f, -2.0f), 1e-4f));
	}
}

TEST_SUITE("Editor.UI.Gizmo.Snap")
{
	TEST_CASE("Grid snapping chosen in the snap popup puts a modal move on the grid, with the step in the header strip")
	{
		BlenderView blender;
		ViewportKeys& view = blender.GetView();
		HarnessEditor& editor = blender.GetEditor();
		ViewportToolSettings& tools = blender.GetContext().GetViewport().GetToolSettings();
		editor.Run("component.set", { { "entity", view.GetEntity() }, { "component", "Transform" },
			{ "values", { { "Translation", { 0.37f, 0.12f, 0.0f } } } } });
		tools.Snap = true;
		tools.TranslateSnap = 0.5f;
		REQUIRE(editor.Click("Toolbar.SnapSteps"));
		const size_t settingsRuns = CountRuns(editor, "viewport.setSettings");
		REQUIRE(editor.Click("Toolbar.SnapTo.Grid"));
		CHECK(tools.SnapTo == SnapTargets { SnapTarget::Grid });
		CHECK(CountRuns(editor, "viewport.setSettings") == settingsRuns + 1);
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(2);

		// Each position the move reaches is on the grid along X; Y, not moved along, keeps 0.12.
		const auto onGrid = [](float value) { return std::abs(value / 0.5f - std::round(value / 0.5f)) < 1e-4f; };
		view.Hover();
		view.Tap(ImGuiKey_G);
		view.Tap(ImGuiKey_X);
		CHECK(blender.GetHeader().ends_with("    Snap: Grid 0.5 m"));
		for (float pixels : { 6.0f, 25.0f, 60.0f })
		{
			CAPTURE(pixels);
			blender.MoveBy(glm::vec2(pixels, 0.0f));
			const glm::vec3 position = blender.GetTransform().Translation;
			CHECK(onGrid(position.x));
			CHECK(position.x != doctest::Approx(0.37f));
			CHECK(position.y == 0.12f);
		}
		view.Tap(ImGuiKey_Escape);
		CHECK(blender.GetTransform().Translation.x == 0.37f);

		// In increments the same moves keep the start's offset from the grid.
		REQUIRE(editor.Click("Toolbar.SnapSteps"));
		REQUIRE(editor.Click("Toolbar.SnapTo.Increment"));
		CHECK(tools.SnapTo == SnapTargets { SnapTarget::Increment });
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(2);
		view.Hover();
		view.Tap(ImGuiKey_G);
		view.Tap(ImGuiKey_X);
		CHECK(blender.GetHeader().ends_with("    Snap: 0.5 m"));
		blender.MoveBy(glm::vec2(60.0f, 0.0f));
		CHECK(onGrid(blender.GetTransform().Translation.x - 0.37f));
		view.Tap(ImGuiKey_Escape);
	}
}

TEST_SUITE("Editor.UI.Gizmo.Snap")
{
	TEST_CASE("Blender's Shift+Tab turns snapping on through viewport.setSettings, and a G X move then goes in whole steps")
	{
		BlenderView blender;
		ViewportKeys& view = blender.GetView();
		HarnessEditor& editor = blender.GetEditor();
		ViewportToolSettings& tools = blender.GetContext().GetViewport().GetToolSettings();
		REQUIRE_FALSE(tools.Snap);
		tools.TranslateSnap = 0.5f;
		const float start = blender.GetTransform().Translation.x;
		const auto inSteps = [start](float value) { return std::abs((value - start) / 0.5f - std::round((value - start) / 0.5f)) < 1e-4f; };

		// Without snapping, a move of a few pixels lands between steps.
		view.Tap(ImGuiKey_G);
		view.Tap(ImGuiKey_X);
		blender.MoveBy(glm::vec2(23.0f, 0.0f));
		CHECK_FALSE(inSteps(blender.GetTransform().Translation.x));
		view.Tap(ImGuiKey_Escape);

		const size_t settingsRuns = CountRuns(editor, "viewport.setSettings");
		view.Tap(ImGuiKey_Tab, { ImGuiMod_Shift });
		CHECK(tools.Snap);
		CHECK(CountRuns(editor, "viewport.setSettings") == settingsRuns + 1);
		view.Tap(ImGuiKey_G);
		view.Tap(ImGuiKey_X);
		for (float pixels : { 23.0f, 61.0f, 140.0f })
		{
			CAPTURE(pixels);
			blender.MoveBy(glm::vec2(pixels, 0.0f));
			CHECK(inSteps(blender.GetTransform().Translation.x));
		}
		CHECK(blender.GetTransform().Translation.x != doctest::Approx(start));
		view.Tap(ImGuiKey_Escape);
	}
}

TEST_SUITE("Editor.Keymap.Hints")
{
	TEST_CASE("The status bar's hints come from the keymap: each area's keys in the active preset, unbound actions left out")
	{
		EditorKeymap keymap = EditorKeymap::CreateDefault();
		const auto contains = [](const std::vector<std::string>& entries, const std::string& entry)
		{
			return std::find(entries.begin(), entries.end(), entry) != entries.end();
		};

		std::vector<std::string> scene = KeymapHints::Build(keymap, KeymapHintArea::SceneView);
		CHECK(scene.front() == "Left click Select");
		CHECK(contains(scene, "Alt+Left drag Orbit"));
		CHECK(contains(scene, "W/E/R Gizmo"));
		CHECK(contains(scene, "Ctrl+D Duplicate"));
		CHECK_FALSE(contains(scene, "G/R/S Move/Rotate/Scale"));
		CHECK(KeymapHints::Build(keymap, KeymapHintArea::None).empty());
		CHECK(contains(KeymapHints::Build(keymap, KeymapHintArea::Hierarchy), "F2 Rename"));
		CHECK(contains(KeymapHints::Build(keymap, KeymapHintArea::SceneViewFlying), "W/A/S/D Fly"));
		// The tools and views of the Scene view, and a locked view's drags that pan.
		CHECK(contains(scene, "Shift+A Add"));
		CHECK(contains(scene, "T Resize"));
		CHECK(contains(scene, "Ctrl+Space Maximize"));
		const std::vector<std::string> locked = KeymapHints::Build(keymap, KeymapHintArea::SceneViewLocked);
		CHECK(contains(locked, "Alt+Left drag/Middle drag/Right drag Pan"));
		CHECK(std::none_of(locked.begin(), locked.end(), [](const std::string& entry) { return entry.ends_with("Orbit"); }));
		CHECK(KeymapHints::Build(keymap, KeymapHintArea::ResizeDrag).front() == "Escape Cancel");
		// The Measure tool's: its snap, and the gizmo keys back to moving.
		const std::vector<std::string> measure = KeymapHints::Build(keymap, KeymapHintArea::Measure);
		CHECK(measure.front().ends_with("Snap the ends"));
		// The graph editor's levels: a key that is not bound in the preset has no hint.
		const std::vector<std::string> graph = KeymapHints::Build(keymap, KeymapHintArea::Graph);
		CHECK(contains(graph, "Alt+Up arrow Up a level"));
		CHECK(std::none_of(graph.begin(), graph.end(), [](const std::string& entry) { return entry.ends_with("Enter/Leave"); }));
		EditorKeymap blender = EditorKeymap::CreateDefault();
		REQUIRE(blender.SetPreset(EditorKeymap::c_BlenderPreset));
		CHECK(contains(KeymapHints::Build(blender, KeymapHintArea::Graph), "Tab Enter/Leave"));
		CHECK(contains(measure, "W/E/R Gizmo"));
		CHECK_FALSE(contains(measure, "Left click Select"));
		// Box select, hiding and local view, in the Scene view's line; a box being dragged has its own.
		CHECK(contains(scene, "Left drag Box"));
		CHECK(contains(scene, "H/Alt+H Hide/Reveal"));
		CHECK(contains(scene, "Numpad / Local view"));
		CHECK(KeymapHints::Build(keymap, KeymapHintArea::BoxSelect)
			== std::vector<std::string> { "Shift+Left drag Add", "Ctrl+Left drag Remove", "Escape Cancel" });

		KeymapHints cache;
		const std::string strata = cache.GetText(keymap, KeymapHintArea::SceneView);
		CHECK(strata.starts_with("Left click Select   Alt+Left drag Orbit"));
		CHECK(cache.GetEntryEnds(keymap, KeymapHintArea::SceneView).back() == strata.size());

		// The preset changes the keymap's version: the cache follows.
		REQUIRE(keymap.SetPreset(EditorKeymap::c_BlenderPreset));
		scene = KeymapHints::Build(keymap, KeymapHintArea::SceneView);
		CHECK(contains(scene, "Middle drag Orbit"));
		CHECK(contains(scene, "G/R/S Move/Rotate/Scale"));
		CHECK(contains(scene, "Shift+D/Ctrl+D Duplicate"));
		CHECK(contains(KeymapHints::Build(keymap, KeymapHintArea::Hierarchy), "Ctrl+D Duplicate"));
		CHECK(contains(scene, "Shift+Space Tools"));
		CHECK(contains(scene, "Period Pivot"));
		CHECK_FALSE(contains(scene, "W/E/R Gizmo"));
		CHECK(contains(scene, "Left drag/B Box"));
		CHECK(cache.GetText(keymap, KeymapHintArea::SceneView) != strata);
		CHECK(cache.Get(keymap, KeymapHintArea::SceneView) == scene);

		const std::vector<std::string> modal = KeymapHints::Build(keymap, KeymapHintArea::ModalTransform);
		CHECK(modal == std::vector<std::string> { "Enter Confirm", "Escape Cancel", "X/Y/Z Axis", "Shift+X/Shift+Y/Shift+Z Plane",
			"Ctrl Invert snapping", "Shift Precise", "Backspace Erase", "0-9 . - Amount" });
	}
}

TEST_SUITE("Editor.UI.Keymap.Hints")
{
	TEST_CASE("The status bar's line of keys follows the preset, the hovered panel and a running modal transform")
	{
		ViewportKeys view;
		HarnessEditor& editor = view.GetEditor();
		const auto hints = []()
		{
			const std::optional<UI::ItemProbe::Item> line = UI::ItemProbe::Find("Status.KeyHints");
			return line ? line->Text : std::string();
		};
		view.Hover();
		editor.Frames(2);
		CHECK(hints().starts_with("Left click Select   Alt+Left drag Orbit"));

		ImGuiWindow* hierarchy = editor.FindPanelWindow(EditorPanels::c_Hierarchy);
		REQUIRE(hierarchy);
		editor.Harness.MoveMouse(ImVec2(hierarchy->Pos.x + hierarchy->Size.x * 0.5f, hierarchy->Pos.y + hierarchy->Size.y * 0.5f));
		editor.Frames(2);
		CHECK(hints().starts_with("F2 Rename"));

		ChoosePreset(editor, EditorKeymap::c_BlenderPreset);
		editor.Frames(1);
		view.Hover();
		editor.Frames(2);
		CHECK(hints().starts_with("Left click Select   Middle drag Orbit"));

		// While G runs, its keys, until it ends.
		view.Tap(ImGuiKey_G);
		CHECK(hints().starts_with("Enter Confirm   Escape Cancel   X/Y/Z Axis"));
		view.Tap(ImGuiKey_Escape);
		editor.Frames(1);
		CHECK(hints().starts_with("Left click Select   Middle drag Orbit"));

		// Over no panel's window (the status bar itself), no line.
		editor.Harness.MoveMouse(ImVec2(4.0f, ImGui::GetIO().DisplaySize.y - 4.0f));
		editor.Frames(2);
		CHECK(hints().empty());
	}
}

TEST_SUITE("Editor.UI.DefaultLayout")
{
	TEST_CASE("The default layout's Inspector is at least 30 text heights wide, within the side panels' share")
	{
		struct Screen
		{
			ImVec2 Size;
			float Scale;
		};
		for (const Screen screen : { Screen { ImVec2(1280.0f, 720.0f), 1.0f }, Screen { ImVec2(1920.0f, 1080.0f), 1.0f },
			Screen { ImVec2(1920.0f, 1080.0f), 1.5f }, Screen { ImVec2(2560.0f, 1440.0f), 1.0f } })
		{
			CAPTURE(screen.Size.x);
			CAPTURE(screen.Scale);
			HarnessEditor editor(ImGuiHarness::Specification { screen.Size, screen.Scale }, WithFeatureProject("DefaultLayout"));
			editor.Frames(3);
			const ImGuiWindow* inspector = editor.FindPanelWindow(EditorPanels::c_Inspector);
			const ImGuiWindow* viewport = editor.FindPanelWindow(EditorPanels::c_Viewport);
			REQUIRE(inspector);
			REQUIRE(viewport);
			// A fifth of the width, or 30 text heights where that is more (an Inspector row's label and three numbers), but
			// never more than 30% (the dock space spans the window's width).
			const float width = screen.Size.x;
			// (Between frames ImGui's text height is the unscaled one: the UI scale multiplies it in a frame.)
			const float fontSize = ImGui::GetFontSize() * ImGui::GetStyle().FontScaleDpi;
			const float expected = std::min(std::max(width * 0.2f, 30.0f * fontSize), width * 0.3f);
			INFO("Inspector ", inspector->Size.x, " at a text height of ", fontSize, "; the Scene view ", viewport->Size.x);
			CHECK(std::abs(inspector->Size.x - expected) <= 2.0f);
			// The Scene view keeps the most room.
			CHECK(viewport->Size.x > inspector->Size.x);
		}
	}

	TEST_CASE("The default layout's bottom area is at least 18 text heights tall, within 30% of the height")
	{
		struct Screen
		{
			ImVec2 Size;
			float Scale;
		};
		// The owner's window at 150% first: 22% of its height was 13 text heights, half a row of Content Browser tiles.
		for (const Screen screen : { Screen { ImVec2(2400.0f, 1350.0f), 1.5f }, Screen { ImVec2(1280.0f, 720.0f), 1.0f },
			Screen { ImVec2(1920.0f, 1080.0f), 1.0f }, Screen { ImVec2(3840.0f, 2054.0f), 1.5f } })
		{
			CAPTURE(screen.Size.x);
			CAPTURE(screen.Scale);
			HarnessEditor editor(ImGuiHarness::Specification { screen.Size, screen.Scale }, WithFeatureProject("DefaultLayoutBottom"));
			editor.Frames(3);
			const ImGuiWindow* browser = editor.FindPanelWindow(EditorPanels::c_ContentBrowser);
			REQUIRE(browser);
			REQUIRE(browser->DockNode);
			const ImGuiDockNode* root = ImGui::DockNodeGetRootNode(browser->DockNode);
			REQUIRE(root);
			const float fontSize = ImGui::GetFontSize() * ImGui::GetStyle().FontScaleDpi;
			const float height = root->Size.y;
			const float expected = std::min(std::max(height * 0.22f, 18.0f * fontSize), height * 0.3f);
			INFO("Bottom area ", browser->DockNode->Size.y, " of ", height, " at a text height of ", fontSize);
			CHECK(std::abs(browser->DockNode->Size.y - expected) <= 4.0f);
			if (screen.Size.x == 2400.0f)
				CHECK(browser->DockNode->Size.y >= 17.0f * fontSize); // 13 before
		}
	}

	TEST_CASE("At 1920 x 1080 the default Inspector shows a transform's numbers of eight characters whole")
	{
		HarnessEditor editor(ImGuiHarness::Specification { ImVec2(1920.0f, 1080.0f), 1.0f }, WithFeatureProject("InspectorNumbers"));
		editor.Frames(2);
		const nlohmann::json created = editor.Run("entity.create", { { "name", "Plank" }, { "components", { { "Transform", {
			{ "Translation", { -123.375, 1024.25, 100.5 } }, { "Rotation", { -45.0, 30.0, 0.0 } }, { "Scale", { 1.25, 0.5, 1.0 } } } } } } });
		editor.Run("selection.set", { { "entities", nlohmann::json::array({ created["id"] }) } });
		editor.Frames(3);
		const ImGuiWindow* inspector = editor.FindPanelWindow(EditorPanels::c_Inspector);
		REQUIRE(inspector);
		INFO("Inspector ", inspector->Size.x, " wide");
		struct Field
		{
			const char* Key;
			const char* Shown;
		};
		for (const Field field : { Field { "Translation.X", "-123.375" }, Field { "Translation.Y", "1024.25" }, Field { "Translation.Z", "100.5" },
			Field { "Rotation.X", "-45" }, Field { "Rotation.Y", "30" }, Field { "Scale.X", "1.25" }, Field { "Scale.Y", "0.5" } })
		{
			const std::string key = std::string("Inspector.Transform.") + field.Key + ".Value";
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE(item.has_value());
			INFO(key, ": a field ", item->Max.x - item->Min.x, " wide shows '", item->Text, "'");
			CHECK(item->Text == field.Shown);
		}
	}

	TEST_CASE("A new selection brings the Inspector forward from an Asset tab that shows no asset, leaving the keyboard focus")
	{
		ViewportKeys view;
		HarnessEditor& editor = view.GetEditor();
		EditorPanelRegistry& panels = editor.Layer->GetPanels();
		CHECK(panels.GetShownWindowRect(EditorPanels::c_Inspector).has_value());

		// The person looks at the empty Asset tab, with the keyboard in the Hierarchy.
		panels.ShowTab(EditorPanels::c_AssetInspector);
		editor.Frames(3);
		REQUIRE(panels.GetShownWindowRect(EditorPanels::c_AssetInspector).has_value());
		CHECK_FALSE(panels.GetShownWindowRect(EditorPanels::c_Inspector).has_value());
		ImGuiWindow* hierarchy = editor.FindPanelWindow(EditorPanels::c_Hierarchy);
		REQUIRE(hierarchy);
		ImGui::FocusWindow(hierarchy);
		editor.Frames(2);
		const ImGuiWindow* focused = ImGui::GetCurrentContext()->NavWindow;
		REQUIRE(focused);

		// A selection made elsewhere (a click in the Scene view, a tool): the Inspector shows it.
		editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		editor.Frames(1);
		editor.Run("selection.set", { { "entities", nlohmann::json::array({ view.GetEntity() }) } });
		editor.Frames(3);
		CHECK(panels.GetShownWindowRect(EditorPanels::c_Inspector).has_value());
		CHECK_FALSE(panels.GetShownWindowRect(EditorPanels::c_AssetInspector).has_value());
		CHECK(ImGui::GetCurrentContext()->NavWindow == focused);
	}
}
