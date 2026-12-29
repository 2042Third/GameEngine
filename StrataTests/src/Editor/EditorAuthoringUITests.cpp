#include <doctest/doctest.h>

#include "Animation/SkinnedGltf.h"
#include "Audio/AudioTestUtils.h"
#include "Editor/CommandJournal.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "EditorLayer.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "Panels/ContentBrowserPanel.h"
#include "Panels/InspectorPanel.h"
#include "Panels/SceneHierarchyPanel.h"
#include "Scripting/ScriptTestUtils.h"
#include "TestHelpers.h"
#include "UI/EditorActions.h"
#include "UI/EntityIcons.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/PropertyWidgets.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Audio/AudioComponents.h>
#include <Strata/Audio/AudioEngine.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/GameUI/GameUIComponents.h>
#include <Strata/ImGui/ImGuiRenderer.h>
#include <Strata/Math/Math.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Reflection/ComponentRegistry.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/Texture.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/PhysicsLayerSettings.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scripting/ScriptingComponents.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The authoring UI through the harness: the Hierarchy (rows, selection, rename, drops, filters), the Inspector (axis labels,
// component menus, several entities, scene settings), the Asset inspector (materials, import settings) and the shortcuts
// that act on the selection only where the keyboard focus is.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// An editor without a project, past the launcher.
	struct AuthoringEditor : HarnessEditor
	{
		explicit AuthoringEditor(const ImGuiHarness::Specification& specification = {}, EditorOptions options = {})
			: HarnessEditor(specification, std::move(options))
		{
			if (!Context().HasProject())
				Layer->DismissLauncher();
			Frames(2);
		}

		UUID Create(const std::string& name, const nlohmann::json& extra = nlohmann::json::object())
		{
			nlohmann::json parameters = extra;
			parameters["name"] = name;
			return *UUIDFromJson(Run("entity.create", parameters)["id"]);
		}

		Entity Get(UUID id) { return Context().GetActiveScene()->GetEntityByUUID(id); }
		size_t UndoPosition() { return Context().GetUndoStack().GetPosition(); }

		SceneHierarchyPanel& Hierarchy()
		{
			SceneHierarchyPanel* panel = Layer->GetPanels().Get<SceneHierarchyPanel>(EditorPanels::c_Hierarchy);
			REQUIRE(panel);
			return *panel;
		}

		SceneHierarchyPanel::RowRect Row(UUID id)
		{
			const std::optional<SceneHierarchyPanel::RowRect> rect = Hierarchy().FindRowRect(id);
			REQUIRE_MESSAGE(rect.has_value(), "The row of ", id.ToString(), " was not drawn");
			return *rect;
		}

		static ImVec2 Center(const SceneHierarchyPanel::RowRect& rect) { return ImVec2((rect.Min.x + rect.Max.x) * 0.5f, (rect.Min.y + rect.Max.y) * 0.5f); }

		// Frames past ImGui's double-click time, so the next click is a click of its own.
		void Pause() { Frames(30); }

		void ClickWith(const ImVec2& position, ImGuiKey modifier)
		{
			// The modifier in a frame of its own: ImGui applies input queued after a key change a frame later.
			if (modifier != ImGuiKey_None)
			{
				Harness.SetKey(modifier, true);
				Frames(1);
			}
			ClickAt(position);
			if (modifier != ImGuiKey_None)
				Harness.SetKey(modifier, false);
			Frames(1);
		}

		void ClickRow(UUID id, ImGuiKey modifier = ImGuiKey_None)
		{
			ClickWith(Center(Row(id)), modifier);
			Pause();
		}

		// A key pressed and released (with a modifier held around it).
		void Press(ImGuiKey key, ImGuiKey modifier = ImGuiKey_None)
		{
			if (modifier != ImGuiKey_None)
			{
				Harness.SetKey(modifier, true);
				Frames(1);
			}
			Harness.SetKey(key, true);
			Frames(1);
			Harness.SetKey(key, false);
			Frames(1);
			if (modifier != ImGuiKey_None)
			{
				Harness.SetKey(modifier, false);
				Frames(1);
			}
		}

		// Presses the left button at `from`, moves to `to` over a few frames (past the drag threshold) and releases.
		void Drag(const ImVec2& from, const ImVec2& to)
		{
			Harness.MoveMouse(from);
			Frames(1);
			Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			Frames(1);
			for (int step = 1; step <= 4; step++)
			{
				const float t = static_cast<float>(step) / 4.0f;
				Harness.MoveMouse(ImVec2(from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t));
				Frames(1);
			}
			Frames(1);
			Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			Frames(2);
		}

		void FocusPanel(const char* id)
		{
			Layer->GetPanels().Focus(id);
			Frames(2);
		}

		ImVec2 ProbeCenter(std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key), " in the last frame");
			return item->GetCenter();
		}

		std::string ProbeText(std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key), " in the last frame");
			return item->Text;
		}

		// Types a number into a drag field (Ctrl+click turns it into text) in place of its value and presses Enter.
		void TypeNumber(std::string_view probeKey, std::string_view text)
		{
			ClickWith(ProbeCenter(probeKey), ImGuiMod_Ctrl);
			Harness.SetKey(ImGuiMod_Ctrl, true);
			Harness.SetKey(ImGuiKey_A, true);
			Frames(1);
			Harness.SetKey(ImGuiKey_A, false);
			Harness.SetKey(ImGuiMod_Ctrl, false);
			Frames(1);
			Harness.TypeText(text);
			Frames(1);
			Press(ImGuiKey_Enter);
		}

		std::vector<std::string> RootNames()
		{
			std::vector<std::string> names;
			for (const UUID id : Context().GetActiveScene()->GetRootEntities())
				names.push_back(Get(id).GetName());
			return names;
		}
	};

}

