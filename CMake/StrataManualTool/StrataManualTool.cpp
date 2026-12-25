// StrataManualTool: makes the Manual people read out of the repository's Markdown (CMake/StrataManual.cmake,
// Docs/DeveloperGuide.md "The Manual"), and checks the links of the Manual a release ships.
//
// StrataManualTool build --repository <dir> --pages <dir> --package <dir> --version <text> --repository-url <url ending in />
//   writes the HTML pages into --pages and the guides' Markdown, links rewritten, below --package. Files of --pages that no
//   page makes any more are removed. Exit 1 with every dead link named.
// StrataManualTool check --folder <dir> --below <folder in it>...
//   checks every link of the HTML and Markdown files below those folders. Exit 1 with every problem named.
// Exit 2 on bad arguments. Paths are UTF-8 on Windows too (CMake/Strata.manifest).

#include "ManualBuild.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

namespace
{
	using namespace Strata::ManualTool;

	int Report(const std::vector<std::string>& problems)
	{
		for (const std::string& problem : problems)
			std::fprintf(stderr, "StrataManualTool: %s\n", problem.c_str());
		return problems.empty() ? 0 : 1;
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
		return Report(BuildManual({ options.at("--repository"), options.at("--pages"), options.at("--package") }, options.at("--version"), options.at("--repository-url")));
	if (arguments.front() == "check" && has({ "--folder" }) && !below.empty())
	{
		size_t links = 0;
		size_t files = 0;
		const std::vector<std::string> problems = CheckManual(options.at("--folder"), below, &links, &files);
		std::printf("StrataManualTool: %zu links in %zu files, %zu problems\n", links, files, problems.size());
		return Report(problems);
	}
	return Usage();
}
