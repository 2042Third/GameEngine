#include <doctest/doctest.h>

#include "Navigation/NavigationTestUtils.h"
#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Navigation/NavMeshBuilder.h"
#include "Strata/Navigation/NavigationComponents.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// Tile (0, 0) of the default settings covers [0, 30] in X and Z: scenes within [2, 30] bake one tile.
	const NavTileData* FindTile(const NavMeshAsset& navMesh, int32_t x, int32_t z)
	{
		for (const Ref<const NavTileData>& tile : navMesh.Tiles)
		{
			if (tile->X == x && tile->Z == z)
				return tile.get();
		}
		return nullptr;
	}

	// A wall across the floor along X at z = 16, with an opening of `door` metres centered on x = 16 (none for 0).
	void AddWall(std::vector<StaticGeometryShape>& shapes, float door)
	{
		const float halfThickness = 0.25f;
		if (door <= 0.0f)
		{
			shapes.push_back(MakeNavBox({ 16.0f, 1.5f, 16.0f }, { 15.0f, 1.5f, halfThickness }));
			return;
		}
		const float left = 16.0f - door * 0.5f;
		const float right = 16.0f + door * 0.5f;
		shapes.push_back(MakeNavBox({ (1.0f + left) * 0.5f, 1.5f, 16.0f }, { (left - 1.0f) * 0.5f, 1.5f, halfThickness }));
		shapes.push_back(MakeNavBox({ (right + 31.0f) * 0.5f, 1.5f, 16.0f }, { (31.0f - right) * 0.5f, 1.5f, halfThickness }));
	}

	uint32_t BakeComponents(std::vector<StaticGeometryShape> shapes)
	{
		const NavMeshBakeResult result = BakeNavMeshNow(std::move(shapes));
		REQUIRE(result.NavMesh);
		REQUIRE(result.NavMesh->Tiles.size() == 1);
		return CountNavTileComponents(*result.NavMesh->Tiles[0]);
	}

}

