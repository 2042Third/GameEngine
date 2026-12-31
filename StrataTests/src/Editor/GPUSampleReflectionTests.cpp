#include <doctest/doctest.h>

#include "Editor/SampleSceneTestUtils.h"
#include "Perf/SceneGenerators.h"
#include "Renderer/FlickerMetrics.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"

#include <Strata/Math/Math.h>
#include <Strata/Renderer/PostProcessData.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

// Traced reflections on the First Person sample itself: its varnished crates are where the reflections flickered, and no made-up crate has
// shown it (Renderer/GPUSceneSteadyReflectionTests.cpp).

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	struct SampleSurface
	{
		const char* Name;
		std::vector<uint32_t> Entities;
	};

	struct SampleView
	{
		const char* Name;
		glm::uvec2 Size;
		glm::vec3 Eye;
		glm::vec3 Target;
		float Strafe = 0.0f; // Meters a frame, to the right
	};

	SceneCamera GetCamera(const SampleView& view)
	{
		SceneCamera camera = GetPerspectiveCamera(view.Eye, view.Target, 1000.0f);
		camera.Near = 0.05f;
		camera.VerticalFOV = glm::radians(62.0f);
		camera.Projection = Math::PerspectiveReverseZ(camera.VerticalFOV, static_cast<float>(view.Size.x) / static_cast<float>(view.Size.y), camera.Near, camera.Far);
		return camera;
	}

	// With automatic exposure on, the view is exposed as the game meters it, and `post` holds that afterwards: metered in every frame it would
	// follow temporal anti-aliasing's offsets, and nothing is measured then but the metering.
	std::vector<SurfaceSteadiness> MeasureView(GPUContext& gpu, SampleMeshes& sample, const SampleView& view, ReflectionsQuality reflections, const std::vector<SampleSurface>& surfaces)
	{
		Scene& scene = sample.GetScene();
		PostProcessComponent& post = GetPostProcess(scene);
		post.ScreenSpaceReflections = reflections != ReflectionsQuality::Off;
		SceneRendererSpecification specification = ExactSpecification();
		specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
		specification.Quality.Reflections = reflections;
		specification.DebugName = "Sample";
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(view.Size.x, view.Size.y);
		const SceneCamera camera = GetCamera(view);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		bool ready = false;
		while (!ready)
		{
			REQUIRE_MESSAGE(std::chrono::steady_clock::now() < deadline, "The sample did not become ready");
			Renderer::BeginFrame();
			sample.Update();
			REQUIRE(renderer.Render(scene, camera));
			const SceneRendererStats& stats = renderer.GetStats();
			ready = stats.EnvironmentLighting && stats.PendingAssets == 0 && stats.LocalShadowViewsPending == 0 && stats.ReflectionProbesPending == 0 && !stats.TracedReflectionsPending
				&& (reflections == ReflectionsQuality::Off || (stats.TracedReflections && stats.RayScene.MaterialsWaiting == 0 && stats.RayScene.TexturesWaiting == 0));
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		// What a new renderer fades in by the clock (shadows, levels of detail) is there before anything is measured.
		const auto settled = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
		while (std::chrono::steady_clock::now() < settled)
		{
			Renderer::BeginFrame();
			sample.Update();
			REQUIRE(renderer.Render(scene, camera));
		}
		if (post.AutoExposure)
		{
			renderer.ResetExposureAdaptation(); // The next frame takes on what it meters at once
			REQUIRE(renderer.Render(scene, camera));
			const std::vector<uint8_t> bytes = ReadBufferRange(gpu, renderer.GetExposureBuffer(), RenderData::c_ExposureMultiplier * sizeof(float), sizeof(float));
			float multiplier = 0.0f;
			REQUIRE(bytes.size() == sizeof(multiplier));
			std::memcpy(&multiplier, bytes.data(), sizeof(multiplier));
			REQUIRE(multiplier > 0.0f);
			post.AutoExposure = false;
			post.Exposure = std::log2(multiplier);
		}
		const PresentedFrames frames = RecordPresentedFrames(renderer, scene, [&](int frame)
			{
				SampleView moved = view;
				const glm::vec3 right = glm::normalize(glm::cross(view.Target - view.Eye, glm::vec3(0.0f, 1.0f, 0.0f)));
				moved.Eye += right * (view.Strafe * static_cast<float>(frame));
				moved.Target += right * (view.Strafe * static_cast<float>(frame));
				return GetCamera(moved);
			});
		std::vector<SurfaceSteadiness> measured;
		for (const SampleSurface& surface : surfaces)
		{
			const SurfaceSteadiness steady = frames.Measure(surface.Entities);
			MESSAGE(fmt::format("{}, {}, reflections {}: {} pixels, range {:.2f}, p99 {:.1f}, block {:.1f}, second difference {:.2f}, block jump {:.1f}", view.Name, surface.Name, static_cast<int>(reflections), steady.Pixels,
				steady.MeanRange, steady.P99Range, steady.LargestBlock, steady.MeanSecondDifference, steady.P99BlockJump));
			measured.push_back(steady);
		}
		return measured;
	}

}

