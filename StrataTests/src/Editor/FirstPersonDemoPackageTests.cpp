#include <doctest/doctest.h>

#include "Perf/FirstPersonDemo.h"
#include "TestHelpers.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Process.h>

#include <chrono>
#include <optional>
#include <string>

// The game PerfGPU.Samples measures of the First Person Kit, exported with the real editor and toolchain (the CTest
// StrataTests.Package) and played headless: the perf tests run on the reference machine only, so a change of the kit that
// breaks their script or the demo shows here.

using namespace Strata;
using namespace Strata::Tests;

TEST_SUITE("Package.FirstPersonDemo")
{
	TEST_CASE("The measured First Person game plays the kit's demo by itself and ends")
	{
		std::string error;
		const std::optional<FirstPersonDemoGames> games = ExportFirstPersonDemo(error);
		REQUIRE_MESSAGE(games, error);
		// One of the two: without a GPU they play alike.
		ProcessSpecification process;
		process.Executable = games->GameGlobalIllumination;
		process.Arguments = { "--headless", "--save-directory", FileSystem::ToUTF8(CreateTemporaryDirectory("FirstPersonDemoSaves")) };
		const Process::RunResult run = Process::Run(process, std::chrono::minutes(3));
		INFO("Game output:\n", run.Output);
		REQUIRE_MESSAGE(run.Started, run.Error);
		REQUIRE_FALSE(run.TimedOut);
		CHECK(run.ExitCode == 0);
		CHECK(run.Output.find("FirstPerson: Lever is on") != std::string::npos);
		CHECK(run.Output.find("FirstPerson: Door opens") != std::string::npos);
		CHECK(run.Output.find(c_FirstPersonDemoPlayed) != std::string::npos);
		CHECK(run.Output.find(c_FirstPersonDemoInterrupted) == std::string::npos);
		CHECK_MESSAGE(FindUnexpectedMessages(run.Output).empty(), "the game logged warnings or errors");
	}
}
