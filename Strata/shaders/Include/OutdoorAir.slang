#ifndef STRATA_OUTDOOR_AIR_SLANG
#define STRATA_OUTDOOR_AIR_SLANG

#include "Include/Fog.slang"
#include "Include/AerialPerspective.slang"
#include "Include/Rooms.slang"

// The outdoor air between the camera and what it sees: the haze (Include/AerialPerspective.slang) and the height fog
// (Include/Fog.slang), over the pieces of the view ray outside the scene's rooms (Include/Rooms.slang). Every pass that hazes or
// fogs goes through here. A scene without rooms gets both over the whole ray, to the bit as before rooms existed. A mirrored view
// (FrameConstants::ClipPlane) gets them from the mirror on: the view it belongs to sees the mirror through the air before it.

// Whether the scene has a room at all, in view or not: without one the air is everywhere, as it was before rooms existed.
bool HasRooms()
{
	return u_Frame.SkyParams.z > 0.0;
}

// Whether the frame starts at a plane, the mirror of a mirrored view, rather than at the camera.
bool StartsAtPlane()
{
	return any(u_Frame.ClipPlane.xyz != float3(0.0));
}

// How far along a ray the frame's plane lies, where its air begins: 0 without one, and for a ray that starts on its shown side.
float GetAirStart(float3 start, float3 direction)
{
	float height = dot(u_Frame.ClipPlane.xyz, start) + u_Frame.ClipPlane.w;
	float slope = dot(u_Frame.ClipPlane.xyz, direction);
	return height < 0.0 && slope > 1.0e-6 ? -height / slope : 0.0;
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

// The outdoor air over the first `distance` meters of a ray from the camera in a scene with rooms (HasRooms) or in a frame that starts
// at a plane (StartsAtPlane): the pieces of the ray outside the rooms and past the plane. `uv` is where the ray shows in the image.
// One loop, so that the pieces' code is in every shader once.
OutdoorAir GetAirOfPieces(float3 start, float3 direction, float distance, float2 uv)
{
	OutdoorAir air;
	air.Direction = direction;
	air.FogDepth = 0.0;
	air.Scattering = float3(0.0);
	air.Transmittance = float3(1.0);
	OutdoorRay ray = MakeOutdoorRay(start, direction, distance);
	ray.Position = GetAirStart(start, direction);
	// Most rays end before the nearest room (SkyParams.w) or pass beside all of them.
	if (HasRooms() && distance > u_Frame.SkyParams.w && IsInRoomsView(uv))
		FindRooms(ray);
	[loop]
	while (ray.Position < ray.End)
	{
		float from;
		float to;
		NextOutdoorPiece(ray, from, to);
		if (from >= to)
			break;
		if (HasHaze())
			AddHazePiece(air, uv, from, to);
		if (HasFog())
			air.FogDepth += GetFogDepthOfPiece(start, direction, from, to);
	}
	return air;
}

// The outdoor air between the camera and a camera-relative position (only when HasHaze() or HasFog()), for passes that see
// several colors through it. `fragCoord` is the pixel the position shows in.
OutdoorAir GetOutdoorAir(float3 relativePosition, float2 fragCoord)
{
	float3 start;
	float3 direction;
	GetFogRay(relativePosition, start, direction);
	float distance = dot(relativePosition - start, direction);
	float2 uv = fragCoord * u_Frame.ViewportSize.zw;
	if (HasRooms() || StartsAtPlane())
		return GetAirOfPieces(start, direction, distance, uv);
	OutdoorAir air;
	air.Direction = direction;
	air.FogDepth = HasFog() ? GetFogDepthOfPiece(start, direction, 0.0, distance) : 0.0;
	air.Scattering = float3(0.0);
	air.Transmittance = float3(1.0);
	if (HasHaze())
	{
		SampleAerialVolume(uv, length(relativePosition), air.Scattering, air.Transmittance);
		air.Scattering *= u_Frame.EnvironmentParams.x;
	}
	return air;
}

// A color seen through the air: the haze first, then the fog, nearer the camera, over it.
float3 SeeThrough(float3 color, OutdoorAir air)
{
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
	float3 start;
	float3 direction;
	GetFogRay(relativePosition, start, direction);
	float distance = dot(relativePosition - start, direction);
	float fogDepth = 0.0;
	if (HasRooms() || StartsAtPlane())
	{
		OutdoorAir air = GetAirOfPieces(start, direction, distance, fragCoord * u_Frame.ViewportSize.zw);
		color = color * air.Transmittance + air.Scattering;
		fogDepth = air.FogDepth;
	}
	else
	{
		// The haze as one expression, as before rooms existed: GetOutdoorAir would come to the same, but round otherwise.
		if (HasHaze())
			color = ApplyAerialPerspective(color, relativePosition, fragCoord);
		if (HasFog())
			fogDepth = GetFogDepthOfPiece(start, direction, 0.0, distance);
	}
	return fogDepth > 0.0 ? BlendFog(color, direction, fogDepth) : color;
}

// The sky's color along a view ray through the scene's fog, at an infinite distance (only when FogParams.x > 0; the sky holds its
// own haze). `fragCoord` is its pixel.
float3 ApplyOutdoorAirToSky(float3 color, float3 start, float3 direction, float2 fragCoord)
{
	static const float c_EndlessDistance = 1.0e30;
	OutdoorRay ray = MakeOutdoorRay(start, direction, c_EndlessDistance);
	ray.Position = GetAirStart(start, direction);
	if (HasRooms() && IsInRoomsView(fragCoord * u_Frame.ViewportSize.zw))
		FindRooms(ray);
	float fogDepth = 0.0;
	[loop]
	while (ray.Position < ray.End)
	{
		float from;
		float to;
		NextOutdoorPiece(ray, from, to);
		if (from >= to)
			break;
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
