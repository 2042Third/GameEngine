#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/TracedReflections.slang"

// The outdoor air along the traced reflections' rays (SceneRenderer::TraceReflections), after Effects/TracedReflections.comp in frames with
// haze or height fog: what a ray brought is dimmed by the air it came through, and the light that this air sends joins it, before the passes
// that make a surface's lobe of the rays. The air from the camera to the surface is the forward pass's. Rays go anywhere, so what holds for
// the path-traced view's holds here (Include/PathAir.slang): the haze is added up along each instead of read from the camera's volume, and
// rooms out of view keep the air out too.

float NextRandom()
{
	return 0.5; // The steps' middles: each ray stands for a pixel, and a place drawn anew would make it flicker
}

#include "Include/PathAir.slang"

Texture2D<float4> u_Depth : register(t93, space3);
Texture2D<uint> u_Rays : register(t94, space3); // PackReflectionRay
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Traced : register(u0, space3); // Effects/TracedReflections.comp's

static const uint c_ReflectionAirSteps = 2u; // Of the haze: rays end at the ray tracing scene's reach

void AddAir(int2 pixel)
{
	float4 traced = o_Traced[pixel];
	float4 relative = mul(u_Frame.InverseViewProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), u_Depth.Load(int3(pixel, 0)).r, 1.0));
	float3 position = relative.xyz / relative.w;
	float3 airStart;
	float3 view;
	GetFogRay(position, airStart, view);
	float density;
	float3 direction = normalize(mul((float3x3)(u_Frame.InverseView), UnpackReflectionRay(u_Rays.Load(int3(pixel, 0)), density)));
	float3 scattered = float3(0.0);
	float3 passing = float3(1.0);
	PassPathAir(position, direction, traced.a >= c_SkyDistance ? c_EndlessPath : traced.a, dot(position - airStart, view), c_ReflectionAirSteps, scattered, passing);
	o_Traced[pixel] = float4(SanitizeHDR(traced.rgb * passing + scattered * u_Frame.TemporalParams.y), traced.a);
}

// A thread takes 2x2 pixels, of which flat surfaces mostly send one ray, as the trace does.
[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	uint sent = 0u; // A bit per pixel that sent a ray
	[unroll]
	for (uint corner = 0u; corner < 4u; corner++)
	{
		int2 pixel = int2(dispatchID.xy) * 2 + int2(corner & 1u, corner >> 1);
		if (all(pixel < int2(u_Frame.ViewportSize.xy)) && o_Traced[pixel].a > 0.0)
			sent |= 1u << corner;
	}
	[loop]
	for (; sent != 0u; sent &= sent - 1u)
	{
		uint corner = firstbitlow(sent);
		AddAir(int2(dispatchID.xy) * 2 + int2(corner & 1u, corner >> 1));
	}
}
