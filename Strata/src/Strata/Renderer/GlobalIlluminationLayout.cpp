#include "stpch.h"
#include "Strata/Renderer/GlobalIlluminationLayout.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <utility>

namespace Strata
{

	namespace
	{

		// Where the rays of a traced level's cascades end (m) with cascade 0's probes c_RayIntervalSpacing apart; the last goes on. The
		// Cornell box against its path-traced reference (High, every bounce; the points' mean |log2| of the ratio, the median ratio)
		// and High's cost in the sun room at 3840 x 2160: the march's own 0.5, 2 and 8 m 0.353, 0.82 and 3.16 ms; 1, 4 and 16 m 0.217,
		// 0.94 and 3.46 ms; 2, 8 and 32 m 0.240, 0.95 and 3.68 ms; 2, 4 and 8 m 0.231, 0.98 and 3.69 ms (the march 0.432 and 0.98).
		// 1, 4 and 16 m were the first choice by that box, which is even and lit by one large lamp. A small hut with the sun's patches on
		// its floor told otherwise: a parent 2 m aside continues a child's ray from 4 m on and sees the patch elsewhere, or not at all,
		// and squares of light of the parents' spacing lay on the walls. That hut's wall off its path-traced picture ("A smooth wall
		// beside a sunlit doorway", mean |log2|; its blocks' steps): 0.145 and 0.0353 with 1, 4 and 16 m, 0.083 and 0.0306 with 1, 8 and
		// 32 m, 0.077 and 0.0275 with 0.6, 10 and 40 m (kept). A second end between 6 and 9 m darkened the audit's rooms, whose openings
		// lie that far (the ruin's walls 0.85 to 0.91 of the triangle tracer's; 0.93 with these, 0.95 with 11 or 12 m). With 1 m first
		// the ground beside a character took too much of its color, and with 2 m the Cornell box's corners darkened to 0.32 of their
		// neighbours (0.36 with these). 4, 16 and 64 m: smoother still, but 2.46 ms where 1, 8 and 32 m cost 2.12.
		constexpr float c_RayIntervalEnds[] = { 0.6f, 10.0f, 40.0f };
		constexpr float c_RayIntervalSpacing = 0.5f;

		int64_t FloorDivide(int64_t value, int64_t divisor)
		{
			const int64_t quotient = value / divisor;
			return (value % divisor != 0 && (value < 0) != (divisor < 0)) ? quotient - 1 : quotient;
		}

		glm::i64vec3 FloorDivide(const glm::i64vec3& value, int64_t divisor)
		{
			return glm::i64vec3(FloorDivide(value.x, divisor), FloorDivide(value.y, divisor), FloorDivide(value.z, divisor));
		}

		// The point on the octahedron |x| + |y| + |z| = 1 that OctahedralDecode normalizes for an encoded position in [-1, 1]^2.
		glm::vec3 GetOctahedronPoint(const glm::vec2& encoded)
		{
			glm::vec3 point(encoded, 1.0f - std::abs(encoded.x) - std::abs(encoded.y));
			const float fold = std::max(-point.z, 0.0f);
			point.x += point.x >= 0.0f ? -fold : fold;
			point.y += point.y >= 0.0f ? -fold : fold;
			return point;
		}

		glm::vec2 GetTexelCenter(uint32_t u, uint32_t v, uint32_t a)
		{
			const float size = static_cast<float>(a);
			return glm::vec2((static_cast<float>(u) + 0.5f) / size * 2.0f - 1.0f, (static_cast<float>(v) + 0.5f) / size * 2.0f - 1.0f);
		}

		// The octahedral map's Jacobian at a texel's center, up to a constant factor.
		double GetSolidAngleWeight(uint32_t u, uint32_t v, uint32_t a)
		{
			const double length = glm::length(glm::dvec3(GetOctahedronPoint(GetTexelCenter(u, v, a))));
			return 1.0 / (length * length * length);
		}

		// The pieces of [first, end) along one axis: split where the texels wrap and at most c_GIMaxRegionVoxels long.
		void SplitAxis(int64_t first, int64_t end, int64_t dimension, std::vector<std::pair<int64_t, int64_t>>& outRanges)
		{
			outRanges.clear();
			for (int64_t start = first; start < end;)
			{
				const int64_t wrap = (FloorDivide(start, dimension) + 1) * dimension;
				const int64_t stop = std::min({ end, wrap, start + static_cast<int64_t>(RenderData::c_GIMaxRegionVoxels) });
				outRanges.emplace_back(start, stop);
				start = stop;
			}
		}

	}

	uint64_t GlobalIlluminationMemory::GetTotal() const
	{
		return VoxelLevels + Scratch + Atlases + Weights + Validity + Field + FieldDepth + FieldIrradiance + FieldHistory + NearProbes + Tiles + WorkItems + Regions
			+ Movers;
	}

