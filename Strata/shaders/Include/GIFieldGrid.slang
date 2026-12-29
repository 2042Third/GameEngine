// One probe grid's gather, as the scene passes read global illumination (Docs/DeveloperGuide.md, "Global illumination").
// Include/GIField.slang includes this file once per grid it reads: cascade 0's field everywhere, and the near probes
// (GlobalIlluminationLayout::NearProbes) in the forward shaders' near twins alone (ST_GI_FIELD_NEAR_PROBES). No include guard:
// each inclusion makes one grid's functions. The including file defines, and undefines after:
// - ST_GI_GRID(name): this grid's name for a function (GatherProbesField, GatherProbesNear...);
// - ST_GI_GRID_ORIGIN (float3: its minimum corner, camera-relative), ST_GI_GRID_SPACING (float, m), ST_GI_GRID_SIZE (int3: probes
//   per axis), ST_GI_GRID_TEXEL (int3: its toroidal textures hold probe i at texel (i + texel) mod the grid);
// - ST_GI_GRID_CUBES, ST_GI_GRID_HARMONICS, ST_GI_GRID_VALIDITY, ST_GI_GRID_DEPTH: its textures (laid out as FieldReduce.comp
//   writes them);
// - ST_GI_GRID_NORMAL_BIAS(spacing), ST_GI_GRID_VIEW_BIAS(spacing): the gather's biases (m) for the grid's spacing.
// One source for both grids, with no branch on which grid it reads: the field's functions compile to what they were before the
// near probes, instruction for instruction (its history needs the same light, to the bit, in every compile of re-injection, and
// a pass that chose its grid at run time compiled differently from one pipeline to the next), and the near probes' gather is
// the field's.

// Where the grid's textures hold a probe of the grid (they are toroidal: a scroll keeps every probe's texels): probe + the texel
// offset less the grid where it passes it (both lie in [0, grid), so one subtraction does).
int3 ST_GI_GRID(GetTexelProbe)(int3 probe)
{
	int3 grid = ST_GI_GRID_SIZE;
	int3 stored = probe + ST_GI_GRID_TEXEL;
	return stored - select(stored >= grid, grid, int3(0, 0, 0));
}

// A probe's ambient cube read along a normal: n.x^2 E(+-X) + n.y^2 E(+-Y) + n.z^2 E(+-Z), the faces picked by the normal's signs
// (rgb irradiance over pi times ST_GI_RADIANCE_SCALE, a the sky share). `probe` is where the textures hold it (GetTexelProbe).
float4 ST_GI_GRID(ReadStoredAmbientCube)(int3 probe, float3 normal)
{
	int3 base = int3(probe.x * 3, probe.y * 2, probe.z);
	float3 squared = normal * normal;
	float4 x = ST_GI_GRID_CUBES.Load(int4(base + (normal.x >= 0.0 ? int3(0, 0, 0) : int3(1, 0, 0)), 0));
	float4 y = ST_GI_GRID_CUBES.Load(int4(base + (normal.y >= 0.0 ? int3(2, 0, 0) : int3(0, 1, 0)), 0));
	float4 z = ST_GI_GRID_CUBES.Load(int4(base + (normal.z >= 0.0 ? int3(1, 1, 0) : int3(2, 1, 0)), 0));
	return squared.x * x + squared.y * y + squared.z * z;
}

// A probe's irradiance for a shading normal (rgb irradiance over pi times ST_GI_RADIANCE_SCALE, a the sky share), never below
// zero. Scene passes read the probe's spherical harmonics (FieldReduce.comp's coefficients times the basis at the normal), which
// turn smoothly with the normal, and never less than its ambient cube. The harmonics' kernel over the cosine mu to the normal,
// 1/4 + mu/2 + 5/32 (3 mu^2 - 1), follows the clamped cosine but is negative from 104 to 145 degrees off the normal (-0.04 at
// 122): a probe that sees a strong light behind the surface's plane, as the probes in front of a wall see the sun's patch on that
// wall, would read dark to black there. The cube's weights are negative nowhere: along an axis its face holds the light of the
// wall's own hemisphere and nothing from behind it, and between the axes it blends the axes' hemispheres, which reads low under
// even light (a rim 7% low: there the harmonics win) and takes some light from behind the plane (a wall between the axes glows
// around a sun patch on it; never black). The re-injection (GI/VoxelInject.comp) and the probes view read only the field's
// cubes, at SRV 35 (they define ST_GI_FIELD_AMBIENT_CUBE): their weights are never negative, so the bounces' series rises to its
// limit and stays there (the harmonics' negative lobes made it cycle by a rounding step, and still frames differed).
// `probe` is where the textures hold it (GetTexelProbe).
float4 ST_GI_GRID(ReadProbeIrradiance)(int3 probe, float3 normal)
{
	float4 cube = ST_GI_GRID(ReadStoredAmbientCube)(probe, normal);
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
		sum += basis[coefficient] * ST_GI_GRID_HARMONICS.Load(int4(probe.x * 3 + int(coefficient % 3u), probe.y * 3 + int(coefficient / 3u), probe.z, 0));
	return max(sum, cube);
#endif
}

