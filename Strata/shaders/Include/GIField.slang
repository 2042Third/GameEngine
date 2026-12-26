#ifndef STRATA_GI_FIELD_SLANG
#define STRATA_GI_FIELD_SLANG

// Global illumination's irradiance field as the scene passes read it (Docs/DeveloperGuide.md, "Global illumination"): b3 of the
// scene layout (RenderData::GIFieldConstants, zero without GI), the field's harmonics (SRV 35) and ambient cubes (SRV 55), cascade
// 0's validity (SRV 37), its probes' depth moments (SRV 54) and voxel levels 0-2 (SRV 38-40) for the gather's visibility; in the
// forward shaders' near twins (ST_GI_FIELD_NEAR_PROBES: Scene/Forward.frag.slang's ST_FORWARD_FIELD_NEAR) also the near probes'
// harmonics, ambient cubes, validity and depth moments (SRV 61-64; GlobalIlluminationLayout::NearProbes). Everything is world
// data: no screen input.

#include "Include/Common.slang"

#include "Include/GlobalIllumination.slang"
#include "Include/SphericalHarmonics.slang"

struct GIFieldConstants
{
	float4 FieldOrigin;          // xyz: the field's minimum corner, camera-relative (cascade 0's probe i at + (i + 0.5) spacings); w: s0
	float4 FieldSize;            // xyz: cascade 0's probes per axis; w: 1 when the field is used this frame (ran, not pending)
	float4 FieldFade;            // xyz: the half extents around FieldCenter where the field's weight reaches 0 (m); w: the fade (m)
	float4 VoxelOrigin[3];       // Levels 0-2: xyz the window's minimum corner, camera-relative (m); w the voxel size, 0 when not valid
	int4 VoxelTexel[3];          // xyz: the minimum corner's texel
	int4 VoxelValidMinimum[3];   // xyz: the valid box's first voxel, relative to the window's minimum corner
	int4 VoxelValidMaximum[3];   // xyz: one past its last voxel
	float4 VoxelDimensions;      // xyz: voxels per axis; w: 1 when drawn points in gaps the voxels close take the gap's light
	int4 FieldTexel;             // xyz: the field's textures hold probe i at texel (i + FieldTexel) mod the grid (toroidal); w: 1 when
	                             // drawn points take the never-black floor (ApplyNeverBlack)
	float4 FieldCenter;          // xyz: the camera the field follows, camera-relative (0, but in a mirrored view); w: 1 when its probes' rays
	                             // were traced against the triangles
#ifdef ST_GI_FIELD_NEAR_PROBES
	float4 NearOrigin;           // The near probes: xyz their grid's minimum corner, camera-relative; w their spacing
	float4 NearSize;             // xyz: the near probes per axis; w: 1 when they are used this frame
	float4 NearFade;             // xyz: the half extents of the box NearBias.z above FieldCenter where their weight reaches 0 (m); w: the fade (m)
	int4 NearTexel;              // xyz: their textures hold near probe i at texel (i + NearTexel) mod the grid (toroidal)
	float4 NearBias;             // x: the lookup point's move along the normal, y: the visibility point's toward the viewer (m); z:
	                             // the height of their reach's center above FieldCenter (level 0's window's, below it)
#endif
};
ConstantBuffer<GIFieldConstants> u_GIField : ST_GI_REGISTER(b, 3, 7);

#ifdef ST_GI_FIELD_AMBIENT_CUBE
Texture3D<float4> u_GIFieldCubes : ST_GI_REGISTER(t, 35, 95);
#else
Texture3D<float4> u_GIFieldHarmonics : register(t35);
Texture3D<float4> u_GIFieldCubes : register(t55);
#endif
Texture3D<float4> u_GIFieldValidity : ST_GI_REGISTER(t, 37, 96);
Texture3D<float4> u_GIFieldVoxels0 : ST_GI_REGISTER(t, 38, 97);
Texture3D<float4> u_GIFieldVoxels1 : ST_GI_REGISTER(t, 39, 98);
Texture3D<float4> u_GIFieldVoxels2 : ST_GI_REGISTER(t, 40, 99);
Texture3D<uint> u_GIFieldDepth : ST_GI_REGISTER(t, 54, 100); // Two halves a texel (PackHalf2x16): the mean and the variance
// Each probe of cascade 0's bound for the never-black floor (FieldReduce.comp: GetFieldBound of its faces' largest luminance), a
// texel a probe where the faces' textures hold it (toroidal, GetTexelProbe), written with its faces.
Texture3D<float> u_GIFieldBound : ST_GI_REGISTER(t, 65, 101);
#ifdef ST_GI_FIELD_NEAR_PROBES
Texture3D<float4> u_GINearHarmonics : register(t61);
Texture3D<float4> u_GINearCubes : register(t62);
Texture3D<float4> u_GINearValidity : register(t63);
Texture3D<uint> u_GINearDepth : register(t64); // As SRV 54
#endif

