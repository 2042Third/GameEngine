#include <doctest/doctest.h>

#include "Strata/Core/FileSystem.h"
#include "Strata/Renderer/SceneRenderData.h"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace Strata;

namespace
{

	// The numbers of a mirror's expression: "4", "64u", "1e-4", "(1.0 / 16.0)" or "float2(0.6, 0.72)"; empty when it is none of
	// those.
	std::vector<double> ParseShaderValue(std::string text)
	{
		const auto trim = [](std::string value)
		{
			const size_t first = value.find_first_not_of(" \t");
			const size_t last = value.find_last_not_of(" \t");
			return first == std::string::npos ? std::string() : value.substr(first, last - first + 1);
		};
		const auto parseNumber = [&](const std::string& value) -> std::optional<double>
		{
			std::string number = trim(value);
			if (!number.empty() && number.back() == 'u')
				number.pop_back();
			if (number.empty())
				return std::nullopt;
			char* end = nullptr;
			const double parsed = std::strtod(number.c_str(), &end);
			if (end != number.c_str() + number.size())
				return std::nullopt;
			return parsed;
		};
		text = trim(text);
		if (text.starts_with("float2(") && text.ends_with(")"))
		{
			const std::string inside = text.substr(7, text.size() - 8);
			const size_t comma = inside.find(',');
			if (comma == std::string::npos)
				return {};
			const std::optional<double> x = parseNumber(inside.substr(0, comma));
			const std::optional<double> y = parseNumber(inside.substr(comma + 1));
			if (!x || !y)
				return {};
			return { *x, *y };
		}
		if (text.starts_with("(") && text.ends_with(")"))
		{
			const std::string inside = text.substr(1, text.size() - 2);
			const size_t slash = inside.find('/');
			if (slash == std::string::npos)
				return {};
			const std::optional<double> numerator = parseNumber(inside.substr(0, slash));
			const std::optional<double> denominator = parseNumber(inside.substr(slash + 1));
			if (!numerator || !denominator || *denominator == 0.0)
				return {};
			return { *numerator / *denominator };
		}
		const std::optional<double> number = parseNumber(text);
		if (!number)
			return {};
		return { *number };
	}

}

