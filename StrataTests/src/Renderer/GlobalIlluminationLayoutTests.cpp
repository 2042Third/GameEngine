#include <doctest/doctest.h>

#include "Strata/Renderer/GlobalIlluminationLayout.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/SceneRenderData.h"
#include "Strata/Renderer/SceneRenderer.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

using namespace Strata;

namespace
{

	// Include/Scene.slang's OctahedralEncode.
	glm::vec2 OctahedralEncode(glm::vec3 direction)
	{
		direction /= std::abs(direction.x) + std::abs(direction.y) + std::abs(direction.z);
		if (direction.z >= 0.0f)
			return glm::vec2(direction);
		return (1.0f - glm::abs(glm::vec2(direction.y, direction.x))) * glm::vec2(direction.x >= 0.0f ? 1.0f : -1.0f, direction.y >= 0.0f ? 1.0f : -1.0f);
	}

	GlobalIlluminationLayout GetLayout(GlobalIlluminationLevel level)
	{
		const std::optional<GlobalIlluminationLayout> layout = GlobalIllumination::ComputeLayout(level);
		REQUIRE(layout.has_value());
		return *layout;
	}

	struct ExpectedCascade
	{
		float Spacing;
		glm::uvec3 Grid;
		uint32_t Directions;
		float Start;
		float End;
		float LeadIn;
		float Overlap;
		uint32_t MinimumLevel;
		uint32_t SubRays;
	};

	void CheckCascades(const GlobalIlluminationLayout& layout, const std::vector<ExpectedCascade>& expected)
	{
		REQUIRE(layout.Cascades.size() == expected.size());
		for (size_t k = 0; k < expected.size(); k++)
		{
			CAPTURE(k);
			const ProbeCascadeLayout& cascade = layout.Cascades[k];
			CHECK(cascade.Spacing == expected[k].Spacing);
			CHECK(cascade.Grid == expected[k].Grid);
			CHECK(cascade.DirectionsPerAxis * cascade.DirectionsPerAxis == expected[k].Directions);
			CHECK(cascade.IntervalStart == expected[k].Start);
			CHECK(cascade.IntervalEnd == expected[k].End);
			CHECK(cascade.LeadIn == expected[k].LeadIn);
			CHECK(cascade.Overlap == expected[k].Overlap);
			CHECK(cascade.MinimumLevel == expected[k].MinimumLevel);
			CHECK(cascade.SubRays == expected[k].SubRays);
			// Every cascade covers the same field.
			CHECK(glm::vec3(cascade.Grid) * cascade.Spacing == layout.FieldExtent);
			// Each interval starts where the one before ends, and the next cascade has four times the directions (cascade 0 as many
			// as cascade 1): Include/GIMerge.slang's MergeParents averages the next tile's texels a direction holds.
			if (k + 1 < expected.size())
			{
				CHECK(layout.Cascades[k + 1].IntervalStart == cascade.IntervalEnd);
				CHECK(layout.Cascades[k + 1].DirectionsPerAxis == (k == 0 ? cascade.DirectionsPerAxis : 2 * cascade.DirectionsPerAxis));
			}
		}
	}

	uint64_t CountOverlap(const VoxelBox& a, const VoxelBox& b)
	{
		return a.Intersection(b).GetVoxelCount();
	}

}

