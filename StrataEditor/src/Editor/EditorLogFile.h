#pragma once

#include <filesystem>

namespace Strata
{

	// The editor's log file: StrataEditor.log in the session directory when STRATA_SESSION_DIR names one (agents and tests keep
	// their editors' logs to themselves, as their recent projects and preferences), else in `userDataDirectory`/Logs. The
	// previous run's log stays beside it as StrataEditor.1.log (Log::Init, LogFiles::KeepPrevious).
	std::filesystem::path GetEditorLogFile(const std::filesystem::path& userDataDirectory);

}
