#include "Include/Common.slang"

#include "Include/Scene.slang"

// Ground-truth ambient occlusion (horizon-based, cosine-weighted visibility per screen-space slice) from the
// prepass depth and normals. Each pixel integrates a few slices turned by a fixed 4x4 pattern (never by the frame: nothing
// needs a history), which AODenoise.comp resolves. A thin occluder's raised horizon relaxes back toward the samples behind
// it, so poles and plates do not draw dark halos on the walls behind them. With ST_AO_HALF (registered as
// Effects/GTAOHalf.comp) it writes a half-precision target. With ST_AO_DEPTH_MIPS (Effects/GTAODepthMips.comp and
// GTAODepthMipsHalf.comp, from Medium on) the same samples read the depth from Effects/AODepthMips.comp's levels, coarser
// the farther they lie from the pixel; Low keeps the full depth. The levels by distance are XeGTAO's idea (MIT,
// GameTechDev/XeGTAO a5b1686c).

Texture2D<float4> u_Depth : register(t8);
Texture2D<float4> u_Normals : register(t9);
#ifdef ST_AO_DEPTH_MIPS
Texture2D<float4> u_DepthLevels : register(t10); // Level n: 2^n x 2^n pixels a texel
#endif
#ifdef ST_AO_HALF
[vk::image_format("r16f")] RWTexture2D<float4> o_AmbientOcclusion : register(u0);
#else
[vk::image_format("r32f")] RWTexture2D<float4> o_AmbientOcclusion : register(u0);
#endif

struct AOParameters
{
	float Radius;            // Meters
	float Intensity;         // Exponent applied to the visibility
	uint SliceCount;
	uint StepsPerSide;
	float MinRadiusPixels;   // The radius on screen at least...
	float MaxRadiusPixels;   // ...and at most this many pixels
	float ThinOccluderDecay; // How far a horizon relaxes toward a lower sample per step
	float DepthTexelFraction; // With ST_AO_DEPTH_MIPS: a sample's texel is at most this fraction of its distance from the pixel...
	uint LastDepthLevel;      // ...on this level at the coarsest
	float AveragedLevels;     // 1: a coarser level's texel stands for all it covers; 0: for the first pixel it covers (AODepthMips.comp)
#ifndef ST_AO_DEPTH_MIPS
	// The largest visibility a pixel may write. A few slices find more than 1 for some turns of the pattern and less for others where a
	// surface is seen at a slant, so a pixel held to 1 (every view's own) makes the denoised mean of open surfaces too dark; mirrored
	// views, which make do with the fewest slices, hold the mean to 1 instead (Effects/AODenoise.comp).
	float MostVisibility;
#endif
};
[[vk::push_constant]] ConstantBuffer<AOParameters> u_AO;

// The 4x4 ordered-dither order (as IsLODFadeDrawn's): every 4x4 block of pixels holds each of the 16 values once.
static const uint c_PatternOrder[16] = { 0u, 8u, 2u, 10u, 12u, 4u, 14u, 6u, 3u, 11u, 1u, 9u, 15u, 7u, 13u, 5u };

float3 ViewPositionFromDepth(float2 uv, float depth)
{
	float4 view = mul(u_Frame.InverseProjection, float4(UVToNDC(uv), depth, 1.0));
	return view.xyz / view.w;
}

// The pixel's part of UpdateHorizon, the same for all of its samples (st_Main sets it).
static float3 s_Position; // In view space
static float3 s_View;     // Toward the viewer
static float s_WeightScale;
static float s_WeightOffset;
static uint2 s_Size; // The viewport's, in pixels
// The inverse projection without its zeros: view position = float3(pixels * xy + zw, depth * x + y) / (depth * z + w)
static float4 s_PixelToView;
static float4 s_DepthToView;

