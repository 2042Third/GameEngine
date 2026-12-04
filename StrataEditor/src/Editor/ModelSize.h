#pragma once

#include <glm/glm.hpp>

#include <optional>
#include <string>

namespace Strata
{

	// Whether an imported model's size looks like a mistake of units: a file authored in centimetres comes in a hundred times
	// too large (a 1.5 m character as 150 m), one scaled down on export a hundred times too small. asset.import and
	// asset.info report it as a warning, and the model's Asset tab offers the import Scale that fixes it.
	namespace ModelSize
	{

		// Metres: the longest side of a model's bounds beyond which, or under which, its size warns.
		constexpr float c_LargestExpected = 50.0f;
		constexpr float c_SmallestExpected = 0.01f;

		struct Warning
		{
			std::string Message;     // For people and agents: the size, the likely cause and the fix
			float ScaleFactor = 1.0f; // What the import Scale is to be multiplied by: 0.01 or 100
			float SuggestedScale = 1.0f; // The import Scale that fixes it (the current one times ScaleFactor)
		};

		// The warning for a model whose bounds are `size` (metres) when imported with the import Scale `importScale`;
		// nothing when its size looks right (or it draws nothing).
		std::optional<Warning> Check(const glm::vec3& size, float importScale);
		// A length as people read it: "154 m", "1.54 m", "35 cm", "4 mm".
		std::string FormatLength(float metres);
		// A size as people read it: "42 cm x 1.54 m x 79 cm" (width, height, depth; each side in the unit it reads best in).
		std::string FormatSize(const glm::vec3& size);

	}

}
