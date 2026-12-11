#include <doctest/doctest.h>

#include <Strata/Renderer/ReflectionProbeOrder.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>
#include <vector>

using namespace Strata;

TEST_SUITE("Renderer.ReflectionProbeOrder")
{
	TEST_CASE("The distance to a box is 0 inside it and on it, and follows its axes outside")
	{
		const glm::vec3 axes[3] = { glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f) };
		const glm::dvec3 center(10.0, 0.0, 0.0);
		const glm::vec3 extents(2.0f, 1.0f, 3.0f);
		CHECK(ReflectionProbeOrder::DistanceToBox(center, center, axes, extents) == 0.0);
		CHECK(ReflectionProbeOrder::DistanceToBox(glm::dvec3(12.0, 1.0, -3.0), center, axes, extents) == 0.0);
		CHECK(ReflectionProbeOrder::DistanceToBox(glm::dvec3(15.0, 0.0, 0.0), center, axes, extents) == doctest::Approx(3.0));
		CHECK(ReflectionProbeOrder::DistanceToBox(glm::dvec3(15.0, 5.0, 0.0), center, axes, extents) == doctest::Approx(5.0));
		// Turned 90 degrees about Y: the box's X axis is the world's -Z.
		const glm::vec3 turned[3] = { glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f) };
		CHECK(ReflectionProbeOrder::DistanceToBox(glm::dvec3(10.0, 0.0, 4.0), center, turned, extents) == doctest::Approx(2.0));
		CHECK(ReflectionProbeOrder::DistanceToBox(glm::dvec3(12.9, 0.0, 0.0), center, turned, extents) == 0.0);
	}

	TEST_CASE("With no more probes in view than slots every one is kept, in the shading order alone")
	{
		// The list 0.9.0 shaded with: sorted by priority, then the smaller box, then the entity, whatever the distances.
		std::mt19937 random(7);
		std::uniform_int_distribution<int32_t> priority(-2, 2);
		std::uniform_real_distribution<double> unit(0.0, 1.0);
		for (int round = 0; round < 50; round++)
		{
			const uint32_t count = 1 + static_cast<uint32_t>(round % 16);
			std::vector<ReflectionProbeOrder::Rank> ranks;
			for (uint32_t index = 0; index < count; index++)
				ranks.push_back({ priority(random), std::floor(unit(random) * 4.0) + 1.0, 100u - index, std::floor(unit(random) * 3.0) * 5.0 });
			std::vector<uint32_t> expected(count);
			std::iota(expected.begin(), expected.end(), 0u);
			std::sort(expected.begin(), expected.end(), [&ranks](uint32_t a, uint32_t b)
			{
				if (ranks[a].Priority != ranks[b].Priority)
					return ranks[a].Priority > ranks[b].Priority;
				if (ranks[a].Volume != ranks[b].Volume)
					return ranks[a].Volume < ranks[b].Volume;
				return ranks[a].Entity < ranks[b].Entity;
			});
			CHECK(ReflectionProbeOrder::Select(ranks, 16) == expected);
		}
	}

	TEST_CASE("Under the cap the boxes holding the camera are kept, then the nearest, then by priority, listed in the shading order")
	{
		// 30 rooms: the camera's (the largest box, the lowest priority) and those around it must stay.
		std::vector<ReflectionProbeOrder::Rank> ranks;
		for (uint32_t index = 0; index < 30; index++)
			ranks.push_back({ 5, 64.0, index, 4.0 * index });
		ranks[17] = { -3, 1000.0, 17, 0.0 }; // The camera stands in it
		ranks[29].Distance = 4.0;            // As near as room 1
		const std::vector<uint32_t> kept = ReflectionProbeOrder::Select(ranks, 16);
		REQUIRE(kept.size() == 16);
		CHECK(std::find(kept.begin(), kept.end(), 17u) != kept.end());
		CHECK(std::find(kept.begin(), kept.end(), 29u) != kept.end());
		for (uint32_t index = 0; index <= 13; index++)
			CHECK(std::find(kept.begin(), kept.end(), index) != kept.end());
		CHECK(std::find(kept.begin(), kept.end(), 14u) == kept.end());
		// The shading order: the camera's room, with the lowest priority, is listed last.
		CHECK(kept.back() == 17u);
		CHECK(std::is_sorted(kept.begin(), kept.end() - 1));

		// At equal distances, priority decides what is kept.
		std::vector<ReflectionProbeOrder::Rank> equal = { { 0, 1.0, 1, 2.0 }, { 3, 1.0, 2, 2.0 }, { 1, 1.0, 3, 2.0 } };
		CHECK(ReflectionProbeOrder::Select(equal, 2) == std::vector<uint32_t> { 1, 2 });
		CHECK(ReflectionProbeOrder::IsKeptBefore(equal[1], equal[0]));
		CHECK_FALSE(ReflectionProbeOrder::IsKeptBefore(equal[0], equal[0]));
		CHECK(ReflectionProbeOrder::Select(equal, 0).empty());
	}
}
