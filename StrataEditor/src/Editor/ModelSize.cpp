#include "Editor/ModelSize.h"

#include <Strata/Asset/GltfImporter.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace Strata::ModelSize
{

	namespace
	{

		// Up to three significant digits without trailing zeros ("154", "1.54", "0.5").
		std::string FormatSignificant(float value)
		{
			std::string text = fmt::format("{:.3g}", value);
			// %g writes large values with an exponent: lengths beyond 1,000 units are written whole.
			if (text.find('e') != std::string::npos)
				text = fmt::format("{:.0f}", value);
			return text;
		}

	}

	std::optional<Warning> Check(const glm::vec3& size, float importScale)
	{
		const float longest = std::max({ size.x, size.y, size.z });
		if (!std::isfinite(longest) || longest <= 0.0f)
			return std::nullopt;
		Warning warning;
		const bool large = longest > c_LargestExpected;
		if (!large && longest >= c_SmallestExpected)
			return std::nullopt;
		warning.ScaleFactor = large ? 0.01f : 100.0f;
		const float suggested = importScale * warning.ScaleFactor;
		// The importer takes Scale within its range (GltfImporter): beyond it there is nothing to suggest, only the size to name.
		// Products of the range's ends (0.01 times 0.01) may land a rounding step outside it: those are its ends.
		constexpr float c_Rounding = 1.0e-3f;
		const float minimum = GltfImporter::c_MinImportScale;
		const float maximum = GltfImporter::c_MaxImportScale;
		if (suggested >= minimum * (1.0f - c_Rounding) && suggested <= maximum * (1.0f + c_Rounding))
			warning.SuggestedScale = std::clamp(suggested, minimum, maximum);
		const std::string length = FormatLength(longest);
		const std::string cause = large ? "most likely authored in centimetres" : "most likely scaled down on export";
		warning.Summary = fmt::format("{} long: {}?", length, large ? "authored in centimetres" : "scaled down on export");
		if (warning.SuggestedScale)
		{
			warning.Message = fmt::format("The model is {}{} long ({}): it was {}. An import Scale of {} makes it {} (asset.setImportSettings {{\"Scale\": {}}})",
				large ? "" : "only ", length, FormatSize(size), cause, FormatSignificant(*warning.SuggestedScale), FormatLength(longest * warning.ScaleFactor),
				FormatSignificant(*warning.SuggestedScale));
		}
		else
		{
			warning.Message = fmt::format("The model is {}{} long ({}) with an import Scale of {} already at the importer's limit: it was {}; fix its size in "
				"the file", large ? "" : "only ", length, FormatSize(size), FormatSignificant(importScale), cause);
		}
		return warning;
	}

	std::string FormatLength(float metres)
	{
		if (metres < 0.01f)
			return FormatSignificant(metres * 1000.0f) + " mm";
		if (metres < 1.0f)
			return FormatSignificant(metres * 100.0f) + " cm";
		return FormatSignificant(metres) + " m";
	}

	std::string FormatSize(const glm::vec3& size)
	{
		return fmt::format("{} x {} x {}", FormatLength(size.x), FormatLength(size.y), FormatLength(size.z));
	}

	std::string FormatSizeLabeled(const glm::vec3& size)
	{
		return fmt::format("W {}, H {}, D {}", FormatLength(size.x), FormatLength(size.y), FormatLength(size.z));
	}

	std::string FormatScale(float scale)
	{
		return FormatSignificant(scale);
	}

}
