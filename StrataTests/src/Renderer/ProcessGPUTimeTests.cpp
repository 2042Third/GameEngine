#include <doctest/doctest.h>

#include "Renderer/ProcessGPUTime.h"

#include <chrono>
#include <optional>

using namespace Strata;
using namespace Strata::Tests;

// How a stage over a limit is judged by the GPU time this process itself used (GIScenes' RenderGIFrame); the system's count
// itself needs a GPU: GPU.SceneRenderer.GlobalIlluminationFrameTime.
TEST_SUITE("TestHelpers.ProcessGPUTime")
{
	TEST_CASE("A stage's own GPU time leaves out what other programs ran within it, and never less than the process used")
	{
		CHECK(GetOwnStageMilliseconds(16.0, std::nullopt) == 16.0);  // The system does not tell
		CHECK(GetOwnStageMilliseconds(586.0, 0.0) == 586.0);         // A count that saw nothing
		CHECK(GetOwnStageMilliseconds(586.0, 21.0) == 21.0);         // Another suite's work inside the stage
		CHECK(GetOwnStageMilliseconds(16.0, 21.0) == 16.0);          // The process's other work beside it
		CHECK(GetOwnStageMilliseconds(400.0, 420.0) == 400.0);       // Work of its own that holds the GPU stays over any limit
	}

	TEST_CASE("A stage over its limit is judged once the process's count stands still")
	{
		std::chrono::milliseconds waited(0);
		const auto wait = [&waited](std::chrono::milliseconds time) { waited += time; };
		int reads = 0;
		// Within the limit, or without a count from before the stage: its timestamps, without a wait.
		const auto standing = [&reads]() -> std::optional<double>
		{
			reads++;
			return 1021.0;
		};
		CHECK(JudgeStageMilliseconds(16.0, 250.0, 1000.0, standing, wait) == 16.0);
		CHECK(JudgeStageMilliseconds(586.0, 250.0, std::nullopt, standing, wait) == 586.0);
		CHECK(reads == 0);
		CHECK(waited.count() == 0);
		// Beside another suite: 586 ms on the clock, 21 ms of this process's own.
		CHECK(JudgeStageMilliseconds(586.0, 250.0, 1000.0, standing, wait) == 21.0);
		CHECK(reads == 2);

		// The engine's own 586 ms, counted late: 3 ms at first, then the rest. Judged by the first read it would pass.
		const double counts[] = { 1003.0, 1200.0, 1590.0, 1590.0 };
		reads = 0;
		const auto growing = [&]() -> std::optional<double> { return counts[reads++]; };
		CHECK(JudgeStageMilliseconds(586.0, 250.0, 1000.0, growing, wait) == 586.0);
		CHECK(reads == 4);

		// A count that never comes to rest, or is no longer told: the timestamps, after five seconds at most.
		waited = std::chrono::milliseconds(0);
		double endless = 1000.0;
		CHECK(JudgeStageMilliseconds(586.0, 250.0, 1000.0, [&endless]() -> std::optional<double> { return endless += 1.0; }, wait) == 586.0);
		CHECK(waited == std::chrono::seconds(5));
		CHECK(JudgeStageMilliseconds(586.0, 250.0, 1000.0, []() -> std::optional<double> { return std::nullopt; }, wait) == 586.0);
	}
}
