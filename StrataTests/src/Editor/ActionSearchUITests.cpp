#include <doctest/doctest.h>

#include "Editor/EditorCamera.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorNotifications.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/HarnessEditor.h"
#include "Editor/SceneView.h"
#include "Editor/SceneViewActions.h"
#include "Editor/ViewportKeys.h"
#include "EditorLayer.h"
#include "Panels/ViewportPanel.h"
#include "UI/ActionSearch.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"

#include <Strata/Core/StringUtils.h>
#include <Strata/Core/UUID.h>
#include <Strata/Reflection/PropertyJson.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <algorithm>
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

	void HoverSlot(ViewportKeys& view, uint32_t slot)
	{
		const ViewportImageArea& image = view.GetPanel().GetImageArea(slot);
		view.GetEditor().Harness.MoveMouse(ImVec2(image.Min.x + image.Size.x * 0.4f, image.Min.y + image.Size.y * 0.6f));
		view.GetEditor().Frames(2);
	}

	// Runs what the search lists first for the text (Enter).
	void RunFirst(ViewportKeys& view, std::string_view text, std::string_view expected)
	{
		Search(view, text);
		REQUIRE_FALSE(GetSearch(view).GetShown().empty());
		REQUIRE(GetSearch(view).GetShown().front()->Key == expected);
		view.Tap(ImGuiKey_Enter);
		REQUIRE_FALSE(GetSearch(view).IsOpen());
	}

	// The keys of the actions the search lists as available now (opened and closed again).
	std::vector<std::string> GetAvailableActions(ViewportKeys& view)
	{
		Search(view, "");
		std::vector<std::string> actions;
		for (const ActionSearch::Entry* entry : GetSearch(view).GetShown())
		{
			if (entry->Kind == ActionSearch::EntryKind::Action && entry->Reason.empty())
				actions.push_back(entry->Id);
		}
		view.Tap(ImGuiKey_Escape);
		REQUIRE_FALSE(GetSearch(view).IsOpen());
		return actions;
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
		REQUIRE_FALSE(view.GetEditor().Layer->GetPanels().GetShownWindowRect(EditorPanels::c_Console).has_value());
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

		// The list keeps the latest c_MaxRecent entries run: after nine more, the oldest of them is gone.
		using namespace KeymapActions;
		for (const char* action : { c_ViewFront, c_ViewBack, c_ViewRight, c_ViewLeft, c_ViewTop, c_ViewBottom, c_FrameAll, c_ToggleProjection, c_ToggleSnap })
		{
			view.Hover();
			RunFirst(view, StringUtils::ToLower(action), action);
		}
		const std::vector<std::string>& kept = GetSearch(view).GetRecent();
		CHECK(kept.size() == ActionSearch::c_MaxRecent);
		CHECK(kept.front() == c_ToggleSnap);
		CHECK(std::find(kept.begin(), kept.end(), c_ViewFront) == kept.end());
		CHECK(std::find(kept.begin(), kept.end(), "selection.hideUnselected") == kept.end());

		// Matching wants every word somewhere in the entry, case ignored.
		ActionSearch::Entry entry;
		entry.Search = "toggle quad view\nscene view\nviewport.togglequadview\nctrl+alt+q";
		CHECK(ActionSearch::Matches(entry, "QUAD   toggle"));
		CHECK(ActionSearch::Matches(entry, ""));
		CHECK_FALSE(ActionSearch::Matches(entry, "quad hide"));
	}

	TEST_CASE("Blender's words find Strata's actions, and a search that finds nothing says where the rest is")
	{
		ViewportKeys view;
		// "hide" lists the way back too, as next.md's example has it.
		Search(view, "hide");
		CHECK(IsShown(view, "selection.hide"));
		CHECK(IsShown(view, "selection.hideUnselected"));
		CHECK(IsShown(view, "selection.reveal"));
		view.Tap(ImGuiKey_Escape);
		for (const auto& [text, key] : { std::pair<const char*, const char*> { "unhide", "selection.reveal" }, { "show hidden", "selection.reveal" },
			{ "view selected", "viewport.frameSelection" }, { "cube", "viewport.addMenu" }, { "remove", "selection.delete" } })
		{
			INFO(text);
			Search(view, text);
			CHECK(IsShown(view, key));
			view.Tap(ImGuiKey_Escape);
		}

		// Nothing matches: the list says what the search covers, and Enter runs nothing and leaves it open.
		Search(view, "zzzz");
		CHECK(GetSearch(view).GetShown().empty());
		const std::optional<UI::ItemProbe::Item> nothing = UI::ItemProbe::Find("ActionSearch.NothingFound");
		REQUIRE(nothing);
		CHECK(nothing->Text == ActionSearch::c_NothingFound);
		view.Tap(ImGuiKey_Enter);
		CHECK(GetSearch(view).IsOpen());
		view.Tap(ImGuiKey_Escape);
		CHECK_FALSE(GetSearch(view).IsOpen());
		// The Add menu run from it opens under the pointer, as its key does, not where the search's field was.
		view.Hover();
		RunFirst(view, "create menu", KeymapActions::c_AddMenu);
		view.GetEditor().Frames(2);
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find("Create.MeshOnly");
		REQUIRE(item);
		const ImVec2 pointer = view.GetPoint();
		CHECK(item->Min.x >= pointer.x - 1.0f);
		CHECK(item->Min.x < pointer.x + ImGui::GetStyle().WindowPadding.x * 4.0f);
		CHECK(item->Min.y >= pointer.y - 1.0f);
		view.Tap(ImGuiKey_Escape);
	}

	TEST_CASE("Up stops at the top, a click on a row runs it, a click outside closes the search and runs nothing")
	{
		ViewportKeys view;
		const EditorViewport& viewport = view.GetContext().GetViewport();
		Search(view, "view");
		REQUIRE(GetSearch(view).GetShown().size() >= 3);
		view.Tap(ImGuiKey_UpArrow);
		CHECK(GetSearch(view).GetHighlighted() == 0);
		view.Tap(ImGuiKey_DownArrow);
		view.Tap(ImGuiKey_DownArrow);
		CHECK(GetSearch(view).GetHighlighted() == 2);
		const int last = static_cast<int>(GetSearch(view).GetShown().size()) - 1;
		for (int press = 0; press <= last + 1; press++)
			view.Tap(ImGuiKey_DownArrow);
		CHECK(GetSearch(view).GetHighlighted() == last);
		view.Tap(ImGuiKey_Escape);

		// A click on the second row runs it (on the release, after the field lost the keyboard).
		Search(view, "quad");
		const std::optional<UI::ItemProbe::Item> row = UI::ItemProbe::Find("ActionSearch.Row.viewport.toggleQuadView");
		REQUIRE(row);
		REQUIRE(viewport.GetLayout() != SceneLayout::Quad);
		view.GetEditor().ClickAt(row->GetCenter());
		view.GetEditor().Frames(2);
		CHECK_FALSE(GetSearch(view).IsOpen());
		CHECK(viewport.GetLayout() == SceneLayout::Quad);

		// A click on the Scene view closes it; what was highlighted does not run.
		Search(view, "quad");
		view.GetEditor().ClickAt(view.GetPoint());
		view.GetEditor().Frames(2);
		CHECK_FALSE(GetSearch(view).IsOpen());
		CHECK(viewport.GetLayout() == SceneLayout::Quad);

		// Edit > Search Actions... opens it too, with its key shown.
		REQUIRE(view.GetEditor().Click("Menu.Edit"));
		view.GetEditor().Frames(2);
		REQUIRE(view.GetEditor().Click("Menu.Edit.SearchActions"));
		view.GetEditor().Frames(2);
		CHECK(GetSearch(view).IsOpen());
		view.Tap(ImGuiKey_Escape);
	}

	TEST_CASE("A view action runs in the view hovered last, not the active one; a view no longer shown leaves it to the active view")
	{
		ViewportKeys view;
		EditorViewport& viewport = view.GetContext().GetViewport();
		view.GetEditor().Run("viewport.setLayout", { { "layout", "quad" } });
		view.GetEditor().Frames(3);
		REQUIRE(viewport.GetActiveViewSlot() == 1);
		const EditorCamera first = viewport.GetView(1).GetCamera();
		const EditorCamera third = viewport.GetView(3).GetCamera();
		HoverSlot(view, 3);
		HoverPanel(view, EditorPanels::c_Hierarchy);
		RunFirst(view, "frame all", KeymapActions::c_FrameAll);
		view.GetEditor().Frames(2);
		CHECK(viewport.GetActiveViewSlot() == 1);
		CHECK(viewport.GetView(3).GetCamera().GetViewMatrix() != third.GetViewMatrix());
		CHECK(viewport.GetView(1).GetCamera().GetViewMatrix() == first.GetViewMatrix());

		// View 2 hovered last, then the single layout, where only view 1 shows: the active view takes it.
		HoverSlot(view, 2);
		view.GetEditor().Run("viewport.setLayout", { { "layout", "single" } });
		view.GetEditor().Frames(3);
		HoverPanel(view, EditorPanels::c_Hierarchy);
		const SceneViewAxis secondAxis = viewport.GetView(2).GetCamera().GetAxis();
		RunFirst(view, "viewport.viewtop", KeymapActions::c_ViewTop);
		view.GetEditor().Frames(2);
		CHECK(viewport.GetView(1).GetCamera().GetAxis() == SceneViewAxis::Top);
		CHECK(viewport.GetView(2).GetCamera().GetAxis() == secondAxis);
	}

	TEST_CASE("Every action the search lists as available runs, with the Scene view or only the Hierarchy shown, in both presets")
	{
		for (const char* preset : { EditorKeymap::c_StrataPreset, EditorKeymap::c_BlenderPreset })
		{
			ViewportKeys view;
			HarnessEditor& editor = view.GetEditor();
			EditorContext& context = editor.Context();
			ChoosePreset(editor, preset);
			const size_t undoBase = context.GetUndoStack().GetPosition();
			// What an action left (a menu, an operation, play, a hidden entity, an undo step, a view layout) is put back.
			const auto restore = [&]()
			{
				view.Tap(ImGuiKey_Escape);
				view.Tap(ImGuiKey_Escape);
				// Stopped as the person stops it (the play key again), which brings the Scene view back in front of the Game view.
				if (context.IsPlaying())
				{
					KeymapInput::Trigger(KeymapActions::c_Play);
					editor.Frames(2);
					REQUIRE_FALSE(context.IsPlaying());
				}
				// Undo itself goes back past the base: redone.
				for (int step = 0; step < 16 && context.GetUndoStack().GetPosition() > undoBase; step++)
					editor.Run("edit.undo");
				for (int step = 0; step < 16 && context.GetUndoStack().GetPosition() < undoBase; step++)
					editor.Run("edit.redo");
				REQUIRE(context.GetUndoStack().GetPosition() == undoBase);
				EditorVisibility& visibility = context.GetViewport().GetVisibility();
				visibility.ClearLocalViews();
				const std::vector<UUID> hidden(visibility.GetHidden().begin(), visibility.GetHidden().end());
				visibility.SetHidden(hidden, false);
				editor.Run("selection.set", { { "entities", nlohmann::json::array({ view.GetEntity() }) } });
				editor.Frames(2);
			};
			for (const bool sceneView : { true, false })
			{
				const std::string state = std::string(preset) + (sceneView ? ", Scene view shown" : ", only the Hierarchy shown");
				INFO(state);
				if (!sceneView)
				{
					editor.Layer->GetPanels().SetOpen(EditorPanels::c_Viewport, false);
					editor.Frames(3);
					REQUIRE_FALSE(editor.Layer->GetPanels().GetShownWindowRect(EditorPanels::c_Viewport).has_value());
				}
				// The mouse over another panel: the search runs actions wherever it is.
				HoverPanel(view, EditorPanels::c_Inspector);
				const std::vector<std::string> actions = GetAvailableActions(view);
				CHECK_FALSE(actions.empty());
				for (const std::string& action : actions)
				{
					// A system file dialog or a compiler: EditorLayer::HandleShortcuts reads them in every frame, ungated.
					if (action == KeymapActions::c_OpenScene || action == KeymapActions::c_SaveSceneAs || action == KeymapActions::c_BuildScripts)
						continue;
					INFO(action);
					KeymapInput::Trigger(action);
					editor.Frames(1);
					CHECK(KeymapInput::GetTriggered().empty());
					restore();
				}
			}
		}
	}

	TEST_CASE("An action that had nothing to work on says so; Select All runs from the Hierarchy alone")
	{
		ViewportKeys view;
		HarnessEditor& editor = view.GetEditor();
		EditorContext& context = editor.Context();
		ChoosePreset(editor, EditorKeymap::c_BlenderPreset);
		view.Hover();
		editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		editor.Frames(2);
		context.GetNotifications().Clear();
		const glm::mat4 before = context.GetActiveScene()->GetWorldTransform(context.GetActiveScene()->GetEntityByUUID(*UUIDFromJson(view.GetEntity())));
		RunFirst(view, "move modal", KeymapActions::c_ModalMove);
		editor.Frames(3);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.ModalHeader").has_value());
		const std::deque<EditorNotification>& active = context.GetNotifications().GetActive();
		REQUIRE(active.size() == 1);
		CHECK(active.front().Title == "Move (Modal) did nothing here");
		CHECK(context.GetActiveScene()->GetWorldTransform(context.GetActiveScene()->GetEntityByUUID(*UUIDFromJson(view.GetEntity()))) == before);

		// With the Scene view closed, Select All from the search selects through the Hierarchy.
		editor.Layer->GetPanels().SetOpen(EditorPanels::c_Viewport, false);
		editor.Frames(3);
		HoverPanel(view, EditorPanels::c_Hierarchy);
		RunFirst(view, "select all", KeymapActions::c_SelectAll);
		editor.Frames(2);
		CHECK(context.GetSelection().size() == view.CountEntities());
	}

	TEST_CASE("Rows keep their keys inside and names whole at 100% and at 150%, and a long reason ends with an ellipsis")
	{
		for (const ImGuiHarness::Specification& specification : { ImGuiHarness::Specification { ImVec2(1280.0f, 720.0f), 1.0f },
			ImGuiHarness::Specification { ImVec2(2400.0f, 1350.0f), 1.5f } })
		{
			INFO("scale ", specification.ContentScale);
			ViewportKeys view(specification);
			for (const char* preset : { EditorKeymap::c_StrataPreset, EditorKeymap::c_BlenderPreset })
			{
				ChoosePreset(view.GetEditor(), preset);
				view.Hover();
				// The rows with the longest names, reasons and keys.
				for (const char* text : { "", "select menu", "orbit", "constrain", "trackball", "duplicate", "view" })
				{
					const std::string what = std::string(preset) + ": " + text;
					INFO(what);
					Search(view, text);
					size_t checked = 0;
					for (const ActionSearch::Entry* entry : GetSearch(view).GetShown())
					{
						const std::optional<UI::ItemProbe::Item> row = UI::ItemProbe::Find("ActionSearch.Row." + entry->Key);
						if (!row)
							continue; // Scrolled out of the list
						INFO(entry->Key);
						checked++;
						const std::optional<UI::ItemProbe::Item> name = UI::ItemProbe::Find("ActionSearch.Name." + entry->Key);
						REQUIRE(name);
						CHECK(name->Text.empty());
						if (const std::optional<UI::ItemProbe::Item> keys = UI::ItemProbe::Find("ActionSearch.Keys." + entry->Key))
						{
							CHECK(keys->Min.x > name->Max.x);
							CHECK(keys->Max.x < row->Max.x - 1.0f);
						}
					}
					CHECK_MESSAGE(checked > 0, GetSearch(view).GetShown().size(), " shown");
					view.Tap(ImGuiKey_Escape);
				}
			}
		}
		// The parts' places within a row: a cut name only when the keys leave too little room.
		const ActionSearch::RowLayout fits = ActionSearch::LayoutRow(500.0f, 120.0f, 80.0f, 8.0f);
		CHECK(fits.NameMax == 120.0f);
		CHECK(fits.ChordsMin == 412.0f);
		CHECK(fits.DetailMin == 136.0f);
		CHECK(fits.DetailMax == 396.0f);
		const ActionSearch::RowLayout tight = ActionSearch::LayoutRow(200.0f, 150.0f, 80.0f, 8.0f);
		CHECK(tight.NameMax == 96.0f);
		CHECK(tight.DetailMax <= tight.DetailMin);
		const ActionSearch::RowLayout keyless = ActionSearch::LayoutRow(200.0f, 150.0f, 0.0f, 8.0f);
		CHECK(keyless.NameMax == 150.0f);
		CHECK(keyless.DetailMax == 184.0f);
	}
}

