#include <doctest/doctest.h>

#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorNotifications.h"
#include "Editor/SceneCursor.h"
#include "Editor/UndoStack.h"
#include "Editor/ViewportKeys.h"
#include "EditorLayer.h"
#include "UI/ArrayDialog.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Math/Math.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	void ChooseBlenderKeys(ViewportKeys& view)
	{
		view.GetEditor().Run("preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection },
			{ "value", { { EditorKeymapSettings::c_PresetField, EditorKeymap::c_BlenderPreset } } } });
		view.GetEditor().Frames(1);
		REQUIRE(view.GetContext().GetKeymap().GetPreset() == EditorKeymap::c_BlenderPreset);
		view.Hover();
	}

	size_t GetUndoCount(ViewportKeys& view) { return view.GetContext().GetUndoStack().GetHistory().size(); }

	UI::ItemProbe::Item Probe(std::string_view key)
	{
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
		REQUIRE_MESSAGE(item.has_value(), "No item ", std::string(key), " in the last frame");
		return *item;
	}

	void PressKey(HarnessEditor& editor, ImGuiKey key)
	{
		editor.Harness.SetKey(key, true);
		editor.Frames(1);
		editor.Harness.SetKey(key, false);
		editor.Frames(2);
	}

	// Ctrl+click on a drag field turns it into text; its text is replaced by `text`, and Enter applies it unless `enter` is false.
	void TypeNumber(HarnessEditor& editor, std::string_view probeKey, std::string_view text, bool enter = true)
	{
		// The modifier in a frame of its own: ImGui applies input queued after a key change a frame later.
		editor.Harness.SetKey(ImGuiMod_Ctrl, true);
		editor.Frames(1);
		editor.ClickAt(Probe(probeKey).GetCenter());
		editor.Harness.SetKey(ImGuiKey_A, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_A, false);
		editor.Harness.SetKey(ImGuiMod_Ctrl, false);
		editor.Frames(1);
		editor.Harness.TypeText(text);
		editor.Frames(1);
		if (enter)
			PressKey(editor, ImGuiKey_Enter);
	}

	bool HasNotification(EditorContext& context, std::string_view title)
	{
		const auto& active = context.GetNotifications().GetActive();
		return std::any_of(active.begin(), active.end(), [title](const EditorNotification& notification) { return notification.Title == title; });
	}

	glm::vec3 GetSelectedPosition(ViewportKeys& view)
	{
		const Entity selected = view.GetContext().GetPrimarySelection();
		REQUIRE(selected);
		return glm::vec3(view.GetContext().GetActiveScene()->GetWorldTransform(selected)[3]);
	}

}

