#include "ManualBuild.h"

#include "ManualFiles.h"
#include "ManualPages.h"

#include <algorithm>
#include <fstream>
#include <optional>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>

namespace Strata::ManualTool
{

	namespace
	{

		// The skills the guides link to: a release ships them (CMake/StrataPackaging.cmake).
		constexpr const char* c_Skills[] = { "strata-editor-automation", "strata-make-a-game", "strata-scripting" };
		// Copied beside the pages as they are.
		constexpr const char* c_PageFiles[] = { "Manual.css", "Manual.js" };
		constexpr const char* c_PageFilesFolder = "CMake/StrataManualTool";
		constexpr const char* c_GuidesFolder = "Docs/Manual";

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

		// Writes the files below the folder; the first one that cannot be written is the problem.
		std::optional<std::string> WriteFiles(const std::filesystem::path& folder, const std::vector<OutputFile>& files)
		{
			for (const OutputFile& file : files)
			{
				if (!WriteFile(folder / MakePath(file.Path), file.Text))
					return ToText(folder / MakePath(file.Path)) + " cannot be written";
			}
			return std::nullopt;
		}

		// The page of a guide that was renamed or removed would ship for ever. `prefix`: where the folder is in the files' paths.
		void RemoveOthers(const std::filesystem::path& folder, const std::string& prefix, const std::vector<OutputFile>& files)
		{
			std::set<std::string> written;
			for (const OutputFile& file : files)
				written.insert(file.Path);
			std::vector<std::filesystem::path> others;
			std::error_code error;
			for (std::filesystem::directory_iterator entry(folder, error), end; !error && entry != end; entry.increment(error))
			{
				if (!written.contains(prefix + ToText(entry->path().filename())))
					others.push_back(entry->path());
			}
			for (const std::filesystem::path& other : others)
				std::filesystem::remove(other, error);
		}

	}

	std::vector<std::string> BuildManual(const ManualFolders& folders, const std::string& version, const std::string& repositoryURL)
	{
		std::vector<std::string> paths;
		std::error_code error;
		for (std::filesystem::directory_iterator entry(folders.Repository / c_GuidesFolder, error), end; !error && entry != end; entry.increment(error))
		{
			if (entry->path().extension() == ".md")
				paths.push_back(std::string(c_GuidesFolder) + "/" + ToText(entry->path().filename()));
		}
		if (error)
			return { std::string(c_GuidesFolder) + " cannot be listed: " + error.message() };
		std::sort(paths.begin(), paths.end());
		for (const char* skill : c_Skills)
			paths.push_back(std::string(".claude/skills/") + skill + "/SKILL.md");

		std::vector<SourcePage> sources;
		for (const std::string& path : paths)
		{
			std::optional<std::string> text = ReadFile(folders.Repository / MakePath(path));
			if (!text)
				return { path + " cannot be read" };
			sources.push_back({ path, std::move(*text) });
		}

		ConvertOptions options;
		options.Version = version;
		options.RepositoryURL = repositoryURL;
		options.RepositoryHas = [&folders](std::string_view path)
		{
			std::error_code ignored;
			return std::filesystem::exists(folders.Repository / MakePath(path), ignored);
		};
		options.ReadDocument = [&folders](std::string_view path) { return ReadFile(folders.Repository / MakePath(path)); };
		ConvertResult result = Convert(sources, options);
		if (!result.Errors.empty())
			return std::move(result.Errors);

		for (const char* name : c_PageFiles)
		{
			std::optional<std::string> text = ReadFile(folders.Repository / c_PageFilesFolder / name);
			if (!text)
				return { std::string(name) + " cannot be read" };
			result.Pages.push_back({ name, std::move(*text) });
		}
		if (std::optional<std::string> problem = WriteFiles(folders.Pages, result.Pages))
			return { std::move(*problem) };
		if (std::optional<std::string> problem = WriteFiles(folders.Package, result.Package))
			return { std::move(*problem) };
		RemoveOthers(folders.Pages, "", result.Pages);
		RemoveOthers(folders.Package / c_GuidesFolder, std::string(c_GuidesFolder) + "/", result.Package);
		return {};
	}

	std::vector<std::string> CheckManual(const std::filesystem::path& folder, const std::vector<std::string>& below, size_t* outLinks, size_t* outFiles)
	{
		std::vector<std::filesystem::path> files;
		std::vector<std::string> problems;
		for (const std::string& part : below)
		{
			std::error_code error;
			for (std::filesystem::recursive_directory_iterator entry(folder / MakePath(part), error), end; !error && entry != end; entry.increment(error))
			{
				const std::filesystem::path extension = entry->path().extension();
				if (extension == ".md" || extension == ".html")
					files.push_back(entry->path().lexically_relative(folder));
			}
			if (error)
				problems.push_back(part + " cannot be listed: " + error.message());
		}
		size_t links = 0;
		for (std::string& problem : CheckLinks(folder, files, &links))
			problems.push_back(std::move(problem));
		if (links == 0)
			problems.push_back("no link was found to check");
		if (outLinks)
			*outLinks = links;
		if (outFiles)
			*outFiles = files.size();
		return problems;
	}

}
