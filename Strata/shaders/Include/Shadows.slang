#ifndef STRATA_SHADOWS_SLANG
#define STRATA_SHADOWS_SLANG

// Directional light shadows: cascaded shadow maps (reversed-Z: larger depth = closer to the light) filtered as the sun's
// disk shades (Docs/DeveloperGuide.md, "Sun shadows"). Each cascade layer has a conservative pyramid of depth ranges
// (u_ShadowRanges, Scene/ShadowRanges.comp): the cells around a receiver classify it as lit or in umbra without a single
// comparison, and otherwise estimate the blockers' distance, whose penumbra is filtered at the physical half-width
// separation * tan(the sun's angular radius): a fixed tent of four bilinear comparisons where the penumbra is narrower than
// about a texel, and a Vogel disk of ShadowBias.z taps turned by a fixed blue-noise tile where it is wider. Nothing turns
// with the frame, so a still view is the same in every frame. The cascades are stable (Renderer/ShadowCascades.h): each
// covers the sphere around its slice of the view on whole texels of light space, and the penumbra is the same width in world
// units in every cascade. Each cascade blends into the next one over a band before its split (the last one fades out). Acne
// is prevented by the rasterizer's slope bias (shadow pass), a constant depth bias and a normal offset (ShadowBias), and a
// receiver plane depth bias that follows the receiver's slope across the filter region.

#include "Include/BlueNoise.slang"
#include "Include/Scene.slang"

// The cascades' shadow maps: the first ShadowBias.w cascades are u_ShadowMap's layers, the others u_ShadowMapFar's (two
// textures while one would reach 1 GiB: ShadowCascades::c_MapTextureByteLimit; else both names are the one texture). Only
// CompareShadowMap chooses between them.
Texture2DArray<float4> u_ShadowMap : register(t7);
Texture2DArray<float4> u_ShadowMapFar : register(t85); // Free in every layout (the particles' set holds t70-t84)
// Per cascade layer, three levels of cells of 4, 8 and 16 shadow texels each way: the nearest depth (the largest, toward the
// light) rounded up in the high 16 bits, the farthest rounded down in the low 16 bits.
Texture2DArray<uint4> u_ShadowRanges : register(t32);
SamplerComparisonState u_ShadowCompareSampler : register(s9);

static const int c_ShadowRangeLevels = 3;
static const float c_MaxShadowSearchTexels = 31.0; // Keeps a search region within 5 x 5 cells of its level
static const float c_GoldenAngle = 2.39996323;
// How far inside its square's edges a cascade holds a receiver (ShadowCascades::c_FilterReachTexels): the filter's reach,
// so a receiver it holds is filtered from texels of its square alone. Every square covers its slice's sphere by this margin;
// the last cascade holds receivers to its edge.
static const float c_ShadowCascadeMarginTexels = 33.0;
// Penumbrae are searched for blockers up to ShadowSearchDistance from the receiver (world units): 5 m plus 0.3 of the
// receiver's view distance, which keeps the cut of long shadows' soft tips where the cascades' own search distances had it
// (0.2 of their spheres' radii plus 5 m) while making it the same in every cascade, so the two cascades of a blend band search
// alike.
static const float c_ShadowSearchBase = 5.0;
static const float c_ShadowSearchPerMeter = 0.3;

// The view distance where a cascade ends (FrameConstants::CascadeSplits).
float GetCascadeSplit(int cascade)
{
	return u_Frame.CascadeSplits[cascade >> 2][cascade & 3];
}

// Whether a cascade holds a camera-relative position: within its square by `margin` (in uv) and within its depth range.
bool ShadowCascadeHolds(int cascade, float3 relativePosition, float margin)
{
	float4 lightClip = mul(u_Cascades[cascade].ViewProjection, float4(relativePosition, 1.0));
	float3 lightPosition = lightClip.xyz / lightClip.w;
	float2 uv = NDCToUV(lightPosition.xy);
	return all((uv >= float2(margin))) && all((uv <= float2(1.0 - margin))) && lightPosition.z >= 0.0 && lightPosition.z <= 1.0;
}

bool ShadowCascadeHolds(int cascade, float3 relativePosition)
{
	bool last = cascade + 1 >= int(u_Frame.ShadowParams.w);
	return ShadowCascadeHolds(cascade, relativePosition, last ? 0.0 : c_ShadowCascadeMarginTexels * u_Frame.ShadowParams.y);
}

