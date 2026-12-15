#ifndef STRATA_LOCAL_SHADOWS_SLANG
#define STRATA_LOCAL_SHADOWS_SLANG

// Shadows of point and spot lights (SceneRenderer's local shadows, DeveloperGuide "Local light shadows"): the shadowed
// lights' views are tiles of one depth atlas, a spot light one view, a point light six (a cube's faces), each a perspective
// view from the light (reversed-Z). Layouts mirror RenderData::LocalShadowData (SceneRenderData.h); keep them in sync.

#include "Include/Scene.slang"

#define ST_LOCAL_SHADOW_FACES 6u

struct LocalShadowData
{
	float4x4 ViewProjection[6]; // Camera-relative world space to each view's clip space: a spot light's view, or +X, -X, +Y, -Y, +Z, -Z
	// Per view: xy its tile's corner and z its size in atlas UV, w the world size of a texel at unit depth along the view
	float4 Tiles[6];
	float4 Parameters;        // x: depth bias, y: normal bias (texels), z: filter radius (texels), w: strength (0: unshadowed)
	float4 Light;             // xyz: the light's camera-relative position, w: 1 for a point light, 0 for a spot light
	// The soft filter (FilterSoftLocalShadow): x the light's source radius (0: the fixed filter), y the penumbra's reach as a
	// share of the tile, z the wide filter's taps, w the layer plus one of its screen-space mask (Effects/LocalScreenShadows.frag),
	// which opaque surfaces read instead (0: none, they take the fixed filter)
	float4 Penumbra;
};

// Per shadow slot (LightData::SpotAngles.z of a shadowed light is its slot plus one).
StructuredBuffer<LocalShadowData> u_LocalShadows : register(t13);

#ifdef ST_LOCAL_SHADOW_SAMPLING
#include "Include/Shadows.slang"

// The views' depth atlas (reversed-Z: larger is nearer to the light), sampled through the cascades' comparison sampler.
Texture2D<float4> u_LocalShadowAtlas : register(t8);

static const float2 c_LocalShadowPoissonDisk[16] = { float2(-0.94201624, -0.39906216), float2(0.94558609, -0.76890725), float2(-0.09418410, -0.92938870), float2(0.34495938, 0.29387760), float2(-0.91588581, 0.45771432), float2(-0.81544232, -0.87912464), float2(-0.38277543, 0.27676845), float2(0.97484398, 0.75648379), float2(0.44323325, -0.97511554), float2(0.53742981, -0.47373420), float2(-0.26496911, -0.41893023), float2(0.79197514, 0.19090188), float2(-0.24188840, 0.99706507), float2(-0.81409955, 0.91437590), float2(0.19984126, 0.78641367), float2(0.14383161, -0.14100790) };

// Per-pixel rotation of the filter's taps (interleaved gradient noise) trades banding for fine noise. It is fixed per pixel,
// as the sun's filter's blue-noise tile is (Include/Shadows.slang): a pattern that turned every frame would shimmer without a
// history to average it, and a shadow must look right without temporal anti-aliasing.
float2x2 LocalShadowSampleRotation(float2 pixel)
{
	float angle = TWO_PI * frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
	float s = sin(angle);
	float c = cos(angle);
	return transpose(float2x2(c, s, -s, c));
}

// Levels of cells of 4 << level atlas texels each way: the nearest depth (toward the light, the largest) rounded up in the
// high 16 bits and the farthest rounded down in the low 16 bits, for the tiles of rect lights' views and of point and spot
// lights' views drawn for the soft filter (Scene/LocalShadowRanges.comp).
Texture2D<uint4> u_LocalShadowRanges : register(t58);

static const float c_LocalShadowRangeMinTileShare = 8.0; // RenderData::c_LocalShadowRangeMinTileShare

