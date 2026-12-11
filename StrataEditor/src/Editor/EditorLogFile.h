#pragma once

#include <filesystem>
#include <string>

namespace Strata
{

	struct EditorLogFile
	{
		std::filesystem::path File;
		// Why the session directory was not used (empty when it was, or when none is set): logged once the log is up.
		std::string Problem;
	};

	// The editor's log file: StrataEditor.log in the session directory when STRATA_SESSION_DIR names one (agents and tests keep
	// their editors' logs to themselves, as their recent projects and preferences), else in `userDataDirectory`/Logs. The
	// session directory holds the automation's tokens, so it is made private first (Platform::EnsurePrivateDirectory, which
	// creates a missing one owner-only): the log never creates it with default permissions. When it cannot be made private,
	// the editor logs into `userDataDirectory`/Logs and says why (the automation refuses that directory later in the same way).
	// The previous run's log stays beside it as StrataEditor.1.log (Log::Init, LogFiles::KeepPrevious).
	EditorLogFile ChooseEditorLogFile(const std::filesystem::path& userDataDirectory);

}
