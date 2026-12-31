#ifndef STRATA_REFLECTION_PICTURE_SLANG
#define STRATA_REFLECTION_PICTURE_SLANG

// What the levels of the mirror's picture hold (Effects/ReflectionPicture.comp writes them, ReflectionGather.comp reads them). Everything
// is in view space. A level's texel covers 2^level pixels each way, the first level 2x2.

#include "Include/Common.slang"
#include "Include/Scene.slang"
#include "Include/TracedReflections.slang"

static const float c_PicturePlaneSharpness = 50.0; // As ReflectionResolve.comp's
static const int c_LeastPictureSize = 8;           // Of the first level (SceneRenderer::EnsureTracedReflectionResources): the fourth has a texel at least
// How many pixels wide the lobe of something far is, up to where its places are laid by how near things are; from twice it on they are laid
// the same way whatever stands there, which holds the picture still. Lobes of the mirror's rays, which are less wide in all, turn sooner.
static const float c_NarrowLobe = 12.0;
static const float c_NarrowMirrorLobe = 8.0;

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

// How many pixels wide the lobe of something far is.
float GetFarLobeWidth(float roughness)
{
	return roughness * roughness * u_Frame.ViewportSize.y * (u_Frame.CameraForward.w > 0.5 ? 1.0 : 0.5 * abs(u_Frame.Projection[1][1]));
}

// Whether a flat surface's rays leave from the pixels' middles whatever temporal anti-aliasing's offset is. Narrower lobes of the mirror's
// rays keep the offset, which smooths the edges of what is seen in them.
bool HasStillPicture(float roughness)
{
	return HasLobeRays(roughness) || GetFarLobeWidth(roughness) > c_NarrowMirrorLobe;
}

// Where the ray of a rough flat surface's pixel leaves: from the pixel's middle whatever temporal anti-aliasing's offset is. A lamp that is
// no larger than a pixel would else come and go with it, and the pool of light that the gather makes of it would flicker.
//
// Each is moved a little by its row and column: a lamp two pixels wide meets then as many of a grid's rays wherever it lies, instead of two
// columns or three. Not upward, where the floor may end at a wall.
float3 GetFlatRayStart(int2 pixel, float roughness, PicturePlane plane)
{
	int spacing = HasSparsePicture(roughness) ? 2 : 1;
	float2 aside = float(spacing) * frac(float2((pixel / spacing).yx) * 0.61803399) - float2(0.5, 0.0);
	return GetPicturePosition((float2(pixel) + 0.5 + aside) * u_Frame.ViewportSize.zw + float2(0.5, -0.5) * u_Frame.JitterParams.xy, plane);
}

// How far two places belong to one flat surface: by the distance of one from the other's plane and by their normals.
float GetPlaneAgreement(float3 position, float3 normal, float3 otherPosition, float3 otherNormal)
{
	float3 between = otherPosition - position;
	float scale = max(-position.z, 1.0e-4) + length(between);
	return exp(-c_PicturePlaneSharpness * abs(dot(between, normal)) / scale) * exp2(-180.0 * max(1.0 - dot(normal, otherNormal), 0.0));
}

static const float c_SamePlane = 0.05; // GetPlaneAgreement of what one flat surface shows

// A texel of a level: 16 bytes, so that one read fetches all of it.
struct PictureTexel
{
	float3 Light;
	float Nearness; // 1 / the distance the light came from (the brighter, the more it counts)
	float Around;   // 1 / the distance of all of it, the near a little more (the mean of the squares)
	float Bright;   // How large a part of it the bright is that most of the light comes from (GetBrightShare)
	float Share;    // How much of it belongs to its plane; 0: it holds nothing
	PicturePlane Plane;
};

uint PackNearness(float nearness)
{
	return uint(clamp((log2(max(nearness, 1.0e-6)) + 14.0) * 160.0, 0.0, 4095.0) + 0.5);
}

// Of a packed one, or a mean of several.
float4 GetNearnessOctaves(float4 packed)
{
	return packed / 160.0 - 14.0;
}

float GetNearness(float packed)
{
	return exp2(GetNearnessOctaves(float4(packed)).x);
}

float UnpackNearness(uint packed)
{
	return GetNearness(float(packed & 4095u));
}

// How large a part of a place the bright in it is: all of it where it is even, little where a lamp stands in the dark.
float GetBrightShare(float meanLuminance, float meanSquare)
{
	return meanSquare > 1.0e-12 ? saturate(meanLuminance * meanLuminance / meanSquare) : 1.0;
}

// A normal and a part of 0 to 1 (GetBrightShare) in 32 bits: finer the smaller it is, never 0.
uint PackPictureNormal(float3 normal, float share)
{
	uint2 packed = uint2(clamp(OctahedralEncode(normal) * 0.5 + 0.5, 0.0, 1.0) * 8191.0 + 0.5);
	return packed.x | (packed.y << 13) | (uint(clamp(sqrt(share) * 63.0 + 0.5, 1.0, 63.0)) << 26);
}

float3 UnpackPictureNormal(uint packed, out float share)
{
	float root = float(packed >> 26) / 63.0;
	share = root * root;
	return OctahedralDecode(float2(float(packed & 8191u), float((packed >> 13) & 8191u)) / 8191.0 * 2.0 - 1.0);
}

uint4 PackPictureTexel(PictureTexel texel)
{
	uint share = uint(clamp(texel.Share, 0.0, 1.0) * 254.0 + 0.5) + 1u;
	return uint4(PackPictureLight(texel.Light), PackPictureNormal(texel.Plane.Normal, texel.Bright), asuint(texel.Plane.Offset), share | (PackNearness(texel.Nearness) << 8) | (PackNearness(texel.Around) << 20));
}

PictureTexel UnpackPictureTexel(uint4 packed)
{
	PictureTexel texel;
	texel.Light = UnpackPictureLight(packed.x);
	texel.Plane.Normal = UnpackPictureNormal(packed.y, texel.Bright);
	texel.Plane.Offset = asfloat(packed.z);
	uint share = packed.w & 255u;
	texel.Share = share > 0u ? max(float(share - 1u), 1.0) / 254.0 : 0.0;
	texel.Nearness = UnpackNearness(packed.w >> 8);
	texel.Around = UnpackNearness(packed.w >> 20);
	return texel;
}

// A ray of a surface's lobe that met something the picture does not hold (Effects/ReflectionFill.comp).
struct MissingRay
{
	float3 Light;
	float3 End;    // Where, in view space
	float Density; // How densely such rays are drawn toward it: the lobe's share there over alpha^2 and the distance's square
};

uint4 PackMissingRay(MissingRay ray)
{
	return uint4(PackPictureLight(ray.Light), PackHalf2x16(ray.End.xy), PackHalf2x16(float2(ray.End.z, 0.0)), asuint(ray.Density));
}

MissingRay UnpackMissingRay(uint4 packed)
{
	MissingRay ray;
	ray.Light = UnpackPictureLight(packed.x);
	ray.End = float3(UnpackHalf2x16(packed.y), UnpackHalf2x16(packed.z).x);
	ray.Density = asfloat(packed.w);
	return ray;
}

// How much a light's distance counts in a mean of several.
float GetNearnessWeight(float3 light)
{
	return dot(light, float3(0.2126, 0.7152, 0.0722)) + 1.0e-4;
}

#endif
