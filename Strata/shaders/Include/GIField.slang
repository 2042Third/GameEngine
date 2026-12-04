#ifndef STRATA_GI_FIELD_SLANG
#define STRATA_GI_FIELD_SLANG

// Global illumination's irradiance field as the scene passes read it (Docs/DeveloperGuide.md, "Global illumination"): b3 of the
// scene layout (RenderData::GIFieldConstants, zero without GI), the field's harmonics (SRV 35) and ambient cubes (SRV 55), cascade
// 0's validity (SRV 37), its probes' depth moments (SRV 54) and voxel levels 0-2 (SRV 38-40) for the gather's visibility, and the
// near probes' harmonics, ambient cubes, validity and depth moments (SRV 61-64; GlobalIlluminationLayout::NearProbes), which the
// scene passes read where they reach. Everything is world data: no screen input.

#include "Include/Common.slang"

#include "Include/GlobalIllumination.slang"
#include "Include/SphericalHarmonics.slang"

struct GIFieldConstants
{
	float4 FieldOrigin;          // xyz: the field's minimum corner, camera-relative (cascade 0's probe i at + (i + 0.5) spacings); w: s0
	float4 FieldSize;            // xyz: cascade 0's probes per axis; w: 1 when the field is used this frame (ran, not pending)
	float4 FieldFade;            // xyz: the half extents around the camera where the field's weight reaches 0 (m); w: the fade (m)
	float4 VoxelOrigin[3];       // Levels 0-2: xyz the window's minimum corner, camera-relative (m); w the voxel size, 0 when not valid
	int4 VoxelTexel[3];          // xyz: the minimum corner's texel
	int4 VoxelValidMinimum[3];   // xyz: the valid box's first voxel, relative to the window's minimum corner
	int4 VoxelValidMaximum[3];   // xyz: one past its last voxel
	float4 VoxelDimensions;      // xyz: voxels per axis; w: 1 when drawn points in gaps the voxels close take the gap's light
	int4 FieldTexel;             // xyz: the field's textures hold probe i at texel (i + FieldTexel) mod the grid (toroidal)
	float4 NearOrigin;           // The near probes: xyz their grid's minimum corner, camera-relative; w their spacing
	float4 NearSize;             // xyz: the near probes per axis; w: 1 when they are used this frame
	float4 NearFade;             // xyz: the half extents around the camera where their weight reaches 0; w: the fade (m)
	int4 NearTexel;              // xyz: their textures hold near probe i at texel (i + NearTexel) mod the grid (toroidal)
	float4 NearBias;             // x: the lookup point's move along the normal, y: the visibility point's toward the viewer (m)
};
ConstantBuffer<GIFieldConstants> u_GIField : register(b3);

#ifdef ST_GI_FIELD_AMBIENT_CUBE
Texture3D<float4> u_GIFieldCubes : register(t35);
#else
Texture3D<float4> u_GIFieldHarmonics : register(t35);
Texture3D<float4> u_GIFieldCubes : register(t55);
// The near probes, which only the scene passes read (re-injection and the probes view read cascade 0's field alone).
#define ST_GI_FIELD_NEAR_PROBES
Texture3D<float4> u_GINearHarmonics : register(t61);
Texture3D<float4> u_GINearCubes : register(t62);
Texture3D<float4> u_GINearValidity : register(t63);
Texture3D<uint> u_GINearDepth : register(t64); // As SRV 54
#endif
Texture3D<float4> u_GIFieldValidity : register(t37);
Texture3D<float4> u_GIFieldVoxels0 : register(t38);
Texture3D<float4> u_GIFieldVoxels1 : register(t39);
Texture3D<float4> u_GIFieldVoxels2 : register(t40);
Texture3D<uint> u_GIFieldDepth : register(t54); // Two halves a texel (PackHalf2x16): the mean and the variance

