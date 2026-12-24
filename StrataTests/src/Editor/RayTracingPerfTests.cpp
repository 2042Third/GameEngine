#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/EditorContext.h"
#include "Perf/PerfUtils.h"
#include "Perf/RendererPerfUtils.h"
#include "Perf/SceneGenerators.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "TestHelpers.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/FrameProfiler.h>
#include <Strata/Core/Timestep.h>
#include <Strata/Math/Math.h>
#include <Strata/Renderer/AccelerationStructures.h>
#include <Strata/Renderer/GPUProfiler.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/MeshAccelerationStructures.h>
#include <Strata/Renderer/MeshFactory.h>
#include <Strata/Renderer/RayTracingScene.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr double c_BytesPerMiB = 1024.0 * 1024.0;

	// A sample's meshes, loaded and in the geometry pool: those its start scene draws, or all of its files' (what an open
	// world could ever hold at once).
	class SampleMeshes
	{
	public:
		SampleMeshes(const std::string& sample, bool whole)
		{
			std::string error;
			const std::filesystem::path project = CopySampleProject(sample, &error);
			REQUIRE_MESSAGE(!project.empty(), error);
			RunCommandToCompletion(m_Context, m_Commands, "project.open", { { "path", FileSystem::ToUTF8(project) } });
			AssetManagerBase* assets = m_Context.GetActiveScene()->GetAssetManager();
			REQUIRE(assets);
			std::set<AssetHandle> handles;
			const auto collect = [&]()
			{
				if (whole)
				{
					for (const AssetMetadata& metadata : assets->GetAllMetadata(AssetType::Mesh))
						handles.insert(metadata.Handle);
					return;
				}
				for (const auto [entity, renderer] : m_Context.GetActiveScene()->GetRegistry().view<MeshRendererComponent>().each())
					handles.insert(renderer.Mesh);
			};
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(4);
			bool complete = false;
			while (!complete)
			{
				REQUIRE_MESSAGE(std::chrono::steady_clock::now() < deadline, "The sample's meshes did not load in time");
				m_Context.Update(Timestep(1.0f / 60.0f));
				Renderer::BeginFrame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
				if (!m_Context.GetSceneLoadStatus().IsFinished())
					continue;
				collect();
				Meshes.clear();
				Failed = 0;
				complete = !handles.empty();
				for (const AssetHandle handle : handles)
				{
					if (assets->GetAssetState(handle) == AssetState::Failed)
					{
						Failed++;
						continue;
					}
					const Ref<Mesh> mesh = assets->GetAsset<Mesh>(handle);
					if (!mesh || !mesh->GetGeometry())
						complete = false;
					else if (!mesh->IsSkinned())
						Meshes.push_back(mesh);
				}
			}
		}

		Scene& GetScene() { return *m_Context.GetActiveScene(); }

		std::vector<Ref<Mesh>> Meshes;
		size_t Failed = 0; // Meshes that did not load: missing from every measurement, which would only look better
	private:
		EditorContext m_Context { EditorContextSpecification { false } };
		EditorCommandRegistry m_Commands;
	};

	struct StructureMeasurement
	{
		AccelerationStructureStats Built;     // With every structure at its size as built
		AccelerationStructureStats Compacted;
		uint64_t PeakBytes = 0;               // The most all of the structures' memory took: blocks, free room and scratch memory
		double LongestFrameMs = 0.0;          // The most GPU time a frame spent on builds and compactions (0 without timestamps)
		double LongestFrameCPUMs = 0.0;       // The most the main thread did
		uint32_t MostBuilds = 0;              // Of one frame
		uint64_t MostTriangles = 0;
		uint32_t Frames = 0;                  // From the first request until all of it is compacted
	};

	// Asks for the meshes' structures every frame, as a renderer does, from none until all of them are compacted, beside the
	// frames that draw the sample's scene: a graphics card with nothing else to do slows its clocks down (to a tenth), and
	// then the builds' time says nothing about a game's frame. A level whose error is at most `maxError` units is built.
	StructureMeasurement MeasureStructures(GPUContext& gpu, Scene& scene, const std::vector<Ref<Mesh>>& meshes, float maxError)
	{
		SceneRenderer renderer;
		renderer.SetViewportSize(2560, 1440);
		SceneCamera camera;
		camera.Position = glm::vec3(0.0f, 10.0f, 40.0f);
		camera.View = glm::lookAt(camera.Position, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		camera.Near = 0.1f;
		camera.Far = 1000.0f;
		camera.VerticalFOV = glm::radians(60.0f);
		camera.Projection = Math::PerspectiveReverseZ(camera.VerticalFOV, 16.0f / 9.0f, camera.Near, camera.Far);
		AccelerationStructures& structures = *Renderer::GetAccelerationStructures();
		MeshAccelerationStructures& meshStructures = *Renderer::GetMeshAccelerationStructures();
		FrameProfiler& profiler = FrameProfiler::Get();
		const auto frame = [&](bool request)
		{
			profiler.BeginFrame();
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			if (request)
			{
				for (const Ref<Mesh>& mesh : meshes)
					meshStructures.Request(mesh, MeshAccelerationStructures::ChooseLevel(*mesh, maxError));
			}
			REQUIRE(renderer.Render(scene, camera));
			gpu.GetDevice().EndFrame();
			profiler.EndFrame(0.001);
		};
		// Nothing asks: what a run before left goes, and its memory with it. For at least as long as the clocks take to rise.
		const auto awake = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		for (uint32_t index = 0; index < MeshAccelerationStructures::c_UnusedFrames + 2 * AccelerationStructures::c_IdleFrames
				|| std::chrono::steady_clock::now() < awake; index++)
			frame(false);
		REQUIRE(meshStructures.GetCount() == 0);
		REQUIRE(structures.GetStats().HeldBytes == 0);
		REQUIRE(structures.GetStats().ScratchBytes == 0);

		profiler.Reset();
		StructureMeasurement result;
		while (result.Frames < 200)
		{
			frame(true);
			result.Frames++;
			const AccelerationStructureStats& stats = structures.GetStats();
			if (stats.Compacted == 0)
				result.Built = stats;
			result.Compacted = stats;
			result.PeakBytes = std::max(result.PeakBytes, stats.HeldBytes + stats.ScratchBytes);
			result.MostBuilds = std::max(result.MostBuilds, stats.FrameBuilds);
			result.MostTriangles = std::max(result.MostTriangles, stats.FrameTriangles);
			if (stats.Waiting == 0 && stats.Structures > 0 && stats.Compacted == stats.Structures)
				break;
		}
		CHECK(result.Compacted.Waiting == 0);
		CHECK(result.Compacted.Failed == 0);
		CHECK(result.Compacted.Compacted == result.Compacted.Structures);
		// Every mesh has its structure: one without would make the memory and the time smaller.
		CHECK(result.Compacted.Structures == meshes.size());
		// The blocks the structures were built in go once they are empty for a while: fewer frames than the profiler keeps.
		static_assert(2 * AccelerationStructures::c_IdleFrames + 200 < FrameProfiler::c_DefaultCapacity);
		for (uint32_t index = 0; index < 2 * AccelerationStructures::c_IdleFrames; index++)
			frame(true);
		result.Compacted = structures.GetStats();

		gpu.GetDevice().WaitForIdle();
		profiler.BeginFrame();
		Renderer::BeginFrame();
		Renderer::GetGPUProfiler().Resolve(true);
		profiler.EndFrame(0.0);
		const FrameStageID stage = RendererGPUStages::Get().RayStructures;
		const FrameStageID cpuStage = profiler.FindStage("Render.RayStructures");
		REQUIRE(cpuStage != c_InvalidFrameStage);
		uint32_t timed = 0;
		for (uint32_t age = 0; age < profiler.GetRecordedFrameCount(); age++)
		{
			const FrameSample recorded = profiler.GetFrame(age);
			result.LongestFrameCPUMs = std::max(result.LongestFrameCPUMs, static_cast<double>(recorded.StageMs[cpuStage]));
			if (!recorded.HasGPU || recorded.GPUStageMs[stage] <= 0.0f)
				continue;
			timed++;
			result.LongestFrameMs = std::max(result.LongestFrameMs, static_cast<double>(recorded.GPUStageMs[stage]));
		}
		CHECK((timed > 0 || !gpu.GetDevice().GetInfo().SupportsTimestamps));
		return result;
	}

	// The metrics of a measurement: `key` and what each holds, the memory only when asked for. A device without timestamps has
	// no GPU time to check.
	std::vector<std::string> GetKeys(const std::string& key, bool memory)
	{
		std::vector<std::string> keys = { key + "MaxFrameCPU" };
		if (memory)
			keys.insert(keys.end(), { key + "Memory", key + "PeakMemory" });
		if (Perf::MeasuresGPU())
			keys.push_back(key + "MaxFrame");
		return keys;
	}

	Perf::MetricValues GetValues(const std::string& key, bool memory, const StructureMeasurement& measured)
	{
		Perf::MetricValues values = { { key + "MaxFrameCPU", measured.LongestFrameCPUMs } };
		if (memory)
		{
			values[key + "Memory"] = static_cast<double>(measured.Compacted.StructureBytes) / c_BytesPerMiB;
			values[key + "PeakMemory"] = static_cast<double>(measured.PeakBytes) / c_BytesPerMiB;
		}
		if (Renderer::GetGraphicsDevice().GetInfo().SupportsTimestamps)
			values[key + "MaxFrame"] = measured.LongestFrameMs;
		return values;
	}

	void Report(const std::string& name, size_t meshes, const StructureMeasurement& measured)
	{
		MESSAGE(name, ": ", meshes, " meshes, ", measured.Compacted.Structures, " structures, ", measured.Compacted.Triangles, " triangles in ", measured.Frames,
			" frames; compacted ", static_cast<double>(measured.Compacted.StructureBytes) / c_BytesPerMiB, " MiB in blocks of ",
			static_cast<double>(measured.Compacted.HeldBytes) / c_BytesPerMiB, " MiB (before any was compacted ", measured.Built.Structures, " took ",
			static_cast<double>(measured.Built.StructureBytes) / c_BytesPerMiB, " MiB, scratch ", static_cast<double>(measured.Built.ScratchBytes) / c_BytesPerMiB,
			" MiB; at most ", static_cast<double>(measured.PeakBytes) / c_BytesPerMiB, " MiB in all); longest frame ", measured.LongestFrameMs, " ms on the GPU, ",
			measured.LongestFrameCPUMs, " ms on the main thread; most in a frame ", measured.MostBuilds, " builds, ", measured.MostTriangles, " triangles");
	}

	constexpr int c_RaySceneFrames = 300;
	constexpr int c_RaySceneJumps = 30;

	// The medians of a still view's frames: with the scene ready to trace, and of the same renderer after asking for no rays.
	struct RaySceneMeasurement
	{
		double FrameMs = 0.0;       // SceneRenderer::Render's CPU time
		double PlainFrameMs = 0.0;  // Without rays
		double CPUMs = 0.0;         // Render.RayScene
		double GPUMs = 0.0;         // GPU.RayScene (0 without timestamps)
		double JumpCPUMs = 0.0;     // Render.RayScene of a frame whose camera jumped: every proxy is read
		RaySceneStats Stats;
	};

	double GetMedian(std::vector<float> values)
	{
		REQUIRE(!values.empty());
		const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
		std::nth_element(values.begin(), middle, values.end());
		return *middle;
	}

	// Render.RayScene of the frames MeasureFrames measured last.
	double GetRaySceneCPUMs(int frames)
	{
		const FrameProfiler& profiler = FrameProfiler::Get();
		const FrameStageID stage = profiler.FindStage("Render.RayScene");
		REQUIRE(stage != c_InvalidFrameStage);
		std::vector<float> times;
		for (uint32_t age = 0; age < std::min(profiler.GetRecordedFrameCount(), static_cast<uint32_t>(frames)); age++)
		{
			const float time = profiler.GetFrame(age).StageMs[stage];
			if (time > 0.0f) // The frame that only collects the GPU's times draws nothing
				times.push_back(time);
		}
		return GetMedian(std::move(times));
	}

	RaySceneMeasurement MeasureRayScene(GPUContext& gpu, Scene& scene, const SceneCamera& camera, const glm::uvec2& viewport, const RaySceneSettings& settings)
	{
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(viewport.x, viewport.y);
		SceneRenderOptions options;
		options.RayTracing.Enabled = true;
		options.RayTracing.Scene = settings;
		// Until every mesh has its structure, everything around has been read once and what the scene streams in has arrived.
		const auto start = std::chrono::steady_clock::now();
		const auto settled = start + std::chrono::seconds(3);
		while (std::chrono::steady_clock::now() < settled || !renderer.GetStats().RayTracingReady || renderer.GetStats().RayScene.MeshesWaiting > 0)
		{
			REQUIRE_MESSAGE(std::chrono::steady_clock::now() - start < std::chrono::minutes(1), "The scene is not ready to trace");
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			gpu.GetDevice().EndFrame();
		}
		RaySceneMeasurement result;
		const FrameProfiler& profiler = FrameProfiler::Get();
		result.FrameMs = Perf::MeasureFrames(gpu, 60, c_RaySceneFrames, [&] { REQUIRE(renderer.Render(scene, camera, nullptr, options)); }).CPU.MedianMs;
		CHECK(renderer.GetStats().RayTracingReady);
		result.Stats = renderer.GetStats().RayScene;
		// An empty top level would cost next to nothing.
		CHECK(result.Stats.Meshes > 0);
		result.CPUMs = GetRaySceneCPUMs(c_RaySceneFrames);
		std::vector<float> gpuTimes;
		for (uint32_t age = 0; age < std::min<uint32_t>(profiler.GetRecordedFrameCount(), c_RaySceneFrames); age++)
		{
			const FrameSample frame = profiler.GetFrame(age);
			if (frame.HasGPU)
				gpuTimes.push_back(frame.GPUStageMs[RendererGPUStages::Get().RayScene]);
		}
		if (gpu.GetDevice().GetInfo().SupportsTimestamps)
			result.GPUMs = GetMedian(std::move(gpuTimes));
		// Back and forth by more than the margin of a reach that still holds everything.
		SceneRenderOptions jumping = options;
		jumping.RayTracing.Scene.Reach = 2000.0f;
		SceneCamera jumped = camera;
		bool away = false;
		Perf::MeasureFrames(gpu, 0, c_RaySceneJumps, [&]
		{
			away = !away;
			jumped.Position = camera.Position + glm::vec3(0.0f, away ? 600.0f : 0.0f, 0.0f);
			REQUIRE(renderer.Render(scene, jumped, nullptr, jumping));
			CHECK(renderer.GetStats().RayScene.ProxiesRead == renderer.GetStats().RayScene.Proxies);
		});
		result.JumpCPUMs = GetRaySceneCPUMs(c_RaySceneJumps);
		result.PlainFrameMs = Perf::MeasureFrames(gpu, 60, c_RaySceneFrames, [&] { REQUIRE(renderer.Render(scene, camera)); }).CPU.MedianMs;
		CHECK_FALSE(renderer.GetRayTracingScene());
		return result;
	}

	void MeasureRaySceneBudgets(GPUContext& gpu, Scene& scene, const SceneCamera& camera, const glm::uvec2& viewport, const RaySceneSettings& settings,
		const std::string& key)
	{
		std::vector<std::string> keys = { key + ".CPU" };
		if (Perf::MeasuresGPU())
			keys.push_back(key + ".GPU");
		Perf::CheckBudgetsConfirmed(keys, [&]
		{
			const RaySceneMeasurement measured = MeasureRayScene(gpu, scene, camera, viewport, settings);
			MESSAGE(key, ": ", measured.Stats.Proxies, " proxies, ", measured.Stats.Meshes, " meshes, ", static_cast<double>(measured.Stats.Bytes) / c_BytesPerMiB,
				" MiB; ", measured.CPUMs, " ms on the main thread (frame ", measured.FrameMs, " ms, without rays ", measured.PlainFrameMs, " ms), ", measured.GPUMs, " ms on the GPU; ",
				measured.JumpCPUMs, " ms on the main thread when the camera jumped");
			Perf::MetricValues values = { { key + ".CPU", measured.CPUMs } };
			if (gpu.GetDevice().GetInfo().SupportsTimestamps)
				values[key + ".GPU"] = measured.GPUMs;
			return values;
		});
	}

	SceneCamera GetPerspectiveCamera(const glm::vec3& eye, const glm::vec3& target, float farPlane)
	{
		SceneCamera camera;
		camera.Position = eye;
		camera.View = glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f));
		camera.Near = 0.1f;
		camera.Far = farPlane;
		camera.VerticalFOV = glm::radians(60.0f);
		camera.Projection = Math::PerspectiveReverseZ(camera.VerticalFOV, 16.0f / 9.0f, camera.Near, camera.Far);
		return camera;
	}

}