	GlobalIlluminationMemory GlobalIlluminationLayout::GetMemory() const
	{
		// Material (RGBA8), emission (R32_UINT), normal (RGBA8_SNORM), radiance (RGBA16F) and, where kept, cells (RGBA16_UINT) per voxel;
		// the scratch's words per voxel (Include/Voxelize.slang). Without the cells a level's one placeholder texel is not counted.
		const uint64_t voxelBytes = 4 + 4 + 4 + 8 + (Cells ? 8 : 0);
		const uint64_t scratchBytes = (RenderData::c_GIScratchWords + (Cells ? RenderData::c_GICellScratchWords : 0)) * 4;
		constexpr uint64_t c_RayBytes = 8;
		constexpr uint64_t c_WeightBytes = 2 * 4;
		constexpr uint64_t c_ValidityBytes = 4;
		constexpr uint64_t c_FieldBytes = 6 * 8;
		constexpr uint64_t c_FieldBoundBytes = 4; // Cascade 0's bound for the never-black floor (R32F)
		constexpr uint64_t c_FieldDepthBytes = RenderData::c_GIFieldDepthTexels * RenderData::c_GIFieldDepthTexels * 4;
		constexpr uint64_t c_FieldIrradianceBytes = 9 * 8;
		// The history's state and the first running means of the faces and the harmonics (single precision), and where the
		// layout bounces the latest frame's faces alone (what re-injection reads).
		constexpr uint64_t c_FieldHistoryBytes = RenderData::c_GIHistoryStateTexels * 8 + 6 * 16 + 9 * 16;
		constexpr uint64_t c_FrameFieldBytes = 6 * 8;
		constexpr uint64_t c_MaxTiles = 32768;
		constexpr uint64_t c_TileBytes = 8;
		constexpr uint64_t c_MaxWorkItems = 65536;
		constexpr uint64_t c_WorkItemBytes = 16 + 8; // A work item and a triangle group

		GlobalIlluminationMemory memory;
		for (const VoxelLevelLayout& level : Levels)
			memory.VoxelLevels += static_cast<uint64_t>(level.Dimensions.x) * level.Dimensions.y * level.Dimensions.z * voxelBytes;
		memory.Scratch = static_cast<uint64_t>(BatchVoxels) * scratchBytes;
		for (size_t k = 0; k < Cascades.size(); k++)
		{
			const ProbeCascadeLayout& cascade = Cascades[k];
			const uint64_t probes = static_cast<uint64_t>(cascade.Grid.x) * cascade.Grid.y * cascade.Grid.z;
			if (k > 0 || Rays) // Cascade 0's marched rays go straight into the field
				memory.Atlases += probes * cascade.DirectionsPerAxis * cascade.DirectionsPerAxis * c_RayBytes;
			if (k + 1 < Cascades.size())
				memory.Weights += probes * c_WeightBytes;
			memory.Validity += probes * c_ValidityBytes;
			if (k == 0)
			{
				memory.Field = probes * (c_FieldBytes + c_FieldBoundBytes);
				memory.FieldDepth = probes * c_FieldDepthBytes;
				memory.FieldIrradiance = probes * c_FieldIrradianceBytes;
				if (Rays)
					memory.Validity += probes * c_ValidityBytes; // Where the rays start
				if (Rays && Bounces)
					memory.Validity += probes * c_ValidityBytes; // The frame before's, for the light of the rays' hits
				memory.FieldHistory = probes * (c_FieldHistoryBytes + (Bounces ? c_FrameFieldBytes : 0)) + (Bounces ? 0 : 8)
					+ RenderData::c_GIMaxHistoryRegions * sizeof(RenderData::GIHistoryRegion);
			}
		}
		// The finest near cascade keeps what cascade 0 keeps but the frame's faces (re-injection reads cascade 0's field alone) and
		// binds a texel in their place; the others keep rays. Every near cascade has parents (the last, the field's top cascade).
		for (size_t k = 0; k < NearProbes.Cascades.size(); k++)
		{
			const ProbeCascadeLayout& cascade = NearProbes.Cascades[k];
			const uint64_t probes = static_cast<uint64_t>(cascade.Grid.x) * cascade.Grid.y * cascade.Grid.z;
			memory.NearProbes += probes * (c_ValidityBytes + c_WeightBytes);
			if (k == 0)
				memory.NearProbes += probes * (c_FieldBytes + c_FieldDepthBytes + c_FieldIrradianceBytes + c_FieldHistoryBytes) + 8;
			if (k == 0 && Rays)
				memory.NearProbes += probes * c_ValidityBytes; // Where the rays start
			if (k > 0 || Rays)
				memory.NearProbes += probes * cascade.DirectionsPerAxis * cascade.DirectionsPerAxis * c_RayBytes;
		}
		memory.Tiles = c_MaxTiles * c_TileBytes;
		memory.WorkItems = c_MaxWorkItems * c_WorkItemBytes;
		memory.Regions = static_cast<uint64_t>(RenderData::c_GIMaxRegions) * sizeof(RenderData::VoxelRegion) + RenderData::c_GICounterWords * sizeof(uint32_t);
		// Per voxel of a brick the material, emission, normal and (where kept) cells it held; the frame's bricks and those of the frame
		// before; the boxes.
		constexpr uint64_t c_BrickVoxels = RenderData::c_GIMoverBrickVoxels * RenderData::c_GIMoverBrickVoxels * RenderData::c_GIMoverBrickVoxels;
		const uint64_t backupBytes = (RenderData::c_GIMoverBackupWords + (Cells ? RenderData::c_GIMoverCellBackupWords : 0)) * 4;
		memory.Movers = static_cast<uint64_t>(MoverBricks) * (c_BrickVoxels * backupBytes + 2 * sizeof(RenderData::VoxelMoverBrick))
			+ RenderData::c_GIMaxMoverBoxes * sizeof(RenderData::VoxelMover);
		return memory;
	}