// The field's weight at a camera-relative point: 1 within its full extent around its camera, falling to 0 over the fade (by the
// distance from that camera, not from the snapped field, so it moves continuously), times FieldSize.w (0 while pending).
float GetFieldWeight(float3 position)
{
	float3 margin = u_GIField.FieldFade.xyz - abs(position - u_GIField.FieldCenter.xyz);
	return u_GIField.FieldSize.w * saturate(min(margin.x, min(margin.y, margin.z)) / max(u_GIField.FieldFade.w, 1e-4));
}

float SampleFieldVoxels(uint level, SamplerState repeat, float3 coordinate)
{
	if (level == 0u)
		return u_GIFieldVoxels0.SampleLevel(repeat, coordinate, 0.0).a;
	if (level == 1u)
		return u_GIFieldVoxels1.SampleLevel(repeat, coordinate, 0.0).a;
	return u_GIFieldVoxels2.SampleLevel(repeat, coordinate, 0.0).a;
}

// Whether a camera-relative point lies in a level's valid box, less ST_GI_LEVEL_GUARD_VOXELS (trilinear filtering reads beyond).
bool IsInFieldLevel(uint level, float3 position)
{
	float voxel = u_GIField.VoxelOrigin[level].w;
	if (voxel <= 0.0)
		return false;
	float3 local = (position - u_GIField.VoxelOrigin[level].xyz) / voxel;
	return all(local >= float3(u_GIField.VoxelValidMinimum[level].xyz) + ST_GI_LEVEL_GUARD_VOXELS)
		&& all(local <= float3(u_GIField.VoxelValidMaximum[level].xyz) - ST_GI_LEVEL_GUARD_VOXELS);
}

// The finest of levels 0-2 whose valid box holds both points (3: none).
uint FindFieldLevel(float3 a, float3 b)
{
	[loop]
	for (uint level = 0u; level < 3u; level++)
	{
		if (IsInFieldLevel(level, a) && IsInFieldLevel(level, b))
			return level;
	}
	return 3u;
}

float SampleFieldOccupancy(uint level, SamplerState repeat, float3 position)
{
	float voxel = u_GIField.VoxelOrigin[level].w;
	float3 coordinate = ((position - u_GIField.VoxelOrigin[level].xyz) / voxel + float3(u_GIField.VoxelTexel[level].xyz)) / u_GIField.VoxelDimensions.xyz;
	return SampleFieldVoxels(level, repeat, coordinate);
}

// The transmittance through the voxels from a probe to the point it lights (the gather's guard against walls):
// ST_GI_GATHER_GUARD_STEPS samples at fixed fractions of the segment, under a voxel apart over a cell's diagonal at either
// quality (a fixed count, so it changes continuously with the point), through the finest of levels 0-2 whose valid box holds
// both ends; none holds them: 0 (nothing tells whether a wall lies between, and dark is never a leak). Chebyshev's bound on a
// probe's 64 directions lets a thin wall seen at a grazing angle through; a solid voxel on the segment does not.
float GetFieldTransmittance(SamplerState repeat, float3 from, float3 to)
{
	uint level = FindFieldLevel(from, to);
	if (level >= 3u)
		return 0.0;
	float transmittance = 1.0;
	[loop]
	for (uint step = 0u; step < ST_GI_GATHER_GUARD_STEPS; step++)
	{
		float3 position = lerp(from, to, (float(step) + 0.5) / float(ST_GI_GATHER_GUARD_STEPS));
		transmittance *= 1.0 - smoothstep(ST_GI_GATHER_GUARD_CORE.x, ST_GI_GATHER_GUARD_CORE.y, SampleFieldOccupancy(level, repeat, position));
	}
	return transmittance;
}

