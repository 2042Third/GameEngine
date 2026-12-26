#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/PlanarSurfaces.slang"

// Lays the frame's screen-space reflections (premultiplied by their confidence, at any resolution) under its planar ones
// (Effects/PlanarSurfaces.comp), where the planes leave them room (GetPlaneClaim): the planes' share first, then what the trace found of
// what they do not claim; the forward pass gives what remains to the probes and the sky.
//
// Effects/PlanarSurfacesMergeTraced.comp (ST_TRACED_REFLECTIONS) lays traced reflections under them: those blur as rough surfaces do, so
// they also take what a plane leaves because the surface is rough (GetPlanesLeave).

Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Surface : register(t23); // The prepass's surface target: the shading normal, roughness, metallic
Texture2D<float4> u_Normals : register(t26); // The triangles' view-space normals (octahedral)
StructuredBuffer<PlanarSurfaceBuffer> u_PlanarSurfaces : register(t27);
Texture2D<float4> u_ScreenReflections : register(t28);
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Reflections : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	int2 pixel = int2(dispatchID.xy);
	if (any(pixel >= int2(u_Frame.ViewportSize.xy)))
		return;
	float4 planar = o_Reflections[pixel];
	if (planar.a >= 1.0)
		return;
	float2 uv = (float2(pixel) + 0.5) * u_Frame.ViewportSize.zw;
	float4 screen = u_ScreenReflections.SampleLevel(u_LinearClampSampler, uv, 0.0);
	float depth = u_Depth.Load(int3(pixel, 0)).r;
	if (screen.a <= 0.0 || depth <= 0.0)
		return;
	float4 relative = mul(u_Frame.InverseViewProjection, float4(UVToNDC(uv), depth, 1.0));
	float3 position = relative.xyz / relative.w;
	float3 geometricNormal = mul((float3x3)(u_Frame.InverseView), OctahedralDecode(u_Normals.Load(int3(pixel, 0)).xy));
	float roughness = GetMaterialRoughness(u_Surface.Load(int3(pixel, 0)));
#ifdef ST_TRACED_REFLECTIONS
	float left = GetPlanesLeave(u_PlanarSurfaces[0], position, geometricNormal, roughness);
#else
	float left = 1.0;
	uint count = min(u_PlanarSurfaces[0].PlaneCounts.x, ST_MAX_PLANAR_SURFACES);
	for (uint index = 0u; index < count; index++)
		left *= 1.0 - GetPlaneClaim(u_PlanarSurfaces[0].Planes[index], position, geometricNormal, roughness);
#endif
	o_Reflections[pixel] = planar + screen * left;
}
