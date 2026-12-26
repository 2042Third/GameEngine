#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/TracedReflections.slang"

// The lobe of a surface's reflection from its neighbors' rays (Effects/TracedReflections.comp), without a history: sixteen
// neighbors, each weighed by how much light the center's lobe takes from where that neighbor's ray ended (the direction from the
// center to that very place, not the neighbor's own) over how densely such rays were drawn, and the center's own ray.
//
// Which neighbors: a center whose rays are the mirror's takes sixteen directions of its lobe and looks for the pixels whose rays
// went there: the ray to a place behind its mirror image, which a curved surface draws nearer. One whose rays are the lobe's own takes
// 4x4 of the chessboard's pixels, which hold all sixteen parts of the lobe once: every other one where the lobe is wide enough, whose
// two interleaved lattices the resolve's kernel levels exactly.
//
// Writes rgb the reflected light and a how many pixels wide the lobe is there (0: the pixel reflects nothing here, below 0: no ray
// serves it), for Effects/ReflectionResolveTraced.comp and ReflectionSpread.comp.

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
// The rays are averaged with what is far brighter than its surroundings held back (c / (1 + luminance / knee), undone afterwards):
// a lamp a thousand times as bright as white that one ray of sixteen meets would stand as a blot. It loses some of a lamp's light where the
// lobe is wide, evenly, instead. The knee lies this many times over what most rays bring (their harmonic mean) and not below a floor: the
// lobe's own rays, which chance on small things, need a lower one than the mirror's, which meet them pixel by pixel. What several rays
// met is no chance: the average taken with that knee, which grows evenly with how many rays a bright thing holds, then lifts it, so that
// a whole bright wall or window loses little.
static const float c_KneeOverSurroundings = 16.0;
static const float c_KneeOverAverage = 18.0;
static const float c_LowestLobeKnee = 0.25;
static const float c_LowestMirrorKnee = 4.0;
// The averages are taken with these knees side by side (each eight times the one before), and read between them.
static const float4 c_Knees = float4(0.25, 2.0, 16.0, 128.0);
static const float c_NormalRounding = 0.002; // Stored normals are half floats: smaller turns are no curvature

