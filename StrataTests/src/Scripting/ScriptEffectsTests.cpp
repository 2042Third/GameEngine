#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Scripting/ScriptTestUtils.h"
#include "Strata/Core/Log.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/Scene/SceneSystem.h"
#include "Strata/VFX/EffectsSystem.h"
#include "Strata/VFX/ParticleSceneGPU.h"
#include "Strata/VFX/ParticleWorld.h"
#include "Strata/VFX/VFXComponents.h"
#include "TestHelpers.h"
#include "VFX/ParticleFixtures.h"

#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;
using namespace Strata::Tests::VFX;

namespace
{

	const AssetHandle c_Effect = UUID(0xEFFEC75C0001ull);
	const AssetHandle c_Burst = UUID(0xEFFEC75C0002ull);
	const AssetHandle c_NotEffect = UUID(0xEFFEC75C0003ull);
	const AssetHandle c_Quiet = UUID(0xEFFEC75C0004ull);

	// The assets of the effect test scripts (StrataTests/Scripts/API/EffectScripts.cpp), loaded and active while it lives:
	// Effect loops one emitter (20 particles a second living 0.5 s) with the parameters "Intensity" (Float), "Wind" (Vector3)
	// and "Glow" (Color); Burst is a one-shot (0.2 s of 50 a second, living 0.3 s); Quiet a one-shot of 0.5 s that spawns only
	// when told to, living 1 s; NotEffect is a material.
	struct EffectAssets
	{
		Ref<FakeAssetManager> Manager = CreateRef<FakeAssetManager>();
		ActiveAssetManagerScope Active { Manager };

		EffectAssets()
		{
			nlohmann::json effect = MakeSimpleContent(20.0f, 0.5f);
			effect["Parameters"] = nlohmann::json::array({ { { "Name", "Intensity" }, { "Type", "Float" }, { "Default", 1 } },
				{ { "Name", "Wind" }, { "Type", "Vector3" }, { "Default", { 0, 0, 0 } } },
				{ { "Name", "Glow" }, { "Type", "Color" }, { "Default", { 1, 1, 1, 1 } } } });
			Manager->AddStored(static_cast<uint64_t>(c_Effect), AssetType::ParticleSystem, ToBytes(MakeDocument(effect)), "Effects/Loop.stparticles");
			Manager->AddStored(static_cast<uint64_t>(c_Burst), AssetType::ParticleSystem, ToBytes(MakeDocument(MakeSimpleContent(50.0f, 0.3f, false, 0.2f))),
				"Effects/Burst.stparticles");
			Manager->AddStored(static_cast<uint64_t>(c_Quiet), AssetType::ParticleSystem, ToBytes(MakeDocument(MakeSimpleContent(0.0f, 1.0f, false, 0.5f))),
				"Effects/Quiet.stparticles");
			Manager->Add(static_cast<uint64_t>(c_NotEffect), AssetMemoryUsage(), 0, AssetType::Material);
			REQUIRE(Manager->LoadAssetSync(c_Effect));
			REQUIRE(Manager->LoadAssetSync(c_Burst));
			REQUIRE(Manager->LoadAssetSync(c_Quiet));
		}
	};

	// "Fire" (a ParticleSystem playing Effect, not on start) runs `className` with Effect, Burst and NotEffect in its fields
	// (those it has); "Empty" has a ParticleSystem without an effect, "Plain" none.
	struct EffectScene
	{
		Entity Fire;
		Entity Empty;
		Entity Plain;
	};

