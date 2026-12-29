#pragma once

#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/SceneRenderData.h"

#include <glm/glm.hpp>
#include <glm/ext/vector_int3_sized.hpp>

#include <cstdint>
#include <optional>
#include <vector>

// The layout of global illumination: world-space radiance cascades traced through a voxel clipmap that follows the camera
// (Docs/DeveloperGuide.md, "Global illumination"). What a quality level makes (voxel levels, probe cascades, their memory)
// and the clipmap's arithmetic every part shares: windows snapped to whole steps, toroidal texels, scrolling slabs, the
// voxel coordinates of a point and the weight with which a sample reads a level. CPU only; the shaders mirror what they need
// (Include/GlobalIllumination.slang).
namespace Strata
{

	// Global illumination's tuning (SceneRendererSpecification::GlobalIllumination; the layout is the quality's GlobalIllumination
	// row, and the GI's views at Off show what High gives): the triangles the voxel clipmap voxelizes per frame (at least one
	// region a frame) and on a frame that rebuilds or jumps a window; 0 for no limit (renderers of single images, whose first frame
	// is then complete).
	struct GlobalIlluminationSettings
	{
		uint32_t VoxelizeTrianglesPerFrame = RenderData::c_GIVoxelizeTrianglesPerFrame;
		uint32_t VoxelizeTrianglesOnCut = RenderData::c_GIVoxelizeTrianglesOnCut;
		// Multi-bounce: the share of last frame's field each surface voxel's light takes again (times its albedo, below
		// c_GIMaxBounceAlbedo), within [0, 1]. 1 by default; 0 is one bounce, as the tests' one-bounce references compute. Only
		// layouts that bounce (GlobalIlluminationLayout::Bounces) read it.
		float BounceGain = 1.0f;
		// Whether a drawn point in a gap its voxels close takes the light of the gap's opening (Include/GIFieldGrid.slang's
		// SampleIrradiance). Off is the gather without it: what the tests compare the gap's light with.
		bool GapLight = true;
		// Whether the forward join raises every drawn point's field light to the never-black floor (Include/GIField.slang's
		// ApplyNeverBlack: a twentieth of the light of the probes toward the viewer). Off is the join without it: what the
		// tests compare the floor with.
		bool NeverBlack = true;
		// Whether the voxels keep the sub-voxel cells every GI level's layout has (GlobalIlluminationLayout::Cells;
		// Docs/DeveloperGuide.md, "Global illumination", sub-voxel cells) and the marches stop at them (the cell march: rays no
		// longer pass thin walls or coarse voxels a wall half fills). On by default; off drops them, and the march goes through the
		// trilinear occupancy alone, which the tests compare with.
		bool SubVoxelCells = true;
	};

	// A level of the voxel clipmap: every level has the same dimensions, each twice the voxel size of the one before.
	struct VoxelLevelLayout
	{
		float VoxelSize = 0.0f;     // Meters: the first level's voxel size times 2^level
		glm::uvec3 Dimensions{ 0 }; // Voxels per axis
		float Drop = 0.0f;          // Meters its window's center lies below the camera (c_GIFinestLevelDrop for High's first level)
	};

