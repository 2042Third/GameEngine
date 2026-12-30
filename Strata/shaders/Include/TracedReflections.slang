#ifndef STRATA_TRACED_REFLECTIONS_SLANG
#define STRATA_TRACED_REFLECTIONS_SLANG

// What the traced reflections' passes share (Effects/ReflectionRays.comp, TracedReflections.comp, ReflectionGather.comp, ReflectionResolveTraced.comp and
// ReflectionSpread.comp): which way a pixel's ray goes. It depends on the pixel's place and surface alone, never on the frame.
// Everything is in view space.

#include "Include/Common.slang"
#include "Include/Scene.slang"

static const float c_LobeShareTaken = 0.92; // Of the lobe's light: GetReflectionPlace
static const float c_ReflectionKnee = 4.0;  // HoldBrightBack's highest, in pre-exposed luminance (1 is about the displayed white)
static const float c_MinReflectionRoughness = 0.045; // PBR.slang's lower bound of the perceptual roughness
// Rays stay this far above the triangle they leave (the sine of the angle): a normal map or the lobe may turn them into it.
static const float c_LowestReflection = 0.01;

static const float c_ServedByPicture = -2.0; // In place of a ray's distance: the pixel sent none, the mirror's picture serves it
// What the gather adds to how many pixels wide the lobe is where the mirror's picture made it, whose light is even: nothing is held back.
// Widths are written up to c_MostWidth, beyond which no pass tells them apart, so that both together keep a sixteenth of a pixel.
static const float c_PictureWidth = 64.0;
static const float c_MostWidth = 60.0;

bool IsPictureWidth(float width)
{
	return width >= c_PictureWidth;
}

struct TracedReflectionParameters
{
	float Intensity;     // The confidence's scale
	float MaxRoughness;  // Surfaces up to it reflect what is there...
	float RoughnessFade; // ...and over as much more what the probes and the sky hold takes over
	float Reach;         // Meters: what is farther is the sky
	uint LightFlags;     // ST_HIT_LIGHT_* of the hits
	uint MaxLamps;       // Lamps that light a hit (HitLighting), and how many of them with a shadow
	uint ShadowedLamps;
	float LevelError;    // How far the level of detail that rays meet may lie off the drawn surface (meters)
};

// The share of a surface's reflection that is traced.
float GetTracedShare(float roughness, TracedReflectionParameters parameters)
{
	return 1.0 - smoothstep(0.0, 1.0, (roughness - parameters.MaxRoughness) / max(parameters.RoughnessFade, 1.0e-4));
}

// The alpha of the lobe a surface's ray is drawn from: 0 for the mirror's ray.
float GetRayAlpha(float roughness)
{
	return roughness > c_MirrorRayRoughness ? roughness * roughness : 0.0;
}

float ReflectionRadicalInverse(uint bits)
{
	return float(reversebits(bits)) * 2.3283064365386963e-10;
}

// Whether a surface's rays are the lobe's own rather than the mirror's: then every other pixel sends one, as on a chessboard.
bool HasLobeRays(float roughness)
{
	return roughness > c_MirrorRayRoughness;
}

bool SendsLobeRay(int2 pixel)
{
	return ((pixel.x + pixel.y) & 1) == 0;
}

// Of a flat surface's pixels one in sixteen sends a ray of its lobe instead of the picture's, to find what the picture does not hold
// (Effects/ReflectionFill.comp), from the roughness on where a lobe is wide enough to see past what stands before a lamp.
static const int c_FillSpacing = 4;
static const float c_FillRoughness = 0.1;

bool HasFillRays(float roughness)
{
	return roughness > c_FillRoughness;
}

// From this many rows on a view has pixels to spare: fewer places of the picture, and half as many of the lobe's rays, serve each.
// (StrataTests' "Where a view has rows enough..." compares both sides of this and of c_SparseLobe.)
static const float c_FinePictureHeight = 1600.0;

bool HasFinePicture()
{
	return u_Frame.ViewportSize.y >= c_FinePictureHeight;
}

// A rough flat surface needs no more than a ray per 2x2 pixels where its lobe is this many pixels wide (what is far away seen in it: alpha
// times the view's rows): the lobe blurs them all. A lamp no larger than a pixel would fall between the rays, and with it the whole pool of
// light that the gather makes of it, from one frame to the next, so small views and narrow lobes keep every pixel's.
static const float c_SparseLobe = 64.0;

