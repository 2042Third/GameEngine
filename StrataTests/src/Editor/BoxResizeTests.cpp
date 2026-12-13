#include <doctest/doctest.h>

#include "Editor/BoxResize.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#if defined(STRATA_TESTS_HAVE_CLI)
#include "CLI/McpToolsets.h"
#endif

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Math/Math.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Physics/PhysicsSystem.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneSerializer.h>

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;

namespace
{

	constexpr float c_Epsilon = 1e-5f;

	bool Near(const glm::vec3& a, const glm::vec3& b, float epsilon = c_Epsilon)
	{
		return Math::IsNearlyEqual(a, b, epsilon);
	}

	bool Near(const glm::mat4& a, const glm::mat4& b, float epsilon = c_Epsilon)
	{
		for (int column = 0; column < 4; column++)
		{
			for (int row = 0; row < 4; row++)
			{
				if (std::abs(a[column][row] - b[column][row]) > epsilon)
					return false;
			}
		}
		return true;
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

	// A box collider (its bounds what a resize measures, off the origin to show the opposite face stays and not the origin).
	Entity CreateBox(Scene& scene, const std::string& name, const glm::vec3& translation, const glm::vec3& eulerDegrees = glm::vec3(0.0f),
		const glm::vec3& scale = glm::vec3(1.0f), Entity parent = {}, const glm::vec3& halfExtents = glm::vec3(0.5f), const glm::vec3& offset = glm::vec3(0.0f))
	{
		Entity entity = CreateEntity(scene, name, translation, eulerDegrees, scale, parent);
		BoxColliderComponent& box = entity.AddComponent<BoxColliderComponent>();
		box.HalfExtents = halfExtents;
		box.Offset = offset;
		return entity;
	}

	// The world center of a face of the entity's box collider.
	glm::vec3 FaceCenter(const Scene& scene, Entity entity, int axis, float sign)
	{
		const BoxColliderComponent& box = entity.GetComponent<BoxColliderComponent>();
		glm::vec3 local = box.Offset;
		local[axis] += sign * box.HalfExtents[axis];
		return glm::vec3(scene.GetWorldTransform(entity) * glm::vec4(local, 1.0f));
	}

	float WorldSize(const Scene& scene, Entity entity, int axis)
	{
		return glm::length(FaceCenter(scene, entity, axis, 1.0f) - FaceCenter(scene, entity, axis, -1.0f));
	}

	std::vector<UUID> Ids(std::initializer_list<Entity> entities)
	{
		std::vector<UUID> ids;
		for (const Entity entity : entities)
			ids.push_back(entity.GetUUID());
		return ids;
	}

	BoxResize::Layout Measure(const Scene& scene, std::initializer_list<Entity> entities, const BoxResize::Options& options = {})
	{
		const std::vector<UUID> ids = Ids(entities);
		std::string error;
		std::optional<BoxResize::Layout> layout = BoxResize::Layout::Measure(scene, ids, options, &error);
		REQUIRE_MESSAGE(layout, error);
		return std::move(*layout);
	}

	void Resize(Scene& scene, const BoxResize::Layout& layout, int axis, BoxResize::Side side, const BoxResize::Target& target)
	{
		std::vector<BoxResize::Write> writes;
		std::string error;
		REQUIRE_MESSAGE(layout.Compute(axis, side, target, writes, &error), error);
		BoxResize::Apply(scene, writes);
	}

	nlohmann::json Snapshot(const EditorContext& context)
	{
		return SceneSerializer::Serialize(*context.GetEditScene())["Scene"]["Entities"];
	}

}

TEST_SUITE("Editor.Shaping.BoxResize")
{
	TEST_CASE("One face moves and the opposite one stays, for turned, mirrored and parented entities")
	{
		Scene scene;
		Entity parent = CreateEntity(scene, "Parent", glm::vec3(2.0f, -1.0f, 4.0f), glm::vec3(20.0f, -35.0f, 10.0f), glm::vec3(1.5f, 0.75f, 2.0f));
		Entity cases[] = {
			CreateBox(scene, "Turned", glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(0.0f, 30.0f, 0.0f), glm::vec3(4.0f, 0.5f, 0.5f), {}, glm::vec3(0.5f), glm::vec3(0.25f, 0.0f, -0.1f)),
			CreateBox(scene, "Mirrored", glm::vec3(-3.0f, 0.0f, 1.0f), glm::vec3(10.0f, 0.0f, 45.0f), glm::vec3(-2.0f, 1.0f, 1.5f)),
			// Under a turned parent scaled unevenly, turned itself: its world transform shears, its local resize stays exact.
			CreateBox(scene, "Child", glm::vec3(0.5f, 1.0f, -0.5f), glm::vec3(15.0f, 40.0f, -25.0f), glm::vec3(1.0f, 2.0f, 0.5f), parent, glm::vec3(0.4f, 0.3f, 0.6f),
				glm::vec3(0.0f, 0.3f, 0.0f)),
		};
		for (Entity entity : cases)
		{
			for (int axis = 0; axis < 3; axis++)
			{
				for (const BoxResize::Side side : { BoxResize::Side::Max, BoxResize::Side::Min, BoxResize::Side::Both })
				{
					CAPTURE(entity.GetName());
					CAPTURE(axis);
					CAPTURE(BoxResize::SideToString(side));
					const TransformComponent start = entity.GetComponent<TransformComponent>();
					const glm::vec3 minFace = FaceCenter(scene, entity, axis, -1.0f);
					const glm::vec3 maxFace = FaceCenter(scene, entity, axis, 1.0f);
					const float size = WorldSize(scene, entity, axis);

					const BoxResize::Layout layout = Measure(scene, { entity });
					CHECK(layout.GetBoxCount() == 1);
					CHECK(layout.GetSpace() == BoxResize::Space::Local);
					CHECK(std::abs(layout.GetSize(0, axis) - size) < c_Epsilon);
					Resize(scene, layout, axis, side, BoxResize::Target { std::nullopt, 1.25f });

					CHECK(std::abs(WorldSize(scene, entity, axis) - (size + 1.25f)) < c_Epsilon * 10.0f);
					if (side == BoxResize::Side::Max)
						CHECK(Near(FaceCenter(scene, entity, axis, -1.0f), minFace));
					else if (side == BoxResize::Side::Min)
						CHECK(Near(FaceCenter(scene, entity, axis, 1.0f), maxFace));
					else
						CHECK(Near(FaceCenter(scene, entity, axis, 1.0f) + FaceCenter(scene, entity, axis, -1.0f), minFace + maxFace));
					// Only the axis's scale and the position change; the rotation stays exactly.
					const TransformComponent& resized = entity.GetComponent<TransformComponent>();
					CHECK(resized.Rotation == start.Rotation);
					for (int other = 0; other < 3; other++)
					{
						if (other != axis)
							CHECK(resized.Scale[other] == start.Scale[other]);
					}

					entity.GetComponent<TransformComponent>() = start;
					entity.MarkModified<TransformComponent>();
				}
			}
		}
	}

	TEST_CASE("A size may be given; a face never passes the opposite one; an entity without a size cannot be resized alone")
	{
		Scene scene;
		Entity beam = CreateBox(scene, "Beam", glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(4.0f, 0.5f, 0.5f));
		BoxResize::Layout layout = Measure(scene, { beam });
		CHECK(layout.GetSize(0, 0) == doctest::Approx(4.0f));
		Resize(scene, layout, 0, BoxResize::Side::Max, BoxResize::Target { 6.0f, 0.0f });
		CHECK(WorldSize(scene, beam, 0) == doctest::Approx(6.0f));
		CHECK(Near(FaceCenter(scene, beam, 0, -1.0f), glm::vec3(-2.0f, 0.0f, 0.0f)));

		std::vector<BoxResize::Write> writes;
		std::string error;
		layout = Measure(scene, { beam });
		CHECK_FALSE(layout.Compute(0, BoxResize::Side::Max, BoxResize::Target { 0.0005f, 0.0f }, writes, &error));
		CHECK(error.find("at least") != std::string::npos);
		CHECK_FALSE(layout.Compute(0, BoxResize::Side::Max, BoxResize::Target { std::nullopt, -6.0f }, writes, &error));
		CHECK_FALSE(layout.Compute(0, BoxResize::Side::Max, BoxResize::Target { std::nanf(""), 0.0f }, writes, &error));
		CHECK_FALSE(layout.Compute(3, BoxResize::Side::Max, BoxResize::Target { 2.0f, 0.0f }, writes, &error));
		// Nor past the largest size, given or reached by a change.
		CHECK_FALSE(layout.Compute(0, BoxResize::Side::Max, BoxResize::Target { 2.0e6f, 0.0f }, writes, &error));
		CHECK(error.find("at most") != std::string::npos);
		CHECK_FALSE(layout.Compute(0, BoxResize::Side::Max, BoxResize::Target { std::nullopt, 1.0e30f }, writes, &error));
		CHECK(writes.empty());
		CHECK(layout.Compute(0, BoxResize::Side::Max, BoxResize::Target { BoxResize::c_MaxSize, 0.0f }, writes, &error));
		// A drag far past the opposite face stops at the smallest size, one toward the horizon at the largest.
		CHECK(layout.GetDraggedSize(0, BoxResize::Side::Max, -100.0f, {}) == BoxResize::c_MinSize);
		CHECK(layout.GetDraggedSize(0, BoxResize::Side::Max, 1.0e30f, {}) == BoxResize::c_MaxSize);

		// Nothing to measure: an empty, and a box flat along an axis.
		Entity empty = CreateEntity(scene, "Empty", glm::vec3(1.0f));
		const std::vector<UUID> emptyIds = Ids({ empty });
		CHECK_FALSE(BoxResize::Layout::Measure(scene, emptyIds, {}, &error));
		CHECK(error.find("no size") != std::string::npos);
		Entity flat = CreateBox(scene, "Flat", glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), {}, glm::vec3(0.5f, 0.0f, 0.5f));
		layout = Measure(scene, { flat });
		CHECK_FALSE(layout.Compute(1, BoxResize::Side::Max, BoxResize::Target { 2.0f, 0.0f }, writes, &error));
		CHECK(layout.Compute(0, BoxResize::Side::Max, BoxResize::Target { 2.0f, 0.0f }, writes, &error));
		const std::vector<UUID> unknown = { UUID() };
		CHECK_FALSE(BoxResize::Layout::Measure(scene, unknown, {}, &error));
	}