// The field's weight at a camera-relative point: 1 within its full extent around the camera, falling to 0 over the fade (by the
// distance from the camera, not from the snapped field, so it moves continuously), times FieldSize.w (0 while pending).
float GetFieldWeight(float3 position)
{
	float3 margin = u_GIField.FieldFade.xyz - abs(position);
	return u_GIField.FieldSize.w * saturate(min(margin.x, min(margin.y, margin.z)) / max(u_GIField.FieldFade.w, 1e-4));
}

// The grids the gather reads: cascade 0's field, or (near) the near probes (GlobalIlluminationLayout::NearProbes), cascade-0
// probes at half its spacing near the camera with textures of their own. Macros, read where they are used: re-injection and the
// probes view, which compile none of the near probes' code, then read the field's values where they use them, as they did (the
// field's history needs the same light, to the bit, in every compile of re-injection, and the driver compiled a gather that read
// its grid from a struct differently from one pipeline to the next: a rounding step between two renderers' harmonics). The
// near probes' biases are in voxels (RenderData::c_GINearGatherNormalBiasVoxels, ViewBiasVoxels; passed in meters), the field's
// ST_GI_GATHER_NORMAL_BIAS and ST_GI_GATHER_VIEW_BIAS of its spacings.
#ifdef ST_GI_FIELD_NEAR_PROBES
#define ST_GI_GRID_ORIGIN(near) ((near) ? u_GIField.NearOrigin.xyz : u_GIField.FieldOrigin.xyz)
#define ST_GI_GRID_SPACING(near) ((near) ? u_GIField.NearOrigin.w : u_GIField.FieldOrigin.w)
#define ST_GI_GRID_SIZE(near) ((near) ? int3(u_GIField.NearSize.xyz) : int3(u_GIField.FieldSize.xyz))
#define ST_GI_GRID_TEXEL(near) ((near) ? u_GIField.NearTexel.xyz : u_GIField.FieldTexel.xyz)
#define ST_GI_GRID_NORMAL_BIAS(near, spacing) ((near) ? u_GIField.NearBias.x : ST_GI_GATHER_NORMAL_BIAS * (spacing))
#define ST_GI_GRID_VIEW_BIAS(near, spacing) ((near) ? u_GIField.NearBias.y : ST_GI_GATHER_VIEW_BIAS * (spacing))
#else
#define ST_GI_GRID_ORIGIN(near) u_GIField.FieldOrigin.xyz
#define ST_GI_GRID_SPACING(near) u_GIField.FieldOrigin.w
#define ST_GI_GRID_SIZE(near) int3(u_GIField.FieldSize.xyz)
#define ST_GI_GRID_TEXEL(near) u_GIField.FieldTexel.xyz
#define ST_GI_GRID_NORMAL_BIAS(near, spacing) (ST_GI_GATHER_NORMAL_BIAS * (spacing))
#define ST_GI_GRID_VIEW_BIAS(near, spacing) (ST_GI_GATHER_VIEW_BIAS * (spacing))
#endif

// Where a grid's textures hold one of its probes (they are toroidal: a scroll keeps every probe's texels): probe + the grid's
// texel offset less the grid where it passes it (both lie in [0, grid), so one subtraction does).
int3 GetStoredProbe(bool near, int3 probe)
{
	int3 grid = ST_GI_GRID_SIZE(near);
	int3 stored = probe + ST_GI_GRID_TEXEL(near);
	return stored - select(stored >= grid, grid, int3(0, 0, 0));
}

// A grid's textures (functions, not macros: a ternary would load from both).
float4 LoadProbeCube(bool near, int3 texel)
{
#ifdef ST_GI_FIELD_NEAR_PROBES
	if (near)
		return u_GINearCubes.Load(int4(texel, 0));
#endif
	return u_GIFieldCubes.Load(int4(texel, 0));
}

float4 LoadProbeValidity(bool near, int3 probe)
{
#ifdef ST_GI_FIELD_NEAR_PROBES
	if (near)
		return u_GINearValidity.Load(int4(probe, 0));
#endif
	return u_GIFieldValidity.Load(int4(probe, 0));
}