bool HasSparsePicture(float roughness)
{
	return roughness * roughness * u_Frame.ViewportSize.y >= c_SparseLobe;
}

bool SendsFillRay(int2 pixel)
{
	return all((pixel & (c_FillSpacing - 1)) == 1) && (!HasFinePicture() || SendsLobeRay(pixel / c_FillSpacing));
}

// The level of the picture whose texels are the fill's tiles: as large a part of the view, with as many rays, at every size.
uint GetFillLevel()
{
	return HasFinePicture() && u_Frame.ViewportSize.x >= 64.0 ? 5u : 4u;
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

// Which of sixteen patterns a pixel takes: any 4x4 pixels hold each once (GTAO.comp's order).
uint GetReflectionStratum(int2 cell)
{
	static const uint c_Order[16] = { 0u, 8u, 2u, 10u, 12u, 4u, 14u, 6u, 3u, 11u, 1u, 9u, 15u, 7u, 13u, 5u };
	return c_Order[(uint(cell.y) & 3u) * 4u + (uint(cell.x) & 3u)];
}

// One of a pattern's places in the lobe (0 to 1, by the radius' square and around it), of which it has as many as parts. Sixteen patterns
// cover it evenly together: each takes another ring of every part's, turned by the golden ratio's share of a circle. The lobe's far tail
// stays out: its few rays lie far apart, and each would stand as a blot of its own.
float2 GetReflectionPlace(uint part, uint pattern, uint parts = 16u)
{
	return float2(c_LobeShareTaken * (float(part) + (float(pattern) + 0.5) / 16.0) / float(parts), frac(ReflectionRadicalInverse(part) + float(pattern) * 0.61803399));
}

int2 ToFillCell(int2 pixel)
{
	return HasFinePicture() ? ToRayCell(pixel / c_FillSpacing) : pixel / c_FillSpacing;
}

// Which of the lobe's sixteen parts a cell takes: any 4x4 cells with one left out between them hold each once, and so do 4x4 side by
// side from an even place on.
float2 GetReflectionSample(int2 cell)
{
	uint corner = uint(cell.x & 1) + uint(cell.y & 1) * 2u;
	uint part = GetReflectionStratum(cell >> 1);
	part = (part & 12u) | ((part + corner) & 3u);
	// Neighboring blocks take other places: what several blocks hold together covers the lobe sixteen times as finely.
	return GetReflectionPlace(part, corner + uint((cell.x >> 3) & 1) * 4u + uint((cell.y >> 3) & 1) * 8u);
}

// The GGX distribution over its peak.
float GetLobeShare(float cosine, float alpha)
{
	float alpha2 = alpha * alpha;
	float denominator = cosine * cosine * (alpha2 - 1.0) + 1.0;
	return alpha2 * alpha2 / max(denominator * denominator, 1.0e-20);
}

// How much of the light from a direction the surface's own roughness lets through (Smith's masking): grazing light hardly leaves a rough
// surface, so the lobe's low directions count for little. The directions are drawn without it.
float GetLightMasking(float nDotL, float alpha)
{
	float alpha2 = alpha * alpha;
	return 2.0 * nDotL / max(nDotL + sqrt(alpha2 + (1.0 - alpha2) * nDotL * nDotL), 1.0e-6);
}

// How densely rays of a lobe are drawn around a direction, whose half vector's cosine with the normal is given, over a constant: the visible
// normals' density, one over the whole lobe whatever its roughness and the view's angle.
float GetRayDensity(float cosine, float nDotV, float alpha)
{
	float alpha2 = alpha * alpha;
	return GetLobeShare(cosine, alpha) / (alpha2 * max(nDotV + sqrt(alpha2 + (1.0 - alpha2) * nDotV * nDotV), 1.0e-6));
}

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

// What the gather makes of a pixel, for the resolve.
struct GatheredReflection
{
	float3 Light; // Times the weight
	float Weight; // How much of the lobe the pixel's places held, or how sure its rays are (Effects/ReflectionGather.comp: c_WeightAtBreak): the
	              // resolve divides by what its pixels' held together
	float Width;  // 0: the pixel reflects nothing here, below 0: no ray serves it, else how many pixels wide the lobe is (c_PictureWidth)
};

// Four numbers of 16 bits: a format that every device can write, unlike two of 32.
uint4 PackGatheredReflection(GatheredReflection gathered)
{
	uint width = gathered.Width == 0.0 ? 0u : gathered.Width < 0.0 ? 1u : uint(clamp(gathered.Width * 512.0, 2.0, 65535.0));
	uint light = PackPictureLight(gathered.Light);
	return uint4(light & 65535u, light >> 16, PackHalf2x16(float2(gathered.Weight, 0.0)), width);
}

GatheredReflection UnpackGatheredReflection(uint4 packed)
{
	GatheredReflection gathered;
	gathered.Light = UnpackPictureLight(packed.x | (packed.y << 16));
	gathered.Weight = UnpackHalf2x16(packed.z).x;
	gathered.Width = packed.w == 1u ? -1.0 : float(packed.w) / 512.0;
	return gathered;
}

float GetReflectedLuminance(float3 color)
{
	return dot(color, float3(0.2126, 0.7152, 0.0722));
}

// The passes after the gather average pixels with the bright held back and give it back afterwards (c / (1 + luminance / knee)): the edge of
// something many times as bright as white then moves over a pixel in even steps. Light that comes times its weight takes the knee times it too.
float3 HoldBrightBack(float3 color, float knee)
{
	return color / (1.0 + GetReflectedLuminance(color) / knee);
}

float3 GiveBrightBack(float3 color, float knee)
{
	return color / max(1.0 - GetReflectedLuminance(color) / knee, 1.0e-4);
}

static const float c_FillDensity = 0.98437;    // What PackReflectionRay makes 254 of
static const float c_CoveredDensity = 2.4e-10; // And 1
static const float c_CoveredFillDensity = 3.8e-9; // And 2
static const float c_LobeFillDensity = 1.92e-8;   // And 3
static const float c_LobePictureDensity = 6.05e-8; // And 4

static const float c_SkyDistance = 1000.0; // What a ray that meets nothing reaches

// How far off its surface a ray starts: the drawn one lies as far beside the one that rays meet as the depth's rounding, the pixel's size and
// the level of detail allow.
float GetRayStartOffset(float distance, float pixelWidth, float levelError)
{
	return distance * 4.0e-6 + pixelWidth + levelError;
}

// Which way a ray went (view space) and how densely such rays are drawn, over the most: in 32 bits.
uint PackReflectionRay(float3 direction, float density)
{
	uint2 encoded = uint2(clamp(OctahedralEncode(direction) * 0.5 + 0.5, 0.0, 1.0) * 4095.0 + 0.5);
	return encoded.x | (encoded.y << 12) | (uint(sqrt(sqrt(saturate(density))) * 255.0 + 0.5) << 24);
}

// Whether a ray was sent from a surface that planar reflections cover, for the picture and the fill of what lies beside: the pixel shows
// none of it.
bool IsCoveredRay(uint packed)
{
	return packed >> 24 == 1u || packed >> 24 == 2u;
}

// Whether a ray is one of a flat surface's mirror picture (its density is written as the most, or as that: a lobe's never is either).
bool IsPictureRay(uint packed)
{
	return packed >> 24 == 255u || packed >> 24 == 1u || packed >> 24 == 4u;
}

// Whether it is the mirror's: one of the picture's, or of a smooth surface that is not flat.
bool IsMirrorRay(uint packed)
{
	return IsPictureRay(packed) || packed >> 24 == 0u;
}

// Or one that a flat surface sent where its lobe leaves that picture.
bool IsFillRay(uint packed)
{
	return packed >> 24 == 254u || packed >> 24 == 2u || packed >> 24 == 3u;
}

// Of a rough surface's pixel: which way the gather finds its light, from the mirror's picture or from the lobe's rays around, whatever ray it
// sent itself. A picture or fill ray, which a floor's sharp or faint light hangs on, says it with its density; one of the lobe's with the last bit of
// its direction, which no lobe shows.
static const uint c_FromPicture = 1u << 12;

uint MarkFromPicture(uint packed, bool fromPicture)
{
	if (IsPictureRay(packed) || IsFillRay(packed))
		return packed;
	return fromPicture ? packed | c_FromPicture : packed & ~c_FromPicture;
}

bool IsFromPicture(uint packed, float roughness)
{
	if (IsPictureRay(packed) || IsFillRay(packed))
		return packed >> 24 != 3u && packed >> 24 != 4u;
	return HasLobeRays(roughness) && (packed & c_FromPicture) != 0u;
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