TEST_SUITE("Editor.UI.Hierarchy")
{
	TEST_CASE("Rows select with clicks; Ctrl toggles and Shift selects a range")
	{
		AuthoringEditor editor;
		std::vector<UUID> ids;
		for (int index = 0; index < 6; index++)
			ids.push_back(editor.Create(fmt::format("Row {}", index)));
		editor.Frames(2);
		EditorContext& context = editor.Context();

		editor.ClickRow(ids[1]);
		CHECK(context.GetSelection() == std::vector<UUID> { ids[1] });
		editor.ClickRow(ids[3], ImGuiMod_Ctrl);
		CHECK(context.GetSelection() == std::vector<UUID> { ids[1], ids[3] });
		CHECK(context.GetPrimarySelection().GetUUID() == ids[3]);
		editor.ClickRow(ids[1], ImGuiMod_Ctrl);
		CHECK(context.GetSelection() == std::vector<UUID> { ids[3] });

		editor.ClickRow(ids[0]);
		editor.ClickRow(ids[4], ImGuiMod_Shift);
		std::vector<UUID> range = context.GetSelection();
		CHECK(range.size() == 5);
		for (int index = 0; index <= 4; index++)
			CHECK(context.IsSelected(ids[static_cast<size_t>(index)]));
		// The row clicked last is the primary selection.
		CHECK(context.GetPrimarySelection().GetUUID() == ids[4]);

		// A click on the space below the rows clears the selection.
		const SceneHierarchyPanel::RowRect last = editor.Row(ids[5]);
		editor.ClickWith(ImVec2((last.Min.x + last.Max.x) * 0.5f, last.Max.y + ImGui::GetFrameHeight() * 3.0f), ImGuiKey_None);
		CHECK(context.GetSelection().empty());
	}

	TEST_CASE("A Shift+click range starts at the entity clicked first, also after rows appeared above it")
	{
		AuthoringEditor editor;
		const UUID parent = editor.Create("Parent");
		for (int index = 0; index < 3; index++)
			editor.Create(fmt::format("Child {}", index), { { "parent", UUIDToJson(parent) } });
		std::vector<UUID> rows;
		for (int index = 0; index < 5; index++)
			rows.push_back(editor.Create(fmt::format("Row {}", index)));
		editor.Frames(2);
		REQUIRE_FALSE(editor.Hierarchy().GetView().IsExpanded(parent));
		EditorContext& context = editor.Context();

		editor.ClickRow(rows[1]);
		REQUIRE(context.GetSelection() == std::vector<UUID> { rows[1] });
		// Opened with its arrow: three rows appear above the clicked one, and the click on the arrow selects nothing.
		const SceneHierarchyPanel::RowRect parentRow = editor.Row(parent);
		editor.ClickWith(ImVec2(parentRow.Min.x + ImGui::GetStyle().FramePadding.x + ImGui::GetFontSize() * 0.5f, AuthoringEditor::Center(parentRow).y), ImGuiKey_None);
		editor.Pause();
		REQUIRE(editor.Hierarchy().GetView().IsExpanded(parent));
		REQUIRE(context.GetSelection() == std::vector<UUID> { rows[1] });

		// The range runs from the entity clicked first to the one clicked now, whatever rows they are on now.
		editor.ClickRow(rows[3], ImGuiMod_Shift);
		CHECK(context.GetSelection().size() == 3);
		for (int index = 1; index <= 3; index++)
			CHECK(context.IsSelected(rows[static_cast<size_t>(index)]));
		CHECK(context.GetPrimarySelection().GetUUID() == rows[3]);
	}

	TEST_CASE("Inline rename commits on Enter and cancels on Escape")
	{
		AuthoringEditor editor;
		const UUID id = editor.Create("Original");
		editor.Frames(2);
		editor.ClickRow(id);
		REQUIRE(editor.Context().IsSelected(id));
		const size_t position = editor.UndoPosition();

		// F2 (the panel has the focus after the click): a text field over the row, holding the name selected.
		editor.Press(ImGuiKey_F2);
		editor.Frames(1);
		CHECK(editor.Hierarchy().IsRenaming());
		REQUIRE(UI::ItemProbe::Find("Hierarchy.Rename").has_value());
		CHECK(ImGui::GetIO().WantTextInput);
		editor.Harness.TypeText("Renamed");
		editor.Frames(1);
		editor.Press(ImGuiKey_Enter);
		CHECK_FALSE(editor.Hierarchy().IsRenaming());
		CHECK(editor.Get(id).GetName() == "Renamed");
		CHECK(editor.UndoPosition() == position + 1);
		CHECK(editor.Context().GetUndoStack().GetUndoName() == "Rename 'Original' to 'Renamed'");

		// Escape keeps the name.
		CHECK(editor.Context().IsSelected(id));
		editor.Press(ImGuiKey_F2);
		REQUIRE(editor.Hierarchy().IsRenaming());
		editor.Harness.TypeText("Discarded");
		editor.Frames(1);
		editor.Press(ImGuiKey_Escape);
		CHECK_FALSE(editor.Hierarchy().IsRenaming());
		CHECK(editor.Get(id).GetName() == "Renamed");
		CHECK(editor.UndoPosition() == position + 1);
		// Escape ended the rename, not the selection.
		CHECK(editor.Context().IsSelected(id));

		// A double click on the name renames too.
		editor.Pause();
		const ImVec2 center = AuthoringEditor::Center(editor.Row(id));
		editor.ClickAt(center);
		editor.ClickAt(center);
		editor.Frames(1);
		CHECK(editor.Hierarchy().IsRenaming());
		editor.Press(ImGuiKey_Escape);
		CHECK_FALSE(editor.Hierarchy().IsRenaming());
	}

	TEST_CASE("Delete deletes the selection only while the Hierarchy or the Viewport has the keyboard focus")
	{
		AuthoringEditor editor;
		const UUID first = editor.Create("First");
		const UUID second = editor.Create("Second");
		editor.Frames(2);
		editor.ClickRow(first);
		REQUIRE(editor.Context().IsSelected(first));

		// The Content Browser has the focus: Delete is not the scene's.
		editor.FocusPanel(EditorPanels::c_ContentBrowser);
		editor.Press(ImGuiKey_Delete);
		CHECK(editor.Get(first));
		// Nor the Inspector's.
		editor.FocusPanel(EditorPanels::c_Inspector);
		editor.Press(ImGuiKey_Delete);
		CHECK(editor.Get(first));

		// The Hierarchy has it: Delete deletes, in one undo step.
		const size_t position = editor.UndoPosition();
		editor.FocusPanel(EditorPanels::c_Hierarchy);
		editor.Press(ImGuiKey_Delete);
		CHECK_FALSE(editor.Get(first));
		CHECK(editor.UndoPosition() == position + 1);

		// The Viewport has it: Ctrl+D duplicates, Delete deletes.
		editor.Context().Select(second);
		editor.FocusPanel(EditorPanels::c_Viewport);
		const size_t entities = editor.Context().GetActiveScene()->GetEntityCount();
		editor.Press(ImGuiKey_D, ImGuiMod_Ctrl);
		CHECK(editor.Context().GetActiveScene()->GetEntityCount() == entities + 1);
		CHECK(editor.Context().GetPrimarySelection().GetUUID() != second);
		editor.Press(ImGuiKey_Delete);
		CHECK(editor.Context().GetActiveScene()->GetEntityCount() == entities);
		CHECK(editor.Get(second));
	}

	TEST_CASE("Ctrl+C and Ctrl+V in the Hierarchy paste copies with new IDs after the selection, in one undo step")
	{
		AuthoringEditor editor;
		const UUID parent = editor.Create("Parent");
		editor.Create("Child", { { "parent", UUIDToJson(parent) } });
		const UUID after = editor.Create("After");
		editor.Frames(2);
		editor.ClickRow(parent);
		editor.Press(ImGuiKey_C, ImGuiMod_Ctrl);
		CHECK(EditorActions::CanPaste());
		const size_t position = editor.UndoPosition();
		editor.Press(ImGuiKey_V, ImGuiMod_Ctrl);
		CHECK(editor.UndoPosition() == position + 1);
		CHECK(editor.RootNames() == std::vector<std::string> { "Parent", "Parent (1)", "After" });
		// The copy is selected, with a new ID and its child.
		const Entity copy = editor.Context().GetPrimarySelection();
		REQUIRE(copy);
		CHECK(copy.GetUUID() != parent);
		REQUIRE(copy.GetChildren().size() == 1);
		CHECK(copy.GetChildren().front().GetName() == "Child");
		CHECK(editor.Get(after));

		// Ctrl+X cuts: copied, then deleted in one step.
		editor.Press(ImGuiKey_X, ImGuiMod_Ctrl);
		CHECK(editor.RootNames() == std::vector<std::string> { "Parent", "After" });
		CHECK(editor.UndoPosition() == position + 2);
	}

	TEST_CASE("Rows dropped before, after and into rows reorder and reparent in one undo step")
	{
		AuthoringEditor editor;
		const UUID a = editor.Create("A");
		const UUID b = editor.Create("B");
		const UUID c = editor.Create("C");
		editor.Frames(2);

		// C onto the top quarter of A: before it.
		const size_t position = editor.UndoPosition();
		SceneHierarchyPanel::RowRect target = editor.Row(a);
		editor.Drag(AuthoringEditor::Center(editor.Row(c)), ImVec2((target.Min.x + target.Max.x) * 0.5f, target.Min.y + (target.Max.y - target.Min.y) * 0.1f));
		CHECK(editor.RootNames() == std::vector<std::string> { "C", "A", "B" });
		CHECK(editor.UndoPosition() == position + 1);

		// A onto the middle of B: into it (as its last child), and B opens.
		editor.Pause();
		target = editor.Row(b);
		editor.Drag(AuthoringEditor::Center(editor.Row(a)), AuthoringEditor::Center(target));
		CHECK(editor.RootNames() == std::vector<std::string> { "C", "B" });
		REQUIRE(editor.Get(a).GetParent());
		CHECK(editor.Get(a).GetParent().GetUUID() == b);
		CHECK(editor.UndoPosition() == position + 2);
		CHECK(editor.Hierarchy().GetView().IsExpanded(b));

		// A onto the space below the rows: back to the end of the top level.
		editor.Pause();
		const SceneHierarchyPanel::RowRect lastRow = editor.Row(a);
		editor.Drag(AuthoringEditor::Center(lastRow), ImVec2((lastRow.Min.x + lastRow.Max.x) * 0.5f, lastRow.Max.y + ImGui::GetFrameHeight() * 4.0f));
		CHECK(editor.RootNames() == std::vector<std::string> { "C", "B", "A" });

		// Undo restores each step.
		REQUIRE(editor.Context().Undo());
		REQUIRE(editor.Context().Undo());
		REQUIRE(editor.Context().Undo());
		CHECK(editor.RootNames() == std::vector<std::string> { "A", "B", "C" });
	}

	TEST_CASE("An entity selected elsewhere is revealed: its ancestors open and its row comes into view")
	{
		AuthoringEditor editor;
		// Rows enough to scroll, then a chain five levels deep at the end.
		for (int index = 0; index < 200; index++)
			editor.Create(fmt::format("Filler {}", index));
		UUID parent = UUID::Null();
		std::vector<UUID> chain;
		for (int depth = 0; depth < 5; depth++)
		{
			nlohmann::json extra = nlohmann::json::object();
			if (parent.IsValid())
				extra["parent"] = UUIDToJson(parent);
			parent = editor.Create(fmt::format("Level {}", depth), extra);
			chain.push_back(parent);
		}
		editor.Frames(2);
		CHECK_FALSE(editor.Hierarchy().FindRowRect(chain.back()).has_value());

		// As a viewport pick or a tool selects it.
		editor.Context().Select(chain.back());
		editor.Frames(3);
		for (size_t index = 0; index + 1 < chain.size(); index++)
			CHECK(editor.Hierarchy().GetView().IsExpanded(chain[index]));
		const SceneHierarchyPanel::RowRect row = editor.Row(chain.back());
		ImGuiWindow* window = editor.FindPanelWindow(EditorPanels::c_Hierarchy);
		REQUIRE(window);
		CHECK(row.Min.y >= window->Pos.y);
		CHECK(row.Max.y <= window->Pos.y + window->Size.y);
	}

	TEST_CASE("The Hierarchy draws only the rows in view and does not rebuild them on idle frames")
	{
		AuthoringEditor editor;
		Scene& scene = *editor.Context().GetEditScene();
		for (int index = 0; index < 5000; index++)
			scene.CreateEntity(fmt::format("Root {}", index));
		editor.Frames(2);
		const uint64_t rebuilds = editor.Hierarchy().GetView().GetRebuildCount();
		editor.Frames(10);
		CHECK(editor.Hierarchy().GetView().GetRebuildCount() == rebuilds);
		CHECK(editor.Hierarchy().GetView().GetRows().size() == 5000);
		// A panel the height of the harness's window shows tens of rows, not thousands.
		size_t drawn = 0;
		for (const UUID id : scene.GetRootEntities())
			drawn += editor.Hierarchy().FindRowRect(id).has_value() ? 1 : 0;
		CHECK(drawn > 10);
		CHECK(drawn < 200);
	}

	TEST_CASE("The search box filters by name, component and tag")
	{
		AuthoringEditor editor;
		const UUID lamp = editor.Create("Lamp", { { "components", { { "PointLight", nlohmann::json::object() } } } });
		const UUID box = editor.Create("Box");
		const UUID group = editor.Create("Group");
		const UUID inner = editor.Create("Inner Lamp", { { "parent", UUIDToJson(group) }, { "components", { { "SpotLight", nlohmann::json::object() } } } });
		editor.Frames(2);
		REQUIRE(editor.ReplaceText("Hierarchy.Search", "c:light"));
		editor.Frames(2);
		CHECK(editor.Hierarchy().FindRowRect(lamp).has_value());
		CHECK(editor.Hierarchy().FindRowRect(inner).has_value());
		// The ancestor of a match is shown for context; the rest is not.
		CHECK(editor.Hierarchy().FindRowRect(group).has_value());
		CHECK_FALSE(editor.Hierarchy().FindRowRect(box).has_value());
		// An unknown component says so.
		REQUIRE(editor.ReplaceText("Hierarchy.Search", "c:nothing"));
		editor.Frames(2);
		CHECK(editor.Hierarchy().GetView().GetUnknownComponents() == std::vector<std::string> { "nothing" });
		CHECK_FALSE(editor.Hierarchy().FindRowRect(lamp).has_value());
		// The clear button shows the hierarchy again.
		REQUIRE(editor.Click("Hierarchy.Search.Clear"));
		editor.Frames(1);
		CHECK(editor.Hierarchy().FindRowRect(box).has_value());
	}

	TEST_CASE("While filtering, Ctrl+A and Shift+click ranges select the matches, not the ancestors shown for context")
	{
		AuthoringEditor editor;
		const UUID lamp = editor.Create("Lamp", { { "components", { { "PointLight", nlohmann::json::object() } } } });
		const UUID group = editor.Create("Group");
		const UUID inner = editor.Create("Inner", { { "parent", UUIDToJson(group) }, { "components", { { "PointLight", nlohmann::json::object() } } } });
		const UUID other = editor.Create("Other");
		editor.Frames(2);
		REQUIRE(editor.ReplaceText("Hierarchy.Search", "c:PointLight"));
		editor.Frames(2);
		// The rows: Lamp, Group (dimmed, for context) and Inner.
		REQUIRE(editor.Hierarchy().GetView().GetRows().size() == 3);
		REQUIRE_FALSE(editor.Hierarchy().FindRowRect(other).has_value());
		EditorContext& context = editor.Context();

		editor.ClickRow(lamp);
		editor.Press(ImGuiKey_A, ImGuiMod_Ctrl);
		CHECK(context.GetSelection().size() == 2);
		CHECK(context.IsSelected(lamp));
		CHECK(context.IsSelected(inner));
		CHECK_FALSE(context.IsSelected(group));

		editor.Pause();
		editor.ClickRow(lamp);
		editor.ClickRow(inner, ImGuiMod_Shift);
		CHECK(context.GetSelection().size() == 2);
		CHECK_FALSE(context.IsSelected(group));

		// A context row clicked on its own is selected: it is shown, after all.
		editor.ClickRow(group);
		CHECK(context.GetSelection() == std::vector<UUID> { group });
	}

	TEST_CASE("The eye hides an entity in the Scene view, and an empty scene offers Cube, Light and Camera")
	{
		AuthoringEditor editor;
		REQUIRE(editor.Context().GetActiveScene()->GetEntityCount() == 0);
		REQUIRE(editor.Click("Hierarchy.AddCube"));
		REQUIRE(editor.Context().GetActiveScene()->GetEntityCount() == 1);
		const Entity cube = editor.Context().GetPrimarySelection();
		REQUIRE(cube);
		CHECK(cube.GetName() == "Cube");
		CHECK(cube.GetComponent<MeshRendererComponent>().Mesh == BuiltinAssets::CubeMesh);
		// The scene is not empty any more: no hint.
		editor.Frames(1);
		CHECK_FALSE(UI::ItemProbe::Find("Hierarchy.AddLight").has_value());

		// The eye at the right end of the row hides it for editing (Blender's eye): no undo step, still active for the game.
		const SceneHierarchyPanel::RowRect row = editor.Row(cube.GetUUID());
		const float button = ImGui::GetFrameHeight();
		const size_t position = editor.UndoPosition();
		editor.ClickWith(ImVec2(row.Max.x - button * 0.5f, (row.Min.y + row.Max.y) * 0.5f), ImGuiKey_None);
		CHECK(cube.IsActive());
		CHECK(editor.Context().GetViewport().GetVisibility().IsHidden(cube.GetUUID()));
		CHECK(editor.UndoPosition() == position);
		// The header's "1 hidden" chip moved the rows down.
		editor.Pause();
		const SceneHierarchyPanel::RowRect moved = editor.Row(cube.GetUUID());
		editor.ClickWith(ImVec2(moved.Max.x - button * 0.5f, (moved.Min.y + moved.Max.y) * 0.5f), ImGuiKey_None);
		CHECK_FALSE(editor.Context().GetViewport().GetVisibility().IsHidden(cube.GetUUID()));
	}

	TEST_CASE("The prefab badge of an instance's row shows the prefab in the Asset tab")
	{
		AuthoringEditor editor({}, WithFeatureProject("EditorAuthoringPrefabBadge"));
		const nlohmann::json found = editor.Run("entity.find", { { "name", "Crate" } })["entities"];
		REQUIRE(found.size() == 1);
		const UUID crate = *UUIDFromJson(found[0]);
		const Entity entity = editor.Get(crate);
		REQUIRE(entity.HasComponent<PrefabInstanceComponent>());
		const AssetHandle prefab = entity.GetComponent<PrefabInstanceComponent>().Prefab;
		// Selected, so its row is revealed; the badge sits left of the eye and the lock's place at the row's right end.
		editor.Context().Select(crate);
		editor.Frames(3);
		const SceneHierarchyPanel::RowRect row = editor.Row(crate);
		const float button = ImGui::GetFrameHeight();
		editor.ClickWith(ImVec2(row.Max.x - button * 2.5f, AuthoringEditor::Center(row).y), ImGuiKey_None);
		editor.Frames(2);
		CHECK(editor.Context().GetInspectedAsset() == prefab);
		ImGuiWindow* assetWindow = editor.FindPanelWindow(EditorPanels::c_AssetInspector);
		REQUIRE(assetWindow);
		CHECK_FALSE(assetWindow->Hidden);
	}

	TEST_CASE("Plain entities get a full-size icon: a dashed square, or a folder while they group children")
	{
		Scene scene("Icons");
		const Entity plain = scene.CreateEntity("Plain");
		const Entity group = scene.CreateEntity("Group");
		const Entity child = scene.CreateEntity("Child");
		REQUIRE(scene.SetParent(child, group));
		const entt::registry& registry = scene.GetRegistry();
		const auto icon = [&registry](Entity entity) { return std::string(UI::GetEntityIcon(registry, entity.GetHandle())); };
		CHECK(icon(plain) == Icons::SquareDashed);
		CHECK(icon(child) == Icons::SquareDashed);
		CHECK(icon(group) == Icons::Folder);
		// What an entity is still wins: a light that has children is a light.
		Entity light = group;
		light.AddComponent<PointLightComponent>();
		CHECK(icon(group) == Icons::Lightbulb);
		// A character is one with its mesh and its script, and its controller has an icon of its own.
		Entity player = scene.CreateEntity("Player");
		player.AddComponent<MeshRendererComponent>();
		player.AddComponent<ScriptComponent>();
		player.AddComponent<CharacterControllerComponent>();
		CHECK(icon(player) == Icons::PersonStanding);
		const ComponentInfo* controller = ComponentRegistry::Find("CharacterController");
		REQUIRE(controller);
		CHECK(std::string(UI::GetComponentIcon(*controller)) == Icons::PersonStanding);
		// A decal is a sticker, in the Hierarchy and on its component.
		Entity stain = scene.CreateEntity("Stain");
		stain.AddComponent<DecalComponent>();
		CHECK(icon(stain) == Icons::Sticker);
		const ComponentInfo* decal = ComponentRegistry::Find("Decal");
		REQUIRE(decal);
		CHECK(std::string(UI::GetComponentIcon(*decal)) == Icons::Sticker);
		// So is a mirror one.
		Entity mirror = scene.CreateEntity("Mirror");
		mirror.AddComponent<PlanarReflectionComponent>();
		CHECK(icon(mirror) == Icons::MirrorRectangular);
		const ComponentInfo* plane = ComponentRegistry::Find("PlanarReflection");
		REQUIRE(plane);
		CHECK(std::string(UI::GetComponentIcon(*plane)) == Icons::MirrorRectangular);
	}

	TEST_CASE("UI components and UI elements get the icons of the UI presets")
	{
		const std::pair<const char*, const char*> components[] = { { "UICanvas", Icons::AppWindow }, { "UIRect", Icons::Frame },
			{ "UIImage", Icons::Image }, { "UIText", Icons::Type }, { "UISelectable", Icons::MousePointerClick },
			{ "UIButton", Icons::RectangleHorizontal }, { "UIToggle", Icons::ToggleRight }, { "UISlider", Icons::SlidersHorizontal },
			{ "UILayout", Icons::LayoutGrid }, { "UIInputField", Icons::TextCursorInput }, { "UIMask", Icons::Crop } };
		for (const auto& [name, expected] : components)
		{
			CAPTURE(name);
			const ComponentInfo* info = ComponentRegistry::Find(name);
			REQUIRE(info);
			CHECK(std::string(UI::GetComponentIcon(*info)) == expected);
		}

		Scene scene("UI Icons");
		const entt::registry& registry = scene.GetRegistry();
		const auto icon = [&registry](Entity entity) { return std::string(UI::GetEntityIcon(registry, entity.GetHandle())); };
		Entity canvas = scene.CreateEntity("Canvas");
		canvas.AddComponent<UIRectComponent>();
		canvas.AddComponent<UICanvasComponent>();
		CHECK(icon(canvas) == Icons::AppWindow);
		// A button is one with its image, its script and its click sound.
		Entity button = scene.CreateChildEntity(canvas, "Button");
		button.AddComponent<UIRectComponent>();
		button.AddComponent<UIImageComponent>();
		button.AddComponent<UISelectableComponent>();
		button.AddComponent<UIButtonComponent>();
		button.AddComponent<ScriptComponent>();
		button.AddComponent<AudioSourceComponent>();
		CHECK(icon(button) == Icons::RectangleHorizontal);
		Entity label = scene.CreateChildEntity(button, "Label");
		label.AddComponent<UIRectComponent>();
		label.AddComponent<UITextComponent>();
		CHECK(icon(label) == Icons::Type);
		Entity panel = scene.CreateChildEntity(canvas, "Panel");
		panel.AddComponent<UIRectComponent>();
		panel.AddComponent<UIImageComponent>();
		CHECK(icon(panel) == Icons::Image);
		panel.AddComponent<UILayoutComponent>();
		CHECK(icon(panel) == Icons::LayoutGrid);
		// Selectable widgets with their images.
		const auto widget = [&scene, canvas](const char* name)
		{
			Entity entity = scene.CreateChildEntity(canvas, name);
			entity.AddComponent<UIRectComponent>();
			entity.AddComponent<UIImageComponent>();
			entity.AddComponent<UISelectableComponent>();
			return entity;
		};
		Entity toggle = widget("Toggle");
		toggle.AddComponent<UIToggleComponent>();
		CHECK(icon(toggle) == Icons::ToggleRight);
		Entity slider = widget("Slider");
		slider.AddComponent<UISliderComponent>();
		CHECK(icon(slider) == Icons::SlidersHorizontal);
		Entity field = widget("Field");
		field.AddComponent<UIInputFieldComponent>();
		CHECK(icon(field) == Icons::TextCursorInput);
		// A rect alone holding others is a group.
		Entity group = scene.CreateChildEntity(canvas, "Group");
		group.AddComponent<UIRectComponent>();
		scene.CreateChildEntity(group, "Inside").AddComponent<UIRectComponent>();
		CHECK(icon(group) == Icons::Folder);
	}

	TEST_CASE("Create > Room Probe at the 3D cursor makes, fits and selects the probe, then bakes it until settled")
	{
		AuthoringEditor editor;
		// A closed room of 6 x 3 x 6 m inside, its floor at y = 0 around x = 40, the 3D cursor on its floor.
		const glm::vec3 room(40.0f, 0.0f, 0.0f);
		const auto box = [&editor, &room](const char* name, const glm::vec3& low, const glm::vec3& high)
		{
			const glm::vec3 center = room + 0.5f * (low + high);
			const glm::vec3 size = high - low;
			editor.Run("entity.create", { { "name", name }, { "components", {
				{ "Transform", { { "Translation", { center.x, center.y, center.z } }, { "Scale", { size.x, size.y, size.z } } } },
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
		};
		box("Floor", { -3.2f, -0.2f, -3.2f }, { 3.2f, 0.0f, 3.2f });
		box("Ceiling", { -3.2f, 3.0f, -3.2f }, { 3.2f, 3.2f, 3.2f });
		box("West", { -3.2f, 0.0f, -3.0f }, { -3.0f, 3.0f, 3.0f });
		box("East", { 3.0f, 0.0f, -3.0f }, { 3.2f, 3.0f, 3.0f });
		box("North", { -3.2f, 0.0f, -3.2f }, { 3.2f, 3.0f, -3.0f });
		box("South", { -3.2f, 0.0f, 3.0f }, { 3.2f, 3.0f, 3.2f });
		editor.Context().GetSceneCursor().Position = room + glm::vec3(1.0f, 0.0f, -1.0f);
		editor.Context().GetSceneCursor().Visible = true;
		editor.Frames(1);

		const size_t before = editor.UndoPosition();
		REQUIRE(editor.Click("Hierarchy.Create"));
		REQUIRE(editor.Click("Create.Room Probe"));
		editor.Frames(2);
		// Made a meter above the cursor and fitted (one undo step), then selected as every Create item, its box at the walls.
		CHECK(editor.UndoPosition() == before + 1);
		const Entity probe = editor.Context().GetPrimarySelection();
		REQUIRE(probe);
		CHECK(probe.GetName() == "Room Probe");
		REQUIRE(probe.HasComponent<ReflectionProbeComponent>());
		const glm::vec3 center = probe.GetComponent<TransformComponent>().Translation;
		CHECK(center.x == doctest::Approx(room.x).epsilon(0.01));
		CHECK(center.y == doctest::Approx(1.5f).epsilon(0.01));
		CHECK(probe.GetComponent<ReflectionProbeComponent>().BoxProjection);
		// Its bake until settled (lighting.bakeProbes, through the runner; without a GPU here it fails and changes nothing).
		const auto& journal = editor.Context().GetJournal().GetEntries();
		const auto bake = std::find_if(journal.rbegin(), journal.rend(), [](const CommandJournalEntry& entry) { return !entry.Event; });
		REQUIRE(bake != journal.rend());
		CHECK(bake->Command == "lighting.bakeProbes");
		CHECK(bake->Source == CommandSource::UI);
		CHECK(bake->Parameters["entities"] == nlohmann::json::array({ UUIDToJson(probe.GetUUID()) }));
		CHECK(bake->Parameters["untilSettled"] == true);
		CHECK(editor.UndoPosition() == before + 1);
		editor.Context().GetSceneCursor().Visible = false;
	}

	TEST_CASE("The create button and a row's context menu create entities")
	{
		AuthoringEditor editor;
		const UUID parent = editor.Create("Parent");
		editor.Frames(1);
		REQUIRE(editor.Click("Hierarchy.Create"));
		REQUIRE(editor.Click("Create.Point Light"));
		const Entity light = editor.Context().GetPrimarySelection();
		REQUIRE(light);
		CHECK(light.HasComponent<PointLightComponent>());
		CHECK_FALSE(light.GetParent());
		// A rect light at its defaults, with the ceiling lamp's icon.
		REQUIRE(editor.Click("Hierarchy.Create"));
		REQUIRE(editor.Click("Create.Rect Light"));
		const Entity panel = editor.Context().GetPrimarySelection();
		REQUIRE(panel);
		REQUIRE(panel.HasComponent<RectLightComponent>());
		CHECK(panel.GetComponent<RectLightComponent>().Width == RectLightComponent().Width);
		CHECK(panel.GetName() == "Rect Light");
		CHECK(std::string(UI::GetEntityIcon(editor.Context().GetActiveScene()->GetRegistry(), panel.GetHandle())) == Icons::LampCeiling);
		const ComponentInfo* rectInfo = ComponentRegistry::Find("RectLight");
		REQUIRE(rectInfo);
		CHECK(std::string(UI::GetComponentIcon(*rectInfo)) == Icons::LampCeiling);
		// A Room Probe follows the lights: lighting.addRoomProbe a meter off the surface a preset would rest on (with no mesh in
		// the scene, the view's pivot; no room surrounds it, so nothing is made).
		const size_t beforeRoomProbe = editor.UndoPosition();
		REQUIRE(editor.Click("Hierarchy.Create"));
		REQUIRE(editor.Click("Create.Room Probe"));
		editor.Frames(2);
		CHECK(editor.UndoPosition() == beforeRoomProbe);
		const auto& journal = editor.Context().GetJournal().GetEntries();
		const auto roomProbe = std::find_if(journal.rbegin(), journal.rend(), [](const CommandJournalEntry& entry) { return !entry.Event; });
		REQUIRE(roomProbe != journal.rend());
		CHECK(roomProbe->Command == "lighting.addRoomProbe");
		CHECK(roomProbe->Source == CommandSource::UI);
		REQUIRE(roomProbe->Parameters["position"].is_array());
		CHECK(roomProbe->Parameters["position"][1].get<float>() == doctest::Approx(editor.Context().GetViewport().GetCamera().GetTarget().y + 1.0f));
		CHECK(roomProbe->Parameters["bake"] == false);

		// A right click selects the row and opens its menu.
		editor.Pause();
		const ImVec2 center = AuthoringEditor::Center(editor.Row(parent));
		editor.Harness.MoveMouse(center);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(2);
		CHECK(editor.Context().IsSelected(parent));
		CHECK(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId));
	}

	TEST_CASE("The Create menu's meshes come with static colliders, and its Mesh only submenu makes them without")
	{
		AuthoringEditor editor;
		editor.Frames(1);
		auto create = [&](std::initializer_list<const char*> items)
		{
			REQUIRE(editor.Click("Hierarchy.Create"));
			for (const char* item : items)
				REQUIRE_MESSAGE(editor.Click(item), item);
			const Entity entity = editor.Context().GetPrimarySelection();
			REQUIRE(entity);
			CHECK(entity.HasComponent<MeshRendererComponent>());
			CHECK_FALSE(entity.HasComponent<RigidBodyComponent>());
			return entity;
		};

		const Entity cube = create({ "Create.Cube" });
		REQUIRE(cube.HasComponent<BoxColliderComponent>());
		CHECK(cube.GetComponent<BoxColliderComponent>().HalfExtents == glm::vec3(0.5f));
		// The plane's box is thin, its top the plane.
		const Entity plane = create({ "Create.Plane" });
		REQUIRE(plane.HasComponent<BoxColliderComponent>());
		const BoxColliderComponent& box = plane.GetComponent<BoxColliderComponent>();
		CHECK(box.HalfExtents.y < 0.05f);
		CHECK(box.Offset.y + box.HalfExtents.y == doctest::Approx(0.0f));
		CHECK(create({ "Create.Sphere" }).GetComponent<SphereColliderComponent>().Radius == 0.5f);
		CHECK(create({ "Create.Capsule" }).HasComponent<CapsuleColliderComponent>());
		for (const char* convex : { "Create.Cylinder", "Create.Cone", "Create.Torus", "Create.Wedge" })
		{
			const Entity entity = create({ convex });
			REQUIRE_MESSAGE(entity.HasComponent<MeshColliderComponent>(), convex);
			CHECK(entity.GetComponent<MeshColliderComponent>().Convex);
		}

		const Entity plain = create({ "Create.MeshOnly", "Create.MeshOnly.Cube" });
		CHECK(plain.GetComponent<MeshRendererComponent>().Mesh == BuiltinAssets::CubeMesh);
		CHECK_FALSE(plain.HasComponent<BoxColliderComponent>());
		CHECK_FALSE(plain.HasComponent<MeshColliderComponent>());
	}

	TEST_CASE("The Inspector's prefab bar lists an instance's overrides, and overridden values are marked and revert from their menu")
	{
		AuthoringEditor editor;
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("InspectorPrefabBar") / "Game") }, { "name", "Game" } });
		const UUID lamp = editor.Create("Lamp", { { "components", { { "PointLight", { { "Intensity", 2.0 } } } } } });
		editor.Run("prefab.create", { { "entities", { UUIDToJson(lamp) } }, { "path", "Prefabs/Lamp.stprefab" } });
		const UUID instance = *UUIDFromJson(editor.Run("prefab.instantiate", { { "prefab", "Prefabs/Lamp.stprefab" } })["id"]);
		editor.Run("component.set", { { "entity", UUIDToJson(instance) }, { "component", "PointLight" }, { "values", { { "Intensity", 7.0 } } } });
		editor.Run("selection.set", { { "entities", { UUIDToJson(instance) } } });
		editor.Frames(3);

		// The bar names the prefab and counts the overrides; the raw link is not drawn as a component.
		REQUIRE(UI::ItemProbe::Find("Inspector.Prefab.Overrides").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.Prefab.Overrides")->Text == "Overrides (1)");
		CHECK(UI::ItemProbe::Find("Inspector.Prefab.Asset").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PrefabInstance.Menu").has_value());
		// The overridden property and its component are marked in the accent; the others are not.
		const ImU32 accent = ImGui::GetColorU32(UI::GetThemeColors().Accent);
		REQUIRE(UI::ItemProbe::Find("Inspector.PointLight.Intensity.Label").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.PointLight.Intensity.Label")->Color == accent);
		CHECK(UI::ItemProbe::Find("Inspector.PointLight.Range.Label")->Color == 0);
		CHECK(UI::ItemProbe::Find("Inspector.PointLight.Overridden").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.Transform.Overridden").has_value());

		// A right-click on the label offers Revert, which gives it the prefab's value back.
		editor.Pause();
		editor.Harness.MoveMouse(UI::ItemProbe::Find("Inspector.PointLight.Intensity.Label")->GetCenter());
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(2);
		REQUIRE(editor.Click("Inspector.PointLight.Intensity.Revert"));
		editor.Frames(2);
		CHECK(editor.Get(instance).GetComponent<PointLightComponent>().Intensity == 2.0f);
		CHECK(UI::ItemProbe::Find("Inspector.Prefab.Overrides")->Text == "Overrides (0)");
		CHECK(UI::ItemProbe::Find("Inspector.PointLight.Intensity.Label")->Color == 0);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PointLight.Overridden").has_value());

		// Select picks the instance's root (here the entity itself); the selection of a plain entity has no bar.
		REQUIRE(editor.Click("Inspector.Prefab.Select"));
		CHECK(editor.Context().GetSelection() == std::vector<UUID> { instance });
		editor.Run("selection.set", { { "entities", { UUIDToJson(editor.Create("Plain")) } } });
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.Prefab.Overrides").has_value());
	}

	TEST_CASE("A stretched UI Rect's own rows mark the instance's overridden Position and Size, and revert them from their menu")
	{
		AuthoringEditor editor;
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("InspectorRectOverrides") / "Game") }, { "name", "Game" } });
		const nlohmann::json canvas = editor.Run("ui.create", { { "type", "canvas" } });
		const nlohmann::json panel = editor.Run("ui.create", { { "type", "panel" }, { "parent", canvas["entity"] } });
		// Stretched across the top: margins place it horizontally, its position and height vertically (the drawer's rows).
		editor.Run("component.set", { { "entity", panel["entity"] }, { "component", "UIRect" },
			{ "values", { { "AnchorMin", { 0.0, 0.0 } }, { "AnchorMax", { 1.0, 0.0 } } } } });
		editor.Run("prefab.create", { { "entities", { canvas["entity"] } }, { "path", "Prefabs/Menu.stprefab" } });
		const UUID instance = *UUIDFromJson(editor.Run("prefab.instantiate", { { "prefab", "Prefabs/Menu.stprefab" } })["id"]);
		REQUIRE(editor.Get(instance).GetComponent<RelationshipComponent>().Children.size() == 1);
		const UUID element = editor.Get(instance).GetComponent<RelationshipComponent>().Children.front();
		const UIRectComponent prefabRect = editor.Get(element).GetComponent<UIRectComponent>();
		editor.Run("component.set", { { "entity", UUIDToJson(element) }, { "component", "UIRect" }, { "values", {
			{ "Position", { prefabRect.Position.x, prefabRect.Position.y + 10.0f } }, { "Size", { prefabRect.Size.x, prefabRect.Size.y + 20.0f } } } } });
		editor.Run("selection.set", { { "entities", { UUIDToJson(element) } } });
		editor.Frames(3);

		const ImU32 accent = ImGui::GetColorU32(UI::GetThemeColors().Accent);
		const auto labelColor = [](std::string_view row)
		{
			const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find(fmt::format("Inspector.UIRect.{}.Label", row));
			REQUIRE_MESSAGE(label.has_value(), std::string(row));
			return label->Color;
		};
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.UIRect.Size").has_value()); // Replaced by the drawer's rows
		CHECK(labelColor("PosY") == accent);
		CHECK(labelColor("Height") == accent);
		CHECK(labelColor("Left") == accent); // A margin is set through both
		CHECK(labelColor("Right") == accent);
		CHECK(labelColor("Pivot") == 0);

		// A margin's menu offers each property it is set through; reverting the size leaves the position overridden.
		editor.Pause();
		editor.Harness.MoveMouse(UI::ItemProbe::Find("Inspector.UIRect.Left.Label")->GetCenter());
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Inspector.UIRect.Left.Apply.Position").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.UIRect.Left.Revert.Position").has_value());
		REQUIRE(editor.Click("Inspector.UIRect.Left.Revert.Size"));
		editor.Frames(2);
		CHECK(editor.Get(element).GetComponent<UIRectComponent>().Size == prefabRect.Size);
		CHECK(editor.Get(element).GetComponent<UIRectComponent>().Position.y == doctest::Approx(prefabRect.Position.y + 10.0f));
		CHECK(labelColor("Height") == 0);
		CHECK(labelColor("PosY") == accent);
		CHECK(labelColor("Left") == accent);
	}

	TEST_CASE("The Overrides menu lists each override under its entity, and Revert All remakes the instance in the frame it is clicked")
	{
		AuthoringEditor editor;
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("InspectorOverridesMenu") / "Game") }, { "name", "Game" } });
		const UUID lamp = editor.Create("Lamp", { { "components", { { "PointLight", { { "Intensity", 2.0 } } } } } });
		editor.Create("Bulb", { { "parent", UUIDToJson(lamp) }, { "components", { { "PointLight", { { "Intensity", 3.0 } } } } } });
		editor.Create("Shade", { { "parent", UUIDToJson(lamp) } });
		editor.Run("prefab.create", { { "entities", { UUIDToJson(lamp) } }, { "path", "Prefabs/Lamp.stprefab" } });
		const UUID instance = *UUIDFromJson(editor.Run("prefab.instantiate", { { "prefab", "Prefabs/Lamp.stprefab" } })["id"]);
		const UUID bulb = editor.Get(instance).GetChildren().front().GetUUID();
		const UUID shade = editor.Get(instance).GetChildren().back().GetUUID();
		editor.Run("component.set", { { "entity", UUIDToJson(instance) }, { "component", "PointLight" }, { "values", { { "Intensity", 7.0 } } } });
		editor.Run("component.set", { { "entity", UUIDToJson(bulb) }, { "component", "PointLight" }, { "values", { { "Intensity", 8.0 } } } });
		editor.Run("selection.set", { { "entities", { UUIDToJson(bulb) } } });
		editor.Frames(3);
		REQUIRE(UI::ItemProbe::Find("Inspector.Prefab.Overrides").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.Prefab.Overrides")->Text == "Overrides (2)");

		// Each override is listed under the entity it is on.
		editor.Pause();
		REQUIRE(editor.Click("Inspector.Prefab.Overrides"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Inspector.Prefab.Override.0").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.Prefab.Override.0")->Text == editor.Get(instance).GetName() + " \xC2\xB7 PointLight.Intensity");
		REQUIRE(UI::ItemProbe::Find("Inspector.Prefab.Override.1").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.Prefab.Override.1")->Text == "Bulb \xC2\xB7 PointLight.Intensity");
		// The rows are found once for the list, not in every frame the menu is open.
		InspectorPanel* inspector = editor.Layer->GetPanels().Get<InspectorPanel>(EditorPanels::c_Inspector);
		REQUIRE(inspector);
		const uint64_t builds = inspector->GetOverrideRowsBuildCount();
		editor.Frames(10);
		REQUIRE(UI::ItemProbe::Find("Inspector.Prefab.Override.1").has_value());
		CHECK(inspector->GetOverrideRowsBuildCount() == builds);

		// Revert All remakes the instance's entities (their UUIDs kept): the rest of the frame draws what is there now.
		REQUIRE(editor.Click("Inspector.Prefab.RevertAll"));
		editor.Frames(2);
		CHECK(editor.Get(instance).GetComponent<PointLightComponent>().Intensity == 2.0f);
		CHECK(editor.Get(bulb).GetComponent<PointLightComponent>().Intensity == 3.0f);
		REQUIRE(UI::ItemProbe::Find("Inspector.Prefab.Overrides").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.Prefab.Overrides")->Text == "Overrides (0)");
		CHECK(UI::ItemProbe::Find("Inspector.PointLight.Intensity.Label")->Color == 0);

		// Without a difference there is nothing to revert. A part put below another one is no override, and Revert All puts it back.
		const auto openMenu = [&editor]
		{
			editor.Pause();
			REQUIRE(editor.Click("Inspector.Prefab.Overrides"));
			editor.Frames(2);
			REQUIRE(UI::ItemProbe::Find("Inspector.Prefab.RevertAll").has_value());
		};
		openMenu();
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.Prefab.RevertAll")->Enabled);
		editor.Press(ImGuiKey_Escape);
		editor.Run("entity.setParent", { { "entity", UUIDToJson(shade) }, { "parent", UUIDToJson(bulb) } });
		editor.Run("selection.set", { { "entities", { UUIDToJson(instance) } } });
		editor.Frames(3);
		REQUIRE(editor.Get(instance).GetComponent<PrefabInstanceComponent>().Overrides.empty());
		openMenu();
		REQUIRE(UI::ItemProbe::Find("Inspector.Prefab.RevertAll")->Enabled);
		REQUIRE(editor.Click("Inspector.Prefab.RevertAll"));
		editor.Frames(2);
		CHECK(editor.Get(shade).GetParent().GetUUID() == instance);
	}

	TEST_CASE("The Inspector of a script that is not built offers to build it")
	{
		EditorOptions options;
		ScriptBuildSettings build = ScriptBuildSettings::GetEngineDefaults();
		build.CMake = GetTestExecutablePath();
		options.ScriptBuild = build;
		AuthoringEditor editor({}, std::move(options));
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("InspectorNotBuilt") / "Game") }, { "name", "Game" } });
		const UUID player = editor.Create("Player");
		editor.Run("component.add", { { "entity", UUIDToJson(player) }, { "component", "Script" } });
		editor.Run("selection.set", { { "entities", { UUIDToJson(player) } } });
		editor.Frames(3);
		REQUIRE(UI::ItemProbe::Find("Inspector.Script.NotBuilt").has_value());
		REQUIRE(UI::ItemProbe::Find("Inspector.Script.Build").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.Script.Build")->Enabled);
		// It builds them; meanwhile there is nothing to press, and the line says what goes on.
		{
			ScopedEnvironmentVariable fakeCMake("STRATA_TEST_FAKE_CMAKE", "succeed");
			const uint64_t builds = editor.Context().GetScriptBuilder().GetLastResult().ID;
			REQUIRE(editor.Click("Inspector.Script.Build"));
			REQUIRE(editor.FramesUntil([&editor]() { return editor.Context().GetScriptBuilder().IsRunning() || editor.Context().GetScriptBuilder().GetLastResult().ID != 0; }));
			bool said = false;
			REQUIRE(editor.FramesUntil([&]()
			{
				const std::optional<UI::ItemProbe::Item> line = UI::ItemProbe::Find("Inspector.Script.NotBuilt");
				said = said || (line && line->Text.find("The scripts are being built") == 0 && !UI::ItemProbe::Find("Inspector.Script.Build"));
				return !editor.Context().GetScriptBuilder().IsRunning() && editor.Context().GetScriptBuilder().GetLastResult().ID == builds + 1;
			}, std::chrono::seconds(60)));
			CHECK(said);
			editor.Frames(2);
		}
		// With the module there is nothing to build before the fields show.
		editor.Run("script.load", { { "path", FileSystem::ToUTF8(GetTestScriptModule(STRATA_TEST_SCRIPTS_FAULTS)) } });
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.Script.NotBuilt").has_value());
	}

	TEST_CASE("The fields of a script that is not built say what they point to by name, and cannot be edited")
	{
		AuthoringEditor editor;
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("InspectorStoredFields") / "Game") }, { "name", "Game" } });
		const UUID player = editor.Create("Player");
		const UUID door = editor.Create("Front Door");
		editor.Run("prefab.create", { { "entities", { UUIDToJson(door) } }, { "path", "Prefabs/Door.stprefab" } });
		const AssetHandle prefab = editor.Context().GetAssetManager()->FindAssetByPath("Prefabs/Door.stprefab");
		REQUIRE(prefab.IsValid());
		editor.Run("component.add", { { "entity", UUIDToJson(player) }, { "component", "Script" } });
		// As a scene stores them: the module that knows the class is not loaded.
		Entity entity = editor.Get(player);
		ScriptEntry entry;
		entry.ClassName = "Opener";
		entry.Fields = { { "Target", PropertyType::Entity, door }, { "SpawnedPrefab", PropertyType::Asset, prefab }, { "Speed", PropertyType::Float, 2.5f },
			{ "Lost", PropertyType::Entity, UUID(0x1234) }, { "Count", PropertyType::Int, std::string("three") } }; // The last as edited by hand, wrongly
		entity.GetComponent<ScriptComponent>().Scripts = { entry };
		entity.MarkModified<ScriptComponent>();
		editor.Run("selection.set", { { "entities", { UUIDToJson(player) } } });
		editor.Frames(3);
		const auto textOf = [](std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			return item ? item->Text : std::string("<not drawn>");
		};
		CHECK(textOf("Inspector.Script.Opener.Target.Label") == "Target");
		CHECK(textOf("Inspector.Script.Opener.Target") == "Front Door");
		CHECK(textOf("Inspector.Script.Opener.SpawnedPrefab.Label") == "Spawned Prefab");
		CHECK(textOf("Inspector.Script.Opener.SpawnedPrefab") == "Door");
		CHECK(textOf("Inspector.Script.Opener.Speed") == "2.5");
		CHECK(textOf("Inspector.Script.Opener.Lost") == "Missing (0000000000001234)");
		CHECK(textOf("Inspector.Script.Opener.Count") == "Not a value of its type (Int)");
		const auto check = [&](const char* after)
		{
			INFO(after);
			CHECK_FALSE(ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
			const ScriptEntry* stored = editor.Get(player).GetComponent<ScriptComponent>().FindScript("Opener");
			REQUIRE(stored);
			REQUIRE(stored->Fields.size() == entry.Fields.size());
			for (size_t index = 0; index < entry.Fields.size(); index++)
			{
				CAPTURE(entry.Fields[index].Name);
				CHECK(stored->Fields[index].Value == entry.Fields[index].Value);
			}
		};
		const auto centerOf = [](std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key), " in the last frame");
			return item->GetCenter();
		};
		editor.Pause();
		REQUIRE(editor.Click("Inspector.Script.Opener.Target"));
		editor.Frames(2);
		check("a click opens no list");
		// The clear button, after the field.
		const UI::ItemProbe::Item target = *UI::ItemProbe::Find("Inspector.Script.Opener.Target");
		editor.Pause();
		editor.ClickAt(ImVec2(target.Max.x + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::GetFrameHeight() * 0.5f, target.GetCenter().y));
		editor.Frames(2);
		check("the clear button");
		const ImVec2 speed = centerOf("Inspector.Script.Opener.Speed");
		editor.Pause();
		editor.Drag(speed, ImVec2(speed.x + ImGui::GetFontSize() * 6.0f, speed.y));
		check("dragging the number");
		// Another entity dropped on the field, from the Hierarchy.
		editor.Pause();
		editor.Drag(AuthoringEditor::Center(editor.Row(player)), centerOf("Inspector.Script.Opener.Target"));
		check("dropping an entity");
		// How to change it instead of how to choose one.
		editor.Harness.MoveMouse(centerOf("Inspector.Script.Opener.Target"));
		REQUIRE(editor.FramesUntil([&textOf]() { return textOf("Inspector.Script.Opener.Target.Tooltip") == "Build the scripts to change this"; }));
	}

	TEST_CASE("An instance's overridden script fields are marked, and revert from their label's menu")
	{
		AuthoringEditor editor;
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("InspectorScriptOverrides") / "Game") }, { "name", "Game" } });
		editor.Run("script.load", { { "path", FileSystem::ToUTF8(GetTestScriptModule(STRATA_TEST_SCRIPTS_FAULTS)) } });
		const UUID source = editor.Create("Trap");
		editor.Run("script.add", { { "entity", UUIDToJson(source) }, { "class", "Faulty" } });
		editor.Run("prefab.create", { { "entities", { UUIDToJson(source) } }, { "path", "Prefabs/Trap.stprefab" } });
		const UUID instance = *UUIDFromJson(editor.Run("prefab.instantiate", { { "prefab", "Prefabs/Trap.stprefab" } })["id"]);
		editor.Run("script.setField", { { "entity", UUIDToJson(instance) }, { "class", "Faulty" }, { "field", "FaultIn" }, { "value", "OnCreate" } });
		editor.Run("selection.set", { { "entities", { UUIDToJson(instance) } } });
		editor.Frames(3);

		const ImU32 accent = ImGui::GetColorU32(UI::GetThemeColors().Accent);
		REQUIRE(UI::ItemProbe::Find("Inspector.Script.Faulty.FaultIn.Label").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.Script.Faulty.FaultIn.Label")->Color == accent);
		REQUIRE(UI::ItemProbe::Find("Inspector.Script.Faulty.Fault.Label").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.Script.Faulty.Fault.Label")->Color == 0);
		CHECK(UI::ItemProbe::Find("Inspector.Prefab.Overrides")->Text == "Overrides (1)");

		editor.Pause();
		editor.Harness.MoveMouse(UI::ItemProbe::Find("Inspector.Script.Faulty.FaultIn.Label")->GetCenter());
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Inspector.Script.Faulty.FaultIn.Apply").has_value());
		REQUIRE(editor.Click("Inspector.Script.Faulty.FaultIn.Revert"));
		editor.Frames(2);
		// The prefab never set the field: the instance stores no value for it again (the class default applies).
		const ScriptComponent& scripts = editor.Get(instance).GetComponent<ScriptComponent>();
		REQUIRE(scripts.Scripts.size() == 1);
		CHECK(scripts.Scripts[0].FindField("FaultIn") == nullptr);
		CHECK(UI::ItemProbe::Find("Inspector.Script.Faulty.FaultIn.Label")->Color == 0);
		CHECK(UI::ItemProbe::Find("Inspector.Prefab.Overrides")->Text == "Overrides (0)");
	}

	TEST_CASE("A row's menu makes a prefab of the entity; an instance's menu applies and reverts it, and its badge marks it modified")
	{
		AuthoringEditor editor;
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("HierarchyPrefabMenu") / "Game") }, { "name", "Game" } });
		const UUID lamp = editor.Create("Lamp", { { "components", { { "PointLight", { { "Intensity", 2.0 } } } } } });
		editor.Frames(2);
		auto openMenu = [&editor](UUID id)
		{
			editor.Pause();
			editor.Harness.MoveMouse(AuthoringEditor::Center(editor.Row(id)));
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
			editor.Frames(2);
		};
		auto intensity = [&editor](UUID id) { return editor.Get(id).GetComponent<PointLightComponent>().Intensity; };
		auto setIntensity = [&editor](UUID id, double value)
		{
			editor.Run("component.set", { { "entity", UUIDToJson(id) }, { "component", "PointLight" }, { "values", { { "Intensity", value } } } });
		};
		auto settle = [&editor]() { editor.Frames(static_cast<int>(PrefabSync::c_SettleFrames) + 2); };
		using Badge = SceneHierarchyPanel::PrefabBadge;

		// Create Prefab: a prefab in Prefabs/ named after it, which it is an instance of, in one undo step.
		openMenu(lamp);
		CHECK_FALSE(UI::ItemProbe::Find("Hierarchy.Prefab.Apply").has_value()); // No instance yet
		CHECK(editor.Hierarchy().FindPrefabBadge(lamp) == Badge::None);
		const size_t before = editor.UndoPosition();
		REQUIRE(editor.Click("Hierarchy.Prefab.Create"));
		editor.Frames(2);
		const AssetHandle prefab = editor.Context().GetAssetManager()->FindAssetByPath("Prefabs/Lamp.stprefab");
		REQUIRE(prefab.IsValid());
		CHECK(editor.Run("prefab.status", { { "entity", UUIDToJson(lamp) } })["prefab"] == UUIDToJson(prefab));
		CHECK(editor.UndoPosition() == before + 1);
		CHECK(editor.Hierarchy().FindPrefabBadge(lamp) == Badge::Linked);

		// Another instance with an edit of its own; an edit of the lamp marks its badge once the edits pause.
		const UUID other = *UUIDFromJson(editor.Run("prefab.instantiate", { { "prefab", UUIDToJson(prefab) } })["id"]);
		setIntensity(other, 3.0);
		setIntensity(lamp, 9.0);
		settle();
		CHECK(editor.Hierarchy().FindPrefabBadge(lamp) == Badge::Modified);

		// Apply to Prefab writes it into the prefab: no longer modified. The other instance keeps its edit (an override) and takes
		// the rest of the new version: modified, not outdated.
		openMenu(lamp);
		REQUIRE(editor.Click("Hierarchy.Prefab.Apply"));
		editor.Frames(2);
		CHECK(editor.Run("edit.history")["undo"] == "Apply Prefab Lamp");
		CHECK(editor.Run("prefab.status", { { "entity", UUIDToJson(lamp) } })["modified"] == false);
		settle();
		CHECK(editor.Hierarchy().FindPrefabBadge(lamp) == Badge::Linked);
		CHECK(editor.Hierarchy().FindPrefabBadge(other) == Badge::Modified);
		CHECK(intensity(other) == 3.0f);

		// Its Apply writes its value into the prefab.
		openMenu(other);
		REQUIRE(editor.Click("Hierarchy.Prefab.Apply"));
		editor.Frames(2);
		CHECK(editor.Run("prefab.status", { { "entity", UUIDToJson(other) } })["outdated"] == false);
		CHECK(intensity(lamp) == 3.0f); // Unmodified: it follows
		settle();
		CHECK(editor.Hierarchy().FindPrefabBadge(other) == Badge::Linked);

		// Revert to Prefab takes the prefab's values back.
		setIntensity(lamp, 5.0);
		openMenu(lamp);
		REQUIRE(editor.Click("Hierarchy.Prefab.Revert"));
		editor.Frames(2);
		CHECK(intensity(lamp) == 3.0f);

		// Unpack ends the link: no badge.
		openMenu(lamp);
		REQUIRE(editor.Click("Hierarchy.Prefab.Unpack"));
		editor.Frames(2);
		CHECK(editor.Run("prefab.status", { { "entity", UUIDToJson(lamp) } })["linked"] == false);
		CHECK(editor.Hierarchy().FindPrefabBadge(lamp) == Badge::None);
	}

	TEST_CASE("Create Prefab over a group holding an instance of another prefab asks first; Cancel makes nothing, Make It Anyway makes it")
	{
		AuthoringEditor editor;
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("HierarchyPrefabGuard") / "Game") }, { "name", "Game" } });
		const UUID crate = editor.Create("Crate");
		const AssetHandle prefab = *UUIDFromJson(editor.Run("prefab.create", { { "entities", { UUIDToJson(crate) } }, { "path", "Prefabs/Crate.stprefab" } })["asset"]);
		const UUID corner = editor.Create("Corner");
		const UUID instance = *UUIDFromJson(editor.Run("prefab.instantiate", { { "prefab", UUIDToJson(prefab) }, { "parent", UUIDToJson(corner) } })["id"]);
		editor.Run("entity.rename", { { "entity", UUIDToJson(instance) }, { "name", "Crate (1)" } });
		editor.Run("selection.set", { { "entities", { UUIDToJson(corner) } } });
		editor.Frames(2);
		const CreatePrefabDialog& dialog = editor.Layer->GetCreatePrefabDialog();
		auto choose = [&editor, corner]()
		{
			editor.Pause();
			editor.Harness.MoveMouse(AuthoringEditor::Center(editor.Row(corner)));
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
			editor.Frames(2);
			REQUIRE(editor.Click("Hierarchy.Prefab.Create"));
			editor.Frames(3);
		};
		const size_t before = editor.UndoPosition();
		const std::filesystem::path file = editor.Context().GetProject()->GetAssetDirectory() / "Prefabs" / "Corner.stprefab";

		choose();
		REQUIRE(dialog.IsOpen());
		CHECK(dialog.GetQuestion() == "'Corner / Crate (1)' is a placed copy of the prefab Crate. The new prefab Prefabs/Corner will hold its own copy, "
			"which later changes to Crate will not reach.");
		CHECK(std::string_view(dialog.GetConfirmLabel()) == "Make It Anyway");
		REQUIRE(UI::ItemProbe::Find("CreatePrefab.Confirm").has_value());
		CHECK(UI::ItemProbe::Find("CreatePrefab.Cancel")->Max.x < UI::ItemProbe::Find("CreatePrefab.Confirm")->Min.x);
		CHECK_FALSE(FileSystem::Exists(file));
		REQUIRE(editor.Click("CreatePrefab.Cancel"));
		editor.Frames(2);
		CHECK_FALSE(dialog.IsOpen());
		CHECK_FALSE(FileSystem::Exists(file));
		CHECK(editor.UndoPosition() == before);
		CHECK(editor.Run("prefab.status", { { "entity", UUIDToJson(instance) } })["prefab"] == UUIDToJson(prefab));

		// Escape cancels too.
		choose();
		REQUIRE(dialog.IsOpen());
		editor.Press(ImGuiKey_Escape);
		editor.Frames(2);
		CHECK_FALSE(dialog.IsOpen());
		CHECK_FALSE(FileSystem::Exists(file));

		choose();
		REQUIRE(editor.Click("CreatePrefab.Confirm"));
		editor.Frames(2);
		CHECK_FALSE(dialog.IsOpen());
		CHECK(FileSystem::Exists(file));
		CHECK(editor.UndoPosition() == before + 1);
		const AssetHandle made = editor.Context().GetAssetManager()->FindAssetByPath("Prefabs/Corner.stprefab");
		CHECK(editor.Run("prefab.status", { { "entity", UUIDToJson(instance) } })["prefab"] == UUIDToJson(made));
		CHECK(editor.Context().GetInspectedAsset() == made);

		// A plain entity asks nothing.
		const UUID plain = editor.Create("Plain");
		editor.Run("selection.set", { { "entities", { UUIDToJson(plain) } } });
		editor.Frames(2);
		editor.Pause();
		editor.Harness.MoveMouse(AuthoringEditor::Center(editor.Row(plain)));
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(2);
		REQUIRE(editor.Click("Hierarchy.Prefab.Create"));
		editor.Frames(2);
		CHECK_FALSE(dialog.IsOpen());
		CHECK(editor.Context().GetAssetManager()->FindAssetByPath("Prefabs/Plain.stprefab").IsValid());
	}

	TEST_CASE("At 150%, the question over a room of 60 instances counts them in one line and keeps its buttons in the window")
	{
		AuthoringEditor editor(ImGuiHarness::Specification { ImVec2(2400.0f, 1350.0f), 1.5f });
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("HierarchyPrefabGuardMany") / "Game") }, { "name", "Game" } });
		const UUID crate = editor.Create("Crate");
		const AssetHandle prefab = *UUIDFromJson(editor.Run("prefab.create", { { "entities", { UUIDToJson(crate) } }, { "path", "Prefabs/Crate.stprefab" } })["asset"]);
		const UUID room = editor.Create("Storeroom");
		for (int index = 0; index < 60; index++)
			editor.Run("prefab.instantiate", { { "prefab", UUIDToJson(prefab) }, { "parent", UUIDToJson(room) } });
		editor.Run("selection.set", { { "entities", { UUIDToJson(room) } } });
		editor.Frames(2);
		editor.Layer->RequestCreatePrefab({ room }, "Prefabs/Storeroom.stprefab", nullptr);
		editor.Frames(3);
		const CreatePrefabDialog& dialog = editor.Layer->GetCreatePrefabDialog();
		REQUIRE(dialog.IsOpen());
		CHECK(dialog.GetQuestion() == "The entities hold 60 placed copies of the prefab Crate. The new prefab Prefabs/Storeroom will hold its own copies, "
			"which later changes to Crate will not reach.");
		const ImVec2 display = ImGui::GetIO().DisplaySize;
		for (const char* button : { "CreatePrefab.Confirm", "CreatePrefab.Cancel" })
		{
			CAPTURE(button);
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(button);
			REQUIRE(item.has_value());
			CHECK(item->Min.x >= 0.0f);
			CHECK(item->Min.y >= 0.0f);
			CHECK(item->Max.x <= display.x);
			CHECK(item->Max.y <= display.y);
		}
		REQUIRE(editor.Click("CreatePrefab.Cancel"));
		editor.Frames(2);
	}

	TEST_CASE("When the links in question change while it is open, the confirm asks again about them instead of forcing what was not asked")
	{
		AuthoringEditor editor;
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("HierarchyPrefabGuardChanged") / "Game") }, { "name", "Game" } });
		const UUID crate = editor.Create("Crate");
		const AssetHandle crates = *UUIDFromJson(editor.Run("prefab.create", { { "entities", { UUIDToJson(crate) } }, { "path", "Prefabs/Crate.stprefab" } })["asset"]);
		const UUID lamp = editor.Create("Lamp");
		const AssetHandle lamps = *UUIDFromJson(editor.Run("prefab.create", { { "entities", { UUIDToJson(lamp) } }, { "path", "Prefabs/Lamp.stprefab" } })["asset"]);
		const UUID corner = editor.Create("Corner");
		editor.Run("prefab.instantiate", { { "prefab", UUIDToJson(crates) }, { "parent", UUIDToJson(corner) } });
		editor.Layer->RequestCreatePrefab({ corner }, "Prefabs/Corner.stprefab", nullptr);
		editor.Frames(3);
		const CreatePrefabDialog& dialog = editor.Layer->GetCreatePrefabDialog();
		REQUIRE(dialog.IsOpen());
		CHECK(dialog.GetQuestion().find("Lamp") == std::string::npos);

		// An agent places a Lamp in the corner meanwhile: the confirm makes nothing and asks about the Lamp too.
		const UUID placed = *UUIDFromJson(editor.Run("prefab.instantiate", { { "prefab", UUIDToJson(lamps) }, { "parent", UUIDToJson(corner) } })["id"]);
		REQUIRE(editor.Click("CreatePrefab.Confirm"));
		editor.Frames(2);
		CHECK(dialog.IsOpen());
		CHECK(dialog.GetQuestion().find("the prefab Lamp") != std::string::npos);
		CHECK_FALSE(editor.Context().GetAssetManager()->FindAssetByPath("Prefabs/Corner.stprefab").IsValid());
		CHECK(editor.Run("prefab.status", { { "entity", UUIDToJson(placed) } })["prefab"] == UUIDToJson(lamps));

		// Answered again, it is made.
		REQUIRE(editor.Click("CreatePrefab.Confirm"));
		editor.Frames(2);
		CHECK_FALSE(dialog.IsOpen());
		CHECK(editor.Context().GetAssetManager()->FindAssetByPath("Prefabs/Corner.stprefab").IsValid());
	}

	TEST_CASE("A banner tops the Hierarchy and the Inspector while playing")
	{
		AuthoringEditor editor({}, WithFeatureProject("EditorAuthoringPlay"));
		CHECK_FALSE(UI::ItemProbe::Find("Hierarchy.PlayBanner").has_value());
		editor.Run("play.start");
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Hierarchy.PlayBanner").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.PlayBanner").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.PlayBanner")->Text == "Playing: scene changes are discarded when play stops, asset edits stay");
		// Paused, the banners say so (in the paused color, with the pause icon).
		editor.Run("play.pause", { { "paused", true } });
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Inspector.PlayBanner")->Text == "Paused: scene changes are discarded when play stops, asset edits stay");
		CHECK(UI::ItemProbe::Find("Hierarchy.PlayBanner")->Text == "Paused: scene changes are discarded when play stops, asset edits stay");
		CHECK(UI::ItemProbe::Find("Inspector.PlayBanner")->Color == UI::ToColorU32(UI::GetThemeColors().PlayState.Paused));
		editor.Run("play.pause", { { "paused", false } });
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Hierarchy.PlayBanner")->Text == "Playing: scene changes are discarded when play stops, asset edits stay");
		editor.Run("play.stop");
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Hierarchy.PlayBanner").has_value());
	}
}

