// The particle simulation's CPU twin (ParticleMath, which the GPU's kernels mirror line for line) and the planning of the
// GPU's steps (ParticleSimulation): noise, shapes, forces, collisions, spawns and sub-emitter events on one particle, and
// the work a frame's steps hand to the kernels. GPU.VFX.Simulation holds the GPU to both.

#include "Strata/VFX/ParticleMath.h"
#include "Strata/VFX/ParticleSceneGPU.h"
#include "Strata/VFX/ParticleSimulation.h"
#include "Strata/VFX/ParticleSystemAsset.h"
#include "Strata/VFX/ParticleValues.h"
#include "Strata/VFX/ParticleWorld.h"
#include "VFX/ParticleFixtures.h"

#include <doctest/doctest.h>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/packing.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::ParticleGPU;
using namespace Strata::Tests::VFX;

namespace
{

	constexpr float c_Step = 1.0f / 60.0f;
	const AssetHandle c_Effect = UUID(0xEFFEC7000101ull);

	GPUValue Constant(float value)
	{
		GPUValue result;
		result.Mode = static_cast<uint32_t>(ValueMode::Constant) | (c_NoParameter << 8);
		result.A = value;
		return result;
	}

	// One emitter, one instance and their tables, for the twin's functions.
	struct TwinFixture
	{
		GPUEmitter Emitter;
		GPUEmitterParams Params;
		std::vector<float> Curves;
		std::vector<glm::vec4> Gradients;
		GPUInstance Instance;
		std::array<glm::vec4, c_MaxParameters> Parameters;
		std::vector<GPUCollisionPrimitive> Primitives;
		glm::vec3 Gravity = glm::vec3(0.0f, -9.81f, 0.0f);

		TwinFixture()
		{
			Emitter.Capacity = 64;
			Emitter.Flags = c_EmitterActive;
			Emitter.Seed = 7;
			Params.Simulation.Duration = 1.0f;
			Params.Simulation.Flags = c_SimulationLooping;
			for (GPUValue* value : { &Params.Initial.Lifetime, &Params.Initial.Speed, &Params.Initial.Size, &Params.Initial.SizeY, &Params.Initial.Rotation,
					 &Params.Initial.AngularVelocity, &Params.Initial.Mass })
				*value = Constant(0.0f);
			Params.Initial.Lifetime = Constant(10.0f);
			Params.Initial.Size = Constant(0.2f);
			Params.Initial.Mass = Constant(1.0f);
			Instance.StepSeconds = c_Step;
			Parameters.fill(glm::vec4(1.0f));
		}

		ParticleMath::EmitterView View() const
		{
			ParticleMath::EmitterView view;
			view.Emitter = &Emitter;
			view.Params = &Params;
			view.Curves = Curves.data();
			view.Gradients = Gradients.data();
			view.Index = 3;
			return view;
		}

		ParticleMath::InstanceView InstanceView() const
		{
			ParticleMath::InstanceView view;
			view.Instance = &Instance;
			view.Parameters = Parameters.data();
			view.Primitives = Primitives.data();
			view.PrimitiveCount = static_cast<uint32_t>(Primitives.size());
			view.Gravity = Gravity;
			return view;
		}

		// A live particle at `position` moving at `velocity`.
		GPUParticle MakeParticle(const glm::vec3& position, const glm::vec3& velocity, float lifetime = 10.0f) const
		{
			GPUParticle particle;
			particle.Position = position;
			particle.PreviousPosition = position;
			particle.Velocity = velocity;
			particle.Lifetime = lifetime;
			particle.Size = glm::packHalf2x16(glm::vec2(0.2f));
			particle.ColorRG = glm::packHalf2x16(glm::vec2(1.0f));
			particle.ColorBA = glm::packHalf2x16(glm::vec2(1.0f));
			particle.Emitter = 3;
			return particle;
		}
	};

	// A frame's plan from a new GPU state (which holds no table yet), after `simulatedStep`.
	ParticleSimulation::FramePlan PlanFresh(const ParticleWorld& world, uint64_t simulatedStep)
	{
		ParticleSimulation::Planner planner;
		return planner.Plan(world, simulatedStep, {});
	}

	ParticleInstanceSettings Settings(uint64_t entity = 0x4321)
	{
		ParticleInstanceSettings settings;
		settings.Effect = c_Effect;
		settings.Entity = UUID(entity);
		return settings;
	}

	// An effect of emitters chained by death sub-emitters: emitter i (i > 0) is spawned by emitter i - 1's deaths.
	nlohmann::json MakeChainContent(uint32_t emitters, uint32_t capacity = 64)
	{
		nlohmann::json list = nlohmann::json::array();
		for (uint32_t index = 0; index < emitters; index++)
		{
			nlohmann::json modules = nlohmann::json::array();
			if (index == 0)
				modules.push_back({ { "Type", "Spawn" }, { "Rate", 60 } });
			modules.push_back({ { "Type", "Initial" }, { "Lifetime", 0.05 } });
			if (index + 1 < emitters)
				modules.push_back({ { "Type", "SubEmitters" }, { "Entries", { { { "Trigger", "Death" }, { "Emitter", "E" + std::to_string(index + 1) }, { "Count", 1 } } } } });
			list.push_back({ { "Name", "E" + std::to_string(index) }, { "Capacity", capacity }, { "Simulation", { { "Duration", 1 }, { "Looping", true } } },
				{ "Modules", modules }, { "Renderer", nlohmann::json::object() } });
		}
		return { { "Emitters", list } };
	}

	// Collider shapes from a list, as a physics scene would give them (nearest first is the caller's order).
	class ListCollisionShapes final : public ICollisionShapes
	{
	public:
		std::vector<CollisionShape> Shapes;
		uint32_t Calls = 0;
		uint32_t LastMask = 0;
		glm::vec3 LastCenter = glm::vec3(0.0f);
		glm::vec3 LastHalfExtents = glm::vec3(0.0f);
		bool IgnoreLimit = false; // Return every shape, as a careless provider might

		uint32_t GatherShapes(const glm::vec3& center, const glm::vec3& halfExtents, uint32_t layerMask, uint32_t maxShapes, std::vector<CollisionShape>& outShapes) override
		{
			Calls++;
			LastMask = layerMask;
			LastCenter = center;
			LastHalfExtents = halfExtents;
			uint32_t count = 0;
			for (const CollisionShape& shape : Shapes)
			{
				if ((IgnoreLimit || count < maxShapes) && ((layerMask >> shape.Layer) & 1u) != 0)
				{
					outShapes.push_back(shape);
					count++;
				}
			}
			return count;
		}
	};

}