	TEST_CASE("A built-in mesh is measured by its bounds")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity cube = CreateEntity(scene, "Cube", glm::vec3(0.0f, 0.5f, 0.0f), glm::vec3(0.0f), glm::vec3(2.0f, 1.0f, 1.0f));
		cube.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		const AABB bounds = BoxResize::GetLocalBounds(scene, cube);
		REQUIRE(bounds.IsValid());
		CHECK(Near(bounds.GetSize(), glm::vec3(1.0f)));
		const std::vector<UUID> ids = Ids({ cube });
		std::optional<BoxResize::Layout> layout = BoxResize::Layout::Measure(scene, ids, {});
		REQUIRE(layout);
		CHECK(layout->GetSize(0, 0) == doctest::Approx(2.0f));
		CHECK(Near(layout->GetFaceCenter(0, 1, BoxResize::Side::Min), glm::vec3(0.0f)));
	}

	TEST_CASE("Several entities resize as one box: those along the axis stretch, the others only move")
	{
		Scene scene;
		// Two walls turned alike share their box along their own axes.
		Entity left = CreateBox(scene, "Left", glm::vec3(0.0f), glm::vec3(0.0f, 30.0f, 0.0f), glm::vec3(2.0f, 1.0f, 0.2f));
		Entity right = CreateBox(scene, "Right", glm::vec3(0.0f), glm::vec3(0.0f, 30.0f, 0.0f), glm::vec3(2.0f, 1.0f, 0.2f));
		right.GetComponent<TransformComponent>().Translation = glm::vec3(left.GetComponent<TransformComponent>().Rotation * glm::vec3(3.0f, 0.0f, 0.0f));
		right.MarkModified<TransformComponent>();
		BoxResize::Layout layout = Measure(scene, { left, right });
		CHECK(layout.GetSpace() == BoxResize::Space::Local);
		CHECK(layout.GetSize(0, 0) == doctest::Approx(5.0f));
		const glm::vec3 leftMin = FaceCenter(scene, left, 0, -1.0f);
		Resize(scene, layout, 0, BoxResize::Side::Max, BoxResize::Target { 10.0f, 0.0f });
		// The group's -X face stays; each wall doubles along it, and their gap too.
		CHECK(Near(FaceCenter(scene, left, 0, -1.0f), leftMin));
		CHECK(WorldSize(scene, left, 0) == doctest::Approx(4.0f));
		CHECK(WorldSize(scene, right, 0) == doctest::Approx(4.0f));
		CHECK(glm::length(FaceCenter(scene, right, 0, 1.0f) - leftMin) == doctest::Approx(10.0f));

		// Turned differently, they fall back to the world's axes: a post turned off the X axis only moves.
		Scene other;
		Entity floor = CreateBox(other, "Floor", glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(4.0f, 0.2f, 4.0f));
		Entity post = CreateBox(other, "Post", glm::vec3(1.5f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 30.0f), glm::vec3(0.2f, 2.0f, 0.2f));
		Entity marker = CreateEntity(other, "Marker", glm::vec3(-1.0f, 0.0f, 0.0f));
		const TransformComponent postStart = post.GetComponent<TransformComponent>();
		const float postWidth = WorldSize(other, post, 0);
		layout = Measure(other, { floor, post, marker });
		CHECK(layout.GetSpace() == BoxResize::Space::World);
		CHECK(layout.GetResizedEntities(0) == Ids({ floor }));
		CHECK(layout.GetMovedEntities(0) == Ids({ post, marker }));
		const float minX = layout.GetFaceCenter(0, 0, BoxResize::Side::Min).x;
		const float size = layout.GetSize(0, 0);
		Resize(other, layout, 0, BoxResize::Side::Max, BoxResize::Target { size * 2.0f, 0.0f });
		CHECK(WorldSize(other, floor, 0) == doctest::Approx(8.0f));
		// The post keeps its shape exactly, its center stretched with the box; the empty's origin likewise.
		CHECK(post.GetComponent<TransformComponent>().Rotation == postStart.Rotation);
		CHECK(post.GetComponent<TransformComponent>().Scale == postStart.Scale);
		CHECK(WorldSize(other, post, 0) == doctest::Approx(postWidth));
		CHECK(post.GetComponent<TransformComponent>().Translation.x == doctest::Approx(minX + (1.5f - minX) * 2.0f));
		CHECK(marker.GetComponent<TransformComponent>().Translation.x == doctest::Approx(minX + (-1.0f - minX) * 2.0f));

		// World space for one turned entity: its box is the world's around it, and it only moves.
		BoxResize::Options world;
		world.BoxSpace = BoxResize::Space::World;
		layout = Measure(other, { post }, world);
		CHECK(layout.GetMovedEntities(0) == Ids({ post }));

		// Individually: a box per entity, each given the size.
		BoxResize::Options individually;
		individually.Individually = true;
		layout = Measure(scene, { left, right }, individually);
		CHECK(layout.GetBoxCount() == 2);
		Resize(scene, layout, 1, BoxResize::Side::Max, BoxResize::Target { 3.0f, 0.0f });
		CHECK(WorldSize(scene, left, 1) == doctest::Approx(3.0f));
		CHECK(WorldSize(scene, right, 1) == doctest::Approx(3.0f));
	}

	TEST_CASE("Children keep their place in the world by default, and follow the parent when asked")
	{
		Scene scene;
		Entity parent = CreateEntity(scene, "Root", glm::vec3(1.0f, 0.0f, 2.0f), glm::vec3(0.0f, 30.0f, 0.0f), glm::vec3(1.0f, 2.0f, 1.0f));
		Entity beam = CreateBox(scene, "Beam", glm::vec3(0.5f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(3.0f, 0.5f, 0.5f), parent);
		// Turned about the resized axis (X): it keeps its world matrix exactly.
		Entity lamp = CreateEntity(scene, "Lamp", glm::vec3(0.4f, 0.6f, 0.0f), glm::vec3(35.0f, 0.0f, 0.0f), glm::vec3(0.3f, 0.2f, 0.25f), beam);
		// Turned freely: its position stays exactly, and its shape as closely as a transform without shear can.
		Entity sign = CreateEntity(scene, "Sign", glm::vec3(-0.3f, 0.2f, 0.1f), glm::vec3(20.0f, 50.0f, -10.0f), glm::vec3(0.2f), beam);
		Entity grandchild = CreateEntity(scene, "Bulb", glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f), lamp);
		const glm::mat4 lampWorld = scene.GetWorldTransform(lamp);
		const glm::mat4 signWorld = scene.GetWorldTransform(sign);
		const glm::mat4 bulbWorld = scene.GetWorldTransform(grandchild);
		const TransformComponent beamStart = beam.GetComponent<TransformComponent>();
		const TransformComponent lampStart = lamp.GetComponent<TransformComponent>();

		BoxResize::Layout layout = Measure(scene, { beam });
		CHECK(layout.GetKeptChildren() == Ids({ lamp, sign }));
		Resize(scene, layout, 0, BoxResize::Side::Max, BoxResize::Target { std::nullopt, 2.0f });
		CHECK(Near(scene.GetWorldTransform(lamp), lampWorld));
		CHECK(Near(scene.GetWorldTransform(grandchild), bulbWorld));
		CHECK(lamp.GetComponent<TransformComponent>().Rotation == lampStart.Rotation);
		CHECK(Near(glm::vec3(scene.GetWorldTransform(sign)[3]), glm::vec3(signWorld[3])));

		// Following: the children keep their local transforms and stretch with the beam.
		beam.GetComponent<TransformComponent>() = beamStart;
		beam.MarkModified<TransformComponent>();
		lamp.GetComponent<TransformComponent>() = lampStart;
		lamp.MarkModified<TransformComponent>();
		BoxResize::Options follow;
		follow.ChildrenMode = BoxResize::Children::Follow;
		layout = Measure(scene, { beam, lamp }, follow);
		CHECK(layout.GetEntities() == Ids({ beam }));
		CHECK(layout.GetKeptChildren().empty());
		Resize(scene, layout, 0, BoxResize::Side::Max, BoxResize::Target { std::nullopt, 2.0f });
		CHECK(lamp.GetComponent<TransformComponent>().Translation == lampStart.Translation);
		CHECK(Near(scene.GetWorldTransform(lamp), scene.GetWorldTransform(beam) * lampStart.GetTransform()));
		CHECK_FALSE(Near(scene.GetWorldTransform(lamp), lampWorld));
	}

	TEST_CASE("A dragged face snaps to the grid's absolute positions, or the size to whole steps, or to a surface")
	{
		Scene scene;
		// From x = -0.5 to 0.5: the +X face at 0.5.
		Entity cube = CreateBox(scene, "Cube", glm::vec3(0.0f));
		BoxResize::Layout layout = Measure(scene, { cube });
		BoxResize::Snap grid;
		grid.GridStep = 0.5f;
		CHECK(layout.GetDraggedSize(0, BoxResize::Side::Max, 0.37f, {}) == doctest::Approx(1.37f));
		CHECK(layout.GetDraggedSize(0, BoxResize::Side::Max, 0.37f, grid) == doctest::Approx(1.5f));
		CHECK(layout.GetDraggedSize(0, BoxResize::Side::Max, 0.6f, grid) == doctest::Approx(1.5f));
		CHECK(layout.GetDraggedSize(0, BoxResize::Side::Max, 0.8f, grid) == doctest::Approx(2.0f));
		// The -X face (at -0.5) moving out snaps to -1.0.
		CHECK(layout.GetDraggedSize(0, BoxResize::Side::Min, 0.3f, grid) == doctest::Approx(1.5f));
		BoxResize::Snap surface;
		surface.SurfacePoint = glm::vec3(3.0f, 7.0f, -2.0f);
		CHECK(layout.GetDraggedSize(0, BoxResize::Side::Max, 0.1f, surface) == doctest::Approx(3.5f));
		surface.GridStep = 0.5f;
		CHECK(layout.GetDraggedSize(0, BoxResize::Side::Max, 0.1f, surface) == doctest::Approx(3.5f));

		// Off the world's axes there are no grid positions: the size takes whole steps.
		Entity turned = CreateBox(scene, "Turned", glm::vec3(0.0f), glm::vec3(0.0f, 30.0f, 0.0f), glm::vec3(1.3f, 1.0f, 1.0f));
		layout = Measure(scene, { turned });
		CHECK(layout.GetDraggedSize(0, BoxResize::Side::Max, 0.5f, grid) == doctest::Approx(2.0f));
		CHECK(layout.GetDraggedSize(0, BoxResize::Side::Max, -5.0f, grid) == doctest::Approx(0.5f));
	}

	TEST_CASE("A drag is one undo step, a drag back to the start records none, and a cancelled drag restores exactly")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity beam = CreateBox(scene, "Beam", glm::vec3(1.0f, 0.25f, -2.0f), glm::vec3(0.0f, 30.0f, 0.0f), glm::vec3(4.0f, 0.5f, 0.5f));
		Entity bolt = CreateEntity(scene, "Bolt", glm::vec3(0.3f, 0.5f, 0.0f), glm::vec3(20.0f, 0.0f, 0.0f), glm::vec3(0.1f), beam);
		const glm::mat4 boltWorld = scene.GetWorldTransform(bolt);
		const nlohmann::json before = Snapshot(context);
		const std::vector<UUID> ids = Ids({ beam });

		std::string error;
		CHECK_FALSE(BoxResizeDrag::Begin(context, ids, 5, BoxResize::Side::Max, {}, &error));
		std::optional<BoxResizeDrag> drag = BoxResizeDrag::Begin(context, ids, 0, BoxResize::Side::Max, {}, &error);
		REQUIRE_MESSAGE(drag, error);
		CHECK(drag->GetStartSize() == doctest::Approx(4.0f));
		for (int frame = 1; frame <= 5; frame++)
			REQUIRE(drag->Update(context, 4.0f + 0.5f * static_cast<float>(frame), &error));
		drag->End(context);
		CHECK(WorldSize(scene, beam, 0) == doctest::Approx(6.5f));
		CHECK(Near(scene.GetWorldTransform(bolt), boltWorld));
		const std::vector<std::string> history = context.GetUndoStack().GetHistory();
		REQUIRE(history.size() == 1);
		CHECK(history[0] == "Resize 'Beam'");
		const nlohmann::json after = Snapshot(context);
		REQUIRE(context.Undo());
		CHECK(Snapshot(context) == before);
		REQUIRE(context.Redo());
		CHECK(Snapshot(context) == after);

		// Back to the start (within the float noise of its size): exactly as before, and no step.
		drag = BoxResizeDrag::Begin(context, ids, 0, BoxResize::Side::Min, {}, &error);
		REQUIRE(drag);
		REQUIRE(drag->Update(context, 9.0f));
		REQUIRE(drag->Update(context, drag->GetStartSize() * (1.0f + 4e-7f)));
		drag->End(context);
		CHECK(context.GetUndoStack().GetHistory().size() == 1);
		CHECK(Snapshot(context) == after);

		// Cancelled: exactly as before, the stack as it was; a size below the smallest clamps.
		drag = BoxResizeDrag::Begin(context, ids, 2, BoxResize::Side::Max, {}, &error);
		REQUIRE(drag);
		REQUIRE(drag->Update(context, 0.0f));
		CHECK(drag->GetSize() == BoxResize::c_MinSize);
		CHECK(WorldSize(scene, beam, 2) == doctest::Approx(BoxResize::c_MinSize));
		REQUIRE(drag->Cancel(context, &error));
		CHECK(Snapshot(context) == after);
		CHECK(context.GetUndoStack().GetHistory().size() == 1);
	}

	TEST_CASE("A box collider's extents in the world follow the resize")
	{
		Scene scene;
		Entity wall = CreateBox(scene, "Wall", glm::vec3(0.0f), glm::vec3(0.0f, 45.0f, 0.0f), glm::vec3(2.0f, 3.0f, 0.25f), {}, glm::vec3(0.5f, 0.5f, 0.5f),
			glm::vec3(0.0f, 0.5f, 0.0f));
		const BoxResize::Layout layout = Measure(scene, { wall });
		Resize(scene, layout, 1, BoxResize::Side::Max, BoxResize::Target { 5.0f, 0.0f });
		// The bottom stayed at the origin's height.
		CHECK(FaceCenter(scene, wall, 1, -1.0f).y == doctest::Approx(0.0f).epsilon(1e-5));

		// What physics builds from it: rays from above and below meet the wall's top at 5 m and its bottom at 0, and one along
		// its width (turned 45 degrees) meets its end 1 m from its center.
		scene.OnRuntimeStart();
		scene.OnUpdateRuntime(scene.GetSettings().FixedTimestep);
		PhysicsSystem* physics = scene.GetSystem<PhysicsSystem>();
		REQUIRE(physics);
		const std::optional<RaycastHit> top = physics->Raycast(glm::vec3(0.0f, 20.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 40.0f);
		REQUIRE(top);
		CHECK(top->HitEntity == wall);
		CHECK(top->Point.y == doctest::Approx(5.0f).epsilon(1e-3));
		const std::optional<RaycastHit> bottom = physics->Raycast(glm::vec3(0.0f, -20.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), 40.0f);
		REQUIRE(bottom);
		CHECK(bottom->Point.y == doctest::Approx(0.0f).epsilon(1e-3));
		const glm::vec3 along = glm::normalize(glm::vec3(1.0f, 0.0f, -1.0f));
		const std::optional<RaycastHit> end = physics->Raycast(glm::vec3(0.0f, 2.5f, 0.0f) + along * 10.0f, -along, 20.0f);
		REQUIRE(end);
		CHECK(glm::length(end->Point - glm::vec3(0.0f, 2.5f, 0.0f)) == doctest::Approx(1.0f).epsilon(1e-3));
		scene.OnRuntimeStop();
	}

	TEST_CASE("A decal is measured by its box, and its top face moves while its bottom stays")
	{
		Scene scene;
		Entity decal = CreateEntity(scene, "Decal", glm::vec3(1.0f, 2.0f, 3.0f));
		decal.AddComponent<DecalComponent>().Size = glm::vec3(2.0f, 1.0f, 4.0f);
		const AABB bounds = BoxResize::GetLocalBounds(scene, decal);
		REQUIRE(bounds.IsValid());
		CHECK(Near(bounds.Min, glm::vec3(-1.0f, -0.5f, -2.0f)));
		CHECK(Near(bounds.Max, glm::vec3(1.0f, 0.5f, 2.0f)));
		const BoxResize::Layout layout = Measure(scene, { decal });
		Resize(scene, layout, 1, BoxResize::Side::Max, BoxResize::Target { 3.0f, 0.0f });
		// The box is 3 m deep from its old bottom face (y 1.5): its scale grew and its center rose, its size stayed.
		const glm::mat4 world = scene.GetWorldTransform(decal);
		CHECK(glm::length(glm::vec3(world[1])) * decal.GetComponent<DecalComponent>().Size.y == doctest::Approx(3.0f).epsilon(1e-5));
		CHECK(glm::vec3(world * glm::vec4(0.0f, -0.5f, 0.0f, 1.0f)).y == doctest::Approx(1.5f).epsilon(1e-5));
		CHECK(decal.GetComponent<DecalComponent>().Size == glm::vec3(2.0f, 1.0f, 4.0f));
	}

	TEST_CASE("A decal whose size is negative or below the least size is measured as the renderer draws it")
	{
		Scene scene;
		Entity decal = CreateEntity(scene, "Decal", glm::vec3(0.0f));
		// A file, a script or entity.setComponent can write what the Inspector's ranges refuse: the renderer draws c_MinSize then.
		decal.AddComponent<DecalComponent>().Size = glm::vec3(-2.0f, 0.0f, 3.0f);
		const AABB bounds = BoxResize::GetLocalBounds(scene, decal);
		REQUIRE(bounds.IsValid());
		const float least = DecalComponent::c_MinSize * 0.5f;
		CHECK(Near(bounds.Min, glm::vec3(-least, -least, -1.5f)));
		CHECK(Near(bounds.Max, glm::vec3(least, least, 1.5f)));
	}

	TEST_CASE("A box as a change of size leaves it: the moved faces only, without measuring again")
	{
		Scene scene;
		Entity beam = CreateBox(scene, "Beam", glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 30.0f, 0.0f), glm::vec3(4.0f, 0.5f, 0.5f));
		const BoxResize::Layout layout = Measure(scene, { beam });
		const glm::vec3 minFace = layout.GetFaceCenter(0, 0, BoxResize::Side::Min);
		const glm::vec3 maxFace = layout.GetFaceCenter(0, 0, BoxResize::Side::Max);
		const glm::vec3 axis = layout.GetAxis(0, 0);
		const BoxResize::BoxChange longer { 0, BoxResize::Side::Max, 7.0f };
		CHECK(Near(layout.GetFaceCenter(0, 0, BoxResize::Side::Min, longer), minFace));
		CHECK(Near(layout.GetFaceCenter(0, 0, BoxResize::Side::Max, longer), maxFace + axis * 3.0f));
		const BoxResize::BoxChange both { 0, BoxResize::Side::Both, 6.0f };
		CHECK(Near(layout.GetFaceCenter(0, 0, BoxResize::Side::Min, both), minFace - axis));
		CHECK(Near(layout.GetFaceCenter(0, 0, BoxResize::Side::Max, both), maxFace + axis));
		// The box the resize writes is the box the change describes.
		Resize(scene, layout, 0, BoxResize::Side::Max, BoxResize::Target { 7.0f, 0.0f });
		const std::array<glm::vec3, 8> drawn = layout.GetCorners(0, longer);
		const std::array<glm::vec3, 8> measured = Measure(scene, { beam }).GetCorners(0);
		for (size_t corner = 0; corner < drawn.size(); corner++)
			CHECK(Near(drawn[corner], measured[corner], 1e-4f));
	}

	TEST_CASE("A drag update to the size the box has writes nothing")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity beam = CreateBox(scene, "Beam", glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(4.0f, 0.5f, 0.5f));
		std::string error;
		std::optional<BoxResizeDrag> drag = BoxResizeDrag::Begin(context, Ids({ beam }), 0, BoxResize::Side::Max, {}, &error);
		REQUIRE_MESSAGE(drag, error);
		REQUIRE(drag->Update(context, 5.0f, &error));
		// Every write of the transform signals it: counted through the registry's update signal.
		int writes = 0;
		struct Counter
		{
			int* Count;
			void OnUpdate(entt::registry&, entt::entity) { (*Count)++; }
		} counter { &writes };
		scene.GetRegistry().on_update<TransformComponent>().connect<&Counter::OnUpdate>(counter);
		const uint64_t undo = context.GetUndoStack().GetVersion();
		// The mouse held still: the same size frame after frame.
		for (int frame = 0; frame < 3; frame++)
			REQUIRE(drag->Update(context, 5.0f, &error));
		CHECK(writes == 0);
		CHECK(context.GetUndoStack().GetVersion() == undo);
		REQUIRE(drag->Update(context, 5.5f, &error));
		CHECK(writes == 1);
		CHECK(context.GetUndoStack().GetVersion() != undo);
		CHECK(WorldSize(scene, beam, 0) == doctest::Approx(5.5f));
		scene.GetRegistry().on_update<TransformComponent>().disconnect<&Counter::OnUpdate>(counter);
		drag->End(context);
	}
}

