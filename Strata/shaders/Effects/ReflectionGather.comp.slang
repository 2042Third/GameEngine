#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/TracedReflections.slang"

// The lobe of a surface's reflection from its neighbors' rays (Effects/TracedReflections.comp), without a history: sixteen
// neighbors, each weighed by how much light the center's lobe takes from where that neighbor's ray ended (the direction from the
// center to that very place, not the neighbor's own) over how densely such rays were drawn.
//
// Which neighbors: a center whose rays are the mirror's takes sixteen directions of its lobe and looks for the pixels whose rays
// went there: on a flat surface the ray to a place behind its mirror image. One whose rays are the lobe's own takes 4x4 of the
// chessboard's pixels at an odd step, which hold all sixteen parts of the lobe once.
//
// Writes rgb the reflected light times its confidence and a the confidence, for Effects/ReflectionResolve.comp.

Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Surface : register(t23); // xy: octahedral view-space normal (normal-mapped), z: roughness
Texture2D<float4> u_Traced : register(t25);  // rgb: the light, a: the distance it came from (0: none, below 0: the neighbors' serves)
Texture2D<float4> u_Normals : register(t26); // The triangles' view-space normals (octahedral)
Texture2D<uint> u_Rays : register(t27);      // PackReflectionRay
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Gathered : register(u0);
[[vk::push_constant]] ConstantBuffer<TracedReflectionParameters> u_Reflections;

static const uint c_Taps = 16u;
static const float c_PlaneSharpness = 50.0; // As ReflectionResolve.comp's
static const float c_MostWeight = 4.0;
static const float c_LeastClampedWeight = 0.05; // What a tap must weigh to count for the clamp of bright ones
static const float3 c_MostOverNext = float3(4.0, 8.0, 16.0); // One tap over the second brightest, two over the third, three over the fourth

