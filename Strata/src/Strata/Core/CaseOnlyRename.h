#pragma once

#include <filesystem>
#include <functional>

namespace Strata::CaseOnlyRename
{

	// What a case-only rename does on disk. FileSystem::Rename uses the system's; tests stand in for a file system that
	// ignores case and reports success for a case-only rename while it keeps the old name, as exFAT does.
	struct Operations
	{
		std::function<bool(const std::filesystem::path& from, const std::filesystem::path& to)> Rename;
		std::function<bool(const std::filesystem::path& path)> Exists;
		// Whether `directory` holds an entry of exactly this name, by listing it: where case is ignored, a lookup by name also
		// finds an entry whose name differs in case.
		std::function<bool(const std::filesystem::path& directory, const std::filesystem::path& name)> HasEntryNamed;
	};

	Operations GetSystemOperations();

	// Whether two names differ only in the case of ASCII letters.
	bool DifferOnlyInCase(const std::filesystem::path& first, const std::filesystem::path& second);

	// The hidden name beside `from` that the rename goes through: ".<name>.strata-rename-<attempt>" (names starting with a
	// dot are no assets: the asset scanner skips them).
	std::filesystem::path GetTemporaryName(const std::filesystem::path& from, int attempt);

	// Renames `from` to `to`, whose last names differ only in case, where the file system ignores case: through a free
	// temporary name (GetTemporaryName), then checked on disk (HasEntryNamed). False when a step fails or the new name is not
	// on disk; when the second step fails, `from` is restored, and a restore that fails too is logged as an error naming
	// where the item is.
	bool Rename(const std::filesystem::path& from, const std::filesystem::path& to, const Operations& operations);

	// Whether two existing paths resolve to one name (std::filesystem::canonical): FileSystem::IsSameFile's answer where the
	// file system has no file IDs to compare (exFAT).
	bool ResolveToSameName(const std::filesystem::path& first, const std::filesystem::path& second);

}