// The point the gather's probes are asked about, moved out of a solid it lies in: within about a voxel of a perpendicular wall,
// floor or object (a concave corner, a contact) the biased point lies in that surface's voxels, where every probe's guard and
// grazing distances would hide it. Down the occupancy's gradient, ST_GI_GATHER_PUSH_STEPS times at most a voxel of the finest
// level holding it, each by how far its occupancy lies into ST_GI_GATHER_PUSH_OCCUPANCY (continuous: no step where a point starts
// to move). The gradient leads out on the side the point is nearer, so it never crosses a wall thicker than two voxels.
float3 PushOutOfSolid(SamplerState repeat, float3 position)
{
	uint level = FindFieldLevel(position, position);
	if (level >= 3u)
		return position;
	float h = u_GIField.VoxelOrigin[level].w;
	[loop]
	for (uint step = 0u; step < ST_GI_GATHER_PUSH_STEPS; step++)
	{
		float push = smoothstep(ST_GI_GATHER_PUSH_OCCUPANCY.x, ST_GI_GATHER_PUSH_OCCUPANCY.y, SampleFieldOccupancy(level, repeat, position));
		if (push <= 0.0)
			break;
		float3 gradient = float3(
			SampleFieldOccupancy(level, repeat, position + float3(h, 0.0, 0.0)) - SampleFieldOccupancy(level, repeat, position - float3(h, 0.0, 0.0)),
			SampleFieldOccupancy(level, repeat, position + float3(0.0, h, 0.0)) - SampleFieldOccupancy(level, repeat, position - float3(0.0, h, 0.0)),
			SampleFieldOccupancy(level, repeat, position + float3(0.0, 0.0, h)) - SampleFieldOccupancy(level, repeat, position - float3(0.0, 0.0, h)));
		float gradientLength = length(gradient);
		if (gradientLength < 1e-4)
			break;
		position -= gradient / gradientLength * (push * h);
	}
	return position;
}

// Cascade 0's field: GetTexelProbeField, ReadStoredAmbientCubeField, ReadProbeIrradianceField, LiesBeforeProbeHitsField,
// GatherProbesField and SampleIrradianceField (Include/GIFieldGrid.slang), its gather's biases ST_GI_GATHER_NORMAL_BIAS and
// ST_GI_GATHER_VIEW_BIAS of its spacing. In the near twins its functions end in Cascade0 instead, and SampleIrradianceField (below)
// blends cascade 0's light with the near probes'.
#ifdef ST_GI_FIELD_NEAR_PROBES
#define ST_GI_GRID(name) name##Cascade0
#else
#define ST_GI_GRID(name) name##Field
#endif
#define ST_GI_GRID_ORIGIN u_GIField.FieldOrigin.xyz
#define ST_GI_GRID_SPACING u_GIField.FieldOrigin.w
#define ST_GI_GRID_SIZE int3(u_GIField.FieldSize.xyz)
#define ST_GI_GRID_TEXEL u_GIField.FieldTexel.xyz
#define ST_GI_GRID_CUBES u_GIFieldCubes
#define ST_GI_GRID_HARMONICS u_GIFieldHarmonics
#define ST_GI_GRID_VALIDITY u_GIFieldValidity
#define ST_GI_GRID_DEPTH u_GIFieldDepth
#define ST_GI_GRID_NORMAL_BIAS(spacing) (ST_GI_GATHER_NORMAL_BIAS * spacing)
#define ST_GI_GRID_VIEW_BIAS(spacing) (ST_GI_GATHER_VIEW_BIAS * spacing)
#include "Include/GIFieldGrid.slang"

// A probe of cascade 0's grid read along a normal (the probes view).
float4 ReadAmbientCube(int3 gridProbe, float3 normal)
{
	return ST_GI_GRID(ReadStoredAmbientCube)(ST_GI_GRID(GetTexelProbe)(gridProbe), normal);
}

