// The lives of effect instances at their edges: the ring of step records against long updates, failed and refused assets,
// emits, holds, pauses and replays, extreme speeds, seeds and settings, capacities scaled by SpawnScale and parameters,
// data built in code, and the Effects system's work per fixed step (the scene's gravity and colliders included).

#include "Asset/AssetTestUtils.h"
#include "Strata/Math/FloatCurve.h"
#include "Strata/Reflection/ComponentRegistry.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Renderer/TransientLights.h"
#include "Strata/VFX/EffectsSystem.h"
#include "Strata/VFX/ParticleModules.h"
#include "Strata/VFX/ParticleSceneGPU.h"
#include "Strata/VFX/ParticleSystemAsset.h"
#include "Strata/VFX/ParticleValues.h"
#include "Strata/VFX/ParticleWorld.h"
#include "Strata/VFX/VFXComponents.h"
#include "VFX/ParticleFixtures.h"
#if ST_WITH_PHYSICS
	#include "Strata/Physics/PhysicsComponents.h"
#endif

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <string_view>
#include <span>

using namespace Strata;
using namespace Strata::Tests;
using namespace Strata::Tests::VFX;

namespace
{

	constexpr float c_Step = 1.0f / 60.0f;
	const AssetHandle c_Effect = UUID(0xEFFEC7000002ull);

	ParticleInstanceSettings Settings(uint64_t entity = 0x5678)
	{
		ParticleInstanceSettings settings;
		settings.Effect = c_Effect;
		settings.Entity = UUID(entity);
		return settings;
	}

	uint32_t StepCount(ParticleWorld& world, const Ref<const ParticleSystemAsset>& asset, uint64_t& step, uint32_t emitter = 0)
	{
		world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		const ParticleStepRecord* record = world.FindStep(step);
		return record ? CountSpawns(*record, emitter) : 0;
	}

	ParticleAssetResolver ResolveFailed()
	{
		return [](AssetHandle) { return ParticleAssetResolution(Ref<const ParticleSystemAsset>(), true); };
	}

	// An effect whose emitter `emitter` of MakeEveryModuleContent has a field set: the data a command or the editor builds.
	ParticleSystemData EveryModuleData()
	{
		return CreateEffect(MakeEveryModuleContent())->GetData();
	}

	ParticleModuleData& FindModule(ParticleSystemData& data, size_t emitter, std::string_view type)
	{
		ParticleModuleData* module = data.Emitters[emitter].FindModule(type);
		REQUIRE(module);
		return *module;
	}

	size_t FieldIndex(std::string_view type, std::string_view field)
	{
		const ParticleModuleDescriptor* descriptor = ParticleModuleRegistry::GetProcessRegistry().Find(type);
		REQUIRE(descriptor);
		const int32_t index = descriptor->FindField(field);
		REQUIRE(index >= 0);
		return static_cast<size_t>(index);
	}

	// CIE 1931 chromaticity of a linear Rec. 709 color.
	glm::vec2 Chromaticity(const glm::vec3& color)
	{
		const float x = 0.4124f * color.r + 0.3576f * color.g + 0.1805f * color.b;
		const float y = 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
		const float z = 0.0193f * color.r + 0.1192f * color.g + 0.9505f * color.b;
		return glm::vec2(x, y) / (x + y + z);
	}

}

TEST_SUITE("VFX.Contract")
{
	TEST_CASE("Blackbody colors lie on the Planckian locus: Illuminant A at 2856 K")
	{
		// CIE Illuminant A is a blackbody at 2856 K: x 0.4476, y 0.4074. D65 lies just off the locus, near 6504 K.
		const glm::vec2 a = Chromaticity(BlackbodyColor(2856.0f));
		CHECK(a.x == doctest::Approx(0.4476f).epsilon(0.003f / 0.4476f));
		CHECK(a.y == doctest::Approx(0.4074f).epsilon(0.003f / 0.4074f));
		const glm::vec2 hot = Chromaticity(BlackbodyColor(6504.0f));
		CHECK(std::abs(hot.x - 0.3127f) < 0.01f);
		CHECK(std::abs(hot.y - 0.3290f) < 0.01f);
	}

	TEST_CASE("Baked curve samples stay finite, and curves whose keys are not negative never bake below 0")
	{
		// Tangents of a curve from 0 to 1 that dip far below 0 between the keys.
		const FloatCurve curve({ { 0.0f, 0.0f, -50.0f, -50.0f }, { 1.0f, 1.0f, -50.0f, -50.0f } });
		ParticleTableBuilder builder([](std::string_view, bool, std::string*) { return std::optional<uint32_t>(); });
		ParticleGPU::GPUValue baked;
		REQUIRE(builder.BakeValue(ParticleValue::FromCurve(curve), 1.0f, baked, nullptr));
		const std::vector<float>& samples = builder.GetCurveRows();
		REQUIRE(samples.size() == ParticleGPU::c_CurveSamples);
		for (const float sample : samples)
		{
			CHECK(std::isfinite(sample));
			CHECK(sample >= 0.0f);
		}
		// A scale beyond the floats saturates instead of baking infinities.
		REQUIRE(builder.BakeValue(ParticleValue::FromCurve(FloatCurve({ { 0.0f, 1.0f }, { 1.0f, 2.0f } })), std::numeric_limits<float>::max(), baked, nullptr));
		for (size_t index = ParticleGPU::c_CurveSamples; index < builder.GetCurveRows().size(); index++)
			CHECK(std::isfinite(builder.GetCurveRows()[index]));
	}
}

