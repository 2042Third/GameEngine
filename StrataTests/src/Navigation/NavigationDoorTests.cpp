#include <doctest/doctest.h>

#include "Navigation/NavigationTestUtils.h"
#include "Physics/PhysicsTestUtils.h"
#include "Strata/Navigation/NavAgentCrowd.h"
#include "Strata/Navigation/NavMeshQuery.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Navigation/NavigationSystem.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Renderer/DebugDraw.h"
#include "Strata/Renderer/SceneGizmos.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"
#include "TestHelpers.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <span>
#include <string>
#include <vector>

// Nav Doors: the ground a bake marks for a door, the queries of a mesh whose doors shut and open, and agents that go round a
// shut door or wait at it. The level is the walled one of NavigationTestUtils.h: a floor of [2, 30] in X and Z, a wall at z = 16
// with a 1.2 m doorway at x = 16.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	const glm::vec3 c_South(8.0f, 0.0f, 8.0f); // On the side of the wall where z is lower
	const glm::vec3 c_North(8.0f, 0.0f, 24.0f);

	// Half a second of fixed steps.
	constexpr uint32_t c_HalfSecond = 30;

	void SetOpen(Entity door, bool open)
	{
		door.GetComponent<NavDoorComponent>().Open = open;
		door.MarkModified<NavDoorComponent>();
	}

	// The walled level with a second doorway, 1.2 m wide at x = 24, and a door in each.
	inline constexpr UUID c_SecondDoor = UUID(0xD0012);

	Ref<NavMeshAsset> BakeTwoDoorLevel()
	{
		std::vector<StaticGeometryShape> shapes = { MakeNavFloor({ 2.0f, 2.0f }, { 30.0f, 30.0f }), MakeNavBox({ 8.7f, 1.5f, 16.0f }, { 6.7f, 1.5f, 0.25f }),
			MakeNavBox({ 20.0f, 1.5f, 16.0f }, { 3.4f, 1.5f, 0.25f }), MakeNavBox({ 27.3f, 1.5f, 16.0f }, { 2.7f, 1.5f, 0.25f }) };
		const NavMeshBakeResult result = BakeNavMeshNow(std::move(shapes), {}, AABB(), {}, { MakeNavDoor(c_SecondDoor, { 24.0f, 1.05f, 16.0f }, { 0.6f, 1.05f, 0.05f }),
			MakeNavDoor(c_TestNavDoor, { 16.0f, 1.05f, 16.0f }, { 0.6f, 1.05f, 0.05f }) });
		REQUIRE(result.NavMesh);
		return result.NavMesh;
	}

	// A playing scene on a navigation mesh.
	struct DoorLevel
	{
		ScopedNavMeshPack Assets;
		Scene Level;

		explicit DoorLevel(const Ref<NavMeshAsset>& navMesh)
			: Assets(*navMesh), Level("Doors")
		{
			REQUIRE(Assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
			CreateNavSurface(Level, c_TestNavMeshHandle);
		}

		~DoorLevel()
		{
			if (Level.GetService<INavAgentControl>())
				Level.OnRuntimeStop();
		}

		DoorLevel(const DoorLevel&) = delete;
		DoorLevel& operator=(const DoorLevel&) = delete;

		void Start()
		{
			Level.OnRuntimeStart(SceneRuntimeMode::Play);
			REQUIRE(Level.GetService<INavAgentControl>());
		}

		INavAgentControl& Agents() { return *Level.GetService<INavAgentControl>(); }
		INavigationQueries& Queries() { return *Level.GetService<INavigationQueries>(); }

		Entity AddAgent(const glm::vec3& position, NavAgentMovement movement = NavAgentMovement::Transform)
		{
			Entity agent = Level.CreateEntity("Agent");
			agent.GetTransform().Translation = position;
			agent.MarkModified<TransformComponent>();
			agent.AddComponent<NavAgentComponent>().Movement = movement;
			return agent;
		}

		NavAgentState State(Entity agent)
		{
			const std::optional<NavAgentState> state = Agents().GetState(agent);
			REQUIRE(state);
			return *state;
		}

		uint32_t StepUntil(Entity agent, NavAgentStatus status, uint32_t maxSteps)
		{
			for (uint32_t step = 0; step < maxSteps; step++)
			{
				if (State(agent).Status == status)
					return step;
				StepScene(Level, 1);
			}
			return maxSteps;
		}
	};

	bool PassesWallAt(const std::vector<glm::vec3>& points, float doorX)
	{
		for (size_t index = 1; index < points.size(); index++)
		{
			const glm::vec3 a = points[index - 1];
			const glm::vec3 b = points[index];
			if ((a.z - 16.0f) * (b.z - 16.0f) > 0.0f || a.z == b.z)
				continue;
			const float x = a.x + (b.x - a.x) * (16.0f - a.z) / (b.z - a.z);
			if (std::abs(x - doorX) < 0.7f)
				return true;
		}
		return false;
	}

}

