#include <doctest/doctest.h>

#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/ModalTransform.h"
#include "Editor/SceneCursor.h"
#include "Editor/TransformEdit.h"
#include "Editor/TransformSnap.h"
#include "Editor/ViewportToolSettings.h"
#include "TestHelpers.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Math/Math.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/matrix_transform.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// An image of 400 x 300 units at (100, 50), as the modal transform's tests use.
	constexpr glm::vec2 c_ImageMin(100.0f, 50.0f);
	constexpr glm::vec2 c_ImageSize(400.0f, 300.0f);
	constexpr float c_Radius = 12.0f;

	struct SnapHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		SceneCamera Camera;
		ModalTransformView View;

		// An empty project, seen in perspective from `eye`.
		explicit SnapHarness(const std::string& name, const glm::vec3& eye = glm::vec3(4.0f, 6.0f, 12.0f), const glm::vec3& target = glm::vec3(1.5f, 0.0f, 0.0f))
		{
			const std::filesystem::path directory = CreateTemporaryDirectory(name) / "Game";
			Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
			Look(eye, target);
		}

		void Look(const glm::vec3& eye, const glm::vec3& target)
		{
			Camera.Position = eye;
			Camera.View = glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f));
			Camera.Projection = Math::PerspectiveReverseZ(glm::radians(50.0f), c_ImageSize.x / c_ImageSize.y, 0.1f, 500.0f);
			View.View = Camera.View;
			View.Projection = Camera.Projection;
			View.ImageMin = c_ImageMin;
			View.ImageSize = c_ImageSize;
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			EditorCommandResult result = Commands.Execute(Context, name, parameters);
			INFO(name, ": ", result.Error);
			REQUIRE(result.Success);
			REQUIRE_FALSE(result.IsPending());
			return result.Value;
		}

		Scene& GetScene() { return *Context.GetActiveScene(); }

		// A built-in cube, placed, turned (degrees) and scaled.
		Entity CreateCube(const std::string& name, const glm::vec3& position, const glm::vec3& rotation = glm::vec3(0.0f), const glm::vec3& scale = glm::vec3(1.0f))
		{
			const nlohmann::json parameters = { { "name", name }, { "components", {
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } },
				{ "Transform", { { "Translation", { position.x, position.y, position.z } }, { "Rotation", { rotation.x, rotation.y, rotation.z } },
					{ "Scale", { scale.x, scale.y, scale.z } } } } } } };
			const std::string id = Run("entity.create", parameters)["id"].get<std::string>();
			return GetScene().GetEntityByUUID(*UUIDFromJson(id));
		}

		// Where a world point shows on the screen (the image's units, as the mouse is).
		glm::vec2 ToScreen(const glm::vec3& point) const
		{
			const glm::vec4 clip = Camera.Projection * Camera.View * glm::vec4(point, 1.0f);
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return c_ImageMin + glm::vec2((ndc.x * 0.5f + 0.5f) * c_ImageSize.x, (0.5f - ndc.y * 0.5f) * c_ImageSize.y);
		}

		SnapRequest MakeRequest(const glm::vec2& mouse, SnapTargets targets)
		{
			SnapRequest request;
			request.View = { &Camera, c_ImageSize };
			request.Point = mouse - c_ImageMin;
			request.RadiusPixels = c_Radius;
			request.Targets = targets;
			request.Visibility = Context.GetViewport().GetVisibility().GetViewFilter(1);
			const SceneCursor& cursor = Context.GetSceneCursor();
			if (cursor.Visible)
				request.Cursor = cursor.Position;
			return request;
		}
	};

	std::array<glm::vec3, 8> Corners(const Scene& scene, Entity entity)
	{
		const glm::mat4 world = scene.GetWorldTransform(entity);
		std::array<glm::vec3, 8> corners;
		for (uint32_t corner = 0; corner < 8; corner++)
		{
			const glm::vec3 local(corner & 1 ? 0.5f : -0.5f, corner & 2 ? 0.5f : -0.5f, corner & 4 ? 0.5f : -0.5f);
			corners[corner] = glm::vec3(world * glm::vec4(local, 1.0f));
		}
		return corners;
	}

	// The distance from a point to the nearest corner of an entity's cube.
	float NearestCornerDistance(const Scene& scene, Entity entity, const glm::vec3& point)
	{
		float best = std::numeric_limits<float>::max();
		for (const glm::vec3& corner : Corners(scene, entity))
			best = std::min(best, glm::distance(corner, point));
		return best;
	}

	glm::vec3 Position(const Scene& scene, Entity entity)
	{
		return glm::vec3(scene.GetWorldTransform(entity)[3]);
	}

	void Update(EditorContext& context, ModalTransform& transform, const glm::vec2& mouse, const ModalSnapElements* elements)
	{
		std::string error;
		REQUIRE_MESSAGE(transform.Update(context, mouse, true, false, &error, elements), error);
	}

}

