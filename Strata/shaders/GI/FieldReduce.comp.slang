#include "Include/Common.slang"

#include "Include/GIMerge.slang"
#include "Include/SphericalHarmonics.slang"

// Cascade 0 and the irradiance field (Docs/DeveloperGuide.md, "Global illumination"): a group per cascade-0 probe, a thread per
// direction of its tile (cascade 1's directions: the layout gives cascade 0 as many). Each thread marches its own ray over cascade
// 0's interval and overlap (GI/CascadeMarch.comp's march), continues it into cascade 1's merged ray of the same direction (the
// probe's weights over its eight parents: Include/GIMerge.slang, as CascadeMarch merges) and adds the result, times the direction's
// solid angle and its cosine to each face's axis, to the probe's ambient cube; the group sums the faces. Six faces (+X, -X, +Y, -Y,
// +Z, -Z) at (3x + f % 3, 2y + f / 3, z): rgb irradiance over pi (the radiance of a white Lambertian surface facing the face's
// axis), a the share of the sky the face sees, each normalized by its directions' cosine sum (C_f: a uniform radiance gives every
// face exactly that radiance). Every direction is gated by its own ray: a separate reduce of a 16-direction cascade 0 gated four of cascade
// 1's directions at once by one coarse ray (a wall beside the probe hid light its other directions reach, about a fifth of a
// room's bounce). A dead probe writes zero.
// The probe's visibility for the forward gather (DDGI's depth moments, Majercik et al. 2019; ideas only): each ray's distance
// to its first hit over cascade 0's march (the absorbed shares' mean, what passes counted at the march's end) as its mean and
// variance (meters), filtered over neighbouring rays, a texel of an ST_GI_FIELD_DEPTH_TEXELS octahedral tile per ray at
// (probe.xy * texels + texel, probe.z): the interior is the rays' own 8 x 8 directions, the border repeats it across the
// octahedron's edges (GetDepthTileSource), and the gather's bilinear read blends neighbouring texels as a mixture. The texels'
// axes are fixed; the rays are turned by the frame's rotation, and each texel filters whichever rays lie near its axis. A dead
// probe writes zero (it is never read).
// The history (Docs/DeveloperGuide.md, "Global illumination": History): the rays of every cascade turn every frame by the
// frame's rotation (RotateFrameDirection; a cycle of c_GIHistoryTurns rotations), so each frame sees what the last ones
// missed; the probe blends this frame's faces and harmonics into their running means (o_FieldMean, o_IrradianceMean) with the
// weight 1 / n, n the frames it has accumulated (at most the frame's u_GI.HistoryLimits.x: c_GIHistoryFrames, fewer while
// the light changes), fewer where its own light changed (UpdateHistory), and the means into what is drawn (o_Field,
// o_Irradiance) over half as many frames (s_OutputWeight): two running means in a row leave about as much of each frame's
// error as one, but a frame moves the second by about the square of its weight (the first's step, a frame's error over n,
// over n / 2 again), so a still or strafing view does not shimmer as the rays turn, and a still view's means, averaging the
// same cycle over and over, come to rest (BlendDrawn: to the last unit of the halves drawn). Near something that moves
// (u_HistoryRegions) n is as short as the probe's noise allows (at least ST_GI_HISTORY_MOVER_FRAMES), rising to the full
// length from ST_GI_HISTORY_MOVER_REACH.x to .y spacings away, so a mover's shade follows it; where a history that went on
// shortens, what is drawn still takes at most 1 / ST_GI_HISTORY_OUTPUT_FRAMES of the means. The depth moments blend once,
// with the weight 1 / n: a depth texel whose surfaces came nearer than its history's spread takes the new moments whole (an
// opened gap that closes never leaves the guard skipped), one whose surfaces went farther blends at least half.
// A probe starts again when the history does not go on (u_GI.History.w 0: a cut, another render scene), when it scrolled in (not
// in the history's grid), when it was dead, or when it moved more than ST_GI_HISTORY_MOVE spacings (traced: it
// keeps ST_GI_HISTORY_MOVER_FRAMES frames then, for its rays' start follows what moves beside it). The textures are toroidal
// (probe i at texel (i + FieldTexel) mod the grid), so a probe keeps its texels while the field scrolls, and the blend reads and
// writes them in place: each group owns its probe's texels. Re-injection (GI/VoxelInject.comp) reads this frame's faces alone
// (o_FrameField): a blended field fed back into the voxels would slow every bounce by the history's length.
// The probe's irradiance as drawn (the scene passes read it; re-injection keeps the faces): the same rays projected on the real
// spherical harmonics of bands 0-2 (Include/SphericalHarmonics.slang's order), each band times the cosine lobe's factor over pi
// (1, 2/3, 1/4), a coefficient at (3x + c % 3, 3y + c / 3, z) (rgb irradiance over pi, a the sky share): at a normal the sum
// of the coefficients times the basis is the radiance of a white Lambertian surface facing it. Band 0's texel holds the
// coefficient times its basis function already, the rays' mean (the read gives it the weight one): the coefficient is 3.545
// times the mean and left the format's range where the mean does not. The 64 directions' quadrature is not exact beyond band
// 1: what a uniform radiance (the rays' mean) would leave in a coefficient is taken out, so a uniform radiance gives every
// normal exactly that radiance. The faces blend axis lobes for a normal between the axes, which take directions behind its
// plane: beside a white sphere under a uniform sky, probes a few centimeters off it read its rim 7% dark
// (Include/GIField.slang).
// What follows the march is `precise` (every product, sum and quotient rounded as written): the same rays must give the same
// bits in every dispatch, because the same sequence of frames must give the same field to the byte. Left free, one driver
// (NVIDIA 621.1) ran these sums in two ways from dispatch to dispatch, a unit in the last place apart: a face of one probe and
// the harmonics of some 180. `precise` does not reach into a called function, a dot or a square root: what feeds the sums
// declares it where it is computed (GetTileSolidAngle, MergeParents, ProbeSHBasisPrecise). The march and the octahedral mapping,
// shared with GI/CascadeMarch.comp, are as they were: what they give never differed.
// The finest near cascade (GlobalIlluminationLayout::NearProbes) runs this pass on its own grid and textures in the FieldReduceNear
// variant (ST_GI_NEAR_PASS): its interval and directions from its places, continued into the next near cascade's merged rays
// through its own weights (ProbeWeights.comp), and a history of its own (u_GI.NearTexel, NearHistory). It keeps no frame's faces:
// re-injection reads cascade 0's field alone. A mover's reach is in cascade 0's spacings for both grids (the same meters).

