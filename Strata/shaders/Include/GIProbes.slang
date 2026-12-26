#ifndef STRATA_GI_PROBES_SLANG
#define STRATA_GI_PROBES_SLANG

// What global illumination's light passes share (GI/VoxelInject.comp, ProbeValidity.comp, ProbeWeights.comp, CascadeMarch.comp,
// FieldReduce.comp; Docs/DeveloperGuide.md, "Global illumination"): the voxel levels' textures, the probe passes' push
// constants, and SampleVoxels, the march's sample of the clipmap. Layouts: SceneRendererGlobalIllumination.cpp's light passes
// (b0 the frame's constants, b1 the GI's, b2 these push constants; SRV 6 the environment cube, sampler 8 linear clamp).

#include "Include/Common.slang"

#include "Include/GlobalIllumination.slang"
#include "Include/Scene.slang"

Texture3D<float4> u_GIMaterial0 : ST_GI_REGISTER(t, 41, 102);
Texture3D<float4> u_GIMaterial1 : ST_GI_REGISTER(t, 42, 103);
Texture3D<float4> u_GIMaterial2 : ST_GI_REGISTER(t, 43, 104);
Texture3D<float4> u_GIMaterial3 : ST_GI_REGISTER(t, 44, 105);
Texture3D<float4> u_GINormal0 : ST_GI_REGISTER(t, 45, 106);
Texture3D<float4> u_GINormal1 : ST_GI_REGISTER(t, 46, 107);
Texture3D<float4> u_GINormal2 : ST_GI_REGISTER(t, 47, 108);
Texture3D<float4> u_GINormal3 : ST_GI_REGISTER(t, 48, 109);
Texture3D<float4> u_GIRadiance0 : ST_GI_REGISTER(t, 49, 110);
Texture3D<float4> u_GIRadiance1 : ST_GI_REGISTER(t, 50, 111);
Texture3D<float4> u_GIRadiance2 : ST_GI_REGISTER(t, 51, 112);
Texture3D<float4> u_GIRadiance3 : ST_GI_REGISTER(t, 52, 113);
// Trilinear filtering of the toroidal levels (linear filtering, repeating addresses).
SamplerState u_GIRepeat : ST_GI_REGISTER(s, 12, 12);

// RenderData::GIProbePassParameters.
struct GIProbePassParameters
{
	uint4 Grid;          // xyz: the cascade's probes per axis; w: the cascade
	uint4 ParentGrid;    // xyz: the next cascade's probes per axis (0 for the top one); w: its directions per axis
	float4 Interval;     // x: spacing (m); y: the interval's start, z: its end plus its overlap (negative for the top: until the ray leaves); w: lead-in
	uint DirectionsPerAxis;
	uint MinimumLevel;
	uint Level;
	uint SubRays;        // CascadeMarch: each texel is the mean of SubRays x SubRays rays spread over it
#ifdef ST_GI_NEAR_PASS
	uint4 Near;          // RenderData::GINearProbePassParameters: x 1 when the parents are the top cascade's probes (the last near cascade)
#endif
};
[[vk::push_constant]] ConstantBuffer<GIProbePassParameters> u_Pass;

float4 SampleGIMaterial(uint level, float3 coordinate)
{
	if (level == 0u)
		return u_GIMaterial0.SampleLevel(u_GIRepeat, coordinate, 0.0);
	if (level == 1u)
		return u_GIMaterial1.SampleLevel(u_GIRepeat, coordinate, 0.0);
	if (level == 2u)
		return u_GIMaterial2.SampleLevel(u_GIRepeat, coordinate, 0.0);
	return u_GIMaterial3.SampleLevel(u_GIRepeat, coordinate, 0.0);
}

float4 SampleGINormal(uint level, float3 coordinate)
{
	if (level == 0u)
		return u_GINormal0.SampleLevel(u_GIRepeat, coordinate, 0.0);
	if (level == 1u)
		return u_GINormal1.SampleLevel(u_GIRepeat, coordinate, 0.0);
	if (level == 2u)
		return u_GINormal2.SampleLevel(u_GIRepeat, coordinate, 0.0);
	return u_GINormal3.SampleLevel(u_GIRepeat, coordinate, 0.0);
}