// Whether a point lies before every ray of a probe around its direction hit anything (FieldReduce.comp's depth moments): nearer
// than the nearest of the four texels of the probe's tile around the direction's octahedral point, each texel's mean distance
// less twice its spread (meters). There the guard has nothing to find. `probe` is where the textures hold it (GetTexelProbe).
bool ST_GI_GRID(LiesBeforeProbeHits)(int3 probe, float3 probePosition, float3 target)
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
	float2 a = UnpackHalf2x16(ST_GI_GRID_DEPTH.Load(int4(origin, probe.z, 0)));
	float2 b = UnpackHalf2x16(ST_GI_GRID_DEPTH.Load(int4(origin + int2(1, 0), probe.z, 0)));
	float2 c = UnpackHalf2x16(ST_GI_GRID_DEPTH.Load(int4(origin + int2(0, 1), probe.z, 0)));
	float2 d = UnpackHalf2x16(ST_GI_GRID_DEPTH.Load(int4(origin + int2(1, 1), probe.z, 0)));
	float4 nearest = float4(a.x, b.x, c.x, d.x) - 2.0 * sqrt(float4(a.y, b.y, c.y, d.y));
	return distance <= min(min(nearest.x, nearest.y), min(nearest.z, nearest.w));
}

// The eight probes of the grid around `biased` as the gather weighs them for a surface at `position` (SampleProbes, below): rgb
// their irradiance's weighted sum, a their sky shares'; total receives the weights' sum, reachable what they would give before
// their visibility.
float4 ST_GI_GRID(GatherProbes)(SamplerState repeat, float3 biased, float3 position, float3 geometricNormal, float3 shadingNormal, float3 seen,
	out float total, out float reachable)
{
	float spacing = ST_GI_GRID_SPACING;
	int3 grid = ST_GI_GRID_SIZE;
	float3 coordinate = (biased - ST_GI_GRID_ORIGIN) / spacing - 0.5;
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
		float4 validity4 = ST_GI_GRID_VALIDITY.Load(int4(probe, 0));
		float validity = validity4.r;
		// Where the probe is read, moved off a surface it sat on (ProbeValidity.comp). Rays may start nearer to its own place
		// (ProbeOriginRays.comp): the distances they measured are shortened to hold from here too (FieldReduce.comp).
		float3 probePosition = ST_GI_GRID_ORIGIN + (float3(probe) + 0.5) * spacing + DecodeProbeMove(validity4, spacing);
		float3 toProbe = probePosition - position;
		float facing = smoothstep(-0.05, 0.25, dot(toProbe * rsqrt(max(dot(toProbe, toProbe), 1e-8)), geometricNormal));
		float3 trilinear3 = select(offset != int3(0, 0, 0), fraction, 1.0 - fraction);
		float weight = trilinear3.x * trilinear3.y * trilinear3.z * facing * validity;
		reachable += weight;
		if (weight <= 0.0)
			continue;
		// The guard marches only where the probe's rays around the point hit something before it.
		int3 stored = ST_GI_GRID(GetTexelProbe)(probe);
		if (!ST_GI_GRID(LiesBeforeProbeHits)(stored, probePosition, seen))
			weight *= GetFieldTransmittance(repeat, probePosition, seen);
		if (weight <= 0.0)
			continue;
		sum += weight * ST_GI_GRID(ReadProbeIrradiance)(stored, shadingNormal);
		total += weight;
	}
	return sum;
}