Texture3D<float4> u_Validity : register(t57);
[vk::image_format("rgba16f")] RWTexture3D<float4> o_Field : register(u0);
// Two halves a texel (PackHalf2x16): RG16F is an extended storage format, which devices may lack.
[vk::image_format("r32ui")] RWTexture3D<uint> o_Depth : register(u1);
[vk::image_format("rgba16f")] RWTexture3D<float4> o_Irradiance : register(u2);
// Each probe's history, ST_GI_HISTORY_STATE_TEXELS texels at (7 x + i, y, z) of its storage probe: (the frames it accumulated, or
// for a probe in the whole cycles (ST_GI_CYCLE_*) minus their whole number plus a quarter for each step of its stage, the move off
// a surface it accumulated them at, meters), then its faces' state (UpdateHistory): the last distances from the
// history 0-3, the last distances 4-5 and the noise 0-1, the noise 2-5, the last frame's light 0-3, the last light 4-5 and the
// drift 0-1, the drift 2-5.
[vk::image_format("rgba16f")] RWTexture3D<float4> o_State : register(u3);
// This frame's faces alone, laid out as o_Field: what the next frame's re-injection reads (VoxelInject.comp), so the bounces
// arrive a frame apart as they did without history (read from the blended faces, each bounce would take the history's time).
// Only layouts that bounce keep it (u_GI.HistoryLimits.y 1; Low's is a single texel nothing writes).
[vk::image_format("rgba16f")] RWTexture3D<float4> o_FrameField : register(u4);
// The history's first running means of the faces and of the harmonics, laid out as o_Field and o_Irradiance: what the frame's
// light is compared with (UpdateHistory) and what the drawn textures blend toward.
// Single precision: at a weight of 1 / n a half would drop every frame that lies within n / 2 of its units in the last place
// from it (6% of the light at n = 128), and the mean would stop short of the light it averages.
[vk::image_format("rgba32f")] RWTexture3D<float4> o_FieldMean : register(u5);
[vk::image_format("rgba32f")] RWTexture3D<float4> o_IrradianceMean : register(u6);
#ifndef ST_GI_NEAR_PASS
// Each probe's bound for the forward join's never-black floor (Include/GIField.slang, ApplyNeverBlack): GetFieldBound of the
// largest luminance of its faces as drawn, a texel a probe at its storage probe (toroidal, as the faces). Cascade 0 only: the near
// probes have no floor of their own.
[vk::image_format("r32f")] RWTexture3D<float> o_FieldBound : register(u7);
#endif
// Where a mover went since the frame before (camera-relative boxes, where it was and where it is: u_GI.HistoryRegions.x of
// them): a probe near one keeps a short history.
struct GIHistoryRegion
{
	float4 Minimum; // w: the share of a whole history that stays (a lamp that flickers), which only traced probes read
	float4 Maximum;
};
StructuredBuffer<GIHistoryRegion> u_HistoryRegions : register(t61);
#ifdef ST_GI_TRACED
// The rays of the probes as GI/CascadeRays.comp traced and merged them, a tile of directions a probe (FieldReduceRays.comp and its near
// twin march nothing).
Texture3D<float4> u_Rays : register(t62);
// The probes' validity and moves as the voxels give them, where the gather reads the probes; u_Validity holds their rays' starts
// (GI/ProbeOriginRays.comp).
Texture3D<float4> u_VoxelValidity : register(t63);
#endif

#define ST_GI_REDUCE_GROUP 64u
// The turns of the probes' cycle (RenderData::GetGIHistoryTurns).
#ifdef ST_GI_TRACED
#define ST_GI_CYCLE_TURNS ST_GI_HISTORY_RAY_TURNS
#else
#define ST_GI_CYCLE_TURNS ST_GI_HISTORY_TURNS
#endif

// The history's tuning (RenderData::c_GIHistory*, which SceneRenderer passes in GlobalIlluminationConstants::HistoryTuning).
#define ST_GI_HISTORY_CHANGE u_GI.HistoryTuning[0].xy        // c_GIHistoryChange
#define ST_GI_HISTORY_DRIFT u_GI.HistoryTuning[0].zw         // c_GIHistoryDrift
#define ST_GI_HISTORY_DRIFT_RATE u_GI.HistoryTuning[1].x     // c_GIHistoryDriftRate
#define ST_GI_HISTORY_DRIFT_CLAMP u_GI.HistoryTuning[1].y    // c_GIHistoryDriftClamp
#define ST_GI_HISTORY_NOISE_FRAMES u_GI.HistoryTuning[1].z   // c_GIHistoryNoiseFrames
#define ST_GI_HISTORY_NOISE_CLAMP u_GI.HistoryTuning[1].w    // c_GIHistoryNoiseClamp
#define ST_GI_HISTORY_NOISE_INITIAL u_GI.HistoryTuning[2].x  // c_GIHistoryNoiseInitial
#define ST_GI_HISTORY_NOISE_FLOOR u_GI.HistoryTuning[2].y    // c_GIHistoryNoiseFloor
#define ST_GI_HISTORY_MOVE u_GI.HistoryTuning[2].z           // c_GIHistoryMove
#define ST_GI_HISTORY_MOVER_FRAMES u_GI.HistoryTuning[2].w   // c_GIHistoryMoverFrames
#define ST_GI_HISTORY_MOVER_REACH u_GI.HistoryTuning[3].xy   // c_GIHistoryMoverReach
#define ST_GI_HISTORY_OUTPUT_FRAMES u_GI.HistoryTuning[3].z  // c_GIHistoryOutputFrames
// A cascade-0 probe's stage in the history's whole cycles of turns (u_GI.HistoryLimits.w, RenderData::c_GIHistoryCycleDelayFrames):
// none (the running mean), collecting its first cycle (what is drawn eases toward the cycle's mean so far, and takes it whole at its
// end), or holding the last whole cycle's mean while it collects the next.
#define ST_GI_CYCLE_NONE 0u
#define ST_GI_CYCLE_FIRST 1u
#define ST_GI_CYCLE_HELD 2u
#define ST_GI_HISTORY_MOVER_NOISE u_GI.HistoryTuning[3].w    // c_GIHistoryMoverNoise

