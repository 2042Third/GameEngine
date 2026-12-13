#pragma once

#include "Strata/VFX/ParticleSceneGPU.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

// The particle simulation's math on the CPU: the twin of Include/ParticleMath.slang and Include/CurlNoise.slang, function
// for function and in the same order of operations, so that tests compare the GPU's particles with these (VFX.Math,
// GPU.VFX.Simulation) and the renderer's draw-time values (GetParticleSize, GetParticleColor) have one definition. Games
// never run it: particles simulate on the GPU only (ParticleSimulation). A change here is a change to the Slang twin in the
// same commit.
//
// Spaces. An emitter simulates in world space (positions relative to its instance's origin, which is the effect's position
// as of the step: ParticleWorld::Step) or in local space (the effect's frame without its scale: drawn at Origin + R * (S * p)).
// Vectors a module gives in the effect's axes are rotated into world space; world vectors (gravity, the instance's
// velocity) enter local space through the inverse rotation and scale. Colliders are met in world space.
namespace Strata::ParticleMath
{

	// What a step reads of one emitter: its table entry and parameters, its asset's curve and gradient rows (from the
	// emitter's CurveBase and GradientBase on) and its index in the scene's emitter table.
	struct EmitterView
	{
		const ParticleGPU::GPUEmitter* Emitter = nullptr;
		const ParticleGPU::GPUEmitterParams* Params = nullptr;
		const float* Curves = nullptr;
		const glm::vec4* Gradients = nullptr;
		uint32_t Index = 0;
	};

	// What a step reads of the emitter's instance: its record, its user parameters (c_MaxParameters), its colliders and
	// the scene's gravity.
	struct InstanceView
	{
		const ParticleGPU::GPUInstance* Instance = nullptr;
		const glm::vec4* Parameters = nullptr;
		const ParticleGPU::GPUCollisionPrimitive* Primitives = nullptr;
		uint32_t PrimitiveCount = 0;
		glm::vec3 NoiseOffset = glm::vec3(0.0f); // ParticleGPU::GPUInstanceStep::NoiseOffset
		glm::vec3 Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
	};

	struct ShapeSample
	{
		glm::vec3 Position = glm::vec3(0.0f);           // In the effect's frame (unscaled)
		glm::vec3 Direction = glm::vec3(0.0f, 1.0f, 0.0f); // Unit
	};

	// Sub-steps a spawn's remaining time is integrated in at most (prewarm spawns are up to a cycle old).
	constexpr uint32_t c_MaxSpawnSubsteps = 1024;
	// Scales smaller than this (in magnitude) are taken as this, keeping the sign, where local space divides by them.
	constexpr float c_MinScale = 1.0e-6f;

	// q * v for a unit quaternion (x, y, z, w), and its inverse.
	glm::vec3 Rotate(const glm::vec4& q, const glm::vec3& v);
	glm::vec3 InverseRotate(const glm::vec4& q, const glm::vec3& v);
	// v turned by `angle` radians about the unit `axis` (Rodrigues).
	glm::vec3 RotateAxisAngle(const glm::vec3& v, const glm::vec3& axis, float angle);
	// Normalized linear blend of two unit quaternions along the shorter arc.
	glm::vec4 Nlerp(const glm::vec4& a, const glm::vec4& b, float t);
	float Fract(float value);

	glm::vec4 SampleGradientRow(const glm::vec4* row, float parameter);
	// A color value at `parameter` for the random number `random` (ColorMode), times its Color parameter.
	glm::vec4 EvaluateColor(const ParticleGPU::GPUColorValue& value, float parameter, float random, const glm::vec4* gradients, const glm::vec4* parameters);
	// Shorthand for ParticleGPU::EvaluateValue with the emitter's rows and the instance's parameters.
	float Evaluate(const ParticleGPU::GPUValue& value, float parameter, float random, const EmitterView& emitter, const InstanceView& instance);
	// The particle's random number of a stream.
	float Random(const EmitterView& emitter, uint32_t spawnIndex, ParticleGPU::RandomStream stream);

	// Where in its cycle (0 to 1) an emitter's time falls: looping emitters wrap, one-shots stop at the end.
	float GetCycleParameter(const ParticleGPU::GPUSimulation& simulation, float emitterTime);
	// The cycle parameter a particle keeps in its Emitter word (12 bits) and back.
	uint32_t EncodeCycle(float cycle);
	float DecodeCycle(uint32_t emitterWord);

