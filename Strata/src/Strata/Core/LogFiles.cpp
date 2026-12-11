#include "stpch.h"
#include "Strata/Core/LogFiles.h"

#include <system_error>

namespace Strata::LogFiles
{

	std::filesystem::path GetPreviousFile(const std::filesystem::path& file)
	{
		std::filesystem::path previous = file.parent_path() / file.stem();
		previous += ".1";
		previous += file.extension();
		return previous;
	}

	bool KeepPrevious(const std::filesystem::path& file)
	{
		std::error_code error;
		if (!std::filesystem::exists(file, error))
			return !error;
		std::filesystem::rename(file, GetPreviousFile(file), error);
		return !error;
	}

}
