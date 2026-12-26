#ifndef STRATA_PLANAR_SURFACES_SLANG
#define STRATA_PLANAR_SURFACES_SLANG

// The planes a frame shows on its surfaces (PlanarReflectionComponent, SceneRendererPlanarSurfaces.cpp): which surfaces take a
// plane's reflection and how much of it, and where a ray that leaves such a surface meets the plane's picture. Layouts mirror
// RenderData::PlanarSurfaceBuffer (SceneRenderData.h); keep them in sync.
//
// Who owns a pixel: the plane's weight (GetPlaneWeight) is the share of the pixel's specular indirect light that is the plane's.
// 1: the plane alone, nothing else traces or shades a reflection there. Below 1 the rest is what the pixel had without a plane, with
// one exception: what the plane leaves only because the surface is rough goes to the probes and the sky, whose light is as blurred. A
// screen-space trace, whose reflections are sharper than the plane's there, gets what GetPlaneClaim leaves.

#include "Include/Scene.slang"

#define ST_MAX_PLANAR_SURFACES 4u

struct PlanarSurfaceData
{
	float4x4 ViewProjection;        // A position relative to this view's camera to the clip space of the mirrored picture
	float4x4 InverseViewProjection; // And back
	float4 Plane;  // xyz: the unit normal, w: the camera's signed distance (PlanarReflectionOrder::Plane)
	// A camera-relative point (w 1) times a row: where it lies between two opposite edges of the rectangle, -1 to 1
	float4 RowX;
	float4 RowZ;
	float4 Limits; // x: BlendDistance, y: Thickness, z: MaxRoughness, w: Distortion (PlanarReflectionComponent)
	float4 Size;   // xy: the picture's texels, zw: 1 / size
	float4 Shown;  // x: how much of the reflection shows (PlanarReflection::Fade), y: 1 when the picture has motion vectors,
	               // z: the levels of its blurred copy (0: none)
	// Of a picture with motion vectors: a position on the plane's surface (relative to this frame's camera) or behind it to the
	// clip space of the previous frame's view, by where the plane was then, and that frame's camera seen from the plane as it is.
	float4x4 PreviousViewProjection;
	float4 PreviousCamera;
};

struct PlanarSurfaceBuffer
{
	uint4 PlaneCounts; // x: the planes, the most important last
	PlanarSurfaceData Planes[ST_MAX_PLANAR_SURFACES];
};

// A surface tilted from the plane by up to 15 degrees takes the whole reflection, one tilted by 20 none: past a floor's bevel the
// plane's picture is no longer what the surface would show.
static const float c_FullTiltCosine = 0.9659258;
static const float c_NoTiltCosine = 0.9396926;
static const float c_ThicknessFadeStart = 0.75; // Of Thickness: the reflection fades beyond it
static const float c_RoughnessFade = 0.3;       // Of MaxRoughness: the reflection fades over this last share of it
static const float c_EdgeTolerance = 0.001;     // Meters: a mirror drawn exactly over the rectangle keeps its last pixels
// Normals are stored in half floats: smaller tilts are their rounding, which would shake a perfect mirror's reflection.
static const float c_TiltResolution = 0.001;

// How far inside the rectangle's nearest edge a camera-relative position lies (meters; negative outside).
float GetEdgeDistance(PlanarSurfaceData plane, float3 position)
{
	float along = dot(plane.RowX, float4(position, 1.0));
	float across = dot(plane.RowZ, float4(position, 1.0));
	return min((1.0 - abs(along)) / length(plane.RowX.xyz), (1.0 - abs(across)) / length(plane.RowZ.xyz));
}

// How much of a surface's place and tilt is the plane's, whatever its roughness.
float GetPlaneCover(PlanarSurfaceData plane, float3 position, float3 geometricNormal)
{
	float edge = GetEdgeDistance(plane, position);
	float blend = plane.Limits.x;
	float inside = blend > 0.0 ? smoothstep(0.0, 1.0, edge / blend) : (edge >= -c_EdgeTolerance ? 1.0 : 0.0);
	float height = abs(dot(plane.Plane, float4(position, 1.0))) / plane.Limits.y;
	float close = clamp((1.0 - height) / (1.0 - c_ThicknessFadeStart), 0.0, 1.0);
	float facing = smoothstep(c_NoTiltCosine, c_FullTiltCosine, dot(geometricNormal, plane.Plane.xyz));
	return inside * close * facing * plane.Shown.x;
}