// The cascade that shades a camera-relative position at a view depth, by containment: from the first cascade whose split lies
// beyond the depth, the first one that holds the position (ShadowCascadeHolds); -1 when none does. Each cascade's square covers
// its slice's sphere by the filter's reach (SceneRenderer::FindShadowCasters), so a point of the view is held by the cascade of
// its slice; containment also keeps a position the normal offset or the jitter moved off it from reading outside its square.
// Every shader that selects a cascade calls this; none selects by depth alone.
int SelectShadowCascade(float viewDepth, float3 relativePosition)
{
	int cascadeCount = int(u_Frame.ShadowParams.w);
	for (int cascade = 0; cascade < cascadeCount; cascade++)
	{
		if (viewDepth < GetCascadeSplit(cascade) && ShadowCascadeHolds(cascade, relativePosition))
			return cascade;
	}
	return -1;
}

// How far a pixel is into the band where its cascade hands over to the next one (the last one fades out): 0 before the
// band, 1 at the split. The band is the last ShadowParams.z of the cascade's depth range, from the previous split (the
// first cascade's from the camera, at 0), as ShadowCascades::GetLayout lays it out: the next cascade's slice starts at the
// band, so its square covers it; where the next cascade does not hold a position (moved off it by the normal offset), the
// cascade does not blend into it (0).
float CascadeBlendWeight(int cascade, float viewDepth, float3 relativePosition)
{
	float split = GetCascadeSplit(cascade);
	float previousSplit = cascade > 0 ? GetCascadeSplit(cascade - 1) : 0.0;
	float band = u_Frame.ShadowParams.z * (split - previousSplit);
	if (!(band > 0.0))
		return 0.0;
	float weight = clamp((viewDepth - (split - band)) / band, 0.0, 1.0);
	if (weight > 0.0 && cascade + 1 < int(u_Frame.ShadowParams.w) && !ShadowCascadeHolds(cascade + 1, relativePosition))
		return 0.0;
	return weight;
}

// Receiver plane depth bias: the gradient of the receiver's light-space depth over the shadow map's uv, from the plane
// through the receiver with its normal (in the cascade's orthographic light clip space the plane's normal is the world
// normal through the inverse transpose of the projection, the cofactor matrix up to scale). Filter samples are compared
// against the receiver's own depth at their offset rather than at the center, which would let a surface tilted toward
// the light shadow itself wherever the filter reaches past the depth bias (acne at grazing light angles). Screen-space
// derivatives would give the plane too, but they are wrong at silhouettes and depend on how the GPU groups pixels of
// adjacent triangles into quads, which changes with the order of the draws. Zero for planes along the light.
float2 ReceiverDepthGradient(float4x4 cascadeViewProjection, float3 normal)
{
	float3 column0 = transpose(cascadeViewProjection)[0].xyz;
	float3 column1 = transpose(cascadeViewProjection)[1].xyz;
	float3 column2 = transpose(cascadeViewProjection)[2].xyz;
	float3 lightNormal = cross(column1, column2) * normal.x + cross(column2, column0) * normal.y + cross(column0, column1) * normal.z;
	if (abs(lightNormal.z) < 1e-6 * length(lightNormal))
		return float2(0.0);
	// On the plane, depth changes by -(n.x dx + n.y dy) / n.z; uv = (0.5 x + 0.5, 0.5 - 0.5 y), so dx = 2 du and dy = -2 dv.
	return float2(-2.0 * lightNormal.x, 2.0 * lightNormal.y) / lightNormal.z;
}

// A cell's depth range: x the nearest depth (toward the light), y the farthest.
float2 UnpackShadowRange(uint packed)
{
	return float2(float(packed >> 16u), float(packed & 0xFFFFu)) / 65535.0;
}

// The share of a bilinear 2x2 footprint of the cascade's layer that blocks the light at `reference` (1 = in shadow). An
// explicit level: the sun is shaded in non-uniform control flow (the classification returns early). Level 0 by LOD
// (SampleCmpLevelZero), not by zero gradients: the same texels and weights (the map has one level, magnified either
// way), and the disk's taps cost less without the gradients each one would send.
float CompareShadowMap(int cascade, float2 uv, float reference)
{
	int nearLayers = int(u_Frame.ShadowBias.w);
	if (cascade >= nearLayers)
		return u_ShadowMapFar.SampleCmpLevelZero(u_ShadowCompareSampler, float3(uv, float(cascade - nearLayers)), reference);
	return u_ShadowMap.SampleCmpLevelZero(u_ShadowCompareSampler, float3(uv, float(cascade)), reference);
}

// What the filter found in one cascade, or blended over two (EvaluateDirectionalShadow).
struct ShadowSample
{
	float Visibility;     // 1 = fully lit (also outside the cascade's square)
	float PenumbraTexels; // The disk's radius, half the penumbra's width, in texels of the cascade; 0 where none was found
	float DiskWeight;     // How much of the result came from the disk (0: the fixed tent alone)
	int Cascade;          // The cascade (the first one where two blend), -1 where none covers the position
};

