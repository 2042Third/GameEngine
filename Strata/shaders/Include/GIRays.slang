#ifndef STRATA_GI_RAYS_SLANG
#define STRATA_GI_RAYS_SLANG

// Global illumination's rays against the scene's triangles (GI/CascadeRays.comp; Docs/DeveloperGuide.md, "Global illumination": GI on
// rays), in the place of the march through the voxels (Include/GIMarch.slang): what a probe's ray meets, exactly, and the light the
// surface there sends back.

#define ST_GI_RAYS
#define ST_GI_FIELD_AMBIENT_CUBE
#include "Include/Common.slang"

#include "Include/RayHit.slang"
#include "Include/GIMerge.slang"
// The field the frame before left (its faces alone, not the history's), as GI/VoxelInject.comp reads it: its constants relative to that
// frame's camera, its validity copied before this frame's was written.
#include "Include/GIField.slang"

// The lamps a hit is lit by: the strongest there, each with a shadow ray (one without would light the room behind a wall).
#define ST_GI_RAY_LAMPS 3u
// How often a ray looks at an alpha-masked surface's texture before it takes it for solid.
#define ST_GI_RAY_CANDIDATES 4u
// How much the cone that reads the masks widens per meter: the finest levels would alias, and at coarse ones a leaf's alpha averages
// out to all or nothing.
#define ST_GI_RAY_MASK_SPREAD 0.02
// Rays go no farther (m): past the reach of the ray tracing scene (GetRayTracingSettings).
#define ST_GI_RAY_DISTANCE 10000.0

// How many of the eight probes around a hit are asked, at most, before the hit goes without the field's light.
#define ST_GI_RAY_FIELD_TRIES 3u

// Three numbers in [0, 1) from a ray's direction alone (PCG3D, Jarzynski and Olano, "Hash Functions for GPU Rendering"): the same
// for every probe, so neighbors agree and a scroll changes none, and another set in every turn of the rays.
float3 HashRayDirection(float3 direction)
{
	uint3 v = asuint(direction) * 1664525u + 1013904223u;
	v.x += v.y * v.z;
	v.y += v.z * v.x;
	v.z += v.x * v.y;
	v ^= v >> 16u;
	v.x += v.y * v.z;
	v.y += v.z * v.x;
	v.z += v.x * v.y;
	return float3(v >> 8u) / 16777216.0;
}

// The previous frame's field at a hit, SampleIrradianceField's mean in expectation: one of its eight probes, drawn by the weights
// SampleIrradianceField gives them before their visibility, and drawn again where it does not see the hit. A probe adds up thousands
// of rays in a cycle of turns, so what one of them drew never shows; all eight at every hit were half the cost of the rays.
float3 PickFieldLight(float3 position, float3 geometricNormal, float3 normal, float3 random)
{
	float fieldWeight = GetFieldWeight(position);
	if (fieldWeight <= 0.0 || FindFieldLevel(position, position) >= 3u)
		return float3(0.0, 0.0, 0.0);
	float spacing = u_GIField.FieldOrigin.w;
	int3 grid = int3(u_GIField.FieldSize.xyz);
	float3 biased = position + geometricNormal * (ST_GI_GATHER_NORMAL_BIAS * spacing);
	float3 seen = biased + normal * (ST_GI_GATHER_VIEW_BIAS * spacing);
	float3 coordinate = (biased - u_GIField.FieldOrigin.xyz) / spacing - 0.5;
	int3 base = int3(floor(coordinate));
	float3 fraction = coordinate - float3(base);
	float3 positions[8];
	float sums[8]; // The weights' running sum
	float total = 0.0;
	[loop]
	for (uint corner = 0u; corner < 8u; corner++)
	{
		int3 offset = int3(int(corner & 1u), int((corner >> 1) & 1u), int((corner >> 2) & 1u));
		int3 probe = base + offset;
		positions[corner] = float3(0.0, 0.0, 0.0);
		if (all(probe >= int3(0, 0, 0)) && all(probe < grid))
		{
			float4 validity = u_GIFieldValidity.Load(int4(probe, 0));
			float3 probePosition = u_GIField.FieldOrigin.xyz + (float3(probe) + 0.5) * spacing + DecodeProbeMove(validity, spacing);
			float3 toProbe = probePosition - position;
			float facing = smoothstep(-0.05, 0.25, dot(toProbe * rsqrt(max(dot(toProbe, toProbe), 1e-8)), geometricNormal));
			float3 weights = select(offset != int3(0, 0, 0), fraction, 1.0 - fraction);
			total += weights.x * weights.y * weights.z * facing * validity.r;
			positions[corner] = probePosition;
		}
		sums[corner] = total;
	}
	if (total <= 0.0)
		return float3(0.0, 0.0, 0.0);
	[loop]
	for (uint attempt = 0u; attempt < ST_GI_RAY_FIELD_TRIES; attempt++)
	{
		float drawn = random[attempt] * total;
		uint corner = 0u;
		while (corner < 7u && sums[corner] <= drawn)
			corner++;
		int3 stored = GetTexelProbeField(base + int3(int(corner & 1u), int((corner >> 1) & 1u), int((corner >> 2) & 1u)));
		if (LiesBeforeProbeHitsField(stored, positions[corner], seen) || GetFieldTransmittance(u_GIRepeat, positions[corner], seen) > 0.5)
			return ReadStoredAmbientCubeField(stored, normal).rgb * fieldWeight;
	}
	return float3(0.0, 0.0, 0.0);
}

