#ifndef STRATA_PLANAR_PICTURE_SLANG
#define STRATA_PLANAR_PICTURE_SLANG

// What a plane's picture holds that belongs to its mirror. The picture shows everything above the plane, however far that goes on; past
// the foot of a wall that stands on it lies what is behind the wall, seen from under the floor. No line of sight from the camera
// reaches the plane there, so a flat mirror never shows it, but a blur and a filter between texels would: they leave it out
// (IsPictureSeen). Includes Include/Scene.slang and reads the frame's depth and its triangles' normals.

#include "Include/PlanarSurfaces.slang"

Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Normals : register(t26);  // The triangles' view-space normals (octahedral)

// The line of sight of a picture: where it comes through the plane, its unit direction from there on, and how far the mirrored camera lies
// behind that place (an orthographic one: the near end of its view; 0 for a line that never reaches the plane).
struct PictureSight
{
	float3 Crossing;
	float3 Direction;
	float Length;
};

// That of a perspective view through a camera-relative place: its camera is this view's, mirrored.
PictureSight GetSightThrough(PlanarSurfaceData plane, float3 place)
{
	PictureSight sight;
	float3 camera = -2.0 * plane.Plane.w * plane.Plane.xyz;
	sight.Direction = normalize(place - camera);
	float rise = dot(sight.Direction, plane.Plane.xyz);
	sight.Length = rise > 1.0e-5 ? max(plane.Plane.w / rise, 1.0e-3) : 0.0;
	sight.Crossing = camera + sight.Direction * sight.Length;
	return sight;
}

// That at a UV of the picture.
PictureSight GetPictureSight(PlanarSurfaceData plane, float2 uv)
{
	float4 begin = mul(plane.InverseViewProjection, float4(UVToNDC(uv), 1.0, 1.0));
	float3 origin = begin.xyz / begin.w;
	if (u_Frame.CameraForward.w <= 0.5)
		return GetSightThrough(plane, origin);
	PictureSight sight;
	sight.Direction = reflect(u_Frame.CameraForward.xyz, plane.Plane.xyz);
	float rise = dot(sight.Direction, plane.Plane.xyz);
	sight.Length = rise > 1.0e-5 ? max(-dot(plane.Plane, float4(origin, 1.0)) / rise, 1.0e-3) : 0.0;
	sight.Crossing = origin + sight.Direction * sight.Length;
	return sight;
}

// How far from the plane what lies in it may seem to lie: the depth's rounding, which grows with the distance.
float GetPlaneRounding(float3 position)
{
	return 0.002 + 1.0e-4 * length(position);
}

// What the camera sees where a place shows on its screen: false outside its view, a w of 0 for the sky.
bool GetShownThere(float4 clip, out int2 pixel, out float4 position)
{
	position = float4(0.0);
	pixel = clamp(int2(NDCToUV(clip.xy / max(clip.w, 1.0e-6)) * u_Frame.ViewportSize.xy), int2(0), int2(u_Frame.ViewportSize.xy) - 1);
	if (clip.w <= 0.0)
		return false;
	float depth = u_Depth.Load(int3(pixel, 0)).r;
	if (depth <= 0.0)
		return true;
	float4 relative = mul(u_Frame.InverseViewProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	position = float4(relative.xyz / relative.w, 1.0);
	return true;
}

float3 GetTriangleNormal(int2 pixel)
{
	return mul((float3x3)(u_Frame.InverseView), OctahedralDecode(u_Normals.Load(int3(pixel, 0)).xy));
}

// Whether a line of sight of the picture that finds something `distance` past the plane (0: the sky) is one a mirror shows: the camera
// sees the plane, or what lies on it, where the line comes through, and nothing that stands on the plane before it.
bool IsPictureSeen(PlanarSurfaceData plane, PictureSight sight, float distance)
{
	if (sight.Length <= 0.0)
		return false;
	float4 clip = mul(u_Frame.ViewProjection, float4(sight.Crossing, 1.0));
	int2 pixel;
	float4 shown;
	if (!GetShownThere(clip, pixel, shown))
		return false;
	float rounding = GetPlaneRounding(sight.Crossing);
	if (shown.w > 0.0 && dot(plane.Plane, shown) > rounding
		&& (dot(plane.Plane, shown) >= plane.Limits.y || dot(GetTriangleNormal(pixel), plane.Plane.xyz) <= c_NoTiltCosine))
		return false;
	// The picture starts a little above the plane (PlanarReflectionOrder::GetClipOffset), so at the very foot of a wall it looks through
	// under the wall. The camera sees that wall a pixel or two farther along the line: the line, which finds something far beyond, met it
	// within its first millimeters.
	float3 view = u_Frame.CameraForward.w > 0.5 ? u_Frame.CameraForward.xyz : normalize(sight.Crossing);
	float pixelSize = 2.0 * u_Frame.InverseProjection[1].y * u_Frame.ViewportSize.w * clip.w;
	float rise = max(dot(sight.Direction, plane.Plane.xyz), 0.01);
	float beginning = max(2.0 * rounding / rise, 1.5 * pixelSize / max(length(cross(view, sight.Direction)), 0.05));
	if (distance > 0.0 && distance <= 3.0 * beginning)
		return true;
	if (!GetShownThere(mul(u_Frame.ViewProjection, float4(sight.Crossing + sight.Direction * beginning, 1.0)), pixel, shown) || shown.w <= 0.0)
		return true;
	float height = dot(plane.Plane, shown);
	if (height <= rounding || height > 5.0 * beginning * rise)
		return true; // The plane itself, or what hangs above the line
	float3 normal = GetTriangleNormal(pixel);
	float facing = dot(normal, sight.Direction);
	if (facing >= -1.0e-3)
		return true;
	float met = dot(shown.xyz - sight.Crossing, normal) / facing;
	return met < -beginning || met * rise > 0.4 * rounding;
}

// How near something is that lies `distance` beyond the plane along a line of sight, from 1 on the plane to 0 for the sky: 1 minus how
// far a blur at the plane spreads there, of how far it spreads infinitely far away. Its sixth power is what the levels of a picture average
// (Effects/PlanarPicture.comp), so that a near thing before a far one counts for more.
float GetNearness(PictureSight sight, float distance)
{
	return sight.Length / (sight.Length + distance);
}

float GetSightDistance(PictureSight sight, float nearness)
{
	static const float c_Farthest = 1.0e-5; // The sky's
	float bounded = clamp(nearness, c_Farthest, 1.0);
	return sight.Length * (1.0 - bounded) / bounded;
}

// How far past the plane along a line of sight lies what the picture's depth says is at its UV; 0 for the sky.
float GetPictureDistance(PlanarSurfaceData plane, PictureSight sight, float2 uv, float depth)
{
	return depth > 0.0 ? max(dot(GetMirroredPosition(plane, uv, depth) - sight.Crossing, sight.Direction), 1.0e-4) : 0.0;
}

#endif
