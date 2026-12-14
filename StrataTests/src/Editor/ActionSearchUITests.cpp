#include <doctest/doctest.h>

#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ViewportKeys.h"
#include "EditorLayer.h"
#include "UI/ActionSearch.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"

#include <Strata/Core/UUID.h>
#include <Strata/Reflection/PropertyJson.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <algorithm>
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
		editor.Frames(1);
	}

	ActionSearch& GetSearch(ViewportKeys& view)
	{
		return view.GetEditor().Layer->GetActionSearch();
	}

	// Opens the search with the active preset's key and types the text.
	void Search(ViewportKeys& view, std::string_view text)
	{
		if (view.GetContext().GetKeymap().GetPreset() == EditorKeymap::c_BlenderPreset)
			view.Tap(ImGuiKey_F3);
		else
			view.Tap(ImGuiKey_P, { ImGuiMod_Ctrl, ImGuiMod_Shift });
		REQUIRE(GetSearch(view).IsOpen());
		if (!text.empty())
		{
			view.GetEditor().Harness.TypeText(text);
			view.GetEditor().Frames(2);
		}
	}

	std::vector<std::string> GetShownKeys(ViewportKeys& view)
	{
		std::vector<std::string> keys;
		for (const ActionSearch::Entry* entry : GetSearch(view).GetShown())
			keys.push_back(entry->Key);
		return keys;
	}

	bool IsShown(ViewportKeys& view, std::string_view key)
	{
		const std::vector<std::string> keys = GetShownKeys(view);
		return std::find(keys.begin(), keys.end(), key) != keys.end();
	}

	// Moves the mouse over a panel's window, off the Scene view.
	void HoverPanel(ViewportKeys& view, const char* panel)
	{
		ImGuiWindow* window = view.GetEditor().FindPanelWindow(panel);
		REQUIRE(window);
		view.GetEditor().Harness.MoveMouse(ImVec2(window->Pos.x + window->Size.x * 0.5f, window->Pos.y + window->Size.y * 0.5f));
		view.GetEditor().Frames(2);
	}

}

