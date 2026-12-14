#include "Include/Common.slang"

#define ST_LOCAL_SHADOW_SAMPLING
#define ST_LOCAL_SHADOW_SOFT_FILTER
#include "Include/LocalShadows.slang"

// A soft point or spot light's screen-space shadow mask (SceneRenderer::RenderSoftShadowMasks), as the sun's
// (Effects/ScreenShadows.frag) and rect lights' (Effects/AreaScreenShadows.frag): every opaque pixel of the depth prepass
// within the light's range on screen (the pass's scissor) gets the soft filter (Include/LocalShadows.slang,
// FilterSoftLocalShadow) at the surface the forward pass shades there, from the prepass's depth and geometric normal, and the
// radius Effects/ScreenShadowsBlur.frag smooths it over: none where the depth ranges classified it (lit, umbra) or the tent
// alone filtered, 0.35 of the penumbra's half-width in pixels where the disk's taps did, enough to take their grain. While the
// light changes between the fixed filter and the soft one (it gained or lost a mask: SceneRenderer::AssignSoftShadowMasks),
// the mask holds the fixed filter's result mixed with the soft one's by the soft one's share, its blur radius scaled with it,
// so the shadow changes by time, never at once. The light's strength (its fade) mixes the result toward lit. Output: red the
// square root of the visibility, green the blur radius over c_ScreenShadowMaxBlurPixels. Beyond the light's range nothing is
// lit by it (lit), and a surface facing away from it is its own shadow (dark, as the fixed filter's normal bias reads it).

Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Normals : register(t23); // The prepass's view-space geometric normal, octahedral

// RenderData::LocalShadowMaskParameters
struct LocalShadowMaskParameters
{
	float4 Light;  // xyz: the light's camera-relative position, w: its range
	float4 Filter; // x: its shadow slot, y: the soft filter's share (0: the fixed filter, 1: the soft one), zw: 0
};
[[vk::push_constant]] ConstantBuffer<LocalShadowMaskParameters> u_Mask;

static float2 o_Mask;

static const float c_ScreenShadowMaxBlurPixels = 16.0; // Effects/ScreenShadowsBlur.frag with ST_AREA_SHADOW_BLUR

void st_Main()
{
	int2 pixel = int2(st_FragCoord.xy);
	float depth = u_Depth.Load(int3(pixel, 0)).r;
	if (!(depth > 0.0))
	{
		o_Mask = float2(1.0, 0.0); // Nothing drawn
		return;
	}
	// The surface the forward pass shades at the pixel's center: the jittered matrices the prepass rasterized with.
	float2 uv = (float2(pixel) + 0.5) * u_Frame.ViewportSize.zw;
	float4 point = mul(u_Frame.InverseViewProjection, float4(UVToNDC(uv), depth, 1.0));
	float3 position = point.xyz / point.w;
	float viewDepth = -(mul(u_Frame.View, float4(position, 1.0))).z;
	float3 normal = normalize(mul(((float3x3)(u_Frame.InverseView)), OctahedralDecode(u_Normals.Load(int3(pixel, 0)).xy)));

	uint slot = uint(u_Mask.Filter.x + 0.5);
	float strength = clamp(u_LocalShadows[slot].Parameters.w, 0.0, 1.0);
	float3 toLight = u_Mask.Light.xyz - position;
	if (dot(toLight, toLight) >= u_Mask.Light.w * u_Mask.Light.w)
	{
		o_Mask = float2(1.0, 0.0);
		return;
	}
	if (dot(normal, toLight) <= 0.0)
	{
		o_Mask = float2(sqrt(1.0 - strength), 0.0);
		return;
	}
	LocalShadowLookup lookup;
	if (!FindLocalShadowLookup(slot, position, normal, lookup))
	{
		o_Mask = float2(1.0, 0.0);
		return;
	}
	SoftLocalShadowSample soft = FilterSoftLocalShadow(slot, lookup, normal, pixel);
	float visibility = soft.Visibility;
	float blur = 0.0;
	if (soft.DiskWeight > 0.0)
	{
		float pixelWorld = 2.0 * (u_Frame.CameraForward.w > 0.5 ? 1.0 : viewDepth) / (u_Frame.Projection[1][1] * u_Frame.ViewportSize.y);
		float radiusPixels = soft.PenumbraWorld / max(pixelWorld, 1e-12);
		blur = clamp(0.35 * radiusPixels * soft.DiskWeight, 1.0, c_ScreenShadowMaxBlurPixels);
	}
	float share = clamp(u_Mask.Filter.y, 0.0, 1.0);
	if (share < 1.0)
	{
		visibility = lerp(FilterFixedLocalShadow(slot, lookup, float2(pixel)), visibility, share);
		blur *= share;
	}
	visibility = lerp(1.0, visibility, strength);
	o_Mask = float2(sqrt(clamp(visibility, 0.0, 1.0)), blur / c_ScreenShadowMaxBlurPixels);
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
