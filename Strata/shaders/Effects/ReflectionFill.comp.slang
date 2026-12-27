#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/ReflectionPicture.slang"
#include "Include/TracedReflections.slang"

// The mean light of the rays that rough flat surfaces send where their lobe leaves the picture of their mirror rays (SendsFillRay;
// Effects/ReflectionPicture.comp), past the screen's edge or behind other things, for every 16x16 pixels from the 32x32 around their middle
// (48x48 where half as many are sent: 64 rays or 72).
// Effects/ReflectionGather.comp takes it for the directions that the picture has nothing for.
//
// Writes rgb the light and a how many of the rays that is, over 64 (0: none).

Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Surface : register(t23); // xy: octahedral view-space normal (normal-mapped), z: roughness
Texture2D<float4> u_Traced : register(t25);
Texture2D<float4> u_Normals : register(t26);
Texture2D<uint> u_Rays : register(t27);
Texture2D<uint4> u_PictureLevels : register(t28);
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Fill : register(u0);

static const uint c_MostRays = 72u;
static const float c_MostOverOthers = 3.0; // As many times the others' mean a ray's light counts at most

// The sixteen of a tile's pixels that may send such a ray, or the eight (SendsFillRay).
int2 GetFillPixel(uint index)
{
	int2 cell = HasFinePicture() ? int2(int((index & 1u) * 2u + ((index >> 1) & 1u)), int(index >> 1)) : int2(int(index & 3u), int(index >> 2));
	return cell * c_FillSpacing + 1;
}

float3 GetViewPosition(int2 pixel, float depth)
{
	float4 position = mul(u_Frame.InverseProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	return position.xyz / position.w;
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	int2 tile = int2(dispatchID.xy);
	if (any(tile >= ImageSize(o_Fill)))
		return;
	if (any(tile > GetLastPictureTexel(4u))) // The last row and column of a view that its tiles do not divide: the gather does not ask for them
	{
		o_Fill[tile] = float4(0.0);
		return;
	}
	PictureTexel texel = UnpackPictureTexel(u_PictureLevels.Load(int3(tile, 3)));
	if (texel.Share <= 0.0)
	{
		o_Fill[tile] = float4(0.0);
		return;
	}
	float4 rays[c_MostRays]; // Their light and its weight
	uint count = 0u;
	int across = HasFinePicture() ? 3 : 2; // Tiles' widths
	uint inTile = HasFinePicture() ? 8u : 16u;
	uint candidates = uint(across * across) * inTile;
	float luminance = 0.0;
	float weight = 0.0;
	float3 center = GetPicturePosition((float2(tile) + 0.5) * 16.0 * u_Frame.ViewportSize.zw, texel.Plane);
	for (uint index = 0u; index < candidates; index++)
	{
		int from = int(index / inTile);
		int2 pixel = tile * 16 + 8 - across * 8 + int2(from % across, from / across) * 16 + GetFillPixel(index % inTile);
		if (any(pixel < 0) || any(pixel >= int2(u_Frame.ViewportSize.xy)))
			continue;
		float4 traced = u_Traced.Load(int3(pixel, 0));
		uint ray = u_Rays.Load(int3(pixel, 0));
		if (traced.a <= 0.0 || !IsFillRay(ray))
			continue;
		float3 position = GetViewPosition(pixel, u_Depth.Load(int3(pixel, 0)).r);
		float3 normal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);
		float density;
		float3 direction = UnpackReflectionRay(ray, density);
		int2 place;
		if (GetImagePixel(position, normal, direction, traced.a, place))
		{
			// It met something so near that the picture holds it: it would count twice.
			float placeDepth = u_Depth.Load(int3(place, 0)).r;
			if (placeDepth > 0.0 && GetPlaneAgreement(position, normal, GetViewPosition(place, placeDepth), OctahedralDecode(u_Normals.Load(int3(place, 0)).rg)) > c_SamePlane)
				continue;
		}
		float4 surface = u_Surface.Load(int3(pixel, 0));
		float own = GetPlaneAgreement(center, texel.Plane.Normal, position, normal) * GetLightMasking(saturate(dot(OctahedralDecode(surface.xy), direction)), surface.z * surface.z);
		rays[count++] = float4(traced.rgb, own);
		luminance += own * GetReflectedLuminance(traced.rgb);
		weight += own;
	}
	float3 sum = float3(0.0);
	for (uint index = 0u; index < count; index++)
	{
		// One ray that met something far brighter than all the others would stand as a spot: it counts as a few times their mean.
		float own = GetReflectedLuminance(rays[index].rgb);
		float others = (luminance - own * rays[index].w) / max(weight - rays[index].w, 1.0e-4);
		sum += rays[index].rgb * rays[index].w * min(1.0, c_MostOverOthers * others / max(own, 1.0e-6));
	}
	sum /= max(weight, 1.0e-6);
	o_Fill[tile] = float4(SanitizeHDR(sum), weight / 64.0);
}
