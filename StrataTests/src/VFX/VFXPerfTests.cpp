// The CPU bookkeeping of a scene's effects: 4,096 playing instances that move every step (ParticleWorld::Step with their
// poses), the cost every effect of a scene adds to a fixed step before the GPU simulates it (Perf.VFX, Release and Dist).

#include "Perf/PerfUtils.h"
#include "VFX/ParticleFixtures.h"

#include "Strata/VFX/ParticleWorld.h"

#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;
using namespace Strata::Tests::VFX;

namespace
{

	constexpr uint32_t c_Instances = 4096;
	constexpr uint32_t c_StepsPerBatch = 10;
	constexpr float c_Step = 1.0f / 60.0f;

}

TEST_SUITE("Perf.VFX")
{
	TEST_CASE("The bookkeeping of 4,096 moving effects per fixed step")
	{
		const AssetHandle handle = UUID(0xEFFEC7004096ull);
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(20.0f, 1.0f));
		const ParticleAssetResolver resolve = ResolveOnly(handle, asset);

		ParticleWorld world;
		std::vector<EffectInstanceID> instances;
		instances.reserve(c_Instances);
		for (uint32_t index = 0; index < c_Instances; index++)
		{
			ParticleInstanceSettings settings;
			settings.Effect = handle;
			settings.Entity = UUID(0x10000 + index);
			ParticlePose pose;
			pose.Position = glm::vec3(static_cast<float>(index % 64) * 4.0f, 0.0f, static_cast<float>(index / 64) * 4.0f);
			instances.push_back(world.Create(settings, pose, true));
			REQUIRE(instances.back() != 0);
		}
		uint64_t step = 0;
		world.Step(++step, c_Step, resolve);
		REQUIRE(world.GetPendingCount() == 0);
		REQUIRE(world.GetAllocatedParticles() == c_Instances * asset->GetTotalCapacity());

		// Every instance moves every step (a pose each), as effects on moving entities do.
		auto runSteps = [&]
		{
			for (uint32_t batchStep = 0; batchStep < c_StepsPerBatch; batchStep++)
			{
				step++;
				const float phase = static_cast<float>(step) * 0.05f;
				for (uint32_t index = 0; index < c_Instances; index++)
				{
					ParticlePose pose;
					pose.Position = glm::vec3(static_cast<float>(index % 64) * 4.0f + std::sin(phase), 0.0f, static_cast<float>(index / 64) * 4.0f);
					world.SetPose(instances[index], pose);
				}
				world.Step(step, c_Step, resolve);
			}
		};
		Perf::CheckBudgetConfirmed("Perf.VFX.Instances4k", [&]
		{
			const Perf::Measurement batches = Perf::Measure("Instances4k (10 steps)", 2, 30, runSteps);
			const ParticleStepRecord* record = world.FindStep(step);
			REQUIRE(record);
			CHECK(record->Instances.size() == c_Instances);
			return batches.MedianMs / c_StepsPerBatch;
		});
	}
}
