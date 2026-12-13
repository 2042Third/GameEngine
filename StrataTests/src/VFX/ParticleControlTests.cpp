// The particle control service (IParticleControl) the Effects system offers gameplay code while the scene runs: entity
// effects reached at once after an edit, exact emits, parameters and speeds in the step records, effects played without an
// entity, and what it refuses.

#include "Asset/AssetTestUtils.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Prefab.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/VFX/EffectsSystem.h"
#include "Strata/VFX/ParticleSceneGPU.h"
#include "Strata/VFX/ParticleWorld.h"
#include "Strata/VFX/VFXComponents.h"
#include "VFX/ParticleFixtures.h"

#include <doctest/doctest.h>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;
using namespace Strata::Tests::VFX;

namespace
{

	const AssetHandle c_Loop = UUID(0xEFFEC7C00001ull);
	const AssetHandle c_Quiet = UUID(0xEFFEC7C00002ull);
	const glm::quat c_Identity(1.0f, 0.0f, 0.0f, 0.0f);

	// Loop: one emitter of 30 a second living 1 s, with the parameters "Intensity" (Float) and "Wind" (Vector3). Quiet: a
	// one-shot of 0.5 s whose emitter spawns only when told to (no Spawn module), living 1 s.
	struct ControlAssets
	{
		Ref<FakeAssetManager> Manager = CreateRef<FakeAssetManager>();
		ActiveAssetManagerScope Active { Manager };

		ControlAssets()
		{
			nlohmann::json loop = MakeSimpleContent(30.0f, 1.0f);
			loop["Parameters"] = nlohmann::json::array({ { { "Name", "Intensity" }, { "Type", "Float" }, { "Default", 1 } },
				{ { "Name", "Wind" }, { "Type", "Vector3" }, { "Default", { 0, 0, 0 } } } });
			Manager->AddStored(static_cast<uint64_t>(c_Loop), AssetType::ParticleSystem, ToBytes(MakeDocument(loop)), "Effects/Loop.stparticles");
			Manager->AddStored(static_cast<uint64_t>(c_Quiet), AssetType::ParticleSystem, ToBytes(MakeDocument(MakeSimpleContent(0.0f, 1.0f, false, 0.5f))),
				"Effects/Quiet.stparticles");
			REQUIRE(Manager->LoadAssetSync(c_Loop));
			REQUIRE(Manager->LoadAssetSync(c_Quiet));
		}
	};

	Entity CreateEffect(Scene& scene, const std::string& name, AssetHandle effect, bool playOnStart)
	{
		Entity entity = scene.CreateEntity(name);
		ParticleSystemComponent& component = entity.AddComponent<ParticleSystemComponent>();
		component.Effect = effect;
		component.PlayOnStart = playOnStart;
		return entity;
	}

	void Step(Scene& scene, int steps = 1)
	{
		for (int step = 0; step < steps; step++)
			scene.OnUpdateRuntime(scene.GetFixedTimestep());
	}

	// The latest step's record of the instance whose particles are relative to `origin` (where it was made, near the origin of
	// the world: no rebase), or null.
	const ParticleGPU::GPUInstance* FindRecorded(const ParticleWorld& world, const glm::vec3& origin, const ParticleStepRecord** outRecord)
	{
		const ParticleStepRecord* record = world.FindStep(world.GetLatestStep());
		*outRecord = record;
		if (!record)
			return nullptr;
		for (const ParticleGPU::GPUInstance& recorded : record->Instances)
		{
			if (recorded.Origin == origin)
				return &recorded;
		}
		return nullptr;
	}

}