groupshared float4 s_Faces[ST_GI_REDUCE_GROUP][6];
// Each direction's distance moments: its mean and mean square (ST_GI_FIELD_DIRECTIONS directions, the layout's 8 x 8).
groupshared float2 s_Distances[ST_GI_FIELD_DIRECTIONS];
// Each direction itself, for the filter (computed once per group, not per texel and ray).
groupshared float3 s_Directions[ST_GI_FIELD_DIRECTIONS];
// Each direction's light (rgb, a the sky share) times its solid angle, its solid angle and its harmonics, for the coefficients'
// sums. The direction's own thread evaluates the basis, once: the group's other threads wait while the nine that sum run their
// loop, so what it does per direction is paid as the whole group's time.
groupshared float4 s_Rays[ST_GI_FIELD_DIRECTIONS];
groupshared float s_SolidAngles[ST_GI_FIELD_DIRECTIONS];
groupshared float s_Basis[ST_GI_FIELD_DIRECTIONS][9];
// The depth tile's interior texels as written (PackHalf2x16), for its border to repeat.
groupshared uint s_Depths[(ST_GI_FIELD_DEPTH_TEXELS - 2) * (ST_GI_FIELD_DEPTH_TEXELS - 2)];
// This frame's faces, those the history holds and those drawn, and the weight this frame takes in the blend.
groupshared float4 s_NewFaces[6];
groupshared float4 s_OldFaces[6];
groupshared float4 s_DrawnFaces[6];
groupshared float s_Weight;
// The depth moments' weight: the running history's, also while the faces and harmonics average whole cycles (they hold no
// sampling pattern of the turns).
groupshared float s_DepthWeight;
// 1 where the running means go on from what is drawn (a probe leaving its cycles: what is drawn is its last whole cycle's mean,
// what its first means hold is a part of one).
groupshared uint s_FromDrawn;
// The luminance of each face as drawn, for the probe's bound (o_FieldBound).
groupshared float s_DrawnLuminance[6];
// The weight the drawn textures take the first means with: twice the history's (they follow the means over half as many
// frames), but at most 1 / ST_GI_HISTORY_OUTPUT_FRAMES, so where a history that went on shortened (a change, something moving
// near) what is drawn eases over a few frames instead of showing one frame's directions alone; 1 where the history starts
// (nothing to ease from) and while the bounces build up.
groupshared float s_OutputWeight;
// The distance from the probe to the nearest region where something moves (asuint of a float >= 0: uints order alike). Traced
// probes: the least share of a whole history a region leaves it (GetRegionShare).
groupshared uint s_RegionDistance;

// The history's arithmetic is `precise` and written out (no dot, lerp or smoothstep, which `precise` does not reach into): the
// weight decides every blended bit, and the same frames must give the same field in every compile of the pass.
float GetLuminance(float3 color)
{
	precise float luminance = (0.2126 * color.r + 0.7152 * color.g) + 0.0722 * color.b;
	return luminance;
}

float PreciseSmoothstep(float edge0, float edge1, float x)
{
	precise float t = saturate((x - edge0) / (edge1 - edge0));
	precise float smoothed = t * t * (3.0 - 2.0 * t);
	return smoothed;
}

#ifdef ST_GI_TRACED
// The share of a whole history a region leaves a probe `distance` meters from it: the region's own (GIHistoryRegion::Minimum.w) within
// ST_GI_HISTORY_MOVER_REACH.x of cascade 0's spacings, all of it from .y on.
float GetRegionShare(float distance, float share)
{
	precise float far = PreciseSmoothstep(ST_GI_HISTORY_MOVER_REACH.x * u_GI.FieldOrigin.w, ST_GI_HISTORY_MOVER_REACH.y * u_GI.FieldOrigin.w, distance);
	precise float left = far + (1.0 - far) * share;
	return left;
}
#endif

// The weight this frame's light takes in a probe's history (1: it starts again), and the history's state updated, per face of
// the probe (decided on the faces' luminance). `frames` the frames the history accumulated (0: none to go on from; at most
// `longest`: the frame's u_GI.HistoryLimits.x, fewer near something that moves), `noise`
// each face's frame-to-frame spread, `lastChange` each face's distance from its history the frame before (in its spreads,
// signed), `drift` a running mean of those distances, `lastLight` each face's light the frame before, `newLight` and
// `oldLight` the faces' light this frame and in the history.
// A frame lies z = (new - old) / (noise sqrt(1 + 1 / frames)) from the history (its own spread and the history's). The light
// changed where two frames running lie on the same side, both further than ST_GI_HISTORY_CHANGE.x (a light switched, a door
// opened), or where the running mean of z (each frame's taken within ST_GI_HISTORY_DRIFT_CLAMP, at ST_GI_HISTORY_DRIFT_RATE)
// lies further than ST_GI_HISTORY_DRIFT.x from zero (the history lags behind a light that keeps moving: a mover's shade, the
// sun's patch): the history shortens, by ST_GI_HISTORY_CHANGE.y or ST_GI_HISTORY_DRIFT.y to this frame alone. One frame alone
// never shortens it: a probe near a small bright source (the Cornell box's panel) catches it with one ray in some frames, at
// ten times its usual light, and those frames are the light the history must average, not a change. The noise is learned
// from consecutive frames' differences (half their mean square) over about ST_GI_HISTORY_NOISE_FRAMES frames, outliers and
// all: a lasting change (the bounces' tail fading after a light was switched off) moves the light from the history much
// further than from the frame before, so it does not hide in the noise; where the light changed, the noise keeps its share
// of the light. `cycle` keeps the whole history (a probe averaging whole cycles: the state still learns).
float UpdateHistory(inout float frames, inout float noise[6], inout float lastChange[6], inout float drift[6], inout float lastLight[6],
	float newLight[6], float oldLight[6], float longest, bool cycle)
{
	float brightest = 0.0;
	[unroll]
	for (uint face = 0u; face < 6u; face++)
		brightest = max(brightest, max(newLight[face], oldLight[face]));
	precise float noiseFloor = ST_GI_HISTORY_NOISE_FLOOR * brightest + 1e-6;
	if (frames <= 0.0)
	{
		// Nothing to go on from: this frame alone, and its noise guessed until learned.
		[unroll]
		for (uint face = 0u; face < 6u; face++)
		{
			precise float guess = ST_GI_HISTORY_NOISE_INITIAL * newLight[face];
			noise[face] = guess;
			lastChange[face] = 0.0;
			drift[face] = 0.0;
			lastLight[face] = newLight[face];
		}
		frames = 1.0;
		return 1.0;
	}
	float change = 0.0;
	float z[6];
	precise float historySpread = sqrt(1.0 + 1.0 / frames);
	[unroll]
	for (uint face = 0u; face < 6u; face++)
	{
		precise float distance = (newLight[face] - oldLight[face]) / (max(noise[face], noiseFloor) * historySpread);
		z[face] = distance;
		if (distance * lastChange[face] > 0.0)
			change = max(change, PreciseSmoothstep(ST_GI_HISTORY_CHANGE.x, ST_GI_HISTORY_CHANGE.y, min(abs(distance), abs(lastChange[face]))));
		// The drift follows what lies within ST_GI_HISTORY_DRIFT_CLAMP spreads: further frames are outliers the history must
		// average (a probe that catches a small bright source in some of the turns, which come round again every
		// c_GIHistoryTurns frames and would push the drift past its threshold in each cycle) or a step the change test takes.
		float drifting = abs(distance) > ST_GI_HISTORY_DRIFT_CLAMP ? 0.0 : distance;
		precise float drifted = drift[face] + (drifting - drift[face]) * ST_GI_HISTORY_DRIFT_RATE;
		drift[face] = drifted;
		change = max(change, PreciseSmoothstep(ST_GI_HISTORY_DRIFT.x, ST_GI_HISTORY_DRIFT.y, abs(drifted)));
	}
	if (cycle)
		change = 0.0;
#ifdef ST_GI_TRACED
	// A traced frame that no longer fits cuts the history short step by step: frames in a row that go on not fitting have it down to
	// themselves within a few, one turn that catches the sun's patch costs it half. Thrown away at once, such turns made patches of
	// wall blink in a room where anything moved (the tests are farther only while nothing does).
	precise float keptShare = max(1.0 - change, ST_GI_HISTORY_RAY_KEPT);
	precise float tracedFrames = max(1.0, min(frames + 1.0, longest) * keptShare);
#endif
	precise float learn = (1.0 - change) / min(frames + 1.0, ST_GI_HISTORY_NOISE_FRAMES);
	[unroll]
	for (uint face = 0u; face < 6u; face++)
	{
		// A step much larger than the spread (a frame that caught the panel, or a change) teaches it only its clamp's worth.
		precise float spread = max(noise[face], noiseFloor) * ST_GI_HISTORY_NOISE_CLAMP;
		float step = clamp(newLight[face] - lastLight[face], -spread, spread);
		precise float variance = noise[face] * noise[face];
		precise float learned = variance + (0.5 * step * step - variance) * learn;
		precise float spreadOf = sqrt(learned);
		if (change > 0.0)
		{
#ifdef ST_GI_TRACED
			precise float taken = oldLight[face] + (newLight[face] - oldLight[face]) / tracedFrames;
			precise float ratio = clamp((taken + noiseFloor) / (oldLight[face] + noiseFloor), 0.0625, 16.0);
			precise float scaled = spreadOf * ratio;
#else
			precise float ratio = clamp((newLight[face] + noiseFloor) / (oldLight[face] + noiseFloor), 0.0625, 16.0);
			precise float scaled = spreadOf * (1.0 + (ratio - 1.0) * change);
#endif
			spreadOf = scaled;
		}
		noise[face] = spreadOf;
		// A change that goes on in the next frame shortens the history again at once; one that started it again leaves no drift.
		lastChange[face] = z[face];
		if (change >= 1.0)
			drift[face] = 0.0;
		lastLight[face] = newLight[face];
	}
	// Not rounded to whole frames: a history shortened by a part of a frame keeps that part. Rounded down (when the state kept the
	// cycle stage in the frames' fraction), a probe near a mover took each frame at 1, 1/2 or 1/3 instead of its weight between,
	// and the stopping prop's largest step while it moved read 4.26% against 3.16% (main 2.86%), the slowly turning sun's 4.62%
	// against 4.10% (main 4.18%).
#ifdef ST_GI_TRACED
	precise float accumulated = tracedFrames;
#else
	precise float accumulated = max(1.0, min(frames + 1.0, longest) * (1.0 - change));
#endif
	frames = accumulated;
	precise float weight = 1.0 / accumulated;
	return weight;
}

