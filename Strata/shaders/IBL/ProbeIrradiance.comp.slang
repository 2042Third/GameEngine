#include "Include/Common.slang"

#include "Include/IBL.slang"

// A reflection probe's irradiance cube: for each texel of the slot's small cube (OutputSize across), the irradiance over pi a
// surface facing the texel's direction receives from the capture, integrated over every texel of a level of the cube the
// capture was converted into (SourceSize across) by brute force, each weighted by its solid angle and clamped cosine. The sum
// is divided by the cosines' own sum (pi up to the texels' discretization), so a uniform capture gives itself exactly (the
// white furnace). Spherical harmonics of bands 0 to 2 cannot hold a capture whose light comes through a small window: they
// rang 1 to 1.5 stops over the truth on the surfaces facing away from it (DeveloperGuide "Reflections", probe irradiance).
// A work group per output texel (OutputSize x OutputSize x 6 groups).

#define ST_GROUP_SIZE 64u

Texture2DArray<float4> u_Source : register(t0);
[vk::image_format("rgba16f")] RWTexture2DArray<float4> o_Irradiance : register(u0); // The slot's six faces

struct Parameters
{
	uint SourceSize;
	uint OutputSize;
	uint Padding0;
	uint Padding1;
};
[[vk::push_constant]] ConstantBuffer<Parameters> u_Parameters;

groupshared float4 s_Sums[ST_GROUP_SIZE];

// The direction through a texel's center of cube face `face` (+X, -X, +Y, -Y, +Z, -Z), unnormalized, as IBL.slang lays faces out.
float3 FaceDirection(float2 st, uint face)
{
	switch (face)
	{
		case 0u: return float3(1.0, -st.y, -st.x);
		case 1u: return float3(-1.0, -st.y, st.x);
		case 2u: return float3(st.x, 1.0, st.y);
		case 3u: return float3(st.x, -1.0, -st.y);
		case 4u: return float3(st.x, -st.y, 1.0);
		default: return float3(-st.x, -st.y, -1.0);
	}
}

void st_Main()
{
	uint thread = st_LocalInvocationIndex;
	uint3 output = st_WorkGroupID;
	float3 normal = CubeTexelDirection(output.xy, output.z, u_Parameters.OutputSize);
	uint size = u_Parameters.SourceSize;
	uint texels = size * size * 6u;
	// rgb: the radiance times the solid angle and the cosine, w: the solid angle times the cosine.
	float4 sum = float4(0.0);
	for (uint texel = thread; texel < texels; texel += ST_GROUP_SIZE)
	{
		uint face = texel / (size * size);
		uint inFace = texel - face * size * size;
		uint2 xy = uint2(inFace % size, inFace / size);
		float2 st = (float2(xy) + 0.5) / float(size) * 2.0 - 1.0;
		float3 direction = FaceDirection(st, face);
		float distanceSquared = dot(direction, direction);
		float inverseDistance = 1.0 / sqrt(distanceSquared);
		float cosine = dot(normal, direction) * inverseDistance;
		if (cosine <= 0.0)
			continue;
		// The texel's solid angle: its area on the face over the cube of its distance from the center.
		float solidAngle = (4.0 / float(size * size)) * inverseDistance / distanceSquared;
		float weight = cosine * solidAngle;
		sum += float4(u_Source.Load(int4(int3(xy, face), 0)).rgb * weight, weight);
	}
	s_Sums[thread] = sum;
	GroupMemoryBarrierWithGroupSync();
	for (uint stride = ST_GROUP_SIZE / 2u; stride > 0u; stride /= 2u)
	{
		if (thread < stride)
			s_Sums[thread] += s_Sums[thread + stride];
		GroupMemoryBarrierWithGroupSync();
	}
	if (thread == 0u)
	{
		float4 total = s_Sums[0];
		o_Irradiance[int3(int2(output.xy), int(output.z))] = float4(total.rgb / max(total.w, 1e-6), 1.0);
	}
}

// --- Entry point ---
[numthreads(64, 1, 1)]
void main(uint3 globalID : SV_DispatchThreadID, uint3 localID : SV_GroupThreadID, uint3 groupID : SV_GroupID, uint localIndex : SV_GroupIndex)
{
	st_GlobalInvocationID = globalID;
	st_LocalInvocationID = localID;
	st_WorkGroupID = groupID;
	st_LocalInvocationIndex = localIndex;
	st_Main();
}
