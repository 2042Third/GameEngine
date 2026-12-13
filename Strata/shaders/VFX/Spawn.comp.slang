#include "Include/Common.slang"

#include "Include/ParticleSimulation.slang"
#include "Include/ParticleMath.slang"

// The step's spawns: work items (spawn record, its first spawn of the 64, instance entry, the first spawn of the record that
// is written: earlier ones would be overwritten by later spawns of the step when they outnumber the emitter's capacity).
// Spawn k of a record goes to slot FirstSlot + (FirstRingSlot + k) % Capacity: the CPU numbered them, so no two threads
// write one slot and no atomic decides anything.

[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
	uint index;
	if (!GetWorkIndex(group, index))
		return;
	uint4 item = u_Work[u_Simulation.WorkOffset + index];
	GPUSpawnRecord record = u_SpawnRecords[item.x];
	uint spawn = item.y + thread.x;
	if (spawn >= record.Count || spawn < item.w)
		return;
	GPUEmitter emitter = u_Emitters[record.Emitter];
	if (emitter.Capacity == 0u)
		return;

	ParticleInstanceView instance;
	instance.Instance = u_Instances[item.z];
	uint2 primitives = u_PrimitiveRanges[item.z];
	instance.FirstPrimitive = primitives.x;
	instance.PrimitiveCount = primitives.y;
	instance.Gravity = u_Simulation.Gravity;
	GPUParticle particle = SpawnParticle(record, spawn, MakeParticleEmitterView(emitter, record.Emitter), instance);
	o_Particles[emitter.FirstSlot + (record.FirstRingSlot + spawn) % emitter.Capacity] = particle;
}
