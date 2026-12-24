#include "stpch.h"
#include "Strata/Runtime/RecommendedQuality.h"

#include "Strata/Core/Window.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>

namespace Strata
{

	namespace
	{

		const char* DescribeDevice(GraphicsDeviceType type)
		{
			switch (type)
			{
				case GraphicsDeviceType::Integrated: return "an integrated GPU";
				case GraphicsDeviceType::Discrete: return "a graphics card";
				case GraphicsDeviceType::Virtual: return "a virtual GPU";
				case GraphicsDeviceType::Software: return "a processor without a GPU";
				case GraphicsDeviceType::Unknown: break;
			}
			return "an unknown GPU";
		}

	}

	std::optional<PlayerHardware> FindPlayerHardware(const GraphicsDeviceInfo& device, const Window& window, bool endsByItself, bool hasQuality)
	{
		if (endsByItself || hasQuality)
			return std::nullopt;
		// The largest heap, not their sum, and the display's rows, whatever size the window has now.
		return PlayerHardware { device.Type, device.LargestVideoMemoryHeap, std::max(window.GetDisplayResolution().y, window.GetFramebufferSize().y) };
	}

	RecommendedQuality RecommendedQuality::Choose(const PlayerHardware& hardware)
	{
		// Integrated GPUs report the computer's memory, which says nothing about their speed.
		const bool slow = hardware.Type == GraphicsDeviceType::Integrated || hardware.Type == GraphicsDeviceType::Software;
		if (slow || hardware.VideoMemory < c_MediumMemory)
			return {};
		RecommendedQuality quality;
		quality.Preset = hardware.VideoMemory >= c_HighMemory || hardware.DisplayRows <= c_HighRows ? RendererQualityPreset::High : RendererQualityPreset::Medium;
		if (hardware.VideoMemory >= c_IlluminationMemory)
			quality.GlobalIllumination = GlobalIlluminationLevel::High;
		return quality;
	}

	std::string DescribeRecommendation(const RecommendedQuality& quality, const PlayerHardware& hardware)
	{
		const char* illumination = quality.GlobalIllumination == GlobalIlluminationLevel::Off ? "without global illumination"
			: "with global illumination in scenes that use it";
		return fmt::format("{}, {} (for {} with {:.1f} GiB and a display of {} rows)", RendererQuality::PresetToString(quality.Preset), illumination,
			DescribeDevice(hardware.Type), static_cast<double>(hardware.VideoMemory) / static_cast<double>(1ull << 30), hardware.DisplayRows);
	}

}
