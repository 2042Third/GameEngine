#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/EditorContext.h"
#include "Perf/PerfUtils.h"
#include "Perf/RendererPerfUtils.h"
#include "Perf/SceneGenerators.h"
#include "Renderer/CharacterSceneTestUtils.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/RaySceneTestUtils.h"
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
#include <Strata/Renderer/RayTracingCharacters.h>
#include <Strata/Renderer/RayTracingData.h>
#include <Strata/Renderer/RayTracingScene.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <random>
#include <set>
#include <string>
#include <string_view>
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
		double MostOfLimit = 0.0;             // The largest share of the triangles it might have built, by the time earlier builds took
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
			const uint64_t limit = structures.GetTriangleLimit();
			frame(true);
			result.Frames++;
			const AccelerationStructureStats& stats = structures.GetStats();
			if (stats.Compacted == 0)
				result.Built = stats;
			result.Compacted = stats;
			result.PeakBytes = std::max(result.PeakBytes, stats.HeldBytes + stats.ScratchBytes);
			result.MostBuilds = std::max(result.MostBuilds, stats.FrameBuilds);
			result.MostTriangles = std::max(result.MostTriangles, stats.FrameTriangles);
			result.MostOfLimit = std::max(result.MostOfLimit, static_cast<double>(stats.FrameTriangles) / static_cast<double>(limit));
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
			measured.LongestFrameCPUMs, " ms on the main thread; most in a frame ", measured.MostBuilds, " builds, ", measured.MostTriangles, " triangles, ",
			measured.MostOfLimit * 100.0, "% of the limit");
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
		double LampGPUMs = 0.0;     // GPU.RayScene of a frame in which a lamp moved: the light grid is built anew
		RaySceneStats Stats;
	};

	double GetMedian(std::vector<float> values)
	{
		REQUIRE(!values.empty());
		const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
		std::nth_element(values.begin(), middle, values.end());
		return *middle;
	}

	// A stage's times in the frames MeasureFrames measured last that ran it: of the main thread, or of the GPU (none without
	// timestamps).
	std::vector<float> GetStageTimes(const char* name, int frames)
	{
		const FrameProfiler& profiler = FrameProfiler::Get();
		const FrameStageID stage = profiler.FindStage(name);
		REQUIRE(stage != c_InvalidFrameStage);
		const bool onGPU = std::string_view(name).starts_with("GPU.");
		if (onGPU && !Renderer::GetGraphicsDevice().GetInfo().SupportsTimestamps)
			return {};
		std::vector<float> times;
		for (uint32_t age = 0; age < std::min(profiler.GetRecordedFrameCount(), static_cast<uint32_t>(frames)); age++)
		{
			const FrameSample frame = profiler.GetFrame(age);
			const float time = onGPU ? frame.GPUStageMs[stage] : frame.StageMs[stage];
			if (time > 0.0f) // The frame that only collects the GPU's times draws nothing
				times.push_back(time);
		}
		return times;
	}

	// Their median (0 on the GPU without timestamps).
	double GetStageMs(const char* name, int frames)
	{
		if (std::string_view(name).starts_with("GPU.") && !Renderer::GetGraphicsDevice().GetInfo().SupportsTimestamps)
			return 0.0;
		return GetMedian(GetStageTimes(name, frames));
	}

	double GetLongest(const std::vector<float>& times)
	{
		return times.empty() ? 0.0 : *std::max_element(times.begin(), times.end());
	}

	// Renders with rays for at least `minimum`, until every mesh has its structure and every material was looked at. Returns the most
	// Render.RayScene took of a frame.
	double SettleRayScene(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options,
		std::chrono::steady_clock::duration minimum)
	{
		FrameProfiler& profiler = FrameProfiler::Get();
		const FrameStageID stage = profiler.FindStage("Render.RayScene");
		REQUIRE(stage != c_InvalidFrameStage);
		double longest = 0.0;
		const auto start = std::chrono::steady_clock::now();
		bool ready = false;
		while (!ready || std::chrono::steady_clock::now() - start < minimum)
		{
			REQUIRE_MESSAGE(std::chrono::steady_clock::now() - start < std::chrono::minutes(1), "The scene is not ready to trace");
			profiler.BeginFrame();
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			gpu.GetDevice().EndFrame();
			profiler.EndFrame(0.001);
			longest = std::max(longest, static_cast<double>(profiler.GetFrame(0).StageMs[stage]));
			const SceneRendererStats& stats = renderer.GetStats();
			ready = stats.RayTracingReady && stats.RayScene.MeshesWaiting == 0 && stats.RayScene.MaterialsWaiting == 0 && stats.RayScene.Characters.Waiting == 0;
		}
		return longest;
	}

	RaySceneMeasurement MeasureRayScene(GPUContext& gpu, Scene& scene, const SceneCamera& camera, const glm::uvec2& viewport, const RaySceneSettings& settings)
	{
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(viewport.x, viewport.y);
		SceneRenderOptions options;
		options.RayTracing.Enabled = true;
		options.RayTracing.Scene = settings;
		// What the scene streams in has arrived by then, too.
		SettleRayScene(gpu, renderer, scene, camera, options, std::chrono::seconds(3));
		RaySceneMeasurement result;
		result.FrameMs = Perf::MeasureFrames(gpu, 60, c_RaySceneFrames, [&] { REQUIRE(renderer.Render(scene, camera, nullptr, options)); }).CPU.MedianMs;
		CHECK(renderer.GetStats().RayTracingReady);
		result.Stats = renderer.GetStats().RayScene;
		// An empty top level would cost next to nothing.
		CHECK(result.Stats.Meshes > 0);
		result.CPUMs = GetStageMs("Render.RayScene", c_RaySceneFrames);
		result.GPUMs = GetStageMs("GPU.RayScene", c_RaySceneFrames);
		// A lamp that swings.
		Entity lamp = scene.CreateEntity("Moving lamp");
		lamp.AddComponent<PointLightComponent>();
		float swing = 0.0f;
		const uint32_t grids = result.Stats.LightGrids;
		Perf::MeasureFrames(gpu, 10, c_RaySceneFrames, [&]
		{
			swing += 0.01f;
			lamp.GetComponent<TransformComponent>().Translation = camera.Position + glm::vec3(swing, 0.0f, 0.0f);
			lamp.MarkModified<TransformComponent>();
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
		});
		CHECK(renderer.GetStats().RayScene.LightGrids >= grids + c_RaySceneFrames);
		result.LampGPUMs = GetStageMs("GPU.RayScene", c_RaySceneFrames);
		scene.DestroyEntity(lamp);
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
		result.JumpCPUMs = GetStageMs("Render.RayScene", c_RaySceneJumps);
		result.PlainFrameMs = Perf::MeasureFrames(gpu, 60, c_RaySceneFrames, [&] { REQUIRE(renderer.Render(scene, camera)); }).CPU.MedianMs;
		CHECK_FALSE(renderer.GetRayTracingScene());
		return result;
	}

	void MeasureRaySceneBudgets(GPUContext& gpu, Scene& scene, const SceneCamera& camera, const glm::uvec2& viewport, const RaySceneSettings& settings,
		const std::string& key)
	{
		std::vector<std::string> keys = { key + ".CPU", key + ".JumpCPU" };
		if (Perf::MeasuresGPU())
			keys.insert(keys.end(), { key + ".GPU", key + ".MovingLampGPU" });
		Perf::CheckBudgetsConfirmed(keys, [&]
		{
			const RaySceneMeasurement measured = MeasureRayScene(gpu, scene, camera, viewport, settings);
			MESSAGE(key, ": ", measured.Stats.Proxies, " proxies, ", measured.Stats.Meshes, " meshes, ", static_cast<double>(measured.Stats.Bytes) / c_BytesPerMiB,
				" MiB; ", measured.CPUMs, " ms on the main thread (frame ", measured.FrameMs, " ms, without rays ", measured.PlainFrameMs, " ms), ", measured.GPUMs, " ms on the GPU; ",
				measured.JumpCPUMs, " ms on the main thread when the camera jumped, ", measured.LampGPUMs, " ms on the GPU when a lamp moved");
			Perf::MetricValues values = { { key + ".CPU", measured.CPUMs }, { key + ".JumpCPU", measured.JumpCPUMs } };
			if (gpu.GetDevice().GetInfo().SupportsTimestamps)
			{
				values[key + ".GPU"] = measured.GPUMs;
				values[key + ".MovingLampGPU"] = measured.LampGPUMs;
			}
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

	// A ray through the center of each pixel of a GetPerspectiveCamera's view.
	std::vector<RenderData::RayQueryInput> MakeViewRays(const SceneCamera& camera, const glm::uvec2& size)
	{
		std::vector<RenderData::RayQueryInput> rays;
		const glm::mat3 toWorld(glm::inverse(camera.View));
		const float height = std::tan(camera.VerticalFOV * 0.5f);
		for (uint32_t y = 0; y < size.y; y++)
		{
			for (uint32_t x = 0; x < size.x; x++)
			{
				const glm::vec2 ndc((static_cast<float>(x) + 0.5f) * 2.0f / static_cast<float>(size.x) - 1.0f, 1.0f - (static_cast<float>(y) + 0.5f) * 2.0f / static_cast<float>(size.y));
				RenderData::RayQueryInput ray;
				ray.Origin = glm::vec3(0.0f);
				ray.Direction = glm::normalize(toWorld * glm::vec3(ndc.x * height * 16.0f / 9.0f, ndc.y * height, -1.0f));
				ray.Mask = RenderData::c_RaySolid;
				ray.ConeSpread = 2.0f * height / static_cast<float>(size.y);
				rays.push_back(ray);
			}
		}
		return rays;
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
				// Of the limit then: it follows the time builds took, those of the cases before this one too.
				CHECK(measured.MostOfLimit > 0.9);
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

	// Every mesh and every material is another one: what the main thread looks up while thousands of structures are built, and keeps
	// loaded afterwards.
	TEST_CASE("Ten thousand meshes and materials cost the main thread little while their structures are built, and less when they are")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		{
			Perf::ScopedApplicationJobSystem jobs;
			SceneTestAssets assets;
			Scene scene("Ray Meshes");
			Perf::AddCameraAndLight(scene);
			const AssetHandle texture = assets.AddSolidTexture(glm::u8vec4(200, 180, 160, 255), TextureFormat::RGBA8);
			for (Entity entity : Perf::CreateUniqueMeshGrid(scene, assets, 10'000))
			{
				MaterialProperties properties;
				properties.BaseColorMap = texture;
				entity.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(properties);
				entity.MarkModified<MeshRendererComponent>();
			}
			SceneRenderOptions options;
			options.RayTracing.Enabled = true;
			options.RayTracing.Scene.Reach = 0.0f;
			options.RayTracing.Scene.MinAngle = 0.0f;
			const SceneCamera camera = GetPerspectiveCamera(glm::vec3(0.0f, 120.0f, 100.0f), glm::vec3(0.0f), 1000.0f);
			const std::string key = "PerfGPU.RayTracing.ManyMeshes";
			Perf::CheckBudgetsConfirmed({ key + ".CPU", key + ".MaxFrameCPU" }, [&]
			{
				SceneRenderer renderer(Perf::MeasuredRendererSpecification());
				renderer.SetViewportSize(1280, 720);
				// Drawn once before rays are asked for: the frame that uploads the scene is not theirs.
				Perf::MeasureFrames(gpu, 0, 30, [&] { REQUIRE(renderer.Render(scene, camera)); });
				const double longest = SettleRayScene(gpu, renderer, scene, camera, options, std::chrono::seconds(1));
				const RaySceneStats stats = renderer.GetStats().RayScene;
				CHECK(stats.Meshes == 10'000);
				Perf::MeasureFrames(gpu, 10, c_RaySceneFrames, [&] { REQUIRE(renderer.Render(scene, camera, nullptr, options)); });
				const double settled = GetStageMs("Render.RayScene", c_RaySceneFrames);
				MESSAGE(key, ": ", settled, " ms on the main thread, at most ", longest, " ms while the structures were built");
				return Perf::MetricValues { { key + ".CPU", settled }, { key + ".MaxFrameCPU", longest } };
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// As many characters as rays meet, each posed anew in every frame: skinned, and refitted or built anew. Of the frames, what they
	// take (GPU), the longest (MaxFrameGPU: a few of them build many anew) and the longest while all of them appear (AppearGPU). The
	// rays are one per pixel of 1280 x 720, on one character that fills the view and between those of the crowd.
	TEST_CASE("Sixty-four walking characters of 10,000 triangles are posed for rays within the time they may take")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		{
			Perf::ScopedApplicationJobSystem jobs;
			SceneTestAssets assets;
			constexpr uint32_t c_Joints = 40;
			constexpr float c_JointLength = 0.045f;
			CharacterScene scene(assets, SkinSource(CreateSkinnedTube({ .Joints = c_Joints, .RingsPerJoint = 5, .Sides = 25, .JointLength = c_JointLength, .Radius = 0.15f })));
			CHECK(scene.GetSource().Skinned->GetIndices().size() / 3 == 10'000);
			Perf::AddCameraAndLight(scene.Contents);
			for (uint32_t index = 0; index < RayTracingCharacters::c_MaxCharacters; index++)
				scene.Add(glm::vec3(static_cast<float>(index % 8) * 1.5f - 5.25f, 0.0f, static_cast<float>(index / 8) * -1.5f));
			const auto pose = [&](float time)
			{
				for (size_t index = 0; index < scene.Characters.size(); index++)
					scene.SetPose(scene.Characters[index], SwayingChain(c_Joints, time + static_cast<float>(index), c_JointLength, 0.1f));
			};
			pose(0.0f);
			SceneRenderOptions options;
			options.RayTracing.Enabled = true;
			const SceneCamera camera = GetPerspectiveCamera(glm::vec3(0.0f, 4.0f, 9.0f), glm::vec3(0.0f, 0.5f, -5.0f), 1000.0f);
			SceneCamera close = GetPerspectiveCamera(glm::vec3(-0.75f, 0.3f, 1.0f), glm::vec3(-0.75f, 0.3f, 0.0f), 1000.0f);
			close.VerticalFOV = glm::radians(8.0f);
			close.Projection = Math::PerspectiveReverseZ(close.VerticalFOV, 16.0f / 9.0f, close.Near, close.Far);
			const glm::uvec2 raySize(1280, 720);
			const std::vector<RenderData::RayQueryInput> closeRays = MakeViewRays(close, raySize);
			const SceneCamera amid = GetPerspectiveCamera(glm::vec3(0.0f, 1.0f, 3.0f), glm::vec3(0.0f, 0.9f, -5.0f), 1000.0f);
			const std::vector<RenderData::RayQueryInput> crowdRays = MakeViewRays(amid, raySize);
			const std::string key = "PerfGPU.RayTracing.Characters";
			std::vector<std::string> keys = { key + ".CPU", key + ".Memory" };
			if (Perf::MeasuresGPU())
				keys.insert(keys.end(), { key + ".GPU", key + ".MaxFrameGPU", key + ".AppearGPU", key + ".CloseRays", key + ".CrowdRays" });
			Perf::CheckBudgetsConfirmed(keys, [&]
			{
				SceneRenderer renderer(Perf::MeasuredRendererSpecification());
				renderer.SetViewportSize(1920, 1080);
				SettleRayScene(gpu, renderer, scene.Contents, camera, options, std::chrono::seconds(2));
				float time = 0.0f;
				uint32_t builds = 0;
				uint32_t buildFrames = 0;
				const auto walk = [&](const SceneCamera& from)
				{
					time += 1.0f / 60.0f;
					pose(time);
					REQUIRE(renderer.Render(scene.Contents, from, nullptr, options));
				};
				const Perf::FrameMeasurement walking = Perf::MeasureFrames(gpu, 60, c_RaySceneFrames, [&]
				{
					walk(camera);
					CHECK(renderer.GetStats().RayScene.Characters.Skinned == RayTracingCharacters::c_MaxCharacters);
					builds += renderer.GetStats().RayScene.Characters.Builds;
					buildFrames += renderer.GetStats().RayScene.Characters.Builds > 0 ? 1 : 0;
				});
				const RayCharacterStats stats = renderer.GetStats().RayScene.Characters;
				CHECK(stats.Characters == RayTracingCharacters::c_MaxCharacters);
				CHECK(stats.Triangles == uint64_t(10'000) * RayTracingCharacters::c_MaxCharacters);
				CHECK(buildFrames * 10 < c_RaySceneFrames); // They are what costs
				const double cpu = GetStageMs("Render.RayScene", c_RaySceneFrames);
				const double gpuTime = GetStageMs("GPU.RayCharacters", c_RaySceneFrames);
				const double longest = GetLongest(GetStageTimes("GPU.RayCharacters", c_RaySceneFrames));
				const double walkingScene = GetStageMs("GPU.RayScene", c_RaySceneFrames);
				const AccelerationStructureStats structures = Renderer::GetAccelerationStructures()->GetStats();
				const double memory = static_cast<double>(stats.VertexBytes + structures.HeldBytes + structures.ScratchBytes) / c_BytesPerMiB;
				MESSAGE(key, ": ", gpuTime, " ms on the GPU, at most ", longest, " ms, the ray scene ", cpu, " ms on the main thread, ", builds, " built anew in ", buildFrames, " of ",
					c_RaySceneFrames + 60, " frames; vertices ", static_cast<double>(stats.VertexBytes) / c_BytesPerMiB, " MiB, structures ",
					static_cast<double>(structures.StructureBytes) / c_BytesPerMiB, " MiB in ", static_cast<double>(structures.HeldBytes) / c_BytesPerMiB, " MiB, scratch ",
					static_cast<double>(structures.ScratchBytes) / c_BytesPerMiB, " MiB");
				Perf::MetricValues values = { { key + ".CPU", cpu }, { key + ".Memory", memory } };
				if (!gpu.GetDevice().GetInfo().SupportsTimestamps)
					return values;

				// What the rays take, of structures that go on being refitted and built anew.
				const auto trace = [&](const SceneCamera& from, const std::vector<RenderData::RayQueryInput>& rays, double leastMet)
				{
					options.RayTracing.Queries = rays;
					constexpr int c_RayFrames = 120;
					Perf::MeasureFrames(gpu, 10, c_RayFrames, [&] { walk(from); });
					const double milliseconds = GetStageMs("GPU.RayQueries", c_RayFrames);
					size_t met = 0;
					for (const RenderData::RayQueryResult& result : ReadRayResults(gpu, renderer, rays.size()))
						met += result.IsHit() ? 1 : 0;
					options.RayTracing.Queries = {};
					CHECK(static_cast<double>(met) > leastMet * static_cast<double>(rays.size()));
					MESSAGE(key, ": ", milliseconds, " ms for ", rays.size(), " rays, of which ", met, " met a character");
					return milliseconds;
				};
				const double closeTime = trace(close, closeRays, 0.7);
				const double crowdTime = trace(amid, crowdRays, 0.15);

				const Perf::FrameMeasurement standing = Perf::MeasureFrames(gpu, 60, c_RaySceneFrames, [&]
				{
					REQUIRE(renderer.Render(scene.Contents, camera, nullptr, options));
					CHECK(renderer.GetStats().RayScene.Characters.Skinned == 0);
				});
				CHECK(GetStageTimes("GPU.RayCharacters", c_RaySceneFrames - 10).empty()); // The last built anew are long done
				MESSAGE(key, ": standing, the ray scene takes ", GetStageMs("Render.RayScene", c_RaySceneFrames), " ms on the main thread and ", GetStageMs("GPU.RayScene", c_RaySceneFrames),
					" ms on the GPU (walking ", walkingScene, "), the GPU's frame ", Perf::MeasureGPU(standing), " ms (walking ", Perf::MeasureGPU(walking), ")");

				// All of them anew, as when a crowd comes within reach.
				options.RayTracing.Enabled = false;
				Perf::MeasureFrames(gpu, 0, 5, [&] { walk(camera); });
				options.RayTracing.Enabled = true;
				uint32_t appeared = 0;
				Perf::MeasureFrames(gpu, 0, 10, [&]
				{
					walk(camera);
					appeared += renderer.GetStats().RayScene.Characters.Builds;
				});
				CHECK(appeared >= RayTracingCharacters::c_MaxCharacters);
				const double appearing = GetLongest(GetStageTimes("GPU.RayCharacters", 11));
				MESSAGE(key, ": at most ", appearing, " ms on the GPU of a frame while all of them appear");
				values.insert({ { key + ".GPU", gpuTime }, { key + ".MaxFrameGPU", longest }, { key + ".AppearGPU", appearing }, { key + ".CloseRays", closeTime },
					{ key + ".CrowdRays", crowdTime } });
				return values;
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A thousand walking characters, of which rays meet the nearest, cost the main thread little more than those")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		{
			Perf::ScopedApplicationJobSystem jobs;
			SceneTestAssets assets;
			constexpr uint32_t c_Count = 1000;
			constexpr uint32_t c_Joints = 8;
			CharacterScene scene(assets, SkinSource(CreateSkinnedTube({ .Joints = c_Joints, .RingsPerJoint = 2, .Sides = 8, .JointLength = 0.22f, .Radius = 0.15f })));
			Perf::AddCameraAndLight(scene.Contents);
			for (uint32_t index = 0; index < c_Count; index++)
				scene.Add(glm::vec3(static_cast<float>(index % 40) * 1.5f - 30.0f, 0.0f, static_cast<float>(index / 40) * -1.5f));
			SceneRenderOptions options;
			options.RayTracing.Enabled = true;
			const SceneCamera camera = GetPerspectiveCamera(glm::vec3(0.0f, 4.0f, 9.0f), glm::vec3(0.0f, 0.5f, -5.0f), 1000.0f);
			const std::string key = "PerfGPU.RayTracing.Crowd.CPU";
			Perf::CheckBudgetsConfirmed({ key }, [&]
			{
				SceneRenderer renderer(Perf::MeasuredRendererSpecification());
				renderer.SetViewportSize(1280, 720);
				float time = 0.0f;
				const auto walk = [&]
				{
					time += 1.0f / 60.0f;
					for (size_t index = 0; index < scene.Characters.size(); index++)
						scene.SetPose(scene.Characters[index], SwayingChain(c_Joints, time + static_cast<float>(index), 0.22f, 0.1f));
					REQUIRE(renderer.Render(scene.Contents, camera, nullptr, options));
				};
				walk();
				SettleRayScene(gpu, renderer, scene.Contents, camera, options, std::chrono::seconds(1));
				Perf::MeasureFrames(gpu, 60, c_RaySceneFrames, walk);
				const RayCharacterStats& stats = renderer.GetStats().RayScene.Characters;
				CHECK(stats.Characters == RayTracingCharacters::c_MaxCharacters);
				CHECK(stats.Skinned == RayTracingCharacters::c_MaxCharacters);
				CHECK(stats.LeftOut > 500);
				const double cpu = GetStageMs("Render.RayScene", c_RaySceneFrames);
				MESSAGE(key, ": ", cpu, " ms on the main thread, ", stats.LeftOut, " of ", c_Count, " characters left out");
				return Perf::MetricValues { { key, cpu } };
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// A ray per pixel of the view at 1280 x 720 through SceneRenderOptions::RayTracing's Queries: what meeting and reading a surface, a
	// shadow ray and shading by lamps cost, for whoever plans with them. Reading and writing 208 bytes a ray is part of it.
	TEST_CASE("Rays through the showcase cost what they may: along the view, scattered, with the sun's shadow and with lamps")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		if (!Perf::MeasuresGPU())
			return;
		{
			Perf::ScopedApplicationJobSystem jobs;
			SampleMeshes sample("Showcase", false);
			CHECK(sample.Failed == 0);
			const glm::uvec2 size(1280, 720);
			// The view of one of the tour's shots, where most rays meet something.
			Entity from = sample.GetScene().FindEntityByName("Shot6.From");
			Entity look = sample.GetScene().FindEntityByName("Shot6.Look");
			REQUIRE(from);
			REQUIRE(look);
			const SceneCamera camera = GetPerspectiveCamera(glm::vec3(sample.GetScene().GetWorldTransform(from)[3]), glm::vec3(sample.GetScene().GetWorldTransform(look)[3]), 1000.0f);
			// The scene's lamps are off at its time of day.
			for (uint32_t index = 0; index < 8; index++)
			{
				const float turn = static_cast<float>(index) * glm::quarter_pi<float>();
				Entity lamp = sample.GetScene().CreateEntity("Lamp");
				lamp.GetComponent<TransformComponent>().Translation = glm::vec3(sample.GetScene().GetWorldTransform(look)[3]) + glm::vec3(8.0f * std::cos(turn), 3.0f, 8.0f * std::sin(turn));
				lamp.MarkModified<TransformComponent>();
				PointLightComponent& light = lamp.AddComponent<PointLightComponent>();
				light.Range = 30.0f;
				light.CastShadows = true;
			}
			std::vector<RenderData::RayQueryInput> rays = MakeViewRays(camera, size);
			const std::string key = "PerfGPU.RayTracing.ShowcaseRays";
			std::vector<RenderData::RayQueryInput> scattered = rays;
			std::shuffle(scattered.begin(), scattered.end(), std::mt19937(7));
			Perf::CheckBudgetsConfirmed({ key + ".View", key + ".Scattered", key + ".ScatteredSun", key + ".ScatteredLamps" }, [&]
			{
				SceneRenderer renderer(Perf::MeasuredRendererSpecification());
				renderer.SetViewportSize(size.x, size.y);
				SceneRenderOptions options;
				options.RayTracing.Enabled = true;
				SettleRayScene(gpu, renderer, sample.GetScene(), camera, options, std::chrono::seconds(3));
				size_t met = 0;
				double light = 0.0; // Of the rays measured last, on average
				const auto measure = [&](std::vector<RenderData::RayQueryInput>& queries, uint32_t flags, uint32_t lamps)
				{
					for (RenderData::RayQueryInput& ray : queries)
					{
						ray.LightFlags = flags;
						ray.MaxLamps = lamps;
						ray.ShadowedLamps = lamps;
					}
					options.RayTracing.Queries = queries;
					constexpr int c_RayFrames = 60;
					Perf::MeasureFrames(gpu, 10, c_RayFrames, [&] { REQUIRE(renderer.Render(sample.GetScene(), camera, nullptr, options)); });
					const double milliseconds = GetStageMs("GPU.RayQueries", c_RayFrames);
					met = 0;
					light = 0.0;
					for (const RenderData::RayQueryResult& result : ReadRayResults(gpu, renderer, queries.size()))
					{
						met += result.IsHit() ? 1 : 0;
						light += result.IsHit() ? static_cast<double>(result.Radiance.g) / static_cast<double>(queries.size()) : 0.0;
					}
					return milliseconds;
				};
				const double view = measure(rays, 0, 0);
				CHECK(met > rays.size() * 3 / 4);
				CHECK(light == 0.0);
				const double bare = measure(scattered, 0, 0);
				const double sun = measure(scattered, RenderData::c_HitLightSun | RenderData::c_HitLightSunShadow, 0);
				CHECK(light > 0.0);
				const double lamps = measure(scattered, 0, 4);
				CHECK(light > 0.0);
				MESSAGE(key, ": ", rays.size(), " rays, ", met, " of them met something: ", view, " ms to meet and read a surface along the view, ", bare, " ms scattered, ",
					sun, " ms with the sun and its shadow, ", lamps, " ms with up to 4 shadowed lamps");
				return Perf::MetricValues { { key + ".View", view }, { key + ".Scattered", bare }, { key + ".ScatteredSun", sun }, { key + ".ScatteredLamps", lamps } };
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// A sample of the path-traced view (SceneRenderOptions::PathTracing) in 4K: what decides how many of them the editor gives a frame.
	// The first sample of a camera that moves costs as much as any other.
	TEST_CASE("A sample of the path-traced view in 4K costs what it may, and the closed view nothing")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		if (!Perf::MeasuresGPU())
			return;
		{
			Perf::ScopedApplicationJobSystem jobs;
			SampleMeshes sample("Showcase", false);
			CHECK(sample.Failed == 0);
			Entity from = sample.GetScene().FindEntityByName("Shot6.From");
			Entity look = sample.GetScene().FindEntityByName("Shot6.Look");
			REQUIRE(from);
			REQUIRE(look);
			const SceneCamera camera = GetPerspectiveCamera(glm::vec3(sample.GetScene().GetWorldTransform(from)[3]), glm::vec3(sample.GetScene().GetWorldTransform(look)[3]), 1000.0f);
			const std::string key = "PerfGPU.RayTracing.ShowcasePathTraced4K";
			Perf::CheckBudgetsConfirmed({ key + ".Sample", key + ".CPU", key + ".Closed" }, [&]
			{
				SceneRenderer renderer(Perf::MeasuredRendererSpecification());
				renderer.SetViewportSize(3840, 2160);
				constexpr int c_PathFrames = 60;
				// The closed view first and last: the same renderer, before it traced and after.
				const auto measureClosed = [&]
				{
					const double milliseconds = Perf::MeasureFrames(gpu, 30, c_PathFrames, [&] { REQUIRE(renderer.Render(sample.GetScene(), camera)); }).CPU.MedianMs;
					CHECK(renderer.GetStats().PathTracing.Bytes == 0);
					CHECK_FALSE(renderer.GetRayTracingScene());
					return milliseconds;
				};
				Perf::MeasureFrames(gpu, 0, 600, [&] { REQUIRE(renderer.Render(sample.GetScene(), camera)); }); // Textures stream in
				const double closedBefore = measureClosed();
				SceneRenderOptions options;
				options.PathTracing.Enabled = true;
				SettleRayScene(gpu, renderer, sample.GetScene(), camera, options, std::chrono::seconds(3));
				const double open = Perf::MeasureFrames(gpu, 30, c_PathFrames, [&]
				{
					REQUIRE(renderer.Render(sample.GetScene(), camera, nullptr, options));
					CHECK(renderer.GetStats().PathTracing.SamplesAdded == 1);
				}).CPU.MedianMs;
				const double sampleMs = GetStageMs("GPU.PathTracing", c_PathFrames);
				const uint64_t bytes = renderer.GetStats().PathTracing.Bytes;
				CHECK(bytes == uint64_t(3840) * 2160 * 16);
				// At rest, with the time the editor gives a frame then.
				options.PathTracing.FrameMilliseconds = 25.0f;
				const uint32_t before = renderer.GetStats().PathTracing.Samples;
				const auto start = std::chrono::steady_clock::now();
				Perf::MeasureFrames(gpu, 10, c_PathFrames, [&] { REQUIRE(renderer.Render(sample.GetScene(), camera, nullptr, options)); });
				const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
				const double restMs = GetStageMs("GPU.PathTracing", c_PathFrames);
				const uint32_t restSamples = renderer.GetStats().PathTracing.SamplesAdded;
				const double samplesPerSecond = static_cast<double>(renderer.GetStats().PathTracing.Samples - before) / seconds;
				CHECK(restSamples > 1);
				CHECK(restMs < 35.0);
				const double closedAfter = measureClosed();
				MESSAGE(key, ": ", sampleMs, " ms a sample on the GPU, ", static_cast<double>(bytes) / c_BytesPerMiB, " MiB; the main thread's frame ", open,
					" ms open, ", closedAfter, " ms once closed, ", closedBefore, " ms where it never was open; at rest ",
					restSamples, " samples a frame in ", restMs, " ms, ", samplesPerSecond, " a second");
				return Perf::MetricValues { { key + ".Sample", sampleMs }, { key + ".CPU", std::max(open - closedAfter, 0.0) },
					{ key + ".Closed", std::max(closedAfter - closedBefore, 0.0) } };
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
