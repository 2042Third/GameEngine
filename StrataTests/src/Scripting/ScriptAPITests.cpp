#include <doctest/doctest.h>

#include "Scene/InterpolationTestUtils.h"
#include "Scripting/ScriptTestUtils.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Core/Log.h"
#include "Strata/Input/Input.h"
#include "Strata/Reflection/ComponentRegistry.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scene/Prefab.h"
#include "Strata/Scene/SceneSerializer.h"
#include "Strata/Scripting/ScriptHostAPI.h"
#include "Strata/Scripting/ScriptingComponents.h"
#include "TestHelpers.h"

#include "StrataScript/ScriptABI.h"

#if ST_WITH_PHYSICS
	#include "Strata/Physics/PhysicsComponents.h"
#endif

#include <cstddef>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// Serves registered asset bytes from memory.
	class TestAssetManager final : public AssetManagerBase
	{
	public:
		~TestAssetManager() override
		{
			WaitForInFlightLoads();
		}

		void Add(const AssetMetadata& metadata, std::vector<uint8_t> data)
		{
			{
				std::scoped_lock<std::mutex> lock(m_Mutex);
				m_Data[metadata.Handle] = std::move(data);
			}
			RegisterAsset(metadata);
		}
	protected:
		bool ReadAssetData(const AssetMetadata& metadata, std::vector<uint8_t>& outData, std::string* outError) override
		{
			std::scoped_lock<std::mutex> lock(m_Mutex);
			auto it = m_Data.find(metadata.Handle);
			if (it == m_Data.end())
			{
				if (outError)
					*outError = "No data";
				return false;
			}
			outData = it->second;
			return true;
		}
	private:
		std::mutex m_Mutex;
		std::unordered_map<AssetHandle, std::vector<uint8_t>> m_Data;
	};

	struct ScopedAssetManager
	{
		explicit ScopedAssetManager(const Ref<AssetManagerBase>& manager)
		{
			AssetManager::SetActive(manager);
		}

		~ScopedAssetManager()
		{
			AssetManager::SetActive(nullptr);
		}
	};

	std::vector<uint8_t> ToBytes(const nlohmann::json& json)
	{
		const std::string text = JsonUtils::Dump(json);
		return std::vector<uint8_t>(text.begin(), text.end());
	}

	// The SDK value type that reads a property of the given type.
	const char* GetScriptReadType(PropertyType type)
	{
		switch (type)
		{
			case PropertyType::Bool:   return "Bool";
			case PropertyType::Int:    return "Int";
			case PropertyType::UInt:   return "Int";
			case PropertyType::Enum:   return "Int";
			case PropertyType::Float:  return "Float";
			case PropertyType::Vec2:   return "Vec2";
			case PropertyType::Vec3:   return "Vec3";
			case PropertyType::Color3: return "Vec3";
			case PropertyType::Vec4:   return "Vec4";
			case PropertyType::Color4: return "Vec4";
			case PropertyType::Quat:   return "Quat";
			case PropertyType::String: return "String";
			case PropertyType::Entity: return "Entity";
			case PropertyType::Asset:  return "Asset";
		}
		return "";
	}

	StrataScriptString ABIString(const char* text)
	{
		return StrataScriptString { text, static_cast<uint64_t>(std::strlen(text)) };
	}

	// Fills the scene's registry with plain EnTT entities (they count against its limit like scene entities, and are much
	// quicker to make) until only `room` more entities fit.
	void FillRegistry(Scene& scene, size_t room)
	{
		entt::registry& registry = scene.GetRegistry();
		std::vector<entt::entity> filler(Scene::c_MaxEntities - registry.storage<entt::entity>().free_list() - room);
		registry.create(filler.begin(), filler.end());
	}

}

TEST_SUITE("Scripting.API")
{
	TEST_CASE("Entity API")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity tester = scene.CreateEntity("Tester");
		AddScriptEntry(tester, "EntityAPI");
		scene.OnRuntimeStart();
		const ScriptSystem& system = GetScriptSystem(scene);

		CheckScriptChecks(system, tester, "EntityAPI", 30);
		CHECK(tester.GetName() == "Renamed");
		CHECK_FALSE(tester.HasComponent<TagComponent>());
		// Destruction requested while starting happened once the start completed.
		CHECK_FALSE(scene.GetEntityByUUID(GetField<UUID>(system, tester, "EntityAPI", "DoomedEntity")).IsValid());
		const Entity createdRoot = scene.GetEntityByUUID(GetField<UUID>(system, tester, "EntityAPI", "CreatedRoot"));
		const Entity createdChild = scene.GetEntityByUUID(GetField<UUID>(system, tester, "EntityAPI", "CreatedChild"));
		REQUIRE(createdRoot.IsValid());
		REQUIRE(createdChild.IsValid());
		CHECK(createdChild.GetParent() == createdRoot);
		CHECK(createdRoot.GetName() == "CreatedRoot");
		CHECK(createdRoot.IsActive());
		scene.OnRuntimeStop();
	}

