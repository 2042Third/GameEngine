#include "stpch.h"
#include "Strata/Core/CaseOnlyRename.h"

#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Log.h"

#include <spdlog/fmt/fmt.h>

#include <string>
#include <system_error>

namespace Strata::CaseOnlyRename
{

	Operations GetSystemOperations()
	{
		Operations operations;
		operations.Rename = [](const std::filesystem::path& from, const std::filesystem::path& to)
		{
			std::error_code error;
			std::filesystem::rename(from, to, error);
			return !error;
		};
		operations.Exists = [](const std::filesystem::path& path)
		{
			std::error_code error;
			const bool exists = std::filesystem::exists(path, error);
			// A path that cannot be asked about is not free to take.
			return exists || static_cast<bool>(error);
		};
		operations.HasEntryNamed = [](const std::filesystem::path& directory, const std::filesystem::path& name)
		{
			std::error_code error;
			for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
			{
				if (it->path().filename() == name)
					return true;
			}
			return false;
		};
		return operations;
	}

	bool DifferOnlyInCase(const std::filesystem::path& first, const std::filesystem::path& second)
	{
		const std::string a = FileSystem::ToUTF8(first);
		const std::string b = FileSystem::ToUTF8(second);
		if (a == b || a.size() != b.size())
			return false;
		const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
		for (size_t index = 0; index < a.size(); index++)
		{
			if (lower(a[index]) != lower(b[index]))
				return false;
		}
		return true;
	}

	std::filesystem::path GetTemporaryName(const std::filesystem::path& from, int attempt)
	{
		return from.parent_path() / FileSystem::FromUTF8(fmt::format(".{}.strata-rename-{}", FileSystem::ToUTF8(from.filename()), attempt));
	}

	bool Rename(const std::filesystem::path& from, const std::filesystem::path& to, const Operations& operations)
	{
		std::filesystem::path temporary;
		for (int attempt = 0; attempt < 100 && temporary.empty(); attempt++)
		{
			std::filesystem::path candidate = GetTemporaryName(from, attempt);
			if (!operations.Exists(candidate))
				temporary = std::move(candidate);
		}
		if (temporary.empty() || !operations.Rename(from, temporary))
			return false;
		if (!operations.Rename(temporary, to))
		{
			if (!operations.Rename(temporary, from))
			{
				ST_CORE_ERROR("A rename of '{}' to '{}' failed half way, and the item could not be given its name back: it is at '{}'",
					FileSystem::ToUTF8(from), FileSystem::ToUTF8(to.filename()), FileSystem::ToUTF8(temporary));
			}
			return false;
		}
		return operations.HasEntryNamed(to.parent_path(), to.filename());
	}

	bool ResolveToSameName(const std::filesystem::path& first, const std::filesystem::path& second)
	{
		std::error_code firstError;
		std::error_code secondError;
		const std::filesystem::path firstResolved = std::filesystem::canonical(first, firstError);
		const std::filesystem::path secondResolved = std::filesystem::canonical(second, secondError);
		return !firstError && !secondError && firstResolved == secondResolved;
	}

}