// A tile texel's solid angle (GlobalIllumination::GetSolidAngle): the octahedron's Jacobian 1 / |p|^3 at its center times the
// tile's normalization.
float GetTileSolidAngle(uint2 texel, uint a, float normalization)
{
	float2 encoded = (float2(texel) + 0.5) / float(a) * 2.0 - 1.0;
	float3 p = float3(encoded, 1.0 - abs(encoded.x) - abs(encoded.y));
	float t = max(-p.z, 0.0);
	p.x += p.x >= 0.0 ? -t : t;
	p.y += p.y >= 0.0 ? -t : t;
	precise float squared = (p.x * p.x + p.y * p.y) + p.z * p.z;
	precise float length3 = squared * sqrt(squared);
	precise float solidAngle = normalization / length3;
	return solidAngle;
}

// A texel of the depth tile's one-texel border by its index: the top row, the bottom row, then the left and the right column
// between them (4 * ST_GI_FIELD_DEPTH_TEXELS - 4 texels).
uint2 GetDepthTileBorderTexel(uint index)
{
	uint size = ST_GI_FIELD_DEPTH_TEXELS;
	if (index < size)
		return uint2(index, 0u);
	if (index < 2u * size)
		return uint2(index - size, size - 1u);
	uint side = index - 2u * size;
	return side < size - 2u ? uint2(0u, side + 1u) : uint2(size - 1u, side - (size - 2u) + 1u);
}

// A value whose components that are not finite (an overflow, a fault upstream) are zero: a frame's NaN would stay in a history
// for good (a NaN blends to NaN, and no change test sees it).
float4 FiniteOrZero(float4 value)
{
	return select(isfinite(value), value, float4(0.0, 0.0, 0.0, 0.0));
}

// A running mean (single precision) blended toward this frame's value by its weight (1, or a history that is not finite: this
// frame's alone).
float4 BlendHistory(float4 history, float4 value, float weight)
{
	if (weight >= 1.0 || !all(isfinite(history)))
		return value;
	precise float4 blended = history + (value - history) * weight;
	return blended;
}

// A half one step from `from` toward `to` in the halves' order (their bits; they differ).
uint StepHalf(uint from, uint to)
{
	int a = (from & 0x8000u) != 0u ? -int(from & 0x7FFFu) : int(from & 0x7FFFu);
	int b = (to & 0x8000u) != 0u ? -int(to & 0x7FFFu) : int(to & 0x7FFFu);
	a += b > a ? 1 : -1;
	return a < 0 ? (uint(-a) | 0x8000u) : uint(a);
}

// What is drawn (a half texture) blended toward the running mean by its weight, as the halves it is stored as: where the blend
// rounds back to what is drawn but the mean's half differs, it steps one unit in the last place toward it, so what is drawn
// reaches the mean's half instead of stopping as far short of it as the weight's rounding allows (64 units at a weight of
// 1/128: 3-6% of the light).
float4 BlendDrawn(float4 drawn, float4 mean, float weight)
{
	if (weight >= 1.0 || !all(isfinite(drawn)))
		return mean;
	precise float4 blended = drawn + (mean - drawn) * weight;
	// The halves' bits through PackHalf2x16 (f32tof16 would need 16-bit types, which not every accepted device enables).
	uint2 olds = uint2(PackHalf2x16(drawn.xy), PackHalf2x16(drawn.zw));
	uint2 wanteds = uint2(PackHalf2x16(mean.xy), PackHalf2x16(mean.zw));
	uint2 storeds = uint2(PackHalf2x16(blended.xy), PackHalf2x16(blended.zw));
	uint2 results = uint2(0u, 0u);
	[unroll]
	for (uint component = 0u; component < 4u; component++)
	{
		uint shift = (component & 1u) * 16u;
		uint pair = component >> 1;
		uint old = (olds[pair] >> shift) & 0xFFFFu;
		uint wanted = (wanteds[pair] >> shift) & 0xFFFFu;
		uint stored = (storeds[pair] >> shift) & 0xFFFFu;
		if (stored == old && wanted != old)
			stored = StepHalf(old, wanted);
		results[pair] |= stored << shift;
	}
	return float4(UnpackHalf2x16(results.x), UnpackHalf2x16(results.y));
}

