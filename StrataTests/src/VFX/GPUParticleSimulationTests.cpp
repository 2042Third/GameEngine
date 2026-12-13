// The GPU particle simulation (ParticleSceneGPU): what its kernels write, read back. Steps are deterministic (one frame
// of four steps writes what four frames of one step do, a second run what the first did, four views one simulation) and
// the kernels are the CPU twin's (ParticleMath) to 1e-5: a reference replays each frame's plan with the twin, spawns,
// updates, sub-emitter events, clears, ring wraps, pool growth and catch-up included.

#include "Renderer/GPUTestUtils.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/VFX/ParticleMath.h"
#include "Strata/VFX/ParticleSceneGPU.h"
#include "Strata/VFX/ParticleSimulation.h"
#include "Strata/VFX/ParticleSystemAsset.h"
#include "Strata/VFX/ParticleWorld.h"
#include "VFX/ParticleFixtures.h"

#include <doctest/doctest.h>
#include <glm/gtc/packing.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::ParticleGPU;
using namespace Strata::Tests;
using namespace Strata::Tests::VFX;

namespace
{

	constexpr float c_Step = 1.0f / 60.0f;
	constexpr float c_TwinTolerance = 1.0e-5f;
	const AssetHandle c_Effect = UUID(0xEFFEC7000201ull);

	ParticleInstanceSettings Settings(uint64_t entity = 0x5678)
	{
		ParticleInstanceSettings settings;
		settings.Effect = c_Effect;
		settings.Entity = UUID(entity);
		return settings;
	}

	// Colliders from a list (the layer mask applied), as a physics scene would give them.
	class ListCollisionShapes final : public ICollisionShapes
	{
	public:
		std::vector<CollisionShape> Shapes;

		uint32_t GatherShapes(const glm::vec3&, const glm::vec3&, uint32_t layerMask, uint32_t maxShapes, std::vector<CollisionShape>& outShapes) override
		{
			uint32_t count = 0;
			for (const CollisionShape& shape : Shapes)
			{
				if (count < maxShapes && ((layerMask >> shape.Layer) & 1u) != 0)
				{
					outShapes.push_back(shape);
					count++;
				}
			}
			return count;
		}
		uint64_t GetStaticVersion() const override { return 1; }
	};

	// Records one simulation of `scene` and waits for it; whether it recorded work.
	bool SimulateAndWait(GPUContext& gpu, ParticleSceneGPU& scene, const ParticleWorld& world)
	{
		nvrhi::CommandListHandle commandList = gpu.GetNvrhiDevice()->createCommandList();
		commandList->open();
		const bool simulated = scene.Simulate(commandList, world);
		commandList->close();
		REQUIRE(gpu.ExecuteAndWait(commandList));
		return simulated;
	}

	// The scene's pool, its first `count` slots.
	std::vector<GPUParticle> ReadPool(GPUContext& gpu, const ParticleSceneGPU& scene, uint32_t count)
	{
		const ParticleSceneBuffers buffers = scene.GetBuffers();
		REQUIRE(buffers.Particles);
		REQUIRE(buffers.PoolCapacity >= count);
		const std::vector<uint8_t> bytes = ReadBufferRange(gpu, buffers.Particles, 0, uint64_t(count) * sizeof(GPUParticle));
		REQUIRE(bytes.size() == size_t(count) * sizeof(GPUParticle));
		std::vector<GPUParticle> particles(count);
		std::memcpy(particles.data(), bytes.data(), bytes.size());
		return particles;
	}

	uint32_t CountAlive(const std::vector<GPUParticle>& particles)
	{
		return static_cast<uint32_t>(std::count_if(particles.begin(), particles.end(),
			[](const GPUParticle& particle) { return particle.Lifetime > 0.0f && particle.Age < particle.Lifetime; }));
	}

	uint32_t CountOf(const std::vector<GPUParticle>& particles, const GPUEmitter& emitter)
	{
		uint32_t alive = 0;
		for (uint32_t slot = emitter.FirstSlot; slot < emitter.FirstSlot + emitter.Capacity && slot < particles.size(); slot++)
			alive += particles[slot].Lifetime > 0.0f && particles[slot].Age < particles[slot].Lifetime ? 1u : 0u;
		return alive;
	}