TEST_SUITE("PerfGPU.RayTracing")
{
	// Of the memory, what the structures take once compacted (Memory) and the most of everything on the way there (PeakMemory);
	// of the times, a frame's longest: the hitch of a scene that appears is its worst frame, whatever the others take.
	TEST_CASE("The showcase's meshes get their structures within the memory and the time per frame they may take")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		{
			Perf::ScopedApplicationJobSystem jobs;
			SampleMeshes sample("Showcase", false);
			CHECK(sample.Failed == 0);
			const std::string key = "PerfGPU.RayTracing.ShowcaseStructures";
			Perf::CheckBudgetsConfirmed(GetKeys(key, true), [&]
			{
				// Full detail everywhere: the most the scene can take.
				const StructureMeasurement measured = MeasureStructures(gpu, sample.GetScene(), sample.Meshes, 0.0f);
				Report("Showcase, full detail", sample.Meshes.size(), measured);
				return GetValues(key, true, measured);
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Every mesh of the open world has a structure within the memory they may take")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		{
			Perf::ScopedApplicationJobSystem jobs;
			SampleMeshes sample("OpenWorld", true);
			CHECK(sample.Failed == 0);
			const std::string key = "PerfGPU.RayTracing.OpenWorldStructures";
			Perf::CheckBudgetsConfirmed(GetKeys(key, true), [&]
			{
				Report("Open World, full detail", sample.Meshes.size(), MeasureStructures(gpu, sample.GetScene(), sample.Meshes, 0.0f));
				// The level rays meet: the coarsest within a centimeter of the full detail.
				const StructureMeasurement measured = MeasureStructures(gpu, sample.GetScene(), sample.Meshes, 0.01f);
				Report("Open World, levels within 1 cm", sample.Meshes.size(), measured);
				return GetValues(key, true, measured);
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A frame filled with builds to both of its limits takes no longer than it may")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		{
			Perf::ScopedApplicationJobSystem jobs;
			SceneTestAssets assets;
			Scene scene("Full Frames");
			Perf::AddCameraAndLight(scene);
			Perf::CreateCubeGrid(scene, 10000);
			// Three frames of as many structures as a frame builds, of all but its triangles.
			constexpr uint32_t c_Segments = 100;
			constexpr uint32_t c_Rings = static_cast<uint32_t>(AccelerationStructures::c_MaxTrianglesPerFrame / AccelerationStructures::c_MaxBuildsPerFrame / 2 / c_Segments) + 1;
			std::vector<Ref<Mesh>> meshes;
			for (uint32_t index = 0; index < 3 * AccelerationStructures::c_MaxBuildsPerFrame; index++)
			{
				// Sizes of their own, so that no two are alike.
				meshes.push_back(MeshFactory::CreateSphere(0.5f + 0.01f * static_cast<float>(index), c_Segments, c_Rings));
				assets.Add(meshes.back(), "Sphere");
			}
			const std::string key = "PerfGPU.RayTracing.FullFrameStructures";
			Perf::CheckBudgetsConfirmed(GetKeys(key, false), [&]
			{
				const StructureMeasurement measured = MeasureStructures(gpu, scene, meshes, 0.0f);
				Report("Full frames", meshes.size(), measured);
				CHECK(measured.MostBuilds == AccelerationStructures::c_MaxBuildsPerFrame);
				CHECK(measured.MostTriangles > AccelerationStructures::c_MaxTrianglesPerFrame * 95 / 100);
				return GetValues(key, false, measured);
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// The scene ready to trace (RayTracingScene) in a frame in which nothing moved: its records and instances are the GPU's
	// work, so the main thread's does not grow with the scene.
	TEST_CASE("A still scene of 100,000 instances is ready to trace for little of the main thread's time")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		{
			Perf::ScopedApplicationJobSystem jobs;
			SceneTestAssets assets;
			Scene scene("Ray Cubes");
			Perf::AddCameraAndLight(scene);
			Perf::CreateCubeGrid(scene, 100'000);
			// Every cube in the top level, however far.
			RaySceneSettings settings;
			settings.Reach = 0.0f;
			settings.MinAngle = 0.0f;
			MeasureRaySceneBudgets(gpu, scene, GetPerspectiveCamera(glm::vec3(0.0f, 380.0f, 310.0f), glm::vec3(0.0f), 3000.0f), glm::uvec2(1280, 720), settings,
				"PerfGPU.RayTracing.Scene100k");
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The showcase is ready to trace within the time it may take at 4K")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		{
			Perf::ScopedApplicationJobSystem jobs;
			SampleMeshes sample("Showcase", false);
			CHECK(sample.Failed == 0);
			MeasureRaySceneBudgets(gpu, sample.GetScene(), GetPerspectiveCamera(glm::vec3(0.0f, 10.0f, 40.0f), glm::vec3(0.0f), 1000.0f), glm::uvec2(3840, 2160),
				RaySceneSettings {}, "PerfGPU.RayTracing.ShowcaseScene4K");
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
