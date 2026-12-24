#pragma once

#include <Strata/Core/Base.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	// How a job ended.
	enum class BlenderJobOutcome : uint8_t
	{
		Succeeded = 0,
		Refused,   // The script looked at the file and said why it cannot do it: a sentence for the person
		Failed,    // Blender did not start, ended with an error or said nothing, or a file it named is missing or cut short
		TimedOut,
		Cancelled, // Cancel or CancelAll: the project closed, or the person ended it
		Replaced   // It still waited when a newer job for the same thing came
	};

	const char* BlenderJobOutcomeToString(BlenderJobOutcome outcome);

	struct BlenderJobResult
	{
		uint64_t ID = 0;
		std::string Name;
		BlenderJobOutcome Outcome = BlenderJobOutcome::Failed;
		std::string Message;   // Why it did not succeed; empty when it did
		nlohmann::json Result; // What the script returned (its file in Blender/ says what); null unless it succeeded
		// The job's folder, in which the script wrote its files. Gone after OnFinished returned: move or read them there.
		std::filesystem::path Folder;
		std::string LogTail;   // The end of Blender's output
		double Seconds = 0.0;
	};

	// One of Blender/'s scripts run in a Blender without a window.
	struct BlenderJob
	{
		std::string Name; // What the person reads while it runs: "Preparing RobotExpressive"
		// What the job is about (a .blend's path): a waiting job is replaced by a newer one with the same key and script. Empty:
		// never replaced.
		std::string Key;
		std::filesystem::path Program; // BlenderInstallation::Program
		std::filesystem::path Script;  // EditorContext::GetBlenderScriptsDirectory() / "strata_export.py"
		// The script's job (its file says what). "folder" is filled in with the job's folder where it is missing, also in "export".
		nlohmann::json Parameters = nlohmann::json::object();
		std::chrono::milliseconds TimeLimit = std::chrono::seconds(120);
		// On the main thread, in BlenderJobs::Update, Submit (Replaced) or a cancel. It may submit other jobs.
		std::function<void(const BlenderJobResult& result)> OnFinished;
	};

	namespace Blender
	{

		inline constexpr std::string_view c_ResultPrefix = "STRATA-RESULT "; // Before the one line of JSON a script answers with

		// The arguments of a run without a window: Blender's own settings and add-ons stay out of it, nothing in a file runs by
		// itself, nothing is fetched, and an error in the script ends it with a code.
		std::vector<std::string> MakeBackgroundArguments(const std::filesystem::path& script, const std::filesystem::path& job);
		// The arguments of the person's own window, with their settings: still, nothing in the file runs by itself.
		std::vector<std::string> MakeWindowArguments(const std::filesystem::path& blendFile, const std::filesystem::path& script, const std::filesystem::path& job);
		// Where runs without a window keep Blender's settings: a folder of Strata's, never the person's. Next to the preferences
		// (a private session's directory instead); empty where the system has no per-user directory.
		std::filesystem::path GetUserResourcesDirectory();

		// The last line of a run's output that a script answered with, parsed; nothing without one.
		std::optional<nlohmann::json> FindResult(std::string_view output);
		// Why a run failed, from its output: the last line of the last Python traceback, else the last error Blender printed.
		// Empty when there is neither.
		std::string FindFailure(std::string_view output);
		// Checks every file a result names ("file" beside "bytes", at any depth): why one cannot be used, or nothing.
		std::optional<std::string> CheckFiles(const nlohmann::json& result);

	}

	// Runs jobs one at a time in the background, on the pattern of ScriptBuilder: a process each, polled once per frame, ended with
	// everything it started when it is cancelled or takes too long. Main thread only.
	class BlenderJobs
	{
	public:
		// `userResources`: Blender::GetUserResourcesDirectory, or a test's folder.
		explicit BlenderJobs(std::filesystem::path userResources);
		// Ends the running job and drops the waiting ones; their OnFinished is not called.
		~BlenderJobs();

		BlenderJobs(const BlenderJobs&) = delete;
		BlenderJobs& operator=(const BlenderJobs&) = delete;

		// Queues a job; the next Update starts it when none runs. Returns its number.
		uint64_t Submit(BlenderJob job);
		// Once per frame: finishes the running job once its process ended, and starts the next one.
		void Update();
		// False when the job is neither running nor waiting any more.
		bool Cancel(uint64_t id);
		void CancelAll(); // The project closes

		// The running job's number (0: none), name and time.
		uint64_t GetRunningID() const;
		std::string GetRunningName() const;
		double GetRunningSeconds() const;
		size_t GetWaitingCount() const { return m_Waiting.size(); }
	private:
		struct Entry
		{
			uint64_t ID = 0;
			BlenderJob Job;
		};
		struct Run;

		// On an I/O thread: writes the job's file and starts Blender, or says in the run why it cannot.
		static void Start(Run& run, const std::filesystem::path& userResources);
		void CollectOutput();
		BlenderJobResult MakeResult(BlenderJobOutcome outcome, std::string message);
		void Finish(BlenderJobResult result);
	private:
		std::filesystem::path m_UserResources;
		std::deque<Entry> m_Waiting;
		Scope<Run> m_Run;
		uint64_t m_NextID = 1;
	};

}
