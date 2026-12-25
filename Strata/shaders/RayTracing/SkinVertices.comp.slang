#include "Include/Common.slang"
#include "Include/Skinning.slang"

// Poses a skinned mesh's vertices into the geometry pool's static arena, where acceleration structures are built from them and
// rays read what they hit (VertexSkinning): the positions and attributes a mesh without a skin has, in the instance's local
// space, as Scene/MeshSkinned.vert poses them for the view. Needs no ray tracing itself.

struct VertexSkinParameters
{
	uint SourceVertex;      // The mesh's first vertex in the skinned arena
	uint DestinationVertex; // Where it goes in the static one
	uint VertexCount;
	uint Palette;           // Its first joint; ST_SKIN_BIND_POSE: the vertices as they are
};
[[vk::push_constant]] ConstantBuffer<VertexSkinParameters> u_Parameters;
#define ST_SKIN_BIND_POSE 0xFFFFFFFFu

// GeometryPool::c_PositionStride, c_AttributeStride (normal, tangent with its handedness, texture coordinates) and c_SkinStride
// (four 16-bit joints, four 16-bit weights)
#define ST_POSITION_STRIDE  12u
#define ST_ATTRIBUTE_STRIDE 36u
#define ST_SKIN_STRIDE      16u

ByteAddressBuffer u_Positions : register(t0);
ByteAddressBuffer u_Attributes : register(t1);
ByteAddressBuffer u_Skin : register(t2);
StructuredBuffer<JointMatrix> u_Joints : register(t3);
RWByteAddressBuffer o_Positions : register(u0);
RWByteAddressBuffer o_Attributes : register(u1);

// The unit vector along `direction`, or `fallback` where a joint scaled it away.
float3 NormalizeOr(float3 direction, float3 fallback)
{
	float squared = dot(direction, direction);
	return squared > 0.0 && !isinf(squared) ? direction / sqrt(squared) : fallback;
}

[numthreads(64, 1, 1)]
void main(uint3 globalID : SV_DispatchThreadID)
{
	uint index = globalID.x;
	if (index >= u_Parameters.VertexCount)
		return;
	uint source = u_Parameters.SourceVertex + index;
	uint attributes = source * ST_ATTRIBUTE_STRIDE;
	float3 position = asfloat(u_Positions.Load3(source * ST_POSITION_STRIDE));
	float3 normal = asfloat(u_Attributes.Load3(attributes));
	float4 tangent = asfloat(u_Attributes.Load4(attributes + 12u));
	uint2 texCoord = u_Attributes.Load2(attributes + 28u);
	if (u_Parameters.Palette != ST_SKIN_BIND_POSE)
	{
		uint4 packed = u_Skin.Load4(source * ST_SKIN_STRIDE);
		uint4 joints = uint4(packed.x & 0xFFFFu, packed.x >> 16u, packed.y & 0xFFFFu, packed.y >> 16u);
		// As the vertex input's 16-bit unsigned normalized format reads them
		float4 weights = float4(uint4(packed.z & 0xFFFFu, packed.z >> 16u, packed.w & 0xFFFFu, packed.w >> 16u)) / 65535.0;
		JointMatrix skin = BeginJoints();
		for (int influence = 0; influence < 4; influence++)
			AddJoint(skin, u_Joints[u_Parameters.Palette + joints[influence]], weights[influence]);
		position = SkinPosition(skin, position);
		normal = NormalizeOr(SkinNormal(skin, normal), normal);
		tangent.xyz = NormalizeOr(SkinDirection(skin, tangent.xyz), tangent.xyz);
		// A triangle may not come and go between a structure's build and its refits, as one with a corner that is not a number does.
		if (any(isnan(position)) || any(isinf(position)))
			position = float3(0.0, 0.0, 0.0);
	}
	uint destination = u_Parameters.DestinationVertex + index;
	o_Positions.Store3(destination * ST_POSITION_STRIDE, asuint(position));
	attributes = destination * ST_ATTRIBUTE_STRIDE;
	o_Attributes.Store3(attributes, asuint(normal));
	o_Attributes.Store4(attributes + 12u, asuint(tangent));
	o_Attributes.Store2(attributes + 28u, texCoord);
}
