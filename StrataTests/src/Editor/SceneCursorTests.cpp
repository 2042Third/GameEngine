#include <doctest/doctest.h>

#include "Editor/CommandJournal.h"
#include "Editor/EditorCamera.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/SceneCursor.h"
#include "Editor/ViewportToolSettings.h"
#include "Editor/ViewportRenderer.h"
#include "Panels/ViewportCursorTool.h"
#include "Panels/ViewportPanel.h"
#include "Panels/ViewportTool.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Math/Math.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/PlanarReflectionOrder.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneSerializer.h>

#include <glm/glm.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	bool Near(const glm::vec3& a, const glm::vec3& b, float epsilon = 1e-4f)
	{
		return Math::IsNearlyEqual(a, b, epsilon);
	}

	glm::vec3 ReadVec3(const nlohmann::json& value)
	{
		REQUIRE(value.is_array());
		REQUIRE(value.size() == 3);
		return glm::vec3(value[0].get<float>(), value[1].get<float>(), value[2].get<float>());
	}

	Entity CreateEntity(Scene& scene, const std::string& name, const glm::vec3& translation, const glm::vec3& eulerDegrees = glm::vec3(0.0f), Entity parent = {})
	{
		Entity entity = parent ? scene.CreateChildEntity(parent, name) : scene.CreateEntity(name);
		TransformComponent& transform = entity.GetComponent<TransformComponent>();
		transform.Translation = translation;
		transform.Rotation = Math::EulerDegreesToQuat(eulerDegrees);
		entity.MarkModified<TransformComponent>();
		return entity;
	}

	nlohmann::json Snapshot(const EditorContext& context)
	{
		return SceneSerializer::Serialize(*context.GetEditScene())["Scene"]["Entities"];
	}

}

