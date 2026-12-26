#ifndef STRATA_RIPPLES_SLANG
#define STRATA_RIPPLES_SLANG

// The waves of rippling materials (MaterialRipples): their slopes at a place of the view, now and a frame ago. Shared by what shades
// such surfaces (Include/MaterialTextures.slang's AddRipples) and by what follows their planar reflections from frame to frame
// (Effects/PlanarSurfaces.comp). Includes Include/Scene.slang.

#include "Include/Scene.slang"

// What materials need of the view that draws them, worked out by each renderer for its own camera
// (SceneRenderer::UploadMaterialViews): the box-world materials' camera offsets (RenderData::BoxWorldOffset), a row each by
// MaterialData::ProjectionIndex, and from row TimeParams.y on the rippling materials' waves, ST_RIPPLE_ROWS rows each by
// MaterialData::RippleIndex: the waves (RenderData::RippleWave), then x: the seconds, times RippleSpeed, since the view's previous frame.
StructuredBuffer<float4> u_MaterialViews : register(t66);
#define ST_RIPPLE_WAVES 16u // MaterialRipples::c_WaveCount
#define ST_RIPPLE_ROWS  17u // MaterialRipples::c_RowCount

uint GetRippleRow(uint rippleIndex)
{
	return uint(u_Frame.TimeParams.y) + rippleIndex * ST_RIPPLE_ROWS;
}

// How much of a wave a footprint (`positionDx`, `positionDy`: a pixel's axes on the surface) can show: through a Gaussian filter half a
// pixel wide, which leaves nothing of waves shorter than two pixels, so that a lake neither sparkles nor shows patterns far away.
float GetShownWave(float4 wave, float3 positionDx, float3 positionDy)
{
	static const float c_Filter = 0.125; // Half the filter's variance in pixels
	float2 turns = float2(dot(wave.xy, positionDx.xz), dot(wave.xy, positionDy.xz));
	return exp(-c_Filter * dot(turns, turns));
}

// The slope along the world's X and Z the waves give the level plane at a camera-relative position, and the mean square of the slopes
// the footprint hides (`hidden`).
float2 GetRippleSlope(uint rippleIndex, float3 relativePosition, float3 positionDx, float3 positionDy, out float hidden)
{
	uint first = GetRippleRow(rippleIndex);
	float2 slope = float2(0.0, 0.0);
	hidden = 0.0;
	for (uint index = 0u; index < ST_RIPPLE_WAVES; index++)
	{
		float4 wave = u_MaterialViews[first + index];
		float shown = GetShownWave(wave, positionDx, positionDy);
		float2 steepest = wave.xy * wave.z;
		slope += steepest * (shown * cos(dot(wave.xy, relativePosition.xz) + wave.w));
		hidden += 0.5 * dot(steepest, steepest) * (1.0 - shown * shown);
	}
	return slope;
}

// How much more GetRippleSlope was at the same place of the world in the view's previous frame.
float2 GetRippleSlopeChange(uint rippleIndex, float3 relativePosition, float3 positionDx, float3 positionDy)
{
	uint first = GetRippleRow(rippleIndex);
	float seconds = u_MaterialViews[first + ST_RIPPLE_WAVES].x;
	float2 change = float2(0.0, 0.0);
	if (seconds <= 0.0)
		return change;
	for (uint index = 0u; index < ST_RIPPLE_WAVES; index++)
	{
		float4 wave = u_MaterialViews[first + index];
		float phase = dot(wave.xy, relativePosition.xz) + wave.w;
		float number2 = dot(wave.xy, wave.xy);
		float turned = seconds * sqrt(sqrt(number2) * (9.81 + 7.28e-5 * number2)); // MaterialRipples::GetFrequency
		change += wave.xy * (wave.z * GetShownWave(wave, positionDx, positionDy) * (cos(phase + turned) - cos(phase)));
	}
	return change;
}

#endif