TEST_SUITE("VFX.Contract")
{
	TEST_CASE("The pool fixture writes live particles in the GPU layout, slot after slot")
	{
		ParticlePoolFixture pool(ParticleGPU::c_PoolAlignment, glm::vec3(5.0f, 0.0f, 0.0f));
		CHECK(pool.Particles.size() == ParticleGPU::c_PoolAlignment);
		CHECK(pool.Emitters[0].Capacity == ParticleGPU::c_PoolAlignment);
		CHECK(pool.Instances[0].Origin == glm::vec3(5.0f, 0.0f, 0.0f));
		CHECK(pool.Parameters.size() == ParticleGPU::c_MaxParameters);
		CHECK(pool.AddParticle(glm::vec3(1.0f), 0.5f, glm::vec4(0.25f, 0.5f, 0.75f, 1.0f), glm::vec3(0.0f, 2.0f, 0.0f), 0.1f, 2.0f, 1.0f) == 0);
		CHECK(pool.AddParticle(glm::vec3(2.0f), 1.0f, glm::vec4(1.0f)) == 1);
		const ParticleGPU::GPUParticle& particle = pool.Particles[0];
		CHECK(particle.Position == glm::vec3(1.0f));
		CHECK(particle.PreviousPosition == glm::vec3(1.0f));
		CHECK(particle.Velocity == glm::vec3(0.0f, 2.0f, 0.0f));
		CHECK(particle.Age == 0.1f);
		CHECK(particle.Lifetime == 2.0f);
		CHECK(glm::unpackHalf2x16(particle.Size) == glm::vec2(0.5f));
		CHECK(glm::unpackHalf2x16(particle.Rotation).x == 1.0f);
		CHECK(glm::unpackHalf2x16(particle.ColorRG) == glm::vec2(0.25f, 0.5f));
		CHECK(glm::unpackHalf2x16(particle.ColorBA) == glm::vec2(0.75f, 1.0f));
		CHECK(pool.Particles[1].SpawnIndex == 1);
	}
}

TEST_SUITE("VFX.Modules")
{
	TEST_CASE("Every module bakes at its defaults, clamps out-of-range fields to their bounds and refuses a zero plane normal")
	{
		const ParticleModuleRegistry& registry = ParticleModuleRegistry::GetProcessRegistry();
		for (const ParticleModuleDescriptor* descriptor : registry.GetAll())
		{
			CAPTURE(descriptor->Type);
			if (descriptor->Section || descriptor->Type == "SubEmitters")
				continue;
			nlohmann::json content = MakeSimpleContent(10.0f, 1.0f);
			nlohmann::json& modules = content["Emitters"][0]["Modules"];
			if (descriptor->Type != "Spawn" && descriptor->Type != "Initial")
				modules.push_back({ { "Type", descriptor->Type } });
			const Ref<ParticleSystemAsset> asset = CreateEffect(content);
			const ParticleModuleData* module = asset->GetData().Emitters[0].FindModule(descriptor->Type);
			REQUIRE(module);
			if (descriptor->Type != "Spawn" && descriptor->Type != "Initial")
				CHECK(*module == *registry.MakeDefault(descriptor->Type));
			if (descriptor->GPUFlag != 0)
				CHECK((asset->GetEmitterParams()[0].ModuleFlags & descriptor->GPUFlag) != 0);

			// Every number beyond its field's range reads back at the bound.
			nlohmann::json far = { { "Type", descriptor->Type } };
			for (const ParticleFieldDescriptor& field : descriptor->Fields)
			{
				if (!(field.Max > field.Min))
					continue;
				switch (field.Type)
				{
					case ParticleFieldType::Float:
					case ParticleFieldType::Int:
					case ParticleFieldType::Value: far[field.Name] = 1.0e12; break;
					case ParticleFieldType::Vector2: far[field.Name] = { 1.0e12, 1.0e12 }; break;
					case ParticleFieldType::Vector3: far[field.Name] = { 1.0e12, 1.0e12, 1.0e12 }; break;
					default: break;
				}
			}
			content = MakeSimpleContent(10.0f, 1.0f);
			nlohmann::json farModules = nlohmann::json::array({ far });
			for (const nlohmann::json& existing : content["Emitters"][0]["Modules"])
			{
				if (existing["Type"] != descriptor->Type)
					farModules.push_back(existing);
			}
			content["Emitters"][0]["Modules"] = farModules;
			const Ref<ParticleSystemAsset> clamped = CreateEffect(content);
			const ParticleModuleData* read = clamped->GetData().Emitters[0].FindModule(descriptor->Type);
			REQUIRE(read);
			for (size_t index = 0; index < descriptor->Fields.size(); index++)
			{
				const ParticleFieldDescriptor& field = descriptor->Fields[index];
				CAPTURE(field.Name);
				if (!(field.Max > field.Min))
					continue;
				if (field.Type == ParticleFieldType::Float)
					CHECK(std::get<float>(read->Fields[index]) == field.Max);
				else if (field.Type == ParticleFieldType::Int)
					CHECK(static_cast<double>(std::get<int64_t>(read->Fields[index])) == doctest::Approx(field.Max));
				else if (field.Type == ParticleFieldType::Value)
					CHECK(std::get<ParticleValue>(read->Fields[index]).Min == field.Max);
				else if (field.Type == ParticleFieldType::Vector3)
					CHECK(std::get<glm::vec3>(read->Fields[index]) == glm::vec3(field.Max));
			}
		}

		nlohmann::json content = MakeSimpleContent(10.0f, 1.0f);
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Collision" }, { "Planes", { { { "Normal", { 0, 0, 0 } } } } } });
		std::string error;
		CHECK_FALSE(ParticleSystemAsset::FromJson(MakeDocument(content), ParticleModuleRegistry::GetProcessRegistry(), &error));
		CHECK(error.find("normal is zero") != std::string::npos);
	}
}