TEST_SUITE("Editor.Shaping.Cursor")
{
	TEST_CASE("The cursor's JSON gives its position, rotation and visibility, and reads them over a base")
	{
		SceneCursor cursor;
		cursor.Position = glm::vec3(1.0f, 2.0f, -3.0f);
		cursor.Rotation = Math::EulerDegreesToQuat(glm::vec3(10.0f, 20.0f, 30.0f));
		cursor.Visible = true;
		const nlohmann::json json = cursor.ToJson();
		CHECK(Near(ReadVec3(json["position"]), cursor.Position));
		CHECK(Near(ReadVec3(json["rotation"]), glm::vec3(10.0f, 20.0f, 30.0f), 1e-3f));
		CHECK(json["visible"] == true);

		const std::optional<SceneCursor> read = SceneCursor::FromJson(json, SceneCursor {});
		REQUIRE(read);
		CHECK(read->Position == cursor.Position);
		CHECK(std::abs(glm::dot(read->Rotation, cursor.Rotation)) > 0.99999f);
		CHECK(read->Visible);

		// Absent fields keep the base's; wrong ones say what is wrong.
		const std::optional<SceneCursor> moved = SceneCursor::FromJson({ { "position", { 4, 5, 6 } } }, cursor);
		REQUIRE(moved);
		CHECK(moved->Position == glm::vec3(4.0f, 5.0f, 6.0f));
		CHECK(moved->Rotation == cursor.Rotation);
		std::string error;
		CHECK_FALSE(SceneCursor::FromJson({ { "position", { 1, 2 } } }, cursor, &error));
		CHECK(error.find("position") != std::string::npos);
		CHECK_FALSE(SceneCursor::FromJson({ { "rotation", { 1, "a", 2 } } }, cursor, &error));
		CHECK_FALSE(SceneCursor::FromJson({ { "visible", 1 } }, cursor, &error));
		CHECK_FALSE(SceneCursor::FromJson(nlohmann::json::array(), cursor, &error));
	}

	TEST_CASE("Each scene keeps its own cursor, saved with the editor's viewport state")
	{
		const AssetHandle first = UUID();
		const AssetHandle second = UUID();
		EditorViewport viewport;
		SceneCursor& cursor = viewport.GetCursor();
		CHECK_FALSE(cursor.Visible);
		cursor.Position = glm::vec3(1.0f, 2.0f, 3.0f);
		cursor.Rotation = glm::normalize(Math::EulerDegreesToQuat(glm::vec3(0.0f, 45.0f, 0.0f)));
		cursor.Visible = true;
		// Another scene opens: the first keeps its cursor, the second starts without one.
		viewport.StoreSceneCamera(first);
		viewport.RestoreSceneCursor(second);
		CHECK_FALSE(viewport.GetCursor().Visible);
		CHECK(viewport.GetCursor().Position == glm::vec3(0.0f));
		// A cursor never shown is not kept.
		viewport.StoreSceneCamera(second);
		CHECK(viewport.GetSceneCursors().size() == 1);
		viewport.RestoreSceneCursor(first);
		REQUIRE(viewport.GetCursor().Visible);
		CHECK(viewport.GetCursor().Position == glm::vec3(1.0f, 2.0f, 3.0f));

		// The state file keeps it; another editor reads it back for that scene.
		const nlohmann::json saved = viewport.ToJson();
		REQUIRE(saved.contains("Cursors"));
		EditorViewport loaded;
		std::string error;
		REQUIRE_MESSAGE(loaded.FromJson(saved, &error), error);
		CHECK_FALSE(loaded.GetCursor().Visible);
		loaded.RestoreSceneCursor(first);
		REQUIRE(loaded.GetCursor().Visible);
		CHECK(Math::IsNearlyEqual(loaded.GetCursor().Position, glm::vec3(1.0f, 2.0f, 3.0f), 1e-5f));
		CHECK(Math::IsNearlyEqual(Math::QuatToEulerDegrees(loaded.GetCursor().Rotation), glm::vec3(0.0f, 45.0f, 0.0f), 1e-3f));

		// Files from before the cursors load; a bad cursor fails the load and changes nothing.
		nlohmann::json old = saved;
		old.erase("Cursors");
		EditorViewport fromOld;
		CHECK(fromOld.FromJson(old, &error));
		CHECK(fromOld.GetSceneCursors().empty());
		for (const nlohmann::json& bad : { nlohmann::json { { "not-a-handle", { { "visible", true } } } },
				 nlohmann::json { { first.ToString(), { { "position", { 1.0, "x", 3.0 } } } } }, nlohmann::json::array() })
		{
			nlohmann::json broken = saved;
			broken["Cursors"] = bad;
			EditorViewport kept;
			kept.GetCursor().Visible = true;
			CHECK_FALSE(kept.FromJson(broken, &error));
			CHECK(kept.GetSceneCursors().empty());
		}
		// Scenes deleted since lose their cursor, as their cameras.
		viewport.PruneSceneCameras([](AssetHandle) { return false; });
		CHECK(viewport.GetSceneCursors().empty());
		viewport.ResetState();
		CHECK_FALSE(viewport.GetCursor().Visible);
	}

	TEST_CASE("The 3D cursor can be the pivot: what turns and scales does so around it, the gizmo shows there")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity beam = CreateEntity(scene, "Beam", glm::vec3(0.0f));
		beam.GetComponent<TransformComponent>().Scale = glm::vec3(4.0f, 1.0f, 1.0f);
		beam.MarkModified<TransformComponent>();
		context.Select(beam.GetUUID());
		// The cursor on the beam's -X end: scaling X by 2 there keeps that end and doubles the beam toward +X.
		context.GetSceneCursor().Position = glm::vec3(-2.0f, 0.0f, 0.0f);
		context.GetSceneCursor().Visible = true;
		REQUIRE(TransformPivotFromString("Cursor") == TransformPivot::Cursor);
		PivotCache cache;
		REQUIRE(cache.Get(context, TransformPivot::Cursor) == glm::vec3(-2.0f, 0.0f, 0.0f));
		// The cursor moves without a transform change: the pivot follows it.
		context.GetSceneCursor().Position = glm::vec3(-2.0f, 1.0f, 0.0f);
		CHECK(cache.Get(context, TransformPivot::Cursor) == glm::vec3(-2.0f, 1.0f, 0.0f));
		context.GetSceneCursor().Position = glm::vec3(-2.0f, 0.0f, 0.0f);

		std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Scale, TransformPivot::Cursor);
		REQUIRE(drag);
		CHECK(glm::vec3(drag->GetGizmoStart()[3]) == glm::vec3(-2.0f, 0.0f, 0.0f));
		TransformDelta delta;
		delta.Scale = glm::vec3(2.0f, 1.0f, 1.0f);
		std::string error;
		REQUIRE_MESSAGE(drag->Apply(context, delta, &error), error);
		drag->End(context);
		const glm::mat4 world = scene.GetWorldTransform(beam);
		const glm::vec3 minEnd(world * glm::vec4(-0.5f, 0.0f, 0.0f, 1.0f));
		const glm::vec3 maxEnd(world * glm::vec4(0.5f, 0.0f, 0.0f, 1.0f));
		CHECK(Math::IsNearlyEqual(minEnd, glm::vec3(-2.0f, 0.0f, 0.0f), 1e-4f));
		CHECK(Math::IsNearlyEqual(maxEnd, glm::vec3(6.0f, 0.0f, 0.0f), 1e-4f));
		CHECK(context.GetUndoStack().GetHistory().size() == 1);
		// A hidden cursor shows nowhere to turn around: the pivot is the selection's median meanwhile.
		context.GetSceneCursor().Visible = false;
		CHECK(Near(*TransformEdit::ComputePivot(context, TransformPivot::Cursor), glm::vec3(scene.GetWorldTransform(beam)[3])));
		// Nothing selected, no pivot.
		context.ClearSelection();
		CHECK_FALSE(TransformEdit::ComputePivot(context, TransformPivot::Cursor));
	}

	TEST_CASE("Around the 3D cursor the gizmo moves the selection onto the grid, not the cursor")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity beam = CreateEntity(scene, "Beam", glm::vec3(0.37f, 0.0f, 0.0f));
		context.Select(beam.GetUUID());
		context.GetSceneCursor().Position = glm::vec3(3.27f, 0.0f, 0.0f);
		context.GetSceneCursor().Visible = true;
		// As the gizmo tool starts it: at the pivot it shows, the cursor.
		PivotCache cache;
		const std::optional<glm::vec3> pivot = cache.Get(context, TransformPivot::Cursor);
		REQUIRE(pivot);
		std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Translate, TransformPivot::Cursor, pivot);
		REQUIRE(drag);
		CHECK(glm::vec3(drag->GetGizmoStart()[3]) == glm::vec3(3.27f, 0.0f, 0.0f));
		CHECK(Near(drag->GetMoveBase(), glm::vec3(0.37f, 0.0f, 0.0f)));
		drag->SetGridStep(0.5f);
		// The gizmo moved 0.6 along X: the beam lands on 1.0 (the cursor's remainder would put it on 1.1).
		glm::mat4 moved = drag->GetGizmoStart();
		moved[3] += glm::vec4(0.6f, 0.0f, 0.0f, 0.0f);
		std::string error;
		REQUIRE_MESSAGE(drag->Update(context, moved, &error), error);
		CHECK(beam.GetComponent<TransformComponent>().Translation.x == doctest::Approx(1.0f));
		CHECK(beam.GetComponent<TransformComponent>().Translation.y == 0.0f);
		drag->End(context);
		CHECK(context.GetUndoStack().GetHistory().size() == 1);
	}

	TEST_CASE("viewport.setSettings with the Cursor pivot shows the cursor where it is; other settings leave it hidden")
	{
		EditorContext context(EditorContextSpecification { false });
		EditorCommandRegistry commands;
		REQUIRE_FALSE(context.GetSceneCursor().Visible);
		REQUIRE(commands.Execute(context, "viewport.setSettings", { { "snap", true } }).Success);
		CHECK_FALSE(context.GetSceneCursor().Visible);
		const EditorCommandResult chosen = commands.Execute(context, "viewport.setSettings", { { "pivot", "Cursor" } });
		REQUIRE_MESSAGE(chosen.Success, chosen.Error);
		CHECK(chosen.Value["pivot"] == "Cursor");
		CHECK(context.GetSceneCursor().Visible);
		CHECK(context.GetSceneCursor().Position == glm::vec3(0.0f));
		CHECK(context.GetUndoStack().GetHistory().empty());
		// Hidden again (a scene that never had one): choosing it again shows it again.
		REQUIRE(commands.Execute(context, "viewport.setCursor", { { "visible", false } }).Success);
		REQUIRE(commands.Execute(context, "viewport.setSettings", { { "pivot", "Cursor" } }).Success);
		CHECK(context.GetSceneCursor().Visible);
	}

	TEST_CASE("viewport.setCursor places the cursor at a point, the selection, the active entity or the origin, never as an undo step")
	{
		EditorContext context(EditorContextSpecification { false });
		EditorCommandRegistry commands;
		Scene& scene = *context.GetEditScene();
		Entity a = CreateEntity(scene, "A", glm::vec3(2.0f, 0.0f, 0.0f), glm::vec3(0.0f, 90.0f, 0.0f));
		Entity b = CreateEntity(scene, "B", glm::vec3(0.0f, 4.0f, 2.0f));
		CHECK_FALSE(context.GetSceneCursor().Visible);

		EditorCommandResult result = commands.Execute(context, "viewport.setCursor", { { "position", { 1.0, 2.0, 3.0 } }, { "rotation", { 0.0, 45.0, 0.0 } } });
		REQUIRE_MESSAGE(result.Success, result.Error);
		CHECK(context.GetSceneCursor().Visible);
		CHECK(context.GetSceneCursor().Position == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(Near(ReadVec3(result.Value["rotation"]), glm::vec3(0.0f, 45.0f, 0.0f), 1e-3f));
		const EditorCommandResult got = commands.Execute(context, "viewport.getCursor", nlohmann::json::object());
		REQUIRE(got.Success);
		CHECK(got.Value == result.Value);

		context.SetSelection({ a.GetUUID(), b.GetUUID() });
		REQUIRE(commands.Execute(context, "viewport.setCursor", { { "at", "selection" } }).Success);
		CHECK(Near(context.GetSceneCursor().Position, glm::vec3(1.0f, 2.0f, 1.0f)));
		REQUIRE(commands.Execute(context, "viewport.setCursor", { { "at", "active" } }).Success);
		const Entity primary = context.GetPrimarySelection();
		REQUIRE(primary);
		CHECK(Near(context.GetSceneCursor().Position, primary.GetComponent<TransformComponent>().Translation));
		CHECK(std::abs(glm::dot(context.GetSceneCursor().Rotation, primary.GetComponent<TransformComponent>().Rotation)) > 0.99999f);
		REQUIRE(commands.Execute(context, "viewport.setCursor", { { "at", "origin" } }).Success);
		CHECK(context.GetSceneCursor().Position == glm::vec3(0.0f));
		CHECK(context.GetSceneCursor().Rotation == glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
		REQUIRE(commands.Execute(context, "viewport.setCursor", { { "visible", false } }).Success);
		CHECK_FALSE(context.GetSceneCursor().Visible);
		CHECK(context.GetUndoStack().GetHistory().empty());

		// Refused without a change.
		const SceneCursor before = context.GetSceneCursor();
		for (const nlohmann::json& parameters : { nlohmann::json { { "at", "nowhere" } }, nlohmann::json { { "at", "origin" }, { "position", { 1, 2, 3 } } },
				 nlohmann::json { { "position", { 1, 2 } } }, nlohmann::json { { "visible", "yes" } } })
		{
			CAPTURE(parameters.dump());
			const EditorCommandResult refused = commands.Execute(context, "viewport.setCursor", parameters);
			CHECK_FALSE(refused.Success);
			CHECK(refused.ErrorKind == EditorCommandError::InvalidParameters);
			CHECK(context.GetSceneCursor().Position == before.Position);
			CHECK(context.GetSceneCursor().Visible == before.Visible);
		}
		context.SetSelection({});
		CHECK_FALSE(commands.Execute(context, "viewport.setCursor", { { "at", "selection" } }).Success);
		CHECK_FALSE(commands.Execute(context, "viewport.setCursor", { { "at", "active" } }).Success);
		CHECK(context.GetSceneCursor().Position == before.Position);

		// Another scene: the cursor is back at the origin, hidden.
		REQUIRE(commands.Execute(context, "viewport.setCursor", { { "position", { 5.0, 5.0, 5.0 } } }).Success);
		REQUIRE(context.NewScene());
		CHECK(context.GetSceneCursor().Position == glm::vec3(0.0f));
		CHECK_FALSE(context.GetSceneCursor().Visible);

		const EditorCommand* set = commands.Find("viewport.setCursor");
		const EditorCommand* get = commands.Find("viewport.getCursor");
		REQUIRE(set);
		REQUIRE(get);
		CHECK(set->Kind == EditorCommandKind::Session);
		CHECK(get->Kind == EditorCommandKind::Query);
	}

	TEST_CASE("The grid: viewport.setCursor {at: grid} rounds the cursor to the move step, entity.moveTo {grid} each origin to its grid point")
	{
		EditorContext context(EditorContextSpecification { false });
		EditorCommandRegistry commands;
		Scene& scene = *context.GetEditScene();
		context.GetViewport().GetToolSettings().TranslateSnap = 0.5f;
		REQUIRE(commands.Execute(context, "viewport.setCursor", { { "position", { 1.3, -0.74, 2.26 } }, { "rotation", { 0.0, 30.0, 0.0 } } }).Success);
		const glm::quat rotation = context.GetSceneCursor().Rotation;
		const EditorCommandResult cursor = commands.Execute(context, "viewport.setCursor", { { "at", "grid" } });
		REQUIRE_MESSAGE(cursor.Success, cursor.Error);
		CHECK(context.GetSceneCursor().Position == glm::vec3(1.5f, -0.5f, 2.5f));
		CHECK(context.GetSceneCursor().Rotation == rotation);
		context.GetViewport().GetToolSettings().TranslateSnap = 0.25f;
		REQUIRE(commands.Execute(context, "viewport.setCursor", { { "position", { 0.13, 0.0, -0.13 } } }).Success);
		REQUIRE(commands.Execute(context, "viewport.setCursor", { { "at", "grid" } }).Success);
		CHECK(context.GetSceneCursor().Position == glm::vec3(0.25f, 0.0f, -0.25f));
		CHECK(context.GetUndoStack().GetHistory().empty());

		// Each origin to its own grid point; a child listed with its parent goes with it; a parent's turn is taken into
		// account (the world position is what lands on the grid).
		Entity parent = CreateEntity(scene, "Parent", glm::vec3(1.2f, 0.1f, -0.8f), glm::vec3(0.0f, 37.0f, 0.0f));
		Entity child = CreateEntity(scene, "Child", glm::vec3(0.3f, 0.0f, 0.0f), glm::vec3(0.0f), parent);
		Entity loose = CreateEntity(scene, "Loose", glm::vec3(0.0f), glm::vec3(0.0f), parent);
		loose.GetComponent<TransformComponent>().Translation = glm::vec3(0.6f, 0.2f, 0.0f);
		loose.MarkModified<TransformComponent>();
		Entity other = CreateEntity(scene, "Other", glm::vec3(3.0f, 0.0f, 1.0f));
		const glm::vec3 childOffset = glm::vec3(scene.GetWorldTransform(child)[3]) - glm::vec3(scene.GetWorldTransform(parent)[3]);
		const nlohmann::json before = Snapshot(context);
		const EditorCommandResult result = commands.Execute(context, "entity.moveTo", { { "entities", { UUIDToJson(parent.GetUUID()),
			UUIDToJson(child.GetUUID()), UUIDToJson(other.GetUUID()) } }, { "grid", 0.5 } });
		REQUIRE_MESSAGE(result.Success, result.Error);
		CHECK(Near(glm::vec3(scene.GetWorldTransform(parent)[3]), glm::vec3(1.0f, 0.0f, -1.0f)));
		CHECK(Near(glm::vec3(scene.GetWorldTransform(child)[3]) - glm::vec3(scene.GetWorldTransform(parent)[3]), childOffset));
		CHECK(result.Value["moved"].size() == 1);
		CHECK(result.Value["unchanged"].size() == 1);
		REQUIRE(context.GetUndoStack().GetHistory().size() == 1);
		// A child alone: its world position goes to the grid through its turned parent.
		REQUIRE(commands.Execute(context, "entity.moveTo", { { "entities", { UUIDToJson(loose.GetUUID()) } }, { "grid", 0.5 } }).Success);
		const glm::vec3 looseWorld(scene.GetWorldTransform(loose)[3]);
		CHECK(Near(looseWorld, glm::round(looseWorld * 2.0f) * 0.5f));
		REQUIRE(context.Undo());
		REQUIRE(context.Undo());
		CHECK(Snapshot(context) == before);

		for (const nlohmann::json& parameters : { nlohmann::json { { "entities", { UUIDToJson(other.GetUUID()) } } },
				 nlohmann::json { { "entities", { UUIDToJson(other.GetUUID()) } }, { "grid", 0.5 }, { "position", { 1, 2, 3 } } },
				 nlohmann::json { { "entities", { UUIDToJson(other.GetUUID()) } }, { "grid", 0.0 } },
				 nlohmann::json { { "entities", { UUIDToJson(other.GetUUID()) } }, { "grid", "half" } },
				 nlohmann::json { { "entities", { UUIDToJson(other.GetUUID()) } }, { "grid", 0.5 }, { "keepOffsets", true } } })
		{
			CAPTURE(parameters.dump());
			const EditorCommandResult refused = commands.Execute(context, "entity.moveTo", parameters);
			CHECK_FALSE(refused.Success);
			CHECK(refused.ErrorKind == EditorCommandError::InvalidParameters);
			CHECK(Snapshot(context) == before);
		}

		// Any step above 0 is a grid, also one finer than the move step's field offers.
		const EditorCommandResult fine = commands.Execute(context, "entity.moveTo", { { "entities", { UUIDToJson(other.GetUUID()) } }, { "grid", 0.00001 } });
		REQUIRE_MESSAGE(fine.Success, fine.Error);
		CHECK(Near(glm::vec3(scene.GetWorldTransform(other)[3]), glm::vec3(3.0f, 0.0f, 1.0f)));
		// A step so fine that the grid point leaves the float range: refused with the reason, nothing moves.
		const nlohmann::json settled = Snapshot(context);
		const size_t steps = context.GetUndoStack().GetHistory().size();
		const EditorCommandResult tiny = commands.Execute(context, "entity.moveTo", { { "entities", { UUIDToJson(other.GetUUID()) } }, { "grid", 1e-40 } });
		CHECK_FALSE(tiny.Success);
		CHECK(tiny.Error.find("the step is too small") != std::string::npos);
		CHECK(Snapshot(context) == settled);
		CHECK(context.GetUndoStack().GetHistory().size() == steps);
		context.GetViewport().GetToolSettings().TranslateSnap = 1e-40f;
		REQUIRE(commands.Execute(context, "viewport.setCursor", { { "position", { 3.0, 0.0, 0.0 } } }).Success);
		const EditorCommandResult cursorTiny = commands.Execute(context, "viewport.setCursor", { { "at", "grid" } });
		CHECK_FALSE(cursorTiny.Success);
		CHECK(cursorTiny.Error.find("too small") != std::string::npos);
		CHECK(context.GetSceneCursor().Position == glm::vec3(3.0f, 0.0f, 0.0f));
	}

	TEST_CASE("entity.moveTo moves each entity, or the group keeping its offsets, to a point in one undo step")
	{
		EditorContext context(EditorContextSpecification { false });
		EditorCommandRegistry commands;
		Scene& scene = *context.GetEditScene();
		Entity parent = CreateEntity(scene, "Parent", glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 30.0f, 0.0f));
		Entity child = CreateEntity(scene, "Child", glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f), parent);
		Entity other = CreateEntity(scene, "Other", glm::vec3(-3.0f, 0.0f, 2.0f), glm::vec3(10.0f, 0.0f, 0.0f));
		const nlohmann::json before = Snapshot(context);
		const glm::quat otherRotation = other.GetComponent<TransformComponent>().Rotation;
		const nlohmann::json ids = { UUIDToJson(parent.GetUUID()), UUIDToJson(child.GetUUID()), UUIDToJson(other.GetUUID()) };

		// Each to the point; the child, listed below its parent, goes with it.
		EditorCommandResult result = commands.Execute(context, "entity.moveTo", { { "entities", ids }, { "position", { 5.0, 1.0, -2.0 } } });
		REQUIRE_MESSAGE(result.Success, result.Error);
		CHECK(result.Value["moved"].size() == 2);
		CHECK(Near(glm::vec3(scene.GetWorldTransform(parent)[3]), glm::vec3(5.0f, 1.0f, -2.0f)));
		CHECK(Near(glm::vec3(scene.GetWorldTransform(other)[3]), glm::vec3(5.0f, 1.0f, -2.0f)));
		CHECK(Near(glm::vec3(scene.GetWorldTransform(child)[3]), glm::vec3(5.0f, 2.0f, -2.0f)));
		CHECK(std::abs(glm::dot(other.GetComponent<TransformComponent>().Rotation, otherRotation)) > 0.99999f);
		std::vector<std::string> history = context.GetUndoStack().GetHistory();
		REQUIRE(history.size() == 1);
		CHECK(history[0] == "Move 3 entities");
		REQUIRE(context.Undo());
		CHECK(Snapshot(context) == before);

		// Together: their mean origin lands on the point.
		result = commands.Execute(context, "entity.moveTo", { { "entities", ids }, { "position", { 0.0, 0.0, 0.0 } }, { "keepOffsets", true } });
		REQUIRE(result.Success);
		const glm::vec3 parentAt(scene.GetWorldTransform(parent)[3]);
		const glm::vec3 otherAt(scene.GetWorldTransform(other)[3]);
		CHECK(Near((parentAt + otherAt) * 0.5f, glm::vec3(0.0f)));
		CHECK(Near(otherAt - parentAt, glm::vec3(-4.0f, 0.0f, 2.0f)));
		REQUIRE(context.Undo());

		// Already there: nothing moves and no step; invalid input changes nothing.
		CHECK(commands.Execute(context, "entity.moveTo", { { "entities", { UUIDToJson(other.GetUUID()) } }, { "position", { -3.0, 0.0, 2.0 } } }).Value["unchanged"].size() == 1);
		CHECK(context.GetUndoStack().GetHistory().size() == 1);
		for (const nlohmann::json& parameters : { nlohmann::json { { "position", { 1, 2, 3 } } }, nlohmann::json { { "entities", ids } },
				 nlohmann::json { { "entities", ids }, { "position", { 1, 2 } } }, nlohmann::json { { "entities", { UUIDToJson(UUID()) } }, { "position", { 1, 2, 3 } } } })
		{
			CAPTURE(parameters.dump());
			const EditorCommandResult refused = commands.Execute(context, "entity.moveTo", parameters);
			CHECK_FALSE(refused.Success);
			CHECK(refused.ErrorKind == EditorCommandError::InvalidParameters);
			CHECK(Snapshot(context) == before);
		}

		// An entity under a parent of zero scale cannot move: the command fails and moves nothing, not even the others listed.
		Entity flat = CreateEntity(scene, "Flat", glm::vec3(2.0f, 0.0f, 0.0f));
		flat.GetComponent<TransformComponent>().Scale = glm::vec3(0.0f);
		flat.MarkModified<TransformComponent>();
		Entity stuck = CreateEntity(scene, "Stuck", glm::vec3(0.0f), glm::vec3(0.0f), flat);
		const nlohmann::json withStuck = Snapshot(context);
		const EditorCommandResult stuckResult = commands.Execute(context, "entity.moveTo",
			{ { "entities", { UUIDToJson(other.GetUUID()), UUIDToJson(stuck.GetUUID()) } }, { "position", { 7.0, 0.0, 0.0 } } });
		CHECK_FALSE(stuckResult.Success);
		CHECK(stuckResult.ErrorKind == EditorCommandError::Failed);
		CHECK(stuckResult.Error.find("Stuck") != std::string::npos);
		CHECK(Snapshot(context) == withStuck);
		CHECK(context.GetUndoStack().GetHistory().size() == 1);
	}
}