	bool SameBits(const std::vector<GPUParticle>& a, const std::vector<GPUParticle>& b)
	{
		return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(GPUParticle)) == 0;
	}

	// The particle simulation's frames replayed on the CPU with the twin: the work of each frame's plan, item by item, in
	// the kernels' order (clears, updates, sub-emitter passes, spawns per step).
	class ReferenceSimulation
	{
	public:
		std::vector<GPUParticle> Pool;

		void Run(const ParticleWorld& world, const ParticleSimulation::FramePlan& plan)
		{
			const std::vector<GPUEmitter>& emitters = world.GetEmitters();
			if (Pool.size() < world.GetPoolSize())
				Pool.resize(world.GetPoolSize());
			// The scene's counters restart for emitter entries that changed (ParticleSceneGPU::UploadTables).
			m_Counters.resize(emitters.size(), glm::uvec4(0));
			for (size_t index = 0; index < emitters.size(); index++)
			{
				if (index >= m_Emitters.size() || std::memcmp(&m_Emitters[index], &emitters[index], sizeof(GPUEmitter)) != 0)
					m_Counters[index] = glm::uvec4(0);
			}
			m_Emitters = emitters;

			for (const ParticleSimulation::StepPlan& step : plan.Steps)
			{
				for (uint32_t item = 0; item < step.Clears.Count; item++)
				{
					const glm::uvec4 work = plan.Work[step.Clears.Offset + item];
					for (uint32_t thread = 0; thread < std::min(work.y, ParticleSimulation::c_GroupSize); thread++)
						Pool[work.x + thread] = GPUParticle {};
				}
				for (uint32_t item = 0; item < step.Updates.Count; item++)
				{
					const glm::uvec4 work = plan.Work[step.Updates.Offset + item];
					const GPUEmitter& emitter = emitters[work.x];
					const ParticleMath::InstanceView instance = MakeInstance(plan, work.y, step.Gravity);
					for (uint32_t offset = work.z; offset < std::min(work.z + ParticleSimulation::c_GroupSize, emitter.Capacity); offset++)
					{
						GPUParticle& particle = Pool[emitter.FirstSlot + offset];
						const bool alive = particle.Lifetime > 0.0f && particle.Age < particle.Lifetime;
						if (!alive && (particle.Emitter & c_ParticleFlagMask) == 0u)
							continue;
						ParticleMath::UpdateParticle(particle, MakeEmitter(world, work.x), instance);
					}
				}
				for (const ParticleSimulation::EventPass& pass : step.Events)
					RunEvents(world, plan, step, pass);
				for (uint32_t item = 0; item < step.Spawns.Count; item++)
				{
					const glm::uvec4 work = plan.Work[step.Spawns.Offset + item];
					const GPUSpawnRecord& record = plan.Spawns[work.x];
					const GPUEmitter& emitter = emitters[record.Emitter];
					if (emitter.Capacity == 0)
						continue;
					const ParticleMath::InstanceView instance = MakeInstance(plan, work.z, step.Gravity);
					for (uint32_t spawn = std::max(work.y, work.w); spawn < std::min(work.y + ParticleSimulation::c_GroupSize, record.Count); spawn++)
						Pool[emitter.FirstSlot + (record.FirstRingSlot + spawn) % emitter.Capacity] =
							ParticleMath::SpawnParticle(record, spawn, MakeEmitter(world, record.Emitter), instance);
				}
			}
		}
	private:
		static ParticleMath::EmitterView MakeEmitter(const ParticleWorld& world, uint32_t index)
		{
			const GPUEmitter& emitter = world.GetEmitters()[index];
			ParticleMath::EmitterView view;
			view.Emitter = &emitter;
			view.Params = &world.GetParams()[emitter.Params];
			view.Curves = world.GetCurveRows().data() + size_t(emitter.CurveBase) * c_CurveSamples;
			view.Gradients = world.GetGradientRows().data() + size_t(emitter.GradientBase) * c_CurveSamples;
			view.Index = index;
			return view;
		}

		static ParticleMath::InstanceView MakeInstance(const ParticleSimulation::FramePlan& plan, uint32_t entry, const glm::vec3& gravity)
		{
			ParticleMath::InstanceView view;
			view.Instance = &plan.Instances[entry];
			view.Parameters = plan.Parameters.data() + plan.Instances[entry].ParameterBase;
			const glm::uvec2 range = plan.PrimitiveRanges[entry];
			view.Primitives = plan.Primitives.data() + range.x;
			view.PrimitiveCount = range.y;
			view.Gravity = gravity;
			return view;
		}

		void RunEvents(const ParticleWorld& world, const ParticleSimulation::FramePlan& plan, const ParticleSimulation::StepPlan& step,
			const ParticleSimulation::EventPass& pass)
		{
			const std::vector<GPUEmitter>& emitters = world.GetEmitters();
			// Counts per element, then their exclusive prefix sums (the total after the last element).
			std::vector<uint32_t> scan(pass.Elements + 1, 0u);
			for (uint32_t item = 0; item < pass.Items.Count; item++)
			{
				const glm::uvec4 work = plan.Work[pass.Items.Offset + item];
				const uint32_t parent = work.x & ParticleSimulation::c_EventParentMask;
				const GPUEmitter& emitter = emitters[parent];
				for (uint32_t thread = 0; thread < ParticleSimulation::c_GroupSize && work.y + thread < emitter.Capacity; thread++)
					scan[work.z + thread] = ParticleMath::CountChildren(Pool[emitter.FirstSlot + work.y + thread], MakeEmitter(world, parent), work.x >> ParticleSimulation::c_EventEntryShift);
			}
			uint32_t sum = 0;
			for (uint32_t& element : scan)
			{
				const uint32_t count = element;
				element = sum;
				sum += count;
			}

			for (uint32_t item = 0; item < pass.Items.Count; item++)
			{
				const glm::uvec4 work = plan.Work[pass.Items.Offset + item];
				const uint32_t parentIndex = work.x & ParticleSimulation::c_EventParentMask;
				const uint32_t entry = work.x >> ParticleSimulation::c_EventEntryShift;
				const GPUEmitter& parentEmitter = emitters[parentIndex];
				const glm::uvec4 child = plan.Work[work.w];
				const GPUEmitter& childEmitter = emitters[child.x];
				if (childEmitter.Capacity == 0)
					continue;
				const uint32_t total = scan[child.z] - scan[child.y];
				const uint32_t skipped = total > childEmitter.Capacity ? total - childEmitter.Capacity : 0u;
				const glm::uvec4 counters = m_Counters[child.x];
				const ParticleMath::InstanceView instance = MakeInstance(plan, child.w, step.Gravity);
				for (uint32_t thread = 0; thread < ParticleSimulation::c_GroupSize && work.y + thread < parentEmitter.Capacity; thread++)
				{
					const GPUParticle& parent = Pool[parentEmitter.FirstSlot + work.y + thread];
					const uint32_t count = ParticleMath::CountChildren(parent, MakeEmitter(world, parentIndex), entry);
					const uint32_t rank = scan[work.z + thread] - scan[child.y];
					for (uint32_t k = 0; k < count; k++)
					{
						const uint32_t childRank = rank + k;
						if (childRank < skipped)
							continue;
						Pool[childEmitter.FirstSlot + (counters.y + childRank % childEmitter.Capacity) % childEmitter.Capacity] =
							ParticleMath::SpawnChild(parent, MakeEmitter(world, parentIndex), entry, counters.x + childRank, MakeEmitter(world, child.x), instance);
					}
				}
			}
			for (uint32_t item = 0; item < pass.Children.Count; item++)
			{
				const glm::uvec4 child = plan.Work[pass.Children.Offset + item];
				const uint32_t capacity = emitters[child.x].Capacity;
				const uint32_t total = scan[child.z] - scan[child.y];
				glm::uvec4& counters = m_Counters[child.x];
				counters.x += total;
				counters.y = capacity > 0 ? (counters.y + total % capacity) % capacity : 0u;
			}
		}

		std::vector<glm::uvec4> m_Counters;
		std::vector<GPUEmitter> m_Emitters;
	};

	bool Near(float gpu, float cpu, float tolerance)
	{
		if (std::isnan(gpu) || std::isnan(cpu))
			return std::isnan(gpu) && std::isnan(cpu);
		return std::abs(gpu - cpu) <= tolerance * std::max(1.0f, std::abs(cpu));
	}

	// Packed half floats: within the twin's tolerance before the rounding, so a value next to a rounding boundary may land
	// on the next half.
	bool NearHalves(uint32_t gpu, uint32_t cpu)
	{
		const glm::vec2 a = glm::unpackHalf2x16(gpu);
		const glm::vec2 b = glm::unpackHalf2x16(cpu);
		return Near(a.x, b.x, 1.0e-3f) && Near(a.y, b.y, 1.0e-3f);
	}

	// The GPU's pool against the reference's: every field within the twin's tolerance, the integer ones exact. The cycle
	// position (12 bits of Emitter) may round to the next step. Reports the largest difference of the floats.
	void CheckAgainstReference(const std::vector<GPUParticle>& gpu, const std::vector<GPUParticle>& cpu)
	{
		REQUIRE(gpu.size() == cpu.size());
		float largest = 0.0f;
		uint32_t mismatches = 0;
		for (size_t slot = 0; slot < gpu.size(); slot++)
		{
			const GPUParticle& a = gpu[slot];
			const GPUParticle& b = cpu[slot];
			bool same = a.SpawnIndex == b.SpawnIndex && (a.Emitter & (c_ParticleEmitterMask | c_ParticleFlagMask)) == (b.Emitter & (c_ParticleEmitterMask | c_ParticleFlagMask));
			const int cycleA = static_cast<int>(a.Emitter >> c_ParticleCycleShift);
			const int cycleB = static_cast<int>(b.Emitter >> c_ParticleCycleShift);
			same = same && std::abs(cycleA - cycleB) <= 1;
			const float floats[][2] = { { a.Position.x, b.Position.x }, { a.Position.y, b.Position.y }, { a.Position.z, b.Position.z },
				{ a.PreviousPosition.x, b.PreviousPosition.x }, { a.PreviousPosition.y, b.PreviousPosition.y }, { a.PreviousPosition.z, b.PreviousPosition.z },
				{ a.Velocity.x, b.Velocity.x }, { a.Velocity.y, b.Velocity.y }, { a.Velocity.z, b.Velocity.z }, { a.Age, b.Age }, { a.Lifetime, b.Lifetime } };
			for (const auto& pair : floats)
			{
				same = same && Near(pair[0], pair[1], c_TwinTolerance);
				if (!std::isnan(pair[0]) && !std::isnan(pair[1]))
					largest = std::max(largest, std::abs(pair[0] - pair[1]) / std::max(1.0f, std::abs(pair[1])));
			}
			same = same && NearHalves(a.Size, b.Size) && NearHalves(a.ColorRG, b.ColorRG) && NearHalves(a.ColorBA, b.ColorBA) && NearHalves(a.Rotation, b.Rotation);
			if (!same)
			{
				if (mismatches < 4)
				{
					INFO("Slot ", slot, ": GPU position ", a.Position, " age ", a.Age, " emitter ", a.Emitter, ", CPU position ", b.Position, " age ", b.Age,
						" emitter ", b.Emitter);
					CHECK(same);
				}
				mismatches++;
			}
		}
		MESSAGE("Largest relative difference from the twin: ", largest, " over ", gpu.size(), " slots");
		CHECK(mismatches == 0);
	}

	// Steps a world, simulates it on the GPU and replays each frame on the CPU, comparing the pools after each frame.
	struct TwinRun
	{
		GPUContext& GPU;
		ParticleWorld& World;
		ParticleSceneGPU Scene;
		ReferenceSimulation Reference;

		TwinRun(GPUContext& gpu, ParticleWorld& world)
			: GPU(gpu), World(world), Scene(gpu.GetNvrhiDevice(), world.GetID())
		{
		}

		// Simulates the steps recorded since the last frame and checks the GPU against the reference.
		void Frame()
		{
			const std::vector<uint32_t> depths = ParticleSimulation::ComputeEmitterDepths(World.GetEmitters(), World.GetParams());
			const ParticleSimulation::FramePlan plan = ParticleSimulation::PlanFrame(World, Scene.GetSimulatedStep(), depths);
			REQUIRE(SimulateAndWait(GPU, Scene, World) == !plan.Steps.empty());
			CHECK(Scene.GetSimulatedStep() == plan.LastStep);
			Reference.Run(World, plan);
			CheckAgainstReference(ReadPool(GPU, Scene, World.GetPoolSize()), Reference.Pool);
		}
	};

}