// How far from a receiver at a view depth the filter searches for blockers (world units), in every cascade alike.
float ShadowSearchDistance(float viewDepth)
{
	return c_ShadowSearchBase + c_ShadowSearchPerMeter * max(viewDepth, 0.0);
}

// The sun's visibility at a camera-relative position with its geometric normal (facing the viewer) in one cascade, at a
// screen pixel (which picks the disk's fixed turn), searching blockers up to `searchDistance` (ShadowSearchDistance).
ShadowSample SampleCascadeShadow(int cascade, float3 relativePosition, float3 normal, int2 pixel, float searchDistance)
{
	ShadowSample result = ShadowSample(1.0, 0.0, 0.0, cascade);
	// Normal offset: push the lookup position off the surface by about a shadow texel to avoid acne.
	float4 cascadeData = u_Cascades[cascade].Parameters; // x: world units per texel, y: depth range
	float4x4 cascadeViewProjection = u_Cascades[cascade].ViewProjection;
	float3 offsetPosition = relativePosition + normal * cascadeData.x * u_Frame.ShadowBias.y;
	float4 lightClip = mul(cascadeViewProjection, float4(offsetPosition, 1.0));
	float3 lightPosition = lightClip.xyz / lightClip.w;
	float2 uv = NDCToUV(lightPosition.xy);
	if (any((uv < float2(0.0))) || any((uv > float2(1.0))))
		return result;
	float depthRange = max(cascadeData.y, 1e-6);
	float receiverDepth = lightPosition.z + u_Frame.ShadowBias.x * cascadeData.x / depthRange;

	// The receiver plane correction is limited to the search distance, so planes nearly along the light (curved receivers'
	// normals at their silhouettes) cannot move the comparison arbitrarily far.
	float texelSize = u_Frame.ShadowParams.y;
	float2 texelPosition = uv / texelSize;
	float2 depthPerTexel = ReceiverDepthGradient(cascadeViewProjection, normal) * texelSize;
	float slope = abs(depthPerTexel.x) + abs(depthPerTexel.y);
	float maxCorrection = searchDistance / depthRange;
	float worldPerTexel = max(cascadeData.x, 1e-6);

	// The search region: the half-width of the penumbra of a blocker at the search distance, at least the tent's support, and
	// a texel more for the bilinear footprints. Its cells come from the coarsest level that keeps it within 5 x 5 of them.
	float searchTexels = min(u_Frame.ShadowParams.x * searchDistance / worldPerTexel, c_MaxShadowSearchTexels);
	float regionTexels = max(searchTexels, 1.5) + 1.0;
	int level = regionTexels <= 8.0 ? 0 : (regionTexels <= 16.0 ? 1 : 2);
	float cellSize = float(4 << level);
	int2 lastLevelCell = TextureSize(u_ShadowRanges, level).xy - 1;
	int2 firstCell = clamp(int2(floor((texelPosition - regionTexels) / cellSize)), int2(0), lastLevelCell);
	int2 lastCell = clamp(int2(floor((texelPosition + regionTexels) / cellSize)), int2(0), lastLevelCell);

	// Every comparison below reads texels inside these cells against a reference within receiverDepth +- spread, and the
	// ranges are rounded outward: a region whose nearest depth is at most the lowest reference is lit, one whose farthest is
	// beyond the highest is in umbra, exactly. A caster of any thinness inside raises the nearest depth: never missed.
	float spread = min(slope * regionTexels, maxCorrection);
	float cellSpread = min(slope * cellSize * 0.5, maxCorrection);
	float nearest = 0.0;
	float farthest = 1.0;
	float blockerSum = 0.0;
	float blockerWeight = 0.0;
	for (int cellY = firstCell.y; cellY <= lastCell.y; cellY++)
	{
		for (int cellX = firstCell.x; cellX <= lastCell.x; cellX++)
		{
			float2 range = UnpackShadowRange(u_ShadowRanges.Load(int4(int3(cellX, cellY, cascade), level)).r);
			nearest = max(nearest, range.x);
			farthest = min(farthest, range.y);
			// A cell blocks where its nearest depth is nearer than the receiver plane anywhere over it; its weight is its overlap
			// with the search square, which changes continuously as the receiver moves (no jumps as cells enter the region).
			float2 cellMin = float2(cellX, cellY) * cellSize;
			float cellReference = receiverDepth + clamp(dot(depthPerTexel, cellMin + 0.5 * cellSize - texelPosition), -maxCorrection, maxCorrection) + cellSpread;
			if (range.x > cellReference)
			{
				float2 overlap = clamp(min(cellMin + cellSize, texelPosition + searchTexels) - max(cellMin, texelPosition - searchTexels), 0.0, cellSize) / cellSize;
				float weight = overlap.x * overlap.y;
				blockerSum += weight * (range.x - cellReference);
				blockerWeight += weight;
			}
		}
	}
	if (nearest <= receiverDepth - spread)
		return result; // Lit
	if (farthest > receiverDepth + spread)
	{
		result.Visibility = 0.0; // Umbra
		return result;
	}

	// The penumbra's half-width from the blockers' mean distance (biased toward wider by at most a cell's depth spread):
	// a straight edge under a disk of angular radius a falls from lit to shadow over 2 s tan(a), which filtering with a disk
	// of radius s tan(a) reproduces. No blocker weight (a softness of 0, or blockers only beside the search square): none.
	float penumbraTexels = 0.0;
	if (blockerWeight > 0.0)
	{
		float separation = blockerSum / blockerWeight * depthRange;
		penumbraTexels = min(separation * u_Frame.ShadowParams.x / worldPerTexel, searchTexels);
	}

	// The least filter: four bilinear comparisons at (+-0.5, +-0.5) texels, a separable trapezoid of +-1.5 texels (flat over
	// +-0.5), the same at every pixel: edges narrower than a texel are smooth and never dithered.
	float tent = 0.0;
	for (int tap = 0; tap < 4; tap++)
	{
		float2 offset = float2((tap & 1) == 0 ? -0.5 : 0.5, (tap & 2) == 0 ? -0.5 : 0.5);
		float reference = receiverDepth + clamp(dot(depthPerTexel, offset), -maxCorrection, maxCorrection);
		tent += 0.25 * CompareShadowMap(cascade, uv + offset * texelSize, reference);
	}
	float shadowed = tent;

	// Wider penumbrae: a Vogel disk (taps at radii sqrt((i + 0.5) / N), turned by the golden angle) turned per pixel by the
	// blue-noise tile, faded in from 1 to 2 texels of radius so the result stays continuous.
	float diskWeight = clamp(penumbraTexels - 1.0, 0.0, 1.0);
	if (diskWeight > 0.0)
	{
		int taps = max(int(u_Frame.ShadowBias.z), 1);
		float turn = TWO_PI * BlueNoise(pixel, int2(0));
		float2 direction = float2(cos(turn), sin(turn));
		const float2x2 golden = transpose(float2x2(cos(c_GoldenAngle), sin(c_GoldenAngle), -sin(c_GoldenAngle), cos(c_GoldenAngle)));
		float disk = 0.0;
		for (int tap = 0; tap < taps; tap++)
		{
			float2 offset = penumbraTexels * sqrt((float(tap) + 0.5) / float(taps)) * direction;
			float reference = receiverDepth + clamp(dot(depthPerTexel, offset), -maxCorrection, maxCorrection);
			disk += CompareShadowMap(cascade, uv + offset * texelSize, reference);
			direction = mul(golden, direction);
		}
		shadowed = lerp(tent, disk / float(taps), diskWeight);
	}
	result.Visibility = 1.0 - shadowed;
	result.PenumbraTexels = penumbraTexels;
	result.DiskWeight = diskWeight;
	return result;
}