namespace
{

	// The editor's Scene view with a cube at the camera's target (its mesh's bounds are what the raycast hits without a GPU).
	class CursorRig
	{
	public:
		CursorRig()
			: m_Editor(ImGuiHarness::Specification { ImVec2(1920.0f, 1080.0f), 1.0f }, WithFeatureProject("EditorCursor"))
		{
			m_Editor.Frames(2);
			m_Target = m_Editor.Context().GetViewport().GetCamera().GetTarget();
			const nlohmann::json created = m_Editor.Run("entity.create", { { "name", "Cube" },
				{ "components", { { "Transform", { { "Translation", { m_Target.x, m_Target.y, m_Target.z } }, { "Scale", { 2.0, 2.0, 2.0 } } } } } } });
			const std::optional<UUID> id = UUIDFromJson(created["id"]);
			REQUIRE(id);
			m_Cube = *id;
			Entity cube = m_Editor.Context().GetActiveScene()->GetEntityByUUID(m_Cube);
			cube.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
			cube.MarkModified<MeshRendererComponent>();
			m_Panel = m_Editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
			REQUIRE(m_Panel);
			for (const Scope<ViewportTool>& tool : m_Panel->GetTools())
			{
				if (ViewportCursorTool* cursor = dynamic_cast<ViewportCursorTool*>(tool.get()))
					m_Tool = cursor;
			}
			REQUIRE(m_Tool);
			EditorCamera& camera = m_Editor.Context().GetViewport().GetCamera();
			camera.SetTarget(m_Target);
			camera.SetOrientation(20.0f, -30.0f);
			m_Editor.Frames(2);
			m_Editor.Context().GetUndoStack().Clear();
		}

