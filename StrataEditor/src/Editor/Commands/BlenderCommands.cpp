#include "Editor/Blender/BlenderBridge.h"
#include "Editor/Blender/BlenderJob.h"
#include "Editor/Blender/BlenderProgram.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/ModelClipEdit.h"
#include "Editor/ModelClipHistory.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Reflection/PropertyJson.h>

#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The person's Blender (Editor/Blender): which one Strata uses, and choosing it; a model's clips on their way there and back
// (BlenderBridge).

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

		nlohmann::json DescribeBlender(EditorContext& context, AssetHandle model = UUID::Null())
		{
			const BlenderPrograms& programs = context.GetBlenderPrograms();
			const BlenderJobs& jobs = context.GetBlenderJobs();
			nlohmann::json found = nlohmann::json::array();
			for (const BlenderInstallation& installation : programs.GetFound())
				found.push_back(DescribeInstallation(installation));
			const std::optional<BlenderInstallation> program = programs.GetProgram();
			nlohmann::json described = {
				{ "blender", program ? DescribeInstallation(*program) : nlohmann::json(nullptr) },
				{ "source", BlenderSourceToString(programs.GetSource()) },
				{ "userProgram", programs.GetUserProgram() },
				{ "found", std::move(found) },
				{ "oldestVersion", fmt::format("{}.{}", Blender::c_OldestVersion.Major, Blender::c_OldestVersion.Minor) },
				{ "running", jobs.GetRunningID() == 0 ? nlohmann::json(nullptr)
					: nlohmann::json { { "name", jobs.GetRunningName() }, { "seconds", jobs.GetRunningSeconds() } } },
				{ "waiting", jobs.GetWaitingCount() } };
			if (model.IsValid())
				described["model"] = context.GetBlenderBridge().Describe(context, model);
			return described;
		}

		nlohmann::json EnumSchema(const char* description, std::initializer_list<const char*> values)
		{
			return { { "type", "string" }, { "enum", std::vector<std::string>(values.begin(), values.end()) }, { "description", description } };
		}

		nlohmann::json StringListSchema(const char* description)
		{
			return { { "type", "array" }, { "items", { { "type", "string" } } }, { "description", description } };
		}

		// The model whose clips a command is about: the asset itself, or the model one of its clips belongs to (`outClip`: that clip's
		// key).
		AssetHandle ReadModel(EditorContext& context, CommandArguments& arguments, std::string* outClip = nullptr)
		{
			const AssetHandle asset = ResolveAsset(context, arguments, "asset", AssetType::None);
			const EditorAssetManager* assets = context.GetAssetManager();
			if (!arguments.IsValid() || !assets)
				return UUID::Null();
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(asset);
			const AssetHandle model = metadata && metadata->IsSubAsset() ? metadata->Parent : asset;
			if (assets->GetAssetType(model) != AssetType::Model)
			{
				arguments.SetError("Parameter 'asset' must name a model or one of its clips");
				return UUID::Null();
			}
			if (outClip && metadata && metadata->Type == AssetType::AnimationClip && metadata->SubAssetKey.starts_with(ModelClipFile::c_SubAssetPrefix))
				*outClip = metadata->SubAssetKey.substr(ModelClipFile::c_SubAssetPrefix.size());
			return model;
		}

		// A clip of the model, by its name, its key or its handle; its key. Sets the arguments' error when there is none.
		std::string FindClipKey(EditorContext& context, CommandArguments& arguments, AssetHandle model, const std::string& name, std::string_view parameter)
		{
			const EditorAssetManager& assets = *context.GetAssetManager();
			std::string byKey;
			for (AssetHandle subAsset : assets.GetImportInfo(model).SubAssets)
			{
				const std::optional<AssetMetadata> metadata = assets.GetMetadata(subAsset);
				if (!metadata || metadata->Type != AssetType::AnimationClip || !metadata->SubAssetKey.starts_with(ModelClipFile::c_SubAssetPrefix))
					continue;
				const std::string key = metadata->SubAssetKey.substr(ModelClipFile::c_SubAssetPrefix.size());
				if (metadata->Name == name || UUIDToJson(subAsset) == name)
					return key;
				if (key == name)
					byKey = key;
			}
			if (byKey.empty())
				arguments.SetError(fmt::format("Parameter '{}': the model has no clip '{}'", parameter, name));
			return byKey;
		}

		// A frame or time in a clip, when it is given; sets the arguments' error for what is none.
		std::optional<double> ReadPlace(CommandArguments& arguments, const nlohmann::json& parameters, const char* name)
		{
			if (!arguments.Has(name))
				return std::nullopt;
			const nlohmann::json* value = JsonUtils::Find(parameters, name);
			if (value && value->is_number() && std::isfinite(value->get<double>()) && value->get<double>() >= 0.0)
				return value->get<double>();
			arguments.SetError(fmt::format("Parameter '{}' must be a number, 0 or more", name));
			return std::nullopt;
		}

		// Runs the handler once the model it is about was imported: while a project opens for the first time, its models are not yet.
		EditorCommandHandler AfterModelImport(EditorCommandHandler handler)
		{
			return [handler = std::move(handler)](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				const auto isWaiting = [](const EditorContext& context, AssetHandle model)
				{
					const EditorAssetManager* assets = context.GetAssetManager();
					return assets && !assets->GetImportRecord(model) && (assets->IsImportPending(model) || assets->HasPendingImports());
				};
				CommandArguments arguments(parameters);
				const AssetHandle model = ReadModel(context, arguments);
				if (!arguments.IsValid() || !isWaiting(context, model))
					return handler(context, parameters);
				return EditorCommandResult::Defer([handler, isWaiting, model, parameters = nlohmann::json(parameters)](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					if (isWaiting(context, model))
						return std::nullopt;
					return handler(context, parameters);
				});
			};
		}

		// Answers once the bridge did what it was asked, whoever else waits for it.
		EditorCommandResult AnswerWhenDone(Ref<BlenderTask> task)
		{
			if (task->Result)
				return std::move(*task->Result);
			return EditorCommandResult::Defer([task = std::move(task)](EditorContext&) -> std::optional<EditorCommandResult>
			{
				return std::move(task->Result);
			});
		}

		// Answers once the search under way, and one that follows it because the choice changed, ended.
		EditorCommandResult AnswerAfterSearch(AssetHandle model = UUID::Null())
		{
			return EditorCommandResult::Defer([model](EditorContext& context) -> std::optional<EditorCommandResult>
			{
				if (context.GetBlenderPrograms().IsSearching())
					return std::nullopt;
				return EditorCommandResult::Ok(DescribeBlender(context, model));
			});
		}

	}

	// blender.edit and blender.newClip are Session commands though they make the .blend and note its link and frame rate beside the
	// model: they open a program for the person, which a replay of the journal must never do, and what they write says nothing new
	// about the clips (it is made from the model and its clips, and made again whenever it is not there). Clips change only through
	// blender.sync, blender.restore, blender.link and the saves the bridge takes.
	void RegisterBlenderCommands(EditorCommandRegistry& registry)
	{
		registry.Register(MayDefer({ "blender.restore",
			"Puts an earlier version of a clip from Blender back, in one undo step: the one before the present one, or `version` steps back. Before a "
			"clip's first version from Blender comes the one of the model's own file, when it has the clip. The present "
			"version is declined: the next save in Blender does not bring it back, a further change of the clip there does. The last ten versions of "
			"a model's clips are kept on this machine (.strata), so a clone of the project starts without any. Answers once the clips are imported, so editor.batch refuses it. Returns what clip.rename returns.",
			ObjectSchema({ { "clip", AssetSchema("The animation clip (origin Blender in animation.info)") },
				{ "version", IntegerSchema("How many versions back (default 1, the one before)", 1, static_cast<int64_t>(ModelClipHistory::c_MaxVersions)) } }, { "clip" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const ModelClipEdit::Target target = ModelClipEdit::ReadTarget(context, arguments, "clip");
				const int64_t version = arguments.GetInt("version", 1, 1, static_cast<int64_t>(ModelClipHistory::c_MaxVersions));
				if (!arguments.IsValid())
					return arguments.Fail();
				return ModelClipEdit::Run(context, target.Model, fmt::format("Go Back to an Earlier {}", target.Name),
					[target, version, folder = ModelClipEdit::GetLocalDirectory(context, target.Model) / ModelClipHistory::c_Folder](ModelClipFile& file,
						std::span<const ModelOwnClip> own, std::string& outError)
					{
						const ModelClip* present = file.Find(target.Key);
						if (!present || present->Origin != ModelClipOrigin::Blender)
						{
							outError = fmt::format("{} has no version from Blender now: undo brings one back", target.Name);
							return false;
						}
						const std::vector<ModelClip> earlier = ModelClipHistory(folder).FindEarlier(*present);
						if (static_cast<size_t>(version) > earlier.size())
						{
							// Before the first one there is the model's own; not when older ones were let go in between.
							const bool isOwn = std::any_of(own.begin(), own.end(), [&target](const ModelOwnClip& clip) { return clip.Key == target.Key; });
							if (isOwn && static_cast<size_t>(version) == earlier.size() + 1 && version < static_cast<int64_t>(ModelClipHistory::c_MaxVersions))
								return file.Remove(target.Key, own, &outError);
							outError = earlier.empty() ? fmt::format("No earlier version of {} is kept on this machine", target.Name)
								: fmt::format("Only {} earlier version{} of {} {} kept on this machine", earlier.size(), earlier.size() == 1 ? "" : "s", target.Name,
									earlier.size() == 1 ? "is" : "are");
							return false;
						}
						return file.GoBack(earlier[static_cast<size_t>(version) - 1]);
					},
					[target](EditorContext& context) { return ModelClipEdit::DescribeTarget(context, target); });
			} }));

		const nlohmann::json asset = AssetSchema("The model, or one of its clips");
		registry.Register(MayDefer({ "blender.edit",
			"Opens the person's Blender on a character, in Pose Mode on a clip and frame, to change its animation. The first time it makes "
			"<model>.blend beside the model (its clips, leg controls); a file linked with blender.link is opened as it is. A Blender window that "
			"already shows the file changes to the clip instead. From then on every save in that window reaches the project by itself "
			"(preference section Blender, TakeEverySave). Needs Blender (blender.status) and a glTF model with bones. For a mirrored or "
			"drafted clip, which follows another one, it fails unless detach is true. Without a person at the screen, pass open false: only "
			"the file is made. Answers when Blender shows the clip, which can take a minute the first time. Returns { model, blend, made (the file is "
			"new), opened (newWindow, openWindow or null), clip }.",
			ObjectSchema({ { "asset", asset }, { "clip", StringSchema("The clip to show, by its name, key or handle (default: the asset when it is a clip)") },
				{ "frame", NumberSchema("The frame to show, counted from the clip's first one") }, { "time", NumberSchema("The time to show in seconds, instead of frame") },
				{ "open", BoolSchema("Open Blender's window (default true); false only makes the file") },
				{ "detach", BoolSchema("Let a mirrored or drafted clip become one of its own, which no longer follows its source, from the first save in the window on; not with open false (default false)") } }, { "asset" }),
			AfterModelImport([](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				BlenderBridge::EditRequest request;
				request.Model = ReadModel(context, arguments, &request.Clip);
				if (const std::string clip = arguments.GetString("clip", ""); !clip.empty() && arguments.IsValid())
					request.Clip = FindClipKey(context, arguments, request.Model, clip, "clip");
				for (const auto& [name, target] : { std::pair("frame", &request.Frame), std::pair("time", &request.Seconds) })
					*target = ReadPlace(arguments, parameters, name);
				if (request.Frame && request.Seconds)
					arguments.SetError("Give frame or time, not both");
				if ((request.Frame || request.Seconds) && request.Clip.empty())
					arguments.SetError("frame and time need a clip");
				request.Open = arguments.GetBool("open", true);
				request.Detach = arguments.GetBool("detach", false);
				if (request.Detach && !request.Open)
					arguments.SetError("A clip becomes one of its own in Blender's window: detach does not go with open false");
				if (!arguments.IsValid())
					return arguments.Fail();
				return AnswerWhenDone(context.GetBlenderBridge().Edit(context, std::move(request)));
			}), EditorCommandKind::Session, EditorCommandResults::Session, true }));

		registry.Register(MayDefer({ "blender.newClip",
			"Opens Blender on a new clip for a character: it starts and ends in one pose, and the person poses what comes between. The clip is in the "
			"project from the first save on, with the mirrored one when asked for. Everything else is as in blender.edit, which returns the same.",
			ObjectSchema({ { "asset", asset }, { "name", StringSchema("The clip's name, one the model does not have yet, e.g. StrafeLeft") },
				{ "use", EnumSchema("What it is for (kept with the clip for the graph)", { "stepLeft", "stepRight", "forward", "backward", "loop", "once" }) },
				{ "from", StringSchema("The clip whose first pose it starts and ends with, by its name, key or handle (default: the skeleton's rest pose)") },
				{ "time", NumberSchema("The pose of from at this time in seconds, instead of its first one") },
				{ "mirror", StringSchema("Also make the mirrored clip, by this name, e.g. StrafeRight: it follows every change") },
				{ "frames", IntegerSchema("Its length in frames (default: a second, two thirds of one for the four uses that step)", 1, 10000) } }, { "asset", "name" }),
			AfterModelImport([](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				BlenderBridge::EditRequest request;
				BlenderBridge::NewClip create;
				request.Model = ReadModel(context, arguments);
				create.Name = arguments.GetString("name");
				create.Use = arguments.GetString("use", "");
				create.Mirror = arguments.GetString("mirror", "");
				create.Frames = static_cast<uint32_t>(arguments.GetInt("frames", 0, 1, 10000));
				if (const std::string from = arguments.GetString("from", ""); !from.empty() && arguments.IsValid())
					create.From = FindClipKey(context, arguments, request.Model, from, "from");
				if (const std::optional<double> seconds = ReadPlace(arguments, parameters, "time"))
				{
					create.Seconds = *seconds;
					if (create.From.empty())
						arguments.SetError("time needs from, the clip it is a time of");
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				request.Create = std::move(create);
				return AnswerWhenDone(context.GetBlenderBridge().Edit(context, std::move(request)));
			}), EditorCommandKind::Session, EditorCommandResults::Session, true }));

		registry.Register(MayDefer({ "blender.link",
			"Makes a .blend of the person's own the Blender file of a model (\"\": none any more), in one undo step. Blender reads it first: a file "
			"whose skeleton is not the model's is refused, with the bones that differ. Strata never writes the file and takes nothing yet: clips that "
			"are new or differ from the model's are listed in waiting; blender.sync with their names brings them in. Later saves from a window that "
			"blender.edit opened reach the project by themselves. The link is relative, so it holds on every machine; one to another drive, or by way of the top of the "
			"project's, only on this one, and is no undo step. Returns { model, blend, own, windowOpen, changed, problem, waiting [{clip, name, new, small, degrees}], "
			"wholeObject, missing, undoable }.",
			ObjectSchema({ { "asset", asset }, { "blend", StringSchema("The file's whole path, or one relative to the model's folder; \"\" to unlink") } }, { "asset", "blend" }),
			AfterModelImport([](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				BlenderBridge::SyncRequest request;
				request.Model = ReadModel(context, arguments);
				const std::string blend = arguments.GetString("blend");
				if (!arguments.IsValid())
					return arguments.Fail();
				const std::filesystem::path folder = context.GetAssetManager()->GetAbsolutePath(request.Model).parent_path();
				request.Link = blend.empty() ? std::string() : FileSystem::ToUTF8((folder / FileSystem::FromUTF8(blend)).lexically_normal());
				return AnswerWhenDone(context.GetBlenderBridge().Sync(context, std::move(request)));
			}) }));

		registry.Register(MayDefer({ "blender.sync",
			"Brings in what changed in a model's Blender file. Saves from a window blender.edit opened are taken without it; it is for files that were "
			"changed otherwise, and for clips that wait. Without more it takes new clips and a single changed one; when several of the model's clips "
			"would be replaced they are listed in waiting, for you to name in clips ([\"*\"]: all). leave settles what the file has otherwise: waiting "
			"clips stay as they are until they change in Blender again, missing ones stay, and nothing more is said of actions of wholeObject and of clips "
			"blender.newClip asked for that no save brought. When the file runs at another frame rate than the clips it fails until rate says what to do. No undo step, as a save in "
			"Blender is none: blender.restore puts an earlier version back. A clip whose action is gone from the file is kept. Returns { model, blend, "
			"own, windowOpen, changed, problem, waiting [{clip, name, new, small, degrees}], wholeObject (actions that move the object, not its bones), "
			"missing } and, after taking, added, changed, renamed, problems and text.",
			ObjectSchema({ { "asset", asset }, { "clips", StringListSchema("Clips to take, by name or key as waiting lists them; [\"*\"] for every one that changed") },
				{ "leave", StringListSchema("Names or keys from waiting, missing or wholeObject to leave as they are") },
				{ "rate", EnumSchema("When the file's frame rate changed: keep the clips' speed, or use the file's new one", { "keep", "use" }) } }, { "asset" }),
			AfterModelImport([](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				BlenderBridge::SyncRequest request;
				request.Model = ReadModel(context, arguments);
				request.Clips = arguments.GetStringArray("clips");
				request.Leave = arguments.GetStringArray("leave");
				if (const std::string rate = arguments.GetString("rate", ""); !rate.empty())
					request.KeepSpeed = rate == "keep";
				if (!request.Leave.empty() && (!request.Clips.empty() || request.KeepSpeed))
					arguments.SetError("leave stands alone: call blender.sync again for clips or rate");
				if (std::erase(request.Clips, "*") > 0)
				{
					request.All = true;
					request.Clips.clear();
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				return AnswerWhenDone(context.GetBlenderBridge().Sync(context, std::move(request)));
			}) }));

		registry.Register(MayDefer({ "blender.status",
			"The person's Blender, which makes and changes animations of the project's characters: blender (the one Strata uses: program, "
			"version, usable, problem: why it cannot be used, warning; null when none was found), source (environment: STRATA_BLENDER, user: "
			"blender.setProgram, found: the newest one on this machine, none), userProgram, found (every Blender on this machine, usable ones "
			"and the newest first), oldestVersion Strata works with, running ({name, seconds} of Strata's script that runs in Blender now, "
			"null) and waiting (how many wait behind it). The first call looks for them, which takes a moment (each one is asked for its "
			"version); search looks again. Works without a project. With asset it also returns model: { model, blend (its Blender file, null without "
			"one), own (a linked file of the person's), windowOpen, changed (the file differs from what was taken), problem, waiting, wholeObject, "
			"missing (see blender.sync), unavailable (why the model cannot be edited in Blender, null) and notes ([{id, text, actions [{label, command, "
			"parameters}]}]: what the person sees in its Asset tab, such as new clips nothing uses yet) }.",
			ObjectSchema({ { "asset", asset }, { "search", BoolSchema("Look again, for a Blender installed since (default false)") } }),
			[](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				CommandArguments arguments(parameters);
				const bool search = arguments.GetBool("search", false);
				const AssetHandle model = arguments.Has("asset") ? ReadModel(context, arguments) : UUID::Null();
				if (!arguments.IsValid())
					return arguments.Fail();
				BlenderPrograms& programs = context.GetBlenderPrograms();
				if (search || !programs.HasSearched())
					programs.Search();
				if (programs.IsSearching())
					return AnswerAfterSearch(model);
				return EditorCommandResult::Ok(DescribeBlender(context, model));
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
