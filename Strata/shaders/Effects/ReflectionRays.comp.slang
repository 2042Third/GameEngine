#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/PlanarSurfaces.slang"
#include "Include/ReflectionPicture.slang"
#include "Include/TracedReflections.slang"

// Which rays the traced reflections send (SceneRenderer::TraceReflections, before Effects/TracedReflections.comp), from the prepass's depth and
// surface target. Flat surfaces send the mirror's ray, whatever their roughness: a picture without noise, which the gather blurs by the
// lobe, and a few of the lobe's, which find what that picture does not hold. Curved ones, and smooth ones with bumps, whose rays make no
// picture, send the mirror's where they are smooth, else one of their lobe from every other pixel (Include/TracedReflections.slang); so do
// narrow rough ones (GetForm). The same in every frame: no history, no random numbers by the frame.
//
// A pass of its own, so that the one that traces holds little while its rays are under way.
//
// Writes which way a pixel's ray goes and how densely such rays are drawn (PackReflectionRay), and in the texture that the trace fills with
// light a: 1 for a ray, with rgb how far from the pixel's place it starts (along the world's axes, meters), 0 where the pixel reflects
// nothing here, -1 where its neighbors' rays serve it and c_ServedByPicture where the picture does.

Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Surface : register(t23); // xy: octahedral view-space normal (normal-mapped), z: roughness, w: metallic
Texture2D<float4> u_Normals : register(t26); // The triangles' view-space normals (octahedral)
StructuredBuffer<PlanarSurfaceBuffer> u_PlanarSurfaces : register(t27);
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Traced : register(u0);
[vk::image_format("r32ui")] RWTexture2D<uint> o_Rays : register(u1);
[[vk::push_constant]] ConstantBuffer<TracedReflectionParameters> u_Reflections;