TEST_SUITE("Navigation.Build")
{
	TEST_CASE("The default settings make tiles of a whole number of cells")
	{
		// Otherwise every bake with the defaults warns that its tiles are not the size asked for.
		const NavMeshBuildSettings defaults = NavMeshSurfaceComponent().GetBuildSettings();
		CHECK(defaults.GetTileWorldSize() == doctest::Approx(defaults.TileSize).epsilon(1e-6));
		CHECK(NavMeshBuildSettings().GetTileWorldSize() == doctest::Approx(NavMeshBuildSettings().TileSize).epsilon(1e-6));
	}

	TEST_CASE("A floor bakes one region, kept an agent's radius from its edges")
	{
		const NavMeshBuildSettings settings;
		const NavMeshBakeResult result = BakeNavMeshNow({ MakeNavFloor({ 2.0f, 2.0f }, { 30.0f, 30.0f }) }, settings);
		INFO(result.Error);
		REQUIRE(result.NavMesh);
		CHECK(result.Error.empty());
		CHECK(result.Warnings.empty());
		CHECK(result.TilesBuilt == 1);
		CHECK(result.TriangleCount == 12);
		REQUIRE(result.NavMesh->Tiles.size() == 1);
		const NavTileData& tile = *result.NavMesh->Tiles[0];
		CHECK(tile.X == 0);
		CHECK(tile.Z == 0);
		CHECK(CountNavTileComponents(tile) == 1);
		CHECK_FALSE(tile.DetourData.empty());
		const AABB bounds = GetNavTileVertexBounds(tile, settings);
		const float tolerance = settings.CellSize * 1.5f;
		CHECK(std::abs(bounds.Min.x - (2.0f + settings.AgentRadius)) <= tolerance);
		CHECK(std::abs(bounds.Max.x - (30.0f - settings.AgentRadius)) <= tolerance);
		CHECK(std::abs(bounds.Min.z - (2.0f + settings.AgentRadius)) <= tolerance);
		CHECK(std::abs(bounds.Max.z - (30.0f - settings.AgentRadius)) <= tolerance);
		CHECK(std::abs(bounds.Min.y) <= 2.0f * settings.CellHeight);
		CHECK(std::abs(bounds.Max.y) <= 2.0f * settings.CellHeight);
	}

	TEST_CASE("A wall splits the floor; a door an agent fits through joins it, a narrower one does not")
	{
		const auto floorWith = [](float door)
		{
			std::vector<StaticGeometryShape> shapes = { MakeNavFloor({ 2.0f, 2.0f }, { 30.0f, 30.0f }) };
			AddWall(shapes, door);
			return shapes;
		};
		CHECK(BakeComponents(floorWith(0.0f)) == 2);
		CHECK(BakeComponents(floorWith(1.2f)) == 1);
		CHECK(BakeComponents(floorWith(0.4f)) == 2); // Narrower than twice the radius: closed
	}

	TEST_CASE("A step up to the agent's climb joins the floors; a higher one does not")
	{
		const auto stepOf = [](float height)
		{
			// The floor, and a platform of the given height on its far half.
			return std::vector<StaticGeometryShape> { MakeNavFloor({ 2.0f, 2.0f }, { 30.0f, 30.0f }), MakeNavFloor({ 2.0f, 16.0f }, { 30.0f, 30.0f }, height) };
		};
		CHECK(BakeComponents(stepOf(0.2f)) == 1);
		CHECK(BakeComponents(stepOf(0.8f)) == 2);
	}

	TEST_CASE("Slopes steeper than the surface's limit are not walkable")
	{
		const auto rampOf = [](float degrees)
		{
			const glm::quat tilt = glm::angleAxis(glm::radians(degrees), glm::vec3(1.0f, 0.0f, 0.0f));
			return std::vector<StaticGeometryShape> { MakeNavBox({ 16.0f, 5.0f, 16.0f }, { 6.0f, 0.05f, 6.0f }, tilt) };
		};
		const NavMeshBakeResult gentle = BakeNavMeshNow(rampOf(30.0f));
		REQUIRE(gentle.NavMesh);
		REQUIRE(gentle.NavMesh->Tiles.size() == 1);
		CHECK(gentle.NavMesh->Tiles[0]->GetPolygonCount() > 0);
		const NavMeshBakeResult steep = BakeNavMeshNow(rampOf(60.0f));
		REQUIRE(steep.NavMesh);
		CHECK(steep.NavMesh->Tiles.empty());
	}

	TEST_CASE("Only the included layers and the bounds count")
	{
		NavMeshBuildSettings settings;
		settings.IncludeLayers = ~(1u << 5);
		const NavMeshBakeResult excluded = BakeNavMeshNow({ MakeNavBox({ 16.0f, -0.25f, 16.0f }, { 14.0f, 0.25f, 14.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), 5) }, settings);
		REQUIRE(excluded.NavMesh);
		CHECK(excluded.NavMesh->Tiles.empty());
		CHECK(excluded.TriangleCount == 0);

		// Bounds cut the floor: the walkable surface stays inside them.
		const AABB bounds({ 6.0f, -5.0f, 6.0f }, { 12.0f, 5.0f, 12.0f });
		const NavMeshBakeResult bounded = BakeNavMeshNow({ MakeNavFloor({ 2.0f, 2.0f }, { 30.0f, 30.0f }) }, {}, bounds);
		REQUIRE(bounded.NavMesh);
		REQUIRE(bounded.NavMesh->Tiles.size() == 1);
		const AABB vertices = GetNavTileVertexBounds(*bounded.NavMesh->Tiles[0], {});
		CHECK(vertices.Min.x >= 6.0f - 0.2f);
		CHECK(vertices.Max.x <= 12.0f + 0.2f);
		CHECK(vertices.Min.z >= 6.0f - 0.2f);
		CHECK(vertices.Max.z <= 12.0f + 0.2f);
	}

	TEST_CASE("Nothing to bake gives an empty navigation mesh")
	{
		const NavMeshBakeResult result = BakeNavMeshNow({});
		REQUIRE(result.NavMesh);
		CHECK(result.NavMesh->Tiles.empty());
		CHECK(result.Error.empty());
	}

	TEST_CASE("A bake gives the same bytes every time, and a tile built on one thread alone equals the bake's")
	{
		std::vector<StaticGeometryShape> shapes = { MakeNavFloor({ -40.0f, -40.0f }, { 40.0f, 40.0f }) };
		for (int index = 0; index < 12; index++)
			shapes.push_back(MakeNavBox({ -30.0f + index * 5.0f, 1.0f, (index % 3) * 9.0f - 9.0f }, { 1.0f, 1.0f, 2.0f }));
		const NavMeshBakeResult first = BakeNavMeshNow(shapes);
		const NavMeshBakeResult second = BakeNavMeshNow(shapes);
		REQUIRE(first.NavMesh);
		REQUIRE(second.NavMesh);
		CHECK(first.NavMesh->Tiles.size() == 16); // 80 m over tiles -2 to 1 of 30 m
		CHECK(first.NavMesh->Serialize() == second.NavMesh->Serialize());

		// A single tile built on this thread alone from every triangle equals the bake's.
		const std::vector<StaticGeometryShape> single = { MakeNavFloor({ 2.0f, 2.0f }, { 30.0f, 30.0f }), MakeNavBox({ 10.0f, 1.0f, 10.0f }, { 1.0f, 1.0f, 1.0f }) };
		const NavMeshBakeResult baked = BakeNavMeshNow(single);
		REQUIRE(baked.NavMesh);
		REQUIRE(baked.NavMesh->Tiles.size() == 1);
		const Ref<NavGeometry> geometry = TriangulateStaticGeometry(single, ~0u);
		std::vector<uint32_t> all(geometry->GetTriangleCount());
		for (uint32_t index = 0; index < all.size(); index++)
			all[index] = index;
		std::vector<std::string> warnings;
		const Ref<NavTileData> alone = BuildNavTile(*geometry, all, {}, glm::vec2(0.0f), 0, 0, AABB(), warnings);
		REQUIRE(alone);
		const NavTileData& bakedTile = *baked.NavMesh->Tiles[0];
		CHECK(alone->Vertices == bakedTile.Vertices);
		CHECK(alone->Polygons == bakedTile.Polygons);
		CHECK(alone->DetailVertices == bakedTile.DetailVertices);
		CHECK(alone->DetourData == bakedTile.DetourData);
		CHECK(alone->InputHash == bakedTile.InputHash);
	}

	TEST_CASE("A rebake keeps the tiles whose input did not change and rebuilds exactly those a moved box touches")
	{
		const auto sceneWithBoxAt = [](const glm::vec3& position)
		{
			return std::vector<StaticGeometryShape> { MakeNavFloor({ -28.0f, -28.0f }, { 28.0f, 28.0f }), MakeNavBox(position, { 0.5f, 0.5f, 0.5f }) };
		};
		const NavMeshBakeResult first = BakeNavMeshNow(sceneWithBoxAt({ 10.0f, 0.5f, 10.0f }));
		REQUIRE(first.NavMesh);
		REQUIRE(first.NavMesh->Tiles.size() == 4);
		CHECK(first.TilesBuilt == 4);

		// Unchanged: every tile kept.
		const NavMeshBakeResult same = BakeNavMeshNow(sceneWithBoxAt({ 10.0f, 0.5f, 10.0f }), {}, AABB(), first.NavMesh->Tiles);
		REQUIRE(same.NavMesh);
		CHECK(same.TilesReused == 4);
		CHECK(same.TilesBuilt == 0);

		// The box moves within tile (0, 0): only that tile is rebuilt, with a new hash.
		const NavMeshBakeResult moved = BakeNavMeshNow(sceneWithBoxAt({ 12.0f, 0.5f, 10.0f }), {}, AABB(), first.NavMesh->Tiles);
		REQUIRE(moved.NavMesh);
		CHECK(moved.TilesReused == 3);
		CHECK(moved.TilesBuilt == 1);
		for (int32_t z = -1; z <= 0; z++)
		{
			for (int32_t x = -1; x <= 0; x++)
			{
				CAPTURE(x);
				CAPTURE(z);
				const NavTileData* before = FindTile(*first.NavMesh, x, z);
				const NavTileData* after = FindTile(*moved.NavMesh, x, z);
				REQUIRE(before);
				REQUIRE(after);
				CHECK((before->InputHash == after->InputHash) == !(x == 0 && z == 0));
			}
		}

		// Other settings change every tile's input.
		NavMeshBuildSettings wider;
		wider.AgentRadius = 0.5f;
		const NavMeshBakeResult rebuilt = BakeNavMeshNow(sceneWithBoxAt({ 12.0f, 0.5f, 10.0f }), wider, AABB(), moved.NavMesh->Tiles);
		CHECK(rebuilt.TilesBuilt == 4);
		CHECK(rebuilt.TilesReused == 0);
	}

	TEST_CASE("Shapes triangulate facing outward")
	{
		StaticGeometryShape sphere;
		sphere.Type = StaticGeometryShape::Kind::Sphere;
		sphere.World = glm::translate(glm::mat4(1.0f), glm::vec3(3.0f, 4.0f, 5.0f));
		sphere.Size = glm::vec3(2.0f, 0.0f, 0.0f);
		StaticGeometryShape capsule = sphere;
		capsule.Type = StaticGeometryShape::Kind::Capsule;
		capsule.Size = glm::vec3(0.5f, 1.0f, 0.0f);
		const StaticGeometryShape box = MakeNavBox({ 3.0f, 4.0f, 5.0f }, { 1.0f, 2.0f, 3.0f });
		for (const StaticGeometryShape& shape : { sphere, capsule, box })
		{
			const Ref<NavGeometry> geometry = TriangulateStaticGeometry(std::span<const StaticGeometryShape>(&shape, 1), ~0u);
			REQUIRE(geometry->GetTriangleCount() > 0);
			for (uint32_t triangle = 0; triangle < geometry->GetTriangleCount(); triangle++)
			{
				glm::vec3 corners[3];
				for (int corner = 0; corner < 3; corner++)
				{
					const float* v = &geometry->Vertices[size_t(geometry->Triangles[triangle * 3 + corner]) * 3];
					corners[corner] = glm::vec3(v[0], v[1], v[2]);
				}
				const glm::vec3 normal = glm::cross(corners[1] - corners[0], corners[2] - corners[0]);
				const glm::vec3 centroid = (corners[0] + corners[1] + corners[2]) / 3.0f;
				CHECK(glm::dot(normal, centroid - glm::vec3(3.0f, 4.0f, 5.0f)) > 0.0f);
			}
		}
		CHECK(TriangulateStaticGeometry(std::span<const StaticGeometryShape>(&box, 1), ~0u)->GetTriangleCount() == 12);
	}
}