TEST_SUITE("VFX.Asset")
{
	TEST_CASE("Data built in code is checked field by field and read as a document is")
	{
		std::string error;
		// A field of another type than its module's descriptor says.
		ParticleSystemData data = EveryModuleData();
		FindModule(data, 0, "Shape").Fields[FieldIndex("Shape", "Radius")] = std::string("wide");
		CHECK_FALSE(ParticleSystemAsset::Create(data, ParticleModuleRegistry::GetProcessRegistry(), &error));
		CHECK(error.find("Radius") != std::string::npos);
		CHECK(error.find("Flames") != std::string::npos);

		// A list item without all its fields.
		data = EveryModuleData();
		std::get<std::vector<ParticleListItem>>(FindModule(data, 0, "Spawn").Fields[FieldIndex("Spawn", "Bursts")])[0].Fields.pop_back();
		CHECK_FALSE(ParticleSystemAsset::Create(data, ParticleModuleRegistry::GetProcessRegistry(), &error));
		CHECK(error.find("Bursts") != std::string::npos);

		// A section's field count.
		data = EveryModuleData();
		data.Emitters[1].Simulation.Fields.pop_back();
		CHECK_FALSE(ParticleSystemAsset::Create(data, ParticleModuleRegistry::GetProcessRegistry(), &error));
		CHECK(error.find("Embers") != std::string::npos);

		// What is not finite is refused, as a document's reader refuses it.
		data = EveryModuleData();
		FindModule(data, 0, "Shape").Fields[FieldIndex("Shape", "Radius")] = std::numeric_limits<float>::quiet_NaN();
		CHECK_FALSE(ParticleSystemAsset::Create(data, ParticleModuleRegistry::GetProcessRegistry(), &error));

		// Out of range is clamped: a duration and an interval of 0 take their fields' minimums.
		data = EveryModuleData();
		data.Emitters[0].Simulation.Fields[FieldIndex("Simulation", "Duration")] = 0.0f;
		std::get<std::vector<ParticleListItem>>(FindModule(data, 0, "Spawn").Fields[FieldIndex("Spawn", "Bursts")])[0].Fields[3] = 0.0f;
		const Ref<ParticleSystemAsset> clamped = ParticleSystemAsset::Create(data, ParticleModuleRegistry::GetProcessRegistry(), &error);
		INFO("Error: ", error);
		REQUIRE(clamped);
		CHECK(clamped->GetEmitterSpawns()[0].Duration == doctest::Approx(0.05f));
		CHECK(clamped->GetEmitterSpawns()[0].Bursts[0].Interval == doctest::Approx(0.01f));
		// And what is valid creates the asset the document makes.
		const Ref<ParticleSystemAsset> same = ParticleSystemAsset::Create(EveryModuleData());
		REQUIRE(same);
		CHECK(same->GetData() == EveryModuleData());
	}

	TEST_CASE("Errors name the emitter by its name, and derived capacities take parameters at their defaults")
	{
		nlohmann::json content = MakeSimpleContent(10.0f, 1.0f);
		content["Emitters"][0]["Name"] = "Sparks";
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Shape" }, { "Shape", "Torus" } });
		std::string error;
		CHECK_FALSE(ParticleSystemAsset::FromJson(MakeDocument(content), ParticleModuleRegistry::GetProcessRegistry(), &error));
		CHECK(error.find("Emitters[0] (\"Sparks\")") != std::string::npos);

		// 40 a second at a parameter's default of 4 for a second: 160 alive, 192 slots (no parameter: 64).
		content = MakeSimpleContent(0.0f, 1.0f);
		content["Parameters"] = nlohmann::json::array({ { { "Name", "Intensity" }, { "Type", "Float" }, { "Default", 4 } } });
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Spawn" }, { "Rate", { { "Constant", 40 }, { "Parameter", "Intensity" } } },
			{ "Bursts", { { { "Count", { { "Constant", 10 }, { "Parameter", "Intensity" } } } } } } });
		CHECK(CreateEffect(content)->GetEmitterSpawns()[0].DerivedCapacity == 256); // 160 + a burst of 40
		content["Parameters"][0]["Default"] = 0;
		CHECK(CreateEffect(content)->GetEmitterSpawns()[0].DerivedCapacity == 64);
	}
}