TEST_SUITE("VFX.Math")
{
	TEST_CASE("Simplex noise's gradients are its derivatives")
	{
		const float h = 1.0e-3f;
		for (int sample = 0; sample < 40; sample++)
		{
			const glm::vec3 point(0.37f * sample - 3.1f, 0.71f * sample + 0.2f, -0.53f * sample + 1.7f);
			const glm::vec4 noise = ParticleMath::SimplexNoise3(point, 11u);
			CHECK(std::abs(noise.w) <= 1.5f);
			for (int axis = 0; axis < 3; axis++)
			{
				glm::vec3 offset(0.0f);
				offset[axis] = h;
				const float derivative = (ParticleMath::SimplexNoise3(point + offset, 11u).w - ParticleMath::SimplexNoise3(point - offset, 11u).w) / (2.0f * h);
				CHECK(noise[axis] == doctest::Approx(derivative).epsilon(0.02).scale(1.0));
			}
			const glm::vec2 flat(point.x, point.z);
			const glm::vec3 noise2 = ParticleMath::SimplexNoise2(flat, 5u);
			CHECK(std::abs(noise2.z) <= 1.5f);
			for (int axis = 0; axis < 2; axis++)
			{
				glm::vec2 offset(0.0f);
				offset[axis] = h;
				const float derivative = (ParticleMath::SimplexNoise2(flat + offset, 5u).z - ParticleMath::SimplexNoise2(flat - offset, 5u).z) / (2.0f * h);
				CHECK(noise2[axis] == doctest::Approx(derivative).epsilon(0.02).scale(1.0));
			}
		}
		// Another seed is another field.
		CHECK(ParticleMath::SimplexNoise3(glm::vec3(0.3f, 0.4f, 0.5f), 1u).w != ParticleMath::SimplexNoise3(glm::vec3(0.3f, 0.4f, 0.5f), 2u).w);
	}

	TEST_CASE("Curl noise flows without sources or sinks")
	{
		const float h = 1.0e-3f;
		for (bool high : { true, false })
		{
			float largest = 0.0f;
			for (int sample = 0; sample < 30; sample++)
			{
				const glm::vec3 point(0.29f * sample - 2.0f, 0.43f * sample + 0.6f, -0.61f * sample + 0.9f);
				float divergence = 0.0f;
				float scale = 0.0f;
				for (int axis = 0; axis < 3; axis++)
				{
					glm::vec3 offset(0.0f);
					offset[axis] = h;
					const float derivative = (ParticleMath::CurlNoise(point + offset, 9u, 2, high)[axis] - ParticleMath::CurlNoise(point - offset, 9u, 2, high)[axis]) / (2.0f * h);
					divergence += derivative;
					scale += std::abs(derivative);
				}
				CHECK(std::abs(divergence) <= 0.02f * scale + 1.0e-2f);
				largest = std::max(largest, glm::length(ParticleMath::CurlNoise(point, 9u, 2, high)));
			}
			CHECK(largest > 0.1f); // It flows
		}
	}

	TEST_CASE("Shapes spawn on and in themselves")
	{
		GPUShape shape;
		shape.Radius = 2.0f;
		shape.Arc = 6.2831853f;
		shape.Angle = 0.3f;
		shape.Length = 1.5f;
		for (uint32_t spawn = 0; spawn < 200; spawn++)
		{
			shape.Shape = static_cast<uint32_t>(ShapeType::Sphere);
			shape.Flags = 0;
			ParticleMath::ShapeSample sample = ParticleMath::SampleShape(shape, 3u, spawn);
			CHECK(glm::length(sample.Position) <= 2.0f + 1.0e-4f);
			CHECK(glm::length(sample.Direction) == doctest::Approx(1.0f).epsilon(1.0e-4));
			shape.Flags = c_ShapeFromSurface;
			sample = ParticleMath::SampleShape(shape, 3u, spawn);
			CHECK(glm::length(sample.Position) == doctest::Approx(2.0f).epsilon(1.0e-4));

			shape.Shape = static_cast<uint32_t>(ShapeType::Hemisphere);
			CHECK(ParticleMath::SampleShape(shape, 3u, spawn).Position.y >= 0.0f);

			shape.Shape = static_cast<uint32_t>(ShapeType::Cone);
			shape.Flags = c_ShapeConeFromBase;
			sample = ParticleMath::SampleShape(shape, 3u, spawn);
			CHECK(sample.Position.y == doctest::Approx(0.0f));
			CHECK(std::acos(std::clamp(sample.Direction.y, -1.0f, 1.0f)) <= 0.3f + 1.0e-4f);
			shape.Flags = 0;
			sample = ParticleMath::SampleShape(shape, 3u, spawn);
			CHECK(sample.Position.y >= -1.0e-5f);
			CHECK(sample.Position.y <= 1.5f + 1.0e-4f);

			shape.Shape = static_cast<uint32_t>(ShapeType::Box);
			shape.Scale = glm::vec3(2.0f, 4.0f, 6.0f);
			sample = ParticleMath::SampleShape(shape, 3u, spawn);
			CHECK(glm::all(glm::lessThanEqual(glm::abs(sample.Position), glm::vec3(1.0f, 2.0f, 3.0f) + 1.0e-5f)));
			shape.Flags = c_ShapeFromSurface;
			sample = ParticleMath::SampleShape(shape, 3u, spawn);
			const glm::vec3 onFace = glm::abs(sample.Position) / glm::vec3(1.0f, 2.0f, 3.0f);
			CHECK(std::max({ onFace.x, onFace.y, onFace.z }) == doctest::Approx(1.0f).epsilon(1.0e-4));
			shape.Scale = glm::vec3(1.0f);

			shape.Shape = static_cast<uint32_t>(ShapeType::Circle);
			shape.Flags = 0;
			sample = ParticleMath::SampleShape(shape, 3u, spawn);
			CHECK(sample.Position.y == doctest::Approx(0.0f));
			CHECK(glm::length(sample.Position) <= 2.0f + 1.0e-4f);

			shape.Shape = static_cast<uint32_t>(ShapeType::Edge);
			sample = ParticleMath::SampleShape(shape, 3u, spawn);
			CHECK(std::abs(sample.Position.x) <= 0.75f + 1.0e-5f);
			CHECK(sample.Position.z == 0.0f);
		}

		// The shape's own transform places and turns it.
		shape.Shape = static_cast<uint32_t>(ShapeType::Point);
		shape.Position = glm::vec3(1.0f, 2.0f, 3.0f);
		const glm::quat turn = glm::angleAxis(1.5707963f, glm::vec3(0.0f, 0.0f, 1.0f));
		shape.Rotation = glm::vec4(turn.x, turn.y, turn.z, turn.w);
		const ParticleMath::ShapeSample sample = ParticleMath::SampleShape(shape, 3u, 0);
		CHECK(sample.Position == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(sample.Direction.x == doctest::Approx(-1.0f));
		CHECK(sample.Direction.y == doctest::Approx(0.0f).scale(1.0));
	}

	TEST_CASE("Rows integrate exactly where they are linear, from their running sums")
	{
		ParticleTableBuilder tables(nullptr);
		const std::array<glm::vec2, 2> line = { glm::vec2(0.0f, 0.0f), glm::vec2(1.0f, 1.0f) };
		const std::array<glm::vec2, 3> bend = { glm::vec2(0.0f, 0.0f), glm::vec2(0.3f, 2.0f), glm::vec2(1.0f, -1.0f) };
		GPUValue flat;
		GPUValue linear;
		GPUValue bent;
		REQUIRE(tables.BakeIntegratedValue(ParticleValue::FromCurve(FloatCurve::Constant(3.0f)), 1.0f, flat, nullptr));
		REQUIRE(tables.BakeIntegratedValue(ParticleValue::FromCurve(FloatCurve::Linear(line)), 1.0f, linear, nullptr));
		REQUIRE(tables.BakeIntegratedValue(ParticleValue::FromCurve(FloatCurve::Linear(bend)), 1.0f, bent, nullptr));
		// Each curve row is followed by its sums: rows 0, 2 and 4.
		REQUIRE(tables.GetCurveRowCount() == 6);
		CHECK((flat.Tables & 0xFFFFu) == 0u);
		CHECK((linear.Tables & 0xFFFFu) == 2u);
		CHECK((bent.Tables & 0xFFFFu) == 4u);
		const float* rows = tables.GetCurveRows().data();
		for (float t : { -1.0f, 0.0f, 0.1f, 0.5f, 0.77f, 1.0f, 2.0f })
		{
			const float clamped = std::clamp(t, 0.0f, 1.0f);
			CHECK(ParticleMath::IntegrateCurveRow(rows, t) == doctest::Approx(3.0f * clamped).epsilon(1.0e-5));
			CHECK(ParticleMath::IntegrateCurveRow(rows + 2 * c_CurveSamples, t) == doctest::Approx(0.5f * clamped * clamped).epsilon(1.0e-4).scale(1.0));

			// The sums give the bits the loop over the samples gave (the values effects had before the rows were summed).
			const float* curve = rows + 4 * c_CurveSamples;
			const float position = clamped * static_cast<float>(c_CurveSamples - 1);
			const uint32_t whole = static_cast<uint32_t>(position);
			float sum = 0.0f;
			for (uint32_t sample = 0; sample < whole; sample++)
				sum += (curve[sample] + curve[sample + 1]) * 0.5f;
			if (whole < c_CurveSamples - 1)
			{
				const float fraction = position - static_cast<float>(whole);
				const float end = curve[whole] + (curve[whole + 1] - curve[whole]) * fraction;
				sum += (curve[whole] + end) * 0.5f * fraction;
			}
			CHECK(ParticleMath::IntegrateCurveRow(curve, t) == sum / static_cast<float>(c_CurveSamples - 1));
		}
		CHECK(ParticleMath::IntegrateValue(linear, 1.0f, 0.0f, rows, nullptr) == doctest::Approx(0.5f).epsilon(1.0e-5));
		CHECK(ParticleMath::IntegrateValue(Constant(2.0f), 0.25f, 0.0f, rows, nullptr) == doctest::Approx(0.5f));
		// NaN parameters integrate from 0 to 0, in both twins (comparisons, not min and max).
		CHECK(ParticleMath::IntegrateCurveRow(rows, std::nanf("")) == 0.0f);
	}

	TEST_CASE("A cycle position survives its 12 bits")
	{
		for (float cycle : { 0.0f, 0.1234f, 0.5f, 0.999f, 1.0f })
		{
			const uint32_t word = 5u | ParticleMath::EncodeCycle(cycle);
			CHECK((word & c_ParticleEmitterMask) == 5u);
			CHECK((word & c_ParticleFlagMask) == 0u);
			CHECK(ParticleMath::DecodeCycle(word) == doctest::Approx(cycle).epsilon(1.0 / 8190.0).scale(1.0));
		}
		GPUSimulation looping;
		looping.Duration = 2.0f;
		looping.Flags = c_SimulationLooping;
		CHECK(ParticleMath::GetCycleParameter(looping, 5.0f) == doctest::Approx(0.5f));
		CHECK(ParticleMath::GetCycleParameter(looping, -0.5f) == doctest::Approx(0.75f));
		GPUSimulation once = looping;
		once.Flags = 0;
		CHECK(ParticleMath::GetCycleParameter(once, 5.0f) == 1.0f);
	}

	TEST_CASE("Gravity moves particles by semi-implicit Euler steps, in world and local space")
	{
		TwinFixture fixture;
		fixture.Params.ModuleFlags = c_ModuleForces;
		fixture.Params.Forces.GravityMultiplier = Constant(1.0f);
		fixture.Params.Forces.Drag = Constant(0.0f);
		GPUParticle particle = fixture.MakeParticle(glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		glm::vec3 position(0.0f);
		glm::vec3 velocity(1.0f, 0.0f, 0.0f);
		for (int step = 0; step < 30; step++)
		{
			ParticleMath::UpdateParticle(particle, fixture.View(), fixture.InstanceView());
			velocity += fixture.Gravity * c_Step;
			position += velocity * c_Step;
		}
		CHECK(glm::length(particle.Position - position) < 1.0e-5f);
		CHECK(glm::length(particle.Velocity - velocity) < 1.0e-5f);
		CHECK(particle.Age == doctest::Approx(30.0f * c_Step));

		// Local space: the effect turned upside down and scaled by 2 sees gravity up, at half the rate in its units.
		fixture.Params.Simulation.Space = static_cast<uint32_t>(SimulationSpace::Local);
		const glm::quat flip = glm::angleAxis(3.14159265f, glm::vec3(0.0f, 0.0f, 1.0f));
		fixture.Instance.Rotation = glm::vec4(flip.x, flip.y, flip.z, flip.w);
		fixture.Instance.Scale = glm::vec3(2.0f);
		GPUParticle local = fixture.MakeParticle(glm::vec3(0.0f), glm::vec3(0.0f));
		ParticleMath::UpdateParticle(local, fixture.View(), fixture.InstanceView());
		CHECK(local.Velocity.y == doctest::Approx(9.81f * 0.5f * c_Step).epsilon(1.0e-4));

		// Drag takes speed away exponentially.
		fixture.Params.Simulation.Space = 0;
		fixture.Instance.Rotation = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		fixture.Instance.Scale = glm::vec3(1.0f);
		fixture.Params.Forces.GravityMultiplier = Constant(0.0f);
		fixture.Params.Forces.Drag = Constant(2.0f);
		GPUParticle dragged = fixture.MakeParticle(glm::vec3(0.0f), glm::vec3(3.0f, 0.0f, 0.0f));
		for (int step = 0; step < 60; step++)
			ParticleMath::UpdateParticle(dragged, fixture.View(), fixture.InstanceView());
		CHECK(dragged.Velocity.x == doctest::Approx(3.0f * std::exp(-2.0f)).epsilon(1.0e-4));
	}

	TEST_CASE("Particles die at their lifetime, flag it for one step, and spawns become born at their first update")
	{
		TwinFixture fixture;
		GPUParticle particle = fixture.MakeParticle(glm::vec3(0.0f), glm::vec3(0.0f), 2.5f * c_Step);
		particle.Emitter |= c_ParticleSpawned;
		ParticleMath::UpdateParticle(particle, fixture.View(), fixture.InstanceView());
		CHECK((particle.Emitter & c_ParticleFlagMask) == c_ParticleBorn);
		ParticleMath::UpdateParticle(particle, fixture.View(), fixture.InstanceView());
		CHECK((particle.Emitter & c_ParticleFlagMask) == 0u);
		ParticleMath::UpdateParticle(particle, fixture.View(), fixture.InstanceView());
		CHECK((particle.Emitter & c_ParticleFlagMask) == c_ParticleDied);
		CHECK((particle.Emitter & c_ParticleEmitterMask) == 3u);
		const glm::vec3 deathPlace = particle.Position;
		ParticleMath::UpdateParticle(particle, fixture.View(), fixture.InstanceView());
		CHECK((particle.Emitter & c_ParticleFlagMask) == 0u);
		CHECK(particle.Position == deathPlace);

		// World space particles follow the instance's origin; paused instances (no step time) keep them still.
		GPUParticle world = fixture.MakeParticle(glm::vec3(5.0f, 0.0f, 0.0f), glm::vec3(0.0f));
		fixture.Instance.OriginShift = glm::vec3(1.0f, 0.0f, 0.0f);
		ParticleMath::UpdateParticle(world, fixture.View(), fixture.InstanceView());
		CHECK(world.Position == glm::vec3(4.0f, 0.0f, 0.0f));
		fixture.Instance.OriginShift = glm::vec3(0.0f);
		fixture.Instance.StepSeconds = 0.0f;
		const float age = world.Age;
		ParticleMath::UpdateParticle(world, fixture.View(), fixture.InstanceView());
		CHECK(world.Age == age);
	}

	TEST_CASE("A step that stands still keeps a new spawn's flag for the step that moves")
	{
		TwinFixture fixture;
		GPUParticle particle = fixture.MakeParticle(glm::vec3(0.0f), glm::vec3(0.0f));
		particle.Emitter |= c_ParticleSpawned;
		// Paused in the step after its spawn: no Birth yet (event passes skip paused instances), the spawn flag stays.
		fixture.Instance.StepSeconds = 0.0f;
		ParticleMath::UpdateParticle(particle, fixture.View(), fixture.InstanceView());
		CHECK((particle.Emitter & c_ParticleFlagMask) == c_ParticleSpawned);
		ParticleMath::UpdateParticle(particle, fixture.View(), fixture.InstanceView());
		CHECK((particle.Emitter & c_ParticleFlagMask) == c_ParticleSpawned);
		// The first step that moves makes it born; other flags never outlive a still step.
		fixture.Instance.StepSeconds = c_Step;
		ParticleMath::UpdateParticle(particle, fixture.View(), fixture.InstanceView());
		CHECK((particle.Emitter & c_ParticleFlagMask) == c_ParticleBorn);
		particle.Emitter |= c_ParticleCollided;
		fixture.Instance.StepSeconds = 0.0f;
		ParticleMath::UpdateParticle(particle, fixture.View(), fixture.InstanceView());
		CHECK((particle.Emitter & c_ParticleFlagMask) == 0u);
	}

	TEST_CASE("World space noise is fixed in the world wherever the origin is; local space noise moves with the effect")
	{
		TwinFixture fixture;
		fixture.Gravity = glm::vec3(0.0f);
		fixture.Params.ModuleFlags = c_ModuleNoise;
		fixture.Params.Noise.Strength = Constant(4.0f);
		fixture.Params.Noise.Frequency = 0.7f;
		fixture.Params.Noise.Octaves = 2;
		const glm::vec3 place(1.3f, -0.4f, 2.2f);
		const glm::vec3 origin(37.0f, 0.0f, -12.0f);

		// The same world place: relative to an origin at the anchor, and relative to an origin 37 m away.
		GPUParticle atAnchor = fixture.MakeParticle(place, glm::vec3(0.0f));
		ParticleMath::UpdateParticle(atAnchor, fixture.View(), fixture.InstanceView());
		GPUParticle moved = fixture.MakeParticle(place - origin, glm::vec3(0.0f));
		ParticleMath::InstanceView away = fixture.InstanceView();
		away.NoiseOffset = origin;
		ParticleMath::UpdateParticle(moved, fixture.View(), away);
		CHECK(glm::length(atAnchor.Velocity) > 1.0e-3f);
		CHECK(glm::length(atAnchor.Velocity - moved.Velocity) < 1.0e-5f);

		// Local space particles sample at their place in the effect: the offset does not apply.
		fixture.Params.Simulation.Space = static_cast<uint32_t>(SimulationSpace::Local);
		GPUParticle local = fixture.MakeParticle(place, glm::vec3(0.0f));
		ParticleMath::UpdateParticle(local, fixture.View(), away);
		CHECK(glm::length(local.Velocity - atAnchor.Velocity) < 1.0e-5f);
	}

	TEST_CASE("Planes and collider primitives stop, bounce and kill particles")
	{
		TwinFixture fixture;
		fixture.Params.ModuleFlags = c_ModuleCollision;
		fixture.Params.Collision.Flags = c_CollisionPlanes;
		fixture.Params.Collision.PlaneCount = 1;
		fixture.Params.Collision.PlaneWorldMask = 1u;
		fixture.Params.Collision.Planes[0] = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f); // y >= 0, world space
		fixture.Params.Collision.Bounce = Constant(0.5f);
		fixture.Params.Collision.Friction = 0.0f;
		fixture.Params.Collision.RadiusScale = 1.0f;
		GPUParticle particle = fixture.MakeParticle(glm::vec3(0.0f, 0.05f, 0.0f), glm::vec3(2.0f, -6.0f, 0.0f));
		ParticleMath::UpdateParticle(particle, fixture.View(), fixture.InstanceView());
		CHECK((particle.Emitter & c_ParticleCollided) != 0u);
		CHECK(particle.Position.y == doctest::Approx(0.1f).epsilon(1.0e-3)); // Its radius (size 0.2 as a half float, halved) above the plane
		CHECK(particle.Velocity.y == doctest::Approx(3.0f));
		CHECK(particle.Velocity.x == doctest::Approx(2.0f));

		// The plane is world space: an instance origin above it moves it in the particle's terms.
		fixture.Instance.Origin = glm::vec3(0.0f, 10.0f, 0.0f);
		GPUParticle above = fixture.MakeParticle(glm::vec3(0.0f, -9.95f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f));
		ParticleMath::UpdateParticle(above, fixture.View(), fixture.InstanceView());
		CHECK(above.Position.y == doctest::Approx(-9.9f).epsilon(1.0e-4));
		fixture.Instance.Origin = glm::vec3(0.0f);

		// Primitives on a layer the mask accepts: a sphere pushes out along its normal, a box through its nearest face.
		fixture.Params.Collision.Flags = c_CollisionPrimitives;
		fixture.Params.Collision.LayerMask = 1u << 2;
		GPUCollisionPrimitive sphere;
		sphere.Kind = static_cast<uint32_t>(CollisionPrimitiveKind::Sphere);
		sphere.Center = glm::vec3(0.0f, 0.0f, 0.0f);
		sphere.Radius = 1.0f;
		sphere.Layer = 2;
		fixture.Primitives = { sphere };
		GPUParticle inside = fixture.MakeParticle(glm::vec3(0.0f, 0.9f, 0.0f), glm::vec3(0.0f));
		ParticleMath::UpdateParticle(inside, fixture.View(), fixture.InstanceView());
		CHECK(inside.Position.y == doctest::Approx(1.1f).epsilon(1.0e-4));
		fixture.Primitives[0].Layer = 3; // Not in the mask
		GPUParticle ignored = fixture.MakeParticle(glm::vec3(0.0f, 0.9f, 0.0f), glm::vec3(0.0f));
		ParticleMath::UpdateParticle(ignored, fixture.View(), fixture.InstanceView());
		CHECK(ignored.Position.y == doctest::Approx(0.9f));
		GPUCollisionPrimitive box;
		box.Kind = static_cast<uint32_t>(CollisionPrimitiveKind::Box);
		box.Center = glm::vec3(5.0f, 0.0f, 0.0f);
		box.HalfExtents = glm::vec3(1.0f, 2.0f, 3.0f);
		box.Layer = 2;
		fixture.Primitives = { box };
		GPUParticle inBox = fixture.MakeParticle(glm::vec3(5.95f, 0.0f, 0.0f), glm::vec3(-1.0f, 0.0f, 0.0f));
		ParticleMath::UpdateParticle(inBox, fixture.View(), fixture.InstanceView());
		CHECK(inBox.Position.x == doctest::Approx(6.1f).epsilon(1.0e-4));
		CHECK(inBox.Velocity.x == doctest::Approx(0.5f));

		// Killed on collision: the lifetime ends at the particle's age (it dies at the next update).
		fixture.Params.Collision.Flags = c_CollisionPrimitives | c_CollisionKill;
		GPUParticle killed = fixture.MakeParticle(glm::vec3(5.95f, 0.0f, 0.0f), glm::vec3(-1.0f, 0.0f, 0.0f));
		ParticleMath::UpdateParticle(killed, fixture.View(), fixture.InstanceView());
		CHECK((killed.Emitter & c_ParticleDied) != 0u);
		CHECK(killed.Lifetime == killed.Age);
	}

	TEST_CASE("Capsules push out from their axis and caps, turned boxes through their turned faces")
	{
		TwinFixture fixture;
		fixture.Params.ModuleFlags = c_ModuleCollision;
		fixture.Params.Collision.Flags = c_CollisionPrimitives;
		fixture.Params.Collision.Bounce = Constant(0.5f);
		fixture.Params.Collision.RadiusScale = 1.0f;
		const float radius = glm::unpackHalf2x16(glm::packHalf2x16(glm::vec2(0.2f))).x * 0.5f;

		// An upright capsule: its side pushes out sideways, its cap upwards.
		GPUCollisionPrimitive capsule;
		capsule.Kind = static_cast<uint32_t>(CollisionPrimitiveKind::Capsule);
		capsule.Radius = 0.5f;
		capsule.HalfHeight = 1.0f;
		fixture.Primitives = { capsule };
		GPUParticle side = fixture.MakeParticle(glm::vec3(0.55f, 0.5f, 0.0f), glm::vec3(0.0f));
		ParticleMath::UpdateParticle(side, fixture.View(), fixture.InstanceView());
		CHECK((side.Emitter & c_ParticleCollided) != 0u);
		CHECK(side.Position.x == doctest::Approx(0.5f + radius).epsilon(1.0e-5));
		CHECK(side.Position.y == doctest::Approx(0.5f));
		GPUParticle cap = fixture.MakeParticle(glm::vec3(0.0f, 1.55f, 0.0f), glm::vec3(0.0f));
		ParticleMath::UpdateParticle(cap, fixture.View(), fixture.InstanceView());
		CHECK(cap.Position.y == doctest::Approx(1.5f + radius).epsilon(1.0e-5));

		// Lying along X (turned a quarter about Z): a particle above its middle goes up, one beyond its end goes along X.
		const glm::quat lying = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f));
		fixture.Primitives[0].Rotation = glm::vec4(lying.x, lying.y, lying.z, lying.w);
		GPUParticle above = fixture.MakeParticle(glm::vec3(0.8f, 0.55f, 0.0f), glm::vec3(0.0f));
		ParticleMath::UpdateParticle(above, fixture.View(), fixture.InstanceView());
		CHECK(above.Position.x == doctest::Approx(0.8f).epsilon(1.0e-5));
		CHECK(above.Position.y == doctest::Approx(0.5f + radius).epsilon(1.0e-5));
		GPUParticle beyond = fixture.MakeParticle(glm::vec3(-1.55f, 0.0f, 0.0f), glm::vec3(0.0f));
		ParticleMath::UpdateParticle(beyond, fixture.View(), fixture.InstanceView());
		CHECK(beyond.Position.x == doctest::Approx(-1.5f - radius).epsilon(1.0e-5));
		CHECK(std::abs(beyond.Position.y) < 1.0e-5f);

		// A box turned 45 degrees about Y: pushed out along its turned X face, the normal speed reversed and halved.
		const glm::quat turned = glm::angleAxis(glm::quarter_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::vec3 axis = turned * glm::vec3(1.0f, 0.0f, 0.0f);
		GPUCollisionPrimitive box;
		box.Kind = static_cast<uint32_t>(CollisionPrimitiveKind::Box);
		box.Rotation = glm::vec4(turned.x, turned.y, turned.z, turned.w);
		box.HalfExtents = glm::vec3(1.0f);
		fixture.Primitives = { box };
		GPUParticle inBox = fixture.MakeParticle(axis * 0.95f, axis * -2.0f);
		ParticleMath::UpdateParticle(inBox, fixture.View(), fixture.InstanceView());
		CHECK(glm::length(inBox.Position - axis * (1.0f + radius)) < 1.0e-5f);
		CHECK(glm::length(inBox.Velocity - axis) < 1.0e-5f);
	}

	TEST_CASE("Planes of the effect's frame turn and scale with it; local particles collide in the world and come back")
	{
		TwinFixture fixture;
		fixture.Params.ModuleFlags = c_ModuleCollision;
		fixture.Params.Collision.Flags = c_CollisionPlanes;
		fixture.Params.Collision.PlaneCount = 1;
		fixture.Params.Collision.Bounce = Constant(0.0f);
		fixture.Params.Collision.RadiusScale = 1.0f;
		const float radius = glm::unpackHalf2x16(glm::packHalf2x16(glm::vec2(0.2f))).x * 0.5f;

		// The plane y >= 1 of an effect turned a quarter about Z (its +Y is world -X) and stretched 2 along its Y: in the
		// world it is x <= -2, so a world space particle at x = -1.95 is pushed out to -2 - radius.
		fixture.Params.Collision.PlaneWorldMask = 0u;
		fixture.Params.Collision.Planes[0] = glm::vec4(0.0f, 1.0f, 0.0f, -1.0f);
		const glm::quat quarter = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f));
		fixture.Instance.Rotation = glm::vec4(quarter.x, quarter.y, quarter.z, quarter.w);
		fixture.Instance.Scale = glm::vec3(1.0f, 2.0f, 1.0f);
		GPUParticle world = fixture.MakeParticle(glm::vec3(-1.95f, 0.3f, 0.0f), glm::vec3(0.0f));
		ParticleMath::UpdateParticle(world, fixture.View(), fixture.InstanceView());
		CHECK((world.Emitter & c_ParticleCollided) != 0u);
		CHECK(world.Position.x == doctest::Approx(-2.0f - radius).epsilon(1.0e-5));
		CHECK(world.Position.y == doctest::Approx(0.3f).epsilon(1.0e-5));

		// A local space particle of an effect turned upside down and scaled by 2 meets the world's ground y >= 0: its
		// world place (0, 0.04, 0) goes up to the radius, and back in the effect's units that is -radius / 2.
		fixture.Params.Collision.PlaneWorldMask = 1u;
		fixture.Params.Collision.Planes[0] = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
		fixture.Params.Simulation.Space = static_cast<uint32_t>(SimulationSpace::Local);
		const glm::quat flip = glm::angleAxis(glm::pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f));
		fixture.Instance.Rotation = glm::vec4(flip.x, flip.y, flip.z, flip.w);
		fixture.Instance.Scale = glm::vec3(2.0f);
		GPUParticle local = fixture.MakeParticle(glm::vec3(0.0f, -0.02f, 0.0f), glm::vec3(0.0f));
		ParticleMath::UpdateParticle(local, fixture.View(), fixture.InstanceView());
		CHECK((local.Emitter & c_ParticleCollided) != 0u);
		CHECK(local.Position.y == doctest::Approx(-radius * 0.5f).epsilon(1.0e-5));
		CHECK(std::abs(local.Position.x) < 1.0e-5f);
	}

	TEST_CASE("Collisions take friction, lifetime and slow particles")
	{
		TwinFixture fixture;
		fixture.Params.ModuleFlags = c_ModuleCollision;
		fixture.Params.Collision.Flags = c_CollisionPlanes;
		fixture.Params.Collision.PlaneCount = 1;
		fixture.Params.Collision.PlaneWorldMask = 1u;
		fixture.Params.Collision.Planes[0] = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
		fixture.Params.Collision.RadiusScale = 1.0f;

		// Friction 0.5 on a grazing hit halves the tangential speed; bounce 0 stops the normal one.
		fixture.Params.Collision.Bounce = Constant(0.0f);
		fixture.Params.Collision.Friction = 0.5f;
		GPUParticle grazing = fixture.MakeParticle(glm::vec3(0.0f, 0.05f, 0.0f), glm::vec3(4.0f, -1.0f, 0.0f));
		ParticleMath::UpdateParticle(grazing, fixture.View(), fixture.InstanceView());
		CHECK(glm::length(grazing.Velocity - glm::vec3(2.0f, 0.0f, 0.0f)) < 1.0e-5f);
		CHECK(grazing.Lifetime == 10.0f);

		// Lifetime loss 0.25 leaves three quarters.
		fixture.Params.Collision.Friction = 0.0f;
		fixture.Params.Collision.LifetimeLoss = 0.25f;
		GPUParticle aging = fixture.MakeParticle(glm::vec3(0.0f, 0.05f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f));
		ParticleMath::UpdateParticle(aging, fixture.View(), fixture.InstanceView());
		CHECK(aging.Lifetime == doctest::Approx(7.5f));

		// Slower than 1 m/s after the hit: it dies; faster ones live on.
		fixture.Params.Collision.LifetimeLoss = 0.0f;
		fixture.Params.Collision.Bounce = Constant(0.5f);
		fixture.Params.Collision.KillBelowSpeed = 1.0f;
		GPUParticle slow = fixture.MakeParticle(glm::vec3(0.0f, 0.05f, 0.0f), glm::vec3(0.0f, -0.5f, 0.0f));
		ParticleMath::UpdateParticle(slow, fixture.View(), fixture.InstanceView());
		CHECK(slow.Velocity.y == doctest::Approx(0.25f));
		CHECK(slow.Lifetime == slow.Age);
		GPUParticle fast = fixture.MakeParticle(glm::vec3(0.0f, 0.05f, 0.0f), glm::vec3(0.0f, -6.0f, 0.0f));
		ParticleMath::UpdateParticle(fast, fixture.View(), fixture.InstanceView());
		CHECK(fast.Velocity.y == doctest::Approx(3.0f));
		CHECK(fast.Lifetime == 10.0f);
	}

	TEST_CASE("Velocity over life: linear in its space, orbital about the effect, radial, and the speed limit")
	{
		TwinFixture fixture;
		fixture.Params.ModuleFlags = c_ModuleVelocity;
		for (GPUValue* value : { &fixture.Params.Velocity.LinearX, &fixture.Params.Velocity.LinearY, &fixture.Params.Velocity.LinearZ,
				 &fixture.Params.Velocity.OrbitalX, &fixture.Params.Velocity.OrbitalY, &fixture.Params.Velocity.OrbitalZ, &fixture.Params.Velocity.Radial,
				 &fixture.Params.Velocity.SpeedLimit })
			*value = Constant(0.0f);

		// Orbital: a quarter turn per second about Y takes (1, 0, 0) to (0, 0, -1) in a second of steps, without speed.
		fixture.Params.Velocity.OrbitalY = Constant(glm::half_pi<float>());
		GPUParticle orbiting = fixture.MakeParticle(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f));
		for (int step = 0; step < 60; step++)
			ParticleMath::UpdateParticle(orbiting, fixture.View(), fixture.InstanceView());
		CHECK(glm::length(orbiting.Position - glm::vec3(0.0f, 0.0f, -1.0f)) < 1.0e-4f);
		CHECK(orbiting.Velocity == glm::vec3(0.0f));
		fixture.Params.Velocity.OrbitalY = Constant(0.0f);

		// Radial: 1 m/s away from the center moves a particle out by one step's length.
		fixture.Params.Velocity.Radial = Constant(1.0f);
		GPUParticle radial = fixture.MakeParticle(glm::vec3(2.0f, 0.0f, 0.0f), glm::vec3(0.0f));
		ParticleMath::UpdateParticle(radial, fixture.View(), fixture.InstanceView());
		CHECK(radial.Position.x == doctest::Approx(2.0f + c_Step).epsilon(1.0e-6));
		fixture.Params.Velocity.Radial = Constant(0.0f);

		// Linear in the effect's space: X of an effect turned a quarter about Y is world -Z.
		fixture.Params.Velocity.LinearX = Constant(1.0f);
		fixture.Params.Velocity.Space = static_cast<uint32_t>(SimulationSpace::Local);
		const glm::quat quarter = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
		fixture.Instance.Rotation = glm::vec4(quarter.x, quarter.y, quarter.z, quarter.w);
		GPUParticle linear = fixture.MakeParticle(glm::vec3(0.0f), glm::vec3(0.0f));
		ParticleMath::UpdateParticle(linear, fixture.View(), fixture.InstanceView());
		CHECK(glm::length(linear.Position - glm::vec3(0.0f, 0.0f, -c_Step)) < 1.0e-6f);
		fixture.Params.Velocity.Space = 0;
		GPUParticle linearWorld = fixture.MakeParticle(glm::vec3(0.0f), glm::vec3(0.0f));
		ParticleMath::UpdateParticle(linearWorld, fixture.View(), fixture.InstanceView());
		CHECK(glm::length(linearWorld.Position - glm::vec3(c_Step, 0.0f, 0.0f)) < 1.0e-6f);
		fixture.Params.Velocity.LinearX = Constant(0.0f);
		fixture.Instance.Rotation = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);

		// A limit of 2 with Dampen 0.5 removes half the excess: 4 m/s becomes 3.
		fixture.Params.Velocity.Flags = c_VelocityLimit;
		fixture.Params.Velocity.SpeedLimit = Constant(2.0f);
		fixture.Params.Velocity.Dampen = 0.5f;
		GPUParticle limited = fixture.MakeParticle(glm::vec3(0.0f), glm::vec3(4.0f, 0.0f, 0.0f));
		ParticleMath::UpdateParticle(limited, fixture.View(), fixture.InstanceView());
		CHECK(limited.Velocity.x == doctest::Approx(3.0f));
		CHECK(limited.Position.x == doctest::Approx(3.0f * c_Step));
	}

	TEST_CASE("Forces in the effect's space turn with it, and drag by size goes with size squared over mass")
	{
		TwinFixture fixture;
		fixture.Params.ModuleFlags = c_ModuleForces;
		fixture.Params.Forces.GravityMultiplier = Constant(0.0f);
		fixture.Params.Forces.Drag = Constant(0.0f);
		fixture.Params.Forces.Force = glm::vec3(1.0f, 0.0f, 0.0f);
		fixture.Params.Forces.Space = static_cast<uint32_t>(SimulationSpace::Local);
		const glm::quat quarter = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
		fixture.Instance.Rotation = glm::vec4(quarter.x, quarter.y, quarter.z, quarter.w);
		GPUParticle pushed = fixture.MakeParticle(glm::vec3(0.0f), glm::vec3(0.0f));
		ParticleMath::UpdateParticle(pushed, fixture.View(), fixture.InstanceView());
		CHECK(glm::length(pushed.Velocity - glm::vec3(0.0f, 0.0f, -c_Step)) < 1.0e-6f);
		fixture.Params.Forces.Space = 0;
		GPUParticle pushedWorld = fixture.MakeParticle(glm::vec3(0.0f), glm::vec3(0.0f));
		ParticleMath::UpdateParticle(pushedWorld, fixture.View(), fixture.InstanceView());
		CHECK(glm::length(pushedWorld.Velocity - glm::vec3(c_Step, 0.0f, 0.0f)) < 1.0e-6f);

		// Drag 2 by size: size 0.2 and mass 0.5 give 2 * 0.04 / 0.5 per second.
		fixture.Params.Forces.Force = glm::vec3(0.0f);
		fixture.Params.Forces.Drag = Constant(2.0f);
		fixture.Params.Forces.Flags = c_ForcesDragBySize;
		fixture.Params.Initial.Mass = Constant(0.5f);
		const float size = glm::unpackHalf2x16(glm::packHalf2x16(glm::vec2(0.2f))).x;
		GPUParticle dragged = fixture.MakeParticle(glm::vec3(0.0f), glm::vec3(3.0f, 0.0f, 0.0f));
		ParticleMath::UpdateParticle(dragged, fixture.View(), fixture.InstanceView());
		CHECK(dragged.Velocity.x == doctest::Approx(3.0f * std::exp(-2.0f * size * size / 0.5f * c_Step)).epsilon(1.0e-6));
	}

	TEST_CASE("Noise pushes by its curl times its strength, as speed or as displacement by its share")
	{
		TwinFixture fixture;
		fixture.Params.ModuleFlags = c_ModuleNoise;
		fixture.Params.Noise.Strength = Constant(3.0f);
		fixture.Params.Noise.Frequency = 0.5f;
		fixture.Params.Noise.Octaves = 2;
		const glm::vec3 place(0.7f, 1.1f, -0.3f);
		const glm::vec3 curl = ParticleMath::CurlNoise(place * 0.5f, fixture.Emitter.Seed, 2, false);
		REQUIRE(glm::length(curl) > 1.0e-3f);

		// All of it as displacement: the velocity stays, the particle moves by curl * strength * step besides.
		fixture.Params.Noise.PositionAmount = 1.0f;
		GPUParticle displaced = fixture.MakeParticle(place, glm::vec3(1.0f, 0.0f, 0.0f));
		ParticleMath::UpdateParticle(displaced, fixture.View(), fixture.InstanceView());
		CHECK(displaced.Velocity == glm::vec3(1.0f, 0.0f, 0.0f));
		CHECK(glm::length(displaced.Position - (place + glm::vec3(c_Step, 0.0f, 0.0f) + curl * (3.0f * c_Step))) < 1.0e-6f);

		// All of it as a force: the velocity takes curl * strength * step, and the position moves by the new velocity.
		fixture.Params.Noise.PositionAmount = 0.0f;
		GPUParticle forced = fixture.MakeParticle(place, glm::vec3(1.0f, 0.0f, 0.0f));
		ParticleMath::UpdateParticle(forced, fixture.View(), fixture.InstanceView());
		const glm::vec3 velocity = glm::vec3(1.0f, 0.0f, 0.0f) + curl * (3.0f * c_Step);
		CHECK(glm::length(forced.Velocity - velocity) < 1.0e-6f);
		CHECK(glm::length(forced.Position - (place + velocity * c_Step)) < 1.0e-6f);

		// High quality is the full 3D curl.
		fixture.Params.Noise.Quality = static_cast<uint32_t>(NoiseQuality::High);
		fixture.Params.Noise.PositionAmount = 1.0f;
		const glm::vec3 high = ParticleMath::CurlNoise(place * 0.5f, fixture.Emitter.Seed, 2, true);
		GPUParticle highQuality = fixture.MakeParticle(place, glm::vec3(0.0f));
		ParticleMath::UpdateParticle(highQuality, fixture.View(), fixture.InstanceView());
		CHECK(glm::length(highQuality.Position - (place + high * (3.0f * c_Step))) < 1.0e-6f);
	}

	TEST_CASE("Color over life is the gradient times the alpha curve; size over life scales each axis")
	{
		TwinFixture fixture;
		fixture.Params.ModuleFlags = c_ModuleColorOverLife | c_ModuleSizeOverLife;
		// A gradient from red to blue and an alpha curve from 1 to 0, sampled across their rows.
		fixture.Gradients.resize(c_CurveSamples);
		fixture.Curves.resize(c_CurveSamples);
		for (uint32_t sample = 0; sample < c_CurveSamples; sample++)
		{
			const float t = static_cast<float>(sample) / static_cast<float>(c_CurveSamples - 1);
			fixture.Gradients[sample] = glm::vec4(1.0f - t, 0.0f, t, 1.0f);
			fixture.Curves[sample] = 1.0f - t;
		}
		fixture.Params.ColorOverLife.Color.Mode = static_cast<uint32_t>(ColorMode::Gradient);
		fixture.Params.ColorOverLife.Color.Table = 0;
		fixture.Params.ColorOverLife.Alpha.Mode = static_cast<uint32_t>(ValueMode::Curve) | (c_NoParameter << 8);
		fixture.Params.ColorOverLife.Alpha.Tables = 0u | (c_NoRow << 16);
		fixture.Params.SizeOverLife.Size = Constant(2.0f);
		fixture.Params.SizeOverLife.SizeY = Constant(3.0f);

		GPUParticle particle = fixture.MakeParticle(glm::vec3(0.0f), glm::vec3(0.0f));
		particle.Age = 5.0f; // Half its life
		particle.ColorRG = glm::packHalf2x16(glm::vec2(1.0f, 1.0f));
		particle.ColorBA = glm::packHalf2x16(glm::vec2(0.5f, 1.0f));
		const glm::vec4 color = ParticleMath::GetParticleColor(particle, fixture.View(), fixture.InstanceView());
		CHECK(color.r == doctest::Approx(0.5f));
		CHECK(color.g == doctest::Approx(0.0f));
		CHECK(color.b == doctest::Approx(0.25f));
		CHECK(color.a == doctest::Approx(0.5f));

		// One scale for both axes, then separate axes.
		const float size = glm::unpackHalf2x16(glm::packHalf2x16(glm::vec2(0.2f))).x;
		glm::vec2 scaled = ParticleMath::GetParticleSize(particle, fixture.View(), fixture.InstanceView());
		CHECK(scaled.x == doctest::Approx(size * 2.0f));
		CHECK(scaled.y == doctest::Approx(size * 2.0f));
		fixture.Params.SizeOverLife.Flags = c_SizeSeparateAxes;
		scaled = ParticleMath::GetParticleSize(particle, fixture.View(), fixture.InstanceView());
		CHECK(scaled.x == doctest::Approx(size * 2.0f));
		CHECK(scaled.y == doctest::Approx(size * 3.0f));
	}

	TEST_CASE("Spawns sit along the emitter's path and age by the rest of the step")
	{
		TwinFixture fixture;
		fixture.Params.Initial.Speed = Constant(2.0f);
		GPUSpawnRecord record;
		record.Emitter = 3;
		record.FirstSpawn = 40;
		record.Count = 3;
		record.FirstOffset = 0.25f;
		record.OffsetStep = 0.25f;
		record.Start.Position = glm::vec3(0.0f);
		record.End.Position = glm::vec3(4.0f, 0.0f, 0.0f);
		for (uint32_t index = 0; index < 3; index++)
		{
			const GPUParticle particle = ParticleMath::SpawnParticle(record, index, fixture.View(), fixture.InstanceView());
			const float offset = 0.25f * static_cast<float>(index + 1);
			CHECK(particle.SpawnIndex == 40 + index);
			CHECK(particle.Age == doctest::Approx((1.0f - offset) * c_Step));
			// Up (the default direction) at 2 m/s for the rest of the step.
			CHECK(particle.Position.x == doctest::Approx(4.0f * offset));
			CHECK(particle.Position.y == doctest::Approx(2.0f * (1.0f - offset) * c_Step));
			CHECK((particle.Emitter & c_ParticleFlagMask) == c_ParticleSpawned);
			CHECK((particle.Emitter & c_ParticleEmitterMask) == 3u);
		}

		// A burst at the step's end is new; one long before the step (prewarm) is aged in sub-steps and may be dead.
		record.Burst = 1;
		record.FirstOffset = 1.0f;
		CHECK(ParticleMath::SpawnParticle(record, 0, fixture.View(), fixture.InstanceView()).Age == 0.0f);
		record.FirstOffset = -100.0f;
		const GPUParticle old = ParticleMath::SpawnParticle(record, 0, fixture.View(), fixture.InstanceView());
		CHECK(old.Age == doctest::Approx(101.0f * c_Step).epsilon(1.0e-4));
		CHECK(old.Position.y == doctest::Approx(2.0f * 101.0f * c_Step).epsilon(1.0e-4));
		record.FirstOffset = -1000.0f;
		const GPUParticle dead = ParticleMath::SpawnParticle(record, 0, fixture.View(), fixture.InstanceView());
		CHECK(dead.Age >= dead.Lifetime);
		CHECK((dead.Emitter & c_ParticleFlagMask) == 0u);
	}

	TEST_CASE("Slow spins keep turning in half floats")
	{
		TwinFixture fixture;
		fixture.Params.Initial.Rotation = Constant(6.0f);
		fixture.Params.Initial.AngularVelocity = Constant(0.05f);
		fixture.Params.Initial.Lifetime = Constant(100.0f);
		GPUSpawnRecord record;
		record.Count = 1;
		record.FirstOffset = 1.0f;
		GPUParticle particle = ParticleMath::SpawnParticle(record, 0, fixture.View(), fixture.InstanceView());
		for (int step = 0; step < 600; step++)
			ParticleMath::UpdateParticle(particle, fixture.View(), fixture.InstanceView());
		// 6 + 0.05 * 10 s wraps past 2 pi.
		const float expected = std::fmod(6.0f + 0.5f, 6.2831853f);
		CHECK(glm::unpackHalf2x16(particle.Rotation).x == doctest::Approx(expected).epsilon(2.0e-3));
		CHECK(ParticleMath::GetParticleAngle(particle, fixture.View(), fixture.InstanceView()) == doctest::Approx(expected).epsilon(1.0e-4));

		// The rotation over life adds its integral.
		fixture.Params.ModuleFlags = c_ModuleRotationOverLife;
		fixture.Params.RotationOverLife.AngularVelocity = Constant(1.0f);
		CHECK(ParticleMath::GetParticleAngle(particle, fixture.View(), fixture.InstanceView()) == doctest::Approx(std::fmod(expected + 10.0f, 6.2831853f)).epsilon(1.0e-4));
	}

	TEST_CASE("Sub-emitter events follow their parent's flags and probability, and children inherit")
	{
		TwinFixture fixture;
		fixture.Params.ModuleFlags = c_ModuleSubEmitters | c_ModuleSizeOverLife;
		fixture.Params.SizeOverLife.Size = Constant(2.0f);
		fixture.Params.SubEmitters.Count = 2;
		fixture.Params.SubEmitters.Entries[0].Trigger = static_cast<uint32_t>(SubEmitterTrigger::Birth);
		fixture.Params.SubEmitters.Entries[0].Count = 3;
		fixture.Params.SubEmitters.Entries[1].Trigger = static_cast<uint32_t>(SubEmitterTrigger::Death);
		fixture.Params.SubEmitters.Entries[1].Count = 2;
		fixture.Params.SubEmitters.Entries[1].Flags = c_InheritSize;
		fixture.Params.SubEmitters.Entries[1].InheritVelocity = 1.0f;
		GPUParticle parent = fixture.MakeParticle(glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(0.0f, 4.0f, 0.0f));
		CHECK(ParticleMath::CountChildren(parent, fixture.View(), 0) == 0u);
		parent.Emitter |= c_ParticleBorn;
		CHECK(ParticleMath::CountChildren(parent, fixture.View(), 0) == 3u);
		CHECK(ParticleMath::CountChildren(parent, fixture.View(), 1) == 0u);
		CHECK(ParticleMath::CountChildren(parent, fixture.View(), 2) == 0u);
		parent.Emitter = (parent.Emitter & ~c_ParticleFlagMask) | c_ParticleDied;
		CHECK(ParticleMath::CountChildren(parent, fixture.View(), 1) == 2u);

		// Half the parents start children at probability one half, the same ones every time.
		fixture.Params.SubEmitters.Entries[1].Probability = 0.5f;
		uint32_t starting = 0;
		for (uint32_t index = 0; index < 1000; index++)
		{
			parent.SpawnIndex = index;
			starting += ParticleMath::CountChildren(parent, fixture.View(), 1) != 0u ? 1u : 0u;
		}
		CHECK(starting > 430);
		CHECK(starting < 570);

		TwinFixture child;
		const GPUParticle spawned = ParticleMath::SpawnChild(parent, fixture.View(), 1, 77, child.View(), child.InstanceView());
		CHECK(spawned.Position == parent.Position);
		CHECK(spawned.Velocity == glm::vec3(0.0f, 4.0f, 0.0f));
		CHECK(spawned.SpawnIndex == 77u);
		CHECK(glm::unpackHalf2x16(spawned.Size).x == doctest::Approx(0.4f).epsilon(1.0e-3)); // The parent's size over life
		CHECK((spawned.Emitter & c_ParticleFlagMask) == c_ParticleSpawned);
	}
}

