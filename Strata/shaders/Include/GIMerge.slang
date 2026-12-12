#ifndef STRATA_GI_MERGE_SLANG
#define STRATA_GI_MERGE_SLANG

// The cascades' merge (GI/CascadeMarch.comp, GI/FieldReduce.comp; Docs/DeveloperGuide.md, "Global illumination": The merge):
// the bilinear fix of Sannikov's radiance cascades in 3D, with one parent a ray and frame. A child's ray in direction d does not
// march its own interval straight and read its parents' light from where they stand (up to 1.3 parent spacings beside it: the
// back of a room read the room from its middle); it marches a bent ray from its own interval's start, the child's probe plus d
// times the start, to where one parent's ray in d begins, the parent's probe (as ProbeValidity.comp moved it) plus d times the
// parent's interval start (the child's interval end), and that parent's merged ray continues it. The path is continuous from
// the probe to the sky, every stretch of it marched once, so no transmittance between the probes and no lead-in are needed.
// The parent is chosen by the trilinear weights times the parents' validity, stratified over the history's turns (each texel's
// own offset into the weights' sum, advanced by a 1/ST_GI_HISTORY_TURNS step a turn): over a cycle of the history the field's
// running means visit the parents in proportion to their weights, the eight-parent merge's mean at an eighth of its marches.
// Each of the child's sub-rays continues with the one parent texel of its own direction (the layout's parents have SubRays times
// the child's directions per axis: GlobalIllumination::ComputeLayout): the mean of the texels covering the child's whole texel
// starts its rays up to 0.9 m apart at 8 m, parallax again.
// Needs u_Pass (GIProbes.slang) and the march (GIMarch.slang). The near cascades (ST_GI_NEAR_PASS) merge alike into the next near
// cascade, the last into the top cascade (GetParentCoordinate, GetParentSpacing, GetParentPosition).

#include "Include/GIMarch.slang"

// Each probe's eight parents' weights (ProbeWeights.comp: corners 0-3, 4-7), the parents' rays and their validity (their moves).
Texture3D<float4> u_WeightsA : register(t58);
Texture3D<float4> u_WeightsB : register(t59);
Texture3D<float4> u_ParentAtlas : register(t60);
Texture3D<float4> u_ParentValidity : register(t62);

uint HashMergeSeed(uint x)
{
	x ^= x >> 16;
	x *= 0x7feb352du;
	x ^= x >> 15;
	x *= 0x846ca68bu;
	x ^= x >> 16;
	return x;
}

// A ray's own offset into its parents' weights: the same every turn (the turn advances it: MergeBentRay), different per probe,
// texel, sub-ray and cascade, so neighbouring rays choose apart.
uint GetMergeSeed(uint3 probe, uint2 texel, uint sub)
{
	uint seed = HashMergeSeed(probe.x ^ (probe.y << 10) ^ (probe.z << 20));
	return HashMergeSeed(seed ^ (texel.x | (texel.y << 8) | (sub << 16) | (u_Pass.Grid.w << 24)));
}

// The sum of a probe's parents' weights (the orphan rule's measure, GetOrphanShare).
float GetParentWeight(uint3 probe)
{
	float4 weightsA = u_WeightsA.Load(int4(int3(probe), 0));
	float4 weightsB = u_WeightsB.Load(int4(int3(probe), 0));
	precise float total = ((weightsA.x + weightsA.y) + (weightsA.z + weightsA.w)) + ((weightsB.x + weightsB.y) + (weightsB.z + weightsB.w));
	return total;
}

