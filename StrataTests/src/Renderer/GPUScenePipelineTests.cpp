#include <doctest/doctest.h>

#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Asset/AssetTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "TestHelpers.h"

#include "Strata/Asset/Asset.h"
#include "Strata/Core/JobSystem.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Scene/SceneWorkBudget.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <thread>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = 64;

	// All a renderer knows of a project's characters before one comes: that there is a skeleton.
	class NamedSkeleton final : public Asset
	{
	public:
		AssetType GetType() const override { return AssetType::Skeleton; }
	};

	// Prepares a loaded scene as the program that loads it does, over frames.
	void PrepareScene(Scene& scene, SceneRenderer& renderer, const SceneRenderOptions& options = {})
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
		bool ready = false;
		while (!ready && std::chrono::steady_clock::now() < deadline)
		{
			SceneWorkBudget budget = SceneWorkBudget::ForFrame(scene.GetSettings());
			const bool complete = RenderScene::PrepareLoadedScene(scene, budget);
			ready = renderer.PreparePipelines(scene, options, nullptr, 2) && complete;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE(ready);
	}

	Entity AddBoxLight(Scene& scene, const glm::vec3& position)
	{
		Entity entity = scene.CreateEntity("Panel");
		entity.GetComponent<TransformComponent>().Translation = position;
		RectLightComponent& light = entity.AddComponent<RectLightComponent>();
		light.CastShadows = true;
		light.TwoSided = true;
		return entity;
	}

	AssetHandle AddMaterial(SceneTestAssets& assets, const std::function<void(MaterialProperties&)>& edit)
	{
		MaterialProperties properties;
		edit(properties);
		return assets.AddMaterial(properties);
	}

	// A material of every kind of draw, each also mirrored.
	void AddSurfaces(SceneTestAssets& assets, Scene& scene)
	{
		const AssetHandle materials[] = {
			AddMaterial(assets, [](MaterialProperties& material) { material.Roughness = 0.3f; }),
			AddMaterial(assets, [](MaterialProperties& material) { material.DoubleSided = true; }),
			AddMaterial(assets, [](MaterialProperties& material) { material.AlphaMode = MaterialAlphaMode::Mask; }),
			AddMaterial(assets, [](MaterialProperties& material) { material.AlphaMode = MaterialAlphaMode::Blend; }),
			AddMaterial(assets, [](MaterialProperties& material) { material.Transmission = 0.8f; }),
			AddMaterial(assets, [](MaterialProperties& material) { material.UVProjection = MaterialUVProjection::BoxWorld; }),
			AddMaterial(assets, [](MaterialProperties& material) { material.Ripples = 0.5f; }),
		};
		float x = -3.0f;
		for (const AssetHandle material : materials)
		{
			AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(x, 0.0f, 0.0f), "Surface");
			Entity mirrored = AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(x, 1.2f, 0.0f), "Mirrored");
			mirrored.GetComponent<TransformComponent>().Scale.x = -1.0f;
			mirrored.MarkModified<TransformComponent>();
			x += 1.0f;
		}
	}

}