// Never black (Docs/DeveloperGuide.md, "Global illumination": Never black): `light`, the field's irradiance at a drawn point as the
// join draws it (SampleIrradianceField's, times the screen-space occlusion), raised to at least ST_GI_GATHER_NEVER_BLACK of the
// light of cascade 0's eight probes about the point ST_GI_GATHER_FLOOR_REACH meters from it toward the viewer (no further than the
// camera), as they would light the point: each by its trilinear weight there, its facing from the point, its validity and what it
// sees of that point (GetFieldTransmittance: a probe beyond a wall gives nothing, so sealed rooms stay dark), read along the shading
// normal from its ambient cube, normalized by the weights' sum but by no less than ST_GI_GATHER_FLOOR_WEIGHT (so the floor fades
// out continuously where those probes are dead: more than about two meters into a gap). The camera sees the surface, so the way
// toward it is open.
// - After the screen-space occlusion, not before: the floor stands for the light bounces leave deep in a gap (the triangle
//   tracer's 0.053 of the open ground's light 0.5-1 m under the yard's car), occlusion and all, and occluded again by the
//   screen's AO it left the strip under the car black in the lit frame. The material's occlusion (crevices below a pixel) still
//   darkens it.
// - By luminance: `light` keeps its color and takes the floor's for the part the floor adds (light + floor (1 - L(light) /
//   L(floor)) has the floor's luminance and meets `light` where their luminances meet), so a corner lit by a saturated bounce
//   keeps its hue.
// - Once, on cascade 0's probes: in the near twins the near probes' blend gives the light, and a floor of a twentieth needs no
//   finer probes (cascade 0's grid holds every point the near probes hold).
// - Exactly skipped where it cannot raise anything: the floor is a weighted mean of no more than its probes' light, each at most
//   its probe's bound (u_GIFieldBound), so where L(light) is at least ST_GI_GATHER_NEVER_BLACK of the eight bounds the result is
//   `light` and the probes' cubes, weights and marches are not read. That leaves eight reads of one texel a pixel; the
//   first form read every probe's validity and cube in every pixel, and cost 0.36-0.5 ms of the opaque pass at 3840x2160.
// The share is a guess, not a measure: about the tracer's light 0.5-1 m under the car (0.08 read 1.4 times it there). The reach
// is in meters, not spacings: four spacings reached 4 m at Low and darkened its creases against the light farther from them.
// GlobalIlluminationSettings::NeverBlack (FieldTexel.w 0) turns it off.
float3 ApplyNeverBlack(SamplerState repeat, float3 position, float3 geometricNormal, float3 shadingNormal, float3 viewDirection, float3 light)
{
	if (u_GIField.FieldTexel.w <= 0)
		return light;
	float spacing = ST_GI_GRID_SPACING;
	int3 grid = ST_GI_GRID_SIZE;
	float toward = min(ST_GI_GATHER_FLOOR_REACH, length(position));
	float3 viewerPoint = position + geometricNormal * ST_GI_GRID_NORMAL_BIAS(spacing) + viewDirection * toward;
	float3 coordinate = (viewerPoint - ST_GI_GRID_ORIGIN) / spacing - 0.5;
	int3 base = int3(floor(coordinate));
	float brightest = 0.0;
	[unroll]
	for (uint corner = 0u; corner < 8u; corner++)
	{
		int3 probe = base + int3(int(corner & 1u), int((corner >> 1) & 1u), int((corner >> 2) & 1u));
		if (all(probe >= int3(0, 0, 0)) && all(probe < grid))
			brightest = max(brightest, u_GIFieldBound.Load(int4(ST_GI_GRID(GetTexelProbe)(probe), 0)));
	}
	float lightLuminance = GetFieldLuminance(light);
	if (lightLuminance >= ST_GI_GATHER_NEVER_BLACK * brightest)
		return light;
	float3 fraction = coordinate - float3(base);
	float3 sum = float3(0.0, 0.0, 0.0);
	float total = 0.0;
	[loop]
	for (uint corner = 0u; corner < 8u; corner++)
	{
		int3 offset = int3(int(corner & 1u), int((corner >> 1) & 1u), int((corner >> 2) & 1u));
		int3 probe = base + offset;
		if (any(probe < int3(0, 0, 0)) || any(probe >= grid))
			continue;
		int3 stored = ST_GI_GRID(GetTexelProbe)(probe);
		float4 validity4 = ST_GI_GRID_VALIDITY.Load(int4(probe, 0));
		float3 probePosition = ST_GI_GRID_ORIGIN + (float3(probe) + 0.5) * spacing + DecodeProbeMove(validity4, spacing);
		float3 toProbe = probePosition - position;
		float facing = smoothstep(-0.05, 0.25, dot(toProbe * rsqrt(max(dot(toProbe, toProbe), 1e-8)), geometricNormal));
		float3 trilinear3 = select(offset != int3(0, 0, 0), fraction, 1.0 - fraction);
		float weight = trilinear3.x * trilinear3.y * trilinear3.z * facing * validity4.r;
		if (weight <= 0.0)
			continue;
		weight *= GetFieldTransmittance(repeat, probePosition, viewerPoint);
		if (weight <= 0.0)
			continue;
		sum += weight * ST_GI_GRID(ReadStoredAmbientCube)(stored, shadingNormal).rgb;
		total += weight;
	}
	float3 floorLight = sum * (ST_GI_GATHER_NEVER_BLACK / max(total, ST_GI_GATHER_FLOOR_WEIGHT));
	float floorLuminance = GetFieldLuminance(floorLight);
	if (lightLuminance >= floorLuminance)
		return light;
	return light + floorLight * (1.0 - lightLuminance / floorLuminance);
}

