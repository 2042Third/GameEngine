#include <doctest/doctest.h>

#include "FeatureTest/FeatureTestUtils.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/PathTracingTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Animation/AnimationPreview.h"
#include "Strata/Core/FrameProfiler.h"
#include "Strata/Renderer/GlobalIlluminationLayout.h"
#include "Strata/Renderer/RenderLights.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Scene/Entity.h"
#if ST_WITH_VFX
	#include "Strata/VFX/EffectsSystem.h"
	#include "Strata/VFX/ParticleWorld.h"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Width = 320;
	constexpr uint32_t c_Height = 180;

	// A yellow HUD pixel (the HUD text color is (1, 0.9, 0.2), drawn with exact display colors).
	bool IsHudPixel(const glm::u8vec4& pixel)
	{
		return pixel.r > 200 && pixel.g > 170 && pixel.b < 120;
	}

}

TEST_SUITE("GPU.FeatureTest")
{
	TEST_CASE("The feature scene renders its meshes, lights, sky, text and game UI")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// Created after the device, so the asset manager uploads meshes and textures to it.
		FeatureProject project;
		LoadAllAssets(*project.GetAssetManager());
		const Ref<Scene> scene = project.LoadStartScene();

		const Entity cameraEntity = scene->GetPrimaryCameraEntity();
		REQUIRE(cameraEntity.IsValid());
		CHECK(cameraEntity.GetName() == "Main Camera");
		const SceneCamera camera = SceneCamera::FromEntity(*scene, cameraEntity, static_cast<float>(c_Width) / static_cast<float>(c_Height));

		// The project's Graphics Quality (FeatureTest.stproj's Custom value), applied as programs apply it.
		const RendererQualitySettings& quality = RendererQuality::GetProjectQuality();
		CHECK(quality.Preset == RendererQualityPreset::Custom);
		CHECK(quality.ShadowResolution == ShadowMapResolution::Size1024);
		CHECK(quality.ShadowCascades == 3);
		CHECK(quality.LocalShadowAtlasSize == 2048);
		CHECK(quality.LocalShadowMaxTile == 512);
		CHECK(quality.MaxShadowedLocalLights == 8);
		CHECK(quality.LocalShadowViewsPerFrame == 20);
		CHECK(quality.LocalShadowSoftness == LocalShadowFilter::LightSize); // The Lamp's and the spot light's shadows soften by their size
		CHECK(quality.LODErrorPixels == 1.5f);
		CHECK(quality.MinProjectedPixels == 0.75f);
		CHECK(quality.AmbientOcclusionQuality == AmbientOcclusionLevel::Low);
		CHECK(quality.EnvironmentResolution == 256);
		CHECK(quality.GlobalIllumination == GlobalIlluminationLevel::Low);
		CHECK(quality.EffectsDensity == 0.75f);
		CHECK(quality.PlanarReflections == PlanarReflectionsLevel::TwoFull);

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Width, c_Height);
		renderer.SetQuality(quality);
		// A few frames, as an application renders them: assets finish uploading and the environment is prepared. The scene's
		// post-processing is temporal anti-aliasing: the still view's history grows with each frame.
		for (uint32_t frame = 0; frame < 4; frame++)
		{
			project.GetAssetManager()->Update();
			REQUIRE(renderer.Render(*scene, camera));
			CHECK(renderer.GetStats().TemporalAntiAliasing);
			CHECK(renderer.GetStats().TemporalFrames == frame + 1);
			// The Post Process asks for global illumination and the project's row runs Low's layout: the field is joined from the
			// first frame (everything is loaded, and a cut voxelizes the whole scene).
			CHECK(renderer.GetStats().GlobalIllumination);
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationPending);
		}
		// Low's layout, and the scene's material table (its first 256 entries).
		CHECK(renderer.GetGlobalIlluminationMemoryBytes() == GlobalIllumination::ComputeLayout(GlobalIlluminationLevel::Low)->GetMemoryBytes()
			+ 256 * sizeof(RenderData::GIMaterial));

		const SceneRendererStats& stats = renderer.GetStats();
		CHECK(stats.Rendered);
		CHECK(stats.PendingAssets == 0);
		CHECK(stats.Quality == quality);
		CHECK(stats.ShadowMapSize == 1024);
		// The GPU culls the scene and builds its draws wherever the device can (the default).
		CHECK(stats.GPUDriven == gpu.GetDevice().GetInfo().SupportsDrawIndirectFirstInstance);

		// The checker texture (64x64) loads its resident tail first and its finest level streams in as the platform needs it
		// (TextureStreamer); the other textures are no larger than the tail.
		const Ref<AssetManagerBase> assets = project.GetAssetManager();
		for (int32_t frame = 0; frame < 120; frame++)
		{
			const AssetDetailStats detail = assets->GetStats().Detail;
			if (detail.LevelsRaised > 0 && detail.Reads == 0 && detail.Changes == 0)
				break;
			assets->Update();
			REQUIRE(renderer.Render(*scene, camera));
		}
		CHECK(assets->GetStats().PartialLoads >= 1);
		CHECK(assets->GetStats().Detail.LevelsRaised >= 1);
		CHECK(stats.PendingAssets == 0);
		// The Lamp's shadow softens by its size once its views are drawn for the soft filter, through its mask on opaque surfaces.
		CHECK(stats.LocalShadowSoftLights >= 1);
		CHECK(stats.LocalShadowSoftMasks >= 1);
		CHECK(stats.EnvironmentLighting); // The sky light's HDR environment map
		CHECK(stats.HeightFog);           // The Fog entity's
		CHECK(stats.ReflectionProbes == 2); // The Probe entity's and the Room Lit By Place's, converted
		CHECK(stats.ReflectionProbesPending == 0);
		CHECK(stats.RoomLights == 1); // The Room Lit By Place's RoomLight
		CHECK(stats.Rooms == 2); // It and the Room Without Haze, a probe without a capture (so none of the probes above)
		CHECK(stats.ScreenSpaceReflections); // The TAA Post Process's, traced from the history's second frame on
		// For the Glass Pane (FeatureGlass.stmat's transmission), and of the resolved picture for the next frame's Spatial reflections.
		CHECK(stats.SceneColorCopies == 2);
		CHECK(GetLightCounts(renderer).Lights >= 2); // The sun, plus the point and spot lights in view (the GPU's count on its path)
		// The Feature Rect Light: drawn and in view (the GPU's count on its path). AreaLightShading alone holds for any rect light
		// in the scene, lit or not, drawn or not.
		CHECK(GetLightCounts(renderer).AreaLights >= 1);
		CHECK(stats.AreaLightShading);
		// The Feature Decal and the Feature Splat (a picture whose alpha its import made) lie on the ground in view: the opaque
		// pass draws with the decal forms (this run's path; the decal suite covers both). The Feature Decal Switches, every switch off, changes nothing and is not drawn.
		CHECK(stats.Decals == 2);
		CHECK(stats.DecalShading);
		CHECK(GetDrawnCounts(renderer).Instances >= 8);
		CHECK(stats.Texts == 2); // The HUD (with the project's font) and the world-space sign
		CHECK(stats.TextGlyphs > 0);

		// Meshes are where the scene puts them: the entity-ID buffer under points of their surfaces.
		struct VisiblePoint
		{
			std::string_view Entity;
			glm::vec3 Position;
		};
		const VisiblePoint points[] = {
			{ "Ground", { 1.5f, 0.0f, 6.0f } },
			{ "Platform", { -4.0f, 1.25f, 1.5f } },  // The imported mesh (top face)
			{ "Ball", { -4.0f, 4.0f, 0.0f } },       // Built-in sphere with an imported material
			{ "Crate", { 6.0f, 2.0f, 2.0f } },       // Prefab instance
			{ "Pill Visual", { 2.0f, 3.1f, 0.0f } },
			{ "Compound Box Visual", { 5.0f, 3.25f, -2.0f } },
			{ "Glass Pane", { -1.5f, 1.5f, 4.05f } }, // Glass writes its entity ids
		};
		for (const VisiblePoint& point : points)
		{
			INFO("Entity ", std::string(point.Entity));
			const Entity expected = scene->FindEntityByName(point.Entity);
			REQUIRE(expected.IsValid());
			const glm::uvec2 pixel = ProjectToPixel(camera, point.Position, c_Width, c_Height);
			REQUIRE(pixel.x < c_Width);
			REQUIRE(pixel.y < c_Height);
			CHECK(renderer.GetEntityAt(*scene, pixel.x, pixel.y) == expected);
		}

		// The HUD text is drawn with the project's block font in the top-left corner, and nowhere near the bottom right.
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetOutputTexture(), image));
		REQUIRE(image.Width == c_Width);
		uint32_t hudPixels = 0;
		for (uint32_t y = 0; y < c_Height / 4; y++)
		{
			for (uint32_t x = 0; x < c_Width / 2; x++)
				hudPixels += IsHudPixel(GetPixelRGBA8(image, x, y)) ? 1 : 0;
		}
		CHECK(hudPixels > 100);
		CHECK_FALSE(IsHudPixel(GetPixelRGBA8(image, c_Width - 2, c_Height - 2)));

		// The menu canvas in the top-right corner (ScaleWithScreen at 1280x720: a quarter of its units here): its panel's dark
		// blue in its left padding, over the scene; without the game UI the scene shows there. The world sign is a canvas in
		// the scene: drawn either way.
		CHECK(stats.Overlays.Canvases == 3);
		CHECK(stats.Overlays.Elements >= 20);
		CHECK(stats.Overlays.PendingGlyphs == 0);
		const glm::u8vec4 panel = GetPixelRGBA8(image, 236, 37);
		CHECK(panel.b > panel.r);
		CHECK(panel.r < 60);
		CHECK(panel.b < 100);
		SceneRenderOptions hidden;
		hidden.DrawScreenSpaceText = false;
		REQUIRE(renderer.Render(*scene, camera, nullptr, hidden));
		CHECK(renderer.GetStats().Overlays.HiddenCanvases == 2);
		CHECK(renderer.GetStats().Overlays.Canvases == 1);
		ReadbackImage withoutUI;
		REQUIRE(Renderer::ReadTexture(renderer.GetOutputTexture(), withoutUI));
		CHECK(GetPixelRGBA8(withoutUI, 236, 37) != panel);

		// The GPU's time per stage of the scene's frames resolves, frames as an application runs them (where the device writes
		// timestamps).
		if (Renderer::GetGPUProfiler().IsEnabled())
		{
			for (int32_t frame = 0; frame < 2; frame++)
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				REQUIRE(renderer.Render(*scene, camera));
				gpu.GetDevice().EndFrame();
			}
			renderer.ResolveGPUStats(true);
			const SceneRendererGPUStats& gpuStats = renderer.GetGPUStats();
			REQUIRE(gpuStats.HasTimes);
			CHECK(gpuStats.BusyMs > 0.0f);
			const RendererGPUStages& stages = RendererGPUStages::Get();
			const auto stageMs = [&gpuStats](FrameStageID stage)
			{
				for (const GPUStageTime& time : gpuStats.StageMs)
				{
					if (time.Stage == stage)
						return time.Milliseconds;
				}
				return -1.0f;
			};
			CHECK(stageMs(stages.Setup) >= 0.0f);
			CHECK(stageMs(stages.Shadows) > 0.0f);
			CHECK(stageMs(stages.Prepass) > 0.0f);
			CHECK(stageMs(stages.Opaque) > 0.0f);
			CHECK(stageMs(stages.Post) > 0.0f);
			CHECK(stageMs(stages.Overlays) >= 0.0f); // The HUD text
			CHECK(stageMs(FrameProfiler::Get().FindStage("GPU.UI")) >= 0.0f); // The menu canvas and the world sign
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The feature scene shows in the path-traced view, which names what of it is left out")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		FeatureProject project;
		LoadAllAssets(*project.GetAssetManager());
		const Ref<Scene> scene = project.LoadStartScene();
		const Entity cameraEntity = scene->GetPrimaryCameraEntity();
		REQUIRE(cameraEntity.IsValid());
		const SceneCamera camera = SceneCamera::FromEntity(*scene, cameraEntity, 1.0f);
		SceneRenderer renderer;
		renderer.SetViewportSize(c_Height, c_Height);
		// The frame's light, before the path-traced picture takes the renderer's image.
		for (uint32_t frame = 0; frame < 16; frame++)
		{
			RunEmptyFrame(gpu);
			project.GetAssetManager()->Update();
			REQUIRE(renderer.Render(*scene, camera, nullptr, SceneRenderOptions {}));
		}
		const std::vector<glm::vec3> drawn = ReadPicture(renderer);
		const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, *scene, camera, PathOptions(16), [&]() { project.GetAssetManager()->Update(); });
		// Its sun, its sky and its surfaces: nothing broken, and no black picture.
		double sum = 0.0;
		for (const glm::vec3& value : picture)
		{
			REQUIRE(std::isfinite(value.r + value.g + value.b));
			sum += value.g / static_cast<double>(picture.size());
		}
		CHECK(sum > 0.0);
		CHECK(renderer.GetStats().RayScene.MeshesWaiting == 0);
		CHECK(renderer.GetStats().RayScene.Characters.Characters == 2);
		// One frame of the anti-aliasing, few samples and what the view leaves out: a coarse bound, which a sun, a sky or lamps gone missing pass.
		const PictureDistance apart = ComparePictures(drawn, picture, c_Height);
		MESSAGE("The frame against the path-traced picture: ", apart.Whole * 100.0f, "% apart, a block at most ", apart.Block * 100.0f, "%");
		CHECK(apart.Whole < 0.5f);
		// The Feature Decal and the Feature Splat: the Feature Decal Switches, every switch off, lacks nowhere.
		CHECK(DescribeMissing(renderer) == "refraction in glass, clear coat, occlusion maps (on purpose), 2 decals");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