// The view of a shadowed light that sees a camera-relative position: a spot light's only view, or the cube face of a point
// light's major axis toward it (+X, -X, +Y, -Y, +Z, -Z, as SceneRenderer lays the faces out).
uint SelectLocalShadowView(uint slot, float3 relativePosition)
{
	if (u_LocalShadows[slot].Light.w < 0.5)
		return 0u;
	float3 direction = relativePosition - u_LocalShadows[slot].Light.xyz;
	float3 magnitude = abs(direction);
	if (magnitude.x >= magnitude.y && magnitude.x >= magnitude.z)
		return direction.x >= 0.0 ? 0u : 1u;
	if (magnitude.y >= magnitude.z)
		return direction.y >= 0.0 ? 2u : 3u;
	return direction.z >= 0.0 ? 4u : 5u;
}

// Where a receiver's lookup lands in the view that sees it: the view's matrix and tile, the position moved by the biases, its
// clip and NDC position and its UV within the tile.
struct LocalShadowLookup
{
	float4x4 ViewProjection;
	float4 Tile;
	float3 OffsetPosition;
	float4 Clip;
	float3 NDC;
	float2 TileUV;
};

// The lookup of a receiver at a camera-relative position with its geometric normal (facing the viewer): the depth bias moves it
// toward the light and the normal bias off the surface, both in texels of the tile at the surface's depth. False where no view
// holds it (lit).
bool FindLocalShadowLookup(uint slot, float3 relativePosition, float3 normal, out LocalShadowLookup lookup)
{
	float4 parameters = u_LocalShadows[slot].Parameters;
	uint view = SelectLocalShadowView(slot, relativePosition);
	lookup.ViewProjection = u_LocalShadows[slot].ViewProjection[view];
	lookup.Tile = u_LocalShadows[slot].Tiles[view];
	lookup.OffsetPosition = relativePosition;
	lookup.Clip = float4(0.0);
	lookup.NDC = float3(0.0);
	lookup.TileUV = float2(0.0);
	float3 toLight = u_LocalShadows[slot].Light.xyz - relativePosition;
	float lightDistance = length(toLight);
	if (!(lightDistance > 0.0))
		return false;
	float texelWorld = max((mul(lookup.ViewProjection, float4(relativePosition, 1.0))).w, 0.0) * lookup.Tile.w;
	lookup.OffsetPosition = relativePosition + normal * (parameters.y * texelWorld) + toLight * (parameters.x * texelWorld / lightDistance);
	lookup.Clip = mul(lookup.ViewProjection, float4(lookup.OffsetPosition, 1.0));
	if (!(lookup.Clip.w > 0.0))
		return false;
	lookup.NDC = lookup.Clip.xyz / lookup.Clip.w;
	lookup.TileUV = NDCToUV(lookup.NDC.xy);
	return !(any((lookup.TileUV < float2(0.0))) || any((lookup.TileUV > float2(1.0))));
}

// The receiver's plane in its view (through the lookup's offset position, with the receiver's normal): what the filters' taps
// compare with, so a surface the light grazes does not shadow itself across a filter of many texels (its depth changes by
// more than any bias over them). The plane's NDC depth is DepthB * dot(normal, ray) / dot(normal, offset - light) - DepthA,
// affine in the image: `Gradient` per atlas texel from the lookup, kept from the receiver's own depth (`Low`: a tap never
// compares farther from the light than the receiver) to half its depth (`High`).
struct LocalShadowReceiverPlane
{
	float Reference;   // The lookup's NDC depth
	float2 Gradient;
	float Low;
	float High;
	float DepthA;      // A depth along the view's axis for an NDC depth d: DepthB / (d + DepthA)
	float DepthB;
};

