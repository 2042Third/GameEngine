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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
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
		{
			const AssetHandle mesh = renderScene.GetMeshHandle(slot);
			renderScene.SetMeshLayout(slot, mesh == BuiltinAssets::SphereMesh ? *MeshFactory::CreateSphere() : mesh == BuiltinAssets::ConeMesh ? *MeshFactory::CreateCone()
				: mesh == BuiltinAssets::TorusMesh ? *MeshFactory::CreateTorus() : mesh == BuiltinAssets::WedgeMesh ? *MeshFactory::CreateWedge() : *MeshFactory::CreateCube());
		}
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

	TEST_CASE("A view that meets what is farther away or smaller is served in the frame it comes")
	{
		Scene scene("Usage");
		for (uint32_t index = 0; index < RaySceneUsage::c_MinProxiesPerFrame * 3; index++)
			AddProxy(scene, BuiltinAssets::CubeMesh, glm::vec3(0.0f, static_cast<float>(index % 50), 0.0f));
		AddProxy(scene, BuiltinAssets::SphereMesh, glm::vec3(300.0f, 0.0f, 0.0f), 1.0f);
		const RenderScene& renderScene = SyncScene(scene);
		const uint32_t sphere = renderScene.FindMeshSlot(BuiltinAssets::SphereMesh);
		RaySceneView view = MakeView(glm::dvec3(0.0), 100.0f);
		view.MinAngle = 0.1f;
		RaySceneUsage usage;
		usage.Update(renderScene, view, {});
		CHECK(usage.GetMeshScale(sphere) == 0.0f);
		view.Reach = 400.0f;
		usage.Update(renderScene, view, {});
		CHECK(usage.GetProxiesRead() == renderScene.GetProxyCapacity());
		CHECK(usage.GetMeshScale(sphere) == 0.0f); // Too small
		view.MinAngle = 0.001f;
		usage.Update(renderScene, view, {});
		CHECK(usage.GetMeshScale(sphere) == 1.0f);
		// No limit is the farthest reach; less of anything takes its time.
		view.Reach = 0.0f;
		usage.Update(renderScene, view, {});
		CHECK(usage.GetProxiesRead() == renderScene.GetProxyCapacity());
		view.Reach = 100.0f;
		usage.Update(renderScene, view, {});
		CHECK(usage.GetProxiesRead() == RaySceneUsage::c_MinProxiesPerFrame);
	}

	TEST_CASE("A scene larger than a frame's reading is read over several, however often it must be read anew")
	{
		Scene scene("Usage");
		constexpr uint32_t c_PerFrame = 2000;
		std::vector<Entity> cubes;
		for (uint32_t index = 0; index < c_PerFrame * 3 - 1; index++)
			cubes.push_back(AddProxy(scene, BuiltinAssets::CubeMesh, glm::vec3(0.0f, static_cast<float>(index % 50), 0.0f)));
		AddProxy(scene, BuiltinAssets::SphereMesh, glm::vec3(5.0f, 0.0f, 0.0f));
		const RenderScene& renderScene = SyncScene(scene);
		const uint32_t sphere = renderScene.FindMeshSlot(BuiltinAssets::SphereMesh);
		RaySceneUsage usage(c_PerFrame);
		// The camera jumps on every frame, always to where all is in reach.
		for (uint32_t frame = 0; frame < 3; frame++)
		{
			CHECK_FALSE(usage.IsComplete());
			usage.Update(renderScene, MakeView(glm::dvec3(frame % 2 == 0 ? 0.0 : 40.0, 0.0, 0.0), 100.0f), {});
			CHECK(usage.GetProxiesRead() == c_PerFrame);
		}
		CHECK(usage.IsComplete());
		CHECK(usage.GetMeshScale(sphere) == 1.0f);
		// The jumps while it was read call for another cycle; then it goes on at its pace.
		for (uint32_t frame = 0; frame < 3; frame++)
		{
			usage.Update(renderScene, MakeView(glm::dvec3(0.0), 100.0f), {});
			CHECK(usage.GetProxiesRead() == c_PerFrame);
		}
		usage.Update(renderScene, MakeView(glm::dvec3(0.0), 100.0f), {});
		CHECK(usage.GetProxiesRead() == RaySceneUsage::c_MinProxiesPerFrame);
		CHECK(usage.IsComplete());
	}

	TEST_CASE("Inactive proxies need nothing, a mesh nobody knows yet is asked for, and views without perspective see all alike")
	{
		Scene scene("Usage");
		AddProxy(scene, BuiltinAssets::CubeMesh, glm::vec3(0.0f, 0.0f, -10.0f)).SetActive(false);
		AddProxy(scene, BuiltinAssets::ConeMesh, glm::vec3(0.0f, 0.0f, -50.0f), 4.0f);
		RenderScene& renderScene = RenderScene::Get(scene);
		renderScene.Sync(nullptr);
		RaySceneUsage unknown;
		unknown.Update(renderScene, MakeView(glm::dvec3(0.0), 100.0f), {});
		const uint32_t cone = renderScene.FindMeshSlot(BuiltinAssets::ConeMesh);
		CHECK(unknown.GetMeshScale(cone) == 1.0f);
		SyncScene(scene);
		RaySceneView view = MakeView(glm::dvec3(0.0), 100.0f);
		view.Orthographic = true;
		view.UnitPixels = 20.0f;
		RaySceneUsage usage;
		usage.Update(renderScene, view, {});
		CHECK(usage.GetMeshScale(cone) == 4.0f);
		CHECK(usage.GetMeshScale(renderScene.FindMeshSlot(BuiltinAssets::CubeMesh)) == 0.0f);
		const uint32_t material = renderScene.GetInstances()[renderScene.GetFirstInstance(1)].MaterialIndex;
		CHECK(usage.GetMaterial(material).WorldPixels == 20.0f);
	}

	TEST_CASE("Whatever changes, a cycle later it knows what a new reading of the whole scene finds, and never less in between")
	{
		Scene scene("Usage");
		std::mt19937 generator(5);
		const auto random = [&](float minimum, float maximum) { return std::uniform_real_distribution<float>(minimum, maximum)(generator); };
		const AssetHandle meshes[] = { BuiltinAssets::CubeMesh, BuiltinAssets::SphereMesh, BuiltinAssets::ConeMesh, BuiltinAssets::TorusMesh, BuiltinAssets::WedgeMesh };
		std::vector<Entity> proxies;
		const auto add = [&]()
		{
			const AssetHandle mesh = meshes[static_cast<size_t>(random(0.0f, 4.99f))];
			Entity entity = AddProxy(scene, mesh, glm::vec3(random(-150.0f, 150.0f), 0.0f, random(-150.0f, 150.0f)), std::exp2(random(-3.0f, 3.0f)));
			entity.GetComponent<MeshRendererComponent>().Material = AssetHandle(0xC0000 + static_cast<uint64_t>(random(0.0f, 19.99f)));
			proxies.push_back(entity);
		};
		for (uint32_t index = 0; index < 400; index++)
			add();
		RaySceneUsage usage(150);
		RaySceneView view = MakeView(glm::dvec3(0.0), 60.0f);
		view.MinAngle = 0.01f;
		std::vector<float> densities;
		const auto update = [&](RaySceneUsage& target)
		{
			const RenderScene& renderScene = SyncScene(scene);
			densities.assign(renderScene.GetMeshSlotCapacity(), 1.0f);
			target.Update(renderScene, view, densities);
		};
		const auto compare = [&]()
		{
			RaySceneUsage fresh;
			update(fresh);
			for (uint32_t slot = 0; slot < fresh.GetMeshSlotCount(); slot++)
			{
				CAPTURE(slot);
				CHECK(usage.GetMeshScale(slot) == fresh.GetMeshScale(slot));
			}
			for (uint32_t slot = 0; slot < fresh.GetMaterialSlotCount(); slot++)
			{
				CAPTURE(slot);
				CHECK(usage.GetMaterial(slot).UVPixels == doctest::Approx(fresh.GetMaterial(slot).UVPixels));
			}
		};
		update(usage);
		for (uint32_t round = 0; round < 12; round++)
		{
			CAPTURE(round);
			for (uint32_t frame = 0; frame < 20; frame++)
			{
				std::vector<Entity> touched;
				for (uint32_t change = 0; change < 10; change++)
				{
					const float kind = random(0.0f, 1.0f);
					const size_t index = static_cast<size_t>(random(0.0f, static_cast<float>(proxies.size()) - 0.01f));
					if (kind < 0.15f)
						add();
					else if (kind < 0.3f)
					{
						std::erase(touched, proxies[index]);
						scene.DestroyEntity(proxies[index]);
						proxies.erase(proxies.begin() + static_cast<std::ptrdiff_t>(index));
					}
					else
					{
						TransformComponent& transform = proxies[index].GetComponent<TransformComponent>();
						transform.Translation = glm::vec3(random(-150.0f, 150.0f), 0.0f, random(-150.0f, 150.0f));
						transform.Scale = glm::vec3(std::exp2(random(-3.0f, 3.0f)));
						proxies[index].MarkModified<TransformComponent>();
						touched.push_back(proxies[index]);
					}
				}
				view.Position = glm::dvec3(random(-20.0f, 20.0f), 0.0, random(-20.0f, 20.0f));
				update(usage);
				// What changed in this frame counts in this frame.
				const RenderScene& renderScene = RenderScene::Get(scene);
				for (Entity entity : touched)
				{
					const TransformComponent& transform = entity.GetComponent<TransformComponent>();
					if (glm::distance(glm::dvec3(transform.Translation), view.Position) < 40.0 && transform.Scale.x > 1.0f)
						CHECK(usage.GetMeshScale(renderScene.FindMeshSlot(entity.GetComponent<MeshRendererComponent>().Mesh)) >= transform.Scale.x * 0.999f);
				}
			}
			// Still for two cycles: the running one may hold what is gone.
			for (uint32_t frame = 0; frame < 12; frame++)
				update(usage);
			compare();
		}
	}

	TEST_CASE("A scene that changes more than its log holds is read whole")
	{
		Scene scene("Usage");
		std::vector<Entity> cubes;
		const uint32_t count = 1000;
		for (uint32_t index = 0; index < count; index++)
			cubes.push_back(AddProxy(scene, BuiltinAssets::CubeMesh, glm::vec3(0.0f, static_cast<float>(index % 50), 0.0f)));
		RenderScene& renderScene = SyncScene(scene);
		const uint32_t slot = renderScene.FindMeshSlot(BuiltinAssets::CubeMesh);
		const RaySceneView view = MakeView(glm::dvec3(0.0), 100.0f);
		RaySceneUsage usage;
		usage.Update(renderScene, view, {});
		CHECK(usage.GetMeshScale(slot) == 1.0f);
		// Twice as many changes as are kept, unread: the first of them, which matters, is gone from the log.
		cubes[0].GetComponent<TransformComponent>().Scale = glm::vec3(8.0f);
		std::vector<uint32_t> none;
		const uint64_t version = renderScene.GetProxyVersion();
		uint32_t rounds = 0;
		while (renderScene.GetProxyChanges(version, none) && rounds < 400)
		{
			none.clear();
			for (Entity cube : cubes)
			{
				cube.GetComponent<TransformComponent>().Translation.x = rounds % 2 == 0 ? 1.0f : 0.0f;
				cube.MarkModified<TransformComponent>();
			}
			renderScene.Sync(nullptr);
			rounds++;
		}
		REQUIRE(rounds < 400);
		usage.Update(renderScene, view, {});
		CHECK(usage.GetMeshScale(slot) == 8.0f);
		CHECK(usage.GetProxiesRead() == count);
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
