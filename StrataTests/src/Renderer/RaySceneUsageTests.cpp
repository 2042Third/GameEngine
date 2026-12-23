#include <doctest/doctest.h>

#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Renderer/MeshFactory.h"
#include "Strata/Renderer/RaySceneUsage.h"
#include "Strata/Renderer/RayTracingScene.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"

#include <array>
#include <vector>

using namespace Strata;

namespace
{

	Entity AddProxy(Scene& scene, AssetHandle mesh, const glm::vec3& position, float scale = 1.0f)
	{
		Entity entity = scene.CreateEntity("Proxy");
		entity.GetComponent<TransformComponent>().Translation = position;
		entity.GetComponent<TransformComponent>().Scale = glm::vec3(scale);
		entity.AddComponent<MeshRendererComponent>().Mesh = mesh;
		return entity;
	}

	// The scene's proxies, their meshes' layouts known, as after a frame that loaded them.
	RenderScene& SyncScene(Scene& scene)
	{
		RenderScene& renderScene = RenderScene::Get(scene);
		renderScene.Sync(nullptr);
		const std::vector<uint32_t> unknown(renderScene.GetMeshesWithoutBounds().begin(), renderScene.GetMeshesWithoutBounds().end());
		for (const uint32_t slot : unknown)
			renderScene.SetMeshLayout(slot, renderScene.GetMeshHandle(slot) == BuiltinAssets::SphereMesh ? *MeshFactory::CreateSphere() : *MeshFactory::CreateCube());
		return renderScene;
	}

	RaySceneView MakeView(const glm::dvec3& position, float reach)
	{
		RaySceneView view;
		view.Position = position;
		view.Reach = reach;
		view.UnitPixels = 1000.0f;
		return view;
	}

}

