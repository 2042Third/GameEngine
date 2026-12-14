// The running physics world's colliders as particles collide with them (PhysicsCollisionShapes, the ICollisionShapes
// PhysicsSystem registers): shapes in world space by the world's scaling rules, those whose bounds come nearest first,
// filtered by layer and box, static bodies' kept between calls. VFX.System checks that a playing scene's effects gather
// them.

#include "Physics/PhysicsTestUtils.h"
#include "Strata/Physics/PhysicsCollisionShapes.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Physics/PhysicsSystem.h"
#include "Strata/Scene/SceneServices.h"
#include "TestHelpers.h"

#include <doctest/doctest.h>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	Ref<const PhysicsMeshData> CreateBoxMesh(const glm::vec3& halfExtents)
	{
		Ref<PhysicsMeshData> mesh = CreateRef<PhysicsMeshData>();
		for (int index = 0; index < 8; index++)
			mesh->Positions.emplace_back((index & 1) ? halfExtents.x : -halfExtents.x, (index & 2) ? halfExtents.y : -halfExtents.y, (index & 4) ? halfExtents.z : -halfExtents.z);
		mesh->Indices = { 0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4, 2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5 };
		return mesh;
	}

}

TEST_SUITE("Physics.CollisionShapes")
{
	TEST_CASE("Colliders near a box come as world-space shapes, nearest bounds first")
	{
		Scene scene;
		CreateGround(scene);
		Entity crate = CreateStaticBox(scene, "Crate", glm::vec3(3.0f, 1.0f, 0.0f), glm::vec3(1.0f));
		crate.GetTransform().Rotation = glm::angleAxis(0.5f, glm::vec3(0.0f, 1.0f, 0.0f));
		crate.GetTransform().Scale = glm::vec3(2.0f, 1.0f, 1.0f);
		crate.MarkModified<TransformComponent>();

		Entity ball = scene.CreateEntity("Ball");
		ball.GetTransform().Translation = glm::vec3(0.0f, 3.0f, 0.0f);
		ball.GetTransform().Scale = glm::vec3(1.0f, 3.0f, 1.0f);
		ball.MarkModified<TransformComponent>();
		RigidBodyComponent& body = ball.AddComponent<RigidBodyComponent>();
		body.Type = RigidBodyType::Kinematic;
		body.Layer = 2;
		ball.AddComponent<SphereColliderComponent>().Radius = 0.5f;
		// A capsule on a child the ball's body takes in.
		Entity arm = scene.CreateEntity("Arm");
		REQUIRE(scene.SetParent(arm, ball, false));
		arm.GetTransform().Translation = glm::vec3(0.0f, 0.5f, 0.0f);
		arm.MarkModified<TransformComponent>();
		arm.AddComponent<CapsuleColliderComponent>().HalfHeight = 0.25f;

		Entity trigger = CreateStaticBox(scene, "Trigger", glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.5f));
		trigger.AddComponent<RigidBodyComponent>().Type = RigidBodyType::Static;
		trigger.GetComponent<RigidBodyComponent>().IsTrigger = true;
		Entity far = CreateStaticBox(scene, "Far", glm::vec3(40.0f, 1.0f, 0.0f), glm::vec3(0.5f));

		scene.OnRuntimeStart();
		ICollisionShapes* shapes = scene.GetService<ICollisionShapes>();
		REQUIRE(shapes != nullptr);

		std::vector<CollisionShape> found;
		const uint32_t count = shapes->GatherShapes(glm::vec3(0.0f, 2.2f, 0.0f), glm::vec3(5.0f), ~0u, 32, found);
		REQUIRE(count == 4);
		REQUIRE(found.size() == 4);
		// By how near their bounds come to the center: the ball's sphere (its radius by the largest scale; it holds the
		// center), the turned crate (0.8 away), the arm's capsule (1.05), the ground (2.2).
		CHECK(found[0].Kind == CollisionShapeKind::Sphere);
		CHECK(found[0].EntityID == ball.GetUUID());
		CHECK(glm::length(found[0].Center - glm::vec3(0.0f, 3.0f, 0.0f)) < 1.0e-4f);
		CHECK(found[0].Radius == doctest::Approx(1.5f));
		CHECK(found[0].Layer == 2u);
		CHECK(found[0].Moving);
		CHECK(found[1].EntityID == crate.GetUUID());
		CHECK(found[1].Kind == CollisionShapeKind::Box);
		CHECK(glm::length(found[1].HalfExtents - glm::vec3(2.0f, 1.0f, 1.0f)) < 1.0e-4f);
		CHECK(std::abs(glm::dot(found[1].Rotation, glm::angleAxis(0.5f, glm::vec3(0.0f, 1.0f, 0.0f)))) == doctest::Approx(1.0f));
		CHECK_FALSE(found[1].Moving);
		CHECK(found[2].Kind == CollisionShapeKind::Capsule);
		CHECK(found[2].EntityID == arm.GetUUID());
		CHECK(glm::length(found[2].Center - glm::vec3(0.0f, 4.5f, 0.0f)) < 1.0e-4f);
		CHECK(found[2].HalfHeight == doctest::Approx(0.75f));
		CHECK(found[2].Radius == doctest::Approx(0.5f));
		CHECK(found[2].Moving);
		CHECK(found[3].Kind == CollisionShapeKind::Box);
		CHECK(found[3].HalfExtents == glm::vec3(50.0f, 0.5f, 50.0f));
		CHECK_FALSE(found[3].Moving);
		for (const CollisionShape& shape : found)
		{
			CHECK(shape.EntityID != trigger.GetUUID());
			CHECK(shape.EntityID != far.GetUUID());
		}

		// The same scene gives the same list; the mask and the count limit it; appended, never cleared.
		std::vector<CollisionShape> again;
		shapes->GatherShapes(glm::vec3(0.0f, 2.2f, 0.0f), glm::vec3(5.0f), ~0u, 32, again);
		CHECK(again == found);
		std::vector<CollisionShape> layered = { CollisionShape() };
		CHECK(shapes->GatherShapes(glm::vec3(0.0f, 2.2f, 0.0f), glm::vec3(5.0f), 1u << 2, 32, layered) == 2);
		CHECK(layered.size() == 3);
		std::vector<CollisionShape> nearest;
		CHECK(shapes->GatherShapes(glm::vec3(0.0f, 2.2f, 0.0f), glm::vec3(5.0f), ~0u, 1, nearest) == 1);
		CHECK(nearest[0] == found[0]);
		std::vector<CollisionShape> none;
		CHECK(shapes->GatherShapes(glm::vec3(0.0f, 2.2f, 0.0f), glm::vec3(5.0f), 0u, 32, none) == 0);
		CHECK(shapes->GatherShapes(glm::vec3(0.0f, 2.2f, 0.0f), glm::vec3(5.0f), ~0u, 0, none) == 0);
		CHECK(none.empty());
		scene.OnRuntimeStop();
	}

	TEST_CASE("Static bodies' shapes are kept until they change; moving bodies' follow every step")
	{
		Scene scene;
		Entity crate = CreateStaticBox(scene, "Crate", glm::vec3(0.0f), glm::vec3(1.0f));
		Entity box = CreateDynamicBox(scene, "Box", glm::vec3(0.0f, 3.0f, 0.0f));
		scene.OnRuntimeStart();
		auto* shapes = dynamic_cast<PhysicsCollisionShapes*>(scene.GetService<ICollisionShapes>());
		REQUIRE(shapes != nullptr);
		const auto gather = [&]()
		{
			std::vector<CollisionShape> found;
			shapes->GatherShapes(glm::vec3(0.0f), glm::vec3(10.0f), ~0u, 32, found);
			return found;
		};
		const auto find = [](const std::vector<CollisionShape>& found, const Entity& entity)
		{
			const auto it = std::find_if(found.begin(), found.end(), [&](const CollisionShape& shape) { return shape.EntityID == entity.GetUUID(); });
			REQUIRE(it != found.end());
			return *it;
		};
		CHECK(gather().size() == 2);
		CHECK(shapes->GetCachedBodyCount() == 1); // The crate; the falling box is made again every call

		// The box falls: its shape follows the step without anything else changing.
		StepScene(scene, 10);
		const std::vector<CollisionShape> fallen = gather();
		CHECK(find(fallen, box).Center.y < 3.0f - 1.0e-3f);
		CHECK(find(fallen, crate).Center == glm::vec3(0.0f));
		CHECK(shapes->GetCachedBodyCount() == 1);

		// An edited collider and a moved static body come anew.
		crate.GetComponent<BoxColliderComponent>().HalfExtents = glm::vec3(2.0f);
		crate.MarkModified<BoxColliderComponent>();
		CHECK(find(gather(), crate).HalfExtents == glm::vec3(2.0f));
		crate.GetTransform().Translation = glm::vec3(1.0f, 0.0f, 0.0f);
		crate.MarkModified<TransformComponent>();
		StepScene(scene, 1);
		CHECK(glm::length(find(gather(), crate).Center - glm::vec3(1.0f, 0.0f, 0.0f)) < 1.0e-5f);
		CHECK(shapes->GetCachedBodyCount() == 1);

		// A turned, scaled static body: its offset turns and scales with it.
		Entity turned = CreateStaticBox(scene, "Turned", glm::vec3(-3.0f, 0.0f, 0.0f), glm::vec3(0.5f, 0.25f, 0.5f));
		turned.GetComponent<BoxColliderComponent>().Offset = glm::vec3(1.0f, 0.0f, 0.0f);
		turned.MarkModified<BoxColliderComponent>();
		turned.GetTransform().Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		turned.GetTransform().Scale = glm::vec3(2.0f);
		turned.MarkModified<TransformComponent>();
		StepScene(scene, 1);
		const CollisionShape placed = find(gather(), turned);
		CHECK(glm::length(placed.Center - glm::vec3(-3.0f, 0.0f, -2.0f)) < 1.0e-4f);
		CHECK(glm::length(placed.HalfExtents - glm::vec3(1.0f, 0.5f, 1.0f)) < 1.0e-5f);
		scene.OnRuntimeStop();
	}

	TEST_CASE("A wide ground beside the effect outranks small shapes that come less near")
	{
		Scene scene;
		Entity ground = CreateGround(scene);
		// The effect stands 0.5 m above the ground's top, 42 m from its center; 40 small boxes on a ring 2 to 4 m from it, all
		// above the ground, all nearer by their centers than the ground's.
		const glm::vec3 effect(30.0f, 0.5f, 30.0f);
		for (int index = 0; index < 40; index++)
		{
			const float angle = 6.2831853f * static_cast<float>(index) / 40.0f;
			const float distance = 2.0f + 2.0f * static_cast<float>(index % 4) / 3.0f;
			CreateStaticBox(scene, "Pebble" + std::to_string(index), effect + glm::vec3(std::cos(angle) * distance, 0.5f, std::sin(angle) * distance), glm::vec3(0.1f));
		}
		scene.OnRuntimeStart();
		ICollisionShapes* shapes = scene.GetService<ICollisionShapes>();
		REQUIRE(shapes != nullptr);
		std::vector<CollisionShape> found;
		CHECK(shapes->GatherShapes(effect, glm::vec3(5.0f), ~0u, 32, found) == 32);
		REQUIRE(!found.empty());
		CHECK(found[0].EntityID == ground.GetUUID());
		scene.OnRuntimeStop();
	}

	TEST_CASE("Convex meshes come as their scaled bounding box, offsets turn and scale with their entity, other meshes stay out")
	{
		ScopedJobSystem jobSystem(2);
		const Ref<const PhysicsMeshData> box = CreateBoxMesh(glm::vec3(0.5f));
		ScopedMeshProvider provider(CreateRef<FunctionMeshProvider>([&](AssetHandle) { return box; }));

		Scene scene;
		Entity rock = scene.CreateEntity("Rock");
		rock.GetTransform().Translation = glm::vec3(3.0f, 0.0f, 0.0f);
		rock.GetTransform().Scale = glm::vec3(2.0f, 1.0f, 1.0f);
		rock.AddComponent<MeshColliderComponent>().Mesh = UUID(0x7101);
		Entity slab = scene.CreateEntity("Slab");
		slab.GetTransform().Translation = glm::vec3(0.0f, -3.0f, 0.0f);
		MeshColliderComponent& slabCollider = slab.AddComponent<MeshColliderComponent>();
		slabCollider.Mesh = UUID(0x7102);
		slabCollider.Convex = false;
		// A box 1 m above its entity's origin, on an entity turned a quarter about Z and stretched 2 along Y: 2 m along -X.
		Entity plate = CreateStaticBox(scene, "Plate", glm::vec3(-2.0f, 0.0f, 0.0f), glm::vec3(0.5f));
		plate.GetComponent<BoxColliderComponent>().Offset = glm::vec3(0.0f, 1.0f, 0.0f);
		plate.GetTransform().Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		plate.GetTransform().Scale = glm::vec3(1.0f, 2.0f, 1.0f);
		plate.MarkModified<TransformComponent>();

		scene.OnRuntimeStart();
		PhysicsSystem& physics = GetPhysics(scene);
		REQUIRE(WaitUntil([&]()
		{
			StepScene(scene, 1);
			return physics.HasBody(rock) && physics.HasBody(slab);
		}, std::chrono::milliseconds(10000)));
		ICollisionShapes* shapes = scene.GetService<ICollisionShapes>();
		REQUIRE(shapes != nullptr);
		std::vector<CollisionShape> found;
		REQUIRE(shapes->GatherShapes(glm::vec3(0.0f), glm::vec3(10.0f), ~0u, 32, found) == 2);
		const auto findShape = [&](const Entity& entity) -> const CollisionShape*
		{
			for (const CollisionShape& shape : found)
			{
				if (shape.EntityID == entity.GetUUID())
					return &shape;
			}
			return nullptr;
		};
		const CollisionShape* rockShape = findShape(rock);
		REQUIRE(rockShape);
		CHECK(rockShape->Kind == CollisionShapeKind::Box);
		CHECK(rockShape->Approximate);
		CHECK(glm::length(rockShape->Center - glm::vec3(3.0f, 0.0f, 0.0f)) < 1.0e-4f);
		CHECK(glm::length(rockShape->HalfExtents - glm::vec3(1.0f, 0.5f, 0.5f)) < 1.0e-4f);
		const CollisionShape* plateShape = findShape(plate);
		REQUIRE(plateShape);
		CHECK_FALSE(plateShape->Approximate);
		CHECK(glm::length(plateShape->Center - glm::vec3(-4.0f, 0.0f, 0.0f)) < 1.0e-4f);
		CHECK(glm::length(plateShape->HalfExtents - glm::vec3(0.5f, 1.0f, 0.5f)) < 1.0e-4f);
		CHECK(findShape(slab) == nullptr);
		scene.OnRuntimeStop();
	}

	TEST_CASE("Edited scenes have no provider")
	{
		Scene scene;
		CreateStaticBox(scene, "Crate", glm::vec3(0.0f), glm::vec3(1.0f));
		CHECK(scene.GetService<ICollisionShapes>() == nullptr);
		scene.OnRuntimeStart();
		CHECK(scene.GetService<ICollisionShapes>() != nullptr);
		scene.OnRuntimeStop();
		CHECK(scene.GetService<ICollisionShapes>() == nullptr);
	}
}
