#include <doctest/doctest.h>

#include "Perf/FirstPersonDemo.h"
#include "Perf/PerfUtils.h"
#include "Runtime/PerfLogReader.h"
#include "TestHelpers.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Platform.h>
#include <Strata/Core/Process.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;

namespace
{

	constexpr const char* c_TourWorkMedian = "PerfGPU.Samples.OpenWorldTour.FrameWorkMedianMs";
	constexpr const char* c_TourWorkP95 = "PerfGPU.Samples.OpenWorldTour.FrameWorkP95Ms";
	constexpr const char* c_TourGPUMedian = "PerfGPU.Samples.OpenWorldTour.GPUBusyMedianMs";
	constexpr const char* c_StartLongestWork = "PerfGPU.Samples.OpenWorldStart.LongestFrameWorkMs";

	// The tour's frames measured: those of its first c_TourWindowMs, from the first frame with a cell of the island loaded
	// (what comes before is the loading scene's). The game runs as players see it, its frame rate the display's or, where
	// the driver does not pace the window, as fast as it draws (a frame every millisecond here), so the run's length is game
	// time (StrataRuntime --seconds), never a count of frames: c_TourSeconds of game time take at least as long on the
	// clock, and cover the window once the first cell arrived within the seconds left.
	constexpr double c_TourWindowMs = 8'000.0;
	constexpr uint32_t c_TourSeconds = 12;

	// The showcase's tour (High Desert Outpost): 70 s of its 78 s, from the first frame drawn with nothing loading (the
	// loading scene and the stations' wait come before), at 2560 x 1440 (a 3840 x 2160 window does not fit the reference
	// display, and the runtime has no exclusive fullscreen: the spec's ruling Q7). 90 s of game time leave room for the wait.
	constexpr double c_ShowcaseWindowMs = 70'000.0;
	constexpr uint32_t c_ShowcaseSeconds = 90;

	struct ShowcaseMetrics
	{
		const char* GPUMedian;
		const char* GPUP95;
		const char* WorkMedian; // Null: not recorded at this preset
	};
	constexpr ShowcaseMetrics c_ShowcaseHigh = { "PerfGPU.Samples.ShowcaseHigh1440.GPUBusyMedianMs", "PerfGPU.Samples.ShowcaseHigh1440.GPUBusyP95Ms",
		"PerfGPU.Samples.ShowcaseHigh1440.FrameWorkMedianMs" };
	constexpr ShowcaseMetrics c_ShowcaseUltra = { "PerfGPU.Samples.ShowcaseUltra1440.GPUBusyMedianMs", "PerfGPU.Samples.ShowcaseUltra1440.GPUBusyP95Ms",
		nullptr };

	// The First Person Kit's demo at High: the frames people play, at the sizes they play them. Over the demo's seconds the
	// median of the GPU's busy time (the frame's cost), its 95th percentile (what the walk's worst views cost) and the median
	// of the main thread's work, each by the time the frames lasted (Perf::TimeWeightedPercentile): while the sun's cascades
	// are kept a frame is so cheap that 2.5 times as many fit into a second, and for how long they are kept differs by run.
	// GPU.Shadows of a frame that draws the sun's cascades is 0.4 to 0.9 ms at High (their depth in two textures below 1 GiB) and from
	// 0.06 ms at Medium, of one that keeps them 0 to 0.3 ms and 0.02.
	constexpr double c_KeptShadowsMs = 0.35;
	constexpr double c_KeptShadowsMediumMs = 0.04;

