#include "Include/Common.slang"

#include "Include/Scene.slang"

// What the march of spatial screen-space reflections (Effects/ScreenSpaceReflectionsSpatial.comp) asks before it looks at a pixel's own
// depth: for every 8x8 pixels the depth from which on a ray's point lies in front of all of them (GetClearDepth of their nearest
// one: the largest, reversed-Z). A texel a thread; cells cut by the viewport's edge take the edge's texels again.

#include "Include/ScreenReflectionDepth.slang"

Texture2D<float4> u_Depth : register(t22);
SamplerState u_PointClampSampler : register(s10);
[vk::image_format("r32f")] RWTexture2D<float4> o_ClearDepth : register(u0);

void st_Main()
{
	int2 cell = int2(st_GlobalInvocationID.xy);
	int2 cells = ImageSize(o_ClearDepth);
	if (cell.x >= cells.x || cell.y >= cells.y)
		return;
	float2 texel = 1.0 / float2(TextureSize(u_Depth, 0).xy);
	float nearest = 0.0;
	for (int y = 0; y < c_NearestDepthCell / 2; y++)
	{
		for (int x = 0; x < c_NearestDepthCell / 2; x++)
		{
			// The corner four pixels share: each gather returns those four.
			float4 depths = u_Depth.GatherRed(u_PointClampSampler, float2(cell * c_NearestDepthCell + int2(x, y) * 2 + 1) * texel);
			nearest = max(nearest, max(max(depths.x, depths.y), max(depths.z, depths.w)));
		}
	}
	o_ClearDepth[cell] = float4(GetClearDepth(nearest), 0.0, 0.0, 0.0);
}

// --- Entry point ---
[numthreads(8, 8, 1)]
void main(uint3 globalID : SV_DispatchThreadID, uint3 localID : SV_GroupThreadID, uint3 groupID : SV_GroupID, uint localIndex : SV_GroupIndex)
{
	st_GlobalInvocationID = globalID;
	st_LocalInvocationID = localID;
	st_WorkGroupID = groupID;
	st_LocalInvocationIndex = localIndex;
	st_Main();
}