TEST_SUITE("Editor.UI.Keymap.Search")
{
	TEST_CASE("Ctrl+Shift+P or F3, typing quad and Enter toggle the quad view; Escape closes and runs nothing")
	{
		ViewportKeys view;
		const EditorViewport& viewport = view.GetContext().GetViewport();
		REQUIRE(viewport.GetLayout() != SceneLayout::Quad);

		Search(view, "quad");
		REQUIRE_FALSE(GetSearch(view).GetShown().empty());
		CHECK(GetSearch(view).GetShown().front()->Key == "viewport.toggleQuadView");
		const std::optional<UI::ItemProbe::Item> row = UI::ItemProbe::Find("ActionSearch.Row.viewport.toggleQuadView");
		REQUIRE(row);
		CHECK(row->Enabled);
		CHECK(row->Text == "Ctrl+Alt+Q");
		view.Tap(ImGuiKey_Enter);
		CHECK_FALSE(GetSearch(view).IsOpen());
		CHECK(viewport.GetLayout() == SceneLayout::Quad);

		// Escape closes the search without running what is highlighted.
		Search(view, "quad");
		view.Tap(ImGuiKey_Escape);
		CHECK_FALSE(GetSearch(view).IsOpen());
		CHECK(viewport.GetLayout() == SceneLayout::Quad);

		// F3 in both presets; the action runs in the view the mouse was over last, though the mouse is over the Hierarchy now.
		HoverPanel(view, EditorPanels::c_Hierarchy);
		view.Tap(ImGuiKey_F3);
		REQUIRE(GetSearch(view).IsOpen());
		view.GetEditor().Harness.TypeText("quad");
		view.GetEditor().Frames(2);
		view.Tap(ImGuiKey_Enter);
		CHECK(viewport.GetLayout() != SceneLayout::Quad);
		CHECK(view.HasRun("viewport.setLayout"));
	}

	TEST_CASE("The list names each action's keys in the active preset, and a scoped action without its scope is unavailable")
	{
		ViewportKeys view;
		Search(view, "hide");
		for (const auto& [key, chords] : { std::pair<const char*, const char*> { "selection.hide", "H" }, { "selection.hideUnselected", "Shift+H" } })
		{
			INFO(key);
			const std::optional<UI::ItemProbe::Item> row = UI::ItemProbe::Find(std::string("ActionSearch.Row.") + key);
			REQUIRE(row);
			CHECK(row->Enabled);
			CHECK(row->Text == chords);
		}
		view.Tap(ImGuiKey_Escape);
		Search(view, "reveal");
		CHECK(IsShown(view, "selection.reveal"));
		view.Tap(ImGuiKey_Escape);

		// The Content Browser's keys belong to it: listed, unavailable, the reason given.
		Search(view, "parent folder");
		REQUIRE(IsShown(view, "contentBrowser.parentFolder"));
		const std::optional<UI::ItemProbe::Item> parent = UI::ItemProbe::Find("ActionSearch.Row.contentBrowser.parentFolder");
		REQUIRE(parent);
		CHECK_FALSE(parent->Enabled);
		const ActionSearch::Entry* entry = GetSearch(view).GetShown().front();
		CHECK(entry->Key == "contentBrowser.parentFolder");
		CHECK(entry->Reason == "Content Browser: use its key there");
		// Enter on an unavailable entry runs nothing and leaves the search open.
		view.Tap(ImGuiKey_Enter);
		CHECK(GetSearch(view).IsOpen());
		view.Tap(ImGuiKey_Escape);

		// Mouse gestures and the keys of a running operation are listed for learning, unavailable.
		Search(view, "orbit");
		const std::vector<const ActionSearch::Entry*>& shown = GetSearch(view).GetShown();
		const auto orbit = std::find_if(shown.begin(), shown.end(), [](const ActionSearch::Entry* item) { return item->Key == "viewport.orbit"; });
		REQUIRE(orbit != shown.end());
		CHECK_FALSE((*orbit)->Reason.empty());
		CHECK((*orbit)->Chords == "Alt+Left drag");
		// What can run comes first: the numpad's orbit steps before the drag.
		CHECK(shown.front()->Reason.empty());
		view.Tap(ImGuiKey_Escape);
		CHECK_FALSE(ActionSearch::GetScopeReason(KeymapScope::ViewportOperation, {}).empty());
		CHECK(ActionSearch::GetScopeReason(KeymapScope::Viewport, { .SceneView = false, .Hierarchy = true }) == "Needs the Scene view");
		CHECK(ActionSearch::GetScopeReason(KeymapScope::Selection, { .SceneView = false, .Hierarchy = true }).empty());

		// The keys shown follow the preset.
		Search(view, "play");
		REQUIRE(UI::ItemProbe::Find("ActionSearch.Row.editor.play"));
		CHECK(UI::ItemProbe::Find("ActionSearch.Row.editor.play")->Text == "Ctrl+P");
		view.Tap(ImGuiKey_Escape);
		ChoosePreset(view.GetEditor(), EditorKeymap::c_BlenderPreset);
		view.Hover();
		Search(view, "play");
		REQUIRE(UI::ItemProbe::Find("ActionSearch.Row.editor.play"));
		CHECK(UI::ItemProbe::Find("ActionSearch.Row.editor.play")->Text == "F5");
		view.Tap(ImGuiKey_Escape);
	}

	TEST_CASE("A selection action runs on the selection and a view action in the last hovered view, with the mouse over another panel")
	{
		ViewportKeys view;
		ChoosePreset(view.GetEditor(), EditorKeymap::c_BlenderPreset);
		view.Hover();
		const std::optional<UUID> entity = UUIDFromJson(view.GetEntity());
		REQUIRE(entity);
		// Over the Inspector, Blender's H would do nothing to the view's selection; the search's Hide does.
		HoverPanel(view, EditorPanels::c_Inspector);
		view.Tap(ImGuiKey_F3);
		view.GetEditor().Harness.TypeText("hide");
		view.GetEditor().Frames(2);
		REQUIRE(GetSearch(view).GetShown().front()->Key == "selection.hide");
		view.Tap(ImGuiKey_Enter);
		CHECK(view.GetContext().GetViewport().GetVisibility().IsHidden(*entity));
		view.Tap(ImGuiKey_F3);
		view.GetEditor().Harness.TypeText("reveal");
		view.GetEditor().Frames(2);
		view.Tap(ImGuiKey_Enter);
		CHECK_FALSE(view.GetContext().GetViewport().GetVisibility().IsHidden(*entity));

		// Blender's G from the search starts the modal move in the Scene view, which Esc cancels.
		view.Tap(ImGuiKey_F3);
		view.GetEditor().Harness.TypeText("move modal");
		view.GetEditor().Frames(2);
		REQUIRE(GetSearch(view).GetShown().front()->Key == "viewport.modalMove");
		view.Tap(ImGuiKey_Enter);
		const std::optional<UI::ItemProbe::Item> header = UI::ItemProbe::Find("Viewport.ModalHeader");
		REQUIRE(header);
		CHECK(header->Text.starts_with("Move"));
		view.Tap(ImGuiKey_Escape);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.ModalHeader").has_value());
	}

	TEST_CASE("Panels and Preferences pages are found by name, and what ran last comes first")
	{
		ViewportKeys view;
		Search(view, "console");
		REQUIRE(IsShown(view, "Panel.Console"));
		CHECK(GetSearch(view).GetShown().front()->Key == "Panel.Console");
		view.Tap(ImGuiKey_Enter);
		view.GetEditor().Frames(3);
		CHECK(view.GetEditor().Layer->GetPanels().GetShownWindowRect(EditorPanels::c_Console).has_value());

		view.Hover();
		Search(view, "keymap");
		REQUIRE(IsShown(view, "Preferences.Editor.Keymap"));
		const std::vector<std::string> keys = GetShownKeys(view);
		CHECK(keys.front() == "Preferences.Editor.Keymap");
		view.Tap(ImGuiKey_Enter);
		view.GetEditor().Frames(2);
		CHECK(view.GetEditor().Layer->GetPreferencesDialog().IsOpen());
		CHECK(view.GetEditor().Layer->GetPreferencesDialog().GetSelected() == EditorKeymapSettings::c_SettingsSection);
		view.Tap(ImGuiKey_Escape);
		view.GetEditor().Frames(2);
		REQUIRE_FALSE(view.GetEditor().Layer->GetPreferencesDialog().IsOpen());

		// Down moves the highlight: the second match runs (Hide Unselected after Hide).
		view.Hover();
		Search(view, "hide");
		REQUIRE(GetShownKeys(view).size() >= 2);
		REQUIRE(GetShownKeys(view)[1] == "selection.hideUnselected");
		view.Tap(ImGuiKey_DownArrow);
		view.Tap(ImGuiKey_Enter);
		const std::optional<UUID> entity = UUIDFromJson(view.GetEntity());
		REQUIRE(entity);
		const EditorVisibility& visibility = view.GetContext().GetViewport().GetVisibility();
		CHECK_FALSE(visibility.IsHidden(*entity));
		CHECK_FALSE(visibility.GetHidden().empty());

		// With nothing typed, what ran last leads: Hide Unselected, the Keymap page, then the Console.
		Search(view, "");
		const std::vector<std::string> recent = GetShownKeys(view);
		REQUIRE(recent.size() >= 3);
		CHECK(recent[0] == "selection.hideUnselected");
		CHECK(recent[1] == "Preferences.Editor.Keymap");
		CHECK(recent[2] == "Panel.Console");
		CHECK(GetSearch(view).GetRecent() == std::vector<std::string> { "selection.hideUnselected", "Preferences.Editor.Keymap", "Panel.Console" });
		view.Tap(ImGuiKey_Escape);

		// Matching wants every word somewhere in the entry, case ignored.
		ActionSearch::Entry entry;
		entry.Search = "toggle quad view\nscene view\nviewport.togglequadview\nctrl+alt+q";
		CHECK(ActionSearch::Matches(entry, "QUAD   toggle"));
		CHECK(ActionSearch::Matches(entry, ""));
		CHECK_FALSE(ActionSearch::Matches(entry, "quad hide"));
	}
}