	struct FirstPersonMetrics
	{
		const char* GPUMedian;
		const char* GPUP95;
		const char* AOMedian; // GPU.AO, which the frame's whole time is too coarse to guard
		const char* WorkMedian;
		double KeptShadowsMs = c_KeptShadowsMs;
	};
	constexpr FirstPersonMetrics c_FirstPersonHighGI4K = { "PerfGPU.Samples.FirstPersonHighGI4K.GPUBusyMedianMs",
		"PerfGPU.Samples.FirstPersonHighGI4K.GPUBusyP95Ms", "PerfGPU.Samples.FirstPersonHighGI4K.AOMedianMs",
		"PerfGPU.Samples.FirstPersonHighGI4K.FrameWorkMedianMs" };
	constexpr FirstPersonMetrics c_FirstPersonHigh1440 = { "PerfGPU.Samples.FirstPersonHigh1440.GPUBusyMedianMs",
		"PerfGPU.Samples.FirstPersonHigh1440.GPUBusyP95Ms", "PerfGPU.Samples.FirstPersonHigh1440.AOMedianMs",
		"PerfGPU.Samples.FirstPersonHigh1440.FrameWorkMedianMs" };
	constexpr FirstPersonMetrics c_FirstPersonMedium4K = { "PerfGPU.Samples.FirstPersonMedium4K.GPUBusyMedianMs",
		"PerfGPU.Samples.FirstPersonMedium4K.GPUBusyP95Ms", "PerfGPU.Samples.FirstPersonMedium4K.AOMedianMs",
		"PerfGPU.Samples.FirstPersonMedium4K.FrameWorkMedianMs", c_KeptShadowsMediumMs };

	// Starts of the game per attempt at most: a person's hand on the mouse ends the demo, and the run is started again.
	constexpr uint32_t c_FirstPersonStarts = 3;

	// The value at `fraction` (0.5 the median, 0.95 the 95th percentile) of the finite values, nearest rank.
	double Percentile(std::vector<double> values, double fraction)
	{
		std::erase_if(values, [](double value) { return !std::isfinite(value); });
		REQUIRE_FALSE(values.empty());
		std::sort(values.begin(), values.end());
		const size_t index = std::min(values.size() - 1, static_cast<size_t>(std::ceil(fraction * static_cast<double>(values.size()))) - 1);
		return values[index];
	}

	size_t RequireColumn(const Tests::PerfLogTable& table, std::string_view name)
	{
		const std::optional<size_t> column = table.FindColumn(name);
		REQUIRE_MESSAGE(column.has_value(), "the perf log has no column ", std::string(name));
		return *column;
	}

	// The showcase's exported game (STRATA_SHOWCASE_GAME) through its tour at a preset, started once per attempt.
	void MeasureShowcaseTour(const char* preset, const ShowcaseMetrics& metrics)
	{
		const std::optional<std::string> game = Platform::GetEnvVar("STRATA_SHOWCASE_GAME");
		REQUIRE_MESSAGE((game && !game->empty()), "STRATA_SHOWCASE_GAME names the exported showcase (CTest StrataTests.PerfGPU.Samples)");
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory(std::string("PerfShowcase") + preset);
		std::vector<std::string> names = { metrics.GPUMedian, metrics.GPUP95 };
		if (metrics.WorkMedian)
			names.push_back(metrics.WorkMedian);
		Tests::Perf::CheckBudgetsConfirmed(names, [&]
		{
			const std::filesystem::path perfLog = directory / "Tour.csv";
			ProcessSpecification process;
			process.Executable = FileSystem::FromUTF8(*game);
			process.Arguments = { "--resolution", "2560x1440", "--seconds", std::to_string(c_ShowcaseSeconds), "--perf-log", FileSystem::ToUTF8(perfLog),
				"--save-directory", FileSystem::ToUTF8(directory / "Saves"), "--quality", preset };
			const Process::RunResult run = Process::Run(process, std::chrono::minutes(10));
			INFO("Game output:\n", run.Output);
			REQUIRE_MESSAGE(run.Started, run.Error);
			REQUIRE_FALSE(run.TimedOut);
			REQUIRE(run.ExitCode == 0);
			REQUIRE(run.Output.find("Showcase: tour started") != std::string::npos);

			std::string error;
			const std::optional<Tests::PerfLogTable> table = Tests::ReadPerfLog(perfLog, error);
			REQUIRE_MESSAGE(table, error);
			REQUIRE_MESSAGE(!table->Rows.empty(), "the perf log has no rows");
			REQUIRE_MESSAGE(Tests::ValidatePerfLog(*table, table->Rows.size(), error), error);
			const size_t loadingColumn = RequireColumn(*table, "LoadingAssets");
			const size_t workColumn = RequireColumn(*table, "WorkMs");
			const size_t intervalColumn = RequireColumn(*table, "IntervalMs");
			const size_t gpuColumn = RequireColumn(*table, "GPUBusyMs");
			const auto start = std::find_if(table->Rows.begin(), table->Rows.end(),
				[&](const std::vector<double>& row) { return row[loadingColumn] == 0.0 && row[gpuColumn] > 0.0; });
			REQUIRE_MESSAGE(start != table->Rows.end(), "no frame of the run was drawn with nothing loading");

			std::vector<double> work;
			std::vector<double> gpu;
			double elapsedMs = 0.0;
			for (auto row = start; row != table->Rows.end() && elapsedMs < c_ShowcaseWindowMs; ++row)
			{
				work.push_back((*row)[workColumn]);
				gpu.push_back((*row)[gpuColumn]);
				elapsedMs += (*row)[intervalColumn];
			}
			REQUIRE_MESSAGE(elapsedMs >= c_ShowcaseWindowMs, "the run ended ", elapsedMs / 1000.0, " s into the tour, before its ",
				c_ShowcaseWindowMs / 1000.0, " s");
			const double gpuMedian = Percentile(gpu, 0.5);
			const double gpuP95 = Percentile(gpu, 0.95);
			const double workMedian = Percentile(work, 0.5);
			MESSAGE("Showcase tour at ", std::string(preset), ", ", gpu.size(), " frames from frame ", start - table->Rows.begin(), ": GPU busy median ", gpuMedian,
				" ms, 95th percentile ", gpuP95, " ms; work median ", workMedian, " ms");
			Tests::Perf::MetricValues values { { metrics.GPUMedian, gpuMedian }, { metrics.GPUP95, gpuP95 } };
			if (metrics.WorkMedian)
				values.emplace(metrics.WorkMedian, workMedian);
			return values;
		});
	}

