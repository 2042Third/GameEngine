// Derived from XeGTAO (MIT, GameTechDev/XeGTAO a5b1686c): Source/Rendering/Shaders/XeGTAO.hlsli (XeGTAO_DepthMIPFilter,
// XeGTAO_PrefilterDepths16x16).
#include "Include/Common.slang"

#include "Include/Scene.slang"

// The prepass's depth with three coarser levels, for the samples ambient occlusion takes far from their pixel at High and
// Ultra (Effects/GTAO.comp with ST_AO_DEPTH_MIPS): neighboring pixels' far samples lie far apart in the full depth and miss
// the texture cache. Level 0 is the depth as it is, and a texel of each next level the average of the 2x2 below it that lie
// near the farthest of them. Nearer ones fade out over the effect's own radius at that depth, so an edge's texel belongs to the
// surface behind: no texel floats between two surfaces that do not occlude each other, where it would darken the one
// behind. The average is of device depths, which are linear across the screen on a plane: a texel on flat ground lies on
// the ground, at its own center, whatever the slant. A texel over background is background. One dispatch writes all four
// levels, a group 16x16 pixels of the depth. The texture's size is the viewport's rounded up to whole groups (what lies past
// the viewport repeats its last row and column).

Texture2D<float4> u_Depth : register(t8);
[vk::image_format("r32f")] RWTexture2D<float4> o_Level0 : register(u0);
[vk::image_format("r32f")] RWTexture2D<float4> o_Level1 : register(u1);
[vk::image_format("r32f")] RWTexture2D<float4> o_Level2 : register(u2);
[vk::image_format("r32f")] RWTexture2D<float4> o_Level3 : register(u3);

// RenderData::AOParameters, as Effects/GTAO.comp's.
struct AOParameters
{
	float Radius;
	float Intensity;
	uint SliceCount;
	uint StepsPerSide;
	float MinRadiusPixels;
	float MaxRadiusPixels;
	float ThinOccluderDecay;
	uint Padding;
};
[[vk::push_constant]] ConstantBuffer<AOParameters> u_AO;

static const int c_Group = 8; // Threads each way, of 2x2 pixels each
// How far a depth may lie in front of the farthest and still count whole, and where it counts no more, as fractions of the
// radius (XeGTAO's 0.75 of it with its falloff range of 0.615).
static const float c_FadeEnd = 0.75;
static const float c_FadeStart = 0.75 * (1.0 - 0.615);

groupshared float s_Level[c_Group * c_Group]; // The level written last, at the threads that wrote it

float LinearDepth(float depth)
{
	// Distance along the view axis; with reversed-Z, depth falls toward 0 with distance.
	float4 view = mul(u_Frame.InverseProjection, float4(0.0, 0.0, depth, 1.0));
	return -view.z / view.w;
}

float FilterDepths(float4 depths)
{
	float farthest = min(min(depths.x, depths.y), min(depths.z, depths.w));
	if (farthest <= 0.0) // Background (reversed-Z far plane)
		return 0.0;
	float distance = LinearDepth(farthest);
	// The effect's radius at that distance, kept within its fractions of the screen as GTAO.comp keeps it.
	float pixelsPerUnit = u_Frame.Projection[1][1] * 0.5 * u_Frame.ViewportSize.y;
	if (u_Frame.CameraForward.w < 0.5)
		pixelsPerUnit /= max(distance, 1e-4);
	float radius = clamp(u_AO.Radius * pixelsPerUnit, u_AO.MinRadiusPixels, u_AO.MaxRadiusPixels) / pixelsPerUnit;
	float4 nearer = distance - float4(LinearDepth(depths.x), LinearDepth(depths.y), LinearDepth(depths.z), LinearDepth(depths.w));
	float4 weights = clamp((c_FadeEnd * radius - nearer) / ((c_FadeEnd - c_FadeStart) * radius), 0.0, 1.0);
	return dot(weights, depths) / (weights.x + weights.y + weights.z + weights.w); // The farthest weighs 1
}

// The next level's texel from the 2x2 threads at `thread`, `step` apart, that hold the level below.
float FilterLevel(int2 thread, int step)
{
	int index = thread.y * c_Group + thread.x;
	return FilterDepths(float4(s_Level[index], s_Level[index + step], s_Level[index + step * c_Group], s_Level[index + step * c_Group + step]));
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID, uint3 groupThreadID : SV_GroupThreadID)
{
	int2 texel = int2(dispatchID.xy);
	int2 thread = int2(groupThreadID.xy);
	int index = thread.y * c_Group + thread.x;
	int2 pixel = texel * 2;
	int2 last = int2(u_Frame.ViewportSize.xy) - 1;
	float4 depths = float4(u_Depth.Load(int3(min(pixel, last), 0)).r, u_Depth.Load(int3(min(pixel + int2(1, 0), last), 0)).r,
		u_Depth.Load(int3(min(pixel + int2(0, 1), last), 0)).r, u_Depth.Load(int3(min(pixel + int2(1, 1), last), 0)).r);
	o_Level0[pixel] = float4(depths.x);
	o_Level0[pixel + int2(1, 0)] = float4(depths.y);
	o_Level0[pixel + int2(0, 1)] = float4(depths.z);
	o_Level0[pixel + int2(1, 1)] = float4(depths.w);
	float depth = FilterDepths(depths);
	o_Level1[texel] = float4(depth);
	s_Level[index] = depth;
	GroupMemoryBarrierWithGroupSync();

	if (all((thread & 1) == 0))
	{
		depth = FilterLevel(thread, 1);
		o_Level2[texel >> 1] = float4(depth);
		s_Level[index] = depth;
	}
	GroupMemoryBarrierWithGroupSync();

	if (all((thread & 3) == 0))
		o_Level3[texel >> 2] = float4(FilterLevel(thread, 2));
}
