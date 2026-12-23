#include "Editor/Blender/BlenderJob.h"
#include "Editor/Blender/BlenderProgram.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>

#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <atomic>
#include <optional>
#include <string>
#include <utility>

// The person's Blender (Editor/Blender): which one Strata uses, and choosing it.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		nlohmann::json TextOrNull(const std::string& text)
		{
			return text.empty() ? nlohmann::json(nullptr) : nlohmann::json(text);
		}

		nlohmann::json DescribeInstallation(const BlenderInstallation& installation)
		{
			return {
				{ "program", FileSystem::ToUTF8(installation.Program) },
				{ "version", installation.Version ? nlohmann::json(Blender::ToString(*installation.Version)) : nlohmann::json(nullptr) },
				{ "usable", installation.IsUsable() },
				{ "problem", TextOrNull(installation.Problem) },
				{ "warning", TextOrNull(installation.Warning) } };
		}

		nlohmann::json DescribeBlender(const EditorContext& context)
		{
			const BlenderPrograms& programs = context.GetBlenderPrograms();
			const BlenderJobs& jobs = context.GetBlenderJobs();
			nlohmann::json found = nlohmann::json::array();
			for (const BlenderInstallation& installation : programs.GetFound())
				found.push_back(DescribeInstallation(installation));
			const std::optional<BlenderInstallation> program = programs.GetProgram();
			return {
				{ "blender", program ? DescribeInstallation(*program) : nlohmann::json(nullptr) },
				{ "source", BlenderSourceToString(programs.GetSource()) },
				{ "userProgram", programs.GetUserProgram() },
				{ "found", std::move(found) },
				{ "oldestVersion", fmt::format("{}.{}", Blender::c_OldestVersion.Major, Blender::c_OldestVersion.Minor) },
				{ "running", jobs.GetRunningID() == 0 ? nlohmann::json(nullptr)
					: nlohmann::json { { "name", jobs.GetRunningName() }, { "seconds", jobs.GetRunningSeconds() } } },
				{ "waiting", jobs.GetWaitingCount() } };
		}

		// Answers once the search under way, and one that follows it because the choice changed, ended.
		EditorCommandResult AnswerAfterSearch()
		{
			return EditorCommandResult::Defer([](EditorContext& context) -> std::optional<EditorCommandResult>
			{
				if (context.GetBlenderPrograms().IsSearching())
					return std::nullopt;
				return EditorCommandResult::Ok(DescribeBlender(context));
			});
		}

	}

	void RegisterBlenderCommands(EditorCommandRegistry& registry)
	{
		registry.Register(MayDefer({ "blender.status",
			"The person's Blender, which makes and changes animations of the project's characters: blender (the one Strata uses: program, "
			"version, usable, problem: why it cannot be used, warning; null when none was found), source (environment: STRATA_BLENDER, user: "
			"blender.setProgram, found: the newest one on this machine, none), userProgram, found (every Blender on this machine, usable ones "
			"and the newest first), oldestVersion Strata works with, running ({name, seconds} of Strata's script that runs in Blender now, "
			"null) and waiting (how many wait behind it). The first call looks for them, which takes a moment (each one is asked for its "
			"version); search looks again. Works without a project.",
			ObjectSchema({ { "search", BoolSchema("Look again, for a Blender installed since (default false)") } }),
			[](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				CommandArguments arguments(parameters);
				const bool search = arguments.GetBool("search", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				BlenderPrograms& programs = context.GetBlenderPrograms();
				if (search || !programs.HasSearched())
					programs.Search();
				if (programs.IsSearching())
					return AnswerAfterSearch();
				return EditorCommandResult::Ok(DescribeBlender(context));
			}, EditorCommandKind::Query, EditorCommandResults::Session }));

		registry.Register(MayDefer({ "blender.setProgram",
			"Sets which Blender Strata uses, in the person's preferences (they hold for every project; no undo step): the whole path of "
			"blender.exe, of Blender.app, or of the folder that holds it, or \"\" for the newest one found on this machine. The program is run "
			"once for its version first: one that is not there, is no Blender or is older than blender.status's oldestVersion is refused and nothing changes. "
			"STRATA_BLENDER wins over it. Works without a project. Returns what blender.status returns.",
			ObjectSchema({ { "program", StringSchema("Blender's path, or \"\" for the newest one found") } }, { "program" }),
			[](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				CommandArguments arguments(parameters);
				const std::string program = Blender::CleanProgram(arguments.GetString("program"));
				if (!arguments.IsValid())
					return arguments.Fail();
				if (program.empty())
				{
					std::string error;
					if (!context.GetBlenderPrograms().SetUserProgram(program, &error))
						return EditorCommandResult::Fail(error);
					context.GetBlenderPrograms().Search();
					return AnswerAfterSearch();
				}
				const std::filesystem::path path = FileSystem::FromUTF8(program);
				if (!Blender::IsLastingProgram(path))
				{
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'program': '{}' is only part of a path: it holds for every "
						"project, so name the whole path", program));
				}
				std::string problem;
				const std::optional<std::filesystem::path> resolved = Blender::ResolveProgram(path, &problem);
				if (!resolved)
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'program': {}", problem));

				struct Inspection
				{
					std::atomic<bool> Done = false;
					BlenderInstallation Result;
				};
				const Ref<Inspection> inspection = CreateRef<Inspection>();
				JobSystem::SubmitIO([inspection, machine = context.GetBlenderPrograms().GetMachine(), cancelled = context.GetBlenderPrograms().GetCancelled(),
					file = *resolved]()
				{
					inspection->Result = machine->Inspect(file, *cancelled);
					inspection->Done.store(true, std::memory_order_release);
				});
				return EditorCommandResult::Defer([inspection, program, set = false](EditorContext& pollContext) mutable -> std::optional<EditorCommandResult>
				{
					BlenderPrograms& programs = pollContext.GetBlenderPrograms();
					if (!set)
					{
						if (!inspection->Done.load(std::memory_order_acquire))
							return std::nullopt;
						if (!inspection->Result.IsUsable())
						{
							const std::string version = inspection->Result.Version ? fmt::format(" is Blender {}", Blender::ToString(*inspection->Result.Version)) : std::string();
							return EditorCommandResult::Fail(fmt::format("'{}'{}: {}", FileSystem::ToUTF8(inspection->Result.Program), version, inspection->Result.Problem));
						}
						std::string error;
						if (!programs.SetUserProgram(program, &error))
							return EditorCommandResult::Fail(error);
						set = true;
						programs.Search();
						return std::nullopt;
					}
					if (programs.IsSearching())
						return std::nullopt;
					return EditorCommandResult::Ok(DescribeBlender(pollContext));
				});
			}, EditorCommandKind::Session }));
	}

}
