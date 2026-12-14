// Derived from FidelityFX Parallel Sort (MIT, GPUOpen-Effects/FidelityFX-ParallelSort 0c539948): ffx-parallelsort/FFX_ParallelSort.h,
// sample/src/Common/shaders/ParallelSortCS.hlsl.
// Copyright (c) 2020-2021 Advanced Micro Devices, Inc. All rights reserved.
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation
// files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy,
// modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the
// Software is furnished to do so, subject to the following conditions: The above copyright notice and this permission notice
// shall be included in all copies or substantial portions of the Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY
// OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
// PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR
// THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
// The particles' stable radix sort (VFX/ParticleSort.cpp): 32-bit keys with 32-bit payloads, 4 bits per pass, executed
// indirectly from a count the GPU wrote. Changes from FidelityFX: the wave intrinsics (WaveActiveSum, WavePrefixSum) are
// group-shared memory scans, which every device Strata accepts runs (subgroup arithmetic is not required of devices); reads
// past the key count return a key that sorts last instead of relying on robust buffer access; the constants are a structured
// buffer the setup entry writes. One source, an entry per kernel:
// VFX/Sort.comp (the scatter), VFX/SortSetup.comp (ST_SORT_SETUP), SortCount (ST_SORT_COUNT), SortReduce (ST_SORT_REDUCE),
// SortScan (ST_SORT_SCAN) and SortScanAdd (ST_SORT_SCAN_ADD).

#include "Include/Common.slang"

#define ST_SORT_BITS_PER_PASS      4u
#define ST_SORT_BIN_COUNT          16u
#define ST_SORT_ELEMENTS_PER_THREAD 4u
#define ST_SORT_GROUP_SIZE         128u
#define ST_SORT_BLOCK_SIZE         (ST_SORT_ELEMENTS_PER_THREAD * ST_SORT_GROUP_SIZE)

// FFX_ParallelSortCB, as the setup computes it from the count.
struct SortConstants
{
	uint NumKeys;
	int NumBlocksPerThreadGroup;
	uint NumThreadGroups;
	uint NumThreadGroupsWithAdditionalBlocks;
	uint NumReduceThreadgroupPerBin;
	uint NumScanValues;
	uint Padding0;
	uint Padding1;
};

struct SortParameters
{
	uint Shift;           // The pass's first bit
	uint MaxThreadGroups; // Setup: the most groups Count and Scatter run
	uint CountIndex;      // Setup: the element of u_CountSource holding the key count
	uint MaxKeys;         // Setup: the most keys the buffers hold
};
[[vk::push_constant]] ConstantBuffer<SortParameters> u_Sort;

#if defined(ST_SORT_SETUP)

RWStructuredBuffer<SortConstants> u_ConstantsOut : register(u0);
RWStructuredBuffer<uint> u_SortArguments : register(u1); // 0-2: Count and Scatter groups, 3-5: Reduce and ScanAdd groups
StructuredBuffer<uint> u_CountSource : register(t0);

[numthreads(1, 1, 1)]
void main()
{
	uint numKeys = min(u_CountSource[u_Sort.CountIndex], u_Sort.MaxKeys);
	SortConstants constants;
	constants.NumKeys = numKeys;
	uint numBlocks = (numKeys + ST_SORT_BLOCK_SIZE - 1u) / ST_SORT_BLOCK_SIZE;
	uint groups = u_Sort.MaxThreadGroups;
	uint blocksPerGroup = numBlocks / groups;
	constants.NumThreadGroupsWithAdditionalBlocks = numBlocks % groups;
	if (numBlocks < groups)
	{
		blocksPerGroup = 1u;
		groups = numBlocks;
		constants.NumThreadGroupsWithAdditionalBlocks = 0u;
	}
	constants.NumThreadGroups = groups;
	constants.NumBlocksPerThreadGroup = int(blocksPerGroup);
	uint reduceGroups = ST_SORT_BIN_COUNT * (ST_SORT_BLOCK_SIZE > groups ? 1u : (groups + ST_SORT_BLOCK_SIZE - 1u) / ST_SORT_BLOCK_SIZE);
	constants.NumReduceThreadgroupPerBin = reduceGroups / ST_SORT_BIN_COUNT;
	constants.NumScanValues = reduceGroups;
	constants.Padding0 = 0u;
	constants.Padding1 = 0u;
	u_ConstantsOut[0] = constants;
	u_SortArguments[0] = groups;
	u_SortArguments[1] = 1u;
	u_SortArguments[2] = 1u;
	// No keys: Reduce and ScanAdd run no group either (the scan's single group finds nothing to scan).
	u_SortArguments[3] = groups > 0u ? reduceGroups : 0u;
	u_SortArguments[4] = 1u;
	u_SortArguments[5] = 1u;
}