#if ST_WITH_PHYSICS
	TEST_CASE("Generic component access")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity entity = scene.CreateEntity("Components");
		AddScriptEntry(entity, "ComponentAPI");
		scene.OnRuntimeStart();

		CheckScriptChecks(GetScriptSystem(scene), entity, "ComponentAPI", 46);
		CHECK_FALSE(entity.HasComponent<CameraComponent>());
		REQUIRE(entity.HasComponent<TextComponent>());
		CHECK(entity.GetComponent<TextComponent>().Text == "Score: 10");
		CHECK(entity.GetComponent<TextComponent>().FontSize == 48.0f);
		CHECK(entity.GetComponent<TextComponent>().Alignment == TextAlignment::Right);
		CHECK(entity.GetComponent<RigidBodyComponent>().Layer == 5u);
		CHECK(entity.GetComponent<MeshRendererComponent>().Mesh == UUID(0x42));
		CHECK(entity.GetComponent<BoxColliderComponent>().HalfExtents == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(entity.GetComponent<PointLightComponent>().Color == glm::vec3(1.0f, 0.5f, 0.25f));
		scene.OnRuntimeStop();
	}
#endif

	TEST_CASE("Every registered component property is reachable from scripts")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity probe = scene.CreateEntity("Probe");
		AddScriptEntry(probe, "PropertyProbe");
		scene.OnRuntimeStart();
		ScriptSystem& system = GetScriptSystem(scene);

		int32_t probes = 0;
		std::unordered_set<std::string> probedComponents;
		for (const ComponentInfo* info : ComponentRegistry::GetAll())
		{
			// Scripts cannot add components only the engine adds or hidden ones (the probe's AddComponent fails), but their
			// properties must still be reachable on entities that have them. Components without properties are left off:
			// Inactive (hidden) would deactivate the probe itself.
			const bool scriptCannotAdd = HasFlag(info->Flags, ComponentFlags::EngineAdded) || info->IsHidden();
			if (scriptCannotAdd && !info->Properties.empty() && !info->Has(scene.GetRegistry(), probe.GetHandle()))
				info->Add(scene.GetRegistry(), probe.GetHandle());

			for (const PropertyInfo& property : info->Properties)
			{
				INFO("Property ", info->Name, ".", property.Name);
				REQUIRE(system.SetFieldValue(probe, "PropertyProbe", "Component", info->Name));
				REQUIRE(system.SetFieldValue(probe, "PropertyProbe", "Property", property.Name));
				scene.OnUpdateRuntime(0.0f);
				probes++;
				probedComponents.insert(info->Name);
				CHECK(GetField<int32_t>(system, probe, "PropertyProbe", "Probes") == probes);
				CHECK(GetField<std::string>(system, probe, "PropertyProbe", "ReadType") == GetScriptReadType(property.Type));
				CHECK(GetField<bool>(system, probe, "PropertyProbe", "WroteBack") == !property.IsReadOnly());
			}
		}
		// The loop proves nothing over a (nearly) empty registry: every built-in component with data must have been probed.
		std::vector<const char*> expected = { "Transform", "Camera", "MeshRenderer", "DirectionalLight", "PointLight", "SpotLight", "RectLight", "SkyLight",
			"PostProcess", "Text", "PrefabInstance" };
#if ST_WITH_PHYSICS
		expected.insert(expected.end(), { "RigidBody", "BoxCollider", "SphereCollider", "CapsuleCollider", "MeshCollider", "CharacterController" });
#endif
#if ST_WITH_AUDIO
		expected.insert(expected.end(), { "AudioSource", "AudioListener" });
