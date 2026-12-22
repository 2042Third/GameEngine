#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

// The First Person Kit (Samples/FirstPerson) exported as a game that plays its level's demo by itself and ends: what
// PerfGPU.Samples measures of it. A script of the tests (StrataTests/Perf/FirstPersonDemo/PerfDemo.cpp) starts the demo and
// ends the game.
namespace Strata::Tests
{

	// Seconds the level runs before the demo starts, and seconds of the demo a run plays: the walk to the lever, the lever,
	// the door and most of the walk into the room (it is there after 6.5). The assets and the global illumination's field are
	// ready within 3 s, but on the reference machine each of the GPU's dearest stages runs up to twice as long, for a few
	// tenths of a second, once in the first 10 s of every process, and at a slightly different speed from then on (the
	// driver's doing, it seems: the frame's work does not change). Settled for 3 s only, the demo held these bursts, and the
	// 95th percentile was theirs.
	inline constexpr double c_FirstPersonDemoSettleSeconds = 15.0;
	inline constexpr double c_FirstPersonDemoSeconds = 6.0;

	// What a run prints when the demo played its seconds, and when something ended it before: any key, mouse movement or
	// gamepad input does.
	inline constexpr std::string_view c_FirstPersonDemoPlayed = "PerfDemo: the demo played";
	inline constexpr std::string_view c_FirstPersonDemoInterrupted = "PerfDemo: the demo was interrupted";

	struct FirstPersonDemoGames
	{
		std::filesystem::path Game;                   // The kit as it ships, its level's global illumination off
		std::filesystem::path GameGlobalIllumination; // The same with it on
	};

	// Copies the kit into a temporary directory, builds its scripts with the test's one (the real toolchain) in the
	// StrataEditor next to the test executable (or the one STRATA_TEST_EDITOR_PATH names) and exports both games, which start
	// fullscreen unless --resolution asks for a window. Takes a minute or two; nullopt with the reason when a step failed or
	// the editor warned of anything but the copy's scripts not being built yet.
	std::optional<FirstPersonDemoGames> ExportFirstPersonDemo(std::string& error);

}
