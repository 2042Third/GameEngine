// The running physics world's colliders as particles collide with them (PhysicsCollisionShapes, the ICollisionShapes
// PhysicsSystem registers): shapes in world space by the world's scaling rules, nearest first, filtered by layer and box.
// VFX.System checks that a playing scene's effects gather them.

#include "Physics/PhysicsTestUtils.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Physics/PhysicsSystem.h"
#include "Strata/Scene/SceneServices.h"

#include <doctest/doctest.h>
#include <glm/gtc/quaternion.hpp>

#include <vector>

using namespace Strata;
using namespace Strata::Tests;

TEST_SUITE("Physics.CollisionShapes")
{
	TEST_CASE("Colliders near a box come as world-space shapes, nearest first")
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
		// The ball's sphere (its radius by the largest scale), the arm's capsule, the ground, the crate: by distance.
		CHECK(found[0].Kind == CollisionShapeKind::Sphere);
		CHECK(found[0].EntityID == ball.GetUUID());
		CHECK(glm::length(found[0].Center - glm::vec3(0.0f, 3.0f, 0.0f)) < 1.0e-4f);
		CHECK(found[0].Radius == doctest::Approx(1.5f));
		CHECK(found[0].Layer == 2u);
		CHECK(found[0].Moving);
		CHECK(found[1].Kind == CollisionShapeKind::Capsule);
		CHECK(found[1].EntityID == arm.GetUUID());
		CHECK(glm::length(found[1].Center - glm::vec3(0.0f, 4.5f, 0.0f)) < 1.0e-4f);
		CHECK(found[1].HalfHeight == doctest::Approx(0.75f));
		CHECK(found[1].Radius == doctest::Approx(0.5f));
		CHECK(found[1].Moving);
		CHECK(found[2].Kind == CollisionShapeKind::Box);
		CHECK(found[2].HalfExtents == glm::vec3(50.0f, 0.5f, 50.0f));
		CHECK_FALSE(found[2].Moving);
		CHECK(found[3].EntityID == crate.GetUUID());
		CHECK(glm::length(found[3].HalfExtents - glm::vec3(2.0f, 1.0f, 1.0f)) < 1.0e-4f);
		CHECK(std::abs(glm::dot(found[3].Rotation, glm::angleAxis(0.5f, glm::vec3(0.0f, 1.0f, 0.0f)))) == doctest::Approx(1.0f));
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

	TEST_CASE("The static version changes with colliders and stays without changes")
	{
		Scene scene;
		Entity crate = CreateStaticBox(scene, "Crate", glm::vec3(0.0f), glm::vec3(1.0f));
		scene.OnRuntimeStart();
		ICollisionShapes* shapes = scene.GetService<ICollisionShapes>();
		REQUIRE(shapes != nullptr);
		const uint64_t first = shapes->GetStaticVersion();
		CHECK(shapes->GetStaticVersion() == first);
		crate.GetComponent<BoxColliderComponent>().HalfExtents = glm::vec3(2.0f);
		crate.MarkModified<BoxColliderComponent>();
		const uint64_t edited = shapes->GetStaticVersion();
		CHECK(edited != first);
		CHECK(shapes->GetStaticVersion() == edited);
		// A moved collider counts once the scene's world transforms follow (the scene's update).
		crate.GetTransform().Translation = glm::vec3(1.0f, 0.0f, 0.0f);
		crate.MarkModified<TransformComponent>();
		StepScene(scene, 1);
		const uint64_t moved = shapes->GetStaticVersion();
		CHECK(moved != edited);
		CHECK(shapes->GetStaticVersion() == moved);
		scene.OnRuntimeStop();
	}
}
