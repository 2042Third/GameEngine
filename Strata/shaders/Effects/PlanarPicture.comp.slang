#include "Include/Common.slang"

#include "Include/Scene.slang"
#ifndef ST_DOWNSAMPLE
#include "Include/PlanarPicture.slang"
#endif

// The levels of a plane's picture that rough surfaces read (SceneRenderer::ComposePlanarSurfaces; Effects/PlanarSurfaces.comp), a level
// a dispatch, each half the size of the one before and about twice as blurred, the first from the picture itself. Only what belongs to the
// mirror counts (IsPictureSeen), so both targets hold sums over what was seen and in their alpha the share that was: o_Light the reflected
// luminance (pre-exposed), o_Nearness the sixth and seventh power of how near it is (GetNearness) and that itself, which say how far a blur
// spreads there (GetWideDistances in Effects/PlanarSurfaces.comp).
//
// With ST_DOWNSAMPLE (registered as Effects/PlanarPictureDownsample.comp) a level comes from the one above, through a filter four of its
// texels wide: that of two, twice as fast, would show its texels in the wide blurs.

#ifndef ST_DOWNSAMPLE
struct PlanarPictureParameters
{
	uint Plane; // The plane's place in u_PlanarSurfaces
};
[[vk::push_constant]] ConstantBuffer<PlanarPictureParameters> u_Picture;
#endif

[vk::image_format("rgba16f")] RWTexture2D<float4> o_Light : register(u0);
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Nearness : register(u1);
#ifdef ST_DOWNSAMPLE
Texture2D<float4> u_LightAbove : register(t28);
Texture2D<float4> u_NearnessAbove : register(t32);
#else
StructuredBuffer<PlanarSurfaceBuffer> u_PlanarSurfaces : register(t27);
Texture2D<float4> u_MirrorColor : register(t28);
Texture2D<float4> u_MirrorDepth : register(t32);
#endif

[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	int2 texel = int2(dispatchID.xy);
	int2 size = ImageSize(o_Light);
	if (any(texel >= size))
		return;
	float4 light = float4(0.0);
	float4 nearness = float4(0.0);
#ifdef ST_DOWNSAMPLE
	// 1, 3, 3, 1 along each axis: four bilinear reads.
	float2 step = 0.75 / float2(TextureSize(u_LightAbove, 0));
	float2 uv = (float2(texel) + 0.5) / float2(size);
	for (uint corner = 0u; corner < 4u; corner++)
	{
		float2 at = uv + step * float2((corner & 1u) != 0u ? 1.0 : -1.0, (corner & 2u) != 0u ? 1.0 : -1.0);
		light += u_LightAbove.SampleLevel(u_LinearClampSampler, at, 0.0) * 0.25;
		nearness += u_NearnessAbove.SampleLevel(u_LinearClampSampler, at, 0.0) * 0.25;
	}
#else
	PlanarSurfaceData plane = u_PlanarSurfaces[0].Planes[u_Picture.Plane];
	int2 last = int2(plane.Size.xy) - 1;
	for (uint corner = 0u; corner < 4u; corner++)
	{
		int2 at = min(texel * 2 + int2(corner & 1u, corner >> 1), last); // A picture of odd size has no texel after its last
		float2 uv = (float2(at) + 0.5) * plane.Size.zw;
		PictureSight sight = GetPictureSight(plane, uv);
		float distance = GetPictureDistance(plane, sight, uv, u_MirrorDepth.Load(int3(at, 0)).r);
		if (!IsPictureSeen(plane, sight, distance))
			continue;
		light += float4(u_MirrorColor.Load(int3(at, 0)).rgb, 1.0) * 0.25;
		float here = distance > 0.0 ? GetNearness(sight, distance) : 0.0;
		float sixth = here * here * here * here * here * here;
		nearness += float4(sixth, sixth * here, here, 1.0) * 0.25;
	}
#endif
	o_Light[texel] = float4(SanitizeHDR(light.rgb), light.a);
	o_Nearness[texel] = nearness;
}
