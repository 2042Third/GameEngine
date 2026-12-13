#include "Include/Common.slang"

#include "Include/ParticleSimulation.slang"
#include "Include/ParticleMath.slang"

// The step's update of every slot of the emitters of the step's instances: work items (emitter, instance entry, first slot
// of the 64 within the emitter's range). ParticleMath's UpdateParticle.

[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
	uint index;
	if (!GetWorkIndex(group, index))
		return;
	uint4 item = u_Work[u_Simulation.WorkOffset + index];
	GPUEmitter emitter = u_Emitters[item.x];
	uint offset = item.z + thread.x;
	if (offset >= emitter.Capacity)
		return;
	uint slot = emitter.FirstSlot + offset;
	GPUParticle particle = o_Particles[slot];
	bool alive = particle.Lifetime > 0.0 && particle.Age < particle.Lifetime;
	if (!alive && (particle.Emitter & c_ParticleFlagMask) == 0u)
		return;

	ParticleInstanceView instance;
	instance.Instance = u_Instances[item.y];
	uint2 primitives = u_PrimitiveRanges[item.y];
	instance.FirstPrimitive = primitives.x;
	instance.PrimitiveCount = primitives.y;
	instance.Gravity = u_Simulation.Gravity;
	UpdateParticle(particle, MakeParticleEmitterView(emitter, item.x), instance);
	o_Particles[slot] = particle;
}
