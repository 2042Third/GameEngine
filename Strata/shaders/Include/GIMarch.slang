#ifndef STRATA_GI_MARCH_SLANG
#define STRATA_GI_MARCH_SLANG

// A probe ray's march through global illumination's voxel clipmap (GI/CascadeMarch.comp, GI/FieldReduce.comp; Docs/DeveloperGuide.md,
// "Global illumination"). Needs the levels' radiance (the march's bindings).

#include "Include/Common.slang"

#include "Include/GIProbes.slang"

#ifdef ST_GI_CELL_MARCH
// The levels' sub-voxel cells (GlobalIlluminationLayout::Cells; the ...Cells variants of the march's passes, which the renderer
// picks where the voxels keep them): a march that reads them never crosses a solid cell (Docs/DeveloperGuide.md, "Global
// illumination", the cell march).
// The most cells a segment of a march step (ST_GI_STEP_VOXELS voxels: 3 cells) enters: at most 3 along each axis, and the one
// it starts in, with room to spare.
#define ST_GI_CELL_SEARCH_CELLS 12u

Texture3D<uint4> u_GICells0 : register(t67);
Texture3D<uint4> u_GICells1 : register(t68);
Texture3D<uint4> u_GICells2 : register(t69);
Texture3D<uint4> u_GICells3 : register(t70);

// The cells of a level's voxel at window-local voxel index `local` (bit x + 4 y + 16 z, the low word first).
uint2 LoadLevelCells(uint level, int3 local)
{
	int4 texel = int4(GetVoxelTexel(level, local), 0);
	uint4 value;
	if (level == 0u)
		value = u_GICells0.Load(texel);
	else if (level == 1u)
		value = u_GICells1.Load(texel);
	else if (level == 2u)
		value = u_GICells2.Load(texel);
	else
		value = u_GICells3.Load(texel);
	return UnpackCellTexel(value);
}

// Whether the cell `cell` (in cells from the level's window corner) is solid in `cells`, its voxel's.
bool IsCellBitSet(uint2 cells, int3 cell, int3 voxel)
{
	int3 inVoxel = cell - voxel * ST_GI_CELLS;
	uint bit = uint(inVoxel.x + ST_GI_CELLS * (inVoxel.y + ST_GI_CELLS * inVoxel.z));
	return (((bit < 32u ? cells.x : cells.y) >> (bit & 31u)) & 1u) != 0u;
}

// Whether a camera-relative point lies in a solid cell of `level`.
bool IsInSolidCell(uint level, float3 position)
{
	GIVoxelLevel data = u_GI.Levels[level];
	int3 cell = int3(floor((position - data.Origin.xyz) / (data.Origin.w / float(ST_GI_CELLS))));
	int3 voxel = int3(floor(float3(cell) / float(ST_GI_CELLS)));
	uint2 cells = LoadLevelCells(level, voxel);
	return (cells.x | cells.y) != 0u && IsCellBitSet(cells, cell, voxel);
}

