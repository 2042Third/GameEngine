#ifndef STRATA_PARTICLESIMULATION_SLANG
#define STRATA_PARTICLESIMULATION_SLANG

#include "Include/ParticleData.slang"

// The bindings every particle simulation kernel shares (Strata/src/Strata/VFX/ParticleSimulation.cpp's layout): the
// scene's tables, the frame's packed steps, the pool and the work items. Each kernel runs one 64-thread group per work item
// (uint4, its meaning per kernel) of u_Work[Constants.WorkOffset, + WorkCount); groups beyond 32768 go along Y.

StructuredBuffer<GPUEmitterParams> u_ParticleParams : register(t0);
StructuredBuffer<float> u_ParticleCurves : register(t1);
StructuredBuffer<float4> u_ParticleGradients : register(t2);
StructuredBuffer<float4> u_ParticleParameters : register(t3);
StructuredBuffer<GPUCollisionPrimitive> u_ParticlePrimitives : register(t4);
StructuredBuffer<GPUEmitter> u_Emitters : register(t5);
StructuredBuffer<GPUInstance> u_Instances : register(t6);
StructuredBuffer<GPUInstanceStep> u_InstanceSteps : register(t7);
StructuredBuffer<GPUSpawnRecord> u_SpawnRecords : register(t8);
StructuredBuffer<uint4> u_Work : register(t9);
RWStructuredBuffer<GPUParticle> o_Particles : register(u0);
// Per emitter table entry: x its spawn count (low 32 bits) and y its ring head, for emitters sub-emitters spawn into.
RWStructuredBuffer<uint4> u_Counters : register(u1);
RWStructuredBuffer<uint> u_Scan : register(u2);

// ParticleSimulation's SimulationConstants.
struct SimulationConstants
{
	uint WorkOffset;
	uint WorkCount;
	uint ScanOffset; // Scan kernels: the first element; Count: where the counts go
	uint SumOffset;  // Scan kernels: where block sums go
	float3 Gravity;
	uint ScanCount;  // Scan kernels: elements; Count: elements of the pass (its total goes after them)
};
[[vk::push_constant]] ConstantBuffer<SimulationConstants> u_Simulation;

static const uint c_ParticleGroupSize = 64u;
static const uint c_ParticleGroupsPerRow = 32768u;
// Event items pack the parent emitter below the sub-emitter entry (ParticleSimulation::c_EventEntryShift).
static const uint c_ParticleEventEntryShift = 30u;
static const uint c_ParticleEventParentMask = (1u << c_ParticleEventEntryShift) - 1u;

// The math reads the bindings above (u_ParticleParams and the rest).
#include "Include/ParticleMath.slang"

// The view of a frame entry of u_Instances.
ParticleInstanceView MakeSimulationInstanceView(uint entry)
{
	GPUInstanceStep instanceStep = u_InstanceSteps[entry];
	ParticleInstanceView instance;
	instance.Instance = u_Instances[entry];
	instance.FirstPrimitive = instanceStep.FirstPrimitive;
	instance.PrimitiveCount = instanceStep.PrimitiveCount;
	instance.NoiseOffset = instanceStep.NoiseOffset;
	instance.Gravity = u_Simulation.Gravity;
	return instance;
}

// The work item of a group, or false past the last.
bool GetWorkIndex(uint3 group, out uint index)
{
	index = group.y * c_ParticleGroupsPerRow + group.x;
	return index < u_Simulation.WorkCount;
}

#endif
