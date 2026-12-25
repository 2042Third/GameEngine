#include "Editor/Blender/BlenderJob.h"

#include "Editor/ScriptBuild.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Platform.h>
#include <Strata/Core/Process.h>
#include <Strata/Network/EditorSession.h>

#include <algorithm>
#include <exception>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr size_t c_LogTailLines = 40;
		// What a job's output is kept up to: its end, where the answer and errors are.
		constexpr size_t c_MaxLogSize = 4 * 1024 * 1024;
		// After Blender ended, its output is read to its end, but no longer than this: a process it started may hold it.
		constexpr std::chrono::seconds c_OutputDrainLimit(5);

		// Calls visit(line) for each line of the text, without "\r" and "\n".
		template<typename Visit>
		void ForEachLine(std::string_view text, Visit visit)
		{
			for (size_t start = 0; start < text.size();)
			{
				const size_t end = std::min(text.find('\n', start), text.size());
				std::string_view line = text.substr(start, end - start);
				if (!line.empty() && line.back() == '\r')
					line.remove_suffix(1);
				visit(line);
				start = end + 1;
			}
		}

		void FillInFolder(nlohmann::json& parameters, const std::string& folder)
		{
			if (!parameters.is_object())
				parameters = nlohmann::json::object();
			if (!parameters.contains("folder"))
				parameters["folder"] = folder;
			if (const auto exported = parameters.find("export"); exported != parameters.end() && exported->is_object() && !exported->contains("folder"))
				(*exported)["folder"] = folder;
		}

	}

	const char* BlenderJobOutcomeToString(BlenderJobOutcome outcome)
	{
		switch (outcome)
		{
			case BlenderJobOutcome::Succeeded: return "succeeded";
			case BlenderJobOutcome::Refused:   return "refused";
			case BlenderJobOutcome::Failed:    return "failed";
			case BlenderJobOutcome::TimedOut:  return "timedOut";
			case BlenderJobOutcome::Cancelled: return "cancelled";
			case BlenderJobOutcome::Replaced:  return "replaced";
		}
		return "failed";
	}

	namespace Blender
	{

		std::vector<std::string> MakeBackgroundArguments(const std::filesystem::path& script, const std::filesystem::path& job)
		{
			return { "--background", "--factory-startup", "--disable-autoexec", "--offline-mode", "--python-exit-code", "1", "--python",
				FileSystem::ToUTF8(script), "--", FileSystem::ToUTF8(job) };
		}

		std::vector<std::string> MakeWindowArguments(const std::filesystem::path& blendFile, const std::filesystem::path& script, const std::filesystem::path& job)
		{
			// Blender reads its arguments in order: what holds for the file goes before it, the script needs it open.
			return { "--disable-autoexec", FileSystem::ToUTF8(blendFile), "--python", FileSystem::ToUTF8(script), "--", FileSystem::ToUTF8(job) };
		}

		std::filesystem::path GetUserResourcesDirectory()
		{
			if (const std::optional<std::filesystem::path> session = EditorSession::GetSessionDirectoryOverride())
				return *session / "Blender";
			const std::optional<std::filesystem::path> directory = Platform::FindUserDataDirectory("Strata");
			return directory ? *directory / "Blender" : std::filesystem::path();
		}

		std::optional<nlohmann::json> FindResult(std::string_view output)
		{
			std::string_view answer;
			ForEachLine(output, [&answer](std::string_view line)
			{
				if (line.starts_with(c_ResultPrefix))
					answer = line.substr(c_ResultPrefix.size());
			});
			if (answer.empty())
				return std::nullopt;
			nlohmann::json result = nlohmann::json::parse(answer, nullptr, false);
			return result.is_object() ? std::optional<nlohmann::json>(std::move(result)) : std::nullopt;
		}

		std::string FindFailure(std::string_view output)
		{
			// A traceback: "Traceback (most recent call last):", its indented frames, then the error at the left margin.
			std::string_view failure;
			std::string_view error;
			bool inTraceback = false;
			ForEachLine(output, [&](std::string_view line)
			{
				if (line.starts_with("Traceback (most recent call last)"))
				{
					inTraceback = true;
				}
				else if (inTraceback && !line.empty() && line.front() != ' ')
				{
					failure = line;
					inTraceback = false;
				}
				else if (line.starts_with("Error: ") || line.starts_with("Error   : "))
				{
					error = line;
				}
			});
			return std::string(failure.empty() ? error : failure);
		}

		std::optional<std::string> CheckFiles(const nlohmann::json& result)
		{
			if (result.is_object())
			{
				const nlohmann::json* file = JsonUtils::Find(result, "file");
				const nlohmann::json* bytes = JsonUtils::Find(result, "bytes");
				if (file && file->is_string() && bytes && bytes->is_number_integer())
				{
					const std::filesystem::path path = FileSystem::FromUTF8(file->get_ref<const std::string&>());
					std::error_code error;
					const uint64_t size = std::filesystem::file_size(path, error);
					if (error)
						return fmt::format("Blender did not write '{}'", FileSystem::ToUTF8(path.filename()));
					if (size != bytes->get<uint64_t>())
						return fmt::format("'{}' is not whole: {} of {} bytes", FileSystem::ToUTF8(path.filename()), size, bytes->get<uint64_t>());
				}
			}
			if (result.is_structured())
			{
				for (const nlohmann::json& child : result)
				{
					if (std::optional<std::string> problem = CheckFiles(child))
						return problem;
				}
			}
			return std::nullopt;
		}

	}

	struct BlenderJobs::Run
	{
		uint64_t ID = 0;
		BlenderJob Job;
		std::filesystem::path Folder;
		Process Blender;
		std::string Log;
		std::chrono::steady_clock::time_point StartTime;
		// Making the folder and the process takes longer than a frame of a running game may: an I/O thread does it. Until this
		// is complete, Folder, Blender, Job.Parameters and StartError are that thread's.
		JobHandle Starting;
		std::string StartError; // Why Blender did not start; empty when it did
		// Set once the process ended: its last output may still be on its way.
		std::optional<std::chrono::steady_clock::time_point> ExitTime;
	};

	BlenderJobs::BlenderJobs(std::filesystem::path userResources)
		: m_UserResources(std::move(userResources))
	{
	}

	BlenderJobs::~BlenderJobs()
	{
		if (!m_Run)
			return;
		JobSystem::Wait(m_Run->Starting);
		m_Run->Blender.Terminate();
		std::error_code error;
		std::filesystem::remove_all(m_Run->Folder, error);
	}

	uint64_t BlenderJobs::Submit(BlenderJob job)
	{
		std::vector<Entry> replaced;
		if (!job.Key.empty())
		{
			for (auto entry = m_Waiting.begin(); entry != m_Waiting.end();)
			{
				if (entry->Job.Key == job.Key && entry->Job.Script == job.Script)
				{
					replaced.push_back(std::move(*entry));
					entry = m_Waiting.erase(entry);
				}
				else
				{
					++entry;
				}
			}
		}
		const uint64_t id = m_NextID++;
		m_Waiting.push_back({ id, std::move(job) });
		// Told last: they may submit jobs themselves.
		for (const Entry& entry : replaced)
		{
			BlenderJobResult result;
			result.ID = entry.ID;
			result.Name = entry.Job.Name;
			result.Outcome = BlenderJobOutcome::Replaced;
			result.Message = "A newer job took its place";
			if (entry.Job.OnFinished)
				entry.Job.OnFinished(result);
		}
		return id;
	}

	void BlenderJobs::Start(Run& run, const std::filesystem::path& userResources)
	{
		const auto fail = [&run](std::string message)
		{
			run.StartError = std::move(message);
		};
		if (!FileSystem::IsRegularFile(run.Job.Script))
			return fail(fmt::format("Strata's script for Blender is missing: '{}'", FileSystem::ToUTF8(run.Job.Script)));
		// Of the person's alone: the clips read back from it go into the project.
		const std::filesystem::path parent = Platform::GetUserRuntimeDirectory("Strata");
		run.Folder = parent.empty() ? std::filesystem::path() : Platform::CreatePrivateDirectory(parent, "Blender-");
		if (run.Folder.empty())
			return fail("There is no folder for Blender's files: the per-user directory cannot be written");
		std::error_code error;
		std::filesystem::create_directories(userResources, error);
		if (userResources.empty() || error)
			return fail(fmt::format("Blender's settings folder '{}' cannot be made", FileSystem::ToUTF8(userResources)));

		FillInFolder(run.Job.Parameters, FileSystem::ToUTF8(run.Folder));
		const std::filesystem::path jobFile = run.Folder / "job.json";
		if (!FileSystem::WriteText(jobFile, JsonUtils::Dump(run.Job.Parameters)))
			return fail(fmt::format("'{}' cannot be written", FileSystem::ToUTF8(jobFile)));

		ProcessSpecification specification;
		specification.Executable = run.Job.Program;
		specification.Arguments = Blender::MakeBackgroundArguments(run.Job.Script, jobFile);
		specification.Environment = { { "BLENDER_USER_RESOURCES", FileSystem::ToUTF8(userResources) } };
		specification.TerminateTree = true;
		if (!run.Blender.Start(specification))
			return fail(run.Blender.GetLastError());
		ST_INFO("[Blender] {}", run.Job.Name);
	}

	void BlenderJobs::CollectOutput()
	{
		m_Run->Log += m_Run->Blender.TakeOutput();
		if (m_Run->Log.size() > c_MaxLogSize)
			m_Run->Log.erase(0, m_Run->Log.size() - c_MaxLogSize / 2);
	}

	BlenderJobResult BlenderJobs::MakeResult(BlenderJobOutcome outcome, std::string message)
	{
		BlenderJobResult result;
		result.ID = m_Run->ID;
		result.Name = m_Run->Job.Name;
		result.Outcome = outcome;
		result.Message = std::move(message);
		result.Folder = m_Run->Folder;
		result.LogTail = GetLogTail(m_Run->Log, c_LogTailLines);
		result.Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_Run->StartTime).count();
		return result;
	}

	void BlenderJobs::Finish(BlenderJobResult result)
	{
		// Taken out first: OnFinished may submit or cancel jobs.
		const Scope<Run> run = std::move(m_Run);
		m_Run.reset();
		if (result.Outcome == BlenderJobOutcome::Failed || result.Outcome == BlenderJobOutcome::TimedOut)
			ST_WARN("[Blender] {}: {}\n{}", result.Name, result.Message, result.LogTail);
		else
			ST_INFO("[Blender] {}: {} in {:.1f} s{}{}", result.Name, BlenderJobOutcomeToString(result.Outcome), result.Seconds, result.Message.empty() ? "" : ": ", result.Message);
		if (run->Job.OnFinished)
			run->Job.OnFinished(result);
		std::error_code error;
		if (!run->Folder.empty())
			std::filesystem::remove_all(run->Folder, error);
		if (error)
			ST_WARN("[Blender] '{}' cannot be removed: {}", FileSystem::ToUTF8(run->Folder), error.message());
	}

	void BlenderJobs::Update()
	{
		if (!m_Run)
		{
			if (m_Waiting.empty())
				return;
			m_Run = CreateScope<Run>();
			m_Run->ID = m_Waiting.front().ID;
			m_Run->Job = std::move(m_Waiting.front().Job);
			m_Waiting.pop_front();
			m_Run->StartTime = std::chrono::steady_clock::now();
			m_Run->Starting = JobSystem::SubmitIO([run = m_Run.get(), userResources = m_UserResources]()
			{
				try
				{
					Start(*run, userResources);
				}
				catch (const std::exception& exception)
				{
					run->StartError = exception.what();
				}
			});
		}
		if (!m_Run->Starting.IsComplete())
			return;
		if (!m_Run->StartError.empty())
		{
			Finish(MakeResult(BlenderJobOutcome::Failed, fmt::format("Blender did not start: {}", m_Run->StartError)));
			return;
		}

		CollectOutput();
		const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
		if (!m_Run->ExitTime)
		{
			if (m_Run->Blender.IsRunning())
			{
				if (now - m_Run->StartTime < m_Run->Job.TimeLimit)
					return;
				m_Run->Blender.Terminate();
				CollectOutput();
				Finish(MakeResult(BlenderJobOutcome::TimedOut, fmt::format("Blender did not finish within {:g} seconds and was ended",
					std::chrono::duration<double>(m_Run->Job.TimeLimit).count())));
				return;
			}
			m_Run->ExitTime = now;
		}
		if (!m_Run->Blender.IsOutputFinished() && now - *m_Run->ExitTime < c_OutputDrainLimit)
			return;
		CollectOutput();

		const int exitCode = m_Run->Blender.GetExitCode().value_or(-1);
		if (exitCode != 0)
		{
			const std::string failure = Blender::FindFailure(m_Run->Log);
			Finish(MakeResult(BlenderJobOutcome::Failed, fmt::format("Blender ended with an error (code {}){}{}", exitCode, failure.empty() ? "" : ": ", failure)));
			return;
		}
		// Blender also ends with 0 when it never ran the script: only the script's own answer counts.
		std::optional<nlohmann::json> answer = Blender::FindResult(m_Run->Log);
		if (!answer)
		{
			Finish(MakeResult(BlenderJobOutcome::Failed, "Blender ended without an answer from Strata's script"));
			return;
		}
		if (const nlohmann::json* refused = JsonUtils::Find(*answer, "refused"); refused && refused->is_string())
		{
			Finish(MakeResult(BlenderJobOutcome::Refused, refused->get<std::string>()));
			return;
		}
		if (const std::optional<std::string> problem = Blender::CheckFiles(*answer))
		{
			Finish(MakeResult(BlenderJobOutcome::Failed, *problem));
			return;
		}
		BlenderJobResult result = MakeResult(BlenderJobOutcome::Succeeded, {});
		result.Result = std::move(*answer);
		Finish(std::move(result));
	}

	bool BlenderJobs::Cancel(uint64_t id)
	{
		if (m_Run && m_Run->ID == id)
		{
			JobSystem::Wait(m_Run->Starting);
			m_Run->Blender.Terminate();
			CollectOutput();
			Finish(MakeResult(BlenderJobOutcome::Cancelled, "It was cancelled"));
			return true;
		}
		const auto entry = std::find_if(m_Waiting.begin(), m_Waiting.end(), [id](const Entry& waiting) { return waiting.ID == id; });
		if (entry == m_Waiting.end())
			return false;
		const Entry cancelled = std::move(*entry);
		m_Waiting.erase(entry);
		BlenderJobResult result;
		result.ID = cancelled.ID;
		result.Name = cancelled.Job.Name;
		result.Outcome = BlenderJobOutcome::Cancelled;
		result.Message = "It was cancelled";
		if (cancelled.Job.OnFinished)
			cancelled.Job.OnFinished(result);
		return true;
	}

	void BlenderJobs::CancelAll()
	{
		// The ones there are now: a job submitted by an OnFinished is about something else.
		std::vector<uint64_t> ids;
		for (const Entry& entry : m_Waiting)
			ids.push_back(entry.ID);
		if (m_Run)
			ids.push_back(m_Run->ID);
		for (const uint64_t id : ids)
			Cancel(id);
	}

	uint64_t BlenderJobs::GetRunningID() const
	{
		return m_Run ? m_Run->ID : 0;
	}

	std::string BlenderJobs::GetRunningName() const
	{
		return m_Run ? m_Run->Job.Name : std::string();
	}

	double BlenderJobs::GetRunningSeconds() const
	{
		return m_Run ? std::chrono::duration<double>(std::chrono::steady_clock::now() - m_Run->StartTime).count() : 0.0;
	}

}
