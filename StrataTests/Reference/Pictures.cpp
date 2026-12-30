#include "Reference/Pictures.h"

#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Strata::Tests
{

	namespace
	{

		glm::vec4 DecodeTexel(const uint8_t* texels, size_t index)
		{
			uint16_t texel[4];
			std::memcpy(texel, texels + index * sizeof(texel), sizeof(texel));
			return glm::vec4(glm::unpackHalf1x16(texel[0]), glm::unpackHalf1x16(texel[1]), glm::unpackHalf1x16(texel[2]), glm::unpackHalf1x16(texel[3]));
		}

	}

	std::vector<glm::vec4> DecodeHalfTexels(const uint8_t* texels, size_t count)
	{
		std::vector<glm::vec4> colors(count);
		glm::vec4* color = colors.data();
		for (size_t index = 0; index < count; index++)
			color[index] = DecodeTexel(texels, index);
		return colors;
	}

	std::vector<float> MeasureDisplayedBlocks(const uint8_t* texels, const glm::uvec2& size, uint32_t block, const glm::vec3& luminanceWeights, float exposure)
	{
		if (block == 0)
			return {};
		const glm::uvec2 count = size / block;
		std::vector<float> blocks(static_cast<size_t>(count.x) * count.y, 0.0f);
		float* sums = blocks.data();
		for (uint32_t y = 0; y < count.y * block; y++)
		{
			for (uint32_t x = 0; x < count.x * block; x++)
			{
				const glm::vec3 color(DecodeTexel(texels, static_cast<size_t>(y) * size.x + x));
				const float light = std::max(glm::dot(color, luminanceWeights), 0.0f) * exposure;
				const float curve = std::clamp(light * (2.51f * light + 0.03f) / (light * (2.43f * light + 0.59f) + 0.14f), 0.0f, 1.0f);
				sums[static_cast<size_t>(y / block) * count.x + x / block] += 255.0f * std::pow(curve, 1.0f / 2.2f) / static_cast<float>(block * block);
			}
		}
		return blocks;
	}

}