	uint64_t GlobalIlluminationLayout::GetRaysPerFrame() const
	{
		uint64_t rays = 0;
		for (const std::vector<ProbeCascadeLayout>* cascades : { &Cascades, &NearProbes.Cascades })
		{
			for (const ProbeCascadeLayout& cascade : *cascades)
				rays += static_cast<uint64_t>(cascade.Grid.x) * cascade.Grid.y * cascade.Grid.z * cascade.DirectionsPerAxis * cascade.DirectionsPerAxis
					* cascade.SubRays * cascade.SubRays;
		}
		return rays;
	}

	uint64_t VoxelBox::GetVoxelCount() const
	{
		if (IsEmpty())
			return 0;
		const glm::i64vec3 size = Maximum - Minimum;
		return static_cast<uint64_t>(size.x) * static_cast<uint64_t>(size.y) * static_cast<uint64_t>(size.z);
	}

	bool VoxelBox::Contains(const VoxelBox& other) const
	{
		return other.IsEmpty() || (glm::all(glm::lessThanEqual(Minimum, other.Minimum)) && glm::all(glm::greaterThanEqual(Maximum, other.Maximum)));
	}

	bool VoxelBox::Intersects(const VoxelBox& other) const
	{
		return !Intersection(other).IsEmpty();
	}

	VoxelBox VoxelBox::Intersection(const VoxelBox& other) const
	{
		return VoxelBox { glm::max(Minimum, other.Minimum), glm::min(Maximum, other.Maximum) };
	}

	namespace GlobalIllumination
	{