#endif
		for (const char* name : expected)
		{
			INFO("Component ", name);
			CHECK(probedComponents.contains(name));
		}
		scene.OnRuntimeStop();
	}

	TEST_CASE("Interpolation API")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		scene.GetSettings().FixedTimestep = 1.0f / 64.0f;
		Entity entity = scene.CreateEntity("Moving");
		AddScriptEntry(entity, "InterpolationProbe");
		scene.SetInterpolation(true);
		scene.OnRuntimeStart();
		ScriptSystem& system = GetScriptSystem(scene);

		// What the script sees in OnLateUpdate is what the scene draws.
		uint32_t between = 0;
		for (int frame = 0; frame < 40; frame++)
		{
			scene.OnUpdateRuntime(Timestep(1.0f / 256.0f));
			const float alpha = GetField<float>(system, entity, "InterpolationProbe", "Alpha");
			CHECK(alpha == scene.GetStepAlpha());
			const glm::mat4 drawn = scene.GetDrawnTransform(entity);
			CHECK(glm::all(glm::epsilonEqual(GetField<glm::vec3>(system, entity, "InterpolationProbe", "DrawnPosition"), glm::vec3(drawn[3]), 1e-5f)));
			const glm::quat rotation = glm::normalize(glm::quat_cast(glm::mat3(drawn)));
			CHECK(std::abs(glm::dot(GetField<glm::quat>(system, entity, "InterpolationProbe", "DrawnRotation"), rotation)) > 0.99999f);
			between += alpha < 1.0f && !SameMatrix(drawn, scene.GetWorldTransform(entity)) ? 1u : 0u;
		}
		CHECK(between > 20);

		// A reset draws the world pose until the next step.
		REQUIRE(system.SetFieldValue(entity, "InterpolationProbe", "ResetRequested", true));
		const uint64_t steps = scene.GetFixedStepCount();
		while (scene.GetFixedStepCount() == steps && !GetField<bool>(system, entity, "InterpolationProbe", "ResetDone"))
			scene.OnUpdateRuntime(Timestep(1.0f / 256.0f));
		CHECK(GetField<bool>(system, entity, "InterpolationProbe", "ResetDone"));
		CHECK(glm::all(glm::epsilonEqual(glm::vec3(GetRenderedTransform(scene, entity)[3]), glm::vec3(scene.GetWorldTransform(entity)[3]), 1e-6f)));
		CheckScriptChecks(system, entity, "InterpolationProbe", 9);
		scene.OnRuntimeStop();
	}

	TEST_CASE("Transform API")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity entity = scene.CreateEntity("Moving");
		AddScriptEntry(entity, "TransformAPI");
		scene.OnRuntimeStart();

		CheckScriptChecks(GetScriptSystem(scene), entity, "TransformAPI", 19);
		CHECK(entity.GetParent().GetName() == "TransformParent");
		const TransformComponent& transform = entity.GetComponent<TransformComponent>();
		CHECK(glm::all(glm::epsilonEqual(transform.Translation, glm::vec3(-10.0f, 0.0f, 0.0f), 1e-4f)));
		CHECK(glm::all(glm::epsilonEqual(glm::vec3(scene.GetWorldTransform(entity)[3]), glm::vec3(-10.0f, 0.0f, 0.0f), 1e-4f)));
		scene.OnRuntimeStop();
	}

	TEST_CASE("Prefabs and models are instantiated, with their scripts available immediately")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));

		// The prefab: "Bullet" with a Spawned script and a child "Trail".
		Scene authoring;
		Entity bullet = authoring.CreateEntity("Bullet");
		AddScriptEntry(bullet, "Spawned");
		authoring.CreateChildEntity(bullet, "Trail");
		const Ref<Prefab> prefab = Prefab::CreateFromEntities(authoring, { bullet });

		Ref<TestAssetManager> manager = CreateRef<TestAssetManager>();
		AssetMetadata prefabMetadata;
		prefabMetadata.Handle = UUID(0x5000);
		prefabMetadata.Type = AssetType::Prefab;
		prefabMetadata.Path = "Prefabs/Bullet.stprefab";
		prefabMetadata.Name = "Bullet";
		manager->Add(prefabMetadata, ToBytes(prefab->Serialize()));
		// Loaded before play: Instantiate never waits for loading.
		REQUIRE(manager->LoadAssetSync(prefabMetadata.Handle));

		AssetMetadata modelMetadata;
		modelMetadata.Handle = UUID(0x6000);
		modelMetadata.Path = "Models/Ship.gltf";
		modelMetadata.Name = "Ship";
		const AssetHandle model = manager->AddMemoryAsset(Model::CreateFromSnapshot(SceneSerializer::SerializeEntities(authoring, { bullet })), modelMetadata);
		ScopedAssetManager scopedManager(manager);

		Scene scene;
		CreateLogEntity(scene);
		Entity spawner = scene.CreateEntity("Spawner");
		ScriptEntry& entry = AddScriptEntry(spawner, "Spawner");
		AddFieldOverride(entry, "PrefabPath", PropertyType::String, std::string("Prefabs/Bullet.stprefab"));
		AddFieldOverride(entry, "Prefab", PropertyType::Asset, prefabMetadata.Handle);
		AddFieldOverride(entry, "Model", PropertyType::Asset, model);

		scene.OnRuntimeStart();
		ScriptSystem& system = GetScriptSystem(scene);
		CheckScriptChecks(system, spawner, "Spawner", 14);

		const Entity first = scene.GetEntityByUUID(GetField<UUID>(system, spawner, "Spawner", "FirstSpawned"));
		REQUIRE(first.IsValid());
		CHECK(first.GetName() == "Bullet");
		CHECK(first.GetParent() == spawner);
		CHECK(first.GetComponent<PrefabInstanceComponent>().Prefab == prefabMetadata.Handle);
		CHECK(first.GetComponent<TransformComponent>().Translation == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(GetField<int32_t>(system, first, "Spawned", "ValueSeenInCreate") == 7); // Configured before its OnCreate

		const Entity byPath = scene.GetEntityByUUID(GetField<UUID>(system, spawner, "Spawner", "PathSpawned"));
		REQUIRE(byPath.IsValid());
		CHECK_FALSE(byPath.GetParent().IsValid());
		CHECK(GetField<int32_t>(system, byPath, "Spawned", "ValueSeenInCreate") == 0);

		const Entity fromModel = scene.GetEntityByUUID(GetField<UUID>(system, spawner, "Spawner", "ModelSpawned"));
		REQUIRE(fromModel.IsValid());
		CHECK(fromModel.GetComponent<PrefabInstanceComponent>().Prefab == model);
		CHECK(system.HasInstance(fromModel, "Spawned"));
		CHECK(GetLog(scene) == "Bullet.Spawned.Create;Bullet.Spawned.Create;Bullet.Spawned.Create;");

		// Spawning during updates.
		const size_t entityCount = scene.GetEntityCount();
		REQUIRE(system.SetFieldValue(spawner, "Spawner", "SpawnPerUpdate", int32_t(3)));
		scene.OnUpdateRuntime(0.0f);
		CHECK(GetField<int32_t>(system, spawner, "Spawner", "SpawnCount") == 3);
		CHECK(scene.GetEntityCount() == entityCount + 3 * 2);
		const Entity last = scene.GetEntityByUUID(GetField<UUID>(system, spawner, "Spawner", "LastSpawned"));
		REQUIRE(last.IsValid());
		CHECK(GetField<int32_t>(system, last, "Spawned", "ValueSeenInCreate") == 102);

		// A scene with room for one more entity cannot hold the prefab's two: nothing is created, and the problem names why.
		FillRegistry(scene, 1);
		REQUIRE(system.SetFieldValue(spawner, "Spawner", "SpawnPerUpdate", int32_t(1)));
		const uint64_t logStart = Log::GetBuffer().GetLatestSequence();
		scene.OnUpdateRuntime(0.0f);
		CHECK(scene.GetEntityCount() == entityCount + 3 * 2);
		CHECK_FALSE(scene.GetEntityByUUID(GetField<UUID>(system, spawner, "Spawner", "LastSpawned")).IsValid());
		CHECK(CountLogMessages(logStart, "could not be instantiated: Cannot add 2 entities") == 1);
		scene.OnRuntimeStop();
	}

	TEST_CASE("Creating entities in a full scene fails with a reported problem")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity spawner = scene.CreateEntity("Spawner");
		AddFieldOverride(AddScriptEntry(spawner, "MassSpawner"), "Count", PropertyType::Int, int32_t(5));
		scene.OnRuntimeStart();
		ScriptSystem& system = GetScriptSystem(scene);

		// Room for two: the other three creations fail without an assertion, reported once.
		FillRegistry(scene, 2);
		const uint64_t logStart = Log::GetBuffer().GetLatestSequence();
		scene.OnUpdateRuntime(0.0f);
		CHECK(GetField<int32_t>(system, spawner, "MassSpawner", "Spawned") == 2);
		CHECK(scene.GetEntityCount() == 3);
		CHECK(system.GetInstanceCount() == 3);
		CHECK(CountLogMessages(logStart, "CreateEntity (called by script 'MassSpawner' on entity 'Spawner'): the scene already holds the maximum of 1048575 entities") == 1);
		CHECK(CountLogMessages(logStart, "cannot create entity 'Spawned'") == 3);
		scene.OnRuntimeStop();
	}

	TEST_CASE("Instantiating an asset that is not loaded yet starts its load and returns no entity")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));

		Scene authoring;
		Entity bullet = authoring.CreateEntity("Bullet");
		AddScriptEntry(bullet, "Spawned");
		const Ref<Prefab> prefab = Prefab::CreateFromEntities(authoring, { bullet });

		Ref<TestAssetManager> manager = CreateRef<TestAssetManager>();
		AssetMetadata prefabMetadata;
		prefabMetadata.Handle = UUID(0x5000);
		prefabMetadata.Type = AssetType::Prefab;
		prefabMetadata.Path = "Prefabs/Bullet.stprefab";
		prefabMetadata.Name = "Bullet";
		manager->Add(prefabMetadata, ToBytes(prefab->Serialize()));
		AssetMetadata brokenMetadata;
		brokenMetadata.Handle = UUID(0x5001);
		brokenMetadata.Type = AssetType::Prefab;
		brokenMetadata.Path = "Prefabs/Broken.stprefab";
		brokenMetadata.Name = "Broken";
		manager->Add(brokenMetadata, { 'n', 'o', 't', ' ', 'j', 's', 'o', 'n' });
		ScopedAssetManager scopedManager(manager);

		Scene scene;
		Entity spawner = scene.CreateEntity("Spawner");
		AddFieldOverride(AddScriptEntry(spawner, "PendingSpawner"), "Prefab", PropertyType::Asset, prefabMetadata.Handle);
		Entity brokenSpawner = scene.CreateEntity("BrokenSpawner");
		AddFieldOverride(AddScriptEntry(brokenSpawner, "PendingSpawner"), "Prefab", PropertyType::Asset, brokenMetadata.Handle);
		scene.OnRuntimeStart();
		ScriptSystem& system = GetScriptSystem(scene);

		// The first attempt starts the load and fails right away.
		scene.OnUpdateRuntime(0.0f);
		CHECK(GetField<int32_t>(system, spawner, "PendingSpawner", "Attempts") == 1);
		CHECK_FALSE(scene.GetEntityByUUID(GetField<UUID>(system, spawner, "PendingSpawner", "Spawned")).IsValid());
		CHECK(manager->GetAssetState(prefabMetadata.Handle) == AssetState::Loading);

		// Loads finish in the background and are published by the manager's update (here: all at once).
		REQUIRE(manager->WaitForPendingLoads());
		CHECK(manager->GetAssetState(prefabMetadata.Handle) == AssetState::Ready);
		CHECK(manager->GetAssetState(brokenMetadata.Handle) == AssetState::Failed);

		scene.OnUpdateRuntime(0.0f);
		CHECK(GetField<int32_t>(system, spawner, "PendingSpawner", "Attempts") == 2);
		const Entity spawned = scene.GetEntityByUUID(GetField<UUID>(system, spawner, "PendingSpawner", "Spawned"));
		REQUIRE(spawned.IsValid());
		CHECK(spawned.GetName() == "Bullet");
		CHECK(system.HasInstance(spawned, "Spawned"));

		// An asset that failed to load keeps failing, without waiting either.
		CHECK(GetField<int32_t>(system, brokenSpawner, "PendingSpawner", "Attempts") == 2);
		CHECK_FALSE(scene.GetEntityByUUID(GetField<UUID>(system, brokenSpawner, "PendingSpawner", "Spawned")).IsValid());
		scene.OnRuntimeStop();
	}

	TEST_CASE("Assets scripts request stay loaded under memory budgets until they are released")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Ref<TestAssetManager> manager = CreateRef<TestAssetManager>();
		AssetMetadata held;
		held.Handle = UUID(0x7100);
		held.Type = AssetType::Material;
		held.Path = "Materials/Held.stmat";
		manager->Add(held, ToBytes(Material::Create()->Serialize()));
		AssetMetadata other = held;
		other.Handle = UUID(0x7101);
		other.Path = "Materials/Other.stmat";
		manager->Add(other, ToBytes(Material::Create()->Serialize()));
		ScopedAssetManager scopedManager(manager);
		REQUIRE(manager->LoadAssetSync(other.Handle)); // Loaded, but nothing keeps it

		Scene scene;
		Entity holder = scene.CreateEntity("Holder");
		AddFieldOverride(AddScriptEntry(holder, "AssetHolder"), "Asset", PropertyType::Asset, held.Handle);
		scene.OnRuntimeStart();
		ScriptSystem& system = GetScriptSystem(scene);
		REQUIRE(manager->WaitForPendingLoads());
		CHECK(manager->GetAssetState(held.Handle) == AssetState::Ready);
		CHECK(manager->GetPinCount(held.Handle) == 1); // Requested twice: requests do not add up
		CHECK(system.GetRequestedAssetCount() == 1);

		// A memory squeeze: every CPU byte is over budget. What nothing keeps goes once the grace window has passed.
		AssetResidencyBudgets budgets = manager->GetResidencyBudgets();
		budgets.Cpu = 0;
		manager->SetResidencyBudgets(budgets);
		const uint32_t frames = manager->GetEvictionGraceFrames() + 2;
		for (uint32_t frame = 0; frame < frames; frame++)
		{
			manager->Update();
			scene.OnUpdateRuntime(1.0f / 60.0f);
		}
		CHECK(manager->GetAssetState(other.Handle) == AssetState::Unloaded);
		CHECK(manager->GetAssetState(held.Handle) == AssetState::Ready);

		// Released by the script: it goes like any other.
		REQUIRE(system.SetFieldValue(holder, "AssetHolder", "Release", true));
		scene.OnUpdateRuntime(1.0f / 60.0f);
		CHECK(GetField<bool>(system, holder, "AssetHolder", "Released"));
		CHECK(manager->GetPinCount(held.Handle) == 0);
		CHECK(system.GetRequestedAssetCount() == 0);
		for (uint32_t frame = 0; frame < frames; frame++)
			manager->Update();
		CHECK(manager->GetAssetState(held.Handle) == AssetState::Unloaded);
		CheckScriptChecks(system, holder, "AssetHolder", 6);
		scene.OnRuntimeStop();
	}

	TEST_CASE("The assets a scene's scripts requested are released when play stops")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Ref<TestAssetManager> manager = CreateRef<TestAssetManager>();
		AssetMetadata held;
		held.Handle = UUID(0x7200);
		held.Type = AssetType::Material;
		held.Path = "Materials/Held.stmat";
		manager->Add(held, ToBytes(Material::Create()->Serialize()));
		ScopedAssetManager scopedManager(manager);

		Scene scene;
		Entity holder = scene.CreateEntity("Holder");
		AddFieldOverride(AddScriptEntry(holder, "AssetHolder"), "Asset", PropertyType::Asset, held.Handle);
		scene.OnRuntimeStart();
		REQUIRE(manager->WaitForPendingLoads());
		CHECK(manager->GetPinCount(held.Handle) == 1);
		CheckScriptChecks(GetScriptSystem(scene), holder, "AssetHolder", 4);

		scene.OnRuntimeStop();
		CHECK(manager->GetPinCount(held.Handle) == 0);
		manager->Update();
		CHECK(manager->TrimUnused(0) == 1);
		CHECK(manager->GetAssetState(held.Handle) == AssetState::Unloaded);
	}

	TEST_CASE("Scripts call other scripts")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity talker = scene.CreateEntity("Talker");
		AddScriptEntry(talker, "Talker");
		Entity listener = scene.CreateEntity("ListenerEntity");
		AddScriptEntry(listener, "Listener");
		scene.OnRuntimeStart();
		const ScriptSystem& system = GetScriptSystem(scene);
		RunFrames(scene, 3);

		CheckScriptChecks(system, talker, "Talker", 15);
		CHECK(GetField<int32_t>(system, listener, "Listener", "Received") == 3);
		CHECK(GetField<std::string>(system, listener, "Listener", "LastMessage") == "hello 2");
		scene.OnRuntimeStop();
	}

	TEST_CASE("Input")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity entity = scene.CreateEntity("Input");
		AddScriptEntry(entity, "InputProbe");
		scene.OnRuntimeStart();
		const ScriptSystem& system = GetScriptSystem(scene);

		Input::Reset();
		Input::SetViewport({ 0.0f, 0.0f }, { 0.0f, 0.0f });
		Input::BeginFrame();
		Input::ProcessKey(Key::W, true);
		Input::ProcessMouseButton(Mouse::ButtonLeft, true);
		Input::ProcessMouseMove({ 100.0f, 50.0f });
		Input::ProcessMouseMove({ 110.0f, 45.0f });
		Input::ProcessScroll({ 0.0f, 2.0f });
		scene.OnUpdateRuntime(0.0f);
		CHECK(GetField<bool>(system, entity, "InputProbe", "WDown"));
		CHECK(GetField<bool>(system, entity, "InputProbe", "WPressed"));
		CHECK_FALSE(GetField<bool>(system, entity, "InputProbe", "WReleased"));
		CHECK(GetField<bool>(system, entity, "InputProbe", "LeftDown"));
		CHECK(GetField<bool>(system, entity, "InputProbe", "LeftPressed"));
		CHECK_FALSE(GetField<bool>(system, entity, "InputProbe", "LeftReleased"));
		CHECK_FALSE(GetField<bool>(system, entity, "InputProbe", "InvalidKeyDown"));
		CHECK_FALSE(GetField<bool>(system, entity, "InputProbe", "InvalidButtonDown"));
		CHECK(GetField<glm::vec2>(system, entity, "InputProbe", "MousePosition") == glm::vec2(110.0f, 45.0f));
		CHECK(GetField<glm::vec2>(system, entity, "InputProbe", "MouseDelta") == glm::vec2(10.0f, -5.0f));
		CHECK(GetField<glm::vec2>(system, entity, "InputProbe", "ScrollDelta") == glm::vec2(0.0f, 2.0f));

		Input::BeginFrame();
		Input::ProcessKey(Key::W, false);
		Input::ProcessMouseButton(Mouse::ButtonLeft, false);
		scene.OnUpdateRuntime(0.0f);
		CHECK_FALSE(GetField<bool>(system, entity, "InputProbe", "WDown"));
		CHECK_FALSE(GetField<bool>(system, entity, "InputProbe", "WPressed"));
		CHECK(GetField<bool>(system, entity, "InputProbe", "WReleased"));
		CHECK_FALSE(GetField<bool>(system, entity, "InputProbe", "LeftDown"));
		CHECK(GetField<bool>(system, entity, "InputProbe", "LeftReleased"));
		CHECK(GetField<glm::vec2>(system, entity, "InputProbe", "MouseDelta") == glm::vec2(0.0f));

		Input::Reset();
		scene.OnRuntimeStop();
	}

	TEST_CASE("Time")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		scene.GetSettings().FixedTimestep = 0.25f; // Binary fractions keep the step counts exact
		Entity entity = scene.CreateEntity("Time");
		AddScriptEntry(entity, "TimeProbe");
		scene.OnRuntimeStart();
		ScriptSystem& system = GetScriptSystem(scene);

		scene.OnUpdateRuntime(0.625f);
		CHECK(GetField<float>(system, entity, "TimeProbe", "UpdateArgument") == 0.625f);
		CHECK(GetField<float>(system, entity, "TimeProbe", "DeltaTime") == 0.625f);
		CHECK(GetField<float>(system, entity, "TimeProbe", "LateArgument") == 0.625f);
		CHECK(GetField<float>(system, entity, "TimeProbe", "ElapsedTime") == 0.0f);
		CHECK(GetField<int32_t>(system, entity, "TimeProbe", "FrameIndex") == 0);
		CHECK(GetField<int32_t>(system, entity, "TimeProbe", "FixedSteps") == 2);
		CHECK(GetField<float>(system, entity, "TimeProbe", "FixedArgument") == 0.25f);
		CHECK(GetField<float>(system, entity, "TimeProbe", "FixedDeltaTime") == 0.25f);
		CHECK(GetField<float>(system, entity, "TimeProbe", "TimeScale") == 1.0f);

		scene.OnUpdateRuntime(0.625f);
		CHECK(GetField<float>(system, entity, "TimeProbe", "ElapsedTime") == 0.625f);
		CHECK(GetField<int32_t>(system, entity, "TimeProbe", "FrameIndex") == 1);
		CHECK(GetField<int32_t>(system, entity, "TimeProbe", "FixedSteps") == 5);

		REQUIRE(system.SetFieldValue(entity, "TimeProbe", "SetTimeScaleTo", 0.5f));
		scene.OnUpdateRuntime(0.625f);
		CHECK(scene.GetTimeScale() == 0.5f);
		scene.OnUpdateRuntime(0.625f);
		CHECK(GetField<float>(system, entity, "TimeProbe", "UpdateArgument") == 0.3125f);
		CHECK(GetField<float>(system, entity, "TimeProbe", "TimeScale") == 0.5f);
		scene.OnRuntimeStop();
	}

	TEST_CASE("Scene queries")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity secondary = scene.CreateEntity("SecondaryCamera");
		secondary.AddComponent<CameraComponent>().Primary = false;
		Entity mainCamera = scene.CreateEntity("MainCamera");
		mainCamera.AddComponent<CameraComponent>();
		Entity group = scene.CreateEntity("Enemies");
		Entity firstEnemy = scene.CreateChildEntity(group, "Grunt");
		firstEnemy.AddComponent<TagComponent>("Enemy");
		firstEnemy.GetComponent<TransformComponent>().Translation = { 4.0f, 0.0f, 0.0f };
		scene.CreateEntity("Boss").AddComponent<TagComponent>("Enemy");
		Entity probe = scene.CreateEntity("Probe");
		AddScriptEntry(probe, "SceneProbe");

		scene.OnRuntimeStart();
		const ScriptSystem& system = GetScriptSystem(scene);
		scene.OnUpdateRuntime(0.0f);
		CHECK(GetField<UUID>(system, probe, "SceneProbe", "PrimaryCamera") == mainCamera.GetUUID());
		CHECK(GetField<int32_t>(system, probe, "SceneProbe", "EnemyCount") == 2);
		CHECK(GetField<UUID>(system, probe, "SceneProbe", "FirstEnemy") == firstEnemy.GetUUID());
		CHECK(GetField<int32_t>(system, probe, "SceneProbe", "RootCount") == static_cast<int32_t>(scene.GetRootEntities().size()));
		scene.OnRuntimeStop();
	}

	TEST_CASE("Host functions refuse invalid buffers, pointers and strings harmlessly")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity tester = scene.CreateEntity("Tester");
		AddScriptEntry(tester, "InvalidArguments");
		scene.OnRuntimeStart();
		CheckScriptChecks(GetScriptSystem(scene), tester, "InvalidArguments", 34);
		CHECK_FALSE(engine->IsFaulted());
		CHECK(tester.GetComponent<TextComponent>().Text == "Hello");
		scene.OnRuntimeStop();
	}

	TEST_CASE("The host API rejects calls from outside script callbacks")
	{
		const StrataScriptHostAPI& host = GetScriptHostAPI();
		CHECK(host.StructSize == sizeof(StrataScriptHostAPI));
		CHECK(host.ABIVersion == ST_SCRIPT_ABI_VERSION);
		// Every entry of the table is set.
		const size_t first = offsetof(StrataScriptHostAPI, Log);
		for (size_t offset = first; offset + sizeof(uintptr_t) <= sizeof(StrataScriptHostAPI); offset += sizeof(uintptr_t))
		{
			uintptr_t entry = 0;
			std::memcpy(&entry, reinterpret_cast<const char*>(&host) + offset, sizeof(entry));
			INFO("Host API entry ", (offset - first) / sizeof(uintptr_t));
			CHECK(entry != 0);
		}

		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity entity = scene.CreateEntity("Entity");
		const uint64_t id = static_cast<uint64_t>(entity.GetUUID());
		scene.OnRuntimeStart();
		StrataScriptContext* context = GetScriptSystem(scene).GetContext();
		REQUIRE(context != nullptr);

		// A valid context, but no script is running: the engine is not calling into the module.
		CHECK_FALSE(host.IsEntityValid(context, id));
		CHECK(host.CreateEntity(context, ABIString("Sneaky"), 0) == 0);
		CHECK(host.GetEntityName(context, id, nullptr, 0) == 0);
		// No context, or a pointer that is not a context.
		CHECK_FALSE(host.IsEntityValid(nullptr, id));
		CHECK_FALSE(host.IsEntityValid(reinterpret_cast<StrataScriptContext*>(&scene), id));
		float position[2] = { 1.0f, 1.0f };
		host.GetMousePosition(nullptr, position);
		CHECK(position[0] == 0.0f);
		// Another thread.
		bool otherThreadResult = true;
		std::thread([&]() { otherThreadResult = host.IsEntityValid(context, id); }).join();
		CHECK_FALSE(otherThreadResult);

		// Logging works from anywhere.
		host.Log(StrataScriptLogLevel_Trace, ABIString("Script host API test message"));
		host.Log(StrataScriptLogLevel_Info, StrataScriptString { nullptr, 0 });

		CHECK(scene.GetEntityCount() == 1);
		scene.OnRuntimeStop();
	}

	TEST_CASE("Every host function has a call counter")
	{
		const StrataScriptHostAPI& host = GetScriptHostAPI();
#if defined(ST_DIST)
		// Dist builds do not count calls.
		CHECK_FALSE(host.IsEntityValid(nullptr, 1));
		CHECK(GetScriptHostCallCounts().empty());
		ResetScriptHostCallCounts();
		CHECK(GetScriptHostCallCounts().empty());
#else
		const std::vector<ScriptHostFunctionCalls> before = GetScriptHostCallCounts();

		// One counter per function of the table, in declaration order.
		const size_t firstFunction = offsetof(StrataScriptHostAPI, ABIVersion) + sizeof(host.ABIVersion);
		REQUIRE(before.size() == (sizeof(StrataScriptHostAPI) - firstFunction) / sizeof(host.Log));
		CHECK(before.front().Name == "Log");
		CHECK(before.back().Name == "AudioPlayOneShotInGroup");
		std::unordered_set<std::string_view> names;
		for (const ScriptHostFunctionCalls& entry : before)
		{
			CHECK_FALSE(entry.Name.empty());
			CHECK(names.insert(entry.Name).second);
		}

		// Calls through the table count (rejected ones too); the other counters do not change.
		host.Log(StrataScriptLogLevel_Trace, ABIString("Counted host call"));
		host.Log(StrataScriptLogLevel_Trace, ABIString("Counted host call"));
		CHECK_FALSE(host.IsEntityValid(nullptr, 1));
		const std::vector<ScriptHostFunctionCalls> after = GetScriptHostCallCounts();
		REQUIRE(after.size() == before.size());
		for (size_t index = 0; index < after.size(); index++)
		{
			INFO("Host function ", std::string(after[index].Name));
			uint64_t expected = 0;
			if (after[index].Name == "Log")
				expected = 2;
			else if (after[index].Name == "IsEntityValid")
				expected = 1;
			CHECK(after[index].Calls - before[index].Calls == expected);
		}

		ResetScriptHostCallCounts();
		for (const ScriptHostFunctionCalls& entry : GetScriptHostCallCounts())
			CHECK(entry.Calls == 0);
#endif
	}
}
