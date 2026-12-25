#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

// What StrataManualTool does with files: the Manual written out of a repository, and the check of a release's.
namespace Strata::ManualTool
{

	struct ManualFolders
	{
		std::filesystem::path Repository;
		std::filesystem::path Pages;   // Where the HTML pages go: the tool's own, files no page makes are removed from it
		std::filesystem::path Package; // Where the guides' Markdown goes, in Docs/Manual/ (likewise the tool's own)
	};

	// Writes the Manual (Convert) of the repository's Docs/Manual and the skills a release ships. Files that hold their text
	// already stay untouched, and the pages of guides that are gone are removed. Returns the problems; with one, nothing was
	// removed, and nothing written either when it is the guides' (a dead link).
	std::vector<std::string> BuildManual(const ManualFolders& folders, const std::string& version, const std::string& repositoryURL);

	// Checks every link (CheckLinks) of the HTML and Markdown files below these folders of a folder. Returns the problems:
	// finding no link at all is one, for a Manual that is missing.
	std::vector<std::string> CheckManual(const std::filesystem::path& folder, const std::vector<std::string>& below, size_t* outLinks = nullptr, size_t* outFiles = nullptr);

}
