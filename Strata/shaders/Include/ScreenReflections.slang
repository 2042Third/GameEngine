#ifndef ST_SCREEN_REFLECTIONS_SLANG
#define ST_SCREEN_REFLECTIONS_SLANG

// What the screen-space reflection trace (Effects/ScreenSpaceReflectionsSpatial.comp, in both of its forms) is made of:
// a reflected ray as a straight line in screen space, the depth's view distance, how thick a surface is taken to be, and the
// confidence of a hit. The includer declares u_Depth (the prepass's depth), u_Normals (its geometric view-space normals,
// octahedral), u_Surface (its surface target) and Include/Scene.slang's frame constants and samplers first.

#include "Include/PlanarSurfaces.slang"
#include "Include/ScreenReflectionDepth.slang"

static const float c_FarDistance = 10000.0; // How far rays away from the camera reach before the screen's edges cut them
// A hit whose ray would have gone on beyond the screen's edge fades over the last this fraction of the screen's smaller side
// the ray has left to its exit: what it would have met there is unknown.
static const float c_EdgeFade = 0.1;
// The sine a ray rises by over its surface at least, about half a degree (TracedReflections.slang's c_LowestReflection).
static const float c_LowestScreenRise = 0.01;

// The planes the frame shows, in frames that show some (ReflectionParams.x above 1).
StructuredBuffer<PlanarSurfaceBuffer> u_PlanarSurfaces : register(t28);