float3 GetViewPosition(int2 pixel, float depth)
{
	float4 position = mul(u_Frame.InverseProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	return position.xyz / position.w;
}

float GetLuminance(float3 color)
{
	return dot(color, float3(0.2126, 0.7152, 0.0722));
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	int2 pixel = int2(dispatchID.xy);
	int2 size = int2(u_Frame.ViewportSize.xy);
	if (any(pixel >= size))
		return;
	float4 center = u_Traced.Load(int3(pixel, 0));
	if (center.a == 0.0)
	{
		o_Gathered[pixel] = float4(0.0);
		return;
	}
	float4 surface = u_Surface.Load(int3(pixel, 0));
	float roughness = max(surface.z, c_MinReflectionRoughness);
	float confidence = GetTracedShare(roughness, u_Reflections) * u_Reflections.Intensity;
	float3 position = GetViewPosition(pixel, u_Depth.Load(int3(pixel, 0)).r);
	float3 view = u_Frame.CameraForward.w > 0.5 ? float3(0.0, 0.0, 1.0) : -normalize(position);
	float3 normal = OctahedralDecode(surface.xy);
	float3 geometricNormal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);
	float alpha = roughness * roughness;
	bool lobeRays = HasLobeRays(roughness);
	float viewDistance = max(-position.z, 1.0e-4);
	int2 cell = int2(0);
	uint stratum = GetReflectionStratum(pixel); // Which of sixteen patterns of taps the pixel takes: the resolve averages them
	int step = 1;
	if (lobeRays)
	{
		// The rays start one pixel to the side where this one sent none.
		int2 start = SendsLobeRay(pixel) ? pixel : pixel + int2(pixel.x > 0 ? -1 : 1, 0);
		cell = ToRayCell(start);
		if (center.a < 0.0)
			center = max(u_Traced.Load(int3(start, 0)), 0.0);
		// How many pixels wide the surface's lobe is where its rays end, seen through the surface: a wide one takes its taps from farther
		// around, so that neighbors' patterns differ less.
		float pixelSize = 2.0 / (abs(u_Frame.Projection[1][1]) * u_Frame.ViewportSize.y);
		float width = alpha * center.a / ((viewDistance + center.a) * pixelSize);
		step = width < 8.0 ? 1 : 3;
	}

	float4 sum = float4(0.0);
	// The three brightest taps, brightest first: each its light and a its weight; and the luminances of the four brightest (below 0:
	// fewer counted).
	float4 bright[3] = { float4(0.0), float4(0.0), float4(0.0) };
	float4 luminances = float4(-1.0);
	for (uint tap = 0u; tap < c_Taps; tap++)
	{
		int2 other;
		if (lobeRays)
			other = FromRayCell(cell + (int2(int(tap & 3u), int(tap >> 2)) - 2 + int2(stratum & 1u, (stratum >> 1) & 1u)) * step);
		else
		{
			float2 random = float2((float(tap) + (float(stratum) + 0.5) / 16.0) / float(c_Taps),
				frac(ReflectionRadicalInverse(tap) + ReflectionRadicalInverse(stratum) / 16.0));
			float3 direction = reflect(-view, GetReflectionHalfVector(random, normal, view, alpha));
			float above = dot(direction, normal);
			if (above <= 0.0)
				continue;
			float3 behind = position + (direction - 2.0 * above * normal) * center.a;
			float4 clip = mul(u_Frame.Projection, float4(behind, 1.0));
			if (clip.w <= 0.0)
				continue;
			other = int2(floor(NDCToUV(clip.xy / clip.w) * u_Frame.ViewportSize.xy));
		}
		if (any(other < 0) || any(other >= size))
			continue;
		float4 traced = u_Traced.Load(int3(other, 0));
		if (traced.a <= 0.0)
			continue;
		float density;
		float3 ray = UnpackReflectionRay(u_Rays.Load(int3(other, 0)), density);
		float3 fromCenter = GetViewPosition(other, u_Depth.Load(int3(other, 0)).r) - position;
		float3 toEnd = normalize(fromCenter + ray * traced.a);
		if (dot(toEnd, normal) <= 0.0)
			continue;
		float weight = min(GetLobeShare(saturate(dot(normal, normalize(view + toEnd))), alpha) / density, c_MostWeight);
		weight *= exp(-c_PlaneSharpness * abs(dot(fromCenter, geometricNormal)) / viewDistance);
		sum += float4(traced.rgb, 1.0) * weight;
		float luminance = GetLuminance(traced.rgb);
		if (weight <= c_LeastClampedWeight)
			continue;
		uint rank = luminance > luminances.x ? 0u : luminance > luminances.y ? 1u : luminance > luminances.z ? 2u : 3u;
		luminances.w = max(rank < 3u ? luminances.z : luminance, luminances.w);
		if (rank <= 1u)
		{
			luminances.z = luminances.y;
			bright[2] = bright[1];
		}
		if (rank == 0u)
		{
			luminances.y = luminances.x;
			bright[1] = bright[0];
		}
		if (rank < 3u)
		{
			luminances[rank] = luminance;
			bright[rank] = float4(traced.rgb, weight);
		}
	}
	// A small bright thing that few of the rays met is at most so much brighter than what the next one met: it would show as flakes,
	// and as blots that come and go while the camera moves. What serves a pixel alone shows as it is.
	float most = luminances.w < 0.0 ? 65504.0 : c_MostOverNext.z * luminances.w;
	for (int place = 2; place >= 0; place--)
	{
		if (place < 2 && luminances[place + 1] >= 0.0)
			most = min(most, c_MostOverNext[place] * luminances[place + 1]);
		if (luminances[place] > most)
			sum.rgb -= bright[place].rgb * bright[place].a * (1.0 - most / luminances[place]);
	}
	bool gathered = sum.a > 1.0e-4;
	if (!gathered && center.a <= 0.0)
		confidence = 0.0; // No ray serves it: the probes and the sky do
	o_Gathered[pixel] = float4(SanitizeHDR(gathered ? sum.rgb / sum.a : center.rgb) * confidence, confidence);
}