	// A cascade of probes: all cascades cover the same field around the camera; each has half the probes per axis of the one
	// before, four times the directions (cascade 0 as many as cascade 1) and an interval four times as long.
	struct ProbeCascadeLayout
	{
		float Spacing = 0.0f;           // Meters: the first cascade's spacing times 2^k
		glm::uvec3 Grid{ 0 };           // Probes per axis: the first cascade's grid / 2^k
		uint32_t DirectionsPerAxis = 0; // The side of its octahedral tile (its square directions per probe): 8 for cascades 0 and 1, then 4 * 2^k
		float IntervalStart = 0.0f;     // Meters along the ray
		float IntervalEnd = 0.0f;       // Infinity for the top cascade: it marches until it leaves the clipmap
		// Meters of occlusion-only march before IntervalStart: the whole way from the probe for every cascade but the first, so
		// a wall between a child's interval and its parents' is always crossed by a marched side.
		float LeadIn = 0.0f;
		// The interval of its rays where they are traced against the scene's triangles (GlobalIlluminationLayout::Rays); the march
		// that stands in until the scene's structures are built keeps the one above.
		float RayStart = 0.0f;
		float RayEnd = 0.0f;
		// Meters its rays march past IntervalEnd, gathering light (one spacing; 0 for the top cascade): a parent's interval starts
		// from the parent, up to 1.3 parent spacings beside the child, so a surface just past the child's interval end lies
		// before the parents' starts (in their occlusion-only lead-in). The overlap takes it on the child's own line: the sun
		// room's floor under a ceiling probe whose near parents sit in the ceiling. Its light ends the ray, so nothing counts
		// twice.
		float Overlap = 0.0f;
		// The finest voxel level its samples read: 0 for cascades 0 and 1, 1 above (no coarser: a 0.2 m wall in level 2's 0.4 m
		// voxels lets a sealed hall's top-cascade rays through; the top cascade has few rays, so the finer steps cost little).
		uint32_t MinimumLevel = 0;
		// Each direction is the mean of SubRays x SubRays rays spread over its texel (CascadeMarch.comp): 2 for the cascades between
		// cascade 0 and the top, whose texels are as wide as a room's sunlit patch seen across the room; 1 for cascade 0 (64
		// directions within a metre) and the top (outside, 1024).
		uint32_t SubRays = 1;
	};

	// The near probes (Docs/DeveloperGuide.md, "Global illumination": Near probes; Ultra's, none at Low and High): around the
	// camera, a second hierarchy of cascades at half the field's spacings and intervals but the top cascade's, nested in the
	// field and in voxel level 0's window. Its finest cascade's probes (0.25 m) keep a field and a history of their own, which
	// the gather reads where they reach and cascade 0's beyond; its last cascade marches on to where the field's top cascade
	// starts and continues into its merged rays. What the near probes see within a few meters is resolved twice as finely in
	// space and in the parents it is continued by (the field at half its spacings measured 23% less blotchy in the sun room; the
	// finest grid alone, continued by cascade 1, 3%; this hierarchy 22%).
	struct NearProbeLayout
	{
		// Cascade k: the field's cascade k at half its spacing, grid and interval, but the last, which ends where the field's top
		// cascade starts. Empty: no near probes.
		std::vector<ProbeCascadeLayout> Cascades;
		float Snap = 0.0f;              // The grids move in whole steps of this (the last near cascade's spacing)
		// Meters above the camera of the center of their grids and their reach: voxel level 0's window's (its drop below the
		// camera, RenderData::c_GIFinestLevelDrop), so that they reach only where level 0's voxels hold what they see.
		float Center = 0.0f;
		glm::vec2 FullExtent{ 0.0f };   // Meters around that center where they have full weight: horizontally, vertically
		float Fade = 0.0f;              // Meters over which they fade to cascade 0 beyond that
	};

	// The bytes of each resource a layout makes, as the renderer makes them.
	struct GlobalIlluminationMemory
	{
		uint64_t VoxelLevels = 0; // Material, emission, normal and radiance per voxel (20 bytes), and the cells where kept (8 more)
		uint64_t Scratch = 0;     // A voxelization batch's scratch (56 bytes per voxel, 108 with the cells)
		uint64_t Atlases = 0;     // The cascades' rays (RGBA16F)
		uint64_t Weights = 0;     // Each probe's eight parents' weights (two RGBA8), of every cascade but the top
		uint64_t Validity = 0;    // RGBA8 per probe of every cascade
		uint64_t Field = 0;       // Six RGBA16F faces per probe of the first cascade and its bound for the never-black floor (R32F)
		uint64_t FieldDepth = 0;  // A 10 x 10 tile of depth moments (two halves a texel) per probe of the first cascade
		uint64_t FieldIrradiance = 0; // Nine RGBA16F harmonics per probe of the first cascade (what scene passes read)
		uint64_t FieldHistory = 0;    // Per probe of the first cascade: c_GIHistoryStateTexels RGBA16F texels of history state, the first running means of its faces and harmonics (RGBA32F) and its latest frame's six faces alone; the regions where something moves
		// The near cascades: per probe of the finest what cascade 0's probes keep but the frame's faces alone (validity, weights,
		// faces, depth tile, harmonics, history state and means) and a texel bound in their place; per probe of the others their
		// validity, weights and rays
		uint64_t NearProbes = 0;
		uint64_t Tiles = 0;       // The large triangles' tiles of a batch (8 bytes each)
		uint64_t WorkItems = 0;   // The frame's work items (16 bytes) and triangle groups (8 bytes)
		uint64_t Regions = 0;     // The frame's voxel regions (48 bytes each) and the GI's counters
		// The dynamic layer of moving objects: what its bricks held before it wrote them (12 bytes a voxel, 20 with the cells), the
		// bricks written and those put back (48 bytes each) and the frame's boxes (80 bytes each)
		uint64_t Movers = 0;

