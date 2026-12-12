// The CPU bookkeeping of a scene's effects, the cost every effect of a scene adds to a fixed step before the GPU simulates
// it (Perf.VFX, Release and Dist): 4,096 entities with ParticleSystem components through the scene's update, standing
// still and moving every step (the Effects system's work: poses, holds, stop actions), and the world alone with 4,096
// instances moved every step (ParticleWorld::Step).

#include "Asset/AssetTestUtils.h"
#include "Perf/PerfUtils.h"
#include "VFX/ParticleFixtures.h"

#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/VFX/EffectsSystem.h"
#include "Strata/VFX/ParticleWorld.h"
#include "Strata/VFX/VFXComponents.h"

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
	const AssetHandle c_Handle = UUID(0xEFFEC7004096ull);

	glm::vec3 GridPosition(uint32_t index)
	{
		return glm::vec3(static_cast<float>(index % 64) * 4.0f, 0.0f, static_cast<float>(index / 64) * 4.0f);
	}

	// A running scene of 4,096 entities playing one effect (fixed steps of 1/60 s: one per update).
	struct EffectsScene
	{
		Ref<FakeAssetManager> Manager = CreateRef<FakeAssetManager>();
		ActiveAssetManagerScope Active { Manager };
		Scene World { "Effects" };
		std::vector<Entity> Entities;

		EffectsScene()
		{
			Manager->AddStored(static_cast<uint64_t>(c_Handle), AssetType::ParticleSystem, ToBytes(MakeDocument(MakeSimpleContent(20.0f, 1.0f))),
				"Effects/Perf.stparticles");
			REQUIRE(Manager->LoadAssetSync(c_Handle));
			Entities.reserve(c_Instances);
			for (uint32_t index = 0; index < c_Instances; index++)
			{
				Entity entity = World.CreateEntity("Effect");
				entity.GetComponent<TransformComponent>().Translation = GridPosition(index);
				entity.AddComponent<ParticleSystemComponent>().Effect = c_Handle;
				Entities.push_back(entity);
			}
			World.OnRuntimeStart(SceneRuntimeMode::Simulate);
			for (int frame = 0; frame < 10; frame++)
				World.OnUpdateRuntime(c_Step);
			EffectsSystem* system = World.GetSystem<EffectsSystem>();
			REQUIRE(system);
			REQUIRE(system->GetWorld().GetInstanceCount() == c_Instances);
			REQUIRE(system->GetWorld().GetPendingCount() == 0);
		}

		~EffectsScene() { World.OnRuntimeStop(); }

		void CheckRecorded()
		{
			const ParticleWorld& world = World.GetSystem<EffectsSystem>()->GetWorld();
			const ParticleStepRecord* record = world.FindStep(World.GetFixedStepCount());
			REQUIRE(record);
			CHECK(record->Instances.size() == c_Instances);
		}
	};

}

TEST_SUITE("Perf.VFX")
{
	TEST_CASE("The bookkeeping of 4,096 effects through the scene's fixed step, standing still and moving")
	{
		EffectsScene scene;
		Perf::CheckBudgetConfirmed("Perf.VFX.Instances4k", [&]
		{
			const Perf::Measurement update = Perf::Measure("Instances4k (scene, still)", 10, 120, [&] { scene.World.OnUpdateRuntime(c_Step); });
			scene.CheckRecorded();
			return update.MedianMs;
		});

		// Every entity moves every step, as effects on moving bodies do: the scene's transform work and the system's poses.
		uint64_t frame = 0;
		Perf::CheckBudgetConfirmed("Perf.VFX.Instances4k.Moving", [&]
		{
			const Perf::Measurement update = Perf::Measure("Instances4k (scene, moving)", 10, 120, [&]
			{
				const float offset = std::sin(static_cast<float>(++frame) * 0.05f);
				for (uint32_t index = 0; index < c_Instances; index++)
				{
					scene.Entities[index].GetComponent<TransformComponent>().Translation = GridPosition(index) + glm::vec3(offset, 0.0f, 0.0f);
					scene.Entities[index].MarkModified<TransformComponent>();
				}
				scene.World.OnUpdateRuntime(c_Step);
			});
			scene.CheckRecorded();
			return update.MedianMs;
		});
	}

	TEST_CASE("The bookkeeping of 4,096 moving effects per fixed step, the world alone")
	{
		const AssetHandle handle = c_Handle;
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
			pose.Position = GridPosition(index);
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
					pose.Position = GridPosition(index) + glm::vec3(std::sin(phase), 0.0f, 0.0f);
					world.SetPose(instances[index], pose);
				}
				world.Step(step, c_Step, resolve);
			}
		};
		Perf::CheckBudgetConfirmed("Perf.VFX.Instances4k.World", [&]
		{
			const Perf::Measurement batches = Perf::Measure("Instances4k (world, 10 steps)", 2, 30, runSteps);
			const ParticleStepRecord* record = world.FindStep(step);
			REQUIRE(record);
			CHECK(record->Instances.size() == c_Instances);
			return batches.MedianMs / c_StepsPerBatch;
		});
	}
}
