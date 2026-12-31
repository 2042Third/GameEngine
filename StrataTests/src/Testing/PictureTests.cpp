#include "Reference/Pictures.h"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>

#include <cstdint>
#include <cstring>
#include <vector>

using namespace Strata;

namespace
{

	std::vector<uint8_t> Encode(const std::vector<glm::vec4>& colors)
	{
		std::vector<uint8_t> texels(colors.size() * 4 * sizeof(uint16_t));
		for (size_t index = 0; index < colors.size() * 4; index++)
		{
			const uint16_t half = glm::packHalf1x16(colors[index / 4][static_cast<glm::length_t>(index % 4)]);
			std::memcpy(texels.data() + index * sizeof(half), &half, sizeof(half));
		}
		return texels;
	}

}

TEST_SUITE("Testing.Pictures")
{
	TEST_CASE("Half-float texels are decoded in order, negative and large values too")
	{
		const std::vector<glm::vec4> colors { glm::vec4(0.0f, 1.0f, -2.5f, 0.5f), glm::vec4(65504.0f, 0.25f, 1024.0f, -0.0f), glm::vec4(3.0f, 4.0f, 5.0f, 6.0f) };
		const std::vector<uint8_t> texels = Encode(colors);
		CHECK(Tests::DecodeHalfTexels(texels.data(), colors.size()) == colors);
		CHECK(Tests::DecodeHalfTexels(texels.data(), 1) == std::vector<glm::vec4> { colors[0] });
		CHECK(Tests::DecodeHalfTexels(texels.data(), 0).empty());
	}

	TEST_CASE("Blocks of a picture hold the mean of the codes a display shows")
	{
		// 5 x 3 texels in blocks of 2: two blocks, and a column and a row that belong to none (and would show).
		constexpr glm::uvec2 c_Size(5, 3);
		std::vector<glm::vec4> colors(static_cast<size_t>(c_Size.x) * c_Size.y, glm::vec4(1000.0f));
		const auto at = [&](uint32_t x, uint32_t y) -> glm::vec4& { return colors[static_cast<size_t>(y) * c_Size.x + x]; };
		for (uint32_t y = 0; y < 2; y++)
		{
			at(0, y) = at(1, y) = glm::vec4(0.0f);
			at(2, y) = glm::vec4(-1.0f, 0.0f, 0.0f, 1.0f); // Below black: black
			at(3, y) = glm::vec4(1000.0f);                 // Beyond the display's white: white
		}
		const std::vector<uint8_t> texels = Encode(colors);
		const glm::vec3 weights(0.2126f, 0.7152f, 0.0722f);
		const std::vector<float> blocks = Tests::MeasureDisplayedBlocks(texels.data(), c_Size, 2, weights, 1.0f);
		REQUIRE(blocks.size() == 2);
		CHECK(blocks[0] == 0.0f);
		CHECK(blocks[1] == doctest::Approx(127.5f));
		// The exposure comes before the curve: 0.5 at a fifth is 0.1, which the curve puts at 0.1258 and the display at code 99.4.
		const std::vector<uint8_t> grey = Encode(std::vector<glm::vec4>(4, glm::vec4(0.5f)));
		const std::vector<float> dimmed = Tests::MeasureDisplayedBlocks(grey.data(), glm::uvec2(2), 2, weights, 0.2f);
		REQUIRE(dimmed.size() == 1);
		CHECK(dimmed[0] == doctest::Approx(99.4f).epsilon(0.01));
		CHECK(Tests::MeasureDisplayedBlocks(grey.data(), glm::uvec2(2), 0, weights, 1.0f).empty());
	}
}
