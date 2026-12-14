#include "Include/Common.slang"

#include "Include/ParticleDraw.slang"

// The particle renderer's per-view compaction (VFX/ParticleRenderer.cpp, in GPU.Effects): the pool's live particles whose
// emitter is drawn in this view and whose quad is in the frustum, listed in slot order (deterministic: no atomic decides an
// order) with their sort keys. Three entries of one source:
// - VFX/CompactCount.comp (ST_COMPACT_COUNT): each group of ST_COMPACT_GROUP slots counts its survivors;
// - VFX/CompactScan.comp (ST_COMPACT_SCAN): one group turns the counts into offsets and writes the draw's and the lighting's
//   indirect arguments;
// - VFX/Compact.comp: each group writes its survivors at its offset, in slot order.

#define ST_COMPACT_GROUP 256u

RWStructuredBuffer<uint> u_GroupCounts : register(u0, space2); // Per group: survivors, then (after the scan) their first index
// 0-3: the draw (6 vertices, the drawn particles, 0, 0); 4-6: the lighting's groups; 7: survivors before the item limit; 8: the
// pool's live particles (the count pass adds them up: cleared before it)
RWStructuredBuffer<uint> u_Arguments : register(u1, space2);
RWStructuredBuffer<uint> u_Keys : register(u2, space2);
RWStructuredBuffer<uint> u_Payloads : register(u3, space2);
RWStructuredBuffer<uint> u_Items : register(u4, space2); // The surviving slots

struct CompactParameters
{
	uint GroupCount;
	uint ItemCapacity; // The most items the lists hold: survivors beyond it are not drawn
	uint LightGroupSize;
	uint Padding;
};
[[vk::push_constant]] ConstantBuffer<CompactParameters> u_Compact;

groupshared uint s_Scan[ST_COMPACT_GROUP];
groupshared uint s_Alive;

// Whether the slot holds a particle to draw in this view; its key when it does, and whether it holds a live particle at all.
bool TestSlot(uint slot, out uint key, out bool alive)
{
	key = 0u;
	alive = false;
	if (slot >= u_ParticleView.Counts.x)
		return false;
	Particle particle = u_Particles[slot];
	if (!IsParticleAlive(particle))
		return false;
	uint emitterIndex = particle.Emitter & ST_PARTICLE_EMITTER_MASK;
	if (emitterIndex >= u_ParticleView.Counts.y)
		return false;
	ParticleEmitter emitter = u_ParticleEmitters[emitterIndex];
	// A slot outside its emitter's range holds a particle of a range freed since (cleared at the next step).
	if ((emitter.Flags & ST_PARTICLE_EMITTER_ACTIVE) == 0u || slot < emitter.FirstSlot || slot - emitter.FirstSlot >= emitter.Capacity)
		return false;
	alive = true;
	if (emitter.Instance >= u_ParticleView.Counts.z || (u_ParticleViewEmitters[emitterIndex].Flags & ST_PARTICLE_DRAWN) == 0u)
		return false;
	ParticleEmitterParams params = u_ParticleParams[emitter.Params];
	ParticleQuad quad = BuildParticleQuad(particle, emitter, params);
	if (!IsParticleQuadVisible(quad))
		return false;
	key = GetParticleSortKey(quad, params.Renderer.SortBias);
	return true;
}

// The exclusive prefix sum of `value` over the group (Hillis and Steele in shared memory), and the group's total.
uint GroupPrefixSum(uint value, uint local, out uint total)
{
	s_Scan[local] = value;
	GroupMemoryBarrierWithGroupSync();
	for (uint offset = 1u; offset < ST_COMPACT_GROUP; offset <<= 1u)
	{
		uint add = local >= offset ? s_Scan[local - offset] : 0u;
		GroupMemoryBarrierWithGroupSync();
		s_Scan[local] += add;
		GroupMemoryBarrierWithGroupSync();
	}
	total = s_Scan[ST_COMPACT_GROUP - 1u];
	uint inclusive = s_Scan[local];
	GroupMemoryBarrierWithGroupSync();
	return inclusive - value;
}

[numthreads(ST_COMPACT_GROUP, 1, 1)]
void main(uint3 groupID : SV_GroupID, uint3 localID : SV_GroupThreadID)
{
	uint local = localID.x;
#if defined(ST_COMPACT_SCAN)
	// One group: the counts in chunks of the group's size, each chunk's prefix added to the running total.
	uint running = 0u;
	for (uint first = 0u; first < u_Compact.GroupCount; first += ST_COMPACT_GROUP)
	{
		uint index = first + local;
		uint count = index < u_Compact.GroupCount ? u_GroupCounts[index] : 0u;
		uint total;
		uint prefix = GroupPrefixSum(count, local, total);
		if (index < u_Compact.GroupCount)
			u_GroupCounts[index] = running + prefix;
		running += total;
	}
	if (local == 0u)
	{
		uint drawn = min(running, u_Compact.ItemCapacity);
		u_Arguments[0] = 6u;
		u_Arguments[1] = drawn;
		u_Arguments[2] = 0u;
		u_Arguments[3] = 0u;
		u_Arguments[4] = (drawn + u_Compact.LightGroupSize - 1u) / u_Compact.LightGroupSize;
		u_Arguments[5] = 1u;
		u_Arguments[6] = 1u;
		u_Arguments[7] = running;
	}
#else
	uint slot = groupID.x * ST_COMPACT_GROUP + local;
	uint key;
	bool alive;
	bool survives = TestSlot(slot, key, alive);
#if defined(ST_COMPACT_COUNT)
	if (local == 0u)
		s_Alive = 0u;
	GroupMemoryBarrierWithGroupSync();
	uint ignored;
	if (alive)
		InterlockedAdd(s_Alive, 1u, ignored);
#endif
	uint total;
	uint prefix = GroupPrefixSum(survives ? 1u : 0u, local, total);
#if defined(ST_COMPACT_COUNT)
	if (local == 0u)
	{
		u_GroupCounts[groupID.x] = total;
		InterlockedAdd(u_Arguments[8], s_Alive, ignored);
	}
#else
	uint index = u_GroupCounts[groupID.x] + prefix;
	if (survives && index < u_Compact.ItemCapacity)
	{
		u_Keys[index] = key;
		u_Payloads[index] = index;
		u_Items[index] = slot;
	}
#endif
#endif
}