TEST_SUITE("VFX.World")
{
	TEST_CASE("The ring keeps a long update's steps, and tells steps that left it from idle ones")
	{
		ParticleWorld world;
		world.SetRecordedSteps(17); // 16 steps of 1/120 s in one update, and one more
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(60.0f, 1.0f));
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
		uint64_t step = 0;
		for (int index = 0; index < 16; index++)
			StepCount(world, asset, step);
		for (uint64_t index = 1; index <= 16; index++)
			CHECK(world.FindStep(index));
		CHECK(world.GetEvictedThrough() == 0);

		world.SetRecordedSteps(4);
		CHECK(world.FindStep(12) == nullptr);
		for (uint64_t index = 13; index <= 16; index++)
			CHECK(world.FindStep(index));
		CHECK(world.GetEvictedThrough() == 12);
		StepCount(world, asset, step);
		CHECK(world.GetEvictedThrough() == 13);

		// The step it goes in records its cleared ranges; idle steps after it record nothing and evict nothing.
		CHECK(world.Destroy(instance));
		StepCount(world, asset, step);
		CHECK(world.FindStep(step));
		const uint64_t evicted = world.GetEvictedThrough();
		for (int index = 0; index < 8; index++)
			StepCount(world, asset, step);
		CHECK(world.GetEvictedThrough() == evicted);
		CHECK(world.FindStep(step) == nullptr);
		CHECK(step > evicted);
	}

	TEST_CASE("Instances whose asset failed or does not fit never wait forever: one-shots go, entities' instances stop")
	{
		ParticleInstanceSettings oneShot = Settings();
		oneShot.Entity = UUID::Null();
		ParticleWorld world;
		const EffectInstanceID failed = world.Create(oneShot, ParticlePose(), true);
		const EffectInstanceID owned = world.Create(Settings(), ParticlePose(), true);
		CHECK(world.GetPendingCount() == 2);
		world.Step(1, c_Step, ResolveFailed());
		CHECK_FALSE(world.Exists(failed));
		REQUIRE(world.Exists(owned));
		CHECK_FALSE(world.IsPlaying(owned));
		CHECK(world.GetPendingCount() == 0);
		std::string error;
		CHECK_FALSE(world.Emit(owned, 3, 0, &error));
		CHECK(error.find("failed") != std::string::npos);
		// Once the asset loads (fixed, reloaded), the instance plays it.
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(60.0f, 1.0f));
		uint64_t step = 1;
		CHECK(StepCount(world, asset, step) == 1);
		CHECK(world.IsLoaded(owned));
		CHECK(world.IsPlaying(owned));

		// 128 slots in a budget of 64: the one-shot goes, the entity's instance is stopped, each refused once.
		ParticleWorldSettings small;
		small.MaxParticles = 64;
		ParticleWorld budget(small);
		const Ref<ParticleSystemAsset> large = CreateEffect(MakeSimpleContent(100.0f, 1.0f));
		const EffectInstanceID refused = budget.Create(oneShot, ParticlePose(), true);
		const EffectInstanceID stopped = budget.Create(Settings(), ParticlePose(), true);
		budget.Step(1, c_Step, ResolveOnly(c_Effect, large));
		CHECK_FALSE(budget.Exists(refused));
		CHECK(budget.GetState(stopped) == ParticleInstanceState::Stopped);
		for (uint64_t index = 2; index < 10; index++)
			budget.Step(index, c_Step, ResolveOnly(c_Effect, large));
		CHECK(budget.GetRefusedCount() == 2);
		CHECK(budget.GetInstanceCount() == 1);
	}

	TEST_CASE("Emit spawns from stopped and finished effects, never from paused, held or disabled ones")
	{
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeEveryModuleContent());
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), false);
		uint64_t step = 0;
		StepCount(world, asset, step);
		REQUIRE(world.IsLoaded(instance));
		CHECK_FALSE(world.IsPlaying(instance));
		CHECK(world.Emit(instance, 5, 0));
		CHECK(StepCount(world, asset, step) == 5);
		CHECK(world.IsAlive(instance));

		std::string error;
		CHECK_FALSE(world.Emit(instance, 5, 3, &error)); // Dust is disabled
		CHECK(error.find("Dust") != std::string::npos);
		CHECK(world.Pause(instance));
		CHECK_FALSE(world.Emit(instance, 5, 0, &error));
		CHECK(world.Play(instance));
		CHECK(world.SetHeld(instance, true));
		CHECK_FALSE(world.Emit(instance, 5, 0, &error));
		CHECK(world.SetHeld(instance, false));

		CHECK_FALSE(world.Emit(instance, 5, 1, &error)); // Embers spawn only from Flames' deaths
		CHECK(error.find("Embers") != std::string::npos);

		// What one step emits is capped at the emitter's capacity, however often it is asked.
		CHECK(world.Stop(instance, true));
		const uint64_t before = world.GetSpawnCount(instance, 0);
		for (int index = 0; index < 100; index++)
			CHECK(world.Emit(instance, 4000000000u, 0));
		CHECK(StepCount(world, asset, step) == asset->GetEmitterSpawns()[0].Capacity);
		CHECK(world.GetSpawnCount(instance, 0) - before == asset->GetEmitterSpawns()[0].Capacity);
	}

	TEST_CASE("A held instance keeps its time and particles still in every state, and Pause, Play and Stop still apply")
	{
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(60.0f, 1.0f));
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
		uint64_t step = 0;
		for (int index = 0; index < 10; index++)
			StepCount(world, asset, step);
		const double time = world.GetTime(instance);
		CHECK(world.SetHeld(instance, true));
		CHECK(world.IsHeld(instance));
		for (int index = 0; index < 10; index++)
			CHECK(StepCount(world, asset, step) == 0);
		CHECK(world.GetTime(instance) == time);
		REQUIRE(world.FindStep(step)->Instances.size() == 1);
		CHECK((world.FindStep(step)->Instances[0].Flags & ParticleGPU::c_InstancePaused) != 0);
		CHECK(world.FindStep(step)->Instances[0].StepSeconds == 0.0f);

		// Paused underneath: released, it stays paused.
		CHECK(world.Pause(instance));
		CHECK(world.SetHeld(instance, false));
		CHECK(world.GetState(instance) == ParticleInstanceState::Paused);
		CHECK(StepCount(world, asset, step) == 0);
		CHECK(world.Play(instance));
		StepCount(world, asset, step);
		CHECK(world.GetTime(instance) == doctest::Approx(time + c_Step));

		// A stopped instance with particles alive holds them too.
		CHECK(world.Stop(instance, false));
		CHECK(world.SetHeld(instance, true));
		for (int index = 0; index < 120; index++)
			StepCount(world, asset, step);
		CHECK(world.IsAlive(instance));
		CHECK(world.SetHeld(instance, false));
	}

	TEST_CASE("Extreme speeds, steps and burst rates stay bounded: a step records at most the capacity per source")
	{
		nlohmann::json content = MakeSimpleContent(0.0f, 0.5f);
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Spawn" }, { "Rate", 1.0e6 },
			{ "Bursts", { { { "Time", 0 }, { "Count", 100 }, { "Cycles", 0 }, { "Interval", 0.01 } } } } });
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		// The rate and each burst keep at most the newest Capacity spawns of a step (the ring keeps no more).
		const uint32_t capacity = 2 * asset->GetEmitterSpawns()[0].Capacity;
		ParticleWorld world;
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
		CHECK(world.SetSpeed(instance, 1.0e30f));
		uint64_t step = 0;
		CHECK(StepCount(world, asset, step) <= capacity);
		CHECK(world.FindStep(step)->Instances[0].StepSeconds == doctest::Approx(ParticleWorld::c_MaxSpeed * c_Step));
		CHECK_FALSE(world.SetSpeed(instance, std::numeric_limits<float>::quiet_NaN()));
		StepCount(world, asset, step);
		CHECK(std::isfinite(world.GetTime(instance)));

		// A step of a million seconds considers only the bursts that can still be alive.
		CHECK(world.SetSpeed(instance, 1.0f));
		world.Step(++step, 1.0e6f, ResolveOnly(c_Effect, asset));
		CHECK(CountSpawns(*world.FindStep(step), 0) <= capacity);
		for (const ParticleGPU::GPUSpawnRecord& spawn : world.FindStep(step)->Spawns)
			CHECK(spawn.FirstRingSlot < asset->GetEmitterSpawns()[0].Capacity);
	}

	TEST_CASE("Parameters refuse what is not finite, and the latest value of a name waits for the asset")
	{
		nlohmann::json content = MakeSimpleContent(0.0f, 1.0f);
		content["Parameters"] = nlohmann::json::array({ { { "Name", "Intensity" }, { "Type", "Float" }, { "Default", 1 } } });
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		ParticleWorld world;
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
		std::string error;
		CHECK_FALSE(world.SetParameter(instance, "Intensity", glm::vec4(std::numeric_limits<float>::infinity()), &error));
		CHECK_FALSE(error.empty());
		for (int index = 0; index < 1000; index++)
			CHECK(world.SetParameter(instance, "Intensity", glm::vec4(static_cast<float>(index))));
		uint64_t step = 0;
		StepCount(world, asset, step);
		CHECK(world.FindStep(step)->Parameters[0].x == 999.0f);
	}

	TEST_CASE("Seeds come from the setting, else the entity, and an edit applies at once")
	{
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(60.0f, 1.0f));
		ParticleWorld world;
		const EffectInstanceID first = world.Create(Settings(0x1001), ParticlePose(), true);
		const EffectInstanceID second = world.Create(Settings(0x1002), ParticlePose(), true);
		const EffectInstanceID twin = world.Create(Settings(0x1001), ParticlePose(), true);
		uint64_t step = 0;
		StepCount(world, asset, step);
		const std::vector<ParticleGPU::GPUInstance>& instances = world.FindStep(step)->Instances;
		REQUIRE(instances.size() == 3);
		CHECK(instances[0].Seed != instances[1].Seed);
		CHECK(instances[0].Seed == instances[2].Seed);
		CHECK(world.GetEmitters()[0].Seed != world.GetEmitters()[1].Seed);
		CHECK(world.GetEmitters()[0].Seed == world.GetEmitters()[2].Seed);

		const uint64_t version = world.GetTablesVersion();
		const uint64_t rows = world.GetRowsVersion();
		ParticleInstanceSettings seeded = Settings(0x1001);
		seeded.Seed = 7;
		CHECK(world.SetSettings(twin, seeded));
		CHECK(world.GetTablesVersion() > version);
		// A seed is an emitter entry, not a row: the rows stay as they were uploaded.
		CHECK(world.GetRowsVersion() == rows);
		CHECK(world.GetEmitters()[2].Seed != world.GetEmitters()[0].Seed);
		StepCount(world, asset, step);
		CHECK(world.FindStep(step)->Instances[2].Seed != world.FindStep(step)->Instances[0].Seed);
		(void)first;
		(void)second;
	}

	TEST_CASE("Settings reach the GPU instance: size, tint, brightness, local space and velocity; another effect restarts it")
	{
		nlohmann::json content = MakeSimpleContent(60.0f, 1.0f);
		content["Emitters"][0]["Simulation"]["Space"] = "Local";
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		ParticleWorld world;
		ParticleInstanceSettings settings = Settings();
		settings.SizeScale = 2.0f;
		settings.Tint = glm::vec4(0.5f, 0.25f, 1.0f, 0.75f);
		settings.Brightness = 3.0f;
		const EffectInstanceID instance = world.Create(settings, ParticlePose(), true);
		uint64_t step = 0;
		StepCount(world, asset, step);
		ParticlePose pose;
		pose.Position = glm::vec3(1.0f, 0.0f, 0.0f);
		CHECK(world.SetPose(instance, pose));
		StepCount(world, asset, step);
		const ParticleGPU::GPUInstance& gpu = world.FindStep(step)->Instances[0];
		CHECK(gpu.SizeScale == 2.0f);
		CHECK(gpu.Tint == settings.Tint);
		CHECK(gpu.Brightness == 3.0f);
		CHECK((gpu.Flags & ParticleGPU::c_InstanceLocalSpace) != 0);
		CHECK(gpu.Velocity.x == doctest::Approx(60.0f));

		// Twice the speed and half the spawns: the rate follows both.
		settings.SimulationSpeed = 2.0f;
		settings.SpawnScale = 0.5f;
		CHECK(world.SetSettings(instance, settings));
		uint32_t spawned = 0;
		for (int index = 0; index < 60; index++)
			spawned += StepCount(world, asset, step);
		CHECK(spawned == 60);

		const AssetHandle other = UUID(0xEFFEC7000003ull);
		settings.Effect = other;
		CHECK(world.SetSettings(instance, settings));
		CHECK_FALSE(world.IsLoaded(instance));
		world.Step(++step, c_Step, ResolveOnly(other, asset));
		CHECK(world.IsLoaded(instance));
		CHECK(world.GetTime(instance) == doctest::Approx(2.0f * c_Step));
		CHECK_FALSE(world.FindStep(step)->ClearedRanges.empty());
	}

	TEST_CASE("SpawnScale above 1 grows the instance's ranges by powers of two")
	{
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(40.0f, 1.0f));
		REQUIRE(asset->GetEmitterSpawns()[0].Capacity == 64);
		ParticleWorld world;
		ParticleInstanceSettings settings = Settings();
		settings.SpawnScale = 3.0f;
		const EffectInstanceID instance = world.Create(settings, ParticlePose(), true);
		uint64_t step = 0;
		StepCount(world, asset, step);
		CHECK(world.GetAllocatedParticles() == 256);
		CHECK(world.GetEmitters()[0].Capacity == 256);
		// Growing keeps the instance's time; shrinking keeps the room.
		const double time = world.GetTime(instance);
		settings.SpawnScale = 6.0f;
		CHECK(world.SetSettings(instance, settings));
		StepCount(world, asset, step);
		CHECK(world.GetAllocatedParticles() == 512);
		CHECK(world.GetTime(instance) == doctest::Approx(time + c_Step));
		settings.SpawnScale = 1.0f;
		CHECK(world.SetSettings(instance, settings));
		StepCount(world, asset, step);
		CHECK(world.GetAllocatedParticles() == 512);
	}

	TEST_CASE("Finished instances leave the step's records and are reported ended once")
	{
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(60.0f, 0.1f, false, 0.1f));
		ParticleWorld world;
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
		const EffectInstanceID looping = world.Create(Settings(0x9999), ParticlePose(), false);
		uint64_t step = 0;
		uint32_t ended = 0;
		for (int index = 0; index < 40; index++)
		{
			StepCount(world, asset, step);
			for (const EffectInstanceID id : world.GetEndedInstances())
			{
				CHECK(id == instance);
				ended++;
			}
		}
		CHECK(ended == 1);
		CHECK(world.Exists(instance));
		CHECK(world.FindStep(step)->Instances.empty());
		(void)looping;
	}
}

