#include <doctest/doctest.h>

#include "Physics/PhysicsTestUtils.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Asset/EditorAssetManager.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Physics/PhysicsStaticGeometry.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/StaticGeometry.h"
#include "TestHelpers.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	Entity CreateBox(Scene& scene, const glm::vec3& position, const glm::vec3& halfExtents, const std::string& name)
	{
		Entity entity = scene.CreateEntity(name);
		entity.GetComponent<TransformComponent>().Translation = position;
		entity.MarkModified<TransformComponent>();
		entity.AddComponent<BoxColliderComponent>().HalfExtents = halfExtents;
		return entity;
	}

	const StaticGeometryShape* FindShape(const std::vector<StaticGeometryShape>& shapes, Entity entity)
	{
		const UUID id = entity.GetUUID();
		auto it = std::find_if(shapes.begin(), shapes.end(), [id](const StaticGeometryShape& shape) { return shape.Entity == id; });
		return it != shapes.end() ? &*it : nullptr;
	}

	bool Near(const glm::vec3& a, const glm::vec3& b, float tolerance = 1.0e-4f)
	{
		return glm::all(glm::lessThanEqual(glm::abs(a - b), glm::vec3(tolerance)));
	}

	// A project whose glTF model is a square floor at y = 0, imported by an editor asset manager (its mesh loads in the
	// background).
	struct FloorProject
	{
		Ref<EditorAssetManager> Manager;
		AssetHandle FloorMesh = UUID::Null();

		FloorProject()
		{
			const std::filesystem::path root = CreateTemporaryDirectory("StaticGeometryFloor");
			const std::filesystem::path models = root / "Assets" / "Models";
			REQUIRE(FileSystem::CreateDirectories(models));
			const std::vector<float> positions = { -4, 0, -4, -4, 0, 4, 4, 0, 4, -4, 0, -4, 4, 0, 4, 4, 0, -4 };
			const uint8_t* bytes = reinterpret_cast<const uint8_t*>(positions.data());
			REQUIRE(FileSystem::WriteBytes(models / "Floor.bin", std::vector<uint8_t>(bytes, bytes + positions.size() * sizeof(float))));
			const nlohmann::json gltf = {
				{ "asset", { { "version", "2.0" } } },
				{ "scenes", nlohmann::json::array({ { { "nodes", nlohmann::json::array({ 0 }) } } }) },
				{ "nodes", nlohmann::json::array({ { { "mesh", 0 } } }) },
				{ "meshes", nlohmann::json::array({ { { "primitives", nlohmann::json::array({ { { "attributes", { { "POSITION", 0 } } } } }) } } }) },
				{ "buffers", nlohmann::json::array({ { { "uri", "Floor.bin" }, { "byteLength", 72 } } }) },
				{ "bufferViews", nlohmann::json::array({ { { "buffer", 0 }, { "byteLength", 72 } } }) },
				{ "accessors", nlohmann::json::array({ { { "bufferView", 0 }, { "componentType", 5126 }, { "count", 6 }, { "type", "VEC3" } } }) }
			};
			const std::string text = JsonUtils::Dump(gltf);
			REQUIRE(FileSystem::WriteBytes(models / "Floor.gltf", std::vector<uint8_t>(text.begin(), text.end())));

			EditorAssetManagerSpecification specification;
			specification.AssetDirectory = root / "Assets";
			specification.CacheDirectory = root / ".strata" / "Cache";
			specification.WatchFiles = false;
			Manager = CreateRef<EditorAssetManager>(specification);
			Manager->Scan();
			const AssetHandle model = Manager->FindAssetByPath("Models/Floor.gltf");
			REQUIRE(model.IsValid());
			FloorMesh = DeriveSubAssetHandle(model, "Mesh/0");
			REQUIRE(Manager->GetAssetType(FloorMesh) == AssetType::Mesh);
		}
	};

}

