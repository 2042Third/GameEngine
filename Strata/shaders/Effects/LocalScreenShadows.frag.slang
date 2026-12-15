#include "Include/Common.slang"

#define ST_LOCAL_SHADOW_SAMPLING
#define ST_LOCAL_SHADOW_SOFT_FILTER
#include "Include/LocalShadows.slang"

// A soft point or spot light's screen-space shadow mask (SceneRenderer::RenderSoftShadowMasks), as the sun's
// (Effects/ScreenShadows.frag) and rect lights' (Effects/AreaScreenShadows.frag), evaluated at half resolution: each pixel of
// the mask stands for the full-resolution pixel at twice its coordinates (c_Stride, RenderData::c_SoftShadowMaskStride), and
// every one on an opaque pixel of the depth prepass within the light's range on screen (the pass's scissor) gets the soft
// filter (Include/LocalShadows.slang, FilterSoftLocalShadow) at the surface the forward pass shades there, from the prepass's
// depth and geometric normal, and the radius Effects/ScreenShadowsBlur.frag (with the stride) smooths it over: none where the
// depth ranges classified it (lit, umbra) or the tent alone filtered, 0.35 of the penumbra's half-width in the mask's pixels
// where the disk's taps did, enough to take their grain (none under half a pixel). The disk takes half the taps transparent surfaces take: the blur takes
// their grain. While the light changes between the fixed filter and the soft one (it gained or lost a mask:
// SceneRenderer::AssignSoftShadowMasks), the mask holds the fixed filter's result mixed with the soft one's by the soft one's
// share, its blur radius scaled with it, so the shadow changes by time, never at once. The light's strength (its fade) mixes
// the result toward lit. Output: red the square root of the visibility, green the blur radius over
// c_ScreenShadowMaxBlurPixels. Beyond the light's range nothing is lit by it (lit), and a surface facing away from it is its
// own shadow (dark, as the fixed filter's normal bias reads it).
//
// ST_LOCAL_SHADOW_MASK_UPSAMPLE (Effects/LocalScreenShadowsUpsample.frag) brings the blurred mask to full resolution into the
// light's layer: a pixel that stands for a sample takes it as it is; another takes the bilinear weights of the (at most four)
// samples around it, each weighted by how near the sample's surface lies to the pixel's plane and how alike their normals are
// (as the blur's taps: no shadow crosses a silhouette). The pixel is evaluated at full resolution instead, with all the disk's
// taps (no blur takes their grain there), where no sample lies on its surface, and, unless every sample it takes was blurred
// over c_SmoothBlur of the mask's pixels or more (a wide penumbra, smooth between them), where they differ by more than
// c_SharpEdge (a contact shadow's edge, narrower than two of the mask's pixels) or one it would take lies off its surface or
// beyond the image (a silhouette, whose pixel the samples beside it do not show): contact shadows and silhouettes stay as
// sharp as the full resolution draws them. Beside a silhouette inside a penumbra (the samples on the surface agree and were
// blurred) the evaluation is mixed half and half with their mean, so the outline does not take the disk's grain.

Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Normals : register(t23); // The prepass's view-space geometric normal, octahedral
#ifdef ST_LOCAL_SHADOW_MASK_UPSAMPLE
Texture2D<float4> u_Source : register(t24);  // The half-resolution mask after its blur
#endif

// RenderData::LocalShadowMaskParameters
struct LocalShadowMaskParameters
{
	float4 Light;  // xyz: the light's camera-relative position, w: its range
	float4 Filter; // x: its shadow slot, y: the soft filter's share (0: the fixed filter, 1: the soft one), zw: 0
};
[[vk::push_constant]] ConstantBuffer<LocalShadowMaskParameters> u_Mask;

static float2 o_Mask;

static const float c_ScreenShadowMaxBlurPixels = 16.0; // Effects/ScreenShadowsBlur.frag with ST_AREA_SHADOW_BLUR
static const int c_Stride = 2;                         // RenderData::c_SoftShadowMaskStride
static const float c_PlaneTolerance = 0.01;            // SceneRenderer::c_ScreenShadowPlaneTolerance, of the view distance
static const float c_SharpEdge = 0.05;                 // Visibility the upsample's samples may differ by before an edge is evaluated
static const float c_SmoothBlur = 2.0;                 // Blur radius in the mask's pixels over which the samples are smooth enough to mix
static const float c_SameSurface = 0.5;                // Weight for the plane and normal under which a sample lies off the pixel's surface

