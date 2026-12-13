#include "Include/Common.slang"

#include "Include/IBL.slang"

// A reflection probe's irradiance cube: for each texel of the slot's small cube (OutputSize across), the irradiance over pi a
// surface facing the texel's direction receives from the capture, integrated over every texel of a level of the cube the
// capture was converted into (SourceSize across) by brute force, each weighted by its solid angle and clamped cosine. Each
// sum is divided by the cosines' own sum (pi up to the texels' discretization), so a uniform capture gives itself exactly
// (the white furnace). Spherical harmonics of bands 0 to 2 cannot hold a capture whose light comes through a small window:
// they rang 1 to 1.5 stops over the truth on the surfaces facing away from it (DeveloperGuide "Reflections", probe
// irradiance).
// The texel stores a quadratic B-spline coefficient, not the irradiance itself: EvaluateProbeIrradiance
// (Include/ReflectionProbes.slang) reconstructs with the B-spline, whose slope is continuous (bilinear filtering creased
// smooth curved surfaces at every texel along a window's terminator), and the B-spline blurs: at a texel's center it weighs
// the texel 3/4 and each neighbor along an axis 1/8. So the texel holds E - (E_left + E_right + E_up + E_down - 4 E) / 8, the
// irradiance E at its direction and at its four neighbors' (the face's grid extended past its edges), which undoes that
// blur to second order: the axes, which walls, floors and ceilings face, read the integral itself again.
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

// The center's sums and its four neighbors' (rgb: the radiance times the solid angle and the cosine, w: the solid angle
// times the cosine).
#define ST_DIRECTIONS 5u
groupshared float4 s_Sums[ST_DIRECTIONS][ST_GROUP_SIZE];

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
	float outputSize = float(u_Parameters.OutputSize);
	// The texel's center and its neighbors' on the face's plane (st in [-1, 1] on the face; past it for the edge texels'
	// neighbors, as the B-spline's taps reach there).
	float2 st = (float2(output.xy) + 0.5) / outputSize * 2.0 - 1.0;
	float spacing = 2.0 / outputSize;
	float3 normals[ST_DIRECTIONS];
	normals[0] = normalize(FaceDirection(st, output.z));
	normals[1] = normalize(FaceDirection(st - float2(spacing, 0.0), output.z));
	normals[2] = normalize(FaceDirection(st + float2(spacing, 0.0), output.z));
	normals[3] = normalize(FaceDirection(st - float2(0.0, spacing), output.z));
	normals[4] = normalize(FaceDirection(st + float2(0.0, spacing), output.z));
	uint size = u_Parameters.SourceSize;
	uint texels = size * size * 6u;
	float4 sums[ST_DIRECTIONS];
	for (uint direction = 0u; direction < ST_DIRECTIONS; direction++)
		sums[direction] = float4(0.0);
	for (uint texel = thread; texel < texels; texel += ST_GROUP_SIZE)
	{
		uint face = texel / (size * size);
		uint inFace = texel - face * size * size;
		uint2 xy = uint2(inFace % size, inFace / size);
		float2 sourceST = (float2(xy) + 0.5) / float(size) * 2.0 - 1.0;
		float3 toTexel = FaceDirection(sourceST, face);
		float distanceSquared = dot(toTexel, toTexel);
		float inverseDistance = 1.0 / sqrt(distanceSquared);
		float3 unit = toTexel * inverseDistance;
		// The texel's solid angle: its area on the face over the cube of its distance from the center.
		float solidAngle = (4.0 / float(size * size)) * inverseDistance / distanceSquared;
		float3 radiance = float3(0.0);
		bool loaded = false;
		for (uint direction = 0u; direction < ST_DIRECTIONS; direction++)
		{
			float cosine = dot(normals[direction], unit);
			if (cosine <= 0.0)
				continue;
			if (!loaded)
			{
				radiance = u_Source.Load(int4(int3(xy, face), 0)).rgb;
				loaded = true;
			}
			float weight = cosine * solidAngle;
			sums[direction] += float4(radiance * weight, weight);
		}
	}
	for (uint direction = 0u; direction < ST_DIRECTIONS; direction++)
		s_Sums[direction][thread] = sums[direction];
	GroupMemoryBarrierWithGroupSync();
	for (uint stride = ST_GROUP_SIZE / 2u; stride > 0u; stride /= 2u)
	{
		if (thread < stride)
		{
			for (uint direction = 0u; direction < ST_DIRECTIONS; direction++)
				s_Sums[direction][thread] += s_Sums[direction][thread + stride];
		}
		GroupMemoryBarrierWithGroupSync();
	}
	if (thread == 0u)
	{
		float3 irradiance[ST_DIRECTIONS];
		for (uint direction = 0u; direction < ST_DIRECTIONS; direction++)
		{
			float4 total = s_Sums[direction][0];
			irradiance[direction] = total.rgb / max(total.w, 1e-6);
		}
		float3 neighbors = irradiance[1] + irradiance[2] + irradiance[3] + irradiance[4];
		float3 coefficient = irradiance[0] - (neighbors - 4.0 * irradiance[0]) * 0.125;
		// As SanitizeHDR, but keeping the sign: a NaN or an infinity in the capture would otherwise reach every texel facing
		// it, and a coefficient may dip below zero beside a source much sharper than a texel (the reconstruction clamps its
		// result at zero instead).
		coefficient = select(isnan(coefficient), float3(0.0), coefficient);
		o_Irradiance[int3(int2(output.xy), int(output.z))] = float4(clamp(coefficient, float3(-c_MaxHDRValue), float3(c_MaxHDRValue)), 1.0);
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
