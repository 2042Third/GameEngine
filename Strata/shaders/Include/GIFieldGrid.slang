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
		// Where the probe's light and distances were measured: moved off a surface it sat on (ProbeValidity.comp).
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

// SampleIrradiance's never-black floor: the light of the eight probes about `viewerPoint` (a point in the open between the
// surface and the camera) as they would light the point at `position`, each by its trilinear weight there, its facing from the
// point, its validity and what it sees of viewerPoint (GetFieldTransmittance: a probe beyond a wall gives nothing), normalized
// by the weights' sum but by no less than ST_GI_GATHER_FLOOR_WEIGHT (irradiance over pi). Their ambient cubes, not their
// harmonics: a floor needs no more, and the cubes are three reads a probe where the harmonics are nine more. Where it fades:
// as the weights fall, continuously (normalized by the sum alone, the last live probe's light stood whole until its weight
// reached zero, and the floor stepped five times between two rows of pixels under the yard's car). False, and nothing marched,
// where `light` (the gather's irradiance) is at least ST_GI_GATHER_NEVER_BLACK of every probe's in every channel: the floor, a
// weighted mean of no more than the probes' light, cannot raise it there, so skipping it changes nothing. The sky share is not
// floored: only the gi view's sky mode reads it, and comparing it too marched the floor in every pixel indoors (no sky seen).
bool ST_GI_GRID(GatherFloor)(SamplerState repeat, float3 viewerPoint, float3 position, float3 geometricNormal, float3 shadingNormal, float3 light,
	out float3 floorLight)
{
	floorLight = float3(0.0, 0.0, 0.0);
	float spacing = ST_GI_GRID_SPACING;
	int3 grid = ST_GI_GRID_SIZE;
	float3 coordinate = (viewerPoint - ST_GI_GRID_ORIGIN) / spacing - 0.5;
	int3 base = int3(floor(coordinate));
	float3 fraction = coordinate - float3(base);
	float weights[8];
	float3 positions[8];
	float3 lights[8];
	float3 brightest = float3(0.0, 0.0, 0.0);
	[loop]
	for (uint corner = 0u; corner < 8u; corner++)
	{
		weights[corner] = 0.0;
		positions[corner] = float3(0.0, 0.0, 0.0);
		lights[corner] = float3(0.0, 0.0, 0.0);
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
		weights[corner] = weight;
		positions[corner] = probePosition;
		lights[corner] = ST_GI_GRID(ReadStoredAmbientCube)(ST_GI_GRID(GetTexelProbe)(probe), shadingNormal).rgb;
		brightest = max(brightest, lights[corner]);
	}
	if (all(light >= ST_GI_GATHER_NEVER_BLACK * brightest))
		return false;
	float3 sum = float3(0.0, 0.0, 0.0);
	float total = 0.0;
	[loop]
	for (uint corner = 0u; corner < 8u; corner++)
	{
		if (weights[corner] <= 0.0)
			continue;
		float weight = weights[corner] * GetFieldTransmittance(repeat, positions[corner], viewerPoint);
		sum += weight * lights[corner];
		total += weight;
	}
	floorLight = sum / max(total, ST_GI_GATHER_FLOOR_WEIGHT);
	return true;
}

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
// object over a contact says nothing about the floor beside it); a point no probe sees takes no field light of its own (never
// the sky), but where a gap its voxels close hides it from them, the light of the gap's opening toward the viewer, and every
// drawn point at least the never-black floor of the probes toward the viewer (both below). Every
// weight is continuous, so the light has no bands at cell borders; where the probes cannot resolve a contact the voxels' edges
// still show (under the Cornell box's sphere a row of small hard-edged dark notches, with lighter streaks beside them).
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
	// ST_GI_GATHER_EXIT_STEPS: what the probes give, and the floor below.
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
				float seenShare = total / max(minimum, 1e-8);
				irradiance += gapLight * (1.0 - seenShare);
				openShare = lerp(exitLight.a / fallbackTotal * opening, openShare, seenShare);
			}
		}
	}
	// Never black: a drawn point takes at least ST_GI_GATHER_NEVER_BLACK of the light of the probes about the point
	// ST_GI_GATHER_FLOOR_REACH meters from it toward the viewer (no further than the camera), as far as they see that point
	// (GatherFloor). The camera sees the surface, so that way is open, and a probe beyond a wall there gives nothing (sealed rooms
	// stay dark). 0.9.0 left points black where the gap's way out had dead probes too or the search found none (the ground deep
	// under the yard's car, the floor at the Cornell sphere's contact), and darker than bounces leave them deep in a gap: under
	// the yard's car the triangle tracer has 0.093 and 0.053 of the open ground's light 0.2-0.5 and 0.5-1 m in, where the gap's
	// light (the opening's view factor) gave 0.067 and 0.015 from 6 m. A floor of the whole light, not of the share the probes
	// do not see, which switches where the guard's depth test flips (a floor under that share alone stepped the ground under the
	// car five times between two rows of pixels); its own weights do not depend on what the probes see of the surface, so it is
	// continuous. Where the probes toward the viewer are dead too (more than about two meters into a gap) it fades out. The share
	// is a guess, not a measure: about the tracer's 0.5-1 m under the car (0.08 read 1.4 times it there). The reach is in meters,
	// not spacings: four spacings reached 4 m at Low and darkened its creases against the light farther from them.
	if (pushOut && u_GIField.VoxelDimensions.w > 0.0)
	{
		float toward = min(ST_GI_GATHER_FLOOR_REACH, length(position));
		float3 floorLight;
		if (ST_GI_GRID(GatherFloor)(repeat, biased + viewDirection * toward, position, geometricNormal, shadingNormal, irradiance, floorLight))
			irradiance = max(irradiance, floorLight * ST_GI_GATHER_NEVER_BLACK);
	}
	return float4(irradiance, fieldWeight);
}