TEST_SUITE("Editor.UI.Gizmo.Modal")
{
	TEST_CASE("Shift+D, G X 2, Enter, then Shift+R four times lays out five posts 2 m apart, each repeat one undo step")
	{
		ViewportKeys view;
		ChooseBlenderKeys(view);
		const glm::vec3 start = GetSelectedPosition(view);
		const size_t entities = view.CountEntities();
		const size_t steps = GetUndoCount(view);

		view.Tap(ImGuiKey_D, { ImGuiMod_Shift });
		view.Tap(ImGuiKey_X);
		view.GetEditor().Harness.TypeText("2");
		view.GetEditor().Frames(2);
		view.Tap(ImGuiKey_Enter);
		CHECK(view.CountEntities() == entities + 1);
		CHECK(GetUndoCount(view) == steps + 1);
		CHECK(GetSelectedPosition(view).x == doctest::Approx(start.x + 2.0f));

		for (int repeat = 1; repeat <= 4; repeat++)
		{
			CAPTURE(repeat);
			view.Tap(ImGuiKey_R, { ImGuiMod_Shift });
			CHECK(view.CountEntities() == entities + 1 + static_cast<size_t>(repeat));
			CHECK(GetUndoCount(view) == steps + 1 + static_cast<size_t>(repeat));
			CHECK(GetSelectedPosition(view).x == doctest::Approx(start.x + 2.0f * static_cast<float>(repeat + 1)));
			CHECK(GetSelectedPosition(view).y == doctest::Approx(start.y));
			CHECK(view.GetContext().GetUndoStack().GetUndoName().ends_with("and Move"));
		}
		// One undo takes back one repeat: the copy and its move.
		REQUIRE(view.GetContext().Undo());
		CHECK(view.CountEntities() == entities + 4);

		// After an undo, Shift+R does nothing (the repeat is over, also after a redo).
		view.GetEditor().Run("selection.set", { { "entities", { view.GetEntity() } } });
		view.Tap(ImGuiKey_R, { ImGuiMod_Shift });
		CHECK(view.CountEntities() == entities + 4);
		REQUIRE(view.GetContext().Redo());
		view.Tap(ImGuiKey_R, { ImGuiMod_Shift });
		CHECK(view.CountEntities() == entities + 5);

		// Nor after any other edit: a new duplicate and move, then a rename, then Shift+R.
		view.Tap(ImGuiKey_D, { ImGuiMod_Shift });
		view.Tap(ImGuiKey_Enter);
		CHECK(view.CountEntities() == entities + 6);
		view.GetEditor().Run("entity.rename", { { "entity", view.GetEntity() }, { "name", "Post" } });
		const size_t renamed = GetUndoCount(view);
		view.Tap(ImGuiKey_R, { ImGuiMod_Shift });
		CHECK(view.CountEntities() == entities + 6);
		CHECK(GetUndoCount(view) == renamed);
	}

	TEST_CASE("Shift+R without a duplicate and move before it does nothing, and Strata's keys leave it unbound")
	{
		ViewportKeys view;
		ChooseBlenderKeys(view);
		const size_t entities = view.CountEntities();
		view.Tap(ImGuiKey_R, { ImGuiMod_Shift });
		CHECK(view.CountEntities() == entities);
		// A plain G move is no duplicate: nothing to repeat either.
		view.Tap(ImGuiKey_G);
		view.Tap(ImGuiKey_X);
		view.GetEditor().Harness.TypeText("1");
		view.GetEditor().Frames(2);
		view.Tap(ImGuiKey_Enter);
		view.Tap(ImGuiKey_R, { ImGuiMod_Shift });
		CHECK(view.CountEntities() == entities);
		CHECK(view.GetContext().GetKeymap().GetChords(KeymapActions::c_RepeatLast, EditorKeymap::c_StrataPreset).empty());
		// Each Shift+R that does nothing says why.
		CHECK(HasNotification(view.GetContext(), "Nothing repeated"));
	}

	TEST_CASE("Repeat Last continues a row from another Scene view and from the Edit menu, which offers it only while it can")
	{
		ViewportKeys view;
		ChooseBlenderKeys(view);
		HarnessEditor& editor = view.GetEditor();
		const glm::vec3 start = GetSelectedPosition(view);
		const size_t entities = view.CountEntities();
		view.Tap(ImGuiKey_D, { ImGuiMod_Shift });
		view.Tap(ImGuiKey_X);
		editor.Harness.TypeText("2");
		editor.Frames(2);
		view.Tap(ImGuiKey_Enter);
		REQUIRE(view.CountEntities() == entities + 1);

		// The repeat belongs to the editor, not to the view that made it: the Edit menu continues the row.
		REQUIRE(editor.Click("Menu.Edit"));
		REQUIRE(Probe("Menu.Edit.RepeatLast").Enabled);
		REQUIRE(editor.Click("Menu.Edit.RepeatLast"));
		CHECK(view.CountEntities() == entities + 2);
		CHECK(GetSelectedPosition(view).x == doctest::Approx(start.x + 4.0f));
		CHECK(view.GetContext().GetUndoStack().GetUndoName().ends_with("and Move"));
		// And Shift+R over the view goes on from there.
		view.Hover();
		view.Tap(ImGuiKey_R, { ImGuiMod_Shift });
		CHECK(view.CountEntities() == entities + 3);
		CHECK(GetSelectedPosition(view).x == doctest::Approx(start.x + 6.0f));

		// After another edit the menu item is off.
		editor.Run("entity.rename", { { "entity", view.GetEntity() }, { "name", "Post" } });
		REQUIRE(editor.Click("Menu.Edit"));
		CHECK_FALSE(Probe("Menu.Edit.RepeatLast").Enabled);
		PressKey(editor, ImGuiKey_Escape);
	}

	TEST_CASE("A repeat whose copies cannot move leaves no step, nothing to redo, and says why")
	{
		ViewportKeys view;
		ChooseBlenderKeys(view);
		HarnessEditor& editor = view.GetEditor();
		const size_t entities = view.CountEntities();
		view.Tap(ImGuiKey_D, { ImGuiMod_Shift });
		view.Tap(ImGuiKey_X);
		editor.Harness.TypeText("2");
		editor.Frames(2);
		view.Tap(ImGuiKey_Enter);
		REQUIRE(view.CountEntities() == entities + 1);
		REQUIRE(view.GetContext().GetViewport().CanRepeat(view.GetContext().GetUndoStack()));

		// A parent of zero scale, set without an undo step (as a script could): no copy under it can be placed.
		const Entity copy = view.GetContext().GetPrimarySelection();
		REQUIRE(copy);
		Scene& scene = *view.GetContext().GetActiveScene();
		Entity parent = scene.CreateEntity("Flat");
		parent.GetComponent<TransformComponent>().Scale = glm::vec3(0.0f);
		parent.MarkModified<TransformComponent>();
		scene.SetParent(copy, parent, false);
		const size_t steps = GetUndoCount(view);
		const size_t count = view.CountEntities();
		const UndoStack& undo = view.GetContext().GetUndoStack();
		const uint64_t serial = undo.GetLatestSerial();
		view.Tap(ImGuiKey_R, { ImGuiMod_Shift });
		CHECK(view.CountEntities() == count);
		CHECK(GetUndoCount(view) == steps);
		CHECK(undo.GetLatestSerial() == serial);
		CHECK_FALSE(undo.CanRedo());
		CHECK(HasNotification(view.GetContext(), "Nothing repeated"));
		CHECK_FALSE(view.GetContext().GetViewport().GetRepeat().has_value());
	}
}