#else

RWStructuredBuffer<uint> u_SourceKeys : register(u0);
RWStructuredBuffer<uint> u_DestinationKeys : register(u1);
RWStructuredBuffer<uint> u_SourcePayloads : register(u2);
RWStructuredBuffer<uint> u_DestinationPayloads : register(u3);
RWStructuredBuffer<uint> u_SumTable : register(u4);
RWStructuredBuffer<uint> u_ReduceTable : register(u5);
StructuredBuffer<SortConstants> u_Constants : register(t0);

groupshared uint s_Histogram[ST_SORT_GROUP_SIZE * ST_SORT_BIN_COUNT];
groupshared uint s_Sums[ST_SORT_GROUP_SIZE];
groupshared uint s_ScanLDS[ST_SORT_ELEMENTS_PER_THREAD][ST_SORT_GROUP_SIZE];
groupshared uint s_BinOffsetCache[ST_SORT_GROUP_SIZE];
groupshared uint s_LocalHistogram[ST_SORT_BIN_COUNT];
groupshared uint s_Scratch[ST_SORT_GROUP_SIZE];

// The exclusive prefix sum of `value` over the group (FFX_ParallelSort_BlockScanPrefix's result, in shared memory).
uint BlockScanPrefix(uint value, uint local)
{
	s_Scratch[local] = value;
	GroupMemoryBarrierWithGroupSync();
	for (uint offset = 1u; offset < ST_SORT_GROUP_SIZE; offset <<= 1u)
	{
		uint add = local >= offset ? s_Scratch[local - offset] : 0u;
		GroupMemoryBarrierWithGroupSync();
		s_Scratch[local] += add;
		GroupMemoryBarrierWithGroupSync();
	}
	uint inclusive = s_Scratch[local];
	GroupMemoryBarrierWithGroupSync();
	return inclusive - value;
}

// The sum of `value` over the group (FFX_ParallelSort_ThreadgroupReduce's result), valid in every thread.
uint GroupReduce(uint value, uint local)
{
	s_Scratch[local] = value;
	GroupMemoryBarrierWithGroupSync();
	for (uint stride = ST_SORT_GROUP_SIZE / 2u; stride > 0u; stride >>= 1u)
	{
		if (local < stride)
			s_Scratch[local] += s_Scratch[local + stride];
		GroupMemoryBarrierWithGroupSync();
	}
	uint total = s_Scratch[0];
	GroupMemoryBarrierWithGroupSync();
	return total;
}

// The first block and the block count of a Count or Scatter group.
void GetGroupBlocks(SortConstants constants, uint group, out uint blockStart, out uint blockCount)
{
	blockStart = ST_SORT_BLOCK_SIZE * uint(constants.NumBlocksPerThreadGroup) * group;
	blockCount = uint(constants.NumBlocksPerThreadGroup);
	if (group >= constants.NumThreadGroups - constants.NumThreadGroupsWithAdditionalBlocks)
	{
		blockStart += (group - (constants.NumThreadGroups - constants.NumThreadGroupsWithAdditionalBlocks)) * ST_SORT_BLOCK_SIZE;
		blockCount++;
	}
}

uint LoadKey(uint index, uint numKeys)
{
	return index < numKeys ? u_SourceKeys[index] : 0xFFFFFFFFu;
}