TEST_SUITE("Editor.Shaping.Snap")
{
	TEST_CASE("G with Vertex and Closest lands the cube's nearest corner exactly on the other cube's corner, as one undo step")
	{
		SnapHarness harness("SnapVertex");
		Scene& scene = harness.GetScene();
		Entity moved = harness.CreateCube("Moved", glm::vec3(0.0f));
		Entity other = harness.CreateCube("Other", glm::vec3(3.0f, 0.2f, 1.0f), glm::vec3(0.0f, 20.0f, 0.0f));
		harness.Context.Select(moved.GetUUID());
		const size_t steps = harness.Context.GetUndoStack().GetHistory().size();
		// The other cube's top corner toward the camera, and the mouse a few units beside it.
		const std::array<glm::vec3, 8> targets = Corners(scene, other);
		glm::vec3 target = targets[0];
		for (const glm::vec3& corner : targets)
		{
			if (corner.y > 0.6f && glm::distance(corner, harness.Camera.Position) < glm::distance(target, harness.Camera.Position))
				target = corner;
		}

		std::optional<ModalTransform> grab = ModalTransform::Begin(harness.Context, GizmoOperation::Translate, harness.View, harness.ToScreen(glm::vec3(0.0f)));
		REQUIRE(grab);
		const glm::vec2 mouse = harness.ToScreen(target) + glm::vec2(3.0f, -2.0f);
		ModalSnapElements elements { harness.MakeRequest(mouse, { SnapTarget::Increment, SnapTarget::Vertex }), SnapBase::Closest, false };
		Update(harness.Context, *grab, mouse, &elements);
		REQUIRE(grab->GetSnapHit());
		CHECK(grab->GetSnapHit()->Target == SnapTarget::Vertex);
		CHECK(grab->GetSnapHit()->HitEntity == other);
		CHECK(NearestCornerDistance(scene, moved, target) < 1e-5f);
		CHECK(grab->GetHeader().ends_with("| vertex"));
		grab->Confirm(harness.Context);
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == steps + 1);

		// Away from every element, the step rounds the move again (Increment is in the set).
		std::optional<ModalTransform> again = ModalTransform::Begin(harness.Context, GizmoOperation::Translate, harness.View, harness.ToScreen(glm::vec3(0.0f)));
		REQUIRE(again);
		const glm::vec3 start = Position(scene, moved);
		const glm::vec2 far = harness.ToScreen(glm::vec3(-2.0f, 0.0f, 3.0f));
		elements.Request = harness.MakeRequest(far, { SnapTarget::Increment, SnapTarget::Vertex });
		Update(harness.Context, *again, far, &elements);
		CHECK_FALSE(again->GetSnapHit());
		const glm::vec3 offset = Position(scene, moved) - start;
		for (int axis = 0; axis < 3; axis++)
			CHECK(std::abs(offset[axis] / 0.5f - std::round(offset[axis] / 0.5f)) < 1e-4f);
		CHECK_FALSE(again->GetHeader().ends_with("| vertex"));
		again->Cancel(harness.Context);
	}

	TEST_CASE("Without a step a move follows the mouse until an element is near; Edge Center lands the closest corner on the midpoint")
	{
		SnapHarness harness("SnapEdgeCenter");
		Scene& scene = harness.GetScene();
		Entity moved = harness.CreateCube("Moved", glm::vec3(0.0f));
		harness.CreateCube("Other", glm::vec3(3.0f, 0.0f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f, 1.0f, 2.0f));
		harness.Context.Select(moved.GetUUID());
		// The midpoint of the other block's top edge toward the camera, along X.
		const glm::vec3 midpoint(3.0f, 0.5f, 1.0f);

		ModalTransformSteps steps;
		steps.Moves = false;
		std::optional<ModalTransform> grab = ModalTransform::Begin(harness.Context, GizmoOperation::Translate, harness.View, harness.ToScreen(glm::vec3(0.0f)), steps);
		REQUIRE(grab);
		const SnapTargets targets = { SnapTarget::EdgeCenter };
		// Nothing near: the move is the mouse's, as without snapping, not rounded.
		const glm::vec2 free = harness.ToScreen(glm::vec3(-1.37f, 0.0f, 0.0f));
		std::string error;
		REQUIRE_MESSAGE(grab->Update(harness.Context, free, false, false, &error), error);
		const glm::vec3 unsnapped = Position(scene, moved);
		CHECK(std::abs(unsnapped.x / 0.5f - std::round(unsnapped.x / 0.5f)) > 1e-3f);
		REQUIRE_MESSAGE(grab->Update(harness.Context, harness.ToScreen(glm::vec3(-0.5f, 0.0f, 0.0f)), false, false, &error), error);
		ModalSnapElements elements { harness.MakeRequest(free, targets), SnapBase::Closest, false };
		Update(harness.Context, *grab, free, &elements);
		CHECK_FALSE(grab->GetSnapHit());
		CHECK(Math::IsNearlyEqual(Position(scene, moved), unsnapped, 1e-5f));

		const glm::vec2 mouse = harness.ToScreen(midpoint) + glm::vec2(-2.0f, 2.0f);
		elements.Request = harness.MakeRequest(mouse, targets);
		Update(harness.Context, *grab, mouse, &elements);
		REQUIRE(grab->GetSnapHit());
		CHECK(grab->GetSnapHit()->Target == SnapTarget::EdgeCenter);
		CHECK(Math::IsNearlyEqual(grab->GetSnapHit()->Point, midpoint, 1e-5f));
		CHECK(NearestCornerDistance(scene, moved, midpoint) < 1e-5f);
		CHECK(grab->GetHeader().ends_with("| edge center"));
		grab->Confirm(harness.Context);
	}

	TEST_CASE("G X snaps along X only; Center, Median and Active land those points; the shown 3D cursor is a target")
	{
		SnapHarness harness("SnapConstraint");
		Scene& scene = harness.GetScene();
		Entity moved = harness.CreateCube("Moved", glm::vec3(0.0f, 0.0f, 0.0f));
		Entity second = harness.CreateCube("Second", glm::vec3(0.0f, 0.0f, -2.0f));
		harness.CreateCube("Other", glm::vec3(4.0f, 1.0f, 0.5f));
		const glm::vec3 corner(4.5f, 1.5f, 1.0f);
		harness.Context.Select(moved.GetUUID());

		std::optional<ModalTransform> grab = ModalTransform::Begin(harness.Context, GizmoOperation::Translate, harness.View, harness.ToScreen(glm::vec3(0.0f)));
		REQUIRE(grab);
		grab->ConstrainAxis(0);
		const glm::vec2 mouse = harness.ToScreen(corner);
		ModalSnapElements elements { harness.MakeRequest(mouse, { SnapTarget::Vertex }), SnapBase::Closest, false };
		Update(harness.Context, *grab, mouse, &elements);
		REQUIRE(grab->GetSnapHit());
		// The corner nearest where the mouse took it reaches the target's X (its +X or -X face, by where the mouse is); Y and Z stay.
		const glm::vec3 snapped = Position(scene, moved);
		CHECK((std::abs(snapped.x - 4.0f) < 1e-5f || std::abs(snapped.x - 5.0f) < 1e-5f));
		CHECK(snapped.y == 0.0f);
		CHECK(snapped.z == 0.0f);
		grab->Cancel(harness.Context);
		CHECK(Math::IsNearlyEqual(Position(scene, moved), glm::vec3(0.0f), 1e-6f));

		// Two cubes, the second selected last (the active one): Median lands the mean of their origins, Active the second's.
		harness.Context.Select(moved.GetUUID());
		harness.Context.Select(second.GetUUID(), true);
		for (const auto& [base, landed] : { std::pair { SnapBase::Median, glm::vec3(0.0f, 0.0f, -1.0f) }, std::pair { SnapBase::Active, glm::vec3(0.0f, 0.0f, -2.0f) },
			std::pair { SnapBase::Center, glm::vec3(0.0f, 0.0f, -1.0f) } })
		{
			CAPTURE(SnapBaseToString(base));
			std::optional<ModalTransform> both = ModalTransform::Begin(harness.Context, GizmoOperation::Translate, harness.View, harness.ToScreen(glm::vec3(0.0f)),
				{}, TransformPivot::Median);
			REQUIRE(both);
			elements = { harness.MakeRequest(mouse, { SnapTarget::Vertex }), base, false };
			Update(harness.Context, *both, mouse, &elements);
			REQUIRE(both->GetSnapHit());
			const glm::vec3 shift = corner - landed;
			CHECK(Math::IsNearlyEqual(Position(scene, moved), glm::vec3(0.0f) + shift, 1e-5f));
			CHECK(Math::IsNearlyEqual(Position(scene, second), glm::vec3(0.0f, 0.0f, -2.0f) + shift, 1e-5f));
			both->Cancel(harness.Context);
		}

		// The cursor, while it shows.
		harness.Context.Select(moved.GetUUID());
		SceneCursor& cursor = harness.Context.GetSceneCursor();
		cursor.Position = glm::vec3(-3.0f, 0.0f, 2.0f);
		const glm::vec2 atCursor = harness.ToScreen(cursor.Position);
		std::optional<ModalTransform> toCursor = ModalTransform::Begin(harness.Context, GizmoOperation::Translate, harness.View, harness.ToScreen(glm::vec3(0.0f)));
		REQUIRE(toCursor);
		elements = { harness.MakeRequest(atCursor, { SnapTarget::Cursor }), SnapBase::Active, false };
		Update(harness.Context, *toCursor, atCursor, &elements);
		CHECK_FALSE(toCursor->GetSnapHit());
		cursor.Visible = true;
		elements.Request = harness.MakeRequest(atCursor + glm::vec2(1.0f, 0.0f), { SnapTarget::Cursor });
		Update(harness.Context, *toCursor, atCursor + glm::vec2(1.0f, 0.0f), &elements);
		REQUIRE(toCursor->GetSnapHit());
		CHECK(toCursor->GetSnapHit()->Target == SnapTarget::Cursor);
		CHECK(Math::IsNearlyEqual(Position(scene, moved), cursor.Position, 1e-5f));
		toCursor->Confirm(harness.Context);
	}

	TEST_CASE("Surface with Align puts a box on a 30-degree ramp, resting on it with its up axis along the normal")
	{
		SnapHarness harness("SnapSurface", glm::vec3(0.0f, 8.0f, 10.0f), glm::vec3(0.0f));
		Scene& scene = harness.GetScene();
		Entity ramp = harness.CreateCube("Ramp", glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, 30.0f), glm::vec3(6.0f, 0.2f, 6.0f));
		Entity box = harness.CreateCube("Box", glm::vec3(0.0f, 4.0f, 0.0f), glm::vec3(0.0f, 15.0f, 0.0f));
		harness.Context.Select(box.GetUUID());
		const glm::vec3 normal = glm::normalize(glm::vec3(scene.GetWorldTransform(ramp)[1]));

		std::optional<TransformDrag> drag = TransformDrag::Begin(harness.Context, GizmoOperation::Translate, TransformPivot::Median);
		REQUIRE(drag);
		const glm::vec2 mouse = harness.ToScreen(glm::vec3(0.5f, 0.0f, 0.5f));
		const std::optional<SnapHit> hit = drag->FindSnapTarget(scene, harness.MakeRequest(mouse, { SnapTarget::Surface }));
		REQUIRE(hit);
		CHECK(hit->Target == SnapTarget::Surface);
		CHECK(hit->HitEntity == ramp);
		CHECK(Math::IsNearlyEqual(hit->Normal, normal, 1e-4f));
		const SnapMove move = drag->ResolveSnap(scene, *hit, glm::vec3(0.0f), {}, SnapBase::Closest, true);
		TransformDelta delta;
		delta.Translation = move.Translation;
		delta.Rotation = move.Rotation;
		std::string error;
		REQUIRE_MESSAGE(drag->Apply(harness.Context, delta, &error), error);
		drag->End(harness.Context);

		const glm::vec3 up = glm::normalize(glm::vec3(scene.GetWorldTransform(box)[1]));
		CHECK(glm::dot(up, normal) > 1.0f - 1e-5f);
		// Resting: its lowest corner along the normal on the surface, its center over the point.
		float lowest = std::numeric_limits<float>::max();
		for (const glm::vec3& corner : Corners(scene, box))
			lowest = std::min(lowest, glm::dot(corner - hit->Point, normal));
		CHECK(std::abs(lowest) < 1e-4f);
		const glm::vec3 fromPoint = Position(scene, box) - hit->Point;
		CHECK(glm::length(fromPoint - normal * glm::dot(fromPoint, normal)) < 1e-4f);

		// Without Align it rests turned as it was, and Active puts its origin on the point.
		std::optional<TransformDrag> plain = TransformDrag::Begin(harness.Context, GizmoOperation::Translate, TransformPivot::Median);
		REQUIRE(plain);
		const SnapMove active = plain->ResolveSnap(scene, *hit, glm::vec3(0.0f), {}, SnapBase::Active, false);
		CHECK(active.Rotation == glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
		CHECK(Math::IsNearlyEqual(Position(scene, box) + active.Translation, hit->Point, 1e-5f));
		plain->End(harness.Context);
	}

	TEST_CASE("What is moved, hidden or outside the view's filter is never a target, and the gizmo's handle keeps a snap to its axis")
	{
		SnapHarness harness("SnapExcluded");
		Scene& scene = harness.GetScene();
		Entity moved = harness.CreateCube("Moved", glm::vec3(0.0f));
		Entity child = harness.CreateCube("Child", glm::vec3(0.0f, 1.0f, 0.0f));
		scene.SetParent(child, moved);
		Entity other = harness.CreateCube("Other", glm::vec3(3.0f, 0.0f, 0.0f));
		harness.Context.Select(moved.GetUUID());
		std::optional<TransformDrag> drag = TransformDrag::Begin(harness.Context, GizmoOperation::Translate, TransformPivot::Median);
		REQUIRE(drag);
		// Its own corner and its child's are not targets.
		CHECK_FALSE(drag->FindSnapTarget(scene, harness.MakeRequest(harness.ToScreen(glm::vec3(0.5f, 0.5f, 0.5f)), { SnapTarget::Vertex })));
		CHECK_FALSE(drag->FindSnapTarget(scene, harness.MakeRequest(harness.ToScreen(glm::vec3(0.5f, 1.5f, 0.5f)), { SnapTarget::Vertex })));
		const glm::vec2 atOther = harness.ToScreen(glm::vec3(3.5f, 0.5f, 0.5f));
		REQUIRE(drag->FindSnapTarget(scene, harness.MakeRequest(atOther, { SnapTarget::Vertex })));
		// Hidden for editing: gone.
		const UUID otherID = other.GetUUID();
		harness.Context.GetViewport().GetVisibility().SetHidden(std::span<const UUID>(&otherID, 1), true);
		harness.Context.GetViewport().SyncVisibility(harness.Context);
		CHECK_FALSE(drag->FindSnapTarget(scene, harness.MakeRequest(atOther, { SnapTarget::Vertex })));
		harness.Context.GetViewport().GetVisibility().SetHidden(std::span<const UUID>(&otherID, 1), false);
		harness.Context.GetViewport().SyncVisibility(harness.Context);
		const std::optional<SnapHit> hit = drag->FindSnapTarget(scene, harness.MakeRequest(atOther, { SnapTarget::Vertex }));
		REQUIRE(hit);

		// The gizmo dragged along X (its world X handle): the snapped move keeps to X.
		drag->SetSnapTarget(hit, SnapBase::Active);
		glm::mat4 gizmo = drag->GetGizmoStart();
		gizmo[3] += glm::vec4(2.2f, 0.0f, 0.0f, 0.0f);
		std::string error;
		REQUIRE_MESSAGE(drag->Update(harness.Context, gizmo, &error), error);
		CHECK(Math::IsNearlyEqual(Position(scene, moved), glm::vec3(3.5f, 0.0f, 0.0f), 1e-5f));
		// Along X and Z (a plane handle): Y stays.
		gizmo = drag->GetGizmoStart();
		gizmo[3] += glm::vec4(2.2f, 0.0f, 0.3f, 0.0f);
		REQUIRE_MESSAGE(drag->Update(harness.Context, gizmo, &error), error);
		CHECK(Math::IsNearlyEqual(Position(scene, moved), glm::vec3(3.5f, 0.0f, 0.5f), 1e-5f));
		// Without a target the gizmo's move again.
		drag->SetSnapTarget(std::nullopt);
		REQUIRE_MESSAGE(drag->Update(harness.Context, gizmo, &error), error);
		CHECK(Math::IsNearlyEqual(Position(scene, moved), glm::vec3(2.2f, 0.0f, 0.3f), 1e-5f));
		drag->End(harness.Context);
	}

	TEST_CASE("A target found after the drag moved the selection measures it where the drag started")
	{
		SnapHarness harness("SnapMeasuredAtStart");
		Scene& scene = harness.GetScene();
		Entity moved = harness.CreateCube("Moved", glm::vec3(0.0f));
		harness.CreateCube("Other", glm::vec3(3.0f, 0.0f, 0.0f));
		harness.Context.Select(moved.GetUUID());
		std::optional<TransformDrag> drag = TransformDrag::Begin(harness.Context, GizmoOperation::Translate, TransformPivot::Median);
		REQUIRE(drag);
		TransformDelta delta;
		delta.Translation = glm::vec3(0.0f, 2.0f, 0.0f);
		std::string error;
		REQUIRE_MESSAGE(drag->Apply(harness.Context, delta, &error), error);
		const std::optional<SnapHit> hit = drag->FindSnapTarget(scene, harness.MakeRequest(harness.ToScreen(glm::vec3(3.5f, 0.5f, 0.5f)), { SnapTarget::Vertex }));
		REQUIRE(hit);
		// The source is the start's corner (0.5, 0.5, 0.5), not the moved one: the offset from the start lands it.
		const SnapMove move = drag->ResolveSnap(scene, *hit, glm::vec3(3.0f, 0.0f, 0.0f), {}, SnapBase::Closest, false);
		CHECK(Math::IsNearlyEqual(move.Source, glm::vec3(0.5f, 0.5f, 0.5f), 1e-5f));
		CHECK(Math::IsNearlyEqual(move.Translation, glm::vec3(3.0f, 0.0f, 0.0f), 1e-5f));
		drag->Cancel(harness.Context);
	}
}
