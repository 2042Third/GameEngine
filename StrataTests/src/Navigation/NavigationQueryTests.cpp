#include <doctest/doctest.h>

#include "Navigation/NavigationTestUtils.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/AssetPackWriter.h"
#include "Strata/Asset/RuntimeAssetManager.h"
#include "Strata/Navigation/NavMeshQuery.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Navigation/NavigationSystem.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"
#include "TestHelpers.h"

#include <chrono>
#include <cmath>
#include <limits>
#include <set>
#include <thread>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr AssetHandle c_NavMeshHandle = AssetHandle(0x4E0001);

	// A floor of [2, 30] in X and Z crossed at z = 16 by a wall with a 1.2 m door at x = 16, and an island at [40, 50] x [2, 10]
	// that nothing connects to it.
	std::vector<StaticGeometryShape> MakeWalledLevel(bool wall = true)
	{
		std::vector<StaticGeometryShape> shapes = { MakeNavFloor({ 2.0f, 2.0f }, { 30.0f, 30.0f }), MakeNavFloor({ 40.0f, 2.0f }, { 50.0f, 10.0f }) };
		if (wall)
		{
			shapes.push_back(MakeNavBox({ 8.7f, 1.5f, 16.0f }, { 6.7f, 1.5f, 0.25f }));
			shapes.push_back(MakeNavBox({ 23.3f, 1.5f, 16.0f }, { 6.7f, 1.5f, 0.25f }));
		}
		return shapes;
	}

	Ref<NavMeshAsset> BakeLevel(bool wall = true)
	{
		const NavMeshBakeResult result = BakeNavMeshNow(MakeWalledLevel(wall));
		REQUIRE(result.NavMesh);
		REQUIRE_FALSE(result.NavMesh->Tiles.empty());
		return result.NavMesh;
	}

	// A runtime asset manager whose pack holds the level's navigation mesh, active while it lives.
	struct NavigationAssets
	{
		Ref<RuntimeAssetManager> Manager;

		explicit NavigationAssets(const NavMeshAsset& navMesh)
		{
			const std::filesystem::path pack = CreateTemporaryDirectory("NavigationQueries") / "Game.stpak";
			AssetMetadata metadata;
			metadata.Handle = c_NavMeshHandle;
			metadata.Type = AssetType::NavMesh;
			metadata.Path = "Level.stnavmesh";
			metadata.Name = "Level";
			const std::vector<uint8_t> bytes = navMesh.Serialize();
			REQUIRE(AssetPackWriter::Write(pack, { metadata }, [&bytes](const AssetMetadata&, std::vector<uint8_t>& outData, std::string*)
			{
				outData = bytes;
				return true;
			}));
			Manager = RuntimeAssetManager::Create(pack);
			REQUIRE(Manager);
			AssetManager::SetActive(Manager);
		}

		~NavigationAssets()
		{
			AssetManager::SetActive(nullptr);
		}

		NavigationAssets(const NavigationAssets&) = delete;
		NavigationAssets& operator=(const NavigationAssets&) = delete;
	};

	Entity CreateSurface(Scene& scene, AssetHandle navMesh)
	{
		Entity surface = scene.CreateEntity("Surface");
		surface.AddComponent<NavMeshSurfaceComponent>().NavMesh = navMesh;
		return surface;
	}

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
		NavigationAssets assets(*BakeLevel());
		REQUIRE(assets.Manager->LoadAssetSync(c_NavMeshHandle));
		Scene scene("Queries");
		CreateSurface(scene, c_NavMeshHandle);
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
		NavigationAssets assets(*BakeLevel());
		REQUIRE(assets.Manager->LoadAssetSync(c_NavMeshHandle));
		Scene scene("Queries");
		CreateSurface(scene, c_NavMeshHandle);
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
		NavigationAssets assets(*BakeLevel());
		Scene scene("Queries");
		Entity surface = CreateSurface(scene, AssetHandle::Null());
		INavigationQueries& navigation = StartNavigation(scene);
		std::vector<glm::vec3> points;

		// No asset.
		CHECK(navigation.FindPath({ 8.0f, 0.0f, 8.0f }, { 12.0f, 0.0f, 9.0f }, points) == NavPathStatus::NotReady);
		CHECK_FALSE(navigation.IsReadyAround({ 8.0f, 0.0f, 8.0f }, 1.0f));
		CHECK_FALSE(navigation.FindClosestPoint({ 8.0f, 0.0f, 8.0f }, 1.0f));

		// The asset loads in the background: not ready until it has.
		surface.GetComponent<NavMeshSurfaceComponent>().NavMesh = c_NavMeshHandle;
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
		REQUIRE(assets.Manager->ReplaceLoadedAsset(c_NavMeshHandle, BakeLevel(false)));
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
		const Ref<NavMeshAsset> navMesh = BakeLevel();
		std::string error;
		const Scope<NavMeshQuery> query = NavMeshQuery::Create(*navMesh, &error);
		INFO(error);
		REQUIRE(query);
		CHECK(query->GetTileCount() == navMesh->Tiles.size());
		CHECK(query->GetDetourNavMesh());

		// An empty mesh answers without paths.
		const Scope<NavMeshQuery> empty = NavMeshQuery::Create(NavMeshAsset(), &error);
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
}
