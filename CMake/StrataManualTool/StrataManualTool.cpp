// StrataManualTool: makes the Manual people read out of the repository's Markdown (CMake/StrataManual.cmake,
// Docs/DeveloperGuide.md "The Manual"), and checks the links of the Manual a release ships.
//
// StrataManualTool build --repository <dir> --pages <dir> --package <dir> --version <text> --repository-url <url ending in />
//   writes the HTML pages into --pages and the guides' Markdown, links rewritten, below --package. Files of --pages that no
//   page makes any more are removed. Exit 1 with every dead link named.
// StrataManualTool check --folder <dir> --below <folder in it>...
//   checks every link of the HTML and Markdown files below those folders. Exit 1 with every problem named.
// Exit 2 on bad arguments.

#include "ManualPages.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace
{
	using namespace Strata::ManualTool;

	// The skills the guides link to: a release ships them (CMake/StrataPackaging.cmake).
	constexpr const char* c_Skills[] = { "strata-editor-automation", "strata-make-a-game", "strata-scripting" };
	// Copied beside the pages as they are.
	constexpr const char* c_PageFiles[] = { "Manual.css", "Manual.js" };
	constexpr const char* c_PageFilesFolder = "CMake/StrataManualTool";

	int Fail(const std::string& problem)
	{
		std::fprintf(stderr, "StrataManualTool: %s\n", problem.c_str());
		return 1;
	}

	std::string ToText(const std::filesystem::path& path)
	{
		const std::u8string text = path.generic_u8string();
		return std::string(text.begin(), text.end());
	}

	std::optional<std::string> ReadFile(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		if (!file)
			return std::nullopt;
		return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
	}

	// Writes the file unless it holds the text already, so that an unchanged Manual is not installed again.
	bool WriteFile(const std::filesystem::path& path, const std::string& text)
	{
		if (ReadFile(path) == text)
			return true;
		std::error_code error;
		std::filesystem::create_directories(path.parent_path(), error);
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		file.write(text.data(), static_cast<std::streamsize>(text.size()));
		file.close();
		return static_cast<bool>(file);
	}

	int Build(const std::map<std::string, std::string>& options)
	{
		const std::filesystem::path repository = options.at("--repository");
		const std::filesystem::path pagesFolder = options.at("--pages");
		const std::filesystem::path packageFolder = options.at("--package");

		std::vector<std::string> paths;
		std::error_code error;
		for (std::filesystem::directory_iterator entry(repository / "Docs/Manual", error), end; !error && entry != end; entry.increment(error))
		{
			if (entry->path().extension() == ".md")
				paths.push_back("Docs/Manual/" + ToText(entry->path().filename()));
		}
		if (error)
			return Fail("Docs/Manual cannot be listed: " + error.message());
		std::sort(paths.begin(), paths.end());
		for (const char* skill : c_Skills)
			paths.push_back(std::string(".claude/skills/") + skill + "/SKILL.md");

		std::vector<SourcePage> sources;
		for (const std::string& path : paths)
		{
			std::optional<std::string> text = ReadFile(repository / path);
			if (!text)
				return Fail(path + " cannot be read");
			sources.push_back({ path, std::move(*text) });
		}

		ConvertOptions convert;
		convert.Version = options.at("--version");
		convert.RepositoryURL = options.at("--repository-url");
		convert.RepositoryHas = [&repository](std::string_view path)
		{
			std::error_code ignored;
			return std::filesystem::exists(repository / path, ignored);
		};
		ConvertResult result = Convert(sources, convert);
		for (const std::string& problem : result.Errors)
			Fail(problem);
		if (!result.Errors.empty())
			return 1;

		for (const char* name : c_PageFiles)
		{
			std::optional<std::string> text = ReadFile(repository / c_PageFilesFolder / name);
			if (!text)
				return Fail(std::string(name) + " cannot be read");
			result.Pages.push_back({ name, std::move(*text) });
		}
		std::set<std::string> written;
		for (const OutputFile& file : result.Pages)
		{
			if (!WriteFile(pagesFolder / file.Path, file.Text))
				return Fail(ToText(pagesFolder / file.Path) + " cannot be written");
			written.insert(file.Path);
		}
		for (const OutputFile& file : result.Package)
		{
			if (!WriteFile(packageFolder / file.Path, file.Text))
				return Fail(ToText(packageFolder / file.Path) + " cannot be written");
			written.insert(file.Path);
		}

		// The page of a guide that was renamed or removed would ship for ever.
		const auto removeOthers = [&written](const std::filesystem::path& folder, const std::string& prefix)
		{
			std::vector<std::filesystem::path> others;
			std::error_code ignored;
			for (std::filesystem::directory_iterator entry(folder, ignored), end; !ignored && entry != end; entry.increment(ignored))
			{
				if (!written.contains(prefix + ToText(entry->path().filename())))
					others.push_back(entry->path());
			}
			for (const std::filesystem::path& other : others)
				std::filesystem::remove(other, ignored);
		};
		removeOthers(pagesFolder, "");
		removeOthers(packageFolder / "Docs/Manual", "Docs/Manual/");
		return 0;
	}

	int Check(const std::filesystem::path& folder, const std::vector<std::string>& below)
	{
		std::vector<std::filesystem::path> files;
		for (const std::string& part : below)
		{
			std::error_code error;
			for (std::filesystem::recursive_directory_iterator entry(folder / part, error), end; !error && entry != end; entry.increment(error))
			{
				const std::filesystem::path extension = entry->path().extension();
				if (extension == ".md" || extension == ".html")
					files.push_back(entry->path().lexically_relative(folder));
			}
			if (error)
				return Fail(part + " cannot be listed: " + error.message());
		}
		size_t links = 0;
		const std::vector<std::string> problems = CheckLinks(folder, files, &links);
		for (const std::string& problem : problems)
			Fail(problem);
		std::printf("StrataManualTool: %zu links in %zu files, %zu dead\n", links, files.size(), problems.size());
		// A check that found nothing to check would pass for a Manual that is missing.
		return problems.empty() && links > 0 ? 0 : 1;
	}

	int Usage()
	{
		std::fputs("Usage: StrataManualTool build --repository <dir> --pages <dir> --package <dir> --version <text> --repository-url <url>\n"
			"       StrataManualTool check --folder <dir> --below <folder>...\n", stderr);
		return 2;
	}
}

int main(int argc, char** argv)
{
	const std::vector<std::string> arguments(argv + 1, argv + argc);
	if (arguments.empty())
		return Usage();
	std::map<std::string, std::string> options;
	std::vector<std::string> below;
	for (size_t index = 1; index < arguments.size(); index += 2)
	{
		if (index + 1 >= arguments.size())
			return Usage();
		if (arguments[index] == "--below")
			below.push_back(arguments[index + 1]);
		else
			options[arguments[index]] = arguments[index + 1];
	}
	const auto has = [&options](std::initializer_list<const char*> names)
	{
		return options.size() == names.size() && std::all_of(names.begin(), names.end(), [&options](const char* name) { return options.contains(name); });
	};
	if (arguments.front() == "build" && has({ "--repository", "--pages", "--package", "--version", "--repository-url" }))
		return Build(options);
	if (arguments.front() == "check" && has({ "--folder" }) && !below.empty())
		return Check(options.at("--folder"), below);
	return Usage();
}
