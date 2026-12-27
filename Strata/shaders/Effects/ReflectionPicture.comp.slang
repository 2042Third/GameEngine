#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/ReflectionPicture.slang"
#include "Include/TracedReflections.slang"

// The levels of the picture that flat surfaces' mirror rays make together (SceneRenderer::TraceReflections, after
// Effects/TracedReflections.comp), a level a dispatch, each half the size of the one before: Effects/ReflectionPictureDownsample.comp
// (ST_DOWNSAMPLE) makes the others of the first. A texel shows one flat surface alone, the one that most of it belongs to, and says which:
// Effects/ReflectionGather.comp takes from it what lies on the plane it asks for.

#ifdef ST_DOWNSAMPLE
Texture2D<uint4> u_Above : register(t28); // The level before (PackPictureTexel)
#else
Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Traced : register(t25);
Texture2D<float4> u_Normals : register(t26);
Texture2D<uint> u_Rays : register(t27);
#endif
[vk::image_format("rgba32ui")] RWTexture2D<uint4> o_Picture : register(u0);
struct PictureParameters
{
	uint Level;
};
[[vk::push_constant]] ConstantBuffer<PictureParameters> u_Picture;

[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	int2 texel = int2(dispatchID.xy);
	uint width, height;
	o_Picture.GetDimensions(width, height);
	if (any(texel >= int2(width, height)))
		return;
	PictureTexel texels[4];
	float3 positions[4];
	for (uint corner = 0u; corner < 4u; corner++)
	{
		int2 at = texel * 2 + int2(corner & 1u, corner >> 1);
		texels[corner].Share = 0.0;
		positions[corner] = float3(0.0);
#ifdef ST_DOWNSAMPLE
		texels[corner] = UnpackPictureTexel(u_Above.Load(int3(at, 0)));
		if (texels[corner].Share <= 0.0)
			continue;
		positions[corner] = GetPicturePosition((float2(at) + 0.5) * float(1u << (u_Picture.Level - 1u)) * u_Frame.ViewportSize.zw, texels[corner].Plane);
#else
		if (any(at >= int2(u_Frame.ViewportSize.xy)))
			continue;
		float4 traced = u_Traced.Load(int3(at, 0));
		if (traced.a <= 0.0 || !IsPictureRay(u_Rays.Load(int3(at, 0))))
			continue;
		float4 position = mul(u_Frame.InverseProjection, float4(UVToNDC((float2(at) + 0.5) * u_Frame.ViewportSize.zw), u_Depth.Load(int3(at, 0)).r, 1.0));
		positions[corner] = position.xyz / position.w;
		texels[corner].Light = traced.rgb;
		texels[corner].Nearness = 1.0 / traced.a;
		texels[corner].Around = 1.0 / traced.a;
		texels[corner].Bright = 1.0;
		texels[corner].Share = 1.0;
		texels[corner].Plane.Normal = OctahedralDecode(u_Normals.Load(int3(at, 0)).rg);
		texels[corner].Plane.Offset = dot(texels[corner].Plane.Normal, positions[corner]);
#endif
	}
	// The plane that most of the texel shows: another's light would shine into its blur.
	float best = 0.0;
	float found = 0.0;
	uint chosen = 0u;
	for (uint index = 0u; index < 4u; index++)
	{
		if (texels[index].Share <= 0.0)
			continue;
		found += 1.0;
		float support = 0.0;
		for (uint other = 0u; other < 4u; other++)
			support += texels[other].Share > 0.0 ? texels[other].Share * GetPlaneAgreement(positions[index], texels[index].Plane.Normal, positions[other], texels[other].Plane.Normal) : 0.0;
		if (support > best * 1.001)
		{
			best = support;
			chosen = index;
		}
	}
	if (best <= 0.0)
	{
		o_Picture[texel] = uint4(0u);
		return;
	}
	PictureTexel mean;
	mean.Light = float3(0.0);
	mean.Nearness = 0.0;
	mean.Around = 0.0;
	mean.Plane = texels[chosen].Plane;
#ifdef ST_DOWNSAMPLE
	mean.Share = best * 0.25;
#else
	mean.Share = best / found; // Pixels without a ray of their own say nothing
#endif
	float lit = 0.0;
	float squares = 0.0;
	for (uint index = 0u; index < 4u; index++)
	{
		if (texels[index].Share <= 0.0)
			continue;
		float weight = texels[index].Share * GetPlaneAgreement(positions[chosen], texels[chosen].Plane.Normal, positions[index], texels[index].Plane.Normal);
		mean.Light += texels[index].Light * weight;
		float bright = weight * GetNearnessWeight(texels[index].Light);
		mean.Nearness += texels[index].Nearness * bright;
		lit += bright;
		mean.Around += texels[index].Around * texels[index].Around * weight;
		float luminance = dot(texels[index].Light, float3(0.2126, 0.7152, 0.0722));
		squares += luminance * luminance / texels[index].Bright * weight;
	}
	mean.Light /= best;
	mean.Nearness /= max(lit, 1.0e-12);
	mean.Around = sqrt(mean.Around / best);
	mean.Bright = GetBrightShare(dot(mean.Light, float3(0.2126, 0.7152, 0.0722)), squares / best);
	o_Picture[texel] = PackPictureTexel(mean);
}