// FFX_ParallelSort_ScanPrefix over `ScanSource` (the reduce table, or the sum table with the reduce table's partial sums).
void ScanPrefix(uint numValues, uint local, uint group, uint binOffset, uint baseIndex, bool addPartialSums)
{
	uint i;
	for (i = 0u; i < ST_SORT_ELEMENTS_PER_THREAD; i++)
	{
		uint dataIndex = baseIndex + i * ST_SORT_GROUP_SIZE + local;
		uint column = (i * ST_SORT_GROUP_SIZE + local) / ST_SORT_ELEMENTS_PER_THREAD;
		uint row = (i * ST_SORT_GROUP_SIZE + local) % ST_SORT_ELEMENTS_PER_THREAD;
		uint value = 0u;
		if (dataIndex < numValues)
			value = addPartialSums ? u_SumTable[binOffset + dataIndex] : u_ReduceTable[binOffset + dataIndex];
		s_ScanLDS[row][column] = value;
	}
	GroupMemoryBarrierWithGroupSync();

	uint threadSum = 0u;
	for (i = 0u; i < ST_SORT_ELEMENTS_PER_THREAD; i++)
	{
		uint value = s_ScanLDS[i][local];
		s_ScanLDS[i][local] = threadSum;
		threadSum += value;
	}
	threadSum = BlockScanPrefix(threadSum, local);
	uint partialSum = addPartialSums ? u_ReduceTable[group] : 0u;
	for (i = 0u; i < ST_SORT_ELEMENTS_PER_THREAD; i++)
		s_ScanLDS[i][local] += threadSum;
	GroupMemoryBarrierWithGroupSync();

	for (i = 0u; i < ST_SORT_ELEMENTS_PER_THREAD; i++)
	{
		uint dataIndex = baseIndex + i * ST_SORT_GROUP_SIZE + local;
		uint column = (i * ST_SORT_GROUP_SIZE + local) / ST_SORT_ELEMENTS_PER_THREAD;
		uint row = (i * ST_SORT_GROUP_SIZE + local) % ST_SORT_ELEMENTS_PER_THREAD;
		if (dataIndex < numValues)
		{
			if (addPartialSums)
				u_SumTable[binOffset + dataIndex] = s_ScanLDS[row][column] + partialSum;
			else
				u_ReduceTable[binOffset + dataIndex] = s_ScanLDS[row][column] + partialSum;
		}
	}
}

