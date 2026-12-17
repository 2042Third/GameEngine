#include "Include/Common.slang"

#include "Include/Voxelize.slang"

// One thread per triangle of the batch's triangle groups (a group of 64 threads per VoxelBatch record): its winding steps for
// closed meshes (radiance-cascades-lab's winding_steps, turned to columns along +y), then its voxels in its region. A small
// triangle (its bounds hold at most ST_GI_SMALL_TRIANGLE_VOXELS voxels) writes them itself; a large one lists
// the 8^3 tiles of its bounds it overlaps for GI/VoxelTiles.comp (one 220 m road triangle would keep one thread busy for
// milliseconds), or walks them itself when the list is full.

// For a closed mesh: every column of the region (voxel centers along +y) whose line crosses the triangle gets +1 where the line
// enters the mesh and -1 where it leaves, at the first voxel whose center is above the crossing (the region's first layer
// for crossings below it, nothing for crossings above). GI/VoxelFill.comp sums them upward. Where the voxels keep their cells,
// the crossings below the region's first cell row's centers also go to the column's first voxel (ST_SCRATCH_CELL_BELOW: its
// line's, and where a sub-column's own differ, AddCellStepsBelow); those above are RecordCellCrossings'.
void AddWindingSteps(VoxelTriangle triangle)
{
	WindingTriangle winding = GetWindingTriangle(triangle);
	if (winding.Step == 0)
		return;
	// The lines are moved off the half-voxel grid a little, so no mesh edge lies on one.
	static const float2 c_Offset = float2(0.5 + 0.00137, 0.5 + 0.00291);
	VoxelRegion region = triangle.Region;
	int2 low = max(int2(floor(min(min(winding.A, winding.B), winding.C) - c_Offset)) + 1, region.Minimum.xz);
	int2 high = min(int2(floor(max(max(winding.A, winding.B), winding.C) - c_Offset)), region.Maximum.xz - 1);
	int height = region.Maximum.y - region.Minimum.y;
	bool cells = KeepsCells();
	float cellsBelow = float(region.Minimum.y) + 0.5 / float(ST_GI_CELLS); // Crossings below: they count from the first cell row on
	uint previous;
	for (int z = low.y; z <= high.y; z++)
	{
		for (int x = low.x; x <= high.x; x++)
		{
			float y;
			if (!CrossesWinding(winding, float2(float(x), float(z)) + c_Offset, y))
				continue;
			int layer = max(int(floor(y - 0.5)) + 1 - region.Minimum.y, 0);
			if (layer < height)
				u_Scratch.InterlockedAdd(GetScratchAddress(ST_SCRATCH_WINDING, GetScratchVoxel(region, int3(x, layer, z) - int3(region.Minimum.x, 0, region.Minimum.z))),
					uint(winding.Step), previous);
			if (cells && y < cellsBelow)
				u_Scratch.InterlockedAdd(GetScratchAddress(ST_SCRATCH_CELL_BELOW, GetScratchVoxel(region, int3(x - region.Minimum.x, 0, z - region.Minimum.z))),
					uint(winding.Step), previous);
		}
	}
}