	EffectScene CreateEffectScene(Scene& scene, const std::string& className, const std::string& host = "Fire")
	{
		CreateLogEntity(scene);
		EffectScene effects;
		effects.Fire = scene.CreateEntity("Fire");
		ParticleSystemComponent& component = effects.Fire.AddComponent<ParticleSystemComponent>();
		component.Effect = c_Effect;
		component.PlayOnStart = false;
		effects.Empty = scene.CreateEntity("Empty");
		effects.Empty.AddComponent<ParticleSystemComponent>();
		effects.Plain = scene.CreateEntity("Plain");
		ScriptEntry& entry = AddScriptEntry(host == "Plain" ? effects.Plain : effects.Fire, className);
		AddFieldOverride(entry, "Effect", PropertyType::Asset, PropertyValue(UUID(c_Effect)));
		if (className == "EffectDriver" || className == "EffectValues")
			AddFieldOverride(entry, "Burst", PropertyType::Asset, PropertyValue(UUID(c_Burst)));
		if (className == "EffectMisuse")
			AddFieldOverride(entry, "NotEffect", PropertyType::Asset, PropertyValue(UUID(c_NotEffect)));
		return effects;
	}

	std::vector<std::string> GetSystemNames()
	{
		std::vector<std::string> names;
		for (const SceneSystemDescriptor& descriptor : SceneSystemRegistry::GetAll())
			names.push_back(descriptor.Name);
		return names;
	}

	// Scenes play without their Effects system while this lives (the engine without the VFX module). Afterwards the registry
	// has its old order again: the systems after Effects are registered again after it, in their order (a system no
	// constraint places goes after those registered before it).
	class ScopedWithoutEffectsSystem
	{
	public:
		ScopedWithoutEffectsSystem()
			: m_Descriptors(SceneSystemRegistry::GetAll())
		{
			const auto effects = std::find_if(m_Descriptors.begin(), m_Descriptors.end(), [](const SceneSystemDescriptor& descriptor) { return descriptor.Name == "Effects"; });
			REQUIRE(effects != m_Descriptors.end());
			m_Effects = static_cast<size_t>(effects - m_Descriptors.begin());
			REQUIRE(SceneSystemRegistry::Unregister(effects->Name));
		}

		~ScopedWithoutEffectsSystem()
		{
			std::vector<std::string> names;
			for (size_t index = m_Effects + 1; index < m_Descriptors.size(); index++)
				CHECK(SceneSystemRegistry::Unregister(m_Descriptors[index].Name));
			for (size_t index = m_Effects; index < m_Descriptors.size(); index++)
				CHECK(SceneSystemRegistry::Register(m_Descriptors[index]));
			for (const SceneSystemDescriptor& descriptor : m_Descriptors)
				names.push_back(descriptor.Name);
			CHECK(GetSystemNames() == names);
		}

		ScopedWithoutEffectsSystem(const ScopedWithoutEffectsSystem&) = delete;
		ScopedWithoutEffectsSystem& operator=(const ScopedWithoutEffectsSystem&) = delete;
	private:
		std::vector<SceneSystemDescriptor> m_Descriptors;
		size_t m_Effects = 0;
	};

	// The latest step's record of the instance made at `origin` (no rebase near the world's origin), or null.
	const ParticleGPU::GPUInstance* FindRecorded(const ParticleStepRecord& record, const glm::vec3& origin)
	{
		for (const ParticleGPU::GPUInstance& recorded : record.Instances)
		{
			if (recorded.Origin == origin)
				return &recorded;
		}
		return nullptr;
	}

}

