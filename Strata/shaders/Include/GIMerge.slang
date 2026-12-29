#ifndef STRATA_GI_MERGE_SLANG
#define STRATA_GI_MERGE_SLANG

// The cascades' merge (GI/CascadeMarch.comp, GI/FieldReduce.comp; Docs/DeveloperGuide.md, "Global illumination": The merge): a
// child's ray marches its own interval from the probe (with the lead-in before it and the overlap past it: GIMarch.slang's
// MarchRay), and what it leaves unabsorbed continues into its eight parents' rays of the same direction in the next cascade,
// weighted by the probe's weights (ProbeWeights.comp: trilinear times the parent's validity times the transmittance from the probe
// to the parent). Every parent a ray, every frame: the field's history then averages one estimator, whatever its length.
// The bilinear fix's bent rays (one parent a ray and frame, each continuing from where its parent's ray starts) were tried in
// wave 10 (GI-2 to GI-4b) and left ten of the GI cases failing that this merge passes, the moving prop's shade, the Cornell
// box's far corners, the thin gap, the yard's car and the near probes among them; Docs/DeveloperGuide.md has the measures.
// Needs u_Pass (GIProbes.slang) and the march (GIMarch.slang). The near cascades (ST_GI_NEAR_PASS) merge alike into the next near
// cascade, the last into the top cascade (GetParentCoordinate).

#include "Include/GIMarch.slang"

// Each probe's eight parents' weights (ProbeWeights.comp: corners 0-3, 4-7) and the parents' rays.
Texture3D<float4> u_WeightsA : ST_GI_REGISTER(t, 58, 92);
Texture3D<float4> u_WeightsB : ST_GI_REGISTER(t, 59, 93);
Texture3D<float4> u_ParentAtlas : ST_GI_REGISTER(t, 60, 94);

// The next cascade's merged light along the texel `texel` of an `a`-directions tile: each parent's rays of the texel's directions
// (one texel, or the mean of the s x s texels a parent tile with s times the directions per axis holds), weighted by the probe's
// weights. `total` receives the weights' sum (GetOrphanShare's measure).
float4 MergeParents(uint3 probe, uint2 texel, uint a, out float total)
{
	float4 weightsA = u_WeightsA.Load(int4(int3(probe), 0));
	float4 weightsB = u_WeightsB.Load(int4(int3(probe), 0));
	int3 base = int3(floor(GetParentCoordinate(probe, u_Pass.Interval.x)));
	uint parentDirections = u_Pass.ParentGrid.w;
	uint children = max(parentDirections / a, 1u);
	precise float4 sum = float4(0.0, 0.0, 0.0, 0.0);
	precise float weightSum = 0.0;
	[loop]
	for (uint corner = 0u; corner < 8u; corner++)
	{
		float weight = corner < 4u ? weightsA[corner] : weightsB[corner - 4u];
		if (weight <= 0.0)
			continue;
		int3 parent = base + int3(int(corner & 1u), int((corner >> 1) & 1u), int((corner >> 2) & 1u));
		int2 first = parent.xy * int(parentDirections) + int2(texel * children);
		precise float4 rays = float4(0.0, 0.0, 0.0, 0.0);
#ifdef ST_GI_RAYS
		uint passed = 0u;
		for (uint child = 0u; child < children * children; child++)
		{
			float4 ray = u_ParentAtlas.Load(int4(first + int2(int(child % children), int(child / children)), parent.z, 0));
			if (ray.a < 0.0)
				continue;
			rays += ray;
			passed++;
		}
		weight *= float(passed) / float(children * children);
		if (passed == 0u)
			continue;
		sum += weight * rays / float(passed);
		weightSum += weight;
#else
		for (uint child = 0u; child < children * children; child++)
			rays += u_ParentAtlas.Load(int4(first + int2(int(child % children), int(child / children)), parent.z, 0));
		sum += weight * rays / float(children * children);
		weightSum += weight;
#endif
	}
	total = weightSum;
	precise float4 merged = weightSum < 1e-4 ? float4(0.0, 0.0, 0.0, 0.0) : sum / weightSum;
	return merged;
}

// What a probe's ray sees from `start` on where its parents cannot tell it (GetOrphanShare): its own march on until it leaves every
// level (no lead-in: its own interval took what lies before `start`), then the sky, as the top cascade's rays do; rgb the light
// (scaled luminance), a the transmittance to the sky.
float4 MarchOrphanRay(float3 origin, float3 direction, float start, uint minimumLevel)
{
	bool left;
	float3 hit;
	float4 ray = MarchRayFrom(origin, direction, start, -1.0, true, minimumLevel, 0.0, left, hit);
	return left ? float4(ray.rgb + ray.a * GetSkyRadiance(direction), ray.a) : float4(ray.rgb, 0.0);
}

// The alpha of a finest cascade's texel (GI/CascadeRays.comp to GI/FieldReduce.comp): how far its sub-rays went on average, a passing
// one to the interval's end, and the share of the sky behind those that passed. Where all of them met something, minus the distance.
// Else the share, and where some met something twice the eighths of the interval that are missing on top of it.
float PackRayTexel(float distance, float end, float skyShare, bool passed)
{
	if (!passed)
		return -max(distance, 1e-4);
	return saturate(skyShare) + 2.0 * floor(saturate(1.0 - distance / end) * 8.0 + 0.5);
}

// The distance and the share of the sky of a texel's alpha.
float2 UnpackRayTexel(float alpha, float end)
{
	if (alpha < 0.0)
		return float2(min(-alpha, end), 0.0);
	float eighths = floor(alpha * 0.5);
	return float2(end * (1.0 - eighths / 8.0), alpha - 2.0 * eighths);
}

#endif