TEST_SUITE("Renderer.RaySceneUsage")
{
	TEST_CASE("Meshes are needed at the largest scale in reach, as a power of two")
	{
		Scene scene("Usage");
		AddProxy(scene, BuiltinAssets::CubeMesh, glm::vec3(0.0f, 0.0f, -10.0f), 1.0f);
		AddProxy(scene, BuiltinAssets::CubeMesh, glm::vec3(5.0f, 0.0f, -10.0f), 3.0f);
		AddProxy(scene, BuiltinAssets::CubeMesh, glm::vec3(0.0f, 0.0f, -500.0f), 20.0f);
		AddProxy(scene, BuiltinAssets::SphereMesh, glm::vec3(0.0f, 0.0f, -500.0f), 1.0f);
		const RenderScene& renderScene = SyncScene(scene);
		const uint32_t cube = renderScene.FindMeshSlot(BuiltinAssets::CubeMesh);
		const uint32_t sphere = renderScene.FindMeshSlot(BuiltinAssets::SphereMesh);
		RaySceneUsage usage;
		usage.Update(renderScene, MakeView(glm::dvec3(0.0), 100.0f), {});
		CHECK(usage.GetMeshScale(cube) == 4.0f);
		CHECK(usage.GetMeshScale(sphere) == 0.0f);
		CHECK(usage.GetProxiesRead() == 4);
		// Without a limit everything counts.
		RaySceneUsage endless;
		endless.Update(renderScene, MakeView(glm::dvec3(0.0), 0.0f), {});
		CHECK(endless.GetMeshScale(cube) == 32.0f);
		CHECK(endless.GetMeshScale(sphere) == 1.0f);
		// What is seen under too small an angle does not.
		RaySceneView coarse = MakeView(glm::dvec3(0.0), 0.0f);
		coarse.MinAngle = 0.01f;
		RaySceneUsage large;
		large.Update(renderScene, coarse, {});
		CHECK(large.GetMeshScale(cube) == 32.0f);
		CHECK(large.GetMeshScale(sphere) == 0.0f);
	}

	TEST_CASE("Textures are needed as the nearest surface shows them")
	{
		Scene scene("Usage");
		AddProxy(scene, BuiltinAssets::CubeMesh, glm::vec3(0.0f, 0.0f, -10.5f), 1.0f);
		AddProxy(scene, BuiltinAssets::CubeMesh, glm::vec3(0.0f, 0.0f, -100.0f), 1.0f);
		const RenderScene& renderScene = SyncScene(scene);
		const uint32_t cube = renderScene.FindMeshSlot(BuiltinAssets::CubeMesh);
		const uint32_t material = renderScene.GetInstances()[renderScene.GetFirstInstance(0)].MaterialIndex;
		std::vector<float> densities(renderScene.GetMeshSlotCapacity(), 0.0f);
		RaySceneUsage usage;
		usage.Update(renderScene, MakeView(glm::dvec3(0.0), 0.0f), densities);
		CHECK(usage.GetMaterial(material).WorldPixels == doctest::Approx(100.0f));
		// Asked for, though nothing is known of its detail yet.
		CHECK(usage.GetMaterial(material).UVPixels > 0.0f);
		CHECK(usage.GetMaterial(material).UVPixels < 1.0f);
		densities[cube] = 2.0f;
		usage.Update(renderScene, MakeView(glm::dvec3(0.0), 0.0f), densities);
		CHECK(usage.GetMaterial(material).UVPixels == doctest::Approx(50.0f));
	}

	TEST_CASE("Needs grow in the frame they come and shrink within a cycle")
	{
		Scene scene("Usage");
		Entity cube = AddProxy(scene, BuiltinAssets::CubeMesh, glm::vec3(0.0f, 0.0f, -10.0f), 1.0f);
		for (uint32_t index = 0; index < RaySceneUsage::c_MinProxiesPerFrame * 3; index++)
			AddProxy(scene, BuiltinAssets::SphereMesh, glm::vec3(static_cast<float>(index % 50), static_cast<float>(index / 50), -10.0f));
		RenderScene& renderScene = SyncScene(scene);
		const uint32_t slot = renderScene.FindMeshSlot(BuiltinAssets::CubeMesh);
		const RaySceneView view = MakeView(glm::dvec3(0.0), 200.0f);
		RaySceneUsage usage;
		usage.Update(renderScene, view, {});
		CHECK(usage.GetMeshScale(slot) == 1.0f);
		const auto runCycle = [&]()
		{
			for (uint32_t frame = 0; frame < 8; frame++)
			{
				usage.Update(renderScene, view, {});
				CHECK(usage.GetProxiesRead() <= RaySceneUsage::c_MinProxiesPerFrame + 1);
			}
		};
		// A still scene keeps what it needs, and says so by its version.
		uint64_t version = usage.GetMeshVersion();
		runCycle();
		CHECK(usage.GetMeshScale(slot) == 1.0f);
		CHECK(usage.GetMeshVersion() == version);

		// In the middle of a cycle.
		usage.Update(renderScene, view, {});
		cube.GetComponent<TransformComponent>().Scale = glm::vec3(5.0f);
		cube.MarkModified<TransformComponent>();
		renderScene.Sync(nullptr);
		usage.Update(renderScene, view, {});
		CHECK(usage.GetMeshScale(slot) == 8.0f);
		CHECK(usage.GetMeshVersion() > version);
		cube.GetComponent<TransformComponent>().Scale = glm::vec3(0.5f);
		cube.MarkModified<TransformComponent>();
		renderScene.Sync(nullptr);
		runCycle();
		CHECK(usage.GetMeshScale(slot) == 0.5f);
		// Gone.
		scene.DestroyEntity(cube);
		renderScene.Sync(nullptr);
		runCycle();
		CHECK(usage.GetMeshScale(slot) == 0.0f);
	}

	TEST_CASE("A camera that jumps is read whole at once, one that walks as it goes")
	{
		Scene scene("Usage");
		AddProxy(scene, BuiltinAssets::CubeMesh, glm::vec3(0.0f), 1.0f);
		AddProxy(scene, BuiltinAssets::SphereMesh, glm::vec3(1000.0f, 0.0f, 0.0f), 1.0f);
		for (uint32_t index = 0; index < RaySceneUsage::c_MinProxiesPerFrame * 3; index++)
			AddProxy(scene, BuiltinAssets::CubeMesh, glm::vec3(0.0f, static_cast<float>(index % 50), 0.0f));
		const RenderScene& renderScene = SyncScene(scene);
		const uint32_t cube = renderScene.FindMeshSlot(BuiltinAssets::CubeMesh);
		const uint32_t sphere = renderScene.FindMeshSlot(BuiltinAssets::SphereMesh);
		RaySceneUsage usage;
		usage.Update(renderScene, MakeView(glm::dvec3(0.0), 100.0f), {});
		CHECK(usage.GetMeshScale(sphere) == 0.0f);
		usage.Update(renderScene, MakeView(glm::dvec3(950.0, 0.0, 0.0), 100.0f), {});
		CHECK(usage.GetMeshScale(cube) == 0.0f);
		CHECK(usage.GetMeshScale(sphere) == 1.0f);
		// Before rays reach it.
		RaySceneUsage walking;
		for (double x = 0.0; x < 890.0; x += 1.0)
			walking.Update(renderScene, MakeView(glm::dvec3(x, 0.0, 0.0), 100.0f), {});
		CHECK(walking.GetMeshScale(sphere) == 1.0f);
	}

	TEST_CASE("The light grid holds the camera in the middle of every level, 10 km out as at the origin")
	{
		for (const glm::dvec3& position : { glm::dvec3(0.0), glm::dvec3(-0.001), glm::dvec3(10239.9, -3.0, -10240.1), glm::dvec3(63.99, 64.01, 7.0) })
		{
			const RenderData::RayLightGridParameters place = RayTracingScene::PlaceLightGrid(position);
			for (uint32_t level = 0; level < RenderData::c_RayLightLevels; level++)
			{
				const glm::dvec3 cells = (position - glm::dvec3(place.Anchor) - glm::dvec3(place.Levels[level])) / static_cast<double>(place.Levels[level].w);
				const glm::dvec3 middle(RenderData::c_RayLightGridSize / 2u);
				CHECK(glm::all(glm::greaterThanEqual(cells, middle)));
				CHECK(glm::all(glm::lessThan(cells, middle + 1.0)));
			}
		}
	}
}