// The light a surface sends back along a ray (scaled luminance, below ST_GI_MAX_RADIANCE): what its material diffuses of the sun's
// and the lamps' light and of the previous frame's field, and what it emits. The back of a single-sided surface is dark:
// the ray, or its probe, is inside a solid. A light's own face (ST_INSTANCE_LIGHT_SURFACE) does not count: its light lights surfaces itself.
float3 ShadeGIHit(RayHit hit, float3 direction, RayCone cone)
{
	HitSurface surface = GetHitSurface(hit, direction, cone);
	if (!hit.FrontFace && (surface.MaterialFlags & ST_MATERIAL_DOUBLE_SIDED) == 0u)
		return float3(0.0, 0.0, 0.0);
	uint flags = ST_HIT_LIGHT_SUN | ST_HIT_LIGHT_SUN_SHADOW;
	if ((surface.InstanceFlags & ST_INSTANCE_LIGHT_SURFACE) == 0u)
		flags |= ST_HIT_LIGHT_EMISSION;
	HitLighting lighting = MakeHitLighting(flags, ST_GI_RAY_LAMPS, ST_GI_RAY_LAMPS);
	lighting.ShadowMask = ST_RAY_WORLD_SHADOW;
	lighting.ShadowSpread = ST_GI_RAY_MASK_SPREAD;
	float3 light = SanitizeHDR(ShadeHit(surface, lighting)) * ST_GI_RADIANCE_SCALE;
	if (u_GI.Bounce.x > 0.0 && (surface.MaterialFlags & ST_MATERIAL_UNLIT) == 0u)
	{
		float3 albedo = min(surface.Albedo * (1.0 - surface.Metallic), float3(ST_GI_MAX_BOUNCE_ALBEDO, ST_GI_MAX_BOUNCE_ALBEDO, ST_GI_MAX_BOUNCE_ALBEDO));
		float3 field = PickFieldLight(surface.Position + u_GI.Bounce.yzw, surface.GeometricNormal, surface.VertexNormal, HashRayDirection(direction));
		light += SanitizeHDR(albedo * field * u_GI.Bounce.x);
	}
	return min(light, float3(ST_GI_MAX_RADIANCE, ST_GI_MAX_RADIANCE, ST_GI_MAX_RADIANCE));
}

// What a probe's ray meets from `start` to `end` (negative: however far): rgb the light it brings, a 1 where it met nothing. What it
// meets before `lit` is not lit (black: the caller takes nothing of it). `distance` receives how far it went.
float4 TraceGIRay(float3 origin, float3 direction, float start, float lit, float end, float spread, out float distance)
{
	float farthest = end < 0.0 ? ST_GI_RAY_DISTANCE : end;
	RayHit hit = TraceClosest(origin, direction, start, farthest, MakeRayCone(0.0, ST_GI_RAY_MASK_SPREAD), ST_RAY_WORLD, 0u, ST_GI_RAY_CANDIDATES);
	distance = hit.Distance;
	if (!hit.Hit)
		return float4(0.0, 0.0, 0.0, 1.0);
	if (hit.Distance < lit)
		return float4(0.0, 0.0, 0.0, 0.0);
	return float4(ShadeGIHit(hit, direction, MakeRayCone(0.0, spread)), 0.0);
}

#endif