float4 SampleGIRadiance(uint level, float3 coordinate)
{
	if (level == 0u)
		return u_GIRadiance0.SampleLevel(u_GIRepeat, coordinate, 0.0);
	if (level == 1u)
		return u_GIRadiance1.SampleLevel(u_GIRepeat, coordinate, 0.0);
	if (level == 2u)
		return u_GIRadiance2.SampleLevel(u_GIRepeat, coordinate, 0.0);
	return u_GIRadiance3.SampleLevel(u_GIRepeat, coordinate, 0.0);
}

float4 LoadGIMaterial(uint level, int3 texel)
{
	if (level == 0u)
		return u_GIMaterial0.Load(int4(texel, 0));
	if (level == 1u)
		return u_GIMaterial1.Load(int4(texel, 0));
	if (level == 2u)
		return u_GIMaterial2.Load(int4(texel, 0));
	return u_GIMaterial3.Load(int4(texel, 0));
}

float4 LoadGINormal(uint level, int3 texel)
{
	if (level == 0u)
		return u_GINormal0.Load(int4(texel, 0));
	if (level == 1u)
		return u_GINormal1.Load(int4(texel, 0));
	if (level == 2u)
		return u_GINormal2.Load(int4(texel, 0));
	return u_GINormal3.Load(int4(texel, 0));
}

// The clipmap's occupancy at a camera-relative point, blended over the levels from `minimumLevel` up that hold it
// (GetLevelWeight), and the finest of them (ST_GI_MAX_VOXEL_LEVELS: no level holds it, the point left the clipmap).
float SampleOccupancy(float3 position, uint minimumLevel, out uint finest)
{
	float occupancy = 0.0;
	float remaining = 1.0;
	finest = ST_GI_MAX_VOXEL_LEVELS;
	for (uint level = minimumLevel; level < u_GI.Dimensions.w && remaining > 0.0; level++)
	{
		float weight = GetLevelWeight(level, position);
		if (weight <= 0.0)
			continue;
		if (finest == ST_GI_MAX_VOXEL_LEVELS)
			finest = level;
		occupancy += remaining * weight * SampleGIMaterial(level, GetVoxelTextureCoordinate(level, position)).a;
		remaining *= 1.0 - weight;
	}
	return occupancy;
}

// The light leaving the surface voxels around a camera-relative point toward `direction` (scaled luminance), blended as the
// occupancy is: each level's radiance is stored times its surface weight (alpha), so rgb / a is the surfaces' radiance alone. A
// surface faces the ray by its normal (back faces send nothing; double-sided voxels send to both sides; LAB's facing weight).
float3 SampleSurfaceRadiance(float3 position, uint minimumLevel, float3 direction)
{
	float4 radiance = float4(0.0, 0.0, 0.0, 0.0);
	float4 normal = float4(0.0, 0.0, 0.0, 0.0);
	float remaining = 1.0;
	for (uint level = minimumLevel; level < u_GI.Dimensions.w && remaining > 0.0; level++)
	{
		float weight = GetLevelWeight(level, position);
		if (weight <= 0.0)
			continue;
		float3 coordinate = GetVoxelTextureCoordinate(level, position);
		radiance += remaining * weight * SampleGIRadiance(level, coordinate);
		normal += remaining * weight * SampleGINormal(level, coordinate);
		remaining *= 1.0 - weight;
	}
	if (radiance.a <= 1e-6)
		return float3(0.0, 0.0, 0.0);
	float normalLength = length(normal.xyz);
	float facing = normalLength > 1e-4 ? smoothstep(-0.15, 0.25, dot(-direction, normal.xyz / normalLength)) : 1.0;
	// Double-sided voxels (w 0.5) light both sides; one-sided (w 1) and two-sided (w -1, dark) ones keep the facing.
	float doubleSided = saturate(1.0 - abs(normal.w / max(radiance.a, 1e-4) - 0.5) * 4.0);
	return radiance.rgb / radiance.a * lerp(facing, 1.0, doubleSided);
}

// The surfaces' normal around a camera-relative point, blended as the occupancy is (unnormalized: zero where no surface faces
// it, inside solids and between two-sided faces).
float3 SampleSurfaceNormal(float3 position, uint minimumLevel)
{
	float3 normal = float3(0.0, 0.0, 0.0);
	float remaining = 1.0;
	for (uint level = minimumLevel; level < u_GI.Dimensions.w && remaining > 0.0; level++)
	{
		float weight = GetLevelWeight(level, position);
		if (weight <= 0.0)
			continue;
		normal += remaining * weight * SampleGINormal(level, GetVoxelTextureCoordinate(level, position)).xyz;
		remaining *= 1.0 - weight;
	}
	return normal;
}

