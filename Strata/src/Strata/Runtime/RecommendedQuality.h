#pragma once

#include "Strata/Renderer/GraphicsDevice.h"
#include "Strata/Renderer/RendererQuality.h"

#include <cstdint>
#include <optional>
#include <string>

namespace Strata
{

	class Window;

	// What a game's first quality is chosen by.
	struct PlayerHardware
	{
		GraphicsDeviceType Type = GraphicsDeviceType::Unknown;
		uint64_t VideoMemory = 0; // GraphicsDeviceInfo::LargestVideoMemoryHeap
		uint32_t DisplayRows = 0; // The most rows the game may draw: the display's, whatever its window has now
	};

	// The machine of a game that draws in this window, for a program that lets the machine choose (StrataRuntime). None for a run
	// that ends by itself (--frames, --seconds: checks and pictures) and one with a quality of its own (--quality): they draw
	// the same on every machine.
	std::optional<PlayerHardware> FindPlayerHardware(const GraphicsDeviceInfo& device, const Window& window, bool endsByItself, bool hasQuality);

	// The Graphics Quality an exported game starts with on a player's machine while neither the project nor the player chose one
	// (GameGraphicsService::SetPlayerHardware). A rule over the kind of device, its memory and the display, without a list of
	// names (it would age) and without a measurement, so the same machine always gets the same one. Its limits are estimates:
	// Docs/Manual/Graphics.md shows the table to people.
	struct RecommendedQuality
	{
		RendererQualityPreset Preset = RendererQualityPreset::Low; // Low, Medium or High, never Ultra
		// The most of the preset's global illumination. Everything else is the preset's.
		GlobalIlluminationLevel GlobalIllumination = GlobalIlluminationLevel::Off;

		bool operator==(const RecommendedQuality& other) const = default;

		// Cards sold with 6, 10 and 16 GB report a little less or exactly that: the limits lie below, so none falls on a line.
		static constexpr uint64_t c_MediumMemory = 11ull << 29;     // 5.5 GiB: below it Low
		static constexpr uint64_t c_HighMemory = 19ull << 29;       // 9.5 GiB: from it High at any size
		static constexpr uint64_t c_IlluminationMemory = 15ull << 30; // 15 GiB: from it global illumination at High
		static constexpr uint32_t c_HighRows = 1440;                // Between the first two: High up to these rows, Medium above

		static RecommendedQuality Choose(const PlayerHardware& hardware);
	};

	// The choice and what it was made by, as a line of the log.
	std::string DescribeRecommendation(const RecommendedQuality& quality, const PlayerHardware& hardware);

}