TEST_SUITE("GPU.SceneRenderer.Pipelines")
{
	TEST_CASE("A prepared scene's first frames compile nothing")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ScopedJobSystem jobs(3, 1);
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		Scene scene;
		PostProcessComponent& postProcess = scene.CreateEntity("PostProcess").AddComponent<PostProcessComponent>();
		RendererQualitySettings quality = RendererQuality::GetPreset(RendererQualityPreset::High);
		SceneRenderOptions options;

		SUBCASE("A sun and a sky, with temporal anti-aliasing and reflections")
		{
			postProcess.ScreenSpaceReflections = true;
			AddSurfaces(assets, scene);
			AddSun(scene, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
			SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
			sky.Source = SkyLightSource::Atmosphere;
			sky.AerialPerspective = true;
		}
		SUBCASE("A room of lamps and panels, with a decal")
		{
			postProcess.ScreenSpaceReflections = true;
			AddSurfaces(assets, scene);
			Entity lamp = AddPointLight(scene, glm::vec3(0.0f, 2.0f, 2.0f), glm::vec3(1.0f), 500.0f, 10.0f);
			lamp.GetComponent<PointLightComponent>().CastShadows = true;
			lamp.GetComponent<PointLightComponent>().SourceRadius = 0.1f;
			lamp.MarkModified<PointLightComponent>();
			AddBoxLight(scene, glm::vec3(1.0f, 2.0f, 1.0f));
			Entity decal = scene.CreateEntity("Decal");
			decal.GetComponent<TransformComponent>().Translation = glm::vec3(-3.0f, 0.5f, 0.0f);
			decal.AddComponent<DecalComponent>().Material = BuiltinAssets::DefaultMaterial;
		}
		SUBCASE("The lowest quality, with fast approximate anti-aliasing and text")
		{
			quality = RendererQuality::GetPreset(RendererQualityPreset::Low);
			postProcess.AntiAliasingMethod = AntiAliasingMode::FXAA;
			AddSurfaces(assets, scene);
			AddSun(scene, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
			AddPointLight(scene, glm::vec3(0.0f, 2.0f, 2.0f), glm::vec3(1.0f), 500.0f, 10.0f);
			scene.CreateEntity("Text").AddComponent<TextComponent>().Text = "Text";
		}
		SUBCASE("Morphological anti-aliasing, motion blur and an environment")
		{
			postProcess.AntiAliasingMethod = AntiAliasingMode::Morphological;
			postProcess.MotionBlur = true;
			options.MotionBlur = true;
			AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
			scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		}
		SUBCASE("An editor's view of an unlit scene")
		{
			AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
			options.PreviewEnvironment = true;
			options.ShowGrid = true;
		}

		// As a program that just started: nothing another test compiled is there.
		PipelineCache& pipelines = Renderer::GetPipelines();
		pipelines.Clear();
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		renderer.SetQuality(quality);
		const uint32_t constructed = pipelines.GetCreatedCounts().GraphicsPipelines;
		PrepareScene(scene, renderer, options);
		CHECK(pipelines.GetCreatedCounts().GraphicsPipelines > constructed);
		const uint32_t waits = pipelines.GetWaitCount();
		// The camera moves, so that history, motion and what enters the view come and go.
		for (uint32_t frame = 0; frame < 12; frame++)
		{
			const SceneCamera camera = LookAt(glm::vec3(0.05f * static_cast<float>(frame), 1.0f, 6.0f), glm::vec3(0.0f));
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			CHECK_MESSAGE(pipelines.GetWaitCount() == waits, "frame ", frame, " waited for ", pipelines.GetLastWait());
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The first character that comes into a prepared scene compiles nothing")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ScopedJobSystem jobs(3, 1);
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		// The project has characters; the scene, at first, has none.
		assets.Add(CreateRef<NamedSkeleton>(), "Skeleton");
		Scene scene;
		AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		AddSun(scene, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		TestSkinningPoses poses;
		REQUIRE(scene.RegisterService<ISkinningPoses>(poses));

		PipelineCache& pipelines = Renderer::GetPipelines();
		pipelines.Clear();
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		PrepareScene(scene, renderer);
		const uint32_t waits = pipelines.GetWaitCount();
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 6.0f), glm::vec3(0.0f));
		REQUIRE(renderer.Render(scene, camera));
		const AssetHandle tube = assets.Add(CreateSkinnedTube({ .Joints = 3, .RingsPerJoint = 4, .Sides = 12, .JointLength = 0.5f, .Radius = 0.15f }), "Tube");
		Entity arm = AddMesh(scene, tube, UUID::Null(), glm::vec3(1.0f, 0.0f, 0.0f), "Arm");
		arm.AddComponent<SkinComponent>().Animator = arm.GetComponent<IDComponent>().ID;
		poses.Poses[arm.GetHandle()] = BentChain(3, 1, 0.5f);
		for (uint32_t frame = 0; frame < 6; frame++)
		{
			REQUIRE(renderer.Render(scene, camera));
			CHECK_MESSAGE(pipelines.GetWaitCount() == waits, "frame ", frame, " waited for ", pipelines.GetLastWait());
			gpu.GetDevice().WaitForIdle();
		}
		CHECK_FALSE(poses.Reported.empty()); // It was drawn
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Preparing asks for what a scene needs, and for nothing without its copy on the GPU")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ScopedJobSystem jobs(3, 1);
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		PipelineCache& pipelines = Renderer::GetPipelines();
		const auto countPrepared = [&](Scene& scene)
		{
			pipelines.Clear();
			SceneRenderer renderer(ExactSpecification());
			const PipelineCache::Counts before = pipelines.GetCreatedCounts();
			PrepareScene(scene, renderer);
			const PipelineCache::Counts& after = pipelines.GetCreatedCounts();
			return after.GraphicsPipelines + after.ComputePipelines - before.GraphicsPipelines - before.ComputePipelines;
		};
		Scene plain;
		AddNeutralPostProcess(plain);
		AddMesh(plain, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		{
			SceneRenderer renderer(ExactSpecification());
			const uint64_t requests = pipelines.GetPrepareRequestCount();
			CHECK(renderer.PreparePipelines(plain, {}, nullptr, 2));
			CHECK(pipelines.GetPrepareRequestCount() == requests);
		}
		Scene lit;
		AddNeutralPostProcess(lit);
		AddSurfaces(assets, lit);
		AddSun(lit, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		AddBoxLight(lit, glm::vec3(1.0f, 2.0f, 1.0f));
		const uint32_t few = countPrepared(plain);
		const uint32_t many = countPrepared(lit);
		CHECK(few > 0);
		CHECK(many > few * 2);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