TEST_SUITE("Renderer.GlobalIlluminationLayout")
{
	TEST_CASE("Include/GlobalIllumination.slang's constants are RenderData's")
	{
		// The shaders cannot include SceneRenderData.h, so Include/GlobalIllumination.slang repeats its GI constants, each line
		// naming the constant it mirrors ("#define ST_GI_... value // c_GI..."). Every such line holds its constant's value, and
		// every constant below has its line: a constant changed on one side alone fails here.
		using namespace RenderData;
		const std::map<std::string, std::vector<double>> constants = {
			{ "c_GIMaxVoxelLevels", { c_GIMaxVoxelLevels } },
			{ "c_GIScrollVoxels", { c_GIScrollVoxels } },
			{ "c_GILevelGuardVoxels", { c_GILevelGuardVoxels } },
			{ "c_GILevelBlendVoxels", { c_GILevelBlendVoxels } },
			{ "c_GIGroupTriangles", { c_GIGroupTriangles } },
			{ "c_GISmallTriangleVoxels", { c_GISmallTriangleVoxels } },
			{ "c_GITileVoxels", { c_GITileVoxels } },
			{ "c_GIMaxTiles", { c_GIMaxTiles } },
			{ "c_GIMaskedOccupancy", { c_GIMaskedOccupancy } },
			{ "c_GITouchOccupancy", { c_GITouchOccupancy } },
			{ "c_GITwoSidedSum", { c_GITwoSidedSum } },
			{ "c_GIOpposedFacing", { c_GIOpposedFacing } },
			{ "c_GIOpposedShare", { c_GIOpposedShare } },
			{ "c_GISnapVoxels", { c_GISnapVoxels } },
			{ "c_GISolidInsetVoxels", { c_GISolidInsetVoxels } },
			{ "c_GICellsPerAxis", { c_GICellsPerAxis } },
			{ "c_GIScratchWords", { c_GIScratchWords } },
			{ "c_GICellScratchWords", { c_GICellScratchWords } },
			{ "c_GIMoverBackupWords", { c_GIMoverBackupWords } },
			{ "c_GIMoverCellBackupWords", { c_GIMoverCellBackupWords } },
			{ "c_GINormalFixedPoint", { c_GINormalFixedPoint } },
			{ "c_GIStepVoxels", { c_GIStepVoxels } },
			{ "c_GICoarseStepVoxels", { c_GICoarseStepVoxels } },
			{ "c_GICoarseStepLevel", { c_GICoarseStepLevel } },
			{ "c_GICellSearchLevels", { c_GICellSearchLevels } },
			{ "c_GIOccupancyGain", { c_GIOccupancyGain } },
			{ "c_GILeadInOccupancy", { c_GILeadInOccupancy } },
			{ "c_GIProbeMoveVoxels", { c_GIProbeMoveVoxels } },
			{ "c_GIFieldProbeMove", { c_GIFieldProbeMove } },
			{ "c_GIRelocationRings", { c_GIRelocationRings } },
			{ "c_GIRelocationStep", { c_GIRelocationStep } },
			{ "c_GIRelocationRingCost", { c_GIRelocationRingCost } },
			{ "c_GIRefreshOccupancy", { c_GIRefreshOccupancy } },
			{ "c_GIShadowOffsetVoxels", { c_GIShadowOffsetVoxels } },
			{ "c_GIShadowTiltVoxels", { c_GIShadowTiltVoxels } },
			{ "c_GISunOwnLevelVoxels", { c_GISunOwnLevelVoxels } },
			{ "c_GITransmittanceCutoff", { c_GITransmittanceCutoff } },
			{ "c_GIRadianceScale", { c_GIRadianceScale } },
			{ "c_GIMaxRadiance", { c_GIMaxRadiance } },
			{ "c_GISkyLevel", { c_GISkyLevel } },
			{ "c_GIMaxMarchSteps", { c_GIMaxMarchSteps } },
			{ "c_GIGatherNormalBias", { c_GIGatherNormalBias } },
			{ "c_GIGatherViewBias", { c_GIGatherViewBias } },
			{ "c_GIGatherMinVisible", { c_GIGatherMinVisible } },
			{ "c_GIGatherGuardSteps", { c_GIGatherGuardSteps } },
			{ "c_GIGatherGuardCore", { c_GIGatherGuardCore.x, c_GIGatherGuardCore.y } },
			{ "c_GIGatherPushSteps", { c_GIGatherPushSteps } },
			{ "c_GIGatherPushOccupancy", { c_GIGatherPushOccupancy.x, c_GIGatherPushOccupancy.y } },
			{ "c_GIGatherExitSteps", { c_GIGatherExitSteps } },
			{ "c_GIGatherExitOccupancy", { c_GIGatherExitOccupancy } },
			{ "c_GIGatherGapVoxels", { c_GIGatherGapVoxels } },
			{ "c_GIGatherNeverBlack", { c_GIGatherNeverBlack } },
			{ "c_GIGatherFloorWeight", { c_GIGatherFloorWeight } },
			{ "c_GIGatherFloorReach", { c_GIGatherFloorReach } },
			{ "c_GIMaxBounceAlbedo", { c_GIMaxBounceAlbedo } },
			{ "c_GIFieldDepthTexels", { c_GIFieldDepthTexels } },
			{ "c_GIFieldDirections", { c_GIFieldDirections } },
			{ "c_GIFieldDepthSharpness", { c_GIFieldDepthSharpness } },
			{ "c_GIHistoryStateTexels", { c_GIHistoryStateTexels } },
			{ "c_GIHistoryTurns", { c_GIHistoryTurns } },
			{ "c_GIHistoryRayTurns", { c_GIHistoryRayTurns } },
			{ "c_GIHistoryRayKept", { c_GIHistoryRayKept } },
			{ "c_GISubRaysHalved", { c_GISubRaysHalved } },
		};
		const std::optional<std::string> source =
			FileSystem::ReadText(FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "Strata" / "shaders" / "Include" / "GlobalIllumination.slang");
		REQUIRE(source.has_value());
		std::set<std::string> found;
		std::istringstream lines(*source);
		std::string line;
		while (std::getline(lines, line))
		{
			if (!line.starts_with("#define ST_GI_"))
				continue;
			const size_t comment = line.find("// c_GI");
			if (comment == std::string::npos)
				continue;
			CAPTURE(line);
			size_t nameEnd = comment + 3;
			while (nameEnd < line.size() && (std::isalnum(static_cast<unsigned char>(line[nameEnd])) != 0 || line[nameEnd] == '_'))
				nameEnd++;
			const std::string name = line.substr(comment + 3, nameEnd - comment - 3);
			const size_t valueStart = line.find(' ', 8);
			REQUIRE(valueStart < comment);
			const std::vector<double> value = ParseShaderValue(line.substr(valueStart, comment - valueStart));
			const auto constant = constants.find(name);
			REQUIRE(constant != constants.end());
			REQUIRE(value.size() == constant->second.size());
			for (size_t component = 0; component < value.size(); component++)
			{
				// The C++ side is float or uint32_t: compare at float precision.
				CHECK(static_cast<float>(value[component]) == static_cast<float>(constant->second[component]));
			}
			CHECK(found.insert(name).second);
		}
		for (const auto& [name, value] : constants)
		{
			CAPTURE(name);
			CHECK(found.count(name) == 1);
		}
	}
}
