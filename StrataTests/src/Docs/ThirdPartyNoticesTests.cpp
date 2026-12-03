#include <doctest/doctest.h>

#include "Strata/Core/FileSystem.h"

#include <spdlog/fmt/fmt.h>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using namespace Strata;

// Code ported from an open-source project starts with "// Derived from <Project> (<license>, <version>): <its file>", and
// ThirdPartyNotices.md, which releases ship, names it: a row of the project's table lists the file by name (golden rule 1:
// the notice kept, the source named).
namespace
{

	// The folders of the repository that hold Strata's own code (vendored code keeps its own notices).
	constexpr const char* c_CodeFolders[] = { "Strata/src", "Strata/shaders", "StrataEditor/src", "StrataScriptCore", "StrataRuntime", "StrataCLI",
		"StrataTests" };
	// A port names its source within the first lines of the file.
	constexpr size_t c_HeaderLines = 5;

	std::filesystem::path GetRepositoryRoot()
	{
		return FileSystem::FromUTF8(STRATA_SOURCE_DIR);
	}

	bool IsCodeFile(const std::filesystem::path& path)
	{
		const std::string extension = FileSystem::ToUTF8(path.extension());
		return extension == ".h" || extension == ".hpp" || extension == ".cpp" || extension == ".c" || extension == ".slang";
	}

	// The project a header line names ("// Derived from Esoterica (MIT, c99a946): ..." gives "Esoterica"), or nothing for
	// other lines (a URL or prose after "Derived from" names no project of the notices).
	std::optional<std::string> FindDerivedProject(std::string_view line)
	{
		constexpr std::string_view c_Prefix = "// Derived from ";
		if (line.substr(0, c_Prefix.size()) != c_Prefix)
			return std::nullopt;
		const std::string_view rest = line.substr(c_Prefix.size());
		const size_t end = rest.find(" (");
		if (end == std::string_view::npos || end == 0)
			return std::nullopt;
		const std::string_view name = rest.substr(0, end);
		for (const char c : name)
		{
			const bool word = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '+';
			if (!word)
				return std::nullopt;
		}
		return std::string(name);
	}

	std::vector<std::string_view> SplitLines(std::string_view text)
	{
		std::vector<std::string_view> lines;
		size_t start = 0;
		while (start <= text.size())
		{
			const size_t end = text.find('\n', start);
			std::string_view line = text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
			if (!line.empty() && line.back() == '\r')
				line.remove_suffix(1);
			lines.push_back(line);
			if (end == std::string_view::npos)
				break;
			start = end + 1;
		}
		return lines;
	}

	// Whether a row of the project's table in the notices lists the file (by its name, alone or at the end of a path).
	bool NoticesList(const std::vector<std::string_view>& notices, std::string_view project, std::string_view fileName)
	{
		const std::string rowStart = fmt::format("| [{}](", project);
		const std::string alone = fmt::format("`{}`", fileName);
		const std::string inPath = fmt::format("/{}`", fileName);
		for (const std::string_view line : notices)
		{
			if (line.substr(0, rowStart.size()) != rowStart)
				continue;
			if (line.find(alone) != std::string_view::npos || line.find(inPath) != std::string_view::npos)
				return true;
		}
		return false;
	}

}

TEST_SUITE("Docs.ThirdPartyNotices")
{
	TEST_CASE("Every file derived from an open-source project is listed in ThirdPartyNotices.md")
	{
		const std::filesystem::path root = GetRepositoryRoot();
		const std::optional<std::string> noticesText = FileSystem::ReadText(root / "ThirdPartyNotices.md");
		REQUIRE(noticesText.has_value());
		const std::vector<std::string_view> notices = SplitLines(*noticesText);

		size_t derived = 0;
		std::vector<std::string> missing;
		for (const char* folder : c_CodeFolders)
		{
			std::error_code error;
			std::filesystem::recursive_directory_iterator it(root / FileSystem::FromUTF8(folder), error);
			REQUIRE_MESSAGE(!error, fmt::format("{} cannot be listed: {}", folder, error.message()));
			for (; it != std::filesystem::recursive_directory_iterator(); it.increment(error))
			{
				REQUIRE_MESSAGE(!error, fmt::format("{} cannot be listed: {}", folder, error.message()));
				if (!it->is_regular_file(error) || !IsCodeFile(it->path()))
					continue;
				const std::optional<std::string> text = FileSystem::ReadText(it->path());
				REQUIRE_MESSAGE(text.has_value(), fmt::format("'{}' cannot be read", FileSystem::ToUTF8(it->path())));
				const std::vector<std::string_view> lines = SplitLines(*text);
				for (size_t line = 0; line < lines.size() && line < c_HeaderLines; line++)
				{
					const std::optional<std::string> project = FindDerivedProject(lines[line]);
					if (!project)
						continue;
					derived++;
					const std::string fileName = FileSystem::ToUTF8(it->path().filename());
					if (!NoticesList(notices, *project, fileName))
						missing.push_back(fmt::format("{} ({})", FileSystem::ToUTF8(it->path().lexically_relative(root)), *project));
					break;
				}
			}
		}
		// The animation graph alone is ported from Esoterica: the walk found the code.
		CHECK(derived > 50);
		std::string list;
		for (const std::string& file : missing)
			list += "\n  " + file;
		INFO("Files derived from a project whose row in ThirdPartyNotices.md does not list them:" << list);
		CHECK(missing.empty());
	}

	TEST_CASE("Only header lines that name a project count as derived")
	{
		CHECK(FindDerivedProject("// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/AnimationClip.cpp") == std::optional<std::string>("Esoterica"));
		CHECK_FALSE(FindDerivedProject("// Derived from https://github.com/uxlfoundation/oneTBB/blob/v2023.0.0/include/oneapi/tbb/detail/_config.h#L342"));
		CHECK_FALSE(FindDerivedProject("// Derived from the camera alone, so it can be queried before FitShadows"));
		CHECK_FALSE(FindDerivedProject("#include \"stpch.h\""));

		const std::vector<std::string_view> notices = { "| Project | Version |", "| [Esoterica](https://example.com) | c99a946 | MIT | `Strata/src/A.h`, `B.cpp` |" };
		CHECK(NoticesList(notices, "Esoterica", "A.h"));
		CHECK(NoticesList(notices, "Esoterica", "B.cpp"));
		CHECK_FALSE(NoticesList(notices, "Esoterica", "C.h"));
		CHECK_FALSE(NoticesList(notices, "Other", "A.h"));
	}
}
