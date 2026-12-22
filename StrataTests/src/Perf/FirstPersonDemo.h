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

	// Seconds the level runs before the demo starts (its assets, the global illumination's field), and seconds of the demo a
	// run plays: the walk to the lever, the lever, the door and most of the walk into the room (it is there after 6.5).
	inline constexpr double c_FirstPersonDemoSettleSeconds = 3.0;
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
	// fullscreen unless --resolution asks for a window. Takes a minute or two; nullopt with the reason when a step failed.
	std::optional<FirstPersonDemoGames> ExportFirstPersonDemo(std::string& error);

}
