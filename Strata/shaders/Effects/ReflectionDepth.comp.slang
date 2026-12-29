#include "Include/Common.slang"

#include "Include/Scene.slang"

// The depths that the march of screen-space reflections (Effects/ScreenSpaceReflectionsSpatial.comp) looks at, made of the frame's:
//
// The depth buffer without what is too narrow to be drawn alike in every frame of temporal anti-aliasing, whose offset decides which pixels
// show the slit between two boards or a thin slat before a wall. A ray would meet a surface in some frames and go through it, or past the
// slat, in others, and what reflects it would flicker.
// - A gap a pixel or two wide, with one surface on both sides of it, is closed: the surface's depth stands in. A person sees such a slit in a
//   reflection as little as the frames can tell where it is.
// - A thing a pixel or two wide close before one surface lies on it: the surface's depth stands in. It still shows, for the picture that rays
//   read has it, about where it would. (One far before what is behind it stays, for its image there would lie elsewhere.)
// What is wider stays as it is: every frame shows that.
//
// And for every 8x8 pixels the depth from which on a ray's point lies in front of all of these (GetClearDepth of the nearest, the largest in
// reversed-Z): what the march asks before it looks at a pixel's own. A group is a cell; cells cut by the viewport's edge take what is there.
// Most cells hold nothing narrow: their pixels are not copied, and the march reads the frame's depth there, which is faster. Where the copy
// holds a cell, the cell's depth is negative.

#include "Include/ScreenReflectionDepth.slang"

Texture2D<float4> u_Depth : register(t22);
SamplerState u_PointClampSampler : register(s10);
[vk::image_format("r32f")] RWTexture2D<float4> o_Depth : register(u0);
[vk::image_format("r32f")] RWTexture2D<float4> o_ClearDepth : register(u1);

static const int c_Border = 2;
static const int c_Tile = c_NearestDepthCell + 2 * c_Border;

groupshared float s_Depth[c_Tile * c_Tile];
groupshared float s_Closed[c_NearestDepthCell * c_NearestDepthCell];
groupshared uint s_Changed; // Whether the cell holds something narrow
groupshared uint s_Nearest; // The bits of the largest depth: they order as the depths do, none of which is negative

// How much nearer than the surface behind it a narrow thing may be and be taken to lie on it, in thickness tolerances of that surface.
static const float c_OnSurface = 4.0;

// GetViewDistance's factors, read once a pixel: -(x * depth + y) / (z * depth + w).
float4 GetDistanceFactors()
{
	float4x4 rows = transpose(u_Frame.InverseProjection);
	return float4(rows[2].z, rows[3].z, rows[2].w, rows[3].w);
}

float3 GetViewDistances(float4 factors, float3 depths)
{
	return -(factors.x * depths + factors.y) / (factors.z * depths + factors.w);
}

// The depth that stands in for a pixel's along one axis, its own if none does: `near1` and `far1` are the pixels beside it on one side, `near2`
// and `far2` on the other. Nearly every pixel leaves by the first test: a surface goes on nearer on one side and farther on the other.
float GetDepthAround(float4 factors, float depth, float near1, float far1, float near2, float far2)
{
	bool gap = min(max(near1, far1), max(near2, far2)) > depth;
	if (!gap && max(min(near1, far1), min(near2, far2)) >= depth)
		return depth;
	// Something a pixel or two wide ends right beside the pixel on one side at least. Of the two ways the one whose worse side stands out more.
	float2 one;
	float2 other;
	if (gap)
	{
		one = float2(near1, max(near2, far2));
		other = float2(max(near1, far1), near2);
	}
	else
	{
		one = float2(near1, min(near2, far2));
		other = float2(min(near1, far1), near2);
	}
	float2 sides = gap ? (min(one.x, one.y) >= min(other.x, other.y) ? one : other) : (max(one.x, one.y) <= max(other.x, other.y) ? one : other);
	float nearest = max(sides.x, sides.y);
	float farthest = min(sides.x, sides.y);
	if (gap ? farthest <= depth : (nearest >= depth || farthest <= 0.0))
		return depth;
	// Of the two sides the one that differs less from the pixel's own.
	float around = gap ? farthest : nearest;
	float3 distances = GetViewDistances(factors, float3(around, gap ? nearest : farthest, max(depth, 1.0e-20)));
	float thickness = GetThickness(distances.x);
	if (abs(distances.x - distances.y) > thickness)
		return depth; // Two surfaces, not one
	float apart = depth > 0.0 ? abs(distances.z - distances.x) : c_SkyDistance;
	if (apart <= thickness || (!gap && apart > c_OnSurface * thickness))
		return depth; // A ray that meets the surface around meets this one too, or passes far behind it
	return around;
}

[numthreads(c_NearestDepthCell, c_NearestDepthCell, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID, uint3 localID : SV_GroupThreadID, uint3 groupID : SV_GroupID, uint localIndex : SV_GroupIndex)
{
	int2 size = int2(u_Frame.ViewportSize.xy);
	if (localIndex == 0u)
	{
		s_Nearest = 0u;
		s_Changed = 0u;
	}
	static const uint c_Quads = uint(c_Tile / 2);
	if (localIndex < c_Quads * c_Quads)
	{
		// The corner four pixels share: a gather returns those four, from the lower left on, counterclockwise.
		int2 first = 2 * int2(int(localIndex % c_Quads), int(localIndex / c_Quads));
		int2 corner = int2(groupID.xy) * c_NearestDepthCell - c_Border + first + 1;
		float4 depths = u_Depth.GatherRed(u_PointClampSampler, float2(corner) * u_Frame.ViewportSize.zw);
		int index = first.y * c_Tile + first.x;
		s_Depth[index] = depths.w;
		s_Depth[index + 1] = depths.z;
		s_Depth[index + c_Tile] = depths.x;
		s_Depth[index + c_Tile + 1] = depths.y;
	}
	GroupMemoryBarrierWithGroupSync();
	int2 pixel = int2(dispatchID.xy);
	if (all(pixel < size))
	{
		int center = (int(localID.y) + c_Border) * c_Tile + int(localID.x) + c_Border;
		float depth = s_Depth[center];
		float4 factors = GetDistanceFactors();
		float across = GetDepthAround(factors, depth, s_Depth[center - 1], s_Depth[center - 2], s_Depth[center + 1], s_Depth[center + 2]);
		float along = GetDepthAround(factors, depth, s_Depth[center - c_Tile], s_Depth[center - 2 * c_Tile], s_Depth[center + c_Tile], s_Depth[center + 2 * c_Tile]);
		float closed = across != depth ? across : along;
		s_Closed[localIndex] = closed;
		if (closed != depth)
			InterlockedOr(s_Changed, 1u);
		InterlockedMax(s_Nearest, asuint(closed));
	}
	GroupMemoryBarrierWithGroupSync();
	if (s_Changed != 0u && all(pixel < size))
		o_Depth[pixel] = float4(s_Closed[localIndex], 0.0, 0.0, 0.0);
	if (localIndex == 0u && all(int2(groupID.xy) < ImageSize(o_ClearDepth)))
	{
		float clear = GetClearDepth(asfloat(s_Nearest));
		o_ClearDepth[groupID.xy] = float4(s_Changed != 0u ? -clear : clear, 0.0, 0.0, 0.0);
	}
}