uint LoadProbeDepth(bool near, int4 texel)
{
#ifdef ST_GI_FIELD_NEAR_PROBES
	if (near)
		return u_GINearDepth.Load(texel);
#endif
	return u_GIFieldDepth.Load(texel);
}

// A probe's ambient cube read along a normal: n.x^2 E(+-X) + n.y^2 E(+-Y) + n.z^2 E(+-Z), the faces picked by the normal's signs
// (rgb irradiance over pi times ST_GI_RADIANCE_SCALE, a the sky share). `probe` is where its grid's textures hold it
// (GetStoredProbe).
float4 ReadStoredAmbientCube(int3 probe, float3 normal, bool near)
{
	int3 base = int3(probe.x * 3, probe.y * 2, probe.z);
	float3 squared = normal * normal;
	float4 x = LoadProbeCube(near, base + (normal.x >= 0.0 ? int3(0, 0, 0) : int3(1, 0, 0)));
	float4 y = LoadProbeCube(near, base + (normal.y >= 0.0 ? int3(2, 0, 0) : int3(0, 1, 0)));
	float4 z = LoadProbeCube(near, base + (normal.z >= 0.0 ? int3(1, 1, 0) : int3(2, 1, 0)));
	return squared.x * x + squared.y * y + squared.z * z;
}

// A cascade-0 probe of the field's grid (the probes view).
float4 ReadAmbientCube(int3 gridProbe, float3 normal)
{
	return ReadStoredAmbientCube(GetStoredProbe(false, gridProbe), normal, false);
}

// A cascade-0 probe's irradiance for a shading normal (rgb irradiance over pi times ST_GI_RADIANCE_SCALE, a the sky share), never
// below zero. Scene passes read the probe's spherical harmonics (SRV 35: FieldReduce.comp's coefficients times the basis at the
// normal), which turn smoothly with the normal, and never less than its ambient cube (SRV 55). The harmonics' kernel over the
// cosine mu to the normal, 1/4 + mu/2 + 5/32 (3 mu^2 - 1), follows the clamped cosine but is negative from 104 to 145 degrees off
// the normal (-0.04 at 122): a probe that sees a strong light behind the surface's plane, as the probes in front of a wall see the
// sun's patch on that wall, would read dark to black there. The cube's weights are negative nowhere: along an axis its face holds
// the light of the wall's own hemisphere and nothing from behind it, and between the axes it blends the axes' hemispheres, which
// reads low under even light (a rim 7% low: there the harmonics win) and takes some light from behind the plane (a wall between
// the axes glows around a sun patch on it; never black). The re-injection (GI/VoxelInject.comp) and the probes view read only the
// cubes, at SRV 35 (they define ST_GI_FIELD_AMBIENT_CUBE): their weights are never negative, so the bounces' series rises to its
// limit and stays there (the harmonics' negative lobes made it cycle by a rounding step, and still frames differed).
// `probe` is where its grid's textures hold it (GetStoredProbe).
float4 ReadProbeIrradiance(int3 probe, float3 normal, bool near)
{
	float4 cube = ReadStoredAmbientCube(probe, normal, near);
#ifdef ST_GI_FIELD_AMBIENT_CUBE
	return cube;
#else
	float basis[9];
	ProbeSHBasis(normal, basis);
	// Band 0's texel holds its coefficient times the basis already (FieldReduce.comp: the mean radiance, which fits the format
	// where the coefficient does not).
	basis[0] = 1.0;
	float4 sum = float4(0.0, 0.0, 0.0, 0.0);
	[unroll]
	for (uint coefficient = 0u; coefficient < 9u; coefficient++)
	{
		int4 texel = int4(probe.x * 3 + int(coefficient % 3u), probe.y * 3 + int(coefficient / 3u), probe.z, 0);
		float4 harmonic;
		if (near)
			harmonic = u_GINearHarmonics.Load(texel);
		else
			harmonic = u_GIFieldHarmonics.Load(texel);
		sum += basis[coefficient] * harmonic;
	}
	return max(sum, cube);
#endif
}

