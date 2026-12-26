#pragma once

#include "TestHelpers.h"

#include <Strata/Core/FileSystem.h>

#include <doctest/doctest.h>

#include <filesystem>
#include <string>

namespace Strata::Tests
{

	// Shares what importing the Third-Person sample made among the copies of it that one test process opens, which would else import
	// every model and texture again. An import whose files a test changed is out of date in the copy, as in any project, and runs.
	class SampleImports
	{
	public:
		// Before a copy is opened: puts the imports kept so far into it.
		static void Give(const std::filesystem::path& project)
		{
			const std::filesystem::path& kept = GetDirectory();
			std::string error;
			if (!kept.empty())
				REQUIRE_MESSAGE(FileSystem::CopyDirectory(kept, GetCache(project), &error), error);
		}

		// After a copy was opened: keeps its imports for the next ones.
		static void Keep(const std::filesystem::path& project)
		{
			std::filesystem::path& kept = GetDirectory();
			if (!kept.empty())
				return;
			const std::filesystem::path directory = CreateTemporaryDirectory("SampleImports") / "Cache";
			std::string error;
			REQUIRE_MESSAGE(FileSystem::CopyDirectory(GetCache(project), directory, &error), error);
			kept = directory;
		}
	private:
		static std::filesystem::path GetCache(const std::filesystem::path& project) { return project / ".strata" / "Cache"; }

		static std::filesystem::path& GetDirectory()
		{
			static std::filesystem::path s_Directory;
			return s_Directory;
		}
	};

}