float3 GetRelativePosition(int2 pixel, float depth)
{
	float4 relative = mul(u_Frame.InverseViewProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	return relative.xyz / relative.w;
}

float3 GetViewPosition(int2 pixel, float depth)
{
	float4 position = mul(u_Frame.InverseProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	return position.xyz / position.w;
}

// What a surface is where a pixel lies, and so which rays it sends.
static const uint c_CurvedForm = 0u; // One of its lobe, or the mirror's where it is smooth
static const uint c_FlatForm = 1u;   // The picture's
static const uint c_HairForm = 2u;   // None

// Whether a smooth surface's normal map turns its mirror's ray by more than its lobe hides (stored normals are half floats).
bool IsBent(float4 surface, float3 normal)
{
	float roughness = max(surface.z, c_MinReflectionRoughness);
	return !HasLobeRays(roughness) && length(OctahedralDecode(surface.xy) - normal) > 0.002 + 0.1 * roughness * roughness;
}

// A flat rough surface narrower than this many pixels (at 1080 rows), as a crate's board, mirrors a few pixels of the room: all but nothing of
// its light comes from the few rays that look for the rest, and patches of it jump with every offset of temporal anti-aliasing and as the view
// moves. It sends rays as a curved one does, whose bright light is held back: a little darker, and calm.
// From the first width on some pixels take their light from the picture, from the second on all, by a pattern of 4x4 pixels that the resolve levels:
// with a single limit a face just as wide would change its light whole with every offset. Between the two such a face sends both kinds of
// rays, a chessboard's pixels the lobe's and the others the picture's, whatever they take themselves: an edge that moves by a pixel then
// changes how much of each is shown, and not what they show.
static const float c_PictureFrom = 50.0;
static const float c_PictureWhole = 64.0;
// Hairs, a gap's side or a door's edge, send none and show the probe's light: their pixels come and go with the offset, and what a single ray
// meets through the gap would light the wall beside it in some frames.
static const float c_HairWidth = 8.0;

static const uint c_WidthSteps = 64u; // A pixel each at 1080 rows: an offset moves an edge by one, and coarser steps would make more of it
static const float2 c_EdgeOn = float2(0.3, 0.5); // Cosines between the view and a face's normal up to which it is measured along the normal too, and from which not
static const uint c_WidthStride = 16u; // Looked at one after the other: a gap wider than this ends the face, whatever lies behind it on its plane

bool GoesOnAt(float2 place, float3 position, float3 normal)
{
	int2 other = int2(round(place));
	if (any(other < 0) || any(other >= int2(u_Frame.ViewportSize.xy)))
		return false;
	float depth = u_Depth.Load(int3(other, 0)).r;
	if (depth <= 0.0 || length(normal - OctahedralDecode(u_Normals.Load(int3(other, 0)).rg)) > 0.02)
		return false;
	float3 between = GetViewPosition(other, depth) - position;
	return abs(dot(between, normal)) <= 0.02 * length(between);
}

// Whether something stands before a plane at a place.
bool IsHiddenAt(float2 place, float3 position, float3 normal)
{
	int2 other = int2(round(place));
	if (any(other < 0) || any(other >= int2(u_Frame.ViewportSize.xy)))
		return false;
	float depth = u_Depth.Load(int3(other, 0)).r;
	if (depth <= 0.0)
		return false;
	float3 between = GetViewPosition(other, depth) - position;
	return dot(between, normal) > 0.002 * length(between); // Little at the foot of what stands there
}

// Whether a plane goes on at a place and well past it. A post before a street is as narrow as a look: the strips of ground on whose way one
// fell were taken for narrow boards, others in every frame. What lies behind has to be wide, though, or a crate's boards between the ribs
// before them would be one wide face.
bool GoesOnPast(float2 place, float2 step, float3 position, float3 normal)
{
	if (GoesOnAt(place, position, normal))
		return true;
	if (!IsHiddenAt(place, position, normal))
		return false;
	for (uint behind = 0u; behind < 3u; behind++)
	{
		if (!GoesOnAt(place + step * float(c_WidthStride / 2u * ((2u << behind) - 1u)), position, normal)) // Half a stride on, then three and seven
			return false;
	}
	return true;
}

// How far a plane goes on from a place on it, in steps of the most that is asked for (0 to c_WidthSteps).
uint GetReach(float2 place, float2 most, float3 position, float3 normal)
{
	float2 step = most / float(c_WidthSteps);
	uint reach = 0u;
	while (reach < c_WidthSteps && GoesOnPast(place + step * float(reach + c_WidthStride), step, position, normal))
		reach += c_WidthStride;
	for (uint finer = c_WidthStride >> 1; finer > 0u && reach < c_WidthSteps; finer >>= 1)
		reach += GoesOnAt(place + step * float(reach + finer), position, normal) ? finer : 0u;
	return reach;
}

// Where a way through a place starts so that it stays on the plane: a pixel at a face's edge is moved off it, for the way along that edge, rounded
// to pixels, runs over what lies beside it now and then. A floor's far strip at a wall's foot was taken for a narrow board. Not beside what
// stands before the face: the ways along its outline end at its parts in some frames and not in others, and the strip would flicker.
float2 GetInside(float2 place, float2 aside, float3 position, float3 normal)
{
	bool one = GoesOnAt(place + aside, position, normal);
	if (one == GoesOnAt(place - aside, position, normal))
		return place;
	float2 inward = one ? aside : -aside;
	int2 beside = int2(round(place - inward));
	if (any(beside < 0) || any(beside >= int2(u_Frame.ViewportSize.xy)))
		return place + inward;
	float depth = u_Depth.Load(int3(beside, 0)).r;
	float pixelWidth = (u_Frame.CameraForward.w > 0.5 ? 1.0 : length(position)) * 2.0 / (abs(u_Frame.Projection[1][1]) * u_Frame.ViewportSize.y);
	bool covered = depth > 0.0 && dot(GetViewPosition(beside, depth) - position, normal) > 4.0 * pixelWidth;
	return covered ? place : place + inward;
}

// Which way a direction on the surface runs in the picture, a pixel long.
float2 GetWayInPicture(float3 position, float3 direction)
{
	float2 way = u_Frame.CameraForward.w > 0.5 ? direction.xy : direction.xy * -position.z + position.xy * direction.z;
	way *= float2(u_Frame.Projection[0][0] * u_Frame.ViewportSize.x, -u_Frame.Projection[1][1] * u_Frame.ViewportSize.y);
	return way / max(length(way), 1.0e-6);
}

// The width is measured across the whole face through the pixel, level and upright along it, as the edges of nearly everything built run: all
// of a box's side then gets one answer. Two answers on one face show, for one finds a little less light than the other: along slanted lines a
// plain box had a square in its middle and patches in its corners.
//
// Seen from its edge, a face is a sliver in the picture, and both of those ways run along it: the underside of a roof's overhang, five pixels
// high and hundreds wide, was as wide as its roof wherever the ways' pixels stayed on it, in one of temporal anti-aliasing's offsets, and
// took the light of the wall behind it: a patch in the wall's color flashed there. Along its normal such a face is measured across the
// sliver. That says only whether the picture shows enough of it, never that it is a hair, and nothing of a face that is seen from the front,
// whose normal runs any way at all in the picture.
float GetFlatWidth(int2 pixel, float depth, float3 normal, float scale)
{
	float3 position = GetViewPosition(pixel, depth);
	float3 level = cross(mul(u_Frame.View, float4(0.0, 1.0, 0.0, 0.0)).xyz, normal);
	if (dot(level, level) < 1.0e-4) // The top of a thing: along the world's axes
		level = mul(u_Frame.View, float4(1.0, 0.0, 0.0, 0.0)).xyz;
	const float2 ways[3] = { GetWayInPicture(position, level), GetWayInPicture(position, cross(normal, level)), GetWayInPicture(position, normal) };
	float facing = abs(u_Frame.CameraForward.w > 0.5 ? normal.z : dot(normal, normalize(position)));
	uint least = c_WidthSteps;
	for (uint look = 0u; look < 3u; look++)
	{
		if (look == 2u && (facing >= c_EdgeOn.y || least <= uint(c_HairWidth))) // It would change nothing
			break;
		float2 most = ways[look] * (c_PictureWhole * scale);
		float2 from = look < 2u ? GetInside(float2(pixel), ways[1u - look] * 1.5, position, normal) : float2(pixel);
		uint reach = GetReach(from, most, position, normal);
		if (reach >= c_WidthSteps)
			continue;
		uint both = reach + GetReach(from, -most, position, normal);
		if (look == 2u)
			both = max(both, uint(c_HairWidth)) + uint(float(c_WidthSteps) * saturate((facing - c_EdgeOn.x) / (c_EdgeOn.y - c_EdgeOn.x)));
		least = min(least, both);
	}
	return float(least) * (c_PictureWhole / float(c_WidthSteps));
}

// From how wide a face on a pixel takes its light from the picture.
float GetLeastWidth(int2 pixel)
{
	static const uint c_Pattern[16] = { 0u, 8u, 2u, 10u, 12u, 4u, 14u, 6u, 3u, 11u, 1u, 9u, 15u, 7u, 13u, 5u };
	return lerp(c_PictureFrom, c_PictureWhole, (float(c_Pattern[(pixel.y & 3) * 4 + (pixel.x & 3)]) + 1.0) / 16.0);
}

// Which form the surface has around a pixel. Where it goes on flat its mirror rays make a picture without a grain, which the gather blurs. It
// may end or break at one side of the pixel, as a ramp does at a floor: only a surface that turns at both sides bends through it.
uint GetForm(int2 pixel, float depth, out float width)
{
	width = c_PictureWhole;
	static const int2 c_Around[4] = { int2(9, 3), int2(-9, -3), int2(-3, 9), int2(3, -9) }; // Opposite ones side by side
	float3 normal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);
	float4 surface = u_Surface.Load(int3(pixel, 0));
	if (IsBent(surface, normal))
		return c_CurvedForm;
	float scale = max(u_Frame.ViewportSize.y / 1080.0, 0.25);
	bool goesOn = false;
	bool turns = false;
	for (uint index = 0u; index < 4u; index++)
	{
		if (index == 2u)
		{
			if (turns && !goesOn)
				return c_CurvedForm;
			goesOn = false;
			turns = false;
		}
		int2 other = pixel + int2(round(float2(c_Around[index]) * scale));
		if (any(other < 0) || any(other >= int2(u_Frame.ViewportSize.xy)))
			continue;
		float3 otherNormal = OctahedralDecode(u_Normals.Load(int3(other, 0)).rg);
		float turn = length(normal - otherNormal);
		if (turn > 0.7)
			continue;
		float otherDepth = u_Depth.Load(int3(other, 0)).r;
		if (otherDepth <= 0.0)
			continue;
		// Turned a little and not far off its plane: the same surface, bent. Another one is no matter.
		float3 between = GetViewPosition(other, otherDepth) - GetViewPosition(pixel, depth);
		if (abs(dot(between, normal)) >= 0.5 * length(between))
			continue;
		if (turn >= 0.008)
			turns = true;
		else if (IsBent(u_Surface.Load(int3(other, 0)), otherNormal))
			return c_CurvedForm;
		else
			goesOn = true;
	}
	if (turns && !goesOn)
		return c_CurvedForm;
	if (HasLobeRays(surface.z))
		width = GetFlatWidth(pixel, depth, normal, scale);
	return width < c_HairWidth ? c_HairForm : c_FlatForm;
}

// How far a ray's start is moved off the thing that the surface ends at (view space). The ray tracing scene's levels of detail lie a little off
// what is drawn: a floor's pixel at a wall's foot may be inside the wall there, and its ray would leave through the wall's back.
float3 GetFootOffset(int2 pixel, float3 position, float3 direction, float offset, float pixelWidth)
{
	// The way into the wall leads over its pixels, as many away as the offset covers.
	float4 from = mul(u_Frame.Projection, float4(position, 1.0));
	float4 to = mul(u_Frame.Projection, float4(position + direction * pixelWidth, 1.0));
	if (from.w <= 0.0 || to.w <= 0.0)
		return float3(0.0);
	float2 toward = (NDCToUV(to.xy / to.w) - NDCToUV(from.xy / from.w)) * u_Frame.ViewportSize.xy;
	float across = min(offset / pixelWidth + 1.0, 12.0);
	int2 beside = pixel + int2(round(toward * (across / max(length(toward), 1.0e-4))));
	if (any(beside < 0) || any(beside >= int2(u_Frame.ViewportSize.xy)))
		return float3(0.0);
	float depth = u_Depth.Load(int3(beside, 0)).r;
	float3 normal = OctahedralDecode(u_Normals.Load(int3(beside, 0)).rg);
	if (depth <= 0.0 || dot(direction, normal) >= 0.0)
		return float3(0.0);
	float away = dot(position - GetViewPosition(beside, depth), normal);
	return away > -offset && away < 2.0 * offset ? normal * offset : float3(0.0);
}

// Whether planar reflections serve a pixel whole (Include/PlanarSurfaces.slang). Flat ones send the picture's rays all the same:
// it goes on there for the surface beside them, whose lobe reaches that far.
bool IsCovered(int2 pixel, float depth, float4 surface)
{
	if (u_Frame.ReflectionParams.x <= 1.0)
		return false;
	float3 geometricNormal = normalize(mul((float3x3)(u_Frame.InverseView), OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg)));
	return GetPlanesLeave(u_PlanarSurfaces[0], GetRelativePosition(pixel, depth), geometricNormal, GetMaterialRoughness(surface)) <= 0.0;
}

