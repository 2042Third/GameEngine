#include "Include/Common.slang"

// A room probe's baked light by place (ReflectionProbeComponent::RoomLight, made by lighting.bakeProbes; the editor's
// ProbeBake::ComputeRoomLight writes its layout) into its slot of the renderer's volume (Include/ReflectionProbes.slang). The
// image holds irradiance over pi: a grid of points across the probe's box for the six directions along the box's axes, side by
// side along the width (+X, -X, +Y, -Y, +Z, -Z), the layers along the box's Z under each other, and a last layer that holds
// the box's center in every texel. The volume holds each point's difference from the center, which the probe's irradiance cube
// gives for every direction.

Texture2D<float4> u_Baked : register(t0);
[vk::image_format("rgba16f")] RWTexture3D<float4> o_Light : register(u0);

struct Parameters
{
	uint4 GridSlot; // xyz: the points along the box's axes (RenderData::c_RoomLightGrid), w: the probe's slot
};
[[vk::push_constant]] ConstantBuffer<Parameters> u_Parameters;

// A texel's light: a NaN or an infinity (a file made elsewhere) would reach the whole room.
float3 LoadLight(int2 texel)
{
	float3 light = u_Baked.Load(int3(texel, 0)).rgb;
	return clamp(select(isnan(light), float3(0.0), light), float3(0.0), float3(c_MaxHDRValue));
}

void st_Main()
{
	int3 grid = int3(u_Parameters.GridSlot.xyz);
	int3 texel = int3(st_GlobalInvocationID);
	float3 center = LoadLight(int2(texel.x, grid.z * grid.y));
	float3 light = LoadLight(int2(texel.x, texel.z * grid.y + texel.y));
	o_Light[int3(texel.xy, int(u_Parameters.GridSlot.w) * grid.z + texel.z)] = float4(light - center, 1.0);
}

// --- Entry point ---
[numthreads(8, 8, 4)]
void main(uint3 globalID : SV_DispatchThreadID, uint3 localID : SV_GroupThreadID, uint3 groupID : SV_GroupID, uint localIndex : SV_GroupIndex)
{
	st_GlobalInvocationID = globalID;
	st_LocalInvocationID = localID;
	st_WorkGroupID = groupID;
	st_LocalInvocationIndex = localIndex;
	st_Main();
}
