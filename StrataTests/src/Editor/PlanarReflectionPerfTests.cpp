#include <doctest/doctest.h>

#include "Editor/SampleSceneTestUtils.h"
#include "Perf/PerfUtils.h"
#include "Perf/RendererPerfUtils.h"
#include "Perf/SceneGenerators.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"

#include <Strata/Renderer/PlanarReflectionOrder.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Components.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <tuple>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// The showcase at 4K seen as its fourth shot sees it, low over the ground toward the bus, by a renderer without planes and by one that
	// shows `planes` of them on the apron. Of one plane the apron's puddles are one mirror; two lie side by side.
	struct ShowcaseMirrors
	{
		SampleMeshes Sample { "Showcase", false };
		SceneCamera Camera = GetPerspectiveCamera(glm::vec3(-10.0f, 0.75f, -10.0f), glm::vec3(12.98f, 2.0f, 9.28f), 1000.0f);
		std::vector<Entity> Mirrors;
		Scope<SceneRenderer> Without;
		Scope<SceneRenderer> With;

		ShowcaseMirrors() { CHECK(Sample.Failed == 0); }

		Entity AddMirror(float x = 0.0f, float width = 30.0f)
		{
			Scene& scene = Sample.GetScene();
			Entity entity = scene.CreateEntity("Measured mirror");
			entity.GetComponent<TransformComponent>().Translation = glm::vec3(x, 0.07f, 0.0f);
			entity.MarkModified<TransformComponent>();
			entity.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(width, 30.0f);
			return entity;
		}

		// Until what the views stream in has arrived, too.
		void Settle(GPUContext& gpu, RendererQualityPreset preset, uint32_t planes)
		{
			With.reset(); // Before the next: at 4K a renderer holds gigabytes
			Without.reset();
			gpu.GetDevice().WaitForIdle();
			for (Entity mirror : Mirrors)
				Sample.GetScene().DestroyEntity(mirror);
			Mirrors.clear();
			for (uint32_t plane = 0; plane < planes; plane++)
				Mirrors.push_back(planes == 1 ? AddMirror() : AddMirror(plane == 0 ? -7.5f : 7.5f, 15.0f));
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.CacheShadowCascades = true; // As the game draws: a mirrored view keeps its cascades as the view does
			specification.Quality = RendererQuality::GetPreset(preset);
			Without = CreateScope<SceneRenderer>(specification);
			specification.MaxPlanarReflections = planes;
			With = CreateScope<SceneRenderer>(specification);
			for (SceneRenderer* renderer : { Without.get(), With.get() })
				renderer->SetViewportSize(3840, 2160);
			const auto start = std::chrono::steady_clock::now();
			double seconds = 0.0;
			bool settled = false;
			while (!settled && seconds < 60.0)
			{
				Perf::MeasureFrames(gpu, 0, 1, [&]
				{
					REQUIRE(Without->Render(Sample.GetScene(), Camera));
					REQUIRE(With->Render(Sample.GetScene(), Camera));
				});
				Sample.Update();
				seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
				settled = seconds > 5.0 && With->GetStats().PendingAssets == 0 && With->ArePlanarReflectionsReady() && With->GetStats().PlanarReflections == planes
					&& With->GetStats().PlanarReflectionsFading == 0;
			}
			REQUIRE(settled);
		}

		Perf::FrameCostDifference Measure(GPUContext& gpu)
		{
			return Perf::MeasureDifference(gpu, [&] { REQUIRE(Without->Render(Sample.GetScene(), Camera)); }, [&] { REQUIRE(With->Render(Sample.GetScene(), Camera)); });
		}
	};

}