#ifndef ST_GI_FIELD_AMBIENT_CUBE
// How surely a probe's rays reach a point (0-1): Chebyshev's bound on the depth moments of FieldReduce.comp, blended over the
// four texels of its tile around the point's direction, cubed so that what little it grants behind a surface vanishes. `probe` is
// where the textures hold it (GetTexelProbe).
float ST_GI_GRID(GetRayVisibility)(int3 probe, float3 probePosition, float3 target)
{
	float3 toTarget = target - probePosition;
	float distance = length(toTarget);
	if (distance <= 1e-5)
		return 1.0;
	float2 coordinate = (EncodeOctahedral(toTarget / distance) * 0.5 + 0.5) * float(ST_GI_FIELD_DEPTH_TEXELS - 2) + 0.5;
	int2 first = clamp(int2(floor(coordinate)), int2(0, 0), int2(ST_GI_FIELD_DEPTH_TEXELS - 2, ST_GI_FIELD_DEPTH_TEXELS - 2));
	float2 fraction = saturate(coordinate - float2(first));
	int2 origin = probe.xy * ST_GI_FIELD_DEPTH_TEXELS + first;
	float visibility = 0.0;
	[unroll]
	for (uint corner = 0u; corner < 4u; corner++)
	{
		int2 offset = int2(int(corner & 1u), int(corner >> 1));
		float2 moments = UnpackHalf2x16(ST_GI_GRID_DEPTH.Load(int4(origin + offset, probe.z, 0)));
		float beyond = max(distance - moments.x, 0.0);
		float variance = max(moments.y, 1e-4);
		float bound = variance / (variance + beyond * beyond);
		float2 weight = select(offset != int2(0, 0), fraction, 1.0 - fraction);
		visibility += weight.x * weight.y * bound * bound * bound;
	}
	return visibility;
}

// GatherProbes for a point the voxels hide from its probes, by what the probes' rays met (triangles, where they were traced): each
// probe weighs by its rays' reach to `seen` and by the voxels between it and `open`, a point toward the viewer in open space, so
// that no probe behind a wall the viewer does not see past takes part.
float4 ST_GI_GRID(GatherProbesByRays)(SamplerState repeat, float3 biased, float3 position, float3 geometricNormal, float3 shadingNormal, float3 seen,
	float3 open, out float total)
{
	float spacing = ST_GI_GRID_SPACING;
	int3 grid = ST_GI_GRID_SIZE;
	float3 coordinate = (biased - ST_GI_GRID_ORIGIN) / spacing - 0.5;
	int3 base = int3(floor(coordinate));
	float3 fraction = coordinate - float3(base);
	float4 sum = float4(0.0, 0.0, 0.0, 0.0);
	total = 0.0;
	[loop]
	for (uint corner = 0u; corner < 8u; corner++)
	{
		int3 offset = int3(int(corner & 1u), int((corner >> 1) & 1u), int((corner >> 2) & 1u));
		int3 probe = base + offset;
		if (any(probe < int3(0, 0, 0)) || any(probe >= grid))
			continue;
		float4 validity4 = ST_GI_GRID_VALIDITY.Load(int4(probe, 0));
		float3 probePosition = ST_GI_GRID_ORIGIN + (float3(probe) + 0.5) * spacing + DecodeProbeMove(validity4, spacing);
		float3 toProbe = probePosition - position;
		float facing = smoothstep(-0.05, 0.25, dot(toProbe * rsqrt(max(dot(toProbe, toProbe), 1e-8)), geometricNormal));
		float3 trilinear3 = select(offset != int3(0, 0, 0), fraction, 1.0 - fraction);
		float weight = trilinear3.x * trilinear3.y * trilinear3.z * facing * validity4.r;
		if (weight <= 0.0)
			continue;
		int3 stored = ST_GI_GRID(GetTexelProbe)(probe);
		weight *= ST_GI_GRID(GetRayVisibility)(stored, probePosition, seen);
		if (weight <= 1e-5)
			continue;
		weight *= GetFieldTransmittance(repeat, probePosition, open);
		sum += weight * ST_GI_GRID(ReadProbeIrradiance)(stored, shadingNormal);
		total += weight;
	}
	return sum;
}
#endif

