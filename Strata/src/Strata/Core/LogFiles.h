#pragma once

#include <filesystem>

namespace Strata::LogFiles
{

	// Where the previous run's log is kept: <stem>.1<extension> beside it ("StrataEditor.log": "StrataEditor.1.log").
	std::filesystem::path GetPreviousFile(const std::filesystem::path& file);

	// Before a run opens its log file: the previous run's file becomes GetPreviousFile (replacing an older one), so a new run
	// never overwrites the log a person reads after a crash. Returns whether the run may start the file afresh: true when it
	// does not exist (now), false when it exists and could not be moved, and then the run appends to it instead of truncating
	// what was written. On Windows that is a log another process has open (it is opened without FILE_SHARE_DELETE); on Linux
	// and macOS such a log is moved, and the process that has it open goes on writing into GetPreviousFile.
	bool KeepPrevious(const std::filesystem::path& file);

}