TEST_SUITE("VFX.System")
{
	namespace
	{

		struct EffectScene
		{
			Ref<FakeAssetManager> Manager = CreateRef<FakeAssetManager>();
			ActiveAssetManagerScope Active { Manager };

			explicit EffectScene(const nlohmann::json& content)
			{
				Manager->AddStored(static_cast<uint64_t>(c_Effect), AssetType::ParticleSystem, ToBytes(MakeDocument(content)), "Effects/Test.stparticles");
				REQUIRE(Manager->LoadAssetSync(c_Effect));
			}
		};

	}

	TEST_CASE("Pause holds across updates, deactivation holds, and reactivation replays a finished PlayOnStart effect")
	{
		EffectScene assets(MakeSimpleContent(60.0f, 0.25f, false, 0.25f));
		Scene scene;
		Entity puff = scene.CreateEntity("Puff");
		puff.AddComponent<ParticleSystemComponent>().Effect = c_Effect;
		scene.OnRuntimeStart(SceneRuntimeMode::Simulate);
		EffectsSystem* system = scene.GetSystem<EffectsSystem>();
		REQUIRE(system);
		ParticleWorld& world = system->GetWorld();
		const EffectInstanceID instance = system->FindInstance(puff);
		scene.OnUpdateRuntime(scene.GetFixedTimestep());
		REQUIRE(world.Pause(instance));
		const double paused = world.GetTime(instance);
		for (int frame = 0; frame < 5; frame++)
			scene.OnUpdateRuntime(scene.GetFixedTimestep());
		CHECK(world.GetState(instance) == ParticleInstanceState::Paused);
		CHECK(world.GetTime(instance) == paused);
		CHECK(world.Play(instance));

		// Inactive: held still.
		puff.SetActive(false);
		scene.OnUpdateRuntime(scene.GetFixedTimestep());
		const double held = world.GetTime(instance);
		for (int frame = 0; frame < 5; frame++)
			scene.OnUpdateRuntime(scene.GetFixedTimestep());
		CHECK(world.IsHeld(instance));
		CHECK(world.GetTime(instance) == held);
		puff.SetActive(true);
		for (int frame = 0; frame < 60 && world.IsAlive(instance); frame++)
			scene.OnUpdateRuntime(scene.GetFixedTimestep());
		CHECK_FALSE(world.IsAlive(instance));

		// Finished, deactivated and activated again (a pooled one-shot): it plays from the start.
		puff.SetActive(false);
		scene.OnUpdateRuntime(scene.GetFixedTimestep());
		puff.SetActive(true);
		scene.OnUpdateRuntime(scene.GetFixedTimestep());
		CHECK(world.IsPlaying(instance));
		CHECK(world.GetTime(instance) <= 2.0 * scene.GetFixedTimestep());
		scene.OnRuntimeStop();
	}

	TEST_CASE("Every step of a long update is recorded, and scenes without effects make no world")
	{
		EffectScene assets(MakeSimpleContent(60.0f, 1.0f));
		Scene scene;
		scene.GetSettings().FixedTimestep = 1.0f / 120.0f;
		scene.GetSettings().MaxFixedStepsPerFrame = 16;
		for (int index = 0; index < 3; index++)
			scene.CreateEntity("Effect").AddComponent<ParticleSystemComponent>().Effect = c_Effect;
		scene.OnRuntimeStart(SceneRuntimeMode::Simulate);
		ParticleWorld& world = scene.GetSystem<EffectsSystem>()->GetWorld();
		scene.OnUpdateRuntime(scene.GetFixedTimestep());
		const uint64_t before = scene.GetFixedStepCount();
		scene.OnUpdateRuntime(16.0f * scene.GetFixedTimestep());
		const uint64_t after = scene.GetFixedStepCount();
		CHECK(after - before == 16);
		for (uint64_t step = before + 1; step <= after; step++)
			CHECK(world.FindStep(step));
		CHECK(world.GetAllocatedParticles() == 3 * CreateEffect(MakeSimpleContent(60.0f, 1.0f))->GetTotalCapacity());
		scene.OnRuntimeStop();

		Scene empty;
		empty.CreateEntity("Nothing");
		empty.OnRuntimeStart(SceneRuntimeMode::Simulate);
		for (int frame = 0; frame < 10; frame++)
			empty.OnUpdateRuntime(empty.GetFixedTimestep());
		CHECK(ParticleWorld::Find(empty) == nullptr);
		empty.OnRuntimeStop();
	}

	TEST_CASE("A running effect's Light module reaches the renderer through the transient light registry, and goes when play stops")
	{
		nlohmann::json light = { { "Type", "Light" }, { "Intensity", 300.0f }, { "Offset", { 0.0f, 1.0f, 0.0f } }, { "Flicker", 0.0f },
			{ "FadeIn", 0.0f } };
		EffectScene assets(MakeSimpleContent(10.0f, 1.0f, true, 2.0f, nlohmann::json::array({ light })));
		Scene scene;
		Entity fire = scene.CreateEntity("Fire");
		fire.GetComponent<TransformComponent>().Translation = glm::vec3(2.0f, 0.0f, 0.0f);
		fire.AddComponent<ParticleSystemComponent>().Effect = c_Effect;
		std::vector<TransientLight> lights;
		CHECK(TransientLightRegistry::Gather(scene, lights) == 0);
		CHECK(lights.empty()); // Not running: no world
		scene.OnRuntimeStart(SceneRuntimeMode::Simulate);
		scene.OnUpdateRuntime(scene.GetFixedTimestep());
		scene.OnUpdateRuntime(scene.GetFixedTimestep());
		CHECK(TransientLightRegistry::Gather(scene, lights) == 0);
		REQUIRE(lights.size() == 1);
		CHECK(lights[0].Position == glm::vec3(2.0f, 1.0f, 0.0f));
		CHECK(lights[0].Intensity == doctest::Approx(300.0f));
		CHECK(lights[0].Key != 0);
		// An inactive entity's effect is held: its light is off.
		fire.SetActive(false);
		scene.OnUpdateRuntime(scene.GetFixedTimestep());
		TransientLightRegistry::Gather(scene, lights);
		CHECK(lights.empty());
		fire.SetActive(true);
		scene.OnUpdateRuntime(scene.GetFixedTimestep());
		TransientLightRegistry::Gather(scene, lights);
		CHECK(lights.size() == 1);
		scene.OnRuntimeStop();
		TransientLightRegistry::Gather(scene, lights);
		CHECK(lights.empty());
	}

	TEST_CASE("The records of a step are the same whether the scene ran its steps in one update or one per update")
	{
		EffectScene assets(MakeEveryModuleContent());
		auto run = [](uint32_t stepsPerUpdate)
		{
			Scene scene;
			scene.GetSettings().MaxFixedStepsPerFrame = 8;
			Entity parent = scene.CreateEntityWithUUID(UUID(0xA11CE), "Carrier");
			Entity effect = scene.CreateEntityWithUUID(UUID(0xB0B), "Effect");
			effect.AddComponent<ParticleSystemComponent>().Effect = c_Effect;
			scene.SetParent(effect, parent);
			effect.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 1.0f, 0.0f);
			effect.MarkModified<TransformComponent>();
			scene.OnRuntimeStart(SceneRuntimeMode::Simulate);
			const float step = scene.GetFixedTimestep();
			std::vector<ParticleStepRecord> records;
			// Eight steps; the carrier moves before the first (a path for rate over distance) and before the fifth.
			for (uint32_t done = 0; done < 8; done += stepsPerUpdate)
			{
				if (done == 0 || done == 4)
				{
					parent.GetComponent<TransformComponent>().Translation += glm::vec3(0.5f, 0.0f, 0.25f);
					parent.MarkModified<TransformComponent>();
				}
				scene.OnUpdateRuntime(step * static_cast<float>(stepsPerUpdate));
				const ParticleWorld& world = scene.GetSystem<EffectsSystem>()->GetWorld();
				for (uint64_t index = scene.GetFixedStepCount() - stepsPerUpdate + 1; index <= scene.GetFixedStepCount(); index++)
				{
					REQUIRE(world.FindStep(index));
					records.push_back(*world.FindStep(index));
				}
			}
			scene.OnRuntimeStop();
			return records;
		};
		const std::vector<ParticleStepRecord> grouped = run(4);
		const std::vector<ParticleStepRecord> spread = run(1);
		REQUIRE(grouped.size() == 8);
		REQUIRE(spread.size() == 8);
		for (size_t index = 0; index < 8; index++)
		{
			CAPTURE(index);
			CHECK(grouped[index].Step == spread[index].Step);
			REQUIRE(grouped[index].Spawns.size() == spread[index].Spawns.size());
			CHECK(std::memcmp(grouped[index].Spawns.data(), spread[index].Spawns.data(), grouped[index].Spawns.size() * sizeof(ParticleGPU::GPUSpawnRecord)) == 0);
			REQUIRE(grouped[index].Instances.size() == spread[index].Instances.size());
			REQUIRE_FALSE(grouped[index].Instances.empty());
			CHECK(std::memcmp(grouped[index].Instances.data(), spread[index].Instances.data(), grouped[index].Instances.size() * sizeof(ParticleGPU::GPUInstance)) == 0);
			CHECK(grouped[index].Parameters == spread[index].Parameters);
		}
	}

	TEST_CASE("An entity that jumps faster than the scene blends teleported: its effect spawns nothing along the jump")
	{
		nlohmann::json content = MakeSimpleContent(0.0f, 1.0f);
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Spawn" }, { "Rate", 0 }, { "RateOverDistance", 10 } });
		EffectScene assets(content);
		Scene scene;
		Entity trail = scene.CreateEntity("Trail");
		trail.AddComponent<ParticleSystemComponent>().Effect = c_Effect;
		scene.OnRuntimeStart(SceneRuntimeMode::Simulate);
		const ParticleWorld& world = scene.GetSystem<EffectsSystem>()->GetWorld();
		const EffectInstanceID instance = scene.GetSystem<EffectsSystem>()->FindInstance(trail);
		scene.OnUpdateRuntime(scene.GetFixedTimestep());
		auto move = [&](float distance)
		{
			trail.GetComponent<TransformComponent>().Translation.x += distance;
			trail.MarkModified<TransformComponent>();
			const uint64_t before = world.GetSpawnCount(instance, 0);
			scene.OnUpdateRuntime(scene.GetFixedTimestep());
			return world.GetSpawnCount(instance, 0) - before;
		};
		// 1 m in a step (60 m/s) is a path: 10 spawns along it. 100 m in a step (6,000 m/s) is a jump.
		CHECK(move(1.0f) == 10);
		CHECK(move(100.0f) == 0);
		CHECK(move(1.0f) == 10);
		scene.OnRuntimeStop();
	}

	TEST_CASE("The loader keeps an effect's warnings on the asset, naming what it did not know")
	{
		nlohmann::json content = MakeSimpleContent(10.0f, 1.0f);
		content["Emitters"][0]["Smokiness"] = 3;
		EffectScene assets(content);
		const Ref<Asset> loaded = assets.Manager->LoadAssetSync(c_Effect);
		REQUIRE(loaded);
		const std::vector<std::string>& warnings = std::static_pointer_cast<ParticleSystemAsset>(loaded)->GetWarnings();
		REQUIRE(warnings.size() == 1);
		CHECK(warnings[0].find("Smokiness") != std::string::npos);
	}

	TEST_CASE("The ParticleSystem component is edited like any other, now that effects draw")
	{
		const ComponentInfo* info = ComponentRegistry::Find("ParticleSystem");
		REQUIRE(info);
		CHECK_FALSE(HasFlag(info->Flags, ComponentFlags::Hidden));
		CHECK_FALSE(HasFlag(info->Flags, ComponentFlags::NoSerialize));
		CHECK_FALSE(info->Description.empty());
		// The Inspector's Add Component lists it under Effects, found by "particle".
		CHECK(info->IsAddable());
		CHECK(info->Category == "Effects");
		CHECK(info->DisplayName.find("Particle") != std::string::npos);
	}