TEST_SUITE("GPU.SceneRenderer.TracedReflections")
{
	TEST_CASE("The First Person sample's crates stand as still as without reflections, and hardly jump as the view strafes")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		{
			Perf::ScopedApplicationJobSystem jobs;
			SampleMeshes sample("FirstPerson", false);
			sample.OpenScene("Scenes/Level.stscene");
			Scene& scene = sample.GetScene();
			PostProcessComponent& post = GetPostProcess(scene);
			REQUIRE(post.AntiAliasingMethod == AntiAliasingMode::TAA);
			REQUIRE(post.AutoExposure);
			const float compensation = post.Exposure;
			SampleSurface crates { "crates", {} };
			SampleSurface walls { "walls", {} };
			const auto drawn = scene.GetRegistry().view<NameComponent, MeshRendererComponent>();
			for (const entt::entity entity : drawn)
			{
				const std::string& name = drawn.get<NameComponent>(entity).Name;
				for (SampleSurface* surface : { &crates, &walls })
				{
					if (name.find(surface == &crates ? "crate" : "Wall") != std::string::npos)
						surface->Entities.push_back(static_cast<uint32_t>(entity) + 1);
				}
			}
			REQUIRE_FALSE(crates.Entities.empty());
			REQUIRE_FALSE(walls.Entities.empty());
			const std::vector<SampleView> views = {
				{ "crates", glm::uvec2(1209, 696), glm::vec3(0.9f, 1.5f, -6.6f), glm::vec3(2.5f, 0.5f, -8.6f) }, // A docked Game panel's size: small ones are the worst
				{ "close crate", glm::uvec2(1920, 1080), glm::vec3(2.0f, 1.0f, -7.7f), glm::vec3(2.4f, 0.55f, -8.4f) },
				// Boards a few dozen pixels wide, as a player walks by
				{ "crates across the room, strafing", glm::uvec2(1920, 1080), glm::vec3(-3.6f, 1.5f, -8.6f), glm::vec3(0.6f, 0.5f, -6.6f), 1.5f / 60.0f }
			};
			for (const SampleView& view : views)
			{
				// The strip of wall along a crate's outline, whose width in the picture hangs on the crate's lid, stands still too.
				const std::vector<SampleSurface> surfaces = view.Size.y > 1000 ? std::vector<SampleSurface> { crates } : std::vector<SampleSurface> { crates, walls };
				post.AutoExposure = true;
				post.Exposure = compensation;
				const std::vector<SurfaceSteadiness> before = MeasureView(gpu, sample, view, ReflectionsQuality::Off, surfaces);
				for (const ReflectionsQuality reflections : { ReflectionsQuality::Traced, ReflectionsQuality::TracedHigh })
				{
					const std::vector<SurfaceSteadiness> after = MeasureView(gpu, sample, view, reflections, surfaces);
					for (size_t index = 0; index < surfaces.size(); index++)
					{
						const std::string what = fmt::format("{}, {}, reflections {}", view.Name, surfaces[index].Name, static_cast<int>(reflections));
						CAPTURE(what);
						const SurfaceSteadiness& without = before[index];
						const SurfaceSteadiness& with = after[index];
						REQUIRE(without.Pixels > 20'000);
						if (view.Strafe != 0.0f)
						{
							// What is left of it in motion (Docs/DeveloperGuide.md, Reflections).
							CHECK(with.P99BlockJump <= 5.0);
							CHECK(with.MeanSecondDifference <= 1.7 * without.MeanSecondDifference);
							continue;
						}
						CHECK(with.P99Range <= 1.25 * without.P99Range + 1.0);
						CHECK(with.LargestBlock <= 1.25 * without.LargestBlock + 1.0);
						CHECK(with.MeanSecondDifference <= 1.25 * without.MeanSecondDifference + 0.1);
					}
				}
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// The underside of the hut's roof is five pixels high in the yard's views and hundreds wide. In one of temporal anti-aliasing's eight offsets
	// it counted as a wide face, whose light the mirror's picture gives, and a patch in the color of the sunlit wall behind it flashed there.
	TEST_CASE("The edge of the First Person sample's roof does not flash against the evening sky")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		{
			Perf::ScopedApplicationJobSystem jobs;
			SampleMeshes sample("FirstPerson", false);
			sample.OpenScene("Scenes/Level.stscene");
			Scene& scene = sample.GetScene();
			PostProcessComponent& post = GetPostProcess(scene);
			const float compensation = post.Exposure;
			size_t suns = 0;
			for (const entt::entity entity : scene.GetRegistry().view<DirectionalLightComponent>())
			{
				scene.GetRegistry().patch<DirectionalLightComponent>(entity, [](DirectionalLightComponent& sun) { sun.Intensity = 0.3f; });
				suns++;
			}
			REQUIRE(suns == 1);
			SampleSurface roof { "roof", {} };
			const auto drawn = scene.GetRegistry().view<NameComponent, MeshRendererComponent>();
			for (const entt::entity entity : drawn)
			{
				if (drawn.get<NameComponent>(entity).Name == "Roof Edge")
					roof.Entities.push_back(static_cast<uint32_t>(entity) + 1);
			}
			REQUIRE_FALSE(roof.Entities.empty());
			const glm::vec3 hut(-1.0f, 1.0f, -7.0f);
			const std::vector<SampleView> views = {
				{ "the yard", glm::uvec2(1920, 1080), glm::vec3(9.0f, 1.62f, 4.0f), hut },
				{ "the yard, nearer to the hut", glm::uvec2(1920, 1080), glm::vec3(10.0f, 1.62f, 2.5f), hut },
				{ "the yard, farther off", glm::uvec2(1920, 1080), glm::vec3(10.0f, 1.62f, 6.0f), hut }
			};
			for (const SampleView& view : views)
			{
				const std::string what = view.Name;
				CAPTURE(what);
				post.AutoExposure = true;
				post.Exposure = compensation;
				const SurfaceSteadiness without = MeasureView(gpu, sample, view, ReflectionsQuality::Off, { roof })[0];
				REQUIRE(without.Pixels > 5'000);
				for (const ReflectionsQuality reflections : { ReflectionsQuality::Traced, ReflectionsQuality::TracedHigh })
					CHECK(MeasureView(gpu, sample, view, reflections, { roof })[0].LargestBlock <= without.LargestBlock + 2.0);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
