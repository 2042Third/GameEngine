#ifndef STRATA_GI_MERGE_SLANG
#define STRATA_GI_MERGE_SLANG

// The cascades' merge (GI/CascadeMarch.comp, GI/FieldReduce.comp; Docs/DeveloperGuide.md, "Global illumination": The merge):
// the bilinear fix of Sannikov's radiance cascades in 3D. A child's ray in direction d does not march its own interval straight
// and read its parents' light from where they stand (up to 1.3 parent spacings beside it: the back of a room read the room from
// its middle); it marches a bent ray from its own interval's start, the child's probe plus d times the start, to where a
// parent's ray in d begins, the parent's probe (as ProbeValidity.comp moved it) plus d times the parent's interval start (the
// child's interval end), and that parent's merged ray continues it. The path is continuous from the probe to the sky, every
// stretch of it marched once, so no lead-in is needed; a start away from the probe has a guard instead (GetMergeGuard). Only
// cascade 0 weighs its parents by the transmittance between the probes (ProbeWeights.comp,
// ProbeCascadeLayout::ParentTransmittance), so the weights shift to the parents the probe sees instead of losing a hidden
// parent's share to its bent ray's wall (with it, against without: the white furnace's off-grid sphere 0.94 against 0.80 at its
// center, the strafe's largest block 3.05% against 10.3%, the Cornell grid 0.230 against 0.250 mean abs log2 error).
// The parents are chosen by the trilinear weights times the parents' validity (MergeBentRays: one, or all of them). Each of
// the child's sub-rays continues with the one parent texel of its own direction (the layout's parents have SubRays times the
// child's directions per axis: GlobalIllumination::ComputeLayout): the mean of the texels covering the child's whole texel starts
// its rays up to 0.9 m apart at 8 m, parallax again.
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

// The guard at the start of a bent ray and of the top cascade's interval: one march step of `level` that absorbs only solid voxels
// and gathers no light (MarchRayFrom's lead-in). A start inside a wall's soft shell (the partly occupied voxels in front of a face,
// a coarse level's voxel straddling a thin wall) otherwise read that shell's light, the wall's outer face, into a sealed room: the
// sealed room took up to 6% of the open room's light at High (Docs/DeveloperGuide.md, "Global illumination": The merge).
float GetMergeGuard(uint level)
{
	return ST_GI_STEP_VOXELS * u_GI.Levels[level].Origin.w;
}

