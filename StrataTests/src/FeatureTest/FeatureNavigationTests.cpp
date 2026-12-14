#include <doctest/doctest.h>

#include "FeatureTest/FeatureTestUtils.h"
#include "Strata/Asset/EditorAssetManager.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Platform.h"
#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Navigation/NavMeshBuilder.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/StaticGeometry.h"

#include <cstdlib>
#include <map>
#include <utility>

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
		// With the committed file's settings (a damaged file is baked again with the defaults, to replace it).
		Ref<NavMeshBake> bake = NavMeshBake::Start(std::move(shapes), committed ? committed->Settings : NavMeshBuildSettings(), AABB());
		bake->Wait();
		const NavMeshBakeResult& result = bake->GetResult();
		REQUIRE(result.NavMesh);
		if (const std::optional<std::string> output = Platform::GetEnvVar(c_OutputVariable); output && !output->empty())
			CHECK(FileSystem::WriteBytes(FileSystem::FromUTF8(*output), result.NavMesh->Serialize()));
		REQUIRE_MESSAGE(committed, manager->GetAssetError(handle));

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