TEST_SUITE("PerfGPU.Renderer")
{
	TEST_CASE("A planar reflection's cost in the showcase at 4K High, and what the frames after a switch of planes take")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!gpu.GetDevice().GetInfo().SupportsClipDistance)
		{
			MESSAGE("skipped: the device has no clip distances");
			return;
		}
		{
			Perf::ScopedApplicationJobSystem jobs;
			ShowcaseMirrors showcase;
			showcase.Settle(gpu, RendererQualityPreset::High, 1);
			Scene& scene = showcase.Sample.GetScene();
			const SceneCamera& camera = showcase.Camera;
			SceneRenderer& with = *showcase.With;
			Entity& mirror = showcase.Mirrors.front();

			const std::string key = "PerfGPU.Renderer.PlanarReflectionShowcaseHigh4K";
			std::vector<std::string> keys = { key, key + "First", key + "Switch" };
			if (Perf::MeasuresGPU())
				keys.insert(keys.end(), { key + "ViewGPU", key + "WholeGPU" });
			Perf::CheckBudgetsConfirmed(keys, [&]
			{
				const Perf::FrameCostDifference difference = showcase.Measure(gpu);
				REQUIRE(with.GetStats().PlanarReflections == 1);
				SceneRenderer* mirrored = with.FindPlanarRenderer(mirror.GetHandle());
				REQUIRE(mirrored);
				const DrawnCounts drawn = GetDrawnCounts(*mirrored);
				CHECK(drawn.Instances > 0);
				// The mirrored view's own passes (GPU); the difference above holds the passes on the surfaces too.
				std::vector<double> viewTimes;
				for (int sample = 0; sample < 9 && Perf::MeasuresGPU(); sample++)
				{
					Perf::MeasureFrames(gpu, 0, 4, [&] { REQUIRE(with.Render(scene, camera)); });
					mirrored->ResolveGPUStats(true);
					REQUIRE(mirrored->GetGPUStats().HasTimes);
					viewTimes.push_back(mirrored->GetGPUStats().BusyMs);
				}
				const double viewMs = viewTimes.empty() ? 0.0 : Perf::Summarize(viewTimes).MedianMs;

				// The plane goes, comes back, and comes back at another size: the longest of the six frames after each, over a frame's median.
				constexpr int c_Switches = 24;
				constexpr int c_FramesAfter = 6;
				const double usual = Perf::MeasureFrames(gpu, 10, 60, [&] { REQUIRE(with.Render(scene, camera)); }).CPU.MedianMs;
				std::vector<double> longest;
				for (int change = 0; change < c_Switches; change++)
				{
					const bool shown = change % 2 == 1;
					mirror.SetActive(shown);
					if (shown)
						mirror.GetComponent<PlanarReflectionComponent>().Resolution = change % 4 == 1 ? 0.5f : 1.0f;
					longest.push_back(Perf::MeasureFrames(gpu, 0, c_FramesAfter, [&] { REQUIRE(with.Render(scene, camera)); }).CPU.MaxMs - usual);
					CHECK(with.GetStats().PlanarReflections == (shown ? 1u : 0u));
					Perf::MeasureFrames(gpu, 0, 20, [&] { REQUIRE(with.Render(scene, camera)); });
				}
				const Perf::Measurement switches = Perf::Summarize(longest);

				// The scene's last plane goes, its renderer with it, and a new one is added in play: the longest frame until it shows whole.
				longest.clear();
				std::vector<double> memory; // What the driver says this process holds on the device, megabytes
				const auto getMemory = [&gpu] { return static_cast<double>(gpu.GetDevice().GetMemoryBudget().Usage) / (1024.0 * 1024.0); };
				for (int appearance = 0; appearance < 5; appearance++)
				{
					scene.DestroyEntity(mirror);
					Perf::MeasureFrames(gpu, 0, 20, [&] { REQUIRE(with.Render(scene, camera)); });
					REQUIRE(with.GetStats().PlanarViews == 0);
					REQUIRE(with.GetStats().RetiredPlanarViews == 0);
					gpu.GetDevice().WaitForIdle();
					const double before = getMemory();
					mirror = showcase.AddMirror();
					longest.push_back(Perf::MeasureFrames(gpu, 0, 60, [&] { REQUIRE(with.Render(scene, camera)); }).CPU.MaxMs - usual);
					REQUIRE(with.GetStats().PlanarReflections == 1);
					memory.push_back(getMemory() - before);
				}
				const Perf::Measurement first = Perf::Summarize(longest);
				MESSAGE(key, ": ", difference.CPUMs, " ms on the main thread, ", difference.GPUMs, " ms on the GPU, ", viewMs, " of them the mirrored view, ", drawn.Instances, " instances and ", drawn.Triangles,
					" triangles in the mirror; the longest frame after a switch ", switches.MedianMs, " ms over the usual one (at most ", switches.MaxMs,
					"), after a new plane ", first.MedianMs, " (at most ", first.MaxMs, "); it holds ",
					*std::max_element(memory.begin(), memory.end()), " MB of the device's memory");
				CHECK(difference.CPUMs > 0.0);
				Perf::MetricValues values { { key, difference.CPUMs }, { key + "First", first.MedianMs }, { key + "Switch", switches.MedianMs } };
				if (keys.size() > 3)
				{
					CHECK(difference.GPUMs > 0.0);
					values.emplace(key + "ViewGPU", viewMs);
					values.emplace(key + "WholeGPU", difference.GPUMs);
				}
				return values;
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("What planar reflections cost in the showcase at 4K in every preset, one and as many as it draws")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!gpu.GetDevice().GetInfo().SupportsClipDistance)
		{
			MESSAGE("skipped: the device has no clip distances");
			return;
		}
		{
			Perf::ScopedApplicationJobSystem jobs;
			ShowcaseMirrors showcase;
			const auto measure = [&](const std::string& what, RendererQualityPreset preset, uint32_t planes)
			{
				showcase.Settle(gpu, preset, planes);
				const Perf::FrameCostDifference difference = showcase.Measure(gpu);
				MESSAGE(what, " with ", planes, (planes == 1 ? std::string(" plane: ") : std::string(" planes: ")), difference.CPUMs, " ms on the main thread, ", difference.GPUMs, " ms on the GPU");
				CHECK(showcase.With->GetStats().PlanarReflections == planes);
				return difference;
			};
			measure("Medium", RendererQualityPreset::Medium, 1);
			measure("High", RendererQualityPreset::High, 2);
			measure("Ultra", RendererQualityPreset::Ultra, 1);
			// The ends of the row have entries: the least a weak card pays, and the most there is.
			for (const auto& [name, preset, planes] : { std::tuple("Low", RendererQualityPreset::Low, 1u), std::tuple("Ultra", RendererQualityPreset::Ultra, 2u) })
			{
				const std::string key = std::string("PerfGPU.Renderer.PlanarReflectionShowcase") + name + "4K";
				std::vector<std::string> keys = { key };
				if (Perf::MeasuresGPU())
					keys.push_back(key + "WholeGPU");
				showcase.Settle(gpu, preset, planes);
				Perf::CheckBudgetsConfirmed(keys, [&, name = name, planes = planes]
				{
					const Perf::FrameCostDifference difference = showcase.Measure(gpu);
					MESSAGE(std::string(name), " with ", planes, " of its planes: ", difference.CPUMs, " ms on the main thread, ", difference.GPUMs, " ms on the GPU");
					CHECK(difference.CPUMs > 0.0);
					Perf::MetricValues values { { key, difference.CPUMs } };
					if (keys.size() > 1)
					{
						CHECK(difference.GPUMs > 0.0);
						values.emplace(key + "WholeGPU", difference.GPUMs);
					}
					return values;
				});
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