		uint64_t GetTotal() const;
	};

	struct GlobalIlluminationLayout
	{
		std::vector<VoxelLevelLayout> Levels;
		std::vector<ProbeCascadeLayout> Cascades;
		// Voxels a voxelization batch's regions hold together: the scratch's size (one 64^3 batch at High; one level at Low,
		// whose levels are smaller).
		uint32_t BatchVoxels = 0;
		// Bricks of c_GIMoverBrickVoxels^3 voxels the dynamic layer of moving objects writes a frame at most, over all levels (512 at
		// High, 256 at Low: a 1 m box reaches 51 of High's at most); movers past them are in no voxel until they rest.
		uint32_t MoverBricks = 0;
		glm::vec3 FieldExtent{ 0.0f };     // Meters the probe cascades cover
		float FieldSnap = 0.0f;            // The field moves in whole steps of the top cascade's spacing
		glm::vec2 FieldFullExtent{ 0.0f }; // Meters around the camera where the field has full weight: horizontally, vertically
		float FieldFade = 0.0f;            // Meters over which it fades to the fallback beyond that
		// Re-injection runs (every bounce): High. Low bounces once: its field brightens the series of bounces to about 1.8 times
		// High's (the Cornell box's ceiling, 165-235 nits per albedo against 89-142), though the gather's depth-moment visibility
		// and its guard now keep bounced light outside a closed room out of its corners. Its traced twin bounces on: exact rays leave a
		// floor the sun does not reach to the second bounce, and it was black.
		bool Bounces = false;
		// The orphan rays' parent weight (RenderData::c_GIOrphanWeight; Include/GIMarch.slang's GetOrphanShare): High. Low has none:
		// its coarse voxels hold thin walls so faintly that a ray marched on past its interval's end goes through them (the sealed
		// room's floor read up to three times its bound of the open room's light), and its nooks lie in solids either way.
		float OrphanWeight = 0.0f;
		NearProbeLayout NearProbes;
		// Whether the voxels keep their sub-voxel cells (c_GICellsPerAxis^3 a voxel: a texture per level, the scratch's cell words,
		// the movers' backup of them; Docs/DeveloperGuide.md, "Global illumination", sub-voxel cells). Every quality level keeps them
		// (part of the level's cost); GlobalIlluminationSettings::SubVoxelCells off drops them (what the tests compare with). Without
		// them a level binds a texel in their place.
		bool Cells = false;
		// Whether the probes' rays are traced against the scene's triangles (GI/CascadeRays.comp; the quality row's ...Traced levels)
		// instead of marched through the voxels, in frames whose ray tracing scene is ready. Cascade 0 and the finest near cascade
		// then keep their rays in an atlas too.
		bool Rays = false;

		GlobalIlluminationMemory GetMemory() const;
		uint64_t GetMemoryBytes() const { return GetMemory().GetTotal(); }
		// The rays a frame's cascades trace: probes times directions times sub-rays squared, field and near.
		uint64_t GetRaysPerFrame() const;
	};

	// A box of voxels in world voxel indices (or relative to a window or an anchor where named): [Minimum, Maximum).
	struct VoxelBox
	{
		glm::i64vec3 Minimum{ 0 };
		glm::i64vec3 Maximum{ 0 };