float SampleFieldVoxels(uint level, SamplerState repeat, float3 coordinate)
{
	if (level == 0u)
		return u_GIFieldVoxels0.SampleLevel(repeat, coordinate, 0.0).a;
	if (level == 1u)
		return u_GIFieldVoxels1.SampleLevel(repeat, coordinate, 0.0).a;
	return u_GIFieldVoxels2.SampleLevel(repeat, coordinate, 0.0).a;
}

// Whether a camera-relative point lies in a level's valid box, less ST_GI_LEVEL_GUARD_VOXELS (trilinear filtering reads beyond).
bool IsInFieldLevel(uint level, float3 position)
{
	float voxel = u_GIField.VoxelOrigin[level].w;
	if (voxel <= 0.0)
		return false;
	float3 local = (position - u_GIField.VoxelOrigin[level].xyz) / voxel;
	return all(local >= float3(u_GIField.VoxelValidMinimum[level].xyz) + ST_GI_LEVEL_GUARD_VOXELS)
		&& all(local <= float3(u_GIField.VoxelValidMaximum[level].xyz) - ST_GI_LEVEL_GUARD_VOXELS);
}

// The finest of levels 0-2 whose valid box holds both points (3: none).
uint FindFieldLevel(float3 a, float3 b)
{
	[loop]
	for (uint level = 0u; level < 3u; level++)
	{
		if (IsInFieldLevel(level, a) && IsInFieldLevel(level, b))
			return level;
	}
	return 3u;
}

float SampleFieldOccupancy(uint level, SamplerState repeat, float3 position)
{
	float voxel = u_GIField.VoxelOrigin[level].w;
	float3 coordinate = ((position - u_GIField.VoxelOrigin[level].xyz) / voxel + float3(u_GIField.VoxelTexel[level].xyz)) / u_GIField.VoxelDimensions.xyz;
	return SampleFieldVoxels(level, repeat, coordinate);
}

// The transmittance through the voxels from a probe to the point it lights (the gather's guard against walls):
// ST_GI_GATHER_GUARD_STEPS samples at fixed fractions of the segment, under a voxel apart over a cell's diagonal at either
// quality (a fixed count, so it changes continuously with the point), through the finest of levels 0-2 whose valid box holds
// both ends; none holds them: 0 (nothing tells whether a wall lies between, and dark is never a leak). Chebyshev's bound on a
// probe's 64 directions lets a thin wall seen at a grazing angle through; a solid voxel on the segment does not.
float GetFieldTransmittance(SamplerState repeat, float3 from, float3 to)
{
	uint level = FindFieldLevel(from, to);
	if (level >= 3u)
		return 0.0;
	float transmittance = 1.0;
	[loop]
	for (uint step = 0u; step < ST_GI_GATHER_GUARD_STEPS; step++)
	{
		float3 position = lerp(from, to, (float(step) + 0.5) / float(ST_GI_GATHER_GUARD_STEPS));
		transmittance *= 1.0 - smoothstep(ST_GI_GATHER_GUARD_CORE.x, ST_GI_GATHER_GUARD_CORE.y, SampleFieldOccupancy(level, repeat, position));
	}
	return transmittance;
}