// One level's occupancy and surface normal at a camera-relative point (no blend: world data alone), for a point the level holds.
float SampleLevelOccupancy(uint level, float3 position)
{
	return SampleGIMaterial(level, GetVoxelTextureCoordinate(level, position)).a;
}

float3 SampleLevelSurfaceNormal(uint level, float3 position)
{
	return SampleGINormal(level, GetVoxelTextureCoordinate(level, position)).xyz;
}

// A probe's position, camera-relative: the field's minimum corner plus (index + 0.5) spacings.
float3 GetProbePosition(uint3 index, float spacing)
{
	return u_GI.FieldOrigin.xyz + (float3(index) + 0.5) * spacing;
}

// The near cascades (GlobalIlluminationLayout::NearProbes) run ProbeValidity, ProbeWeights, CascadeMarch and FieldReduce as their
// own variants (ST_GI_NEAR_PASS: GI/ProbeValidityNear.comp...): every near grid has u_GI.NearOrigin's minimum corner, and its
// parents are the next near cascade's probes, or the top cascade's for the last (u_Pass.Near.x). The field's passes compile
// without a trace of them, to the SPIR-V they had before the near probes, and push the 64 bytes they did: the field's history needs
// the same results, to the bit, in every compile of a pass, and the driver compiled a pass that branched on the push constants
// differently from one pipeline to the next (harmonics and depth moments a unit in the last place apart between two renderers).

// A probe of the dispatch's grid, camera-relative: the near probes' minimum corner or the field's plus (index + 0.5) spacings.
float3 GetPassProbePosition(uint3 index, float spacing)
{
#ifdef ST_GI_NEAR_PASS
	return u_GI.NearOrigin.xyz + (float3(index) + 0.5) * spacing;
#else
	return GetProbePosition(index, spacing);
#endif
}

// A probe's center in its parents' probe coordinates (the next cascade's probe j centered at j + 0.5): ((i + 0.5) s - 0.5 (2 s)) /
// (2 s) where its 2 x 2 x 2 children share a parent (the field's cascades, and the near cascades but the last, which share one
// minimum corner); the last near cascade's from where its grid lies among the top cascade's (u_GI.NearParent). The floor is the
// first of its eight parents, the rest the trilinear fractions.
float3 GetParentCoordinate(uint3 index, float spacing)
{
#ifdef ST_GI_NEAR_PASS
	if (u_Pass.Near.x != 0u)
		return u_GI.NearParent.xyz + (float3(index) + 0.5) * (spacing / u_GI.NearParent.w) - 0.5;
#endif
	return (float3(index) - 0.5) * 0.5;
}

// The spacing of a dispatch's parents: twice its own, the top cascade's for the last near cascade.
float GetParentSpacing(float spacing)
{
#ifdef ST_GI_NEAR_PASS
	if (u_Pass.Near.x != 0u)
		return u_GI.NearParent.w;
#endif
	return 2.0 * spacing;
}

// A parent's position, camera-relative: in the near grids' (but the last near cascade's parents) or the field's.
float3 GetParentPosition(uint3 parent, float parentSpacing)
{
#ifdef ST_GI_NEAR_PASS
	if (u_Pass.Near.x == 0u)
		return u_GI.NearOrigin.xyz + (float3(parent) + 0.5) * parentSpacing;
#endif
	return GetProbePosition(parent, parentSpacing);
}

// What the sky sends along a direction a ray leaves the clipmap by (scaled luminance): the environment cube's level about a
// top-cascade direction's size times its intensity, or the constant ambient without an environment.
float3 GetSkyRadiance(float3 direction)
{
	float3 sky = u_Frame.EnvironmentParams.w > 0.0
		? u_EnvironmentMap.SampleLevel(u_LinearClampSampler, RotateEnvironmentDirection(direction), ST_GI_SKY_LEVEL).rgb * u_Frame.EnvironmentParams.x
		: u_Frame.AmbientColor.rgb;
	return min(SanitizeHDR(sky) * ST_GI_RADIANCE_SCALE, float3(ST_GI_MAX_RADIANCE, ST_GI_MAX_RADIANCE, ST_GI_MAX_RADIANCE));
}

#endif
