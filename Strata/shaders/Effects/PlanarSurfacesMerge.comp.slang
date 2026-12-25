#include "Include/Common.slang"

// Lays the frame's screen-space reflections (premultiplied by their confidence, at any resolution) under its planar ones
// (Effects/PlanarSurfaces.comp), where a plane's weight leaves them room: the plane's share first, then what the trace found of the
// rest; the forward pass gives what remains to the probes and the sky.

Texture2D<float4> u_ScreenReflections : register(t22);
SamplerState u_LinearClampSampler : register(s8);
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Reflections : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	uint width;
	uint height;
	o_Reflections.GetDimensions(width, height);
	uint2 pixel = dispatchID.xy;
	if (pixel.x >= width || pixel.y >= height)
		return;
	float4 planar = o_Reflections[pixel];
	if (planar.a >= 1.0)
		return;
	float4 screen = u_ScreenReflections.SampleLevel(u_LinearClampSampler, (float2(pixel) + 0.5) / float2(width, height), 0.0);
	o_Reflections[pixel] = planar + screen * (1.0 - planar.a);
}
