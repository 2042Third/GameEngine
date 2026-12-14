#include <doctest/doctest.h>

#include "Editor/EditorContext.h"
#include "Editor/ModalTransform.h"
#include "Editor/SceneCursor.h"

#include <Strata/Math/Math.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneSerializer.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <cmath>
#include <optional>
#include <string>

using namespace Strata;

namespace
{

	constexpr float c_Epsilon = 1e-4f;
	const std::string c_Degrees = "\xc2\xb0";

	bool Near(const glm::vec3& a, const glm::vec3& b, float epsilon = c_Epsilon)
	{
		return Math::IsNearlyEqual(a, b, epsilon);
	}

	Entity CreateEntity(Scene& scene, const std::string& name, const glm::vec3& translation, const glm::vec3& eulerDegrees = glm::vec3(0.0f),
		const glm::vec3& scale = glm::vec3(1.0f), Entity parent = {})
	{
		Entity entity = parent ? scene.CreateChildEntity(parent, name) : scene.CreateEntity(name);
		TransformComponent& transform = entity.GetComponent<TransformComponent>();
		transform.Translation = translation;
		transform.Rotation = Math::EulerDegreesToQuat(eulerDegrees);
		transform.Scale = scale;
		entity.MarkModified<TransformComponent>();
		return entity;
	}

	glm::vec3 WorldPosition(const Scene& scene, Entity entity)
	{
		return glm::vec3(scene.GetWorldTransform(entity)[3]);
	}

	// Where an entity's own axis points in the world.
	glm::vec3 WorldAxis(const Scene& scene, Entity entity, int axis)
	{
		return glm::normalize(glm::vec3(scene.GetWorldTransform(entity)[axis]));
	}

	nlohmann::json Snapshot(const EditorContext& context)
	{
		return SceneSerializer::Serialize(*context.GetEditScene())["Scene"]["Entities"];
	}

	// An image of 400 x 300 units at (100, 50): an orthographic view 40 x 30 world units across shows 10 units per world unit,
	// with the world's origin (where the camera looks) at the image's center, (300, 200).
	constexpr glm::vec2 c_ImageMin(100.0f, 50.0f);
	constexpr glm::vec2 c_ImageSize(400.0f, 300.0f);
	constexpr glm::vec2 c_Center(300.0f, 200.0f);

	// Looking at the origin from `eye`, orthographic.
	ModalTransformView Orthographic(const glm::vec3& eye, const glm::vec3& up = glm::vec3(0.0f, 1.0f, 0.0f))
	{
		ModalTransformView view;
		view.View = glm::lookAt(eye, glm::vec3(0.0f), up);
		view.Projection = Math::OrthographicReverseZ(-20.0f, 20.0f, -15.0f, 15.0f, 0.1f, 100.0f);
		view.Orthographic = true;
		view.ImageMin = c_ImageMin;
		view.ImageSize = c_ImageSize;
		return view;
	}

	ModalTransformView Perspective(const glm::vec3& eye, const glm::vec3& target = glm::vec3(0.0f))
	{
		ModalTransformView view;
		view.View = glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f));
		view.Projection = Math::PerspectiveReverseZ(glm::radians(50.0f), c_ImageSize.x / c_ImageSize.y, 0.1f, 500.0f);
		view.ImageMin = c_ImageMin;
		view.ImageSize = c_ImageSize;
		return view;
	}

	// Where a world point shows in a view's image.
	glm::vec2 ToScreen(const ModalTransformView& view, const glm::vec3& point)
	{
		const glm::vec4 clip = view.Projection * view.View * glm::vec4(point, 1.0f);
		const glm::vec2 ndc = glm::vec2(clip) / clip.w;
		return view.ImageMin + glm::vec2((ndc.x * 0.5f + 0.5f) * view.ImageSize.x, (0.5f - ndc.y * 0.5f) * view.ImageSize.y);
	}

	void TypeText(ModalTransform& transform, const std::string& text)
	{
		for (char character : text)
			CHECK(transform.Type(character));
	}

	void Update(EditorContext& context, ModalTransform& transform, const glm::vec2& mouse, bool snap = false, bool precise = false)
	{
		std::string error;
		REQUIRE_MESSAGE(transform.Update(context, mouse, snap, precise, &error), error);
	}

}