// A side's horizon after the sample at `samplePixel`, read from the depth's level `level` (0 without ST_AO_DEPTH_MIPS). Every
// quality's samples come through here: a view spends most of its ambient occlusion in these lines.
float UpdateHorizon(float horizonCos, float lowHorizonCos, int2 samplePixel, int level)
{
	if (any((uint2(samplePixel) >= s_Size))) // Also what lies below 0
		return horizonCos;
	int2 texel = samplePixel >> level;
#ifdef ST_AO_DEPTH_MIPS
	float sampleDepth = u_DepthLevels.Load(int3(texel, level)).r;
#else
	float sampleDepth = u_Depth.Load(int3(texel, 0)).r;
#endif
	if (sampleDepth <= 0.0)
		return horizonCos;
	// Positions are rebuilt where the texel's depth belongs, at its center or its first pixel's: from another point they would leave
	// the surface and occlude flat ground.
	float2 texelCenter = float2(texel << level) + lerp(0.5, 0.5 * float(1 << level), u_AO.AveragedLevels); // In pixels
	float3 delta = float3(texelCenter * s_PixelToView.xy + s_PixelToView.zw, sampleDepth * s_DepthToView.x + s_DepthToView.y)
		/ (sampleDepth * s_DepthToView.z + s_DepthToView.w) - s_Position;
	float squaredDistance = max(dot(delta, delta), 1e-10);
	float inverseDistance = rsqrt(squaredDistance);
	// Occluders fade out toward the radius so distant geometry does not darken.
	float weight = clamp(s_WeightOffset - squaredDistance * inverseDistance * s_WeightScale, 0.0, 1.0);
	float sampleCos = lerp(lowHorizonCos, dot(delta, s_View) * inverseDistance, weight);
	// A sample above the horizon raises it; one below relaxes it toward itself (a thin occluder is seen by few samples, after
	// which they fall back; a thick one's stay high and keep its occlusion).
	return sampleCos > horizonCos ? sampleCos : max(lerp(horizonCos, sampleCos, u_AO.ThinOccluderDecay), lowHorizonCos);
}