// A ray's own offset into its parents' weights: the same every turn (the turn advances it: MergeBentRays), different per probe,
// texel, sub-ray and cascade, so neighbouring rays choose apart. The probe is keyed by its place in the world, its index in the
// toroidal storage (u_GI.FieldTexel, the near probes' u_GI.NearTexel, at this cascade's spacing: the grids snap to the top
// cascade's, so the shift is exact), not by its slot in the grid around the camera: keyed by the slot, a wall's light changed
// with the camera's place by up to 39% (a step of the field gave every probe another parent sequence).
uint GetMergeSeed(uint3 probe, uint2 texel, uint sub)
{
#ifdef ST_GI_NEAR_PASS
	uint3 toroidal = uint3(u_GI.NearTexel.xyz);
#else
	uint3 toroidal = uint3(u_GI.FieldTexel.xyz);
#endif
	uint3 key = (probe + (toroidal >> u_Pass.Grid.w)) % u_Pass.Grid.xyz;
	uint seed = HashMergeSeed(key.x ^ (key.y << 10) ^ (key.z << 20));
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

int3 GetMergeParent(uint3 probe, uint corner)
{
	int3 base = int3(floor(GetParentCoordinate(probe, u_Pass.Interval.x)));
	return base + int3(int(corner & 1u), int((corner >> 1) & 1u), int((corner >> 2) & 1u));
}

// The corner of the stratum `u` (in [0, total)) of the weights' running sum.
uint ChooseMergeParent(float weights[8], float u)
{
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
	return chosen;
}

// The merged ray of one direction (rgb the light, scaled luminance; a the transmittance to the sky): bent rays from the child's
// interval start (`origin` the child's probe as moved, plus `direction` times `start`) to the parents' ray starts (each parent's
// probe as moved plus `direction` times `end`, the child's interval end and the parent's start), their first `guard` meters
// absorbing only solid voxels (GetMergeGuard), each continued by its parent's ray at `parentTexel` of its tile. `parents`:
// - 1: one parent a ray and frame, chosen in proportion to the weights at the seed's offset plus this turn's stratum. The strata
//   follow the turns' radical inverse (0, 16, 8, 24, 4...: each run of turns spreads over the weights' sum), so the history's
//   running means visit the parents in proportion to their weights whatever the frame; turn by turn in order, a still view's
//   means swung with the cycle and pulsed every ST_GI_HISTORY_TURNS frames.
// - 2 to 7: as many strata as parents, evenly apart from the first, the mean of their rays.
// - 8: every live parent by its weight (while the frame's history is short, in cascade 0 also near a mover: FieldReduce.comp,
//   CascadeMarch.comp).
// Where no parent weighs anything (all hidden or dead), the child's own interval, straight and continued by nothing
// (GetOrphanShare's orphan rays, where the layout has them, take such a probe on to the sky). Every march goes through one call
// in one loop: a second march in another branch or after the first cost its pass 1.1 ms at 3840 x 2160 (the compiled pass holds
// both, and the slowest ray of a group waits for each).
float4 MergeBentRays(uint3 probe, uint2 parentTexel, float3 origin, float3 direction, float start, float end, uint minimumLevel, float guard,
	uint seed, uint parents)
{
	float4 weightsA = u_WeightsA.Load(int4(int3(probe), 0));
	float4 weightsB = u_WeightsB.Load(int4(int3(probe), 0));
	float weights[8] = { weightsA.x, weightsA.y, weightsA.z, weightsA.w, weightsB.x, weightsB.y, weightsB.z, weightsB.w };
	precise float total = ((weights[0] + weights[1]) + (weights[2] + weights[3])) + ((weights[4] + weights[5]) + (weights[6] + weights[7]));
	bool merged = total >= 1e-4;
	bool every = merged && parents >= 8u;
	uint marches = every ? 8u : (merged ? max(parents, 1u) : 1u);
	float offset = float(seed & 0xFFFFFFu) / 16777216.0;
	float stratum = float(reversebits(uint(u_GI.Merge.y)) >> (32u - firstbithigh(ST_GI_HISTORY_TURNS)));
	precise float u = frac(offset + (stratum + 0.5) / float(ST_GI_HISTORY_TURNS));
	float parentSpacing = GetParentSpacing(u_Pass.Interval.x);
	float3 from = origin + direction * start;
	precise float4 sum = float4(0.0, 0.0, 0.0, 0.0);
	[loop]
	for (uint march = 0u; march < marches; march++)
	{
		float share = 1.0;
		float3 target = origin + direction * end;
		float4 parentRay = float4(0.0, 0.0, 0.0, 1.0);
		if (merged)
		{
			precise float stratumU = frac(u + float(march) / float(marches));
			uint corner = every ? march : ChooseMergeParent(weights, stratumU * total);
			if (weights[corner] <= 0.0)
				continue;
			share = every ? weights[corner] / total : 1.0 / float(marches);
			int3 parent = GetMergeParent(probe, corner);
			float4 parentValidity = u_ParentValidity.Load(int4(parent, 0));
			target = GetParentPosition(uint3(parent), parentSpacing) + DecodeProbeMove(parentValidity, parentSpacing) + direction * end;
			int2 atlasTexel = parent.xy * int(u_Pass.ParentGrid.w) + int2(parentTexel);
			parentRay = u_ParentAtlas.Load(int4(atlasTexel, parent.z, 0));
		}
		float3 delta = target - from;
		precise float distance = sqrt((delta.x * delta.x + delta.y * delta.y) + delta.z * delta.z);
		float4 bent = float4(0.0, 0.0, 0.0, 1.0);
		if (distance > 1e-5)
		{
			bool left;
			float3 hit;
			bent = MarchRayFrom(from, delta / distance, guard, max(distance, guard), false, minimumLevel, guard, left, hit);
		}
		precise float4 continued = float4(bent.rgb + bent.a * parentRay.rgb, bent.a * parentRay.a);
		sum += share * continued;
	}
	return sum;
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