TEST_SUITE("Editor.UI.Keymap.Search")
{
	TEST_CASE("A triggered action answers its first reader once, a later trigger replaces it, and one not taken is dropped and returned")
	{
		ViewportKeys view;
		using namespace KeymapActions;
		// Between frames: the editor's BeginFrame already ran for the last frame.
		KeymapInput::Trigger(c_Hide);
		CHECK(KeymapInput::BeginFrame().empty());
		CHECK(KeymapInput::GetTriggered() == c_Hide);
		CHECK(KeymapInput::IsPressed(c_Hide));
		CHECK_FALSE(KeymapInput::IsPressed(c_Hide));
		CHECK(KeymapInput::GetTriggered().empty());

		KeymapInput::Trigger(c_Hide);
		KeymapInput::Trigger(c_Reveal);
		CHECK(KeymapInput::BeginFrame().empty());
		CHECK_FALSE(KeymapInput::IsPressed(c_Hide));
		CHECK(KeymapInput::GetTriggered() == c_Reveal);
		CHECK(KeymapInput::BeginFrame() == c_Reveal);
		CHECK(KeymapInput::GetTriggered().empty());

		// Another keymap (another editor, or none) drops what waits.
		KeymapInput::Trigger(c_Hide);
		KeymapInput::SetKeymap(nullptr);
		KeymapInput::SetKeymap(&view.GetContext().GetKeymap());
		CHECK(KeymapInput::BeginFrame().empty());
		CHECK(KeymapInput::GetTriggered().empty());
	}
}