// Whether a point lies before every ray of a cascade-0 probe around its direction hit anything (FieldReduce.comp's depth moments):
// nearer than the nearest of the four texels of the probe's tile around the direction's octahedral point, each texel's mean
// distance less twice its spread (meters). There the guard has nothing to find. `probe` is where its grid's textures hold it
// (GetStoredProbe).
bool LiesBeforeProbeHits(int3 probe, float3 probePosition, float3 target, bool near)
{
	float3 toTarget = target - probePosition;
	float distance = length(toTarget);
	if (distance <= 1e-5)
		return true;
	float interior = float(ST_GI_FIELD_DEPTH_TEXELS - 2);
	// Texel k of the tile spans [k, k + 1); the interior starts at 1, and the four texels are those around the point.
	float2 coordinate = (EncodeOctahedral(toTarget / distance) * 0.5 + 0.5) * interior + 0.5;
	int2 first = clamp(int2(floor(coordinate)), int2(0, 0), int2(ST_GI_FIELD_DEPTH_TEXELS - 2, ST_GI_FIELD_DEPTH_TEXELS - 2));
	int2 origin = probe.xy * ST_GI_FIELD_DEPTH_TEXELS + first;
	float2 a = UnpackHalf2x16(LoadProbeDepth(near, int4(origin, probe.z, 0)));
	float2 b = UnpackHalf2x16(LoadProbeDepth(near, int4(origin + int2(1, 0), probe.z, 0)));
	float2 c = UnpackHalf2x16(LoadProbeDepth(near, int4(origin + int2(0, 1), probe.z, 0)));
	float2 d = UnpackHalf2x16(LoadProbeDepth(near, int4(origin + int2(1, 1), probe.z, 0)));
	float4 nearest = float4(a.x, b.x, c.x, d.x) - 2.0 * sqrt(float4(a.y, b.y, c.y, d.y));
	return distance <= min(min(nearest.x, nearest.y), min(nearest.z, nearest.w));
}

// The point the gather's probes are asked about, moved out of a solid it lies in: within about a voxel of a perpendicular wall,
// floor or object (a concave corner, a contact) the biased point lies in that surface's voxels, where every probe's guard and
// grazing distances would hide it. Down the occupancy's gradient, ST_GI_GATHER_PUSH_STEPS times at most a voxel of the finest
// level holding it, each by how far its occupancy lies into ST_GI_GATHER_PUSH_OCCUPANCY (continuous: no step where a point starts
// to move). The gradient leads out on the side the point is nearer, so it never crosses a wall thicker than two voxels.
float3 PushOutOfSolid(SamplerState repeat, float3 position)
{
	uint level = FindFieldLevel(position, position);
	if (level >= 3u)
		return position;
	float h = u_GIField.VoxelOrigin[level].w;
	[loop]
	for (uint step = 0u; step < ST_GI_GATHER_PUSH_STEPS; step++)
	{
		float push = smoothstep(ST_GI_GATHER_PUSH_OCCUPANCY.x, ST_GI_GATHER_PUSH_OCCUPANCY.y, SampleFieldOccupancy(level, repeat, position));
		if (push <= 0.0)
			break;
		float3 gradient = float3(
			SampleFieldOccupancy(level, repeat, position + float3(h, 0.0, 0.0)) - SampleFieldOccupancy(level, repeat, position - float3(h, 0.0, 0.0)),
			SampleFieldOccupancy(level, repeat, position + float3(0.0, h, 0.0)) - SampleFieldOccupancy(level, repeat, position - float3(0.0, h, 0.0)),
			SampleFieldOccupancy(level, repeat, position + float3(0.0, 0.0, h)) - SampleFieldOccupancy(level, repeat, position - float3(0.0, 0.0, h)));
		float gradientLength = length(gradient);
		if (gradientLength < 1e-4)
			break;
		position -= gradient / gradientLength * (push * h);
	}
	return position;
}

