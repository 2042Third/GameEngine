#ifndef STRATA_PATH_AIR_SLANG
#define STRATA_PATH_AIR_SLANG

// The outdoor air along the pieces of the path-traced view's paths (RayTracing/PathTrace.comp) and along the traced reflections' rays
// (Effects/ReflectionAir.comp): the haze and the height fog the frame draws before what its camera sees (Include/OutdoorAir.slang), over
// any ray. Rooms keep both out here as there (Include/Rooms.slang decides what is outdoors); every room is listed in frames that trace
// (SceneRenderer::SetRooms).
//
// The frame reads the haze from a volume along its camera's rays. Paths go anywhere, so they add the same light up themselves, at
// places drawn anew with every sample. As in the frame, nothing shades the air, and the sun's and the lamps' light reaches surfaces
// undimmed.
// Needs NextRandom.

#include "Include/OutdoorAir.slang"

ConstantBuffer<AtmosphereBuffer> u_Atmosphere : register(b6, space3); // Read in frames with haze only, as its tables
Texture2D<float4> u_TransmittanceTable : register(t91, space3);
Texture2D<float4> u_MultipleScatteringTable : register(t92, space3);
#define u_TableSampler u_LinearClampSampler
#include "Include/AtmosphereAir.slang"

static const float c_EndlessPath = 1.0e30;

// The haze over a piece of a ray, seen from its start: what it adds and what it lets through. The camera's volume holds the air as far
// as FogParams.z and stretches distances by FogParams.w.
void AddPathHaze(float3 start, float3 direction, float from, float to, uint steps, inout float3 scattered, inout float3 transmittance)
{
	float end = min(to, u_Frame.FogParams.z);
	if (from >= end)
		return;
	AtmosphereMedium medium = GetMedium();
	float3 toSun = u_Atmosphere.SunDirection.xyz;
	float cosTheta = dot(direction, toSun);
	float height = clamp(u_Frame.CameraPosition.y + start.y, 0.0, 20000.0) * 0.001;
	float kilometers = u_Frame.FogParams.w * 0.001;
	float3 light = float3(0.0);
	for (uint step = 0u; step < steps; step++)
	{
		// Short steps first: the near air hides the far.
		float2 share = float2(float(step), float(step) + 1.0) / float(steps);
		float2 bounds = lerp(float2(from), float2(end), share * share) * kilometers;
		float length = bounds.y - bounds.x;
		AccumulateAtmosphereSegment(medium, c_AtmosphereBottomRadius + height, direction.y, direction, toSun, RayleighPhase(cosTheta), MiePhase(cosTheta),
			bounds.x + length * NextRandom(), length, transmittance, light);
	}
	// The tables' units (ST_ATMOSPHERE_STORAGE_SCALE), as the volume has them.
	scattered += light * u_Atmosphere.SunColor.rgb * (ST_ATMOSPHERE_STORAGE_SCALE * u_Frame.EnvironmentParams.x);
}

// Takes a path through the air from `start` along `direction` for `distance` meters (c_EndlessPath: into the sky, which holds its own
// haze): adds the light the air sends back along it and dims what comes from behind. `traveled`: the path's length before `start`,
// since the fog begins at a distance from the camera.
void PassPathAir(float3 start, float3 direction, float distance, float traveled, uint steps, inout float3 light, inout float3 throughput)
{
	bool endless = distance >= c_EndlessPath;
	bool haze = HasHaze() && !endless;
	if (!haze && !HasFog())
		return;
	OutdoorRay ray = MakeOutdoorRay(start, direction, distance);
	if (HasRooms())
		FindEveryRoom(ray);
	float3 scattered = float3(0.0);
	float3 transmittance = float3(1.0);
	float fogDepth = 0.0;
	[loop]
	while (ray.Position < ray.End)
	{
		float from;
		float to;
		NextOutdoorPiece(ray, from, to);
		if (from >= to)
			break;
		if (haze)
			AddPathHaze(start, direction, from, to, steps, scattered, transmittance);
		if (HasFog())
		{
			float begin = max(from, u_Frame.FogDensity.w - traveled);
			float height = u_Frame.FogDensity.z + start.y + direction.y * begin;
			if (to >= c_EndlessPath)
				fogDepth += GetEndlessFogOpticalDepth(height, direction);
			else if (to > begin)
				fogDepth += GetFogOpticalDepth(height, direction.y * (to - begin), to - begin);
		}
	}
	// The haze first, then the fog over it (SeeThrough).
	if (fogDepth > 0.0)
	{
		float opacity = min(1.0 - exp(-min(fogDepth, c_FogEndlessDepth)), u_Frame.FogColor.w);
		light += throughput * GetFogInscattering(direction) * opacity;
		throughput *= 1.0 - opacity;
	}
	light += throughput * scattered;
	throughput *= transmittance;
}

#endif