	// The First Person Kit's exports, made by the first case that asks and shared by the cases of this process.
	const Tests::FirstPersonDemoGames& RequireFirstPersonDemo()
	{
		static std::optional<Tests::FirstPersonDemoGames> s_Games;
		if (!s_Games)
		{
			std::string error;
			s_Games = Tests::ExportFirstPersonDemo(error);
			REQUIRE_MESSAGE(s_Games, error);
		}
		return *s_Games;
	}

	// The kit's exported game through its level's demo at the preset `quality`, in `width` x `height` pixels: in a window of that size
	// (`windowed`) or fullscreen, which the display's size must then be. Started once per attempt; the last
	// c_FirstPersonDemoSeconds of its perf log are the demo (the test's script ends the game with it). `globalIllumination`
	// says whether the game must have spent GPU time on it.
	void MeasureFirstPersonDemo(const std::filesystem::path& game, const char* quality, bool globalIllumination, uint32_t width, uint32_t height, bool windowed,
		const FirstPersonMetrics& metrics)
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("PerfFirstPerson");
		Tests::Perf::CheckBudgetsConfirmed({ metrics.GPUMedian, metrics.GPUP95, metrics.AOMedian, metrics.WorkMedian }, [&]
		{
			const std::filesystem::path perfLog = directory / "Demo.csv";
			ProcessSpecification process;
			process.Executable = game;
			process.Arguments = { "--quality", quality, "--perf-log", FileSystem::ToUTF8(perfLog), "--save-directory", FileSystem::ToUTF8(directory / "Saves") };
			if (windowed)
				process.Arguments.insert(process.Arguments.end(), { "--resolution", fmt::format("{}x{}", width, height) });
			Process::RunResult run;
			for (uint32_t start = 0; start < c_FirstPersonStarts; start++)
			{
				run = Process::Run(process, std::chrono::minutes(2));
				if (run.Output.find(Tests::c_FirstPersonDemoInterrupted) == std::string::npos)
					break;
				MESSAGE("The demo ended early (someone touched the keyboard, the mouse or a gamepad, or it gave up a step): the run does not count");
			}
			INFO("Game output:\n", run.Output);
			REQUIRE_MESSAGE(run.Started, run.Error);
			REQUIRE_FALSE(run.TimedOut);
			REQUIRE(run.ExitCode == 0);
			REQUIRE_MESSAGE(run.Output.find(Tests::c_FirstPersonDemoPlayed) != std::string::npos, "no run of ", c_FirstPersonStarts, " played the demo to its end");
			REQUIRE(run.Output.find("FirstPerson: Door opens") != std::string::npos);
			REQUIRE_MESSAGE(Tests::FindUnexpectedMessages(run.Output).empty(), "the game logged warnings or errors: what it drew may be missing something");
			// The size it drew at the end, whatever swapchains came before it.
			const size_t swapchain = run.Output.rfind("Swapchain: ");
			REQUIRE(swapchain != std::string::npos);
			REQUIRE_MESSAGE(std::string_view(run.Output).substr(swapchain).starts_with(fmt::format("Swapchain: {} x {},", width, height)),
				"the game drew another size than ", width, " x ", height, (windowed ? "" : ": the primary display must have it"));

			std::string error;
			const std::optional<Tests::PerfLogTable> table = Tests::ReadPerfLog(perfLog, error);
			REQUIRE_MESSAGE(table, error);
			REQUIRE_MESSAGE(!table->Rows.empty(), "the perf log has no rows");
			REQUIRE_MESSAGE(Tests::ValidatePerfLog(*table, table->Rows.size(), error), error);
			const size_t workColumn = RequireColumn(*table, "WorkMs");
			const size_t intervalColumn = RequireColumn(*table, "IntervalMs");
			const size_t gpuColumn = RequireColumn(*table, "GPUBusyMs");
			const size_t fieldColumn = RequireColumn(*table, "GPU.RadianceCascades");
			const size_t shadowsColumn = RequireColumn(*table, "GPU.Shadows");
			const size_t occlusionColumn = RequireColumn(*table, "GPU.AO");
			const size_t loadingColumn = RequireColumn(*table, "LoadingAssets");
			std::vector<double> work;
			std::vector<double> intervals;
			std::vector<double> gpu;
			std::vector<double> gpuIntervals;
			std::vector<double> field;
			std::vector<double> shadows;
			std::vector<double> occlusion;
			double elapsedMs = 0.0;
			double keptShadowsMs = 0.0;
			size_t loadingFrames = 0;
			for (auto row = table->Rows.rbegin(); row != table->Rows.rend() && elapsedMs < Tests::c_FirstPersonDemoSeconds * 1000.0; ++row)
			{
				const double interval = (*row)[intervalColumn];
				work.push_back((*row)[workColumn]);
				intervals.push_back(interval);
				if (std::isfinite((*row)[gpuColumn])) // The last frames end before their GPU times arrive
				{
					gpu.push_back((*row)[gpuColumn]);
					gpuIntervals.push_back(interval);
					field.push_back((*row)[fieldColumn]);
					shadows.push_back((*row)[shadowsColumn]);
					occlusion.push_back((*row)[occlusionColumn]);
					if (shadows.back() < metrics.KeptShadowsMs)
						keptShadowsMs += interval;
				}
				if ((*row)[loadingColumn] != 0.0)
					loadingFrames++;
				elapsedMs += interval;
			}
			// What loads is not drawn, or drawn with a fallback: a cheaper picture than the one measured.
			REQUIRE_MESSAGE(loadingFrames == 0, loadingFrames, " of the demo's ", work.size(), " frames were drawn while assets loaded");
			REQUIRE_MESSAGE(gpu.size() * 10 >= work.size() * 9, "only ", gpu.size(), " of the demo's ", work.size(), " frames have GPU times (was the game minimized?)");
			REQUIRE((Percentile(field, 0.5) > 0.0) == globalIllumination);
			// A walk moves the picture every frame, so for most of it the sun's shadows are drawn. Without the interpolation
			// between fixed steps (--seconds, a project's Scene.Timing) most frames above 60 per second repeat the last one, and
			// the measurement would pass with their cost: at 2560 x 1440 the cascades are then kept for 78% of the time, not for 8
			// to 16%. At 3840 x 2160 with global illumination the frame rate is too near 60 to tell. This says nothing about what
			// shadows may cost: a renderer that keeps more of them, or draws them under KeptShadowsMs, changes the check.
			REQUIRE_MESSAGE(Tests::Perf::TimeWeightedPercentile(shadows, gpuIntervals, 0.5) >= metrics.KeptShadowsMs,
				"the sun's shadows were kept for most of the walk: does the game interpolate between fixed steps?");
			const double gpuMedian = Tests::Perf::TimeWeightedPercentile(gpu, gpuIntervals, 0.5);
			const double gpuP95 = Tests::Perf::TimeWeightedPercentile(gpu, gpuIntervals, 0.95);
			const double occlusionMedian = Tests::Perf::TimeWeightedPercentile(occlusion, gpuIntervals, 0.5);
			REQUIRE(occlusionMedian > 0.0);
			const double workMedian = Tests::Perf::TimeWeightedPercentile(work, intervals, 0.5);
			MESSAGE("First Person Kit's demo at ", quality, ", ", width, " x ", height, ", ", work.size(), " frames in ", elapsedMs / 1000.0, " s: GPU busy median ",
				gpuMedian, " ms, 95th percentile ", gpuP95, " ms; ambient occlusion median ", occlusionMedian, " ms; work median ",
				workMedian, " ms; the sun's shadows kept for ",
				100.0 * keptShadowsMs / elapsedMs, "% of the time");
			return Tests::Perf::MetricValues { { metrics.GPUMedian, gpuMedian }, { metrics.GPUP95, gpuP95 }, { metrics.AOMedian, occlusionMedian },
				{ metrics.WorkMedian, workMedian } };
		});
	}

}

