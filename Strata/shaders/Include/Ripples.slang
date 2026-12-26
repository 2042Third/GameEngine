#ifndef STRATA_RIPPLES_SLANG
#define STRATA_RIPPLES_SLANG

// The waves of rippling materials (MaterialRipples): their slopes at a place of the view, now and a frame ago. Shared by what shades
// such surfaces (Include/MaterialTextures.slang's AddRipples) and by what follows their planar reflections from frame to frame
// (Effects/PlanarSurfaces.comp). Includes Include/Scene.slang.

#include "Include/Scene.slang"

// What materials need of the view that draws them, worked out by each renderer for its own camera
// (SceneRenderer::UploadMaterialViews): the box-world materials' camera offsets (RenderData::BoxWorldOffset), a row each by
// MaterialData::ProjectionIndex, and from row TimeParams.y on the rippling materials' waves, ST_RIPPLE_ROWS rows each by
// MaterialData::RippleIndex: the waves (RenderData::RippleWave), then for two waves a row how far each turned since the view's previous
// frame (xy and zw: the angle's cosine less 1, and its sine; 0 where nothing moved), then the gusts (MaterialRipples::BuildGusts).
StructuredBuffer<float4> u_MaterialViews : register(t66);
#define ST_RIPPLE_WAVES 16u // MaterialRipples::c_WaveCount
#define ST_RIPPLE_GUSTS 3u  // MaterialRipples::c_GustCount
#define ST_RIPPLE_ROWS  27u // MaterialRipples::c_RowCount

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

// How much steeper than on average the waves are at a camera-relative position: the wind comes in gusts. `hidden`: the mean square of
// what the footprint does not show of them.
float GetGust(uint firstRow, float3 relativePosition, float3 positionDx, float3 positionDy, out float hidden)
{
	float strength = 1.0;
	hidden = 0.0;
	for (uint index = 0u; index < ST_RIPPLE_GUSTS; index++)
	{
		float4 gust = u_MaterialViews[firstRow + ST_RIPPLE_WAVES + ST_RIPPLE_WAVES / 2u + index];
		float shown = GetShownWave(gust, positionDx, positionDy);
		strength += gust.z * shown * cos(dot(gust.xy, relativePosition.xz) + gust.w);
		hidden += 0.5 * gust.z * gust.z * (1.0 - shown * shown);
	}
	return strength;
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
	float hiddenGusts;
	float gust = GetGust(first, relativePosition, positionDx, positionDy, hiddenGusts);
	hidden *= gust * gust + hiddenGusts;
	return slope * gust;
}

// A rippling material's waves as the pixels around one place see them: how much of each a pixel shows, and the gust there.
struct ShownWaves
{
	uint First; // Row
	float Shares[ST_RIPPLE_WAVES];
	float Gust;
};

ShownWaves GetShownWaves(uint rippleIndex, float3 relativePosition, float3 positionDx, float3 positionDy)
{
	ShownWaves waves;
	waves.First = GetRippleRow(rippleIndex);
	for (uint index = 0u; index < ST_RIPPLE_WAVES; index++)
		waves.Shares[index] = GetShownWave(u_MaterialViews[waves.First + index], positionDx, positionDy);
	float hiddenGusts;
	waves.Gust = GetGust(waves.First, relativePosition, positionDx, positionDy, hiddenGusts);
	return waves;
}

// How much more GetRippleSlope was at the same place of the world in the view's previous frame.
float2 GetRippleSlopeChange(ShownWaves waves, float3 relativePosition)
{
	float2 change = float2(0.0, 0.0);
	for (uint index = 0u; index < ST_RIPPLE_WAVES; index++)
	{
		float4 wave = u_MaterialViews[waves.First + index];
		float4 turns = u_MaterialViews[waves.First + ST_RIPPLE_WAVES + index / 2u];
		float2 turn = (index & 1u) != 0u ? turns.zw : turns.xy;
		float phase = dot(wave.xy, relativePosition.xz) + wave.w;
		// cos(phase + angle) - cos(phase)
		change += wave.xy * (wave.z * waves.Shares[index] * (cos(phase) * turn.x - sin(phase) * turn.y));
	}
	return change * waves.Gust;
}

#endif