// Where the voxels keep their cells, what each sub-column's crossings below the region's first cell row differ from its column's
// line's (ST_SCRATCH_CELL_BELOW_SUBS of the column's first voxel, a signed count a sub-column): the columns along the triangle's
// edges and along the line where it passes the region's bottom; elsewhere all sixteen sub-columns cross it where the line does.
void AddCellStepsBelow(VoxelTriangle triangle)
{
	WindingTriangle winding = GetWindingTriangle(triangle);
	if (winding.Step == 0)
		return;
	VoxelRegion region = triangle.Region;
	float cellsBelow = float(region.Minimum.y) + 0.5 / float(ST_GI_CELLS);
	if (min(min(winding.Heights.x, winding.Heights.y), winding.Heights.z) >= cellsBelow)
		return;
	static const float2 c_Offset = float2(0.5 + 0.00137, 0.5 + 0.00291);
	float2 lowCorner = min(min(winding.A, winding.B), winding.C);
	float2 highCorner = max(max(winding.A, winding.B), winding.C);
	int2 low = max(int2(floor(lowCorner)) - 1, region.Minimum.xz);
	int2 high = min(int2(floor(highCorner)) + 1, region.Maximum.xz - 1);
	// The sub-columns' lines of a column lie within [x + first, x + last] (and z): the corners that bound them.
	float first = 0.5 / float(ST_GI_CELLS);
	float last = 1.0 - first;
	uint previous;
	for (int z = low.y; z <= high.y; z++)
	{
		for (int x = low.x; x <= high.x; x++)
		{
			float2 column = float2(float(x), float(z));
			float y;
			int center = CrossesWinding(winding, column + c_Offset, y) && y < cellsBelow ? 1 : 0;
			// Whether all sixteen lines take the same part: every corner of their bounds strictly inside the triangle or all outside
			// one of its edges, and the plane's height over all of them on one side of the region's bottom.
			bool inside = true;
			bool outside = false;
			float lowest = 1e30;
			float highest = -1e30;
			float3 outsideCount = float3(0.0, 0.0, 0.0);
			[unroll]
			for (uint corner = 0u; corner < 4u; corner++)
			{
				float2 p = column + float2((corner & 1u) != 0u ? last : first, (corner & 2u) != 0u ? last : first) + c_CellLineOffset;
				float3 edges = float3(EdgeFunction(winding.B, winding.C, p), EdgeFunction(winding.C, winding.A, p), EdgeFunction(winding.A, winding.B, p));
				inside = inside && all(edges > float3(0.0, 0.0, 0.0));
				outsideCount += select(edges < float3(0.0, 0.0, 0.0), float3(1.0, 1.0, 1.0), float3(0.0, 0.0, 0.0));
				float h = (edges.x * winding.Heights.x + edges.y * winding.Heights.y + edges.z * winding.Heights.z) / winding.Area;
				lowest = min(lowest, h);
				highest = max(highest, h);
			}
			outside = any(outsideCount == float3(4.0, 4.0, 4.0));
			uint2 differences = uint2(0u, 0u);
			if ((inside || outside) && (highest < cellsBelow || lowest >= cellsBelow))
			{
				int own = inside && highest < cellsBelow ? 1 : 0;
				if (own == center)
					continue;
				uint word = 0u;
				[unroll]
				for (uint field = 0u; field < 8u; field++)
					word += PackSignedNibble((own - center) * winding.Step, field);
				differences = uint2(word, word);
			}
			else
			{
				for (uint subColumn = 0u; subColumn < uint(ST_GI_CELLS * ST_GI_CELLS); subColumn++)
				{
					float subHeight;
					int own = CrossesWinding(winding, GetCellLine(int2(x, z), subColumn), subHeight) && subHeight < cellsBelow ? 1 : 0;
					uint value = PackSignedNibble((own - center) * winding.Step, subColumn % 8u);
					if (subColumn < 8u)
						differences.x += value;
					else
						differences.y += value;
				}
			}
			uint firstVoxel = GetScratchVoxel(region, int3(x - region.Minimum.x, 0, z - region.Minimum.z));
			if (differences.x != 0u)
				u_Scratch.InterlockedAdd(GetScratchAddress(ST_SCRATCH_CELL_BELOW_SUBS, firstVoxel), differences.x, previous);
			if (differences.y != 0u)
				u_Scratch.InterlockedAdd(GetScratchAddress(ST_SCRATCH_CELL_BELOW_SUBS + 1u, firstVoxel), differences.y, previous);
		}
	}
}

// The share of each voxel's face an emissive small triangle covers (radiance-cascades-lab: an 18 cm lens in 25 cm voxels glowed
// like one twice its size): its area in voxel faces over the voxels it touches in one layer. The voxels add their triangles'
// shares, so a glowing surface's voxels in a layer sum to its area whatever its triangles and its place on the grid.
float GetEmissionCoverage(VoxelTriangle triangle, int3 low, int3 high)
{
	float3 normal = cross(triangle.B - triangle.A, triangle.C - triangle.A);
	float area = 0.5 * sqrt(dot(normal, normal));
	float3 facing = abs(normal);
	int axis = facing.x > facing.y ? (facing.x > facing.z ? 0 : 2) : (facing.y > facing.z ? 1 : 2);
	float layers = float(high[axis] - low[axis] + 1);
	float touched = 0.0;
	for (int z = low.z; z <= high.z; z++)
	{
		for (int y = low.y; y <= high.y; y++)
		{
			for (int x = low.x; x <= high.x; x++)
				touched += TriangleBoxOverlap(float3(x, y, z) + 0.5, float3(0.5, 0.5, 0.5), triangle.A, triangle.B, triangle.C) ? 1.0 : 0.0;
		}
	}
	return area * layers / max(touched, 1.0);
}

