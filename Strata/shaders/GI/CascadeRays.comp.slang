#include "Include/GIRays.slang"

// One cascade's rays against the scene's triangles (Docs/DeveloperGuide.md, "Global illumination": GI on rays), cascades top down: what
// GI/CascadeMarch.comp does through the voxels, from the same probes in the same turned directions into the same atlases, each
// continued by the next cascade's merged rays (Include/GIMerge.slang). Cascade 0 and the finest near cascade have an atlas too, which
// GI/FieldReduce.comp's ST_GI_TRACED variant adds up; its alpha says more: how far the rays went too (PackRayTexel).

Texture3D<float4> u_Validity : register(t91, space3);
[vk::image_format("rgba16f")] RWTexture3D<float4> o_Atlas : register(u0, space3);

[numthreads(8, 8, 1)]
void main(uint3 globalID : SV_DispatchThreadID)
{
	uint a = u_Pass.DirectionsPerAxis;
	if (any(globalID >= uint3(u_Pass.Grid.xy * a, u_Pass.Grid.z)))
		return;
	uint3 probe = uint3(globalID.xy / a, globalID.z);
	uint2 texel = globalID.xy % a;
	float4 validity = u_Validity.Load(int4(int3(probe), 0));
	if (validity.r <= 0.0)
	{
		o_Atlas[globalID] = float4(0.0, 0.0, 0.0, 0.0);
		return;
	}
	float3 origin = GetPassProbePosition(probe, u_Pass.Interval.x) + DecodeProbeMove(validity, u_Pass.Interval.x);
	float start = u_Pass.Interval.y;
	float end = u_Pass.Interval.z;
	bool top = end < 0.0;
	bool first = u_Pass.Grid.w == 0u;
	uint subRays = max(u_Pass.SubRays & 0xffu, 1u);
	// Halved: a chessboard's white fields, the texel beside this one the black ones.
	uint step = (u_Pass.SubRays & ST_GI_SUB_RAYS_HALVED) != 0u ? 2u : 1u;
	// Half the angle a ray stands for: 4 pi over the rays, as a cone.
	float spread = 3.545 / float(a * subRays);
	float4 own = float4(0.0, 0.0, 0.0, 0.0);
	float distance = 0.0;
	float met = 0.0; // The distances of the sub-rays, a passing one's the interval's end: what the probe sees over the texel, on average
	uint passed = 0u;
	float3 passing = float3(0.0, 0.0, 1.0); // The direction of a sub-ray that met nothing
	[loop]
	for (uint sub = 0u; sub < subRays * subRays; sub += step)
	{
		uint2 field = uint2(sub % subRays, sub / subRays);
		field.x += step == 2u ? (field.y + texel.x + texel.y) & 1u : 0u;
		// The sub-ray's direction: OctahedralDecode of its point in the texel (GetTileDirection's arithmetic at that point).
		float2 position = (float2(texel) + (float2(field) + 0.5) / float(subRays)) / float(a) * 2.0 - 1.0;
		float3 n = float3(position, 1.0 - abs(position.x) - abs(position.y));
		float fold = max(-n.z, 0.0);
		n.x += n.x >= 0.0 ? -fold : fold;
		n.y += n.y >= 0.0 ? -fold : fold;
		float3 direction = RotateFrameDirection(normalize(n));
		float4 ray = TraceGIRay(origin, direction, 0.0, start, end, spread, distance);
		// Something before the interval (a ray that passed went to its end): this probe cannot say what the interval holds there.
		if (distance < start)
			continue;
		own += ray;
		met += ray.a > 0.0 ? end : min(distance, end);
		passed++;
		passing = ray.a > 0.0 ? direction : passing;
	}
	if (passed == 0u)
	{
		o_Atlas[globalID] = float4(0.0, 0.0, 0.0, -1.0);
		return;
	}
	own /= float(passed);

	float4 rest = float4(0.0, 0.0, 0.0, 0.0);
	if (own.a > 0.0)
	{
		if (top)
			rest = float4(GetSkyRadiance(RotateFrameDirection(GetTileDirection(texel, a))), 1.0);
		else
		{
			float parentWeight;
			rest = MergeParents(probe, texel, a, parentWeight);
			float orphan = GetOrphanShare(parentWeight);
			if (orphan > 0.0)
			{
				// On along a sub-ray that passed: the texel's middle may lie behind a wall by now (a sealed 16 m hall took its
				// sunlit outside there).
				float orphanDistance;
				float4 ray = TraceGIRay(origin, passing, end, end, -1.0, spread, orphanDistance);
				rest = lerp(rest, float4(ray.rgb + ray.a * GetSkyRadiance(passing), ray.a), orphan);
			}
		}
	}
	float4 merged = float4(own.rgb + own.a * rest.rgb, own.a * rest.a);
	if (first)
		merged.a = PackRayTexel(met / float(passed), end, merged.a, own.a > 0.0);
	o_Atlas[globalID] = merged;
}
