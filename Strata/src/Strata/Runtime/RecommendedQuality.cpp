#include "stpch.h"
#include "Strata/Runtime/RecommendedQuality.h"

#include <spdlog/fmt/fmt.h>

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
		return fmt::format("{}, global illumination at most {} (for {} with {:.1f} GiB and a display of {} rows)",
			RendererQuality::PresetToString(quality.Preset), RendererQuality::GlobalIlluminationLevelToString(quality.GlobalIllumination),
			DescribeDevice(hardware.Type), static_cast<double>(hardware.VideoMemory) / static_cast<double>(1ull << 30), hardware.DisplayRows);
	}

}
