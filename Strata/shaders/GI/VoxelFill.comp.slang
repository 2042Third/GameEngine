#include "Include/Common.slang"

#include "Include/Voxelize.slang"

// One thread per column (x, z) of the batch's regions (radiance-cascades-lab's fill_solid, along +y): sums the closed meshes'
// winding steps upward and gives every voxel inside one (the sum not 0) that no triangle marked the interior class (occupancy 1,
// no albedo, no normal), and those a face marked only from the front the solid bit. An interior voxel has no empty neighbor, so its
// color never shows: it blocks rays and kills probes.
// Where the voxels keep their cells, the same at the cells' scale (Docs/DeveloperGuide.md, "Global illumination", sub-voxel
// cells): each of the column's sixteen sub-columns sums its own steps (RecordCellCrossings; from the steps below the region in its
// first voxel), and every cell inside a closed mesh is solid, so the voxels a mesh's faces pass through are solid between its
// faces, not only where the faces mark them. A voxel no triangle touches lies wholly inside or outside: its sub-columns take the
// column's sum there, so a sub-column whose sum went wrong (more than seven steps of one way counted in one cell) is right again
// from the next such voxel on.

[numthreads(64, 1, 1)]
void main(uint3 globalID : SV_DispatchThreadID)
{
	uint column = globalID.x;
	if (column >= u_Pass.Columns)
		return;
	// The region holding the column: the last whose first column is at most it.
	uint first = u_Pass.FirstRegion;
	uint count = u_Pass.RegionCount;
	while (count > 1u)
	{
		uint halfCount = count / 2u;
		if (uint(u_Regions[first + halfCount].Texel.w) <= column)
		{
			first += halfCount;
			count -= halfCount;
		}
		else
		{
			count = halfCount;
		}
	}
	VoxelRegion region = u_Regions[first];
	int3 size = region.Maximum.xyz - region.Minimum.xyz;
	int local = int(column) - region.Texel.w;
	int x = local % size.x;
	int z = local / size.x;
	bool cells = KeepsCells();
	int subSums[ST_GI_CELLS * ST_GI_CELLS];
	[unroll]
	for (uint subColumn = 0u; subColumn < uint(ST_GI_CELLS * ST_GI_CELLS); subColumn++)
		subSums[subColumn] = 0;
	if (cells)
	{
		// The steps below the region: the column's line's, and what a sub-column's own differ from them.
		uint firstVoxel = GetScratchVoxel(region, int3(x, 0, z));
		int below = int(u_Scratch.Load(GetScratchAddress(ST_SCRATCH_CELL_BELOW, firstVoxel)));
		uint2 differences = uint2(u_Scratch.Load(GetScratchAddress(ST_SCRATCH_CELL_BELOW_SUBS, firstVoxel)),
			u_Scratch.Load(GetScratchAddress(ST_SCRATCH_CELL_BELOW_SUBS + 1u, firstVoxel)));
		[unroll]
		for (uint subColumn = 0u; subColumn < uint(ST_GI_CELLS * ST_GI_CELLS); subColumn++)
			subSums[subColumn] = below + UnpackSignedNibble(subColumn < 8u ? differences.x : differences.y, subColumn % 8u);
	}
	int sum = 0;
	for (int y = 0; y < size.y; y++)
	{
		uint voxel = GetScratchVoxel(region, int3(x, y, z));
		sum += int(u_Scratch.Load(GetScratchAddress(ST_SCRATCH_WINDING, voxel)));
		uint key = u_Scratch.Load(GetScratchAddress(ST_SCRATCH_KEYS, voxel));
		if (cells)
		{
			uint2 inside = uint2(0u, 0u);
			if (key == 0u)
			{
				// Untouched: wholly inside or outside, as its center (its own row's steps from the voxel below are in the sum).
				[unroll]
				for (uint subColumn = 0u; subColumn < uint(ST_GI_CELLS * ST_GI_CELLS); subColumn++)
					subSums[subColumn] = sum;
				inside = sum != 0 ? uint2(0xFFFFFFFFu, 0xFFFFFFFFu) : uint2(0u, 0u);
			}
			else
			{
				uint steps[8];
				[unroll]
				for (uint word = 0u; word < 8u; word++)
					steps[word] = u_Scratch.Load(GetScratchAddress(ST_SCRATCH_CELL_STEPS + word, voxel));
				[unroll]
				for (uint row = 0u; row < uint(ST_GI_CELLS); row++)
				{
					[unroll]
					for (uint subColumn = 0u; subColumn < uint(ST_GI_CELLS * ST_GI_CELLS); subColumn++)
					{
						uint cell = subColumn % uint(ST_GI_CELLS) + uint(ST_GI_CELLS) * (row + uint(ST_GI_CELLS) * (subColumn / uint(ST_GI_CELLS)));
						subSums[subColumn] += UnpackSignedNibble(steps[cell / 8u], cell % 8u);
						if (subSums[subColumn] != 0)
							inside |= cell < 32u ? uint2(1u << cell, 0u) : uint2(0u, 1u << (cell - 32u));
					}
				}
			}
			if (any(inside != uint2(0u, 0u)))
			{
				uint address = GetScratchAddress(ST_SCRATCH_CELLS, voxel);
				uint highAddress = GetScratchAddress(ST_SCRATCH_CELLS + 1u, voxel);
				u_Scratch.Store(address, u_Scratch.Load(address) | inside.x);
				u_Scratch.Store(highAddress, u_Scratch.Load(highAddress) | inside.y);
			}
		}
		if (sum == 0)
			continue;
		// Inside a closed mesh: interior where nothing marked it, and solid where a face only touched it from the front (a box's
		// bottom layer on a floor's top).
		if ((key >> 30) == 0u)
			u_Scratch.Store(GetScratchAddress(ST_SCRATCH_KEYS, voxel), ST_VOXEL_CLASS_INTERIOR << 30);
		else if ((key & ST_VOXEL_KEY_SOLID) == 0u)
			u_Scratch.Store(GetScratchAddress(ST_SCRATCH_KEYS, voxel), key | ST_VOXEL_KEY_SOLID);
	}
}