	// Space conversions of the emitter's simulation space (see the namespace's comment).
	bool IsLocal(const EmitterView& emitter);
	glm::vec3 SafeScale(const glm::vec3& scale);
	glm::vec3 WorldVectorToSimulation(const glm::vec3& vector, bool local, const ParticleGPU::GPUInstance& instance);
	glm::vec3 EffectVectorToSimulation(const glm::vec3& vector, bool local, const ParticleGPU::GPUInstance& instance);
	glm::vec3 SimulationToWorld(const glm::vec3& vector, bool local, const ParticleGPU::GPUInstance& instance);

	// Simplex noise of a point and its gradient: (d/dx, d/dy, d/dz, value) in 3D, (d/dx, d/dy, value) in 2D, values in about
	// [-1, 1]. Lattice gradients come from an integer hash of the cell and `seed` (no permutation table), so the CPU and GPU
	// pick the same ones.
	glm::vec4 SimplexNoise3(const glm::vec3& point, uint32_t seed);
	glm::vec3 SimplexNoise2(const glm::vec2& point, uint32_t seed);
	// Divergence-free noise (the curl of three noise potentials) of `octaves` octaves: full 3D (high) or from 2D noise of
	// each axis pair (low, cheaper).
	glm::vec3 CurlNoise(const glm::vec3& point, uint32_t seed, uint32_t octaves, bool high);

	// A point of an emitter's shape and the direction particles start in (ShapeType), from the spawn's random numbers.
	ShapeSample SampleShape(const ParticleGPU::GPUShape& shape, uint32_t seed, uint32_t spawnIndex);

	// The integral of a baked curve row from 0 to `parameter` (clamped to [0, 1]), read from the row of running sums that
	// follows it (ParticleTableBuilder::BakeIntegratedValue), and of a value baked so over its parameter (the rotation over
	// life's turn so far, in units of the particle's lifetime).
	float IntegrateCurveRow(const float* row, float parameter);
	float IntegrateValue(const ParticleGPU::GPUValue& value, float parameter, float random, const float* curves, const glm::vec4* parameters);
	// Its angle now (radians in [0, 2 pi)), in closed form from its starting angle (GPUParticle::Rotation's high half), its
	// age and the spins (the Initial module's, the rotation over life's), so that slow spins never stall in half floats.
	float GetParticleAngle(const ParticleGPU::GPUParticle& particle, const EmitterView& emitter, const InstanceView& instance);

	// The particle's normalized age (0 to 1).
	float GetNormalizedAge(const ParticleGPU::GPUParticle& particle);
	// Its size (meters, x and y) and color (linear, with alpha) now: its base values times the modules over life. Neither
	// includes the instance's SizeScale, Tint or Brightness.
	glm::vec2 GetParticleSize(const ParticleGPU::GPUParticle& particle, const EmitterView& emitter, const InstanceView& instance);
	glm::vec4 GetParticleColor(const ParticleGPU::GPUParticle& particle, const EmitterView& emitter, const InstanceView& instance);

	// One integration step of `seconds` (the emitter's time) of a live particle aged already: forces, drag, noise, the speed
	// limit, velocity over life, then colliders (which may flag it collided and shorten its life).
	void Integrate(ParticleGPU::GPUParticle& particle, const EmitterView& emitter, const InstanceView& instance, float seconds, float noiseTime);
	// The step's update of a pool slot: clears its flags (a spawn of the step before becomes born), follows the origin's
	// shift, ages it (flagging a death) and integrates it. Dead slots only update their flags.
	void UpdateParticle(ParticleGPU::GPUParticle& particle, const EmitterView& emitter, const InstanceView& instance);
	// Spawn `index` of a record: placed along the emitter's path at its fraction of the step and integrated over the rest of
	// it (flagged spawned, or written dead without flags when it did not live to the step's end: such particles fire no
	// sub-emitter events).
	ParticleGPU::GPUParticle SpawnParticle(const ParticleGPU::GPUSpawnRecord& record, uint32_t index, const EmitterView& emitter, const InstanceView& instance);
	// How many children a parent's sub-emitter entry starts this step (0 unless it is flagged born or died, by the entry's
	// probability).
	uint32_t CountChildren(const ParticleGPU::GPUParticle& parent, const EmitterView& parentEmitter, uint32_t entry);
	// A child of `parent` with the child emitter's spawn index `spawnIndex`, at the step's end.
	ParticleGPU::GPUParticle SpawnChild(const ParticleGPU::GPUParticle& parent, const EmitterView& parentEmitter, uint32_t entry, uint32_t spawnIndex,
		const EmitterView& child, const InstanceView& instance);

}
