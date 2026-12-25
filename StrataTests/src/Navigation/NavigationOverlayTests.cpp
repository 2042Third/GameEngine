#include <doctest/doctest.h>

#include "Navigation/NavigationTestUtils.h"
#include "Strata/Navigation/NavMeshDebugGeometry.h"

#include <glm/glm.hpp>

#include <cmath>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	float TriangleArea(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c)
	{
		return 0.5f * glm::length(glm::cross(b - a, c - a));
	}

}

TEST_SUITE("Navigation.Overlay")
{
	TEST_CASE("A tile's debug geometry covers its walkable surface, raised above it, with its borders where agents stop")
	{
		NavMeshBuildSettings settings;
		const NavMeshBakeResult result = BakeNavMeshNow({ MakeNavFloor(glm::vec2(1.0f), glm::vec2(9.0f)) }, settings);
		REQUIRE(result.NavMesh);
		REQUIRE(result.NavMesh->Tiles.size() == 1);
		const NavTileData& tile = *result.NavMesh->Tiles.front();
		const NavTileDebugGeometry geometry = BuildNavTileDebugGeometry(tile, settings);
		REQUIRE_FALSE(geometry.Triangles.empty());
		CHECK(geometry.Triangles.size() % 3 == 0);
		CHECK(geometry.Edges.size() % 2 == 0);
		CHECK(geometry.Borders.size() % 2 == 0);

		// The fill covers the floor less the agent's radius on every side: (8 - 2 * 0.3)^2, within a cell of each edge.
		float area = 0.0f;
		for (size_t corner = 0; corner < geometry.Triangles.size(); corner += 3)
			area += TriangleArea(geometry.Triangles[corner], geometry.Triangles[corner + 1], geometry.Triangles[corner + 2]);
		const float inner = 8.0f - 2.0f * settings.AgentRadius;
		CHECK(area == doctest::Approx(inner * inner).epsilon(0.08));
		// Raised by the lift above the floor's top (0), never below it.
		const float lift = GetNavDebugLift(settings);
		for (const glm::vec3& vertex : geometry.Triangles)
		{
			CHECK(vertex.y >= lift - 1e-3f);
			CHECK(vertex.y <= lift + settings.CellHeight + settings.DetailMaxError + 1e-3f);
		}

		// The border runs around the walkable square: its lines add up to its perimeter, and each lies on one of its sides.
		REQUIRE_FALSE(geometry.Borders.empty());
		float perimeter = 0.0f;
		const float low = 1.0f + settings.AgentRadius;
		const float high = 9.0f - settings.AgentRadius;
		const float tolerance = settings.CellSize * 1.5f;
		for (size_t end = 0; end < geometry.Borders.size(); end += 2)
		{
			const glm::vec3& a = geometry.Borders[end];
			const glm::vec3& b = geometry.Borders[end + 1];
			perimeter += glm::length(glm::vec2(b.x - a.x, b.z - a.z));
			const bool onSide = (std::abs(a.x - low) < tolerance && std::abs(b.x - low) < tolerance) || (std::abs(a.x - high) < tolerance && std::abs(b.x - high) < tolerance)
				|| (std::abs(a.z - low) < tolerance && std::abs(b.z - low) < tolerance) || (std::abs(a.z - high) < tolerance && std::abs(b.z - high) < tolerance);
			CHECK(onSide);
			CHECK(a.y > lift);
		}
		CHECK(perimeter == doctest::Approx(4.0f * inner).epsilon(0.05));
		CHECK(geometry.Bounds.IsValid());
	}

	TEST_CASE("The ground of a door is apart from the rest of the fill, which it completes")
	{
		const auto areaOf = [](const std::vector<glm::vec3>& triangles)
		{
			float area = 0.0f;
			for (size_t corner = 0; corner + 2 < triangles.size(); corner += 3)
				area += TriangleArea(triangles[corner], triangles[corner + 1], triangles[corner + 2]);
			return area;
		};
		const Ref<NavMeshAsset> navMesh = BakeNavDoorLevel();
		const Ref<NavMeshAsset> plain = BakeNavWalledLevel();
		size_t doors = 0;
		for (size_t index = 0; index < navMesh->Tiles.size(); index++)
		{
			const NavTileDebugGeometry geometry = BuildNavTileDebugGeometry(*navMesh->Tiles[index], navMesh->Settings);
			float door = 0.0f;
			for (const NavTileDebugGeometry::Door& entry : geometry.Doors)
			{
				CHECK(entry.ID == c_TestNavDoor);
				door += areaOf(entry.Triangles);
				doors++;
			}
			// The doorway's 1.2 m less two agent radii, through a door as thick as its box and two radii.
			if (!geometry.Doors.empty())
				CHECK(door == doctest::Approx(0.6f * 0.7f).epsilon(0.5));
			CHECK(areaOf(geometry.Triangles) + door == doctest::Approx(areaOf(BuildNavTileDebugGeometry(*plain->Tiles[index], plain->Settings).Triangles)).epsilon(0.02));
		}
		CHECK(doors == 1);
	}

	TEST_CASE("Inner edges are drawn once, and a tile's border toward the next tile is an edge, not a border")
	{
		NavMeshBuildSettings settings;
		settings.TileSize = 8.0f;
		// A floor across two tiles (tile edges at x = 0 and 8 with the 8 m tiles' 0.15 m cells: 7.95 m), a wall with a door in
		// the first tile so that its polygons share edges.
		const NavMeshBakeResult result = BakeNavMeshNow({ MakeNavFloor(glm::vec2(0.5f, 0.5f), glm::vec2(15.0f, 6.0f)),
			MakeNavBox(glm::vec3(4.0f, 1.0f, 1.25f), glm::vec3(0.1f, 1.0f, 0.75f)) }, settings);
		REQUIRE(result.NavMesh);
		REQUIRE(result.NavMesh->Tiles.size() == 2);
		uint32_t portalLines = 0;
		for (const Ref<const NavTileData>& tile : result.NavMesh->Tiles)
		{
			const NavTileDebugGeometry geometry = BuildNavTileDebugGeometry(*tile, settings);
			std::vector<std::pair<glm::vec3, glm::vec3>> seen;
			for (size_t end = 0; end < geometry.Edges.size(); end += 2)
			{
				const glm::vec3& a = geometry.Edges[end];
				const glm::vec3& b = geometry.Edges[end + 1];
				for (const auto& [c, d] : seen)
					CHECK_FALSE(((a == c && b == d) || (a == d && b == c)));
				seen.emplace_back(a, b);
				const float seam = settings.GetTileWorldSize();
				if (std::abs(a.x - seam) < 1e-3f && std::abs(b.x - seam) < 1e-3f)
					portalLines++;
			}
		}
		// Both tiles draw their side of the seam as edges.
		CHECK(portalLines >= 2);
	}

	TEST_CASE("Indices out of range are skipped, never read")
	{
		NavMeshBuildSettings settings;
		const NavMeshBakeResult result = BakeNavMeshNow({ MakeNavFloor(glm::vec2(1.0f), glm::vec2(9.0f)) }, settings);
		REQUIRE(result.NavMesh);
		NavTileData broken = *result.NavMesh->Tiles.front();
		broken.Polygons[0] = 0xFFFE;
		broken.DetailMeshes[0] = 1u << 30;
		broken.DetailTriangles.resize(broken.DetailTriangles.size() / 2);
		broken.Polygons.resize(broken.Polygons.size() - 1);
		const NavTileDebugGeometry geometry = BuildNavTileDebugGeometry(broken, settings);
		CHECK(geometry.Triangles.size() < BuildNavTileDebugGeometry(*result.NavMesh->Tiles.front(), settings).Triangles.size());
	}
}