// The sun's shadow at a camera-relative position with its geometric normal (facing the viewer) and view depth: the
// cascade's sample, mixed with the next cascade's (the last cascade's with no shadow) in its blend band, so neither the seam
// between cascades nor the end of the shadows at the shadow distance shows. PenumbraTexels and DiskWeight are mixed alike.
ShadowSample EvaluateDirectionalShadow(float3 relativePosition, float3 normal, float viewDepth, int2 pixel)
{
	int cascade = SelectShadowCascade(viewDepth, relativePosition);
	if (cascade < 0)
		return ShadowSample(1.0, 0.0, 0.0, -1);
	float searchDistance = ShadowSearchDistance(viewDepth);
	ShadowSample shadow = SampleCascadeShadow(cascade, relativePosition, normal, pixel, searchDistance);
	float blend = CascadeBlendWeight(cascade, viewDepth, relativePosition);
	if (blend > 0.0)
	{
		ShadowSample next = cascade + 1 < int(u_Frame.ShadowParams.w) ? SampleCascadeShadow(cascade + 1, relativePosition, normal, pixel, searchDistance)
			: ShadowSample(1.0, 0.0, 0.0, cascade);
		shadow.Visibility = lerp(shadow.Visibility, next.Visibility, blend);
		shadow.PenumbraTexels = lerp(shadow.PenumbraTexels, next.PenumbraTexels, blend);
		shadow.DiskWeight = lerp(shadow.DiskWeight, next.DiskWeight, blend);
	}
	return shadow;
}

// Fraction of light reaching the surface (1 = fully lit); `normal` is the receiver's geometric normal (facing the viewer).
float SampleDirectionalShadow(float3 relativePosition, float3 normal, float viewDepth, float2 pixel)
{
	return EvaluateDirectionalShadow(relativePosition, normal, viewDepth, int2(pixel)).Visibility;
}

#endif