		bool IsEmpty() const { return Maximum.x <= Minimum.x || Maximum.y <= Minimum.y || Maximum.z <= Minimum.z; }
		uint64_t GetVoxelCount() const;
		bool Contains(const VoxelBox& other) const;
		bool Intersects(const VoxelBox& other) const;
		VoxelBox Intersection(const VoxelBox& other) const;
		bool operator==(const VoxelBox& other) const = default;
	};

	namespace GlobalIllumination
	{
		// The layout of a quality level (Off: none).
		std::optional<GlobalIlluminationLayout> ComputeLayout(GlobalIlluminationLevel level);

		// Octahedral direction of texel (u, v) of an a x a tile: the engine's OctahedralDecode (Include/Scene.slang) of the
		// texel's center mapped to [-1, 1]^2. Its solid angle: the octahedron's Jacobian 1 / |p|^3 at the texel's center (p the
		// point on the octahedron, |p.x| + |p.y| + |p.z| = 1), normalized so a tile's add up to 4 pi.
		glm::vec3 GetDirection(uint32_t u, uint32_t v, uint32_t a);
		float GetSolidAngle(uint32_t u, uint32_t v, uint32_t a);
		// The field's face axes (+X, -X, +Y, -Y, +Z, -Z), and C_f: the sum over an a x a tile's directions of max(0, d . axis) times
		// their solid angles. The reduce divides by it instead of pi, so a uniform radiance gives every face exactly that radiance
		// (16 directions sum to 0.959 pi for the X and Y faces and 1.115 pi for the Z faces: OctahedralDecode folds along z).
		glm::vec3 GetFaceAxis(uint32_t face);
		// What GetSolidAngle multiplies the octahedron's Jacobian 1 / |p|^3 by for an a x a tile (its texels add up to 4 pi).
		float GetSolidAngleNormalization(uint32_t a);
		float GetFaceCosineSum(uint32_t face, uint32_t a);
		// The same sum over the directions turned by a rotation (the field's history turns them every frame: GetFrameRotation).
		float GetFaceCosineSum(uint32_t face, uint32_t a, const glm::mat3& rotation);
		// The rotation the cascades' directions turn by in frame `frame` of the field's history. The rotations repeat every
		// `turns` frames (RenderData::GetGIHistoryTurns): turn 0 of each cycle is the identity (a fresh history's first frame is the field
		// without history), the others uniform rotations from the 3D R-sequence (Roberts' low discrepancy sequence of the plastic
		// number) mapped by Shoemake's method, so frames that follow each other point their rays far apart and a cycle covers
		// the rotations evenly; a still view's running means then average the same cycle over and over and come to rest. A
		// function of the frame alone (computed in double): the same frames give the same rotations.
		glm::mat3 GetFrameRotation(uint32_t frame, uint32_t turns);

		// The light a frame's field takes besides the voxels: the sun (FrameConstants::DirectionalLightDirection and Color), the
		// ambient light, the environment (FrameConstants::EnvironmentParams: intensity, rotation in radians, its prefiltered
		// mips, 1 when present) and its cube.
		struct LightInputs
		{
			glm::vec4 SunDirection { 0.0f };
			glm::vec4 SunColor { 0.0f };
			glm::vec4 Ambient { 0.0f };
			glm::vec4 Environment { 0.0f };
			const void* EnvironmentCube = nullptr;
			// The atmosphere the cube was computed from (another number for another one; 0: the cube shows another kind of sky), and the
			// direction toward the sun then.
			uint32_t Atmosphere = 0;
			glm::vec3 AtmosphereSun { 0.0f };

