// The CPU bookkeeping of a scene's effects, the cost every effect of a scene adds to a fixed step before the GPU simulates
// it (Perf.VFX, Release and Dist): 4,096 entities with ParticleSystem components through the scene's update, standing
// still and moving every step (the Effects system's work: poses, holds, stop actions), and the world alone with 4,096
// instances moved every step (ParticleWorld::Step). The GPU's half (PerfGPU.VFX): the simulation of 100,000 sparks per
// step (ParticleSceneGPU's kernels: gravity, a collision plane and colliders, color and size over life), timed on the GPU.

#include "Asset/AssetTestUtils.h"
#include "Perf/PerfUtils.h"
#include "Perf/RendererPerfUtils.h"
#include "Renderer/GPUTestUtils.h"
#include "VFX/ParticleFixtures.h"

#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/Core/FrameProfiler.h"
#include "Strata/Renderer/GPUProfiler.h"
#include "Strata/VFX/ParticleSceneGPU.h"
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
	const AssetHandle c_SparksHandle = UUID(0xEFFEC7100000ull);
	constexpr uint32_t c_SparkInstances = 4;
	constexpr uint32_t c_SparksPerInstance = 25'600; // 100k sparks in all, each living a second at 25,600 a second

	// Sparks as the preset makes them: a burst of fast, short-lived points thrown up and out, falling with gravity and
	// bouncing off the ground and the colliders near them.
	nlohmann::json MakeSparksContent()
	{
		const nlohmann::json modules = nlohmann::json::array({ { { "Type", "Spawn" }, { "Rate", c_SparksPerInstance } },
			{ { "Type", "Shape" }, { "Shape", "Cone" }, { "Radius", 0.1 }, { "Angle", 35 } },
			{ { "Type", "Initial" }, { "Lifetime", { { "Range", { 0.98, 1.0 } } } }, { "Speed", { { "Range", { 3, 7 } } } }, { "Size", 0.02 } },
			{ { "Type", "Forces" }, { "Gravity", 1 }, { "Drag", 0.3 } },
			{ { "Type", "Collision" }, { "Planes", { { { "Normal", { 0, 1, 0 } }, { "Height", 0 }, { "Space", "World" } } } }, { "Colliders", true },
				{ "LayerMask", 1 }, { "Bounce", 0.4 }, { "Friction", 0.2 } },
			{ { "Type", "ColorOverLife" }, { "Color", { { "Gradient", { { "Colors", { { 0, 1, 0.6, 0.2 }, { 1, 1, 0.2, 0.05 } } } } } } } },
			{ { "Type", "SizeOverLife" }, { "Size", { { "Curve", { { 0, 1 }, { 1, 0.2 } } } } } } });
		return { { "Bounds", { { "Center", { 0, 1, 0 } }, { "Extents", { 4, 2, 4 } } } },
			{ "Emitters", nlohmann::json::array({ { { "Name", "Sparks" }, { "Capacity", c_SparksPerInstance },
				{ "Simulation", { { "Duration", 1 }, { "Looping", true } } }, { "Modules", modules }, { "Renderer", nlohmann::json::object() } } }) } };
	}

	// A few colliders near every spark effect (a crate, a ball and a post each), as a scene's physics would give them.
	class SparkColliders final : public ICollisionShapes
	{
	public:
		uint32_t GatherShapes(const glm::vec3& center, const glm::vec3&, uint32_t layerMask, uint32_t maxShapes, std::vector<CollisionShape>& outShapes) override
		{
			if ((layerMask & 1u) == 0)
				return 0;
			CollisionShape crate;
			crate.Kind = CollisionShapeKind::Box;
			crate.Center = center + glm::vec3(1.0f, 0.3f, 0.0f);
			crate.HalfExtents = glm::vec3(0.3f);
			CollisionShape ball;
			ball.Kind = CollisionShapeKind::Sphere;
			ball.Center = center + glm::vec3(-1.0f, 0.4f, 0.5f);
			ball.Radius = 0.4f;
			CollisionShape post;
			post.Kind = CollisionShapeKind::Capsule;
			post.Center = center + glm::vec3(0.0f, 1.0f, -1.0f);
			post.Radius = 0.1f;
			post.HalfHeight = 1.0f;
			uint32_t count = 0;
			for (const CollisionShape& shape : { crate, ball, post })
			{
				if (count < maxShapes)
				{
					outShapes.push_back(shape);
					count++;
				}
			}
			return count;
		}
		uint64_t GetStaticVersion() const override { return 1; }
	};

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

TEST_SUITE("PerfGPU.VFX")
{
	TEST_CASE("The simulation of 100,000 sparks per step")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSparksContent());
		const ParticleAssetResolver resolve = ResolveOnly(c_SparksHandle, asset);
		ParticleWorld world;
		for (uint32_t index = 0; index < c_SparkInstances; index++)
		{
			ParticleInstanceSettings settings;
			settings.Effect = c_SparksHandle;
			settings.Entity = UUID(0x20000 + index);
			ParticlePose pose;
			pose.Position = glm::vec3(static_cast<float>(index) * 10.0f, 0.0f, 0.0f);
			REQUIRE(world.Create(settings, pose, true) != 0);
		}
		SparkColliders colliders;
		ParticleStepContext context;
		context.CollisionShapes = &colliders;
		ParticleSceneGPU simulation(gpu.GetNvrhiDevice(), world.GetID());
		const FrameStageID stage = FrameProfiler::Get().RegisterStage("PerfGPU.VFX.Simulation", true, FrameStageKind::GPU);

		// A step a frame, as at 60 Hz: the scene's bookkeeping (not timed on the GPU) and the kernels' work.
		uint64_t step = 0;
		const auto simulateStep = [&]
		{
			world.Step(++step, c_Step, resolve, context);
			nvrhi::CommandListHandle commandList = gpu.GetNvrhiDevice()->createCommandList();
			commandList->open();
			{
				GPUPassTimer timer(commandList, stage);
				REQUIRE(simulation.Simulate(commandList, world));
			}
			commandList->close();
			gpu.GetNvrhiDevice()->executeCommandList(commandList);
		};
		// A second fills every pool: the sparks of the measured frames are all alive.
		for (int frame = 0; frame < 70; frame++)
			simulateStep();
		REQUIRE(world.GetAllocatedParticles() == c_SparkInstances * c_SparksPerInstance);
		if (!Perf::MeasuresGPU())
			return;
		Perf::CheckBudgetConfirmed("PerfGPU.VFX.Sparks100k.Simulation", [&]
		{
			const Perf::FrameMeasurement frames = Perf::MeasureFrames(gpu, 10, 120, simulateStep);
			MESSAGE("Sparks100k simulation: ", frames.CPU.MedianMs, " ms CPU median (step and recording)");
			return Perf::MeasureGPU(frames);
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