TEST_SUITE("Editor.UI.Array")
{
	TEST_CASE("Entity > Array... opens with the selection, shows its fields, and Make Array lays out the copies in one undo step")
	{
		ViewportKeys view;
		HarnessEditor& editor = view.GetEditor();
		Scene& scene = *view.GetContext().GetActiveScene();
		const nlohmann::json board = editor.Run("entity.create", { { "name", "Board" }, { "components", {
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } },
			{ "Transform", { { "Scale", { 1.5, 0.1, 0.4 } } } } } } })["id"];
		editor.Run("selection.set", { { "entities", { board } } });
		editor.Frames(2);
		const size_t entities = view.CountEntities();
		const size_t steps = GetUndoCount(view);

		REQUIRE(editor.Click("Menu.Entity"));
		REQUIRE(editor.Click("Menu.Entity.Array"));
		ArrayDialog& dialog = editor.Layer->GetArrayDialog();
		CHECK(dialog.IsOpen());
		for (const char* field : { "Array.Count", "Array.Mode.Gap", "Array.Mode.Offset", "Array.Gap", "Array.Axis.X", "Array.Axis.Y", "Array.Axis.Z",
			"Array.Space.Own", "Array.Space.World", "Array.Rotation", "Array.Rotation.X.Value", "Array.Around.Origin", "Array.Around.Cursor", "Array.Make",
			"Array.Cancel" })
		{
			CAPTURE(field);
			CHECK(UI::ItemProbe::Find(field).has_value());
		}
		// Around asks only once there is a turn.
		CHECK_FALSE(UI::ItemProbe::Find("Array.Around.Cursor")->Enabled);
		CHECK(UI::ItemProbe::Find("Array.Count")->Text == "4");
		CHECK_FALSE(UI::ItemProbe::Find("Array.Offset").has_value());
		// The offset's fields replace the gap's.
		REQUIRE(editor.Click("Array.Mode.Offset"));
		CHECK(UI::ItemProbe::Find("Array.Offset").has_value());
		CHECK(UI::ItemProbe::Find("Array.Offset.Y.Value").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Array.Gap").has_value());
		REQUIRE(editor.Click("Array.Mode.Gap"));

		// A gap that would overlap the copies more than their size: the command's reason shows, nothing is made, the dialog stays.
		dialog.GetFields().Gap = -2.0f;
		editor.Frames(1);
		REQUIRE(editor.Click("Array.Make"));
		editor.Frames(1);
		CHECK(dialog.IsOpen());
		REQUIRE(UI::ItemProbe::Find("Array.Error").has_value());
		CHECK(UI::ItemProbe::Find("Array.Error")->Text.find("'gap' must leave the copies apart") != std::string::npos);
		CHECK(view.CountEntities() == entities);

		dialog.GetFields().Gap = 0.1f;
		dialog.GetFields().Count = 3;
		editor.Frames(1);
		REQUIRE(editor.Click("Array.Make"));
		editor.Frames(2);
		CHECK_FALSE(dialog.IsOpen());
		CHECK(view.CountEntities() == entities + 3);
		CHECK(GetUndoCount(view) == steps + 1);
		// The copies follow the board along X, 1.5 + 0.1 m apart: the last one 4.8 m from it.
		const Entity original = scene.GetEntityByUUID(*UUIDFromJson(board));
		size_t copies = 0;
		for (const UUID id : scene.GetRootEntities())
		{
			const Entity sibling = scene.GetEntityByUUID(id);
			if (sibling != original && sibling.GetName().starts_with("Board"))
			{
				copies++;
				const float x = scene.GetWorldTransform(sibling)[3].x - scene.GetWorldTransform(original)[3].x;
				CHECK(std::abs(x / 1.6f - std::round(x / 1.6f)) < 1e-4f);
				CHECK(x <= 4.8f + 1e-4f);
			}
		}
		CHECK(copies == 3);

		// Cancel makes nothing.
		REQUIRE(editor.Click("Menu.Entity"));
		REQUIRE(editor.Click("Menu.Entity.Array"));
		REQUIRE(editor.Click("Array.Cancel"));
		CHECK_FALSE(dialog.IsOpen());
		CHECK(view.CountEntities() == entities + 3);
	}

	TEST_CASE("A right click, Escape and undo cancel a drag of the Array dialog's fields, and neither close it nor undo a step")
	{
		ViewportKeys view;
		HarnessEditor& editor = view.GetEditor();
		const size_t steps = GetUndoCount(view);
		REQUIRE(editor.Click("Menu.Entity"));
		REQUIRE(editor.Click("Menu.Entity.Array"));
		const ArrayDialog& dialog = editor.Layer->GetArrayDialog();
		editor.Frames(3);
		REQUIRE(dialog.IsOpen());
		enum class Cancel { RightClick, Escape, Undo };
		auto check = [&](const std::string& field)
		{
			const std::string before = Probe(field).Text;
			for (const Cancel cancel : { Cancel::RightClick, Cancel::Escape, Cancel::Undo })
			{
				CAPTURE(field);
				CAPTURE(static_cast<int>(cancel));
				// Each drag from another place: two quick clicks on one are a double click, which types.
				const ImVec2 center = Probe(field).GetCenter();
				const ImVec2 start(center.x + 12.0f * static_cast<float>(cancel), center.y);
				editor.Harness.MoveMouse(start);
				editor.Frames(2);
				editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
				editor.Frames(1);
				for (int step = 1; step <= 5; step++)
				{
					editor.Harness.MoveMouse(ImVec2(start.x + 12.0f * static_cast<float>(step), start.y));
					editor.Frames(1);
				}
				CHECK(Probe(field).Text != before);
				if (cancel == Cancel::RightClick)
				{
					editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
					editor.Frames(2);
					editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
					editor.Frames(2);
				}
				else if (cancel == Cancel::Escape)
				{
					PressKey(editor, ImGuiKey_Escape);
				}
				else
				{
					editor.Harness.SetKey(ImGuiMod_Ctrl, true);
					PressKey(editor, ImGuiKey_Z);
					editor.Harness.SetKey(ImGuiMod_Ctrl, false);
					editor.Frames(1);
				}
				CHECK(Probe(field).Text == before);
				editor.Harness.MoveMouse(ImVec2(start.x + 120.0f, start.y));
				editor.Frames(2);
				editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
				editor.Frames(3);
				REQUIRE(dialog.IsOpen());
				CHECK(Probe(field).Text == before);
				CHECK(GetUndoCount(view) == steps);
			}
		};
		check("Array.Gap");
		REQUIRE(editor.Click("Array.Mode.Offset"));
		editor.Frames(2);
		check("Array.Offset.X.Value");
		// Without a drag Escape closes the dialog, as ever.
		PressKey(editor, ImGuiKey_Escape);
		CHECK_FALSE(dialog.IsOpen());
	}

	TEST_CASE("The Array dialog is filled by typing and clicking: copies, gap, Z, world axes, an offset turned about the cursor; the row is selected")
	{
		ViewportKeys view;
		HarnessEditor& editor = view.GetEditor();
		Scene& scene = *view.GetContext().GetActiveScene();
		const nlohmann::json board = editor.Run("entity.create", { { "name", "Board" }, { "components", {
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } },
			{ "Transform", { { "Scale", { 1.5, 0.1, 0.4 } } } } } } })["id"];
		const UUID boardID = *UUIDFromJson(board);
		// Nothing selected: nothing to copy, the item is off.
		editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		REQUIRE(editor.Click("Menu.Entity"));
		CHECK_FALSE(Probe("Menu.Entity.Array").Enabled);
		PressKey(editor, ImGuiKey_Escape);
		editor.Run("selection.set", { { "entities", { board } } });
		editor.Frames(2);
		const size_t entities = view.CountEntities();
		ArrayDialog& dialog = editor.Layer->GetArrayDialog();

		REQUIRE(editor.Click("Menu.Entity"));
		REQUIRE(editor.Click("Menu.Entity.Array"));
		REQUIRE(editor.ReplaceText("Array.Count", "2"));
		PressKey(editor, ImGuiKey_Tab);
		CHECK(Probe("Array.Count").Text == "2");
		TypeNumber(editor, "Array.Gap", "0.5");
		CHECK(dialog.GetFields().Gap == doctest::Approx(0.5f));
		REQUIRE(editor.Click("Array.Axis.Z"));
		REQUIRE(editor.Click("Array.Space.World"));
		REQUIRE(editor.Click("Array.Make"));
		editor.Frames(2);
		REQUIRE_FALSE(dialog.IsOpen());
		CHECK(view.CountEntities() == entities + 2);
		// Along the world's Z by the board's depth and the gap; the board and both copies selected.
		const std::vector<UUID>& row = view.GetContext().GetSelection();
		REQUIRE(row.size() == 3);
		CHECK(row.front() == boardID);
		for (size_t index = 1; index < row.size(); index++)
		{
			CAPTURE(index);
			const glm::vec3 position(scene.GetWorldTransform(scene.GetEntityByUUID(row[index]))[3]);
			CHECK(Math::IsNearlyEqual(position, glm::vec3(0.0f, 0.0f, 0.9f * static_cast<float>(index)), 1e-4f));
		}

		// Escape while a field is typed in reverts the field and keeps the dialog; Escape again closes it.
		editor.Run("selection.set", { { "entities", { board } } });
		REQUIRE(editor.Click("Menu.Entity"));
		REQUIRE(editor.Click("Menu.Entity.Array"));
		TypeNumber(editor, "Array.Gap", "7", false);
		PressKey(editor, ImGuiKey_Escape);
		CHECK(dialog.IsOpen());
		CHECK(dialog.GetFields().Gap == doctest::Approx(0.5f));
		PressKey(editor, ImGuiKey_Escape);
		CHECK_FALSE(dialog.IsOpen());
		CHECK(view.CountEntities() == entities + 2);

		// An offset up with a quarter turn about the 3D cursor beside the board.
		view.GetContext().GetSceneCursor().Position = glm::vec3(2.0f, 0.0f, 0.0f);
		REQUIRE(editor.Click("Menu.Entity"));
		REQUIRE(editor.Click("Menu.Entity.Array"));
		REQUIRE(editor.ReplaceText("Array.Count", "1"));
		PressKey(editor, ImGuiKey_Tab);
		REQUIRE(editor.Click("Array.Mode.Offset"));
		TypeNumber(editor, "Array.Offset.X.Value", "0");
		TypeNumber(editor, "Array.Offset.Y.Value", "1");
		TypeNumber(editor, "Array.Rotation.Y.Value", "90");
		CHECK(dialog.GetFields().Offset == glm::vec3(0.0f, 1.0f, 0.0f));
		CHECK(dialog.GetFields().Rotation == glm::vec3(0.0f, 90.0f, 0.0f));
		REQUIRE(Probe("Array.Around.Cursor").Enabled);
		REQUIRE(editor.Click("Array.Around.Cursor"));
		REQUIRE(editor.Click("Array.Make"));
		editor.Frames(2);
		REQUIRE_FALSE(dialog.IsOpen());
		REQUIRE(view.GetContext().GetSelection().size() == 2);
		const Entity turned = scene.GetEntityByUUID(view.GetContext().GetSelection()[1]);
		// The board's origin, 2 m from the cursor, turned a quarter about it, then 1 m up.
		CHECK(Math::IsNearlyEqual(glm::vec3(scene.GetWorldTransform(turned)[3]), glm::vec3(2.0f, 1.0f, 2.0f), 1e-4f));
	}
}