		std::optional<GlobalIlluminationLayout> ComputeLayout(GlobalIlluminationLevel level)
		{
			if (level == GlobalIlluminationLevel::Off)
				return std::nullopt;
			const bool traced = RendererQuality::IsTracedGlobalIllumination(level);
			level = RendererQuality::GetMarchedGlobalIllumination(level);
			// Ultra is High's layout and the near probes.
			const bool high = level == GlobalIlluminationLevel::High || level == GlobalIlluminationLevel::Ultra;
			const uint32_t levelCount = high ? 4 : 3;
			const float firstVoxelSize = high ? 0.10f : 0.20f;
			const glm::uvec3 dimensions = high ? glm::uvec3(128, 64, 128) : glm::uvec3(64, 32, 64);
			const uint32_t cascadeCount = high ? 4 : 3;
			const float firstSpacing = high ? 0.5f : 1.0f;
			const glm::uvec3 firstGrid = high ? glm::uvec3(48, 40, 48) : glm::uvec3(24, 20, 24);

			GlobalIlluminationLayout layout;
			for (uint32_t index = 0; index < levelCount; index++)
				layout.Levels.push_back(VoxelLevelLayout { firstVoxelSize * static_cast<float>(1u << index), dimensions, index == 0 && high ? RenderData::c_GIFinestLevelDrop : 0.0f });
			for (uint32_t k = 0; k < cascadeCount; k++)
			{
				ProbeCascadeLayout cascade;
				cascade.Spacing = firstSpacing * static_cast<float>(1u << k);
				cascade.Grid = firstGrid / (1u << k);
				// Directions four times as many per cascade from cascade 1's 64; cascade 0 marches cascade 1's directions (its rays go
				// straight into the field, each continued by cascade 1's merged ray of the same direction: FieldReduce.comp).
				cascade.DirectionsPerAxis = 4u << std::max(k, 1u);
				// Intervals four times as long per cascade: [0, s0], [s0, 4 s0], [4 s0, 16 s0]..., the top one without an end.
				cascade.IntervalStart = k == 0 ? 0.0f : firstSpacing * static_cast<float>(1u << (2 * (k - 1)));
				cascade.IntervalEnd = k + 1 == cascadeCount ? std::numeric_limits<float>::infinity() : firstSpacing * static_cast<float>(1u << (2 * k));
				cascade.LeadIn = cascade.IntervalStart;
				cascade.Overlap = k + 1 == cascadeCount ? 0.0f : cascade.Spacing;
				cascade.MinimumLevel = k == 0 ? 0 : std::min(k - 1, 1u);
				cascade.SubRays = k > 0 && k + 1 < cascadeCount ? 2u : 1u;
				layout.Cascades.push_back(cascade);
			}
			layout.BatchVoxels = std::min(RenderData::c_GIMaxRegionVoxels * RenderData::c_GIMaxRegionVoxels * RenderData::c_GIMaxRegionVoxels,
				dimensions.x * dimensions.y * dimensions.z);
			layout.MoverBricks = high ? 512 : 256;
			layout.FieldExtent = glm::vec3(firstGrid) * firstSpacing;
			layout.FieldSnap = layout.Cascades.back().Spacing;
			// The field reaches only where voxel level 2, the coarsest the gather reads, holds every point while a scroll is
			// voxelized: its valid box a slab short on the side the camera moves toward, the camera up to a step on, less
			// c_GILevelGuardVoxels; a point no level holds takes today's light at once (Include/GIField.slang), a seam that would
			// jump. Low's level 2 (32 voxels of 0.8 m up) holds (16 - 2 * 4 - 2) * 0.8 = 4.8 m up and down: 2.8 m at full weight
			// and the fade. High's holds 8.8 m.
			layout.FieldFullExtent = high ? glm::vec2(7.5f, 5.5f) : glm::vec2(7.0f, 2.8f);
			layout.FieldFade = 2.0f;
			// Low's march takes one bounce, which its coarse voxels' light hides the lack of; rays that meet the triangles leave what the
			// sun does not reach dark without more.
			layout.Bounces = high || traced;
			layout.Cells = true;
			layout.Rays = traced;
			layout.OrphanWeight = high || traced ? RenderData::c_GIOrphanWeight : 0.0f;
			// Ultra's near cascades: the field's cascades but the top at half their spacings and intervals over 13 x 7 x 13 m (the
			// finest 52 x 28 x 52 probes of 0.25 m, then 0.5 m and 1 m), the last marching on to the top cascade's start (over
			// [1, 8] m), so each near cascade's parents are the next one's probes and the last's the top cascade's. They move in whole
			// steps of the last one's spacing (1 m), so every near probe keeps its world place, around voxel level 0's window's
			// center (c_GIFinestLevelDrop below the camera), and reach as far from it as level 0 has full weight (its window's half
			// extent less a scroll step, the guard and the blend: 5.6 m across, 2.4 m up and down, so 1.6 m above the camera and 3.2 m
			// below it): beyond, their rays saw level 1's 0.2 m voxels, coarser than their spacing, which closed the gaps their
			// gather's biases (in level 0's voxels) look through, and the light they gave left a pink band across the Third-Person
			// sample's floor and a dark rim along the Cornell box's ceiling. Within that the gather's lookup point
			// (c_GINearGatherNormalBiasVoxels off the surface) keeps all eight probes around it in the finest grid with that center
			// half a step off the grid's (half the extent less half a spacing, half a step and the bias: 5.74 m across, 2.74 m up and
			// down). Each traces the directions of the field's cascade of its index; near cascade 1 the field's 2 x 2 sub-rays a
			// texel, the others one ray: with one ray in near cascade 1 the sun room's bounce stepped twice as far a frame while the
			// sun turned 0.2 degrees a frame (its largest block 8.2% against 3.7%, main's 3.5%; one ray in near cascade 2 changed
			// nothing there), and the sub-rays of both cascades cost Ultra 3.5 ms at 3840 x 2160 (the sun room's GI 11.5 against 9.0 ms,
			// over its budget), cascade 1's alone 0.5 ms.
			if (level == GlobalIlluminationLevel::Ultra)
			{
				const float nearFirstSpacing = 0.5f * firstSpacing;
				const glm::uvec3 nearFirstGrid(52, 28, 52);
				const uint32_t nearCount = cascadeCount - 1;
				for (uint32_t k = 0; k < nearCount; k++)
				{
					const bool last = k + 1 == nearCount;
					ProbeCascadeLayout cascade;
					cascade.Spacing = nearFirstSpacing * static_cast<float>(1u << k);
					cascade.Grid = nearFirstGrid / (1u << k);
					cascade.DirectionsPerAxis = layout.Cascades[k].DirectionsPerAxis;
					cascade.IntervalStart = k == 0 ? 0.0f : nearFirstSpacing * static_cast<float>(1u << (2 * (k - 1)));
					cascade.IntervalEnd = last ? layout.Cascades.back().IntervalStart : nearFirstSpacing * static_cast<float>(1u << (2 * k));
					cascade.LeadIn = cascade.IntervalStart;
					cascade.Overlap = cascade.Spacing;
					cascade.MinimumLevel = k == 0 ? 0 : std::min(k - 1, 1u);
					cascade.SubRays = k == 1 ? layout.Cascades[k].SubRays : 1u;
					layout.NearProbes.Cascades.push_back(cascade);
				}
				layout.NearProbes.Snap = layout.NearProbes.Cascades.back().Spacing;
				layout.NearProbes.Center = -RenderData::c_GIFinestLevelDrop;
				layout.NearProbes.FullExtent = glm::vec2(4.8f, 1.6f);
				layout.NearProbes.Fade = 0.8f;
			}
			// The rays' intervals, the near cascades' the field's: a hit is exact at any distance, but a parent's ray sees the scene from
			// beside the child, which shows most near walls (c_RayIntervalEnds).
			const auto setRayIntervals = [scale = firstSpacing / c_RayIntervalSpacing](std::vector<ProbeCascadeLayout>& cascades)
			{
				for (size_t k = 0; k < cascades.size(); k++)
				{
					cascades[k].RayStart = k == 0 ? 0.0f : c_RayIntervalEnds[k - 1] * scale;
					cascades[k].RayEnd = std::isinf(cascades[k].IntervalEnd) ? cascades[k].IntervalEnd : c_RayIntervalEnds[k] * scale;
				}
			};
			setRayIntervals(layout.Cascades);
			setRayIntervals(layout.NearProbes.Cascades);
			return layout;
		}

		glm::vec3 GetDirection(uint32_t u, uint32_t v, uint32_t a)
		{
			return glm::normalize(GetOctahedronPoint(GetTexelCenter(u, v, a)));
		}

