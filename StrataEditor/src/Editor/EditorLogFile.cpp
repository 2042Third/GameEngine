#include "Editor/EditorLogFile.h"

#include <Strata/Network/EditorSession.h>

namespace Strata
{

	namespace
	{

		constexpr const char* c_LogFileName = "StrataEditor.log";

	}

	std::filesystem::path GetEditorLogFile(const std::filesystem::path& userDataDirectory)
	{
		if (const std::optional<std::filesystem::path> session = EditorSession::GetSessionDirectoryOverride())
			return *session / c_LogFileName;
		return userDataDirectory / "Logs" / c_LogFileName;
	}

}