// One bent ray: from `from` (the child's interval start) to where `parent`'s ray along `direction` starts (its probe as moved plus
// `direction` times `end`, its interval's start), continued by its ray at `parentTexel` of its tile.
float4 MarchBentRay(uint3 probe, int3 parent, uint2 parentTexel, float3 from, float3 direction, float end, uint minimumLevel)
{
	float parentSpacing = GetParentSpacing(u_Pass.Interval.x);
	float4 parentValidity = u_ParentValidity.Load(int4(parent, 0));
	float3 target = GetParentPosition(uint3(parent), parentSpacing) + DecodeProbeMove(parentValidity, parentSpacing) + direction * end;
	int2 atlasTexel = parent.xy * int(u_Pass.ParentGrid.w) + int2(parentTexel);
	float4 parentRay = u_ParentAtlas.Load(int4(atlasTexel, parent.z, 0));
	float3 delta = target - from;
	float distance = length(delta);
	if (distance <= 1e-5)
		return parentRay;
	bool left;
	float3 hit;
	float4 bent = MarchRayFrom(from, delta / distance, 0.0, distance, false, minimumLevel, 0.0, left, hit);
	return float4(bent.rgb + bent.a * parentRay.rgb, bent.a * parentRay.a);
}

// The merged ray of one direction (rgb the light, scaled luminance; a the transmittance to the sky): the bent ray from the child's
// interval start (`origin` the child's probe as moved, `start` its interval's start) to the chosen parent's ray start (`end` the
// child's interval end), continued by the parent's ray at `parentTexel` of its tile. One parent a ray and frame, chosen in
// proportion to the weights: the seed's offset plus this turn's stratum, so the history's turns sweep the weights' sum evenly and
// the field's history averages the eight parents. Zero where no parent weighs anything (the orphan rule decides what such a
// probe sees).
float4 MergeBentRay(uint3 probe, uint2 parentTexel, float3 origin, float3 direction, float start, float end, uint minimumLevel, uint seed)
{
	float4 weightsA = u_WeightsA.Load(int4(int3(probe), 0));
	float4 weightsB = u_WeightsB.Load(int4(int3(probe), 0));
	float weights[8] = { weightsA.x, weightsA.y, weightsA.z, weightsA.w, weightsB.x, weightsB.y, weightsB.z, weightsB.w };
	precise float total = 0.0;
	[unroll]
	for (uint corner = 0u; corner < 8u; corner++)
		total += weights[corner];
	if (total < 1e-4)
		return float4(0.0, 0.0, 0.0, 0.0);
	int3 base = int3(floor(GetParentCoordinate(probe, u_Pass.Interval.x)));
	float3 from = origin + direction * start;
	float offset = float(seed & 0xFFFFFFu) / 16777216.0;
	// The stratum of this turn: the seed's offset plus (turn + 0.5) / turns, wrapped, times the weights' sum.
	precise float u = frac(offset + (u_GI.Merge.y + 0.5) / float(ST_GI_HISTORY_TURNS)) * total;
	uint chosen = 8u;
	precise float sum = 0.0;
	[loop]
	for (uint corner = 0u; corner < 8u; corner++)
	{
		if (weights[corner] <= 0.0)
			continue;
		chosen = corner;
		sum += weights[corner];
		if (u < sum)
			break;
	}
	int3 parent = base + int3(int(chosen & 1u), int((chosen >> 1) & 1u), int((chosen >> 2) & 1u));
	return MarchBentRay(probe, parent, parentTexel, from, direction, end, minimumLevel);
}

// What a probe whose parents weigh too little sees along `direction` (GetOrphanShare): its own ray from its interval's start on
// until it leaves every level, then the sky, as the top cascade's rays do, the stretch from the probe to the start absorbing as the
// bent ray before it would (only solid voxels: GIMarch.slang's lead-in), so a small room's walls still close it.
float4 MarchOrphanRay(float3 origin, float3 direction, float start, uint minimumLevel)
{
	bool left;
	float3 hit;
	float4 ray = MarchRayFrom(origin, direction, start, -1.0, true, minimumLevel, start, left, hit);
	return left ? float4(ray.rgb + ray.a * GetSkyRadiance(direction), ray.a) : float4(ray.rgb, 0.0);
}

#endif
