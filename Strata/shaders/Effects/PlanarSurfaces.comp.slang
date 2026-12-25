#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/PlanarSurfaces.slang"

// Lays the frame's planar reflections on the surfaces that take them (SceneRenderer::ComposePlanarSurfaces), at full resolution:
// rgb the reflected luminance (pre-exposed) times the plane's weight, a the weight. The forward pass reads it in place of
// screen-space reflections (Forward.frag's u_ScreenReflections), which join it afterwards where the weight leaves room
// (Effects/PlanarSurfacesMerge.comp).
//
// What a plane shows at a surface: the surface's view ray reflected about the plane, bent by the surface's normal map, followed
// to where the picture's own depth says it meets something. A flat mirror's ray stays on one texel whatever that distance is; a
// ripple moves what is near the surface little and what is far more, as water does.

Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Surface : register(t23);  // The prepass's surface target: the shading normal, roughness, metallic
Texture2D<float4> u_Normals : register(t26);  // The triangles' view-space normals (octahedral)
StructuredBuffer<PlanarSurfaceBuffer> u_PlanarSurfaces : register(t27);
Texture2D<float4> u_MirrorColor0 : register(t28);
Texture2D<float4> u_MirrorColor1 : register(t29);
Texture2D<float4> u_MirrorColor2 : register(t30);
Texture2D<float4> u_MirrorColor3 : register(t31);
Texture2D<float4> u_MirrorDepth0 : register(t32);
Texture2D<float4> u_MirrorDepth1 : register(t33);
Texture2D<float4> u_MirrorDepth2 : register(t34);
Texture2D<float4> u_MirrorDepth3 : register(t35);
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Reflections : register(u0);

static const float c_SkyMeters = 1.0e6; // As far as a picture's sky is
static const uint c_DepthSteps = 2u;    // How often a ray's end is looked up again where the last look found it

float3 SampleMirror(uint index, float2 uv)
{
	switch (index)
	{
		case 0u: return u_MirrorColor0.SampleLevel(u_LinearClampSampler, uv, 0.0).rgb;
		case 1u: return u_MirrorColor1.SampleLevel(u_LinearClampSampler, uv, 0.0).rgb;
		case 2u: return u_MirrorColor2.SampleLevel(u_LinearClampSampler, uv, 0.0).rgb;
		default: return u_MirrorColor3.SampleLevel(u_LinearClampSampler, uv, 0.0).rgb;
	}
}

float LoadMirrorDepth(uint index, int2 texel)
{
	switch (index)
	{
		case 0u: return u_MirrorDepth0.Load(int3(texel, 0)).r;
		case 1u: return u_MirrorDepth1.Load(int3(texel, 0)).r;
		case 2u: return u_MirrorDepth2.Load(int3(texel, 0)).r;
		default: return u_MirrorDepth3.Load(int3(texel, 0)).r;
	}
}

// How far along the ray (meters) lies what the picture shows at a UV.
float GetMirroredDistance(uint index, PlanarSurfaceData plane, float2 uv, float3 position, float3 direction)
{
	float depth = LoadMirrorDepth(index, int2(uv * plane.Size.xy));
	return depth > 0.0 ? max(dot(GetMirroredPosition(plane, uv, depth) - position, direction), 0.0) : c_SkyMeters;
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	int2 pixel = int2(dispatchID.xy);
	int2 size = int2(u_Frame.ViewportSize.xy);
	if (any(pixel >= size))
		return;
	float4 reflection = float4(0.0);
	float depth = u_Depth.Load(int3(pixel, 0)).r;
	float4 surface = u_Surface.Load(int3(pixel, 0));
	if (depth > 0.0 && surface.z < 1.0)
	{
		float4 relative = mul(u_Frame.InverseViewProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
		float3 position = relative.xyz / relative.w;
		float3 view = u_Frame.CameraForward.w > 0.5 ? u_Frame.CameraForward.xyz : normalize(position);
		float3 geometricNormal = mul((float3x3)(u_Frame.InverseView), OctahedralDecode(u_Normals.Load(int3(pixel, 0)).xy));
		float3 shadingNormal = mul((float3x3)(u_Frame.InverseView), OctahedralDecode(surface.xy));
		uint count = min(u_PlanarSurfaces[0].PlaneCounts.x, ST_MAX_PLANAR_SURFACES);
		for (uint index = 0u; index < count; index++)
		{
			PlanarSurfaceData plane = u_PlanarSurfaces[0].Planes[index];
			float weight = GetPlaneWeight(plane, position, geometricNormal, surface.z);
			if (weight <= 0.0)
				continue;
			float3 direction = GetMirrorDirection(plane, view, GetMirrorNormal(plane, geometricNormal, shadingNormal));
			float2 uv = GetMirrorUV(plane, position);
			for (uint step = 0u; step < c_DepthSteps; step++)
				uv = GetMirrorUV(plane, position + direction * GetMirroredDistance(index, plane, uv, position, direction));
			reflection = lerp(reflection, float4(SampleMirror(index, uv), 1.0), weight);
		}
	}
	o_Reflections[pixel] = float4(SanitizeHDR(reflection.rgb), clamp(reflection.a, 0.0, 1.0));
}
