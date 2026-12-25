#include "Renderer/GIScenes.h"
#include "Renderer/ProcessGPUTime.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Renderer/GPUProfiler.h"
#include "Strata/Renderer/Renderer.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <thread>

using namespace Strata;
using namespace Strata::Tests;

// What RenderGIFrame's limit on a frame's GPU time rests on: the system's count of this process's own GPU time (how the limit is
// judged with it: TestHelpers.ProcessGPUTime).
TEST_SUITE("GPU.SceneRenderer.GlobalIlluminationFrameTime")
{
	TEST_CASE("The system's count of this process's GPU time holds the frames it rendered")
	{
		// Were the count to miss the renderer's work, a frame holding the GPU too long would pass RenderGIFrame's limit.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildYard(scene, assets);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.7f, 9.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		SceneRendererSpecification specification = ExactSpecification();
		specification.Quality.GlobalIllumination = GlobalIlluminationLevel::High;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(1280, 720);
		SetGlobalIllumination(scene, true);
		GPUProfiler& profiler = Strata::Renderer::GetGPUProfiler();
		REQUIRE(RenderGIFrame(renderer, scene, camera, {}));
		const std::optional<double> before = ReadProcessGPUMilliseconds();
		if (!before || !profiler.IsEnabled())
		{
			CHECK(gpu.GetNewErrorCount() == 0);
			MESSAGE("skipped: the system's count of a process's GPU time, or GPU timestamps");
			return;
		}
		// Other programs' work only lengthens a stage's timestamps: a stage's shortest time, as often as it ran, is at most what
		// this process used for it, once the stage ran free of their work a single time. Stage by stage, since beside other GPU
		// suites no whole frame need be. A suite that keeps the GPU busy can lengthen a stage in every one of 60 frames, so the
		// frames go on until the bound holds, for at most 30 seconds. A count that misses work never gets there: it falls behind
		// by as much with every frame.
		constexpr uint32_t c_FramesPerRound = 60;
		constexpr std::chrono::seconds c_Longest(30);
		struct StageTimes
		{
			double Shortest = std::numeric_limits<double>::max();
			uint32_t Count = 0;
		};
		std::map<uint32_t, StageTimes> stages;
		double shortestFrame = std::numeric_limits<double>::max();
		double ownMs = 0.0;
		double usedMs = 0.0;
		uint32_t frames = 0;
		const auto start = std::chrono::steady_clock::now();
		do
		{
			for (uint32_t frame = 0; frame < c_FramesPerRound; frame++)
			{
				REQUIRE(RenderGIFrame(renderer, scene, camera, {}));
				frames++;
				const SceneRendererGPUStats& stats = renderer.GetGPUStats();
				shortestFrame = std::min(shortestFrame, static_cast<double>(stats.BusyMs));
				for (const GPUStageTime& stage : stats.StageMs)
				{
					StageTimes& times = stages[stage.Stage];
					times.Shortest = std::min(times.Shortest, static_cast<double>(stage.Milliseconds));
					times.Count++;
				}
			}
			ownMs = 0.0;
			for (const auto& [stage, times] : stages)
				ownMs += times.Shortest * times.Count;
			REQUIRE(ownMs > 0.0);
			std::this_thread::sleep_for(std::chrono::milliseconds(500)); // As RenderGIFrame waits for the count
			const std::optional<double> after = ReadProcessGPUMilliseconds();
			REQUIRE(after.has_value());
			usedMs = *after - *before;
		} while (usedMs < 0.8 * ownMs && std::chrono::steady_clock::now() - start < c_Longest);
		MESSAGE("this process used " << usedMs << " ms in " << frames << " frames; its stages' shortest times make " << ownMs
			<< " ms, the shortest frame " << shortestFrame << " ms");
		CHECK(usedMs >= 0.8 * ownMs);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