			bool operator==(const LightInputs&) const = default;
		};
		// How much the light changed between two frames, in jumps: the largest of the sun's turn over
		// RenderData::c_GIHistorySunJumpRadians, the change of the sun's color and of the ambient light over c_GIHistoryLightJump
		// of their largest component, the change of the environment's intensity over c_GIHistoryLightJump of itself and its
		// turn over c_GIHistorySunJumpRadians, and where the cube was computed anew from the same atmosphere the sun's turn between the
		// two over c_GIHistorySkyJumpRadians; infinite where the sun appeared or went, or the environment's cube (any other), mip count
		// or presence changed. 0 for the same light.
		float GetLightChange(const LightInputs& before, const LightInputs& after);
		// Whether the light jumped between two frames (a light switched, a sun dragged or set, the sky changed): its change
		// (GetLightChange) is more than one jump. A sun that turns slowly (a day's course: a hundredth of a degree a frame) did
		// not jump; the field's history then covers at most c_GIHistoryJumpFrames jumps of its course
		// (SceneRenderer::SettleGlobalIllumination).
		bool LightJumped(const LightInputs& before, const LightInputs& after);
		// The frames the histories of the probes in a lamp's reach keep while its color lies `change` (a share of the larger of the two)
		// from what they hold: RenderData::c_GIHistoryLampFrames over it, within [c_GIHistoryMoverFrames, c_GIHistoryFrames].
		float GetLampHistoryFrames(float change);
		// Whether a lamp whose color keeps changing flickers or goes somewhere (a fade): window by window of
		// RenderData::c_GILampWindowFrames frames, it flickers while the range its color takes stays what it was the window before.
		struct LampFlicker
		{
			glm::vec3 Minimum { 0.0f };
			glm::vec3 Maximum { 0.0f };
			glm::vec3 PreviousMinimum { 0.0f };
			glm::vec3 PreviousMaximum { 0.0f };
			uint32_t Frames = 0;    // Of the running window
			bool Known = false;     // Two windows passed: Flickers says which it is
			bool HasPrevious = false;
			bool Flickers = false;

			// This frame's color. One outside the range a lamp flickers in starts over: two new windows tell.
			void Add(const glm::vec3& color);
		};
		// The probe field's minimum corner around a camera: the nearest whole step of the layout's FieldSnap to the camera less
		// half the field's extent, per axis, so the camera stays within half a step of the field's center.
		glm::dvec3 GetFieldMinimum(const GlobalIlluminationLayout& layout, const glm::dvec3& cameraPosition);
		// The world index of the probe at a field minimum (in cascade-0 spacings), and the texel the field's toroidal textures hold
		// it at: the index's non-negative remainder by the grid.
		glm::i64vec3 GetFieldProbeIndex(const GlobalIlluminationLayout& layout, const glm::dvec3& fieldMinimum);
		glm::uvec3 GetFieldTexel(const GlobalIlluminationLayout& layout, const glm::i64vec3& probeIndex);
		// The near probes' minimum corner around a camera: the nearest whole step of NearProbes.Snap to their center (the camera
		// moved NearProbes.Center up) less half their extent, per axis (that point within half a step of the grids' center); the
		// world index of the near probe there (in near
		// spacings) and the texel their toroidal textures hold it at.
		glm::dvec3 GetNearMinimum(const GlobalIlluminationLayout& layout, const glm::dvec3& cameraPosition);
		glm::i64vec3 GetNearProbeIndex(const GlobalIlluminationLayout& layout, const glm::dvec3& nearMinimum);
		glm::uvec3 GetNearTexel(const GlobalIlluminationLayout& layout, const glm::i64vec3& probeIndex);

		// The world voxel index of a position: floor(position / voxelSize).
		glm::i64vec3 GetVoxelIndex(const glm::dvec3& position, float voxelSize);
		// The minimum corner of a level's window around a camera: centered on the voxel of the camera lowered by the level's Drop,
		// snapped down to a multiple of c_GIScrollVoxels, so that point lies between Dimensions / 2 and Dimensions / 2 +
		// c_GIScrollVoxels voxels from it.
		glm::i64vec3 GetWindowMinimum(const VoxelLevelLayout& level, const glm::dvec3& cameraPosition);
		VoxelBox GetWindow(const VoxelLevelLayout& level, const glm::i64vec3& minimum);
		// Where a world voxel index is stored in a level's textures: its non-negative remainder by the dimensions.
		glm::uvec3 GetTexel(const glm::i64vec3& voxel, const glm::uvec3& dimensions);
		// Appends the pieces of a box: split where its texels wrap (each piece contiguous in the textures) and cut into pieces
		// of at most c_GIMaxRegionVoxels a side.
		void SplitRegion(const VoxelBox& box, const glm::uvec3& dimensions, std::vector<VoxelBox>& outPieces);
		// The slabs a window's move from oldMinimum to newMinimum brings in: disjoint boxes whose union is the new window minus
		// the old one, split as SplitRegion. False, appending nothing, when the move is at least the dimensions on an axis: the
		// window holds nothing of the old one and is rebuilt whole.
		bool GetScrollSlabs(const glm::i64vec3& oldMinimum, const glm::i64vec3& newMinimum, const glm::uvec3& dimensions, std::vector<VoxelBox>& outSlabs);
		// A box grown outward to whole bricks of c_GIRegionBrick voxels.
		VoxelBox SnapToBricks(const VoxelBox& box);
		// The anchor of a window: its minimum snapped down to a multiple of c_GIAnchorVoxels.
		glm::i64vec3 GetAnchorVoxel(const glm::i64vec3& windowMinimum);