#if ST_WITH_PHYSICS
	// The colliders the effects gather here are the physics module's (its ICollisionShapes).
	TEST_CASE("A playing scene's effects collide with its colliders and fall with its gravity")
	{
		nlohmann::json modules = nlohmann::json::array();
		modules.push_back({ { "Type", "Collision" }, { "Colliders", true }, { "LayerMask", 1 } });
		// Its bounds reach 2 m about it, down to the ground below it.
		nlohmann::json content = MakeSimpleContent(60.0f, 1.0f, true, 1.0f, modules);
		content["Bounds"] = { { "Center", { 0, 0, 0 } }, { "Extents", { 2, 2, 2 } } };
		EffectScene assets(content);

		Scene scene("Sparks");
		scene.GetSettings().Gravity = glm::vec3(0.0f, -4.0f, 0.0f);
		// A static box whose top face is the plane y = 0 (a collider without a body is static, on layer 0).
		Entity ground = scene.CreateEntity("Ground");
		ground.GetTransform().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
		ground.MarkModified<TransformComponent>();
		ground.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(50.0f, 0.5f, 50.0f);
		Entity effect = scene.CreateEntity("Effect");
		effect.GetTransform().Translation = glm::vec3(2.0f, 0.5f, 0.0f);
		effect.MarkModified<TransformComponent>();
		effect.AddComponent<ParticleSystemComponent>().Effect = c_Effect;
		scene.OnRuntimeStart();
		for (int step = 0; step < 3; step++)
			scene.OnUpdateRuntime(scene.GetFixedTimestep());

		EffectsSystem* system = scene.GetSystem<EffectsSystem>();
		REQUIRE(system);
		const ParticleStepRecord* record = system->GetWorld().FindStep(scene.GetFixedStepCount());
		REQUIRE(record);
		CHECK(record->Gravity == glm::vec3(0.0f, -4.0f, 0.0f));
		REQUIRE(record->Instances.size() == 1);
		REQUIRE(record->InstanceSteps.size() == 1);
		CHECK(record->InstanceSteps[0].FirstPrimitive == 0u);
		CHECK(record->InstanceSteps[0].PrimitiveCount == 1u);
		REQUIRE(record->Primitives.size() == 1);
		// The ground, relative to the effect's origin.
		CHECK(record->Instances[0].Origin == glm::vec3(2.0f, 0.5f, 0.0f));
		CHECK(record->Primitives[0].Kind == static_cast<uint32_t>(ParticleGPU::CollisionPrimitiveKind::Box));
		CHECK(glm::length(record->Primitives[0].Center - (glm::vec3(0.0f, -0.5f, 0.0f) - glm::vec3(2.0f, 0.5f, 0.0f))) < 1.0e-5f);
		CHECK(record->Primitives[0].HalfExtents == glm::vec3(50.0f, 0.5f, 50.0f));
		scene.OnRuntimeStop();
	}
#endif
}
