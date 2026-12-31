#pragma once

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

// What tests do to every texel of the pictures they read back.
namespace Strata::Tests
{

	// The colors of `count` RGBA16_FLOAT texels.
	std::vector<glm::vec4> DecodeHalfTexels(const uint8_t* texels, size_t count);

	// The luminance of blocks of `block` x `block` texels of an RGBA16_FLOAT picture as a display shows it, row by row: codes of
	// 255 after `exposure`, a filmic curve and the display's gamma. Texels beyond the last whole block count nowhere.
	std::vector<float> MeasureDisplayedBlocks(const uint8_t* texels, const glm::uvec2& size, uint32_t block, const glm::vec3& luminanceWeights, float exposure);

}
