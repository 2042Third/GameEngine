#include <doctest/doctest.h>

#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Asset/AssetTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "TestHelpers.h"

#include "Strata/Asset/Asset.h"
#include "Strata/Core/JobSystem.h"
#include "Strata/GameUI/GameUIComponents.h"
#include "Strata/Renderer/GlobalIlluminationLayout.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/RendererQuality.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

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

	RendererQualitySettings HighQuality()
	{
		return RendererQuality::GetPreset(RendererQualityPreset::High);
	}

	// As a program that just started (nothing another test compiled is there): prepares the scene, renders frames of it and names every
	// pipeline one of them waited for. `shows`: whether a frame's statistics have what the scene is
	// there for, which some frame's must. `change` runs before the third frame: what a game does to a scene it shows.
	struct PreparedFrames
	{
		RendererQualitySettings Quality = HighQuality();
		SceneRenderOptions Options;
		std::function<bool(const SceneRendererStats&)> Shows;
		std::function<void()> Change;
	};

	void CheckPreparedFrames(GPUContext& gpu, Scene& scene, const PreparedFrames& frames)
	{
		PipelineCache& pipelines = Renderer::GetPipelines();
		pipelines.Clear();
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		renderer.SetQuality(frames.Quality);
		const uint32_t constructed = pipelines.GetCreatedCounts().GraphicsPipelines;
		PrepareLoadedScene(scene, [&] { return renderer.PreparePipelines(scene, frames.Options, nullptr); });
		CHECK(pipelines.GetCreatedCounts().GraphicsPipelines > constructed);
		const size_t waits = pipelines.GetWaits().size();
		bool shown = false;
		// The camera moves, so that history, motion and what enters the view come and go.
		for (uint32_t frame = 0; frame < 12; frame++)
		{
			if (frame == 2 && frames.Change)
				frames.Change();
			const SceneCamera camera = LookAt(glm::vec3(0.05f * static_cast<float>(frame), 1.0f, 6.0f), glm::vec3(0.0f));
			REQUIRE(renderer.Render(scene, camera, nullptr, frames.Options));
			shown = shown || frames.Shows(renderer.GetStats());
			gpu.GetDevice().WaitForIdle();
			RunEmptyFrame(gpu); // Structures of rays are built from one device frame to the next
		}
		CHECK(shown);
		for (size_t index = waits; index < pipelines.GetWaits().size(); index++)
			FAIL_CHECK("a frame waited for ", pipelines.GetWaits()[index]);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// What every case needs: the shared device, an application's threads and the built-in assets the scenes use.
	struct PipelineFixture
	{
		GPUContext GPU;
		ScopedJobSystem Jobs { 3, 1 };
		SceneTestAssets Assets;
		Scene Level;
		PostProcessComponent* PostProcess = nullptr;

		PipelineFixture()
		{
			REQUIRE(GPU.IsValid());
			REQUIRE(Assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
			REQUIRE(Assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
			PostProcess = &Level.CreateEntity("PostProcess").AddComponent<PostProcessComponent>();
		}

		Entity AddLamp(float sourceRadius)
		{
			Entity lamp = AddPointLight(Level, glm::vec3(0.0f, 2.0f, 2.0f), glm::vec3(1.0f), 500.0f, 10.0f);
			lamp.GetComponent<PointLightComponent>().CastShadows = true;
			lamp.GetComponent<PointLightComponent>().SourceRadius = sourceRadius;
			lamp.MarkModified<PointLightComponent>();
			return lamp;
		}
	};

}

TEST_SUITE("GPU.SceneRenderer.Pipelines")
{
	// The samples' scenes: outdoors, drawn with temporal anti-aliasing.
	TEST_CASE("The first frames of a prepared scene compile nothing: a sun and a sky, with temporal anti-aliasing and reflections")
	{
		PipelineFixture fixture;
		fixture.PostProcess->AntiAliasingMethod = AntiAliasingMode::TAA;
		fixture.PostProcess->ScreenSpaceReflections = true;
		AddSurfaces(fixture.Assets, fixture.Level);
		AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		SkyLightComponent& sky = fixture.Level.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.Source = SkyLightSource::Atmosphere;
		sky.AerialPerspective = true;
		Entity sign = fixture.Level.CreateEntity("Sign");
		sign.AddComponent<TextComponent>().Text = "Sign";
		CheckPreparedFrames(fixture.GPU, fixture.Level, { .Shows = [](const SceneRendererStats& stats)
		{
			return stats.TemporalAntiAliasing && stats.ScreenSpaceReflections && stats.Atmosphere && stats.AerialPerspective && stats.ShadowMapSize > 0 && stats.Texts > 0;
		} });
	}

	TEST_CASE("The first frames of a prepared scene compile nothing: a room of lamps and panels, with a decal and a reflection probe")
	{
		PipelineFixture fixture;
		fixture.PostProcess->AntiAliasingMethod = AntiAliasingMode::TAA;
		fixture.PostProcess->ScreenSpaceReflections = true;
		AddSurfaces(fixture.Assets, fixture.Level);
		fixture.AddLamp(0.1f);
		AddBoxLight(fixture.Level, glm::vec3(1.0f, 2.0f, 1.0f));
		Entity decal = fixture.Level.CreateEntity("Decal");
		decal.GetComponent<TransformComponent>().Translation = glm::vec3(-3.0f, 0.5f, 0.0f);
		decal.AddComponent<DecalComponent>().Material = BuiltinAssets::DefaultMaterial;
		ReflectionProbeComponent& probe = fixture.Level.CreateEntity("Probe").AddComponent<ReflectionProbeComponent>();
		probe.Capture = fixture.Assets.Add(CreateEnvironmentTexture(glm::vec3(0.5f, 0.4f, 0.3f), glm::vec3(0.1f)), "Capture");
		probe.Extents = glm::vec3(8.0f);
		CheckPreparedFrames(fixture.GPU, fixture.Level, { .Shows = [](const SceneRendererStats& stats)
		{
			return stats.TemporalAntiAliasing && stats.ScreenSpaceReflections && stats.LocalShadowLights >= 2 && stats.AreaShadowMasks > 0 && stats.DecalShading
				&& stats.ReflectionProbes == 1 && stats.ReflectionProbesPending == 0;
		} });
	}

	TEST_CASE("The first frames of a prepared scene compile nothing: Medium quality, whose reflections come in a checkerboard")
	{
		PipelineFixture fixture;
		fixture.PostProcess->AntiAliasingMethod = AntiAliasingMode::TAA;
		fixture.PostProcess->ScreenSpaceReflections = true;
		AddSurfaces(fixture.Assets, fixture.Level);
		AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		const RendererQualitySettings medium = RendererQuality::GetPreset(RendererQualityPreset::Medium);
		REQUIRE(medium.Reflections == ReflectionsQuality::Checkerboard);
		CheckPreparedFrames(fixture.GPU, fixture.Level, { .Quality = medium, .Shows = [](const SceneRendererStats& stats)
		{
			return stats.TemporalAntiAliasing && stats.ScreenSpaceReflections;
		} });
	}

	TEST_CASE("The first frames of a prepared scene compile nothing: the lowest quality, with fast approximate anti-aliasing and text")
	{
		PipelineFixture fixture;
		fixture.PostProcess->AntiAliasingMethod = AntiAliasingMode::FXAA;
		AddSurfaces(fixture.Assets, fixture.Level);
		AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		AddPointLight(fixture.Level, glm::vec3(0.0f, 2.0f, 2.0f), glm::vec3(1.0f), 500.0f, 10.0f);
		fixture.Level.CreateEntity("Text").AddComponent<TextComponent>().Text = "Text";
		CheckPreparedFrames(fixture.GPU, fixture.Level, { .Quality = RendererQuality::GetPreset(RendererQualityPreset::Low), .Shows = [](const SceneRendererStats& stats)
		{
			return !stats.TemporalAntiAliasing && stats.Texts > 0;
		} });
	}

	TEST_CASE("The first frames of a prepared scene compile nothing: morphological anti-aliasing, motion blur and an environment")
	{
		PipelineFixture fixture;
		fixture.PostProcess->AntiAliasingMethod = AntiAliasingMode::Morphological;
		fixture.PostProcess->MotionBlur = true;
		AddMesh(fixture.Level, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		fixture.Level.CreateEntity("Sky").AddComponent<SkyLightComponent>().Source = SkyLightSource::Procedural;
		PreparedFrames frames;
		frames.Options.MotionBlur = true;
		frames.Shows = [](const SceneRendererStats& stats) { return stats.MotionHistory && stats.EnvironmentLighting; };
		CheckPreparedFrames(fixture.GPU, fixture.Level, frames);
	}

	TEST_CASE("The first frames of a prepared scene compile nothing: an editor's view of an unlit scene")
	{
		PipelineFixture fixture;
		AddMesh(fixture.Level, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		PreparedFrames frames;
		frames.Options.PreviewEnvironment = true;
		frames.Options.ShowGrid = true;
		frames.Shows = [](const SceneRendererStats& stats) { return stats.PreviewLighting && stats.EnvironmentLighting; };
		CheckPreparedFrames(fixture.GPU, fixture.Level, frames);
	}

	TEST_CASE("The first frames of a prepared scene compile nothing: a lamp's prefab under the preview's sun and sky")
	{
		PipelineFixture fixture;
		AddMesh(fixture.Level, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Lamp");
		fixture.AddLamp(0.0f);
		PreparedFrames frames;
		frames.Options.PreviewEnvironment = true;
		frames.Options.PreviewWhatIsMissing = true;
		frames.Shows = [](const SceneRendererStats& stats) { return stats.PreviewLighting && stats.ShadowMapSize > 0 && stats.LocalShadowLights == 1; };
		CheckPreparedFrames(fixture.GPU, fixture.Level, frames);
	}

	TEST_CASE("Lights that are off while the scene is prepared are switched on without compiling anything")
	{
		PipelineFixture fixture;
		AddSurfaces(fixture.Assets, fixture.Level);
		Entity lamp = fixture.AddLamp(0.1f);
		Entity panel = AddBoxLight(fixture.Level, glm::vec3(1.0f, 2.0f, 1.0f));
		Entity sun = AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 0.0f);
		lamp.SetActive(false);
		const float luminance = panel.GetComponent<RectLightComponent>().Intensity;
		panel.GetComponent<RectLightComponent>().Intensity = 0.0f;
		panel.MarkModified<RectLightComponent>();
		PreparedFrames frames;
		frames.Change = [&]
		{
			lamp.SetActive(true);
			panel.GetComponent<RectLightComponent>().Intensity = luminance;
			panel.MarkModified<RectLightComponent>();
			sun.GetComponent<DirectionalLightComponent>().Intensity = 5.0f;
			sun.MarkModified<DirectionalLightComponent>();
		};
		frames.Shows = [](const SceneRendererStats& stats) { return stats.LocalShadowLights == 2 && stats.AreaShadowMasks > 0 && stats.ShadowMapSize > 0; };
		CheckPreparedFrames(fixture.GPU, fixture.Level, frames);
	}

	// Menus, HUDs and signs come from prefabs the game's scripts spawn.
	TEST_CASE("The first canvases that come after the scene was prepared compile nothing")
	{
		PipelineFixture fixture;
		fixture.PostProcess->AntiAliasingMethod = AntiAliasingMode::TAA;
		AddMesh(fixture.Level, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		const auto addCanvas = [&](UICanvasRenderMode mode)
		{
			Entity canvas = fixture.Level.CreateEntity("Canvas");
			canvas.AddComponent<UIRectComponent>();
			UICanvasComponent& component = canvas.AddComponent<UICanvasComponent>();
			component.ScaleMode = UICanvasScaleMode::ConstantPixelSize;
			component.RenderMode = mode;
			Entity image = fixture.Level.CreateChildEntity(canvas, "Image");
			image.AddComponent<UIRectComponent>().Size = glm::vec2(32.0f);
			image.AddComponent<UIImageComponent>();
		};
		PreparedFrames frames;
		frames.Change = [&]
		{
			addCanvas(UICanvasRenderMode::ScreenSpace);
			addCanvas(UICanvasRenderMode::WorldSpace);
		};
		frames.Shows = [](const SceneRendererStats& stats) { return stats.TemporalAntiAliasing && stats.Overlays.Canvases == 2; };
		CheckPreparedFrames(fixture.GPU, fixture.Level, frames);
	}

	TEST_CASE("The first frames of a prepared scene with global illumination compile nothing, whether its rays march or are traced")
	{
		PipelineFixture fixture;
		fixture.PostProcess->GlobalIllumination = true;
		AddSurfaces(fixture.Assets, fixture.Level);
		AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		// Ultra has its near probes too.
		for (const GlobalIlluminationLevel level : { GlobalIlluminationLevel::Low, GlobalIlluminationLevel::High, GlobalIlluminationLevel::Ultra, GlobalIlluminationLevel::LowTraced,
			GlobalIlluminationLevel::HighTraced, GlobalIlluminationLevel::UltraTraced })
		{
			CAPTURE(static_cast<int>(level));
			// Without ray queries the traced levels march.
			const bool traced = RendererQuality::GetMarchedGlobalIllumination(level) != level && fixture.GPU.GetDevice().GetInfo().SupportsRayQuery;
			PreparedFrames frames;
			frames.Quality.GlobalIllumination = level;
			frames.Shows = [traced](const SceneRendererStats& stats) { return stats.GlobalIllumination && stats.GlobalIlluminationRays == traced; };
			CheckPreparedFrames(fixture.GPU, fixture.Level, frames);
		}
	}

	TEST_CASE("Global illumination switched on in a running view comes once its pipelines are compiled, and no frame waits for them")
	{
		PipelineFixture fixture;
		fixture.PostProcess->GlobalIllumination = true;
		AddSurfaces(fixture.Assets, fixture.Level);
		AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		PipelineCache& pipelines = Renderer::GetPipelines();
		pipelines.Clear();
		SceneRendererSpecification specification = ExactSpecification();
		specification.WaitForPipelines = false;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		RendererQualitySettings quality = HighQuality();
		quality.GlobalIllumination = GlobalIlluminationLevel::Off;
		renderer.SetQuality(quality);
		PrepareLoadedScene(fixture.Level, [&] { return renderer.PreparePipelines(fixture.Level, {}, nullptr); });
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 6.0f), glm::vec3(0.0f));
		REQUIRE(renderer.Render(fixture.Level, camera));
		const size_t waits = pipelines.GetWaits().size();
		// Renders until a frame has the light of `level`; the first after the change cannot, unless nothing was left to compile.
		const auto switchTo = [&](GlobalIlluminationLevel level, bool before)
		{
			CAPTURE(static_cast<int>(level));
			quality.GlobalIllumination = level;
			renderer.SetQuality(quality);
			const GlobalIlluminationLayout wanted = *GlobalIllumination::ComputeLayout(level);
			const auto arrived = [&]
			{
				const GlobalIlluminationLayout* layout = renderer.GetGlobalIlluminationLayout();
				return layout && layout->Levels.size() == wanted.Levels.size() && layout->Levels.front().Dimensions == wanted.Levels.front().Dimensions
					&& layout->NearProbes.Cascades.size() == wanted.NearProbes.Cascades.size() && layout->Rays == wanted.Rays;
			};
			REQUIRE(renderer.Render(fixture.Level, camera));
			CHECK_FALSE(arrived());
			CHECK(renderer.GetStats().GlobalIllumination == before); // As the view was
			CHECK(renderer.GetStats().GlobalIlluminationWaitsForPipelines);
			CHECK(renderer.GetStats().GlobalIlluminationPending);
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationSettled);
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
			while (!arrived() && std::chrono::steady_clock::now() < deadline)
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
				REQUIRE(renderer.Render(fixture.Level, camera));
				fixture.GPU.GetDevice().WaitForIdle();
				RunEmptyFrame(fixture.GPU);
			}
			CHECK(arrived());
			CHECK(renderer.GetStats().GlobalIllumination);
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationWaitsForPipelines);
			// The light before this one settles: that says nothing of the next.
			for (uint32_t frame = 0; frame < RenderData::c_GIMaxSettleFrames + 16 && !renderer.GetStats().GlobalIlluminationSettled; frame++)
			{
				REQUIRE(renderer.Render(fixture.Level, camera));
				fixture.GPU.GetDevice().WaitForIdle();
				RunEmptyFrame(fixture.GPU);
			}
			CHECK(renderer.GetStats().GlobalIlluminationSettled);
			CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "a frame waited for ", DescribeWaitsSince(waits));
		};
		switchTo(GlobalIlluminationLevel::High, false);
		switchTo(GlobalIlluminationLevel::Ultra, true); // High's light until Ultra's near probes can be drawn
		// The rays' passes, and the structures' and skinning's pipelines they need.
		if (fixture.GPU.GetDevice().GetInfo().SupportsRayQuery)
			switchTo(GlobalIlluminationLevel::HighTraced, true);
		// Off is off at once.
		quality.GlobalIllumination = GlobalIlluminationLevel::Off;
		renderer.SetQuality(quality);
		CHECK_FALSE(renderer.GetGlobalIlluminationLayout());
		REQUIRE(renderer.Render(fixture.Level, camera));
		CHECK_FALSE(renderer.GetStats().GlobalIllumination);
		CHECK(renderer.GetStats().GlobalIlluminationSettled);

		// A renderer of single pictures has it in the frame that asks for it.
		pipelines.Clear();
		SceneRenderer pictures(ExactSpecification());
		pictures.SetViewportSize(c_Size, c_Size);
		quality.GlobalIllumination = GlobalIlluminationLevel::High;
		pictures.SetQuality(quality);
		REQUIRE(pictures.Render(fixture.Level, camera));
		CHECK(pictures.GetStats().GlobalIllumination);
		CHECK(fixture.GPU.GetNewErrorCount() == 0);
	}

	TEST_CASE("A renderer of a game compiles what only tools draw with when a frame asks for it, never before")
	{
		PipelineFixture fixture;
		AddMesh(fixture.Level, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		SceneRendererSpecification specification = ExactSpecification();
		specification.EntityIDs = false;
		PipelineCache& pipelines = Renderer::GetPipelines();
		const auto countCompiled = [&](const SceneRenderOptions& options)
		{
			pipelines.Clear();
			const uint32_t before = pipelines.GetCreatedCounts().GraphicsPipelines;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			PrepareLoadedScene(fixture.Level, [&] { return renderer.PreparePipelines(fixture.Level, options, nullptr); });
			const size_t waits = pipelines.GetWaits().size();
			REQUIRE(renderer.Render(fixture.Level, LookAt(glm::vec3(0.0f, 1.0f, 6.0f), glm::vec3(0.0f)), nullptr, options));
			CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "a frame waited for ", DescribeWaitsSince(waits));
			return pipelines.GetCreatedCounts().GraphicsPipelines - before;
		};
		SceneRenderOptions tools;
		tools.ShowGrid = true;
		const uint32_t game = countCompiled({});
		CHECK(countCompiled(tools) > game);
		CHECK(fixture.GPU.GetNewErrorCount() == 0);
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
		PrepareLoadedScene(scene, [&] { return renderer.PreparePipelines(scene, {}, nullptr); });
		const size_t waits = pipelines.GetWaits().size();
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 6.0f), glm::vec3(0.0f));
		REQUIRE(renderer.Render(scene, camera));
		const AssetHandle tube = assets.Add(CreateSkinnedTube({ .Joints = 3, .RingsPerJoint = 4, .Sides = 12, .JointLength = 0.5f, .Radius = 0.15f }), "Tube");
		Entity arm = AddMesh(scene, tube, UUID::Null(), glm::vec3(1.0f, 0.0f, 0.0f), "Arm");
		arm.AddComponent<SkinComponent>().Animator = arm.GetComponent<IDComponent>().ID;
		poses.Poses[arm.GetHandle()] = BentChain(3, 1, 0.5f);
		for (uint32_t frame = 0; frame < 6; frame++)
		{
			REQUIRE(renderer.Render(scene, camera));
			CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "frame ", frame, " waited for ", DescribeWaitsSince(waits));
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
			PrepareLoadedScene(scene, [&] { return renderer.PreparePipelines(scene, {}, nullptr); });
			const PipelineCache::Counts& after = pipelines.GetCreatedCounts();
			return after.GraphicsPipelines + after.ComputePipelines - before.GraphicsPipelines - before.ComputePipelines;
		};
		Scene plain;
		AddNeutralPostProcess(plain);
		AddMesh(plain, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		{
			SceneRenderer renderer(ExactSpecification());
			const uint64_t requests = pipelines.GetPrepareRequestCount();
			CHECK(renderer.PreparePipelines(plain, {}, nullptr));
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