float3 GetViewPosition(int2 pixel, float depth)
{
	float4 position = mul(u_Frame.InverseProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	return position.xyz / position.w;
}

float3 GetViewPosition(int2 pixel)
{
	return GetViewPosition(pixel, max(u_Depth.Load(int3(pixel, 0)).r, 1.0e-7));
}

// How far behind the surface a mirror ray's end appears (1 / meters): as far as it is on a flat surface, nearer on one that bulges toward
// the viewer. The distances of the rays around serve too, so that a single one that met something else does not lead the center astray.
float GetInverseImageDistance(int2 pixel, int2 size, float3 position, float3 geometricNormal, float viewDistance, float reached)
{
	static const int2 c_Around[4] = { int2(2, 0), int2(-2, 0), int2(0, 2), int2(0, -2) };
	float3 positions[4];
	float3 normals[4];
	float inverse = 1.0 / reached;
	float weights = 1.0;
	for (uint index = 0u; index < 4u; index++)
	{
		int2 other = clamp(pixel + c_Around[index], int2(0), size - 1);
		positions[index] = GetViewPosition(other);
		normals[index] = OctahedralDecode(u_Surface.Load(int3(other, 0)).xy);
		float distance = u_Traced.Load(int3(other, 0)).a;
		if (distance <= 0.0)
			continue;
		float weight = exp(-c_PlaneSharpness * abs(dot(positions[index] - position, geometricNormal)) / viewDistance);
		inverse += weight / distance;
		weights += weight;
	}
	float curvature = 0.0;
	for (uint axis = 0u; axis < 4u; axis += 2u)
	{
		float3 along = positions[axis] - positions[axis + 1u];
		float3 turn = normals[axis] - normals[axis + 1u];
		float bend = dot(turn, along) / max(dot(along, along), 1.0e-12);
		float rounding = c_NormalRounding / max(length(along), 1.0e-6);
		curvature = max(curvature, bend - rounding);
	}
	return inverse / weights + 2.0 * curvature;
}

// Sums of light held back at each of c_Knees.
struct HeldLight
{
	float4 Red;
	float4 Green;
	float4 Blue;
};

void AddLight(inout HeldLight held, float3 light, float weight)
{
	float4 share = weight / (1.0 + GetReflectedLuminance(light) / c_Knees);
	held.Red += light.r * share;
	held.Green += light.g * share;
	held.Blue += light.b * share;
}

// The average at a knee, what was held back given back.
float3 GetLight(HeldLight held, float weights, float knee)
{
	float4 shares = saturate(1.0 - abs(clamp(log2(knee / c_Knees.x) / 3.0, 0.0, 3.0) - float4(0.0, 1.0, 2.0, 3.0)));
	float4 luminances = 0.2126 * held.Red + 0.7152 * held.Green + 0.0722 * held.Blue;
	shares /= max(weights - luminances / c_Knees, weights / 32.0);
	return float3(dot(held.Red, shares), dot(held.Green, shares), dot(held.Blue, shares));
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
	float3 position = GetViewPosition(pixel);
	bool orthographic = u_Frame.CameraForward.w > 0.5;
	float3 view = orthographic ? float3(0.0, 0.0, 1.0) : -normalize(position);
	float3 normal = OctahedralDecode(surface.xy);
	float3 geometricNormal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);
	float alpha = roughness * roughness;
	bool lobeRays = HasLobeRays(roughness);
	float viewDistance = max(-position.z, 1.0e-4);
	uint pattern = GetReflectionStratum(pixel); // Which of sixteen patterns of taps the pixel takes: the resolve averages them
	int2 cell = int2(0);
	float reach = 0.0;
	int step = 1; // Of the cells
	if (lobeRays) // The rays start one pixel to the side where this one sent none
	{
		cell = ToRayCell(SendsLobeRay(pixel) ? pixel : pixel + int2(pixel.x > 0 ? -1 : 1, 0));
		float inverse = 0.0;
		float count = 0.0;
		for (uint near = 0u; near < 4u; near++)
		{
			float distance = u_Traced.Load(int3(clamp(FromRayCell(cell + int2(int(near & 1u), int(near >> 1)) * 2 - 1), int2(0), size - 1), 0)).a;
			inverse += distance > 0.0 ? 1.0 / distance : 0.0;
			count += distance > 0.0 ? 1.0 : 0.0;
		}
		float distance = count / max(inverse, 1.0e-6);
		float width = alpha * distance * abs(u_Frame.Projection[1][1]) * u_Frame.ViewportSize.y * 0.5 / (orthographic ? 1.0 : viewDistance + distance);
		step = width < 5.0 + 0.5 * float(pattern) ? 1 : 2;
		cell += (int2(int(pattern & 1u), int((pattern >> 1) & 1u)) - 2) * step;
	}
	else
		reach = 1.0 / GetInverseImageDistance(pixel, size, position, geometricNormal, viewDistance, center.a);

	// The center's own ray always serves it: around it on a strongly curved surface no other may.
	HeldLight held;
	held.Red = held.Green = held.Blue = float4(0.0);
	float weights = center.a > 0.0 ? 1.0 : 0.0;
	AddLight(held, center.rgb, weights);
	float inverseLuminance = weights / (GetReflectedLuminance(center.rgb) + 0.001);
	float inverseDistance = center.a > 0.0 ? 1.0 / center.a : 0.0;
	for (uint tap = 0u; tap < c_Taps; tap++)
	{
		int2 other;
		float wanted = 1.0; // How much of the lobe's peak the direction asked for has
		if (lobeRays)
			other = FromRayCell(cell + int2(int(tap & 3u), int(tap >> 2)) * step);
		else
		{
			float3 halfVector = GetReflectionHalfVector(GetReflectionPlace(tap, pattern), normal, view, alpha);
			float3 direction = reflect(-view, halfVector);
			float above = dot(direction, normal);
			if (above <= 0.0)
				continue;
			float3 behind = position + (direction - 2.0 * above * normal) * reach;
			float4 clip = mul(u_Frame.Projection, float4(behind, 1.0));
			if (clip.w <= 0.0)
				continue;
			other = int2(floor(NDCToUV(clip.xy / clip.w) * u_Frame.ViewportSize.xy));
			wanted = GetLobeShare(saturate(dot(normal, halfVector)), alpha);
		}
		if (any(other < 0) || any(other >= size) || all(other == pixel))
			continue;
		float4 traced = u_Traced.Load(int3(other, 0));
		if (traced.a <= 0.0)
			continue;
		float density;
		float3 ray = UnpackReflectionRay(u_Rays.Load(int3(other, 0)), density);
		float3 fromCenter = GetViewPosition(other) - position;
		float3 toEnd = normalize(fromCenter + ray * traced.a);
		if (dot(toEnd, normal) <= 0.0)
			continue;
		float share = GetLobeShare(saturate(dot(normal, normalize(view + toEnd))), alpha);
		float weight = lobeRays ? min(share / density, c_MostWeight) : min(share / wanted, 1.0);
		weight *= exp(-c_PlaneSharpness * abs(dot(fromCenter, geometricNormal)) / viewDistance);
		AddLight(held, traced.rgb, weight);
		weights += weight;
		inverseLuminance += weight / (GetReflectedLuminance(traced.rgb) + 0.001);
		inverseDistance += weight / traced.a;
	}
	if (weights <= 1.0e-4)
	{
		o_Gathered[pixel] = float4(0.0, 0.0, 0.0, -1.0);
		return;
	}
	// How many pixels wide the surface's lobe is where its rays end, seen through the surface.
	float pixelSize = 2.0 / (abs(u_Frame.Projection[1][1]) * u_Frame.ViewportSize.y);
	float distance = weights / inverseDistance;
	float width = alpha * distance / (orthographic ? pixelSize : (viewDistance + distance) * pixelSize);
	// Mirror rays closer together than the lobe is wide miss nothing small: nothing is held back there.
	float dense = lobeRays ? 1.0 : clamp(64.0 / (width * width), 1.0, 64.0);
	float knee = max(c_KneeOverSurroundings * weights / inverseLuminance, lobeRays ? c_LowestLobeKnee : c_LowestMirrorKnee) * dense;
	float3 light = GetLight(held, weights, knee);
	light = GetLight(held, weights, max(knee, c_KneeOverAverage * GetReflectedLuminance(light)));
	o_Gathered[pixel] = float4(SanitizeHDR(light), clamp(width, 1.0e-3, 1.0e3));
}