// The distance along the ray at which it enters the first solid cell of `level` over [t0, t1], -1 where it enters none: the cells
// it crosses (a 3D DDA, Amanatides and Woo), a voxel without solid cells crossed in one step (most of those a march asks about lie
// beside a surface, in the trilinear tent of its voxels), each voxel's cells loaded once. Solid cells before the ray has been in
// an open one (`opened`, carried from segment to segment) do not count: a ray that starts inside a solid (a probe in a wall's
// surface cells, a bent ray's start) leaves it, as the trilinear march leaves its own sample to the probe's validity. The
// segments asked about are a march step (ST_GI_STEP_VOXELS voxels) or less: at most ST_GI_CELL_SEARCH_CELLS steps.
float FindSolidCell(float3 origin, float3 direction, float t0, float t1, uint level, inout bool opened)
{
	GIVoxelLevel data = u_GI.Levels[level];
	float cellSize = data.Origin.w / float(ST_GI_CELLS);
	// In cells from the window's corner: the point at t is entry + (t - t0) / perCell.
	float3 entry = (origin + direction * t0 - data.Origin.xyz) / cellSize;
	float3 perCell;
	[unroll]
	for (uint axis = 0u; axis < 3u; axis++)
		perCell[axis] = abs(direction[axis]) > 1e-8 ? cellSize / direction[axis] : 0.0;
	int3 cell = int3(floor(entry));
	int3 loaded = int3(-2147483647, 0, 0);
	uint2 cells = uint2(0u, 0u);
	float t = t0;
	[loop]
	for (uint index = 0u; index < ST_GI_CELL_SEARCH_CELLS; index++)
	{
		// Floor division by the cells a voxel: the window-local coordinates may be negative just outside the window.
		int3 voxel = int3(floor(float3(cell) / float(ST_GI_CELLS)));
		if (any(voxel != loaded))
		{
			loaded = voxel;
			cells = LoadLevelCells(level, voxel);
		}
		bool empty = (cells.x | cells.y) == 0u;
		if (!empty && IsCellBitSet(cells, cell, voxel))
		{
			if (opened)
				return t;
		}
		else
			opened = true;
		// The next boundary the ray crosses: the cell's, or in a voxel without solid cells the voxel's.
		int3 first = empty ? voxel * ST_GI_CELLS : cell;
		int3 width = empty ? int3(ST_GI_CELLS, ST_GI_CELLS, ST_GI_CELLS) : int3(1, 1, 1);
		float3 crossing;
		[unroll]
		for (uint axis = 0u; axis < 3u; axis++)
		{
			float boundary = float(direction[axis] > 0.0 ? first[axis] + width[axis] : first[axis]);
			crossing[axis] = perCell[axis] != 0.0 ? t0 + (boundary - entry[axis]) * perCell[axis] : 3.0e38;
		}
		uint across = crossing.x <= crossing.y && crossing.x <= crossing.z ? 0u : (crossing.y <= crossing.z ? 1u : 2u);
		t = max(crossing[across], t);
		if (t > t1)
			break;
		// The cell the ray enters: on the crossed axis the one beyond the boundary, on the others where the ray is.
		float3 point = entry + (t - t0) * direction / cellSize;
		cell = int3(floor(point));
		cell[across] = direction[across] > 0.0 ? first[across] + width[across] : first[across] - 1;
	}
	return -1.0;
}
#endif

