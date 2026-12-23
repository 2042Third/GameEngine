#ifndef STRATA_OUTDOOR_AIR_SLANG
#define STRATA_OUTDOOR_AIR_SLANG

#include "Include/Fog.slang"
#include "Include/AerialPerspective.slang"
#include "Include/Rooms.slang"

// The outdoor air between the camera and what it sees: the haze (Include/AerialPerspective.slang) and the height fog
// (Include/Fog.slang), over the pieces of the view ray outside the scene's rooms (Include/Rooms.slang). Every pass that hazes or
// fogs goes through here. A scene without rooms gets both over the whole ray, to the bit as before rooms existed.

// The fog's optical depth over a piece of a ray, from `from` to `to` meters along it; the fog begins at its start distance from
// the ray's start.
float GetFogDepthOfPiece(float3 start, float3 direction, float from, float to)
{
	float begin = max(from, u_Frame.FogDensity.w);
	float length = to - begin;
	return length > 0.0 ? GetFogOpticalDepth(u_Frame.FogDensity.z + start.y + direction.y * begin, direction.y * length, length) : 0.0;
}

// A surface's shaded color at a camera-relative position seen through the outdoor air: the haze first, then the fog, nearer the
// camera, over it. `fragCoord` is the pixel the position shows in.
float3 ApplyOutdoorAir(float3 color, float3 relativePosition, float2 fragCoord)
{
	bool hazed = u_Frame.FogParams.z > 0.0;
	bool fogged = u_Frame.FogParams.x > 0.0;
	if (!hazed && !fogged)
		return color;
	if (!HasRooms())
	{
		if (hazed)
			color = ApplyAerialPerspective(color, relativePosition, fragCoord);
		if (fogged)
			color = ApplyHeightFog(color, relativePosition);
		return color;
	}

	float3 start;
	float3 direction;
	GetFogRay(relativePosition, start, direction);
	float2 uv = fragCoord * u_Frame.ViewportSize.zw;
	// The haze of a piece is the air to its end without the air to its start, seen through the pieces before it.
	float3 transmittance = float3(1.0);
	float3 scattering = float3(0.0);
	float fogDepth = 0.0;
	OutdoorRay ray = BeginOutdoorRay(start, direction, dot(relativePosition - start, direction));
	if (ray.Rooms == 0u)
	{
		// Most rays: all outdoors, or all in one room. What the walk below comes to for them, without its loops.
		if (ray.Position >= ray.End)
			return color;
		if (hazed)
		{
			SampleAirTo(uv, ray.End, scattering, transmittance);
			color = color * transmittance + scattering * u_Frame.EnvironmentParams.x;
		}
		return fogged ? BlendFog(color, direction, GetFogDepthOfPiece(start, direction, 0.0, ray.End)) : color;
	}
	float from;
	float to;
	while (NextOutdoorPiece(ray, from, to))
	{
		if (hazed)
		{
			float3 scatteringBefore = float3(0.0);
			float3 transmittanceBefore = float3(1.0);
			if (from > 0.0)
				SampleAirTo(uv, from, scatteringBefore, transmittanceBefore);
			float3 scatteringAfter;
			float3 transmittanceAfter;
			SampleAirTo(uv, to, scatteringAfter, transmittanceAfter);
			// Air that lets nothing through hides what lies behind it whatever the share is.
			float3 seen = transmittance / max(transmittanceBefore, float3(1.0e-4));
			scattering += seen * max(scatteringAfter - scatteringBefore, float3(0.0));
			transmittance = min(seen * transmittanceAfter, transmittance);
		}
		if (fogged)
			fogDepth += GetFogDepthOfPiece(start, direction, from, to);
	}
	if (hazed)
		color = color * transmittance + scattering * u_Frame.EnvironmentParams.x;
	if (fogged)
		color = BlendFog(color, direction, fogDepth);
	return color;
}

// The sky's color along a view ray through the scene's fog, at an infinite distance (only when FogParams.x > 0; the sky holds its
// own haze).
float3 ApplyOutdoorAirToSky(float3 color, float3 start, float3 direction)
{
	if (!HasRooms())
		return ApplyHeightFogToSky(color, start, direction);
	static const float c_EndlessDistance = 1.0e30;
	float fogDepth = 0.0;
	OutdoorRay ray = BeginOutdoorRay(start, direction, c_EndlessDistance);
	float from;
	float to;
	while (NextOutdoorPiece(ray, from, to))
	{
		if (to < c_EndlessDistance)
		{
			fogDepth += GetFogDepthOfPiece(start, direction, from, to);
			continue;
		}
		float begin = max(from, u_Frame.FogDensity.w);
		fogDepth += GetEndlessFogOpticalDepth(u_Frame.FogDensity.z + start.y + direction.y * begin, direction);
	}
	return BlendFog(color, direction, min(fogDepth, c_FogEndlessDepth));
}

#endif
