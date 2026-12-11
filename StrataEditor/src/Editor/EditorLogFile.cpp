#include "Editor/EditorLogFile.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Platform.h>
#include <Strata/Network/EditorSession.h>

#include <spdlog/fmt/fmt.h>

namespace Strata
{

	namespace
	{

		constexpr const char* c_LogFileName = "StrataEditor.log";

	}

	EditorLogFile ChooseEditorLogFile(const std::filesystem::path& userDataDirectory)
	{
		EditorLogFile result;
		if (const std::optional<std::filesystem::path> session = EditorSession::GetSessionDirectoryOverride())
		{
			std::string problem;
			if (Platform::EnsurePrivateDirectory(*session, &problem))
			{
				result.File = *session / c_LogFileName;
				return result;
			}
			result.Problem = fmt::format("The session directory '{}' is not used for the log: {}", FileSystem::ToUTF8(*session), problem);
		}
		result.File = userDataDirectory / "Logs" / c_LogFileName;
		return result;
	}

}