		HarnessEditor& GetEditor() { return m_Editor; }
		EditorContext& GetContext() { return m_Editor.Context(); }
		ViewportCursorTool& GetTool() { return *m_Tool; }
		UUID GetCube() const { return m_Cube; }
		const glm::vec3& GetTarget() const { return m_Target; }

		glm::vec2 ToScreen(const glm::vec3& point)
		{
			const ViewportImageArea& image = m_Panel->GetImageArea();
			const glm::uvec2 pixels = image.GetPixelSize();
			const std::optional<ViewportView> view = ResolveSceneView(m_Editor.Context(), static_cast<float>(pixels.x) / static_cast<float>(pixels.y));
			REQUIRE(view);
			const glm::vec4 clip = view->Camera.Projection * view->Camera.View * glm::vec4(point, 1.0f);
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return image.Min + glm::vec2((ndc.x * 0.5f + 0.5f) * image.Size.x, (0.5f - ndc.y * 0.5f) * image.Size.y);
		}

		void MoveMouse(const glm::vec2& position)
		{
			m_Editor.Harness.MoveMouse(ImVec2(position.x, position.y));
			m_Editor.Frames(1);
		}

		// Shift and the right button pressed at a point, moved by `move` and released.
		void ShiftRightClick(const glm::vec2& position, const glm::vec2& move = glm::vec2(0.0f))
		{
			MoveMouse(position);
			m_Editor.Harness.SetKey(ImGuiMod_Shift, true);
			m_Editor.Frames(1);
			m_Editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
			m_Editor.Frames(1);
			if (move != glm::vec2(0.0f))
			{
				for (int step = 1; step <= 4; step++)
					MoveMouse(position + move * (static_cast<float>(step) / 4.0f));
			}
			m_Editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
			m_Editor.Frames(1);
			m_Editor.Harness.SetKey(ImGuiMod_Shift, false);
			m_Editor.Frames(2);
		}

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

		TransformComponent GetCubeTransform()
		{
			Entity cube = m_Editor.Context().GetActiveScene()->GetEntityByUUID(m_Cube);
			REQUIRE(cube);
			return cube.GetComponent<TransformComponent>();
		}

		void OpenMenu()
		{
			m_Editor.Harness.SetKey(ImGuiMod_Shift, true);
			m_Editor.Harness.SetKey(ImGuiKey_S, true);
			m_Editor.Frames(1);
			m_Editor.Harness.SetKey(ImGuiKey_S, false);
			m_Editor.Harness.SetKey(ImGuiMod_Shift, false);
			m_Editor.Frames(2);
		}