		float GetSolidAngle(uint32_t u, uint32_t v, uint32_t a)
		{
			double total = 0.0;
			for (uint32_t row = 0; row < a; row++)
			{
				for (uint32_t column = 0; column < a; column++)
					total += GetSolidAngleWeight(column, row, a);
			}
			return static_cast<float>(4.0 * glm::pi<double>() * GetSolidAngleWeight(u, v, a) / total);
		}

		float GetSolidAngleNormalization(uint32_t a)
		{
			double total = 0.0;
			for (uint32_t row = 0; row < a; row++)
			{
				for (uint32_t column = 0; column < a; column++)
					total += GetSolidAngleWeight(column, row, a);
			}
			return total > 0.0 ? static_cast<float>(4.0 * glm::pi<double>() / total) : 0.0f;
		}

		glm::vec3 GetFaceAxis(uint32_t face)
		{
			glm::vec3 axis(0.0f);
			axis[static_cast<int>(std::min(face, 5u) / 2)] = (face % 2) == 0 ? 1.0f : -1.0f;
			return axis;
		}

		float GetFaceCosineSum(uint32_t face, uint32_t a)
		{
			return GetFaceCosineSum(face, a, glm::mat3(1.0f));
		}

		float GetFaceCosineSum(uint32_t face, uint32_t a, const glm::mat3& rotation)
		{
			const glm::vec3 axis = GetFaceAxis(face);
			double sum = 0.0;
			for (uint32_t v = 0; v < a; v++)
			{
				for (uint32_t u = 0; u < a; u++)
					sum += static_cast<double>(std::max(glm::dot(rotation * GetDirection(u, v, a), axis), 0.0f)) * GetSolidAngle(u, v, a);
			}
			return static_cast<float>(sum);
		}

		glm::mat3 GetFrameRotation(uint32_t frame, uint32_t turns)
		{
			const uint32_t turn = turns > 0 ? frame % turns : 0;
			if (turn == 0)
				return glm::mat3(1.0f);
			// The R-sequence in three dimensions: frac(0.5 + n / phi^k), phi the plastic number (the real root of x^4 = x + 1).
			constexpr double c_Phi = 1.2207440846057594753616853491;
			const double n = static_cast<double>(turn);
			double u[3];
			double power = c_Phi;
			for (double& value : u)
			{
				const double raw = 0.5 + n / power;
				value = raw - std::floor(raw);
				power *= c_Phi;
			}
			// Shoemake's uniform random rotation from three uniform numbers.
			const double tau = 2.0 * glm::pi<double>();
			const double a = std::sqrt(1.0 - u[0]);
			const double b = std::sqrt(u[0]);
			const glm::dquat rotation(b * std::cos(tau * u[2]), a * std::sin(tau * u[1]), a * std::cos(tau * u[1]), b * std::sin(tau * u[2]));
			return glm::mat3(glm::mat3_cast(glm::normalize(rotation)));
		}

		float GetLightChange(const LightInputs& before, const LightInputs& after)
		{
			constexpr float c_Replaced = std::numeric_limits<float>::infinity();
			// A color's change in jumps: its largest component's over c_GIHistoryLightJump of the largest component of either.
			const auto colorChange = [](const glm::vec4& a, const glm::vec4& b)
			{
				const glm::vec3 difference = glm::abs(glm::vec3(a) - glm::vec3(b));
				const float scale = std::max({ std::abs(a.x), std::abs(a.y), std::abs(a.z), std::abs(b.x), std::abs(b.y), std::abs(b.z), 1e-6f });
				return std::max({ difference.x, difference.y, difference.z }) / (RenderData::c_GIHistoryLightJump * scale);
			};
			const glm::dvec3 sunBefore(glm::vec3(before.SunDirection));
			const glm::dvec3 sunAfter(glm::vec3(after.SunDirection));
			const double lengthBefore = glm::length(sunBefore);
			const double lengthAfter = glm::length(sunAfter);
			// The angle between two directions through atan2 of the cross and dot products: exact for the small angles a slow sun turns
			// by, where the cosine's is not.
			const auto angleBetween = [](const glm::dvec3& a, const glm::dvec3& b) { return std::atan2(glm::length(glm::cross(a, b)), glm::dot(a, b)); };
			// A sun that appeared or went (no direction on one side) jumped.
			float sunTurn = 0.0f;
			if ((lengthBefore > 0.0) != (lengthAfter > 0.0))
				return c_Replaced;
			if (lengthBefore > 0.0)
				sunTurn = static_cast<float>(angleBetween(sunBefore, sunAfter) / static_cast<double>(RenderData::c_GIHistorySunJumpRadians));
			// The environment's parameters are of three kinds: its intensity (relative), its rotation (an angle, around the circle) and
			// its mip count and presence (any change).
			if (before.Environment.z != after.Environment.z || before.Environment.w != after.Environment.w)
				return c_Replaced;
			// A sun on its course has its sky computed anew every half degree: the same air, a little later. Taken for another sky it started
			// every probe's history again, a jump of the whole room's light every few seconds of a day.
			float skyTurn = 0.0f;
			if (before.EnvironmentCube != after.EnvironmentCube)
			{
				if (before.Atmosphere == 0 || before.Atmosphere != after.Atmosphere)
					return c_Replaced;
				skyTurn = static_cast<float>(angleBetween(glm::dvec3(before.AtmosphereSun), glm::dvec3(after.AtmosphereSun)) / static_cast<double>(RenderData::c_GIHistorySkyJumpRadians));
			}
			const float intensity = std::max({ std::abs(before.Environment.x), std::abs(after.Environment.x), 1e-6f });
			const float brightened = std::abs(after.Environment.x - before.Environment.x) / (RenderData::c_GIHistoryLightJump * intensity);
			const double turn = std::remainder(static_cast<double>(after.Environment.y) - static_cast<double>(before.Environment.y), 2.0 * glm::pi<double>());
			const float rotated = static_cast<float>(std::abs(turn) / static_cast<double>(RenderData::c_GIHistorySunJumpRadians));
			return std::max({ sunTurn, skyTurn, colorChange(before.SunColor, after.SunColor), colorChange(before.Ambient, after.Ambient), brightened, rotated });
		}