		// The voxel coordinate of a mesh position, as Include/Voxelize.slang computes it: the instance's world rows applied to it
		// with their translation taken relative to the anchor's world position first (anchor: the anchor voxel times the voxel
		// size, as a float), divided by the voxel size, and snapped onto a voxel boundary within c_GISnapVoxels of it (faces meant
		// to meet do). Its floor is the voxel index relative to the anchor voxel. Independent of the camera: what voxelizes
		// relative to the same anchor gives the same bits.
		glm::vec3 GetVoxelCoordinate(const RenderData::AffineTransform& world, const glm::vec3& position, const glm::vec3& anchor, float voxelSize);

		// The weight with which a sample at a camera-relative point reads a level rather than the coarser ones: 1 within the
		// window's half extent less (c_GIScrollVoxels + c_GILevelGuardVoxels + c_GILevelBlendVoxels) voxels of the window's center
		// (the camera, the level's Drop below it) on every axis, falling to 0 over c_GILevelBlendVoxels voxels. By the distance
		// from the camera, not from the snapped window, so it changes continuously as the camera moves
		// (Include/GlobalIllumination.slang's GetLevelWeight).
		float GetLevelWeight(const VoxelLevelLayout& level, const glm::vec3& relative);

		// A material's voxel colors (RenderData::GIMaterial): linear RGB in [0, 1] as 8 bits per channel (red in the low byte),
		// and a color in nits as shared-exponent RGB9E5 (EXT_texture_shared_exponent; values clamped to [0, 65408], what
		// Include/Voxelize.slang unpacks).
		uint32_t PackAlbedo(const glm::vec3& albedo);
		uint32_t PackRGB9E5(const glm::vec3& color);
		glm::vec3 UnpackRGB9E5(uint32_t value);

		// The frames the bounce series takes to settle after a change, for a share `ratio` each bounce keeps of the one before
		// (VoxelClipmap::GetBounceAlbedo times the bounce's gain; clamped to [0, c_GIMaxBounceAlbedo]): in a closed room the
		// light after k frames is the series' first k terms, so the next frame adds ratio^k (1 - ratio) of it; the first k where
		// that falls below c_GISettleChange, plus c_GISettleMarginFrames. 0 for a ratio of 0 (one bounce: settled with the
		// voxels).
		uint32_t GetSettleFrames(float ratio);

		// The frame's place in the field history's whole cycles of turns (u_GI.HistoryLimits.w, GI/FieldReduce.comp), the light's
		// inputs having stood still for `stillFrames` frames and the cycles starting after `cycleStart` of them: -1 before, then
		// the first cycle's frames as they are (0 to `turns` - 1: its first frame is 0) and later ones `turns`
		// plus the frame modulo the cycle, so the value stays small enough for a float to keep exactly however long the view stands.
		float GetHistoryCycleFrame(uint32_t stillFrames, uint32_t cycleStart, uint32_t turns);
		// How many times as many sub-rays per axis a traced frame gives the finest cascade's probes when it lets the histories hold at
		// most `longest` frames (RenderData::c_GIRayBoost): what the frames do not average the rays must.
		uint32_t GetRayBoost(float longest);
		// GIProbePassParameters::SubRays of a cascade (0 the finest) of `subRays` a texel and axis, with the frame's boost (marched frames have
		// none: 1).
		uint32_t GetSubRays(uint32_t subRays, uint32_t cascade, uint32_t boost);
	}

}