bool SendsRay(int2 pixel, float roughness, bool flat, bool covered)
{
	bool sparse = HasSparsePicture(roughness);
	if (covered) // Only wide lobes beside it reach far in
		return !(sparse || HasFinePicture()) || all((pixel & 1) == 0) || (HasFillRays(roughness) && SendsFillRay(pixel));
	if (!HasLobeRays(roughness))
		return true;
	if (!flat)
		return SendsLobeRay(pixel);
	return !sparse || all((pixel & 1) == 0) || SendsFillRay(pixel);
}

// A thread takes 2x2 pixels, which mostly lie on one flat surface or none: the first one's form is that of the others on its plane.
[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	float3x3 toWorld = (float3x3)(u_Frame.InverseView);
	bool orthographic = u_Frame.CameraForward.w > 0.5;
	float pixelSize = 2.0 / (abs(u_Frame.Projection[1][1]) * u_Frame.ViewportSize.y); // At a distance of one meter; at any without perspective
	bool tested = false;
	uint testedForm = c_CurvedForm;
	float testedWidth = 0.0;
	float3 testedPosition = float3(0.0);
	float3 testedNormal = float3(0.0);
	for (uint corner = 0u; corner < 4u; corner++)
	{
		int2 pixel = int2(dispatchID.xy) * 2 + int2(corner & 1u, corner >> 1);
		if (any(pixel >= int2(u_Frame.ViewportSize.xy)))
			continue;
		float depth = u_Depth.Load(int3(pixel, 0)).r;
		float4 surface = u_Surface.Load(int3(pixel, 0));
		bool reflects = depth > 0.0 && surface.w >= 0.0 && GetTracedShare(surface.z, u_Reflections) > 0.0;
		bool covered = reflects && IsCovered(pixel, depth, surface);
		float roughness = max(surface.z, c_MinReflectionRoughness);
		if (!reflects || (covered && !SendsRay(pixel, roughness, true, true)))
		{
			o_Traced[pixel] = float4(0.0);
			continue;
		}
		float3 position = GetViewPosition(pixel, depth);
		float3 geometricNormal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);
		bool isTested = tested && dot(geometricNormal, testedNormal) > 0.99999 && GetPlaneAgreement(position, geometricNormal, testedPosition, testedNormal) > 0.9;
		uint form = testedForm;
		float width = testedWidth;
		if (!isTested)
			form = GetForm(pixel, depth, width);
		bool fromPicture = form == c_FlatForm && width >= GetLeastWidth(pixel);
		bool lobe = HasLobeRays(roughness);
		bool both = form == c_FlatForm && lobe && !covered && width >= c_PictureFrom && width < c_PictureWhole;
		bool flat = both ? !SendsLobeRay(pixel) || SendsFillRay(pixel) : fromPicture; // By its ray
		if (!tested)
		{
			tested = true;
			testedForm = form;
			testedWidth = width;
			testedPosition = position;
			testedNormal = geometricNormal;
		}
		if ((covered && !flat) || form == c_HairForm)
		{
			o_Traced[pixel] = float4(0.0);
			continue;
		}
		if (!both && !SendsRay(pixel, roughness, flat, covered))
		{
			o_Traced[pixel] = float4(0.0, 0.0, 0.0, flat ? c_ServedByPicture : -1.0);
			continue;
		}
		float3 start = position;
		if (flat && HasStillPicture(roughness))
		{
			PicturePlane plane;
			plane.Normal = geometricNormal;
			plane.Offset = dot(geometricNormal, position);
			start = GetFlatRayStart(pixel, roughness, plane);
		}
		float3 normal = OctahedralDecode(surface.xy);
		float3 view = orthographic ? float3(0.0, 0.0, 1.0) : -normalize(start);
		float alpha = roughness * roughness;
		float rayAlpha = flat ? 0.0 : GetRayAlpha(roughness);
		int2 cell = flat ? ToFillCell(pixel) : ToRayCell(pixel);
		if (flat && HasFillRays(roughness) && SendsFillRay(pixel))
		{
			// About the triangle's normal, as the tile that gathers them has no other: about the bumps' they would leave another way wherever
			// the camera moves, and on a rough wall what they find would boil. One that goes into the surface is not sent (GetLightMasking
			// counts it for nothing either).
			normal = geometricNormal;
			float3 leaving = reflect(-view, GetReflectionHalfVector(GetReflectionSample(cell), normal, view, alpha));
			if (dot(leaving, geometricNormal) > c_LowestReflection)
				rayAlpha = alpha;
			else if (lobe && (both || HasSparsePicture(roughness)))
			{
				o_Traced[pixel] = float4(0.0, 0.0, 0.0, covered ? 0.0 : fromPicture ? c_ServedByPicture : -1.0);
				continue;
			}
		}
		bool picture = flat && rayAlpha == 0.0;
		if (picture && lobe) // The picture is the smooth surface's: the gather bends its look into it by the bumps
			normal = geometricNormal;
		float3 halfVector = GetReflectionHalfVector(GetReflectionSample(cell), normal, view, rayAlpha);
		float3 direction = GetReflectionDirection(halfVector, view, geometricNormal);
		float distance = length(position);
		float pixelWidth = orthographic ? pixelSize : distance * pixelSize;
		start += GetFootOffset(pixel, position, direction, GetRayStartOffset(distance, pixelWidth, u_Reflections.LevelError), pixelWidth);
		o_Traced[pixel] = float4(mul(toWorld, start - position), 1.0);
		float density = 0.0;
		if (picture)
			density = covered ? c_CoveredDensity : !fromPicture && lobe ? c_LobePictureDensity : 1.0;
		else if (flat)
			density = covered ? c_CoveredFillDensity : fromPicture ? c_FillDensity : c_LobeFillDensity;
		else if (rayAlpha > 0.0)
			density = min(GetLobeShare(saturate(dot(normal, halfVector)), rayAlpha), 0.97);
		uint ray = PackReflectionRay(direction, density);
		o_Rays[pixel] = lobe ? MarkFromPicture(ray, fromPicture) : ray;
	}
}