TEST_SUITE("Editor.ModalTransform")
{
	TEST_CASE("G X 2 moves two units along world X, G X X 2 along the entity's own X, one undo step each")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity entity = CreateEntity(scene, "Turned", glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(0.0f, 90.0f, 0.0f));
		const glm::quat rotation = entity.GetComponent<TransformComponent>().Rotation;
		context.Select(entity.GetUUID());
		const ModalTransformView view = Perspective(glm::vec3(6.0f, 8.0f, 14.0f));

		CHECK_FALSE(ModalTransform::Begin(context, GizmoOperation::None, view, c_Center));
		std::optional<ModalTransform> grab = ModalTransform::Begin(context, GizmoOperation::Translate, view, c_Center);
		REQUIRE(grab);
		CHECK(grab->GetConstraint() == ModalConstraint::None);
		grab->ConstrainAxis(0);
		CHECK(grab->GetConstraint() == ModalConstraint::Axis);
		CHECK(grab->GetConstraintAxis() == 0);
		CHECK_FALSE(grab->IsLocal());
		TypeText(*grab, "2");
		// Typed, the mouse no longer counts.
		Update(context, *grab, c_Center + glm::vec2(140.0f, -60.0f));
		CHECK(grab->GetHeader() == "Move X: 2 m");
		grab->Confirm(context);
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(3.0f, 2.0f, 3.0f)));
		CHECK(Math::IsNearlyEqual(entity.GetComponent<TransformComponent>().Rotation, rotation));
		REQUIRE(context.GetUndoStack().GetHistory().size() == 1);
		CHECK(context.GetUndoStack().GetHistory()[0] == "Move Entity");

		// X again: the entity's own X, which its quarter turn about Y points along world -Z.
		grab = ModalTransform::Begin(context, GizmoOperation::Translate, view, c_Center);
		REQUIRE(grab);
		grab->ConstrainAxis(0);
		grab->ConstrainAxis(0);
		CHECK(grab->IsLocal());
		CHECK(Near(grab->GetAxisDirection(0), glm::vec3(0.0f, 0.0f, -1.0f)));
		TypeText(*grab, "2");
		Update(context, *grab, c_Center);
		CHECK(grab->GetHeader() == "Move Local X: 2 m");
		grab->Confirm(context);
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(3.0f, 2.0f, 1.0f)));
		CHECK(context.GetUndoStack().GetHistory().size() == 2);

		// A third X frees it again; a typed free move goes along world X. Another axis starts at its world axis.
		grab = ModalTransform::Begin(context, GizmoOperation::Translate, view, c_Center);
		REQUIRE(grab);
		grab->ConstrainAxis(0);
		grab->ConstrainAxis(0);
		grab->ConstrainAxis(0);
		CHECK(grab->GetConstraint() == ModalConstraint::None);
		grab->ConstrainAxis(0);
		grab->ConstrainAxis(0);
		grab->ConstrainAxis(1);
		CHECK(grab->GetConstraintAxis() == 1);
		CHECK_FALSE(grab->IsLocal());
		grab->ConstrainAxis(1);
		grab->ConstrainAxis(1);
		CHECK(grab->GetConstraint() == ModalConstraint::None);
		// "5." reads as 5 and ".5" as 0.5, whatever the C locale's decimal point.
		TypeText(*grab, "5.");
		Update(context, *grab, c_Center);
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(8.0f, 2.0f, 1.0f)));
		CHECK(grab->Backspace());
		CHECK(grab->Backspace());
		TypeText(*grab, ".5");
		Update(context, *grab, c_Center);
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(3.5f, 2.0f, 1.0f)));
		CHECK(grab->Backspace());
		CHECK(grab->Backspace());
		TypeText(*grab, "-1.5");
		Update(context, *grab, c_Center);
		CHECK(grab->GetHeader() == "Move X: -1.5 m");
		grab->Confirm(context);
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(1.5f, 2.0f, 1.0f)));

		// Undo takes the steps back one by one.
		REQUIRE(context.Undo());
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(3.0f, 2.0f, 1.0f)));
		REQUIRE(context.Undo());
		REQUIRE(context.Undo());
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(1.0f, 2.0f, 3.0f)));
	}

	TEST_CASE("R Z 90 turns a quarter about Z, S 0.5 halves the scale, and typing edits as Blender's does")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity entity = CreateEntity(scene, "Box", glm::vec3(2.0f, 1.0f, 0.0f), glm::vec3(0.0f), glm::vec3(2.0f, 1.0f, 4.0f));
		context.Select(entity.GetUUID());
		const ModalTransformView view = Perspective(glm::vec3(4.0f, 5.0f, 12.0f));

		std::optional<ModalTransform> rotate = ModalTransform::Begin(context, GizmoOperation::Rotate, view, c_Center);
		REQUIRE(rotate);
		rotate->ConstrainAxis(2);
		TypeText(*rotate, "90");
		Update(context, *rotate, c_Center + glm::vec2(30.0f, 10.0f));
		CHECK(rotate->GetHeader() == "Rotate Z (front): 90" + c_Degrees);
		rotate->Confirm(context);
		CHECK(Near(WorldAxis(scene, entity, 0), glm::vec3(0.0f, 1.0f, 0.0f)));
		CHECK(Near(WorldAxis(scene, entity, 2), glm::vec3(0.0f, 0.0f, 1.0f)));
		// It turns around its own position: it stays where it is, and so does its scale.
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(2.0f, 1.0f, 0.0f)));
		CHECK(Near(entity.GetComponent<TransformComponent>().Scale, glm::vec3(2.0f, 1.0f, 4.0f)));

		std::optional<ModalTransform> scale = ModalTransform::Begin(context, GizmoOperation::Scale, view, c_Center + glm::vec2(40.0f, 0.0f));
		REQUIRE(scale);
		TypeText(*scale, "0.5");
		Update(context, *scale, c_Center + glm::vec2(90.0f, 0.0f));
		CHECK(scale->GetHeader() == "Scale: 0.5");
		scale->Confirm(context);
		CHECK(Near(entity.GetComponent<TransformComponent>().Scale, glm::vec3(1.0f, 0.5f, 2.0f)));
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(2.0f, 1.0f, 0.0f)));
		CHECK(context.GetUndoStack().GetHistory().size() == 2);

		// Typing: digits and one decimal point; a minus negates (also before the digits); Backspace takes them back, the minus
		// last; nothing typed, the mouse counts again. Y is the world's: the quarter turn put the box's own X along it, so its
		// own X scales.
		scale = ModalTransform::Begin(context, GizmoOperation::Scale, view, c_Center + glm::vec2(40.0f, 0.0f));
		REQUIRE(scale);
		scale->ConstrainAxis(1);
		CHECK_FALSE(scale->IsTyping());
		CHECK(scale->Type('-'));
		CHECK(scale->IsTyping());
		CHECK(scale->Type('1'));
		CHECK(scale->Type('.'));
		CHECK_FALSE(scale->Type('.'));
		CHECK_FALSE(scale->Type('x'));
		CHECK(scale->Type('5'));
		Update(context, *scale, c_Center + glm::vec2(40.0f, 0.0f));
		CHECK(scale->GetHeader() == "Scale Y (up): -1.5");
		CHECK(Near(entity.GetComponent<TransformComponent>().Scale, glm::vec3(-1.5f, 0.5f, 2.0f)));
		CHECK(scale->Backspace());
		CHECK(scale->Backspace());
		CHECK(scale->Backspace());
		CHECK(scale->IsTyping());
		// A lone minus mirrors: before a digit, a typed scale is 1.
		Update(context, *scale, c_Center + glm::vec2(40.0f, 0.0f));
		CHECK(scale->GetHeader() == "Scale Y (up): -1");
		CHECK(Near(entity.GetComponent<TransformComponent>().Scale, glm::vec3(-1.0f, 0.5f, 2.0f)));
		CHECK(scale->Backspace());
		CHECK_FALSE(scale->IsTyping());
		CHECK_FALSE(scale->Backspace());
		// "." and "0" (on the way to ".5" or "0.5") never flatten the entity: a typed 0 scales by the smallest factor.
		CHECK(scale->Type('.'));
		Update(context, *scale, c_Center + glm::vec2(40.0f, 0.0f));
		CHECK(Near(entity.GetComponent<TransformComponent>().Scale, glm::vec3(1.0f, 0.5f, 2.0f)));
		CHECK(scale->Type('0'));
		Update(context, *scale, c_Center + glm::vec2(40.0f, 0.0f));
		CHECK(scale->GetHeader() == "Scale Y (up): .0");
		CHECK(entity.GetComponent<TransformComponent>().Scale.x == doctest::Approx(0.0001f));
		CHECK(entity.GetComponent<TransformComponent>().Scale.x > 0.0f);
		CHECK(scale->Type('5'));
		Update(context, *scale, c_Center + glm::vec2(40.0f, 0.0f));
		CHECK(Near(entity.GetComponent<TransformComponent>().Scale, glm::vec3(0.05f, 0.5f, 2.0f)));
		CHECK(scale->Backspace());
		CHECK(scale->Backspace());
		CHECK(scale->Backspace());
		CHECK_FALSE(scale->IsTyping());
		// Back to the mouse: twice as far from the pivot doubles what lies along world Y.
		REQUIRE(scale->Cancel(context));
		const glm::vec2 pivot = ToScreen(view, WorldPosition(scene, entity));
		scale = ModalTransform::Begin(context, GizmoOperation::Scale, view, pivot + glm::vec2(40.0f, 0.0f));
		REQUIRE(scale);
		scale->ConstrainAxis(1);
		Update(context, *scale, pivot + glm::vec2(80.0f, 0.0f));
		CHECK(scale->GetHeader() == "Scale Y (up): 2");
		CHECK(Near(entity.GetComponent<TransformComponent>().Scale, glm::vec3(2.0f, 0.5f, 2.0f)));
		// Past the pivot it mirrors.
		Update(context, *scale, pivot - glm::vec2(20.0f, 0.0f));
		CHECK(scale->GetHeader() == "Scale Y (up): -0.5");
		CHECK(Near(entity.GetComponent<TransformComponent>().Scale, glm::vec3(-0.5f, 0.5f, 2.0f)));
		REQUIRE(scale->Cancel(context));
		CHECK(Near(entity.GetComponent<TransformComponent>().Scale, glm::vec3(1.0f, 0.5f, 2.0f)));
		CHECK(context.GetUndoStack().GetHistory().size() == 2);
	}

	TEST_CASE("S X stretches a turned wall along world X; S X X along its own X")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		// A wall 4 long and 0.2 thick, turned a quarter about the up axis: its length lies along world Z, its thickness along X.
		Entity wall = CreateEntity(scene, "Wall", glm::vec3(1.0f, 0.0f, 2.0f), glm::vec3(0.0f, 90.0f, 0.0f), glm::vec3(4.0f, 1.0f, 0.2f));
		context.Select(wall.GetUUID());
		const ModalTransformView view = Perspective(glm::vec3(6.0f, 8.0f, 14.0f));
		auto worldExtent = [&scene, wall](int worldAxis)
		{
			// The box's world size along a world axis: the sum of its own axes' reach along it.
			const glm::mat4 world = scene.GetWorldTransform(wall);
			float extent = 0.0f;
			for (int axis = 0; axis < 3; axis++)
				extent += std::abs(world[axis][worldAxis]);
			return extent;
		};
		REQUIRE(worldExtent(0) == doctest::Approx(0.2f));
		REQUIRE(worldExtent(2) == doctest::Approx(4.0f));

		std::optional<ModalTransform> scale = ModalTransform::Begin(context, GizmoOperation::Scale, view, c_Center);
		REQUIRE(scale);
		scale->ConstrainAxis(0);
		TypeText(*scale, "2");
		Update(context, *scale, c_Center);
		scale->Confirm(context);
		CHECK(worldExtent(0) == doctest::Approx(0.4f));
		CHECK(worldExtent(1) == doctest::Approx(1.0f));
		CHECK(worldExtent(2) == doctest::Approx(4.0f));
		CHECK(Near(wall.GetComponent<TransformComponent>().Scale, glm::vec3(4.0f, 1.0f, 0.4f)));
		CHECK(Near(WorldPosition(scene, wall), glm::vec3(1.0f, 0.0f, 2.0f)));

		// X twice: the wall's own X, its length.
		scale = ModalTransform::Begin(context, GizmoOperation::Scale, view, c_Center);
		REQUIRE(scale);
		scale->ConstrainAxis(0);
		scale->ConstrainAxis(0);
		REQUIRE(scale->IsLocal());
		TypeText(*scale, "2");
		Update(context, *scale, c_Center);
		scale->Confirm(context);
		CHECK(worldExtent(0) == doctest::Approx(0.4f));
		CHECK(worldExtent(2) == doctest::Approx(8.0f));
		CHECK(Near(wall.GetComponent<TransformComponent>().Scale, glm::vec3(8.0f, 1.0f, 0.4f)));

		// A mirror along world X turns the wall's own Z around; Shift+Y (the ground plane) scales its X and Z.
		scale = ModalTransform::Begin(context, GizmoOperation::Scale, view, c_Center);
		REQUIRE(scale);
		scale->ConstrainAxis(0);
		TypeText(*scale, "-1");
		Update(context, *scale, c_Center);
		CHECK(Near(wall.GetComponent<TransformComponent>().Scale, glm::vec3(8.0f, 1.0f, -0.4f)));
		REQUIRE(scale->Cancel(context));
		scale = ModalTransform::Begin(context, GizmoOperation::Scale, view, c_Center);
		REQUIRE(scale);
		scale->ConstrainPlane(1);
		TypeText(*scale, "0.5");
		Update(context, *scale, c_Center);
		scale->Confirm(context);
		CHECK(Near(wall.GetComponent<TransformComponent>().Scale, glm::vec3(4.0f, 1.0f, 0.2f)));
		CHECK(context.GetUndoStack().GetHistory().size() == 3);
	}

	TEST_CASE("Shift+Z keeps a move in the XY plane, also seen at an angle")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity entity = CreateEntity(scene, "Flat", glm::vec3(0.0f));
		context.Select(entity.GetUUID());

		// Facing the plane, the mouse's offset is the move: 10 units a world unit, the screen's Y down.
		std::optional<ModalTransform> grab = ModalTransform::Begin(context, GizmoOperation::Translate, Orthographic(glm::vec3(0.0f, 0.0f, 10.0f)), c_Center);
		REQUIRE(grab);
		grab->ConstrainPlane(2);
		CHECK(grab->GetConstraint() == ModalConstraint::Plane);
		Update(context, *grab, c_Center + glm::vec2(30.0f, -20.0f));
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(3.0f, 2.0f, 0.0f)));
		CHECK(grab->GetHeader() == "Move XY: 3, 2 m");
		grab->Confirm(context);

		// Seen at an angle, the mouse moves it across the plane, never off it.
		grab = ModalTransform::Begin(context, GizmoOperation::Translate, Perspective(glm::vec3(5.0f, 7.0f, 9.0f), glm::vec3(3.0f, 2.0f, 0.0f)), c_Center);
		REQUIRE(grab);
		grab->ConstrainPlane(2);
		Update(context, *grab, c_Center + glm::vec2(-45.0f, 25.0f));
		const glm::vec3 moved = WorldPosition(scene, entity);
		CHECK(moved.z == doctest::Approx(0.0f).epsilon(1e-5));
		CHECK(glm::length(glm::vec2(moved) - glm::vec2(3.0f, 2.0f)) > 0.1f);
		grab->Confirm(context);

		// Without a constraint, a move facing the camera stays in the view's plane through the pivot.
		const glm::vec3 before = WorldPosition(scene, entity);
		grab = ModalTransform::Begin(context, GizmoOperation::Translate, Orthographic(glm::vec3(0.0f, 0.0f, 10.0f)), c_Center);
		REQUIRE(grab);
		Update(context, *grab, c_Center + glm::vec2(-10.0f, 0.0f));
		CHECK(Near(WorldPosition(scene, entity), before + glm::vec3(-1.0f, 0.0f, 0.0f)));
		CHECK(grab->GetHeader() == "Move: -1, 0, 0 m");
		grab->Confirm(context);
	}

	TEST_CASE("Cancelling puts the entities back exactly and leaves no undo step")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity parent = CreateEntity(scene, "Parent", glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(10.0f, 70.0f, -20.0f), glm::vec3(2.0f, 1.5f, 1.0f));
		Entity child = CreateEntity(scene, "Child", glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 30.0f), glm::vec3(1.0f, -0.5f, 1.0f), parent);
		Entity other = CreateEntity(scene, "Other", glm::vec3(-3.0f, 0.5f, 2.0f), glm::vec3(5.0f, 0.0f, 45.0f), glm::vec3(0.3f));
		context.Select(child.GetUUID());
		context.Select(other.GetUUID(), true);
		const nlohmann::json before = Snapshot(context);
		const ModalTransformView view = Perspective(glm::vec3(3.0f, 9.0f, 15.0f));

		for (GizmoOperation operation : { GizmoOperation::Translate, GizmoOperation::Rotate, GizmoOperation::Scale })
		{
			INFO(GizmoOperationToString(operation));
			std::optional<ModalTransform> transform = ModalTransform::Begin(context, operation, view, c_Center + glm::vec2(30.0f, 0.0f));
			REQUIRE(transform);
			Update(context, *transform, c_Center + glm::vec2(70.0f, -40.0f));
			transform->ConstrainAxis(1);
			Update(context, *transform, c_Center + glm::vec2(-50.0f, 60.0f));
			transform->ConstrainPlane(0);
			TypeText(*transform, "3");
			Update(context, *transform, c_Center + glm::vec2(-50.0f, 60.0f));
			CHECK(Snapshot(context) != before);
			std::string error;
			REQUIRE_MESSAGE(transform->Cancel(context, &error), error);
			CHECK(Snapshot(context) == before);
			CHECK(context.GetUndoStack().GetHistory().empty());
		}
	}

	TEST_CASE("Snapping rounds the amount to the steps and precision makes the mouse ten times slower")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity entity = CreateEntity(scene, "Snapped", glm::vec3(0.0f));
		context.Select(entity.GetUUID());
		const ModalTransformView front = Orthographic(glm::vec3(0.0f, 0.0f, 10.0f));

		std::optional<ModalTransform> grab = ModalTransform::Begin(context, GizmoOperation::Translate, front, c_Center);
		REQUIRE(grab);
		grab->ConstrainAxis(0);
		Update(context, *grab, c_Center + glm::vec2(37.0f, 5.0f));
		CHECK(WorldPosition(scene, entity).x == doctest::Approx(3.7f));
		CHECK(grab->GetHeader() == "Move X: 3.7 m");
		// Snapping (Ctrl, or the toolbar's magnet) rounds to the step, 0.5.
		Update(context, *grab, c_Center + glm::vec2(37.0f, 5.0f), true);
		CHECK(WorldPosition(scene, entity).x == doctest::Approx(3.5f));
		// Precise: ten more units of mouse move it a tenth of a world unit, from where it was.
		Update(context, *grab, c_Center + glm::vec2(47.0f, 5.0f), false, true);
		CHECK(WorldPosition(scene, entity).x == doctest::Approx(3.8f));
		Update(context, *grab, c_Center + glm::vec2(57.0f, 5.0f));
		CHECK(WorldPosition(scene, entity).x == doctest::Approx(4.8f));
		grab->Confirm(context);

		// Without a constraint, every world component snaps.
		grab = ModalTransform::Begin(context, GizmoOperation::Translate, front, c_Center);
		REQUIRE(grab);
		Update(context, *grab, c_Center + glm::vec2(-12.0f, -8.0f), true);
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(4.8f - 1.0f, 1.0f, 0.0f)));
		grab->Confirm(context);

		// Rotation snaps to 15 degrees; the steps are the caller's.
		const glm::vec2 pivot = c_Center + glm::vec2(38.0f, -10.0f);
		std::optional<ModalTransform> rotate = ModalTransform::Begin(context, GizmoOperation::Rotate, front, pivot + glm::vec2(50.0f, 0.0f));
		REQUIRE(rotate);
		// 20 degrees counter-clockwise on the screen.
		const float angle = glm::radians(20.0f);
		Update(context, *rotate, pivot + glm::vec2(std::cos(angle), -std::sin(angle)) * 50.0f, true);
		CHECK(rotate->GetHeader() == "Rotate: 15" + c_Degrees);
		Update(context, *rotate, pivot + glm::vec2(std::cos(angle), -std::sin(angle)) * 50.0f, false);
		CHECK(rotate->GetHeader() == "Rotate: 20" + c_Degrees);
		REQUIRE(rotate->Cancel(context));

		ModalTransformSteps steps;
		steps.Scale = 0.25f;
		std::optional<ModalTransform> scale = ModalTransform::Begin(context, GizmoOperation::Scale, front, pivot + glm::vec2(40.0f, 0.0f), steps);
		REQUIRE(scale);
		Update(context, *scale, pivot + glm::vec2(55.0f, 0.0f), true);
		CHECK(scale->GetHeader() == "Scale: 1.5");
		Update(context, *scale, pivot + glm::vec2(55.0f, 0.0f), false);
		CHECK(scale->GetHeader() == "Scale: 1.375");
		REQUIRE(scale->Cancel(context));
	}

	TEST_CASE("A child moves and turns by world amounts under a turned, scaled parent")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity parent = CreateEntity(scene, "Parent", glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(0.0f, 90.0f, 0.0f), glm::vec3(2.0f));
		Entity child = CreateEntity(scene, "Child", glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 30.0f), glm::vec3(1.0f, 0.5f, 1.0f), parent);
		context.Select(child.GetUUID());
		const glm::vec3 start = WorldPosition(scene, child);
		const ModalTransformView view = Perspective(glm::vec3(8.0f, 6.0f, 12.0f));

		std::optional<ModalTransform> grab = ModalTransform::Begin(context, GizmoOperation::Translate, view, c_Center);
		REQUIRE(grab);
		grab->ConstrainAxis(0);
		TypeText(*grab, "2");
		Update(context, *grab, c_Center);
		grab->Confirm(context);
		CHECK(Near(WorldPosition(scene, child), start + glm::vec3(2.0f, 0.0f, 0.0f)));

		// Turned about world Y around its own position: its own X turns with it.
		const glm::vec3 axisBefore = WorldAxis(scene, child, 0);
		std::optional<ModalTransform> rotate = ModalTransform::Begin(context, GizmoOperation::Rotate, view, c_Center);
		REQUIRE(rotate);
		rotate->ConstrainAxis(1);
		TypeText(*rotate, "90");
		Update(context, *rotate, c_Center);
		rotate->Confirm(context);
		CHECK(Near(WorldPosition(scene, child), start + glm::vec3(2.0f, 0.0f, 0.0f)));
		CHECK(Near(WorldAxis(scene, child, 0), glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f)) * axisBefore));
		// The parent stays.
		CHECK(Near(WorldPosition(scene, parent), glm::vec3(1.0f, 2.0f, 3.0f)));
		CHECK(context.GetUndoStack().GetHistory().size() == 2);
	}

	TEST_CASE("In an orthographic front view, a circle of the mouse turns the entity about the view's axis the way it goes")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity entity = CreateEntity(scene, "Wheel", glm::vec3(0.0f));
		context.Select(entity.GetUUID());

		// Counter-clockwise on the screen, in steps of 10 degrees, a turn and a quarter around the pivot (the image's center).
		auto circle = [&](ModalTransform& transform, float degrees)
		{
			for (float angle = 10.0f; angle <= degrees + 0.01f; angle += 10.0f)
			{
				const float radians = glm::radians(angle);
				Update(context, transform, c_Center + glm::vec2(std::cos(radians), -std::sin(radians)) * 60.0f);
			}
		};

		// Seen from the front (+Z toward the camera), counter-clockwise turns X toward Y: about +Z.
		std::optional<ModalTransform> rotate = ModalTransform::Begin(context, GizmoOperation::Rotate, Orthographic(glm::vec3(0.0f, 0.0f, 10.0f)),
			c_Center + glm::vec2(60.0f, 0.0f));
		REQUIRE(rotate);
		circle(*rotate, 90.0f);
		CHECK(rotate->GetHeader() == "Rotate: 90" + c_Degrees);
		CHECK(Near(WorldAxis(scene, entity, 0), glm::vec3(0.0f, 1.0f, 0.0f)));
		CHECK(Near(WorldAxis(scene, entity, 2), glm::vec3(0.0f, 0.0f, 1.0f)));
		// Whole turns add up.
		for (float angle = 100.0f; angle <= 450.01f; angle += 10.0f)
		{
			const float radians = glm::radians(angle);
			Update(context, *rotate, c_Center + glm::vec2(std::cos(radians), -std::sin(radians)) * 60.0f);
		}
		CHECK(rotate->GetHeader() == "Rotate: 450" + c_Degrees);
		CHECK(Near(WorldAxis(scene, entity, 0), glm::vec3(0.0f, 1.0f, 0.0f)));
		REQUIRE(rotate->Cancel(context));

		// Constrained to Z, which points at the camera, the same circle turns the same way.
		rotate = ModalTransform::Begin(context, GizmoOperation::Rotate, Orthographic(glm::vec3(0.0f, 0.0f, 10.0f)), c_Center + glm::vec2(60.0f, 0.0f));
		REQUIRE(rotate);
		rotate->ConstrainAxis(2);
		circle(*rotate, 90.0f);
		CHECK(rotate->GetHeader() == "Rotate Z (front): 90" + c_Degrees);
		CHECK(Near(WorldAxis(scene, entity, 0), glm::vec3(0.0f, 1.0f, 0.0f)));
		REQUIRE(rotate->Cancel(context));

		// From the back, Z points away: the circle the person draws still turns the entity counter-clockwise as they see it,
		// which is clockwise about Z.
		rotate = ModalTransform::Begin(context, GizmoOperation::Rotate, Orthographic(glm::vec3(0.0f, 0.0f, -10.0f)), c_Center + glm::vec2(60.0f, 0.0f));
		REQUIRE(rotate);
		rotate->ConstrainAxis(2);
		circle(*rotate, 90.0f);
		CHECK(rotate->GetHeader() == "Rotate Z (front): -90" + c_Degrees);
		CHECK(Near(WorldAxis(scene, entity, 0), glm::vec3(0.0f, -1.0f, 0.0f)));
		rotate->Confirm(context);
		CHECK(context.GetUndoStack().GetHistory().size() == 1);
		CHECK(context.GetUndoStack().GetHistory()[0] == "Rotate Entity");
	}

	TEST_CASE("With grid snapping a move puts the pivot on the grid: x 0.37 snaps to 0.5, then 1.0; increments move by steps")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity entity = CreateEntity(scene, "Gridded", glm::vec3(0.37f, 0.12f, 0.0f));
		context.Select(entity.GetUUID());
		const ModalTransformView front = Orthographic(glm::vec3(0.0f, 0.0f, 10.0f));
		ModalTransformSteps grid;
		grid.Grid = true;

		// Along X: a tenth of a unit lands on 0.5, seven tenths on 1.0; Y keeps its 0.12.
		std::optional<ModalTransform> grab = ModalTransform::Begin(context, GizmoOperation::Translate, front, c_Center, grid);
		REQUIRE(grab);
		grab->ConstrainAxis(0);
		Update(context, *grab, c_Center + glm::vec2(1.0f, 0.0f), true);
		CHECK(WorldPosition(scene, entity).x == doctest::Approx(0.5f));
		Update(context, *grab, c_Center + glm::vec2(7.0f, 0.0f), true);
		CHECK(WorldPosition(scene, entity).x == doctest::Approx(1.0f));
		CHECK(WorldPosition(scene, entity).y == 0.12f);
		REQUIRE(grab->Cancel(context));

		// In increments: a tenth rounds to nothing, seven tenths to one step.
		grab = ModalTransform::Begin(context, GizmoOperation::Translate, front, c_Center);
		REQUIRE(grab);
		grab->ConstrainAxis(0);
		Update(context, *grab, c_Center + glm::vec2(1.0f, 0.0f), true);
		CHECK(WorldPosition(scene, entity).x == 0.37f);
		Update(context, *grab, c_Center + glm::vec2(7.0f, 0.0f), true);
		CHECK(WorldPosition(scene, entity).x == doctest::Approx(0.87f));
		REQUIRE(grab->Cancel(context));

		// In the XY plane and free, each component the move changes lands on the grid; the depth, unmoved, stays.
		grab = ModalTransform::Begin(context, GizmoOperation::Translate, front, c_Center, grid);
		REQUIRE(grab);
		grab->ConstrainPlane(2);
		Update(context, *grab, c_Center + glm::vec2(1.0f, -4.0f), true);
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(0.5f, 0.5f, 0.0f)));
		REQUIRE(grab->Cancel(context));
		grab = ModalTransform::Begin(context, GizmoOperation::Translate, front, c_Center, grid);
		REQUIRE(grab);
		Update(context, *grab, c_Center + glm::vec2(13.0f, 0.0f), true);
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(1.5f, 0.12f, 0.0f)));
		// Without snapping the grid changes nothing.
		Update(context, *grab, c_Center + glm::vec2(13.0f, 0.0f), false);
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(1.67f, 0.12f, 0.0f)));
		grab->Confirm(context);
	}

	TEST_CASE("Around the 3D cursor a move still follows and snaps the selection; turns and scales go around the shown cursor only")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity entity = CreateEntity(scene, "Gridded", glm::vec3(0.37f, 0.12f, 0.0f));
		context.Select(entity.GetUUID());
		SceneCursor& cursor = context.GetSceneCursor();
		cursor.Position = glm::vec3(3.27f, 1.9f, 0.0f);
		cursor.Visible = true;
		const ModalTransformView front = Orthographic(glm::vec3(0.0f, 0.0f, 10.0f));
		ModalTransformSteps grid;
		grid.Grid = true;

		// The move is measured from the entity, not the cursor: on the grid, the entity lands on 0.5 and 1.0, not on the
		// cursor's remainder (0.6 and 1.1).
		std::optional<ModalTransform> grab = ModalTransform::Begin(context, GizmoOperation::Translate, front, c_Center, grid, TransformPivot::Cursor);
		REQUIRE(grab);
		CHECK(Near(grab->GetPivot(), glm::vec3(0.37f, 0.12f, 0.0f)));
		grab->ConstrainAxis(0);
		Update(context, *grab, c_Center + glm::vec2(1.0f, 0.0f), true);
		CHECK(WorldPosition(scene, entity).x == doctest::Approx(0.5f));
		Update(context, *grab, c_Center + glm::vec2(7.0f, 0.0f), true);
		CHECK(WorldPosition(scene, entity).x == doctest::Approx(1.0f));
		REQUIRE(grab->Cancel(context));

		// A turn goes around the cursor while it shows.
		std::optional<ModalTransform> rotate = ModalTransform::Begin(context, GizmoOperation::Rotate, front, c_Center, {}, TransformPivot::Cursor);
		REQUIRE(rotate);
		CHECK(Near(rotate->GetPivot(), cursor.Position));
		rotate->ConstrainAxis(2);
		TypeText(*rotate, "90");
		Update(context, *rotate, c_Center);
		// (0.37, 0.12) turned a quarter about Z around (3.27, 1.9): the offset (-2.9, -1.78) becomes (1.78, -2.9).
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(3.27f + 1.78f, 1.9f - 2.9f, 0.0f)));
		REQUIRE(rotate->Cancel(context));

		// A hidden cursor shows nowhere: the selection turns around its own median instead.
		cursor.Visible = false;
		rotate = ModalTransform::Begin(context, GizmoOperation::Rotate, front, c_Center, {}, TransformPivot::Cursor);
		REQUIRE(rotate);
		CHECK(Near(rotate->GetPivot(), glm::vec3(0.37f, 0.12f, 0.0f)));
		REQUIRE(rotate->Cancel(context));
	}

	TEST_CASE("With Blender's axis keys G Z 2 lifts, G Y 2 moves along Strata's -Z, R Z 90 turns about the vertical, and the header names both frames")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity entity = CreateEntity(scene, "Crate", glm::vec3(1.0f, 2.0f, 3.0f));
		context.Select(entity.GetUUID());
		const ModalTransformView view = Perspective(glm::vec3(6.0f, 8.0f, 14.0f));
		auto begin = [&context, &view](GizmoOperation operation)
		{
			return ModalTransform::Begin(context, operation, view, c_Center, {}, TransformPivot::ActiveElement, std::nullopt, ModalAxisKeys::Blender);
		};

		std::optional<ModalTransform> grab = begin(GizmoOperation::Translate);
		REQUIRE(grab);
		CHECK(grab->GetAxisKeys() == ModalAxisKeys::Blender);
		grab->ConstrainAxis(2);
		CHECK(grab->GetConstraintKey() == 2);
		CHECK(grab->GetConstraintAxis() == 1);
		TypeText(*grab, "2");
		Update(context, *grab, c_Center);
		CHECK(grab->GetHeader() == "Move Z (up) = Strata Y: 2 m");
		grab->Confirm(context);
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(1.0f, 4.0f, 3.0f)));

		grab = begin(GizmoOperation::Translate);
		REQUIRE(grab);
		grab->ConstrainAxis(1);
		CHECK(grab->GetConstraintAxis() == 2);
		TypeText(*grab, "2");
		Update(context, *grab, c_Center);
		CHECK(grab->GetHeader() == "Move Y = Strata -Z: 2 m");
		grab->Confirm(context);
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(1.0f, 4.0f, 1.0f)));

		// X is the same axis in both frames: the header says nothing more.
		grab = begin(GizmoOperation::Translate);
		REQUIRE(grab);
		grab->ConstrainAxis(0);
		TypeText(*grab, "2");
		Update(context, *grab, c_Center);
		CHECK(grab->GetHeader() == "Move X: 2 m");
		REQUIRE(grab->Cancel(context));
		CHECK(context.GetUndoStack().GetHistory().size() == 2);

		// R Z 90 turns about Strata's up: its X turns to Strata's -Z, as Blender's X turns to its Y. R Y 90 turns about Strata's
		// -Z (Blender's Y): its X turns to Strata's -Y (Blender's -Z).
		std::optional<ModalTransform> rotate = begin(GizmoOperation::Rotate);
		REQUIRE(rotate);
		rotate->ConstrainAxis(2);
		TypeText(*rotate, "90");
		Update(context, *rotate, c_Center + glm::vec2(30.0f, 10.0f));
		CHECK(rotate->GetHeader() == "Rotate Z (up) = Strata Y: 90" + c_Degrees);
		rotate->Confirm(context);
		CHECK(Near(WorldAxis(scene, entity, 0), glm::vec3(0.0f, 0.0f, -1.0f)));
		CHECK(Near(WorldAxis(scene, entity, 1), glm::vec3(0.0f, 1.0f, 0.0f)));
		REQUIRE(context.Undo());
		rotate = begin(GizmoOperation::Rotate);
		REQUIRE(rotate);
		rotate->ConstrainAxis(1);
		TypeText(*rotate, "90");
		Update(context, *rotate, c_Center);
		CHECK(rotate->GetHeader() == "Rotate Y = Strata -Z: 90" + c_Degrees);
		rotate->Confirm(context);
		CHECK(Near(WorldAxis(scene, entity, 0), glm::vec3(0.0f, -1.0f, 0.0f)));
		CHECK(Near(WorldAxis(scene, entity, 2), glm::vec3(0.0f, 0.0f, 1.0f)));
		REQUIRE(context.Undo());

		// Z twice: the entity's own up (its Y). Turned a quarter about X, that points along world +Z.
		TransformComponent& transform = entity.GetComponent<TransformComponent>();
		transform.Rotation = Math::EulerDegreesToQuat(glm::vec3(90.0f, 0.0f, 0.0f));
		entity.MarkModified<TransformComponent>();
		const glm::vec3 start = WorldPosition(scene, entity);
		grab = begin(GizmoOperation::Translate);
		REQUIRE(grab);
		grab->ConstrainAxis(2);
		grab->ConstrainAxis(2);
		REQUIRE(grab->IsLocal());
		TypeText(*grab, "1");
		Update(context, *grab, c_Center);
		CHECK(grab->GetHeader() == "Move Local Z = Strata Local Y: 1 m");
		CHECK(Near(WorldPosition(scene, entity), start + glm::vec3(0.0f, 0.0f, 1.0f)));
		REQUIRE(grab->Cancel(context));

		// S Y 2 scales along Strata's Z; a scale names no sign.
		std::optional<ModalTransform> scale = begin(GizmoOperation::Scale);
		REQUIRE(scale);
		scale->ConstrainAxis(1);
		TypeText(*scale, "2");
		Update(context, *scale, c_Center);
		CHECK(scale->GetHeader() == "Scale Y = Strata Z: 2");
		CHECK(scale->GetDelta().Scale == glm::vec3(1.0f, 1.0f, 2.0f));
		REQUIRE(scale->Cancel(context));

		// S Shift+Z 2 scales Blender's ground plane: Strata's X and Z (the plane's axes are Strata's, without signs).
		scale = begin(GizmoOperation::Scale);
		REQUIRE(scale);
		scale->ConstrainPlane(2);
		TypeText(*scale, "2");
		Update(context, *scale, c_Center);
		CHECK(scale->GetHeader() == "Scale XY = Strata X and Z: 2");
		CHECK(scale->GetDelta().Scale == glm::vec3(2.0f, 1.0f, 2.0f));
		REQUIRE(scale->Cancel(context));

		// Y twice: the entity's own Blender Y, its Strata -Z. Turned a quarter about X, that points along world +Y.
		grab = begin(GizmoOperation::Translate);
		REQUIRE(grab);
		grab->ConstrainAxis(1);
		grab->ConstrainAxis(1);
		REQUIRE(grab->IsLocal());
		TypeText(*grab, "1");
		Update(context, *grab, c_Center);
		CHECK(grab->GetHeader() == "Move Local Y = Strata Local -Z: 1 m");
		CHECK(Near(WorldPosition(scene, entity), start + glm::vec3(0.0f, 1.0f, 0.0f)));
		REQUIRE(grab->Cancel(context));
		transform.Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		entity.MarkModified<TransformComponent>();

		// R Y turned by the mouse turns the entity as the mouse goes around it, as R about Strata's Z with Strata's keys does:
		// the same turn in the scene, the opposite amount (Blender's Y is Strata's -Z).
		const glm::vec2 around = c_Center + glm::vec2(0.0f, -60.0f);
		std::optional<ModalTransform> strataTurn = ModalTransform::Begin(context, GizmoOperation::Rotate, view, c_Center + glm::vec2(60.0f, 0.0f));
		REQUIRE(strataTurn);
		strataTurn->ConstrainAxis(2);
		Update(context, *strataTurn, around);
		const glm::vec3 strataX = WorldAxis(scene, entity, 0);
		const std::string strataHeader = strataTurn->GetHeader();
		REQUIRE(strataTurn->Cancel(context));
		CHECK_FALSE(Near(strataX, glm::vec3(1.0f, 0.0f, 0.0f)));
		rotate = ModalTransform::Begin(context, GizmoOperation::Rotate, view, c_Center + glm::vec2(60.0f, 0.0f), {}, TransformPivot::ActiveElement,
			std::nullopt, ModalAxisKeys::Blender);
		REQUIRE(rotate);
		rotate->ConstrainAxis(1);
		Update(context, *rotate, around);
		CHECK(Near(WorldAxis(scene, entity, 0), strataX));
		const std::string amount = strataHeader.substr(strataHeader.find(": ") + 2);
		CHECK(rotate->GetHeader() == "Rotate Y = Strata -Z: " + (amount.starts_with("-") ? amount.substr(1) : "-" + amount));
		REQUIRE(rotate->Cancel(context));
	}

	TEST_CASE("With Blender's axis keys Shift+Z keeps a move at its height, and a typed amount goes along X")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity entity = CreateEntity(scene, "Crate", glm::vec3(0.0f, 1.0f, 0.0f));
		context.Select(entity.GetUUID());
		const ModalTransformView view = Perspective(glm::vec3(6.0f, 8.0f, 14.0f));
		std::optional<ModalTransform> grab = ModalTransform::Begin(context, GizmoOperation::Translate, view, c_Center, {}, TransformPivot::ActiveElement,
			std::nullopt, ModalAxisKeys::Blender);
		REQUIRE(grab);
		grab->ConstrainPlane(2);
		CHECK(grab->GetConstraint() == ModalConstraint::Plane);
		CHECK(grab->GetConstraintAxis() == 1);
		Update(context, *grab, c_Center + glm::vec2(60.0f, 40.0f));
		const glm::vec3 moved = WorldPosition(scene, entity);
		CHECK(moved.y == doctest::Approx(1.0f));
		CHECK(glm::length(glm::vec2(moved.x, moved.z)) > 0.1f);
		// The amounts are Blender's X and Y: Y is Strata's -Z.
		CHECK(grab->GetHeader().starts_with("Move XY = Strata X and -Z: "));
		TypeText(*grab, "3");
		Update(context, *grab, c_Center + glm::vec2(60.0f, 40.0f));
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(3.0f, 1.0f, 0.0f)));
		REQUIRE(grab->Cancel(context));

		// Shift+X: Blender's Y and Z, Strata's -Z and Y; Shift+Y: X and Z, Strata's X and Y.
		grab = ModalTransform::Begin(context, GizmoOperation::Translate, view, c_Center, {}, TransformPivot::ActiveElement, std::nullopt, ModalAxisKeys::Blender);
		REQUIRE(grab);
		grab->ConstrainPlane(0);
		CHECK(grab->GetHeader().starts_with("Move YZ = Strata -Z and Y: "));
		TypeText(*grab, "2");
		Update(context, *grab, c_Center);
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(0.0f, 1.0f, -2.0f)));
		grab->ConstrainPlane(1);
		CHECK(grab->GetHeader().starts_with("Move XZ = Strata X and Y: "));
		REQUIRE(grab->Cancel(context));
	}

	TEST_CASE("In an orthographic front view, Blender's G Z follows the mouse up the screen and grid snapping holds along a negative axis")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity entity = CreateEntity(scene, "Crate", glm::vec3(0.0f, 0.0f, 0.3f));
		context.Select(entity.GetUUID());
		const ModalTransformView front = Orthographic(glm::vec3(0.0f, 0.0f, 30.0f));

		// Strata's Z looks along the front view: Strata's keys move nothing on the screen; Blender's lift it with the mouse.
		std::optional<ModalTransform> grab = ModalTransform::Begin(context, GizmoOperation::Translate, front, c_Center);
		REQUIRE(grab);
		grab->ConstrainAxis(2);
		CHECK(grab->GetHeader() == "Move Z (front): 0 m");
		grab->Update(context, c_Center + glm::vec2(0.0f, -20.0f), false, false);
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(0.0f, 0.0f, 0.3f)));
		REQUIRE(grab->Cancel(context));
		grab = ModalTransform::Begin(context, GizmoOperation::Translate, front, c_Center, {}, TransformPivot::ActiveElement, std::nullopt, ModalAxisKeys::Blender);
		REQUIRE(grab);
		grab->ConstrainAxis(2);
		Update(context, *grab, c_Center + glm::vec2(0.0f, -20.0f));
		CHECK(grab->GetHeader() == "Move Z (up) = Strata Y: 2 m");
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(0.0f, 2.0f, 0.3f)));
		REQUIRE(grab->Cancel(context));

		// From the top (screen up is Strata's -Z, Blender's Y), G Y with grid snapping lands Strata's Z on the grid: 0.3 moved 1.2
		// up the screen is -0.9, snapped to -1, a move of 1.3 along Blender's Y.
		const ModalTransformView top = Orthographic(glm::vec3(0.0f, 30.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		ModalTransformSteps steps;
		steps.Translate = 0.5f;
		steps.Grid = true;
		grab = ModalTransform::Begin(context, GizmoOperation::Translate, top, c_Center, steps, TransformPivot::ActiveElement, std::nullopt, ModalAxisKeys::Blender);
		REQUIRE(grab);
		grab->ConstrainAxis(1);
		Update(context, *grab, c_Center + glm::vec2(0.0f, -12.0f), true);
		CHECK(grab->GetHeader() == "Move Y = Strata -Z: 1.3 m");
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(0.0f, 0.0f, -1.0f)));
		grab->Confirm(context);
	}

	TEST_CASE("R R turns into the trackball: across about the view's vertical, up and down about its horizontal, and back")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity entity = CreateEntity(scene, "Ball", glm::vec3(0.0f));
		context.Select(entity.GetUUID());
		// Looking along -Z: the view's horizontal axis is world X, its vertical world Y.
		const ModalTransformView view = Perspective(glm::vec3(0.0f, 0.0f, 10.0f));
		const float step = ModalTransform::c_TrackballDegreesPerPixel;

		std::optional<ModalTransform> rotate = ModalTransform::Begin(context, GizmoOperation::Rotate, view, c_Center);
		REQUIRE(rotate);
		rotate->ToggleTrackball();
		REQUIRE(rotate->IsTrackball());
		CHECK(rotate->GetHeader() == "Trackball (the mouse turns it): 0" + c_Degrees + ", 0" + c_Degrees);
		// Across: about the view's vertical; what faces the camera turns toward the mouse.
		Update(context, *rotate, c_Center + glm::vec2(20.0f, 0.0f));
		const float across = 20.0f * step;
		CHECK(rotate->GetHeader() == "Trackball (the mouse turns it): 10" + c_Degrees + ", 0" + c_Degrees);
		CHECK(Near(WorldAxis(scene, entity, 2), glm::vec3(std::sin(glm::radians(across)), 0.0f, std::cos(glm::radians(across)))));
		// Down as well: about the view's horizontal too, from where the trackball started.
		Update(context, *rotate, c_Center + glm::vec2(20.0f, 40.0f));
		const float down = 40.0f * step;
		const glm::quat expected = glm::angleAxis(glm::radians(down), glm::vec3(1.0f, 0.0f, 0.0f)) * glm::angleAxis(glm::radians(across), glm::vec3(0.0f, 1.0f, 0.0f));
		CHECK(Math::IsNearlyEqual(entity.GetComponent<TransformComponent>().Rotation, expected));
		CHECK(WorldAxis(scene, entity, 2).y < -0.1f);
		// Its turns follow the mouse only.
		CHECK_FALSE(rotate->Type('5'));
		// Snapping rounds each turn to the rotation step (15 degrees): 16 and 29 degrees turn 15 and 30.
		Update(context, *rotate, c_Center + glm::vec2(32.0f, 58.0f), true);
		const glm::quat snapped = glm::angleAxis(glm::radians(30.0f), glm::vec3(1.0f, 0.0f, 0.0f)) * glm::angleAxis(glm::radians(15.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		CHECK(Math::IsNearlyEqual(entity.GetComponent<TransformComponent>().Rotation, snapped));
		CHECK(rotate->GetHeader() == "Trackball (the mouse turns it): 15" + c_Degrees + ", 30" + c_Degrees);
		rotate->Confirm(context);
		CHECK(context.GetUndoStack().GetHistory().size() == 1);

		// R again leaves it, as an axis key does; R R from there starts it again where the mouse is.
		rotate = ModalTransform::Begin(context, GizmoOperation::Rotate, view, c_Center);
		REQUIRE(rotate);
		rotate->ToggleTrackball();
		rotate->ToggleTrackball();
		CHECK_FALSE(rotate->IsTrackball());
		CHECK(rotate->GetHeader().starts_with("Rotate"));
		rotate->ToggleTrackball();
		rotate->ConstrainAxis(1);
		CHECK_FALSE(rotate->IsTrackball());
		CHECK(rotate->GetConstraint() == ModalConstraint::Axis);
		rotate->ToggleTrackball();
		Update(context, *rotate, c_Center + glm::vec2(0.0f, -30.0f));
		CHECK(rotate->Cancel(context));
		CHECK(Math::IsNearlyEqual(entity.GetComponent<TransformComponent>().Rotation, snapped));

		// An axis key after the mouse went around the pivot in the trackball turns from there, as R does: the angle the mouse
		// swept meanwhile is not applied to the axis.
		rotate = ModalTransform::Begin(context, GizmoOperation::Rotate, view, c_Center + glm::vec2(40.0f, 0.0f));
		REQUIRE(rotate);
		rotate->ToggleTrackball();
		for (int turn = 1; turn <= 4; turn++)
		{
			const float angle = glm::radians(30.0f * static_cast<float>(turn));
			Update(context, *rotate, c_Center + 40.0f * glm::vec2(std::cos(angle), std::sin(angle)));
		}
		const glm::vec2 last = c_Center + 40.0f * glm::vec2(std::cos(glm::radians(120.0f)), std::sin(glm::radians(120.0f)));
		rotate->ConstrainAxis(1);
		Update(context, *rotate, last);
		CHECK(Math::IsNearlyEqual(entity.GetComponent<TransformComponent>().Rotation, snapped));
		CHECK(rotate->Cancel(context));
		CHECK(Math::IsNearlyEqual(entity.GetComponent<TransformComponent>().Rotation, snapped));

		// A move or a scale has no trackball.
		std::optional<ModalTransform> grab = ModalTransform::Begin(context, GizmoOperation::Translate, view, c_Center);
		REQUIRE(grab);
		grab->ToggleTrackball();
		CHECK_FALSE(grab->IsTrackball());
		CHECK(grab->Cancel(context));
	}
}