// The eight probes of a grid around `biased` as the gather weighs them for a surface at `position` (SampleIrradianceField, below):
// rgb their irradiance's weighted sum, a their sky shares'; total receives the weights' sum, reachable what they would give
// before their visibility.
float4 GatherFieldProbes(bool near, SamplerState repeat, float3 biased, float3 position, float3 geometricNormal, float3 shadingNormal,
	float3 seen, out float total, out float reachable)
{
	float spacing = ST_GI_GRID_SPACING(near);
	int3 grid = ST_GI_GRID_SIZE(near);
	float3 coordinate = (biased - ST_GI_GRID_ORIGIN(near)) / spacing - 0.5;
	int3 base = int3(floor(coordinate));
	float3 fraction = coordinate - float3(base);
	float4 sum = float4(0.0, 0.0, 0.0, 0.0);
	total = 0.0;
	reachable = 0.0;
	[loop]
	for (uint corner = 0u; corner < 8u; corner++)
	{
		int3 offset = int3(int(corner & 1u), int((corner >> 1) & 1u), int((corner >> 2) & 1u));
		int3 probe = base + offset;
		if (any(probe < int3(0, 0, 0)) || any(probe >= grid))
			continue;
		float4 validity4 = LoadProbeValidity(near, probe);
		float validity = validity4.r;
		// Where the probe's light and distances were measured: moved off a surface it sat on (ProbeValidity.comp).
		float3 probePosition = ST_GI_GRID_ORIGIN(near) + (float3(probe) + 0.5) * spacing + DecodeProbeMove(validity4, spacing);
		float3 toProbe = probePosition - position;
		float facing = smoothstep(-0.05, 0.25, dot(toProbe * rsqrt(max(dot(toProbe, toProbe), 1e-8)), geometricNormal));
		float3 trilinear3 = select(offset != int3(0, 0, 0), fraction, 1.0 - fraction);
		float weight = trilinear3.x * trilinear3.y * trilinear3.z * facing * validity;
		reachable += weight;
		if (weight <= 0.0)
			continue;
		// The guard marches only where the probe's rays around the point hit something before it.
		int3 stored = GetStoredProbe(near, probe);
		if (!LiesBeforeProbeHits(stored, probePosition, seen, near))
			weight *= GetFieldTransmittance(repeat, probePosition, seen);
		if (weight <= 0.0)
			continue;
		sum += weight * ReadProbeIrradiance(stored, shadingNormal, near);
		total += weight;
	}
	return sum;
}

