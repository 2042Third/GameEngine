#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Scripting/ScriptTestUtils.h"
#include "Strata/Core/Log.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/Scene/SceneSystem.h"
#include "Strata/VFX/EffectsSystem.h"
#include "Strata/VFX/ParticleWorld.h"
#include "Strata/VFX/VFXComponents.h"
#include "TestHelpers.h"
#include "VFX/ParticleFixtures.h"

#include <nlohmann/json.hpp>

#include <algorithm>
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

	// The assets of the effect test scripts (StrataTests/Scripts/API/EffectScripts.cpp), loaded and active while it lives:
	// Effect loops one emitter (20 particles a second living 0.5 s) with the parameters "Intensity" (Float), "Wind" (Vector3)
	// and "Glow" (Color); Burst is a one-shot (0.2 s of 50 a second, living 0.3 s); NotEffect is a material.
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
			Manager->Add(static_cast<uint64_t>(c_NotEffect), AssetMemoryUsage(), 0, AssetType::Material);
			REQUIRE(Manager->LoadAssetSync(c_Effect));
			REQUIRE(Manager->LoadAssetSync(c_Burst));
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
		if (className == "EffectDriver")
			AddFieldOverride(entry, "Burst", PropertyType::Asset, PropertyValue(UUID(c_Burst)));
		if (className == "EffectMisuse")
			AddFieldOverride(entry, "NotEffect", PropertyType::Asset, PropertyValue(UUID(c_NotEffect)));
		return effects;
	}

	// Scenes play without their Effects system while this lives (the engine without the VFX module).
	class ScopedWithoutEffectsSystem
	{
	public:
		ScopedWithoutEffectsSystem()
		{
			const std::vector<SceneSystemDescriptor> descriptors = SceneSystemRegistry::GetAll();
			const auto effects = std::find_if(descriptors.begin(), descriptors.end(), [](const SceneSystemDescriptor& descriptor) { return descriptor.Name == "Effects"; });
			REQUIRE(effects != descriptors.end());
			// Effects update last: re-registering it alone keeps the order.
			REQUIRE(effects + 1 == descriptors.end());
			m_Descriptor = *effects;
			REQUIRE(SceneSystemRegistry::Unregister(m_Descriptor.Name));
		}

		~ScopedWithoutEffectsSystem()
		{
			CHECK(SceneSystemRegistry::Register(m_Descriptor));
		}

		ScopedWithoutEffectsSystem(const ScopedWithoutEffectsSystem&) = delete;
		ScopedWithoutEffectsSystem& operator=(const ScopedWithoutEffectsSystem&) = delete;
	private:
		SceneSystemDescriptor m_Descriptor;
	};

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
		CheckScriptChecks(system, effects.Fire, "EffectDriver", 21);

		// The one-shot (0.2 s of spawns living 0.3 s) ended by itself about half a second after it played.
		const int32_t burstSteps = GetField<int32_t>(system, effects.Fire, "EffectDriver", "BurstSteps");
		CHECK(burstSteps >= 25);
		CHECK(burstSteps <= 40);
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
		// The effect played through the host was stopped and cleared: none is left.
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
			CHECK(CountLogMessages(logStart, "the scene plays without effects") > 0);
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
}
