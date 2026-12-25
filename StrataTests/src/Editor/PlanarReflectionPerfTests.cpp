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
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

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
			SampleMeshes sample("Showcase", false);
			CHECK(sample.Failed == 0);
			Scene& scene = sample.GetScene();
			// The apron's puddles as one mirror, seen as the fourth shot sees them: low over the ground, toward the bus.
			const auto addMirror = [&scene]()
			{
				Entity entity = scene.CreateEntity("Measured mirror");
				entity.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.07f, 0.0f);
				entity.MarkModified<TransformComponent>();
				entity.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(30.0f);
				return entity;
			};
			Entity mirror = addMirror();
			const SceneCamera camera = GetPerspectiveCamera(glm::vec3(-10.0f, 0.75f, -10.0f), glm::vec3(12.98f, 2.0f, 9.28f), 1000.0f);
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.CacheShadowCascades = true; // As the game draws: a mirrored view keeps its cascades as the view does
			specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
			SceneRenderer without(specification);
			specification.MaxPlanarReflections = 1;
			SceneRenderer with(specification);
			for (SceneRenderer* renderer : { &without, &with })
				renderer->SetViewportSize(3840, 2160);
			// Until what the view streams in has arrived, too.
			const auto start = std::chrono::steady_clock::now();
			double seconds = 0.0;
			bool settled = false;
			while (!settled && seconds < 60.0)
			{
				Perf::MeasureFrames(gpu, 0, 1, [&]
				{
					REQUIRE(without.Render(scene, camera));
					REQUIRE(with.Render(scene, camera));
				});
				sample.Update();
				seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
				settled = seconds > 5.0 && with.GetStats().PendingAssets == 0 && with.ArePlanarReflectionsReady() && with.GetStats().PlanarReflections == 1
					&& with.GetStats().PlanarReflectionsFading == 0;
			}
			REQUIRE(settled);

			const std::string key = "PerfGPU.Renderer.PlanarReflectionShowcaseHigh4K";
			std::vector<std::string> keys = { key, key + "First", key + "Switch" };
			if (Perf::MeasuresGPU())
				keys.insert(keys.end(), { key + "GPU", key + "WholeGPU" });
			Perf::CheckBudgetsConfirmed(keys, [&]
			{
				const Perf::FrameCostDifference difference = Perf::MeasureDifference(gpu, [&] { REQUIRE(without.Render(scene, camera)); },
					[&] { REQUIRE(with.Render(scene, camera)); });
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
					mirror = addMirror();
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
				Perf::MetricValues values { { key, difference.CPUMs }, { key + "First", std::max(first.MedianMs, 0.0) },
					{ key + "Switch", std::max(switches.MedianMs, 0.0) } };
				if (keys.size() > 3)
				{
					CHECK(difference.GPUMs > 0.0);
					values.emplace(key + "GPU", viewMs);
					values.emplace(key + "WholeGPU", difference.GPUMs);
				}
				return values;
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