LocalShadowReceiverPlane GetLocalShadowReceiverPlane(uint slot, LocalShadowLookup lookup, float3 normal, float tileTexels)
{
	float4x4 viewProjection = lookup.ViewProjection;
	float3 lightPosition = u_LocalShadows[slot].Light.xyz;
	LocalShadowReceiverPlane plane;
	// The view's depth along its axis for an NDC depth d is DepthB / (d + DepthA); a world direction of unit depth through NDC
	// (x, y) is forward + rowX x + rowY y.
	float3 forward = viewProjection[3].xyz;
	plane.DepthA = -dot(viewProjection[2].xyz, forward);
	plane.DepthB = dot(viewProjection[2], float4(lightPosition, 1.0));
	float3 rowX = viewProjection[0].xyz / max(dot(viewProjection[0].xyz, viewProjection[0].xyz), 1e-12);
	float3 rowY = viewProjection[1].xyz / max(dot(viewProjection[1].xyz, viewProjection[1].xyz), 1e-12);
	float2 ndcPerTexel = float2(2.0, -2.0) / tileTexels;
	float planeOffset = dot(normal, lookup.OffsetPosition - lightPosition);
	plane.Reference = lookup.NDC.z;
	plane.Gradient = float2(0.0);
	if (abs(planeOffset) > 1e-6 * lookup.Clip.w)
		plane.Gradient = plane.DepthB * float2(dot(normal, rowX), dot(normal, rowY)) * ndcPerTexel / planeOffset;
	plane.Low = lookup.NDC.z;
	plane.High = plane.DepthB / (0.5 * lookup.Clip.w) - plane.DepthA;
	return plane;
}

// The receiver plane's NDC depth `offset` atlas texels from the lookup.
float GetLocalShadowPlaneReference(LocalShadowReceiverPlane plane, float2 offset)
{
	return clamp(plane.Reference + dot(plane.Gradient, offset), plane.Low, plane.High);
}

// The fixed filter (Strata 0.6.0's): percentage-closer filtering over 16 rotated taps within the light's filter radius, kept
// inside the view's tile (its guard band holds what the taps reach beyond the view's own region), each compared with the
// receiver's plane where it reads (GetLocalShadowReceiverPlane): with one depth for every tap, a floor the light grazes
// shadowed itself beyond the bias wherever the radius spans more depth than the bias (a radius of 8 texels darkened all but
// the square under a lamp 1.2 m up). The lit fraction, before the light's strength.
float FilterFixedLocalShadow(uint slot, LocalShadowLookup lookup, float3 normal, float2 pixel)
{
	float2 atlasSize = float2(TextureSize(u_LocalShadowAtlas, 0));
	float2 atlasTexel = 1.0 / atlasSize;
	float4 tile = lookup.Tile;
	float2 uv = tile.xy + lookup.TileUV * tile.z;
	float2 lowest = tile.xy + 0.5 * atlasTexel;
	float2 highest = tile.xy + float2(tile.z) - 0.5 * atlasTexel;
	float2 radius = max(u_LocalShadows[slot].Parameters.z, 0.0) * atlasTexel;
	float2x2 rotation = LocalShadowSampleRotation(pixel);
	LocalShadowReceiverPlane plane = GetLocalShadowReceiverPlane(slot, lookup, normal, tile.z * atlasSize.x);
	// The comparison sampler tests reference < stored: true where a caster is nearer to the light (reversed-Z).
	float shadowed = 0.0;
	for (int index = 0; index < 16; index++)
	{
		float2 tap = clamp(uv + mul(rotation, c_LocalShadowPoissonDisk[index]) * radius, lowest, highest);
		float reference = GetLocalShadowPlaneReference(plane, (tap - uv) * atlasSize);
		// An explicit level: lights are shaded in non-uniform control flow, where implicit derivatives are undefined.
		shadowed += u_LocalShadowAtlas.SampleCmpLevelZero(u_ShadowCompareSampler, tap, reference);
	}
	return 1.0 - shadowed / 16.0;
}

#ifdef ST_LOCAL_SHADOW_SOFT_FILTER
#include "Include/BlueNoise.slang"