void st_Main()
{
	int2 pixel = int2(st_GlobalInvocationID.xy);
	int2 size = int2(u_Frame.ViewportSize.xy);
	if (pixel.x >= size.x || pixel.y >= size.y)
		return;

	float depth = u_Depth.Load(int3(pixel, 0)).r;
	if (depth <= 0.0) // Background (reversed-Z far plane)
	{
		o_AmbientOcclusion[pixel] = float4(1.0);
		return;
	}

	float2 uv = (float2(pixel) + 0.5) * u_Frame.ViewportSize.zw;
	float3 position = ViewPositionFromDepth(uv, depth);
	// Toward the viewer: along the view axis for orthographic projections, toward the eye for perspective ones.
	float3 view = u_Frame.CameraForward.w > 0.5 ? float3(0.0, 0.0, 1.0) : normalize(-position);
	float3 normal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);

	// World radius projected to pixels (orthographic projections have a constant scale).
	float pixelsPerUnit = u_Frame.Projection[1][1] * 0.5 * u_Frame.ViewportSize.y;
	if (u_Frame.CameraForward.w < 0.5)
		pixelsPerUnit /= max(-position.z, 1e-4);
	// The radius on screen within its fractions of the view's height (cost and look independent of the resolution: distant
	// creases keep a line, near surfaces do not reach across the screen); the world radius follows it.
	float radiusPixels = clamp(u_AO.Radius * pixelsPerUnit, u_AO.MinRadiusPixels, u_AO.MaxRadiusPixels);
	float radius = radiusPixels / pixelsPerUnit;

	// The slices' rotation and the steps' offset from the 4x4 pattern (two orders of it, so they do not follow each other).
	uint2 cell = uint2(pixel) & 3u;
	float noise = (float(c_PatternOrder[cell.y * 4u + cell.x]) + 0.5) / 16.0;
	float jitter = (float(c_PatternOrder[cell.x * 4u + cell.y]) + 0.5) / 16.0;
	float falloffStart = radius * 0.6;
	// Samples closer than this many pixels would read the pixel itself.
	float minStep = 1.3 / radiusPixels;
	s_Position = position;
	s_View = view;
	s_WeightScale = 1.0 / max(radius - falloffStart, 1e-4);
	s_WeightOffset = radius * s_WeightScale;
	s_Size = uint2(size);
	float4x4 toView = u_Frame.InverseProjection;
	s_PixelToView = float4(2.0 * u_Frame.ViewportSize.z * toView[0][0], -2.0 * u_Frame.ViewportSize.w * toView[1][1],
		toView[0][3] - toView[0][0], toView[1][3] + toView[1][1]);
	s_DepthToView = float4(toView[2][2], toView[2][3], toView[3][2], toView[3][3]);
	float stepScale = 1.0 / float(u_AO.StepsPerSide);
	float visibility = 0.0;
	for (uint slice = 0u; slice < u_AO.SliceCount; slice++)
	{
		float phi = (float(slice) + noise) * PI / float(u_AO.SliceCount);
		float3 direction = float3(cos(phi), sin(phi), 0.0); // View space; screen space y points down
		float2 screenOffset = float2(direction.x, -direction.y) * radiusPixels;

		// Normal projected into the slice plane, and its angle to the view vector.
		float3 orthoDirection = direction - dot(direction, view) * view;
		float3 axis = normalize(cross(direction, view));
		float3 projectedNormal = normal - axis * dot(normal, axis);
		float projectedLength = length(projectedNormal);
		if (projectedLength < 1e-4)
		{
			visibility += 1.0;
			continue;
		}
		float signNormal = sign(dot(orthoDirection, projectedNormal));
		float cosNormal = clamp(dot(projectedNormal, view) / projectedLength, 0.0, 1.0);
		float sinNormal = signNormal * sqrt(1.0 - cosNormal * cosNormal);

		// Horizons start at the edge of the hemisphere around the normal (nothing occludes), a right angle from it, and never fall
		// below it.
		float2 lowHorizonCos = float2(-sinNormal, sinNormal);
		float2 horizonCos = lowHorizonCos;
		for (uint step = 0u; step < u_AO.StepsPerSide; step++)
		{
			// Both sides' samples of a step lie equally far from the pixel, on one level; denser near the pixel, and snapped to pixels.
			float t = (float(step) + jitter) * stepScale;
			float fraction = t * t + minStep; // Of the radius
			int2 offset = int2(round(screenOffset * fraction));
#ifdef ST_AO_DEPTH_MIPS
			// floor(log2()) of the distance in texels: the float's exponent.
			int level = clamp(int(asuint(radiusPixels * fraction * u_AO.DepthTexelFraction) >> 23u) - 127, 0, int(u_AO.LastDepthLevel));
#else
			static const int level = 0;
#endif
			horizonCos.x = UpdateHorizon(horizonCos.x, lowHorizonCos.x, pixel + offset, level);
			horizonCos.y = UpdateHorizon(horizonCos.y, lowHorizonCos.y, pixel - offset, level);
		}

		// The cosine-weighted visibility between the two horizons, at the angles h to the view vector on either side of it with the
		// normal at the angle n: the sum of (cos n - cos(2 h - n) + 2 h sin n) / 4 over both (GTAO), written with the horizons' own
		// sines and cosines and the normal's, which are known, in the place of three sines and cosines and an arc cosine.
		float2 angle = acos(horizonCos);
		float2 sine = sqrt(max(1.0 - horizonCos * horizonCos, 0.0));
		float2 turned = angle - sine * horizonCos;
		visibility += projectedLength * 0.5 * (dot(sine, sine) * cosNormal + (turned.x - turned.y) * sinNormal);
	}

#ifdef ST_AO_DEPTH_MIPS
	float ao = clamp(visibility / float(u_AO.SliceCount), 0.0, 1.0);
#else
	float ao = clamp(visibility / float(u_AO.SliceCount), 0.0, u_AO.MostVisibility);
#endif
	o_AmbientOcclusion[pixel] = float4(pow(ao, u_AO.Intensity));
}

// --- Entry point ---
[numthreads(8, 8, 1)]
void main(uint3 globalID : SV_DispatchThreadID, uint3 localID : SV_GroupThreadID, uint3 groupID : SV_GroupID, uint localIndex : SV_GroupIndex)
{
	st_GlobalInvocationID = globalID;
	st_LocalInvocationID = localID;
	st_WorkGroupID = groupID;
	st_LocalInvocationIndex = localIndex;
	st_Main();
}
