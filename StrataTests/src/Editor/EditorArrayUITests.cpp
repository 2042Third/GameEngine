#include <doctest/doctest.h>

#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorKeymapSettings.h"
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

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <optional>
#include <string>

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
			"Array.WorldAxes", "Array.Rotation", "Array.Around.Origin", "Array.Around.Cursor", "Array.Make", "Array.Cancel" })
		{
			CAPTURE(field);
			CHECK(UI::ItemProbe::Find(field).has_value());
		}
		CHECK(UI::ItemProbe::Find("Array.Count")->Text == "4");
		CHECK_FALSE(UI::ItemProbe::Find("Array.Offset").has_value());
		// The offset's field replaces the gap's.
		REQUIRE(editor.Click("Array.Mode.Offset"));
		CHECK(UI::ItemProbe::Find("Array.Offset").has_value());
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
}