// One grid's irradiance at a point (SampleIrradianceField's, below, for the grid), `level` the finest voxel level holding it.
float3 SampleProbeGrid(bool near, uint level, SamplerState repeat, float3 position, float3 geometricNormal, float3 shadingNormal,
	float3 viewDirection, bool pushOut, out float openShare)
{
	float spacing = ST_GI_GRID_SPACING(near);
	float3 biased = position + geometricNormal * ST_GI_GRID_NORMAL_BIAS(near, spacing);
	float3 seen = biased + viewDirection * ST_GI_GRID_VIEW_BIAS(near, spacing);
	if (pushOut)
		seen = PushOutOfSolid(repeat, seen);
	float total;
	float reachable;
	float4 sum = GatherFieldProbes(near, repeat, biased, position, geometricNormal, shadingNormal, seen, total, reachable);
	float minimum = ST_GI_GATHER_MIN_VISIBLE * reachable;
	float3 irradiance = total > 0.0 ? sum.rgb / max(total, minimum) : float3(0.0, 0.0, 0.0);
	openShare = total > 0.0 ? sum.a / total : 0.0;
	// A drawn point its probes see too little of lies in a gap its voxels close (thinner than about one and a half voxels): its
	// probes there are dead or see only the gap's walls (the yard's car, 0.15 m off the ground, beyond level 0's reach, where level
	// 1's 0.2 m voxels hold no probe under it). The camera sees it, so the way from it toward the camera is open: it takes the light
	// where that way leaves the closed voxels into open space (the gap's opening as the camera sees it), darkened by how far in it
	// lies as the ground under a gap of c_GIGatherGapVoxels sees its opening (1 - d / sqrt(d^2 + g^2)), for the share of it the
	// probes do not see. Their own light is already faded by what they see and stays whole: blended toward the gap's it was faded
	// twice, and a partly seen point darker with the gap's light than without it. Only drawn surfaces: re-injection's points
	// inside walls must not take a wall's far side. The way leaves the closed voxels where their occupancy crosses
	// ST_GI_GATHER_EXIT_OCCUPANCY between two samples half a voxel apart (interpolated: by whole steps the light fell in bands), so
	// the depth is continuous in the point and the camera where the occupancy toward the camera falls through the threshold once.
	// It is not where a sample lies at the threshold and the voxels close again further on: just open, the search ends there (at
	// the first sample with no depth at all, the opening's light whole); just closed, it marches on to an opening far away, or
	// finds none. That is a crisp edge inside one voxel level (the release notes' known issues); a search that weighs every
	// opening on the way would be continuous and is another design. Where the point's level ends the voxel doubles, and with it
	// the steps, the gap and the guard's samples: a gap that crosses a level's edge shows it. Nothing found within
	// ST_GI_GATHER_EXIT_STEPS: what the probes give.
	if (pushOut && u_GIField.VoxelDimensions.w > 0.0 && (total < minimum || total <= 0.0))
	{
		float h = u_GIField.VoxelOrigin[level].w;
		float3 start = position + geometricNormal * (0.5 * h);
		// Closed: something in the voxels at the sample or a voxel along the normal from it (the gap's own soft layer is not the open).
		float closed = max(SampleFieldOccupancy(level, repeat, start), SampleFieldOccupancy(level, repeat, start + geometricNormal * h));
		float travelled = 0.0;
		bool found = closed < ST_GI_GATHER_EXIT_OCCUPANCY;
		[loop]
		for (uint step = 1u; step < ST_GI_GATHER_EXIT_STEPS && !found; step++)
		{
			float3 marched = start + viewDirection * (0.5 * h * float(step));
			if (!IsInFieldLevel(level, marched))
				break;
			float next = max(SampleFieldOccupancy(level, repeat, marched), SampleFieldOccupancy(level, repeat, marched + geometricNormal * h));
			if (next < ST_GI_GATHER_EXIT_OCCUPANCY)
			{
				// The sample before was closed (at or above the threshold) and this one is open: the crossing lies between them.
				travelled = 0.5 * h * (float(step) - (ST_GI_GATHER_EXIT_OCCUPANCY - next) / max(closed - next, 1e-6));
				found = true;
			}
			closed = next;
		}
		if (found)
		{
			float3 exitPoint = start + viewDirection * travelled;
			float3 fallbackBiased = exitPoint + geometricNormal * ST_GI_GRID_NORMAL_BIAS(near, spacing);
			float3 fallbackSeen = PushOutOfSolid(repeat, exitPoint + viewDirection * ST_GI_GRID_VIEW_BIAS(near, spacing));
			float fallbackTotal;
			float fallbackReachable;
			float4 exitLight = GatherFieldProbes(near, repeat, fallbackBiased, position, geometricNormal, shadingNormal, fallbackSeen,
				fallbackTotal, fallbackReachable);
			if (fallbackTotal > 0.0)
			{
				float gap = ST_GI_GATHER_GAP_VOXELS * h;
				float opening = 1.0 - travelled * rsqrt(travelled * travelled + gap * gap);
				float3 gapLight = exitLight.rgb / max(fallbackTotal, ST_GI_GATHER_MIN_VISIBLE * fallbackReachable) * opening;
				float seenShare = total / max(minimum, 1e-8);
				irradiance += gapLight * (1.0 - seenShare);
				openShare = lerp(exitLight.a / fallbackTotal * opening, openShare, seenShare);
			}
		}
	}
	return irradiance;
}

// The near probes' weight at a camera-relative point: 1 within their full extent around the camera, falling to 0 over their fade
// (by the distance from the camera, as GetFieldWeight), 0 where they are not used this frame.
float GetNearWeight(float3 position)
{
#ifdef ST_GI_FIELD_NEAR_PROBES
	float3 margin = u_GIField.NearFade.xyz - abs(position);
	return u_GIField.NearSize.w * saturate(min(margin.x, min(margin.y, margin.z)) / max(u_GIField.NearFade.w, 1e-4));
#else
	return 0.0;
#endif
}

