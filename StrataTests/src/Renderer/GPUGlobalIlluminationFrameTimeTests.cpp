#include "Renderer/GIScenes.h"
#include "Renderer/ProcessGPUTime.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Renderer/GPUProfiler.h"
#include "Strata/Renderer/Renderer.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <optional>
#include <thread>

using namespace Strata;
using namespace Strata::Tests;

// What RenderGIFrame's limit on a frame's GPU time rests on: the system's count of this process's own GPU time.
TEST_SUITE("GPU.SceneRenderer.GlobalIlluminationFrameTime")
{
	TEST_CASE("A stage's own GPU time leaves out what other programs ran within it, and never less than the process used")
	{
		CHECK(GetOwnStageMilliseconds(16.0, std::nullopt) == 16.0);  // The system does not tell
		CHECK(GetOwnStageMilliseconds(586.0, 0.0) == 586.0);         // A count that saw nothing
		CHECK(GetOwnStageMilliseconds(586.0, 21.0) == 21.0);         // Another suite's work inside the stage
		CHECK(GetOwnStageMilliseconds(16.0, 21.0) == 16.0);          // The process's other work beside it
		CHECK(GetOwnStageMilliseconds(400.0, 420.0) == 400.0);       // Work of its own that holds the GPU stays over any limit
	}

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
			MESSAGE("skipped: the system's count of a process's GPU time, or GPU timestamps");
			return;
		}
		// Other programs' work only lengthens a frame's timestamps: the shortest frame, as often as there were frames, is
		// at most what this process used.
		constexpr uint32_t c_Frames = 60;
		double shortest = std::numeric_limits<double>::max();
		for (uint32_t frame = 0; frame < c_Frames; frame++)
		{
			REQUIRE(RenderGIFrame(renderer, scene, camera, {}));
			shortest = std::min(shortest, static_cast<double>(renderer.GetGPUStats().BusyMs));
		}
		REQUIRE(shortest > 0.0);
		std::this_thread::sleep_for(std::chrono::milliseconds(500)); // As RenderGIFrame waits for the count
		const std::optional<double> after = ReadProcessGPUMilliseconds();
		REQUIRE(after.has_value());
		CAPTURE(shortest);
		CAPTURE(*after - *before);
		CHECK(*after - *before >= 0.8 * shortest * c_Frames);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