		void ClickMenuItem(std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key), " in the last frame");
			REQUIRE(item->Enabled);
			m_Editor.ClickAt(item->GetCenter());
			m_Editor.Frames(1);
		}

		// The vertices the Scene view drew last in a color (all four channels) at distances from `reach.x` to `reach.y` of a point.
		std::vector<ImDrawVert> FindVertices(ImU32 color, const glm::vec2& center, const glm::vec2& reach)
		{
			const ImGuiWindow* window = m_Editor.FindPanelWindow(EditorPanels::c_Viewport);
			REQUIRE(window);
			std::vector<ImDrawVert> vertices;
			for (const ImDrawVert& vertex : window->DrawList->VtxBuffer)
			{
				const float distance = glm::length(glm::vec2(vertex.pos.x, vertex.pos.y) - center);
				if (vertex.col == color && distance >= reach.x && distance <= reach.y)
					vertices.push_back(vertex);
			}
			return vertices;
		}
	private:
		HarnessEditor m_Editor;
		ViewportPanel* m_Panel = nullptr;
		ViewportCursorTool* m_Tool = nullptr;
		glm::vec3 m_Target { 0.0f };
		UUID m_Cube;
	};

}

TEST_SUITE("Editor.Shaping.Cursor")
{
	TEST_CASE("Without a surface a click puts the cursor on the ground within the placement's reach, else at the fallback distance")
	{
		// The surface under the mouse is the UI test's (it needs the project's meshes); here nothing is hit.
		Scene scene;
		const Ray down { glm::vec3(5.0f, 2.0f, 0.0f), glm::normalize(glm::vec3(0.0f, -1.0f, 1.0f)) };
		CHECK(Near(ViewportCursorTool::FindCursorPoint(scene, down, 3.0f), glm::vec3(5.0f, 0.0f, 2.0f)));
		// Grazing the ground 2 km away, or looking up: the fallback distance along the ray.
		const Ray grazing { glm::vec3(5.0f, 2.0f, 0.0f), glm::normalize(glm::vec3(0.0f, -1.0f, 1000.0f)) };
		CHECK(Near(ViewportCursorTool::FindCursorPoint(scene, grazing, 3.0f), grazing.Origin + grazing.Direction * 3.0f));
		const Ray up { glm::vec3(5.0f, 2.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f) };
		CHECK(Near(ViewportCursorTool::FindCursorPoint(scene, up, 3.0f), glm::vec3(5.0f, 5.0f, 0.0f)));
	}
}