#if ST_WITH_VFX
	TEST_CASE("The Feature Mirror shows the feature scene: its meshes, glass, decals, lights, text and sky")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!gpu.GetDevice().GetInfo().SupportsClipDistance)
		{
			MESSAGE("skipped: the device has no clip distances");
			return;
		}
		FeatureProject project;
		LoadAllAssets(*project.GetAssetManager());
		const Ref<Scene> scene = project.LoadStartScene();
		const Entity mirror = scene->FindEntityByName("Feature Mirror");
		REQUIRE(mirror.IsValid());
		scene->UpdateWorldTransforms();
		// From three meters before it, a little aside.
		const glm::mat4& world = mirror.GetComponent<WorldTransformComponent>().Matrix;
		const glm::vec3 center(world[3]);
		const glm::vec3 normal = glm::normalize(glm::cross(glm::vec3(world[2]), glm::vec3(world[0])));
		const SceneCamera camera = LookAt(center + normal * 3.0f + glm::normalize(glm::vec3(world[0])) * 0.8f, center,
			static_cast<float>(c_Width) / static_cast<float>(c_Height));
		SceneRendererSpecification specification;
		specification.MaxPlanarReflections = SceneRendererSpecification::c_MaxPlanarReflections; // As the programs do
		specification.SpreadLightingUpdates = false;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Width, c_Height);
		renderer.SetQuality(RendererQuality::GetProjectQuality());
		for (uint32_t frame = 0; frame < 4; frame++)
		{
			project.GetAssetManager()->Update();
			REQUIRE(renderer.Render(*scene, camera));
			REQUIRE(renderer.GetStats().PlanarReflections == 1);
		}
		const PlanarReflection& reflection = renderer.GetPlanarReflections().front();
		CHECK(reflection.Entity == mirror.GetHandle());
		CHECK(reflection.State == PlanarReflectionOrder::State::Drawn);
		SceneRenderer* mirrored = renderer.FindPlanarRenderer(mirror.GetHandle());
		REQUIRE(mirrored);
		CHECK(mirrored->GetStats().EnvironmentLighting);
		CHECK(mirrored->GetStats().HeightFog);
		CHECK(GetDrawnCounts(*mirrored).Instances > 0);
		// Something other than one color.
		ReadbackImage picture;
		REQUIRE(Renderer::ReadTexture(reflection.Color, picture));
		float darkest = std::numeric_limits<float>::max();
		float brightest = 0.0f;
		for (uint32_t y = 0; y < picture.Height; y++)
		{
			for (uint32_t x = 0; x < picture.Width; x++)
			{
				const float green = ReadHalfTexel(picture, x, y).y;
				REQUIRE(std::isfinite(green));
				darkest = std::min(darkest, green);
				brightest = std::max(brightest, green);
			}
		}
		CHECK(brightest > 1.5f * darkest);

		// And the water it lies on takes it: with and without the planes the view differs.
		const auto draw = [&](bool planes)
		{
			SceneRenderOptions options;
			options.PreExposure = 1.0f;
			options.PlanarReflections = planes;
			for (uint32_t frame = 0; frame < 4; frame++)
				REQUIRE(renderer.Render(*scene, camera, nullptr, options));
			CHECK(renderer.GetStats().PlanarReflections == (planes ? 1u : 0u));
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
			return image;
		};
		const ReadbackImage with = draw(true);
		const ReadbackImage without = draw(false);
		uint32_t changed = 0;
		for (uint32_t y = 0; y < with.Height; y++)
		{
			for (uint32_t x = 0; x < with.Width; x++)
				changed += std::abs(ReadHalfTexel(with, x, y).y - ReadHalfTexel(without, x, y).y) > 0.02f * ReadHalfTexel(without, x, y).y ? 1u : 0u;
		}
		CAPTURE(changed);
		CHECK(changed > 500);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The running feature scene simulates its effects on the GPU and draws them, its colliders gathered for them, its light lit")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		FeatureProject project;
		LoadAllAssets(*project.GetAssetManager());
		const Ref<Scene> scene = project.LoadStartScene();
		const Entity cameraEntity = scene->GetPrimaryCameraEntity();
		REQUIRE(cameraEntity.IsValid());
		const SceneCamera camera = SceneCamera::FromEntity(*scene, cameraEntity, static_cast<float>(c_Width) / static_cast<float>(c_Height));
		SceneRenderer renderer;
		renderer.SetViewportSize(c_Width, c_Height);
		renderer.SetQuality(RendererQuality::GetProjectQuality());

		// Simulate: physics and effects run, scripts do not (the feature scripts run in StrataEditor.FeatureTest).
		scene->OnRuntimeStart(SceneRuntimeMode::Simulate);
		EffectsSystem* effects = scene->GetSystem<EffectsSystem>();
		REQUIRE(effects);
		const ParticleWorld& world = effects->GetWorld();
		uint64_t simulated = 0;
		bool gatheredCollider = false;
		SceneEffectStats stats;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		do
		{
			project.GetAssetManager()->Update();
			scene->OnUpdateRuntime(scene->GetFixedTimestep());
			REQUIRE(renderer.Render(*scene, camera));
			Renderer::GetDevice()->waitForIdle();
			stats = renderer.GetStats().Effects;
			simulated += stats.SimulatedSteps;
			// The Fire's Embers collide with the physics world's colliders (Collision > Colliders): its step gathered some.
			if (const ParticleStepRecord* record = world.FindStep(world.GetLatestStep()))
				gatheredCollider = gatheredCollider || !record->Primitives.empty();
		} while ((stats.DrawnParticles == 0 || !gatheredCollider) && std::chrono::steady_clock::now() < deadline);
		CHECK(simulated > 0);
		CHECK(stats.DrawnInstances >= 1);
		CHECK(stats.AliveParticles > 0);
		CHECK(stats.DrawnParticles > 0);
		CHECK(gatheredCollider);
		// The effect's Light module lights the scene through a transient light, which its render scene keeps.
		const RenderLights& lights = RenderScene::Get(*scene).GetLights();
		CHECK(lights.GetTransientCount() >= 1);
		CHECK(lights.GetDroppedTransientCount() == 0);

		// The feature water ripples as time goes on, and only then: seen from close above, without
		// anti-aliasing, whose jitter moves every frame.
		for (const auto [entity, postProcess] : scene->GetRegistry().view<PostProcessComponent>().each())
			postProcess.AntiAliasing = false;
		const Entity water = scene->FindEntityByName("Feature Water");
		REQUIRE(water.IsValid());
		const glm::vec3 middle(scene->GetWorldTransform(water)[3]);
		SceneRenderer still(ExactSpecification());
		still.SetViewportSize(c_Height, c_Height);
		const auto drawWater = [&]()
		{
			SceneRenderOptions options;
			options.PreExposure = 1.0f;
			REQUIRE(still.Render(*scene, LookAt(middle + glm::vec3(0.0f, 1.5f, 0.1f), middle, 1.0f, 30.0f), nullptr, options));
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(still.GetHDRTexture(), image));
			return image;
		};
		const auto countChanged = [](const ReadbackImage& a, const ReadbackImage& b)
		{
			uint32_t changed = 0;
			for (uint32_t y = 0; y < a.Height; y++)
			{
				for (uint32_t x = 0; x < a.Width; x++)
					changed += std::abs(ReadHalfTexel(a, x, y).y - ReadHalfTexel(b, x, y).y) > 0.005f * ReadHalfTexel(a, x, y).y ? 1u : 0u;
			}
			return changed;
		};
		for (int frame = 0; frame < 4; frame++)
			drawWater();
		const ReadbackImage before = drawWater();
		const uint32_t atRest = countChanged(before, drawWater());
		for (int step = 0; step < 6; step++)
			scene->OnUpdateRuntime(scene->GetFixedTimestep());
		const uint32_t moved = countChanged(before, drawWater());
		CAPTURE(atRest);
		CAPTURE(moved);
		CHECK(atRest < c_Height * c_Height / 100);
		CHECK(moved > c_Height * c_Height / 3);
		scene->OnRuntimeStop();
		CHECK(gpu.GetNewErrorCount() == 0);
	}
