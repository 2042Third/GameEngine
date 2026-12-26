#include <doctest/doctest.h>

#include "Editor/EditorContext.h"
#include "Editor/PlanarReflectionFit.h"
#include "Editor/PlanarReflectionStatus.h"
#include "Editor/SampleSceneTestUtils.h"
#include "Perf/PerfUtils.h"
#include "Perf/RendererPerfUtils.h"
#include "Perf/SceneGenerators.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Core/Timestep.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/PlanarReflectionOrder.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// The showcase at 4K seen as its fourth shot sees it, low over the ground toward the bus, by a renderer without planes and by one that
	// shows `planes` of them on the apron. Of one plane the apron's puddles are one mirror; more lie side by side on the same ground.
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
		void Settle(GPUContext& gpu, const RendererQualitySettings& quality, uint32_t planes)
		{
			With.reset(); // Before the next: at 4K a renderer holds gigabytes
			Without.reset();
			gpu.GetDevice().WaitForIdle();
			for (Entity mirror : Mirrors)
				Sample.GetScene().DestroyEntity(mirror);
			Mirrors.clear();
			for (uint32_t plane = 0; plane < planes; plane++)
			{
				const float width = 30.0f / static_cast<float>(planes);
				Mirrors.push_back(AddMirror(-15.0f + (static_cast<float>(plane) + 0.5f) * width, width));
			}
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.CacheShadowCascades = true; // As the game draws: a mirrored view keeps its cascades as the view does
			specification.Quality = quality;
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
			showcase.Settle(gpu, RendererQuality::GetPreset(RendererQualityPreset::High), 1);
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
			const auto measure = [&](const std::string& what, const RendererQualitySettings& quality, uint32_t planes)
			{
				showcase.Settle(gpu, quality, planes);
				const Perf::FrameCostDifference difference = showcase.Measure(gpu);
				MESSAGE(what, " with ", planes, (planes == 1 ? std::string(" plane: ") : std::string(" planes: ")), difference.CPUMs, " ms on the main thread, ", difference.GPUMs, " ms on the GPU; the process holds ",
					static_cast<double>(gpu.GetDevice().GetMemoryBudget().Usage) / (1024.0 * 1024.0), " MB of the device's memory");
				CHECK(showcase.With->GetStats().PlanarReflections == planes);
			};
			measure("Medium", RendererQuality::GetPreset(RendererQualityPreset::Medium), 1);
			// As many as Custom draws at half the view's size, the rest as High.
			RendererQualitySettings many = RendererQuality::GetPreset(RendererQualityPreset::High);
			many.PlanarReflections = PlanarReflectionsLevel::Four;
			for (uint32_t planes = 1; planes <= SceneRendererSpecification::c_MaxPlanarReflections; planes++)
				measure("High", many, planes);
			measure("Ultra", RendererQuality::GetPreset(RendererQualityPreset::Ultra), 1);
			// The ends of the row have entries: the least a weak card pays, and the most there is.
			for (const auto& [name, preset, planes] : { std::tuple("Low", RendererQualityPreset::Low, 1u), std::tuple("Ultra", RendererQualityPreset::Ultra, 2u) })
			{
				const std::string key = std::string("PerfGPU.Renderer.PlanarReflectionShowcase") + name + "4K";
				std::vector<std::string> keys = { key };
				if (Perf::MeasuresGPU())
					keys.push_back(key + "WholeGPU");
				showcase.Settle(gpu, RendererQuality::GetPreset(preset), planes);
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

	// Statistic: the median difference of the frames' GPU times over the runs in turn of the same lake, rippling and flat, both with their mirror.
	TEST_CASE("What moving ripples cost a lake that fills most of a 4K view of the showcase at High")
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
			Scene& scene = showcase.Sample.GetScene();
			MaterialProperties water;
			water.BaseColor = glm::vec4(0.012f, 0.03f, 0.032f, 1.0f);
			water.Roughness = 0.03f;
			water.IOR = 1.33f;
			const AssetHandle flat = AssetManager::GetActive()->AddMemoryAsset(Material::Create(water), {});
			water.Ripples = 0.2f;
			water.RippleSize = 2.0f;
			const AssetHandle rippling = AssetManager::GetActive()->AddMemoryAsset(Material::Create(water), {});
			Entity lake = scene.CreateEntity("Measured lake");
			constexpr float c_Height = 0.3f; // Over the whole apron
			lake.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, c_Height, 0.0f);
			lake.GetComponent<TransformComponent>().Scale = glm::vec3(60.0f, 1.0f, 60.0f);
			lake.MarkModified<TransformComponent>();
			lake.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::PlaneMesh;
			scene.OnRuntimeStart(); // The waves run with the scene's time
			const auto draw = [&](AssetHandle material)
			{
				MeshRendererComponent& surface = lake.GetComponent<MeshRendererComponent>();
				if (surface.Material != material)
				{
					surface.Material = material;
					lake.MarkModified<MeshRendererComponent>();
				}
				scene.OnUpdateRuntime(Timestep(1.0f / 60.0f));
				REQUIRE(showcase.With->Render(scene, showcase.Camera));
			};
			showcase.Settle(gpu, RendererQuality::GetPreset(RendererQualityPreset::High), 1);
			Entity mirror = showcase.Mirrors.front();
			mirror.GetComponent<TransformComponent>().Translation.y = c_Height;
			mirror.GetComponent<PlanarReflectionComponent>().Size = glm::vec2(60.0f);
			mirror.MarkModified<TransformComponent>();
			for (int frame = 0; frame < 60; frame++)
				Perf::MeasureFrames(gpu, 0, 1, [&] { draw(frame % 2 == 0 ? rippling : flat); }); // Their pipelines
			const std::string key = "PerfGPU.Renderer.RipplesLakeHigh4K";
			std::vector<std::string> keys;
			if (Perf::MeasuresGPU())
				keys = { key };
			Perf::CheckBudgetsConfirmed(keys, [&]
			{
				const Perf::FrameCostDifference difference = Perf::MeasureDifference(gpu, [&] { draw(flat); }, [&] { draw(rippling); });
				CHECK(showcase.With->GetStats().PlanarReflections == 1);
				CHECK(scene.GetTime() > 1.0);
				MESSAGE(key, ": ", difference.CPUMs, " ms on the main thread, ", difference.GPUMs, " ms on the GPU");
				return keys.empty() ? Perf::MetricValues {} : Perf::MetricValues { { key, difference.GPUMs } };
			});
			scene.OnRuntimeStop();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

TEST_SUITE("Perf.Editor")
{
	// Statistics: the medians of 9 fits and of 9 judgements, and the longest update of the Inspector's texts in ten seconds of frames.
	TEST_CASE("Fit to Surface on a floor of a million triangles, and what the Inspector says of its plane")
	{
		EditorContext context { EditorContextSpecification { false } };
		Scene& scene = *context.GetEditScene();
		constexpr uint32_t c_Cells = 708; // 1,002,528 triangles
		std::vector<glm::vec3> positions;
		std::vector<uint32_t> indices;
		for (uint32_t z = 0; z <= c_Cells; z++)
		{
			for (uint32_t x = 0; x <= c_Cells; x++)
				positions.emplace_back(static_cast<float>(x) / 32.0f, 0.0f, static_cast<float>(z) / 32.0f);
		}
		for (uint32_t z = 0; z < c_Cells; z++)
		{
			for (uint32_t x = 0; x < c_Cells; x++)
			{
				const uint32_t corner = z * (c_Cells + 1) + x;
				const uint32_t below = corner + c_Cells + 1;
				indices.insert(indices.end(), { corner, below, below + 1, corner, below + 1, corner + 1 });
			}
		}
		std::vector<MeshVertexAttributes> attributes(positions.size());
		Submesh submesh;
		submesh.LODs.push_back({ 0, static_cast<uint32_t>(indices.size()), 0.0f });
		submesh.VertexCount = static_cast<uint32_t>(positions.size());
		for (const glm::vec3& position : positions)
			submesh.Bounds.Expand(position);
		const Ref<Mesh> mesh = Mesh::Create(std::move(positions), std::move(attributes), std::move(indices), { submesh });
		REQUIRE(mesh);
		Entity floor = scene.CreateEntity("Dense floor");
		MeshRendererComponent& drawn = floor.AddComponent<MeshRendererComponent>();
		drawn.Mesh = AssetManager::GetActive()->AddMemoryAsset(mesh, {});
		drawn.Material = BuiltinAssets::MirrorMaterial;
		Entity plane = scene.CreateEntity("Planar Reflection");
		plane.AddComponent<PlanarReflectionComponent>();
		scene.SetParent(plane, floor, false);
		scene.UpdateWorldTransforms();

		const std::string key = "Perf.Editor.PlanarReflection1MTriangles";
		Perf::CheckBudgetsConfirmed({ key + "Fit", key + "Judge", key + "InspectorMaxFrame" }, [&]
		{
			PlanarReflectionFit::Result result;
			const Perf::Measurement fit = Perf::Measure("Fit to Surface", 1, 9, [&]
			{
				result = PlanarReflectionFit::FitToSurface(scene, floor, floor, {}, plane.GetComponent<PlanarReflectionComponent>());
			});
			REQUIRE(result.Face);
			CHECK(result.Face->Size.x == doctest::Approx(static_cast<float>(c_Cells) / 32.0f));
			PlanarReflectionFit::Apply(plane, *result.Face);
			PlanarReflectionFit::SurfaceReport report;
			const Perf::Measurement judge = Perf::Measure("Judge the surface", 1, 9, [&] { report = PlanarReflectionFit::JudgeSurface(scene, plane); });
			CHECK(report.Problem == PlanarReflectionFit::SurfaceProblem::None);

			// While something else moves in every frame the plane may have to be judged again and again: frames of a 60th of a second, the longest
			// after the first. Judging takes at most 2% of the time (c_JudgingShare).
			PlanarReflectionWatch watch;
			Entity moving = scene.CreateEntity("Moving");
			double longest = 0.0;
			double sum = 0.0;
			constexpr int c_Frames = 600;
			for (int frame = 0; frame <= c_Frames; frame++)
			{
				moving.GetComponent<TransformComponent>().Translation.x += 0.01f;
				moving.MarkModified<TransformComponent>();
				scene.UpdateWorldTransforms();
				const auto start = std::chrono::steady_clock::now();
				watch.Update(context, plane, static_cast<double>(frame) / 60.0);
				const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
				longest = frame > 0 ? std::max(longest, elapsed) : 0.0;
				sum += frame > 0 ? elapsed : 0.0;
			}
			scene.DestroyEntity(moving);
			MESSAGE("A floor of ", 2 * c_Cells * c_Cells, " triangles: Fit to Surface ", fit.MedianMs, " ms, judging ", judge.MedianMs, " ms; in ten seconds of a moving scene judged ",
				watch.GetJudgedCount(), " times, the longest frame ", longest, " ms, ", sum / c_Frames, " ms a frame");
			CHECK(sum / c_Frames < 0.05 * 1000.0 / 60.0);
			return Perf::MetricValues { { key + "Fit", fit.MedianMs }, { key + "Judge", judge.MedianMs }, { key + "InspectorMaxFrame", longest } };
		});
	}
}