static const float c_LocalShadowTentTexels = 1.5;        // The tent's support beyond the receiver's texel
static const int c_SoftLocalShadowSearchGathers = 4;     // Gathers of 2 x 2 texels for the blockers' mean depth beside the lookup's (FilterSoftLocalShadow)
static const float c_SoftLocalShadowPathMargin = c_LocalShadowTentTexels + 1.0; // Texels before paths limit blockers

// What the receiver's view says of the soft filter (FilterSoftLocalShadow): where the receiver lies in its tile, its plane,
// the view's depth terms and the light's size in texels per unit of the blockers' spread.
struct SoftLocalShadowView
{
	float2 Texel;           // The receiver's lookup in atlas texels
	float2 TileMin;         // Its tile's first texel and the texel past its last
	float2 TileMax;
	float TileTexels;
	float Reference;        // The receiver plane's NDC depth at the lookup, `Gradient` per texel, clamped to `Low` .. `High`
	float2 Gradient;
	float Low;
	float High;
	float ReceiverDepth;    // Its depth along the view's axis
	float DepthA;           // A depth along the axis for an NDC depth d: DepthB / (d + DepthA)
	float DepthB;
	float TexelsPerSpread;  // The penumbra's radius (atlas texels) per unit of the blockers' spread (z_r - z_b) / (z_r z_b)
	float Reach;            // The most the radius may be (the views' guard band holds it)
	float Floor;            // The least (the light's ShadowFilterRadius)
};

// The receiver plane's NDC depth `offset` atlas texels from the lookup, what the filter's taps compare with.
float GetSoftLocalShadowReference(SoftLocalShadowView view, float2 offset)
{
	return clamp(view.Reference + dot(view.Gradient, offset), view.Low, view.High);
}

// What a texel `offset` atlas texels from the lookup must hold to count among the blockers whose mean depth sizes the
// penumbra: a depth nearer than the receiver's plane there and than the farthest point of any path from the light's sphere
// to the receiver that crosses the texel. Such a path, from a point of the sphere at most R off its center, crosses it no
// farther than where its spread (z_r - z) / (z_r z) is the offset over TexelsPerSpread, and NDC depth is affine in 1 / z:
// the path's NDC depth there is the receiver's plus DepthB times that spread. So a crate's far side, beside every path from
// a small bulb to a floor point behind it, does not count, nor a wall rising beside a floor point. A texel stands for the
// surface across it: the offset counts from the tent's support and a texel beyond (c_SoftLocalShadowPathMargin). The
// filter's taps compare with the plane alone: a tap stands for a point of the sphere only through the blockers' mean
// depth, and a caster nearer the receiver than that path (a lamp shade's inside, seen past its rim) still shades it.
float GetSoftLocalShadowBlockerReference(SoftLocalShadowView view, float2 offset)
{
	float pathOffset = max(length(offset) - c_SoftLocalShadowPathMargin, 0.0);
	return max(GetSoftLocalShadowReference(view, offset), view.Low + view.DepthB * pathOffset / view.TexelsPerSpread);
}

// The penumbra's radius (atlas texels) for blockers at the depth `blockerDepth` along the view's axis: a sphere of radius R
// seen past a blocker at z_b lights a receiver at z_r from none to full over a disk of radius R (z_r - z_b) / z_b on it,
// R (z_r - z_b) / (z_r z_b) at unit depth; within the floor and the reach.
float GetSoftLocalShadowRadiusAt(SoftLocalShadowView view, float blockerDepth)
{
	float spread = max(view.ReceiverDepth - blockerDepth, 0.0) / max(view.ReceiverDepth * blockerDepth, 1e-12);
	return max(min(view.TexelsPerSpread * spread, view.Reach), view.Floor);
}

// The depth along the view's axis of an NDC depth.
float GetSoftLocalShadowDepth(SoftLocalShadowView view, float depth)
{
	return view.DepthB / max(depth + view.DepthA, 1e-12);
}

// The penumbra's radius for blockers at the NDC depth `depth`.
float GetSoftLocalShadowRadius(SoftLocalShadowView view, float depth)
{
	return GetSoftLocalShadowRadiusAt(view, GetSoftLocalShadowDepth(view, depth));
}