TEST_SUITE("Navigation.Doors")
{
	TEST_CASE("A bake marks the ground of a door in its doorway and leaves tiles without doors as they were")
	{
		const Ref<NavMeshAsset> plain = BakeNavWalledLevel();
		const Ref<NavMeshAsset> doors = BakeNavDoorLevel();
		REQUIRE(plain->Tiles.size() == doors->Tiles.size());
		CHECK(doors->CountDoorPolygons(c_TestNavDoor) > 0);
		CHECK(plain->CountDoorPolygons(c_TestNavDoor) == 0);
		uint32_t withDoors = 0;
		for (size_t index = 0; index < doors->Tiles.size(); index++)
		{
			const NavTileData& tile = *doors->Tiles[index];
			if (tile.Doors.empty())
			{
				CHECK(tile.PolygonDoors.empty());
				CHECK(tile.InputHash == plain->Tiles[index]->InputHash);
				CHECK(tile.DetourData == plain->Tiles[index]->DetourData);
				continue;
			}
			withDoors++;
			REQUIRE(tile.PolygonDoors.size() == tile.GetPolygonCount());
			// The marked polygons stay within the doorway and the agent's radius (0.3 m) and a voxel or two around the door.
			for (uint32_t polygon = 0; polygon < tile.GetPolygonCount(); polygon++)
			{
				if (tile.PolygonDoors[polygon] == 0)
					continue;
				for (uint32_t corner = 0; corner < c_NavMaxVertsPerPolygon; corner++)
				{
					const uint16_t vertex = tile.Polygons[size_t(polygon) * 2 * c_NavMaxVertsPerPolygon + corner];
					if (vertex == c_NavNullIndex)
						break;
					const glm::vec3 position = GetNavTileVertex(tile, vertex, doors->Settings);
					CHECK(std::abs(position.x - 16.0f) < 0.6f);
					CHECK(std::abs(position.z - 16.0f) < 0.35f + 2.0f * doors->Settings.CellSize);
				}
			}
			// The doorway stays connected through the door: it is one surface when the door is open.
			CHECK(CountNavTileComponents(tile) == CountNavTileComponents(*plain->Tiles[index]));
		}
		CHECK(withDoors == 1);
	}

	TEST_CASE("A stale bake keeps the tiles whose doors did not change; the order the doors come in changes nothing")
	{
		const Ref<NavMeshAsset> doors = BakeNavDoorLevel();
		const NavDoorShape door = MakeNavDoor(c_TestNavDoor, { 16.0f, 1.05f, 16.0f }, { 0.6f, 1.05f, 0.05f });
		const NavMeshBakeResult same = BakeNavMeshNow(MakeNavWalledLevel(), {}, AABB(), doors->Tiles, { door });
		CHECK(same.TilesBuilt == 0);
		const NavMeshBakeResult moved = BakeNavMeshNow(MakeNavWalledLevel(), {}, AABB(), doors->Tiles, { MakeNavDoor(c_TestNavDoor, { 16.0f, 1.05f, 16.1f }, { 0.6f, 1.05f, 0.05f }) });
		CHECK(moved.TilesBuilt >= 1);
		CHECK(moved.TilesReused >= 1);
		const NavMeshBakeResult gone = BakeNavMeshNow(MakeNavWalledLevel(), {}, AABB(), doors->Tiles);
		CHECK(gone.TilesBuilt >= 1);
		CHECK(gone.NavMesh->CountDoorPolygons(c_TestNavDoor) == 0);

		const NavDoorShape second = MakeNavDoor(c_SecondDoor, { 10.0f, 1.0f, 8.0f }, { 1.0f, 1.0f, 0.1f });
		CHECK(BakeNavMeshNow(MakeNavWalledLevel(), {}, AABB(), {}, { door, second }).Document == BakeNavMeshNow(MakeNavWalledLevel(), {}, AABB(), {}, { second, door }).Document);
	}

	TEST_CASE("Doors shut every doorway agents fit through, whichever way it stands, across the border of two tiles too")
	{
		// A 10 x 10 m floor crossed by a wall with a doorway in its middle, turned about the middle; a tile is 30 m, so the
		// floor around (30, 15) lies on two of them. A door as wide as its doorway, 5 cm thick.
		uint32_t passable = 0;
		for (const glm::vec3& middle : { glm::vec3(15.0f, 0.0f, 15.0f), glm::vec3(30.0f, 0.0f, 15.0f), glm::vec3(30.05f, 0.0f, 29.93f) })
		{
			for (const float width : { 0.9f, 1.0f, 1.3f, 2.4f })
			{
				for (const float degrees : { 0.0f, 17.0f, 45.0f, 90.0f, 128.0f })
				{
					CAPTURE(middle.x);
					CAPTURE(width);
					CAPTURE(degrees);
					const glm::quat rotation = glm::angleAxis(glm::radians(degrees), glm::vec3(0.0f, 1.0f, 0.0f));
					const auto place = [&](const glm::vec3& local) { return middle + rotation * local; };
					const float jamb = 0.5f * width + 2.5f;
					const std::vector<StaticGeometryShape> shapes = { MakeNavBox(place({ 0.0f, -0.25f, 0.0f }), { 5.0f, 0.25f, 5.0f }, rotation),
						MakeNavBox(place({ -jamb, 1.5f, 0.0f }), { 2.5f, 1.5f, 0.1f }, rotation), MakeNavBox(place({ jamb, 1.5f, 0.0f }), { 2.5f, 1.5f, 0.1f }, rotation) };
					const glm::vec3 from = place({ 2.0f, 0.0f, 3.0f });
					const glm::vec3 to = place({ 1.0f, 0.0f, -3.0f });
					std::vector<glm::vec3> points;
					// Voxels of 15 cm close some doorways that are just wider than two agent radii: a door changes nothing there.
					const NavMeshBakeResult plain = BakeNavMeshNow(shapes);
					REQUIRE(plain.NavMesh);
					const Ref<NavMeshQuery> without = NavMeshQuery::Create(*plain.NavMesh, nullptr);
					REQUIRE(without);
					const bool fits = without->FindPath(from, to, points, ~0u) == NavPathStatus::Complete;
					const NavMeshBakeResult result = BakeNavMeshNow(shapes, {}, AABB(), {}, { MakeNavDoor(c_TestNavDoor, place({ 0.0f, 1.11f, 0.0f }), { 0.5f * width, 1.02f, 0.025f }, rotation) });
					REQUIRE(result.NavMesh);
					if (!fits)
					{
						CHECK(width < 1.2f);
						continue;
					}
					passable++;
					const Ref<NavMeshQuery> query = NavMeshQuery::Create(*result.NavMesh, nullptr);
					REQUIRE(query);
					REQUIRE(query->GetDoors().size() == 1);
					CHECK(query->FindDoor(c_TestNavDoor) == &query->GetDoors()[0]);
					CHECK(query->FindDoor(c_SecondDoor) == nullptr);
					const glm::vec3 center = query->GetDoors()[0].Center;
					CHECK(glm::distance(glm::vec2(center.x, center.z), glm::vec2(middle.x, middle.z)) < 0.25f);
					UUID door = UUID(7);
					CHECK(query->FindPath(from, to, points, ~0u, &door) == NavPathStatus::Complete);
					CHECK(door == UUID::Null());
					query->SetDoor(0, true, 0.0f);
					CHECK(query->FindPath(from, to, points, ~0u, &door) == NavPathStatus::Partial);
					CHECK(door == c_TestNavDoor);
					REQUIRE_FALSE(points.empty());
					// It ends on its own side, in front of the door.
					const glm::vec3 end = glm::inverse(rotation) * (points.back() - middle);
					CHECK(end.z > 0.1f);
					CHECK(end.z < 0.8f);
					CHECK(std::abs(end.x) < 0.5f * width);
					query->SetDoor(0, false, 0.0f);
					CHECK(query->FindPath(from, to, points, ~0u) == NavPathStatus::Complete);
					CHECK(query->GetDoorRevision() == 2);
				}
			}
		}
		CHECK(passable > 40);
	}

	TEST_CASE("Nonsense doors mark nothing, and more doors than a tile holds are named in a warning")
	{
		const float nan = std::numeric_limits<float>::quiet_NaN();
		const NavMeshBuildSettings settings;
		CHECK_FALSE(MakeNavDoorFootprint(MakeNavDoor(c_TestNavDoor, { nan, 0.0f, 0.0f }, glm::vec3(1.0f)), settings));
		CHECK_FALSE(MakeNavDoorFootprint(MakeNavDoor(c_TestNavDoor, { 1.0e9f, 0.0f, 0.0f }, glm::vec3(1.0f)), settings));
		CHECK_FALSE(MakeNavDoorFootprint(MakeNavDoor(c_TestNavDoor, glm::vec3(0.0f), glm::vec3(0.0f)), settings));
		CHECK_FALSE(MakeNavDoorFootprint(MakeNavDoor(c_TestNavDoor, glm::vec3(0.0f), { 0.0f, 1.0f, 0.0f }), settings));
		// A sheet without thickness still marks a strip agents cannot slip through.
		const std::optional<NavDoorFootprint> sheet = MakeNavDoorFootprint(MakeNavDoor(c_TestNavDoor, glm::vec3(0.0f), { 0.5f, 1.0f, 0.0f }), settings);
		REQUIRE(sheet);
		CHECK(sheet->Bounds.GetSize().x == doctest::Approx(1.6f));
		CHECK(sheet->Bounds.GetSize().z == doctest::Approx(0.6f));

		// A door in the air above the floor, and one beside it.
		const NavMeshBakeResult none = BakeNavMeshNow(MakeNavWalledLevel(), {}, AABB(), {}, { MakeNavDoor(c_TestNavDoor, { 16.0f, 5.0f, 16.0f }, { 0.6f, 1.0f, 0.05f }),
			MakeNavDoor(c_SecondDoor, { 80.0f, 1.0f, 16.0f }, { 0.6f, 1.0f, 0.05f }) });
		REQUIRE(none.NavMesh);
		CHECK(none.NavMesh->CountDoorPolygons(c_TestNavDoor) == 0);
		CHECK(none.NavMesh->CountDoorPolygons(c_SecondDoor) == 0);
		CHECK(none.Warnings.empty());

		std::vector<NavDoorShape> many;
		for (uint32_t index = 0; index < c_NavMaxDoorsPerTile + 3; index++)
			many.push_back(MakeNavDoor(UUID(100 + index), { 4.0f + 2.5f * static_cast<float>(index % 9), 1.0f, 3.5f + 1.5f * static_cast<float>(index / 9) }, { 0.4f, 1.0f, 0.05f }));
		const NavMeshBakeResult crowded = BakeNavMeshNow({ MakeNavFloor({ 2.0f, 2.0f }, { 28.0f, 28.0f }) }, {}, AABB(), {}, std::move(many));
		REQUIRE(crowded.NavMesh);
		REQUIRE(crowded.NavMesh->Tiles.size() == 1);
		CHECK(crowded.NavMesh->Tiles[0]->Doors.size() == c_NavMaxDoorsPerTile);
		REQUIRE(crowded.Warnings.size() == 1);
		CHECK(crowded.Warnings[0].find("agents take 3 of them for open") != std::string::npos);
	}

	TEST_CASE("GatherNavDoors finds the active doors that touch the bounds, placed and scaled as their entities are")
	{
		Scene scene("Gather");
		Entity door = CreateNavDoor(scene);
		door.GetComponent<NavDoorComponent>().Offset = { 0.0f, 0.5f, 0.0f };
		door.GetTransform().Scale = { 2.0f, 1.0f, 1.0f };
		door.MarkModified<TransformComponent>();
		Entity inactive = CreateNavDoor(scene, c_SecondDoor);
		inactive.SetActive(false);
		Entity broken = CreateNavDoor(scene, UUID(0xD0013));
		broken.GetComponent<NavDoorComponent>().Size.x = std::numeric_limits<float>::infinity();
		std::vector<NavDoorShape> doors;
		GatherNavDoors(scene, AABB(), doors);
		REQUIRE(doors.size() == 1);
		CHECK(doors[0].ID == c_TestNavDoor);
		CHECK(glm::vec3(doors[0].World[3]) == glm::vec3(16.0f, 1.55f, 16.0f));
		CHECK(doors[0].HalfExtents == glm::vec3(0.6f, 1.05f, 0.05f));
		CHECK(glm::length(glm::vec3(doors[0].World[0])) == doctest::Approx(2.0f));
		doors.clear();
		GatherNavDoors(scene, AABB(glm::vec3(0.0f), glm::vec3(10.0f)), doors);
		CHECK(doors.empty());
		GatherNavDoors(scene, AABB(glm::vec3(0.0f), glm::vec3(15.0f, 3.0f, 17.0f)), doors);
		CHECK(doors.size() == 1);
	}

	TEST_CASE("Queries see a door as the scene has it: shut it ends paths, walks and closest points, open or gone it is part of the floor")
	{
		DoorLevel level(BakeNavDoorLevel());
		Entity door = CreateNavDoor(level.Level);
		level.Start();
		INavigationQueries& navigation = level.Queries();
		std::vector<glm::vec3> points;
		UUID blocking = UUID::Null();

		// Shut, both ways: to the door, not to the spot by the wall nearest the goal.
		CHECK(navigation.FindPath(c_South, c_North, points, ~0u, &blocking) == NavPathStatus::Partial);
		CHECK(blocking == c_TestNavDoor);
		REQUIRE(points.size() >= 2);
		CHECK(std::abs(points.back().x - 16.0f) < 0.2f);
		CHECK(points.back().z < 15.8f);
		CHECK(points.back().z > 15.0f);
		CHECK(navigation.FindPath(c_North, c_South, points, ~0u, &blocking) == NavPathStatus::Partial);
		CHECK(blocking == c_TestNavDoor);
		CHECK(std::abs(points.back().x - 16.0f) < 0.2f);
		CHECK(points.back().z > 16.2f);
		CHECK(points.back().z < 17.0f);
		// A path that needs no door names none, and the island is behind no door.
		CHECK(navigation.FindPath(c_South, { 20.0f, 0.0f, 8.0f }, points, ~0u, &blocking) == NavPathStatus::Complete);
		CHECK(blocking == UUID::Null());
		CHECK(navigation.FindPath(c_South, { 45.0f, 0.0f, 5.0f }, points, ~0u, &blocking) == NavPathStatus::Partial);
		CHECK(blocking == UUID::Null());
		// A walk through the doorway, and the closest point to its middle.
		const std::optional<NavRaycastHit> hit = navigation.Raycast({ 16.0f, 0.0f, 12.0f }, { 16.0f, 0.0f, 20.0f });
		REQUIRE(hit);
		CHECK(hit->Position.z < 15.8f);
		const std::optional<glm::vec3> beside = navigation.FindClosestPoint({ 16.0f, 0.0f, 15.95f }, 2.0f);
		REQUIRE(beside);
		CHECK(std::abs(beside->z - 16.0f) > 0.2f);
		// Agents wait farther away when the door says so.
		door.GetComponent<NavDoorComponent>().WaitDistance = 1.0f;
		CHECK(navigation.FindPath(c_South, c_North, points, ~0u, &blocking) == NavPathStatus::Partial);
		CHECK(points.back().z < 14.8f);
		CHECK(points.back().z > 14.0f);

		// Open: at once, for the next query.
		SetOpen(door, true);
		CHECK(navigation.FindPath(c_South, c_North, points, ~0u, &blocking) == NavPathStatus::Complete);
		CHECK(blocking == UUID::Null());
		CHECK(PassesWallAt(points, 16.0f));
		CHECK_FALSE(navigation.Raycast({ 16.0f, 0.0f, 12.0f }, { 16.0f, 0.0f, 20.0f }));

		// Deactivated, without its component and destroyed it is no door any more.
		SetOpen(door, false);
		CHECK(navigation.FindPath(c_South, c_North, points) == NavPathStatus::Partial);
		door.SetActive(false);
		CHECK(navigation.FindPath(c_South, c_North, points) == NavPathStatus::Complete);
		door.SetActive(true);
		CHECK(navigation.FindPath(c_South, c_North, points) == NavPathStatus::Partial);
		door.RemoveComponent<NavDoorComponent>();
		CHECK(navigation.FindPath(c_South, c_North, points) == NavPathStatus::Complete);
		door.AddComponent<NavDoorComponent>();
		CHECK(navigation.FindPath(c_South, c_North, points) == NavPathStatus::Partial);
		level.Level.DestroyEntity(door);
		CHECK(navigation.FindPath(c_South, c_North, points) == NavPathStatus::Complete);
	}

	TEST_CASE("Paths go round a shut door through another doorway, and to the nearer door when both are shut")
	{
		DoorLevel level(BakeTwoDoorLevel());
		Entity first = CreateNavDoor(level.Level);
		Entity second = CreateNavDoor(level.Level, c_SecondDoor, { 24.0f, 1.05f, 16.0f });
		SetOpen(second, true);
		level.Start();
		INavigationQueries& navigation = level.Queries();
		std::vector<glm::vec3> points;
		UUID blocking = UUID(7);
		CHECK(navigation.FindPath(c_South, c_North, points, ~0u, &blocking) == NavPathStatus::Complete);
		CHECK(blocking == UUID::Null());
		CHECK(PassesWallAt(points, 24.0f));
		SetOpen(second, false);
		CHECK(navigation.FindPath(c_South, c_North, points, ~0u, &blocking) == NavPathStatus::Partial);
		CHECK(blocking == c_TestNavDoor);
		CHECK(navigation.FindPath({ 28.0f, 0.0f, 8.0f }, { 28.0f, 0.0f, 24.0f }, points, ~0u, &blocking) == NavPathStatus::Partial);
		CHECK(blocking == c_SecondDoor);
		SetOpen(first, true);
		CHECK(navigation.FindPath({ 28.0f, 0.0f, 8.0f }, { 28.0f, 0.0f, 24.0f }, points) == NavPathStatus::Complete);
		CHECK(PassesWallAt(points, 16.0f));
	}

	TEST_CASE("On ground with more polygons than a search visits, a shut room is still known by its door, from outside and from inside")
	{
		// 120 x 120 m of pillars, and in a corner a 6 x 6 m room with a doorway toward x.
		std::vector<StaticGeometryShape> shapes = { MakeNavFloor({ 0.0f, 0.0f }, { 120.0f, 120.0f }) };
		for (int z = 0; z < 36; z++)
		{
			for (int x = 0; x < 36; x++)
			{
				const glm::vec3 center(3.0f + 3.2f * static_cast<float>(x), 1.0f, 3.0f + 3.2f * static_cast<float>(z));
				if (center.x > 10.0f || center.z > 10.0f)
					shapes.push_back(MakeNavBox(center, { 0.5f, 1.0f, 0.5f }));
			}
		}
		shapes.push_back(MakeNavBox({ 4.0f, 1.5f, 7.0f }, { 4.0f, 1.5f, 0.2f }));
		shapes.push_back(MakeNavBox({ 7.8f, 1.5f, 1.25f }, { 0.2f, 1.5f, 1.25f }));
		shapes.push_back(MakeNavBox({ 7.8f, 1.5f, 5.4f }, { 0.2f, 1.5f, 1.7f }));
		const NavMeshBakeResult result = BakeNavMeshNow(std::move(shapes), {}, AABB(), {}, { MakeNavDoor(c_TestNavDoor, { 7.8f, 1.05f, 3.1f }, { 0.05f, 1.05f, 0.6f }) });
		REQUIRE(result.NavMesh);
		REQUIRE(result.NavMesh->GetPolygonCount() > 2 * NavMeshQuery::c_MaxSearchNodes);
		const Ref<NavMeshQuery> query = NavMeshQuery::Create(*result.NavMesh, nullptr);
		REQUIRE(query);
		REQUIRE(query->GetDoors().size() == 1);
		const glm::vec3 outside(14.5f, 0.0f, 3.0f);
		const glm::vec3 inside(4.0f, 0.0f, 4.0f);
		std::vector<glm::vec3> points;
		REQUIRE(query->FindPath(outside, inside, points, ~0u) == NavPathStatus::Complete);
		query->SetDoor(0, true, 0.0f);
		UUID door = UUID::Null();
		CHECK(query->FindPath(outside, inside, points, ~0u, &door) == NavPathStatus::Partial);
		CHECK(door == c_TestNavDoor);
		CHECK(points.back().x > 8.0f);
		CHECK(query->FindPath(inside, outside, points, ~0u, &door) == NavPathStatus::Partial);
		CHECK(door == c_TestNavDoor);
		CHECK(points.back().x < 7.6f);
	}

	TEST_CASE("An agent walks up to a shut door, waits and says at which, and walks on within half a second of its opening, both ways")
	{
		for (const bool controller : { false, true })
		{
			for (const bool north : { false, true })
			{
				CAPTURE(controller);
				CAPTURE(north);
				DoorLevel level(BakeNavDoorLevel());
				CreateStaticBox(level.Level, "Floor", { 16.0f, -0.25f, 16.0f }, { 14.0f, 0.25f, 14.0f });
				CreateStaticBox(level.Level, "Wall West", { 8.7f, 1.5f, 16.0f }, { 6.7f, 1.5f, 0.25f });
				CreateStaticBox(level.Level, "Wall East", { 23.3f, 1.5f, 16.0f }, { 6.7f, 1.5f, 0.25f });
				Entity door = CreateNavDoor(level.Level);
				door.AddComponent<BoxColliderComponent>().HalfExtents = { 0.58f, 1.03f, 0.05f };
				Entity agent = level.AddAgent(north ? c_North : c_South, controller ? NavAgentMovement::Auto : NavAgentMovement::Transform);
				if (controller)
					agent.AddComponent<CharacterControllerComponent>();
				level.Start();
				REQUIRE(level.Agents().SetDestination(agent, north ? c_South : c_North));
				StepScene(level.Level, 2);
				NavAgentState state = level.State(agent);
				CHECK(state.Status == NavAgentStatus::Moving);
				CHECK(state.Door == c_TestNavDoor);
				CHECK(glm::distance(state.Destination, north ? c_South : c_North) < 0.2f);
				CHECK(level.StepUntil(agent, NavAgentStatus::Waiting, 900) < 900);
				// It stands at the door, and the console of a longer wait stays the same.
				StepScene(level.Level, 300);
				state = level.State(agent);
				CHECK(state.Status == NavAgentStatus::Waiting);
				CHECK(state.Door == c_TestNavDoor);
				CHECK(state.HasDestination);
				CHECK(state.RemainingDistance == 0.0f);
				const glm::vec3 waited = GetWorldPosition(level.Level, agent);
				CHECK(glm::distance(glm::vec2(waited.x, waited.z), glm::vec2(16.0f, 16.0f)) < 1.0f);
				CHECK((waited.z > 16.0f) == north);

				SetOpen(door, true);
				door.RemoveComponent<BoxColliderComponent>(); // Its body is out of the way
				StepScene(level.Level, c_HalfSecond);
				state = level.State(agent);
				CHECK(state.Status == NavAgentStatus::Moving);
				CHECK(state.Door == UUID::Null());
				CHECK(glm::distance(GetWorldPosition(level.Level, agent), waited) > 0.2f);
				CHECK(level.StepUntil(agent, NavAgentStatus::Arrived, 900) < 900);
				CHECK((GetWorldPosition(level.Level, agent).z > 16.0f) != north);
			}
		}
	}

	TEST_CASE("Agents that queue at a shut door all wait, and all walk through once it opens")
	{
		for (const bool controller : { false, true })
		{
			CAPTURE(controller);
			DoorLevel level(BakeNavDoorLevel());
			CreateStaticBox(level.Level, "Floor", { 16.0f, -0.25f, 16.0f }, { 14.0f, 0.25f, 14.0f });
			CreateStaticBox(level.Level, "Wall West", { 8.7f, 1.5f, 16.0f }, { 6.7f, 1.5f, 0.25f });
			CreateStaticBox(level.Level, "Wall East", { 23.3f, 1.5f, 16.0f }, { 6.7f, 1.5f, 0.25f });
			Entity door = CreateNavDoor(level.Level);
			std::vector<Entity> agents;
			for (int index = 0; index < 5; index++)
			{
				agents.push_back(level.AddAgent({ 12.0f + 1.5f * static_cast<float>(index), 0.0f, 9.0f }, controller ? NavAgentMovement::Auto : NavAgentMovement::Transform));
				if (controller)
					agents.back().AddComponent<CharacterControllerComponent>();
			}
			level.Start();
			for (size_t index = 0; index < agents.size(); index++)
				REQUIRE(level.Agents().SetDestination(agents[index], { 12.0f + 1.5f * static_cast<float>(index), 0.0f, 24.0f }));
			StepScene(level.Level, 60 * 12);
			for (const Entity agent : agents)
			{
				const NavAgentState state = level.State(agent);
				CHECK(state.Status == NavAgentStatus::Waiting);
				CHECK(state.Door == c_TestNavDoor);
				CHECK(GetWorldPosition(level.Level, agent).z < 16.0f);
			}
			SetOpen(door, true);
			StepScene(level.Level, 2);
			for (const Entity agent : agents)
				CHECK(level.State(agent).Status == NavAgentStatus::Moving);
			StepScene(level.Level, 60 * 12);
			for (const Entity agent : agents)
			{
				CHECK(level.State(agent).Status == NavAgentStatus::Arrived);
				CHECK(GetWorldPosition(level.Level, agent).z > 23.0f);
			}
		}
	}

	TEST_CASE("A door that shuts before an agent sends it round through another, and one that opens gives it the shorter way")
	{
		DoorLevel level(BakeTwoDoorLevel());
		Entity first = CreateNavDoor(level.Level);
		SetOpen(first, true);
		Entity second = CreateNavDoor(level.Level, c_SecondDoor, { 24.0f, 1.05f, 16.0f });
		SetOpen(second, true);
		Entity agent = level.AddAgent(c_South);
		level.Start();
		REQUIRE(level.Agents().SetDestination(agent, c_North));
		StepScene(level.Level, 60);
		std::vector<glm::vec3> path;
		REQUIRE(level.Agents().GetPath(agent, path));
		CHECK(PassesWallAt(path, 16.0f));
		SetOpen(first, false);
		StepScene(level.Level, c_HalfSecond);
		CHECK(level.State(agent).Status == NavAgentStatus::Moving);
		CHECK(level.State(agent).Door == UUID::Null());
		REQUIRE(level.Agents().GetPath(agent, path));
		CHECK(PassesWallAt(path, 24.0f));
		SetOpen(first, true);
		StepScene(level.Level, c_HalfSecond);
		REQUIRE(level.Agents().GetPath(agent, path));
		CHECK(PassesWallAt(path, 16.0f));
		CHECK(level.StepUntil(agent, NavAgentStatus::Arrived, 1200) < 1200);
	}

	TEST_CASE("An agent follows a Target behind a shut door to the door, and stands back from one that swings toward it")
	{
		DoorLevel level(BakeNavDoorLevel());
		Entity door = CreateNavDoor(level.Level);
		door.GetComponent<NavDoorComponent>().WaitDistance = 1.0f;
		Entity target = level.Level.CreateEntity("Target");
		target.GetTransform().Translation = c_North;
		target.MarkModified<TransformComponent>();
		// Right at the door: it steps back to wait.
		Entity agent = level.AddAgent({ 16.0f, 0.0f, 15.5f });
		agent.GetComponent<NavAgentComponent>().Target = target.GetUUID();
		level.Start();
		StepScene(level.Level, 120);
		CHECK(level.State(agent).Status == NavAgentStatus::Waiting);
		CHECK(level.State(agent).Door == c_TestNavDoor);
		CHECK(GetWorldPosition(level.Level, agent).z < 14.95f);
		// The Target walks about behind the door: the agent plans anew and goes on waiting, where it is.
		const glm::vec3 waited = GetWorldPosition(level.Level, agent);
		target.GetTransform().Translation = { 20.0f, 0.0f, 24.0f };
		target.MarkModified<TransformComponent>();
		StepScene(level.Level, 30);
		CHECK(level.State(agent).Status == NavAgentStatus::Waiting);
		CHECK(glm::distance(GetWorldPosition(level.Level, agent), waited) < 0.3f);
		// The Target comes to the agent's side: no door is in the way any more.
		target.GetTransform().Translation = { 8.0f, 0.0f, 10.0f };
		target.MarkModified<TransformComponent>();
		CHECK(level.StepUntil(agent, NavAgentStatus::Arrived, 900) < 900);
		CHECK(level.State(agent).Door == UUID::Null());
	}

	TEST_CASE("A waiting agent that is stopped, sent elsewhere, warped or teleported leaves the door; a mesh baked anew asks again")
	{
		DoorLevel level(BakeNavDoorLevel());
		Entity door = CreateNavDoor(level.Level);
		Entity agent = level.AddAgent({ 14.0f, 0.0f, 13.0f });
		level.Start();
		REQUIRE(level.Agents().SetDestination(agent, c_North));
		REQUIRE(level.StepUntil(agent, NavAgentStatus::Waiting, 600) < 600);

		REQUIRE(level.Agents().Stop(agent));
		CHECK(level.State(agent).Door == UUID::Null());
		SetOpen(door, true);
		StepScene(level.Level, c_HalfSecond);
		CHECK(level.State(agent).Status == NavAgentStatus::Stopped);
		SetOpen(door, false);
		REQUIRE(level.Agents().Resume(agent));
		REQUIRE(level.StepUntil(agent, NavAgentStatus::Waiting, 600) < 600);

		REQUIRE(level.Agents().SetDestination(agent, { 12.0f, 0.0f, 12.0f }));
		CHECK(level.State(agent).Door == UUID::Null());
		REQUIRE(level.StepUntil(agent, NavAgentStatus::Arrived, 600) < 600);

		REQUIRE(level.Agents().SetDestination(agent, c_North));
		REQUIRE(level.StepUntil(agent, NavAgentStatus::Waiting, 600) < 600);
		// Warped to the far side of the door it is there already.
		REQUIRE(level.Agents().Warp(agent, { 10.0f, 0.0f, 24.0f }));
		CHECK(level.State(agent).Door == UUID::Null());
		REQUIRE(level.StepUntil(agent, NavAgentStatus::Arrived, 600) < 600);

		REQUIRE(level.Agents().SetDestination(agent, c_South));
		REQUIRE(level.StepUntil(agent, NavAgentStatus::Waiting, 900) < 900);
		CHECK(GetWorldPosition(level.Level, agent).z > 16.0f);
		agent.GetTransform().Translation = { 12.0f, 0.0f, 12.0f };
		agent.MarkModified<TransformComponent>();
		REQUIRE(level.StepUntil(agent, NavAgentStatus::Arrived, 600) < 600);

		// The crowd is made anew on a mesh that knows no door there: the way is free.
		REQUIRE(level.Agents().SetDestination(agent, c_North));
		REQUIRE(level.StepUntil(agent, NavAgentStatus::Waiting, 600) < 600);
		REQUIRE(level.Assets.Manager->ReplaceLoadedAsset(c_TestNavMeshHandle, BakeNavWalledLevel()));
		StepScene(level.Level, c_HalfSecond);
		CHECK(level.State(agent).Status == NavAgentStatus::Moving);
		CHECK(level.State(agent).Door == UUID::Null());
	}

	TEST_CASE("A door that shuts around an agent puts it beside its ground at once, from where it goes on")
	{
		// Just before the middle of the doorway and just past it.
		for (const float at : { 15.9f, 16.1f })
		{
			CAPTURE(at);
			DoorLevel level(BakeNavDoorLevel());
			Entity door = CreateNavDoor(level.Level);
			SetOpen(door, true);
			Entity agent = level.AddAgent({ 16.0f, 0.0f, 12.0f });
			level.Start();
			REQUIRE(level.Agents().SetDestination(agent, { 16.0f, 0.0f, 22.0f }));
			uint32_t steps = 0;
			for (; steps < 300 && GetWorldPosition(level.Level, agent).z < at; steps++)
				StepScene(level.Level, 1);
			REQUIRE(steps < 300);
			const glm::vec3 before = GetWorldPosition(level.Level, agent);
			SetOpen(door, false);
			StepScene(level.Level, 2);
			// Off the door's ground, which reaches 0.35 m from its middle, and no farther than that takes.
			const glm::vec3 after = GetWorldPosition(level.Level, agent);
			CHECK(std::abs(after.z - 16.0f) > 0.3f);
			CHECK(glm::distance(before, after) < 0.7f);
			const bool through = after.z > 16.0f;
			CHECK(level.StepUntil(agent, through ? NavAgentStatus::Arrived : NavAgentStatus::Waiting, 600) < 600);
			CHECK((GetWorldPosition(level.Level, agent).z > 16.0f) == through);
			SetOpen(door, true);
			CHECK(level.StepUntil(agent, NavAgentStatus::Arrived, 600) < 600);
		}
	}

	TEST_CASE("A door elsewhere that shuts and opens again and again changes nothing for agents whose way needs none")
	{
		// The same walk twice, once beside a door that flaps: step for step at the same place, never planning anew.
		const Ref<NavMeshAsset> navMesh = BakeTwoDoorLevel();
		std::vector<glm::vec3> calm;
		for (const bool flaps : { false, true })
		{
			CAPTURE(flaps);
			DoorLevel level(navMesh);
			SetOpen(CreateNavDoor(level.Level), true);
			Entity elsewhere = CreateNavDoor(level.Level, c_SecondDoor, { 24.0f, 1.05f, 16.0f });
			SetOpen(elsewhere, true);
			Entity agent = level.AddAgent(c_South);
			level.Start();
			REQUIRE(level.Agents().SetDestination(agent, c_North));
			StepScene(level.Level, 30);
			REQUIRE(level.State(agent).Status == NavAgentStatus::Moving);
			for (size_t step = 0; step < 240; step++)
			{
				if (flaps && step % 5 == 0)
					SetOpen(elsewhere, step % 10 != 0);
				StepScene(level.Level, 1);
				const glm::vec3 position = GetWorldPosition(level.Level, agent);
				if (!flaps)
				{
					calm.push_back(position);
					continue;
				}
				REQUIRE(level.State(agent).Status != NavAgentStatus::Pending);
				REQUIRE(glm::distance(position, calm[step]) < 1.0e-4f);
			}
		}
	}

	TEST_CASE("An agent whose way crosses a door that shuts keeps walking while it plans the way round")
	{
		DoorLevel level(BakeTwoDoorLevel());
		Entity first = CreateNavDoor(level.Level);
		SetOpen(first, true);
		SetOpen(CreateNavDoor(level.Level, c_SecondDoor, { 24.0f, 1.05f, 16.0f }), true);
		Entity agent = level.AddAgent(c_South);
		level.Start();
		REQUIRE(level.Agents().SetDestination(agent, c_North));
		StepScene(level.Level, 60);
		for (const bool open : { false, true, false })
		{
			SetOpen(first, open);
			for (uint32_t step = 0; step < 20; step++)
			{
				const glm::vec3 before = GetWorldPosition(level.Level, agent);
				StepScene(level.Level, 1);
				CHECK(level.State(agent).Status == NavAgentStatus::Moving);
				CHECK(glm::distance(GetWorldPosition(level.Level, agent), before) > 0.02f);
			}
			std::vector<glm::vec3> path;
			REQUIRE(level.Agents().GetPath(agent, path));
			CHECK(PassesWallAt(path, open ? 16.0f : 24.0f));
		}
	}

	TEST_CASE("An agent that gave up tries again once a door opens")
	{
		DoorLevel level(BakeTwoDoorLevel());
		CreateStaticBox(level.Level, "Floor", { 16.0f, -0.25f, 16.0f }, { 14.0f, 0.25f, 14.0f });
		// A crate the mesh does not know stands in the first doorway, whose door is open; the second is shut.
		CreateStaticBox(level.Level, "Crate", { 16.0f, 0.5f, 16.0f }, { 0.7f, 0.5f, 0.3f });
		Entity first = CreateNavDoor(level.Level);
		SetOpen(first, true);
		Entity second = CreateNavDoor(level.Level, c_SecondDoor, { 24.0f, 1.05f, 16.0f });
		Entity agent = level.AddAgent({ 16.0f, 0.0f, 13.0f }, NavAgentMovement::Auto);
		agent.AddComponent<CharacterControllerComponent>();
		level.Start();
		REQUIRE(level.Agents().SetDestination(agent, { 16.0f, 0.0f, 22.0f }));
		REQUIRE(level.StepUntil(agent, NavAgentStatus::NoPath, 2400) < 2400);
		StepScene(level.Level, 60);
		CHECK(level.State(agent).Status == NavAgentStatus::NoPath);
		SetOpen(first, false);
		SetOpen(second, true);
		CHECK(level.StepUntil(agent, NavAgentStatus::Arrived, 1200) < 1200);
	}

	TEST_CASE("Agents wait WaitDistance in front of the door's own side, or as far from it as there is room")
	{
		// A 3.6 m door between walls, with a pillar right before its middle: agents wait beside the pillar, off the door's middle.
		const std::vector<StaticGeometryShape> shapes = { MakeNavFloor({ 0.0f, 0.0f }, { 20.0f, 20.0f }), MakeNavBox({ 4.1f, 1.5f, 10.0f }, { 4.1f, 1.5f, 0.1f }),
			MakeNavBox({ 15.9f, 1.5f, 10.0f }, { 4.1f, 1.5f, 0.1f }), MakeNavBox({ 10.0f, 1.5f, 9.1f }, { 0.4f, 1.5f, 0.4f }),
			// Beyond the door only 1 m to the next wall.
			MakeNavBox({ 10.0f, 1.5f, 11.4f }, { 10.0f, 1.5f, 0.1f }) };
		const NavMeshBakeResult result = BakeNavMeshNow(shapes, {}, AABB(), {}, { MakeNavDoor(c_TestNavDoor, { 10.0f, 1.05f, 10.0f }, { 1.8f, 1.05f, 0.05f }) });
		REQUIRE(result.NavMesh);
		const Ref<NavMeshQuery> query = NavMeshQuery::Create(*result.NavMesh, nullptr);
		REQUIRE(query);
		std::vector<glm::vec3> points;
		const glm::vec3 near(3.0f, 0.0f, 4.0f);
		const glm::vec3 beyond(3.0f, 0.0f, 10.8f);
		for (const float distance : { 0.5f, 1.0f, 2.5f })
		{
			CAPTURE(distance);
			query->SetDoor(0, true, distance);
			REQUIRE(query->FindPath(near, beyond, points, ~0u) == NavPathStatus::Partial);
			// The door's ground reaches 0.35 m from its middle plane.
			CHECK(points.back().z == doctest::Approx(10.0f - 0.35f - distance).epsilon(0.02));
			CHECK(std::abs(points.back().x - 10.0f) > 0.5f);
			CHECK(std::abs(points.back().x - 10.0f) < 1.8f);
		}
		for (const float distance : { 3.0f, NavDoorComponent::c_MaxWaitDistance })
		{
			CAPTURE(distance);
			query->SetDoor(0, true, distance);
			// On the mesh, on the side it came from, up to the wall.
			REQUIRE(query->FindPath(beyond, near, points, ~0u) == NavPathStatus::Partial);
			CHECK(points.back().z > 10.6f);
			CHECK(points.back().z < 11.1f);
			REQUIRE(query->FindClosestPoint(points.back(), 0.2f));
			REQUIRE(query->FindPath(near, beyond, points, ~0u) == NavPathStatus::Partial);
			CHECK(points.back().z < 7.0f);
			CHECK(points.back().z > 0.0f);
		}
	}

	TEST_CASE("Agents at a shut door step back when its WaitDistance grows, and up again when it shrinks")
	{
		DoorLevel level(BakeNavDoorLevel());
		Entity door = CreateNavDoor(level.Level);
		Entity agent = level.AddAgent({ 16.0f, 0.0f, 13.0f });
		level.Start();
		REQUIRE(level.Agents().SetDestination(agent, { 16.0f, 0.0f, 22.0f }));
		REQUIRE(level.StepUntil(agent, NavAgentStatus::Waiting, 600) < 600);
		const float close = GetWorldPosition(level.Level, agent).z;
		CHECK(close > 15.1f);
		for (const float distance : { 1.5f, 0.0f })
		{
			door.GetComponent<NavDoorComponent>().WaitDistance = distance;
			door.MarkModified<NavDoorComponent>();
			StepScene(level.Level, 2);
			CHECK(level.StepUntil(agent, NavAgentStatus::Waiting, 300) < 300);
			CHECK(level.State(agent).Door == c_TestNavDoor);
			const float z = GetWorldPosition(level.Level, agent).z;
			if (distance > 0.0f)
				CHECK(z < close - 0.8f);
			else
				CHECK(z > close - 0.3f);
		}
	}

	TEST_CASE("An agent waits at the same place in front of a door whether its Target has a body or not")
	{
		std::array<float, 2> waited {};
		for (const bool character : { false, true })
		{
			DoorLevel level(BakeNavDoorLevel());
			CreateStaticBox(level.Level, "Floor", { 16.0f, -0.25f, 16.0f }, { 14.0f, 0.25f, 14.0f });
			CreateNavDoor(level.Level);
			Entity target = level.Level.CreateEntity("Player");
			target.GetTransform().Translation = { 16.0f, 0.0f, 18.0f };
			target.MarkModified<TransformComponent>();
			if (character)
				target.AddComponent<CharacterControllerComponent>();
			Entity agent = level.AddAgent({ 16.0f, 0.0f, 11.0f });
			agent.GetComponent<NavAgentComponent>().Target = target.GetUUID();
			level.Start();
			REQUIRE(level.StepUntil(agent, NavAgentStatus::Waiting, 600) < 600);
			waited[character ? 1 : 0] = GetWorldPosition(level.Level, agent).z;
		}
		CHECK(waited[0] > 15.1f);
		CHECK(waited[1] == doctest::Approx(waited[0]).epsilon(0.001));
	}

	TEST_CASE("Agents that follow a character walking about behind a shut door all wait, steadily, and walk on when it opens")
	{
		DoorLevel level(BakeNavDoorLevel());
		CreateStaticBox(level.Level, "Floor", { 16.0f, -0.25f, 16.0f }, { 14.0f, 0.25f, 14.0f });
		Entity door = CreateNavDoor(level.Level);
		Entity target = level.Level.CreateEntity("Player");
		target.GetTransform().Translation = { 10.0f, 0.0f, 22.0f };
		target.MarkModified<TransformComponent>();
		target.AddComponent<CharacterControllerComponent>();
		std::vector<Entity> agents;
		for (int index = 0; index < 3; index++)
		{
			agents.push_back(level.AddAgent({ 14.5f + 1.5f * static_cast<float>(index), 0.0f, 11.0f }));
			agents.back().GetComponent<NavAgentComponent>().Target = target.GetUUID();
		}
		level.Start();
		// 3.6 m/s to and fro.
		uint32_t steps = 0;
		const auto walk = [&](uint32_t count, const auto& check)
		{
			for (uint32_t step = 0; step < count; step++, steps++)
			{
				const float phase = static_cast<float>(steps % 400) * 0.06f;
				REQUIRE(level.Level.GetService<ICharacterControl>()->TeleportCharacter(target, { 10.0f + (phase < 12.0f ? phase : 24.0f - phase), 0.0f, 22.0f }));
				StepScene(level.Level, 1);
				check();
			}
		};
		walk(60 * 8, []() {});
		float nearest = 0.0f;
		for (const Entity agent : agents)
			nearest = std::max(nearest, GetWorldPosition(level.Level, agent).z);
		CHECK(nearest > 15.2f);
		walk(60 * 4, [&]()
		{
			for (const Entity agent : agents)
			{
				REQUIRE(level.State(agent).Status == NavAgentStatus::Waiting);
				REQUIRE(level.State(agent).Door == c_TestNavDoor);
			}
		});
		SetOpen(door, true);
		walk(c_HalfSecond, []() {});
		for (const Entity agent : agents)
			CHECK(level.State(agent).Status == NavAgentStatus::Moving);
	}

	TEST_CASE("A script that sends a waiting agent behind the door again and again sees it wait")
	{
		DoorLevel level(BakeNavDoorLevel());
		CreateNavDoor(level.Level);
		Entity agent = level.AddAgent({ 16.0f, 0.0f, 13.0f });
		level.Start();
		REQUIRE(level.Agents().SetDestination(agent, c_North));
		REQUIRE(level.StepUntil(agent, NavAgentStatus::Waiting, 600) < 600);
		for (uint32_t step = 0; step < 120; step++)
		{
			if (step % 12 == 0)
				REQUIRE(level.Agents().SetDestination(agent, { 8.0f + 0.05f * static_cast<float>(step), 0.0f, 24.0f }));
			REQUIRE(level.State(agent).Status == NavAgentStatus::Waiting);
			REQUIRE(level.State(agent).Door == c_TestNavDoor);
			StepScene(level.Level, 1);
		}
	}

	TEST_CASE("Many agents behind several shut doors all learn which, a few searches a step")
	{
		DoorLevel level(BakeTwoDoorLevel());
		CreateNavDoor(level.Level);
		CreateNavDoor(level.Level, c_SecondDoor, { 24.0f, 1.05f, 16.0f });
		std::vector<Entity> agents;
		for (int index = 0; index < 24; index++)
			agents.push_back(level.AddAgent({ 4.0f + 1.0f * static_cast<float>(index), 0.0f, 6.0f }));
		level.Start();
		for (const Entity agent : agents)
		{
			const glm::vec3 position = GetWorldPosition(level.Level, agent);
			REQUIRE(level.Agents().SetDestination(agent, { position.x, 0.0f, 26.0f }));
		}
		const auto countKnown = [&]()
		{
			return std::count_if(agents.begin(), agents.end(), [&](Entity agent) { return level.State(agent).Door.IsValid(); });
		};
		StepScene(level.Level, 1);
		CHECK(countKnown() == NavAgentCrowd::c_MaxStepSearches);
		StepScene(level.Level, 24 / NavAgentCrowd::c_MaxStepSearches);
		CHECK(countKnown() == 24);
		CHECK(level.State(agents.front()).Door == c_TestNavDoor);
		CHECK(level.State(agents.back()).Door == c_SecondDoor);
	}

	TEST_CASE("Which door is in the way is known without a search where one alone leads on, and behind several in a row")
	{
		// Three rooms along x, a door between each two: from the first to the last, the first door counts.
		std::vector<StaticGeometryShape> shapes = { MakeNavFloor({ 0.0f, 0.0f }, { 18.0f, 6.0f }) };
		std::vector<NavDoorShape> doors;
		for (int wall = 0; wall < 2; wall++)
		{
			const float x = 6.0f + 6.0f * static_cast<float>(wall);
			shapes.push_back(MakeNavBox({ x, 1.5f, 1.2f }, { 0.1f, 1.5f, 1.2f }));
			shapes.push_back(MakeNavBox({ x, 1.5f, 4.8f }, { 0.1f, 1.5f, 1.2f }));
			doors.push_back(MakeNavDoor(wall == 0 ? c_TestNavDoor : c_SecondDoor, { x, 1.05f, 3.0f }, { 0.05f, 1.05f, 0.6f }));
		}
		const NavMeshBakeResult result = BakeNavMeshNow(std::move(shapes), {}, AABB(), {}, std::move(doors));
		REQUIRE(result.NavMesh);
		DoorLevel level(result.NavMesh);
		Entity first = CreateNavDoor(level.Level, c_TestNavDoor, { 6.0f, 1.05f, 3.0f });
		CreateNavDoor(level.Level, c_SecondDoor, { 12.0f, 1.05f, 3.0f });
		std::vector<Entity> agents;
		for (int index = 0; index < 8; index++)
			agents.push_back(level.AddAgent({ 1.0f + 0.5f * static_cast<float>(index), 0.0f, 1.0f }));
		level.Start();
		INavigationQueries& navigation = level.Queries();
		const glm::vec3 west(3.0f, 0.0f, 3.0f);
		const glm::vec3 middle(9.0f, 0.0f, 3.0f);
		const glm::vec3 east(15.0f, 0.0f, 3.0f);
		std::vector<glm::vec3> points;
		UUID door = UUID::Null();
		CHECK(navigation.FindPath(west, east, points, ~0u, &door) == NavPathStatus::Partial);
		CHECK(door == c_TestNavDoor);
		CHECK(points.back().x < 6.0f);
		CHECK(navigation.FindPath(east, west, points, ~0u, &door) == NavPathStatus::Partial);
		CHECK(door == c_SecondDoor);
		CHECK(navigation.FindPath(middle, west, points, ~0u, &door) == NavPathStatus::Partial);
		CHECK(door == c_TestNavDoor);
		// More agents than a step has searches know it at once.
		for (const Entity agent : agents)
			REQUIRE(level.Agents().SetDestination(agent, east));
		StepScene(level.Level, 1);
		for (const Entity agent : agents)
			CHECK(level.State(agent).Door == c_TestNavDoor);
		SetOpen(first, true);
		StepScene(level.Level, 1);
		for (const Entity agent : agents)
			CHECK(level.State(agent).Door == c_SecondDoor);
		CHECK(navigation.FindPath(west, east, points, ~0u, &door) == NavPathStatus::Partial);
		CHECK(door == c_SecondDoor);
	}

	TEST_CASE("A door marks its own storey only, and two that overlap share the doorway")
	{
		// The doorway's level with a floor of its own 3 m above it.
		std::vector<StaticGeometryShape> storeys = MakeNavWalledLevel();
		storeys.push_back(MakeNavFloor({ 2.0f, 2.0f }, { 30.0f, 30.0f }, 3.3f));
		const NavMeshBakeResult house = BakeNavMeshNow(std::move(storeys), {}, AABB(), {}, { MakeNavDoor(c_TestNavDoor, { 16.0f, 1.05f, 16.0f }, { 0.6f, 1.05f, 0.05f }) });
		REQUIRE(house.NavMesh);
		CHECK(house.NavMesh->CountDoorPolygons(c_TestNavDoor) > 0);
		const Ref<NavMeshQuery> upstairs = NavMeshQuery::Create(*house.NavMesh, nullptr);
		REQUIRE(upstairs);
		REQUIRE(upstairs->GetDoors().size() == 1);
		CHECK(upstairs->GetDoors()[0].Center.y < 0.5f);
		upstairs->SetDoor(0, true, 0.0f);
		std::vector<glm::vec3> points;
		CHECK(upstairs->FindPath({ 16.0f, 3.3f, 12.0f }, { 16.0f, 3.3f, 20.0f }, points, ~0u) == NavPathStatus::Complete);
		CHECK(upstairs->FindPath({ 16.0f, 0.0f, 12.0f }, { 16.0f, 0.0f, 20.0f }, points, ~0u) == NavPathStatus::Partial);

		// Two leaves in a 2.4 m doorway, which overlap in its middle: both shut nobody passes, one open is a way.
		const std::vector<StaticGeometryShape> shapes = { MakeNavFloor({ 0.0f, 0.0f }, { 20.0f, 20.0f }), MakeNavBox({ 4.4f, 1.5f, 10.0f }, { 4.4f, 1.5f, 0.1f }),
			MakeNavBox({ 15.6f, 1.5f, 10.0f }, { 4.4f, 1.5f, 0.1f }) };
		const NavMeshBakeResult leaves = BakeNavMeshNow(shapes, {}, AABB(), {}, { MakeNavDoor(c_TestNavDoor, { 9.4f, 1.05f, 10.0f }, { 0.65f, 1.05f, 0.05f }),
			MakeNavDoor(c_SecondDoor, { 10.6f, 1.05f, 10.0f }, { 0.65f, 1.05f, 0.05f }) });
		REQUIRE(leaves.NavMesh);
		const Ref<NavMeshQuery> query = NavMeshQuery::Create(*leaves.NavMesh, nullptr);
		REQUIRE(query);
		REQUIRE(query->GetDoors().size() == 2);
		query->SetDoor(0, true, 0.0f);
		query->SetDoor(1, true, 0.0f);
		CHECK(query->FindPath({ 10.0f, 0.0f, 6.0f }, { 10.0f, 0.0f, 14.0f }, points, ~0u) == NavPathStatus::Partial);
		query->SetDoor(0, false, 0.0f);
		CHECK(query->FindPath({ 10.0f, 0.0f, 6.0f }, { 10.0f, 0.0f, 14.0f }, points, ~0u) == NavPathStatus::Complete);
	}

	TEST_CASE("A bake keeps where each door stood and what was under it")
	{
		const auto groundOf = [](std::vector<StaticGeometryShape> shapes, const NavDoorShape& door)
		{
			const NavMeshBakeResult result = BakeNavMeshNow(std::move(shapes), {}, AABB(), {}, { door });
			REQUIRE(result.NavMesh);
			REQUIRE(result.NavMesh->Doors.size() == 1);
			const NavBakedDoor& baked = result.NavMesh->Doors[0];
			CHECK(baked.ID == c_TestNavDoor);
			CHECK((baked.Ground == NavDoorGround::Marked || baked.Ground == NavDoorGround::Beside) == (result.NavMesh->CountDoorPolygons(c_TestNavDoor) > 0));
			return baked.Ground;
		};
		CHECK(groundOf(MakeNavWalledLevel(), MakeNavDoor(c_TestNavDoor, { 16.0f, 1.05f, 16.0f }, { 0.6f, 1.05f, 0.05f })) == NavDoorGround::Marked);
		CHECK(groundOf(MakeNavWalledLevel(), MakeNavDoor(c_TestNavDoor, { 16.0f, 6.0f, 16.0f }, { 0.6f, 1.05f, 0.05f })) == NavDoorGround::OtherHeight);
		CHECK(groundOf(MakeNavWalledLevel(), MakeNavDoor(c_TestNavDoor, { 35.0f, 1.05f, 16.0f }, { 0.6f, 1.05f, 0.05f })) == NavDoorGround::None);
		CHECK(groundOf(MakeNavWalledLevel(), MakeNavDoor(c_TestNavDoor, { 8.0f, 1.05f, 16.0f }, { 0.6f, 1.05f, 0.05f })) == NavDoorGround::Blocked);
		// The door's own collider, baked as a wall.
		std::vector<StaticGeometryShape> walled = MakeNavWalledLevel();
		walled.push_back(MakeNavBox({ 16.0f, 1.05f, 16.0f }, { 0.6f, 1.05f, 0.05f }));
		CHECK(groundOf(std::move(walled), MakeNavDoor(c_TestNavDoor, { 16.0f, 1.05f, 16.0f }, { 0.6f, 1.05f, 0.05f })) == NavDoorGround::Blocked);
		// Hinged at its origin, half the box in the wall of a 1.8 m doorway: agents pass the other half. Moved over, it shuts it,
		// and a second doorway far off is no way beside it.
		const std::vector<StaticGeometryShape> wide = { MakeNavFloor({ 0.0f, 0.0f }, { 30.0f, 20.0f }), MakeNavBox({ 4.55f, 1.5f, 10.0f }, { 4.55f, 1.5f, 0.1f }),
			MakeNavBox({ 16.0f, 1.5f, 10.0f }, { 5.1f, 1.5f, 0.1f }), MakeNavBox({ 26.3f, 1.5f, 10.0f }, { 3.7f, 1.5f, 0.1f }) };
		CHECK(groundOf(wide, MakeNavDoor(c_TestNavDoor, { 9.1f, 1.05f, 10.0f }, { 0.5f, 1.05f, 0.05f })) == NavDoorGround::Beside);
		CHECK(groundOf(wide, MakeNavDoor(c_TestNavDoor, { 10.0f, 1.05f, 10.0f }, { 0.9f, 1.05f, 0.05f })) == NavDoorGround::Marked);

		// Too many in one tile: the last by ID are left out, and say why.
		std::vector<NavDoorShape> many;
		for (uint32_t index = 0; index < c_NavMaxDoorsPerTile + 2; index++)
			many.push_back(MakeNavDoor(UUID(100 + index), { 4.0f + 2.5f * static_cast<float>(index % 9), 1.0f, 3.5f + 1.5f * static_cast<float>(index / 9) }, { 0.4f, 1.0f, 0.05f }));
		const NavMeshBakeResult crowded = BakeNavMeshNow({ MakeNavFloor({ 2.0f, 2.0f }, { 28.0f, 28.0f }) }, {}, AABB(), {}, std::move(many));
		REQUIRE(crowded.NavMesh);
		REQUIRE(crowded.NavMesh->Doors.size() == c_NavMaxDoorsPerTile + 2);
		CHECK(crowded.NavMesh->Doors[c_NavMaxDoorsPerTile - 1].Ground != NavDoorGround::TooMany);
		CHECK(crowded.NavMesh->Doors[c_NavMaxDoorsPerTile].Ground == NavDoorGround::TooMany);
		CHECK(crowded.NavMesh->Doors[c_NavMaxDoorsPerTile + 1].Ground == NavDoorGround::TooMany);
	}

	TEST_CASE("The gizmos of the Navigation components: a door's box in the color of its state, crossed out while it is shut")
	{
		Scene scene("Gizmos");
		SceneGizmoSettings settings;
		settings.Lights = false;
		settings.Cameras = false;
		DebugDraw debugDraw;
		// How many lines of a color, and the bounds of all.
		AABB bounds;
		const auto draw = [&](const glm::vec4& color)
		{
			scene.UpdateWorldTransforms();
			debugDraw.Clear();
			DrawSceneGizmos(debugDraw, scene, settings);
			bounds = AABB();
			size_t count = 0;
			for (const auto& vertex : debugDraw.GetLines(DebugDrawDepth::Tested))
			{
				bounds.Expand(vertex.Position);
				count += vertex.Color == DebugDraw::PackColor(color) ? 1 : 0;
			}
			CHECK(count == debugDraw.GetLines(DebugDrawDepth::Tested).size());
			return count / 2;
		};
		Entity door = CreateNavDoor(scene);
		door.GetComponent<NavDoorComponent>().Offset = { 0.5f, 0.0f, 0.0f };
		CHECK(draw(settings.ShutColor) == 12 + 2);
		CHECK(glm::distance(bounds.Min, glm::vec3(15.9f, 0.0f, 15.95f)) < 1.0e-4f);
		CHECK(glm::distance(bounds.Max, glm::vec3(17.1f, 2.1f, 16.05f)) < 1.0e-4f);
		// The box is inside the door's panel and its frame, which hide all of it: drawn again on top.
		const std::span<const DebugLineVertex> onTop = debugDraw.GetLines(DebugDrawDepth::OnTop);
		REQUIRE(onTop.size() == 2 * (12 + 2));
		CHECK(onTop.front().Color == DebugDraw::PackColor(glm::vec4(glm::vec3(settings.ShutColor), settings.PassageHiddenAlpha)));
		SetOpen(door, true);
		CHECK(draw(settings.OpenColor) == 12);
		door.GetComponent<NavDoorComponent>().Size.y = std::numeric_limits<float>::quiet_NaN();
		CHECK(draw(settings.OpenColor) == 0);
		scene.DestroyEntity(door);

		Entity surface = CreateNavSurface(scene, AssetHandle::Null());
		surface.GetComponent<NavMeshSurfaceComponent>().UseBounds = true;
		surface.GetComponent<NavMeshSurfaceComponent>().BoundsSize = { 4.0f, 2.0f, 6.0f };
		CHECK(draw(settings.ColliderColor) == 12);
		CHECK(debugDraw.GetLines(DebugDrawDepth::OnTop).empty());
		CHECK(glm::distance(bounds.GetSize(), glm::vec3(4.0f, 2.0f, 6.0f)) < 1.0e-4f);
		scene.DestroyEntity(surface);
		Entity agent = scene.CreateEntity("Agent");
		agent.AddComponent<NavAgentComponent>();
		CHECK(draw(settings.ColliderColor) > 12);
		CHECK(glm::distance(bounds.GetSize(), glm::vec3(0.6f, 1.8f, 0.6f)) < 1.0e-3f);
	}

	TEST_CASE("A door's own colliders are no walls; its frame's are")
	{
		Scene scene("Own colliders");
		Entity door = CreateNavDoor(scene);
		door.GetTransform().Scale = { 1.0f, 1.0f, 0.5f };
		door.MarkModified<TransformComponent>();
		Entity handle = scene.CreateEntity("Handle");
		REQUIRE(scene.SetParent(handle, door));
		Entity other = scene.CreateEntity("Other");
		const auto shapeOf = [](Entity entity, const glm::vec3& center, const glm::vec3& halfExtents)
		{
			StaticGeometryShape shape = MakeNavBox(center, halfExtents);
			shape.Entity = entity.GetUUID();
			return shape;
		};
		std::vector<NavDoorShape> doors;
		GatherNavDoors(scene, AABB(), doors);
		REQUIRE(doors.size() == 1);
		std::vector<StaticGeometryShape> shapes = {
			shapeOf(door, { 16.0f, 1.05f, 16.0f }, { 0.6f, 1.05f, 0.05f }),    // The panel
			shapeOf(handle, { 16.4f, 1.0f, 16.0f }, { 0.05f, 0.05f, 0.2f }),   // Sticks out of it
			shapeOf(handle, { 15.35f, 1.05f, 16.0f }, { 0.1f, 1.05f, 0.05f }), // A jamb, past the box
			shapeOf(handle, { 16.0f, 1.05f, 18.0f }, { 0.3f, 1.05f, 0.05f }),  // Behind it
			shapeOf(other, { 16.0f, 1.05f, 16.0f }, { 0.3f, 1.05f, 0.05f }) };
		LeaveOutNavDoors(scene, doors, shapes);
		REQUIRE(shapes.size() == 3);
		CHECK(shapes[0].World[3].x == 15.35f);
		CHECK(shapes[1].World[3].z == 18.0f);
		CHECK(shapes[2].Entity == other.GetUUID());
	}
}