		bool LightJumped(const LightInputs& before, const LightInputs& after)
		{
			return GetLightChange(before, after) > 1.0f;
		}

		float GetLampHistoryFrames(float change)
		{
			constexpr float c_Shortest = static_cast<float>(RenderData::c_GIHistoryMoverFrames);
			constexpr float c_Longest = static_cast<float>(RenderData::c_GIHistoryFrames);
			return change > 0.0f ? std::clamp(RenderData::c_GIHistoryLampFrames / change, c_Shortest, c_Longest) : c_Longest;
		}

		void LampFlicker::Add(const glm::vec3& color)
		{
			if (Known && Flickers)
			{
				const glm::vec3 range = PreviousMaximum - PreviousMinimum;
				const float least = RenderData::c_GIHistoryLightJump * std::max({ PreviousMaximum.x, PreviousMaximum.y, PreviousMaximum.z });
				const glm::vec3 margin = glm::max(range, glm::vec3(least)) * (1.0f - RenderData::c_GILampWindowOverlap);
				if (glm::any(glm::lessThan(color, PreviousMinimum - margin)) || glm::any(glm::greaterThan(color, PreviousMaximum + margin)))
					*this = {};
			}
			Minimum = Frames == 0 ? color : glm::min(Minimum, color);
			Maximum = Frames == 0 ? color : glm::max(Maximum, color);
			if (++Frames < RenderData::c_GILampWindowFrames)
				return;
			if (HasPrevious)
			{
				// A channel whose light is as good as constant has no range to compare.
				const glm::vec3 lowest = glm::min(Minimum, PreviousMinimum);
				const glm::vec3 highest = glm::max(Maximum, PreviousMaximum);
				const float largest = std::max({ highest.x, highest.y, highest.z });
				const glm::vec3 both = highest - lowest;
				const glm::vec3 common = glm::min(Maximum, PreviousMaximum) - glm::max(Minimum, PreviousMinimum);
				Flickers = true;
				for (int channel = 0; channel < 3; channel++)
				{
					if (both[channel] > RenderData::c_GIHistoryLightJump * largest && common[channel] < RenderData::c_GILampWindowOverlap * both[channel])
						Flickers = false;
				}
				Known = true;
			}
			PreviousMinimum = Minimum;
			PreviousMaximum = Maximum;
			HasPrevious = true;
			Frames = 0;
		}

		glm::i64vec3 GetFieldProbeIndex(const GlobalIlluminationLayout& layout, const glm::dvec3& fieldMinimum)
		{
			if (layout.Cascades.empty())
				return glm::i64vec3(0);
			const glm::dvec3 scaled = glm::round(fieldMinimum / static_cast<double>(layout.Cascades.front().Spacing));
			return glm::i64vec3(static_cast<int64_t>(scaled.x), static_cast<int64_t>(scaled.y), static_cast<int64_t>(scaled.z));
		}

		glm::uvec3 GetFieldTexel(const GlobalIlluminationLayout& layout, const glm::i64vec3& probeIndex)
		{
			if (layout.Cascades.empty())
				return glm::uvec3(0);
			return GetTexel(probeIndex, layout.Cascades.front().Grid);
		}

		glm::dvec3 GetNearMinimum(const GlobalIlluminationLayout& layout, const glm::dvec3& cameraPosition)
		{
			const double snap = static_cast<double>(layout.NearProbes.Snap);
			if (!(snap > 0.0) || layout.NearProbes.Cascades.empty())
				return cameraPosition;
			const ProbeCascadeLayout& finest = layout.NearProbes.Cascades.front();
			const glm::dvec3 extent = glm::dvec3(finest.Grid) * static_cast<double>(finest.Spacing);
			const glm::dvec3 center = cameraPosition + glm::dvec3(0.0, static_cast<double>(layout.NearProbes.Center), 0.0);
			return snap * glm::floor((center - extent * 0.5) / snap + 0.5);
		}

		glm::i64vec3 GetNearProbeIndex(const GlobalIlluminationLayout& layout, const glm::dvec3& nearMinimum)
		{
			if (layout.NearProbes.Cascades.empty() || !(layout.NearProbes.Cascades.front().Spacing > 0.0f))
				return glm::i64vec3(0);
			const glm::dvec3 scaled = glm::round(nearMinimum / static_cast<double>(layout.NearProbes.Cascades.front().Spacing));
			return glm::i64vec3(static_cast<int64_t>(scaled.x), static_cast<int64_t>(scaled.y), static_cast<int64_t>(scaled.z));
		}