[numthreads(ST_SORT_GROUP_SIZE, 1, 1)]
void main(uint3 groupID : SV_GroupID, uint3 localID : SV_GroupThreadID)
{
	uint local = localID.x;
	uint group = groupID.x;
	SortConstants constants = u_Constants[0];

#if defined(ST_SORT_COUNT)
	for (uint bin = 0u; bin < ST_SORT_BIN_COUNT; bin++)
		s_Histogram[bin * ST_SORT_GROUP_SIZE + local] = 0u;
	GroupMemoryBarrierWithGroupSync();

	uint blockStart;
	uint blockCount;
	GetGroupBlocks(constants, group, blockStart, blockCount);
	uint blockIndex = blockStart + local;
	for (uint block = 0u; block < blockCount; block++, blockIndex += ST_SORT_BLOCK_SIZE)
	{
		uint dataIndex = blockIndex;
		for (uint i = 0u; i < ST_SORT_ELEMENTS_PER_THREAD; i++)
		{
			if (dataIndex < constants.NumKeys)
			{
				uint localKey = (u_SourceKeys[dataIndex] >> u_Sort.Shift) & 0xFu;
				uint previous;
				InterlockedAdd(s_Histogram[localKey * ST_SORT_GROUP_SIZE + local], 1u, previous);
			}
			dataIndex += ST_SORT_GROUP_SIZE;
		}
	}
	GroupMemoryBarrierWithGroupSync();
	if (local < ST_SORT_BIN_COUNT)
	{
		uint sum = 0u;
		for (uint i = 0u; i < ST_SORT_GROUP_SIZE; i++)
			sum += s_Histogram[local * ST_SORT_GROUP_SIZE + i];
		u_SumTable[local * constants.NumThreadGroups + group] = sum;
	}

#elif defined(ST_SORT_REDUCE)
	uint binID = group / constants.NumReduceThreadgroupPerBin;
	uint binOffset = binID * constants.NumThreadGroups;
	uint baseIndex = (group % constants.NumReduceThreadgroupPerBin) * ST_SORT_BLOCK_SIZE;
	uint groupSum = 0u;
	for (uint i = 0u; i < ST_SORT_ELEMENTS_PER_THREAD; i++)
	{
		uint dataIndex = baseIndex + i * ST_SORT_GROUP_SIZE + local;
		groupSum += dataIndex < constants.NumThreadGroups ? u_SumTable[binOffset + dataIndex] : 0u;
	}
	groupSum = GroupReduce(groupSum, local);
	if (local == 0u)
		u_ReduceTable[group] = groupSum;

#elif defined(ST_SORT_SCAN)
	// One group over the reduced sums (at most ST_SORT_BLOCK_SIZE of them: the setup's groups are at most the block size times it).
	ScanPrefix(constants.NumThreadGroups > 0u ? constants.NumScanValues : 0u, local, group, 0u, ST_SORT_BLOCK_SIZE * group, false);

#elif defined(ST_SORT_SCAN_ADD)
	uint binID = group / constants.NumReduceThreadgroupPerBin;
	uint binOffset = binID * constants.NumThreadGroups;
	uint baseIndex = (group % constants.NumReduceThreadgroupPerBin) * ST_SORT_BLOCK_SIZE;
	ScanPrefix(constants.NumThreadGroups, local, group, binOffset, baseIndex, true);

#else // The scatter
	if (local < ST_SORT_BIN_COUNT)
		s_BinOffsetCache[local] = u_SumTable[local * constants.NumThreadGroups + group];
	GroupMemoryBarrierWithGroupSync();

	uint blockStart;
	uint blockCount;
	GetGroupBlocks(constants, group, blockStart, blockCount);
	uint blockIndex = blockStart + local;
	for (uint block = 0u; block < blockCount; block++, blockIndex += ST_SORT_BLOCK_SIZE)
	{
		uint dataIndex = blockIndex;
		uint keys[ST_SORT_ELEMENTS_PER_THREAD];
		uint values[ST_SORT_ELEMENTS_PER_THREAD];
		for (uint load = 0u; load < ST_SORT_ELEMENTS_PER_THREAD; load++)
		{
			uint index = dataIndex + load * ST_SORT_GROUP_SIZE;
			keys[load] = LoadKey(index, constants.NumKeys);
			values[load] = index < constants.NumKeys ? u_SourcePayloads[index] : 0u;
		}
		for (uint i = 0u; i < ST_SORT_ELEMENTS_PER_THREAD; i++)
		{
			if (local < ST_SORT_BIN_COUNT)
				s_LocalHistogram[local] = 0u;
			uint localKey = keys[i];
			uint localValue = values[i];

			// Sort the group's keys locally by the pass's digit, two bits at a time (stable).
			for (uint bitShift = 0u; bitShift < ST_SORT_BITS_PER_PASS; bitShift += 2u)
			{
				uint keyIndex = (localKey >> u_Sort.Shift) & 0xFu;
				uint bitKey = (keyIndex >> bitShift) & 0x3u;
				uint packedHistogram = 1u << (bitKey * 8u);
				uint localSum = BlockScanPrefix(packedHistogram, local);
				if (local == ST_SORT_GROUP_SIZE - 1u)
					s_Sums[0] = localSum + packedHistogram;
				GroupMemoryBarrierWithGroupSync();
				packedHistogram = s_Sums[0];
				packedHistogram = (packedHistogram << 8u) + (packedHistogram << 16u) + (packedHistogram << 24u);
				localSum += packedHistogram;
				uint keyOffset = (localSum >> (bitKey * 8u)) & 0xFFu;
				GroupMemoryBarrierWithGroupSync();

				s_Sums[keyOffset] = localKey;
				GroupMemoryBarrierWithGroupSync();
				localKey = s_Sums[local];
				GroupMemoryBarrierWithGroupSync();

				s_Sums[keyOffset] = localValue;
				GroupMemoryBarrierWithGroupSync();
				localValue = s_Sums[local];
				GroupMemoryBarrierWithGroupSync();
			}

			uint keyIndex = (localKey >> u_Sort.Shift) & 0xFu;
			uint previous;
			InterlockedAdd(s_LocalHistogram[keyIndex], 1u, previous);
			GroupMemoryBarrierWithGroupSync();

			// The histogram's exclusive prefix (16 bins: each of the first 16 threads sums the bins before its own).
			if (local < ST_SORT_BIN_COUNT)
			{
				uint prefix = 0u;
				for (uint bin = 0u; bin < local; bin++)
					prefix += s_LocalHistogram[bin];
				s_Scratch[local] = prefix;
			}
			uint globalOffset = s_BinOffsetCache[keyIndex];
			GroupMemoryBarrierWithGroupSync();

			uint localOffset = local - s_Scratch[keyIndex];
			uint totalOffset = globalOffset + localOffset;
			if (totalOffset < constants.NumKeys)
			{
				u_DestinationKeys[totalOffset] = localKey;
				u_DestinationPayloads[totalOffset] = localValue;
			}
			GroupMemoryBarrierWithGroupSync();

			if (local < ST_SORT_BIN_COUNT)
				s_BinOffsetCache[local] += s_LocalHistogram[local];
			GroupMemoryBarrierWithGroupSync();
		}
	}
#endif
}

#endif
