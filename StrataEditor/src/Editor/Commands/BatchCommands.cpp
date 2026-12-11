#include "Editor/CommandUtils.h"
#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/UndoStack.h"

#include <nlohmann/json.hpp>

#include <string>
#include <utility>

// editor.batch: several commands in one call and one undo step.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		// More steps than this are refused: a batch runs within one frame.
		constexpr size_t c_MaxBatchSteps = 1000;

		nlohmann::json DescribeStepError(const EditorCommandResult& result)
		{
			return { { "kind", EditorCommandErrorToString(result.ErrorKind) }, { "message", result.Error } };
		}

		// The error data of a batch refused before it ran, because of a step it cannot run (unknown, a batch, one that takes frames).
		nlohmann::json DescribeRefusedStep(size_t index, const std::string& name)
		{
			return { { "step", index }, { "command", name }, { "kind", EditorCommandErrorToString(EditorCommandError::InvalidParameters) } };
		}

		// The error data of a batch that failed at a step: the step's index and command, its own parameter schema when its
		// parameters were invalid (the batch's schema would not help correct them), and the step's own error data.
		nlohmann::json DescribeFailedStep(size_t index, const std::string& name, const EditorCommandResult& result, const EditorCommandRegistry& registry)
		{
			nlohmann::json data = { { "step", index }, { "command", name }, { "kind", EditorCommandErrorToString(result.ErrorKind) } };
			if (result.ErrorKind == EditorCommandError::InvalidParameters)
			{
				if (const EditorCommand* command = registry.Find(name))
					data["parameters"] = command->Parameters;
			}
			if (!result.ErrorData.is_null())
				data["data"] = result.ErrorData;
			return data;
		}

	}

	void RegisterBatchCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "editor.batch",
			"Runs several commands in this frame, one after another, as one undo step: steps [{command, parameters?, bind?, expect?}] as a command "
			"script writes them (bind names values of a step's result, {\"crate\": \"/id\"}, and later parameters use them as {\"$ref\": \"crate\"} or "
			"{\"$ref\": \"crate\", \"pointer\": \"/entities/0\"}; expect checks a result like a failure). At most 1,000 steps; commands that can take "
			"frames (loads, builds, imports, captures, saves, play.step, input with wait: MayDefer) and editor.batch itself are refused before anything runs. "
			"atomic (default true): a failed step undoes the steps before it, records no undo step and fails the batch naming the step's index "
			"(the error's data: {step, command, kind, parameters: the step command's own schema when its parameters were invalid, data: the "
			"step's own error data}; a step refused before anything runs gives {step, command, kind}); "
			"atomic false runs every step and keeps what succeeded. Returns {steps: [{command, result} or {command, error: {kind, message}}], "
			"bindings}.",
			ObjectSchema({ { "steps", { { "type", "array" }, { "items", { { "type", "object" } } }, { "minItems", 1 }, { "maxItems", c_MaxBatchSteps },
					{ "description", "The commands: [{command, parameters?, bind?, expect?}]" } } },
				{ "atomic", BoolSchema("Undo every step when one fails (default true)") } }, { "steps" }),
			[&registry](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const bool atomic = arguments.GetBool("atomic", true);
				if (!arguments.IsValid())
					return arguments.Fail();
				const nlohmann::json& steps = parameters["steps"];
				if (!steps.is_array() || steps.empty())
					return EditorCommandResult::InvalidParameters("Parameter 'steps': give at least one step [{command, parameters?}]");
				if (steps.size() > c_MaxBatchSteps)
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'steps': at most {} steps, not {}", c_MaxBatchSteps, steps.size()));
				std::string error;
				const Scope<EditorCommandScript> script = EditorCommandScript::FromJson(steps, &error);
				if (!script)
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'steps': {}", error));
				// Every step must finish within this frame: what cannot is refused before anything runs, with the step's index and
				// command as error data, as a step that fails while running gives them.
				for (size_t index = 0; index < script->GetStepCount(); index++)
				{
					const std::string& name = script->GetStep(index).Command;
					auto refuse = [index, &name](std::string message)
					{
						return EditorCommandResult::Fail(std::move(message), DescribeRefusedStep(index, name), EditorCommandError::InvalidParameters);
					};
					const EditorCommand* command = registry.Find(name);
					if (!command)
						return refuse(fmt::format("Step {}: unknown command '{}' (editor.commands lists them)", index, name));
					if (command->Name == "editor.batch")
						return refuse(fmt::format("Step {}: a batch cannot run another batch", index));
					if (script->GetStep(index).Until)
					{
						return refuse(fmt::format("Step {}: \"until\" repeats a query over frames, which a batch cannot wait for: run it on its own",
							index));
					}
					if (command->MayDefer)
					{
						return refuse(fmt::format("Step {}: {} can take frames (it loads, builds, waits or captures), which a batch cannot wait for: run "
							"it on its own", index, name));
					}
				}

				UndoStack& undo = context.GetUndoStack();
				if (!undo.BeginGroup(fmt::format("Batch of {} {}", script->GetStepCount(), script->GetStepCount() == 1 ? "command" : "commands")))
					return EditorCommandResult::Fail("Another batch is running");
				nlohmann::json results = nlohmann::json::array();
				bool runningCopy = false;
				for (size_t index = 0; index < script->GetStepCount(); index++)
				{
					const EditorCommandResult result = script->RunStepNow(index, context, registry);
					const std::string& name = script->GetStep(index).Command;
					runningCopy = runningCopy || result.RunningCopy;
					if (result.Success)
					{
						results.push_back({ { "command", name }, { "result", result.Value } });
						continue;
					}
					results.push_back({ { "command", name }, { "error", DescribeStepError(result) } });
					if (atomic)
					{
						// The steps before it go, as if the batch had not run.
						std::string undoError;
						const bool reverted = undo.CancelGroup(&undoError);
						return EditorCommandResult::Fail(fmt::format("Step {} ({}) failed: {}{}", index, name, result.Error,
							reverted ? std::string(" (the steps before it were undone)") : fmt::format(" (undoing the steps before it failed: {})", undoError)),
							DescribeFailedStep(index, name, result, registry),
							result.ErrorKind == EditorCommandError::InvalidParameters ? EditorCommandError::InvalidParameters : EditorCommandError::Failed);
					}
				}
				undo.EndGroup();
				nlohmann::json bindings = nlohmann::json::object();
				for (const auto& [name, value] : script->GetBindings())
					bindings[name] = value;
				nlohmann::json value = { { "steps", std::move(results) }, { "bindings", std::move(bindings) } };
				EditorCommandResult answer = EditorCommandResult::Ok(std::move(value));
				if (runningCopy)
				{
					answer.Value["warning"] = "Steps changed the running copy of the playing scene: play.stop discards those changes";
					answer.RunningCopy = true;
				}
				return answer;
			}, EditorCommandKind::Edit });
	}

}
