#include "Include/Common.slang"

#include "Include/GIMarch.slang"

// One cascade's rays (Docs/DeveloperGuide.md, "Global illumination"), cascades top down from the top to 1 (FieldReduce.comp marches
// cascade 0): a thread per atlas texel (probe.xy * a + direction texel, probe.z), from the probe as ProbeValidity.comp moved it off
// a surface it sat on. Every direction turns by the frame's rotation (RotateFrameDirection: the field's history, FieldReduce.comp,
// accumulates what the turned rays see; this cascade keeps no history of its own). The texel is the mean of s x s sub-rays
// spread over it (ProbeCascadeLayout::SubRays): one ray a texel catches a source smaller than the texel whole or not at all (the
// sun room's floor patch, half a texel of cascade 2 seen from the north wall, lit some probes three times over and left their
// neighbours dark). Each sub-ray of a cascade below the top is the merge's bent ray (Include/GIMerge.slang): from its interval's
// start to where one parent's ray of the sub-ray's own direction starts, continued by that ray. Where its parents weigh too
// little in all (all dead: a nook), the probe marches on itself to the clipmap's end and the sky (GIMarch.slang's
// GetOrphanShare). The top cascade marches its own interval until its rays leave every level and reads the sky. A dead probe
// writes zero. The near cascades (GlobalIlluminationLayout::NearProbes) march alike from their own grids in the
// CascadeMarchNear variant (ST_GI_NEAR_PASS), the last merging the top cascade's rays (GetParentCoordinate).
// Output: rgb the merged light (scaled luminance), a the merged transmittance to the sky.

#include "Include/GIMerge.slang"

Texture3D<float4> u_Validity : register(t57);
[vk::image_format("rgba16f")] RWTexture3D<float4> o_Atlas : register(u0);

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

	// From the probe as ProbeValidity.comp moved it off a surface it sat on.
	float3 origin = GetPassProbePosition(probe, u_Pass.Interval.x) + DecodeProbeMove(validity, u_Pass.Interval.x);
	float start = u_Pass.Interval.y;
	float end = u_Pass.Interval.z;
	bool top = end < 0.0;
	uint minimumLevel = u_Pass.MinimumLevel;

	uint subRays = max(u_Pass.SubRays, 1u);
	// The guard at the interval's start (GIMerge.slang's GetMergeGuard).
	float guard = GetMergeGuard(minimumLevel);
	// One parent a sub-ray and frame; every parent by its weight while the frame's history may hold fewer than
	// ST_GI_MERGE_SHORT_FRAMES frames (FieldReduce.comp's rule, frame-wide here: these cascades keep no history, and their one
	// choice reaches cascade 0's short history as noise: the frame after a sun's jump, a switched panel).
	uint parents = u_GI.HistoryLimits.x < ST_GI_MERGE_SHORT_FRAMES ? 8u : 1u;
	float4 own = float4(0.0, 0.0, 0.0, 0.0);
	float leftShare = 0.0;
	[loop]
	for (uint sub = 0u; sub < subRays * subRays; sub++)
	{
		// The sub-ray's direction: OctahedralDecode of its point in the texel (GetTileDirection's arithmetic at that point).
		uint2 offset = uint2(sub % subRays, sub / subRays);
		float2 position = (float2(texel) + (float2(offset) + 0.5) / float(subRays)) / float(a) * 2.0 - 1.0;
		float3 n = float3(position, 1.0 - abs(position.x) - abs(position.y));
		float fold = max(-n.z, 0.0);
		n.x += n.x >= 0.0 ? -fold : fold;
		n.y += n.y >= 0.0 ? -fold : fold;
		float3 direction = RotateFrameDirection(normalize(n));
		if (top)
		{
			bool left;
			float3 hit;
			float4 ray = MarchRayFrom(origin, direction, start + guard, end, true, minimumLevel, guard, left, hit);
			own += ray;
			if (left)
				leftShare += ray.a;
		}
		else
		{
			// The merge (Include/GIMerge.slang's MergeBentRays), each parent continuing with its texel of the sub-ray's own direction:
			// the parents' tiles have SubRays times this tile's texels a side.
			// The count as literals in a branch every thread takes alike: read from `parents` in one loop, it cost every frame the
			// eight parents' registers (7.2 against 4.8 ms at 3840 x 2160, High, the sun room).
			uint seed = GetMergeSeed(probe, texel, sub);
			if (parents == 1u)
				own += MergeBentRays(probe, texel * subRays + offset, origin, direction, start, end, minimumLevel, guard, seed, 1u);
			else
				own += MergeBentRays(probe, texel * subRays + offset, origin, direction, start, end, minimumLevel, guard, seed, 8u);
		}
	}
	own /= float(subRays * subRays);
	leftShare /= float(subRays * subRays);

	float4 merged;
	if (top)
	{
		// The top cascade's rays that left every level read the sky (the texel's direction).
		float4 sky = own.a > 0.0 ? float4(GetSkyRadiance(RotateFrameDirection(GetTileDirection(texel, a))), 1.0) * (leftShare / own.a) : float4(0.0, 0.0, 0.0, 0.0);
		merged = float4(own.rgb + own.a * sky.rgb, own.a * sky.a);
	}
	else
	{
		merged = own;
		float orphan = GetOrphanShare(GetParentWeight(probe));
		if (orphan > 0.0)
			merged = lerp(merged, MarchOrphanRay(origin, RotateFrameDirection(GetTileDirection(texel, a)), start, minimumLevel), orphan);
	}
	o_Atlas[globalID] = merged;
}