TEST_SUITE("VFX.Simulation")
{
	TEST_CASE("A frame plans the steps after the simulated one, chunk by chunk")
	{
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(600.0f, 1.0f));
		REQUIRE(world.Create(Settings(), ParticlePose(), true) != 0);
		for (uint64_t step = 1; step <= 3; step++)
			world.Step(step, c_Step, ResolveOnly(c_Effect, asset));
		REQUIRE(!world.GetEmitters().empty());
		const uint32_t capacity = world.GetEmitters()[0].Capacity;
		REQUIRE(capacity % ParticleSimulation::c_GroupSize == 0);

		ParticleSimulation::FramePlan plan = PlanFresh(world, 0);
		REQUIRE(plan.Steps.size() == 3);
		CHECK(plan.LastStep == 3);
		CHECK(plan.MissedSteps == 0);
		CHECK(plan.Instances.size() == 3);
		CHECK(plan.Parameters.size() == 3 * c_MaxParameters);
		CHECK(plan.Instances[2].ParameterBase == 2 * c_MaxParameters);
		for (const ParticleSimulation::StepPlan& step : plan.Steps)
		{
			CHECK(step.Updates.Count == capacity / ParticleSimulation::c_GroupSize);
			CHECK(step.Spawns.Count == 1); // 10 spawns a step: one item
			CHECK(step.Events.Count == 0);
			const glm::uvec4 spawn = plan.Work[step.Spawns.Offset];
			CHECK(plan.Spawns[spawn.x].Count == 10);
			CHECK(spawn.w == 0u);
		}
		CHECK(plan.Steps[1].Gravity == glm::vec3(0.0f, -9.81f, 0.0f));

		// A new state's first step writes the whole table, in one run.
		REQUIRE(plan.Steps[0].Writes.Count == 1);
		CHECK(plan.WriteRuns[0] == glm::uvec2(0u, static_cast<uint32_t>(world.GetEmitters().size())));
		CHECK(plan.Steps[1].Writes.Count == 0);

		plan = PlanFresh(world, 2);
		REQUIRE(plan.Steps.size() == 1);
		CHECK(plan.Steps[0].Step == 3);
		CHECK(PlanFresh(world, 3).Steps.empty());
	}

	TEST_CASE("Spawns beyond an emitter's capacity write only the newest")
	{
		nlohmann::json content = MakeSimpleContent(600.0f, 1.0f);
		content["Emitters"][0]["Capacity"] = 64;
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
		world.Step(1, c_Step, ResolveOnly(c_Effect, asset));
		REQUIRE(world.Emit(instance, 60, 0));
		world.Step(2, c_Step, ResolveOnly(c_Effect, asset));
		REQUIRE(world.FindStep(2)->Spawns.size() == 2);
		const ParticleSimulation::FramePlan plan = PlanFresh(world, 1);
		REQUIRE(plan.Steps.size() == 1);
		// The step spawns 10 by rate, then emits 60: 64 of the 70 fit, so the rate's first 6 are never written.
		std::vector<uint32_t> firstWritten;
		uint32_t written = 0;
		for (uint32_t item = 0; item < plan.Steps[0].Spawns.Count; item++)
		{
			const glm::uvec4 work = plan.Work[plan.Steps[0].Spawns.Offset + item];
			const GPUSpawnRecord& spawn = plan.Spawns[work.x];
			firstWritten.push_back(work.w);
			for (uint32_t index = work.y; index < std::min(work.y + 64, spawn.Count); index++)
				written += index >= work.w ? 1u : 0u;
		}
		CHECK(firstWritten == std::vector<uint32_t> { 6, 0 });
		CHECK(written == 64);
	}

	TEST_CASE("Sub-emitter passes run deepest first, children contiguous")
	{
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeChainContent(3));
		REQUIRE(world.Create(Settings(), ParticlePose(), true) != 0);
		world.Step(1, c_Step, ResolveOnly(c_Effect, asset));
		const std::vector<uint32_t> depths = ParticleSimulation::ComputeEmitterDepths(world.GetEmitters(), world.GetParams());
		REQUIRE(depths.size() >= 3);
		CHECK(depths[0] == 0u);
		CHECK(depths[1] == 1u);
		CHECK(depths[2] == 2u);
		const ParticleSimulation::FramePlan plan = PlanFresh(world, 0);
		REQUIRE(plan.Steps.size() == 1);
		REQUIRE(plan.Steps[0].Events.Count == 2);
		const std::vector<ParticleSimulation::EventPass>& passes = plan.Events;
		REQUIRE(passes.size() == 2);
		// E1's deaths (into E2) before E0's (into E1): E1's dead particles start their children before E0's children
		// may take their slots.
		const glm::uvec4 first = plan.Work[passes[0].Items.Offset];
		const glm::uvec4 second = plan.Work[passes[1].Items.Offset];
		CHECK((first.x & ParticleSimulation::c_EventParentMask) == 1u);
		CHECK((second.x & ParticleSimulation::c_EventParentMask) == 0u);
		for (const ParticleSimulation::EventPass& pass : passes)
		{
			REQUIRE(pass.Children.Count == 1);
			const glm::uvec4 child = plan.Work[pass.Children.Offset];
			CHECK(child.y == 0u);
			CHECK(child.z == pass.Elements);
			CHECK(pass.Elements == 64u);
			CHECK(pass.Items.Count == 1u);
			CHECK(plan.ScanElements >= ParticleSimulation::GetScanBufferSize(pass.Elements + 1));
		}
	}

	TEST_CASE("Steps that left the ring are caught up by one update")
	{
		ParticleWorldSettings settings;
		settings.RecordedSteps = 2;
		ParticleWorld world(settings);
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(60.0f, 1.0f));
		REQUIRE(world.Create(Settings(), ParticlePose(), true) != 0);
		for (uint64_t step = 1; step <= 5; step++)
			world.Step(step, c_Step, ResolveOnly(c_Effect, asset));
		REQUIRE(world.GetEvictedThrough() == 3);
		const ParticleSimulation::FramePlan plan = PlanFresh(world, 1);
		CHECK(plan.MissedSteps == 2);
		REQUIRE(plan.Steps.size() == 3);
		CHECK(plan.Steps[0].Spawns.Count == 0);
		CHECK(plan.Steps[0].Clears.Count == 0);
		CHECK(plan.Instances[0].StepSeconds == doctest::Approx(2.0f * c_Step));
		CHECK(plan.Instances[0].OriginShift == glm::vec3(0.0f));
		CHECK(plan.Steps[1].Step == 4);
		CHECK(plan.Steps[2].Step == 5);
		CHECK(plan.LastStep == 5);
		// A first simulation misses nothing: there were no particles.
		CHECK(PlanFresh(world, 0).MissedSteps == 0);
	}

	TEST_CASE("Scans and dispatches are sized for every level")
	{
		CHECK(ParticleSimulation::GetScanBufferSize(1) == 2);
		CHECK(ParticleSimulation::GetScanBufferSize(1024) == 1025);
		CHECK(ParticleSimulation::GetScanBufferSize(1025) == 1025 + 2 + 1);
		CHECK(ParticleSimulation::GetScanBufferSize(1024 * 1024 + 1) == 1024 * 1024 + 1 + 1025 + 2 + 1);
		CHECK(ParticleSimulation::GetDispatchSize(0) == glm::uvec2(0, 0));
		CHECK(ParticleSimulation::GetDispatchSize(7) == glm::uvec2(7, 1));
		CHECK(ParticleSimulation::GetDispatchSize(32769) == glm::uvec2(32768, 2));
	}

	TEST_CASE("Steps gather colliders for emitters that collide with them, relative to the origin")
	{
		nlohmann::json content = MakeSimpleContent(60.0f, 1.0f);
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Collision" }, { "Colliders", true }, { "LayerMask", 6 } });
		content["Bounds"] = { { "Center", { 0, 1, 0 } }, { "Extents", { 2, 2, 2 } } };
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		ParticlePose pose;
		pose.Position = glm::vec3(10.0f, 0.0f, 0.0f);
		const EffectInstanceID instance = world.Create(Settings(), pose, true);
		ListCollisionShapes shapes;
		CollisionShape sphere;
		sphere.Kind = CollisionShapeKind::Sphere;
		sphere.Center = glm::vec3(11.0f, 1.0f, 0.0f);
		sphere.Radius = 0.5f;
		sphere.Layer = 1;
		CollisionShape other = sphere;
		other.Layer = 0; // Not in the mask
		shapes.Shapes = { sphere, other };
		ParticleStepContext context;
		context.Gravity = glm::vec3(0.0f, -3.0f, 0.0f);
		context.CollisionShapes = &shapes;
		world.Step(1, c_Step, ResolveOnly(c_Effect, asset), context);
		const ParticleStepRecord* record = world.FindStep(1);
		REQUIRE(record);
		CHECK(record->Gravity == glm::vec3(0.0f, -3.0f, 0.0f));
		CHECK(shapes.LastMask == 6u);
		REQUIRE(record->InstanceSteps.size() == 1);
		CHECK(record->InstanceSteps[0].FirstPrimitive == 0u);
		CHECK(record->InstanceSteps[0].PrimitiveCount == 1u);
		REQUIRE(record->Primitives.size() == 1);
		CHECK(record->Primitives[0].Center == glm::vec3(1.0f, 1.0f, 0.0f));
		CHECK(record->Primitives[0].Kind == static_cast<uint32_t>(CollisionPrimitiveKind::Sphere));
		CHECK(record->Primitives[0].Layer == 1u);

		// The origin follows the effect wherever it goes; a paused instance gathers nothing.
		pose.Position = glm::vec3(12.0f, 0.0f, 0.0f);
		world.SetPose(instance, pose);
		world.Step(2, c_Step, ResolveOnly(c_Effect, asset), context);
		CHECK(world.FindStep(2)->Instances[0].Origin == glm::vec3(12.0f, 0.0f, 0.0f));
		CHECK(world.FindStep(2)->Instances[0].OriginShift == glm::vec3(2.0f, 0.0f, 0.0f));
		CHECK(world.FindStep(2)->Primitives[0].Center == glm::vec3(-1.0f, 1.0f, 0.0f));
		REQUIRE(world.Pause(instance));
		const uint32_t calls = shapes.Calls;
		world.Step(3, c_Step, ResolveOnly(c_Effect, asset), context);
		CHECK(shapes.Calls == calls);
		CHECK(world.FindStep(3)->InstanceSteps[0].PrimitiveCount == 0u);

		// A scene's gravity that is not finite reaches no kernel.
		context.Gravity = glm::vec3(0.0f, std::numeric_limits<float>::quiet_NaN(), 0.0f);
		world.Step(4, c_Step, ResolveOnly(c_Effect, asset), context);
		CHECK(world.FindStep(4)->Gravity == glm::vec3(0.0f));

		// Effects without colliding emitters never ask.
		ParticleWorld plain;
		const Ref<ParticleSystemAsset> plainAsset = CreateEffect(MakeSimpleContent(60.0f, 1.0f));
		plain.Create(Settings(), ParticlePose(), true);
		plain.Step(1, c_Step, ResolveOnly(c_Effect, plainAsset), context);
		CHECK(shapes.Calls == calls);
	}

	TEST_CASE("Spawn records carry the emitter's cycle time")
	{
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(600.0f, 1.0f, true, 2.0f));
		REQUIRE(world.Create(Settings(), ParticlePose(), true) != 0);
		for (uint64_t step = 1; step <= 3; step++)
			world.Step(step, c_Step, ResolveOnly(c_Effect, asset));
		const GPUSpawnRecord& spawn = world.FindStep(3)->Spawns[0];
		// The third step's first spawn is a tenth of a step into it.
		CHECK(spawn.CycleTime == doctest::Approx(2.1f * c_Step).epsilon(1.0e-3));
	}

	TEST_CASE("Bursts, emits, rate over distance and overflowing steps carry their own cycle times")
	{
		// The emitter's clock runs from its start delay at its speed: a burst at 0.55 s of its cycle fires 0.375 s into the
		// effect, and is recorded at cycle time 0.55.
		nlohmann::json modules = nlohmann::json::array();
		modules.push_back({ { "Type", "Spawn" }, { "Rate", 0 }, { "RateOverDistance", 10 },
			{ "Bursts", { { { "Time", 0.55 }, { "Count", 3 }, { "Cycles", 1 }, { "Interval", 1 } } } } });
		modules.push_back({ { "Type", "Initial" }, { "Lifetime", 1 } });
		nlohmann::json emitter = { { "Name", "Main" }, { "Capacity", 64 },
			{ "Simulation", { { "Duration", 2 }, { "Looping", true }, { "StartDelay", 0.1 }, { "Speed", 2 } } }, { "Modules", modules },
			{ "Renderer", nlohmann::json::object() } };
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect({ { "Emitters", { emitter } } });
		ParticlePose pose;
		const EffectInstanceID instance = world.Create(Settings(), pose, true);
		REQUIRE(instance != 0);
		uint32_t bursts = 0;
		for (uint64_t step = 1; step <= 30; step++)
		{
			world.Step(step, c_Step, ResolveOnly(c_Effect, asset));
			for (const GPUSpawnRecord& spawn : world.FindStep(step)->Spawns)
			{
				CHECK(step == 23); // 0.375 s falls in the 23rd step
				CHECK(spawn.Burst == 1u);
				CHECK(spawn.Count == 3u);
				CHECK(spawn.CycleTime == doctest::Approx(0.55f).epsilon(1.0e-5));
				bursts++;
			}
		}
		CHECK(bursts == 1u);

		// An emit lands at the step's end: 0.5 s + a step into the effect, (0.5 + 1/60 - 0.1) * 2 into the cycle.
		REQUIRE(world.Emit(instance, 4, 0));
		world.Step(31, c_Step, ResolveOnly(c_Effect, asset));
		REQUIRE(world.FindStep(31)->Spawns.size() == 1);
		CHECK(world.FindStep(31)->Spawns[0].Count == 4u);
		CHECK(world.FindStep(31)->Spawns[0].CycleTime == doctest::Approx((0.5f + c_Step - 0.1f) * 2.0f).epsilon(1.0e-5));

		// Moving 1 m in a step at 10 per meter: the first spawn a tenth of the way through the step's cycle length.
		pose.Position = glm::vec3(1.0f, 0.0f, 0.0f);
		world.SetPose(instance, pose);
		world.Step(32, c_Step, ResolveOnly(c_Effect, asset));
		REQUIRE(world.FindStep(32)->Spawns.size() == 1);
		const GPUSpawnRecord& moved = world.FindStep(32)->Spawns[0];
		CHECK(moved.Count == 10u);
		const double stepBegin = (31.0 / 60.0 - 0.1) * 2.0;
		CHECK(moved.CycleTime == doctest::Approx(stepBegin + 0.1 * 2.0 / 60.0).epsilon(1.0e-5));

		// A step that spawns more than the capacity records only the newest: its first spawn, and its cycle time, are as many
		// spawns later than those of an emitter with room for all as it skipped.
		// (Capacities round up to whole blocks of c_PoolAlignment slots.)
		nlohmann::json roomy = MakeSimpleContent(4200.0f, 0.1f, true, 2.0f)["Emitters"][0];
		roomy["Name"] = "Roomy";
		roomy["Capacity"] = 256;
		nlohmann::json small = roomy;
		small["Name"] = "Small";
		small["Capacity"] = c_PoolAlignment;
		ParticleWorld overflow;
		const Ref<ParticleSystemAsset> both = CreateEffect({ { "Emitters", { roomy, small } } });
		REQUIRE(overflow.Create(Settings(), ParticlePose(), true) != 0);
		overflow.Step(1, c_Step, ResolveOnly(c_Effect, both));
		overflow.Step(2, c_Step, ResolveOnly(c_Effect, both));
		const ParticleStepRecord* record = overflow.FindStep(2);
		REQUIRE(record->Spawns.size() == 2);
		const bool roomyFirst = record->Spawns[0].Emitter < record->Spawns[1].Emitter;
		const GPUSpawnRecord& all = roomyFirst ? record->Spawns[0] : record->Spawns[1];
		const GPUSpawnRecord& newest = roomyFirst ? record->Spawns[1] : record->Spawns[0];
		REQUIRE(all.Count >= 69u); // 4200 a second: 70 a step, give or take the accumulator's rounding
		CHECK(newest.Count == c_PoolAlignment);
		const float skipped = static_cast<float>(all.Count - newest.Count);
		CHECK(newest.FirstOffset == doctest::Approx(all.FirstOffset + skipped * all.OffsetStep).epsilon(1.0e-5));
		CHECK(newest.CycleTime == doctest::Approx(all.CycleTime + skipped / 4200.0f).epsilon(1.0e-5));
	}

	TEST_CASE("Looping emitters' cycle time stays within the cycle however long they play")
	{
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(600.0f, 1.0f, true, 0.5f));
		REQUIRE(world.Create(Settings(), ParticlePose(), true) != 0);
		for (uint64_t step = 1; step <= 100; step++)
			world.Step(step, c_Step, ResolveOnly(c_Effect, asset));
		// 100 steps: 1.65 s into the effect, 0.15 s into its fourth cycle.
		const GPUSpawnRecord& spawn = world.FindStep(100)->Spawns[0];
		CHECK(spawn.CycleTime < 0.5f);
		CHECK(spawn.CycleTime == doctest::Approx(99.1f * c_Step - 1.5f).epsilon(1.0e-3));
	}

	TEST_CASE("Each step of a frame runs with the emitter table it had")
	{
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(600.0f, 1.0f));
		const EffectInstanceID first = world.Create(Settings(1), ParticlePose(), true);
		REQUIRE(first != 0);
		ParticleSimulation::Planner planner;
		world.Step(1, c_Step, ResolveOnly(c_Effect, asset));
		const ParticleSimulation::FramePlan& start = planner.Plan(world, 0, {});
		REQUIRE(start.Steps.size() == 1);
		CHECK(start.Steps[0].Writes.Count > 0);
		const GPUEmitter bound = world.GetEmitters()[0];
		REQUIRE(bound.Capacity > 0);

		// Within one frame: the instance goes (step 2), another takes its entries with another seed (step 3), its seed
		// changes (step 4), and a step changes nothing (step 5).
		REQUIRE(world.Destroy(first));
		world.Step(2, c_Step, ResolveOnly(c_Effect, asset));
		const EffectInstanceID second = world.Create(Settings(2), ParticlePose(), true);
		REQUIRE(second != 0);
		world.Step(3, c_Step, ResolveOnly(c_Effect, asset));
		const GPUEmitter rebound = world.GetEmitters()[0];
		REQUIRE(rebound.Instance == bound.Instance); // The same slot and entries
		ParticleInstanceSettings reseeded = Settings(2);
		reseeded.Seed = 99;
		REQUIRE(world.SetSettings(second, reseeded));
		world.Step(4, c_Step, ResolveOnly(c_Effect, asset));
		world.Step(5, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.GetPendingEmitterWrites().empty());

		const ParticleSimulation::FramePlan& plan = planner.Plan(world, 1, {});
		REQUIRE(plan.Steps.size() == 4);
		const auto written = [&](size_t stepIndex) -> const GPUEmitter*
		{
			const ParticleSimulation::StepPlan& step = plan.Steps[stepIndex];
			uint32_t value = step.WrittenOffset;
			for (uint32_t run = step.Writes.Offset; run < step.Writes.Offset + step.Writes.Count; run++)
			{
				if (plan.WriteRuns[run].x == 0)
					return &plan.WrittenEmitters[value];
				value += plan.WriteRuns[run].y;
			}
			return nullptr;
		};
		// Step 2: the entry is let go (no update or spawn runs for it).
		REQUIRE(written(0));
		CHECK((written(0)->Flags & c_EmitterActive) == 0u);
		CHECK(plan.Steps[0].Updates.Count == 0);
		// Step 3: bound again, for the second instance; step 4: its new seed; step 5: nothing to write.
		REQUIRE(written(1));
		CHECK((written(1)->Flags & c_EmitterActive) != 0u);
		CHECK(written(1)->Seed != bound.Seed);
		REQUIRE(written(2));
		CHECK(written(2)->Seed != written(1)->Seed);
		CHECK(std::memcmp(written(2), &world.GetEmitters()[0], sizeof(GPUEmitter)) == 0);
		CHECK(plan.Steps[3].Writes.Count == 0);
		CHECK(plan.Steps[3].Updates.Count > 0);
		// The planner's table is the world's after the last step.
		REQUIRE(planner.GetEmitters().size() == world.GetEmitters().size());
		CHECK(std::memcmp(planner.GetEmitters().data(), world.GetEmitters().data(), world.GetEmitters().size() * sizeof(GPUEmitter)) == 0);
	}

	TEST_CASE("Caught-up steps clear what the steps that left the ring cleared, and shift by all the origin moved")
	{
		ParticleWorldSettings settings;
		settings.RecordedSteps = 2;
		ParticleWorld world(settings);
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(600.0f, 5.0f));
		ParticlePose pose;
		const EffectInstanceID moving = world.Create(Settings(1), pose, true);
		const EffectInstanceID doomed = world.Create(Settings(2), ParticlePose(), true);
		REQUIRE(moving != 0);
		REQUIRE(doomed != 0);
		ParticleSimulation::Planner planner;
		world.Step(1, c_Step, ResolveOnly(c_Effect, asset));
		const ParticleSimulation::FramePlan& start = planner.Plan(world, 0, {});
		// What the GPU state keeps of each slot's instance (ParticleSceneGPU's mirror).
		std::vector<GPUInstance> last;
		for (const GPUInstance& instance : start.Instances)
		{
			last.resize(std::max<size_t>(last.size(), size_t(instance.Index) + 1));
			last[instance.Index] = instance;
		}
		// The second instance's range comes after the first's.
		uint32_t doomedSlot = 0;
		for (const GPUSpawnRecord& spawn : world.FindStep(1)->Spawns)
			doomedSlot = std::max(doomedSlot, world.GetEmitters()[spawn.Emitter].FirstSlot);

		// The second instance goes at step 2, the first moves a meter a step; steps 2 to 4 leave the ring.
		REQUIRE(world.Destroy(doomed));
		for (uint64_t step = 2; step <= 6; step++)
		{
			pose.Position.x = static_cast<float>(step - 1);
			REQUIRE(world.SetPose(moving, pose));
			world.Step(step, c_Step, ResolveOnly(c_Effect, asset));
		}
		REQUIRE(world.GetEvictedThrough() == 4);
		const uint32_t block = doomedSlot / c_PoolAlignment;
		REQUIRE(block < world.GetEvictedClears().size());
		CHECK(world.GetEvictedClears()[block] == 2u);

		const ParticleSimulation::FramePlan& plan = planner.Plan(world, 1, last);
		CHECK(plan.MissedSteps == 3);
		REQUIRE(plan.Steps.size() == 3);
		const ParticleSimulation::StepPlan& catchUp = plan.Steps[0];
		bool cleared = false;
		for (uint32_t item = 0; item < catchUp.Clears.Count; item++)
		{
			const glm::uvec4 work = plan.Work[catchUp.Clears.Offset + item];
			cleared = cleared || (work.x <= doomedSlot && doomedSlot < work.x + work.y);
		}
		CHECK(cleared);
		// Step 5's record shifts by a meter; caught up from step 1 (origin 0) to step 4's origin (3 m), the shift is 3 m.
		REQUIRE(plan.Instances.size() >= 1);
		CHECK(plan.Instances[0].OriginShift == glm::vec3(3.0f, 0.0f, 0.0f));
		CHECK(plan.Instances[0].StepSeconds == doctest::Approx(3.0f * c_Step));
		// The steps after it keep their own shifts.
		CHECK(world.FindStep(5)->Instances[0].OriginShift == glm::vec3(1.0f, 0.0f, 0.0f));
	}

	TEST_CASE("A step number that goes back starts a new timeline")
	{
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(60.0f, 1.0f));
		REQUIRE(world.Create(Settings(), ParticlePose(), true) != 0);
		for (uint64_t step = 1; step <= 5; step++)
			world.Step(step, c_Step, ResolveOnly(c_Effect, asset));
		const uint64_t timeline = world.GetTimeline();
		world.Step(5, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.GetTimeline() != timeline);
		CHECK(world.GetLatestStep() == 5);
		CHECK(world.FindStepAfter(0) == world.FindStep(5));
		CHECK(world.GetEvictedThrough() == 0);
		const uint64_t again = world.GetTimeline();
		world.Step(2, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.GetTimeline() != again);
		CHECK(world.GetLatestStep() == 2);
		CHECK(world.FindStep(5) == nullptr);
		world.Step(3, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.GetTimeline() != again);
		CHECK(world.FindStepAfter(0)->Step == 2);
	}

	TEST_CASE("Poses that are not finite are refused, and the world's instance count is bounded by the emitter bits")
	{
		ParticleWorld world;
		ParticlePose broken;
		broken.Position.x = std::nanf("");
		std::string error;
		CHECK(world.Create(Settings(), broken, true, &error) == 0);
		CHECK(!error.empty());
		ParticlePose pose;
		pose.Position = glm::vec3(1.0f, 2.0f, 3.0f);
		const EffectInstanceID instance = world.Create(Settings(), pose, true);
		REQUIRE(instance != 0);
		broken = pose;
		broken.Rotation.w = std::numeric_limits<float>::infinity();
		CHECK_FALSE(world.SetPose(instance, broken));
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(60.0f, 1.0f));
		world.Step(1, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.FindStep(1)->Instances[0].Origin == glm::vec3(1.0f, 2.0f, 3.0f));

		ParticleWorldSettings many;
		many.MaxInstances = 1000000;
		CHECK(ParticleWorld(many).GetSettings().MaxInstances == c_MaxWorldInstances);
		CHECK(uint64_t(c_MaxWorldInstances) * c_MaxEmitters <= uint64_t(c_ParticleEmitterMask) + 1);
	}

	TEST_CASE("The gather box is the effect's bounds turned and scaled with it; flat bounds still gather")
	{
		nlohmann::json content = MakeSimpleContent(60.0f, 1.0f);
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Collision" }, { "Colliders", true } });
		content["Bounds"] = { { "Center", { 0, 1, 0 } }, { "Extents", { 1, 2, 3 } } };
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		ListCollisionShapes shapes;
		ParticleStepContext context;
		context.CollisionShapes = &shapes;
		ParticleWorld world;
		ParticlePose pose;
		pose.Position = glm::vec3(5.0f, 0.0f, 0.0f);
		pose.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		pose.Scale = glm::vec3(2.0f);
		REQUIRE(world.Create(Settings(), pose, true) != 0);
		world.Step(1, c_Step, ResolveOnly(c_Effect, asset), context);
		REQUIRE(shapes.Calls == 1);
		// The bounds' center (0, 1, 0) turns to (-1, 0, 0) and doubles; the extents swap X and Y and double.
		CHECK(glm::length(shapes.LastCenter - glm::vec3(3.0f, 0.0f, 0.0f)) < 1.0e-5f);
		CHECK(glm::length(shapes.LastHalfExtents - glm::vec3(4.0f, 2.0f, 6.0f)) < 1.0e-5f);

		// Ground dust: no height still asks for what the bounds touch.
		content["Bounds"] = { { "Center", { 0, 0, 0 } }, { "Extents", { 2, 0, 2 } } };
		const Ref<ParticleSystemAsset> flat = CreateEffect(content);
		ParticleWorld ground;
		REQUIRE(ground.Create(Settings(), ParticlePose(), true) != 0);
		ground.Step(1, c_Step, ResolveOnly(c_Effect, flat), context);
		REQUIRE(shapes.Calls == 2);
		CHECK(shapes.LastHalfExtents.y > 0.0f);
		CHECK(shapes.LastHalfExtents.x == doctest::Approx(2.0f));

		// A provider that returns more than asked: the first c_MaxCollisionPrimitives count, and those not finite drop out.
		shapes.IgnoreLimit = true;
		CollisionShape sphere;
		sphere.Kind = CollisionShapeKind::Sphere;
		sphere.Radius = 0.5f;
		shapes.Shapes.assign(40, sphere);
		shapes.Shapes[0].Radius = std::numeric_limits<float>::quiet_NaN();
		shapes.Shapes[1].Center.x = std::numeric_limits<float>::infinity();
		ground.Step(2, c_Step, ResolveOnly(c_Effect, flat), context);
		REQUIRE(shapes.Calls == 3);
		CHECK(ground.FindStep(2)->InstanceSteps[0].PrimitiveCount == c_MaxCollisionPrimitives - 2);
		CHECK(ground.FindStep(2)->Primitives.size() == c_MaxCollisionPrimitives - 2);

		// An effect whose only colliding emitter is disabled never asks.
		content["Emitters"][0]["Enabled"] = false;
		const Ref<ParticleSystemAsset> disabled = CreateEffect(content);
		ParticleWorld off;
		REQUIRE(off.Create(Settings(), ParticlePose(), true) != 0);
		off.Step(1, c_Step, ResolveOnly(c_Effect, disabled), context);
		CHECK(shapes.Calls == 3);
	}

	TEST_CASE("World space noise is anchored in the world and moves to the effect only kilometers away")
	{
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(60.0f, 1.0f));
		ParticlePose pose;
		pose.Position = glm::vec3(10.0f, 0.0f, -4.0f);
		const EffectInstanceID instance = world.Create(Settings(), pose, true);
		REQUIRE(instance != 0);
		world.Step(1, c_Step, ResolveOnly(c_Effect, asset));
		REQUIRE(world.FindStep(1)->InstanceSteps.size() == 1);
		CHECK(world.FindStep(1)->InstanceSteps[0].NoiseOffset == glm::vec3(10.0f, 0.0f, -4.0f));
		pose.Position = glm::vec3(900.0f, 0.0f, -4.0f);
		REQUIRE(world.SetPose(instance, pose, true));
		world.Step(2, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.FindStep(2)->InstanceSteps[0].NoiseOffset == glm::vec3(900.0f, 0.0f, -4.0f));
		// Beyond 1024 m the anchor moves to the effect: the numbers sampled stay small.
		pose.Position = glm::vec3(20000.0f, 0.0f, -4.0f);
		REQUIRE(world.SetPose(instance, pose, true));
		world.Step(3, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.FindStep(3)->InstanceSteps[0].NoiseOffset == glm::vec3(0.0f));
		pose.Position = glm::vec3(20005.0f, 0.0f, -4.0f);
		REQUIRE(world.SetPose(instance, pose));
		world.Step(4, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.FindStep(4)->InstanceSteps[0].NoiseOffset == glm::vec3(5.0f, 0.0f, 0.0f));
	}
}