TEST_SUITE("Editor.UI.Shaping")
{
	TEST_CASE("Shift and a right click put the 3D cursor on the surface under the mouse; a right drag with Shift flies instead")
	{
		CursorRig rig;
		EditorContext& context = rig.GetContext();
		CHECK_FALSE(rig.GetTool().GetDrawnPosition().has_value());

		// On the cube's top face (2 m across around the target).
		const glm::vec3 top = rig.GetTarget() + glm::vec3(0.3f, 1.0f, 0.2f);
		rig.ShiftRightClick(rig.ToScreen(top));
		const SceneCursor& cursor = context.GetSceneCursor();
		CHECK(cursor.Visible);
		// Within a few pixels' worth of the point clicked, on the face.
		CHECK(Near(cursor.Position, top, 0.1f));
		CHECK(cursor.Position.y == doctest::Approx(top.y).epsilon(1e-4));
		REQUIRE(rig.GetTool().GetDrawnPosition().has_value());
		CHECK(glm::length(*rig.GetTool().GetDrawnPosition() - rig.ToScreen(cursor.Position)) < 0.5f);
		CHECK(context.GetUndoStack().GetHistory().empty());

		// Beside the cube, on the ground plane.
		const glm::vec3 ground(rig.GetTarget().x + 4.0f, 0.0f, rig.GetTarget().z + 1.0f);
		rig.ShiftRightClick(rig.ToScreen(ground));
		CHECK(Near(context.GetSceneCursor().Position, ground, 0.1f));
		CHECK(context.GetSceneCursor().Position.y == doctest::Approx(0.0f));

		// The clicks placed the cursor and left the camera where it was (the right press is also the fly's).
		EditorCamera& camera = context.GetViewport().GetCamera();
		const glm::vec3 placed = context.GetSceneCursor().Position;
		const glm::vec3 eye = camera.GetPosition();
		CHECK(Near(camera.GetForward(), glm::normalize(rig.GetTarget() - eye), 1e-4f));

		// A drag flies the camera and leaves the cursor.
		rig.ShiftRightClick(rig.ToScreen(top), glm::vec2(120.0f, 40.0f));
		CHECK(context.GetSceneCursor().Position == placed);
		CHECK_FALSE(Near(camera.GetForward(), glm::normalize(rig.GetTarget() - eye), 1e-3f));

		// So does a flight with the keys only, the mouse held still: W flies forward, and the release places nothing.
		const glm::vec3 before = camera.GetPosition();
		rig.MoveMouse(rig.ToScreen(top));
		rig.GetEditor().Harness.SetKey(ImGuiMod_Shift, true);
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		rig.GetEditor().Frames(1);
		rig.GetEditor().Harness.SetKey(ImGuiKey_W, true);
		rig.GetEditor().Frames(6);
		rig.GetEditor().Harness.SetKey(ImGuiKey_W, false);
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		rig.GetEditor().Frames(1);
		rig.GetEditor().Harness.SetKey(ImGuiMod_Shift, false);
		rig.GetEditor().Frames(2);
		CHECK(glm::length(camera.GetPosition() - before) > 0.01f);
		CHECK(context.GetSceneCursor().Position == placed);
	}

	TEST_CASE("Shift+S during a flight flies backward faster and opens no menu")
	{
		CursorRig rig;
		EditorCamera& camera = rig.GetContext().GetViewport().GetCamera();
		rig.MoveMouse(rig.ToScreen(rig.GetTarget() + glm::vec3(5.0f, 0.0f, 0.0f)));
		const glm::vec3 eye = camera.GetPosition();
		const glm::vec3 forward = camera.GetForward();
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		rig.GetEditor().Frames(1);
		rig.GetEditor().Harness.SetKey(ImGuiMod_Shift, true);
		rig.GetEditor().Harness.SetKey(ImGuiKey_S, true);
		rig.GetEditor().Frames(6);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.CursorMenu.ToOrigin").has_value());
		rig.GetEditor().Harness.SetKey(ImGuiKey_S, false);
		rig.GetEditor().Harness.SetKey(ImGuiMod_Shift, false);
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		rig.GetEditor().Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.CursorMenu.ToOrigin").has_value());
		CHECK(glm::dot(camera.GetPosition() - eye, forward) < -0.01f);
		CHECK_FALSE(rig.GetContext().GetSceneCursor().Visible);
	}

	TEST_CASE("The cursor is drawn as a ring in the X axis's and the text's colors over a dark outline")
	{
		CursorRig rig;
		rig.GetEditor().Run("viewport.setCursor", { { "position", { rig.GetTarget().x, rig.GetTarget().y + 1.0f, rig.GetTarget().z } } });
		rig.MoveMouse(rig.ToScreen(rig.GetTarget() + glm::vec3(6.0f, 0.0f, 0.0f)));
		REQUIRE(rig.GetTool().GetDrawnPosition().has_value());
		const glm::vec2 drawn = *rig.GetTool().GetDrawnPosition();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float font = ImGui::GetFontSize();
		const float radius = font * ViewportCursorTool::c_RingRadius;
		const float thickness = font * ViewportCursorTool::c_Thickness;
		const glm::vec2 ring(radius - thickness, radius + thickness);
		CHECK(rig.FindVertices(UI::ToColorU32(colors.AxisX), drawn, ring).size() >= 8);
		CHECK(rig.FindVertices(UI::ToColorU32(colors.Text), drawn, ring).size() >= 8);
		const glm::vec2 outline(radius - thickness * ViewportCursorTool::c_OutlineWidth, radius + thickness * ViewportCursorTool::c_OutlineWidth);
		CHECK(rig.FindVertices(UI::ToColorU32(colors.Chrome, 0.85f), drawn, outline).size() >= 8);
		// The crosshair reaches past the ring.
		CHECK_FALSE(rig.FindVertices(UI::ToColorU32(colors.Text), drawn, glm::vec2(radius + thickness * 2.0f, font * ViewportCursorTool::c_CrossReach + 2.0f)).empty());
	}

	TEST_CASE("Shift+S's menu moves the cursor to the selection, the active entity and the origin, and the selection to the cursor in one step")
	{
		CursorRig rig;
		EditorContext& context = rig.GetContext();
		const nlohmann::json cube = UUIDToJson(rig.GetCube());
		rig.GetEditor().Run("selection.set", { { "entities", { cube } } });
		rig.MoveMouse(rig.ToScreen(rig.GetTarget() + glm::vec3(5.0f, 0.0f, 0.0f)));

		// Opening the menu shows the hidden cursor (at the origin): the menu is about where it is.
		REQUIRE_FALSE(context.GetSceneCursor().Visible);
		rig.OpenMenu();
		CHECK(context.GetSceneCursor().Visible);
		CHECK(context.GetSceneCursor().Position == glm::vec3(0.0f));
		rig.ClickMenuItem("Viewport.CursorMenu.ToSelected");
		CHECK(Near(context.GetSceneCursor().Position, rig.GetTarget()));
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.CursorMenu.ToSelected").has_value());

		rig.OpenMenu();
		rig.ClickMenuItem("Viewport.CursorMenu.ToOrigin");
		CHECK(context.GetSceneCursor().Position == glm::vec3(0.0f));

		rig.OpenMenu();
		rig.ClickMenuItem("Viewport.CursorMenu.ToActive");
		CHECK(Near(context.GetSceneCursor().Position, rig.GetTarget()));

		// The cursor somewhere else, and the cube moved there: one undo step, which puts it back.
		rig.GetEditor().Run("viewport.setCursor", { { "position", { 3.0, 0.5, -2.0 } } });
		context.GetUndoStack().Clear();
		rig.OpenMenu();
		rig.ClickMenuItem("Viewport.CursorMenu.SelectionToCursor");
		Entity entity = context.GetActiveScene()->GetEntityByUUID(rig.GetCube());
		CHECK(Near(entity.GetComponent<TransformComponent>().Translation, glm::vec3(3.0f, 0.5f, -2.0f)));
		const std::vector<std::string> history = context.GetUndoStack().GetHistory();
		REQUIRE(history.size() == 1);
		CHECK(history[0] == "Move 'Cube'");
		REQUIRE(context.Undo());
		CHECK(Near(entity.GetComponent<TransformComponent>().Translation, rig.GetTarget()));

		// Two entities moved together: their middle onto the cursor, their offset kept, one step.
		const nlohmann::json other = rig.GetEditor().Run("entity.create", { { "name", "Other" },
			{ "components", { { "Transform", { { "Translation", { rig.GetTarget().x + 2.0, rig.GetTarget().y, rig.GetTarget().z } } } } } } });
		rig.GetEditor().Run("selection.set", { { "entities", { cube, other["id"] } } });
		context.GetUndoStack().Clear();
		rig.OpenMenu();
		rig.ClickMenuItem("Viewport.CursorMenu.SelectionToCursorKeepOffset");
		const glm::vec3 cubeAt = entity.GetComponent<TransformComponent>().Translation;
		const glm::vec3 otherAt = context.GetActiveScene()->GetEntityByUUID(*UUIDFromJson(other["id"])).GetComponent<TransformComponent>().Translation;
		CHECK(Near((cubeAt + otherAt) * 0.5f, glm::vec3(3.0f, 0.5f, -2.0f)));
		CHECK(Near(otherAt - cubeAt, glm::vec3(2.0f, 0.0f, 0.0f)));
		REQUIRE(context.GetUndoStack().GetHistory().size() == 1);
		REQUIRE(context.Undo());
		CHECK(Near(entity.GetComponent<TransformComponent>().Translation, rig.GetTarget()));
		rig.GetEditor().Run("selection.set", { { "entities", { cube } } });

		// Without a selection the items that need one are disabled (the mouse back over the view: the last item clicked may
		// lie over the panel beside it).
		rig.GetEditor().Run("selection.set", { { "entities", nlohmann::json::array() } });
		rig.MoveMouse(rig.ToScreen(rig.GetTarget() + glm::vec3(5.0f, 0.0f, 0.0f)));
		rig.OpenMenu();
		REQUIRE(UI::ItemProbe::Find("Viewport.CursorMenu.ToSelected").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.CursorMenu.ToSelected")->Enabled);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.CursorMenu.SelectionToCursor")->Enabled);
		CHECK(UI::ItemProbe::Find("Viewport.CursorMenu.ToOrigin")->Enabled);
	}

	TEST_CASE("Shift+S's Cursor to Grid, Selection to Grid and Selection to Active move the cursor and the selection exactly")
	{
		CursorRig rig;
		EditorContext& context = rig.GetContext();
		context.GetViewport().GetToolSettings().TranslateSnap = 0.5f;
		const nlohmann::json cube = UUIDToJson(rig.GetCube());
		rig.MoveMouse(rig.ToScreen(rig.GetTarget() + glm::vec3(5.0f, 0.0f, 0.0f)));

		rig.GetEditor().Run("viewport.setCursor", { { "position", { 1.3, 0.2, -2.8 } } });
		rig.OpenMenu();
		rig.ClickMenuItem("Viewport.CursorMenu.ToGrid");
		CHECK(context.GetSceneCursor().Position == glm::vec3(1.5f, 0.0f, -3.0f));
		CHECK(context.GetUndoStack().GetHistory().empty());

		// Two entities off the grid, the cube active: Selection to Grid puts each origin on its own grid point, one step.
		const nlohmann::json other = rig.GetEditor().Run("entity.create", { { "name", "Other" },
			{ "components", { { "Transform", { { "Translation", { 4.1, 0.7, -1.3 } } } } } } });
		const UUID otherId = *UUIDFromJson(other["id"]);
		Entity cubeEntity = context.GetActiveScene()->GetEntityByUUID(rig.GetCube());
		cubeEntity.GetComponent<TransformComponent>().Translation = glm::vec3(0.2f, 1.3f, 0.6f);
		cubeEntity.MarkModified<TransformComponent>();
		rig.GetEditor().Run("selection.set", { { "entities", { other["id"], cube } } });
		REQUIRE(context.GetPrimarySelection().GetUUID() == rig.GetCube());
		context.GetUndoStack().Clear();
		rig.MoveMouse(rig.ToScreen(rig.GetTarget() + glm::vec3(5.0f, 0.0f, 0.0f)));
		rig.OpenMenu();
		rig.ClickMenuItem("Viewport.CursorMenu.SelectionToGrid");
		Entity otherEntity = context.GetActiveScene()->GetEntityByUUID(otherId);
		CHECK(otherEntity.GetComponent<TransformComponent>().Translation == glm::vec3(4.0f, 0.5f, -1.5f));
		CHECK(cubeEntity.GetComponent<TransformComponent>().Translation == glm::vec3(0.0f, 1.5f, 0.5f));
		REQUIRE(context.GetUndoStack().GetHistory().size() == 1);
		REQUIRE(context.Undo());
		CHECK(cubeEntity.GetComponent<TransformComponent>().Translation == glm::vec3(0.2f, 1.3f, 0.6f));

		// Selection to Active: the others to the active entity's origin; the active one stays.
		context.GetUndoStack().Clear();
		rig.MoveMouse(rig.ToScreen(rig.GetTarget() + glm::vec3(5.0f, 0.0f, 0.0f)));
		rig.OpenMenu();
		rig.ClickMenuItem("Viewport.CursorMenu.SelectionToActive");
		CHECK(Near(otherEntity.GetComponent<TransformComponent>().Translation, glm::vec3(0.2f, 1.3f, 0.6f)));
		CHECK(cubeEntity.GetComponent<TransformComponent>().Translation == glm::vec3(0.2f, 1.3f, 0.6f));
		REQUIRE(context.GetUndoStack().GetHistory().size() == 1);
		CHECK(context.GetUndoStack().GetHistory()[0] == "Move 'Other'");

		// One entity selected: nothing else to bring to it.
		rig.GetEditor().Run("selection.set", { { "entities", { cube } } });
		rig.MoveMouse(rig.ToScreen(rig.GetTarget() + glm::vec3(5.0f, 0.0f, 0.0f)));
		rig.OpenMenu();
		REQUIRE(UI::ItemProbe::Find("Viewport.CursorMenu.SelectionToActive").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.CursorMenu.SelectionToActive")->Enabled);
		CHECK(UI::ItemProbe::Find("Viewport.CursorMenu.SelectionToGrid")->Enabled);
		CHECK(UI::ItemProbe::Find("Viewport.CursorMenu.ToGrid")->Enabled);
	}

	TEST_CASE("The toolbar's 3D Cursor pivot: S X 2 Enter doubles the cube along X around the cursor a Shift+right click placed")
	{
		CursorRig rig;
		EditorContext& context = rig.GetContext();
		HarnessEditor& editor = rig.GetEditor();
		editor.Run("preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection },
			{ "value", { { EditorKeymapSettings::c_PresetField, EditorKeymap::c_BlenderPreset } } } });
		editor.Run("selection.set", { { "entities", { UUIDToJson(rig.GetCube()) } } });
		const glm::vec3 target = rig.GetTarget();

		// The cursor on the cube's top face, off its middle along X.
		rig.ShiftRightClick(rig.ToScreen(target + glm::vec3(0.6f, 1.0f, 0.2f)));
		REQUIRE(context.GetSceneCursor().Visible);
		const glm::vec3 cursor = context.GetSceneCursor().Position;
		REQUIRE(std::abs(cursor.x - target.x) > 0.3f);

		REQUIRE(editor.Click("Toolbar.Pivot"));
		REQUIRE(editor.Click("Toolbar.Pivot.Cursor"));
		editor.Frames(2);
		CHECK(context.GetViewport().GetToolSettings().Pivot == TransformPivot::Cursor);
		CHECK(editor.Run("viewport.getSettings")["pivot"] == "Cursor");

		context.GetUndoStack().Clear();
		rig.MoveMouse(rig.ToScreen(target + glm::vec3(3.0f, 0.0f, 0.0f)));
		rig.Tap(ImGuiKey_S);
		rig.Tap(ImGuiKey_X);
		editor.Harness.TypeText("2");
		editor.Frames(2);
		rig.Tap(ImGuiKey_Enter);
		// The cube's point at the cursor's X stays: its middle goes twice as far from the cursor along X, and only X grows.
		const TransformComponent scaled = rig.GetCubeTransform();
		CHECK(scaled.Translation.x == doctest::Approx(cursor.x + 2.0f * (target.x - cursor.x)).epsilon(1e-4));
		CHECK(scaled.Translation.y == doctest::Approx(target.y));
		CHECK(scaled.Translation.z == doctest::Approx(target.z));
		CHECK(Near(scaled.Scale, glm::vec3(4.0f, 2.0f, 2.0f)));
		CHECK(context.GetUndoStack().GetHistory().size() == 1);
	}

	TEST_CASE("Each scene gets its own cursor back when it opens again; a new scene starts with it hidden")
	{
		CursorRig rig;
		EditorContext& context = rig.GetContext();
		HarnessEditor& editor = rig.GetEditor();
		editor.Run("scene.open", { { "scene", "Scenes/Feature.stscene" }, { "force", true } });
		editor.Frames(2);
		editor.Run("viewport.setCursor", { { "position", { 1.0, 2.0, 3.0 } } });

		editor.Run("scene.new", { { "force", true } });
		editor.Frames(2);
		CHECK_FALSE(context.GetSceneCursor().Visible);
		CHECK(context.GetSceneCursor().Position == glm::vec3(0.0f));
		editor.Run("viewport.setCursor", { { "position", { 5.0, 0.0, -4.0 } } });
		editor.Run("scene.saveAs", { { "path", "Scenes/Second.stscene" } });

		editor.Run("scene.open", { { "scene", "Scenes/Feature.stscene" }, { "force", true } });
		editor.Frames(2);
		REQUIRE(context.GetSceneCursor().Visible);
		CHECK(context.GetSceneCursor().Position == glm::vec3(1.0f, 2.0f, 3.0f));
		editor.Run("scene.open", { { "scene", "Scenes/Second.stscene" }, { "force", true } });
		editor.Frames(2);
		REQUIRE(context.GetSceneCursor().Visible);
		CHECK(context.GetSceneCursor().Position == glm::vec3(5.0f, 0.0f, -4.0f));
	}

	TEST_CASE("The Hierarchy's Create menu and the view's right click put a new cube on the shown cursor, upright whatever the cursor's turn")
	{
		CursorRig rig;
		EditorContext& context = rig.GetContext();
		HarnessEditor& editor = rig.GetEditor();
		// A cursor turned on its side (as Cursor to Active leaves it after a tilted entity).
		const glm::vec3 cursor(4.0f, 1.0f, -3.0f);
		editor.Run("viewport.setCursor", { { "position", { cursor.x, cursor.y, cursor.z } }, { "rotation", { 0.0, 0.0, 90.0 } } });
		editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		context.GetUndoStack().Clear();

		REQUIRE(editor.Click("Hierarchy.Create"));
		REQUIRE(editor.Click("Create.Cube"));
		editor.Frames(2);
		Entity fromHierarchy = context.GetPrimarySelection();
		REQUIRE(fromHierarchy);
		CHECK(Near(fromHierarchy.GetComponent<TransformComponent>().Translation, cursor + glm::vec3(0.0f, 0.5f, 0.0f), 1e-3f));
		CHECK(context.GetUndoStack().GetHistory().size() == 1);

		// A right click without a move in the view, nothing selected: the Create menu, at the same place.
		editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		rig.MoveMouse(rig.ToScreen(rig.GetTarget() + glm::vec3(5.0f, -1.0f, 0.0f)));
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Create.Cube").has_value());
		REQUIRE(editor.Click("Create.Cube"));
		editor.Frames(2);
		Entity fromView = context.GetPrimarySelection();
		REQUIRE(fromView);
		CHECK(fromView.GetUUID() != fromHierarchy.GetUUID());
		CHECK(Near(fromView.GetComponent<TransformComponent>().Translation, cursor + glm::vec3(0.0f, 0.5f, 0.0f), 1e-3f));
		CHECK(context.GetUndoStack().GetHistory().size() == 2);
	}

	TEST_CASE("Create > Planar Reflection lies on the face under the mouse, else on the selected mesh, and is selected")
	{
		CursorRig rig;
		EditorContext& context = rig.GetContext();
		HarnessEditor& editor = rig.GetEditor();
		const glm::vec3 room = rig.GetTarget() + glm::vec3(40.0f, 0.0f, 0.0f);
		const auto box = [&editor, &room](const char* name, const glm::vec3& low, const glm::vec3& high)
		{
			const glm::vec3 center = room + 0.5f * (low + high);
			const glm::vec3 size = high - low;
			return editor.Run("entity.create", { { "name", name }, { "components", {
				{ "Transform", { { "Translation", { center.x, center.y, center.z } }, { "Scale", { size.x, size.y, size.z } } } },
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } })["id"];
		};
		const nlohmann::json floor = box("Floor", { -3.0f, -0.2f, -3.0f }, { 3.0f, 0.0f, 3.0f });
		const nlohmann::json wall = box("North", { -3.0f, 0.0f, -3.2f }, { 3.0f, 3.0f, -3.0f });
		const glm::vec3 eye = room + glm::vec3(0.0f, 2.0f, 8.0f);
		const glm::vec3 look = room + glm::vec3(0.0f, 1.0f, 0.0f);
		editor.Run("camera.set", { { "position", { eye.x, eye.y, eye.z } }, { "target", { look.x, look.y, look.z } } });
		constexpr size_t c_NoStep = 0;
		// Runs the item of the open menu to its end, which may take frames; what it made or found is selected.
		const auto finish = [&](size_t steps)
		{
			const size_t before = context.GetUndoStack().GetPosition();
			rig.ClickMenuItem("Create.Planar Reflection");
			REQUIRE(editor.FramesUntil([&]() { return editor.Layer->GetCommandRunner().GetPendingCount() == 0; }));
			CHECK(context.GetUndoStack().GetPosition() == before + steps);
			const Entity plane = context.GetPrimarySelection();
			REQUIRE(plane);
			REQUIRE(plane.HasComponent<PlanarReflectionComponent>());
			PlanarReflectionOrder::Plane shape;
			REQUIRE(PlanarReflectionOrder::MakePlane(plane.GetScene()->GetWorldTransform(plane), plane.GetComponent<PlanarReflectionComponent>().Size, shape));
			REQUIRE(plane.GetParent());
			return std::make_pair(UUIDToJson(plane.GetParent().GetUUID()), shape);
		};
		const auto create = [&](const glm::vec3& point, size_t steps = 1)
		{
			editor.Frames(2);
			rig.MoveMouse(rig.ToScreen(point));
			// Shift+A, as in Blender: a right click over a selected entity opens the entity's menu.
			editor.Harness.SetKey(ImGuiMod_Shift, true);
			editor.Harness.SetKey(ImGuiKey_A, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_A, false);
			editor.Harness.SetKey(ImGuiMod_Shift, false);
			editor.Frames(2);
			return finish(steps);
		};

		// Nothing selected: the floor under the mouse, whole.
		editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		const auto [onFloor, floorPlane] = create(room + glm::vec3(1.0f, 0.0f, 0.0f));
		CHECK(onFloor == floor);
		CHECK(floorPlane.Normal.y > 0.999f);
		CHECK(glm::length(floorPlane.HalfX) == doctest::Approx(3.0f));
		CHECK(glm::length(floorPlane.HalfZ) == doctest::Approx(3.0f));
		CHECK(glm::vec3(floorPlane.Center).y == doctest::Approx(room.y));
		const UUID first = context.GetPrimarySelection().GetUUID();
		// The wall selected and the mouse on the floor: the surface pointed at is meant. It has its mirror, which is selected again.
		editor.Run("selection.set", { { "entities", { wall } } });
		create(room + glm::vec3(-1.0f, 0.0f, 0.5f), c_NoStep);
		CHECK(context.GetPrimarySelection().GetUUID() == first);
		REQUIRE_FALSE(context.GetNotifications().GetActive().empty());
		CHECK(context.GetNotifications().GetActive().back().Title == "Already a Planar Reflection");
		// The mouse on the floor's near edge, which is narrow: that face.
		const auto [onEdge, edgePlane] = create(room + glm::vec3(0.2f, -0.1f, 3.0f));
		CHECK(onEdge == floor);
		CHECK(edgePlane.Normal.z > 0.999f);
		// Over the sky, nothing selected: the surface under the middle of the view, not a rectangle in the air.
		editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		create(room + glm::vec3(0.0f, 5.0f, -3.0f), c_NoStep);
		CHECK(context.GetPrimarySelection().GetUUID() == first);

		// From the Hierarchy no surface is pointed at: the selected mesh, its large face toward the camera.
		editor.Run("selection.set", { { "entities", { wall } } });
		editor.Frames(2);
		REQUIRE(editor.Click("Hierarchy.Create"));
		editor.Frames(2);
		const auto [onWall, wallPlane] = finish(1);
		CHECK(onWall == wall);
		CHECK(wallPlane.Normal.z > 0.999f);
		CHECK(glm::vec3(wallPlane.Center).z == doctest::Approx(room.z - 3.0f));

		// Create Child: on the mesh whose menu it is; under an entity without one a rectangle of the default size.
		const nlohmann::json table = box("Table", { -1.0f, 0.0f, -1.0f }, { 1.0f, 0.8f, 1.0f });
		const nlohmann::json group = editor.Run("entity.create", { { "name", "Group" } })["id"];
		const auto createChild = [&](const nlohmann::json& parent)
		{
			editor.Run("selection.set", { { "entities", { parent } } });
			editor.Frames(2);
			rig.MoveMouse(rig.ToScreen(room + glm::vec3(2.0f, 0.0f, 1.0f)));
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
			editor.Frames(2);
			rig.ClickMenuItem("ViewportMenu.CreateChild");
			REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Create.Planar Reflection").has_value(); }));
			return finish(1);
		};
		const auto [onTable, tablePlane] = createChild(table);
		CHECK(onTable == table);
		CHECK(glm::vec3(tablePlane.Center).y >= room.y);
		CHECK(glm::length(tablePlane.HalfX) == doctest::Approx(1.0f));
		const auto [inGroup, groupPlane] = createChild(group);
		CHECK(inGroup == group);
		CHECK(context.GetPrimarySelection().GetComponent<PlanarReflectionComponent>().Size == PlanarReflectionComponent().Size);
		CHECK(glm::length(groupPlane.HalfX) == doctest::Approx(5.0f));
	}

	TEST_CASE("The view's right click makes a Room Probe a meter off the wall under the mouse; playing disables it")
	{
		CursorRig rig;
		EditorContext& context = rig.GetContext();
		HarnessEditor& editor = rig.GetEditor();
		// A closed room of 6 x 3 x 6 m inside, far from the rig's cube, the camera in it facing its north wall.
		const glm::vec3 room = rig.GetTarget() + glm::vec3(40.0f, 0.0f, 0.0f);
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
		const glm::vec3 eye = room + glm::vec3(0.5f, 1.5f, 2.0f);
		const glm::vec3 wall = room + glm::vec3(0.5f, 1.2f, -3.0f);
		editor.Run("camera.set", { { "position", { eye.x, eye.y, eye.z } }, { "target", { wall.x, wall.y, wall.z } } });
		editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		editor.Frames(2);
		REQUIRE_FALSE(context.GetSceneCursor().Visible);
		const size_t before = context.GetUndoStack().GetPosition();

		rig.MoveMouse(rig.ToScreen(wall));
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(2);
		rig.ClickMenuItem("Create.Room Probe");
		editor.Frames(2);
		// lighting.addRoomProbe a meter off the wall along its normal (toward the camera), fitted to the room and selected.
		const auto& journal = context.GetJournal().GetEntries();
		const auto added = std::find_if(journal.rbegin(), journal.rend(), [](const CommandJournalEntry& entry)
		{
			return !entry.Event && entry.Command == "lighting.addRoomProbe";
		});
		REQUIRE(added != journal.rend());
		CHECK(added->Source == CommandSource::UI);
		const glm::vec3 position = ReadVec3(added->Parameters["position"]);
		CHECK(Near(position, wall + glm::vec3(0.0f, 0.0f, 1.0f), 0.02f));
		CHECK(context.GetUndoStack().GetPosition() == before + 1);
		const Entity probe = context.GetPrimarySelection();
		REQUIRE(probe);
		CHECK(probe.GetName() == "Room Probe");
		REQUIRE(probe.HasComponent<ReflectionProbeComponent>());
		CHECK(probe.GetComponent<TransformComponent>().Translation.z == doctest::Approx(room.z).epsilon(0.01));

		// While playing the item shows, disabled: Room Probe bakes the edited scene.
		editor.Run("play.start", { { "build", false } });
		REQUIRE(context.IsPlaying());
		editor.Frames(1);
		REQUIRE(editor.Click("Hierarchy.Create"));
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find("Create.Room Probe");
		REQUIRE(item.has_value());
		CHECK_FALSE(item->Enabled);
		const size_t entries = journal.size();
		editor.ClickAt(item->GetCenter());
		editor.Frames(2);
		CHECK(journal.size() == entries);
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(1);
		editor.Run("play.stop");
	}

	TEST_CASE("The view's right click lays a new Decal flat on the wall under the mouse, projecting into it")
	{
		CursorRig rig;
		EditorContext& context = rig.GetContext();
		HarnessEditor& editor = rig.GetEditor();
		// A wall facing +Z far from the rig's cube, the camera in front of it.
		const glm::vec3 wallCenter = rig.GetTarget() + glm::vec3(40.0f, 1.5f, -3.1f);
		editor.Run("entity.create", { { "name", "Wall" }, { "components", {
			{ "Transform", { { "Translation", { wallCenter.x, wallCenter.y, wallCenter.z } }, { "Scale", { 6.0, 3.0, 0.2 } } } },
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
		const glm::vec3 eye = wallCenter + glm::vec3(0.5f, 0.0f, 5.0f);
		const glm::vec3 spot = wallCenter + glm::vec3(0.5f, -0.3f, 0.1f);
		editor.Run("camera.set", { { "position", { eye.x, eye.y, eye.z } }, { "target", { spot.x, spot.y, spot.z } } });
		editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		editor.Frames(2);
		REQUIRE_FALSE(context.GetSceneCursor().Visible);
		const size_t before = context.GetUndoStack().GetPosition();

		rig.MoveMouse(rig.ToScreen(spot));
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(2);
		rig.ClickMenuItem("Create.Decal");
		editor.Frames(2);
		CHECK(context.GetUndoStack().GetPosition() == before + 1);
		const Entity decal = context.GetPrimarySelection();
		REQUIRE(decal);
		CHECK(decal.GetName() == "Decal");
		REQUIRE(decal.HasComponent<DecalComponent>());
		const TransformComponent& transform = decal.GetComponent<TransformComponent>();
		// Its box centered on the wall's face under the mouse, its +Y out of the wall (toward the camera).
		CHECK(Near(transform.Translation, spot, 0.02f));
		CHECK(Near(transform.Rotation * glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f), 1e-3f));
	}
}