// One ray's own light (rgb, scaled luminance) and transmittance (a) over [start - leadIn, end) (top: until it leaves every level,
// `left`), from `minimumLevel` up, ST_GI_STEP_VOXELS voxels of the level sampled a step, front to back. The lead-in (meters
// before `start`: the orphan rays' and the merge's guard, GIMerge.slang) absorbs only solid voxels (partial ones,
// alpha-masked or the layer in front of a face on the grid, are taken once, in the interval) and gathers no light. Each run of
// occupied samples takes the light read at its samples up to ST_GI_REFRESH_OCCUPANCY full (the layer in front of the surface the
// ray entered; one read at the run's first sample and nothing deeper, so a thin wall's sunlit far face never lights its near
// one), each weighted by what the samples from it on absorb: a ray grazing a floor is absorbed where it reaches the floor's
// sunlit patch, not where it first touched the floor's layer before it. `hit` receives the distances at which the ray is
// absorbed past its origin: x the sum of each sample's absorbed share times its distance, y times its square, z the shares' sum
// (FieldReduce.comp's depth moments). The origin's own sample is the probe's validity, not a hit: a probe half in a wall's
// surface sees the room on its open side. What the cutoff leaves is in none.
// With the cells (ST_GI_CELL_MARCH) a ray also stops at the first solid cell it enters, wherever the samples fall: the trilinear
// occupancy, sampled every ST_GI_STEP_VOXELS voxels, let rays through walls thinner than its tent at grazing angles and through
// coarse voxels a thin wall half fills (the paired and sealed rooms' leaks). A ray that starts in a solid leaves it first
// (FindSolidCell), one that enters a solid cell in its lead-in is closed without light, and one that enters a solid cell in its
// interval takes the light read half a cell before the cell, as a run's first sample, by the transmittance it reached the cell
// with, and is absorbed there.
float4 MarchRayFrom(float3 origin, float3 direction, float start, float end, bool top, uint minimumLevel, float leadIn, out bool left, out float3 hit)
{
	float transmittance = 1.0;
	hit = float3(0.0, 0.0, 0.0);
	float hitTransmittance = 1.0;
	float3 light = float3(0.0, 0.0, 0.0);
	bool inRun = false;
	left = false;
	float3 runRadiance = float3(0.0, 0.0, 0.0);
	float runWeight = 0.0;
	float t = max(0.0, start - leadIn);
#ifdef ST_GI_CELL_MARCH
	float previousT = t;
	float previousOccupancy = 0.0;
	uint previousLevel = minimumLevel;
	bool opened = false;
#endif
	[loop]
	for (uint step = 0u; step < ST_GI_MAX_MARCH_STEPS && (top || t < end); step++)
	{
		uint finest;
		float3 position = origin + direction * t;
		float occupancy = SampleOccupancy(position, minimumLevel, finest);
		if (finest == ST_GI_MAX_VOXEL_LEVELS)
		{
			left = true;
			break;
		}
#ifdef ST_GI_CELL_MARCH
		// The cells: a solid cell the ray entered since the last sample ends it there (searched where the samples hold any
		// occupancy, or while the ray is still in the solid it started in).
		float solidT = -1.0;
		if (step == 0u)
			opened = occupancy <= 0.0 || !IsInSolidCell(finest, position);
		else if (occupancy > 0.0 || previousOccupancy > 0.0 || !opened)
			solidT = FindSolidCell(origin, direction, previousT, t, previousLevel, opened);
		previousT = t;
		previousOccupancy = occupancy;
		previousLevel = finest;
		[branch]
		if (solidT >= 0.0)
		{
			if (solidT < start)
			{
				// Closed in the lead-in, without light: taking the light half a cell before the cell there (as in the interval) let
				// the paired rooms' room B read 0.99 of its bound's 0.65 by its east wall's foot.
				light = float3(0.0, 0.0, 0.0);
				runWeight = 0.0;
				transmittance = 0.0;
				break;
			}
			if (!inRun)
			{
				light += runWeight * runRadiance;
				runWeight = 0.0;
				float before = max(solidT - 0.5 * u_GI.Levels[finest].Origin.w / float(ST_GI_CELLS), 0.0);
				runRadiance = SampleSurfaceRadiance(origin + direction * before, minimumLevel, direction);
			}
			runWeight += transmittance;
			if (solidT > 0.0)
				hit += hitTransmittance * float3(solidT, solidT * solidT, 1.0);
			transmittance = 0.0;
			break;
		}
#endif
		if (occupancy > 0.0 && (t >= start || occupancy >= ST_GI_LEAD_IN_OCCUPANCY))
		{
			if (!inRun || occupancy <= ST_GI_REFRESH_OCCUPANCY)
			{
				light += runWeight * runRadiance;
				runWeight = 0.0;
				runRadiance = SampleSurfaceRadiance(position, minimumLevel, direction);
			}
			inRun = true;
			float absorbed = saturate(occupancy * ST_GI_OCCUPANCY_GAIN);
			if (t >= start)
				runWeight += transmittance * absorbed;
			if (t > 0.0)
			{
				hit += hitTransmittance * absorbed * float3(t, t * t, 1.0);
				hitTransmittance *= 1.0 - absorbed;
			}
			transmittance *= 1.0 - absorbed;
			if (transmittance < ST_GI_TRANSMITTANCE_CUTOFF)
				break;
		}
		else
		{
			light += runWeight * runRadiance;
			runWeight = 0.0;
			inRun = false;
		}
		t += ST_GI_STEP_VOXELS * u_GI.Levels[finest].Origin.w;
	}
	light += runWeight * runRadiance;
	if (transmittance < ST_GI_TRANSMITTANCE_CUTOFF)
		transmittance = 0.0;
	return float4(light, transmittance);
}

// MarchRayFrom without a lead-in: a cascade's own rays (the merge's bent rays continue each other from the probe on, so nothing
// before an interval's start is left to absorb).
float4 MarchRay(float3 origin, float3 direction, float start, float end, bool top, uint minimumLevel, out bool left, out float3 hit)
{
	return MarchRayFrom(origin, direction, start, end, top, minimumLevel, 0.0, left, hit);
}

// The share of a probe's rays that it marches on itself (GIMerge.slang's MarchOrphanRay) instead of the merge's bent rays: 0 where
// its eight parents in the next cascade weigh u_GI.Merge.x or more in all (their trilinear weights times their validity; all
// eight weigh 1), rising to 1 where none weighs anything (all of them dead, inside walls and solids: a nook's). Only the cascades
// above the first (CascadeMarch.comp) march such rays: cascade 0's into the field (FieldReduce.comp) changed nothing at High and
// cost 0.7 ms at 3840 x 2160 (its groups wait for their slowest ray).
float GetOrphanShare(float parentWeight)
{
	float weight = u_GI.Merge.x;
	return weight > 0.0 ? 1.0 - saturate(parentWeight / weight) : 0.0;
}

#endif
