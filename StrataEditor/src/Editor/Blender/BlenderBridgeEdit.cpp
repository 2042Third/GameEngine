#include "Editor/Blender/BlenderBridge.h"

#include "Editor/Blender/BlenderBridgeParts.h"

#include <Strata/Asset/GltfImporter.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Platform.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/PropertyJson.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr std::chrono::seconds c_StartLimit { 180 };  // Blender's first start on a machine takes long
		constexpr std::chrono::seconds c_AnswerLimit { 30 };

		// What Blender shows for a request, by the name the person knows it by.
		std::string DescribeShown(const EditorAssetManager& assets, const BlenderBridge::EditRequest& request)
		{
			if (request.Create)
				return request.Create->Name;
			return GetModelName(assets, request.Clip.empty() ? request.Model : GetClipHandle(request.Model, request.Clip));
		}

	}

	std::string BlenderBridge::DescribeUnavailable(const EditorContext& context, AssetHandle model)
	{
		const EditorAssetManager* assets = context.GetAssetManager();
		if (!assets || !context.GetProject() || !assets->GetCompanion(model, ModelClipFile::c_Extension))
			return "Only glTF models (.glb, .gltf) can be animated in Blender from here";
		const std::optional<nlohmann::json> record = assets->GetImportRecord(model);
		if (!record)
			return "The model is not imported yet";
		if (ModelClipEdit::CountClipsAlone(*assets, model) > 0)
			return "This file holds only animations: open the character they were made for instead";
		if (!GltfImporter::HasBones(*record))
			return "This model has no bones: its animation moves whole objects, and there is nothing to pose";
		return {};
	}

	Ref<BlenderTask> BlenderBridge::Edit(EditorContext& context, EditRequest request)
	{
		Ref<BlenderTask> task = MakeTask("Opening Blender...");
		if (const std::string reason = DescribeUnavailable(context, request.Model); !reason.empty())
		{
			Finish(task, EditorCommandResult::Fail(reason));
			return task;
		}
		Model& model = Ensure(context, request.Model);
		Scope<EditWork> work = CreateScope<EditWork>();
		work->Request = std::move(request);
		work->Task = task;
		model.NextEdits.push_back(std::move(work));
		model.Dirty = true;
		return task;
	}

	void BlenderBridge::UpdateEdit(EditorContext& context, Model& model)
	{
		if (!model.Editing)
		{
			// What was undone or changed a moment ago comes first: it may link another file, or none.
			if (model.NextEdits.empty() || model.Syncing || !FollowImport(context, model))
				return;
			model.Editing = std::move(model.NextEdits.front());
			model.NextEdits.pop_front();
			model.Dirty = true;
		}
		EditWork& work = *model.Editing;
		EditorAssetManager& assets = *context.GetAssetManager();
		const std::string name = GetModelName(assets, model.Handle);
		auto end = [&](EditorCommandResult result)
		{
			// The command says why it failed; that Blender opens is no longer true then.
			if (!result.Success && work.Notification != 0)
				context.GetNotifications().Dismiss(work.Notification);
			Finish(work.Task, std::move(result));
			model.Editing.reset();
			model.Dirty = true;
		};
		if (work.Notification != 0)
			context.GetNotifications().KeepAlive(work.Notification); // Blender takes longer to start than a toast shows
		auto fail = [&](std::string error, EditorCommandError kind = EditorCommandError::Failed) { end(EditorCommandResult::Fail(std::move(error), kind)); };

		const auto forgetPlan = [&]()
		{
			if (std::erase_if(model.State.Planned, [&work](const BlenderPlannedClip& clip) { return clip.Key == work.NewKey; }) > 0)
				SaveState(model);
		};

		switch (work.At)
		{
			case EditWork::Phase::Program:
			{
				std::string error;
				const std::optional<std::filesystem::path> program = FindProgram(context, error);
				if (!program)
					return;
				if (program->empty())
					return fail(error);
				if (model.Private.empty())
					return fail("This system has no folder of your own where Strata and Blender could leave messages for each other");
				work.Program = *program;
				work.Blend = model.IsLinked() ? model.Blend : model.Default;
				if (work.Request.Open && work.Notification == 0)
				{
					Tell(context, model, NotificationLevel::Info, fmt::format("Opening {} in Blender...", DescribeShown(assets, work.Request)), false);
					work.Notification = model.Notification;
				}
				work.Own = ModelClipEdit::GetOwnClips(assets, model.Handle);
				work.Looked = RunInBackground<EditWork::Files>([blend = work.Blend, folder = model.Private, companion = assets.GetCompanion(model.Handle, ModelClipFile::c_Extension)](
					EditWork::Files& files, std::string& error)
				{
					files.Exists = FileSystem::IsRegularFile(blend);
					files.Window = BlenderWindow::ReadState(folder, blend);
					if (!companion)
						error = "The model is no longer in the project";
					else
						ReadClipFile(*companion, files.Clips, error);
				});
				work.At = EditWork::Phase::Look;
				return;
			}
			case EditWork::Phase::Look:
			{
				if (!work.Looked->IsDone())
					return;
				if (!work.Looked->Error.empty())
					return fail(work.Looked->Error);
				const EditWork::Files& files = work.Looked->Result;
				if (files.Clips.Blend != model.LinkText)
				{
					// Another program changed the clips' file: its link first.
					Follow(model, files.Clips.Blend);
					work.At = EditWork::Phase::Program;
					work.Looked.reset();
					model.NextEdits.push_front(std::move(model.Editing));
					return;
				}
				const EditRequest& request = work.Request;
				const bool own = model.IsOwn();
				if (files.Exists && !model.IsLinked())
				{
					return fail(fmt::format("'{}' is already beside the model, and Strata does not know it. If it is the character's file, link it (Use My .blend...); "
						"otherwise give it another name", GetFileName(work.Blend)));
				}
				if (!files.Exists && own)
					return fail(fmt::format("The linked Blender file '{}' is not there. Bring it back, or link another one (Use My .blend...)", FileSystem::ToUTF8(work.Blend)));
				const std::vector<ModelClipFile::ListedClip> list = files.Clips.List(work.Own);
				const auto findClip = [&list](std::string_view key)
				{
					const auto found = std::find_if(list.begin(), list.end(), [key](const ModelClipFile::ListedClip& clip) { return clip.Key == key; });
					return found != list.end() ? &*found : nullptr;
				};
				if (!request.Clip.empty())
				{
					const ModelClipFile::ListedClip* clip = findClip(request.Clip);
					if (!clip)
						return fail("The model no longer has this clip");
					work.Action = clip->Entry && !clip->Entry->Action.empty() ? clip->Entry->Action : clip->Name;
					if (clip->Entry && clip->Entry->FollowsClip())
					{
						const bool mirrored = clip->Origin == ModelClipOrigin::Mirror;
						const ModelClipFile::ListedClip* source = findClip(clip->Entry->GetSource());
						const std::string sourceName = source ? source->Name : clip->Entry->GetSource();
						const std::string made = mirrored ? fmt::format("{} is {} mirrored", clip->Name, sourceName) : fmt::format("{} is drafted from {}", clip->Name, sourceName);
						if (own)
						{
							return fail(fmt::format("{} by Strata, and your own Blender file has no action for it. {}ake an action for it in Blender", made,
								mirrored ? fmt::format("Edit {}, or m", sourceName) : std::string("M")));
						}
						if (!request.Detach)
						{
							return end(EditorCommandResult::Fail(fmt::format("{}. Edited on its own, {} will no longer follow {} from the next save on (detach: true){}", made,
								clip->Name, sourceName, mirrored ? fmt::format("; or edit {}", sourceName) : std::string()),
								{ { mirrored ? "mirrorOf" : "draftOf", sourceName } }));
						}
						work.SendsNumbers = true;
						work.PoseClip = GetClipHandle(model.Handle, request.Clip);
					}
				}
				if (request.Create)
				{
					std::string error;
					work.NewKey = files.Clips.FindKeyForNewClip(request.Create->Name, work.Own, &error);
					if (work.NewKey.empty())
						return fail(error, EditorCommandError::InvalidParameters);
					if (!request.Create->Mirror.empty())
					{
						ModelClipFile with = files.Clips;
						ModelClip added;
						added.Key = added.Name = work.NewKey;
						added.Origin = ModelClipOrigin::Blender;
						with.Clips.push_back(added);
						if (with.FindKeyForNewClip(request.Create->Mirror, work.Own, &error).empty())
							return fail(fmt::format("The mirrored clip: {}", error), EditorCommandError::InvalidParameters);
					}
					const ModelClipFile::ListedClip* from = findClip(request.Create->From);
					if (!request.Create->From.empty() && !from)
						return fail("The model has no clip to take the pose from");
					// An action of the file is copied there, with whatever drives its bones; everything else comes as numbers.
					work.SendsNumbers = !from || (from->Entry && from->Entry->FollowsClip());
					if (work.SendsNumbers && own)
						return fail("In your own Blender file a new clip starts from an action of that file: choose a clip it has, or make the action in Blender");
					work.PoseClip = work.SendsNumbers && from ? GetClipHandle(model.Handle, from->Key) : UUID::Null();
				}
				work.At = files.Exists && !work.SendsNumbers ? EditWork::Phase::Send : EditWork::Phase::Load;
				return;
			}
			case EditWork::Phase::Load:
			{
				const AssetHandle skeleton = DeriveSubAssetHandle(model.Handle, "Skeleton");
				if (assets.GetAssetType(skeleton) != AssetType::Skeleton || assets.GetAssetState(skeleton) == AssetState::Failed)
					return fail("The model's skeleton cannot be loaded");
				work.Joints = AssetManager::GetAsset<Skeleton>(skeleton);
				if (work.PoseClip.IsValid())
				{
					if (assets.GetAssetType(work.PoseClip) != AssetType::AnimationClip || assets.GetAssetState(work.PoseClip) == AssetState::Failed)
						return fail("The clip cannot be loaded");
					work.Pose = AssetManager::GetAsset<AnimationClip>(work.PoseClip);
				}
				if (!work.Joints || (work.PoseClip.IsValid() && !work.Pose))
					return;
				if (work.Looked->Result.Exists)
				{
					work.At = EditWork::Phase::Send;
					return;
				}
				work.Task->Step = fmt::format("Making {} for Blender...", GetFileName(work.Blend));
				// The clips the file once held come out of the clips beside the model.
				const double rate = work.Looked->Result.Clips.FrameRate > 0.0 ? work.Looked->Result.Clips.FrameRate : c_DefaultRate;
				work.Numbers = RunInBackground<nlohmann::json>([clips = work.Looked->Result.Clips.Clips, joints = work.Joints, scale = GetImportScale(assets, model.Handle), rate,
					folder = model.Folder / "Prepare"](nlohmann::json& create, std::string& error)
				{
					FileSystem::Remove(folder);
					if (!FileSystem::CreateDirectories(folder / BlenderLinkState::c_BaselineFolder))
					{
						error = fmt::format("'{}' cannot be written", FileSystem::ToUTF8(folder));
						return;
					}
					create = nlohmann::json::array();
					for (const ModelClip& clip : clips)
					{
						if (clip.Origin != ModelClipOrigin::Blender || clip.Keys.empty())
							continue;
						std::string reason;
						const Ref<AnimationClip> read = GltfImporter::ReadClip(clip.Keys, clip.Action, &reason);
						if (!read)
						{
							error = fmt::format("The clip {} cannot be read: {}", clip.Name, reason);
							return;
						}
						create.push_back({ { "name", clip.Action.empty() ? clip.Name : clip.Action }, { "key", clip.Key },
							{ "numbers", ClipPoses::MakeNumbers({ *read }, *joints, scale, rate) } });
					}
				});
				work.At = EditWork::Phase::Numbers;
				return;
			}
			case EditWork::Phase::Numbers:
			{
				if (!work.Numbers->IsDone())
					return;
				if (!work.Numbers->Error.empty())
					return fail(work.Numbers->Error);
				const std::filesystem::path folder = model.Folder / "Prepare";
				BlenderJob job;
				job.Name = fmt::format("Preparing {}", name);
				job.Key = FileSystem::ToUTF8(work.Blend);
				job.Program = work.Program;
				job.Script = context.GetBlenderScriptsDirectory() / "strata_prepare.py";
				job.TimeLimit = c_JobLimit;
				job.Parameters = { { "source", FileSystem::ToUTF8(assets.GetAbsolutePath(model.Handle)) }, { "target", FileSystem::ToUTF8(folder / "Prepared.blend") },
					{ "create", std::move(work.Numbers->Result) },
					{ "export", { { "folder", FileSystem::ToUTF8(folder / BlenderLinkState::c_BaselineFolder) }, { "all", true }, { "known", nlohmann::json::array() },
						{ "joints", MakeJointsOf(work.Joints, GetImportScale(assets, model.Handle)) } } } };
				work.Prepared = CreateRef<std::optional<BlenderJobResult>>();
				job.OnFinished = [prepared = work.Prepared](const BlenderJobResult& result) { *prepared = result; };
				context.GetBlenderJobs().Submit(std::move(job));
				work.At = EditWork::Phase::Prepare;
				return;
			}
			case EditWork::Phase::Prepare:
			{
				if (!*work.Prepared)
					return;
				const BlenderJobResult& result = **work.Prepared;
				if (result.Outcome != BlenderJobOutcome::Succeeded)
					return fail(DescribeOutcome(result), result.Outcome == BlenderJobOutcome::Cancelled ? EditorCommandError::Cancelled : EditorCommandError::Failed);
				std::map<std::string, std::string> made; // {key: fingerprint} of the versions the file was made of
				for (const ModelClip& clip : work.Looked->Result.Clips.Clips)
				{
					if (clip.Origin == ModelClipOrigin::Blender && !clip.Keys.empty())
						made.emplace(clip.Key, clip.Fingerprint);
				}
				work.PlacedFile = RunInBackground<EditWork::Placed>([answer = result.Result, blend = work.Blend, folder = model.Folder, made = std::move(made)](
					EditWork::Placed& placed, std::string& error)
				{
					const std::filesystem::path prepared = folder / "Prepare" / "Prepared.blend";
					const std::optional<std::string> hash = HashFile(prepared);
					const nlohmann::json* exported = JsonUtils::Find(answer, "export");
					const nlohmann::json* clips = exported && exported->is_object() ? JsonUtils::Find(*exported, "clips") : nullptr;
					const std::filesystem::path baselines = folder / BlenderLinkState::c_BaselineFolder;
					if (!hash)
					{
						error = "Blender made no file";
						return;
					}
					// Never over a file that came there meanwhile.
					if (!Platform::RenameNoReplace(prepared, blend))
					{
						error = FileSystem::Exists(blend) ? fmt::format("'{}' appeared while Strata made it; try again", FileSystem::ToUTF8(blend))
							: fmt::format("'{}' cannot be written", FileSystem::ToUTF8(blend));
						return;
					}
					// What the file before this one was compared with is of no use from here on.
					FileSystem::Remove(baselines);
					if (!FileSystem::Rename(folder / "Prepare" / BlenderLinkState::c_BaselineFolder, baselines))
						ST_WARN("'{}' cannot be written: small edits will be told from the model's own clips less well", FileSystem::ToUTF8(baselines));
					for (const nlohmann::json& clip : clips && clips->is_array() ? *clips : nlohmann::json::array())
					{
						const std::string file = clip.is_object() ? JsonUtils::GetString(clip, "file") : std::string();
						if (file.empty())
							continue;
						const std::string key = JsonUtils::GetString(clip, "key");
						const auto of = made.find(key);
						placed.Baselines.push_back({ { key, JsonUtils::GetString(clip, "action"), JsonUtils::GetString(clip, "fingerprint") }, GetFileName(FileSystem::FromUTF8(file)),
							of != made.end() ? of->second : std::string() });
					}
					FileSystem::Remove(folder / "Prepare");
					placed.Sha256 = *hash;
					placed.Stamp = GetStamp(blend).value_or(BlenderFileStamp());
				});
				work.At = EditWork::Phase::Place;
				return;
			}
			case EditWork::Phase::Place:
			{
				if (!work.PlacedFile->IsDone())
					return;
				if (!work.PlacedFile->Error.empty())
					return fail(work.PlacedFile->Error);
				const EditWork::Placed& placed = work.PlacedFile->Result;
				const nlohmann::json& answer = (*work.Prepared)->Result;
				// By where the model is now: it may have moved while Blender worked.
				work.Link = FileSystem::ToUTF8(work.Blend.lexically_relative(model.Default.parent_path()));
				work.NewState = model.State.StartOver(FileSystem::ToUTF8(work.Blend), work.Link);
				work.NewState.Planned = model.State.Planned;
				work.NewState.Sha256 = placed.Sha256;
				work.NewState.Seen = placed.Stamp;
				work.NewState.Baselines = placed.Baselines;
				work.Made = true;

				const double rate = JsonUtils::GetFloat(answer, "rate", 0.0f);
				work.Linked = CreateRef<std::optional<ModelClipEditQueue::Outcome>>();
				ModelClipEditQueue::Request request;
				request.Model = model.Handle;
				request.Edit = [link = work.Link, rate](ModelClipFile& file, std::span<const ModelOwnClip>, std::string&)
				{
					file.Blend = link;
					// Clips from an earlier file keep the rate they were made at.
					if (rate > 0.0 && file.FrameRate <= 0.0)
						file.FrameRate = rate;
					return true;
				};
				request.Finished = [linked = work.Linked](EditorContext&, ModelClipEditQueue::Outcome outcome) { *linked = std::move(outcome); };
				context.GetModelClipEdits().Submit(context, std::move(request));
				work.Looked->Result.Clips.FrameRate = work.Looked->Result.Clips.FrameRate > 0.0 ? work.Looked->Result.Clips.FrameRate : rate;
				work.Looked->Result.Exists = true;
				work.At = EditWork::Phase::Link;
				return;
			}
			case EditWork::Phase::Link:
			{
				if (!*work.Linked)
					return;
				if ((*work.Linked)->Failure)
				{
					// Without the link, the file would stand in the way of the next try: it goes again, unless someone changed it since.
					JobSystem::SubmitIO([blend = work.Blend, sha256 = work.NewState.Sha256]()
					{
						if (IsUnchanged(blend, sha256) && !FileSystem::Remove(blend))
							ST_WARN("'{}' is not linked to its model, and cannot be deleted", FileSystem::ToUTF8(blend));
					});
					model.State.Baselines.clear(); // Their files are the new ones'
					SaveState(model);
					return fail((*work.Linked)->Failure->Error, (*work.Linked)->Failure->ErrorKind);
				}
				model.State = std::move(work.NewState);
				model.Blend = work.Blend;
				model.Stamp = model.State.Seen;
				model.GoneSince.reset();
				model.LinkText = work.Link;
				model.LinkVersion++;
				model.Relink = false;
				SaveState(model);
				work.At = EditWork::Phase::Send;
				return;
			}
			case EditWork::Phase::Send:
			{
				const nlohmann::json described = { { "model", UUIDToJson(model.Handle) }, { "blend", FileSystem::ToUTF8(work.Blend) }, { "made", work.Made } };
				if (!work.Request.Open)
				{
					nlohmann::json result = described;
					result["opened"] = nullptr;
					return end(EditorCommandResult::Ok(std::move(result)));
				}
				if (work.Sent)
				{
					if (!work.Sent->IsDone())
						return;
					if (!work.Sent->Error.empty())
					{
						forgetPlan();
						return fail(fmt::format("Blender cannot be told what to show: {}", work.Sent->Error));
					}
					if (work.Launched)
					{
						ProcessSpecification specification;
						specification.Executable = work.Program;
						specification.Arguments = Blender::MakeWindowArguments(work.Blend, context.GetBlenderScriptsDirectory() / "strata_session.py", model.Private / "job.json");
						// Not the project's folder: Windows also looks for libraries there, and could not move it while Blender is open.
						specification.WorkingDirectory = model.Private;
						specification.Output = ProcessOutputMode::Discard;
						specification.Detached = true; // The person's: it stays when the editor closes
						if (!model.Program.Start(specification))
						{
							forgetPlan();
							return fail(fmt::format("Blender did not start: {}", model.Program.GetLastError()));
						}
					}
					model.Window = {};
					work.Deadline = Clock::now() + (work.Launched ? c_StartLimit : c_AnswerLimit);
					work.At = EditWork::Phase::Answer;
					return;
				}
				const EditRequest& request = work.Request;
				const double rate = work.Looked->Result.Clips.FrameRate > 0.0 ? work.Looked->Result.Clips.FrameRate : c_DefaultRate;
				work.Launched = !work.Looked->Result.Window.Open;
				work.RequestID = MakeRequestID(model);
				nlohmann::json content = { { "id", work.RequestID }, { "file", FileSystem::ToUTF8(work.Blend) }, { "model", name }, { "folder", FileSystem::ToUTF8(model.Private) },
					{ "create", nlohmann::json::array() } };
				if (!request.Clip.empty())
				{
					content["clip"] = request.Clip;
					content["action"] = work.Action;
				}
				if (request.Frame || request.Seconds)
					content["frame"] = request.Frame ? *request.Frame : std::round(*request.Seconds * rate);
				const float scale = GetImportScale(assets, model.Handle);
				uint32_t frames = 0; // Of a new clip
				if (request.Create)
				{
					const NewClip& wanted = *request.Create;
					frames = wanted.Frames > 0 ? wanted.Frames : static_cast<uint32_t>(std::max(1.0, std::round(rate * NewClip::GetLength(wanted.Use))));
					nlohmann::json create = { { "name", work.NewKey }, { "key", work.NewKey }, { "frames", frames } };
					if (!work.SendsNumbers)
						create.update({ { "from", wanted.From }, { "fromFrame", std::round(wanted.Seconds * rate) } });
					content["create"].push_back(std::move(create));
					content["clip"] = work.NewKey;
					content.erase("action");
					// Known before Blender is told: a window that answers late has made the clip all the same.
					std::erase_if(model.State.Planned, [&work](const BlenderPlannedClip& clip) { return clip.Key == work.NewKey; });
					model.State.Planned.push_back({ work.NewKey, wanted.Name, wanted.Mirror, wanted.Use, wanted.From, wanted.Seconds, wanted.Frames, false });
					SaveState(model);
				}
				else if (work.Pose)
					content["create"].push_back({ { "name", work.Action }, { "key", request.Clip } });
				if (model.State.KeptRate)
					content["rate"] = rate;
				work.Sent = RunInBackground<bool>([content = std::move(content), folder = model.Private, launch = work.Launched, joints = work.SendsNumbers ? work.Joints : nullptr, pose = work.Pose, scale, frames, rate,
					seconds = request.Create ? static_cast<float>(request.Create->Seconds) : 0.0f](bool&, std::string& error) mutable
				{
					if (joints && !content["create"].empty())
					{
						const std::optional<ClipPoses::Source> source = pose ? std::optional<ClipPoses::Source>(ClipPoses::Source { *pose, scale }) : std::nullopt;
						content["create"][0]["numbers"] = frames > 0 ? ClipPoses::MakeStillNumbers(source ? &*source : nullptr, seconds, frames, *joints, scale)
							: ClipPoses::MakeNumbers(*source, *joints, scale, rate);
					}
					// What an earlier window left says nothing about this one.
					if (launch)
						FileSystem::Remove(folder / "state.json");
					BlenderWindow::Write(folder, launch ? "job.json" : "request.json", content, &error);
				});
				work.Task->Step = work.Launched ? "Blender is starting..." : "Blender shows the clip...";
				model.Dirty = true;
				return;
			}
			case EditWork::Phase::Answer:
			{
				if (model.Window.Answered < work.RequestID)
				{
					if (work.Launched && !model.Program.IsRunning() && !model.Window.Open)
					{
						const std::optional<int> code = model.Program.GetExitCode();
						forgetPlan();
						return fail(fmt::format("Blender closed before it showed the file{}", code && *code != 0 ? fmt::format(" (exit code {})", *code) : std::string()));
					}
					if (Clock::now() >= work.Deadline)
					{
						return fail(work.Launched ? "Blender started, but does not answer Strata"
							: "The open Blender window does not answer: perhaps it shows a dialog or renders. It shows the clip once it is free");
					}
					return;
				}
				if (!model.Window.Problem.empty())
				{
					forgetPlan();
					return fail(model.Window.Problem);
				}
				Tell(context, model, NotificationLevel::Success, fmt::format("Blender shows {}", DescribeShown(assets, work.Request)), false);
				// The person's click was for that window; the system may leave it to the taskbar to say so.
				Platform::BringProcessToFront(model.Window.Process);
				const std::string& key = work.Request.Create ? work.NewKey : work.Request.Clip;
				return end(EditorCommandResult::Ok({ { "model", UUIDToJson(model.Handle) }, { "blend", FileSystem::ToUTF8(work.Blend) }, { "made", work.Made },
					{ "opened", work.Launched ? "newWindow" : "openWindow" }, { "clip", key.empty() ? nlohmann::json(nullptr) : nlohmann::json(key) } }));
			}
		}
	}

}