TEST_SUITE("Physics.StaticGeometry")
{
	TEST_CASE("The physics module registers its static colliders as static geometry")
	{
		const std::vector<StaticGeometryRegistry::Entry> entries = StaticGeometryRegistry::GetAll();
		auto it = std::find_if(entries.begin(), entries.end(), [](const StaticGeometryRegistry::Entry& entry) { return entry.Name == "Colliders"; });
		REQUIRE(it != entries.end());
		CHECK(it->Gather == &GatherStaticColliders);
		// A second gatherer of the same name, or one without a name or function, is refused.
		CHECK_FALSE(StaticGeometryRegistry::Register("Colliders", &GatherStaticColliders));
		CHECK_FALSE(StaticGeometryRegistry::Register("", &GatherStaticColliders));
		CHECK_FALSE(StaticGeometryRegistry::Register("Nothing", nullptr));
		CHECK(StaticGeometryRegistry::GetAll().size() == entries.size());
	}

	TEST_CASE("Static colliders are in; dynamic, kinematic, trigger, character and inactive ones are out")
	{
		Scene scene;
		Entity plain = CreateBox(scene, { 0, 0, 0 }, { 5, 0.5f, 5 }, "Ground");
		Entity staticBody = CreateBox(scene, { 3, 1, 0 }, { 0.5f, 1, 0.5f }, "Pillar");
		RigidBodyComponent& staticRigidBody = staticBody.AddComponent<RigidBodyComponent>();
		staticRigidBody.Type = RigidBodyType::Static;
		staticRigidBody.Layer = 7;
		Entity dynamicBody = CreateBox(scene, { 0, 3, 0 }, { 0.5f, 0.5f, 0.5f }, "Crate");
		dynamicBody.AddComponent<RigidBodyComponent>().Type = RigidBodyType::Dynamic;
		Entity kinematicBody = CreateBox(scene, { 0, 3, 2 }, { 0.5f, 0.5f, 0.5f }, "Platform");
		kinematicBody.AddComponent<RigidBodyComponent>().Type = RigidBodyType::Kinematic;
		Entity trigger = CreateBox(scene, { 0, 3, 4 }, { 0.5f, 0.5f, 0.5f }, "Trigger");
		RigidBodyComponent& triggerBody = trigger.AddComponent<RigidBodyComponent>();
		triggerBody.Type = RigidBodyType::Static;
		triggerBody.IsTrigger = true;
		Entity character = CreateBox(scene, { 2, 3, 4 }, { 0.5f, 0.5f, 0.5f }, "Character");
		character.AddComponent<CharacterControllerComponent>();
		Entity inactive = CreateBox(scene, { 4, 3, 4 }, { 0.5f, 0.5f, 0.5f }, "Inactive");
		inactive.AddComponent<InactiveComponent>();
		// Children: a collider under a dynamic body is part of it; one under a static body (or none) is static.
		Entity dynamicChild = CreateBox(scene, { 0, 1, 0 }, { 0.2f, 0.2f, 0.2f }, "DynamicChild");
		REQUIRE(scene.SetParent(dynamicChild, dynamicBody, false));
		Entity staticChild = CreateBox(scene, { 0, 1, 0 }, { 0.2f, 0.2f, 0.2f }, "StaticChild");
		REQUIRE(scene.SetParent(staticChild, staticBody, false));
		scene.UpdateWorldTransforms();

		std::vector<StaticGeometryShape> shapes;
		std::vector<AssetHandle> pending;
		GatherStaticColliders(scene, AABB(), shapes, pending);
		CHECK(pending.empty());
		CHECK(shapes.size() == 3);
		const StaticGeometryShape* ground = FindShape(shapes, plain);
		REQUIRE(ground);
		CHECK(ground->Type == StaticGeometryShape::Kind::Box);
		CHECK(ground->Layer == 0);
		CHECK(Near(ground->Size, { 5, 0.5f, 5 }));
		CHECK(Near(ground->Bounds.Min, { -5, -0.5f, -5 }));
		CHECK(Near(ground->Bounds.Max, { 5, 0.5f, 5 }));
		const StaticGeometryShape* pillar = FindShape(shapes, staticBody);
		REQUIRE(pillar);
		CHECK(pillar->Layer == 7);
		const StaticGeometryShape* child = FindShape(shapes, staticChild);
		REQUIRE(child);
		CHECK(child->Layer == 7); // Its body's layer
		CHECK(Near(child->Bounds.GetCenter(), { 3, 2, 0 }));
		for (const Entity left : { dynamicBody, kinematicBody, trigger, character, inactive, dynamicChild })
		{
			CAPTURE(left.GetName());
			CHECK_FALSE(FindShape(shapes, left));
		}

		// The same scene gives the same list, in UUID order.
		std::vector<StaticGeometryShape> again;
		GatherStaticColliders(scene, AABB(), again, pending);
		REQUIRE(again.size() == shapes.size());
		for (size_t index = 0; index < shapes.size(); index++)
			CHECK(again[index].Entity == shapes[index].Entity);
		CHECK(std::is_sorted(shapes.begin(), shapes.end(), [](const StaticGeometryShape& a, const StaticGeometryShape& b) { return a.Entity < b.Entity; }));

		// A region keeps only the shapes overlapping it.
		std::vector<StaticGeometryShape> inRegion;
		GatherStaticColliders(scene, AABB({ 2.6f, 0.6f, -0.2f }, { 3.4f, 3.0f, 0.2f }), inRegion, pending);
		REQUIRE(inRegion.size() == 2);
		CHECK(FindShape(inRegion, staticBody));
		CHECK(FindShape(inRegion, staticChild));
	}

	TEST_CASE("Shapes are scaled and placed as the physics world shapes them")
	{
		Scene scene;
		Entity box = CreateBox(scene, { 1, 2, 3 }, { 1, 1, 1 }, "Box");
		box.GetComponent<BoxColliderComponent>().Offset = { 0, 1, 0 };
		TransformComponent& boxTransform = box.GetComponent<TransformComponent>();
		boxTransform.Scale = { 2, 3, -1 }; // Mirrored on Z: a box is symmetric
		box.MarkModified<TransformComponent>();

		Entity sphere = scene.CreateEntity("Sphere");
		sphere.GetComponent<TransformComponent>().Translation = { 10, 0, 0 };
		sphere.GetComponent<TransformComponent>().Scale = { 1, 4, 2 };
		sphere.MarkModified<TransformComponent>();
		sphere.AddComponent<SphereColliderComponent>().Radius = 0.5f;

		Entity capsule = scene.CreateEntity("Capsule");
		capsule.GetComponent<TransformComponent>().Translation = { -10, 0, 0 };
		capsule.GetComponent<TransformComponent>().Rotation = glm::quat(glm::vec3(0.0f, 0.0f, glm::radians(90.0f))); // Lying along -X
		capsule.GetComponent<TransformComponent>().Scale = { 2, 3, 1 };
		capsule.MarkModified<TransformComponent>();
		CapsuleColliderComponent& capsuleCollider = capsule.AddComponent<CapsuleColliderComponent>();
		capsuleCollider.Radius = 0.25f;
		capsuleCollider.HalfHeight = 1.0f;
		scene.UpdateWorldTransforms();

		std::vector<StaticGeometryShape> shapes;
		std::vector<AssetHandle> pending;
		GatherStaticColliders(scene, AABB(), shapes, pending);
		REQUIRE(shapes.size() == 3);

		const StaticGeometryShape* boxShape = FindShape(shapes, box);
		REQUIRE(boxShape);
		CHECK(Near(glm::vec3(boxShape->World[3]), { 1, 5, 3 })); // The offset scales with the entity
		CHECK(Near(boxShape->Bounds.Min, { -1, 2, 2 }));
		CHECK(Near(boxShape->Bounds.Max, { 3, 8, 4 }));

		const StaticGeometryShape* sphereShape = FindShape(shapes, sphere);
		REQUIRE(sphereShape);
		CHECK(sphereShape->Type == StaticGeometryShape::Kind::Sphere);
		CHECK(sphereShape->Size.x == doctest::Approx(2.0f)); // The largest scale
		CHECK(Near(sphereShape->Bounds.Min, { 8, -2, -2 }));

		const StaticGeometryShape* capsuleShape = FindShape(shapes, capsule);
		REQUIRE(capsuleShape);
		CHECK(capsuleShape->Type == StaticGeometryShape::Kind::Capsule);
		CHECK(capsuleShape->Size.x == doctest::Approx(0.5f)); // Radius times the larger of X and Z
		CHECK(capsuleShape->Size.y == doctest::Approx(3.0f)); // Half height times Y
		CHECK(Near(capsuleShape->Bounds.Min, { -13.5f, -0.5f, -0.5f }));
		CHECK(Near(capsuleShape->Bounds.Max, { -6.5f, 0.5f, 0.5f }));
	}

	TEST_CASE("Mesh colliders give their triangles, and meshes still loading are pending")
	{
		FloorProject project;
		ScopedActiveAssetManager active(project.Manager);
		Scene scene;
		Entity cube = scene.CreateEntity("Cube");
		cube.GetComponent<TransformComponent>().Translation = { 0, 1, 0 };
		cube.MarkModified<TransformComponent>();
		cube.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh; // The collider falls back to it
		cube.AddComponent<MeshColliderComponent>().Convex = false;
		Entity floor = scene.CreateEntity("Floor");
		floor.AddComponent<MeshColliderComponent>().Mesh = project.FloorMesh;
		Entity missing = scene.CreateEntity("Missing");
		missing.AddComponent<MeshColliderComponent>().Mesh = UUID(0x12345678);
		scene.UpdateWorldTransforms();

		std::vector<StaticGeometryShape> shapes;
		std::vector<AssetHandle> pending;
		GatherStaticColliders(scene, AABB(), shapes, pending);
		REQUIRE(shapes.size() == 1); // Built-in meshes are always loaded
		CHECK(shapes[0].Type == StaticGeometryShape::Kind::Mesh);
		REQUIRE(shapes[0].Mesh);
		CHECK(shapes[0].Mesh->Indices.size() == 36);
		CHECK(Near(shapes[0].Bounds.GetCenter(), { 0, 1, 0 }));
		REQUIRE(pending.size() == 1); // The floor was requested; the unknown mesh is not pending
		CHECK(pending[0] == project.FloorMesh);

		REQUIRE(project.Manager->WaitForPendingLoads());
		shapes.clear();
		pending.clear();
		GatherStaticColliders(scene, AABB(), shapes, pending);
		CHECK(pending.empty());
		REQUIRE(shapes.size() == 2);
		const StaticGeometryShape* floorShape = FindShape(shapes, floor);
		REQUIRE(floorShape);
		REQUIRE(floorShape->Mesh);
		CHECK(floorShape->Mesh->Indices.size() == 6);
		CHECK(Near(floorShape->Bounds.Min, { -4, 0, -4 }));
		CHECK(Near(floorShape->Bounds.Max, { 4, 0, 4 }));
	}
}
