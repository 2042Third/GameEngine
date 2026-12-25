#pragma once

#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

// Files as the Manual's tool reads them: whole, with their paths as UTF-8 text whatever the system's are.
namespace Strata::ManualTool
{

	inline std::optional<std::string> ReadFile(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		if (!file)
			return std::nullopt;
		return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
	}

	// With '/'.
	inline std::string ToText(const std::filesystem::path& path)
	{
		const std::u8string text = path.generic_u8string();
		return std::string(text.begin(), text.end());
	}

	inline std::filesystem::path MakePath(std::string_view text)
	{
		return std::filesystem::path(std::u8string(text.begin(), text.end()));
	}

}