#undef ST_GI_GRID
#undef ST_GI_GRID_ORIGIN
#undef ST_GI_GRID_SPACING
#undef ST_GI_GRID_SIZE
#undef ST_GI_GRID_TEXEL
#undef ST_GI_GRID_CUBES
#undef ST_GI_GRID_HARMONICS
#undef ST_GI_GRID_VALIDITY
#undef ST_GI_GRID_DEPTH
#undef ST_GI_GRID_NORMAL_BIAS
#undef ST_GI_GRID_VIEW_BIAS

#ifdef ST_GI_FIELD_NEAR_PROBES
// The near probes (GlobalIlluminationLayout::NearProbes): the same gather on their grid (GatherProbesNear, SampleIrradianceNear...),
// its biases in voxels of level 0 (RenderData::c_GINearGatherNormalBiasVoxels and c_GINearGatherViewBiasVoxels, passed in
// meters): a quarter of a near spacing left the visibility point within a perpendicular surface's voxels, where every guard hid
// it (research/gi-blotches.md's rc-s025: a dark line 0.1-0.2 m off concave corners).
#define ST_GI_GRID(name) name##Near
#define ST_GI_GRID_ORIGIN u_GIField.NearOrigin.xyz
#define ST_GI_GRID_SPACING u_GIField.NearOrigin.w
#define ST_GI_GRID_SIZE int3(u_GIField.NearSize.xyz)
#define ST_GI_GRID_TEXEL u_GIField.NearTexel.xyz
#define ST_GI_GRID_CUBES u_GINearCubes
#define ST_GI_GRID_HARMONICS u_GINearHarmonics
#define ST_GI_GRID_VALIDITY u_GINearValidity
#define ST_GI_GRID_DEPTH u_GINearDepth
#define ST_GI_GRID_NORMAL_BIAS(spacing) u_GIField.NearBias.x
#define ST_GI_GRID_VIEW_BIAS(spacing) u_GIField.NearBias.y
#include "Include/GIFieldGrid.slang"
#undef ST_GI_GRID
#undef ST_GI_GRID_ORIGIN
#undef ST_GI_GRID_SPACING
#undef ST_GI_GRID_SIZE
#undef ST_GI_GRID_TEXEL
#undef ST_GI_GRID_CUBES
#undef ST_GI_GRID_HARMONICS
#undef ST_GI_GRID_VALIDITY
#undef ST_GI_GRID_DEPTH
#undef ST_GI_GRID_NORMAL_BIAS
#undef ST_GI_GRID_VIEW_BIAS

// The near probes' weight at a camera-relative point: 1 within their full extent of the box around their reach's center (level 0's
// window's center, NearBias.z above the camera), falling to 0 over their fade (by the distance from the camera, as
// GetFieldWeight), 0 where they are not used this frame.
float GetNearWeight(float3 position)
{
	float3 margin = u_GIField.NearFade.xyz - abs(position - u_GIField.FieldCenter.xyz - float3(0.0, u_GIField.NearBias.z, 0.0));
	return u_GIField.NearSize.w * saturate(min(margin.x, min(margin.y, margin.z)) / max(u_GIField.NearFade.w, 1e-4));
}

// The field's irradiance over pi at a camera-relative surface point for a shading normal in the near twins (SampleIrradianceField
// elsewhere, Include/GIFieldGrid.slang, with these arguments): cascade 0's (SampleIrradianceCascade0) and the near probes'
// (SampleIrradianceNear) blended over the near probes' fade (GetNearWeight). The near probes resolve what cascade 0's probes blur
// or leak (they differ by up to a third on floors by walls), so the fade moves the light over to theirs gradually as a surface
// comes near.
float4 SampleIrradianceField(SamplerState repeat, float3 position, float3 geometricNormal, float3 shadingNormal, float3 viewDirection,
	bool pushOut, out float openShare)
{
	openShare = 1.0;
	float nearWeight = GetNearWeight(position);
	float4 field = float4(0.0, 0.0, 0.0, 0.0);
	if (nearWeight < 1.0)
		field = SampleIrradianceCascade0(repeat, position, geometricNormal, shadingNormal, viewDirection, pushOut, openShare);
	if (nearWeight > 0.0)
	{
		float nearOpenShare;
		float4 nearLight = SampleIrradianceNear(repeat, position, geometricNormal, shadingNormal, viewDirection, pushOut, nearOpenShare);
		field = float4(lerp(field.rgb, nearLight.rgb, nearWeight), nearLight.a);
		openShare = lerp(openShare, nearOpenShare, nearWeight);
	}
	return field;
}
#endif

#endif
