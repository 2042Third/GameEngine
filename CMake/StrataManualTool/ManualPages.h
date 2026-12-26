#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The Manual as people read it (Docs/DeveloperGuide.md, "The Manual"): its Markdown pages turned into HTML pages with a list
// of the guides, a search and links that work where the pages ship, and the Markdown pages with their links rewritten for a
// release archive. Standard library only: the build runs it (CMake/StrataManual.cmake), and the tests link it.
namespace Strata::ManualTool
{

	// A Markdown page of the repository: a guide of the Manual, or a skill the guides link to.
	struct SourcePage
	{
		std::string Path; // In the repository, with '/': "Docs/Manual/Physics.md", ".claude/skills/strata-scripting/SKILL.md"
		std::string Text;
	};

	struct OutputFile
	{
		std::string Path; // Below its output folder, with '/'
		std::string Text;
	};

	struct ConvertOptions
	{
		std::string Version;       // Shown on every page
		std::string RepositoryURL; // Where a repository file that does not ship can be read, ending in '/': ".../blob/v0.11.0/"
		// Whether the repository has a file or folder of this path; links to anything else are errors.
		std::function<bool(std::string_view path)> RepositoryHas;
		// The text of a Markdown document of the repository that is no page, for its title and its headings.
		std::function<std::optional<std::string>(std::string_view path)> ReadDocument;
	};

	struct ConvertResult
	{
		std::vector<OutputFile> Pages;   // The HTML pages (index.html first) and the search's data, for the folder "Manual"
		std::vector<OutputFile> Package; // The guides' Markdown, for a release's top folder ("Docs/Manual/Physics.md")
		std::vector<std::string> Errors; // What keeps the Manual from shipping: dead links, Markdown the pages cannot show
	};

	// The guide that becomes index.html. It lists the others: a "### Group" heading and the links under it are a group of the
	// pages' list of guides, in that order; a guide it does not list comes last, under "More".
	inline constexpr std::string_view c_IndexPage = "Docs/Manual/README.md";

	ConvertResult Convert(const std::vector<SourcePage>& pages, const ConvertOptions& options);

	// The name of a page's HTML file: "Docs/Manual/Physics.md" is "Physics.html", a skill's page is named after its folder.
	std::string GetPageName(std::string_view path);
	// Where a page's Markdown is in a release: guides keep their path, a skill lies in "Skills/<name>/SKILL.md".
	std::string GetPackagePath(std::string_view path);
	// A heading's anchor as GitHub makes it.
	std::string MakeAnchor(std::string_view heading);

	// Checks every link of a folder's HTML (href, src) and Markdown files: each names a file inside the folder, and a fragment
	// names an id or a heading of that file. Links to the web are not followed, and a folder may be linked. Returns the
	// problems; `outLinks` counts the links that stay inside the folder.
	std::vector<std::string> CheckLinks(const std::filesystem::path& folder, const std::vector<std::filesystem::path>& files, size_t* outLinks = nullptr);

}