TEST_SUITE("Renderer.GlobalIlluminationLayout")
{
	TEST_CASE("The High and Low layouts")
	{
		CHECK_FALSE(GlobalIllumination::ComputeLayout(GlobalIlluminationLevel::Off).has_value());
		constexpr float c_Infinity = std::numeric_limits<float>::infinity();

		const GlobalIlluminationLayout high = GetLayout(GlobalIlluminationLevel::High);
		REQUIRE(high.Levels.size() == 4);
		const float highSizes[] = { 0.1f, 0.2f, 0.4f, 0.8f };
		for (size_t index = 0; index < high.Levels.size(); index++)
		{
			CAPTURE(index);
			CHECK(high.Levels[index].VoxelSize == highSizes[index]);
			CHECK(high.Levels[index].Dimensions == glm::uvec3(128, 64, 128));
			// Extents 12.8 x 6.4 x 12.8 m, doubling with each level.
			const glm::vec3 extent = glm::vec3(high.Levels[index].Dimensions) * high.Levels[index].VoxelSize;
			CHECK(extent.x == doctest::Approx(12.8f * static_cast<float>(1u << index)));
			CHECK(extent.y == doctest::Approx(6.4f * static_cast<float>(1u << index)));
			CHECK(extent.z == doctest::Approx(12.8f * static_cast<float>(1u << index)));
		}
		CheckCascades(high, {
			{ 0.5f, { 48, 40, 48 }, 64, 0.0f, 0.5f, 0.0f, 0.5f, 0, 1 },
			{ 1.0f, { 24, 20, 24 }, 64, 0.5f, 2.0f, 0.5f, 1.0f, 0, 2 },
			{ 2.0f, { 12, 10, 12 }, 256, 2.0f, 8.0f, 2.0f, 2.0f, 1, 2 },
			{ 4.0f, { 6, 5, 6 }, 1024, 8.0f, c_Infinity, 8.0f, 0.0f, 1, 1 },
		});
		CHECK(high.FieldExtent == glm::vec3(24.0f, 20.0f, 24.0f));
		CHECK(high.FieldSnap == 4.0f);
		CHECK(high.FieldFullExtent == glm::vec2(7.5f, 5.5f));
		CHECK(high.FieldFade == 2.0f);
		CHECK(high.BatchVoxels == 262144);
		CHECK(high.GetRaysPerFrame() == 10506240);
		CHECK(high.NearProbes.Cascades.empty());

		const GlobalIlluminationLayout low = GetLayout(GlobalIlluminationLevel::Low);
		REQUIRE(low.Levels.size() == 3);
		const float lowSizes[] = { 0.2f, 0.4f, 0.8f };
		for (size_t index = 0; index < low.Levels.size(); index++)
		{
			CAPTURE(index);
			CHECK(low.Levels[index].VoxelSize == lowSizes[index]);
			CHECK(low.Levels[index].Dimensions == glm::uvec3(64, 32, 64));
			const glm::vec3 extent = glm::vec3(low.Levels[index].Dimensions) * low.Levels[index].VoxelSize;
			CHECK(extent.x == doctest::Approx(12.8f * static_cast<float>(1u << index)));
			CHECK(extent.y == doctest::Approx(6.4f * static_cast<float>(1u << index)));
		}
		CheckCascades(low, {
			{ 1.0f, { 24, 20, 24 }, 64, 0.0f, 1.0f, 0.0f, 1.0f, 0, 1 },
			{ 2.0f, { 12, 10, 12 }, 64, 1.0f, 4.0f, 1.0f, 2.0f, 0, 2 },
			{ 4.0f, { 6, 5, 6 }, 256, 4.0f, c_Infinity, 4.0f, 0.0f, 1, 1 },
		});
		CHECK(low.FieldExtent == glm::vec3(24.0f, 20.0f, 24.0f));
		CHECK(low.FieldSnap == 4.0f);
		CHECK(low.FieldFullExtent == glm::vec2(7.0f, 2.8f));
		CHECK(low.FieldFade == 2.0f);
		// Low's scratch is one level: a 64^3 batch would not fit its 64 x 32 x 64 levels' worth.
		CHECK(low.BatchVoxels == 131072);
		CHECK(low.GetRaysPerFrame() == 1152000);
		CHECK(low.NearProbes.Cascades.empty());
	}

	TEST_CASE("Memory adds up")
	{
		// Without the sub-voxel cells first (GlobalIlluminationSettings::SubVoxelCells off), then as every level keeps them.
		const auto withoutCells = [](GlobalIlluminationLevel level)
		{
			GlobalIlluminationLayout layout = GetLayout(level);
			layout.Cells = false;
			return layout;
		};
		const GlobalIlluminationMemory high = withoutCells(GlobalIlluminationLevel::High).GetMemory();
		CHECK(high.VoxelLevels == 83886080);
		CHECK(high.Scratch == 14680064); // 262,144 voxels a batch, 14 words each
		CHECK(high.Atlases == 10321920); // Cascades 1-3: cascade 0's rays go straight into the field
		CHECK(high.Weights == 840960);
		CHECK(high.Validity == 421200);
		CHECK(high.Field == 4792320); // Six RGBA16F faces and an R32F bound each
		CHECK(high.FieldDepth == 36864000); // 92,160 probes, a 10 x 10 tile of two halves each
		CHECK(high.FieldIrradiance == 6635520); // Nine RGBA16F harmonics each
		CHECK(high.FieldHistory == 31709184);   // 13 RGBA16F texels (state, the frame's faces) and 15 RGBA32F (the means) each, and 192 regions
		CHECK(high.Tiles == 262144);
		CHECK(high.WorkItems == 1572864);
		CHECK(high.Regions == 196640);
		CHECK(high.Movers == 3200000); // 512 bricks: 512 voxels of 12 bytes and two records of 48 each, and 64 boxes of 80
		CHECK(high.NearProbes == 0);
		CHECK(high.GetTotal() == 195382896);
		CHECK(withoutCells(GlobalIlluminationLevel::High).GetMemoryBytes() == 195382896);
		// Ultra: High's and the near probes: the finest near cascade's 75,712 probes of 828 bytes (cascade 0's validity, weights,
		// faces, depth tile, harmonics, history state and means, but the frame's faces) and the texel bound in those's place;
		// 9,464 probes of 64 rays and 1,183 of 256, with their validity and weights.
		const GlobalIlluminationMemory ultra = withoutCells(GlobalIlluminationLevel::Ultra).GetMemory();
		CHECK(ultra.NearProbes == 70085660);
		CHECK(ultra.GetTotal() == 195382896 + 70085660);

		const GlobalIlluminationMemory low = withoutCells(GlobalIlluminationLevel::Low).GetMemory();
		CHECK(low.VoxelLevels == 7864320);
		CHECK(low.Scratch == 7340032);
		CHECK(low.Atlases == 1105920);
		CHECK(low.Weights == 103680);
		CHECK(low.Validity == 52560);
		CHECK(low.Field == 599040);
		CHECK(low.FieldDepth == 4608000);
		CHECK(low.FieldIrradiance == 829440);
		CHECK(low.FieldHistory == 3416072); // No frame faces (Low does not bounce): 7 texels and 15, a texel to bind, 192 regions
		CHECK(low.Tiles == 262144);
		CHECK(low.WorkItems == 1572864);
		CHECK(low.Regions == 196640);
		CHECK(low.Movers == 1602560); // 256 bricks
		CHECK(low.NearProbes == 0);
		CHECK(low.GetTotal() == 29553272);

		// With the sub-voxel cells, as every quality level keeps them: 8 bytes a voxel of every level, the scratch's 13 words more a
		// voxel (27 in all) and 8 bytes more a voxel of the movers' backup (20 in all).
		const GlobalIlluminationLayout highCells = GetLayout(GlobalIlluminationLevel::High);
		CHECK(highCells.Cells);
		CHECK(GetLayout(GlobalIlluminationLevel::Low).Cells);
		CHECK(GetLayout(GlobalIlluminationLevel::Ultra).Cells);
		const GlobalIlluminationMemory withCells = highCells.GetMemory();
		CHECK(withCells.VoxelLevels == 117440512);
		CHECK(withCells.Scratch == 28311552);
		CHECK(withCells.Movers == 5297152);
		CHECK(withCells.GetTotal() == 244665968);
		const GlobalIlluminationLayout lowCells = GetLayout(GlobalIlluminationLevel::Low);
		CHECK(lowCells.GetMemory().VoxelLevels == 11010048);
		CHECK(lowCells.GetMemory().Scratch == 14155776);
		CHECK(lowCells.GetMemory().Movers == 2651136);
		CHECK(lowCells.GetMemoryBytes() == 40563320);
	}

	TEST_CASE("The traced levels keep the marched ones' layouts and hold the finest probes' rays")
	{
		const std::pair<GlobalIlluminationLevel, GlobalIlluminationLevel> levels[] = { { GlobalIlluminationLevel::LowTraced, GlobalIlluminationLevel::Low },
			{ GlobalIlluminationLevel::HighTraced, GlobalIlluminationLevel::High }, { GlobalIlluminationLevel::UltraTraced, GlobalIlluminationLevel::Ultra } };
		for (const auto& [rays, march] : levels)
		{
			CAPTURE(RendererQuality::GlobalIlluminationLevelToString(rays));
			GlobalIlluminationLayout traced = GetLayout(rays);
			const GlobalIlluminationLayout marched = GetLayout(march);
			CHECK(traced.Rays);
			CHECK_FALSE(marched.Rays);
			CHECK(traced.Levels.size() == marched.Levels.size());
			CHECK(traced.Cascades.size() == marched.Cascades.size());
			CHECK(traced.Cascades.front().Grid == marched.Cascades.front().Grid);
			CHECK(traced.NearProbes.Cascades.size() == marched.NearProbes.Cascades.size());
			CHECK(traced.Bounces); // LowTraced's too: exact rays leave black what the sun does not reach
			CHECK(traced.GetMemoryBytes() > marched.GetMemoryBytes());
			// The march that stands in for the rays keeps its own intervals; the rays' are longer and join end to start.
			for (size_t k = 0; k < traced.Cascades.size(); k++)
			{
				CAPTURE(k);
				const ProbeCascadeLayout& cascade = traced.Cascades[k];
				CHECK(cascade.IntervalStart == marched.Cascades[k].IntervalStart);
				CHECK(cascade.IntervalEnd == marched.Cascades[k].IntervalEnd);
				CHECK(cascade.RayStart == (k == 0 ? 0.0f : traced.Cascades[k - 1].RayEnd));
				if (k + 1 == traced.Cascades.size())
					CHECK(cascade.RayEnd == std::numeric_limits<float>::infinity());
				else
					CHECK(cascade.RayEnd == doctest::Approx((k == 0 ? 1.2f : 5.0f) * cascade.IntervalEnd));
			}
			// The near cascades' rays end where the field's do, the last where the top cascade's start.
			for (size_t k = 0; k < traced.NearProbes.Cascades.size(); k++)
			{
				CAPTURE(k);
				CHECK(traced.NearProbes.Cascades[k].RayStart == traced.Cascades[k].RayStart);
				CHECK(traced.NearProbes.Cascades[k].RayEnd == traced.Cascades[k].RayEnd);
			}
			// Without its rays' textures it holds what the marched layout holds.
			traced.Rays = false;
			traced.Bounces = marched.Bounces;
			CHECK(traced.GetMemoryBytes() == marched.GetMemoryBytes());
		}
		// High: cascade 0's 92,160 probes of 64 rays, 8 bytes each, and their validity of the frame before; Ultra: the 75,712 of the
		// finest near cascade too; Low: 11,520 probes, their validity too, and the frame's faces, which Low's march keeps none of
		// (48 bytes a probe instead of a texel). And where the rays of cascade 0 and of the finest near cascade start, 4 bytes a probe.
		CHECK(GetLayout(GlobalIlluminationLevel::HighTraced).GetMemoryBytes() == 244665968 + 47185920 + 2 * 368640);
		CHECK(GetLayout(GlobalIlluminationLevel::UltraTraced).GetMemoryBytes() == 314751628 + 47185920 + 2 * 368640 + 38764544 + 302848);
		CHECK(GetLayout(GlobalIlluminationLevel::LowTraced).GetMemoryBytes() == 40563320 + 5898240 + 2 * 46080 + 552960 - 8);
	}

	TEST_CASE("Directions and solid angles")
	{
		for (uint32_t a : { 4u, 8u, 16u, 32u })
		{
			CAPTURE(a);
			std::vector<glm::vec3> directions;
			double totalSolidAngle = 0.0;
			glm::dvec3 sum(0.0);
			for (uint32_t v = 0; v < a; v++)
			{
				for (uint32_t u = 0; u < a; u++)
				{
					const glm::vec3 direction = GlobalIllumination::GetDirection(u, v, a);
					CHECK(glm::length(direction) == doctest::Approx(1.0f).epsilon(1e-6));
					const float solidAngle = GlobalIllumination::GetSolidAngle(u, v, a);
					CHECK(solidAngle > 0.0f);
					totalSolidAngle += solidAngle;
					sum += glm::dvec3(direction) * static_cast<double>(solidAngle);
					directions.push_back(direction);
				}
			}
			CHECK(std::abs(totalSolidAngle - 4.0 * glm::pi<double>()) < 1e-5);
			// Symmetric: the directions' mirror images through each axis plane are directions of the tile too, so the
			// weighted directions add up to nothing.
			CHECK(glm::length(sum) < 1e-5);
			for (const glm::vec3& direction : directions)
			{
				for (int axis = 0; axis < 3; axis++)
				{
					glm::vec3 mirrored = direction;
					mirrored[axis] = -mirrored[axis];
					const bool found = std::any_of(directions.begin(), directions.end(), [&](const glm::vec3& other) { return glm::length(other - mirrored) < 1e-5f; });
					CHECK(found);
				}
			}
			// The four children of a texel (in the next cascade's tile of 2a) lie within it.
			for (uint32_t v = 0; v < a; v++)
			{
				for (uint32_t u = 0; u < a; u++)
				{
					const glm::vec2 low = glm::vec2(static_cast<float>(u), static_cast<float>(v)) / static_cast<float>(a) * 2.0f - 1.0f;
					const glm::vec2 high = glm::vec2(static_cast<float>(u + 1), static_cast<float>(v + 1)) / static_cast<float>(a) * 2.0f - 1.0f;
					for (uint32_t child = 0; child < 4; child++)
					{
						const glm::vec2 encoded = OctahedralEncode(GlobalIllumination::GetDirection(2 * u + child % 2, 2 * v + child / 2, 2 * a));
						CHECK(encoded.x >= low.x - 1e-5f);
						CHECK(encoded.y >= low.y - 1e-5f);
						CHECK(encoded.x <= high.x + 1e-5f);
						CHECK(encoded.y <= high.y + 1e-5f);
					}
				}
			}
		}
	}

	TEST_CASE("The field's faces read a uniform radiance exactly")
	{
		// The reduce (GI/FieldReduce.comp) weighs each direction by its solid angle (the octahedron's Jacobian times
		// GetSolidAngleNormalization, which the GPU receives) and the face's cosine, and divides by GetFaceCosineSum (correction 7a):
		// a uniform radiance gives every face exactly that radiance, with cascade 0's 64 directions as with others.
		for (uint32_t a : { 4u, 8u, 16u })
		{
			CAPTURE(a);
			const float normalization = GlobalIllumination::GetSolidAngleNormalization(a);
			CHECK(normalization > 0.0f);
			for (uint32_t v = 0; v < a; v++)
			{
				for (uint32_t u = 0; u < a; u++)
				{
					// The octahedron's point for the texel: |p.x| + |p.y| + |p.z| = 1 along the direction.
					const glm::vec3 direction = GlobalIllumination::GetDirection(u, v, a);
					const glm::vec3 point = direction / (std::abs(direction.x) + std::abs(direction.y) + std::abs(direction.z));
					const float length = glm::length(point);
					CHECK(GlobalIllumination::GetSolidAngle(u, v, a) == doctest::Approx(normalization / (length * length * length)).epsilon(1e-5));
				}
			}
			float sums[6] = {};
			for (uint32_t face = 0; face < 6; face++)
			{
				CAPTURE(face);
				sums[face] = GlobalIllumination::GetFaceCosineSum(face, a);
				// Near pi (a cosine-weighted hemisphere), within the octahedral tile's unevenness.
				CHECK(sums[face] > 0.9f * glm::pi<float>());
				CHECK(sums[face] < 1.2f * glm::pi<float>());
				const glm::vec3 axis = GlobalIllumination::GetFaceAxis(face);
				const float weight = 1.0f / sums[face]; // As GlobalIlluminationConstants::FaceWeights carries it
				double reduced = 0.0;
				for (uint32_t v = 0; v < a; v++)
				{
					for (uint32_t u = 0; u < a; u++)
						reduced += static_cast<double>(std::max(glm::dot(GlobalIllumination::GetDirection(u, v, a), axis), 0.0f)) * GlobalIllumination::GetSolidAngle(u, v, a) * weight;
				}
				CHECK(reduced == doctest::Approx(1.0).epsilon(1e-5));
			}
			// Opposite faces are mirror images.
			CHECK(sums[0] == doctest::Approx(sums[1]).epsilon(1e-5));
			CHECK(sums[2] == doctest::Approx(sums[3]).epsilon(1e-5));
			CHECK(sums[4] == doctest::Approx(sums[5]).epsilon(1e-5));
		}
	}

	TEST_CASE("The frame's rotation of the field's directions")
	{
		// The field's history turns the cascades' directions every frame (GlobalIllumination::GetFrameRotation) through a cycle of
		// c_GIHistoryTurns rotations (c_GIHistoryRayTurns where rays are traced): the identity at its start (a fresh renderer's first
		// frame is the field without history), proper rotations after it, the same for the same frame and for frames a cycle apart (a
		// still view's means average the cycle over and over and come to rest), and the turns that follow each other within the cycle
		// far apart, their axes spread over the sphere.
		CHECK(RenderData::GetGIHistoryTurns(false) == RenderData::c_GIHistoryTurns);
		CHECK(RenderData::GetGIHistoryTurns(true) == RenderData::c_GIHistoryRayTurns);
		for (const uint32_t turns : { RenderData::c_GIHistoryTurns, RenderData::c_GIHistoryRayTurns })
		{
			CAPTURE(turns);
			CHECK(GlobalIllumination::GetFrameRotation(0, turns) == glm::mat3(1.0f));
			CHECK(GlobalIllumination::GetFrameRotation(turns, turns) == glm::mat3(1.0f));
			const glm::vec3 probe = glm::normalize(glm::vec3(0.3f, 0.5f, 0.8f));
			std::vector<glm::vec3> turned;
			for (uint32_t frame = 0; frame < turns; frame++)
			{
				CAPTURE(frame);
				const glm::mat3 rotation = GlobalIllumination::GetFrameRotation(frame, turns);
				CHECK(rotation == GlobalIllumination::GetFrameRotation(frame, turns));
				CHECK(rotation == GlobalIllumination::GetFrameRotation(frame + turns, turns));
				CHECK(rotation == GlobalIllumination::GetFrameRotation(frame + 37 * turns, turns));
				CHECK(glm::determinant(rotation) == doctest::Approx(1.0f).epsilon(1e-5));
				const glm::mat3 product = glm::transpose(rotation) * rotation;
				for (int column = 0; column < 3; column++)
				{
					for (int row = 0; row < 3; row++)
						CHECK(product[column][row] == doctest::Approx(column == row ? 1.0f : 0.0f).epsilon(1e-5));
				}
				turned.push_back(rotation * probe);
			}
			// Turns that follow each other are more than a radian apart (about three texels of cascade 0's 8 x 8 tile; from the cycle's
			// last turn back to the identity, 0.83), and the cycle's turned directions cover both halves of every axis.
			for (uint32_t frame = 1; frame < turns; frame++)
			{
				CAPTURE(frame);
				const glm::mat3 between = glm::transpose(GlobalIllumination::GetFrameRotation(frame, turns)) * GlobalIllumination::GetFrameRotation(frame - 1, turns);
				const float cosine = (between[0][0] + between[1][1] + between[2][2] - 1.0f) * 0.5f;
				CHECK(cosine < std::cos(1.0f));
			}
			for (int axis = 0; axis < 3; axis++)
			{
				CAPTURE(axis);
				uint32_t positive = 0;
				for (const glm::vec3& direction : turned)
					positive += direction[axis] > 0.0f ? 1 : 0;
				CHECK(positive > turns / 4);
				CHECK(positive < 3 * turns / 4);
			}
		}
		// The faces' cosine sums under a rotation still read a uniform radiance exactly.
		const glm::mat3 rotation = GlobalIllumination::GetFrameRotation(7, RenderData::c_GIHistoryTurns);
		for (uint32_t face = 0; face < 6; face++)
		{
			CAPTURE(face);
			const float sum = GlobalIllumination::GetFaceCosineSum(face, 8, rotation);
			CHECK(sum > 0.9f * glm::pi<float>());
			CHECK(sum < 1.2f * glm::pi<float>());
			const glm::vec3 axis = GlobalIllumination::GetFaceAxis(face);
			double reduced = 0.0;
			for (uint32_t v = 0; v < 8; v++)
			{
				for (uint32_t u = 0; u < 8; u++)
					reduced += static_cast<double>(std::max(glm::dot(rotation * GlobalIllumination::GetDirection(u, v, 8), axis), 0.0f)) * GlobalIllumination::GetSolidAngle(u, v, 8) / sum;
			}
			CHECK(reduced == doctest::Approx(1.0).epsilon(1e-5));
			CHECK(GlobalIllumination::GetFaceCosineSum(face, 8, glm::mat3(1.0f)) == GlobalIllumination::GetFaceCosineSum(face, 8));
		}
	}

	TEST_CASE("The light jumps where it changes at once")
	{
		// GlobalIllumination::LightJumped: the field's history is short in a frame whose light jumped, and long under light that
		// changes slowly. Each input just past its threshold jumps, just short of it does not.
		GlobalIllumination::LightInputs before;
		before.SunDirection = glm::vec4(glm::normalize(glm::vec3(0.3f, -1.0f, 0.2f)), 0.0f);
		before.SunColor = glm::vec4(4.0f, 3.5f, 3.0f, 1.0f);
		before.Ambient = glm::vec4(0.2f, 0.25f, 0.3f, 0.0f);
		before.Environment = glm::vec4(2.0f, 1.0f, 5.0f, 1.0f);
		int cube = 0;
		before.EnvironmentCube = &cube;
		CHECK_FALSE(GlobalIllumination::LightJumped(before, before));
		const auto turnSun = [&](float radians)
		{
			GlobalIllumination::LightInputs after = before;
			const glm::vec3 axis = glm::normalize(glm::cross(glm::vec3(before.SunDirection), glm::vec3(0.0f, 0.0f, 1.0f)));
			after.SunDirection = glm::vec4(glm::rotate(glm::mat4(1.0f), radians, axis) * glm::vec4(glm::vec3(before.SunDirection), 0.0f));
			return GlobalIllumination::LightJumped(before, after);
		};
		CHECK_FALSE(turnSun(0.8f * RenderData::c_GIHistorySunJumpRadians));
		CHECK(turnSun(1.25f * RenderData::c_GIHistorySunJumpRadians));
		GlobalIllumination::LightInputs dark = before;
		dark.SunDirection = glm::vec4(0.0f);
		CHECK(GlobalIllumination::LightJumped(before, dark));
		CHECK(GlobalIllumination::LightJumped(dark, before));
		// The sun's color and the ambient light, by their largest component.
		const float jump = RenderData::c_GIHistoryLightJump;
		const auto scaled = [&](glm::vec4 GlobalIllumination::LightInputs::*field, float factor)
		{
			GlobalIllumination::LightInputs after = before;
			(after.*field).x *= factor;
			return GlobalIllumination::LightJumped(before, after);
		};
		CHECK_FALSE(scaled(&GlobalIllumination::LightInputs::SunColor, 1.0f + 0.8f * jump));
		CHECK(scaled(&GlobalIllumination::LightInputs::SunColor, 1.0f + 1.25f * jump));
		// The ambient light's largest component is blue (0.3): a red step of 1.25% of it jumps, 0.8% does not.
		GlobalIllumination::LightInputs ambient = before;
		ambient.Ambient.r += 0.8f * jump * 0.3f;
		CHECK_FALSE(GlobalIllumination::LightJumped(before, ambient));
		ambient.Ambient.r = before.Ambient.r + 1.25f * jump * 0.3f;
		CHECK(GlobalIllumination::LightJumped(before, ambient));
		// The environment's intensity relative to itself (whatever its rotation and mip count), its rotation as an angle around the
		// circle, any other cube, mip count or presence.
		CHECK_FALSE(scaled(&GlobalIllumination::LightInputs::Environment, 1.0f + 0.8f * jump));
		CHECK(scaled(&GlobalIllumination::LightInputs::Environment, 1.0f + 1.25f * jump));
		const auto rotateSky = [&](float from, float to)
		{
			GlobalIllumination::LightInputs first = before;
			GlobalIllumination::LightInputs second = before;
			first.Environment.y = from;
			second.Environment.y = to;
			return GlobalIllumination::LightJumped(first, second);
		};
		CHECK_FALSE(rotateSky(1.0f, 1.0f + 0.8f * RenderData::c_GIHistorySunJumpRadians));
		CHECK(rotateSky(1.0f, 1.0f + 1.25f * RenderData::c_GIHistorySunJumpRadians));
		CHECK_FALSE(rotateSky(glm::pi<float>() - 0.001f, -glm::pi<float>() + 0.001f));
		CHECK(rotateSky(0.0f, 0.1f));
		GlobalIllumination::LightInputs other = before;
		int otherCube = 0;
		other.EnvironmentCube = &otherCube;
		CHECK(GlobalIllumination::LightJumped(before, other));
		other = before;
		other.Environment.w = 0.0f;
		CHECK(GlobalIllumination::LightJumped(before, other));
		other = before;
		other.Environment.z = 4.0f;
		CHECK(GlobalIllumination::LightJumped(before, other));
		// GetLightChange measures the change in jumps: none for the same light, a slow sun's turn in proportion (a twentieth of a
		// jump, a 0.014 degrees), the largest input's, and infinite where something was replaced.
		CHECK(GlobalIllumination::GetLightChange(before, before) == 0.0f);
		GlobalIllumination::LightInputs slow = before;
		const glm::vec3 axis = glm::normalize(glm::cross(glm::vec3(before.SunDirection), glm::vec3(0.0f, 0.0f, 1.0f)));
		slow.SunDirection = glm::vec4(glm::rotate(glm::mat4(1.0f), 0.05f * RenderData::c_GIHistorySunJumpRadians, axis)
			* glm::vec4(glm::vec3(before.SunDirection), 0.0f));
		CHECK(GlobalIllumination::GetLightChange(before, slow) == doctest::Approx(0.05f).epsilon(0.02));
		slow.SunColor.y *= 1.0f + 0.5f * jump;
		CHECK(GlobalIllumination::GetLightChange(before, slow) == doctest::Approx(0.5f * 3.5f / 4.0f).epsilon(0.01));
		CHECK(std::isinf(GlobalIllumination::GetLightChange(before, dark)));
		CHECK(std::isinf(GlobalIllumination::GetLightChange(before, other)));
	}

	TEST_CASE("The atmosphere's sky moves on with its sun")
	{
		// The atmosphere's cube is computed anew every half degree of the sun's course: the same air a little later, a small share of a
		// jump. Another atmosphere, a sun that stands far from where it stood and a sky of another kind are jumps.
		int cube = 0;
		int nextCube = 0;
		GlobalIllumination::LightInputs before;
		before.SunDirection = glm::vec4(0.0f, -1.0f, 0.0f, 0.0f);
		before.Environment = glm::vec4(1.0f, 0.0f, 5.0f, 1.0f);
		before.EnvironmentCube = &cube;
		before.Atmosphere = 1;
		before.AtmosphereSun = glm::vec3(0.0f, 1.0f, 0.0f);
		const auto getChange = [&](float radians, uint32_t atmosphere)
		{
			GlobalIllumination::LightInputs after = before;
			after.EnvironmentCube = &nextCube;
			after.Atmosphere = atmosphere;
			after.AtmosphereSun = glm::vec3(std::sin(radians), std::cos(radians), 0.0f);
			return GlobalIllumination::GetLightChange(before, after);
		};
		const float refresh = glm::radians(SceneRenderer::c_AtmosphereRefreshAngle);
		CHECK(getChange(refresh, 1) == doctest::Approx(refresh / RenderData::c_GIHistorySkyJumpRadians).epsilon(0.01));
		CHECK(GlobalIllumination::GetRayBoost(static_cast<float>(RenderData::c_GIHistoryJumpFrames) / getChange(refresh, 1)) == 1);
		CHECK(getChange(0.8f * RenderData::c_GIHistorySkyJumpRadians, 1) < 1.0f);
		CHECK(getChange(1.25f * RenderData::c_GIHistorySkyJumpRadians, 1) > 1.0f);
		CHECK(std::isinf(getChange(refresh, 2)));
		CHECK(std::isinf(getChange(refresh, 0)));
		before.Atmosphere = 0;
		CHECK(std::isinf(getChange(refresh, 1)));
		CHECK(std::isinf(getChange(refresh, 0)));
	}

	TEST_CASE("The field's toroidal texels follow its world probes")
	{
		// The field's textures hold a probe at its world index modulo the grid (GetFieldTexel), so a scroll keeps every probe both
		// grids share at its texels: a step of the field's snap moves the texel of the minimum by the snap's probes, wrapped.
		const GlobalIlluminationLayout& layout = GetLayout(GlobalIlluminationLevel::High);
		const glm::uvec3 grid = layout.Cascades.front().Grid;
		const double spacing = layout.Cascades.front().Spacing;
		const glm::dvec3 minimum = GlobalIllumination::GetFieldMinimum(layout, glm::dvec3(3.0, 1.0, -7.0));
		const glm::i64vec3 index = GlobalIllumination::GetFieldProbeIndex(layout, minimum);
		CHECK(glm::all(glm::equal(glm::dvec3(index) * spacing, minimum)));
		const glm::uvec3 texel = GlobalIllumination::GetFieldTexel(layout, index);
		CHECK(glm::all(glm::lessThan(texel, grid)));
		const glm::dvec3 moved = GlobalIllumination::GetFieldMinimum(layout, glm::dvec3(3.0 + layout.FieldSnap, 1.0, -7.0 - layout.FieldSnap));
		const glm::i64vec3 movedIndex = GlobalIllumination::GetFieldProbeIndex(layout, moved);
		const int64_t snapProbes = static_cast<int64_t>(std::llround(layout.FieldSnap / spacing));
		CHECK(movedIndex == index + glm::i64vec3(snapProbes, 0, -snapProbes));
		const glm::uvec3 movedTexel = GlobalIllumination::GetFieldTexel(layout, movedIndex);
		CHECK(movedTexel.x == (texel.x + snapProbes) % grid.x);
		CHECK(movedTexel.y == texel.y);
		CHECK(movedTexel.z == (texel.z + grid.z - snapProbes) % grid.z);
		// Far from the origin and below zero the texel stays inside the grid.
		CHECK(glm::all(glm::lessThan(GlobalIllumination::GetFieldTexel(layout, glm::i64vec3(-40001, 7, 39999)), grid)));
	}

	TEST_CASE("Ultra's near probes")
	{
		// High's layout, and the field's cascades but the top at half their spacings, grids and intervals, nested in the field, the
		// last marching on to the top cascade's start, each tracing the directions of the field's cascade of its index (near
		// cascade 1 with the field's 2 x 2 sub-rays, the others one ray a texel); their texels toroidal as the field's.
		const GlobalIlluminationLayout high = GetLayout(GlobalIlluminationLevel::High);
		const GlobalIlluminationLayout layout = GetLayout(GlobalIlluminationLevel::Ultra);
		REQUIRE(layout.Cascades.size() == high.Cascades.size());
		REQUIRE(layout.Levels.size() == high.Levels.size());
		for (size_t k = 0; k < high.Cascades.size(); k++)
		{
			CHECK(layout.Cascades[k].Spacing == high.Cascades[k].Spacing);
			CHECK(layout.Cascades[k].Grid == high.Cascades[k].Grid);
			CHECK(layout.Cascades[k].DirectionsPerAxis == high.Cascades[k].DirectionsPerAxis);
			CHECK(layout.Cascades[k].IntervalStart == high.Cascades[k].IntervalStart);
			CHECK(layout.Cascades[k].IntervalEnd == high.Cascades[k].IntervalEnd);
			CHECK(layout.Cascades[k].SubRays == high.Cascades[k].SubRays);
			CHECK(layout.Cascades[k].MinimumLevel == high.Cascades[k].MinimumLevel);
		}
		CHECK(layout.FieldExtent == high.FieldExtent);
		CHECK(layout.Bounces == high.Bounces);
		CHECK(layout.OrphanWeight == high.OrphanWeight);
		// The field's cascades' 10,506,240 and the near cascades': 75,712 probes of 64 rays, 9,464 of 64 directions of 2 x 2 rays
		// and 1,183 of 256 rays.
		CHECK(layout.GetRaysPerFrame() == 18077440);

		const std::vector<ExpectedCascade> expected = {
			{ 0.25f, { 52, 28, 52 }, 64, 0.0f, 0.25f, 0.0f, 0.25f, 0, 1 },
			{ 0.5f, { 26, 14, 26 }, 64, 0.25f, 1.0f, 0.25f, 0.5f, 0, 2 },
			{ 1.0f, { 13, 7, 13 }, 256, 1.0f, 8.0f, 1.0f, 1.0f, 1, 1 },
		};
		const NearProbeLayout& nearLayout = layout.NearProbes;
		CHECK(nearLayout.Snap == 1.0f);
		CHECK(nearLayout.FullExtent == glm::vec2(4.8f, 1.6f));
		CHECK(nearLayout.Fade == 0.8f);
		// Centered on voxel level 0's window, which hangs its drop below the camera.
		CHECK(nearLayout.Center == -layout.Levels.front().Drop);
		CHECK(layout.Levels.front().Drop == RenderData::c_GIFinestLevelDrop);
		REQUIRE(nearLayout.Cascades.size() == expected.size());
		REQUIRE(nearLayout.Cascades.size() + 1 == layout.Cascades.size());
		const glm::vec3 nearExtent = glm::vec3(nearLayout.Cascades.front().Grid) * nearLayout.Cascades.front().Spacing;
		for (size_t k = 0; k < expected.size(); k++)
		{
			CAPTURE(k);
			const ProbeCascadeLayout& cascade = nearLayout.Cascades[k];
			const ExpectedCascade& want = expected[k];
			CHECK(cascade.Spacing == want.Spacing);
			CHECK(cascade.Grid == want.Grid);
			CHECK(cascade.DirectionsPerAxis * cascade.DirectionsPerAxis == want.Directions);
			CHECK(cascade.IntervalStart == want.Start);
			CHECK(cascade.IntervalEnd == want.End);
			CHECK(cascade.LeadIn == want.LeadIn);
			CHECK(cascade.Overlap == want.Overlap);
			CHECK(cascade.MinimumLevel == want.MinimumLevel);
			CHECK(cascade.SubRays == want.SubRays);
			// Every near cascade covers the same grid; each continues where the next starts (the last, the top cascade).
			CHECK(glm::vec3(cascade.Grid) * cascade.Spacing == nearExtent);
			const ProbeCascadeLayout& parent = k + 1 < nearLayout.Cascades.size() ? nearLayout.Cascades[k + 1] : layout.Cascades.back();
			CHECK(parent.IntervalStart == cascade.IntervalEnd);
			CHECK(parent.DirectionsPerAxis == (k == 0 ? cascade.DirectionsPerAxis : 2 * cascade.DirectionsPerAxis));
		}
		CHECK(nearLayout.Snap == nearLayout.Cascades.back().Spacing);
		const double spacing = static_cast<double>(nearLayout.Cascades.front().Spacing);
		const double snap = static_cast<double>(nearLayout.Snap);
		const glm::dvec3 extent(nearExtent);
		// Their reach (full weight and fade) keeps the eight probes around a lookup point moved the gather's normal bias off a surface
		// inside the finest grid with their center half a step off its center, inside the field's full weight, and inside voxel
		// level 0's full weight around the same center (its window's half extent less a scroll step, the guard and the blend), so
		// the near probes never see level 1's coarser voxels.
		const double bias = static_cast<double>(RenderData::c_GINearGatherNormalBiasVoxels * layout.Levels.front().VoxelSize);
		const glm::dvec2 room(extent.x * 0.5 - 0.5 * spacing - 0.5 * snap - bias, extent.y * 0.5 - 0.5 * spacing - 0.5 * snap - bias);
		CHECK(static_cast<double>(nearLayout.FullExtent.x + nearLayout.Fade) <= room.x + 1e-6);
		CHECK(static_cast<double>(nearLayout.FullExtent.y + nearLayout.Fade) <= room.y + 1e-6);
		CHECK(nearLayout.FullExtent.x + nearLayout.Fade <= layout.FieldFullExtent.x);
		CHECK(nearLayout.FullExtent.y + nearLayout.Fade <= layout.FieldFullExtent.y);
		const VoxelLevelLayout& level0 = layout.Levels.front();
		const float levelMargin = static_cast<float>(RenderData::c_GIScrollVoxels + RenderData::c_GILevelGuardVoxels + RenderData::c_GILevelBlendVoxels)
			* level0.VoxelSize;
		CHECK(nearLayout.FullExtent.x + nearLayout.Fade <= static_cast<float>(level0.Dimensions.x) * 0.5f * level0.VoxelSize - levelMargin + 1e-5f);
		CHECK(nearLayout.FullExtent.y + nearLayout.Fade <= static_cast<float>(level0.Dimensions.y) * 0.5f * level0.VoxelSize - levelMargin + 1e-5f);
		// Up and down from the camera as well: the field's reach holds theirs.
		CHECK(nearLayout.FullExtent.y + nearLayout.Fade - nearLayout.Center <= layout.FieldFullExtent.y);
		for (const glm::dvec3 camera : { glm::dvec3(0.3, -0.7, 1.1), glm::dvec3(-1234.26, 17.5, 9876.74), glm::dvec3(0.0) })
		{
			CAPTURE(camera);
			const glm::dvec3 minimum = GlobalIllumination::GetNearMinimum(layout, camera);
			const glm::dvec3 center = minimum + extent * 0.5;
			const glm::dvec3 reachCenter = camera + glm::dvec3(0.0, static_cast<double>(nearLayout.Center), 0.0);
			CHECK(glm::all(glm::lessThanEqual(glm::abs(reachCenter - center), glm::dvec3(0.5 * snap + 1e-9))));
			// On the last near cascade's steps, so every near probe keeps its world place.
			CHECK(glm::all(glm::lessThan(glm::abs(minimum / snap - glm::round(minimum / snap)), glm::dvec3(1e-9))));
			const glm::i64vec3 index = GlobalIllumination::GetNearProbeIndex(layout, minimum);
			CHECK(glm::all(glm::equal(glm::dvec3(index) * spacing, minimum)));
			const glm::uvec3 grid = nearLayout.Cascades.front().Grid;
			const glm::uvec3 texel = GlobalIllumination::GetNearTexel(layout, index);
			CHECK(glm::all(glm::lessThan(texel, grid)));
			// A step of the snap moves the texel by the snap's probes, wrapped.
			const glm::dvec3 moved = GlobalIllumination::GetNearMinimum(layout, camera + glm::dvec3(snap, 0.0, -snap));
			const glm::i64vec3 movedIndex = GlobalIllumination::GetNearProbeIndex(layout, moved);
			const int64_t snapProbes = static_cast<int64_t>(std::llround(snap / spacing));
			CHECK(movedIndex == index + glm::i64vec3(snapProbes, 0, -snapProbes));
			const glm::uvec3 movedTexel = GlobalIllumination::GetNearTexel(layout, movedIndex);
			CHECK(movedTexel.x == (texel.x + snapProbes) % grid.x);
			CHECK(movedTexel.z == (texel.z + grid.z - snapProbes) % grid.z);
		}
	}

	TEST_CASE("The field stays centred on the camera")
	{
		// Correction 1: the field's minimum corner is the nearest step of FieldSnap to the camera less half the extent, so the
		// camera stays within half a step of the field's center on every axis (floor() let it drift a whole step off, and the
		// field's fade then had no probes on one side).
		for (const GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			const GlobalIlluminationLayout layout = GetLayout(level);
			const double snap = static_cast<double>(layout.FieldSnap);
			REQUIRE(snap > 0.0);
			for (int axis = 0; axis < 3; axis++)
			{
				CAPTURE(axis);
				// Across two steps on each side of the origin, and far out, in steps of a twentieth.
				for (const double base : { 0.0, -1234.0, 9876.0 })
				{
					for (int step = -40; step <= 40; step++)
					{
						glm::dvec3 camera(0.3, -0.7, 1.1);
						camera[axis] = base + snap * static_cast<double>(step) / 20.0;
						CAPTURE(camera[axis]);
						const glm::dvec3 minimum = GlobalIllumination::GetFieldMinimum(layout, camera);
						const glm::dvec3 center = minimum + glm::dvec3(layout.FieldExtent) * 0.5;
						CHECK(std::abs(camera[axis] - center[axis]) <= 0.5 * snap + 1e-9);
						// On the snap's grid.
						CHECK(std::abs(minimum[axis] / snap - std::round(minimum[axis] / snap)) < 1e-9);
					}
				}
			}
		}
	}

	TEST_CASE("Windows snap and follow")
	{
		for (GlobalIlluminationLevel quality : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			const GlobalIlluminationLayout layout = GetLayout(quality);
			for (const glm::dvec3& camera : { glm::dvec3(0.0), glm::dvec3(1000.37, 2.1, -999.93), glm::dvec3(20000.0, 1.7, 20000.0),
					 glm::dvec3(-20000.0, -3.3, -1234.567), glm::dvec3(-0.05, -0.05, -0.05) })
			{
				CAPTURE(camera.x);
				CAPTURE(camera.z);
				for (const VoxelLevelLayout& level : layout.Levels)
				{
					CAPTURE(level.VoxelSize);
					const glm::i64vec3 minimum = GlobalIllumination::GetWindowMinimum(level, camera);
					// The window's center: the camera, the finest level's c_GIFinestLevelDrop below it.
					const glm::dvec3 center = camera - glm::dvec3(0.0, static_cast<double>(level.Drop), 0.0);
					for (int axis = 0; axis < 3; axis++)
					{
						CHECK(minimum[axis] % static_cast<int64_t>(RenderData::c_GIScrollVoxels) == 0);
						// The center lies between half the dimensions and half plus a step from the minimum face.
						const double fromMinimum = center[axis] / static_cast<double>(level.VoxelSize) - static_cast<double>(minimum[axis]);
						const double half = static_cast<double>(level.Dimensions[axis] / 2);
						CHECK(fromMinimum >= half);
						CHECK(fromMinimum <= half + RenderData::c_GIScrollVoxels);
					}
				}
			}
		}
	}

	TEST_CASE("The finest level reaches the floor below the camera")
	{
		// At High the finest level's window and weights are centered c_GIFinestLevelDrop below the camera, the coarser levels' on
		// it: a floor 2.75 m below (the owner's Cornell box seen from half its height) reads level 0 at full weight, where level
		// 1's 0.2 m voxels closed the floor under the sphere's overhang, and a ceiling 2.75 m above reads level 1. Low's finest
		// level (full weight 1.6 m up and down) stays centered, so a ceiling 1.5 m above the eye keeps it.
		for (GlobalIlluminationLevel quality : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			const GlobalIlluminationLayout layout = GetLayout(quality);
			CHECK(layout.Levels.front().Drop == (quality == GlobalIlluminationLevel::High ? RenderData::c_GIFinestLevelDrop : 0.0f));
			for (size_t level = 1; level < layout.Levels.size(); level++)
				CHECK(layout.Levels[level].Drop == 0.0f);
		}
		const GlobalIlluminationLayout low = GetLayout(GlobalIlluminationLevel::Low);
		CHECK(GlobalIllumination::GetLevelWeight(low.Levels[0], glm::vec3(0.0f, 1.5f, 0.0f)) == 1.0f);
		CHECK(GlobalIllumination::GetLevelWeight(low.Levels[0], glm::vec3(0.0f, -1.5f, 0.0f)) == 1.0f);
		const GlobalIlluminationLayout high = GetLayout(GlobalIlluminationLevel::High);
		CHECK(GlobalIllumination::GetLevelWeight(high.Levels[0], glm::vec3(0.0f, -2.75f, 0.0f)) == 1.0f);
		CHECK(GlobalIllumination::GetLevelWeight(high.Levels[0], glm::vec3(0.0f, 2.75f, 0.0f)) == 0.0f);
		CHECK(GlobalIllumination::GetLevelWeight(high.Levels[1], glm::vec3(0.0f, 2.75f, 0.0f)) == 1.0f);
	}

	TEST_CASE("The field reaches only where level 2 holds while a scroll is voxelized")
	{
		// The gather reads voxel levels 0-2, and a point none of them holds takes today's light at once (Include/GIField.slang):
		// a seam that jumps. A scroll leaves a level's valid box a slab short on the side the camera moves toward (what the old
		// and the new window share) until the slab is voxelized, and the camera may move on meanwhile, up to its next step; the
		// gather keeps c_GILevelGuardVoxels from the box's faces. The field's reach must stay inside, on every axis, both ways.
		for (const GlobalIlluminationLevel quality : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			const GlobalIlluminationLayout layout = GetLayout(quality);
			REQUIRE(layout.Levels.size() >= 3);
			const VoxelLevelLayout& level = layout.Levels[2];
			const double voxel = static_cast<double>(level.VoxelSize);
			const double guard = static_cast<double>(RenderData::c_GILevelGuardVoxels);
			const glm::dvec3 reach(layout.FieldFullExtent.x + layout.FieldFade, layout.FieldFullExtent.y + layout.FieldFade,
				layout.FieldFullExtent.x + layout.FieldFade);
			const double step = voxel * static_cast<double>(RenderData::c_GIScrollVoxels);
			double tightest = std::numeric_limits<double>::infinity();
			for (int axis = 0; axis < 3; axis++)
			{
				for (const double direction : { 1.0, -1.0 })
				{
					// Starting points across a whole step, each moved on in steps of a hundredth of one until its window moved twice.
					for (int start = 0; start < 20; start++)
					{
						glm::dvec3 camera(0.3, -0.7, 1.1);
						camera[axis] = 1234.5 + step * static_cast<double>(start) / 20.0;
						const VoxelBox first = GlobalIllumination::GetWindow(level, GlobalIllumination::GetWindowMinimum(level, camera));
						VoxelBox moved = first;
						for (int move = 0; move < 300; move++)
						{
							camera[axis] += direction * step / 100.0;
							const VoxelBox window = GlobalIllumination::GetWindow(level, GlobalIllumination::GetWindowMinimum(level, camera));
							if (window == first)
								continue;
							if (moved != first && window != moved)
								break;
							moved = window;
							const VoxelBox valid = first.Intersection(window);
							const double above = (static_cast<double>(valid.Maximum[axis]) - guard) * voxel - camera[axis];
							const double below = camera[axis] - (static_cast<double>(valid.Minimum[axis]) + guard) * voxel;
							const int qualityIndex = static_cast<int>(quality);
							CAPTURE(qualityIndex);
							CAPTURE(axis);
							CAPTURE(direction);
							CAPTURE(camera[axis]);
							CHECK(above >= reach[axis]);
							CHECK(below >= reach[axis]);
							tightest = std::min({ tightest, above - reach[axis], below - reach[axis] });
						}
					}
				}
			}
			// The walk met the box's nearest faces: the reach is not checked against a looser box than the gather's.
			CHECK(tightest < step);
		}
	}

	TEST_CASE("Scrolling queues exactly what entered")
	{
		const glm::uvec3 dimensions(128, 64, 128);
		const glm::i64vec3 size(dimensions);
		const glm::i64vec3 start(-1003, 37, 4096 - 64);
		std::vector<glm::i64vec3> moves;
		for (int64_t distance : { 1, 3, 4, 5, 64, 127, 300 })
		{
			for (int64_t sign : { 1, -1 })
			{
				for (int axis = 0; axis < 3; axis++)
				{
					glm::i64vec3 move(0);
					move[axis] = distance * sign;
					moves.push_back(move);
				}
				moves.push_back(glm::i64vec3(distance * sign, distance, -distance * sign));
			}
		}
		for (const glm::i64vec3& move : moves)
		{
			CAPTURE(move.x);
			CAPTURE(move.y);
			CAPTURE(move.z);
			const glm::i64vec3 end = start + move;
			std::vector<VoxelBox> slabs;
			const bool scrolled = GlobalIllumination::GetScrollSlabs(start, end, dimensions, slabs);
			const bool rebuild = std::abs(move.x) >= size.x || std::abs(move.y) >= size.y || std::abs(move.z) >= size.z;
			CHECK(scrolled == !rebuild);
			if (rebuild)
			{
				CHECK(slabs.empty());
				continue;
			}
			const VoxelBox before { start, start + size };
			const VoxelBox after { end, end + size };
			uint64_t total = 0;
			for (size_t index = 0; index < slabs.size(); index++)
			{
				const VoxelBox& slab = slabs[index];
				CHECK_FALSE(slab.IsEmpty());
				CHECK(after.Contains(slab));
				CHECK(CountOverlap(slab, before) == 0);
				for (size_t other = index + 1; other < slabs.size(); other++)
					CHECK(CountOverlap(slab, slabs[other]) == 0);
				// Contiguous in the textures and at most 64 voxels a side.
				const glm::uvec3 texel = GlobalIllumination::GetTexel(slab.Minimum, dimensions);
				const glm::i64vec3 extent = slab.Maximum - slab.Minimum;
				for (int axis = 0; axis < 3; axis++)
				{
					CHECK(static_cast<int64_t>(texel[axis]) + extent[axis] <= size[axis]);
					CHECK(extent[axis] <= static_cast<int64_t>(RenderData::c_GIMaxRegionVoxels));
				}
				total += slab.GetVoxelCount();
			}
			// Disjoint pieces of the new window outside the old one, as many voxels as that difference: exactly it.
			CHECK(total == after.GetVoxelCount() - CountOverlap(after, before));
		}
	}

	TEST_CASE("Voxels are independent of the camera")
	{
		const GlobalIlluminationLayout layout = GetLayout(GlobalIlluminationLevel::High);
		// A rotated, scaled instance 1.4 km out, and two cameras 37.3 m apart near it, both within one anchor cell of every level.
		const glm::mat4 world = glm::translate(glm::mat4(1.0f), glm::vec3(1361.37f, 2.5f, -517.81f))
			* glm::rotate(glm::mat4(1.0f), 0.7f, glm::normalize(glm::vec3(0.3f, 1.0f, -0.2f))) * glm::scale(glm::mat4(1.0f), glm::vec3(1.7f, 0.9f, 2.3f));
		const RenderData::AffineTransform rows = RenderData::AffineTransform::FromMatrix(world);
		const glm::vec3 vertices[] = { { 0.13f, -0.41f, 0.77f }, { -0.91f, 0.05f, 0.33f }, { 0.52f, 0.87f, -0.64f } };
		const glm::dvec3 cameraA(1350.0, 1.7, -520.0);
		const glm::dvec3 cameraB = cameraA + glm::dvec3(37.3, 0.0, 0.0);
		for (const VoxelLevelLayout& level : layout.Levels)
		{
			CAPTURE(level.VoxelSize);
			const glm::i64vec3 windowA = GlobalIllumination::GetWindowMinimum(level, cameraA);
			const glm::i64vec3 windowB = GlobalIllumination::GetWindowMinimum(level, cameraB);
			CHECK(windowA != windowB);
			// The windows differ, their anchors (what the clipmap keeps until the camera is 1 km away) do not.
			const glm::i64vec3 anchor = GlobalIllumination::GetAnchorVoxel(windowA);
			CHECK(GlobalIllumination::GetAnchorVoxel(windowB) == anchor);
			const glm::vec3 anchorPosition = glm::vec3(glm::dvec3(anchor) * static_cast<double>(level.VoxelSize));
			for (const glm::vec3& vertex : vertices)
			{
				const glm::vec3 a = GlobalIllumination::GetVoxelCoordinate(rows, vertex, anchorPosition, level.VoxelSize);
				const glm::vec3 b = GlobalIllumination::GetVoxelCoordinate(rows, vertex, glm::vec3(glm::dvec3(GlobalIllumination::GetAnchorVoxel(windowB))
					* static_cast<double>(level.VoxelSize)), level.VoxelSize);
				CHECK(std::memcmp(&a, &b, sizeof(a)) == 0);
				// Within the camera's window, near the instance's world position.
				const glm::i64vec3 voxel = anchor + glm::i64vec3(glm::floor(a));
				const glm::vec3 position = glm::vec3(world * glm::vec4(vertex, 1.0f));
				const glm::i64vec3 expected = GlobalIllumination::GetVoxelIndex(glm::dvec3(position), level.VoxelSize);
				CHECK(glm::all(glm::lessThanEqual(glm::abs(voxel - expected), glm::i64vec3(1))));
			}
		}
	}

	TEST_CASE("Voxel coordinates snap onto voxel boundaries")
	{
		// Within c_GISnapVoxels (1/256 voxel) of a boundary a coordinate is the boundary exactly; further off it stays.
		const RenderData::AffineTransform rows = RenderData::AffineTransform::FromMatrix(glm::mat4(1.0f));
		const glm::vec3 anchor(-102.4f, 0.0f, 0.0f);
		const glm::vec3 coordinate = GlobalIllumination::GetVoxelCoordinate(rows, glm::vec3(0.30001f, -0.29999f, 0.301f), anchor, 0.1f);
		CHECK(coordinate.x == 1027.0f);
		CHECK(coordinate.y == -3.0f);
		CHECK(coordinate.z == doctest::Approx(3.01f).epsilon(1e-5));
		// Two faces meant to meet (a box's bottom on a floor's top), placed through different rows, meet exactly.
		const RenderData::AffineTransform floorRows = RenderData::AffineTransform::FromMatrix(
			glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.05f, 0.0f)), glm::vec3(6.4f, 0.1f, 6.4f)));
		const RenderData::AffineTransform boxRows = RenderData::AffineTransform::FromMatrix(
			glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(-10.5f, 0.35f, -3.0f)), glm::vec3(0.5f)));
		const glm::vec3 floorTop = GlobalIllumination::GetVoxelCoordinate(floorRows, glm::vec3(0.0f, 0.5f, 0.0f), anchor, 0.1f);
		const glm::vec3 boxBottom = GlobalIllumination::GetVoxelCoordinate(boxRows, glm::vec3(0.0f, -0.5f, 0.0f), anchor, 0.1f);
		CHECK(floorTop.y == 1.0f);
		CHECK(boxBottom.y == 1.0f);
	}

	TEST_CASE("Voxel colors pack as the voxelizer reads them")
	{
		// Linear albedo as RGB8, red in the low byte, clamped.
		CHECK(GlobalIllumination::PackAlbedo(glm::vec3(1.0f, 0.5f, 0.0f)) == (255u | (128u << 8)));
		CHECK(GlobalIllumination::PackAlbedo(glm::vec3(-1.0f, 2.0f, std::numeric_limits<float>::quiet_NaN())) == (255u << 8));
		// RGB9E5: nine bits of mantissa a channel under a shared exponent, the brightest channel within half a step.
		CHECK(GlobalIllumination::PackRGB9E5(glm::vec3(0.0f)) == 0u);
		for (const glm::vec3& color : { glm::vec3(100.0f, 50.0f, 1.0f), glm::vec3(0.01f, 0.002f, 0.0f), glm::vec3(3000.0f, 2250.0f, 1350.0f),
				 glm::vec3(1.0f), glm::vec3(65408.0f, 0.0f, 0.0f) })
		{
			CAPTURE(color.x);
			const glm::vec3 unpacked = GlobalIllumination::UnpackRGB9E5(GlobalIllumination::PackRGB9E5(color));
			const float largest = std::max({ color.x, color.y, color.z });
			for (int channel = 0; channel < 3; channel++)
				CHECK(std::abs(unpacked[channel] - color[channel]) <= largest / 511.0f);
		}
		// Beyond the format's largest value: clamped, never infinite.
		const glm::vec3 clamped = GlobalIllumination::UnpackRGB9E5(GlobalIllumination::PackRGB9E5(glm::vec3(1e9f, std::numeric_limits<float>::infinity(), 5.0f)));
		CHECK(clamped.x == 65408.0f);
		CHECK(clamped.y == 65408.0f);
	}

	TEST_CASE("A lamp that changes less leaves the histories in its reach longer")
	{
		constexpr float c_Shortest = static_cast<float>(RenderData::c_GIHistoryMoverFrames);
		constexpr float c_Longest = static_cast<float>(RenderData::c_GIHistoryFrames);
		CHECK(GlobalIllumination::GetLampHistoryFrames(0.0f) == c_Longest);
		CHECK(GlobalIllumination::GetLampHistoryFrames(1e-6f) == c_Longest);
		CHECK(GlobalIllumination::GetLampHistoryFrames(RenderData::c_GIHistoryLightJump) > 32.0f);
		CHECK(GlobalIllumination::GetLampHistoryFrames(0.1f) == doctest::Approx(10.0f * RenderData::c_GIHistoryLampFrames));
		CHECK(GlobalIllumination::GetLampHistoryFrames(1.0f) == c_Shortest); // Switched on or off
		float previous = c_Longest;
		for (float change = 0.0f; change <= 1.0f; change += 0.01f)
		{
			const float frames = GlobalIllumination::GetLampHistoryFrames(change);
			CHECK(frames <= previous);
			CHECK(frames >= c_Shortest);
			previous = frames;
		}
	}

	TEST_CASE("A lamp that keeps changing flickers while its range stays the same, and fades while it moves on")
	{
		constexpr uint32_t c_Window = RenderData::c_GILampWindowFrames;
		// What a lamp with this brightness is after `windows` windows.
		const auto follow = [](uint32_t windows, const auto& getColor)
		{
			GlobalIllumination::LampFlicker flicker;
			for (uint32_t frame = 0; frame < windows * c_Window; frame++)
				flicker.Add(getColor(static_cast<float>(frame)));
			return flicker;
		};
		const auto flame = [](float frame) { return glm::vec3(1.0f, 0.6f, 0.3f) * (100.0f + 15.0f * std::sin(frame * 1.7f) * std::cos(frame * 0.61f)); };
		const auto fade = [](float frame) { return glm::vec3(100.0f - 0.25f * frame); };
		CHECK_FALSE(follow(1, flame).Known); // Nothing to compare it with yet
		CHECK(follow(2, flame).Known);
		CHECK(follow(2, flame).Flickers);
		CHECK(follow(7, flame).Flickers);
		CHECK(follow(2, fade).Known);
		CHECK_FALSE(follow(2, fade).Flickers);
		CHECK_FALSE(follow(5, fade).Flickers);
		// A slow swell is no flicker, nor is a flame that fades.
		CHECK_FALSE(follow(2, [](float frame) { return glm::vec3(100.0f + 50.0f * std::sin(frame * 0.01f)); }).Flickers);
		CHECK_FALSE(follow(3, [&](float frame) { return flame(frame) * std::max(1.0f - 0.004f * frame, 0.0f); }).Flickers);
		// One channel that moves on is enough: a flame turning from red to blue.
		CHECK_FALSE(follow(2, [&](float frame) { return flame(frame) * glm::vec3(1.0f, 1.0f, 1.0f + 0.02f * frame); }).Flickers);
		// A blinking lamp: dark in both windows' darkest frames.
		CHECK(follow(2, [](float frame) { return glm::vec3(std::fmod(frame, 20.0f) < 10.0f ? 100.0f : 0.0f); }).Flickers);
		// A flame that settled into another brightness flickers again two windows after.
		CHECK(follow(5, [&](float frame) { return flame(frame) * (frame < 3.0f * static_cast<float>(c_Window) ? 1.0f : 0.5f); }).Flickers);
		CHECK_FALSE(follow(4, [&](float frame) { return flame(frame) * (frame < 3.0f * static_cast<float>(c_Window) ? 1.0f : 0.5f); }).Flickers);
	}

	TEST_CASE("High bounces on, Low once but for its traced twin")
	{
		// Low's field brightens the series of bounces to about 1.8 times High's (the Cornell box with every bounce), so its
		// re-injection stays off until Low's light matches High's.
		CHECK(GlobalIllumination::ComputeLayout(GlobalIlluminationLevel::High)->Bounces);
		CHECK_FALSE(GlobalIllumination::ComputeLayout(GlobalIlluminationLevel::Low)->Bounces);
		// Exact rays leave to the second bounce what the sun does not reach, so Low's traced twin bounces on.
		CHECK(GlobalIllumination::ComputeLayout(GlobalIlluminationLevel::LowTraced)->Bounces);
	}

	TEST_CASE("High marches orphan rays, Low none")
	{
		// Low's coarse voxels let a ray marched on past its interval's end through thin walls (the sealed room's floor lit), so
		// only High's probes whose parents see too little march on (GetOrphanShare).
		CHECK(GlobalIllumination::ComputeLayout(GlobalIlluminationLevel::High)->OrphanWeight == RenderData::c_GIOrphanWeight);
		CHECK(GlobalIllumination::ComputeLayout(GlobalIlluminationLevel::Ultra)->OrphanWeight == RenderData::c_GIOrphanWeight);
		CHECK(GlobalIllumination::ComputeLayout(GlobalIlluminationLevel::Low)->OrphanWeight == 0.0f);
	}

	TEST_CASE("The field history's cycles start after the climb and keep their phase")
	{
		// -1 until the light has stood still for the start, then the first cycle's frames, then the cycle's turns plus the phase:
		// a phase of 0 is a cycle's first frame, and only the very first cycle reads 0.
		for (const uint32_t turns : { RenderData::c_GIHistoryTurns, RenderData::c_GIHistoryRayTurns })
		{
			CAPTURE(turns);
			CHECK(GlobalIllumination::GetHistoryCycleFrame(0, 17, turns) == -1.0f);
			CHECK(GlobalIllumination::GetHistoryCycleFrame(16, 17, turns) == -1.0f);
			CHECK(GlobalIllumination::GetHistoryCycleFrame(17, 17, turns) == 0.0f);
			CHECK(GlobalIllumination::GetHistoryCycleFrame(17 + turns - 1, 17, turns) == static_cast<float>(turns - 1));
			CHECK(GlobalIllumination::GetHistoryCycleFrame(17 + turns, 17, turns) == static_cast<float>(turns));
			CHECK(GlobalIllumination::GetHistoryCycleFrame(17 + 3 * turns + 5, 17, turns) == static_cast<float>(turns + 5));
			CHECK(GlobalIllumination::GetHistoryCycleFrame(0, 0, turns) == 0.0f);
			// A view that stands for days: the value stays below twice the cycle, which a float keeps exactly.
			const float late = GlobalIllumination::GetHistoryCycleFrame(std::numeric_limits<uint32_t>::max(), 17, turns);
			CHECK(late >= static_cast<float>(turns));
			CHECK(late < static_cast<float>(2 * turns));
			CHECK(static_cast<uint32_t>(late) % turns == (std::numeric_limits<uint32_t>::max() - 17) % turns);
		}
	}

	TEST_CASE("Short histories trace more rays")
	{
		// What the frames do not average the rays must (a cut's first frames, a sun that is dragged or a day that flies by); a still
		// view and the day's own course keep the level's rays.
		CHECK(GlobalIllumination::GetRayBoost(1.0f) == RenderData::c_GIRayBoost);
		CHECK(GlobalIllumination::GetRayBoost(static_cast<float>(RenderData::c_GIHistoryJumpFrames)) == RenderData::c_GIRayBoost);
		CHECK(GlobalIllumination::GetRayBoost(RenderData::c_GIRayBoostFrames) == 1);
		CHECK(GlobalIllumination::GetRayBoost(static_cast<float>(RenderData::c_GIHistoryFrames)) == 1);
		GlobalIllumination::LightInputs before;
		before.SunDirection = glm::vec4(0.0f, -1.0f, 0.0f, 0.0f);
		// A day of 24 minutes at 60 frames a second: 360 degrees in 86400 frames.
		GlobalIllumination::LightInputs after = before;
		const float turn = glm::radians(360.0f / 86400.0f);
		after.SunDirection = glm::vec4(std::sin(turn), -std::cos(turn), 0.0f, 0.0f);
		const float change = GlobalIllumination::GetLightChange(before, after);
		CHECK(change > 0.0f);
		CHECK(GlobalIllumination::GetRayBoost(static_cast<float>(RenderData::c_GIHistoryJumpFrames) / change) == 1);
		// Four rays for one in the finest cascade, two in the next, half as many beyond, but never none.
		const auto getRays = [](uint32_t subRays, uint32_t cascade, uint32_t boost)
		{
			const uint32_t pushed = GlobalIllumination::GetSubRays(subRays, cascade, boost);
			const uint32_t axis = pushed & ~RenderData::c_GISubRaysHalved;
			return (pushed & RenderData::c_GISubRaysHalved) != 0 ? axis * axis / 2 : axis * axis;
		};
		for (uint32_t cascade = 0; cascade < 4; cascade++)
		{
			CHECK(getRays(1, cascade, 1) == 1);
			CHECK(getRays(2, cascade, 1) == 4);
		}
		CHECK(getRays(1, 0, RenderData::c_GIRayBoost) == 4);
		CHECK(getRays(1, 1, RenderData::c_GIRayBoost) == 2);
		CHECK(getRays(2, 1, RenderData::c_GIRayBoost) == 8);
		CHECK(getRays(2, 2, RenderData::c_GIRayBoost) == 2);
		CHECK(getRays(1, 3, RenderData::c_GIRayBoost) == 1);
	}

	TEST_CASE("Bounces settle by the scene's brightest albedo")
	{
		// The series' next term r^k (1 - r) below 0.25%, plus two frames: 10 + 2 for the sun room's plaster (0.58, its measured K
		// 11), 15 + 2 for the Cornell box's white (0.73, K 15), 36 + 2 at the clamp, which brighter albedos and gains above 1 keep.
		CHECK(GlobalIllumination::GetSettleFrames(0.0f) == 0);
		CHECK(GlobalIllumination::GetSettleFrames(-1.0f) == 0);
		CHECK(GlobalIllumination::GetSettleFrames(std::numeric_limits<float>::quiet_NaN()) == 0);
		CHECK(GlobalIllumination::GetSettleFrames(1e-6f) == 1 + RenderData::c_GISettleMarginFrames);
		CHECK(GlobalIllumination::GetSettleFrames(148.0f / 255.0f) == 12);
		CHECK(GlobalIllumination::GetSettleFrames(186.0f / 255.0f) == 17);
		CHECK(GlobalIllumination::GetSettleFrames(RenderData::c_GIMaxBounceAlbedo) == RenderData::c_GIMaxBounceSettleFrames);
		CHECK(GlobalIllumination::GetSettleFrames(1.0f) == RenderData::c_GIMaxBounceSettleFrames);
		CHECK(RenderData::c_GIMaxSettleFrames == RenderData::c_GIMaxBounceSettleFrames + RenderData::c_GIHistoryRaySettleFrames);
		uint32_t previous = 0;
		for (int step = 1; step <= 90; step++)
		{
			const uint32_t frames = GlobalIllumination::GetSettleFrames(static_cast<float>(step) / 100.0f);
			CHECK(frames >= previous);
			previous = frames;
		}
	}

	TEST_CASE("Level weights are continuous")
	{
		for (GlobalIlluminationLevel quality : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			const GlobalIlluminationLayout layout = GetLayout(quality);
			for (const VoxelLevelLayout& level : layout.Levels)
			{
				CAPTURE(level.VoxelSize);
				CHECK(GlobalIllumination::GetLevelWeight(level, glm::vec3(0.0f)) == 1.0f);
				const glm::vec3 half = glm::vec3(level.Dimensions) * (0.5f * level.VoxelSize);
				const float edge = static_cast<float>(RenderData::c_GIScrollVoxels + RenderData::c_GILevelGuardVoxels) * level.VoxelSize;
				const float band = static_cast<float>(RenderData::c_GILevelBlendVoxels) * level.VoxelSize;
				// Around the window's center (the camera, the finest level's Drop below it): 1 inside the band, 0 past it, on every
				// axis and both sides.
				const glm::vec3 center(0.0f, -level.Drop, 0.0f);
				for (int axis = 0; axis < 3; axis++)
				{
					for (const float side : { 1.0f, -1.0f })
					{
						glm::vec3 inside = center;
						inside[axis] += side * (half[axis] - edge - band - 0.01f);
						CHECK(GlobalIllumination::GetLevelWeight(level, inside) == 1.0f);
						glm::vec3 past = center;
						past[axis] += side * (half[axis] - edge + 0.01f);
						CHECK(GlobalIllumination::GetLevelWeight(level, past) == 0.0f);
					}
				}
				// A camera moving 1 mm moves every point 1 mm relative to it: no weight changes by more than the blend's slope
				// allows (1 mm over the band of c_GILevelBlendVoxels voxels).
				const float largestStep = 0.001f / band + 1e-5f;
				for (float x = -half.x; x <= half.x; x += 0.0371f)
				{
					const glm::vec3 point(x, 0.3f * x, -0.7f * x);
					const float weight = GlobalIllumination::GetLevelWeight(level, point);
					const float moved = GlobalIllumination::GetLevelWeight(level, point + glm::vec3(0.001f, 0.0f, 0.0f));
					CHECK(std::abs(weight - moved) <= largestStep);
				}
			}
		}
	}
}