// The camera-relative position a full-resolution pixel's depth holds.
float3 RelativePositionAt(int2 pixel, float depth)
{
	float4 point = mul(u_Frame.InverseViewProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	return point.xyz / point.w;
}

// The mask's value at a full-resolution pixel: (the square root of the visibility, the blur radius in pixels of a mask of
// `stride` full-resolution pixels per pixel over c_ScreenShadowMaxBlurPixels). `noisePixel` turns the filter's taps.
float2 EvaluateLocalShadowMask(int2 pixel, int2 noisePixel, int stride, int diskTaps)
{
	float depth = u_Depth.Load(int3(pixel, 0)).r;
	if (!(depth > 0.0))
		return float2(1.0, 0.0); // Nothing drawn
	// The surface the forward pass shades at the pixel's center: the jittered matrices the prepass rasterized with.
	float3 position = RelativePositionAt(pixel, depth);
	float viewDepth = -(mul(u_Frame.View, float4(position, 1.0))).z;
	float3 normal = normalize(mul(((float3x3)(u_Frame.InverseView)), OctahedralDecode(u_Normals.Load(int3(pixel, 0)).xy)));

	uint slot = uint(u_Mask.Filter.x + 0.5);
	float strength = clamp(u_LocalShadows[slot].Parameters.w, 0.0, 1.0);
	float3 toLight = u_Mask.Light.xyz - position;
	if (dot(toLight, toLight) >= u_Mask.Light.w * u_Mask.Light.w)
		return float2(1.0, 0.0);
	if (dot(normal, toLight) <= 0.0)
		return float2(sqrt(1.0 - strength), 0.0);
	LocalShadowLookup lookup;
	if (!FindLocalShadowLookup(slot, position, normal, lookup))
		return float2(1.0, 0.0);
	SoftLocalShadowSample soft = FilterSoftLocalShadow(slot, lookup, normal, noisePixel, diskTaps);
	float visibility = soft.Visibility;
	float blur = 0.0;
	if (soft.DiskWeight > 0.0)
	{
		float pixelWorld = 2.0 * (u_Frame.CameraForward.w > 0.5 ? 1.0 : viewDepth) / (u_Frame.Projection[1][1] * u_Frame.ViewportSize.y);
		float radiusPixels = soft.PenumbraWorld / max(pixelWorld * float(stride), 1e-12);
		// No least radius (the full resolution's is a pixel): a mask's pixel spans two, so a penumbra narrower than about three
		// keeps its samples unblurred (Effects/ScreenShadowsBlur.frag leaves radii under half a pixel), and the upsample evaluates
		// the edges between them at full resolution instead of carrying a sample's light two pixels into the umbra.
		blur = clamp(0.35 * radiusPixels * soft.DiskWeight, 0.0, c_ScreenShadowMaxBlurPixels);
	}
	float share = clamp(u_Mask.Filter.y, 0.0, 1.0);
	if (share < 1.0)
	{
		visibility = lerp(FilterFixedLocalShadow(slot, lookup, normal, float2(noisePixel)), visibility, share);
		blur *= share;
	}
	visibility = lerp(1.0, visibility, strength);
	return float2(sqrt(clamp(visibility, 0.0, 1.0)), blur / c_ScreenShadowMaxBlurPixels);
}

// The taps transparent surfaces take (ShadowFilterQuality, LocalShadowData::Penumbra.z).
int GetDiskTaps()
{
	return int(u_LocalShadows[uint(u_Mask.Filter.x + 0.5)].Penumbra.z);
}

#ifdef ST_LOCAL_SHADOW_MASK_UPSAMPLE
float UpsampleLocalShadowMask(int2 pixel)
{
	int2 cell = pixel / c_Stride;
	if (all((cell * c_Stride == pixel)))
		return u_Source.Load(int3(cell, 0)).r;
	float depth = u_Depth.Load(int3(pixel, 0)).r;
	if (!(depth > 0.0))
		return 1.0; // Nothing drawn
	float3 position = RelativePositionAt(pixel, depth);
	float3 normal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).xy);
	float3 worldNormal = mul(((float3x3)(u_Frame.InverseView)), normal);
	float tolerance = c_PlaneTolerance * max(-(mul(u_Frame.View, float4(position, 1.0))).z, 1e-3);
	float2 between = float2(pixel - cell * c_Stride) / float(c_Stride); // Where the pixel lies between its samples
	int2 lastCell = (int2(u_Frame.ViewportSize.xy) - 1) / c_Stride;

	float weightSum = 0.0;
	float visibilitySum = 0.0;
	float lowest = 1.0;
	float highest = 0.0;
	float leastBlur = c_ScreenShadowMaxBlurPixels;
	bool apart = false; // A sample the pixel would mix lies beyond the image or off its surface
	for (int corner = 0; corner < 4; corner++)
	{
		int2 offset = int2(corner & 1, corner >> 1);
		float2 bilinear = lerp(1.0 - between, between, float2(offset));
		float weight = bilinear.x * bilinear.y;
		if (!(weight > 0.0))
			continue;
		int2 other = cell + offset;
		if (any((other > lastCell)))
		{
			apart = true;
			continue;
		}
		int2 otherPixel = other * c_Stride;
		float otherDepth = u_Depth.Load(int3(otherPixel, 0)).r;
		if (!(otherDepth > 0.0))
		{
			apart = true;
			continue;
		}
		float distance = abs(dot(worldNormal, RelativePositionAt(otherPixel, otherDepth) - position));
		float facing = max(dot(normal, OctahedralDecode(u_Normals.Load(int3(otherPixel, 0)).xy)), 0.0);
		facing *= facing;
		facing *= facing;
		facing *= facing; // The eighth power, as the blur's
		float alike = clamp(1.0 - distance / tolerance, 0.0, 1.0) * facing;
		apart = apart || alike < c_SameSurface;
		weight *= alike;
		if (!(weight > 0.0))
			continue;
		float2 encoded = u_Source.Load(int3(other, 0)).rg;
		float visibility = encoded.r * encoded.r;
		visibilitySum += weight * visibility;
		weightSum += weight;
		lowest = min(lowest, visibility);
		highest = max(highest, visibility);
		leastBlur = min(leastBlur, encoded.g * c_ScreenShadowMaxBlurPixels);
	}
	if (weightSum > 1e-6 && (leastBlur >= c_SmoothBlur || (!apart && highest - lowest <= c_SharpEdge)))
		return sqrt(clamp(visibilitySum / weightSum, 0.0, 1.0));
	// The disk turns with the noise of the mask's pixel the pixel lies in, as the sample there did, so its grain follows the
	// pattern the blur smoothed instead of adding one of its own.
	float evaluated = EvaluateLocalShadowMask(pixel, cell, 1, GetDiskTaps()).r;
	// Beside a silhouette inside a penumbra (the samples on the pixel's surface agree and were blurred: only one off it or beyond
	// the image sent the pixel here), the fresh evaluation keeps the disk's grain the blur took from its neighbours: half of it
	// is the samples' smooth mean, which a pixel between them on its own surface takes.
	if (weightSum > 1e-6 && leastBlur > 0.0 && highest - lowest <= c_SharpEdge)
		return sqrt(clamp(0.5 * (evaluated * evaluated + visibilitySum / weightSum), 0.0, 1.0));
	return evaluated;
}
#endif

void st_Main()
{
#ifdef ST_LOCAL_SHADOW_MASK_UPSAMPLE
	o_Mask = float2(UpsampleLocalShadowMask(int2(st_FragCoord.xy)), 0.0);
#else
	// The mask's pixel turns the taps, so neighbours in the mask take different rotations for the blur to average.
	int2 maskPixel = int2(st_FragCoord.xy);
	// Half the disk's taps, at least 4: the blur takes their grain.
	o_Mask = EvaluateLocalShadowMask(maskPixel * c_Stride, maskPixel, c_Stride, max(GetDiskTaps() / 2, 4));
#endif
}

// --- Entry point ---
struct ST_Input
{
};
struct ST_Output
{
	[[vk::location(0)]] float2 o_Mask : SV_Target0;
};
ST_Output main(ST_Input input, float4 fragCoord : SV_Position, bool frontFacing : SV_IsFrontFace)
{
	st_FragCoord = fragCoord;
	st_FrontFacing = frontFacing;
	st_Main();
	ST_Output output;
	output.o_Mask = o_Mask;
	return output;
}