[numthreads(64, 1, 1)]
void main(uint3 groupID : SV_GroupID, uint localIndex : SV_GroupIndex)
{
	if (groupID.x >= u_Pass.GroupCount)
		return;
	uint group = u_Pass.FirstGroup + groupID.x;
	VoxelTriangle triangle;
	if (!LoadVoxelTriangle(group, localIndex, triangle))
		return;
	if ((triangle.Flags & ST_VOXEL_ITEM_CLOSED) != 0u)
	{
		AddWindingSteps(triangle);
		if (KeepsCells())
			AddCellStepsBelow(triangle);
	}
	if ((triangle.Flags & ST_VOXEL_ITEM_FILL_ONLY) != 0u)
		return;

	// The voxels of its bounds within the region (anchor-relative).
	VoxelRegion region = triangle.Region;
	float3 lowCorner = min(min(triangle.A, triangle.B), triangle.C);
	float3 highCorner = max(max(triangle.A, triangle.B), triangle.C);
	if (any(highCorner < float3(region.Minimum.xyz)) || any(lowCorner > float3(region.Maximum.xyz)))
		return;
	// Touching counts: a face on a voxel boundary marks the voxels on both sides. Whether a triangle is small, and its coverage,
	// follow its whole bounds, never the region's part of them: a voxel is the same however the window is cut into regions.
	int3 fullLow = int3(ceil(lowCorner)) - 1;
	int3 fullHigh = int3(floor(highCorner));
	int3 low = max(fullLow, region.Minimum.xyz);
	int3 high = min(fullHigh, region.Maximum.xyz - 1);
	if (any(high < low))
		return;
	int3 fullCount = fullHigh - fullLow + 1;
	uint emission = any(triangle.Emission > float3(0.0, 0.0, 0.0)) ? PackRGB9E5(triangle.Emission) : 0u;
	// Each axis first: the product of a large triangle's counts (1,300 voxels an axis, 130 m at level 0) passes 2^31.
	if (all(fullCount <= int3(ST_GI_SMALL_TRIANGLE_VOXELS, ST_GI_SMALL_TRIANGLE_VOXELS, ST_GI_SMALL_TRIANGLE_VOXELS))
		&& fullCount.x * fullCount.y * fullCount.z <= ST_GI_SMALL_TRIANGLE_VOXELS)
	{
		uint coverage = emission != 0u ? uint(round(GetEmissionCoverage(triangle, fullLow, fullHigh) * ST_GI_COVERAGE_FIXED_POINT)) : 0u;
		for (int z = low.z; z <= high.z; z++)
		{
			for (int y = low.y; y <= high.y; y++)
			{
				for (int x = low.x; x <= high.x; x++)
				{
					if (TriangleBoxOverlap(float3(x, y, z) + 0.5, float3(0.5, 0.5, 0.5), triangle.A, triangle.B, triangle.C))
						WriteVoxel(triangle, int3(x, y, z) - region.Minimum.xyz, emission, coverage);
				}
			}
		}
		return;
	}

	// Large: the tiles (8^3, from the region's minimum) of its bounds that it overlaps. A large glowing triangle covers the voxels it
	// touches (its edges' are a small share of them).
	const uint coverage = uint(ST_GI_COVERAGE_FIXED_POINT);
	int3 firstTile = (low - region.Minimum.xyz) / ST_GI_TILE_VOXELS;
	int3 lastTile = (high - region.Minimum.xyz) / ST_GI_TILE_VOXELS;
	uint previous;
	for (int tz = firstTile.z; tz <= lastTile.z; tz++)
	{
		for (int ty = firstTile.y; ty <= lastTile.y; ty++)
		{
			for (int tx = firstTile.x; tx <= lastTile.x; tx++)
			{
				int3 origin = int3(tx, ty, tz) * ST_GI_TILE_VOXELS;
				float3 center = float3(region.Minimum.xyz + origin) + 0.5 * ST_GI_TILE_VOXELS;
				if (!TriangleBoxOverlap(center, float3(0.5, 0.5, 0.5) * ST_GI_TILE_VOXELS, triangle.A, triangle.B, triangle.C))
					continue;
				uint slot;
				u_TileArguments.InterlockedAdd(0u, 1u, slot);
				if (slot < ST_GI_MAX_TILES)
				{
					u_Tiles[slot] = uint2((group << 6) | localIndex, uint(origin.x) | (uint(origin.y) << 10) | (uint(origin.z) << 20));
					continue;
				}
				// The list is full: take the slot back (the count ends at ST_GI_MAX_TILES) and walk the tile here, slowly but
				// completely, so no region is left with triangles missing.
				u_TileArguments.InterlockedAdd(0u, 0xFFFFFFFFu, previous);
				u_Counters.InterlockedAdd(ST_GI_COUNTER_TILE_OVERFLOW, 1u, previous);
				int3 tileLow = max(region.Minimum.xyz + origin, low);
				int3 tileHigh = min(region.Minimum.xyz + origin + ST_GI_TILE_VOXELS - 1, high);
				for (int z = tileLow.z; z <= tileHigh.z; z++)
				{
					for (int y = tileLow.y; y <= tileHigh.y; y++)
					{
						for (int x = tileLow.x; x <= tileHigh.x; x++)
						{
							if (TriangleBoxOverlap(float3(x, y, z) + 0.5, float3(0.5, 0.5, 0.5), triangle.A, triangle.B, triangle.C))
								WriteVoxel(triangle, int3(x, y, z) - region.Minimum.xyz, emission, coverage);
						}
					}
				}
			}
		}
	}
}