// The share of the surface's specular indirect light that is the plane's: 1 well inside the rectangle on a smooth surface that lies in
// it, falling to 0 toward its edges (BlendDistance), its Thickness, a tilt of the surface (its triangles' normal, not its normal map's) and
// MaxRoughness, times what of the plane shows.
float GetPlaneWeight(PlanarSurfaceData plane, float3 position, float3 geometricNormal, float roughness)
{
	float polish = clamp((plane.Limits.z - roughness) / max(c_RoughnessFade * plane.Limits.z, 1.0e-4), 0.0, 1.0);
	return polish > 0.0 ? GetPlaneCover(plane, position, geometricNormal) * polish : 0.0;
}

// The share of the surface's specular indirect light no screen-space trace gets: the plane's, and what it leaves to the probes since the
// surface is rough. Past MaxRoughness it falls to 0 over as much again.
float GetPlaneClaim(PlanarSurfaceData plane, float3 position, float3 geometricNormal, float roughness)
{
	float polish = clamp(1.0 + (plane.Limits.z - roughness) / max(c_RoughnessFade * plane.Limits.z, 1.0e-4), 0.0, 1.0);
	return polish > 0.0 ? GetPlaneCover(plane, position, geometricNormal) * polish : 0.0;
}

// The share of the surface's specular indirect light the planes leave: what a reflection as blurred as the surface gets.
float GetPlanesLeave(PlanarSurfaceBuffer planes, float3 position, float3 geometricNormal, float roughness)
{
	float left = 1.0;
	uint count = min(planes.PlaneCounts.x, ST_MAX_PLANAR_SURFACES);
	for (uint index = 0u; index < count; index++)
		left *= 1.0 - GetPlaneWeight(planes.Planes[index], position, geometricNormal, roughness);
	return left;
}

float3 WithoutRounding(float3 tilt)
{
	float amount = length(tilt);
	return amount > c_TiltResolution ? tilt * ((amount - c_TiltResolution) / amount) : float3(0.0);
}

// The normal the surface reflects the plane's picture about: the plane's, bent as the surface's normals say by Distortion.
float3 GetMirrorNormal(PlanarSurfaceData plane, float3 geometricNormal, float3 shadingNormal)
{
	float3 tilt = WithoutRounding(geometricNormal - plane.Plane.xyz) + WithoutRounding(shadingNormal - geometricNormal);
	return normalize(plane.Plane.xyz + tilt * plane.Limits.w);
}

// The view reflected about the normal, kept above the plane: below it nothing was drawn.
float3 GetMirrorDirection(PlanarSurfaceData plane, float3 viewDirection, float3 normal)
{
	static const float c_LowestRise = 0.01;
	float3 direction = reflect(viewDirection, normal);
	float rise = dot(direction, plane.Plane.xyz);
	return rise < c_LowestRise ? normalize(direction + plane.Plane.xyz * (c_LowestRise - rise)) : direction;
}

// Where the mirror shows a camera-relative position: as far behind it.
float3 GetBehindMirror(PlanarSurfaceData plane, float3 position)
{
	return position - plane.Plane.xyz * (2.0 * dot(plane.Plane, float4(position, 1.0)));
}

// Where the plane's picture shows a camera-relative position, also beyond its edges, and kept on its texels.
float2 GetPictureUV(PlanarSurfaceData plane, float3 position)
{
	float4 clip = mul(plane.ViewProjection, float4(position, 1.0));
	return NDCToUV(clip.xy / max(clip.w, 1.0e-6));
}

float2 GetMirrorUV(PlanarSurfaceData plane, float3 position)
{
	return clamp(GetPictureUV(plane, position), 0.5 * plane.Size.zw, 1.0 - 0.5 * plane.Size.zw);
}

// The camera-relative position of what the plane's picture shows at a UV by its depth there (above 0).
float3 GetMirroredPosition(PlanarSurfaceData plane, float2 uv, float depth)
{
	float4 position = mul(plane.InverseViewProjection, float4(UVToNDC(uv), depth, 1.0));
	return position.xyz / position.w;
}

#endif