// The sample projects' own measurements: the exported games the sample CTests leave (StrataEditor.OpenWorld exports the
// Open World) and the First Person Kit's demo, which these tests export themselves, started here once per attempt, so that
// a result over its budget is measured again before it fails.
TEST_SUITE("PerfGPU.Samples")
{
	TEST_CASE("The Open World's tour: the frames' work and the GPU's time")
	{
		// The game's frames at 1920 x 1080 while the tour flies over the streamed island: the work of each frame (the main
		// thread's, without the waits for the display), its 95th percentile (frames that a cell's arrival lands in) and the
		// GPU's busy time. The frame interval is reported, never checked: with vsync it is the display's refresh interval.
		const std::optional<std::string> game = Platform::GetEnvVar("STRATA_OPEN_WORLD_GAME");
		REQUIRE_MESSAGE((game && !game->empty()), "STRATA_OPEN_WORLD_GAME names the exported Open World (CTest StrataTests.PerfGPU.Samples)");
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("PerfOpenWorldTour");
		Tests::Perf::CheckBudgetsConfirmed({ c_TourWorkMedian, c_TourWorkP95, c_TourGPUMedian }, [&]
		{
			const std::filesystem::path perfLog = directory / "Tour.csv";
			ProcessSpecification process;
			process.Executable = FileSystem::FromUTF8(*game);
			// At Medium, 0.6.0's costs (Docs/DeveloperGuide.md, "Perf tests"), whatever the sample's project chooses.
			process.Arguments = { "--resolution", "1920x1080", "--seconds", std::to_string(c_TourSeconds), "--perf-log", FileSystem::ToUTF8(perfLog),
				"--save-directory", FileSystem::ToUTF8(directory / "Saves"), "--quality", "medium" };
			const Process::RunResult run = Process::Run(process, std::chrono::minutes(10));
			INFO("Game output:\n", run.Output);
			REQUIRE_MESSAGE(run.Started, run.Error);
			REQUIRE_FALSE(run.TimedOut);
			REQUIRE(run.ExitCode == 0);
			REQUIRE(run.Output.find("OpenWorld: tour started") != std::string::npos);

			std::string error;
			const std::optional<Tests::PerfLogTable> table = Tests::ReadPerfLog(perfLog, error);
			REQUIRE_MESSAGE(table, error);
			REQUIRE_MESSAGE(!table->Rows.empty(), "the perf log has no rows");
			REQUIRE_MESSAGE(Tests::ValidatePerfLog(*table, table->Rows.size(), error), error);
			const size_t cellsColumn = RequireColumn(*table, "WorldCellsLoaded");
			const size_t workColumn = RequireColumn(*table, "WorkMs");
			const size_t intervalColumn = RequireColumn(*table, "IntervalMs");
			const size_t gpuColumn = RequireColumn(*table, "GPUBusyMs");
			const auto start = std::find_if(table->Rows.begin(), table->Rows.end(), [&](const std::vector<double>& row) { return row[cellsColumn] > 0.0; });
			REQUIRE_MESSAGE(start != table->Rows.end(), "no frame of the run had a cell of the island loaded");

			std::vector<double> work;
			std::vector<double> intervals;
			std::vector<double> gpu;
			double elapsedMs = 0.0;
			for (auto row = start; row != table->Rows.end() && elapsedMs < c_TourWindowMs; ++row)
			{
				work.push_back((*row)[workColumn]);
				intervals.push_back((*row)[intervalColumn]);
				gpu.push_back((*row)[gpuColumn]);
				elapsedMs += (*row)[intervalColumn];
			}
			REQUIRE_MESSAGE(elapsedMs >= c_TourWindowMs, "the run ended ", elapsedMs / 1000.0, " s into the tour, before its ", c_TourWindowMs / 1000.0,
				" s (the first cell arrived too late for c_TourSeconds of game time)");
			const double workMedian = Percentile(work, 0.5);
			const double workP95 = Percentile(work, 0.95);
			const double gpuMedian = Percentile(gpu, 0.5);
			MESSAGE("Open World tour, ", work.size(), " frames from frame ", start - table->Rows.begin(), ": work median ", workMedian, " ms, 95th percentile ",
				workP95, " ms; GPU busy median ", gpuMedian, " ms; frame interval median ", Percentile(intervals, 0.5), " ms (the display's)");
			return Tests::Perf::MetricValues { { c_TourWorkMedian, workMedian }, { c_TourWorkP95, workP95 }, { c_TourGPUMedian, gpuMedian } };
		});
	}

	TEST_CASE("The Open World's second start: the longest frame's work")
	{
		// The first seconds of a game its player started before: the first start leaves what the graphics driver compiled beside
		// the saves, so that what is measured does not depend on what the driver has of its own. The longest frame of the main
		// thread's work after the first one: a pipeline a frame waits for shows here, as does a level that is swapped in late.
		const std::optional<std::string> game = Platform::GetEnvVar("STRATA_OPEN_WORLD_GAME");
		REQUIRE_MESSAGE((game && !game->empty()), "STRATA_OPEN_WORLD_GAME names the exported Open World (CTest StrataTests.PerfGPU.Samples)");
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("PerfOpenWorldStart");
		const auto start = [&](const std::filesystem::path& perfLog)
		{
			ProcessSpecification process;
			process.Executable = FileSystem::FromUTF8(*game);
			process.Arguments = { "--resolution", "1920x1080", "--seconds", "4", "--perf-log", FileSystem::ToUTF8(perfLog), "--save-directory",
				FileSystem::ToUTF8(directory / "Saves"), "--quality", "high" };
			const Process::RunResult run = Process::Run(process, std::chrono::minutes(5));
			INFO("Game output:\n", run.Output);
			REQUIRE_MESSAGE(run.Started, run.Error);
			REQUIRE_FALSE(run.TimedOut);
			REQUIRE(run.ExitCode == 0);
		};
		start(directory / "First.csv");
		REQUIRE(std::filesystem::exists(directory / "Saves" / "Pipelines.cache"));
		Tests::Perf::CheckBudgetsConfirmed({ c_StartLongestWork }, [&]
		{
			const std::filesystem::path perfLog = directory / "Start.csv";
			start(perfLog);
			std::string error;
			const std::optional<Tests::PerfLogTable> table = Tests::ReadPerfLog(perfLog, error);
			REQUIRE_MESSAGE(table, error);
			REQUIRE_MESSAGE(table->Rows.size() > 1, "the perf log has no second row");
			const size_t workColumn = RequireColumn(*table, "WorkMs");
			const auto longest = std::max_element(table->Rows.begin() + 1, table->Rows.end(),
				[&](const std::vector<double>& a, const std::vector<double>& b) { return a[workColumn] < b[workColumn]; });
			MESSAGE("The Open World's second start: the longest work is frame ", longest - table->Rows.begin(), "'s, ", (*longest)[workColumn], " ms");
			return Tests::Perf::MetricValues { { c_StartLongestWork, (*longest)[workColumn] } };
		});
	}

	TEST_CASE("The showcase's tour at High: the GPU's time and the frames' work")
	{
		// High Desert Outpost's six shots at the default preset: the reference scene for High's budget (wave 8's target
		// 8.3 ms at 3840 x 2160, recorded here at 2560 x 1440 until a display can show 4K windowed).
		MeasureShowcaseTour("high", c_ShowcaseHigh);
	}

	TEST_CASE("The showcase's tour at Ultra: the GPU's time")
	{
		MeasureShowcaseTour("ultra", c_ShowcaseUltra);
	}

	TEST_CASE("The First Person Kit's demo at High with global illumination at 3840x2160: the GPU's time and the frames' work")
	{
		// The dearest frame of a game played with the default preset: most of it is the global illumination's field, the sun's
		// shadows, the ambient occlusion and the opaque pass with the field's gather. Fullscreen: a window of 3840 x 2160
		// does not fit a display of that size. Measured on the reference machine, 2026-12-24, when the ambient occlusion got its
		// depth levels, the medians of six runs: 10.99 ms (10.23 to 11.26; before them 11.16, 10.73 to 11.47), the 95th
		// percentile 12.58 ms (10.99 to 13.04), the ambient occlusion 0.93 ms (0.83 to 0.94 in the last three; 1.23 to 1.32 with
		// the full depth), the main thread's work 1.08 to 1.18 ms (its budget is of 1.07 ms, measured before). The runs differ
		// because the field settles at one of two speeds in each process, 5.2 or 6.4 ms (the driver's choice, it seems): judge a
		// change by several runs of both builds, interleaved. The budgets of the GPU's times lie 10% above the measurement
		// instead of the usual half, which shows a rise of about 1.1 ms; half as much again would hide the ambient occlusion's
		// whole cost, or the sun's shadows drawn several times. The ambient occlusion's own entry fails when its levels are lost.
		MeasureFirstPersonDemo(RequireFirstPersonDemo().GameGlobalIllumination, "high", true, 3840, 2160, false, c_FirstPersonHighGI4K);
	}

	TEST_CASE("The First Person Kit's demo at High at 2560x1440: the GPU's time and the frames' work")
	{
		// The kit as it ships, at the first height whose sun shadows are 8192 texels wide at High. Measured like the case
		// above: 2.11 ms (2.09 to 2.12; before the ambient occlusion's depth levels 2.25), the ambient occlusion 0.53 ms (0.70
		// with the full depth), the 95th percentile 2.55 ms (2.50 to 2.58) and the main thread's work 0.43 to 0.59 ms (their
		// budgets are of 2.50 and 0.43 ms, measured before).
		MeasureFirstPersonDemo(RequireFirstPersonDemo().Game, "high", false, 2560, 1440, true, c_FirstPersonHigh1440);
	}

	TEST_CASE("The First Person Kit's demo at Medium at 3840x2160: the GPU's time and the frames' work")
	{
		// The preset of cards that High is too much for, which must stay as cheap as it was: its ambient occlusion with the depth's
		// levels, and the opaque pass without what no material of the kit asks for. Two runs of 2026-12-29: 2.31 ms, the 95th
		// percentile 2.61 and 2.88, the ambient occlusion 0.63 and 0.65 (its budget lies below the 0.79 to 0.84 of the full depth), the
		// main thread's work 0.42.
		MeasureFirstPersonDemo(RequireFirstPersonDemo().Game, "medium", false, 3840, 2160, false, c_FirstPersonMedium4K);
	}
}