// How far from the lookup the filter reads for blockers at `depth`: the radius, the tent's support and a texel for the
// bilinear footprints.
float GetSoftLocalShadowExtent(SoftLocalShadowView view, float depth)
{
	return GetSoftLocalShadowRadius(view, depth) + c_LocalShadowTentTexels + 1.0;
}

// What a classification of the cells around a receiver found (as AreaShadowCells, Include/AreaShadows.slang).
struct SoftLocalShadowCells
{
	float Nearest;       // The nearest depth of the cells whose blockers reach the receiver (0 without one)
	float BlockerDepth;  // The overlap-weighted mean nearest depth of those nearer than the receiver's plane over them
	float BlockerWeight;
	bool Lit;            // No cell holds a blocker nearer than the plane whose penumbra reaches the receiver
	bool Umbra;          // Every cell's farthest depth is nearer than the greatest reference a comparison in it takes
};

// The cells of `level` within `region` atlas texels of the receiver's lookup, inside its tile.
SoftLocalShadowCells ReadSoftLocalShadowCells(SoftLocalShadowView view, float region, int level)
{
	SoftLocalShadowCells cells;
	cells.Nearest = 0.0;
	cells.BlockerDepth = 0.0;
	cells.BlockerWeight = 0.0;
	cells.Lit = true;
	bool allUmbra = true;
	float cellSize = float(4 << level);
	int2 firstTileCell = int2(view.TileMin / cellSize);
	int2 lastTileCell = int2((view.TileMax - 1.0) / cellSize);
	int2 firstCell = clamp(int2(floor((view.Texel - region) / cellSize)), firstTileCell, lastTileCell);
	int2 lastCell = clamp(int2(floor((view.Texel + region) / cellSize)), firstTileCell, lastTileCell);
	float texelSpread = abs(view.Gradient.x) + abs(view.Gradient.y);
	float cellSpread = texelSpread * cellSize * 0.5;
	for (int cellY = firstCell.y; cellY <= lastCell.y; cellY++)
	{
		for (int cellX = firstCell.x; cellX <= lastCell.x; cellX++)
		{
			float2 cellMin = float2(cellX, cellY) * cellSize;
			uint packed = u_LocalShadowRanges.Load(int3(cellX, cellY, level)).r;
			float2 range = float2(float(packed >> 16u), float(packed & 0xFFFFu)) / 65535.0;
			float centerReference = view.Reference + dot(view.Gradient, cellMin + 0.5 * cellSize - view.Texel);
			allUmbra = allUmbra && range.y > clamp(centerReference + cellSpread + texelSpread, view.Low, view.High);
			if (range.x <= clamp(centerReference - cellSpread - texelSpread, view.Low, view.High))
				continue; // Lit over the whole cell
			// The cell's nearest blocker gives its widest penumbra: the cell matters only where that reaches the receiver.
			float extent = GetSoftLocalShadowExtent(view, range.x);
			if (any((cellMin > view.Texel + extent)) || any((cellMin + cellSize < view.Texel - extent)))
				continue;
			cells.Lit = false;
			cells.Nearest = max(cells.Nearest, range.x);
			// A cell blocks where its nearest depth is nearer than the receiver's plane anywhere over it; its weight is its overlap
			// with its blockers' reach around the receiver, which changes continuously as the receiver moves.
			float cellReference = clamp(centerReference, view.Low, view.High) + cellSpread;
			if (range.x > cellReference)
			{
				float2 overlap = clamp(min(cellMin + cellSize, view.Texel + extent) - max(cellMin, view.Texel - extent), 0.0, cellSize) / cellSize;
				float weight = overlap.x * overlap.y;
				cells.BlockerDepth += weight * range.x;
				cells.BlockerWeight += weight;
			}
		}
	}
	if (cells.BlockerWeight > 0.0)
		cells.BlockerDepth /= cells.BlockerWeight;
	cells.Umbra = allUmbra;
	return cells;
}