// Whether planes claim all of a pixel's reflection (GetPlaneClaim): Effects/PlanarSurfacesMerge.comp then shows none of a trace's.
bool IsClaimedByPlane(int2 pixel)
{
	float depth = u_Depth.Load(int3(pixel, 0)).r;
	if (depth <= 0.0)
		return false;
	float4 relative = mul(u_Frame.InverseViewProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	float3 position = relative.xyz / relative.w;
	float3 geometricNormal = mul((float3x3)(u_Frame.InverseView), OctahedralDecode(u_Normals.Load(int3(pixel, 0)).xy));
	float roughness = GetMaterialRoughness(u_Surface.Load(int3(pixel, 0)));
	uint count = min(u_PlanarSurfaces[0].PlaneCounts.x, ST_MAX_PLANAR_SURFACES);
	for (uint index = 0u; index < count; index++)
	{
		if (GetPlaneClaim(u_PlanarSurfaces[0].Planes[index], position, geometricNormal, roughness) >= 1.0)
			return true;
	}
	return false;
}

// Whether planes claim every pixel this one's trace reaches: the pixel and, where the result is spread or sampled between pixels, the
// corners of that reach. Nothing found here would show.
bool IsOwnedByPlane(int2 pixel, int2 size, int reach)
{
	if (!IsClaimedByPlane(pixel))
		return false;
	for (uint corner = 0u; corner < 4u; corner++)
	{
		int2 offset = int2((corner & 1u) != 0u ? reach : -reach, (corner & 2u) != 0u ? reach : -reach);
		if (!IsClaimedByPlane(clamp(pixel + offset, int2(0), size - 1)))
			return false;
	}
	return true;
}

// A reflected ray in screen space: UV and depth at its start and their change to its end (the screen's edge, the far plane
// or the near plane, whichever it meets first; the depth changes linearly along it), its length in pixels, its view-space
// direction, and whether its end is where it leaves the screen (not the far plane, not the near plane).
struct ScreenRay
{
	float3 Start;
	float3 Delta;
	float Pixels;
	float3 Direction;
	float3 Ground; // The geometric normal of the surface it starts on
	bool LeavesScreen;
};

// Whether the surface a pixel shows where the frame's offset put it goes on to the pixel's middle, judged by the neighbors on that side: they lie
// on its plane. Along the foot of a wall the offset may show the ground in a pixel whose middle is the wall's: the ground's plane goes on behind
// the wall there.
bool ContinuesToMiddle(int2 pixel, float3 position, float3 geometricNormal, bool orthographic)
{
	int2 size = int2(u_Frame.ViewportSize.xy);
	int2 toward = int2(sign(float2(1.0, -1.0) * u_Frame.JitterParams.xy));
	for (int axis = 0; axis < 2; axis++)
	{
		int2 beside = clamp(pixel + (axis == 0 ? int2(toward.x, 0) : int2(0, toward.y)), int2(0), size - 1);
		float depth = u_Depth.Load(int3(beside, 0)).r;
		if (depth <= 0.0)
			return false;
		float4 viewPoint = mul(u_Frame.InverseProjection, float4(UVToNDC((float2(beside) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
		float3 shown = viewPoint.xyz / viewPoint.w;
		float3 sight = orthographic ? float3(0.0, 0.0, -1.0) : normalize(shown);
		float facing = dot(geometricNormal, sight);
		if (facing > -1.0e-3)
			return false;
		// How far along its line of sight the plane is from what the neighbor shows, against how much the plane's distance changes in a pixel.
		float apart = dot(geometricNormal, position - shown) / facing;
		float change = abs(shown.z + sight.z * apart - position.z);
		if (abs(apart) > 0.5 * change + 0.001 * abs(position.z))
			return false;
	}
	return true;
}

// The ray reflected at a pixel (its depth, above 0) about a view-space normal: false when it goes into the geometric surface
// (a normal map turned it so), reaches nowhere, or spans less than a pixel.
bool BeginScreenRay(int2 pixel, float depth, float3 normal, out ScreenRay ray)
{
	ray.Start = float3(0.0);
	ray.Delta = float3(0.0);
	ray.Pixels = 0.0;
	ray.LeavesScreen = false;
	float2 uv = (float2(pixel) + 0.5) * u_Frame.ViewportSize.zw;
	float4 viewPoint = mul(u_Frame.InverseProjection, float4(UVToNDC(uv), depth, 1.0));
	float3 position = viewPoint.xyz / viewPoint.w;
	bool orthographic = u_Frame.CameraForward.w > 0.5;
	float3 geometricNormal = OctahedralDecode(TexelFetch(u_Normals, pixel, 0).rg);
#ifdef ST_NO_OFFSET
	float3 incident = orthographic ? float3(0.0, 0.0, -1.0) : normalize(position);
#else
	// The ray starts where the middle of the pixel shows the surface, not where the frame's offset (temporal anti-aliasing's) puts it: the same place
	// in every frame. A ray that wanders over its pixel meets a thing in some frames and passes it in others.
	float4 middlePoint = mul(u_Frame.InverseProjection, float4(UVToNDC(uv) + u_Frame.JitterParams.xy, depth, 1.0));
	float3 middle = middlePoint.xyz / middlePoint.w;
	float3 incident = orthographic ? float3(0.0, 0.0, -1.0) : normalize(middle);
	float facing = dot(geometricNormal, incident);
	bool offset = any(u_Frame.JitterParams.xy != float2(0.0));
	if (offset && facing < -1.0e-3 && ContinuesToMiddle(pixel, position, geometricNormal, orthographic))
		position = middle + incident * (dot(geometricNormal, position - middle) / facing);
	else
		incident = orthographic ? incident : normalize(position);
#endif
	float3 direction = reflect(incident, normal);
	// Bumps at flat angles reflect along the face (PBR.slang's GetReflectingNormal), give or take the targets' rounding: such a ray is lifted off its surface, as
	// traced and mirrored ones are (TracedReflections.slang, PlanarSurfaces.slang). One that points into the surface has nothing in front of it to reflect.
	ray.Ground = geometricNormal;
	float rise = dot(direction, geometricNormal);
	if (rise < -c_LowestScreenRise)
	{
		ray.Direction = direction;
		return false;
	}
	if (rise < c_LowestScreenRise)
		direction = normalize(direction + geometricNormal * (c_LowestScreenRise - rise));
	ray.Direction = direction;

	// The ray's far end: far away from the camera, or (toward it) just before the near plane.
	float rayLength = c_FarDistance;
	if (direction.z > 1e-6)
		rayLength = min(rayLength, 0.999 * (-u_Frame.CameraPosition.w - position.z) / direction.z);
	if (rayLength <= 0.0)
		return false;
	float4 startClip = mul(u_Frame.Projection, float4(position, 1.0));
	float4 endClip = mul(u_Frame.Projection, float4(position + direction * rayLength, 1.0));
	// In screen space (UV and depth) the ray is a straight line along which the depth changes linearly.
	float3 start = float3(NDCToUV(startClip.xy / startClip.w), startClip.z / startClip.w);
	float3 delta = float3(NDCToUV(endClip.xy / endClip.w), endClip.z / endClip.w) - start;
	// Cut where it leaves the screen or passes the far plane (depth 0), whichever comes first.
	float screenExtent = 1.0;
	for (int axis = 0; axis < 2; axis++)
	{
		if (delta[axis] > 0.0)
			screenExtent = min(screenExtent, (1.0 - start[axis]) / delta[axis]);
		else if (delta[axis] < 0.0)
			screenExtent = min(screenExtent, -start[axis] / delta[axis]);
	}
	float depthExtent = delta.z < 0.0 ? -start.z / delta.z : 1.0;
	float extent = min(screenExtent, depthExtent);
	ray.LeavesScreen = screenExtent < 1.0 && screenExtent <= depthExtent;
	delta *= max(extent, 0.0);
	ray.Start = start;
	ray.Delta = delta;
	ray.Pixels = length(delta.xy * u_Frame.ViewportSize.xy);
	return ray.Pixels >= 1.0;
}

#ifdef ST_SSR_LIGHT_SURFACES
// How many of the four texels a gather at `uv` reads show a light surface (the surface target's metallic factor
// c_SurfaceLightMarker): a hit whose color's fetches blend one sends no light. Where nothing is drawn the target holds 0.
float CountLightSurfaceTexels(float2 uv)
{
	return dot(step(u_Surface.GatherAlpha(u_LinearClampSampler, uv), float4(-0.5)), float4(1.0));
}
#endif

// Whether what a ray seems to have met at a pixel is the ground it runs over: a surface that lies as the one it starts on, and that it runs away from. A
// pixel holds one depth, so a ray along a floor is, by up to half a pixel's depth, behind the floor under it. The march goes on.
bool IsRayGround(ScreenRay ray, int2 hitPixel)
{
	float3 normal = OctahedralDecode(TexelFetch(u_Normals, hitPixel, 0).rg);
	return dot(normal, ray.Direction) >= 0.0 && dot(normal, ray.Ground) > 0.9;
}

// The 4x4 ordered-dither order (GTAO.comp's): every 4x4 block of pixels holds each of the 16 offsets once.
static const uint c_PatternOrder[16] = { 0u, 8u, 2u, 10u, 12u, 4u, 14u, 6u, 3u, 11u, 1u, 9u, 15u, 7u, 13u, 5u };

// How far a pixel's march is into its steps, as a part of one: neighbors sample between each other's steps, the same way in every frame, and
// Effects/ReflectionResolve.comp's kernel gives the sixteen the same weight.
float GetStepOffset(int2 pixel)
{
	uint2 phase = uint2(pixel) & 3u;
	return (float(c_PatternOrder[phase.y * 4u + phase.x]) + 0.5) / 16.0;
}

// How much a hit at `hitUV` (pixel `hitPixel`) of a ray is believed: the depth buffer holds front faces only, so a surface the
// ray meets from behind is not what it would see; and where the ray leaves the screen, a hit close to its exit fades (what
// the ray would have met beyond the edge is unknown), while one whose ray ends at the far or near plane, or that is close to
// an edge the ray does not cross, does not.
float GetHitConfidence(float2 hitUV, int2 hitPixel, ScreenRay ray)
{
	float facing = clamp(-4.0 * dot(OctahedralDecode(TexelFetch(u_Normals, hitPixel, 0).rg), ray.Direction), 0.0, 1.0);
	float edgeFade = 1.0;
	if (ray.LeavesScreen)
	{
		float remaining = length((ray.Start.xy + ray.Delta.xy - hitUV) * u_Frame.ViewportSize.xy); // Pixels to the exit
		edgeFade = clamp(remaining / (c_EdgeFade * min(u_Frame.ViewportSize.x, u_Frame.ViewportSize.y)), 0.0, 1.0);
	}
	return facing * edgeFade;
}

#endif