// The grid's irradiance over pi at a camera-relative surface point for a shading normal (luminance, times ST_GI_RADIANCE_SCALE),
// .a the field's weight there (0 outside it, while pending or where no voxel level holds the point). The eight probes around the
// point moved ST_GI_GRID_NORMAL_BIAS along its geometric normal, each weighted trilinearly, by its validity, by whether it lies in
// front of the surface's plane and by whether the voxels between it and the point let it see the point (GetFieldTransmittance,
// toward the moved point moved ST_GI_GRID_VIEW_BIAS more toward the viewer and out of any solid it then lies in when pushOut,
// PushOutOfSolid: neither a surface's own voxels nor a perpendicular one's beside it hide it; skipped where the point lies before
// every ray of the probe around it hit anything), then normalized. The guard is the geometry itself: Chebyshev's bound on the
// probes' 64 depth directions blurred a contact's surfaces over 25 degrees and hid probes that see the point plainly (a floor
// point under the Cornell box's sphere, beside its tall box), and the light there went black. Where the live probes in front of
// the point see less of it than ST_GI_GATHER_MIN_VISIBLE of the weight they would give it (a junction, a wall between), the light
// fades with what they see rather than giving the few that see it full weight; dead probes take no part (a probe inside an
// object over a contact says nothing about the floor beside it); a point no probe sees takes no field light (never the sky),
// but where a gap its voxels close hides it from them, the light of the gap's opening toward the viewer (below); the forward
// join then raises every drawn point to the never-black floor (Include/GIField.slang, ApplyNeverBlack). Every weight is
// continuous, so the light has no bands at cell borders; where the probes cannot resolve a contact the voxels' edges still show
// (under the Cornell box's sphere a row of small hard-edged dark notches, with lighter streaks beside them, which the floor
// lifts).
// openShare receives the cosine-weighted share of the sky it sees. viewDirection points toward the viewer (the normal where there
// is none). pushOut moves the visibility point out of solids: drawn surfaces only. Re-injection reads the field at voxels, some
// of them inside walls (the floor's face runs on under a wall), and moved out of the solid such a point would take the light on
// the wall's far side into a sealed room.
float4 ST_GI_GRID(SampleIrradiance)(SamplerState repeat, float3 position, float3 geometricNormal, float3 shadingNormal, float3 viewDirection,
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
	float spacing = ST_GI_GRID_SPACING;
	float3 biased = position + geometricNormal * ST_GI_GRID_NORMAL_BIAS(spacing);
	float3 seen = biased + viewDirection * ST_GI_GRID_VIEW_BIAS(spacing);
	float3 drawn = seen;
	if (pushOut)
		seen = PushOutOfSolid(repeat, seen);
	float total;
	float reachable;
	float4 sum = ST_GI_GRID(GatherProbes)(repeat, biased, position, geometricNormal, shadingNormal, seen, total, reachable);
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
			float3 fallbackBiased = exitPoint + geometricNormal * ST_GI_GRID_NORMAL_BIAS(spacing);
			float3 fallbackSeen = PushOutOfSolid(repeat, exitPoint + viewDirection * ST_GI_GRID_VIEW_BIAS(spacing));
			float fallbackTotal;
			float fallbackReachable;
			float4 exitLight = ST_GI_GRID(GatherProbes)(repeat, fallbackBiased, position, geometricNormal, shadingNormal, fallbackSeen, fallbackTotal,
				fallbackReachable);
			if (fallbackTotal > 0.0)
			{
				float gap = ST_GI_GATHER_GAP_VOXELS * h;
				float opening = 1.0 - travelled * rsqrt(travelled * travelled + gap * gap);
				float3 gapLight = exitLight.rgb / max(fallbackTotal, ST_GI_GATHER_MIN_VISIBLE * fallbackReachable) * opening;
				float gapShare = exitLight.a / fallbackTotal * opening;
#ifndef ST_GI_FIELD_AMBIENT_CUBE
				// Traced probes measured their distances against the triangles, and those can tell what the voxels close from what is
				// closed: a floor just off a sphere that stands on it, which the voxels hide in whole steps (hard-edged teeth, dark on the
				// light floor the rays give), takes the light of the probes whose rays reach it, if that is more.
				if (u_GIField.FieldCenter.w > 0.0)
				{
					float raysTotal;
					float4 raysSum = ST_GI_GRID(GatherProbesByRays)(repeat, biased, position, geometricNormal, shadingNormal, drawn, fallbackSeen, raysTotal);
					float3 raysLight = raysSum.rgb / max(raysTotal, max(minimum, 1e-8));
					if (GetFieldLuminance(raysLight) > GetFieldLuminance(gapLight))
					{
						gapLight = raysLight;
						gapShare = raysSum.a / max(raysTotal, max(minimum, 1e-8));
					}
				}
#endif
				float seenShare = total / max(minimum, 1e-8);
				irradiance += gapLight * (1.0 - seenShare);
				openShare = lerp(gapShare, openShare, seenShare);
			}
		}
	}
	return float4(irradiance, fieldWeight);
}
