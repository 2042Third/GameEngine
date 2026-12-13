#include "Include/Common.slang"

#include "Include/ParticleSimulation.slang"

// An exclusive prefix sum of u_Scan[ScanOffset, + ScanCount) in place, for the sub-emitter events (Events.comp): blocks of
// 1024 elements scan themselves and write their totals to u_Scan[SumOffset + block] (VFX/Scan.comp); once those are
// scanned in turn, each block adds its offset (VFX/ScanAdd.comp, ST_SCAN_ADD). Fixed order of additions: the same counts
// give the same sums.

static const uint c_ScanGroupSize = 256u;
static const uint c_ScanPerThread = 4u;
static const uint c_ScanBlock = c_ScanGroupSize * c_ScanPerThread;

groupshared uint s_ThreadSums[c_ScanGroupSize];

[numthreads(256, 1, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
	// WorkCount is the number of blocks (whole groups leave together, before any barrier).
	uint block;
	if (!GetWorkIndex(group, block))
		return;
	uint first = block * c_ScanBlock + thread.x * c_ScanPerThread;
#if defined(ST_SCAN_ADD)
	uint offset = u_Scan[u_Simulation.SumOffset + block];
	for (uint element = 0u; element < c_ScanPerThread; element++)
	{
		uint position = first + element;
		if (position < u_Simulation.ScanCount)
			u_Scan[u_Simulation.ScanOffset + position] += offset;
	}
#else
	uint values[4];
	uint sum = 0u;
	for (uint element = 0u; element < c_ScanPerThread; element++)
	{
		uint position = first + element;
		values[element] = position < u_Simulation.ScanCount ? u_Scan[u_Simulation.ScanOffset + position] : 0u;
		sum += values[element];
	}
	s_ThreadSums[thread.x] = sum;
	GroupMemoryBarrierWithGroupSync();
	// Inclusive scan of the threads' sums (Hillis and Steele).
	for (uint stride = 1u; stride < c_ScanGroupSize; stride <<= 1u)
	{
		uint before = thread.x >= stride ? s_ThreadSums[thread.x - stride] : 0u;
		GroupMemoryBarrierWithGroupSync();
		s_ThreadSums[thread.x] += before;
		GroupMemoryBarrierWithGroupSync();
	}
	uint running = s_ThreadSums[thread.x] - sum;
	for (uint element = 0u; element < c_ScanPerThread; element++)
	{
		uint position = first + element;
		if (position < u_Simulation.ScanCount)
			u_Scan[u_Simulation.ScanOffset + position] = running;
		running += values[element];
	}
	if (thread.x == c_ScanGroupSize - 1u)
		u_Scan[u_Simulation.SumOffset + block] = s_ThreadSums[thread.x];
#endif
}
