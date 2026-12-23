#ifndef STRATA_OUTDOOR_AIR_SLANG
#define STRATA_OUTDOOR_AIR_SLANG

#include "Include/Fog.slang"
#include "Include/AerialPerspective.slang"
#include "Include/Rooms.slang"

// The outdoor air between the camera and what it sees: the haze (Include/AerialPerspective.slang) and the height fog
// (Include/Fog.slang), over the pieces of the view ray outside the scene's rooms (Include/Rooms.slang). Every pass that hazes or
// fogs goes through here. A scene without rooms gets both over the whole ray, to the bit as before rooms existed.

// Whether the scene has a room at all, in view or not: without one the air is everywhere, as it was before rooms existed.
bool HasRooms()
{
	return u_Frame.SkyParams.z > 0.0;
}

bool HasHaze()
{
	return u_Frame.FogParams.z > 0.0;
}

bool HasFog()
{
	return u_Frame.FogParams.x > 0.0;
}

// The fog's optical depth over a piece of a ray, from `from` to `to` meters along it; the fog begins at its start distance from
// the ray's start.
float GetFogDepthOfPiece(float3 start, float3 direction, float from, float to)
{
	float begin = max(from, u_Frame.FogDensity.w);
	float length = to - begin;
	return length > 0.0 ? GetFogOpticalDepth(u_Frame.FogDensity.z + start.y + direction.y * begin, direction.y * length, length) : 0.0;
}

// What the outdoor air before a surface does to its color (SeeThrough).
struct OutdoorAir
{
	float3 Direction;     // The view ray's
	float FogDepth;       // The fog's optical depth (0: none)
	float3 Scattering;    // The light the haze adds, in nits
	float3 Transmittance; // What the haze lets through
};

// Adds the haze from `from` to `to` meters along the ray to the haze before it: the air to its end without the air to its start,
// seen through the pieces before it.
void AddHazePiece(inout OutdoorAir air, float2 uv, float from, float to)
{
	float3 scatteringAfter;
	float3 transmittanceAfter;
	SampleAirTo(uv, to, scatteringAfter, transmittanceAfter);
	float3 scatteringBefore = float3(0.0);
	float3 seen = air.Transmittance;
	if (from > 0.0)
	{
		float3 transmittanceBefore;
		SampleAirTo(uv, from, scatteringBefore, transmittanceBefore);
		// Air that lets nothing through hides what lies behind it whatever the share is.
		seen /= max(transmittanceBefore, float3(1.0e-4));
	}
	air.Scattering += seen * max(scatteringAfter - scatteringBefore, float3(0.0)) * u_Frame.EnvironmentParams.x;
	air.Transmittance = min(seen * transmittanceAfter, air.Transmittance);
}

// The outdoor air between the camera and a camera-relative position (only when HasHaze() or HasFog()). `fragCoord` is the pixel
// the position shows in.
OutdoorAir GetOutdoorAir(float3 relativePosition, float2 fragCoord)
{
	OutdoorAir air;
	air.FogDepth = 0.0;
	air.Scattering = float3(0.0);
	air.Transmittance = float3(1.0);
	float3 start;
	GetFogRay(relativePosition, start, air.Direction);
	float distance = dot(relativePosition - start, air.Direction);
	float2 uv = fragCoord * u_Frame.ViewportSize.zw;
	if (!HasRooms())
	{
		if (HasHaze())
		{
			SampleAerialVolume(uv, length(relativePosition), air.Scattering, air.Transmittance);
			air.Scattering *= u_Frame.EnvironmentParams.x;
		}
		if (HasFog())
			air.FogDepth = GetFogDepthOfPiece(start, air.Direction, 0.0, distance);
		return air;
	}

	// Outdoors before `enter` and past `leave`. Most rays end before the nearest room (SkyParams.w), pass beside all of them or
	// lie in one.
	float enter = distance;
	float leave = distance;
	if (distance > u_Frame.SkyParams.w && IsInRoomsView(uv))
	{
		OutdoorRay ray = BeginOutdoorRay(start, air.Direction, distance);
		if ((ray.Rooms & (ray.Rooms - 1u)) != 0u)
		{
			// Several rooms: the union of what the ray crosses of them, piece by piece.
			float from;
			float to;
			while (NextOutdoorPiece(ray, from, to))
			{
				if (HasHaze())
					AddHazePiece(air, uv, from, to);
				if (HasFog())
					air.FogDepth += GetFogDepthOfPiece(start, air.Direction, from, to);
			}
			return air;
		}
		if (ray.Rooms != 0u)
		{
			enter = ray.Span.x;
			leave = min(ray.Span.y, distance);
		}
		else if (ray.Position >= distance)
		{
			enter = 0.0; // All of it in one room
		}
	}
	if (enter > 0.0)
	{
		if (HasHaze())
			AddHazePiece(air, uv, 0.0, enter);
		if (HasFog())
			air.FogDepth = GetFogDepthOfPiece(start, air.Direction, 0.0, enter);
	}
	if (leave < distance)
	{
		if (HasHaze())
			AddHazePiece(air, uv, leave, distance);
		if (HasFog())
			air.FogDepth += GetFogDepthOfPiece(start, air.Direction, leave, distance);
	}
	return air;
}

// A color seen through the air: the haze first, then the fog, nearer the camera, over it.
float3 SeeThrough(float3 color, OutdoorAir air)
{
	if (HasHaze())
		color = color * air.Transmittance + air.Scattering;
	if (air.FogDepth > 0.0)
		color = BlendFog(color, air.Direction, air.FogDepth);
	return color;
}

// A surface's shaded color at a camera-relative position seen through the outdoor air. `fragCoord` is the pixel the position
// shows in.
float3 ApplyOutdoorAir(float3 color, float3 relativePosition, float2 fragCoord)
{
	if (!HasHaze() && !HasFog())
		return color;
	if (!HasRooms())
	{
		// The expressions from before rooms existed: GetOutdoorAir would come to the same, but round otherwise.
		if (HasHaze())
			color = ApplyAerialPerspective(color, relativePosition, fragCoord);
		if (HasFog())
			color = ApplyHeightFog(color, relativePosition);
		return color;
	}
	return SeeThrough(color, GetOutdoorAir(relativePosition, fragCoord));
}

// The sky's color along a view ray through the scene's fog, at an infinite distance (only when FogParams.x > 0; the sky holds its
// own haze). `fragCoord` is its pixel.
float3 ApplyOutdoorAirToSky(float3 color, float3 start, float3 direction, float2 fragCoord)
{
	if (!HasRooms() || !IsInRoomsView(fragCoord * u_Frame.ViewportSize.zw))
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