TEST_SUITE("Editor.UI.Inspector")
{
	TEST_CASE("Properties another property turns off are drawn disabled with the reason, on every selected entity only")
	{
		// Tall enough for the sky's and the post-processing's rows.
		AuthoringEditor editor({ ImVec2(1600.0f, 1400.0f), 1.0f });
		const UUID settings = editor.Create("Settings", { { "components", { { "SkyLight", { { "Source", "Procedural" } } },
			{ "PostProcess", { { "AutoExposure", false } } } } } });
		editor.Context().Select(settings);
		editor.Frames(3);
		auto label = [](const std::string& probe)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(probe + ".Label");
			REQUIRE_MESSAGE(item.has_value(), probe);
			return *item;
		};
		// The procedural sky leaves the map unused; automatic exposure off leaves its range unused.
		CHECK_FALSE(label("Inspector.SkyLight.EnvironmentMap").Enabled);
		REQUIRE(UI::ItemProbe::Find("Inspector.SkyLight.EnvironmentMap.Inactive").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.SkyLight.EnvironmentMap.Inactive")->Text == "Only an environment map uses it (Source is Procedural)");
		CHECK(label("Inspector.SkyLight.ZenithColor").Enabled);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.SkyLight.ZenithColor.Inactive").has_value());
		CHECK_FALSE(label("Inspector.PostProcess.AutoExposureMinEV").Enabled);
		CHECK(UI::ItemProbe::Find("Inspector.PostProcess.AutoExposureMinEV.Inactive")->Text == "Auto Exposure is off");
		CHECK(label("Inspector.PostProcess.Exposure").Enabled);

		// With another entity whose sky uses a map: the map's row is active on one of them, so it is active.
		const UUID other = editor.Create("Other", { { "components", { { "SkyLight", { { "Source", "EnvironmentMap" } } },
			{ "PostProcess", { { "AutoExposure", false } } } } } });
		editor.Context().Select(settings);
		editor.Context().Select(other, true);
		editor.Frames(3);
		CHECK(label("Inspector.SkyLight.EnvironmentMap").Enabled);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.SkyLight.EnvironmentMap.Inactive").has_value());
		CHECK_FALSE(label("Inspector.PostProcess.AutoExposureMinEV").Enabled);

		// The game UI's rows too: a canvas that scales with the screen has no use for the constant modes' factor.
		const UUID canvas = editor.Create("Canvas", { { "components", { { "UIRect", nlohmann::json::object() }, { "UICanvas", { { "ScaleMode", "ScaleWithScreen" } } } } } });
		editor.Context().Select(canvas);
		editor.Frames(3);
		CHECK_FALSE(label("Inspector.UICanvas.ScaleFactor").Enabled);
		REQUIRE(UI::ItemProbe::Find("Inspector.UICanvas.ScaleFactor.Inactive").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.UICanvas.ScaleFactor.Inactive")->Text == "Only the constant scale modes use it (Scale Mode is Scale With Screen)");
		CHECK(label("Inspector.UICanvas.ReferenceResolution").Enabled);
	}

	TEST_CASE("The scene's step rows are inactive while the project sets the fixed rate")
	{
		AuthoringEditor editor({ ImVec2(1600.0f, 1400.0f), 1.0f });
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("InspectorFixedRate") / "Game") }, { "name", "Game" } });
		editor.Run("project.setSettings", { { "section", "Scene.Timing" }, { "value", { { "FixedRate", "120" } } } });
		editor.Context().ClearSelection();
		editor.Frames(2);
		// The Physics section starts closed, its header summing it up.
		CHECK(editor.ProbeText("Inspector.Physics") == "Gravity 9.81 m/s\xC2\xB2 \xC2\xB7 120 steps/s (project)");
		CHECK(editor.ProbeText("Inspector.FixedRate") == "Fixed rate: the project's, 120 steps/s");
		REQUIRE(editor.Click("Inspector.Physics"));
		editor.Frames(1);
		const std::string reason = "The project's Fixed Rate (Project Settings > Physics > Timing: 120 steps/s) overrides it; it applies when the Fixed Rate is Scene";
		for (const char* row : { "Inspector.Scene.FixedTimestep", "Inspector.Scene.MaxFixedStepsPerFrame" })
		{
			INFO(row);
			const std::optional<UI::ItemProbe::Item> inactive = UI::ItemProbe::Find(std::string(row) + ".Inactive");
			REQUIRE(inactive.has_value());
			CHECK(inactive->Text == reason);
			CHECK_FALSE(UI::ItemProbe::Find(std::string(row) + ".Label")->Enabled);
		}
		// Gravity is the scene's whatever the rate.
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.Scene.Gravity.Inactive").has_value());

		// At Scene the rows apply again, and the link names the scene's own rate.
		editor.Run("project.setSettings", { { "section", "Scene.Timing" }, { "value", { { "FixedRate", "Scene" } } } });
		editor.Frames(1);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.Scene.FixedTimestep.Inactive").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.Scene.MaxFixedStepsPerFrame.Inactive").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.Scene.FixedTimestep.Label")->Enabled);
		CHECK(editor.ProbeText("Inspector.Physics") == "Gravity 9.81 m/s\xC2\xB2 \xC2\xB7 60 steps/s");
		CHECK(editor.ProbeText("Inspector.FixedRate") == "Fixed rate: the scene's, 60 steps/s");
	}

	TEST_CASE("Choosing Custom as TAA Preset starts from the look in effect in one undo step, and keeps a tuning")
	{
		// Tall enough that the preset's list opens in the window below its row (the Inspector shows every Post Process section,
		// its vectors stacked one row per axis at this width).
		AuthoringEditor editor({ ImVec2(1600.0f, 2800.0f), 1.0f });
		const UUID post = editor.Create("Post", { { "components", { { "PostProcess", { { "AntiAliasingMethod", "TAA" }, { "TAAPreset", "Original" } } } } } });
		editor.Context().Select(post);
		editor.Frames(3);
		const auto choose = [&](const char* preset)
		{
			CAPTURE(preset);
			REQUIRE(editor.Click("Inspector.PostProcess.TAAPreset"));
			editor.Frames(3); // The list opens
			REQUIRE(editor.Click(std::string("Inspector.PostProcess.TAAPreset.") + preset));
			editor.Frames(2);
		};
		const auto component = [&]() { return editor.Get(post).GetComponent<PostProcessComponent>(); };
		const auto stored = [&]()
		{
			PostProcessComponent custom = component();
			custom.TAAPreset = TemporalAntiAliasingPreset::Custom;
			return GetTemporalAntiAliasingSettings(custom);
		};
		REQUIRE(component().TAAPreset == TemporalAntiAliasingPreset::Original);
		// The tunables' rows are inactive until Custom, quoting the preset's values.
		REQUIRE(UI::ItemProbe::Find("Inspector.PostProcess.TAAMotionResponse.Inactive").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.PostProcess.TAAMotionResponse.Inactive")->Text == "The Original preset sets it (0.03125): choose Custom to tune it");

		// Original -> Custom: Original's table, in one step; undone in one.
		size_t position = editor.UndoPosition();
		choose("Custom");
		CHECK(editor.UndoPosition() == position + 1);
		CHECK(component().TAAPreset == TemporalAntiAliasingPreset::Custom);
		CHECK(GetTemporalAntiAliasingSettings(component()) == c_TAAOriginalSettings);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PostProcess.TAAMotionResponse.Inactive").has_value());
		editor.Run("edit.undo");
		CHECK(component().TAAPreset == TemporalAntiAliasingPreset::Original);
		CHECK(stored() == c_TAASharpSettings);

		// Sharp -> Custom: no tunable changes.
		choose("Sharp");
		CHECK(component().TAAPreset == TemporalAntiAliasingPreset::Sharp);
		position = editor.UndoPosition();
		choose("Custom");
		CHECK(editor.UndoPosition() == position + 1);
		CHECK(component().TAAPreset == TemporalAntiAliasingPreset::Custom);
		CHECK(stored() == c_TAASharpSettings);

		// A tuning survives a look at a preset: Custom -> Original -> Custom keeps it.
		editor.Run("component.set", { { "entity", UUIDToJson(post) }, { "component", "PostProcess" }, { "values", { { "TAAHistoryFrames", 12 },
			{ "TAASharpening", 0.3 } } } });
		const TemporalAntiAliasingSettings tuned = stored();
		choose("Original");
		CHECK(component().TAAPreset == TemporalAntiAliasingPreset::Original);
		CHECK(stored() == tuned);
		choose("Custom");
		CHECK(component().TAAPreset == TemporalAntiAliasingPreset::Custom);
		CHECK(stored() == tuned);
		CHECK(component().TAAHistoryFrames == 12);
	}

	TEST_CASE("Choosing Custom as TAA Preset for several entities writes the start they share, or the preset alone")
	{
		// Tall enough for the preset's row and its list, as above.
		AuthoringEditor editor({ ImVec2(1600.0f, 2800.0f), 1.0f });
		const nlohmann::json taa = { { "components", { { "PostProcess", { { "AntiAliasingMethod", "TAA" }, { "TAAPreset", "Original" } } } } } };
		const UUID first = editor.Create("First", taa);
		const UUID second = editor.Create("Second", taa);
		editor.Context().Select(first);
		editor.Context().Select(second, true);
		editor.Frames(3);
		const auto chooseCustom = [&]()
		{
			REQUIRE(editor.Click("Inspector.PostProcess.TAAPreset"));
			editor.Frames(3); // The list opens
			REQUIRE(editor.Click("Inspector.PostProcess.TAAPreset.Custom"));
			editor.Frames(2);
		};
		const auto component = [&](UUID id) { return editor.Get(id).GetComponent<PostProcessComponent>(); };
		const auto stored = [&](UUID id)
		{
			PostProcessComponent custom = component(id);
			custom.TAAPreset = TemporalAntiAliasingPreset::Custom;
			return GetTemporalAntiAliasingSettings(custom);
		};

		// Both untouched under Original: both start from Original's table, in one undo step.
		size_t position = editor.UndoPosition();
		chooseCustom();
		CHECK(editor.UndoPosition() == position + 1);
		for (const UUID id : { first, second })
		{
			CAPTURE(id.ToString());
			CHECK(component(id).TAAPreset == TemporalAntiAliasingPreset::Custom);
			CHECK(GetTemporalAntiAliasingSettings(component(id)) == c_TAAOriginalSettings);
		}
		editor.Run("edit.undo");
		REQUIRE(component(first).TAAPreset == TemporalAntiAliasingPreset::Original);
		REQUIRE(component(second).TAAPreset == TemporalAntiAliasingPreset::Original);

		// One of them tuned: their starts differ, so the choice sets the preset alone and each keeps its tunables.
		editor.Run("component.set", { { "entity", UUIDToJson(second) }, { "component", "PostProcess" }, { "values", { { "TAAHistoryFrames", 12 } } } });
		const TemporalAntiAliasingSettings tuned = stored(second);
		REQUIRE(tuned.HistoryFrames == 12);
		position = editor.UndoPosition();
		chooseCustom();
		CHECK(editor.UndoPosition() == position + 1);
		CHECK(component(first).TAAPreset == TemporalAntiAliasingPreset::Custom);
		CHECK(component(second).TAAPreset == TemporalAntiAliasingPreset::Custom);
		CHECK(stored(first) == c_TAASharpSettings);
		CHECK(stored(second) == tuned);
	}

	TEST_CASE("Clicking the X-axis label resets only X")
	{
		AuthoringEditor editor;
		const UUID id = editor.Create("Moved", { { "components", { { "Transform", { { "Translation", { 1, 2, 3 } }, { "Scale", { 2, 3, 4 } } } } } } });
		editor.Context().Select(id);
		editor.Frames(2);
		const size_t position = editor.UndoPosition();
		REQUIRE(editor.Click("Inspector.Transform.Translation.X"));
		CHECK(editor.Get(id).GetComponent<TransformComponent>().Translation == glm::vec3(0.0f, 2.0f, 3.0f));
		CHECK(editor.UndoPosition() == position + 1);
		// Scale resets to its own default, 1.
		REQUIRE(editor.Click("Inspector.Transform.Scale.Y"));
		CHECK(editor.Get(id).GetComponent<TransformComponent>().Scale == glm::vec3(2.0f, 1.0f, 4.0f));
		CHECK(editor.UndoPosition() == position + 2);

		// Several entities whose X differs, the first one's at the default already: the label still resets every X, and
		// only X.
		const UUID other = editor.Create("Other", { { "components", { { "Transform", { { "Translation", { 5, 6, 7 } } } } } } });
		editor.Context().SetSelection({ id, other });
		editor.Frames(2);
		REQUIRE(editor.Click("Inspector.Transform.Translation.X"));
		CHECK(editor.Get(id).GetComponent<TransformComponent>().Translation == glm::vec3(0.0f, 2.0f, 3.0f));
		CHECK(editor.Get(other).GetComponent<TransformComponent>().Translation == glm::vec3(0.0f, 6.0f, 7.0f));
		CHECK(editor.UndoPosition() == position + 4);
	}

	TEST_CASE("A size along an entity's X and Z is labeled X and Z")
	{
		AuthoringEditor editor;
		const UUID id = editor.Create("Mirror", { { "components", { { "PlanarReflection", { { "Size", { 3, 5 } } } } } } });
		editor.Context().Select(id);
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Inspector.PlanarReflection.Size.X"));
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PlanarReflection.Size.Y"));
		REQUIRE(editor.Click("Inspector.PlanarReflection.Size.Z"));
		CHECK(editor.Get(id).GetComponent<PlanarReflectionComponent>().Size == glm::vec2(3.0f, PlanarReflectionComponent().Size.y));
	}

	TEST_CASE("A Planar Reflection's section fits it to its surface, says why the surface shows nothing and gives it a mirror's material")
	{
		AuthoringEditor editor;
		const UUID floor = editor.Create("Shiny Floor", { { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } },
			{ "Transform", { { "Translation", { 500, -0.5, 0 } }, { "Scale", { 8, 1, 6 } } } } } } });
		const UUID id = editor.Create("Mirror", { { "components", { { "PlanarReflection", { { "Size", { 3, 5 } } } }, { "Transform", { { "Translation", { 501, 0.3, 0 } } } } } } });
		editor.Context().Select(id);
		editor.Frames(2);
		const auto surfaceText = [&]() -> std::string
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find("Inspector.PlanarReflection.Surface");
			return item ? item->Text : std::string();
		};
		CHECK(surfaceText().find("the nearest surface, 'Shiny Floor', is 0.30 m behind it") != std::string::npos);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PlanarReflection.UseMirror"));
		// Without a GPU nothing draws the scene: nothing is said of the view.
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PlanarReflection.State"));

		const size_t steps = editor.UndoPosition();
		REQUIRE(editor.Click("Inspector.PlanarReflection.Fit"));
		CHECK(editor.UndoPosition() == steps + 1);
		CHECK(editor.Get(id).GetComponent<TransformComponent>().Translation == glm::vec3(500.0f, 0.0f, 0.0f));
		CHECK(editor.Get(id).GetComponent<PlanarReflectionComponent>().Size == glm::vec2(8.0f, 6.0f));
		REQUIRE(editor.FramesUntil([&]() { return surfaceText().find("'Shiny Floor' is too rough to mirror") == 0; }));
		// What keeps it from showing comes first, over the values it may name.
		CHECK(UI::ItemProbe::Find("Inspector.PlanarReflection.Surface")->Max.y <= UI::ItemProbe::Find("Inspector.PlanarReflection.Size.X")->Min.y);

		// The material offered is the surface's in the scene shown, also after the running copy it was judged in is gone.
		editor.Run("play.start", { { "build", false } });
		REQUIRE(editor.FramesUntil([&]()
		{
			const std::optional<UI::ItemProbe::Item> offer = UI::ItemProbe::Find("Inspector.PlanarReflection.UseMirror");
			return offer && !offer->Enabled;
		}));
		editor.Run("play.stop");
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Inspector.PlanarReflection.UseMirror")->Color != 0); // The next step, while the surface is too rough
		CHECK(UI::ItemProbe::Find("Inspector.PlanarReflection.Fit")->Color == 0);
		REQUIRE(editor.Click("Inspector.PlanarReflection.UseMirror"));
		CHECK(editor.UndoPosition() == steps + 2);
		CHECK(editor.Get(floor).GetComponent<MeshRendererComponent>().Material == BuiltinAssets::MirrorMaterial);
		REQUIRE(editor.FramesUntil([&]() { return surfaceText().empty(); }));
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PlanarReflection.UseMirror"));
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PlanarReflection.Hint"));
		// The floor is made longer than its mirror: said plainly, the mirror works.
		editor.Run("component.set", { { "entity", UUIDToJson(floor) }, { "component", "Transform" }, { "values", { { "Scale", { 12, 1, 6 } } } } });
		editor.Run("component.set", { { "entity", UUIDToJson(id) }, { "component", "PlanarReflection" }, { "values", { { "Size", { 4, 6 } } } } });
		REQUIRE(editor.FramesUntil([]()
		{
			const std::optional<UI::ItemProbe::Item> hint = UI::ItemProbe::Find("Inspector.PlanarReflection.Hint");
			return hint && hint->Text.find("The surface goes on beyond it") == 0;
		}));
		CHECK(surfaceText().empty());

		// Inactive, it says only that; playing, its buttons are off.
		editor.Get(id).SetActive(false);
		REQUIRE(editor.FramesUntil([&]()
		{
			const std::optional<UI::ItemProbe::Item> state = UI::ItemProbe::Find("Inspector.PlanarReflection.State");
			return state && state->Text == "Not drawn: the entity is inactive";
		}));
		editor.Run("play.start", { { "build", false } });
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Inspector.PlanarReflection.Fit"));
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PlanarReflection.Fit")->Enabled);
		editor.Run("play.stop");
	}

	TEST_CASE("Dragging the yaw of several entities past 90 degrees turns them past 90 degrees")
	{
		AuthoringEditor editor;
		const UUID first = editor.Create("First", { { "components", { { "Transform", { { "Rotation", { 10, 80, 0 } } } } } } });
		const UUID second = editor.Create("Second", { { "components", { { "Transform", { { "Rotation", { 20, 80, 0 } } } } } } });
		editor.Context().SetSelection({ first, second });
		editor.Frames(2);
		// The yaw field right of its axis label, dragged to the right: 0.5 degrees per pixel.
		const UI::ItemProbe::Item label = *UI::ItemProbe::Find("Inspector.Transform.Rotation.Y");
		const ImVec2 start(label.Max.x + ImGui::GetFontSize() * 0.5f, label.GetCenter().y);
		editor.Drag(start, ImVec2(start.x + ImGui::GetFontSize() * 6.0f, start.y));
		// Each entity's yaw, read in the form that keeps its own pitch (a rotation has two sets of Euler angles).
		const auto yaw = [&editor](UUID id, float pitch)
		{
			const glm::vec3 read = Math::QuatToEulerDegrees(editor.Get(id).GetComponent<TransformComponent>().Rotation);
			return std::abs(read.x - pitch) < 1.0f ? read.y : 180.0f - read.y;
		};
		CHECK(yaw(first, 10.0f) > 100.0f);
		CHECK(yaw(second, 20.0f) == doctest::Approx(yaw(first, 10.0f)).epsilon(0.001));
	}

	TEST_CASE("Dragging the yaw of several entities through exactly 90 degrees keeps each one's pitch and roll")
	{
		AuthoringEditor editor;
		const glm::vec3 starts[] = { glm::vec3(10.0f, 80.0f, 30.0f), glm::vec3(20.0f, 80.0f, 40.0f) };
		std::vector<UUID> ids;
		for (const glm::vec3& start : starts)
			ids.push_back(editor.Create("Turned", { { "components", { { "Transform", { { "Rotation", { start.x, start.y, start.z } } } } } } }));
		editor.Context().SetSelection(ids);
		editor.Frames(2);
		const size_t position = editor.UndoPosition();

		// The yaw field right of its axis label, dragged to the right a pixel a frame: 0.5 degrees per pixel, so the yaw takes
		// every half degree on its way, among them exactly 90, where a rotation keeps only the difference of pitch and roll.
		const UI::ItemProbe::Item label = *UI::ItemProbe::Find("Inspector.Transform.Rotation.Y");
		ImVec2 mouse(label.Max.x + ImGui::GetFontSize() * 0.5f, label.GetCenter().y);
		editor.Harness.MoveMouse(mouse);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		bool passedNinety = false;
		for (int step = 0; step < 90; step++)
		{
			mouse.x += 1.0f;
			editor.Harness.MoveMouse(mouse);
			editor.Frames(1);
			passedNinety = passedNinety || editor.ProbeText("Inspector.Transform.Rotation.Y.Value") == "90";
		}
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		REQUIRE(passedNinety);
		const float yaw = std::strtof(editor.ProbeText("Inspector.Transform.Rotation.Y.Value").c_str(), nullptr);
		CHECK(yaw > 120.0f);
		CHECK(editor.UndoPosition() == position + 1);

		// Each turned to the yaw shown, with its own pitch and roll; the fields show the first one's yaw and the others as
		// differing.
		for (size_t index = 0; index < ids.size(); index++)
		{
			const glm::quat expected = Math::EulerDegreesToQuat(glm::vec3(starts[index].x, yaw, starts[index].z));
			CHECK(std::abs(glm::dot(expected, editor.Get(ids[index]).GetComponent<TransformComponent>().Rotation)) == doctest::Approx(1.0f).epsilon(0.0001));
		}
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.X.Value") == "--");
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.Z.Value") == "--");
	}

	TEST_CASE("After an undo the rotation fields show the angles restored, and the next edit keeps them")
	{
		AuthoringEditor editor;
		const UUID id = editor.Create("Turned");
		editor.Context().Select(id);
		editor.Frames(2);
		editor.TypeNumber("Inspector.Transform.Rotation.Y.Value", "45");
		editor.TypeNumber("Inspector.Transform.Rotation.Y.Value", "45.1");
		editor.Frames(1);
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.Y.Value") == "45.1");

		// Undone: the rotation is a tenth of a degree from the one the field's angles made, and the field follows it.
		REQUIRE(editor.Context().Undo());
		editor.Frames(2);
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.Y.Value") == "45");

		// The next edit starts from the angles shown, so it does not write the undone yaw back.
		editor.TypeNumber("Inspector.Transform.Rotation.X.Value", "5");
		const glm::vec3 angles = Math::QuatToEulerDegrees(editor.Get(id).GetComponent<TransformComponent>().Rotation);
		CHECK(angles.x == doctest::Approx(5.0f).epsilon(0.0001));
		CHECK(angles.y == doctest::Approx(45.0f).epsilon(0.0001));
		CHECK(angles.z == doctest::Approx(0.0f).epsilon(0.0001));
	}

	TEST_CASE("Typed rotations read back as typed in the Inspector and entity.get, also at a yaw of 90 and after another entity's edit")
	{
		AuthoringEditor editor;
		const UUID id = editor.Create("Lever");
		const UUID other = editor.Create("Door");
		editor.Context().Select(id);
		editor.Frames(2);
		// At a yaw of 90 only pitch - roll counts: (45, 90, 45) is the rotation (0, 90, 0), which reading it alone gives.
		editor.TypeNumber("Inspector.Transform.Rotation.X.Value", "45");
		editor.TypeNumber("Inspector.Transform.Rotation.Y.Value", "90");
		editor.TypeNumber("Inspector.Transform.Rotation.Z.Value", "45");
		const glm::quat rotation = editor.Get(id).GetComponent<TransformComponent>().Rotation;
		CHECK(Math::IsNearlyEqual(Math::QuatToEulerDegrees(rotation), glm::vec3(0.0f, 90.0f, 0.0f), 1e-3f));

		// Another entity's edit, then the lever again: its fields show the angles typed for it.
		editor.Context().Select(other);
		editor.Frames(2);
		editor.TypeNumber("Inspector.Transform.Rotation.Y.Value", "135");
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.X.Value") == "0");
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.Y.Value") == "135");
		editor.Context().Select(id);
		editor.Frames(2);
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.X.Value") == "45");
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.Y.Value") == "90");
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.Z.Value") == "45");

		// entity.get agrees with the Inspector, for both entities.
		const nlohmann::json euler = editor.Run("entity.get", { { "entity", UUIDToJson(id) }, { "world", true } })["world"]["rotation"]["euler"];
		CHECK(euler[0].get<float>() == doctest::Approx(45.0f));
		CHECK(euler[1].get<float>() == doctest::Approx(90.0f));
		CHECK(euler[2].get<float>() == doctest::Approx(45.0f));
		const nlohmann::json door = editor.Run("entity.get", { { "entity", UUIDToJson(other) }, { "world", true } })["world"]["rotation"]["euler"];
		CHECK(door[0].get<float>() == doctest::Approx(0.0f));
		CHECK(door[1].get<float>() == doctest::Approx(135.0f));

		// Once the rotation changes otherwise (an undo of the roll), the angles are read from it again.
		REQUIRE(editor.Context().Undo());
		REQUIRE(editor.Context().Undo());
		editor.Context().Select(id);
		editor.Frames(2);
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.X.Value") == "45");
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.Y.Value") == "90");
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.Z.Value") == "0");
	}

	TEST_CASE("Rotations typed for several entities, or sent as Euler angles by commands, read back as given; a child's world angles never take its local ones")
	{
		AuthoringEditor editor;
		// Several entities typed together: each keeps the angles, which at a yaw of 90 only the hint gives back.
		const std::vector<UUID> pair = { editor.Create("Left"), editor.Create("Right") };
		editor.Context().SetSelection(pair);
		editor.Frames(2);
		editor.TypeNumber("Inspector.Transform.Rotation.X.Value", "45");
		editor.TypeNumber("Inspector.Transform.Rotation.Y.Value", "90");
		editor.TypeNumber("Inspector.Transform.Rotation.Z.Value", "45");
		auto worldEuler = [&editor](UUID id)
		{
			const nlohmann::json euler = editor.Run("entity.get", { { "entity", UUIDToJson(id) }, { "world", true } })["world"]["rotation"]["euler"];
			return glm::vec3(euler[0].get<float>(), euler[1].get<float>(), euler[2].get<float>());
		};
		for (UUID id : pair)
		{
			CAPTURE(id.ToString());
			CHECK(Math::IsNearlyEqual(worldEuler(id), glm::vec3(45.0f, 90.0f, 45.0f), 1e-3f));
		}

		// An agent's component.set and entity.create with Euler angles are its typing.
		const UUID lever = editor.Create("Lever", { { "components", { { "Transform", { { "Rotation", { { "Euler", { 30, 90, 15 } } } } } } } } });
		CHECK(Math::IsNearlyEqual(worldEuler(lever), glm::vec3(30.0f, 90.0f, 15.0f), 1e-3f));
		editor.Run("component.set", { { "entity", UUIDToJson(lever) }, { "component", "Transform" }, { "values", { { "Rotation", { 45, 90, 45 } } } } });
		CHECK(Math::IsNearlyEqual(worldEuler(lever), glm::vec3(45.0f, 90.0f, 45.0f), 1e-3f));
		editor.Context().Select(lever);
		editor.Frames(2);
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.X.Value") == "45");
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.Z.Value") == "45");
		// A quaternion sent is no typing: the angles are read from it (45 degrees about Y).
		editor.Run("component.set", { { "entity", UUIDToJson(lever) }, { "component", "Transform" }, { "values", { { "Rotation", { 0, 0.38268343, 0, 0.92387953 } } } } });
		CHECK(Math::IsNearlyEqual(worldEuler(lever), glm::vec3(0.0f, 45.0f, 0.0f), 1e-3f));

		// A child keeps its typed local angles, but its world angles under a parent turned 30 degrees about X are its world
		// rotation's own.
		const UUID parent = editor.Create("Parent", { { "components", { { "Transform", { { "Rotation", { 30, 0, 0 } } } } } } });
		const UUID child = editor.Create("Child", { { "parent", UUIDToJson(parent) }, { "components", { { "Transform", { { "Rotation", { 45, 90, 45 } } } } } } });
		const glm::quat world = Math::EulerDegreesToQuat({ 30.0f, 0.0f, 0.0f }) * Math::EulerDegreesToQuat({ 45.0f, 90.0f, 45.0f });
		const glm::vec3 childWorld = worldEuler(child);
		CHECK(std::abs(glm::dot(Math::EulerDegreesToQuat(childWorld), world)) > 1.0f - 1e-5f);
		CHECK_FALSE(Math::IsNearlyEqual(childWorld, glm::vec3(45.0f, 90.0f, 45.0f), 1.0f));
		editor.Context().Select(child);
		editor.Frames(2);
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.X.Value") == "45");
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.Y.Value") == "90");
		CHECK(editor.ProbeText("Inspector.Transform.Rotation.Z.Value") == "45");
	}

	TEST_CASE("At a laptop's window size the Inspector shows values and labels whole")
	{
		// A maximized 1920x1080 display at 125%: a 1536x864 window of UI units, drawn at 1.5625 (the reviewers' check).
		AuthoringEditor editor({ ImVec2(2400.0f, 1350.0f), 1.5625f }, WithFeatureProject("EditorAuthoringLaptop"));
		const nlohmann::json found = editor.Run("entity.find", { { "name", "Ball" } })["entities"];
		REQUIRE(found.size() == 1);
		const Entity ball = editor.Get(*UUIDFromJson(found[0]));
		editor.Context().Select(ball.GetUUID());
		editor.Frames(3);

		// Every axis of the transform shows its value whole, inside its field.
		const TransformComponent& transform = ball.GetComponent<TransformComponent>();
		const glm::vec3 angles = Math::QuatToEulerDegrees(transform.Rotation);
		const std::pair<const char*, glm::vec3> vectors[] = { { "Translation", transform.Translation }, { "Rotation", angles }, { "Scale", transform.Scale } };
		for (const auto& [property, vector] : vectors)
		{
			for (int axis = 0; axis < 3; axis++)
			{
				const std::string key = fmt::format("Inspector.Transform.{}.{}.Value", property, std::string(1, "XYZ"[axis]));
				CAPTURE(key);
				const std::optional<UI::ItemProbe::Item> field = UI::ItemProbe::Find(key);
				REQUIRE(field);
				CHECK(field->Text.find("\xE2\x80\xA6") == std::string::npos);
				CHECK(ImGui::CalcTextSize(field->Text.c_str()).x <= field->Max.x - field->Min.x);
				float shown = vector[axis];
				if (std::abs(shown) < 0.0005f)
					shown = 0.0f;
				CHECK(std::stof(field->Text) == doctest::Approx(shown).epsilon(0.001));
			}
		}
		// Labels too, among them the longest of the rigid body's.
		const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find("Inspector.RigidBody.ContinuousCollision.Label");
		REQUIRE(label);
		CHECK(label->Text == "Continuous Collision");
	}

	TEST_CASE("Colors show their channels in the axis colors, and colors and texts that differ as mixed")
	{
		// Wide enough for the channels as fields.
		AuthoringEditor editor({ ImVec2(2400.0f, 1350.0f), 1.0f }, WithFeatureProject("EditorAuthoringMixedColors"));
		const nlohmann::json hud = editor.Run("entity.find", { { "name", "HUD" } })["entities"];
		const nlohmann::json sign = editor.Run("entity.find", { { "name", "Sign" } })["entities"];
		REQUIRE(hud.size() == 1);
		REQUIRE(sign.size() == 1);
		const auto text = [](std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key));
			return item->Text;
		};

		// One entity: its channels, behind R, G, B, A labels in the theme's axis colors (not ImGui's own markers).
		editor.Context().Select(*UUIDFromJson(hud[0]));
		editor.Frames(3);
		const UI::ThemeColors& colors = UI::GetThemeColors();
		CHECK(UI::ItemProbe::Find("Inspector.Text.Color.R")->Color == UI::ToColorU32(colors.AxisX));
		CHECK(UI::ItemProbe::Find("Inspector.Text.Color.G")->Color == UI::ToColorU32(colors.AxisY));
		CHECK(UI::ItemProbe::Find("Inspector.Text.Color.B")->Color == UI::ToColorU32(colors.AxisZ));
		CHECK(text("Inspector.Text.Color.R.Value") == "1");
		CHECK(text("Inspector.Text.Color.G.Value") == "0.9");
		CHECK(text("Inspector.Text.Color.B.Value") == "0.2");
		CHECK(text("Inspector.Text.Color.Swatch").empty());
		CHECK(text("Inspector.Text.Text") == "Strata Feature Test");

		// Both: the channels that differ, the swatch and the multi-line text say so; the alpha they share is shown.
		editor.Context().SetSelection({ *UUIDFromJson(hud[0]), *UUIDFromJson(sign[0]) });
		editor.Frames(3);
		CHECK(text("Inspector.Text.Color.R.Value") == "--");
		CHECK(text("Inspector.Text.Color.G.Value") == "--");
		CHECK(text("Inspector.Text.Color.B.Value") == "--");
		CHECK(text("Inspector.Text.Color.A.Value") == "1");
		CHECK(text("Inspector.Text.Color.Swatch") == "--");
		CHECK(text("Inspector.Text.Text") == "--");

		// A color picked in the swatch's picker goes to both, whole, in one undo step.
		const size_t position = editor.UndoPosition();
		REQUIRE(editor.Click("Inspector.Text.Color.Swatch"));
		editor.Frames(2);
		const UI::ItemProbe::Item green = *UI::ItemProbe::Find("Inspector.Text.Color.Picker.G.Value");
		editor.ClickWith(green.GetCenter(), ImGuiMod_Ctrl);
		editor.Harness.SetKey(ImGuiMod_Ctrl, true);
		editor.Harness.SetKey(ImGuiKey_A, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_A, false);
		editor.Harness.SetKey(ImGuiMod_Ctrl, false);
		editor.Frames(1);
		editor.Harness.TypeText("0.5");
		editor.Frames(1);
		editor.Press(ImGuiKey_Enter);
		CHECK(editor.UndoPosition() == position + 1);
		CHECK(editor.Get(*UUIDFromJson(hud[0])).GetComponent<TextComponent>().Color.g == doctest::Approx(0.5f));
		CHECK(editor.Get(*UUIDFromJson(sign[0])).GetComponent<TextComponent>().Color.g == doctest::Approx(0.5f));
		// Each keeps its own red.
		CHECK(editor.Get(*UUIDFromJson(sign[0])).GetComponent<TextComponent>().Color.r == doctest::Approx(0.2f));
	}

	TEST_CASE("In a narrow Inspector, labels that do not fit end in an ellipsis")
	{
		// The same scale in a window less than half as wide: the label column, which fits the longest label within half the
		// Inspector, cannot hold the longest labels.
		AuthoringEditor editor({ ImVec2(1100.0f, 1350.0f), 1.5625f }, WithFeatureProject("EditorAuthoringNarrow"));
		const nlohmann::json found = editor.Run("entity.find", { { "name", "Ball" } })["entities"];
		REQUIRE(found.size() == 1);
		editor.Context().Select(*UUIDFromJson(found[0]));
		editor.Frames(3);
		const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find("Inspector.RigidBody.ContinuousCollision.Label");
		REQUIRE(label);
		CHECK(label->Text.ends_with("\xE2\x80\xA6"));
		CHECK(label->Text.starts_with("Contin"));
		CHECK(ImGui::CalcTextSize(label->Text.c_str()).x <= label->Max.x - label->Min.x + 1.0f);
	}

	TEST_CASE("Paste Values onto three selected entities is one undo step")
	{
		AuthoringEditor editor;
		const UUID source = editor.Create("Source", { { "components", { { "PointLight", { { "Intensity", 9.0 }, { "Range", 3.0 }, { "Color", { 0.25, 0.5, 0.75 } } } } } } });
		std::vector<UUID> targets;
		for (int index = 0; index < 3; index++)
			targets.push_back(editor.Create(fmt::format("Target {}", index), { { "components", { { "PointLight", nlohmann::json::object() } } } }));

		editor.Context().Select(source);
		editor.Frames(2);
		REQUIRE(editor.Click("Inspector.PointLight.Menu"));
		REQUIRE(editor.Click("Inspector.PointLight.Menu.Copy"));
		REQUIRE(editor.Harness.GetClipboard().find(EditorActions::c_ComponentValuesFormat) != std::string::npos);

		editor.Context().SetSelection(targets);
		editor.Frames(2);
		const size_t position = editor.UndoPosition();
		REQUIRE(editor.Click("Inspector.PointLight.Menu"));
		REQUIRE(editor.Click("Inspector.PointLight.Menu.Paste"));
		CHECK(editor.UndoPosition() == position + 1);
		for (const UUID target : targets)
		{
			const PointLightComponent& light = editor.Get(target).GetComponent<PointLightComponent>();
			CHECK(light.Intensity == 9.0f);
			CHECK(light.Range == 3.0f);
			CHECK(light.Color == glm::vec3(0.25f, 0.5f, 0.75f));
		}

		// Reset restores the defaults of all three, again in one step; Remove takes the component off all three.
		REQUIRE(editor.Click("Inspector.PointLight.Menu"));
		REQUIRE(editor.Click("Inspector.PointLight.Menu.Reset"));
		CHECK(editor.UndoPosition() == position + 2);
		for (const UUID target : targets)
			CHECK(editor.Get(target).GetComponent<PointLightComponent>().Intensity == PointLightComponent().Intensity);
		REQUIRE(editor.Click("Inspector.PointLight.Remove"));
		CHECK(editor.UndoPosition() == position + 3);
		for (const UUID target : targets)
			CHECK_FALSE(editor.Get(target).HasComponent<PointLightComponent>());
	}

	TEST_CASE("Components without settable properties offer no Reset, Copy or Paste")
	{
		AuthoringEditor editor({}, WithFeatureProject("EditorAuthoringReadOnlyMenu"));
		const nlohmann::json found = editor.Run("entity.find", { { "name", "Crate" } })["entities"];
		REQUIRE(found.size() == 1);
		REQUIRE(editor.Get(*UUIDFromJson(found[0])).HasComponent<PrefabInstanceComponent>());
		editor.Context().Select(*UUIDFromJson(found[0]));
		editor.Frames(2);
		// The prefab link is the prefab bar's: its raw fields are not drawn as a component (no menu, no Remove, no fields).
		REQUIRE(UI::ItemProbe::Find("Inspector.Transform.Menu").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.Prefab.Asset").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PrefabInstance.Menu").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PrefabInstance.Remove").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PrefabInstance.Prefab").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PrefabInstance.PrefabEntityID").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PrefabInstance.PrefabVersion").has_value());

		// Copied values hold only what component.set accepts: the link's read-only values are nothing to paste.
		const ComponentInfo* prefab = ComponentRegistry::Find<PrefabInstanceComponent>();
		REQUIRE(prefab);
		const nlohmann::json values = editor.Run("component.get", { { "entity", found[0] }, { "component", "PrefabInstance" } })["values"];
		REQUIRE_FALSE(values.empty());
		// Hidden from the inspector, the hashes are still reported (and serialized).
		CHECK(values["PrefabVersion"].get<std::string>().size() == 16);
		CHECK(values["SyncedHash"].get<std::string>().size() == 16);
		EditorActions::CopyComponentValues(*prefab, values);
		CHECK_FALSE(EditorActions::ReadComponentValues(*prefab).has_value());
		// Others keep their settable values.
		const ComponentInfo* transform = ComponentRegistry::Find<TransformComponent>();
		REQUIRE(transform);
		EditorActions::CopyComponentValues(*transform, { { "Translation", { 1, 2, 3 } } });
		const std::optional<nlohmann::json> pasted = EditorActions::ReadComponentValues(*transform);
		REQUIRE(pasted);
		CHECK((*pasted)["Translation"] == nlohmann::json { 1, 2, 3 });
	}

	TEST_CASE("Editing the intensity of 30 selected lights is one undo step")
	{
		AuthoringEditor editor;
		std::vector<UUID> lights;
		for (int index = 0; index < 30; index++)
			lights.push_back(editor.Create(fmt::format("Light {}", index), { { "components", { { "PointLight", { { "Intensity", 1.0 + index } } } } } }));
		editor.Context().SetSelection(lights);
		editor.Frames(2);
		const size_t position = editor.UndoPosition();

		// A drag over the field: the values differ (mixed), and every light gets the dragged value.
		const ImVec2 field = editor.ProbeCenter("Inspector.PointLight.Intensity");
		editor.Drag(field, ImVec2(field.x + ImGui::GetFontSize() * 6.0f, field.y));
		CHECK(editor.UndoPosition() == position + 1);
		const float intensity = editor.Get(lights.front()).GetComponent<PointLightComponent>().Intensity;
		CHECK(intensity > 1.0f);
		for (const UUID light : lights)
			CHECK(editor.Get(light).GetComponent<PointLightComponent>().Intensity == intensity);
		CHECK(editor.Context().GetUndoStack().GetUndoName() == "Edit Point Light Intensity of 30 Entities");
		REQUIRE(editor.Context().Undo());
		for (size_t index = 0; index < lights.size(); index++)
			CHECK(editor.Get(lights[index]).GetComponent<PointLightComponent>().Intensity == 1.0f + static_cast<float>(index));
	}

	TEST_CASE("The header renames the entity and toggles several entities at once")
	{
		AuthoringEditor editor;
		const UUID first = editor.Create("First");
		const UUID second = editor.Create("Second");
		editor.Context().Select(first);
		editor.Frames(2);
		REQUIRE(editor.ReplaceText("Inspector.Name", "Header Name"));
		editor.Press(ImGuiKey_Enter);
		CHECK(editor.Get(first).GetName() == "Header Name");

		editor.Context().SetSelection({ first, second });
		editor.Frames(2);
		const size_t position = editor.UndoPosition();
		REQUIRE(editor.Click("Inspector.Active"));
		CHECK_FALSE(editor.Get(first).IsActive());
		CHECK_FALSE(editor.Get(second).IsActive());
		CHECK(editor.UndoPosition() == position + 1);
	}

	TEST_CASE("With nothing selected the Inspector shows the scene's settings and sky")
	{
		// Tall enough for every section open at once, the sky light's properties (three sources' worth) among them.
		ImGuiHarness::Specification display;
		display.DisplaySize = ImVec2(1600.0f, 1400.0f);
		AuthoringEditor editor(display);
		editor.Context().ClearSelection();
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Inspector.SceneSettings").has_value());
		// The sections start closed, their headers summing them up; the summaries follow the settings.
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.Scene.Gravity").has_value());
		CHECK(editor.ProbeText("Inspector.Physics") == "Gravity 9.81 m/s\xC2\xB2 \xC2\xB7 60 steps/s");
		CHECK(editor.ProbeText("Inspector.Sky") == "None");
		editor.Run("scene.setSettings", { { "gravity", { 1.0, 2.0, 2.0 } }, { "fixedTimestep", 0.02 } });
		editor.Frames(1);
		CHECK(editor.ProbeText("Inspector.Physics") == "Gravity 3 m/s\xC2\xB2 \xC2\xB7 50 steps/s");
		editor.Run("scene.setSettings", { { "gravity", { 1.0, 2.0, 3.0 } } });
		editor.Frames(1);

		REQUIRE(editor.Click("Inspector.Physics"));
		const size_t position = editor.UndoPosition();
		// The Y label resets gravity's Y to the default, through scene.setSettings: one step.
		REQUIRE(editor.Click("Inspector.Scene.Gravity.Y"));
		CHECK(editor.Context().GetActiveScene()->GetSettings().Gravity == glm::vec3(1.0f, SceneSettings().Gravity.y, 3.0f));
		CHECK(editor.UndoPosition() == position + 1);

		// Without a sky light: a button adds one, and its settings show here.
		REQUIRE(editor.Click("Inspector.Sky"));
		REQUIRE(editor.Click("Inspector.AddSky"));
		editor.Frames(1);
		CHECK(editor.ProbeText("Inspector.Sky") == "Procedural");
		CHECK(UI::ItemProbe::Find("Inspector.SkyLight.Intensity").has_value());

		// Without height fog: a button adds it, in one undo step, and goes away once the scene has fog.
		const size_t beforeFog = editor.UndoPosition();
		REQUIRE(editor.Click("Inspector.AddHeightFog"));
		editor.Frames(1);
		CHECK(editor.UndoPosition() == beforeFog + 1);
		const Entity fog = editor.Context().GetActiveScene()->FindEntityByName("Height Fog");
		REQUIRE(fog);
		CHECK(fog.HasComponent<HeightFogComponent>());
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.AddHeightFog").has_value());

		// With reflection probes, a button bakes them all (lighting.bakeProbes, through the runner: it takes frames); the probe's
		// own section bakes the selected ones.
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.BakeProbes").has_value());
		const std::string probe = editor.Run("entity.create", { { "name", "Probe" }, { "components", { { "ReflectionProbe", nlohmann::json::object() } } } })["id"]
			.get<std::string>();
		editor.Context().ClearSelection();
		editor.Frames(2);
		const auto lastCommand = [&]() -> const CommandJournalEntry*
		{
			const auto& entries = editor.Context().GetJournal().GetEntries();
			for (auto entry = entries.rbegin(); entry != entries.rend(); ++entry)
			{
				if (!entry->Event)
					return &*entry;
			}
			return nullptr;
		};
		REQUIRE(editor.Click("Inspector.BakeProbes"));
		editor.Frames(2);
		REQUIRE(lastCommand());
		CHECK(lastCommand()->Command == "lighting.bakeProbes");
		CHECK(lastCommand()->Source == CommandSource::UI);
		CHECK(lastCommand()->Parameters == nlohmann::json { { "untilSettled", true } });
		editor.Context().Select(*UUIDFromJson(probe));
		editor.Frames(2);
		// Bake: until settled; Bake once: a single bake.
		REQUIRE(editor.Click("Inspector.ReflectionProbe.Bake"));
		editor.Frames(2);
		REQUIRE(lastCommand());
		CHECK(lastCommand()->Command == "lighting.bakeProbes");
		CHECK(lastCommand()->Parameters["entities"] == nlohmann::json::array({ probe }));
		CHECK(lastCommand()->Parameters["untilSettled"] == true);
		REQUIRE(editor.Click("Inspector.ReflectionProbe.BakeOnce"));
		editor.Frames(2);
		REQUIRE(lastCommand());
		CHECK(lastCommand()->Command == "lighting.bakeProbes");
		CHECK(lastCommand()->Parameters == nlohmann::json { { "entities", nlohmann::json::array({ probe }) } });
		// A baked room without its light by place (a bake made before 0.11) says to bake it again; an open probe, a room never
		// baked and one baked since do not.
		const auto setProbe = [&](const nlohmann::json& values)
		{
			editor.Run("component.set", { { "entity", probe }, { "component", "ReflectionProbe" }, { "values", values } });
			editor.Frames(2);
			return UI::ItemProbe::Find("Inspector.ReflectionProbe.Stale").has_value();
		};
		const nlohmann::json texture = UUIDToJson(BuiltinAssets::BlockoutGridTexture);
		CHECK_FALSE(setProbe({ { "Room", true } }));
		CHECK(setProbe({ { "Capture", texture } }));
		CHECK(editor.ProbeText("Inspector.ReflectionProbe.Stale") == "Baked before 0.11: bake again");
		CHECK_FALSE(setProbe({ { "RoomLight", texture } }));
		CHECK_FALSE(setProbe({ { "RoomLight", nullptr }, { "Room", false } }));
		// Fit to Room (lighting.fitProbe: here no room surrounds it, so it fails, changes nothing and bakes nothing).
		const size_t beforeFit = editor.UndoPosition();
		REQUIRE(editor.Click("Inspector.ReflectionProbe.Fit"));
		editor.Frames(2);
		REQUIRE(lastCommand());
		CHECK(lastCommand()->Command == "lighting.fitProbe");
		CHECK(lastCommand()->Source == CommandSource::UI);
		CHECK(lastCommand()->Parameters["entity"] == probe);
		CHECK(editor.UndoPosition() == beforeFit);
		editor.Context().ClearSelection();
		editor.Frames(2);

		// The atmosphere reads as such.
		const Entity skyEntity = editor.Context().GetActiveScene()->FindEntityByName("Sky");
		REQUIRE(skyEntity);
		editor.Run("component.set", { { "entity", UUIDToJson(skyEntity.GetUUID()) }, { "component", "SkyLight" }, { "values", { { "Source", "Atmosphere" } } } });
		editor.Context().ClearSelection();
		editor.Frames(2);
		CHECK(editor.ProbeText("Inspector.Sky") == "Atmosphere");

		REQUIRE(editor.Click("Inspector.SelectSky"));
		REQUIRE(editor.Context().GetPrimarySelection());
		CHECK(editor.Context().GetPrimarySelection().HasComponent<SkyLightComponent>());
	}

	TEST_CASE("The Sky section's preset buttons run lighting.applySkyPreset as the person's, one undo step each")
	{
		ImGuiHarness::Specification display;
		display.DisplaySize = ImVec2(1600.0f, 1400.0f);
		AuthoringEditor editor(display);
		editor.Context().ClearSelection();
		editor.Frames(2);
		REQUIRE(editor.ProbeText("Inspector.Sky") == "None");
		const auto lastCommand = [&]() -> const CommandJournalEntry*
		{
			const auto& entries = editor.Context().GetJournal().GetEntries();
			for (auto entry = entries.rbegin(); entry != entries.rend(); ++entry)
			{
				if (!entry->Event)
					return &*entry;
			}
			return nullptr;
		};

		// Without a sky the buttons show too: the command makes the sky (and the sun) the scene lacks.
		REQUIRE(editor.Click("Inspector.Sky"));
		size_t position = editor.UndoPosition();
		REQUIRE(editor.Click("Inspector.SkyPreset.Clear"));
		editor.Frames(1);
		REQUIRE(lastCommand());
		CHECK(lastCommand()->Command == "lighting.applySkyPreset");
		CHECK(lastCommand()->Source == CommandSource::UI);
		CHECK(lastCommand()->Parameters == nlohmann::json { { "preset", "Clear" } });
		CHECK(editor.UndoPosition() == position + 1);
		const Entity sky = editor.Context().GetActiveScene()->FindEntityByName("Sky");
		REQUIRE(sky);
		REQUIRE(sky.HasComponent<SkyLightComponent>());
		CHECK(sky.GetComponent<SkyLightComponent>().Source == SkyLightSource::Atmosphere);
		CHECK(editor.ProbeText("Inspector.Sky") == "Atmosphere");

		// With a sky each button names it, and each preset is one step.
		struct Expected
		{
			const char* Button;
			const char* Preset;
			SkyLightSource Source;
		};
		constexpr Expected c_Buttons[] = {
			{ "Inspector.SkyPreset.Hazy", "Hazy", SkyLightSource::Atmosphere },
			{ "Inspector.SkyPreset.Overcast", "Overcast", SkyLightSource::Procedural },
			{ "Inspector.SkyPreset.GoldenHour", "GoldenHour", SkyLightSource::Atmosphere },
			{ "Inspector.SkyPreset.Clear", "Clear", SkyLightSource::Atmosphere }
		};
		for (const Expected& button : c_Buttons)
		{
			CAPTURE(button.Preset);
			position = editor.UndoPosition();
			REQUIRE(editor.Click(button.Button));
			editor.Frames(1);
			REQUIRE(lastCommand());
			CHECK(lastCommand()->Command == "lighting.applySkyPreset");
			CHECK(lastCommand()->Source == CommandSource::UI);
			CHECK(lastCommand()->Parameters["preset"] == button.Preset);
			CHECK(lastCommand()->Parameters["sky"] == UUIDToJson(sky.GetUUID()));
			CHECK(editor.UndoPosition() == position + 1);
			CHECK(sky.GetComponent<SkyLightComponent>().Source == button.Source);
		}
	}

	TEST_CASE("Extract Sun shows for map skies, makes the map's sun the scene's light, then turns the map's Remove Sun on")
	{
		// The feature scene's first sky ("Environment") is Sky.hdr, whose sun the feature project's .meta already removes.
		AuthoringEditor editor({}, WithFeatureProject("EditorAuthoringExtractSun"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle map = assets->FindAssetByPath("Textures/Sky.hdr");
		REQUIRE(map.IsValid());
		editor.Run("asset.setImportSettings", { { "asset", UUIDToJson(map) }, { "settings", { { "RemoveSun", false } } } });
		REQUIRE(assets->GetImportSettings(map)["RemoveSun"] == false);
		const Ref<Scene> scene = editor.Context().GetEditScene();
		const Entity sun = scene->GetEntityByUUID(*UUIDFromJson("F7E0000000000003"));
		REQUIRE(sun);
		editor.Context().ClearSelection();
		editor.Frames(2);
		if (!UI::ItemProbe::Find("Inspector.ExtractSun").has_value())
			REQUIRE(editor.Click("Inspector.Sky"));
		editor.Frames(1);

		const size_t steps = editor.UndoPosition();
		const float intensity = sun.GetComponent<DirectionalLightComponent>().Intensity;
		REQUIRE(editor.Click("Inspector.ExtractSun"));
		REQUIRE(editor.FramesUntil([&]() { return assets->GetImportSettings(map)["RemoveSun"] == true && assets->GetImportInfo(map).Imported; },
			std::chrono::seconds(30)));
		// The light took the map's sun (Sky.hdr's 900-nit texel times its solid angle and the sky's Intensity of 0.7), one step.
		CHECK(sun.GetComponent<DirectionalLightComponent>().Intensity == doctest::Approx(80.3f).epsilon(0.02));
		// Both of the button's commands are one step: undone together, redone together.
		CHECK(editor.UndoPosition() == steps + 1);
		CHECK(editor.Context().GetUndoStack().GetUndoName() == "Extract Sun");
		REQUIRE(editor.Context().Undo());
		CHECK(assets->GetImportSettings(map)["RemoveSun"] == false);
		CHECK(sun.GetComponent<DirectionalLightComponent>().Intensity == intensity);
		REQUIRE(editor.Context().Redo());
		CHECK(assets->GetImportSettings(map)["RemoveSun"] == true);
		CHECK(sun.GetComponent<DirectionalLightComponent>().Intensity == doctest::Approx(80.3f).epsilon(0.02));
		REQUIRE(editor.FramesUntil([&]() { return !assets->IsImportPending(map) && editor.Layer->GetCommandRunner().GetPendingCount() == 0; }, std::chrono::seconds(30)));
		std::vector<std::string> commands;
		for (const CommandJournalEntry& entry : editor.Context().GetJournal().GetEntries())
		{
			if (!entry.Event && entry.Source == CommandSource::UI)
				commands.push_back(entry.Command);
		}
		REQUIRE(commands.size() >= 2);
		CHECK(commands[commands.size() - 2] == "lighting.extractSun");
		CHECK(commands.back() == "asset.setImportSettings");

		// Other skies have no button: their sun follows the light.
		editor.Run("component.set", { { "entity", "F7E0000000000007" }, { "component", "SkyLight" }, { "values", { { "Source", "Procedural" } } } });
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.ExtractSun").has_value());
	}

	TEST_CASE("Extract Sun joins only the steps its own commands recorded, and its undo gives up only the map when the map changed since")
	{
		AuthoringEditor editor({}, WithFeatureProject("EditorAuthoringExtractSunSteps"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle map = assets->FindAssetByPath("Textures/Sky.hdr");
		REQUIRE(map.IsValid());
		const Entity sun = editor.Context().GetEditScene()->GetEntityByUUID(*UUIDFromJson("F7E0000000000003"));
		REQUIRE(sun);
		const UndoStack& history = editor.Context().GetUndoStack();
		auto setRemoveSun = [&](bool remove) { editor.RunToCompletion("asset.setImportSettings", { { "asset", UUIDToJson(map) }, { "settings", { { "RemoveSun", remove } } } }); };
		auto setIntensity = [&](float intensity)
		{
			editor.Run("component.set", { { "entity", "F7E0000000000003" }, { "component", "DirectionalLight" }, { "values", { { "Intensity", intensity } } } });
		};
		auto intensity = [&]() { return sun.GetComponent<DirectionalLightComponent>().Intensity; };
		auto pressButton = [&]()
		{
			editor.Context().ClearSelection();
			editor.Frames(2);
			if (!UI::ItemProbe::Find("Inspector.ExtractSun").has_value())
				REQUIRE(editor.Click("Inspector.Sky"));
			editor.Frames(1);
			REQUIRE(editor.Click("Inspector.ExtractSun"));
			REQUIRE(editor.FramesUntil([&]() { return !assets->IsImportPending(map) && editor.Layer->GetCommandRunner().GetPendingCount() == 0; }, std::chrono::seconds(30)));
			CHECK(assets->GetImportSettings(map)["RemoveSun"] == true);
		};

		// The light is the map's sun already (an agent ran the first command alone): the person's step before is not the button's.
		setRemoveSun(false);
		editor.RunToCompletion("lighting.extractSun");
		const std::string lightStep = history.GetUndoName();
		const float extracted = intensity();
		editor.Run("entity.rename", { { "entity", "F7E0000000000003" }, { "name", "My Sun" } });
		size_t steps = editor.UndoPosition();
		pressButton();
		CHECK(editor.UndoPosition() == steps + 1);
		CHECK(history.GetUndoName() == "Set Remove Sun of 'Sky.hdr'");
		REQUIRE(editor.Context().Undo());
		CHECK(assets->GetImportSettings(map)["RemoveSun"] == false);
		CHECK(sun.GetName() == "My Sun");

		// The map's sun is gone already: the light's step is its own.
		setRemoveSun(true);
		setIntensity(5.0f);
		steps = editor.UndoPosition();
		pressButton();
		CHECK(editor.UndoPosition() == steps + 1);
		CHECK(history.GetUndoName() == lightStep);

		// The map's settings changed since the button: the undo gives up that part, and the next one takes the light back.
		setRemoveSun(false);
		setIntensity(5.0f);
		pressButton();
		REQUIRE(history.GetUndoName() == "Extract Sun");
		steps = editor.UndoPosition();
		const std::filesystem::path meta = assets->GetAssetDirectory() / "Textures" / "Sky.hdr.meta";
		const std::optional<std::string> text = FileSystem::ReadText(meta);
		REQUIRE(text);
		std::optional<nlohmann::json> document = JsonUtils::Parse(*text);
		REQUIRE(document);
		(*document)["ImportSettings"]["RemoveSun"] = true;
		(*document)["ImportSettings"]["MaxSize"] = 16;
		REQUIRE(FileSystem::WriteText(meta, JsonUtils::Dump(*document, 1, '\t')));
		std::string error;
		CHECK_FALSE(editor.Context().Undo(&error));
		CHECK_MESSAGE(error.find("That part left the step") != std::string::npos, error);
		CHECK(editor.UndoPosition() == steps);
		CHECK(intensity() == extracted);
		REQUIRE(editor.Context().Undo());
		CHECK(intensity() == 5.0f);
		CHECK(editor.UndoPosition() == steps - 1);
		REQUIRE(editor.FramesUntil([&]() { return !assets->IsImportPending(map); }, std::chrono::seconds(30)));
	}

	TEST_CASE("Make Area Light in a row's menu and in the Mesh Renderer's runs lighting.makeAreaLight as the person's, never while playing")
	{
		// The feature scene's light panel: an emissive mesh tagged Light Surface, without a light of its own yet.
		AuthoringEditor editor({}, WithFeatureProject("EditorAuthoringMakeAreaLight"));
		const UUID panelId = *UUIDFromJson("F7E0000000000092");
		REQUIRE(editor.Get(panelId));
		const auto lightUnder = [&]() -> Entity
		{
			for (const Entity child : editor.Get(panelId).GetChildren())
			{
				if (child.HasComponent<RectLightComponent>())
					return child;
			}
			return {};
		};
		REQUIRE_FALSE(lightUnder());
		const auto lastCommand = [&]() -> const CommandJournalEntry*
		{
			const auto& entries = editor.Context().GetJournal().GetEntries();
			for (auto entry = entries.rbegin(); entry != entries.rend(); ++entry)
			{
				if (!entry->Event)
					return &*entry;
			}
			return nullptr;
		};
		// The command waits for the panel's material; then one undo step, the light under the panel, the panel still tagged.
		const auto made = [&](size_t position)
		{
			REQUIRE(editor.FramesUntil([&]()
			{
				return lastCommand() && lastCommand()->Command == "lighting.makeAreaLight" && lastCommand()->Status != CommandStatus::Pending;
			}, std::chrono::seconds(30)));
			CHECK(lastCommand()->Status == CommandStatus::Succeeded);
			CHECK(lastCommand()->Source == CommandSource::UI);
			CHECK(lastCommand()->Parameters == nlohmann::json { { "entity", UUIDToJson(panelId) } });
			CHECK(lightUnder());
			CHECK(editor.Get(panelId).HasComponent<LightSurfaceComponent>());
			CHECK(editor.UndoPosition() == position + 1);
		};
		// Selected first, so the hierarchy reveals the row (the feature scene's list is longer than the panel).
		const auto openRowMenu = [&](UUID id)
		{
			editor.Context().Select(id);
			editor.Frames(3);
			editor.Pause();
			editor.Harness.MoveMouse(AuthoringEditor::Center(editor.Row(id)));
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
			editor.Frames(2);
			REQUIRE(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId));
		};
		editor.Frames(2);

		// The row's menu.
		openRowMenu(panelId);
		std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find("Hierarchy.MakeAreaLight");
		REQUIRE(item);
		CHECK(item->Enabled);
		size_t position = editor.UndoPosition();
		REQUIRE(editor.Click("Hierarchy.MakeAreaLight"));
		made(position);
		editor.Run("edit.undo");
		editor.Frames(2);
		REQUIRE_FALSE(lightUnder());

		// The Mesh Renderer's menu in the Inspector.
		editor.Context().Select(panelId);
		editor.Frames(2);
		REQUIRE(editor.Click("Inspector.MeshRenderer.Menu"));
		item = UI::ItemProbe::Find("Inspector.MeshRenderer.Menu.MakeAreaLight");
		REQUIRE(item);
		CHECK(item->Enabled);
		position = editor.UndoPosition();
		REQUIRE(editor.Click("Inspector.MeshRenderer.Menu.MakeAreaLight"));
		made(position);
		editor.Run("edit.undo");
		editor.Frames(2);

		// Without a Mesh Renderer the row offers it disabled, and while playing neither menu offers it.
		const UUID plain = *UUIDFromJson(editor.Run("entity.create", { { "name", "Plain" } })["id"]);
		editor.Frames(2);
		openRowMenu(plain);
		item = UI::ItemProbe::Find("Hierarchy.MakeAreaLight");
		REQUIRE(item);
		CHECK_FALSE(item->Enabled);
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(2);
		editor.Run("play.start");
		editor.Frames(2);
		openRowMenu(panelId);
		item = UI::ItemProbe::Find("Hierarchy.MakeAreaLight");
		REQUIRE(item);
		CHECK_FALSE(item->Enabled);
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(2);
		editor.Context().Select(panelId);
		editor.Frames(2);
		REQUIRE(editor.Click("Inspector.MeshRenderer.Menu"));
		item = UI::ItemProbe::Find("Inspector.MeshRenderer.Menu.MakeAreaLight");
		REQUIRE(item);
		CHECK_FALSE(item->Enabled);
		editor.Run("play.stop");
		editor.Frames(2);
	}

	TEST_CASE("The scene's settings set the physics world's capacities, one undo step each, within their limits")
	{
		AuthoringEditor editor;
		editor.Context().ClearSelection();
		editor.Frames(2);
		REQUIRE(editor.Click("Inspector.Physics"));
		const auto capacity = [&]() { return editor.Context().GetActiveScene()->GetSettings().PhysicsCapacity; };
		REQUIRE(capacity() == PhysicsCapacitySettings());
		CHECK(editor.ProbeText("Inspector.Scene.MaxBodies.Label") == "Max Bodies");
		CHECK(editor.ProbeText("Inspector.Scene.MaxContactConstraints.Label") == "Max Contacts");
		// box3d has no buffer of body pairs: 0.4.0's Max Body Pairs row is gone.
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.Scene.MaxBodyPairs").has_value());
		// 0, sized automatically when play starts, reads as such rather than as no room at all.
		CHECK(editor.ProbeText("Inspector.Scene.MaxBodies") == "Auto");
		CHECK(editor.ProbeText("Inspector.Scene.MaxContactConstraints") == "Auto");
		CHECK(editor.ProbeText("Inspector.Scene.MaxFixedStepsPerFrame") == std::to_string(SceneSettings().MaxFixedStepsPerFrame));

		// A number typed over "Auto" is set.
		const size_t position = editor.UndoPosition();
		editor.TypeNumber("Inspector.Scene.MaxBodies", "50000");
		CHECK(capacity().MaxBodies == 50'000u);
		editor.Frames(1);
		CHECK(editor.ProbeText("Inspector.Scene.MaxBodies") == "50000");
		CHECK(capacity().MaxContactConstraints == 0u);
		CHECK(editor.UndoPosition() == position + 1);
		editor.TypeNumber("Inspector.Scene.MaxContactConstraints", "4096");
		CHECK(capacity().MaxContactConstraints == 4096u);
		CHECK(capacity().MaxBodies == 50'000u);
		CHECK(editor.UndoPosition() == position + 2);
		// More than a world may reserve is the limit (scene.setSettings refuses more).
		editor.TypeNumber("Inspector.Scene.MaxContactConstraints", "999999999");
		CHECK(capacity().MaxContactConstraints == PhysicsCapacitySettings::c_MaxContactConstraintsLimit);
		CHECK(editor.UndoPosition() == position + 3);

		editor.Run("edit.undo");
		editor.Run("edit.undo");
		editor.Frames(1);
		CHECK(capacity().MaxBodies == 50'000u);
		CHECK(capacity().MaxContactConstraints == 0u);
		editor.Frames(1);
		CHECK(editor.ProbeText("Inspector.Scene.MaxContactConstraints") == "Auto");
	}

	TEST_CASE("The scene's streaming section sets how many entities sub-scenes create and destroy per frame, one undo step each")
	{
		AuthoringEditor editor;
		editor.Context().ClearSelection();
		editor.Frames(2);
		const auto setting = [&]() { return editor.Context().GetActiveScene()->GetSettings().MaxEntitiesInstantiatedPerFrame; };
		const auto destroyed = [&]() { return editor.Context().GetActiveScene()->GetSettings().MaxEntitiesDestroyedPerFrame; };
		REQUIRE(setting() == 5000u);
		REQUIRE(destroyed() == 5000u);
		// Closed, the header sums it up: created / destroyed.
		CHECK(editor.ProbeText("Inspector.Streaming") == "5000 / 5000 entities per frame");
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.Scene.MaxEntitiesInstantiatedPerFrame").has_value());

		REQUIRE(editor.Click("Inspector.Streaming"));
		CHECK(editor.ProbeText("Inspector.Scene.MaxEntitiesInstantiatedPerFrame.Label") == "Entities per Frame");
		CHECK(editor.ProbeText("Inspector.Scene.MaxEntitiesInstantiatedPerFrame") == "5000");
		CHECK(editor.ProbeText("Inspector.Scene.MaxEntitiesDestroyedPerFrame.Label") == "Destroyed per Frame");
		CHECK(editor.ProbeText("Inspector.Scene.MaxEntitiesDestroyedPerFrame") == "5000");
		const size_t position = editor.UndoPosition();
		editor.TypeNumber("Inspector.Scene.MaxEntitiesInstantiatedPerFrame", "800");
		CHECK(setting() == 800u);
		CHECK(editor.UndoPosition() == position + 1);
		editor.TypeNumber("Inspector.Scene.MaxEntitiesDestroyedPerFrame", "1200");
		CHECK(destroyed() == 1200u);
		CHECK(editor.UndoPosition() == position + 2);
		editor.Frames(1);
		CHECK(editor.ProbeText("Inspector.Streaming") == "800 / 1200 entities per frame");
		// Beyond the limit is the limit (scene.setSettings refuses more); the other settings stay.
		editor.TypeNumber("Inspector.Scene.MaxEntitiesInstantiatedPerFrame", "99999999");
		CHECK(setting() == SceneSettings::c_MaxEntitiesInstantiatedLimit);
		CHECK(destroyed() == 1200u);
		CHECK(editor.Context().GetActiveScene()->GetSettings().MaxFixedStepsPerFrame == SceneSettings().MaxFixedStepsPerFrame);

		editor.Run("edit.undo");
		editor.Run("edit.undo");
		editor.Run("edit.undo");
		CHECK(setting() == 5000u);
		CHECK(destroyed() == 5000u);
		nlohmann::json settings = editor.Run("scene.setSettings", { { "maxEntitiesInstantiatedPerFrame", 2500 } });
		CHECK(settings["settings"]["maxEntitiesInstantiatedPerFrame"] == 2500);
		settings = editor.Run("scene.setSettings", { { "maxEntitiesDestroyedPerFrame", 700 } });
		CHECK(settings["settings"]["maxEntitiesDestroyedPerFrame"] == 700);
		CHECK(editor.Layer->GetCommands().Execute(editor.Context(), "scene.setSettings", { { "maxEntitiesInstantiatedPerFrame", 0 } }).ErrorKind
			== EditorCommandError::InvalidParameters);
		CHECK(editor.Layer->GetCommands().Execute(editor.Context(), "scene.setSettings", { { "maxEntitiesDestroyedPerFrame", 0 } }).ErrorKind
			== EditorCommandError::InvalidParameters);
		CHECK(setting() == 2500u);
		CHECK(destroyed() == 700u);
	}

	TEST_CASE("The asset picker searches the assets of the property's type and picks with Enter")
	{
		AuthoringEditor editor;
		const UUID id = editor.Create("Shape", { { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
		editor.Context().Select(id);
		editor.Frames(2);
		REQUIRE(editor.Click("Inspector.MeshRenderer.Mesh"));
		editor.Frames(1);
		editor.Harness.TypeText("sphere");
		editor.Frames(2);
		editor.Press(ImGuiKey_Enter);
		CHECK(editor.Get(id).GetComponent<MeshRendererComponent>().Mesh == BuiltinAssets::SphereMesh);
	}

	TEST_CASE("The entity picker lists the scene's entities and picks one")
	{
		ImGuiHarness harness;
		Scene scene("Picker");
		scene.CreateEntity("Alpha");
		const UUID beta = scene.CreateEntity("Beta Target").GetUUID();
		PropertyInfo property;
		property.Name = "Target";
		property.DisplayName = "Target";
		property.Type = PropertyType::Entity;
		PropertyValue value = UUID::Null();
		PropertyEditResult last;
		PropertyWidgetOptions options;
		options.ProbeKey = "Test.EntityPicker";
		const auto draw = [&]()
		{
			ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
			ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 30.0f, ImGui::GetFontSize() * 30.0f));
			ImGui::Begin("Picker");
			const PropertyEditResult result = DrawPropertyWidget(property, value, scene, options);
			if (result.Changed)
				last = result;
			ImGui::End();
		};
		harness.Frame(draw);
		harness.Frame(draw);
		const std::optional<UI::ItemProbe::Item> button = UI::ItemProbe::Find("Test.EntityPicker");
		REQUIRE(button);
		harness.MoveMouse(button->GetCenter());
		harness.Frame(draw);
		harness.SetMouseButton(ImGuiMouseButton_Left, true);
		harness.Frame(draw);
		harness.SetMouseButton(ImGuiMouseButton_Left, false);
		harness.Frame(draw);
		harness.Frame(draw);
		harness.TypeText("beta");
		harness.Frame(draw);
		harness.Frame(draw);
		harness.SetKey(ImGuiKey_Enter, true);
		harness.Frame(draw);
		harness.SetKey(ImGuiKey_Enter, false);
		harness.Frame(draw);
		CHECK(std::get<UUID>(value) == beta);
		CHECK(last.Changed);
		CHECK(last.Finished);
	}

	TEST_CASE("A mask of collision layers is chosen by the project's layer names, Everything or Nothing")
	{
		ImGuiHarness harness;
		Scene scene("Mask");
		scene.GetPhysicsLayers().Names[2] = "Ground";
		scene.GetPhysicsLayers().Names[5] = "Water";
		PropertyInfo property;
		property.Name = "LayerMask";
		property.Type = PropertyType::UInt;
		property.Flags = PropertyFlags::PhysicsLayerMask;
		PropertyValue value = PhysicsLayerSettings::c_AllLayersMask;
		PropertyWidgetOptions options;
		options.ProbeKey = "Test.Mask";
		int changes = 0;
		const auto draw = [&]()
		{
			ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
			ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 20.0f, ImGui::GetFontSize() * 20.0f));
			ImGui::Begin("Mask");
			if (DrawPropertyWidget(property, value, scene, options).Changed)
				changes++;
			ImGui::End();
		};
		const auto click = [&](std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item, key);
			harness.MoveMouse(item->GetCenter());
			harness.Frame(draw);
			harness.SetMouseButton(ImGuiMouseButton_Left, true);
			harness.Frame(draw);
			harness.SetMouseButton(ImGuiMouseButton_Left, false);
			harness.Frame(draw);
			harness.Frame(draw);
		};
		const auto text = [](std::string_view key) { const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key); return item ? item->Text : std::string(); };
		harness.Frame(draw);
		harness.Frame(draw);
		CHECK(text("Test.Mask") == "Everything");

		// The list offers the default layer and the named ones, checked as the mask has them.
		click("Test.Mask");
		CHECK(text("Test.Mask.2") == "Ground");
		CHECK(text("Test.Mask.5") == "Water");
		CHECK(text("Test.Mask.0") == "Layer 0");
		CHECK_FALSE(UI::ItemProbe::Find("Test.Mask.3").has_value());
		CHECK(text("Test.Mask.Hint") == "Name more layers in Project Settings > Collision Layers");

		// Nothing, then two layers toggled on, the list staying open between them.
		click("Test.Mask.Nothing");
		CHECK(std::get<uint32_t>(value) == 0u);
		CHECK(text("Test.Mask") == "Nothing");
		click("Test.Mask");
		click("Test.Mask.2");
		CHECK(std::get<uint32_t>(value) == (1u << 2));
		CHECK(UI::ItemProbe::Find("Test.Mask.5").has_value());
		click("Test.Mask.5");
		CHECK(std::get<uint32_t>(value) == ((1u << 2) | (1u << 5)));
		harness.SetKey(ImGuiKey_Escape, true);
		harness.Frame(draw);
		harness.SetKey(ImGuiKey_Escape, false);
		harness.Frame(draw);
		CHECK(text("Test.Mask") == "Ground, Water");

		// A layer without a name the mask holds is offered too; more than two are counted.
		value = (1u << 2) | (1u << 5) | (1u << 9);
		harness.Frame(draw);
		CHECK(text("Test.Mask") == "3 layers");
		click("Test.Mask");
		CHECK(text("Test.Mask.9") == "Layer 9");
		click("Test.Mask.9");
		CHECK(std::get<uint32_t>(value) == ((1u << 2) | (1u << 5)));
		click("Test.Mask.Everything");
		CHECK(std::get<uint32_t>(value) == PhysicsLayerSettings::c_AllLayersMask);
		CHECK(changes == 5);
	}

	TEST_CASE("A zero that is negative shows as 0")
	{
		ImGuiHarness harness;
		Scene scene("Zero");
		PropertyInfo property;
		property.Name = "Value";
		property.Type = PropertyType::Float;
		PropertyValue value = -0.0f;
		PropertyWidgetOptions options;
		options.ProbeKey = "Test.Zero";
		const auto draw = [&]()
		{
			ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
			ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 20.0f, ImGui::GetFontSize() * 10.0f));
			ImGui::Begin("Zero");
			DrawPropertyWidget(property, value, scene, options);
			ImGui::End();
		};
		harness.Frame(draw);
		harness.Frame(draw);
		const std::optional<UI::ItemProbe::Item> field = UI::ItemProbe::Find("Test.Zero");
		REQUIRE(field);
		// The field's text, as a click (Ctrl+click too) shows it for typing, copied to the harness's clipboard.
		const auto press = [&](ImGuiKey key, bool down)
		{
			harness.SetKey(key, down);
			harness.Frame(draw);
		};
		harness.MoveMouse(field->GetCenter());
		harness.Frame(draw);
		press(ImGuiMod_Ctrl, true);
		harness.SetMouseButton(ImGuiMouseButton_Left, true);
		harness.Frame(draw);
		harness.SetMouseButton(ImGuiMouseButton_Left, false);
		harness.Frame(draw);
		// The click types into the field, which takes the keyboard in the frames after it.
		harness.Frame(draw);
		harness.Frame(draw);
		press(ImGuiKey_A, true);
		press(ImGuiKey_A, false);
		press(ImGuiKey_C, true);
		press(ImGuiKey_C, false);
		press(ImGuiMod_Ctrl, false);
		CHECK(harness.GetClipboard() == "0");
		// The field stays in the probe while it is typed in.
		CHECK(UI::ItemProbe::Find("Test.Zero").has_value());
		// Showing it changed nothing.
		press(ImGuiKey_Escape, true);
		press(ImGuiKey_Escape, false);
		CHECK(std::signbit(std::get<float>(value)));
	}
}

