#ifndef STRATA_REFLECTION_PICTURE_SLANG
#define STRATA_REFLECTION_PICTURE_SLANG

// What the levels of the mirror's picture hold (Effects/ReflectionPicture.comp writes them, ReflectionGather.comp reads them). Everything
// is in view space. A level's texel covers 2^level pixels each way, the first level 2x2.

#include "Include/Common.slang"
#include "Include/Scene.slang"

static const float c_PicturePlaneSharpness = 50.0; // As ReflectionResolve.comp's
static const int c_LeastPictureSize = 8;           // Of the first level (SceneRenderer::EnsureTracedReflectionResources): the fourth has a texel at least

// The last texel of a level.
int2 GetLastPictureTexel(uint level)
{
	return max((int2(u_Frame.ViewportSize.xy) + 1) / 2, int2(c_LeastPictureSize)) / (1 << int(level - 1u)) - 1;
}

// A flat piece of a surface: where a line of sight meets it says a texel's place without a depth of its own.
struct PicturePlane
{
	float3 Normal;
	float Offset; // dot(Normal, any of its points)
};

float3 GetPicturePosition(float2 uv, PicturePlane plane)
{
	float2 ndc = UVToNDC(uv);
	float4 near = mul(u_Frame.InverseProjection, float4(ndc, 1.0, 1.0));
	float4 far = mul(u_Frame.InverseProjection, float4(ndc, 0.01, 1.0));
	float3 from = near.xyz / near.w;
	float3 along = far.xyz / far.w - from;
	float facing = dot(plane.Normal, along);
	return from + along * ((plane.Offset - dot(plane.Normal, from)) / (abs(facing) > 1.0e-8 ? facing : 1.0e-8));
}

// How far two places belong to one flat surface: by the distance of one from the other's plane and by their normals.
float GetPlaneAgreement(float3 position, float3 normal, float3 otherPosition, float3 otherNormal)
{
	float3 between = otherPosition - position;
	float scale = max(-position.z, 1.0e-4) + length(between);
	return exp(-c_PicturePlaneSharpness * abs(dot(between, normal)) / scale) * exp2(-180.0 * max(1.0 - dot(normal, otherNormal), 0.0));
}

static const float c_SamePlane = 0.05; // GetPlaneAgreement of what one flat surface shows

// The pixel through which the view sees what lies in a direction from a flat surface, this far away, behind it: its mirror image. False:
// none, it is past the view's edge. Where that pixel shows the same surface, the mirror's picture holds what lies there.
bool GetImagePixel(float3 position, float3 geometricNormal, float3 direction, float reached, out int2 pixel)
{
	float3 image = direction - 2.0 * max(dot(direction, geometricNormal), 0.0) * geometricNormal;
	float4 clip = mul(u_Frame.Projection, float4(position + image * reached, 1.0));
	pixel = int2(0);
	if (clip.w <= 0.0 || any(abs(clip.xy) >= clip.w))
		return false;
	pixel = min(int2(NDCToUV(clip.xy / clip.w) * u_Frame.ViewportSize.xy), int2(u_Frame.ViewportSize.xy) - 1);
	return true;
}

// A texel of a level: 16 bytes, so that one read fetches all of it.
struct PictureTexel
{
	float3 Light;
	float Nearness; // 1 / the distance the light came from (the brighter, the more it counts)
	float Nearest;  // 1 / the distance of what is near in it (the mean of the fourth powers)
	float Share;    // How much of it belongs to its plane; 0: it holds nothing
	PicturePlane Plane;
};

// Three floats with a common exponent (E5B9G9R9): up to 65408.
uint PackPictureLight(float3 light)
{
	light = clamp(light, 0.0, 65408.0);
	float most = max(max(light.r, light.g), max(light.b, 1.0e-8));
	int exponent = max(int(floor(log2(most))), -16) + 1;
	float scale = exp2(float(9 - exponent));
	if (uint(floor(most * scale + 0.5)) >= 512u)
	{
		exponent++;
		scale *= 0.5;
	}
	uint3 mantissa = uint3(floor(light * scale + 0.5));
	return mantissa.r | (mantissa.g << 9) | (mantissa.b << 18) | (uint(exponent + 15) << 27);
}

float3 UnpackPictureLight(uint packed)
{
	return float3(float(packed & 511u), float((packed >> 9) & 511u), float((packed >> 18) & 511u)) * asfloat(((packed >> 27) + 103u) << 23); // 2^(exponent - 24)
}

uint PackNearness(float nearness)
{
	return uint(clamp((log2(max(nearness, 1.0e-6)) + 14.0) * 160.0, 0.0, 4095.0) + 0.5);
}

// Of a packed one, or a mean of several.
float GetNearness(float packed)
{
	return exp2(packed / 160.0 - 14.0);
}

float UnpackNearness(uint packed)
{
	return GetNearness(float(packed & 4095u));
}

uint4 PackPictureTexel(PictureTexel texel)
{
	uint2 normal = uint2(clamp(OctahedralEncode(texel.Plane.Normal) * 0.5 + 0.5, 0.0, 1.0) * 65535.0 + 0.5);
	uint share = uint(clamp(texel.Share, 0.0, 1.0) * 254.0 + 0.5) + 1u;
	return uint4(PackPictureLight(texel.Light), normal.x | (normal.y << 16), asuint(texel.Plane.Offset), share | (PackNearness(texel.Nearness) << 8) | (PackNearness(texel.Nearest) << 20));
}

PictureTexel UnpackPictureTexel(uint4 packed)
{
	PictureTexel texel;
	texel.Light = UnpackPictureLight(packed.x);
	texel.Plane.Normal = OctahedralDecode(float2(float(packed.y & 65535u), float(packed.y >> 16)) / 65535.0 * 2.0 - 1.0);
	texel.Plane.Offset = asfloat(packed.z);
	uint share = packed.w & 255u;
	texel.Share = share > 0u ? max(float(share - 1u), 1.0) / 254.0 : 0.0;
	texel.Nearness = UnpackNearness(packed.w >> 8);
	texel.Nearest = UnpackNearness(packed.w >> 20);
	return texel;
}

// How much a light's distance counts in a mean of several.
float GetNearnessWeight(float3 light)
{
	return dot(light, float3(0.2126, 0.7152, 0.0722)) + 1.0e-4;
}

#endif