		glm::uvec3 GetNearTexel(const GlobalIlluminationLayout& layout, const glm::i64vec3& probeIndex)
		{
			if (layout.NearProbes.Cascades.empty() || glm::any(glm::equal(layout.NearProbes.Cascades.front().Grid, glm::uvec3(0))))
				return glm::uvec3(0);
			return GetTexel(probeIndex, layout.NearProbes.Cascades.front().Grid);
		}

		glm::dvec3 GetFieldMinimum(const GlobalIlluminationLayout& layout, const glm::dvec3& cameraPosition)
		{
			const double snap = static_cast<double>(layout.FieldSnap);
			if (!(snap > 0.0))
				return cameraPosition;
			return snap * glm::floor((cameraPosition - glm::dvec3(layout.FieldExtent) * 0.5) / snap + 0.5);
		}

		glm::i64vec3 GetVoxelIndex(const glm::dvec3& position, float voxelSize)
		{
			const glm::dvec3 scaled = glm::floor(position / static_cast<double>(voxelSize));
			return glm::i64vec3(static_cast<int64_t>(scaled.x), static_cast<int64_t>(scaled.y), static_cast<int64_t>(scaled.z));
		}

		glm::i64vec3 GetWindowMinimum(const VoxelLevelLayout& level, const glm::dvec3& cameraPosition)
		{
			const glm::i64vec3 center = GetVoxelIndex(cameraPosition - glm::dvec3(0.0, static_cast<double>(level.Drop), 0.0), level.VoxelSize);
			const int64_t step = RenderData::c_GIScrollVoxels;
			return FloorDivide(center - glm::i64vec3(level.Dimensions / 2u), step) * step;
		}

		VoxelBox GetWindow(const VoxelLevelLayout& level, const glm::i64vec3& minimum)
		{
			return VoxelBox { minimum, minimum + glm::i64vec3(level.Dimensions) };
		}

		glm::uvec3 GetTexel(const glm::i64vec3& voxel, const glm::uvec3& dimensions)
		{
			glm::uvec3 texel;
			for (int axis = 0; axis < 3; axis++)
			{
				const int64_t dimension = dimensions[axis];
				texel[axis] = static_cast<uint32_t>(voxel[axis] - FloorDivide(voxel[axis], dimension) * dimension);
			}
			return texel;
		}

		void SplitRegion(const VoxelBox& box, const glm::uvec3& dimensions, std::vector<VoxelBox>& outPieces)
		{
			if (box.IsEmpty())
				return;
			std::vector<std::pair<int64_t, int64_t>> ranges[3];
			for (int axis = 0; axis < 3; axis++)
				SplitAxis(box.Minimum[axis], box.Maximum[axis], dimensions[axis], ranges[axis]);
			for (const auto& [z0, z1] : ranges[2])
			{
				for (const auto& [y0, y1] : ranges[1])
				{
					for (const auto& [x0, x1] : ranges[0])
						outPieces.push_back(VoxelBox { glm::i64vec3(x0, y0, z0), glm::i64vec3(x1, y1, z1) });
				}
			}
		}

		bool GetScrollSlabs(const glm::i64vec3& oldMinimum, const glm::i64vec3& newMinimum, const glm::uvec3& dimensions, std::vector<VoxelBox>& outSlabs)
		{
			const glm::i64vec3 size(dimensions);
			for (int axis = 0; axis < 3; axis++)
			{
				const int64_t move = newMinimum[axis] - oldMinimum[axis];
				if (move >= size[axis] || -move >= size[axis])
					return false;
			}
			const VoxelBox before { oldMinimum, oldMinimum + size };
			const VoxelBox after { newMinimum, newMinimum + size };
			// Axis by axis: the new window's part beyond the old one on this axis, within the overlap on the axes before it and
			// the new window's whole range on the axes after it. The three are disjoint and make up the new window minus the old.
			for (int axis = 0; axis < 3; axis++)
			{
				if (newMinimum[axis] == oldMinimum[axis])
					continue;
				VoxelBox slab = after;
				for (int earlier = 0; earlier < axis; earlier++)
				{
					slab.Minimum[earlier] = std::max(before.Minimum[earlier], after.Minimum[earlier]);
					slab.Maximum[earlier] = std::min(before.Maximum[earlier], after.Maximum[earlier]);
				}
				if (newMinimum[axis] > oldMinimum[axis])
					slab.Minimum[axis] = before.Maximum[axis];
				else
					slab.Maximum[axis] = before.Minimum[axis];
				SplitRegion(slab, dimensions, outSlabs);
			}
			return true;
		}

		VoxelBox SnapToBricks(const VoxelBox& box)
		{
			const int64_t brick = RenderData::c_GIRegionBrick;
			VoxelBox snapped;
			snapped.Minimum = FloorDivide(box.Minimum, brick) * brick;
			snapped.Maximum = -FloorDivide(-box.Maximum, brick) * brick;
			return snapped;
		}