TEST_SUITE("Editor.UI.AssetInspector")
{
	TEST_CASE("The material editor warns under a slot whose texture is imported for another use, and its button imports it right")
	{
		AuthoringEditor editor({ ImVec2(1600.0f, 1400.0f), 1.0f }, WithFeatureProject("EditorAuthoringTextureUsage"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle material = assets->FindAssetByPath("Materials/Feature.stmat");
		const AssetHandle checker = assets->FindAssetByPath("Textures/Checker.png");
		REQUIRE(material.IsValid());
		REQUIRE(checker.IsValid());
		// A color texture as the normal map.
		const nlohmann::json set = editor.Run("material.set", { { "material", UUIDToJson(material) }, { "properties", { { "NormalMap", UUIDToJson(checker) } } } });
		REQUIRE(set["warnings"].size() == 1);
		REQUIRE(editor.Context().SetInspectedAsset(material));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Material.NormalMap.Fix").has_value(); }));
		editor.Frames(1);
		const std::optional<UI::ItemProbe::Item> warning = UI::ItemProbe::Find("AssetInspector.Material.NormalMap.Warning");
		REQUIRE(warning.has_value());
		CHECK(warning->Text == "Checker is imported as Color: its normals will be wrong");
		CHECK(UI::ItemProbe::Find("AssetInspector.Material.NormalMap.Fix")->Enabled);
		// No other slot warns.
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Material.BaseColorMap.Warning").has_value());

		REQUIRE(editor.Click("AssetInspector.Material.NormalMap.Fix"));
		REQUIRE(editor.FramesUntil([&]() { return !assets->IsImportPending(checker) && assets->GetImportSettings(checker)["Usage"] == "NormalMap"; }));
		UI::ItemProbe::Clear();
		editor.Frames(3);
		CHECK(UI::ItemProbe::Find("AssetInspector.Material.NormalMap").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Material.NormalMap.Warning").has_value());
	}

	TEST_CASE("The material editor flags a grayscale map in several slots, and its button keeps it only where its name says")
	{
		AuthoringEditor editor({ ImVec2(1600.0f, 1600.0f), 1.0f }, WithFeatureProject("EditorAuthoringGrayscaleMaps"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		// A texture library's roughness map, dropped into Roughness Map and Metallic Map: both maps took their factors to 1.
		REQUIRE(FileSystem::WriteBytes(assets->GetAssetDirectory() / "Textures" / "Concrete_rough_1k.png",
			Tests::EncodePNG(4, 4, 1, std::vector<uint8_t>(16, 120))));
		assets->Scan();
		const nlohmann::json created = editor.Run("material.create", { { "path", "Materials/Concrete.stmat" }, { "properties", {
			{ "RoughnessMap", "Textures/Concrete_rough_1k.png" }, { "MetallicMap", "Textures/Concrete_rough_1k.png" } } } });
		REQUIRE(created["warnings"].size() == 1);
		const AssetHandle material = *UUIDFromJson(created["asset"]);
		REQUIRE(editor.Context().SetInspectedAsset(material));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Material.MetallicMap.Fix").has_value(); }));
		editor.Frames(1);
		const std::optional<UI::ItemProbe::Item> warning = UI::ItemProbe::Find("AssetInspector.Material.MetallicMap.Warning");
		REQUIRE(warning.has_value());
		CHECK(warning->Text == "Concrete_rough_1k is one grayscale map in Roughness Map and Metallic Map, so its bright areas look like metal. Keep it "
			"only in Roughness Map (Metallic goes back to 0)");
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Material.RoughnessMap.Warning").has_value());
		// Above the properties, a line says where the warning is: at 150% the maps are far below.
		const std::optional<UI::ItemProbe::Item> summary = UI::ItemProbe::Find("AssetInspector.Material.Warnings");
		REQUIRE(summary.has_value());
		CHECK(summary->Text == "1 warning below, under Metallic Map");
		// The channel rows read the maps: none without one.
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Material.RoughnessChannel.Inactive").has_value());

		// The button clears the map and puts Metallic back to 0: the surface is no metal, as before the drop.
		REQUIRE(editor.Click("AssetInspector.Material.MetallicMap.Fix"));
		REQUIRE(editor.FramesUntil([&]()
		{
			const Ref<Material> loaded = AssetManager::GetAsset<Material>(material);
			return loaded && !loaded->GetProperties().MetallicMap.IsValid();
		}));
		const MaterialProperties fixed = AssetManager::GetAsset<Material>(material)->GetProperties();
		CHECK(fixed.RoughnessMap == assets->FindAssetByPath("Textures/Concrete_rough_1k.png"));
		CHECK(fixed.Metallic == 0.0f);
		CHECK(fixed.Roughness == 1.0f);
		UI::ItemProbe::Clear();
		editor.Frames(3);
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Material.MetallicMap.Warning").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Material.Warnings").has_value());
		CHECK(UI::ItemProbe::Find("AssetInspector.Material.MetallicChannel.Inactive").has_value());
	}

	TEST_CASE("The material editor flags a version 1 material's grayscale packed map once the texture it never loaded before loads")
	{
		AuthoringEditor editor({ ImVec2(1600.0f, 1600.0f), 1.0f }, WithFeatureProject("EditorAuthoringGrayscaleVersion1"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		REQUIRE(FileSystem::WriteBytes(assets->GetAssetDirectory() / "Textures" / "Slate_rough_1k.png", Tests::EncodePNG(4, 4, 1, std::vector<uint8_t>(16, 90))));
		assets->Scan();
		const AssetHandle texture = assets->FindAssetByPath("Textures/Slate_rough_1k.png");
		REQUIRE(texture.IsValid());
		// Written as an older project has it, without a command (none loads the texture first): version 1's packed map, read
		// into Roughness Map and Metallic Map; with Metallic 0.5 the map reads as metal.
		const nlohmann::json document = { { "Strata", { { "Format", "Material" }, { "Version", 1 } } },
			{ "Material", { { "Metallic", 0.5 }, { "MetallicRoughnessMap", UUIDToJson(texture) } } } };
		REQUIRE(FileSystem::WriteText(assets->GetAssetDirectory() / "Materials" / "Slate.stmat", document.dump(1, '\t') + "\n"));
		assets->Scan();
		const AssetHandle material = assets->FindAssetByPath("Materials/Slate.stmat");
		REQUIRE(material.IsValid());
		CHECK(AssetManager::GetAssetState(texture) != AssetState::Ready);
		REQUIRE(editor.Context().SetInspectedAsset(material));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Material.MetallicMap.Warning").has_value(); }));
		CHECK(UI::ItemProbe::Find("AssetInspector.Material.MetallicMap.Warning")->Text.starts_with("Slate_rough_1k is one grayscale map in Roughness Map "
			"and Metallic Map"));
	}

	TEST_CASE("Clicking an asset in the Content Browser shows it in the Asset tab, and selecting an entity returns to the Inspector")
	{
		AuthoringEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorAuthoringAssetTab"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle material = assets->FindAssetByPath("Materials/Feature.stmat");
		REQUIRE(material.IsValid());
		ContentBrowserPanel* browser = editor.Layer->GetPanels().Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser);
		REQUIRE(browser);
		browser->SetCurrentDirectory("Materials");
		editor.Frames(3);
		const std::optional<ContentBrowserPanel::ItemRect> item = browser->FindItemRect(material);
		REQUIRE(item);
		editor.ClickAt(ImVec2((item->Min.x + item->Max.x) * 0.5f, (item->Min.y + item->Max.y) * 0.5f));
		editor.Frames(2);
		CHECK(editor.Context().GetInspectedAsset() == material);
		ImGuiWindow* assetWindow = editor.FindPanelWindow(EditorPanels::c_AssetInspector);
		ImGuiWindow* inspectorWindow = editor.FindPanelWindow(EditorPanels::c_Inspector);
		REQUIRE(assetWindow);
		REQUIRE(inspectorWindow);
		CHECK_FALSE(assetWindow->Hidden);
		CHECK(inspectorWindow->Hidden);
		// The material's properties once it has loaded.
		CHECK(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Material.BaseColor").has_value(); }));
		// The Content Browser keeps the keyboard focus (Delete there must not reach the scene).
		CHECK(ImGui::GetCurrentContext()->NavWindow != assetWindow);

		const nlohmann::json found = editor.Run("entity.find", { { "name", "Ball" } })["entities"];
		REQUIRE(found.size() == 1);
		editor.Run("selection.set", { { "entities", found } });
		editor.Frames(2);
		CHECK_FALSE(inspectorWindow->Hidden);
		CHECK(assetWindow->Hidden);
	}

	TEST_CASE("The Asset tab names types and choices for people, and size limits as choices")
	{
		AuthoringEditor editor({}, WithFeatureProject("EditorAuthoringAssetNames"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle sound = assets->FindAssetByPath("Audio/Blip.wav");
		const AssetHandle texture = assets->FindAssetByPath("Textures/Checker.png");
		REQUIRE(editor.Context().SetInspectedAsset(sound));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("AssetInspector.Header").has_value());
		CHECK(UI::ItemProbe::Find("AssetInspector.Header")->Text.starts_with("Audio Clip"));

		// A texture's size limit of 0 reads "No limit", and its usage as words.
		editor.Run("asset.setImportSettings", { { "asset", UUIDToJson(texture) }, { "settings", { { "Usage", "NormalMap" } } }, { "wait", false } });
		REQUIRE(editor.FramesUntil([&]() { return !assets->IsImportPending(texture); }));
		REQUIRE(editor.Context().SetInspectedAsset(texture));
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("AssetInspector.Header")->Text.starts_with("Texture"));
		REQUIRE(UI::ItemProbe::Find("AssetInspector.Import.MaxSize").has_value());
		CHECK(UI::ItemProbe::Find("AssetInspector.Import.MaxSize")->Text == "No limit");
		CHECK(UI::ItemProbe::Find("AssetInspector.Import.Usage")->Text == "Normal Map");

		// The limit is chosen among powers of two: 1024 picked from the list is a draft to apply.
		REQUIRE(editor.Click("AssetInspector.Import.MaxSize"));
		editor.Frames(2); // The list takes its place and size over its first frames
		REQUIRE(editor.Click("AssetInspector.Import.MaxSize.1024"));
		editor.Frames(1);
		CHECK(UI::ItemProbe::Find("AssetInspector.Import.MaxSize")->Text == "1024");
		CHECK(UI::ItemProbe::Find("AssetInspector.Apply")->Enabled);
	}

	TEST_CASE("The Asset tab names a texture's stored format and shows settings that have no effect disabled, saying why")
	{
		AuthoringEditor editor({}, WithFeatureProject("EditorAuthoringTextureFormat"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle checker = assets->FindAssetByPath("Textures/Checker.png");
		const AssetHandle roughness = assets->FindAssetByPath("Textures/Roughness.png");
		const AssetHandle sky = assets->FindAssetByPath("Textures/Sky.hdr");
		REQUIRE(checker.IsValid());
		REQUIRE(roughness.IsValid());
		REQUIRE(sky.IsValid());
		const auto inspect = [&](AssetHandle texture)
		{
			UI::ItemProbe::Clear();
			REQUIRE(editor.Context().SetInspectedAsset(texture));
			REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Preview.Caption").has_value(); }));
			editor.Frames(1);
			return UI::ItemProbe::Find("AssetInspector.Preview.Caption")->Text;
		};
		const auto active = [](std::string_view setting)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find("AssetInspector.Import." + std::string(setting) + ".Active");
			REQUIRE(item.has_value());
			return std::pair(item->Enabled, item->Text);
		};

		// Color: what Compression Auto chose, and Quality chooses how it encodes.
		const std::string checkerCaption = inspect(checker);
		CHECK(checkerCaption.find("BC7 sRGB") != std::string::npos);
		CHECK(checkerCaption.find("grayscale") == std::string::npos);
		CHECK(active("Compression").first);
		CHECK(active("Quality").first);

		// The draft decides: with Compression Uncompressed, Quality has no effect (before Apply too).
		REQUIRE(editor.Click("AssetInspector.Import.Compression"));
		editor.Frames(2);
		REQUIRE(editor.Click("AssetInspector.Import.Compression.Uncompressed"));
		editor.Frames(1);
		CHECK_FALSE(active("Quality").first);
		CHECK(active("Quality").second.find("Uncompressed") != std::string::npos);

		// One-channel data is BC4, sampled as gray; Quality changes nothing for data.
		const std::string roughnessCaption = inspect(roughness);
		CHECK(roughnessCaption.find("BC4") != std::string::npos);
		CHECK(roughnessCaption.find("grayscale") != std::string::npos);
		CHECK_FALSE(active("Quality").first);
		CHECK(active("Compression").first);

		// HDR stays 16-bit float: neither compression setting does anything.
		CHECK(inspect(sky).find("RGBA16F") != std::string::npos);
		CHECK_FALSE(active("Compression").first);
		CHECK(active("Compression").second.find("HDR") != std::string::npos);
		CHECK_FALSE(active("Quality").first);
	}

	TEST_CASE("A texture image shows each stored layout as its content: sRGB, grayscale and two-channel normal maps")
	{
		CHECK(GetImGuiTextureDisplay(TextureFormat::BC7SRGB, false) == ImGuiTextureDisplay::EncodeSRGB);
		CHECK(GetImGuiTextureDisplay(TextureFormat::RGBA8SRGB, false) == ImGuiTextureDisplay::EncodeSRGB);
		CHECK(GetImGuiTextureDisplay(TextureFormat::BC1SRGB, false) == ImGuiTextureDisplay::EncodeSRGB);
		CHECK(GetImGuiTextureDisplay(TextureFormat::BC4, true) == ImGuiTextureDisplay::Grayscale);
		CHECK(GetImGuiTextureDisplay(TextureFormat::R8, true) == ImGuiTextureDisplay::Grayscale);
		CHECK(GetImGuiTextureDisplay(TextureFormat::BC5, false) == ImGuiTextureDisplay::NormalXY);
		CHECK(GetImGuiTextureDisplay(TextureFormat::RG8, false) == ImGuiTextureDisplay::NormalXY);
		CHECK(GetImGuiTextureDisplay(TextureFormat::RGBA8, false) == ImGuiTextureDisplay::Direct);
		CHECK(GetImGuiTextureDisplay(TextureFormat::BC7, false) == ImGuiTextureDisplay::Direct);
		CHECK(GetImGuiTextureDisplay(TextureFormat::RGBA16F, false) == ImGuiTextureDisplay::Direct);

		// Without a GPU the draws record the displays the renderer applies (GPU.Renderer checks the pixels): the texture's
		// own around its image, then the default again.
		ImGuiHarness harness;
		const auto displaysOf = [&harness](TextureFormat format, bool grayscale)
		{
			TextureSpecification specification;
			specification.Format = format;
			specification.Grayscale = grayscale;
			// The list is read after the frame, where only the frame can name it (there is no current window then).
			ImDrawList* drawList = nullptr;
			harness.Frame([&]()
			{
				drawList = ImGui::GetForegroundDrawList();
				UI::TextureImage(drawList, static_cast<ImTextureID>(1), specification, ImVec2(0.0f, 0.0f), ImVec2(8.0f, 8.0f));
			});
			REQUIRE(drawList);
			std::vector<ImGuiTextureDisplay> displays;
			for (const ImDrawCmd& command : drawList->CmdBuffer)
			{
				if (const std::optional<ImGuiTextureDisplay> display = FindImGuiTextureDisplay(command))
					displays.push_back(*display);
			}
			return displays;
		};
		CHECK(displaysOf(TextureFormat::BC4, true) == std::vector<ImGuiTextureDisplay> { ImGuiTextureDisplay::Grayscale, ImGuiTextureDisplay::Direct });
		CHECK(displaysOf(TextureFormat::BC5, false) == std::vector<ImGuiTextureDisplay> { ImGuiTextureDisplay::NormalXY, ImGuiTextureDisplay::Direct });
		CHECK(displaysOf(TextureFormat::BC7SRGB, false) == std::vector<ImGuiTextureDisplay> { ImGuiTextureDisplay::EncodeSRGB, ImGuiTextureDisplay::Direct });
		CHECK(displaysOf(TextureFormat::RGBA8, false).empty());
	}

	TEST_CASE("The Asset tab without an asset centers its hint and promises only what it shows")
	{
		AuthoringEditor editor;
		editor.FocusPanel(EditorPanels::c_AssetInspector);
		editor.Frames(1);
		const std::optional<UI::ItemProbe::Item> hint = UI::ItemProbe::Find("AssetInspector.Empty");
		REQUIRE(hint);
		// Fonts have no import settings: the hint does not say the tab shows them.
		CHECK(hint->Text.find("font") == std::string::npos);
		CHECK(hint->Text.find("texture") != std::string::npos);
		// Wrapped into lines that are each centered, like the title above them: as much room on either side.
		ImGuiWindow* window = editor.FindPanelWindow(EditorPanels::c_AssetInspector);
		REQUIRE(window);
		const float left = hint->Min.x - window->WorkRect.Min.x;
		const float right = window->WorkRect.Max.x - hint->Max.x;
		INFO("hint ", hint->Min.x, " to ", hint->Max.x, " in ", window->WorkRect.Min.x, " to ", window->WorkRect.Max.x, ": ", hint->Text);
		CHECK(std::abs(left - right) <= ImGui::GetFontSize() * 0.5f);
		CHECK(hint->Max.y - hint->Min.y > ImGui::GetTextLineHeight() * 1.5f); // More than one line in a side panel
	}

	TEST_CASE("Clicking the asset the Asset tab shows brings the tab back after another tab came forward")
	{
		AuthoringEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorAuthoringInspectAgain"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle material = assets->FindAssetByPath("Materials/Feature.stmat");
		ContentBrowserPanel* browser = editor.Layer->GetPanels().Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser);
		REQUIRE(browser);
		browser->SetCurrentDirectory("Materials");
		editor.Frames(3);
		const auto clickMaterial = [&]()
		{
			const std::optional<ContentBrowserPanel::ItemRect> item = browser->FindItemRect(material);
			REQUIRE(item);
			editor.ClickAt(ImVec2((item->Min.x + item->Max.x) * 0.5f, (item->Min.y + item->Max.y) * 0.5f));
			editor.Frames(2);
		};
		clickMaterial();
		ImGuiWindow* assetWindow = editor.FindPanelWindow(EditorPanels::c_AssetInspector);
		REQUIRE(assetWindow);
		REQUIRE_FALSE(assetWindow->Hidden);

		// The user looks at the Inspector tab, then clicks the same asset again: it comes back.
		editor.FocusPanel(EditorPanels::c_Inspector);
		REQUIRE(assetWindow->Hidden);
		editor.Pause();
		clickMaterial();
		CHECK(editor.Context().GetInspectedAsset() == material);
		CHECK_FALSE(assetWindow->Hidden);

		// The same through selection.set.
		editor.FocusPanel(EditorPanels::c_Inspector);
		REQUIRE(assetWindow->Hidden);
		editor.Run("selection.set", { { "asset", UUIDToJson(material) } });
		editor.Frames(2);
		CHECK_FALSE(assetWindow->Hidden);
	}

	TEST_CASE("A material drag in the Asset tab previews, saves the file once and is one undo step")
	{
		AuthoringEditor editor({}, WithFeatureProject("EditorAuthoringMaterialDrag"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle material = assets->FindAssetByPath("Materials/Feature.stmat");
		REQUIRE(editor.Context().SetInspectedAsset(material));
		REQUIRE(AssetManager::LoadAssetSync<Material>(material));
		editor.Frames(3);
		const std::filesystem::path file = assets->GetAbsolutePath(material);
		const std::optional<std::string> before = FileSystem::ReadText(file);
		REQUIRE(before);
		const float roughness = AssetManager::GetAsset<Material>(material)->GetProperties().Roughness;
		const size_t position = editor.UndoPosition();

		// Pressed and moved: the loaded material follows, the file does not.
		const ImVec2 field = editor.ProbeCenter("AssetInspector.Material.Roughness");
		editor.Harness.MoveMouse(field);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		editor.Harness.MoveMouse(ImVec2(field.x + ImGui::GetFontSize() * 4.0f, field.y));
		editor.Frames(2);
		CHECK(AssetManager::GetAsset<Material>(material)->GetProperties().Roughness != roughness);
		CHECK(FileSystem::ReadText(file) == before);
		CHECK(editor.UndoPosition() == position);

		// Released: saved once, one undo step; undo restores the file.
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK(FileSystem::ReadText(file) != before);
		CHECK(editor.UndoPosition() == position + 1);
		// Material edits never mark the scene unsaved.
		CHECK_FALSE(editor.Context().IsSceneModified());
		REQUIRE(editor.Context().Undo());
		CHECK(FileSystem::ReadText(file) == before);
		CHECK(AssetManager::GetAsset<Material>(material)->GetProperties().Roughness == roughness);
	}

	TEST_CASE("A slider is a track with a handle and its number in a field beside it")
	{
		AuthoringEditor editor({}, WithFeatureProject("EditorAuthoringSlider"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle material = assets->FindAssetByPath("Materials/Feature.stmat");
		REQUIRE(editor.Context().SetInspectedAsset(material));
		REQUIRE(AssetManager::LoadAssetSync<Material>(material));
		editor.Frames(3);
		REQUIRE(AssetManager::GetAsset<Material>(material)->GetProperties().AlphaCutoff == 0.5f);

		// The number in its own field, right of the track: the handle never covers it.
		const std::optional<UI::ItemProbe::Item> track = UI::ItemProbe::Find("AssetInspector.Material.AlphaCutoff.Track");
		const std::optional<UI::ItemProbe::Item> field = UI::ItemProbe::Find("AssetInspector.Material.AlphaCutoff");
		REQUIRE(track);
		REQUIRE(field);
		CHECK(field->Text == "0.5");
		CHECK(track->Max.x <= field->Min.x);
		CHECK(track->Max.x - track->Min.x > field->Max.x - field->Min.x);

		// A click on the track's first quarter sets about a quarter of the range: saved once, one undo step.
		const size_t position = editor.UndoPosition();
		editor.ClickAt(ImVec2(track->Min.x + (track->Max.x - track->Min.x) * 0.25f, track->GetCenter().y));
		editor.Frames(1);
		const float cutoff = AssetManager::GetAsset<Material>(material)->GetProperties().AlphaCutoff;
		CHECK(cutoff == doctest::Approx(0.25f).epsilon(0.2));
		CHECK(editor.UndoPosition() == position + 1);
	}

	TEST_CASE("A drag in a material color's picker previews and saves once, as one undo step")
	{
		AuthoringEditor editor({}, WithFeatureProject("EditorAuthoringColorPicker"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle material = assets->FindAssetByPath("Materials/Feature.stmat");
		REQUIRE(editor.Context().SetInspectedAsset(material));
		REQUIRE(AssetManager::LoadAssetSync<Material>(material));
		editor.Frames(3);
		const std::filesystem::path file = assets->GetAbsolutePath(material);
		const std::optional<std::string> before = FileSystem::ReadText(file);
		REQUIRE(before);
		const glm::vec4 color = AssetManager::GetAsset<Material>(material)->GetProperties().BaseColor;
		const size_t position = editor.UndoPosition();

		REQUIRE(editor.Click("AssetInspector.Material.BaseColor.Swatch"));
		editor.Frames(2); // The picker takes its place over its first frames
		const ImVec2 start = editor.ProbeCenter("AssetInspector.Material.BaseColor.PickerArea");
		editor.Drag(start, ImVec2(start.x + ImGui::GetFontSize() * 2.0f, start.y + ImGui::GetFontSize() * 2.0f));
		CHECK(AssetManager::GetAsset<Material>(material)->GetProperties().BaseColor != color);
		CHECK(FileSystem::ReadText(file) != before);
		CHECK(editor.UndoPosition() == position + 1);
		REQUIRE(editor.Context().Undo());
		CHECK(FileSystem::ReadText(file) == before);
	}

	TEST_CASE("Import settings: Apply imports in the background, Revert discards the draft")
	{
		AuthoringEditor editor({}, WithFeatureProject("EditorAuthoringImport"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle texture = assets->FindAssetByPath("Textures/Checker.png");
		REQUIRE(texture.IsValid());
		REQUIRE(editor.Context().SetInspectedAsset(texture));
		editor.Frames(2);
		const bool mips = assets->GetImportSettings(texture).value("GenerateMips", true);
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Apply")->Enabled);

		// A change is a draft until applied; Revert drops it.
		REQUIRE(editor.Click("AssetInspector.Import.GenerateMips"));
		CHECK(UI::ItemProbe::Find("AssetInspector.Apply")->Enabled);
		CHECK(assets->GetImportSettings(texture).value("GenerateMips", true) == mips);
		REQUIRE(editor.Click("AssetInspector.Revert"));
		editor.Frames(1);
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Apply")->Enabled);

		// Applied: asset.setImportSettings imports in the background while frames go on.
		REQUIRE(editor.Click("AssetInspector.Import.GenerateMips"));
		REQUIRE(editor.Click("AssetInspector.Apply"));
		REQUIRE(editor.FramesUntil([&]() { return !assets->IsImportPending(texture) && editor.Layer->GetCommandRunner().GetPendingCount() == 0; }));
		editor.Frames(2);
		CHECK(assets->GetImportSettings(texture).value("GenerateMips", true) != mips);
		CHECK(assets->GetImportInfo(texture).Error.empty());
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Apply")->Enabled);
	}

	TEST_CASE("Ctrl+Z takes an applied import setting back in the Asset tab, and leaves what was edited since")
	{
		AuthoringEditor editor({}, WithFeatureProject("EditorAuthoringImportUndo"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle texture = assets->FindAssetByPath("Textures/Checker.png");
		REQUIRE(texture.IsValid());
		REQUIRE(editor.Context().SetInspectedAsset(texture));
		editor.Frames(2);
		const nlohmann::json original = assets->GetImportSettings(texture);
		const bool mips = original.value("GenerateMips", true);
		const bool flip = original.value("FlipVertically", false);
		const size_t position = editor.UndoPosition();
		auto finishImport = [&]()
		{
			REQUIRE(editor.FramesUntil([&]() { return !assets->IsImportPending(texture) && editor.Layer->GetCommandRunner().GetPendingCount() == 0; }));
			editor.Frames(2);
		};
		auto pressUndo = [&]()
		{
			editor.Harness.SetKey(ImGuiMod_Ctrl, true);
			editor.Harness.SetKey(ImGuiKey_Z, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_Z, false);
			editor.Harness.SetKey(ImGuiMod_Ctrl, false);
			editor.Frames(2);
		};

		REQUIRE(editor.Click("AssetInspector.Import.GenerateMips"));
		REQUIRE(editor.Click("AssetInspector.Apply"));
		finishImport();
		REQUIRE(assets->GetImportSettings(texture).value("GenerateMips", true) != mips);
		CHECK(editor.UndoPosition() == position + 1);
		CHECK(editor.Context().GetUndoStack().GetUndoName() == "Set Generate Mips of 'Checker.png'");

		// Another setting is edited and not applied yet.
		REQUIRE(editor.Click("AssetInspector.Import.FlipVertically"));
		REQUIRE(UI::ItemProbe::Find("AssetInspector.Apply")->Enabled);
		pressUndo();
		CHECK(editor.UndoPosition() == position);
		CHECK(assets->GetImportSettings(texture) == original);
		finishImport();
		CHECK(assets->GetImportInfo(texture).Error.empty());
		// The draft holds that edit alone: applied, the setting that was undone stays undone.
		REQUIRE(UI::ItemProbe::Find("AssetInspector.Apply")->Enabled);
		REQUIRE(editor.Click("AssetInspector.Apply"));
		finishImport();
		CHECK(assets->GetImportSettings(texture).value("GenerateMips", !mips) == mips);
		CHECK(assets->GetImportSettings(texture).value("FlipVertically", flip) != flip);
		// With nothing edited, the tab follows an undo.
		pressUndo();
		finishImport();
		CHECK(assets->GetImportSettings(texture) == original);
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Apply")->Enabled);

		// A setting edited and not applied keeps the person's value when somebody else changes the same one: Apply sends it.
		REQUIRE(editor.Click("AssetInspector.Import.MaxSize"));
		editor.Frames(1);
		REQUIRE(editor.Click("AssetInspector.Import.MaxSize.1024"));
		editor.RunToCompletion("asset.setImportSettings", { { "asset", UUIDToJson(texture) }, { "settings", { { "MaxSize", 512 } } } });
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("AssetInspector.Import.MaxSize")->Text == "1024");
		REQUIRE(editor.Click("AssetInspector.Apply"));
		finishImport();
		CHECK(assets->GetImportSettings(texture)["MaxSize"] == 1024);
		pressUndo();
		finishImport();
		CHECK(assets->GetImportSettings(texture)["MaxSize"] == 512);
	}

	TEST_CASE("The Asset tab says why an import failed until its settings change, also while another setting is edited")
	{
		AuthoringEditor editor({}, WithFeatureProject("EditorAuthoringImportError"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle texture = assets->FindAssetByPath("Textures/Checker.png");
		REQUIRE(texture.IsValid());
		REQUIRE(editor.Context().SetInspectedAsset(texture));
		editor.Frames(2);
		auto finishImport = [&]()
		{
			REQUIRE(editor.FramesUntil([&]() { return !assets->IsImportPending(texture) && editor.Layer->GetCommandRunner().GetPendingCount() == 0; }));
			UI::ItemProbe::Clear();
			editor.Frames(2);
		};

		// The file is damaged when the setting is applied, and whole again when the setting is taken back.
		const std::filesystem::path file = assets->GetAssetDirectory() / "Textures" / "Checker.png";
		const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(file);
		REQUIRE(bytes);
		REQUIRE(FileSystem::WriteBytes(file, std::vector<uint8_t> { 'n', 'o' }));
		REQUIRE(editor.Click("AssetInspector.Import.GenerateMips"));
		REQUIRE(editor.Click("AssetInspector.Apply"));
		finishImport();
		REQUIRE(UI::ItemProbe::Find("AssetInspector.ApplyError").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.ApplyError")->Text.empty());

		// Editing another setting does not make the import any better.
		REQUIRE(editor.Click("AssetInspector.Import.FlipVertically"));
		UI::ItemProbe::Clear();
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("AssetInspector.ApplyError").has_value());

		REQUIRE(FileSystem::WriteBytes(file, *bytes));
		editor.Run("edit.undo");
		finishImport();
		CHECK(assets->GetImportInfo(texture).Error.empty());
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.ApplyError").has_value());
		CHECK(UI::ItemProbe::Find("AssetInspector.Apply")->Enabled); // The other edit waits, as before
	}

	TEST_CASE("Apply sends only the changed settings: a setting the importer does not describe stays in the .meta")
	{
		// A .meta written by another engine version, holding a setting this importer does not know.
		EditorOptions options = WithFeatureProject("EditorAuthoringUnknownSetting");
		const std::filesystem::path meta = options.ProjectPath.parent_path() / "Assets" / "Textures" / "Checker.png.meta";
		const std::optional<std::string> text = FileSystem::ReadText(meta);
		REQUIRE(text);
		std::optional<nlohmann::json> document = JsonUtils::Parse(*text);
		REQUIRE(document);
		(*document)["ImportSettings"]["Compression"] = "Auto";
		REQUIRE(FileSystem::WriteText(meta, JsonUtils::Dump(*document)));

		AuthoringEditor editor({}, options);
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle texture = assets->FindAssetByPath("Textures/Checker.png");
		REQUIRE(texture.IsValid());
		REQUIRE(assets->GetImportSettings(texture).value("Compression", "") == "Auto");
		REQUIRE(editor.Context().SetInspectedAsset(texture));
		editor.Frames(2);
		const bool mips = assets->GetImportSettings(texture).value("GenerateMips", true);

		REQUIRE(editor.Click("AssetInspector.Import.GenerateMips"));
		REQUIRE(editor.Click("AssetInspector.Apply"));
		REQUIRE(editor.FramesUntil([&]() { return !assets->IsImportPending(texture) && editor.Layer->GetCommandRunner().GetPendingCount() == 0; }));
		editor.Frames(2);
		// Applied: the changed setting, and the unknown one kept as it was.
		CHECK(assets->GetImportSettings(texture).value("GenerateMips", true) != mips);
		CHECK(assets->GetImportSettings(texture).value("Compression", "") == "Auto");
		CHECK(assets->GetImportInfo(texture).Error.empty());
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Apply")->Enabled);
	}

	TEST_CASE("By hand: a cube, a new material with a color and a texture, saved, equals the same commands")
	{
		// The UI: the Hierarchy's create menu, the Inspector's New Material and its material section, Ctrl+S.
		const EditorOptions options = WithFeatureProject("EditorAuthoringByHand");
		std::string handMaterial;
		std::string handScene;
		UUID handCube = UUID::Null();
		glm::vec3 handTranslation(0.0f);
		AssetHandle handMaterialHandle = UUID::Null();
		AssetHandle texture = UUID::Null();
		{
			AuthoringEditor editor({ ImVec2(1600.0f, 1200.0f), 1.0f }, options);
			EditorAssetManager* assets = editor.Context().GetAssetManager();
			REQUIRE(assets);
			texture = assets->FindAssetByPath("Textures/Checker.png");
			REQUIRE(texture.IsValid());

			REQUIRE(editor.Click("Hierarchy.Create"));
			REQUIRE(editor.Click("Create.Cube"));
			const Entity cube = editor.Context().GetPrimarySelection();
			REQUIRE(cube);
			handCube = cube.GetUUID();
			// Placed where the view looks (the menu sends the translation with entity.create, as the commands below do).
			handTranslation = cube.GetComponent<TransformComponent>().Translation;
			editor.Frames(2);
			REQUIRE(editor.Click("Inspector.MeshRenderer.NewMaterial"));
			handMaterialHandle = cube.GetComponent<MeshRendererComponent>().Material;
			REQUIRE(handMaterialHandle.IsValid());
			REQUIRE(assets->GetMetadata(handMaterialHandle)->Path == "Materials/Cube.stmat");
			// Loaded in the background.
			REQUIRE(editor.FramesUntil([&]() { return AssetManager::GetAsset<Material>(handMaterialHandle) != nullptr; }));
			CHECK(AssetManager::GetAsset<Material>(handMaterialHandle)->GetProperties().UVProjection == MaterialUVProjection::BoxObject);
			editor.Frames(1);
			REQUIRE(editor.Click("Inspector.MeshRenderer.EditMaterial"));
			REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find("Inspector.Material.BaseColor").has_value(); }));

			// The base color's red channel typed into its field in the color's picker (Ctrl+click turns a drag field into
			// text), which its swatch opens.
			REQUIRE(editor.Click("Inspector.Material.BaseColor.Swatch"));
			editor.Frames(2); // The picker takes its place over its first frames
			const UI::ItemProbe::Item red = *UI::ItemProbe::Find("Inspector.Material.BaseColor.Picker.R.Value");
			editor.ClickWith(red.GetCenter(), ImGuiMod_Ctrl);
			editor.Harness.SetKey(ImGuiMod_Ctrl, true);
			editor.Harness.SetKey(ImGuiKey_A, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_A, false);
			editor.Harness.SetKey(ImGuiMod_Ctrl, false);
			editor.Frames(1);
			editor.Harness.TypeText("0.25");
			editor.Frames(1);
			editor.Press(ImGuiKey_Enter);
			REQUIRE(AssetManager::GetAsset<Material>(handMaterialHandle));
			CHECK(AssetManager::GetAsset<Material>(handMaterialHandle)->GetProperties().BaseColor.r == doctest::Approx(0.25f));
			editor.Press(ImGuiKey_Escape); // Closes the picker

			// The texture through the picker: search, Enter.
			editor.Pause();
			REQUIRE(editor.Click("Inspector.Material.BaseColorMap"));
			editor.Frames(1);
			editor.Harness.TypeText("Checker");
			editor.Frames(2);
			editor.Press(ImGuiKey_Enter);
			CHECK(AssetManager::GetAsset<Material>(handMaterialHandle)->GetProperties().BaseColorMap == texture);

			editor.Press(ImGuiKey_S, ImGuiMod_Ctrl);
			CHECK_FALSE(editor.Context().IsSceneModified());
			const std::optional<std::string> material = FileSystem::ReadText(assets->GetAbsolutePath(handMaterialHandle));
			const std::optional<std::string> scene = FileSystem::ReadText(assets->GetAbsolutePath(editor.Context().GetSceneHandle()));
			REQUIRE(material);
			REQUIRE(scene);
			handMaterial = *material;
			handScene = *scene;
		}

		// The same through commands, in another copy of the project.
		const std::filesystem::path commandProject = CopyFeatureProject(CreateTemporaryDirectory("EditorAuthoringByCommands") / "Project");
		EditorContext context { EditorContextSpecification { false } };
		EditorCommandRegistry commands;
		std::string error;
		REQUIRE_MESSAGE(context.OpenProject(commandProject, &error), error);
		auto run = [&](std::string_view name, const nlohmann::json& parameters)
		{
			const EditorCommandResult result = Tests::CompleteCommand(context, commands.Execute(context, name, parameters));
			INFO(name, ": ", result.Error);
			REQUIRE(result.Success);
			return result.Value;
		};
		// What the Create menu's Cube is: the mesh with its static box collider.
		const nlohmann::json cube = run("entity.create", { { "name", "Cube" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } },
			{ "BoxCollider", { { "HalfExtents", { 0.5, 0.5, 0.5 } } } },
			{ "Transform", { { "Translation", { handTranslation.x, handTranslation.y, handTranslation.z } } } } } } })["id"];
		// New Material on a block lays its textures in meters in the block's axes (Box object).
		const nlohmann::json material = run("material.create", { { "path", "Materials/Cube.stmat" }, { "properties", { { "UVProjection", "BoxObject" } } } })["asset"];
		run("component.set", { { "entity", cube }, { "component", "MeshRenderer" }, { "values", { { "Material", material } } } });
		const glm::vec4 white = MaterialProperties().BaseColor;
		run("material.set", { { "material", material }, { "properties", { { "BaseColor", { 0.25, white.g, white.b, white.a } }, { "BaseColorMap", UUIDToJson(texture) } } } });
		run("scene.save", nlohmann::json::object());
		const std::optional<std::string> commandMaterial = FileSystem::ReadText(context.GetAssetManager()->GetAbsolutePath(*UUIDFromJson(material)));
		const std::optional<std::string> commandScene = FileSystem::ReadText(context.GetAssetManager()->GetAbsolutePath(context.GetSceneHandle()));
		REQUIRE(commandMaterial);
		REQUIRE(commandScene);

		// The material files are the same; the scenes are, but for the new entity's ID and the new material's handle.
		CHECK(handMaterial == *commandMaterial);
		const auto normalize = [](std::string text, const std::string& entity, const std::string& asset)
		{
			for (const auto& [from, to] : { std::pair { entity, std::string("<cube>") }, std::pair { asset, std::string("<material>") } })
			{
				for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size()))
					text.replace(at, from.size(), to);
			}
			return text;
		};
		CHECK(normalize(handScene, UUIDToJson(handCube).get<std::string>(), UUIDToJson(handMaterialHandle).get<std::string>())
			== normalize(*commandScene, cube.get<std::string>(), material.get<std::string>()));
		context.CloseProject();
	}

	TEST_CASE("New Material lays a block's textures in meters, and keeps a round shape's own texture coordinates")
	{
		AuthoringEditor editor({ ImVec2(1600.0f, 1200.0f), 1.0f }, WithFeatureProject("EditorAuthoringNewMaterialProjection"));
		const auto newMaterial = [&](const std::vector<Entity>& entities)
		{
			std::vector<UUID> ids;
			for (const Entity entity : entities)
				ids.push_back(entity.GetUUID());
			editor.Context().SetSelection(ids);
			// The Inspector draws the selection's Mesh Renderer.
			REQUIRE(editor.FramesUntil([] { return UI::ItemProbe::Find("Inspector.MeshRenderer.NewMaterial").has_value(); }));
			REQUIRE(editor.Click("Inspector.MeshRenderer.NewMaterial"));
			const AssetHandle handle = entities.front().GetComponent<MeshRendererComponent>().Material;
			REQUIRE(handle.IsValid());
			for (const Entity entity : entities)
				CHECK(entity.GetComponent<MeshRendererComponent>().Material == handle);
			// Loaded in the background.
			REQUIRE(editor.FramesUntil([&]() { return AssetManager::GetAsset<Material>(handle) != nullptr; }));
			return AssetManager::GetAsset<Material>(handle)->GetProperties().UVProjection;
		};
		std::vector<Entity> created;
		for (const auto& [item, projection] : { std::pair { "Create.Cube", MaterialUVProjection::BoxObject },
			std::pair { "Create.Plane", MaterialUVProjection::BoxObject }, std::pair { "Create.Sphere", MaterialUVProjection::Mesh },
			std::pair { "Create.Cylinder", MaterialUVProjection::Mesh }, std::pair { "Create.Cone", MaterialUVProjection::Mesh } })
		{
			CAPTURE(item);
			REQUIRE(editor.Click("Hierarchy.Create"));
			REQUIRE(editor.Click(item));
			const Entity entity = editor.Context().GetPrimarySelection();
			REQUIRE(entity);
			created.push_back(entity);
			CHECK(newMaterial({ entity }) == projection);
		}
		// A selection of a block and a round shape: the round shape's seams would show, so Mesh.
		CHECK(newMaterial({ created[0], created[2] }) == MaterialUVProjection::Mesh);
		// Blocks only: Box (Object).
		CHECK(newMaterial({ created[0], created[1] }) == MaterialUVProjection::BoxObject);
	}

	TEST_CASE("A model's Asset tab sums up its meshes, triangles, levels of detail, materials and textures")
	{
		AuthoringEditor editor({ ImVec2(1600.0f, 1200.0f), 1.0f }, WithFeatureProject("EditorAuthoringModelSummary"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle model = assets->FindAssetByPath("Models/Platform.gltf");
		REQUIRE(model.IsValid());
		uint32_t meshes = 0;
		uint32_t materials = 0;
		uint32_t textures = 0;
		for (AssetHandle subAsset : assets->GetImportInfo(model).SubAssets)
		{
			const AssetType type = assets->GetAssetType(subAsset);
			meshes += type == AssetType::Mesh ? 1 : 0;
			materials += type == AssetType::Material ? 1 : 0;
			textures += type == AssetType::Texture ? 1 : 0;
		}
		REQUIRE(meshes > 0);
		editor.Run("selection.set", { { "asset", UUIDToJson(model) } });
		// Triangles once the meshes loaded.
		CHECK(editor.FramesUntil([]()
		{
			const std::optional<UI::ItemProbe::Item> triangles = UI::ItemProbe::Find("AssetInspector.Model.Triangles");
			return triangles && triangles->Text.find("loading") == std::string::npos;
		}));
		CHECK(UI::ItemProbe::Find("AssetInspector.Model.Meshes")->Text == std::to_string(meshes));
		CHECK(UI::ItemProbe::Find("AssetInspector.Model.Materials")->Text == std::to_string(materials));
		CHECK(UI::ItemProbe::Find("AssetInspector.Model.Textures")->Text == std::to_string(textures));
		CHECK(std::stoi(UI::ItemProbe::Find("AssetInspector.Model.Triangles")->Text) > 0);
		CHECK(std::stoi(UI::ItemProbe::Find("AssetInspector.Model.Levels")->Text) >= 1);
		// A static model has neither skeletons nor animations to count.
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Model.Skeletons"));
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Model.Animations"));
		// Without a GPU the preview says why it is missing.
		REQUIRE(UI::ItemProbe::Find("AssetInspector.Thumbnail"));
		if (!Renderer::IsInitialized())
			CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Thumbnail")->Enabled);
	}

	TEST_CASE("A skinned model's Asset tab counts its skeletons and animations")
	{
		AuthoringEditor editor({ ImVec2(1600.0f, 1200.0f), 1.0f }, WithFeatureProject("EditorAuthoringSkinnedSummary"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle model = assets->FindAssetByPath("Models/Arm.gltf");
		REQUIRE(model.IsValid());
		uint32_t skeletons = 0;
		uint32_t animations = 0;
		uint32_t others = 0;
		for (AssetHandle subAsset : assets->GetImportInfo(model).SubAssets)
		{
			const AssetType type = assets->GetAssetType(subAsset);
			skeletons += type == AssetType::Skeleton ? 1 : 0;
			animations += type == AssetType::AnimationClip ? 1 : 0;
			others += type == AssetType::Mesh || type == AssetType::Material || type == AssetType::Texture || type == AssetType::Skeleton
				|| type == AssetType::AnimationClip ? 0 : 1;
		}
		REQUIRE(skeletons == 1);
		REQUIRE(animations >= 2);
		editor.Run("selection.set", { { "asset", UUIDToJson(model) } });
		CHECK(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Model.Animations").has_value(); }));
		REQUIRE(UI::ItemProbe::Find("AssetInspector.Model.Skeletons"));
		CHECK(UI::ItemProbe::Find("AssetInspector.Model.Skeletons")->Text == std::to_string(skeletons));
		// One of the arm's clips is made by the file beside it: the count says so, its row and its own tab say from what.
		CHECK(UI::ItemProbe::Find("AssetInspector.Model.Animations")->Text == std::to_string(animations) + " (1 mirrored)");
		// They are named, not counted among the other sub-assets.
		CHECK(UI::ItemProbe::Find("AssetInspector.Model.Other").has_value() == (others > 0));
		const nlohmann::json mirrored = editor.RunToCompletion("animation.info", { { "asset", UUIDToJson(model) } })["clips"];
		const auto clip = std::find_if(mirrored.begin(), mirrored.end(), [](const nlohmann::json& entry) { return entry["origin"] == "Mirror"; });
		REQUIRE(clip != mirrored.end());
		const std::string row = "AssetInspector.Clips." + (*clip)["name"].get<std::string>();
		// The list is below the model's import settings and its picture; the clips that are not the model's own come first.
		const std::optional<UI::ItemProbe::Item> count = UI::ItemProbe::Find("AssetInspector.Model.Animations");
		REQUIRE(count);
		editor.Harness.MoveMouse(ImVec2((count->Min.x + count->Max.x) * 0.5f, ImGui::GetIO().DisplaySize.y * 0.6f));
		CHECK(editor.FramesUntil([&]()
		{
			editor.Harness.ScrollMouse(-5.0f);
			return UI::ItemProbe::Find(row).has_value();
		}));
		REQUIRE(UI::ItemProbe::Find(row));
		CHECK_MESSAGE(UI::ItemProbe::Find(row)->Text.find("mirrors ") == 0, UI::ItemProbe::Find(row)->Text);
		editor.Run("selection.set", { { "asset", (*clip)["asset"] } });
		CHECK(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Clip.Origin").has_value(); }));
		REQUIRE(UI::ItemProbe::Find("AssetInspector.Clip.Origin"));
		const std::string origin = UI::ItemProbe::Find("AssetInspector.Clip.Origin")->Text;
		CHECK_MESSAGE(origin.find("Mirrored from ") == 0, origin);
		CHECK_MESSAGE(origin.find("kept in Arm.gltf.stkeys") != std::string::npos, origin);
		// A clip of the model's own file says nothing of the kind.
		editor.Run("selection.set", { { "asset", UUIDToJson(DeriveSubAssetHandle(model, "Animation/Wave")) } });
		editor.Frames(6);
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Clip.Origin"));
	}

	TEST_CASE("A file of clips alone says so in the Asset tab, without a size, a preview or Add to Scene")
	{
		AuthoringEditor editor({ ImVec2(1600.0f, 1200.0f), 1.0f }, WithFeatureProject("EditorAuthoringClipsAlone"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		nlohmann::json document = Tests::CreateSkinnedArmDocument();
		document.erase("meshes");
		document.erase("skins");
		document["nodes"][0] = { { "name", "Arm" } };
		const std::filesystem::path file = Tests::CreateTemporaryDirectory("EditorAuthoringClipsAloneFile") / "Moves.gltf";
		REQUIRE(FileSystem::WriteText(file, JsonUtils::Dump(document)));
		std::string error;
		const AssetHandle clips = assets->ImportExternalFile(file, "Models", &error);
		REQUIRE_MESSAGE(clips.IsValid(), error);
		editor.Run("selection.set", { { "asset", UUIDToJson(clips) } });
		CHECK(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Model.AnimationsOnly").has_value(); }));
		REQUIRE(UI::ItemProbe::Find("AssetInspector.Model.AnimationsOnly"));
		CHECK(UI::ItemProbe::Find("AssetInspector.Model.AnimationsOnly")->Text == "Animations only: 2 clips");
		CHECK(UI::ItemProbe::Find("AssetInspector.Reimport"));
		for (const char* probe : { "AssetInspector.AddToScene", "AssetInspector.Thumbnail", "AssetInspector.Import.Size", "AssetInspector.Model.Meshes", "AssetInspector.Model.SizeWarning", "AssetInspector.Parts.Message" })
			CHECK_MESSAGE(!UI::ItemProbe::Find(probe), probe);
		// Of the import settings, those that change clips; and the clips by name, each a way to its own tab.
		CHECK(UI::ItemProbe::Find("AssetInspector.Import.Scale"));
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Import.GenerateLODs"));
		REQUIRE(UI::ItemProbe::Find("AssetInspector.Clips.Reach"));
		REQUIRE(editor.Click("AssetInspector.Clips.Reach"));
		CHECK(editor.FramesUntil([&]() { return editor.Context().GetInspectedAsset() == DeriveSubAssetHandle(clips, "Animation/Reach"); }));

		// Its tile's menu offers no Add to Scene, and says why.
		ContentBrowserPanel* browser = editor.Layer->GetPanels().Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser);
		REQUIRE(browser);
		editor.Layer->GetPanels().Focus(EditorPanels::c_ContentBrowser);
		browser->SetCurrentDirectory("Models");
		editor.Frames(4);
		const std::optional<ContentBrowserPanel::ItemRect> tile = browser->FindItemRect(clips);
		REQUIRE(tile);
		editor.Harness.MoveMouse(ImVec2((tile->Min.x + tile->Max.x) * 0.5f, (tile->Min.y + tile->Max.y) * 0.5f));
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		CHECK(editor.FramesUntil([]() { return UI::ItemProbe::Find("ContentBrowser.Menu.AddToScene").has_value(); }));
		REQUIRE(UI::ItemProbe::Find("ContentBrowser.Menu.AddToScene"));
		CHECK_FALSE(UI::ItemProbe::Find("ContentBrowser.Menu.AddToScene")->Enabled);
		CHECK(UI::ItemProbe::Find("ContentBrowser.Menu.AddToScene")->Text.find("holds only animations") != std::string::npos);
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(2);

		// A model with both keeps all of it.
		editor.Run("selection.set", { { "asset", UUIDToJson(assets->FindAssetByPath("Models/Arm.gltf")) } });
		CHECK(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Model.Meshes").has_value(); }));
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Model.AnimationsOnly"));
		CHECK(UI::ItemProbe::Find("AssetInspector.AddToScene"));
	}

	TEST_CASE("An audio clip's Asset tab shows its length and waveform, and Play needs audio output")
	{
		AuthoringEditor editor({ ImVec2(1600.0f, 1200.0f), 1.0f }, WithFeatureProject("EditorAuthoringAudioPreview"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle clip = assets->FindAssetByPath("Audio/Blip.wav");
		REQUIRE(clip.IsValid());
		editor.Run("selection.set", { { "asset", UUIDToJson(clip) } });
		CHECK(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Audio.Waveform").has_value(); }));
		const std::optional<UI::ItemProbe::Item> time = UI::ItemProbe::Find("AssetInspector.Audio.Time");
		REQUIRE(time);
		CHECK(time->Text.find("0:0") == 0);
		CHECK(time->Text.find("Hz") != std::string::npos);
		const std::optional<UI::ItemProbe::Item> play = UI::ItemProbe::Find("AssetInspector.Audio.Play");
		REQUIRE(play);
		CHECK(play->Enabled == AudioEngine::IsInitialized());
	}

	TEST_CASE("Play in an audio clip's Asset tab sounds in the mix, and Stop silences it")
	{
		// Audio output without a device: the test pulls the mix (an editor's application advances it every frame).
		ScopedAudioEngine engine;
		REQUIRE(engine.Initialized);
		AuthoringEditor editor({ ImVec2(1600.0f, 1200.0f), 1.0f }, WithFeatureProject("EditorAuthoringAudioPlay"));
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle clip = assets->FindAssetByPath("Audio/Blip.wav");
		REQUIRE(clip.IsValid());
		editor.Run("selection.set", { { "asset", UUIDToJson(clip) } });
		REQUIRE(editor.FramesUntil([]()
		{
			const std::optional<UI::ItemProbe::Item> button = UI::ItemProbe::Find("AssetInspector.Audio.Play");
			return button && button->Enabled;
		}));
		CHECK(ComputeRms(Render(2400)) == 0.0f);

		REQUIRE(editor.Click("AssetInspector.Audio.Play"));
		CHECK(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Audio.Stop").has_value(); }));
		// The middle of the 0.1 s blip (an 880 Hz tone at 0.4) is loud.
		Render(1200);
		CHECK(ComputeRms(Render(1200)) > 0.2f);

		REQUIRE(editor.Click("AssetInspector.Audio.Stop"));
		CHECK(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Audio.Play").has_value(); }));
		CHECK(ComputeRms(Render(2400)) == 0.0f);
	}
}

TEST_SUITE("Editor.UI.Hierarchy")
{
	TEST_CASE("The eye hides a row for editing, not for the game, the hand locks it, and Deactivate moved to the row menu")
	{
		AuthoringEditor editor;
		const UUID wall = editor.Create("Wall");
		const UUID crate = editor.Create("Crate");
		editor.Frames(2);
		EditorContext& context = editor.Context();
		const EditorVisibility& visibility = context.GetViewport().GetVisibility();
		const float button = ImGui::GetFrameHeight();
		const auto eye = [&](UUID id)
		{
			const SceneHierarchyPanel::RowRect row = editor.Row(id);
			return ImVec2(row.Max.x - button * 0.5f, (row.Min.y + row.Max.y) * 0.5f);
		};
		const size_t journaled = context.GetJournal().GetEntries().size();
		const size_t position = editor.UndoPosition();

		editor.ClickAt(eye(wall));
		editor.Frames(1);
		CHECK(visibility.IsHidden(wall));
		CHECK_FALSE(visibility.IsHidden(crate));
		// The entity stays active (the game draws it) and the scene unchanged: no undo step.
		CHECK_FALSE(editor.Get(wall).HasComponent<InactiveComponent>());
		CHECK(editor.UndoPosition() == position);
		// The header names how many are hidden, with the way back.
		REQUIRE(UI::ItemProbe::Find("Hierarchy.Reveal").has_value());
		editor.Pause();
		editor.ClickAt(eye(wall));
		editor.Frames(1);
		CHECK_FALSE(visibility.IsHidden(wall));
		CHECK_FALSE(UI::ItemProbe::Find("Hierarchy.Reveal").has_value());

		// The hand, beside the eye, shows on the row under the mouse and locks it against picking.
		editor.Pause();
		const SceneHierarchyPanel::RowRect row = editor.Row(crate);
		editor.ClickAt(ImVec2(row.Max.x - button * 1.5f, (row.Min.y + row.Max.y) * 0.5f));
		editor.Frames(1);
		CHECK(visibility.IsLocked(crate));
		CHECK_FALSE(editor.Get(crate).HasComponent<InactiveComponent>());

		// entity.setActive never ran: only viewport.hide and viewport.lock did.
		const std::deque<CommandJournalEntry>& entries = context.GetJournal().GetEntries();
		bool hid = false;
		for (size_t index = journaled; index < entries.size(); index++)
		{
			CHECK(entries[index].Command != "entity.setActive");
			hid = hid || entries[index].Command == "viewport.hide";
		}
		CHECK(hid);

		// Deactivate is in the row menu.
		editor.Pause();
		editor.Harness.MoveMouse(AuthoringEditor::Center(editor.Row(wall)));
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(2);
		REQUIRE(editor.Click("Hierarchy.SetActive"));
		editor.Frames(2);
		CHECK(editor.Get(wall).HasComponent<InactiveComponent>());
	}

	TEST_CASE("H over the Hierarchy hides the selection, Alt+H reveals it, Shift+H hides the rest and the chip reveals")
	{
		AuthoringEditor editor;
		const UUID a = editor.Create("A");
		const UUID b = editor.Create("B");
		const UUID c = editor.Create("C");
		editor.Frames(2);
		EditorContext& context = editor.Context();
		const EditorVisibility& visibility = context.GetViewport().GetVisibility();

		editor.ClickRow(a);
		editor.Press(ImGuiKey_H);
		CHECK(visibility.IsHidden(a));
		CHECK(context.GetSelection().empty());
		editor.Press(ImGuiKey_H, ImGuiMod_Alt);
		CHECK_FALSE(visibility.IsHidden(a));
		// What Alt+H showed becomes the selection, as in Blender.
		CHECK(context.GetSelection() == std::vector<UUID> { a });

		editor.Press(ImGuiKey_H, ImGuiMod_Shift);
		CHECK_FALSE(visibility.IsHidden(a));
		CHECK(visibility.IsHidden(b));
		CHECK(visibility.IsHidden(c));
		REQUIRE(editor.Click("Hierarchy.Reveal"));
		editor.Frames(2);
		CHECK(visibility.GetHidden().empty());
	}
}
