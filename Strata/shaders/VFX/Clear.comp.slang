#include "Include/Common.slang"

#include "Include/ParticleSimulation.slang"

// The step's cleared pool ranges (destroyed and cleared instances): work items (first slot, slots up to 64) whose slots
// become dead and flagless.

[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
	uint index;
	if (!GetWorkIndex(group, index))
		return;
	uint4 item = u_Work[u_Simulation.WorkOffset + index];
	if (thread.x >= item.y)
		return;
	GPUParticle particle = (GPUParticle)0;
	o_Particles[item.x + thread.x] = particle;
}