		glm::i64vec3 GetAnchorVoxel(const glm::i64vec3& windowMinimum)
		{
			return FloorDivide(windowMinimum, RenderData::c_GIAnchorVoxels) * RenderData::c_GIAnchorVoxels;
		}

		glm::vec3 GetVoxelCoordinate(const RenderData::AffineTransform& world, const glm::vec3& position, const glm::vec3& anchor, float voxelSize)
		{
			// The operations of Include/Voxelize.slang's GetVoxelCoordinate, in its order (precise there: no contraction).
			glm::vec3 coordinate;
			for (int row = 0; row < 3; row++)
			{
				const glm::vec4& rows = world.Rows[row];
				const float translation = rows.w - anchor[row];
				const float rotated = (rows.x * position.x + rows.y * position.y) + rows.z * position.z;
				const float value = (rotated + translation) / voxelSize;
				const float boundary = std::round(value);
				coordinate[row] = std::abs(value - boundary) <= RenderData::c_GISnapVoxels ? boundary : value;
			}
			return coordinate;
		}

		float GetLevelWeight(const VoxelLevelLayout& level, const glm::vec3& relative)
		{
			const float voxel = level.VoxelSize;
			const glm::vec3 margin = glm::vec3(level.Dimensions) * (0.5f * voxel)
				- static_cast<float>(RenderData::c_GIScrollVoxels + RenderData::c_GILevelGuardVoxels) * voxel - glm::abs(relative + glm::vec3(0.0f, level.Drop, 0.0f));
			const float nearest = std::min({ margin.x, margin.y, margin.z });
			return std::clamp(nearest / (static_cast<float>(RenderData::c_GILevelBlendVoxels) * voxel), 0.0f, 1.0f);
		}

		uint32_t PackAlbedo(const glm::vec3& albedo)
		{
			uint32_t packed = 0;
			for (int channel = 0; channel < 3; channel++)
			{
				const float value = std::isfinite(albedo[channel]) ? std::clamp(albedo[channel], 0.0f, 1.0f) : 0.0f;
				packed |= static_cast<uint32_t>(std::lround(value * 255.0f)) << (8 * channel);
			}
			return packed;
		}

		uint32_t PackRGB9E5(const glm::vec3& color)
		{
			constexpr float c_Largest = 65408.0f;
			glm::vec3 clamped;
			for (int channel = 0; channel < 3; channel++)
				clamped[channel] = std::isfinite(color[channel]) ? std::clamp(color[channel], 0.0f, c_Largest) : (color[channel] > 0.0f ? c_Largest : 0.0f);
			const float largest = std::max({ clamped.x, clamped.y, clamped.z });
			if (largest < 1.52587891e-5f)
				return 0;
			// floor(log2(largest)) from the float's exponent bits, as the shader takes it, plus 1 and the bias 15.
			int exponent = std::max(-16, static_cast<int>((std::bit_cast<uint32_t>(largest) >> 23) & 255u) - 127) + 16;
			float denominator = std::exp2(static_cast<float>(exponent - 24));
			if (std::floor(largest / denominator + 0.5f) >= 512.0f)
			{
				exponent++;
				denominator *= 2.0f;
			}
			uint32_t packed = static_cast<uint32_t>(exponent) << 27;
			for (int channel = 0; channel < 3; channel++)
				packed |= static_cast<uint32_t>(std::min(std::floor(clamped[channel] / denominator + 0.5f), 511.0f)) << (9 * channel);
			return packed;
		}

		glm::vec3 UnpackRGB9E5(uint32_t value)
		{
			const float scale = std::exp2(static_cast<float>(static_cast<int>(value >> 27)) - 24.0f);
			return glm::vec3(static_cast<float>(value & 511u), static_cast<float>((value >> 9) & 511u), static_cast<float>((value >> 18) & 511u)) * scale;
		}

		uint32_t GetSettleFrames(float ratio)
		{
			if (!std::isfinite(ratio) || ratio <= 0.0f)
				return 0;
			const double kept = std::min(static_cast<double>(ratio), static_cast<double>(RenderData::c_GIMaxBounceAlbedo));
			const double frames = std::ceil(std::log(static_cast<double>(RenderData::c_GISettleChange) / (1.0 - kept)) / std::log(kept));
			return static_cast<uint32_t>(std::max(frames, 1.0)) + RenderData::c_GISettleMarginFrames;
		}

		float GetHistoryCycleFrame(uint32_t stillFrames, uint32_t cycleStart, uint32_t turns)
		{
			if (stillFrames < cycleStart)
				return -1.0f;
			const uint32_t frame = stillFrames - cycleStart;
			return static_cast<float>(frame < turns ? frame : turns + frame % turns);
		}

		uint32_t GetRayBoost(float longest)
		{
			return longest < RenderData::c_GIRayBoostFrames ? RenderData::c_GIRayBoost : 1u;
		}

		uint32_t GetSubRays(uint32_t subRays, uint32_t cascade, uint32_t boost)
		{
			if (boost <= 1)
				return subRays;
			if (cascade == 0)
				return boost * subRays;
			if (cascade == 1)
				return (boost * subRays) | RenderData::c_GISubRaysHalved; // At twice as many an axis: twice the rays
			return subRays > 1 ? subRays | RenderData::c_GISubRaysHalved : subRays;
		}

	}

}