TEST_SUITE("Scripting.Effects")
{
	TEST_CASE("Scripts play, pause, stop, restart and emit an entity's effect, set its parameters and speed, and play effects without an entity")
	{
		EffectAssets assets;
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		const EffectScene effects = CreateEffectScene(scene, "EffectDriver");
		const uint64_t logStart = Log::GetBuffer().GetLatestSequence();
		scene.OnRuntimeStart();
		const ScriptSystem& system = GetScriptSystem(scene);
		for (int frame = 0; frame < 600 && !GetField<bool>(system, effects.Fire, "EffectDriver", "Done"); frame++)
			RunFrames(scene, 1);
		CHECK(GetField<bool>(system, effects.Fire, "EffectDriver", "Done"));
		CheckScriptChecks(system, effects.Fire, "EffectDriver", 22);

		// The one-shot (0.2 s of spawns living 0.3 s) ended by itself half a second after it played, to the step: the answer
		// comes from the CPU's timings (30 steps here; the step after on a platform whose rounding leaves its time a hair
		// short of 0.5 s).
		const int32_t burstSteps = GetField<int32_t>(system, effects.Fire, "EffectDriver", "BurstSteps");
		const int32_t endStep = static_cast<int32_t>(std::lround(0.5 / static_cast<double>(scene.GetFixedTimestep())));
		CHECK(burstSteps >= endStep);
		CHECK(burstSteps <= endStep + 1);
		// An emit while the asset loaded was reported; the one-shots are gone, the entity's effect stays, stopped.
		CHECK(CountLogMessages(logStart, "ParticleEmit (called by script 'EffectDriver' on entity 'Fire'): the effect is still loading") == 1);
		EffectsSystem* effectsSystem = scene.GetSystem<EffectsSystem>();
		REQUIRE(effectsSystem != nullptr);
		ParticleWorld& world = effectsSystem->GetWorld();
		CHECK(world.GetInstanceCount() == 1);
		const EffectInstanceID instance = effectsSystem->FindInstance(effects.Fire);
		REQUIRE(instance != 0);
		CHECK(world.GetState(instance) == ParticleInstanceState::Stopped);
		CHECK_FALSE(world.IsAlive(instance));
		CHECK_FALSE(engine->IsFaulted());
		scene.OnRuntimeStop();
	}

	TEST_CASE("A script adds a Particle System by name, and the effect it names plays")
	{
		EffectAssets assets;
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		const EffectScene effects = CreateEffectScene(scene, "EffectAdder", "Plain");
		scene.OnRuntimeStart();
		const ScriptSystem& system = GetScriptSystem(scene);
		for (int frame = 0; frame < 600 && !GetField<bool>(system, effects.Plain, "EffectAdder", "Done"); frame++)
			RunFrames(scene, 1);
		CHECK(GetField<bool>(system, effects.Plain, "EffectAdder", "Done"));
		CheckScriptChecks(system, effects.Plain, "EffectAdder", 4);
		EffectsSystem* effectsSystem = scene.GetSystem<EffectsSystem>();
		REQUIRE(effectsSystem != nullptr);
		const EffectInstanceID instance = effectsSystem->FindInstance(effects.Plain);
		REQUIRE(instance != 0);
		CHECK(effectsSystem->GetWorld().GetInstanceSettings(instance)->Effect == c_Effect);
		CHECK_FALSE(engine->IsFaulted());
		scene.OnRuntimeStop();
	}

	TEST_CASE("Effect functions refuse misuse and report why")
	{
		EffectAssets assets;
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		const EffectScene effects = CreateEffectScene(scene, "EffectMisuse", "Plain");
		const uint64_t logStart = Log::GetBuffer().GetLatestSequence();
		scene.OnRuntimeStart();
		RunFrames(scene, 2);

		const ScriptSystem& system = GetScriptSystem(scene);
		CHECK(GetField<bool>(system, effects.Plain, "EffectMisuse", "Done"));
		CheckScriptChecks(system, effects.Plain, "EffectMisuse", 13);
		for (const char* message : { "'Plain' has no ParticleSystem component", "does not exist", "'Empty' plays no effect",
				 "the simulation speed must be finite and at least 0", "the value of \"Intensity\" is not finite", "the value pointer is null",
				 "is no particle system", "the position must be finite", "the position pointer is null", "the scale must be finite and positive" })
		{
			INFO("Message: ", message);
			CHECK(CountLogMessages(logStart, message) > 0);
		}
		// Queries of an effect that does not play are answers, and so are effects that ended.
		CHECK(CountLogMessages(logStart, "plays no effect") == 2); // Play and Emit, not IsPlaying and IsAlive
		CHECK(CountLogMessages(logStart, "EffectStop") == 0);
		CHECK(CountLogMessages(logStart, "EffectIsAlive") == 0);
		// The effect played through the host was stopped and cleared: only Fire's instance is left.
		CHECK(scene.GetSystem<EffectsSystem>()->GetWorld().GetInstanceCount() == 1);
		CHECK_FALSE(engine->IsFaulted());
		scene.OnRuntimeStop();
	}

	TEST_CASE("Effect functions play nothing in scenes without effects and on older engines")
	{
		EffectAssets assets;
		SUBCASE("In a scene without its Effects system")
		{
			ScopedWithoutEffectsSystem withoutEffects;
			ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
			Scene scene;
			const EffectScene effects = CreateEffectScene(scene, "EffectUnavailable");
			const uint64_t logStart = Log::GetBuffer().GetLatestSequence();
			scene.OnRuntimeStart();
			RunFrames(scene, 1);
			CHECK(scene.GetService<IParticleControl>() == nullptr);
			const ScriptSystem& system = GetScriptSystem(scene);
			CHECK(GetField<bool>(system, effects.Fire, "EffectUnavailable", "Done"));
			CheckScriptChecks(system, effects.Fire, "EffectUnavailable", 1);
			// Every function says why, once (repeats of one problem are reported once).
			for (const char* function : { "ParticlePlay", "ParticleStop", "ParticlePause", "ParticleRestart", "ParticleEmit", "ParticleIsPlaying",
					 "ParticleIsAlive", "ParticleSetParameter", "ParticleSetSimulationSpeed", "EffectPlayAt", "EffectStop", "EffectIsAlive" })
			{
				INFO("Function: ", function);
				CHECK(CountLogMessages(logStart, std::string(function) + " (called by script 'EffectUnavailable' on entity 'Fire'): the scene plays without effects") == 1);
			}
			CHECK_FALSE(engine->IsFaulted());
			scene.OnRuntimeStop();
		}
		SUBCASE("On an engine without the effect functions")
		{
			ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
			Scene scene;
			EffectScene effects = CreateEffectScene(scene, "EffectUnavailable");
			AddFieldOverride(effects.Fire.GetComponent<ScriptComponent>().Scripts.back(), "Mode", PropertyType::Int, PropertyValue(int32_t(1)));
			scene.OnRuntimeStart();
			RunFrames(scene, 1);
			const ScriptSystem& system = GetScriptSystem(scene);
			CHECK(GetField<bool>(system, effects.Fire, "EffectUnavailable", "Done"));
			CheckScriptChecks(system, effects.Fire, "EffectUnavailable", 1);
			// Nothing reached the effect.
			CHECK_FALSE(scene.GetSystem<EffectsSystem>()->GetWorld().IsPlaying(scene.GetSystem<EffectsSystem>()->FindInstance(effects.Fire)));
			CHECK_FALSE(engine->IsFaulted());
			scene.OnRuntimeStop();
		}
	}

	TEST_CASE("What scripts pass reaches the effect: emit counts, parameter values, speeds and PlayAt's pose")
	{
		EffectAssets assets;
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		const EffectScene effects = CreateEffectScene(scene, "EffectValues");
		Entity quiet = scene.CreateEntity("Quiet");
		ParticleSystemComponent& component = quiet.AddComponent<ParticleSystemComponent>();
		component.Effect = c_Quiet;
		component.PlayOnStart = false;
		quiet.GetTransform().Translation = glm::vec3(-5.0f, 0.0f, 0.0f);
		quiet.MarkModified<TransformComponent>();
		scene.OnRuntimeStart();
		const ScriptSystem& system = GetScriptSystem(scene);
		EffectsSystem* effectsSystem = scene.GetSystem<EffectsSystem>();
		REQUIRE(effectsSystem != nullptr);
		ParticleWorld& world = effectsSystem->GetWorld();

		// One fixed step an update: the script acts in the second, and the Effects system steps after the scripts in it.
		const float step = scene.GetFixedTimestep();
		RunFrames(scene, 2, step);
		REQUIRE(GetField<bool>(system, effects.Fire, "EffectValues", "Done"));
		CheckScriptChecks(system, effects.Fire, "EffectValues", 5);

		CHECK(world.GetSpawnCount(effectsSystem->FindInstance(quiet), 0) == 7);
		const ParticleStepRecord* record = world.FindStep(world.GetLatestStep());
		REQUIRE(record != nullptr);
		const ParticleGPU::GPUInstance* fire = FindRecorded(*record, glm::vec3(0.0f));
		REQUIRE(fire != nullptr);
		// Each overload's value in its slot, the components it lacks zero.
		CHECK(record->Parameters[fire->ParameterBase] == glm::vec4(3.0f, 0.0f, 0.0f, 0.0f));
		CHECK(record->Parameters[fire->ParameterBase + 1] == glm::vec4(1.0f, 2.0f, 3.0f, 0.0f));
		CHECK(record->Parameters[fire->ParameterBase + 2] == glm::vec4(0.5f, 0.25f, 1.0f, 1.0f));
		const ParticleGPU::GPUInstance* burst = FindRecorded(*record, glm::vec3(1.0f, 2.0f, 3.0f));
		REQUIRE(burst != nullptr);
		CHECK(burst->Scale == glm::vec3(2.0f));
		const glm::quat turn = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::quat rotation(burst->Rotation.w, burst->Rotation.x, burst->Rotation.y, burst->Rotation.z);
		CHECK(std::abs(glm::dot(rotation, turn)) == doctest::Approx(1.0f));

		// Speed 2: Fire's time runs two fixed steps a step.
		const EffectInstanceID fireInstance = effectsSystem->FindInstance(effects.Fire);
		const double before = world.GetTime(fireInstance);
		RunFrames(scene, 1, step);
		CHECK(world.GetTime(fireInstance) - before == doctest::Approx(2.0 * step).epsilon(1e-4));
		CHECK_FALSE(engine->IsFaulted());
		scene.OnRuntimeStop();
	}

	TEST_CASE("Effect calls in OnDestroy are answered without a report once the effects ended: a destroyed child's, and all when play stops")
	{
		EffectAssets assets;
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		CreateLogEntity(scene);
		Entity parent = scene.CreateEntity("Parent");
		parent.AddComponent<ParticleSystemComponent>().Effect = c_Effect;
		Entity child = scene.CreateChildEntity(parent, "Child");
		child.AddComponent<ParticleSystemComponent>().Effect = c_Effect;
		ScriptEntry& entry = AddScriptEntry(parent, "EffectTeardown");
		AddFieldOverride(entry, "Effect", PropertyType::Asset, PropertyValue(UUID(c_Effect)));
		scene.OnRuntimeStart();
		RunFrames(scene, 2);
		ParticleWorld& world = scene.GetSystem<EffectsSystem>()->GetWorld();
		REQUIRE(world.GetInstanceCount() == 2);
		const uint64_t logStart = Log::GetBuffer().GetLatestSequence();

		SUBCASE("The parent destroyed in play")
		{
			scene.DestroyEntity(parent);
			// Parent's and Child's effects went with them; the death effect plays.
			CHECK(world.GetInstanceCount() == 1);
			CHECK(CountLogMessages(logStart, "EffectTeardown") == 0);
			scene.OnRuntimeStop();
		}
		SUBCASE("Play stops")
		{
			scene.OnRuntimeStop();
			CHECK(world.GetInstanceCount() == 0);
			CHECK(CountLogMessages(logStart, "EffectTeardown") == 0);
		}
		CHECK_FALSE(engine->IsFaulted());
	}
}
