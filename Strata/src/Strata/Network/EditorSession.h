#pragma once

#include "Strata/Core/Base.h"

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	// Describes a running editor's automation endpoint. The editor publishes it in session files so that
	// tools (StrataCLI, the MCP server) can find and authenticate to it.
	struct EditorSessionInfo
	{
		uint32_t ProcessId = 0;
		uint64_t ProcessStartTime = 0;  // Platform::GetProcessStartTime of ProcessId, to detect a reused process id
		std::string Address = "127.0.0.1"; // The loopback address the editor listens on
		uint16_t Port = 0;
		std::string Token;              // Secret both sides prove in the handshake (see RpcAuthentication); never sent
		std::string ProjectPath;        // UTF-8; empty when no project is open
		std::string EditorVersion;
		bool Headless = false;
		std::string StartedAt;          // ISO-8601 UTC, e.g. "2026-01-31T12:00:00Z"

		// Keys: "ProcessId", "ProcessStartTime", "Address", "Port", "Token", "ProjectPath", "EditorVersion",
		// "Headless", "StartedAt".
		nlohmann::json ToJson() const;
		// Returns nullopt unless json is an object with a valid ProcessId and Port and a non-empty Token (other keys
		// are optional): a session without a token could not be authenticated.
		static std::optional<EditorSessionInfo> FromJson(const nlohmann::json& json);
	};

	// Whether the process that wrote a session still runs, as far as can be verified.
	enum class SessionProcessState : uint8_t
	{
		Running,     // Its process id is alive with the recorded start time
		Exited,      // The process is gone, or its id now belongs to another process (another start time)
		Unverifiable // The id is alive, but the start time is unknown (not recorded, or the process cannot be inspected)
	};

	// Session files.
	//
	//   <session directory>/<process id>.json  The full session, including the token. Written owner-only (POSIX mode
	//                                          0600, owner-only DACL on Windows) into a private directory: per-user
	//                                          data/Strata/Sessions (see Platform::FindUserDataDirectory), or the
	//                                          STRATA_SESSION_DIR environment variable (used by tests to isolate
	//                                          themselves). There is no fallback to a shared location; on POSIX the
	//                                          directory must be owned by the current user and not writable by others.
	//   <project>/.strata/EditorSession.json   A pointer for tools started in a project: ProcessId, ProjectPath,
	//                                          EditorVersion, Headless and StartedAt only, never the port or token.
	//                                          Project directories may be shared, so the pointer is untrusted: it only
	//                                          names a process whose per-user session file must exist, be trusted,
	//                                          belong to a running process and name the same project.
	//
	// A session belongs to a running editor only while its process id is alive with the recorded start time (a
	// process that later reuses the id has another start time). FindSessions deletes the files of exited editors
	// and skips, but keeps, sessions it cannot verify.
	// Clients connect to the recorded loopback address and still verify the editor through the authentication
	// handshake (see RpcAuthentication).
	class EditorSession
	{
	public:
		// A session describing this process (id, start time, version and start timestamp); the caller fills in the
		// address, port, token, project and Headless. Warns when the start time is unavailable: clients cannot
		// verify such a session and skip it.
		static EditorSessionInfo DescribeCurrentProcess();

		// The private session directory (created if missing), or nullopt with the reason in error.
		static std::optional<std::filesystem::path> GetSessionDirectory(std::string* error = nullptr);
		// The directory STRATA_SESSION_DIR names when it is set and not empty, else nullopt; not created. Runs that set it (agents,
		// tests) keep to themselves: the editor then also keeps the person's recent projects and preferences there, never
		// touching the person's own.
		static std::optional<std::filesystem::path> GetSessionDirectoryOverride();
		static std::filesystem::path GetSessionFilePath(const std::filesystem::path& sessionDirectory, uint32_t processId);
		static std::filesystem::path GetProjectSessionFilePath(const std::filesystem::path& projectDirectory);

		// Writes the project pointer when ProjectPath is set, then the per-process file, so that whoever finds the session
		// finds the pointer too. Writing again replaces the per-process file atomically, e.g. after the editor opened
		// another project (remove the old project's pointer with RemoveProjectPointer). Returns false only when the
		// per-process file cannot be written (and then leaves no pointer): the pointer is best-effort (a warning), since
		// clients also find sessions by the ProjectPath they record.
		static bool WriteSessionFiles(const EditorSessionInfo& info, std::string* error = nullptr);
		// Removes the per-process file and the project pointer (see RemoveProjectPointer).
		static void RemoveSessionFiles(const EditorSessionInfo& info);
		// Removes the pointer in info's project if it still refers to info's session (another editor may have opened
		// the project since; its pointer is left alone). Nothing happens without a ProjectPath.
		static void RemoveProjectPointer(const EditorSessionInfo& info);

		// Sessions of running editors in the directory, newest (StartedAt) first. Files of editors that have exited
		// are deleted; sessions that cannot be verified and untrusted files are skipped. Callers still verify
		// sessions by connecting.
		static std::vector<EditorSessionInfo> FindSessions();
		static std::vector<EditorSessionInfo> FindSessions(const std::filesystem::path& sessionDirectory);
		// Reads a per-user session file (nullopt if it is missing, untrusted or invalid).
		static std::optional<EditorSessionInfo> ReadSessionFile(const std::filesystem::path& path);
		// Deletes the session file at path if its editor has exited, judging the file again after taking it out of
		// place, so a session that a new process with the same id wrote there in the meantime survives. Returns
		// whether the file was deleted. Used by FindSessions.
		static bool RemoveStaleSessionFile(const std::filesystem::path& path);

		// The session of the running editor that has projectDirectory open, located through the project pointer
		// and validated as described above.
		static std::optional<EditorSessionInfo> ReadProjectSession(const std::filesystem::path& projectDirectory);
		static std::optional<EditorSessionInfo> ReadProjectSession(const std::filesystem::path& projectDirectory, const std::filesystem::path& sessionDirectory);

		static SessionProcessState GetSessionProcessState(const EditorSessionInfo& session);
		// GetSessionProcessState(session) == SessionProcessState::Running.
		static bool IsSessionProcessRunning(const EditorSessionInfo& session);
		// Whether a session's ProjectPath (UTF-8) refers to projectDirectory.
		static bool IsSameProject(const std::string& sessionProjectPath, const std::filesystem::path& projectDirectory);

		// 32 lower-case hexadecimal characters (128 bits from the system's secure random generator), or an empty
		// string if the generator fails (which RpcServer::Start then refuses).
		static std::string GenerateSessionToken();
		// The current UTC time in ISO-8601 form ("YYYY-MM-DDTHH:MM:SSZ").
		static std::string GetCurrentTimestamp();
	};

}
