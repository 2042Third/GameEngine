#ifndef STRATA_TRACED_REFLECTIONS_SLANG
#define STRATA_TRACED_REFLECTIONS_SLANG

// What the traced reflections' passes share (Effects/TracedReflections.comp, Effects/ReflectionGather.comp): which way a pixel's
// ray goes. It depends on the pixel's place and surface alone, never on the frame. Everything is in view space.

#include "Include/Common.slang"
#include "Include/Scene.slang"

// Surfaces up to the first roughness send the mirror's ray, whose neighbors' rays fill the lobe (on a flat surface they leave
// side by side); from the second on they send one of the lobe's own, as sixteen pixels together cover it whatever the surface's
// curvature. Between them the lobe the ray is drawn from widens.
static const float c_MirrorRayRoughness = 0.15;
static const float c_LobeRayRoughness = 0.3;
static const float c_MinReflectionRoughness = 0.045; // PBR.slang's lower bound of the perceptual roughness
// Rays stay this far above the triangle they leave (the sine of the angle): a normal map or the lobe may turn them into it.
static const float c_LowestReflection = 0.01;

struct TracedReflectionParameters
{
	float Intensity;     // The confidence's scale
	float MaxRoughness;  // Surfaces up to it reflect what is there...
	float RoughnessFade; // ...and over as much more what the probes and the sky hold takes over
	float Reach;         // Meters: what is farther is the sky
	uint LightFlags;     // ST_HIT_LIGHT_* of the hits
	uint MaxLamps;       // Lamps that light a hit (HitLighting), and how many of them with a shadow
	uint ShadowedLamps;
};

// The share of a surface's reflection that is traced.
float GetTracedShare(float roughness, TracedReflectionParameters parameters)
{
	return 1.0 - smoothstep(0.0, 1.0, (roughness - parameters.MaxRoughness) / max(parameters.RoughnessFade, 1.0e-4));
}

// The alpha of the lobe a surface's ray is drawn from: 0 for the mirror's ray.
float GetRayAlpha(float roughness)
{
	return roughness * roughness * smoothstep(c_MirrorRayRoughness, c_LobeRayRoughness, roughness);
}

float ReflectionRadicalInverse(uint bits)
{
	return float(reversebits(bits)) * 2.3283064365386963e-10;
}

// Whether a surface's rays are the lobe's own rather than the mirror's: then every other pixel sends one, as on a chessboard.
bool HasLobeRays(float roughness)
{
	return roughness > 0.5 * (c_MirrorRayRoughness + c_LobeRayRoughness);
}

bool SendsLobeRay(int2 pixel)
{
	return ((pixel.x + pixel.y) & 1) == 0;
}

// The chessboard's pixels in a grid of their own, turned by 45 degrees, and back.
int2 ToRayCell(int2 pixel)
{
	return int2((pixel.x + pixel.y) >> 1, (pixel.y - pixel.x) >> 1);
}

int2 FromRayCell(int2 cell)
{
	return int2(cell.x - cell.y, cell.x + cell.y);
}

// Which of the lobe's sixteen parts a cell takes: every 4x4 block holds each once (GTAO.comp's order), and so do any 4x4 cells, also
// with an odd step between them.
uint GetReflectionStratum(int2 cell)
{
	static const uint c_Order[16] = { 0u, 8u, 2u, 10u, 12u, 4u, 14u, 6u, 3u, 11u, 1u, 9u, 15u, 7u, 13u, 5u };
	return c_Order[(uint(cell.y) & 3u) * 4u + (uint(cell.x) & 3u)];
}

float2 GetReflectionSample(int2 cell)
{
	uint stratum = GetReflectionStratum(cell);
	// Neighboring blocks take other places within the parts.
	uint block = ((uint(cell.x) >> 2) & 1u) + ((uint(cell.y) >> 2) & 1u) * 2u;
	static const uint c_BlockOrder[4] = { 0u, 2u, 3u, 1u };
	float turn = (float(c_BlockOrder[block]) + 0.5) / 4.0;
	return float2((float(stratum) + turn) / 16.0, frac(ReflectionRadicalInverse(stratum) + turn / 16.0));
}

// The GGX distribution over its peak.
float GetLobeShare(float cosine, float alpha)
{
	float alpha2 = alpha * alpha;
	float denominator = cosine * cosine * (alpha2 - 1.0) + 1.0;
	return alpha2 * alpha2 / max(denominator * denominator, 1.0e-20);
}

// Which way a ray went (view space) and how densely such rays are drawn, over the most: in 32 bits.
uint PackReflectionRay(float3 direction, float density)
{
	uint2 encoded = uint2(clamp(OctahedralEncode(direction) * 0.5 + 0.5, 0.0, 1.0) * 4095.0 + 0.5);
	return encoded.x | (encoded.y << 12) | (uint(sqrt(sqrt(saturate(density))) * 255.0 + 0.5) << 24);
}

float3 UnpackReflectionRay(uint packed, out float density)
{
	float root = max(float(packed >> 24), 1.0) / 255.0;
	density = root * root * root * root;
	return OctahedralDecode(float2(float(packed & 4095u), float((packed >> 12) & 4095u)) / 4095.0 * 2.0 - 1.0);
}

void GetReflectionAxes(float3 normal, out float3 axisX, out float3 axisY)
{
	float3 across = abs(normal.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
	axisX = normalize(cross(across, normal));
	axisY = cross(normal, axisX);
}

// The half vector about which a pixel's ray is mirrored: the normal, or a visible normal of the lobe (Heitz, "Sampling the GGX
// Distribution of Visible Normals", 2018).
float3 GetReflectionHalfVector(float2 random, float3 normal, float3 view, float rayAlpha)
{
	if (rayAlpha <= 0.0)
		return normal;
	float3 axisX;
	float3 axisY;
	GetReflectionAxes(normal, axisX, axisY);
	float3 local = float3(dot(view, axisX), dot(view, axisY), max(dot(view, normal), 1.0e-3));
	float3 stretched = normalize(float3(rayAlpha * local.xy, local.z));
	float lengthSquared = dot(stretched.xy, stretched.xy);
	float3 across1 = lengthSquared > 0.0 ? float3(-stretched.y, stretched.x, 0.0) / sqrt(lengthSquared) : float3(1.0, 0.0, 0.0);
	float3 across2 = cross(stretched, across1);
	float radius = sqrt(random.x);
	float angle = TWO_PI * random.y;
	float2 disk = radius * float2(cos(angle), sin(angle));
	float blend = 0.5 * (1.0 + stretched.z);
	disk.y = (1.0 - blend) * sqrt(max(1.0 - disk.x * disk.x, 0.0)) + blend * disk.y;
	float3 visible = disk.x * across1 + disk.y * across2 + sqrt(max(0.0, 1.0 - dot(disk, disk))) * stretched;
	float3 half = normalize(float3(rayAlpha * visible.xy, max(visible.z, 1.0e-6)));
	return axisX * half.x + axisY * half.y + normal * half.z;
}

// The view mirrored about the half vector, kept above the triangle.
float3 GetReflectionDirection(float3 halfVector, float3 view, float3 geometricNormal)
{
	float3 direction = reflect(-view, halfVector);
	float rise = dot(direction, geometricNormal);
	return rise < c_LowestReflection ? normalize(direction + geometricNormal * (c_LowestReflection - rise)) : direction;
}

#endif
