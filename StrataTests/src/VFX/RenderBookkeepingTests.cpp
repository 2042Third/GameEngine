#include "Strata/VFX/ParticleSceneGPU.h"
#include "Strata/VFX/ParticleSystemAsset.h"
#include "Strata/VFX/ParticleWorld.h"
#include "VFX/ParticleFixtures.h"
#include <doctest/doctest.h>
#include <nlohmann/json.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>
#include <limits>

using namespace Strata;
using namespace Strata::Tests::VFX;

namespace
{

	constexpr float c_Step = 1.0f / 60.0f;
	const AssetHandle c_Effect = UUID(0xEFFEC7000301ull);

	ParticleInstanceSettings Settings()
	{
		ParticleInstanceSettings settings;
		settings.Effect = c_Effect;
		return settings;
	}

	// Spawns of `steps` steps of an instance of a looping effect spawning `rate` a second (and a burst of 10 at its start),
	// its renderers asking for `density` before every step.
	uint32_t CountSpawnsAt(float density, float rate, uint32_t steps)
	{
		nlohmann::json content = MakeSimpleContent(rate, 0.5f, true, 1.0f);
		content["Emitters"][0]["Modules"][0]["Bursts"] = { { { "Time", 0 }, { "Count", 10 }, { "Cycles", 1 } } };
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		ParticleWorld world;
		REQUIRE(world.Create(Settings(), ParticlePose {}, true) != 0);
		uint32_t spawns = 0;
		for (uint32_t step = 1; step <= steps; step++)
		{
			world.RequestDensity(step, density);
			world.Step(step, c_Step, ResolveOnly(c_Effect, asset));
			const ParticleStepRecord* record = world.FindStep(step);
			REQUIRE(record);
			spawns += CountSpawns(*record, 0);
		}
		return spawns;
	}

}

TEST_SUITE("VFX.Render")
{
	TEST_CASE("Effects density thins what rates spawn, keeps bursts, and the densest renderer of a frame wins")
	{
		// A second at 600 a second: 600 spawns at full density, plus the bursts of 10 (the cycle's and the next one's at the
		// 60th step's end), which keep their counts.
		const uint32_t full = CountSpawnsAt(1.0f, 600.0f, 60);
		const uint32_t bursts = full - 600;
		CHECK(bursts == 20);
		CHECK(CountSpawnsAt(0.5f, 600.0f, 60) == 300 + bursts);
		CHECK(CountSpawnsAt(0.25f, 600.0f, 60) == 150 + bursts);
		// What is not a density spawns as at full.
		CHECK(CountSpawnsAt(std::numeric_limits<float>::quiet_NaN(), 600.0f, 60) == full);

		ParticleWorld world;
		CHECK(world.GetDensity() == 1.0f);
		world.RequestDensity(7, 0.25f);
		CHECK(world.GetDensity() == 0.25f);
		world.RequestDensity(7, 0.5f); // A second view of the same frame
		CHECK(world.GetDensity() == 0.5f);
		world.RequestDensity(7, 0.25f);
		CHECK(world.GetDensity() == 0.5f);
		world.RequestDensity(8, 0.25f); // The next frame starts again
		CHECK(world.GetDensity() == 0.25f);
		world.RequestDensity(9, 4.0f);
		CHECK(world.GetDensity() == 1.0f);
	}

	TEST_CASE("Cull bounds follow the instance's pose and take the component's cull distance over the asset's")
	{
		nlohmann::json content = MakeSimpleContent(10.0f, 1.0f);
		content["Bounds"] = { { "Center", { 1.0, 2.0, 0.0 } }, { "Extents", { 1.0, 2.0, 2.0 } } };
		content["CullDistance"] = 80.0;
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		ParticleWorld world;
		ParticlePose pose;
		pose.Position = glm::vec3(10.0f, 0.0f, -5.0f);
		pose.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		pose.Scale = glm::vec3(2.0f, 1.0f, -1.0f);
		const EffectInstanceID instance = world.Create(Settings(), pose, true);
		REQUIRE(instance != 0);
		ParticleCullBounds bounds;
		CHECK_FALSE(world.GetCullBounds(0, bounds)); // Not bound before its first step
		world.Step(1, c_Step, ResolveOnly(c_Effect, asset));
		const ParticleStepRecord* record = world.FindStep(1);
		REQUIRE(record);
		REQUIRE(record->Instances.size() == 1);
		const uint32_t slot = record->Instances[0].Index;
		REQUIRE(world.GetCullBounds(slot, bounds));
		// The center (2, 2, 0) after scaling, turned a quarter around Y: (0, 2, -2), then moved.
		CHECK(bounds.Center.x == doctest::Approx(10.0f));
		CHECK(bounds.Center.y == doctest::Approx(2.0f));
		CHECK(bounds.Center.z == doctest::Approx(-7.0f));
		CHECK(bounds.Radius == doctest::Approx(std::sqrt(4.0f + 4.0f + 4.0f)));
		CHECK(bounds.CullDistance == doctest::Approx(asset->GetData().CullDistance));

		ParticleInstanceSettings settings = Settings();
		settings.CullDistance = 25.0f;
		REQUIRE(world.SetSettings(instance, settings));
		REQUIRE(world.GetCullBounds(slot, bounds));
		CHECK(bounds.CullDistance == 25.0f);
		CHECK_FALSE(world.GetCullBounds(slot + 1, bounds));
		CHECK_FALSE(world.GetCullBounds(1000, bounds));
		REQUIRE(world.Destroy(instance));
		CHECK_FALSE(world.GetCullBounds(slot, bounds));
	}

	TEST_CASE("Each emitter's textures are listed with its parameters for the renderers to request")
	{
		nlohmann::json content = MakeSimpleContent(10.0f, 1.0f);
		content["Emitters"][0]["Renderer"]["Texture"] = "00000000000AB001";
		content["Emitters"][0]["Renderer"]["NormalMap"] = "00000000000AB002";
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		ParticleWorld world;
		REQUIRE(world.Create(Settings(), ParticlePose {}, true) != 0);
		world.Step(1, c_Step, ResolveOnly(c_Effect, asset));
		uint32_t params = 0;
		uint32_t active = 0;
		for (const ParticleGPU::GPUEmitter& emitter : world.GetEmitters())
		{
			if ((emitter.Flags & ParticleGPU::c_EmitterActive) == 0)
				continue;
			params = emitter.Params;
			active++;
		}
		REQUIRE(active == 1);
		REQUIRE(params < world.GetParamTextures().size());
		CHECK(world.GetParamTextures().size() == world.GetParams().size());
		CHECK(world.GetParamTextures()[params].Texture == UUID(0xAB001));
		CHECK(world.GetParamTextures()[params].NormalMap == UUID(0xAB002));
	}
}
