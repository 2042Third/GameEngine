#include <doctest/doctest.h>

#include "Strata/Runtime/RecommendedQuality.h"

#include <cstdint>
#include <string>

using namespace Strata;

namespace
{

	constexpr uint64_t c_GiB = 1ull << 30;

	RecommendedQuality Choose(uint64_t memory, uint32_t rows, GraphicsDeviceType type = GraphicsDeviceType::Discrete)
	{
		return RecommendedQuality::Choose(PlayerHardware { type, memory, rows });
	}

}

TEST_SUITE("Runtime.RecommendedQuality")
{
	TEST_CASE("Graphics cards start with the preset their memory and the display suit, never on a line between two")
	{
		struct Device
		{
			const char* Name;
			uint64_t Memory;
			RendererQualityPreset At1080;
			RendererQualityPreset At1440;
			RendererQualityPreset At2160;
			GlobalIlluminationLevel Illumination;
		};
		using enum RendererQualityPreset;
		using Level = GlobalIlluminationLevel;
		// The heaps marked "reported" are what drivers list for such a card, at most 1.8% less than it is sold with; the
		// others are that size, whole and without 256 MiB a driver may keep.
		constexpr uint64_t c_Kept = 256ull << 20;
		const Device devices[] = {
			{ "2 GB", 2 * c_GiB, Low, Low, Low, Level::Off },
			{ "4 GB", 4 * c_GiB, Low, Low, Low, Level::Off },
			{ "6 GB, reported by an RTX 3060 Laptop", 6442450944ull, High, High, Medium, Level::Off },
			{ "6 GB, less what is kept", 6 * c_GiB - c_Kept, High, High, Medium, Level::Off },
			{ "8 GB, reported by an RTX 2070", 8534777856ull, High, High, Medium, Level::Off },
			{ "10 GB", 10 * c_GiB, High, High, High, Level::Off },
			{ "10 GB, less what is kept", 10 * c_GiB - c_Kept, High, High, High, Level::Off },
			{ "12 GB", 12 * c_GiB - c_Kept, High, High, High, Level::Off },
			{ "16 GB", 16 * c_GiB - c_Kept, High, High, High, Level::High },
			{ "32 GB, reported by an RTX 5090", 33750515712ull, High, High, High, Level::High } };
		for (const Device& device : devices)
		{
			CAPTURE(device.Name);
			CHECK(Choose(device.Memory, 1080).Preset == device.At1080);
			CHECK(Choose(device.Memory, 1440).Preset == device.At1440);
			CHECK(Choose(device.Memory, 1600).Preset == device.At2160);
			CHECK(Choose(device.Memory, 2160).Preset == device.At2160);
			for (const uint32_t rows : { 0u, 720u, 1080u, 2160u, 4320u })
				CHECK(Choose(device.Memory, rows).GlobalIllumination == device.Illumination);
		}
	}

	TEST_CASE("Integrated GPUs and processors that draw start with Low, however much of the computer's memory they report")
	{
		for (const GraphicsDeviceType type : { GraphicsDeviceType::Integrated, GraphicsDeviceType::Software })
		{
			for (const uint64_t memory : { 0ull, 1ull, 8ull, 16ull, 64ull })
				CHECK(Choose(memory * c_GiB, 800, type) == RecommendedQuality { RendererQualityPreset::Low, GlobalIlluminationLevel::Off });
		}
		// Virtual and unknown devices go by their memory; one that reports none starts with Low.
		CHECK(Choose(16 * c_GiB, 1080, GraphicsDeviceType::Virtual).Preset == RendererQualityPreset::High);
		CHECK(Choose(4 * c_GiB, 1080, GraphicsDeviceType::Unknown).Preset == RendererQualityPreset::Low);
		CHECK(RecommendedQuality::Choose({}).Preset == RendererQualityPreset::Low);
	}

	TEST_CASE("No machine is given Ultra, illumination above High, or two answers")
	{
		for (uint32_t type = 0; type <= static_cast<uint32_t>(GraphicsDeviceType::Software); type++)
		{
			for (uint64_t memory = 0; memory <= 128 * c_GiB; memory += c_GiB / 4)
			{
				for (const uint32_t rows : { 0u, 1080u, 1440u, 1441u, 4320u })
				{
					const PlayerHardware hardware { static_cast<GraphicsDeviceType>(type), memory, rows };
					const RecommendedQuality quality = RecommendedQuality::Choose(hardware);
					const bool allowed = quality.Preset <= RendererQualityPreset::High && quality.GlobalIllumination <= GlobalIlluminationLevel::High;
					if (!allowed || quality != RecommendedQuality::Choose(hardware))
						FAIL_CHECK(DescribeRecommendation(quality, hardware));
				}
			}
		}
	}

	TEST_CASE("The log's line names the choice and what it was made by")
	{
		const PlayerHardware hardware { GraphicsDeviceType::Discrete, 6442450944ull, 1440 };
		CHECK(DescribeRecommendation(RecommendedQuality::Choose(hardware), hardware)
			== "High, global illumination at most Off (for a graphics card with 6.0 GiB and a display of 1440 rows)");
	}
}