[numthreads(ST_GI_REDUCE_GROUP, 1, 1)]
void main(uint3 groupID : SV_GroupID, uint index : SV_GroupIndex)
{
	uint3 probe = groupID;
	precise float4 faces[6];
	[unroll]
	for (uint face = 0u; face < 6u; face++)
		faces[face] = float4(0.0, 0.0, 0.0, 0.0);
	float4 validity = u_Validity.Load(int4(int3(probe), 0));
	uint a = u_Pass.DirectionsPerAxis;
	bool inside = all(probe < u_Pass.Grid.xyz);
	bool live = inside && validity.r > 0.0;
	int3 grid = int3(u_Pass.Grid.xyz);
	// Where the field's textures hold this probe (toroidal), and whether its history holds it: the history goes on and the probe
	// lay in the history's grid.
#ifdef ST_GI_NEAR_PASS
	uint3 stored = uint3(GetFieldStorageProbe(int3(probe), u_GI.NearTexel.xyz, grid));
	int3 previous = int3(probe) + u_GI.NearHistory.xyz;
	bool continues = u_GI.NearHistory.w != 0 && all(previous >= int3(0, 0, 0)) && all(previous < grid);
#else
	uint3 stored = uint3(GetFieldStorageProbe(int3(probe), u_GI.FieldTexel.xyz, grid));
	int3 previous = int3(probe) + u_GI.History.xyz;
	bool continues = u_GI.History.w != 0 && all(previous >= int3(0, 0, 0)) && all(previous < grid);
#endif
	float spacing = u_Pass.Interval.x;
	float3 move = DecodeProbeMove(validity, spacing);
	// What passes the march counts at its end: farther than any point the gather asks about (a cell's diagonal, sqrt(3)
	// spacings, plus the view bias).
	float missDistance = u_Pass.Interval.z;
	if (index < ST_GI_FIELD_DIRECTIONS)
	{
		s_Distances[index] = float2(missDistance, missDistance * missDistance);
		s_Rays[index] = float4(0.0, 0.0, 0.0, 0.0);
		s_SolidAngles[index] = 0.0;
	}
	if (index == 0u)
		s_RegionDistance = asuint(3.0e38);
	GroupMemoryBarrierWithGroupSync();
	// The probe's distance to the nearest region where something moves, each thread taking its share of the regions.
	if (live && index < u_GI.HistoryRegions.x)
	{
		float3 position = GetPassProbePosition(probe, spacing) + move;
		float nearest = 3.0e38;
		for (uint region = index; region < u_GI.HistoryRegions.x; region += ST_GI_REDUCE_GROUP)
		{
			GIHistoryRegion box = u_HistoryRegions[region];
			float3 outside = max(max(box.Minimum.xyz - position, position - box.Maximum.xyz), float3(0.0, 0.0, 0.0));
			precise float distance = sqrt((outside.x * outside.x + outside.y * outside.y) + outside.z * outside.z);
#ifdef ST_GI_TRACED
			distance = GetRegionShare(distance, box.Minimum.w);
#endif
			nearest = min(nearest, distance);
		}
		InterlockedMin(s_RegionDistance, asuint(nearest));
	}
	GroupMemoryBarrierWithGroupSync();
	if (live)
	{
		// From the probe as ProbeValidity.comp moved it off a surface it sat on; traced, from where its rays started (ProbeOriginRays.comp).
		float3 origin = GetPassProbePosition(probe, spacing) + move;
#ifndef ST_GI_TRACED
		bool hasParents = u_Pass.ParentGrid.w > 0u;
#else
		float apart = length(move - DecodeProbeMove(u_VoxelValidity.Load(int4(int3(probe), 0)), spacing));
#endif
		[loop]
		for (uint direction = index; direction < a * a; direction += ST_GI_REDUCE_GROUP)
		{
			uint2 texel = uint2(direction % a, direction / a);
			float3 d = RotateFrameDirection(GetTileDirection(texel, a));
#ifdef ST_GI_TRACED
			// GI/CascadeRays.comp traced the ray and merged it: its light, the share of the sky and how far it went.
			float4 traced = u_Rays.Load(int4(int2(probe.xy * a + texel), int(probe.z), 0));
			float2 reach = UnpackRayTexel(traced.a, missDistance);
			if (direction < ST_GI_FIELD_DIRECTIONS)
			{
				s_Directions[direction] = d;
				float met = reach.x;
				// The gather reads the probe where the voxels moved it (u_VoxelValidity), up to a spacing from where its rays start: what they
				// met is at least so far from there.
				met = max(met - apart, 0.0);
				s_Distances[direction] = float2(met, met * met);
			}
			precise float4 light = max(float4(traced.rgb, reach.y), float4(0.0, 0.0, 0.0, 0.0));
#else
			// The ray over the interval and its overlap: its hits are the probe's visibility (the depth moments). With parents it
			// marches without the cells (Include/GIMarch.slang's MarchRay).
			bool left;
			float3 hit;
			float4 ray = MarchRay(origin, d, u_Pass.Interval.y, missDistance, false, u_Pass.MinimumLevel, left, hit, !hasParents);
			if (direction < ST_GI_FIELD_DIRECTIONS)
			{
				s_Directions[direction] = d;
				float passed = max(1.0 - hit.z, 0.0);
				s_Distances[direction] = (hit.xy + passed * float2(missDistance, missDistance * missDistance)) / max(hit.z + passed, 1e-6);
			}
			// What the ray leaves continues into cascade 1's merged ray (Include/GIMerge.slang): its texel of the same index holds the
			// same turned direction (every cascade turns alike, and cascade 0 marches cascade 1's directions).
			float parentWeight;
			float4 rest = ray.a > 0.0 && hasParents ? MergeParents(probe, texel, a, parentWeight) : float4(0.0, 0.0, 0.0, 0.0);
			precise float4 light = float4(ray.rgb + ray.a * rest.rgb, ray.a * rest.a);
#endif
			float solidAngle = GetTileSolidAngle(texel, a, u_GI.SolidAngleNorms.x);
			precise float4 value = light * solidAngle;
			if (direction < ST_GI_FIELD_DIRECTIONS)
			{
				s_Rays[direction] = value;
				s_SolidAngles[direction] = solidAngle;
				float basis[9];
				ProbeSHBasisPrecise(d, basis);
				[unroll]
				for (uint coefficient = 0u; coefficient < 9u; coefficient++)
					s_Basis[direction][coefficient] = basis[coefficient];
			}
			faces[0] += value * max(d.x, 0.0);
			faces[1] += value * max(-d.x, 0.0);
			faces[2] += value * max(d.y, 0.0);
			faces[3] += value * max(-d.y, 0.0);
			faces[4] += value * max(d.z, 0.0);
			faces[5] += value * max(-d.z, 0.0);
		}
	}
	[unroll]
	for (uint face = 0u; face < 6u; face++)
		s_Faces[index][face] = faces[face];
	GroupMemoryBarrierWithGroupSync();

	// This frame's faces (the FaceWeights are this frame's rotation's: a uniform radiance reduces to itself) beside the history's.
	uint3 faceTexel = uint3(stored.x * 3u + index % 3u, stored.y * 2u + index / 3u, stored.z);
	if (index < 6u)
	{
		precise float4 sum = float4(0.0, 0.0, 0.0, 0.0);
		for (uint thread = 0u; thread < ST_GI_REDUCE_GROUP; thread++)
			sum += s_Faces[thread][index];
		precise float4 face = sum * u_GI.FaceWeights[index >> 2][index & 3u];
		s_NewFaces[index] = FiniteOrZero(face);
		s_OldFaces[index] = inside ? o_FieldMean[faceTexel] : float4(0.0, 0.0, 0.0, 0.0);
		s_DrawnFaces[index] = inside ? o_Field[faceTexel] : float4(0.0, 0.0, 0.0, 0.0);
	}
	// The irradiance's coefficients: a thread each, over every direction (none of a dead probe, whose threads wrote no
	// direction: it writes zero).
	precise float4 irradiance = float4(0.0, 0.0, 0.0, 0.0);
	uint coefficient = index - 6u;
	if (index >= 6u && index < 15u)
	{
		uint directions = live ? min(a * a, ST_GI_FIELD_DIRECTIONS) : 0u;
		precise float4 sum = float4(0.0, 0.0, 0.0, 0.0);
		precise float4 integral = float4(0.0, 0.0, 0.0, 0.0);
		precise float uniformResponse = 0.0;
		precise float total = 0.0;
		for (uint direction = 0u; direction < directions; direction++)
		{
			float basis = s_Basis[direction][coefficient];
			sum += basis * s_Rays[direction];
			integral += s_Rays[direction];
			uniformResponse += basis * s_SolidAngles[direction];
			total += s_SolidAngles[direction];
		}
		// Band 0 integrates a uniform radiance exactly; the others take out what the quadrature leaves of it: the basis function's
		// own sum over the directions (its response to a radiance of one, zero in the continuum) times the rays' mean.
		if (coefficient > 0u)
			sum -= uniformResponse / max(total, 1e-6) * integral;
		// Band 0 is stored times its basis function (0.282095: the texel then holds the rays' mean over the sphere, and the read
		// takes it with weight one). The coefficient itself is 3.545 times that mean, and where the voxels hold radiance near
		// their clamp (ST_GI_MAX_RADIANCE: a bright closed room after its bounces) it left RGBA16F's range: the write stored the
		// format's largest value or an infinity, as the driver chose, for every pixel around the probe to read. The other bands
		// stay inside for any radiance up to the clamp (band 1 at most 1.02 times it, band 2 0.38, in the continuum); the clamp
		// below holds what the 64 directions' quadrature may add to that: a coefficient at the format's largest value is a
		// little wrong and finite.
		float lobe = coefficient == 0u ? 0.282095 : coefficient < 4u ? 2.0 / 3.0 : 0.25;
		irradiance = clamp(FiniteOrZero(sum * lobe), -65504.0, 65504.0);
	}
	// The depth tile's interior: the rays' a x a (the layout's 8 x 8 directions: a thread a texel, the group's 64), each texel's
	// moments filtered from the rays around its fixed axis by the cosine between them to ST_GI_FIELD_DEPTH_SHARPNESS (about half
	// for the next ray, a thirtieth for the one after): a ray that grazes a surface's voxel staircase alone sets no edge.
	uint interior = ST_GI_FIELD_DEPTH_TEXELS - 2u;
	uint2 source = uint2(index % interior, index / interior);
	float2 depth = float2(0.0, 0.0);
	if (live && index < interior * interior)
	{
		float3 axis = GetTileDirection(source, a);
		precise float3 sum = float3(0.0, 0.0, 0.0);
		uint directions = min(a * a, ST_GI_FIELD_DIRECTIONS);
		for (uint direction = 0u; direction < directions; direction++)
		{
			// max(0, cos)^8 (ST_GI_FIELD_DEPTH_SHARPNESS) by three squarings.
			float3 d = s_Directions[direction];
			precise float cosine = (d.x * axis.x + d.y * axis.y) + d.z * axis.z;
			precise float weight = max(cosine, 0.0);
			weight *= weight;
			weight *= weight;
			weight *= weight;
			sum += weight * float3(s_Distances[direction], 1.0);
		}
		precise float2 moments = sum.xy / max(sum.z, 1e-6);
		precise float variance = moments.y - moments.x * moments.x;
		depth = float2(moments.x, max(variance, 0.0));
	}
	GroupMemoryBarrierWithGroupSync();

	// The history's weight, once for the probe.
	if (index == 0u)
	{
		float weight = 1.0;
		float outputWeight = 1.0;
		float depthWeight = 1.0;
		uint fromDrawn = 0u;
		float longest = u_GI.HistoryLimits.x;
		if (inside)
		{
			uint3 stateTexel = uint3(stored.x * ST_GI_HISTORY_STATE_TEXELS, stored.y, stored.z);
			float4 state = o_State[stateTexel];
			float4 stateA = o_State[stateTexel + uint3(1u, 0u, 0u)];
			float4 stateB = o_State[stateTexel + uint3(2u, 0u, 0u)];
			float4 stateC = o_State[stateTexel + uint3(3u, 0u, 0u)];
			float4 stateD = o_State[stateTexel + uint3(4u, 0u, 0u)];
			float4 stateE = o_State[stateTexel + uint3(5u, 0u, 0u)];
			float4 stateF = o_State[stateTexel + uint3(6u, 0u, 0u)];
			// A history that holds anything not finite (a fault) starts again.
			bool finite = all(isfinite(state)) && all(isfinite(stateA)) && all(isfinite(stateB)) && all(isfinite(stateC)) && all(isfinite(stateD))
				&& all(isfinite(stateE)) && all(isfinite(stateF));
			[unroll]
			for (uint face = 0u; face < 6u; face++)
				finite = finite && all(isfinite(s_OldFaces[face]));
			// A probe in the whole cycles keeps its stage in the fraction of its negated frames (o_State); any other its frames as
			// they are.
			float stored = continues && finite ? state.x : 0.0;
			uint stage = stored < 0.0 ? uint(round(frac(-stored) * 4.0)) : ST_GI_CYCLE_NONE;
			float frames = stored < 0.0 ? floor(-stored) : stored;
			precise float3 moved = move - state.yzw;
			precise float movedSquared = (moved.x * moved.x + moved.y * moved.y) + moved.z * moved.z;
			precise float reach = ST_GI_HISTORY_MOVE * spacing;
			bool relocated = frames > 0.0 && movedSquared > reach * reach;
#ifdef ST_GI_TRACED
			// A box that comes near pushes the rays' start along a few centimeters a frame, and what the probe knew is nearly right there:
			// it goes on from a mover's few frames, and the change tests below end it where the new place sees other light. Starting again
			// with each push, one turn that caught a small bright panel stepped the floor beside a box that stood by 23%.
			if (relocated)
			{
				frames = min(frames, ST_GI_HISTORY_MOVER_FRAMES);
				if (stage != ST_GI_CYCLE_NONE)
				{
					// Out of its cycles: what is drawn is the last whole one's mean, and the running mean goes on from that.
					stage = ST_GI_CYCLE_NONE;
					fromDrawn = 1u;
				}
			}
#else
			if (relocated)
				frames = 0.0; // Relocated: what it accumulated was seen from elsewhere.
#endif
			float lastChange[6] = { stateA.x, stateA.y, stateA.z, stateA.w, stateB.x, stateB.y };
			float noise[6] = { stateB.z, stateB.w, stateC.x, stateC.y, stateC.z, stateC.w };
			float lastLight[6] = { stateD.x, stateD.y, stateD.z, stateD.w, stateE.x, stateE.y };
			float drift[6] = { stateE.z, stateE.w, stateF.x, stateF.y, stateF.z, stateF.w };
			float newLight[6];
			float oldLight[6];
			[unroll]
			for (uint face = 0u; face < 6u; face++)
			{
				newLight[face] = GetLuminance(s_NewFaces[face].rgb);
				// A probe holding a whole cycle's mean measures the frame against it: its first means hold a part of the next.
				oldLight[face] = GetLuminance((stage == ST_GI_CYCLE_HELD || fromDrawn != 0u ? s_DrawnFaces[face] : s_OldFaces[face]).rgb);
			}
			// Near something that moves the history is short, as short as the probe's own noise allows: (r /
			// ST_GI_HISTORY_MOVER_NOISE)^2 frames, r its largest face's frame-to-frame spread over its light, within
			// ST_GI_HISTORY_MOVER_FRAMES and the frame's longest, at the mover's bounds, rising to the longest from
			// ST_GI_HISTORY_MOVER_REACH.x to .y spacings away. Under an even sky a probe's frames agree within a few percent and it
			// follows a mover's shade within a few frames; beside a small bright source (a Cornell box's panel, which one ray in
			// some frames catches) one frame alone is far off, and a short history there would show it.
			if (frames > 0.0 && u_GI.HistoryRegions.x > 0u)
			{
				float brightest = 0.0;
				float spread = 0.0;
				[unroll]
				for (uint face = 0u; face < 6u; face++)
					brightest = max(brightest, oldLight[face]);
				[unroll]
				for (uint face = 0u; face < 6u; face++)
				{
					precise float relative = noise[face] / (oldLight[face] + ST_GI_HISTORY_NOISE_FLOOR * brightest + 1e-6);
					spread = max(spread, relative);
				}
				precise float ratio = spread / ST_GI_HISTORY_MOVER_NOISE;
				precise float needed = clamp(ratio * ratio, ST_GI_HISTORY_MOVER_FRAMES, longest);
#ifdef ST_GI_TRACED
				precise float near = min(asfloat(s_RegionDistance), 1.0);
#elif defined(ST_GI_NEAR_PASS)
				// A mover's reach is in cascade 0's spacings for the near probes too (the same meters).
				precise float near = PreciseSmoothstep(ST_GI_HISTORY_MOVER_REACH.x * u_GI.FieldOrigin.w, ST_GI_HISTORY_MOVER_REACH.y * u_GI.FieldOrigin.w,
					asfloat(s_RegionDistance));
#else
				precise float near = PreciseSmoothstep(ST_GI_HISTORY_MOVER_REACH.x * spacing, ST_GI_HISTORY_MOVER_REACH.y * spacing, asfloat(s_RegionDistance));
#endif
				precise float shortened = needed + (longest - needed) * near;
				longest = shortened;
			}
			if (live)
			{
				bool goesOn = frames > 0.0;
				float previousFrames = frames;
				// Whole cycles (cascade 0): once the renderer's inputs have stood still past the bounces' climb, every turn a
				// cycle of ST_GI_CYCLE_TURNS frames shows the same per-frame faces again (the rotation stepping with the turn),
				// so a running mean swings with the part of a cycle it holds, and keeps the
				// climb's frames for hundreds of frames: a settled view drifted 2.4% after it said it was settled (the sun room).
				// The mean of a whole cycle holds neither; what is drawn takes it at each cycle's end and holds it meanwhile.
#ifndef ST_GI_NEAR_PASS
				int cycleFrame = int(u_GI.HistoryLimits.w);
				bool cycling = goesOn && cycleFrame >= 0 && longest >= float(ST_GI_CYCLE_TURNS);
#else
				int cycleFrame = -1;
				bool cycling = false;
#endif
				// The change test runs against the running mean, but not inside a cycle: one frame lies off a part of a cycle
				// by the sampling pattern the cycle averages (12% of a face in the sun room), and the renderer ends the cycles
				// on any change of the light's inputs (u_GI.HistoryLimits.w -1).
				weight = UpdateHistory(frames, noise, lastChange, drift, lastLight, newLight, oldLight, longest, stage != ST_GI_CYCLE_NONE && cycling);
				depthWeight = weight;
				// A relocated probe's running mean starts again from this frame, which alone is as far off as the rays' turn
				// leaves it (a Cornell box's floor beside a box pushing its probes: a frame's tenth of the light); what is drawn
				// still moves there over ST_GI_HISTORY_OUTPUT_FRAMES frames, as where a history that went on shortened.
				outputWeight = (goesOn || relocated) && longest > 1.0 ? min(2.0 * weight, 1.0 / ST_GI_HISTORY_OUTPUT_FRAMES) : weight;
				bool shortened = frames < min(previousFrames + 1.0, longest) - 0.5;
				if (stage != ST_GI_CYCLE_NONE && (!cycling || shortened))
				{
					// Leaves its cycles: the running mean goes on from what is drawn.
					stage = ST_GI_CYCLE_NONE;
					fromDrawn = 1u;
				}
				else if (cycling)
				{
					uint phase = uint(cycleFrame) % ST_GI_CYCLE_TURNS;
					// A probe joins at a cycle's start: the first cycle's, or once its own history holds a cycle (a probe the
					// field brought in, or one that started again, averages a whole cycle first).
					if (stage == ST_GI_CYCLE_NONE && phase == 0u && (cycleFrame == 0 || frames >= float(ST_GI_CYCLE_TURNS)))
						stage = ST_GI_CYCLE_FIRST;
					if (stage != ST_GI_CYCLE_NONE)
					{
						bool last = phase == ST_GI_CYCLE_TURNS - 1u;
						weight = 1.0 / float(phase + 1u);
						if (last)
							outputWeight = 1.0;
						else if (stage == ST_GI_CYCLE_FIRST)
							outputWeight = min(2.0 * weight, 1.0 / ST_GI_HISTORY_OUTPUT_FRAMES) * float(phase + 1u) / float(ST_GI_CYCLE_TURNS);
						else
							outputWeight = 0.0;
#ifdef ST_GI_TRACED
						// The depth moments stand still with the light: they hold a cycle's turns, and nothing about the probe moves. A turn that
						// sees further takes half of them (below), so the gather's visibility went on moving under light that was held.
						if (stage == ST_GI_CYCLE_HELD)
							depthWeight = 0.0;
#endif
						if (last)
							stage = ST_GI_CYCLE_HELD;
					}
				}
			}
			else
			{
				frames = 0.0; // Dead: nothing accumulated (it writes zero)
				stage = ST_GI_CYCLE_NONE;
			}
			o_State[stateTexel] = float4(stage != ST_GI_CYCLE_NONE ? -(floor(frames) + 0.25 * float(stage)) : frames, move);
			o_State[stateTexel + uint3(1u, 0u, 0u)] = float4(lastChange[0], lastChange[1], lastChange[2], lastChange[3]);
			o_State[stateTexel + uint3(2u, 0u, 0u)] = float4(lastChange[4], lastChange[5], noise[0], noise[1]);
			o_State[stateTexel + uint3(3u, 0u, 0u)] = float4(noise[2], noise[3], noise[4], noise[5]);
			o_State[stateTexel + uint3(4u, 0u, 0u)] = float4(lastLight[0], lastLight[1], lastLight[2], lastLight[3]);
			o_State[stateTexel + uint3(5u, 0u, 0u)] = float4(lastLight[4], lastLight[5], drift[0], drift[1]);
			o_State[stateTexel + uint3(6u, 0u, 0u)] = float4(drift[2], drift[3], drift[4], drift[5]);
		}
		s_Weight = weight;
		s_OutputWeight = outputWeight;
		s_DepthWeight = depthWeight;
		s_FromDrawn = fromDrawn;
	}
	GroupMemoryBarrierWithGroupSync();
	if (!inside)
		return;
	float weight = s_Weight;
	if (index < 6u)
	{
		float4 mean = BlendHistory(s_FromDrawn != 0u ? s_DrawnFaces[index] : s_OldFaces[index], s_NewFaces[index], weight);
		o_FieldMean[faceTexel] = mean;
		// Held (a weight of 0): what is drawn stays bit for bit.
		float4 drawn = s_OutputWeight > 0.0 ? BlendDrawn(s_DrawnFaces[index], mean, s_OutputWeight) : s_DrawnFaces[index];
		o_Field[faceTexel] = drawn;
		s_DrawnLuminance[index] = GetFieldLuminance(drawn.rgb);
#ifndef ST_GI_NEAR_PASS
		if (u_GI.HistoryLimits.y > 0.0)
			o_FrameField[faceTexel] = s_NewFaces[index];
#endif
	}
	if (index >= 6u && index < 15u)
	{
		uint3 texel = uint3(stored.x * 3u + coefficient % 3u, stored.y * 3u + coefficient / 3u, stored.z);
		float4 drawn = o_Irradiance[texel];
		float4 mean = BlendHistory(s_FromDrawn != 0u ? drawn : o_IrradianceMean[texel], irradiance, weight);
		o_IrradianceMean[texel] = mean;
		if (s_OutputWeight > 0.0)
			o_Irradiance[texel] = BlendDrawn(drawn, mean, s_OutputWeight);
	}
	// The depth tile's interior blended as moments (the mean and the mean square), then its border: interior texels repeated
	// across the octahedron's edges, copied from what the group wrote.
	if (index < interior * interior)
	{
		uint3 texel = uint3(stored.xy * ST_GI_FIELD_DEPTH_TEXELS + source + 1u, stored.z);
		float2 blended = depth;
		float momentWeight = s_DepthWeight;
		if (live && momentWeight < 1.0)
		{
			float2 history = UnpackHalf2x16(o_Depth[texel]);
			float spread = 2.0 * sqrt(history.y) + 0.25 * spacing;
			float depthWeight = depth.x < history.x - spread ? 1.0 : depth.x > history.x + spread ? max(momentWeight, 0.5) : momentWeight;
#ifdef ST_GI_TRACED
			depthWeight = momentWeight > 0.0 ? depthWeight : 0.0; // Held
#endif
			precise float2 old = float2(history.x, history.y + history.x * history.x);
			precise float2 fresh = float2(depth.x, depth.y + depth.x * depth.x);
			precise float2 moments = old + (fresh - old) * depthWeight;
			blended = float2(moments.x, max(moments.y - moments.x * moments.x, 0.0));
		}
		uint halves = PackHalf2x16(blended);
		s_Depths[index] = halves;
		o_Depth[texel] = halves;
	}
	GroupMemoryBarrierWithGroupSync();
#ifndef ST_GI_NEAR_PASS
	if (index == 0u)
	{
		float largest = 0.0;
		[unroll]
		for (uint face = 0u; face < 6u; face++)
			largest = max(largest, s_DrawnLuminance[face]);
		o_FieldBound[stored] = GetFieldBound(largest);
	}
#endif
	[loop]
	for (uint border = index; border < 4u * interior + 4u; border += ST_GI_REDUCE_GROUP)
	{
		uint2 texel = GetDepthTileBorderTexel(border);
		uint2 tileSource = GetDepthTileSource(texel) - 1u;
		o_Depth[uint3(stored.xy * ST_GI_FIELD_DEPTH_TEXELS + texel, stored.z)] = s_Depths[tileSource.y * interior + tileSource.x];
	}
}