// The field's irradiance over pi at a camera-relative surface point for a shading normal (luminance, times
// ST_GI_RADIANCE_SCALE), .a the field's weight there (0 outside it, while pending or where no voxel level holds the point). Of
// each grid (the near probes where they reach, cascade 0's field beyond, both over the near probes' fade: GetNearWeight) the
// eight probes around the point moved the grid's normal bias along its geometric normal (cascade 0's ST_GI_GATHER_NORMAL_BIAS
// spacings, the near probes' RenderData::c_GINearGatherNormalBiasVoxels voxels, a little more), each weighted trilinearly, by its
// validity, by whether it lies in front of the surface's plane and by whether the voxels between it and the point let it see the
// point (GetFieldTransmittance, toward the moved point moved the grid's view bias more toward the viewer and out of any solid it
// then lies in when pushOut, PushOutOfSolid: neither a surface's own voxels nor a perpendicular
// one's beside it hide it; skipped where the point lies before every ray of the probe around it hit anything), then normalized.
// The guard is the geometry itself: Chebyshev's bound on the probes' 64 depth directions blurred a contact's surfaces over 25
// degrees and hid probes that see the point plainly (a floor point under the Cornell box's sphere, beside its tall box), and the
// light there went black. Where the live probes in front of the point see less of it than ST_GI_GATHER_MIN_VISIBLE of the weight
// they would give it (a junction, a wall between), the light fades with what they see rather than giving the few that see it
// full weight; dead probes take no part (a probe inside an object over a contact says nothing about the floor beside it); a
// point no probe sees takes no field light (dark, never the sky), but where a gap its voxels close hides it from them, the
// light of the gap's opening toward the viewer (below). Every weight is continuous, so the light has no bands at cell
// borders; where the probes cannot resolve a contact the voxels' edges still show (under the Cornell box's sphere a row of small
// hard-edged dark notches, with lighter streaks beside them). openShare receives the cosine-weighted share of the sky it sees. viewDirection points
// toward the viewer (the normal where there is none). pushOut moves the visibility point out of solids: drawn surfaces only.
// Re-injection reads the field at voxels, some of them inside walls (the floor's face runs on under a wall), and moved out of the
// solid such a point would take the light on the wall's far side into a sealed room.
float4 SampleIrradianceField(SamplerState repeat, float3 position, float3 geometricNormal, float3 shadingNormal, float3 viewDirection,
	bool pushOut, out float openShare)
{
	openShare = 1.0;
	float fieldWeight = GetFieldWeight(position);
	// A point no voxel level holds is outside what the probes' marches saw: today's light, as outside the field. The field's
	// reach stays where level 2 holds every point one scroll slab short (GlobalIllumination::ComputeLayout), so only a camera that
	// moved on by more than a step before the slab was voxelized meets this.
	uint level = FindFieldLevel(position, position);
	if (fieldWeight <= 0.0 || level >= 3u)
		return float4(0.0, 0.0, 0.0, 0.0);
	// The near probes where they reach, cascade 0's field beyond, both across the near probes' fade: the finer probes resolve
	// what the field blurs or leaks (they differ by up to a third on floors by walls), so the fade moves the light over to
	// theirs gradually as the camera comes near.
	// (Re-injection and the probes view, which read cascade 0's field alone, compile none of the near probes' code.)
#ifdef ST_GI_FIELD_NEAR_PROBES
	float nearWeight = GetNearWeight(position);
	float3 irradiance = float3(0.0, 0.0, 0.0);
	if (nearWeight < 1.0)
		irradiance = SampleProbeGrid(false, level, repeat, position, geometricNormal, shadingNormal, viewDirection, pushOut, openShare);
	if (nearWeight > 0.0)
	{
		float nearOpenShare;
		float3 nearIrradiance = SampleProbeGrid(true, level, repeat, position, geometricNormal, shadingNormal, viewDirection, pushOut,
			nearOpenShare);
		irradiance = lerp(irradiance, nearIrradiance, nearWeight);
		openShare = lerp(openShare, nearOpenShare, nearWeight);
	}
#else
	float3 irradiance = SampleProbeGrid(false, level, repeat, position, geometricNormal, shadingNormal, viewDirection, pushOut, openShare);
#endif
	return float4(irradiance, fieldWeight);
}

#endif
