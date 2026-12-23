#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/EditorContext.h"
#include "Perf/PerfUtils.h"
#include "Perf/RendererPerfUtils.h"
#include "Renderer/GPUTestUtils.h"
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
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <set>
#include <string>
#include <thread>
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
				complete = !handles.empty();
				for (const AssetHandle handle : handles)
				{
					if (assets->GetAssetState(handle) == AssetState::Failed)
						continue;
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
	private:
		EditorContext m_Context { EditorContextSpecification { false } };
		EditorCommandRegistry m_Commands;
	};

	struct StructureMeasurement
	{
		AccelerationStructureStats Built;     // With every structure at its size as built
		AccelerationStructureStats Compacted;
		double LongestFrameMs = 0.0;          // The most GPU time a frame spent on builds and compactions
		uint32_t Frames = 0;                  // From the first request until all of it is compacted
	};

	// Asks for the meshes' structures every frame, as a renderer does, from none until all of them are compacted, beside the
	// frames that draw the sample's scene: a graphics card with nothing else to do slows its clocks down (to a tenth), and
	// then the builds' time says nothing about a game's frame. A level whose error is at most `maxError` units is built.
	StructureMeasurement MeasureStructures(GPUContext& gpu, SampleMeshes& sample, float maxError)
	{
		const std::vector<Ref<Mesh>>& meshes = sample.Meshes;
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
			REQUIRE(renderer.Render(sample.GetScene(), camera));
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
			if (stats.Waiting == 0 && stats.Structures > 0 && stats.Compacted == stats.Structures)
				break;
		}
		CHECK(result.Compacted.Waiting == 0);
		CHECK(result.Compacted.Failed == 0);
		CHECK(result.Compacted.Compacted == result.Compacted.Structures);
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
		uint32_t timed = 0;
		for (uint32_t age = 0; age < profiler.GetRecordedFrameCount(); age++)
		{
			const FrameSample recorded = profiler.GetFrame(age);
			if (!recorded.HasGPU || recorded.GPUStageMs[stage] <= 0.0f)
				continue;
			timed++;
			result.LongestFrameMs = std::max(result.LongestFrameMs, static_cast<double>(recorded.GPUStageMs[stage]));
		}
		CHECK((timed > 0 || !gpu.GetDevice().GetInfo().SupportsTimestamps));
		return result;
	}

	void Report(const std::string& name, size_t meshes, const StructureMeasurement& measured)
	{
		MESSAGE(name, ": ", meshes, " meshes, ", measured.Compacted.Structures, " structures, ", measured.Compacted.Triangles, " triangles in ", measured.Frames,
			" frames; compacted ", static_cast<double>(measured.Compacted.StructureBytes) / c_BytesPerMiB, " MiB in blocks of ",
			static_cast<double>(measured.Compacted.HeldBytes) / c_BytesPerMiB, " MiB (before any was compacted ", measured.Built.Structures, " took ",
			static_cast<double>(measured.Built.StructureBytes) / c_BytesPerMiB, " MiB, scratch ", static_cast<double>(measured.Built.ScratchBytes) / c_BytesPerMiB,
			" MiB); longest frame ", measured.LongestFrameMs, " ms on the GPU");
	}

}

TEST_SUITE("PerfGPU.RayTracing")
{
	TEST_CASE("The showcase's meshes get their structures within the memory and the time per frame they may take")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!gpu.GetDevice().GetInfo().SupportsRayQuery || !Perf::MeasuresGPU())
		{
			MESSAGE("skipped: no ray tracing");
			return;
		}
		{
			Perf::ScopedApplicationJobSystem jobs;
			SampleMeshes sample("Showcase", false);
			Perf::CheckBudgetsConfirmed({ "PerfGPU.RayTracing.ShowcaseStructuresMemory", "PerfGPU.RayTracing.ShowcaseStructuresMaxFrame" }, [&]
			{
				// Full detail everywhere: the most the scene can take.
				const StructureMeasurement measured = MeasureStructures(gpu, sample, 0.0f);
				Report("Showcase, full detail", sample.Meshes.size(), measured);
				return Perf::MetricValues { { "PerfGPU.RayTracing.ShowcaseStructuresMemory", static_cast<double>(measured.Compacted.StructureBytes) / c_BytesPerMiB },
					{ "PerfGPU.RayTracing.ShowcaseStructuresMaxFrame", measured.LongestFrameMs } };
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Every mesh of the open world has a structure within the memory they may take")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!gpu.GetDevice().GetInfo().SupportsRayQuery || !Perf::MeasuresGPU())
		{
			MESSAGE("skipped: no ray tracing");
			return;
		}
		{
			Perf::ScopedApplicationJobSystem jobs;
			SampleMeshes sample("OpenWorld", true);
			Perf::CheckBudgetsConfirmed({ "PerfGPU.RayTracing.OpenWorldStructuresMemory", "PerfGPU.RayTracing.OpenWorldStructuresMaxFrame" }, [&]
			{
				Report("Open World, full detail", sample.Meshes.size(), MeasureStructures(gpu, sample, 0.0f));
				// The level rays meet: the coarsest within a centimeter of the full detail.
				const StructureMeasurement measured = MeasureStructures(gpu, sample, 0.01f);
				Report("Open World, levels within 1 cm", sample.Meshes.size(), measured);
				return Perf::MetricValues { { "PerfGPU.RayTracing.OpenWorldStructuresMemory", static_cast<double>(measured.Compacted.StructureBytes) / c_BytesPerMiB },
					{ "PerfGPU.RayTracing.OpenWorldStructuresMaxFrame", measured.LongestFrameMs } };
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
