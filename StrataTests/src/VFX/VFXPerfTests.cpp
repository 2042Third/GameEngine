// The CPU bookkeeping of a scene's effects, the cost every effect of a scene adds to a fixed step before the GPU simulates
// it (Perf.VFX, Release and Dist): 4,096 entities with ParticleSystem components through the scene's update, standing
// still and moving every step (the Effects system's work: poses, holds, stop actions), and the world alone with 4,096
// instances moved every step (ParticleWorld::Step), and the steps of 64 colliding effects gathering a running physics
// scene's colliders. The GPU's half (PerfGPU.VFX): the simulation of 100,000 sparks per step (ParticleSceneGPU's kernels:
// gravity, a collision plane and colliders, color and size over life), and with every costly module (high quality noise,
// rotation over life, death sub-emitters) at two steps a frame, timed on the GPU; and the CPU's planning and recording of
// 4,096 effects' frames.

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
#if ST_WITH_PHYSICS
	#include "Strata/Physics/PhysicsComponents.h"
#endif

#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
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

	// The sparks with every costly module besides: high quality noise of three octaves, rotation over life along a curve
	// and a quarter of the deaths throwing an ember (a second emitter of as many slots).
	nlohmann::json MakeFullSparksContent()
	{
		nlohmann::json content = MakeSparksContent();
		nlohmann::json& modules = content["Emitters"][0]["Modules"];
		modules.push_back({ { "Type", "Noise" }, { "Strength", 3 }, { "Frequency", 1.5 }, { "Octaves", 3 }, { "Quality", "High" } });
		modules.push_back({ { "Type", "RotationOverLife" }, { "AngularVelocity", { { "Curve", { { 0, 360 }, { 0.5, 90 }, { 1, -180 } } } } } });
		modules.push_back({ { "Type", "SubEmitters" },
			{ "Entries", { { { "Trigger", "Death" }, { "Emitter", "Embers" }, { "Count", 1 }, { "Probability", 0.25 } } } } });
		content["Emitters"].push_back({ { "Name", "Embers" }, { "Capacity", c_SparksPerInstance }, { "Simulation", { { "Duration", 1 }, { "Looping", true } } },
			{ "Modules", { { { "Type", "Initial" }, { "Lifetime", 0.5 }, { "Size", 0.01 } }, { { "Type", "Forces" }, { "Gravity", 1 } } } },
			{ "Renderer", nlohmann::json::object() } });
		return content;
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

// The colliders the effects gather here are the physics module's (its ICollisionShapes).
#if ST_WITH_PHYSICS
TEST_SUITE("Perf.VFX")
{
	TEST_CASE("The steps of 64 colliding effects in a running physics scene")
	{
		// 320 static colliders (boxes, spheres and capsules on a grid), 32 kinematic boxes moved every step, a ground, and an
		// effect every 8 m whose bounds reach 4 to 9 static colliders besides the ground.
		Scene scene;
		Entity ground = scene.CreateEntity("Ground");
		ground.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
		ground.MarkModified<TransformComponent>();
		ground.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(100.0f, 0.5f, 100.0f);
		for (uint32_t index = 0; index < 320; index++)
		{
			const glm::vec3 place(static_cast<float>(index % 20) * 3.2f, 0.5f, static_cast<float>(index / 20) * 4.0f);
			Entity entity = scene.CreateEntity("Static");
			entity.GetComponent<TransformComponent>().Translation = place;
			entity.MarkModified<TransformComponent>();
			if (index % 3 == 0)
				entity.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(0.4f);
			else if (index % 3 == 1)
				entity.AddComponent<SphereColliderComponent>().Radius = 0.4f;
			else
				entity.AddComponent<CapsuleColliderComponent>().HalfHeight = 0.3f;
		}
		std::vector<Entity> moving;
		for (uint32_t index = 0; index < 32; index++)
		{
			Entity entity = scene.CreateEntity("Moving");
			entity.GetComponent<TransformComponent>().Translation = glm::vec3(static_cast<float>(index % 8) * 8.0f, 1.5f, static_cast<float>(index / 8) * 16.0f);
			entity.MarkModified<TransformComponent>();
			entity.AddComponent<RigidBodyComponent>().Type = RigidBodyType::Kinematic;
			entity.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(0.5f);
			moving.push_back(entity);
		}
		scene.OnRuntimeStart(SceneRuntimeMode::Simulate);
		ICollisionShapes* shapes = scene.GetService<ICollisionShapes>();
		REQUIRE(shapes != nullptr);

		nlohmann::json content = MakeSimpleContent(20.0f, 1.0f);
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Collision" }, { "Colliders", true } });
		content["Bounds"] = { { "Center", { 0, 1, 0 } }, { "Extents", { 4, 2, 4 } } };
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		const ParticleAssetResolver resolve = ResolveOnly(c_Handle, asset);
		ParticleWorld world;
		for (uint32_t index = 0; index < 64; index++)
		{
			ParticleInstanceSettings settings;
			settings.Effect = c_Handle;
			settings.Entity = UUID(0x30000 + index);
			ParticlePose pose;
			pose.Position = glm::vec3(static_cast<float>(index % 8) * 8.0f, 0.0f, static_cast<float>(index / 8) * 4.0f);
			REQUIRE(world.Create(settings, pose, true) != 0);
		}
		ParticleStepContext context;
		context.CollisionShapes = shapes;
		uint64_t step = 0;
		std::vector<double> samples;
		// The scene's step moves the kinematic boxes (not timed); the effects' step gathers what is near them (timed).
		const auto frame = [&](bool timed)
		{
			const float offset = std::sin(static_cast<float>(++step) * 0.1f);
			for (uint32_t index = 0; index < moving.size(); index++)
			{
				moving[index].GetComponent<TransformComponent>().Translation.y = 1.5f + offset;
				moving[index].MarkModified<TransformComponent>();
			}
			scene.OnUpdateRuntime(c_Step);
			const auto begin = std::chrono::steady_clock::now();
			world.Step(step, c_Step, resolve, context);
			const auto end = std::chrono::steady_clock::now();
			if (timed)
				samples.push_back(std::chrono::duration<double, std::milli>(end - begin).count());
		};
		for (int warmup = 0; warmup < 10; warmup++)
			frame(false);
		Perf::CheckBudgetConfirmed("Perf.VFX.Colliders", [&]
		{
			samples.clear();
			for (int iteration = 0; iteration < 240; iteration++)
				frame(true);
			const ParticleStepRecord* record = world.FindStep(step);
			REQUIRE(record);
			CHECK(record->Instances.size() == 64);
			CHECK(record->Primitives.size() >= 64 * 5);
			return Perf::Summarize(samples).MedianMs;
		});
		scene.OnRuntimeStop();
	}
}
#endif

namespace
{

	// Steps 4 spark effects `stepsPerFrame` steps a frame and measures the kernels' GPU time per frame under `key`, once a
	// second filled every pool (checked by reading the particles back).
	// The kernels are timed through a stage of the test's own: the engine's GPU.EffectsSimulate belongs to a renderer's frame
	// (ParticleRenderer's frame timer), and this case measures the simulation alone, without one. The whole pipeline through
	// the engine's stages is PerfGPU.VFX.Sparks100k (VFXRenderPerfTests.cpp).
	void MeasureSparks(const nlohmann::json& content, uint32_t stepsPerFrame, const char* key)
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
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

		// The scene's bookkeeping (not timed on the GPU) and the kernels' work.
		uint64_t step = 0;
		const auto simulateFrame = [&]
		{
			for (uint32_t index = 0; index < stepsPerFrame; index++)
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
		while (step < 70)
			simulateFrame();
		REQUIRE(world.GetAllocatedParticles() >= c_SparkInstances * c_SparksPerInstance);
		gpu.GetNvrhiDevice()->waitForIdle();
		// The sparks' emitters are their effects' first (FirstChild); their ranges read back.
		uint32_t alive = 0;
		const ParticleGPU::ParticleSceneBuffers buffers = simulation.GetBuffers();
		REQUIRE(buffers.Particles);
		const std::vector<uint8_t> bytes = ReadBufferRange(gpu, buffers.Particles, 0, uint64_t(world.GetPoolSize()) * sizeof(ParticleGPU::GPUParticle));
		REQUIRE(bytes.size() == size_t(world.GetPoolSize()) * sizeof(ParticleGPU::GPUParticle));
		const std::vector<ParticleGPU::GPUEmitter>& emitters = world.GetEmitters();
		for (uint32_t index = 0; index < emitters.size(); index++)
		{
			if (emitters[index].FirstChild != index || emitters[index].Capacity == 0)
				continue;
			for (uint32_t slot = emitters[index].FirstSlot; slot < emitters[index].FirstSlot + emitters[index].Capacity; slot++)
			{
				ParticleGPU::GPUParticle particle;
				std::memcpy(&particle, bytes.data() + size_t(slot) * sizeof(particle), sizeof(particle));
				alive += particle.Lifetime > 0.0f && particle.Age < particle.Lifetime ? 1u : 0u;
			}
		}
		MESSAGE(key, ": ", alive, " sparks alive after the warm-up");
		CHECK(alive >= c_SparkInstances * c_SparksPerInstance * 95 / 100);
		CHECK(gpu.GetNewErrorCount() == 0);
		if (!Perf::MeasuresGPU())
			return;
		Perf::CheckBudgetConfirmed(key, [&]
		{
			const Perf::FrameMeasurement frames = Perf::MeasureFrames(gpu, 10, 120, simulateFrame);
			MESSAGE(key, ": ", frames.CPU.MedianMs, " ms CPU median (steps and recording)");
			return Perf::MeasureGPU(frames);
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

}

TEST_SUITE("PerfGPU.VFX")
{
	TEST_CASE("The simulation of 100,000 sparks per step")
	{
		MeasureSparks(MakeSparksContent(), 1, "PerfGPU.VFX.Sparks100k.Simulation");
	}

	TEST_CASE("The simulation of 100,000 sparks with every costly module, two steps a frame")
	{
		MeasureSparks(MakeFullSparksContent(), 2, "PerfGPU.VFX.Sparks100k.SimulationFull");
	}

	TEST_CASE("The planning and recording of 4,096 effects' frames")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(20.0f, 1.0f));
		const ParticleAssetResolver resolve = ResolveOnly(c_Handle, asset);
		ParticleWorld world;
		std::vector<EffectInstanceID> instances;
		for (uint32_t index = 0; index < c_Instances; index++)
		{
			ParticleInstanceSettings settings;
			settings.Effect = c_Handle;
			settings.Entity = UUID(0x10000 + index);
			ParticlePose pose;
			pose.Position = GridPosition(index);
			instances.push_back(world.Create(settings, pose, true));
			REQUIRE(instances.back() != 0);
		}
		ParticleSceneGPU simulation(gpu.GetNvrhiDevice(), world.GetID());
		uint64_t step = 0;
		// A step a frame, every effect moving: the CPU's planning, uploads and recording (ParticleSceneGPU::Simulate).
		std::vector<double> samples;
		const auto frame = [&](bool timed)
		{
			const float phase = static_cast<float>(++step) * 0.05f;
			for (uint32_t index = 0; index < c_Instances; index++)
			{
				ParticlePose pose;
				pose.Position = GridPosition(index) + glm::vec3(std::sin(phase), 0.0f, 0.0f);
				world.SetPose(instances[index], pose);
			}
			world.Step(step, c_Step, resolve);
			nvrhi::CommandListHandle commandList = gpu.GetNvrhiDevice()->createCommandList();
			commandList->open();
			const auto begin = std::chrono::steady_clock::now();
			REQUIRE(simulation.Simulate(commandList, world));
			const auto end = std::chrono::steady_clock::now();
			commandList->close();
			gpu.GetNvrhiDevice()->executeCommandList(commandList);
			gpu.GetNvrhiDevice()->waitForIdle();
			gpu.GetNvrhiDevice()->runGarbageCollection();
			if (timed)
				samples.push_back(std::chrono::duration<double, std::milli>(end - begin).count());
		};
		for (int warmup = 0; warmup < 10; warmup++)
			frame(false);
		Perf::CheckBudgetConfirmed("PerfGPU.VFX.Instances4k.Simulation", [&]
		{
			samples.clear();
			for (int iteration = 0; iteration < 120; iteration++)
				frame(true);
			return Perf::Summarize(samples).MedianMs;
		});
		CHECK(simulation.GetSimulatedStep() == step);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
