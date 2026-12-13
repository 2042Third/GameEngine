#include "Include/Common.slang"

#include "Include/ParticleSimulation.slang"
#include "Include/ParticleMath.slang"

// Sub-emitter events of one pass (ParticleSimulation's event passes: the step's sources at one depth of their effects'
// sub-emitter graphs, deepest first, before the step's spawns). Every source (a parent emitter's entry) has a segment of
// one element per parent slot; segments are sorted by (child, parent, entry), so each child's elements are contiguous.
//   ST_EVENTS_COUNT: per element, the children it starts (u_Scan[element]; the pass's total slot after the last is 0).
//   ST_EVENTS_SPAWN: after the exclusive scan, an element's children take the child's next spawn indices in element order;
//                    when they outnumber the child's capacity only the newest are written (no two threads write one slot).
//   ST_EVENTS_ADVANCE: per child, its counters move past the pass's children.
// Work items (COUNT, SPAWN): (parent emitter | entry << 30, first slot of the 64 within the parent's range, the element of
// that slot, the child's entry in u_Work: (child emitter, first element, end element, instance entry)). ADVANCE runs a
// thread per child entry.

#if defined(ST_EVENTS_ADVANCE)
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
	uint index = (group.y * c_ParticleGroupsPerRow + group.x) * c_ParticleGroupSize + thread.x;
	if (index >= u_Simulation.WorkCount)
		return;
	uint4 child = u_Work[u_Simulation.WorkOffset + index];
	GPUEmitter emitter = u_Emitters[child.x];
	uint total = u_Scan[child.z] - u_Scan[child.y];
	uint4 counters = u_Counters[child.x];
	counters.x += total;
	counters.y = emitter.Capacity > 0u ? (counters.y + total % emitter.Capacity) % emitter.Capacity : 0u;
	u_Counters[child.x] = counters;
}
#else
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
	uint index;
	if (!GetWorkIndex(group, index))
		return;
	uint4 item = u_Work[u_Simulation.WorkOffset + index];
	uint parentIndex = item.x & c_ParticleEventParentMask;
	uint entry = item.x >> c_ParticleEventEntryShift;
	GPUEmitter parentEmitter = u_Emitters[parentIndex];
	uint offset = item.y + thread.x;
	uint element = item.z + thread.x;
#if defined(ST_EVENTS_COUNT)
	if (index == 0u && thread.x == 0u)
		u_Scan[u_Simulation.ScanCount] = 0u;
	if (offset >= parentEmitter.Capacity)
		return;
	GPUParticle parent = o_Particles[parentEmitter.FirstSlot + offset];
	u_Scan[element] = CountChildren(parent, MakeParticleEmitterView(parentEmitter, parentIndex), entry);
#else
	if (offset >= parentEmitter.Capacity)
		return;
	GPUParticle parent = o_Particles[parentEmitter.FirstSlot + offset];
	ParticleEmitterView parentView = MakeParticleEmitterView(parentEmitter, parentIndex);
	uint count = CountChildren(parent, parentView, entry);
	if (count == 0u)
		return;
	uint4 child = u_Work[item.w];
	GPUEmitter childEmitter = u_Emitters[child.x];
	if (childEmitter.Capacity == 0u)
		return;
	uint total = u_Scan[child.z] - u_Scan[child.y];
	uint rank = u_Scan[element] - u_Scan[child.y];
	uint skipped = total > childEmitter.Capacity ? total - childEmitter.Capacity : 0u;
	uint4 counters = u_Counters[child.x];

	ParticleInstanceView instance;
	instance.Instance = u_Instances[child.w];
	uint2 primitives = u_PrimitiveRanges[child.w];
	instance.FirstPrimitive = primitives.x;
	instance.PrimitiveCount = primitives.y;
	instance.Gravity = u_Simulation.Gravity;
	ParticleEmitterView childView = MakeParticleEmitterView(childEmitter, child.x);
	for (uint k = 0u; k < count; k++)
	{
		uint childRank = rank + k;
		if (childRank < skipped)
			continue;
		GPUParticle particle = SpawnChild(parent, parentView, entry, counters.x + childRank, childView, instance);
		o_Particles[childEmitter.FirstSlot + (counters.y + childRank % childEmitter.Capacity) % childEmitter.Capacity] = particle;
	}
#endif
}
#endif
