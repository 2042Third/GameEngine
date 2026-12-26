#include <doctest/doctest.h>

#include "FeatureTest/FeatureTestUtils.h"
#include "Strata/Asset/EditorAssetManager.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Platform.h"
#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Navigation/NavMeshBuilder.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/StaticGeometry.h"

#include <cstdlib>
#include <filesystem>
#include <map>
#include <optional>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr std::string_view c_FeatureNavMeshPath = "Navigation/Feature.stnavmesh";
	// Set to a file path, a run of this test writes the fresh bake there: copy it over the committed one when the feature
	// scene's static geometry changed (or bake it in the editor: navigation.bake).
	constexpr std::string_view c_OutputVariable = "STRATA_FEATURE_NAVMESH_OUTPUT";

}

TEST_SUITE("FeatureTest")
{
	TEST_CASE("The feature project's navigation mesh is a bake of the feature scene's static geometry")
	{
		FeatureProject project;
		const Ref<EditorAssetManager>& manager = project.GetAssetManager();
		const AssetHandle handle = manager->FindAssetByPath(c_FeatureNavMeshPath);
		REQUIRE(handle.IsValid());
		const Ref<NavMeshAsset> committed = std::dynamic_pointer_cast<NavMeshAsset>(manager->LoadAssetSync(handle));

		// The scene's static geometry once its meshes have loaded.
		const Ref<Scene> scene = project.LoadStartScene();
		scene->UpdateWorldTransforms();
		std::vector<StaticGeometryShape> shapes;
		std::vector<AssetHandle> pending;
		StaticGeometryRegistry::Gather(*scene, AABB(), shapes, pending);
		if (!pending.empty())
		{
			for (const AssetHandle mesh : pending)
				REQUIRE(manager->LoadAssetSync(mesh));
			shapes.clear();
			pending.clear();
			StaticGeometryRegistry::Gather(*scene, AABB(), shapes, pending);
			REQUIRE(pending.empty());
		}
		// As the editor bakes it: with the scene's surface's settings, within its bounds.
		Entity surface = scene->FindEntityByName("Navigation Surface");
		REQUIRE(surface.IsValid());
		const NavMeshSurfaceComponent& component = surface.GetComponent<NavMeshSurfaceComponent>();
		CHECK(component.NavMesh == handle);
		const NavMeshBuildSettings settings = component.GetBuildSettings();
		const AABB bounds = component.GetBakeBounds(glm::vec3(scene->GetWorldTransform(surface)[3]));
		std::vector<NavDoorShape> doors;
		GatherNavDoors(*scene, bounds, doors);
		REQUIRE(doors.size() == 1);
		const UUID door = doors.front().ID;
		LeaveOutNavDoors(*scene, doors, shapes);

		// Without its door the scene is as 0.10.0 baked it: that file's tiles count as up to date, so projects need no new bake.
		const std::optional<std::vector<uint8_t>> earlier = FileSystem::ReadBytes(std::filesystem::path(STRATA_SOURCE_DIR) / "StrataTests/Editor/Fixtures/FeatureV1.stnavmesh");
		REQUIRE(earlier);
		const Ref<NavMeshAsset> versionOne = NavMeshAsset::Deserialize(*earlier, nullptr);
		REQUIRE(versionOne);
		REQUIRE(versionOne->Settings == settings);
		Ref<NavMeshBake> withoutDoor = NavMeshBake::Start(shapes, settings, bounds, versionOne->Tiles);
		withoutDoor->Wait();
#if defined(ST_PLATFORM_WINDOWS)
		// Baked on Windows: other compilers may round the geometry the tiles' hashes are made of differently.
		CHECK(withoutDoor->GetResult().TilesBuilt == 0);
#endif
		CHECK(withoutDoor->GetResult().NavMesh->Tiles.size() == versionOne->Tiles.size());

		Ref<NavMeshBake> bake = NavMeshBake::Start(std::move(shapes), settings, bounds, {}, std::move(doors));
		bake->Wait();
		const NavMeshBakeResult& result = bake->GetResult();
		REQUIRE(result.NavMesh);
		if (const std::optional<std::string> output = Platform::GetEnvVar(c_OutputVariable); output && !output->empty())
			CHECK(FileSystem::WriteBytes(FileSystem::FromUTF8(*output), result.NavMesh->Serialize()));
		REQUIRE_MESSAGE(committed, manager->GetAssetError(handle));
		CHECK(committed->Settings == settings);
		CHECK(result.NavMesh->CountDoorPolygons(door) > 0);
		CHECK(committed->CountDoorPolygons(door) > 0);
		const NavBakedDoor* baked = committed->FindDoor(door);
		REQUIRE(baked);
		CHECK(baked->Ground == NavDoorGround::Marked);
		REQUIRE(result.NavMesh->FindDoor(door));
		CHECK(glm::distance(baked->Outline[0], result.NavMesh->FindDoor(door)->Outline[0]) < 0.001f);

		// The same tiles with about the same polygons: bakes agree on one machine byte for byte, but other compilers may round
		// a few voxels differently, so the committed file is compared by its shape.
		INFO("The committed StrataTests/FeatureTest/Assets/", std::string(c_FeatureNavMeshPath), " is not a bake of the feature scene: run this test with ",
			std::string(c_OutputVariable), " set to a file and commit that file in its place");
		std::map<std::pair<int32_t, int32_t>, uint32_t> expected;
		for (const Ref<const NavTileData>& tile : result.NavMesh->Tiles)
			expected[{ tile->X, tile->Z }] = tile->GetPolygonCount();
		std::map<std::pair<int32_t, int32_t>, uint32_t> actual;
		for (const Ref<const NavTileData>& tile : committed->Tiles)
			actual[{ tile->X, tile->Z }] = tile->GetPolygonCount();
		REQUIRE(actual.size() == expected.size());
		CHECK_FALSE(expected.empty());
		for (const auto& [coordinates, polygons] : expected)
		{
			CAPTURE(coordinates.first);
			CAPTURE(coordinates.second);
			REQUIRE(actual.contains(coordinates));
			CHECK(std::abs(static_cast<int64_t>(actual[coordinates]) - static_cast<int64_t>(polygons)) <= static_cast<int64_t>(polygons / 10 + 2));
		}
	}
}
