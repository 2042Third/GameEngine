#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/TracedReflections.slang"

// The last pass of the traced reflections (SceneRenderer::TraceReflections), after Effects/ReflectionResolveTraced.comp: where a surface's
// lobe is many pixels wide, the gather's few rays or directions and the pixels right around do not fill it, and the light of small bright
// things would stand in blots. Eight neighbors a few pixels away, by how wide the lobe is, level them. What is reflected sharply stays as it is.
//
// Writes the texture the forward pass reads at SRV 18: rgb the reflected light times its confidence, a the confidence.

Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Surface : register(t23); // xy: octahedral view-space normal (normal-mapped), z: roughness
Texture2D<float4> u_Resolved : register(t25); // ReflectionResolveTraced.comp's
Texture2D<float4> u_Normals : register(t26);
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Reflections : register(u0);
[[vk::push_constant]] ConstantBuffer<TracedReflectionParameters> u_Reflections;

static const float c_PlaneSharpness = 50.0; // As ReflectionResolve.comp's

float3 GetViewPosition(int2 pixel)
{
	float depth = max(u_Depth.Load(int3(pixel, 0)).r, 1.0e-7);
	float4 position = mul(u_Frame.InverseProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	return position.xyz / position.w;
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	int2 pixel = int2(dispatchID.xy);
	int2 size = int2(u_Frame.ViewportSize.xy);
	if (any(pixel >= size))
		return;
	float4 center = u_Resolved.Load(int3(pixel, 0));
	if (center.a <= 0.0)
	{
		o_Reflections[pixel] = float4(0.0);
		return;
	}
	float4 surface = u_Surface.Load(int3(pixel, 0));
	float roughness = max(surface.z, c_MinReflectionRoughness);
	float confidence = GetTracedShare(roughness, u_Reflections) * u_Reflections.Intensity;
	// Farther apart the wider the lobe is. Where it is wide the gather's rays cover eleven pixels: at most eight apart, nine gathers leave
	// no holes between them.
	bool picture = IsPictureWidth(center.a);
	float amount = (picture ? center.a - c_PictureWidth : center.a) * 0.5;
	int step = int(clamp(amount * 0.45 + 0.5, 1.0, picture ? 4.0 : 8.0));
	float ring = saturate(amount / 3.0);
	if (picture) // Even already but for the gather's patterns: at four pixels the kernel gives each of its four blocks the same weight
		ring = step > 1 || amount * 0.45 >= 1.0 ? 1.0 : 0.0;
	if (ring > 0.05)
	{
		float alpha = roughness * roughness;
		float3 position = GetViewPosition(pixel);
		float3 normal = OctahedralDecode(surface.xy);
		float3 geometricNormal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);
		float4 sum = float4(center.rgb, 1.0);
		for (int index = 0; index < 9; index++)
		{
			int2 offset = int2(index % 3, index / 3) - 1;
			int2 other = pixel + offset * step;
			if (index == 4 || any(other < 0) || any(other >= size))
				continue;
			float4 resolved = u_Resolved.Load(int3(other, 0));
			if (resolved.a <= 0.0 || IsPictureWidth(resolved.a) != picture)
				continue;
			float weight = ring * (picture ? 1.0 / float(1 << (abs(offset.x) + abs(offset.y))) : 1.0);
			float3 otherSurface = u_Surface.Load(int3(other, 0)).xyz;
			if (picture)
			{
				// Only as far as its own lobe is wide and as rough as it is: a sharp thing's edge or a puddle's glint would stand here again.
				float otherAlpha = max(otherSurface.z, c_MinReflectionRoughness) * max(otherSurface.z, c_MinReflectionRoughness);
				weight *= saturate(2.0 * (resolved.a - c_PictureWidth) / (float(step) * length(float2(offset))) - 0.5) * min(otherAlpha * otherAlpha / (alpha * alpha), 1.0);
			}
			weight *= exp(-c_PlaneSharpness * abs(dot(GetViewPosition(other) - position, geometricNormal)) / max(-position.z, 1.0e-4));
			weight *= GetLobeShare(saturate(dot(normal, OctahedralDecode(otherSurface.xy))), alpha);
			sum += float4(resolved.rgb, 1.0) * weight;
		}
		center.rgb = sum.rgb / sum.a;
	}
	o_Reflections[pixel] = float4(SanitizeHDR(picture ? center.rgb : GiveBrightBack(center.rgb, c_ReflectionKnee)) * confidence, confidence);
}