TEST_SUITE("GPU.VFX.Simulation")
{
	TEST_CASE("Particles simulate the same whatever the steps per frame, run after run")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeEveryModuleContent());
		ListCollisionShapes shapes;
		CollisionShape ball;
		ball.Kind = CollisionShapeKind::Sphere;
		ball.Center = glm::vec3(0.3f, 0.2f, 0.0f);
		ball.Radius = 0.3f;
		shapes.Shapes = { ball };
		ParticleStepContext context;
		context.CollisionShapes = &shapes;

		// Two worlds stepped alike (the same instance, moving), simulated four steps a frame and one step a frame.
		ParticleWorld first;
		ParticleWorld second;
		const EffectInstanceID a = first.Create(Settings(), ParticlePose(), true);
		const EffectInstanceID b = second.Create(Settings(), ParticlePose(), true);
		REQUIRE(a != 0);
		REQUIRE(b != 0);
		ParticleSceneGPU batched(gpu.GetNvrhiDevice(), first.GetID());
		ParticleSceneGPU single(gpu.GetNvrhiDevice(), second.GetID());
		for (uint64_t step = 1; step <= 24; step++)
		{
			ParticlePose pose;
			pose.Position = glm::vec3(0.1f * static_cast<float>(step), 0.0f, 0.0f);
			first.SetPose(a, pose);
			second.SetPose(b, pose);
			first.Step(step, c_Step, ResolveOnly(c_Effect, asset), context);
			second.Step(step, c_Step, ResolveOnly(c_Effect, asset), context);
			CHECK(SimulateAndWait(gpu, single, second));
			if (step % 4 == 0)
			{
				CHECK(SimulateAndWait(gpu, batched, first));
				CHECK(batched.GetSimulatedStep() == step);
				CHECK(single.GetSimulatedStep() == step);
				const std::vector<GPUParticle> batchedPool = ReadPool(gpu, batched, first.GetPoolSize());
				const std::vector<GPUParticle> singlePool = ReadPool(gpu, single, second.GetPoolSize());
				CHECK(SameBits(batchedPool, singlePool));
				CHECK(CountAlive(batchedPool) > 0);
			}
		}

		// A second run from the start writes the same bits.
		ParticleSceneGPU again(gpu.GetNvrhiDevice(), first.GetID());
		ParticleWorld third;
		const EffectInstanceID c = third.Create(Settings(), ParticlePose(), true);
		ParticleSceneGPU rerun(gpu.GetNvrhiDevice(), third.GetID());
		for (uint64_t step = 1; step <= 24; step++)
		{
			ParticlePose pose;
			pose.Position = glm::vec3(0.1f * static_cast<float>(step), 0.0f, 0.0f);
			third.SetPose(c, pose);
			third.Step(step, c_Step, ResolveOnly(c_Effect, asset), context);
			if (step % 3 == 0)
				SimulateAndWait(gpu, rerun, third);
		}
		CHECK(SameBits(ReadPool(gpu, rerun, third.GetPoolSize()), ReadPool(gpu, single, second.GetPoolSize())));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Views of one scene share one simulation")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(120.0f, 0.5f));
		ParticleWorld world;
		REQUIRE(world.Create(Settings(), ParticlePose(), true) != 0);
		ParticleWorld other;
		REQUIRE(other.Create(Settings(), ParticlePose(), true) != 0);

		Ref<ParticleSceneGPU> view = ParticleSceneGPU::Acquire(gpu.GetNvrhiDevice(), world);
		REQUIRE(view);
		std::vector<Ref<ParticleSceneGPU>> views = { view };
		for (int index = 0; index < 3; index++)
			views.push_back(ParticleSceneGPU::Acquire(gpu.GetNvrhiDevice(), world));
		for (const Ref<ParticleSceneGPU>& shared : views)
			CHECK(shared == view);
		const Ref<ParticleSceneGPU> otherView = ParticleSceneGPU::Acquire(gpu.GetNvrhiDevice(), other);
		CHECK(otherView != view);

		// Four views a frame: the first simulates the frame's steps, the others find nothing left to do.
		ParticleSceneGPU alone(gpu.GetNvrhiDevice(), world.GetID());
		for (uint64_t step = 1; step <= 6; step++)
		{
			world.Step(step, c_Step, ResolveOnly(c_Effect, asset));
			for (size_t index = 0; index < views.size(); index++)
			{
				CHECK(SimulateAndWait(gpu, *views[index], world) == (index == 0));
				if (index > 0)
					CHECK(views[index]->GetLastDispatchCount() == 0);
			}
			CHECK(SimulateAndWait(gpu, alone, world));
		}
		CHECK(view->GetSimulatedStep() == 6);
		CHECK(SameBits(ReadPool(gpu, *view, world.GetPoolSize()), ReadPool(gpu, alone, world.GetPoolSize())));
		CHECK(CountAlive(ReadPool(gpu, *view, world.GetPoolSize())) == 12); // 2 a step

		// Released by every view, a scene's simulation goes; the next acquire starts afresh.
		views.clear();
		CHECK(view.use_count() == 1);
		view.reset();
		const Ref<ParticleSceneGPU> fresh = ParticleSceneGPU::Acquire(gpu.GetNvrhiDevice(), world);
		REQUIRE(fresh);
		CHECK(fresh->GetSimulatedStep() == 0);
		CHECK(fresh->GetWorldID() == world.GetID());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The kernels are the CPU twin's: every module, colliders and sub-emitters")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeEveryModuleContent());
		ListCollisionShapes shapes;
		CollisionShape ball;
		ball.Kind = CollisionShapeKind::Sphere;
		ball.Center = glm::vec3(0.3f, 0.2f, 0.0f);
		ball.Radius = 0.3f;
		CollisionShape crate;
		crate.Kind = CollisionShapeKind::Box;
		crate.Center = glm::vec3(-0.4f, 0.1f, 0.2f);
		crate.HalfExtents = glm::vec3(0.2f, 0.3f, 0.2f);
		crate.Rotation = glm::angleAxis(0.4f, glm::vec3(0.0f, 1.0f, 0.0f));
		crate.Layer = 1;
		CollisionShape post;
		post.Kind = CollisionShapeKind::Capsule;
		post.Center = glm::vec3(0.0f, 0.5f, -0.4f);
		post.Radius = 0.1f;
		post.HalfHeight = 0.4f;
		shapes.Shapes = { ball, crate, post };
		ParticleStepContext context;
		context.CollisionShapes = &shapes;

		ParticleWorld world;
		ParticlePose pose;
		pose.Rotation = glm::angleAxis(0.3f, glm::vec3(0.0f, 0.0f, 1.0f));
		pose.Scale = glm::vec3(1.5f);
		const EffectInstanceID instance = world.Create(Settings(), pose, true);
		REQUIRE(instance != 0);
		TwinRun run(gpu, world);
		uint64_t step = 0;
		for (int frame = 0; frame < 40; frame++)
		{
			// One to three steps a frame, the effect moving and turning; an emit now and then.
			const int steps = 1 + frame % 3;
			for (int index = 0; index < steps; index++)
			{
				step++;
				pose.Position = glm::vec3(std::sin(0.05f * static_cast<float>(step)), 0.0f, 0.02f * static_cast<float>(step));
				pose.Rotation = glm::angleAxis(0.3f + 0.01f * static_cast<float>(step), glm::vec3(0.0f, 0.0f, 1.0f));
				world.SetPose(instance, pose);
				if (step % 17 == 0)
					REQUIRE(world.Emit(instance, 30, 0));
				world.Step(step, c_Step, ResolveOnly(c_Effect, asset), context);
			}
			run.Frame();
		}
		// Every emitter lived, the sub-emitters' children included.
		const std::vector<GPUParticle> pool = ReadPool(gpu, run.Scene, world.GetPoolSize());
		uint32_t emitters = 0;
		for (const GPUEmitter& emitter : world.GetEmitters())
		{
			if (emitter.Capacity == 0) // The disabled emitter, and entries of the table no instance uses
				continue;
			CHECK(CountOf(pool, emitter) > 0);
			emitters++;
		}
		CHECK(emitters == 3);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Chained deaths, full rings, clears, pool growth and caught-up steps match the twin")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// Three emitters chained by deaths, each with 64 slots: the ring wraps every few steps and children overflow.
		nlohmann::json list = nlohmann::json::array();
		for (int index = 0; index < 3; index++)
		{
			nlohmann::json modules = nlohmann::json::array();
			if (index == 0)
				modules.push_back({ { "Type", "Spawn" }, { "Rate", 1200 } });
			modules.push_back({ { "Type", "Initial" }, { "Lifetime", { { "Range", { 0.03, 0.12 } } } }, { "Speed", 2 } });
			modules.push_back({ { "Type", "Forces" }, { "Gravity", 1 } });
			if (index < 2)
				modules.push_back({ { "Type", "SubEmitters" },
					{ "Entries", { { { "Trigger", "Death" }, { "Emitter", "E" + std::to_string(index + 1) }, { "Count", 2 }, { "InheritVelocity", 0.5 } } } } });
			list.push_back({ { "Name", "E" + std::to_string(index) }, { "Capacity", 64 }, { "Simulation", { { "Duration", 1 }, { "Looping", true } } },
				{ "Modules", modules }, { "Renderer", nlohmann::json::object() } });
		}
		const Ref<ParticleSystemAsset> asset = CreateEffect({ { "Emitters", list } });

		ParticleWorldSettings settings;
		settings.RecordedSteps = 3;
		ParticleWorld world(settings);
		const EffectInstanceID first = world.Create(Settings(1), ParticlePose(), true);
		REQUIRE(first != 0);
		TwinRun run(gpu, world);
		uint64_t step = 0;
		const auto advance = [&](int steps)
		{
			for (int index = 0; index < steps; index++)
				world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		};
		for (int frame = 0; frame < 10; frame++)
		{
			advance(1);
			run.Frame();
		}
		std::vector<GPUParticle> pool = ReadPool(gpu, run.Scene, world.GetPoolSize());
		uint32_t emitters = 0;
		for (const GPUEmitter& emitter : world.GetEmitters())
		{
			if (emitter.Capacity == 0) // Entries of the table no instance uses
				continue;
			CHECK(CountOf(pool, emitter) > 0);
			emitters++;
		}
		CHECK(emitters == 3);
		const uint32_t poolBefore = world.GetPoolSize();

		// A second instance grows the pool (the first's particles kept), then the first goes and a third takes its slots.
		ParticlePose aside;
		aside.Position = glm::vec3(5.0f, 0.0f, 0.0f);
		const EffectInstanceID second = world.Create(Settings(2), aside, true);
		REQUIRE(second != 0);
		advance(1);
		CHECK(world.GetPoolSize() > poolBefore);
		run.Frame();
		REQUIRE(world.Destroy(first));
		advance(1);
		CHECK(!world.FindStep(step)->ClearedRanges.empty());
		run.Frame();
		REQUIRE(world.Create(Settings(3), ParticlePose(), true) != 0);
		advance(2);
		run.Frame();

		// More steps than the ring keeps: the missed ones become one update.
		advance(6);
		const ParticleSimulation::FramePlan plan = ParticleSimulation::PlanFrame(world, run.Scene.GetSimulatedStep(), {});
		CHECK(plan.MissedSteps == 3);
		run.Frame();
		for (int frame = 0; frame < 5; frame++)
		{
			advance(2);
			run.Frame();
		}
		pool = ReadPool(gpu, run.Scene, world.GetPoolSize());
		CHECK(CountAlive(pool) > 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