// The level of cells that holds a region of `region` texels each way within 5 x 5 of them, no coarser than an eighth of the
// tile (cells never hold two tiles).
int GetSoftLocalShadowLevel(float region, float tileTexels)
{
	int level = 0;
	while (float(4 << level) * 2.0 < region && float(8 << level) * c_LocalShadowRangeMinTileShare <= tileTexels)
		level++;
	return level;
}

// What the soft filter found at a receiver: the lit fraction (before the light's strength), its penumbra's radius in the world at
// the receiver and the share of the wide filter's disk in its result (0 where the ranges classified the receiver or the tent
// alone filtered): the masks blur by them (Effects/LocalScreenShadows.frag).
struct SoftLocalShadowSample
{
	float Visibility;
	float PenumbraWorld;
	float DiskWeight;
};

// The soft filter (LocalShadowData::Penumbra.x > 0; RendererQualitySettings::LocalShadowSoftness LightSize; DeveloperGuide
// "Local light shadows"): percentage-closer soft shadows from the light's sphere, as the sun's from its disk
// (Include/Shadows.slang). In the view that sees the receiver: the depth ranges of its tile classify it as lit (no cell holds
// a blocker nearer than the receiver's plane whose penumbra reaches it) or in umbra without a comparison; otherwise the mean
// depth, along the view's axis, of the texels that block a path to the receiver (GetSoftLocalShadowBlockerReference) among the
// 4 under the lookup and 16 over the region the nearest blocker can shadow gives the penumbra's radius, R (z_r - z_b) / (z_r
// z_b) per unit depth, between the light's ShadowFilterRadius and the reach (Penumbra.y of the tile, which the views' guard
// band holds, so penumbrae cross the cube's seams without a step). The sun's four-tap tent filters every edge; from one to two
// texels of radius a Vogel disk of Penumbra.z taps (the sun's ShadowFilterQuality) turned per pixel by the fixed blue-noise
// tile takes over: nothing turns with the frame. Taps compare with the receiver's plane (affine in the image), kept from half
// the receiver's depth to its own, so a receiver the light grazes does not shadow itself across a wide kernel. Opaque surfaces
// take it from the light's screen-space mask (Effects/LocalScreenShadows.frag), blurred where the disk filtered, which takes
// the disk's grain as the sun's and rect lights' masks do; transparent surfaces filter per pixel.
SoftLocalShadowSample FilterSoftLocalShadow(uint slot, LocalShadowLookup lookup, float3 normal, int2 pixel, int diskTaps)
{
	float4 tile = lookup.Tile;
	float4 clip = lookup.Clip;
	float2 tileUV = lookup.TileUV;
	SoftLocalShadowSample result;
	result.Visibility = 1.0;
	result.PenumbraWorld = 0.0;
	result.DiskWeight = 0.0;
	float4 parameters = u_LocalShadows[slot].Parameters;
	float4 penumbra = u_LocalShadows[slot].Penumbra;
	float atlasSize = float(TextureSize(u_LocalShadowAtlas, 0).x);
	SoftLocalShadowView view;
	view.TileTexels = tile.z * atlasSize;
	view.TileMin = tile.xy * atlasSize;
	view.TileMax = view.TileMin + view.TileTexels;
	view.Texel = view.TileMin + tileUV * view.TileTexels;
	view.ReceiverDepth = clip.w;
	LocalShadowReceiverPlane plane = GetLocalShadowReceiverPlane(slot, lookup, normal, view.TileTexels);
	view.DepthA = plane.DepthA;
	view.DepthB = plane.DepthB;
	view.Reference = plane.Reference;
	view.Gradient = plane.Gradient;
	view.Low = plane.Low;
	view.High = plane.High;
	view.TexelsPerSpread = penumbra.x / max(tile.w, 1e-12);
	view.Reach = max(penumbra.y * view.TileTexels, 1.0);
	view.Floor = clamp(parameters.z, 0.0, view.Reach);

	// The search: blockers anywhere from the view's near plane to the receiver, within the reach; then, as long as it lets a finer
	// level hold the region, again over the region the nearest blocker that reaches the receiver can shadow (at a contact the
	// cells there, so the blockers' depth is the contact's).
	float region = GetSoftLocalShadowExtent(view, 1.0);
	int level = GetSoftLocalShadowLevel(region, view.TileTexels);
	SoftLocalShadowCells cells = ReadSoftLocalShadowCells(view, region, level);
	for (int pass = 0; pass < 3 && !cells.Lit && !cells.Umbra; pass++)
	{
		float finer = GetSoftLocalShadowExtent(view, cells.Nearest);
		int finerLevel = GetSoftLocalShadowLevel(finer, view.TileTexels);
		if (finerLevel >= level)
			break;
		region = finer;
		level = finerLevel;
		cells = ReadSoftLocalShadowCells(view, region, level);
	}
	if (cells.Lit)
		return result;
	if (cells.Umbra)
	{
		result.Visibility = 0.0;
		return result;
	}

	// The blockers' mean depth from the atlas's texels over the region the nearest blocker that reaches the receiver can shadow:
	// the cells hold only the nearest depth of a large region, so a thin caster near the light (a lamp's cage, its wire) would
	// make every receiver around take its depth and blur a crate's shadow at its foot over the reach. Texels weigh blockers by
	// what they cover, and their mean is taken along the view's axis, not in NDC (where a caster near the light outweighs any
	// number of others: NDC depth is affine in 1 / z). Without a blocking texel among them (a thin caster the taps missed),
	// the cells' mean; without that, the floor.
	float2 lowest = view.TileMin + 0.5;
	float2 highest = view.TileMax - 0.5;
	float searchRadius = GetSoftLocalShadowRadius(view, cells.Nearest);
	const float2x2 golden = transpose(float2x2(cos(c_GoldenAngle), sin(c_GoldenAngle), -sin(c_GoldenAngle), cos(c_GoldenAngle)));
	float searchTurn = TWO_PI * BlueNoise(pixel, int2(7, 29));
	float2 searchDirection = float2(cos(searchTurn), sin(searchTurn));
	float blockerSum = 0.0;
	float blockerCount = 0.0;
	// Gathers of 2 x 2 texels, each kept whole inside the tile: the four under the lookup first (a caster whose penumbra is
	// narrower than a texel, a crate seen by a small bulb, blocks only there, its texels farther off lying beside every path to
	// the receiver), then c_SoftLocalShadowSearchGathers on a Vogel disk over the search's radius. A gather's components are
	// its texels (x0, y1), (x1, y1), (x1, y0), (x0, y0) for the first texel (x0, y0) of its footprint. Each gathers at the corner
	// its four texels share, where the hardware's footprint (chosen from the coordinate in fixed point) cannot differ from the one
	// the references are computed for, as it can at a point near a texel's center.
	float2 gatherLowest = view.TileMin + 1.0;
	float2 gatherHighest = view.TileMax - 1.0;
	for (int gather = 0; gather <= c_SoftLocalShadowSearchGathers; gather++)
	{
		float2 offset = float2(0.0);
		if (gather > 0)
		{
			float share = (float(gather - 1) + 0.5) / float(c_SoftLocalShadowSearchGathers);
			offset = searchRadius * sqrt(share) * searchDirection;
			searchDirection = mul(golden, searchDirection);
		}
		float2 corner = floor(clamp(view.Texel + offset, gatherLowest, gatherHighest) - 0.5) + 1.0;
		float4 depths = u_LocalShadowAtlas.GatherRed(u_LinearClampSampler, corner / atlasSize);
		float2 first = corner - 0.5 - view.Texel; // The first texel's center from the lookup
		float4 references = float4(GetSoftLocalShadowBlockerReference(view, first + float2(0.0, 1.0)),
			GetSoftLocalShadowBlockerReference(view, first + float2(1.0, 1.0)), GetSoftLocalShadowBlockerReference(view, first + float2(1.0, 0.0)),
			GetSoftLocalShadowBlockerReference(view, first));
		for (int component = 0; component < 4; component++)
		{
			if (depths[component] > references[component])
			{
				blockerSum += GetSoftLocalShadowDepth(view, depths[component]);
				blockerCount += 1.0;
			}
		}
	}
	float radius = view.Floor;
	if (blockerCount > 0.0)
		radius = GetSoftLocalShadowRadiusAt(view, blockerSum / blockerCount);
	else if (cells.BlockerWeight > 0.0)
		radius = GetSoftLocalShadowRadius(view, cells.BlockerDepth);
	// The comparison sampler tests reference < stored: true where a caster is nearer to the light (reversed-Z). Explicit levels:
	// lights are shaded in non-uniform control flow, where implicit derivatives are undefined.
	float tent = 0.0;
	for (int tap = 0; tap < 4; tap++)
	{
		float2 offset = float2((tap & 1) == 0 ? -0.5 : 0.5, (tap & 2) == 0 ? -0.5 : 0.5);
		float2 texel = clamp(view.Texel + offset, lowest, highest);
		tent += 0.25 * u_LocalShadowAtlas.SampleCmpLevelZero(u_ShadowCompareSampler, texel / atlasSize, GetSoftLocalShadowReference(view, texel - view.Texel));
	}
	float shadowed = tent;
	float diskWeight = clamp(radius - 1.0, 0.0, 1.0);
	if (diskWeight > 0.0)
	{
		int taps = max(diskTaps, 1);
		// Shifted apart from the search's (7, 29), the sun's disk (0, 0) and the rect lights' lattices (17, 43), (43, 17).
		float turn = TWO_PI * BlueNoise(pixel, int2(29, 7));
		float2 direction = float2(cos(turn), sin(turn));
		float disk = 0.0;
		for (int tap = 0; tap < taps; tap++)
		{
			float2 texel = clamp(view.Texel + radius * sqrt((float(tap) + 0.5) / float(taps)) * direction, lowest, highest);
			disk += u_LocalShadowAtlas.SampleCmpLevelZero(u_ShadowCompareSampler, texel / atlasSize, GetSoftLocalShadowReference(view, texel - view.Texel));
			direction = mul(golden, direction);
		}
		shadowed = lerp(tent, disk / float(taps), diskWeight);
	}
	result.Visibility = 1.0 - shadowed;
	result.PenumbraWorld = radius * tile.w * view.ReceiverDepth;
	result.DiskWeight = diskWeight;
	return result;
}
#endif

// Fraction of a shadowed point or spot light's light reaching a surface (1 = fully lit, also outside its views), at a
// camera-relative position with its geometric normal (facing the viewer): the fixed filter, or the soft one where it is compiled
// in (ST_LOCAL_SHADOW_SOFT_FILTER: transparent surfaces, which have no mask) and the light has one; the light's strength (its
// fade) mixes the result toward lit.
float SampleLocalShadow(uint slot, float3 relativePosition, float3 normal, float2 pixel)
{
	LocalShadowLookup lookup;
	if (!FindLocalShadowLookup(slot, relativePosition, normal, lookup))
		return 1.0;
	float strength = clamp(u_LocalShadows[slot].Parameters.w, 0.0, 1.0);
#ifdef ST_LOCAL_SHADOW_SOFT_FILTER
	if (u_LocalShadows[slot].Penumbra.x > 0.0)
		return lerp(1.0, FilterSoftLocalShadow(slot, lookup, normal, int2(pixel), int(u_LocalShadows[slot].Penumbra.z)).Visibility, strength);
#endif
	return lerp(1.0, FilterFixedLocalShadow(slot, lookup, normal, pixel), strength);
}
#endif

#endif