TEST_SUITE("Editor.Shaping.Commands")
{
	TEST_CASE("entity.resize grows a beam from one end in one undo step and reports what it did")
	{
		EditorContext context(EditorContextSpecification { false });
		EditorCommandRegistry commands;
		Scene& scene = *context.GetEditScene();
		Entity beam = CreateBox(scene, "Beam", glm::vec3(0.0f, 0.25f, 0.0f), glm::vec3(0.0f, 30.0f, 0.0f), glm::vec3(4.0f, 0.5f, 0.5f));
		Entity lamp = CreateEntity(scene, "Lamp", glm::vec3(0.25f, 1.0f, 0.0f), glm::vec3(45.0f, 0.0f, 0.0f), glm::vec3(0.2f), beam);
		const glm::vec3 minFace = FaceCenter(scene, beam, 0, -1.0f);
		const glm::mat4 lampWorld = scene.GetWorldTransform(lamp);
		const nlohmann::json before = Snapshot(context);

		const EditorCommandResult result = commands.Execute(context, "entity.resize", { { "entities", { UUIDToJson(beam.GetUUID()) } }, { "axis", "x" },
			{ "side", "max" }, { "delta", 1.5 } });
		REQUIRE_MESSAGE(result.Success, result.Error);
		CHECK(result.Value["space"] == "local");
		REQUIRE(result.Value["boxes"].size() == 1);
		CHECK(result.Value["boxes"][0]["before"].get<double>() == doctest::Approx(4.0));
		CHECK(result.Value["boxes"][0]["after"].get<double>() == doctest::Approx(5.5));
		CHECK(result.Value["resized"] == nlohmann::json::array({ UUIDToJson(beam.GetUUID()) }));
		CHECK(result.Value["moved"].empty());
		CHECK(result.Value["keptChildren"] == nlohmann::json::array({ UUIDToJson(lamp.GetUUID()) }));
		CHECK(WorldSize(scene, beam, 0) == doctest::Approx(5.5f));
		CHECK(Near(FaceCenter(scene, beam, 0, -1.0f), minFace));
		CHECK(Near(scene.GetWorldTransform(lamp), lampWorld));
		const std::vector<std::string> history = context.GetUndoStack().GetHistory();
		REQUIRE(history.size() == 1);
		CHECK(history[0] == "Resize 'Beam'");
		REQUIRE(context.Undo());
		CHECK(Snapshot(context) == before);

		// A size, from the other end; the children following.
		REQUIRE(commands.Execute(context, "entity.resize", { { "entities", { UUIDToJson(beam.GetUUID()) } }, { "axis", "x" }, { "side", "min" },
			{ "size", 2.0 }, { "children", "follow" } }).Success);
		CHECK(WorldSize(scene, beam, 0) == doctest::Approx(2.0f));
		CHECK_FALSE(Near(scene.GetWorldTransform(lamp), lampWorld));

		// Two posts given a height each.
		Entity left = CreateBox(scene, "Left", glm::vec3(-2.0f, 0.5f, 0.0f));
		Entity right = CreateBox(scene, "Right", glm::vec3(2.0f, 0.5f, 0.0f), glm::vec3(0.0f, 90.0f, 0.0f), glm::vec3(1.0f, 2.0f, 1.0f));
		const EditorCommandResult posts = commands.Execute(context, "entity.resize", { { "entities", { UUIDToJson(left.GetUUID()), UUIDToJson(right.GetUUID()) } },
			{ "axis", "y" }, { "size", 3.0 }, { "individually", true } });
		REQUIRE_MESSAGE(posts.Success, posts.Error);
		CHECK(posts.Value["boxes"].size() == 2);
		CHECK(WorldSize(scene, left, 1) == doctest::Approx(3.0f));
		CHECK(WorldSize(scene, right, 1) == doctest::Approx(3.0f));
		CHECK(FaceCenter(scene, right, 1, -1.0f).y == doctest::Approx(-0.5f));
		CHECK(context.GetUndoStack().GetHistory().size() == 2);
	}

	TEST_CASE("entity.resize refuses invalid input and what it cannot measure, changing nothing")
	{
		EditorContext context(EditorContextSpecification { false });
		EditorCommandRegistry commands;
		Scene& scene = *context.GetEditScene();
		Entity beam = CreateBox(scene, "Beam", glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(4.0f, 0.5f, 0.5f));
		Entity empty = CreateEntity(scene, "Empty", glm::vec3(1.0f));
		const nlohmann::json id = UUIDToJson(beam.GetUUID());
		const nlohmann::json before = Snapshot(context);

		const auto refuse = [&](const nlohmann::json& parameters, EditorCommandError kind)
		{
			CAPTURE(parameters.dump());
			const EditorCommandResult result = commands.Execute(context, "entity.resize", parameters);
			CHECK_FALSE(result.Success);
			CHECK(result.ErrorKind == kind);
			CHECK_FALSE(result.Error.empty());
			CHECK(Snapshot(context) == before);
			CHECK(context.GetUndoStack().GetHistory().empty());
		};
		const EditorCommandError invalid = EditorCommandError::InvalidParameters;
		refuse({ { "axis", "x" }, { "size", 2.0 } }, invalid);
		refuse({ { "entities", nlohmann::json::array() }, { "axis", "x" }, { "size", 2.0 } }, invalid);
		refuse({ { "entities", { UUIDToJson(UUID()) } }, { "axis", "x" }, { "size", 2.0 } }, invalid);
		refuse({ { "entities", { id } }, { "size", 2.0 } }, invalid);
		refuse({ { "entities", { id } }, { "axis", "w" }, { "size", 2.0 } }, invalid);
		refuse({ { "entities", { id } }, { "axis", "x" }, { "side", "left" }, { "size", 2.0 } }, invalid);
		refuse({ { "entities", { id } }, { "axis", "x" }, { "space", "view" }, { "size", 2.0 } }, invalid);
		refuse({ { "entities", { id } }, { "axis", "x" }, { "children", "drop" }, { "size", 2.0 } }, invalid);
		refuse({ { "entities", { id } }, { "axis", "x" } }, invalid);
		refuse({ { "entities", { id } }, { "axis", "x" }, { "size", 2.0 }, { "delta", 1.0 } }, invalid);
		refuse({ { "entities", { id } }, { "axis", "x" }, { "size", 0.0 } }, invalid);
		refuse({ { "entities", { id } }, { "axis", "x" }, { "size", 2.0e6 } }, invalid);
		refuse({ { "entities", { id } }, { "axis", "x" }, { "size", "big" } }, invalid);
		refuse({ { "entities", { id } }, { "axis", "x" }, { "individually", "yes" }, { "size", 2.0 } }, invalid);
		// Valid requests the scene cannot carry out.
		const EditorCommandError failed = EditorCommandError::Failed;
		refuse({ { "entities", { id } }, { "axis", "x" }, { "delta", -4.0 } }, failed);
		refuse({ { "entities", { id } }, { "axis", "x" }, { "delta", 1.0e30 } }, failed);
		refuse({ { "entities", { UUIDToJson(empty.GetUUID()) } }, { "axis", "x" }, { "size", 2.0 } }, failed);
	}

	TEST_CASE("entity.resize is an edit of the scene toolset")
	{
		EditorCommandRegistry commands;
		const EditorCommand* command = commands.Find("entity.resize");
		REQUIRE(command);
		CHECK(command->Kind == EditorCommandKind::Edit);
		CHECK_FALSE(command->MayDefer);
		CHECK(command->Parameters["required"] == nlohmann::json::array({ "entities", "axis" }));
#if defined(STRATA_TESTS_HAVE_CLI)
		CHECK(CLI::McpToolsets::GetGroupToolset("entity.resize") == "scene");
		CHECK_FALSE(CLI::McpToolsets::IsCore("entity.resize"));
#endif
	}
}
