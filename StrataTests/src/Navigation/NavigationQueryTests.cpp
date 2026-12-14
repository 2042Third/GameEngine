#include <doctest/doctest.h>

#include "Navigation/NavigationTestUtils.h"
#include "Strata/Core/Log.h"
#include "Strata/Navigation/NavMeshQuery.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Navigation/NavigationSystem.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"
#include "TestHelpers.h"

#include <chrono>
#include <cmath>
#include <limits>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	INavigationQueries& StartNavigation(Scene& scene)
	{
		scene.OnRuntimeStart(SceneRuntimeMode::Play);
		INavigationQueries* queries = scene.GetService<INavigationQueries>();
		REQUIRE(queries);
		return *queries;
	}

	float PathLength(const std::vector<glm::vec3>& points)
	{
		float length = 0.0f;
		for (size_t index = 1; index < points.size(); index++)
			length += glm::distance(points[index - 1], points[index]);
		return length;
	}

}

TEST_SUITE("Navigation.Queries")
{
	TEST_CASE("Paths go straight, round a wall through its door, end short of what cannot be reached and fail off the mesh")
	{
		ScopedNavMeshPack assets(*BakeNavWalledLevel());
		REQUIRE(assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
		Scene scene("Queries");
		CreateNavSurface(scene, c_TestNavMeshHandle);
		INavigationQueries& navigation = StartNavigation(scene);
		std::vector<glm::vec3> points;

		CHECK(navigation.FindPath({ 8.0f, 0.0f, 8.0f }, { 12.0f, 0.0f, 9.0f }, points) == NavPathStatus::Complete);
		REQUIRE(points.size() == 2);
		CHECK(glm::distance(points.front(), glm::vec3(8.0f, 0.0f, 8.0f)) < 0.2f);
		CHECK(glm::distance(points.back(), glm::vec3(12.0f, 0.0f, 9.0f)) < 0.2f);

		// Behind the wall: the path turns through the door (x 15.4 to 16.6 at z = 16).
		CHECK(navigation.FindPath({ 8.0f, 0.0f, 8.0f }, { 8.0f, 0.0f, 24.0f }, points) == NavPathStatus::Complete);
		REQUIRE(points.size() >= 3);
		CHECK(PathLength(points) > 16.0f + 2.0f);
		bool throughDoor = false;
		for (size_t index = 1; index < points.size(); index++)
		{
			const glm::vec3 a = points[index - 1];
			const glm::vec3 b = points[index];
			if ((a.z - 16.0f) * (b.z - 16.0f) > 0.0f)
				continue;
			const float x = a.x + (b.x - a.x) * (16.0f - a.z) / (b.z - a.z);
			throughDoor |= x > 15.4f && x < 16.6f;
		}
		CHECK(throughDoor);

		// The island cannot be reached: the path ends on the floor, nearest to it.
		CHECK(navigation.FindPath({ 8.0f, 0.0f, 8.0f }, { 45.0f, 0.0f, 5.0f }, points) == NavPathStatus::Partial);
		REQUIRE_FALSE(points.empty());
		CHECK(points.back().x < 30.0f);
		CHECK(points.back().x > 28.0f);

		// Off the mesh, and nonsense.
		CHECK(navigation.FindPath({ 8.0f, 0.0f, 8.0f }, { 100.0f, 0.0f, 100.0f }, points) == NavPathStatus::NoPath);
		CHECK(points.empty());
		CHECK(navigation.FindPath({ 100.0f, 0.0f, 100.0f }, { 8.0f, 0.0f, 8.0f }, points) == NavPathStatus::NoPath);
		const float nan = std::numeric_limits<float>::quiet_NaN();
		CHECK(navigation.FindPath({ nan, 0.0f, 8.0f }, { 8.0f, 0.0f, 8.0f }, points) == NavPathStatus::Invalid);

		// An area mask without area 0 accepts no polygon of this bake.
		CHECK(navigation.FindPath({ 8.0f, 0.0f, 8.0f }, { 12.0f, 0.0f, 9.0f }, points, 0b10) == NavPathStatus::NoPath);
		scene.OnRuntimeStop();
	}

	TEST_CASE("Closest points, walks along the surface and random points")
	{
		ScopedNavMeshPack assets(*BakeNavWalledLevel());
		REQUIRE(assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
		Scene scene("Queries");
		CreateNavSurface(scene, c_TestNavMeshHandle);
		INavigationQueries& navigation = StartNavigation(scene);

		const std::optional<glm::vec3> closest = navigation.FindClosestPoint({ 8.0f, 1.5f, 8.0f }, 2.0f);
		REQUIRE(closest);
		CHECK(std::abs(closest->y) < 0.2f);
		CHECK(std::abs(closest->x - 8.0f) < 0.01f);
		CHECK_FALSE(navigation.FindClosestPoint({ 8.0f, 10.0f, 8.0f }, 2.0f));
		// Beyond the floor's edge: the edge, kept the radius in.
		const std::optional<glm::vec3> edge = navigation.FindClosestPoint({ 1.0f, 0.0f, 8.0f }, 3.0f);
		REQUIRE(edge);
		CHECK(edge->x == doctest::Approx(2.3f).epsilon(0.05));

		// A walk toward the wall stops at its edge (the wall's face less the radius); one along the floor gets there.
		const std::optional<NavRaycastHit> hit = navigation.Raycast({ 8.0f, 0.0f, 8.0f }, { 8.0f, 0.0f, 24.0f });
		REQUIRE(hit);
		CHECK(hit->Position.z == doctest::Approx(15.45f).epsilon(0.02));
		CHECK(hit->Normal.z < -0.9f);
		CHECK(hit->Fraction == doctest::Approx((15.45f - 8.0f) / 16.0f).epsilon(0.02));
		CHECK_FALSE(navigation.Raycast({ 8.0f, 0.0f, 8.0f }, { 12.0f, 0.0f, 9.0f }));
		const std::optional<NavRaycastHit> offMesh = navigation.Raycast({ 100.0f, 0.0f, 100.0f }, { 8.0f, 0.0f, 8.0f });
		REQUIRE(offMesh);
		CHECK(offMesh->Fraction == 0.0f);

		// Random points lie on the mesh within the radius, reachable from the center, and repeat by seed.
		std::set<std::pair<float, float>> distinct;
		for (uint32_t seed = 0; seed < 32; seed++)
		{
			CAPTURE(seed);
			const std::optional<glm::vec3> point = navigation.GetRandomPoint({ 8.0f, 0.0f, 8.0f }, 3.0f, seed);
			REQUIRE(point);
			CHECK(glm::distance(glm::vec2(point->x, point->z), glm::vec2(8.0f, 8.0f)) <= 3.0f);
			CHECK(point->z < 16.0f);
			const std::optional<glm::vec3> again = navigation.GetRandomPoint({ 8.0f, 0.0f, 8.0f }, 3.0f, seed);
			REQUIRE(again);
			CHECK(*again == *point);
			const std::optional<glm::vec3> onMesh = navigation.FindClosestPoint(*point, 0.1f);
			REQUIRE(onMesh);
			CHECK(glm::distance(*onMesh, *point) < 0.05f);
			distinct.insert({ point->x, point->z });
		}
		CHECK(distinct.size() > 16);
		CHECK_FALSE(navigation.GetRandomPoint({ 100.0f, 0.0f, 100.0f }, 3.0f, 1));

		CHECK(navigation.IsReadyAround({ 8.0f, 0.0f, 8.0f }, 1.0f));
		CHECK_FALSE(navigation.IsReadyAround({ 500.0f, 0.0f, 500.0f }, 1.0f));
		CHECK(navigation.IsReadyAround({ 500.0f, 0.0f, 500.0f }, 1000.0f));
		CHECK_FALSE(navigation.IsReadyAround({ 500.0f, 0.0f, 500.0f }, std::numeric_limits<float>::infinity()));
		scene.OnRuntimeStop();
	}

	TEST_CASE("Queries are not ready until the surface's navigation mesh has loaded, and follow a replaced one")
	{
		ScopedNavMeshPack assets(*BakeNavWalledLevel());
		Scene scene("Queries");
		Entity surface = CreateNavSurface(scene, AssetHandle::Null());
		INavigationQueries& navigation = StartNavigation(scene);
		std::vector<glm::vec3> points;

		// No asset.
		CHECK(navigation.FindPath({ 8.0f, 0.0f, 8.0f }, { 12.0f, 0.0f, 9.0f }, points) == NavPathStatus::NotReady);
		CHECK_FALSE(navigation.IsReadyAround({ 8.0f, 0.0f, 8.0f }, 1.0f));
		CHECK_FALSE(navigation.FindClosestPoint({ 8.0f, 0.0f, 8.0f }, 1.0f));

		// The asset loads in the background: not ready until it has.
		surface.GetComponent<NavMeshSurfaceComponent>().NavMesh = c_TestNavMeshHandle;
		CHECK(navigation.FindPath({ 8.0f, 0.0f, 8.0f }, { 8.0f, 0.0f, 24.0f }, points) == NavPathStatus::NotReady);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (!navigation.IsReadyAround({ 8.0f, 0.0f, 8.0f }, 1.0f) && std::chrono::steady_clock::now() < deadline)
		{
			assets.Manager->Update();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE(navigation.FindPath({ 8.0f, 0.0f, 8.0f }, { 8.0f, 0.0f, 24.0f }, points) == NavPathStatus::Complete);
		CHECK(points.size() >= 3);

		// A bake without the wall replaces it: the path goes straight.
		REQUIRE(assets.Manager->ReplaceLoadedAsset(c_TestNavMeshHandle, BakeNavWalledLevel(false)));
		CHECK(navigation.FindPath({ 8.0f, 0.0f, 8.0f }, { 8.0f, 0.0f, 24.0f }, points) == NavPathStatus::Complete);
		CHECK(points.size() == 2);

		// An inactive surface counts for nothing.
		surface.AddComponent<InactiveComponent>();
		CHECK(navigation.FindPath({ 8.0f, 0.0f, 8.0f }, { 8.0f, 0.0f, 24.0f }, points) == NavPathStatus::NotReady);
		scene.OnRuntimeStop();
		CHECK_FALSE(scene.GetService<INavigationQueries>());
	}

	TEST_CASE("Detour's navigation mesh of a bake holds its tiles, and the surface describes the bake")
	{
		const Ref<NavMeshAsset> navMesh = BakeNavWalledLevel();
		std::string error;
		const Ref<NavMeshQuery> query = NavMeshQuery::Create(*navMesh, &error);
		INFO(error);
		REQUIRE(query);
		CHECK(query->GetTileCount() == navMesh->Tiles.size());
		CHECK(query->GetDetourNavMesh());

		// An empty mesh answers without paths.
		const Ref<NavMeshQuery> empty = NavMeshQuery::Create(NavMeshAsset(), &error);
		REQUIRE(empty);
		std::vector<glm::vec3> points;
		CHECK(empty->FindPath({ 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 1.0f }, points, ~0u) == NavPathStatus::NoPath);
		CHECK_FALSE(empty->IsReadyAround({ 0.0f, 0.0f, 0.0f }, 10.0f));

		NavMeshSurfaceComponent surface;
		surface.AgentRadius = 0.5f;
		surface.CellSize = 50.0f; // Beyond its range: clamped
		surface.IncludeLayers = 0b101;
		const NavMeshBuildSettings settings = surface.GetBuildSettings();
		CHECK(settings.AgentRadius == 0.5f);
		CHECK(settings.CellSize == 1.0f);
		CHECK(settings.IncludeLayers == 0b101u);
		CHECK_FALSE(surface.GetBakeBounds({ 1.0f, 2.0f, 3.0f }).IsValid());
		surface.UseBounds = true;
		surface.BoundsSize = { 10.0f, 4.0f, 6.0f };
		const AABB bounds = surface.GetBakeBounds({ 1.0f, 2.0f, 3.0f });
		CHECK(bounds.Min == glm::vec3(-4.0f, 0.0f, 0.0f));
		CHECK(bounds.Max == glm::vec3(6.0f, 4.0f, 6.0f));
		surface.BoundsSize = { 10.0f, 0.0f, 6.0f };
		CHECK_FALSE(surface.GetBakeBounds({ 1.0f, 2.0f, 3.0f }).IsValid());
	}

	TEST_CASE("Paths, walks and random points cross the seams between tiles")
	{
		// A 60 m floor over nine tiles of 30 m (tiles -1 to 1 in X and Z).
		ScopedNavMeshPack assets(*BakeNavMeshNow({ MakeNavFloor({ -20.0f, -20.0f }, { 40.0f, 40.0f }) }).NavMesh);
		REQUIRE(assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
		Scene scene("Queries");
		CreateNavSurface(scene, c_TestNavMeshHandle);
		INavigationQueries& navigation = StartNavigation(scene);

		// Corner to corner, across four tiles: one straight line.
		std::vector<glm::vec3> points;
		const glm::vec3 from(-18.0f, 0.0f, -18.0f);
		const glm::vec3 to(38.0f, 0.0f, 38.0f);
		CHECK(navigation.FindPath(from, to, points) == NavPathStatus::Complete);
		REQUIRE(points.size() >= 2);
		CHECK(PathLength(points) <= glm::distance(from, to) * 1.05f);
		// A walk across two seams (x = 0 and x = 30) meets no edge.
		CHECK_FALSE(navigation.Raycast({ -18.0f, 0.0f, 10.0f }, { 38.0f, 0.0f, 10.0f }));
		// Random points around the middle land in several tiles.
		std::set<std::pair<int, int>> tiles;
		for (uint32_t seed = 0; seed < 64; seed++)
		{
			const std::optional<glm::vec3> point = navigation.GetRandomPoint({ 10.0f, 0.0f, 10.0f }, 25.0f, seed);
			REQUIRE(point);
			tiles.insert({ static_cast<int>(std::floor(point->x / 30.0f)), static_cast<int>(std::floor(point->z / 30.0f)) });
		}
		CHECK(tiles.size() >= 2);
		scene.OnRuntimeStop();
	}

	TEST_CASE("Closest points are within a straight-line distance, and any distance is answered at once, even over tiles far apart")
	{
		ScopedNavMeshPack assets(*BakeNavWalledLevel());
		REQUIRE(assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
		Scene scene("Queries");
		CreateNavSurface(scene, c_TestNavMeshHandle);
		INavigationQueries& navigation = StartNavigation(scene);

		// 1.5 m beyond the floor's edge (x 2.3) and 1.5 m above it: 2.12 m away.
		CHECK_FALSE(navigation.FindClosestPoint({ 0.8f, 1.5f, 8.0f }, 2.0f));
		const std::optional<glm::vec3> edge = navigation.FindClosestPoint({ 0.8f, 1.5f, 8.0f }, 2.2f);
		REQUIRE(edge);
		CHECK(edge->x == doctest::Approx(2.3f).epsilon(0.05));

		// A script's "anywhere": a search box of millions of tiles would visit each of them.
		const auto start = std::chrono::steady_clock::now();
		const std::optional<glm::vec3> far = navigation.FindClosestPoint({ 1.0e5f, 0.0f, 8.0f }, 1.0e9f);
		const std::optional<glm::vec3> largest = navigation.FindClosestPoint({ 8.0f, 0.0f, 8.0f }, std::numeric_limits<float>::max());
		CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
		REQUIRE(far);
		CHECK(far->x > 45.0f);
		REQUIRE(largest);
		CHECK(glm::distance(*largest, glm::vec3(8.0f, 0.0f, 8.0f)) < 0.2f);
		// The search never reaches beyond NavMeshQuery::c_MaxSearchReach (50 times the supported world).
		CHECK_FALSE(navigation.FindClosestPoint({ 2.0f * NavMeshQuery::c_MaxSearchReach, 0.0f, 8.0f }, 1.0e9f));
		scene.OnRuntimeStop();

		// Two floors 3 km apart: the box covers a hundred cells of the grid, so the mesh's tiles are searched one by one.
		const NavMeshBakeResult apart = BakeNavMeshNow({ MakeNavFloor({ 0.0f, 0.0f }, { 10.0f, 10.0f }), MakeNavFloor({ 3000.0f, 0.0f }, { 3010.0f, 10.0f }) });
		REQUIRE(apart.NavMesh);
		std::string error;
		const Ref<NavMeshQuery> query = NavMeshQuery::Create(*apart.NavMesh, &error);
		REQUIRE(query);
		const std::optional<glm::vec3> nearer = query->FindClosestPoint({ 1400.0f, 0.0f, 5.0f }, 1.0e9f);
		REQUIRE(nearer);
		CHECK(nearer->x == doctest::Approx(9.7f).epsilon(0.05));
		const std::optional<glm::vec3> other = query->FindClosestPoint({ 1600.0f, 0.0f, 5.0f }, 1.0e9f);
		REQUIRE(other);
		CHECK(other->x == doctest::Approx(3000.3f).epsilon(0.001));
		CHECK_FALSE(query->FindClosestPoint({ 1500.0f, 0.0f, 5.0f }, 100.0f));
	}

	TEST_CASE("A path of more corners than a path holds is cut there and reported partial")
	{
		// A corridor folded by 140 walls 1.5 m apart, each leaving a 2 m gap at alternate ends: two corners a wall.
		std::vector<StaticGeometryShape> shapes = { MakeNavFloor({ 0.0f, 0.0f }, { 8.0f, 215.0f }) };
		for (int wall = 0; wall < 140; wall++)
		{
			const float z = 2.0f + 1.5f * static_cast<float>(wall);
			const float centerX = wall % 2 == 0 ? 3.0f : 5.0f;
			shapes.push_back(MakeNavBox({ centerX, 1.0f, z }, { 3.0f, 1.0f, 0.1f }));
		}
		ScopedNavMeshPack assets(*BakeNavMeshNow(std::move(shapes)).NavMesh);
		REQUIRE(assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
		Scene scene("Queries");
		CreateNavSurface(scene, c_TestNavMeshHandle);
		INavigationQueries& navigation = StartNavigation(scene);
		std::vector<glm::vec3> points;
		CHECK(navigation.FindPath({ 4.0f, 0.0f, 0.8f }, { 4.0f, 0.0f, 214.0f }, points) == NavPathStatus::Partial);
		CHECK(points.size() == INavigationQueries::c_MaxPathPoints);
		CHECK(points.back().z < 200.0f);
		scene.OnRuntimeStop();
	}

	TEST_CASE("Of two surfaces, the active one of the lowest ID is used, said once by name")
	{
		ScopedNavMeshPack assets(*BakeNavWalledLevel());
		REQUIRE(assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
		Scene scene("Queries");
		// The lower ID names no mesh: queries are not ready while it is the one used.
		Entity low = scene.CreateEntityWithUUID(UUID(0x100), "Low Surface");
		low.AddComponent<NavMeshSurfaceComponent>();
		Entity high = scene.CreateEntityWithUUID(UUID(0x200), "High Surface");
		high.AddComponent<NavMeshSurfaceComponent>().NavMesh = c_TestNavMeshHandle;
		const uint64_t logStart = Log::GetBuffer().GetLatestSequence();
		INavigationQueries& navigation = StartNavigation(scene);
		std::vector<glm::vec3> points;
		CHECK(navigation.FindPath({ 8.0f, 0.0f, 8.0f }, { 12.0f, 0.0f, 9.0f }, points) == NavPathStatus::NotReady);
		CHECK(navigation.FindPath({ 8.0f, 0.0f, 8.0f }, { 12.0f, 0.0f, 9.0f }, points) == NavPathStatus::NotReady);
		CHECK(CountLogMessages(logStart, "has 2 active NavMesh Surfaces; only 'Low Surface'") == 1);
		CHECK(FindNavMeshSurface(scene) == low);

		// Inactive, it counts for nothing: the other one answers.
		low.AddComponent<InactiveComponent>();
		CHECK(navigation.FindPath({ 8.0f, 0.0f, 8.0f }, { 12.0f, 0.0f, 9.0f }, points) == NavPathStatus::Complete);
		CHECK(FindNavMeshSurface(scene) == high);
		scene.OnRuntimeStop();
	}
}