TEST_SUITE("VFX.Control")
{
	TEST_CASE("The Effects system offers particle control while the scene runs, and calls reach a component added since the last step")
	{
		ControlAssets assets;
		Scene scene;
		CHECK(scene.GetService<IParticleControl>() == nullptr);
		scene.OnRuntimeStart();
		IParticleControl* control = scene.GetService<IParticleControl>();
		REQUIRE(control != nullptr);
		EffectsSystem* system = scene.GetSystem<EffectsSystem>();
		REQUIRE(system);

		// Added after the start (as a script's Instantiate adds one): Play finds it before any step.
		Entity late = CreateEffect(scene, "Late", c_Loop, false);
		std::string error;
		CHECK(control->Play(late, &error));
		CHECK(error.empty());
		CHECK(system->FindInstance(late) != 0);
		CHECK(control->IsPlaying(late));
		CHECK(control->IsAlive(late));

		// Queries answer for an effect that does not play, and name misuse.
		Entity empty = scene.CreateEntity("Empty");
		empty.AddComponent<ParticleSystemComponent>();
		CHECK_FALSE(control->IsPlaying(empty, &error));
		CHECK(error.empty());
		CHECK_FALSE(control->Play(empty, &error));
		CHECK(error == "'Empty' plays no effect (its ParticleSystem has no Effect asset)");
		error.clear();
		Entity plain = scene.CreateEntity("Plain");
		CHECK_FALSE(control->IsAlive(plain, &error));
		CHECK(error == "'Plain' has no ParticleSystem component");
		CHECK_FALSE(control->Stop(Entity(), false, &error));
		CHECK(error == "the entity does not exist in this scene");
		Scene other;
		Entity stranger = CreateEffect(other, "Stranger", c_Loop, false);
		CHECK_FALSE(control->Pause(stranger, &error));
		CHECK(error == "the entity does not exist in this scene");

		// Transient decals: this renderer keeps none.
		CHECK_FALSE(control->SpawnDecal(c_Loop, glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f), 1.0f, 0.5f, &error));
		CHECK(error == "transient decals are not available (the renderer keeps none)");
		control->ClearDecals();

		scene.OnRuntimeStop();
		CHECK(scene.GetService<IParticleControl>() == nullptr);
	}

	TEST_CASE("Emits are exact, and parameters and speeds reach the step records")
	{
		ControlAssets assets;
		Scene scene;
		Entity quiet = CreateEffect(scene, "Quiet", c_Quiet, false);
		Entity loop = CreateEffect(scene, "Loop", c_Loop, true);
		const glm::vec3 loopPosition(5.0f, 0.0f, 0.0f);
		loop.GetTransform().Translation = loopPosition;
		loop.MarkModified<TransformComponent>();
		scene.OnRuntimeStart();
		IParticleControl* control = scene.GetService<IParticleControl>();
		REQUIRE(control != nullptr);
		EffectsSystem* system = scene.GetSystem<EffectsSystem>();
		ParticleWorld& world = system->GetWorld();
		const EffectInstanceID quietInstance = system->FindInstance(quiet);
		const EffectInstanceID loopInstance = system->FindInstance(loop);
		REQUIRE(quietInstance != 0);
		REQUIRE(loopInstance != 0);

		// Before the first step the asset is not bound: emits wait for nothing and fail with the reason.
		std::string error;
		CHECK_FALSE(control->Emit(quiet, 3, -1, &error));
		CHECK(error == "the effect is still loading");
		Step(scene);

		// A stopped effect emits; every emitter (-1) and the first (0) are the one emitter here.
		CHECK(control->Emit(quiet, 5, -1));
		CHECK(control->Emit(quiet, 2, 0));
		CHECK_FALSE(control->Emit(quiet, 1, 1, &error));
		CHECK(error == "the effect has 1 emitters (index 1 asked)");
		Step(scene);
		CHECK(world.GetSpawnCount(quietInstance, 0) == 7);
		CHECK_FALSE(control->IsPlaying(quiet));
		CHECK(control->IsAlive(quiet));

		// Parameters by name, in the asset's order in the record's table.
		CHECK(control->SetParameter(loop, "Intensity", glm::vec4(3.0f, 0.0f, 0.0f, 0.0f)));
		CHECK(control->SetParameter(loop, "Wind", glm::vec4(1.0f, 2.0f, 3.0f, 0.0f)));
		CHECK_FALSE(control->SetParameter(loop, "Missing", glm::vec4(1.0f), &error));
		CHECK(error == "the effect has no parameter \"Missing\"");
		Step(scene);
		const ParticleStepRecord* record = nullptr;
		const ParticleGPU::GPUInstance* recorded = FindRecorded(world, loopPosition, &record);
		REQUIRE(recorded);
		CHECK(record->Parameters[recorded->ParameterBase] == glm::vec4(3.0f, 0.0f, 0.0f, 0.0f));
		CHECK(record->Parameters[recorded->ParameterBase + 1] == glm::vec4(1.0f, 2.0f, 3.0f, 0.0f));

		// Speed: the effect's time runs twice as fast; 0 holds it; bad speeds change nothing.
		const float step = scene.GetFixedTimestep();
		CHECK(control->SetSimulationSpeed(loop, 2.0f));
		double before = world.GetTime(loopInstance);
		Step(scene, 3);
		CHECK(world.GetTime(loopInstance) - before == doctest::Approx(6.0 * step).epsilon(1e-4));
		CHECK_FALSE(control->SetSimulationSpeed(loop, -1.0f, &error));
		CHECK(error == "the simulation speed must be finite and at least 0");
		CHECK_FALSE(control->SetSimulationSpeed(loop, std::nanf(""), &error));
		CHECK(control->SetSimulationSpeed(loop, 0.0f));
		before = world.GetTime(loopInstance);
		Step(scene, 3);
		CHECK(world.GetTime(loopInstance) == before);

		// Pause holds and refuses emits; Play resumes; Restart starts over; Stop with clear ends it at once.
		CHECK(control->SetSimulationSpeed(loop, 1.0f));
		CHECK(control->Pause(loop));
		CHECK_FALSE(control->Emit(loop, 1, -1, &error));
		CHECK(error == "the effect is paused");
		CHECK(control->Play(loop));
		Step(scene, 10);
		CHECK(control->Restart(loop));
		Step(scene);
		CHECK(world.GetTime(loopInstance) <= 2.0 * step);
		CHECK(control->Stop(loop, true));
		CHECK_FALSE(control->IsAlive(loop));
		scene.OnRuntimeStop();
	}

	TEST_CASE("Effects played without an entity take their pose, end by themselves, stop only as one-shots and go when play stops")
	{
		ControlAssets assets;
		Scene scene;
		Entity owned = CreateEffect(scene, "Owned", c_Loop, true);
		scene.OnRuntimeStart();
		IParticleControl* control = scene.GetService<IParticleControl>();
		REQUIRE(control != nullptr);
		EffectsSystem* system = scene.GetSystem<EffectsSystem>();
		ParticleWorld& world = system->GetWorld();

		std::string error;
		const glm::quat turn = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		// Not normalized: PlayAt normalizes it.
		const EffectInstanceID shot = control->PlayAt(c_Quiet, glm::vec3(1.0f, 2.0f, 3.0f), turn * 2.0f, 1.5f, &error);
		REQUIRE(shot != 0);
		CHECK(error.empty());
		const ParticleInstanceSettings* settings = world.GetInstanceSettings(shot);
		REQUIRE(settings);
		CHECK(settings->Effect == c_Quiet);
		CHECK(static_cast<uint64_t>(settings->Entity) == 0);
		CHECK(control->IsInstanceAlive(shot));
		Step(scene);
		const ParticleStepRecord* record = nullptr;
		CHECK(world.Exists(shot)); // Quiet spawns nothing, but it plays until its duration ends
		const ParticleGPU::GPUInstance* recorded = FindRecorded(world, glm::vec3(1.0f, 2.0f, 3.0f), &record);
		REQUIRE(recorded);
		CHECK(recorded->Scale == glm::vec3(1.5f));
		CHECK(std::abs(glm::dot(glm::quat(recorded->Rotation.w, recorded->Rotation.x, recorded->Rotation.y, recorded->Rotation.z), turn)) == doctest::Approx(1.0f));

		// The instance of an entity's component is not a one-shot.
		const EffectInstanceID ownedInstance = system->FindInstance(owned);
		CHECK_FALSE(control->IsInstanceAlive(ownedInstance));
		CHECK_FALSE(control->StopInstance(ownedInstance, false, &error));
		CHECK(error == "the instance belongs to an entity's ParticleSystem (stop it through the entity)");

		// A one-shot of 0.5 s with nothing alive ends once its duration passed, and its id with it.
		for (int step = 0; step < 120 && world.Exists(shot); step++)
			Step(scene);
		CHECK_FALSE(world.Exists(shot));
		CHECK_FALSE(control->IsInstanceAlive(shot));
		CHECK_FALSE(control->StopInstance(shot, false, &error));
		CHECK(error == "the effect has ended");

		// A looping one plays until stopped.
		const EffectInstanceID loop = control->PlayAt(c_Loop, glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), 1.0f);
		REQUIRE(loop != 0);
		Step(scene, 120);
		CHECK(control->IsInstanceAlive(loop));
		CHECK(control->StopInstance(loop, false));
		CHECK(control->IsInstanceAlive(loop)); // Its particles live on
		for (int step = 0; step < 120 && world.Exists(loop); step++)
			Step(scene);
		CHECK_FALSE(world.Exists(loop));

		// Refused: assets that are no particle systems, bad poses and scales.
		CHECK(control->PlayAt(AssetHandle(UUID::Null()), glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), 1.0f, &error) == 0);
		CHECK(error == fmt::format("asset {} is no particle system", AssetHandle(UUID::Null()).ToString()));
		CHECK(control->PlayAt(UUID(0x1234), glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), 1.0f) == 0);
		CHECK(control->PlayAt(c_Loop, glm::vec3(std::numeric_limits<float>::infinity()), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), 1.0f, &error) == 0);
		CHECK(error == "the position must be finite and the rotation a finite, non-zero quaternion");
		CHECK(control->PlayAt(c_Loop, glm::vec3(0.0f), glm::quat(0.0f, 0.0f, 0.0f, 0.0f), 1.0f) == 0);
		CHECK(control->PlayAt(c_Loop, glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), 0.0f, &error) == 0);
		CHECK(error == "the scale must be finite and positive");

		// Play stops: the one-shots go with it, and a scene started again plays none of them.
		const EffectInstanceID pending = control->PlayAt(c_Loop, glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), 1.0f);
		REQUIRE(pending != 0);
		scene.OnRuntimeStop();
		CHECK_FALSE(world.Exists(pending));
		CHECK(world.GetInstanceCount() == 0);
		scene.OnRuntimeStart();
		system = scene.GetSystem<EffectsSystem>();
		CHECK(system->GetWorld().GetInstanceCount() == 1); // The entity's
		scene.OnRuntimeStop();
	}

	TEST_CASE("Calls fail while the scene is not running, and without a reason once play ended")
	{
		ControlAssets assets;
		Scene scene;
		EffectsSystem system(scene);
		std::string error;
		CHECK(system.PlayAt(c_Loop, glm::vec3(0.0f), c_Identity, 1.0f, &error) == 0);
		CHECK(error == "the scene is not running");
		Entity entity = CreateEffect(scene, "Idle", c_Loop, true);
		CHECK_FALSE(system.Play(entity, &error));
		CHECK(error == "the scene is not running");

		// Systems stop in reverse update order, so scripts' OnDestroy calls come after this one stopped: no misuse.
		system.OnRuntimeStart();
		CHECK(system.FindInstance(entity) != 0);
		system.OnRuntimeStop();
		error.clear();
		CHECK(system.PlayAt(c_Loop, glm::vec3(0.0f), c_Identity, 1.0f, &error) == 0);
		CHECK(error.empty());
		CHECK_FALSE(system.Stop(entity, false, &error));
		CHECK(error.empty());
		CHECK_FALSE(system.IsAlive(entity, &error));
		CHECK(error.empty());
		// Misuse stays misuse.
		CHECK_FALSE(system.Play(scene.CreateEntity("Plain"), &error));
		CHECK(error == "'Plain' has no ParticleSystem component");
	}

	TEST_CASE("Calls reach a component changed since the last step and an instantiated prefab's effect at once")
	{
		ControlAssets assets;
		Scene authoring("Authoring");
		const Ref<Prefab> prefab = Prefab::CreateFromEntities(authoring, { CreateEffect(authoring, "Torch", c_Loop, false) });
		REQUIRE(prefab);

		Scene scene;
		Entity empty = scene.CreateEntity("Empty");
		empty.AddComponent<ParticleSystemComponent>();
		scene.OnRuntimeStart();
		IParticleControl* control = scene.GetService<IParticleControl>();
		REQUIRE(control != nullptr);
		EffectsSystem* system = scene.GetSystem<EffectsSystem>();
		Step(scene);
		CHECK(system->FindInstance(empty) == 0);

		// A property write (registry.patch, as the Inspector and scripts' SetProperty do) gives it an effect.
		scene.GetRegistry().patch<ParticleSystemComponent>(empty.GetHandle(), [](ParticleSystemComponent& component) { component.Effect = c_Loop; });
		std::string error;
		CHECK(control->Play(empty, &error));
		CHECK(error.empty());
		CHECK(system->FindInstance(empty) != 0);

		// A prefab instantiated in play builds its components from the prefab's document, not through AddComponent.
		const std::vector<Entity> roots = prefab->Instantiate(scene, {}, &error);
		REQUIRE_MESSAGE(roots.size() == 1, error);
		CHECK(control->Play(roots[0], &error));
		CHECK(error.empty());
		CHECK(system->FindInstance(roots[0]) != 0);
		CHECK(control->IsPlaying(roots[0]));
		scene.OnRuntimeStop();
	}

	TEST_CASE("At the scene's limit of effect instances, PlayAt and a component's effect say why they cannot start")
	{
		ControlAssets assets;
		Scene scene;
		scene.OnRuntimeStart();
		IParticleControl* control = scene.GetService<IParticleControl>();
		REQUIRE(control != nullptr);
		EffectsSystem* system = scene.GetSystem<EffectsSystem>();
		const uint32_t limit = system->GetWorld().GetSettings().MaxInstances;
		uint32_t played = 0;
		while (played <= limit && control->PlayAt(c_Quiet, glm::vec3(0.0f), c_Identity, 1.0f) != 0)
			played++;
		CHECK(played == limit);

		const std::string reason = fmt::format("the scene already has {} effect instances (its limit)", limit);
		std::string error;
		CHECK(control->PlayAt(c_Quiet, glm::vec3(0.0f), c_Identity, 1.0f, &error) == 0);
		CHECK(error == reason);
		Entity over = CreateEffect(scene, "Over", c_Loop, true);
		CHECK_FALSE(control->Play(over, &error));
		CHECK(error == "the effect of 'Over' could not start: " + reason);
		// Queries answer: an effect that does not play is no misuse.
		error.clear();
		CHECK_FALSE(control->IsPlaying(over, &error));
		CHECK(error.empty());
		scene.OnRuntimeStop();
	}

	TEST_CASE("An entity announced as destroyed answers without a reason, and plays again should it survive")
	{
		ControlAssets assets;
		Scene scene;
		Entity parent = CreateEffect(scene, "Parent", c_Loop, true);
		Entity child = CreateEffect(scene, "Child", c_Loop, true);
		REQUIRE(scene.SetParent(child, parent));
		scene.OnRuntimeStart();
		IParticleControl* control = scene.GetService<IParticleControl>();
		REQUIRE(control != nullptr);
		EffectsSystem* system = scene.GetSystem<EffectsSystem>();
		ParticleWorld& world = system->GetWorld();
		Step(scene);

		// Scene::NotifyEntitiesDestroying announces descendants first: a parent's OnDestroy then finds its child's effect gone.
		system->OnEntityDestroying(child);
		CHECK(system->FindInstance(child) == 0);
		std::string error;
		CHECK_FALSE(control->Stop(child, true, &error));
		CHECK(error.empty());
		CHECK_FALSE(control->Play(child, &error));
		CHECK(error.empty());

		// It survived (a script moved it out of the destroyed hierarchy): from the next step it plays again.
		Step(scene);
		CHECK(system->FindInstance(child) != 0);
		CHECK(control->IsPlaying(child));

		// Destroyed for real, both go.
		scene.DestroyEntity(parent);
		CHECK(world.GetInstanceCount() == 0);
		Step(scene);
		CHECK(world.GetInstanceCount() == 0);
		scene.OnRuntimeStop();
	}

	TEST_CASE("An effect played while its asset loads waits for it, and one whose asset fails ends")
	{
		ControlAssets assets;
		const AssetHandle pending = UUID(0xEFFEC7C00003ull);
		const AssetHandle broken = UUID(0xEFFEC7C00004ull);
		assets.Manager->AddStored(static_cast<uint64_t>(pending), AssetType::ParticleSystem, ToBytes(MakeDocument(MakeSimpleContent(30.0f, 1.0f))),
			"Effects/Pending.stparticles");
		assets.Manager->AddStored(static_cast<uint64_t>(broken), AssetType::ParticleSystem, std::vector<uint8_t> { 1, 2, 3 }, "Effects/Broken.stparticles");
		Scene scene;
		scene.OnRuntimeStart();
		IParticleControl* control = scene.GetService<IParticleControl>();
		REQUIRE(control != nullptr);
		ParticleWorld& world = scene.GetSystem<EffectsSystem>()->GetWorld();

		// Nothing publishes the load (the asset manager's Update does not run): the one-shot waits, alive, over many steps.
		const EffectInstanceID waiting = control->PlayAt(pending, glm::vec3(0.0f), c_Identity, 1.0f);
		REQUIRE(waiting != 0);
		Step(scene, 10);
		CHECK(world.Exists(waiting));
		CHECK(control->IsInstanceAlive(waiting));
		CHECK_FALSE(world.IsLoaded(waiting));
		CHECK(world.GetSpawnCount(waiting, 0) == 0);

		// Once it is in, it plays.
		REQUIRE(assets.Manager->LoadAssetSync(pending));
		Step(scene, 4);
		CHECK(world.IsLoaded(waiting));
		CHECK(world.GetSpawnCount(waiting, 0) > 0);
		CHECK(control->IsInstanceAlive(waiting));

		// An asset that fails to load ends its one-shot at the next step.
		const EffectInstanceID failing = control->PlayAt(broken, glm::vec3(0.0f), c_Identity, 1.0f);
		REQUIRE(failing != 0);
		CHECK_FALSE(assets.Manager->LoadAssetSync(broken));
		Step(scene);
		CHECK_FALSE(world.Exists(failing));
		CHECK_FALSE(control->IsInstanceAlive(failing));
		scene.OnRuntimeStop();
	}
}