#endif

	TEST_CASE("The skinned arm shows the pose of an animation preview in the entity-ID buffer")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		FeatureProject project;
		LoadAllAssets(*project.GetAssetManager());
		const Ref<Scene> scene = project.LoadStartScene();
		const Entity rig = scene->FindEntityByName("Arm Rig");
		const Entity arm = scene->FindEntityByName("Arm");
		// A cube on the "Arm Tip", which is attached to the wrist (AttachToJoint).
		const Entity tipMarker = scene->FindEntityByName("Tip Marker");
		REQUIRE(rig.IsValid());
		REQUIRE(arm.IsValid());
		REQUIRE(tipMarker.IsValid());

		// The arm from the front: it stands 1 unit tall on the rig, its elbow halfway up.
		constexpr uint32_t c_Size = 128;
		const glm::vec3 origin = glm::vec3(scene->GetWorldTransform(rig)[3]);
		const SceneCamera camera = OrthographicLookAt(origin + glm::vec3(0.0f, 0.5f, 4.0f), origin + glm::vec3(0.0f, 0.5f, 0.0f), 2.0f);
		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		auto render = [&]()
		{
			for (int32_t frame = 0; frame < 2; frame++)
			{
				project.GetAssetManager()->Update();
				REQUIRE(renderer.Render(*scene, camera));
			}
		};
		const glm::uvec2 upright = ProjectToPixel(camera, origin + glm::vec3(0.0f, 0.85f, 0.08f), c_Size, c_Size);
		const glm::uvec2 bent = ProjectToPixel(camera, origin + glm::vec3(-0.35f, 0.5f, 0.08f), c_Size, c_Size);
		// The tip marker's side beyond the wrist: above the upright arm, left of the bent one.
		const glm::uvec2 uprightTip = ProjectToPixel(camera, origin + glm::vec3(0.0f, 1.05f, 0.1f), c_Size, c_Size);
		const glm::uvec2 bentTip = ProjectToPixel(camera, origin + glm::vec3(-0.545f, 0.5f, 0.1f), c_Size, c_Size);

		// Not playing, nothing poses the arm: the bind pose, the forearm upright.
		render();
		CHECK(renderer.GetEntityAt(*scene, upright.x, upright.y) == arm);
		CHECK(renderer.GetEntityAt(*scene, bent.x, bent.y) != arm);
		CHECK(renderer.GetEntityAt(*scene, uprightTip.x, uprightTip.y) == tipMarker);
		CHECK(renderer.GetStats().SkinnedInstances == 0);

		// Half a second into Wave the elbow is bent 90 degrees: the forearm points along -X.
		AnimationPreview preview(*scene);
		REQUIRE(preview.IsRegistered());
		AnimationPreview::Request request;
		request.State = "Wave";
		request.Time = 0.5f;
		REQUIRE(preview.Set(rig, request));
		preview.Update();
		REQUIRE(preview.GetStatus(rig) == AnimationPreview::Status::Posed);
		render();
		CHECK(renderer.GetEntityAt(*scene, bent.x, bent.y) == arm);
		CHECK(renderer.GetEntityAt(*scene, upright.x, upright.y) != arm);
		CHECK(GetDrawnCounts(renderer).SkinnedInstances >= 1);
		// The attachment follows the wrist in the preview too (where it is drawn; the scene keeps its transform).
		CHECK(renderer.GetEntityAt(*scene, bentTip.x, bentTip.y) == tipMarker);
		CHECK(renderer.GetEntityAt(*scene, uprightTip.x, uprightTip.y) != tipMarker);
		const Entity armTip = scene->FindEntityByName("Arm Tip");
		REQUIRE(armTip.IsValid());
		CHECK(armTip.GetComponent<TransformComponent>().Translation == glm::vec3(0.0f, 1.0f, 0.0f));

		// Without the preview it is back at its own transform.
		REQUIRE(preview.Clear(rig));
		render();
		CHECK(renderer.GetEntityAt(*scene, uprightTip.x, uprightTip.y) == tipMarker);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
