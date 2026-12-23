#include "Editor/Blender/BlenderBridge.h"

#include "Editor/Blender/BlenderBridgeParts.h"

#include <Strata/Asset/GltfImporter.h>
#include <Strata/Core/Log.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <system_error>
#include <utility>

namespace Strata
{

	namespace
	{

		// What differs less is the same motion: exports of one file repeat to 0.0001 degrees.
		constexpr float c_SameDistance = 0.0005f; // Of the skeleton's size
		constexpr float c_SameDegrees = 0.02f;
		// What the leg controls and connected bones of a prepared file change of a model's own clip.
		constexpr float c_SmallDistance = 0.005f;
		constexpr float c_SmallDegrees = 1.0f;

		bool Contains(const std::vector<std::string>& texts, std::string_view text)
		{
			return std::find(texts.begin(), texts.end(), text) != texts.end();
		}

		double GetNumber(const nlohmann::json& object, std::string_view key, double fallback)
		{
			const nlohmann::json* value = object.is_object() ? JsonUtils::Find(object, key) : nullptr;
			return value && value->is_number() && std::isfinite(value->get<double>()) && value->get<double>() > 0.0 ? value->get<double>() : fallback;
		}

		std::vector<std::string> GetTextList(const nlohmann::json& object, std::string_view key)
		{
			std::vector<std::string> texts;
			const nlohmann::json* list = object.is_object() ? JsonUtils::Find(object, key) : nullptr;
			for (const nlohmann::json& text : list && list->is_array() ? *list : nlohmann::json::array())
			{
				if (text.is_string())
					texts.push_back(text.get<std::string>());
			}
			return texts;
		}

		bool IsSameRate(double first, double second)
		{
			return std::abs(first - second) < 0.005;
		}

		ModelClip* FindClip(ModelClipFile& file, std::string_view key)
		{
			const auto found = std::find_if(file.Clips.begin(), file.Clips.end(), [key](const ModelClip& clip) { return clip.Key == key; });
			return found != file.Clips.end() ? &*found : nullptr;
		}

		// A clip that waits, by its key or name.
		const BlenderWaitingClip* FindWaiting(const BlenderLinkState& state, std::string_view clip)
		{
			for (const bool byKey : { true, false })
			{
				for (const BlenderWaitingClip& waiting : state.Waiting)
				{
					if ((byKey ? waiting.Version.Key : waiting.Name) == clip)
						return &waiting;
				}
			}
			return nullptr;
		}

		// "stepLeft" for the mirror of a clip that is for "stepRight".
		std::string SwapSides(const std::string& use)
		{
			std::string swapped = use;
			if (const size_t left = use.find("Left"); left != std::string::npos)
				swapped.replace(left, 4, "Right");
			else if (const size_t right = use.find("Right"); right != std::string::npos)
				swapped.replace(right, 5, "Left");
			return swapped;
		}

		// "StrafeLeft and StrafeRight are new, Walking changed"
		std::string DescribeTaken(const std::vector<std::string>& added, const std::vector<std::string>& changed)
		{
			std::string text;
			if (!added.empty())
				text = fmt::format("{} {} new", Blender::ListNames(added), added.size() == 1 ? "is" : "are");
			if (!changed.empty())
				text += fmt::format("{}{} changed", text.empty() ? "" : ", ", Blender::ListNames(changed));
			return text;
		}

	}

	Ref<BlenderTask> BlenderBridge::Sync(EditorContext& context, SyncRequest request)
	{
		Ref<BlenderTask> task = MakeTask("Looking at the Blender file...");
		if (const std::string reason = DescribeUnavailable(context, request.Model); !reason.empty())
		{
			Finish(task, EditorCommandResult::Fail(reason));
			return task;
		}
		Model& model = Ensure(context, request.Model);
		model.NextSyncs.emplace_back(std::move(request), task);
		model.Dirty = true;
		return task;
	}

	void BlenderBridge::StartSync(EditorContext& context, Model& model, SyncRequest request, bool automatic, Ref<BlenderTask> task)
	{
		const EditorAssetManager& assets = *context.GetAssetManager();
		const Ref<SyncWork> work = CreateRef<SyncWork>();
		work->Request = std::move(request);
		work->Automatic = automatic;
		work->Task = std::move(task);
		work->Links = work->Request.Link && !work->Request.Link->empty();
		work->Blend = work->Links ? FileSystem::FromUTF8(*work->Request.Link) : model.Blend;
		work->Folder = model.Folder / "Work";
		work->Own = ModelClipEdit::GetOwnClips(assets, model.Handle);
		model.Syncing = work;
		model.Dirty = true;
		if (!work->Blend.empty() && (!work->Links || StringUtils::EqualsIgnoreCase(FileSystem::ToUTF8(work->Blend.extension()), ".blend")) && work->Request.Leave.empty())
			Snapshot(context, model, *work);
	}

	void BlenderBridge::Snapshot(const EditorContext& context, const Model& model, SyncWork& work)
	{
		// A file of the person's own may use others beside it, which a copy elsewhere would not find: that one is read in place, and
		// again when it was saved meanwhile. Strata's own is copied, so that nothing holds it when the person saves again.
		const bool copies = !work.Links && !model.State.Own;
		work.At = SyncWork::Phase::Snapshot;
		work.Attempts++;
		work.Source = copies ? work.Folder / "Copy.blend" : work.Blend;
		work.Looked = RunInBackground<SyncWork::Files>([blend = work.Blend, folder = work.Folder, copy = copies ? work.Source : std::filesystem::path(), window = model.Private,
			companion = context.GetAssetManager()->GetCompanion(model.Handle, ModelClipFile::c_Extension)](SyncWork::Files& files, std::string& error)
		{
			if (!companion)
			{
				error = "The model is no longer in the project";
				return;
			}
			if (!ReadClipFile(*companion, files.Clips, error))
				return;
			const std::optional<BlenderFileStamp> before = GetStamp(blend);
			if (!before || !FileSystem::IsRegularFile(blend))
			{
				files.Gone = true;
				return;
			}
			FileSystem::Remove(folder);
			if (!FileSystem::CreateDirectories(folder))
			{
				error = fmt::format("'{}' cannot be written", FileSystem::ToUTF8(folder));
				return;
			}
			if (!window.empty())
				files.Saved = BlenderWindow::ReadSaved(window, blend);
			const std::optional<std::string> hash = HashFile(blend, copy);
			const std::optional<BlenderFileStamp> after = GetStamp(blend);
			// Blender replaces the file when it saves: for a moment there is none, or a part of one.
			files.Moving = !hash || !after || *after != *before;
			files.Stamp = after.value_or(*before);
			files.Sha256 = hash.value_or(std::string());
		});
	}

	void BlenderBridge::UpdateSync(EditorContext& context, Model& model)
	{
		if (!model.Syncing)
		{
			if (model.NextSyncs.empty() || !model.Loaded || model.Editing || !model.NextEdits.empty())
				return;
			auto [request, task] = std::move(model.NextSyncs.front());
			model.NextSyncs.pop_front();
			StartSync(context, model, std::move(request), false, std::move(task));
			SyncWork& started = *model.Syncing;
			if (started.Request.Link && started.Request.Link->empty())
				return Link(context, model, started, {});
			if (!started.Request.Leave.empty())
				return Leave(context, model, started);
			if (started.Blend.empty())
				return Fail(context, model, "The model has no Blender file yet: Edit in Blender makes one, Use My .blend... links one");
			if (started.Links && !started.Looked)
				return Fail(context, model, fmt::format("'{}' is no Blender file (.blend)", GetFileName(started.Blend)));
			return;
		}
		const Ref<SyncWork> keep = model.Syncing; // Ending it lets it go
		SyncWork& work = *keep;
		EditorAssetManager& assets = *context.GetAssetManager();
		switch (work.At)
		{
			case SyncWork::Phase::Snapshot:
			{
				if (!work.Looked->IsDone())
					return;
				if (!work.Looked->Error.empty())
					return Fail(context, model, work.Looked->Error);
				const SyncWork::Files& files = work.Looked->Result;
				if (files.Gone && !work.Automatic && work.Attempts > 1) // Not for the moment in which Blender replaces it
				{
					return Fail(context, model, work.Links || model.State.Own
						? fmt::format("'{}' is not there", FileSystem::ToUTF8(work.Blend))
						: fmt::format("'{}' is gone: Edit in Blender makes it again from the model and the clips you made", GetFileName(work.Blend)));
				}
				if (files.Gone || files.Moving)
				{
					// The watch comes back to it; whoever waits for an answer gets one in the end.
					constexpr uint32_t c_MostAttempts = 40;
					if (work.Attempts >= c_MostAttempts)
						return Fail(context, model, fmt::format("'{}' cannot be read: another program holds it", FileSystem::ToUTF8(work.Blend)));
					if (Clock::now() >= work.NextAttempt)
					{
						work.NextAttempt = Clock::now() + std::chrono::milliseconds(250);
						Snapshot(context, model, work);
					}
					return;
				}
				if (work.Automatic && Clock::now() - model.WindowSeen < c_WindowLasts && files.Sha256 != model.State.Sha256 && !(files.Saved && files.Saved->Sha256 == files.Sha256))
				{
					// The window says that a save was its own a moment after the file is there: it reads the whole file first.
					const Clock::time_point now = Clock::now();
					if (!work.Word && model.Stamp && *model.Stamp != files.Stamp && now < work.WaitsUntil.value_or(now + c_WaitForWord))
						return Snapshot(context, model, work); // Saved again meanwhile
					if (!work.WaitsUntil)
						work.WaitsUntil = now + c_WaitForWord;
					if (work.Word && work.Word->IsDone())
					{
						if (work.Word->Result && work.Word->Result->Sha256 == files.Sha256)
							work.Looked->Result.Saved = std::move(work.Word->Result);
						work.Word.reset();
						return;
					}
					if (work.Word || now < *work.WaitsUntil)
					{
						if (!work.Word && now >= work.NextAttempt)
						{
							work.NextAttempt = now + std::chrono::milliseconds(50);
							work.Word = RunInBackground<std::optional<BlenderWindow::Saved>>([blend = work.Blend, window = model.Private](std::optional<BlenderWindow::Saved>& saved, std::string&)
							{
								saved = BlenderWindow::ReadSaved(window, blend);
							});
						}
						return;
					}
				}
				work.FromWindow = files.Saved && files.Saved->Sha256 == files.Sha256;
				work.Opened = files.Saved ? files.Saved->Opened : std::vector<std::string>();
				if (work.Automatic)
				{
					const bool takesSaves = Blender::TakesEverySave(context.GetPreferences());
					if (files.Sha256 == model.State.Sha256)
						return EndSync(model, nullptr); // Written again as it was
					if (!work.FromWindow || !takesSaves)
					{
						const bool warns = !work.FromWindow && !model.State.WarnedAboutScript;
						model.State.ClearReport();
						model.State.Changed = true;
						model.State.ChangedInWindow = work.FromWindow;
						model.State.WarnedAboutScript |= warns;
						if (warns)
						{
							Tell(context, model, NotificationLevel::Info, "The Blender file was saved outside the window Strata opened. Blender may have dropped new "
								"animations that were not open. Next time open it with Edit in Blender, or press the shield beside the action's name.");
						}
						return EndSync(model, nullptr);
					}
				}
				work.At = SyncWork::Phase::Program;
				return;
			}
			case SyncWork::Phase::Program:
			{
				std::string error;
				const std::optional<std::filesystem::path> program = FindProgram(context, error);
				if (!program)
					return;
				if (program->empty())
					return Fail(context, model, error);
				const AssetHandle skeleton = DeriveSubAssetHandle(model.Handle, "Skeleton");
				if (assets.GetAssetType(skeleton) != AssetType::Skeleton || assets.GetAssetState(skeleton) == AssetState::Failed)
					return Fail(context, model, "The model's skeleton cannot be loaded");
				work.Joints = AssetManager::GetAsset<Skeleton>(skeleton);
				if (!work.Joints)
					return;
				work.Program = *program;
				work.Scale = GetImportScale(assets, model.Handle);
				Export(context, model, work);
				return;
			}
			case SyncWork::Phase::Export:
			{
				if (!*work.Exported)
					return;
				const BlenderJobResult& result = **work.Exported;
				if (result.Outcome != BlenderJobOutcome::Succeeded)
					return Fail(context, model, DescribeOutcome(result), result.Outcome == BlenderJobOutcome::Cancelled);
				ReadExport(context, model, work);
				return;
			}
			case SyncWork::Phase::Load:
			{
				for (auto& [key, clip] : work.OwnClips)
				{
					const AssetHandle handle = GetClipHandle(model.Handle, key);
					if (clip || assets.GetAssetType(handle) != AssetType::AnimationClip || assets.GetAssetState(handle) == AssetState::Failed)
						continue; // Without it the clip counts as changed
					clip = AssetManager::GetAsset<AnimationClip>(handle);
					if (!clip)
						return;
				}
				Compare(model, work);
				return;
			}
			case SyncWork::Phase::Compare:
			{
				if (!work.Compared->IsDone())
					return;
				if (!work.Compared->Error.empty())
					return Fail(context, model, work.Compared->Error);
				Decide(context, model, work);
				return;
			}
			case SyncWork::Phase::Take:
			{
				if (!*work.Written)
					return;
				ModelClipEditQueue::Outcome& outcome = **work.Written;
				if (outcome.Failure)
					return Fail(context, model, outcome.Failure->Error, outcome.Failure->ErrorKind == EditorCommandError::Cancelled);
				if (!outcome.Change.IsEmpty() && assets.IsImportPending(model.Handle))
					return;
				if (const AssetImportInfo info = assets.GetImportInfo(model.Handle); !outcome.Change.IsEmpty() && !info.Error.empty())
					return Fail(context, model, fmt::format("The clips were taken, but importing the model failed: {}", info.Error));
				FinishTake(context, model, work);
				return;
			}
		}
	}

	void BlenderBridge::Fail(EditorContext& context, Model& model, std::string error, bool cancelled)
	{
		SyncWork& work = *model.Syncing;
		if (work.Task)
			Finish(work.Task, EditorCommandResult::Fail(error, cancelled ? EditorCommandError::Cancelled : EditorCommandError::Failed));
		if (cancelled || !work.Automatic)
		{
			// Nothing changed: what the person asked for says why itself.
			model.Syncing.reset();
			model.Dirty = true;
			return;
		}
		model.State.ClearReport();
		model.State.Changed = true;
		model.State.ChangedInWindow = work.FromWindow;
		model.State.Problem = error;
		Tell(context, model, NotificationLevel::Warning, error);
		EndSync(model, &error);
	}

	void BlenderBridge::EndSync(Model& model, const std::string* text)
	{
		const Ref<SyncWork> work = model.Syncing;
		const SyncWork::Files files = work->Looked ? work->Looked->Result : SyncWork::Files();
		if (work->Looked)
			model.State.Seen = files.Gone ? model.Stamp.value_or(BlenderFileStamp()) : files.Stamp;
		if (text && work->FromWindow && !model.Private.empty())
		{
			// The window's panel says what became of the save.
			const nlohmann::json taken = { { "sha256", files.Sha256 }, { "text", *text }, { "problem", !model.State.Problem.empty() } };
			JobSystem::SubmitIO([folder = model.Private, taken]()
			{
				std::string error;
				if (!BlenderWindow::Write(folder, "taken.json", taken, &error))
					ST_WARN("Blender's window was not told what became of a save: {}", error);
			});
		}
		SaveState(model);
		model.Syncing.reset();
		model.Dirty = true;
	}

	void BlenderBridge::Export(EditorContext& context, Model& model, SyncWork& work)
	{
		const ModelClipFile& clips = work.Looked->Result.Clips;
		for (std::string& clip : work.Request.Clips)
		{
			const std::vector<ModelClipFile::ListedClip> list = clips.List(work.Own);
			const auto listed = std::find_if(list.begin(), list.end(), [&clip](const ModelClipFile::ListedClip& entry) { return entry.Name == clip; });
			if (listed != list.end())
				clip = listed->Key;
			else if (!FindWaiting(model.State, clip) && std::none_of(list.begin(), list.end(), [&clip](const auto& entry) { return entry.Key == clip; }))
				return Fail(context, model, fmt::format("There is no clip '{}' in the model, nor one that waits", clip));
			else if (const BlenderWaitingClip* waiting = FindWaiting(model.State, clip))
				clip = waiting->Version.Key;
		}
		const SyncRequest& request = work.Request;
		const bool newSpeed = request.KeepSpeed && !*request.KeepSpeed;
		std::vector<std::string> wanted = request.Clips;
		if (request.All)
		{
			for (const BlenderWaitingClip& clip : model.State.Waiting)
				wanted.push_back(clip.Version.Key);
		}
		BlenderJob job;
		const std::string name = GetModelName(*context.GetAssetManager(), model.Handle);
		job.Name = fmt::format("{} {}", work.Links ? "Looking at" : "Bringing in", name);
		job.Key = FileSystem::ToUTF8(work.Blend);
		job.Program = work.Program;
		job.Script = context.GetBlenderScriptsDirectory() / "strata_export.py";
		job.TimeLimit = c_JobLimit;
		job.Parameters = { { "source", FileSystem::ToUTF8(work.Source) }, { "folder", FileSystem::ToUTF8(work.Folder) }, { "all", work.Links || newSpeed },
			{ "known", work.Links || newSpeed ? nlohmann::json::array() : model.State.MakeKnown(clips, wanted) }, { "joints", MakeJointsOf(work.Joints, work.Scale) },
			{ "otherRest", work.Links || model.State.OtherRest } };
		// The file's frames at the rate the clips were made at, whatever the file says now: whether to follow it is asked below.
		if (clips.FrameRate > 0.0 && !newSpeed)
			job.Parameters["rate"] = clips.FrameRate;
		if (work.Task)
			work.Task->Step = fmt::format("Blender reads {}...", GetFileName(work.Blend));
		work.Exported = CreateRef<std::optional<BlenderJobResult>>();
		job.OnFinished = [exported = work.Exported](const BlenderJobResult& result) { *exported = result; };
		context.GetBlenderJobs().Submit(std::move(job));
		work.At = SyncWork::Phase::Export;
	}

	void BlenderBridge::ReadExport(EditorContext& context, Model& model, SyncWork& work)
	{
		const nlohmann::json& answer = (*work.Exported)->Result;
		const ModelClipFile& clips = work.Looked->Result.Clips;
		work.Rate = GetNumber(answer, "rate", c_DefaultRate);
		work.FileRate = GetNumber(answer, "fileRate", work.Rate);
		work.WholeObject = GetTextList(answer, "wholeObject");
		work.RestsElsewhere = JsonUtils::GetString(answer, "restsElsewhere");
		const bool hasClips = std::any_of(clips.Clips.begin(), clips.Clips.end(), [](const ModelClip& clip) { return !clip.Keys.empty(); });
		const bool ratesDiffer = clips.FrameRate > 0.0 && !IsSameRate(work.FileRate, clips.FrameRate);
		// The file Strata made says what the model's own clips were given; one of the person's own only once clips came from it.
		const bool asks = ratesDiffer && !work.Links && !work.Request.KeepSpeed && (!model.State.KeptRate || !IsSameRate(*model.State.KeptRate, work.FileRate));
		if (asks)
		{
			model.State.ClearReport();
			model.State.Changed = true;
			model.State.ChangedInWindow = work.FromWindow;
			model.State.AskedRate = work.FileRate;
			const std::string text = fmt::format("The file now runs at {} frames a second instead of {}; all clips would play {}. Choose in Strata.",
				Blender::ToString(work.FileRate), Blender::ToString(clips.FrameRate), work.FileRate > clips.FrameRate ? "faster" : "slower");
			if (work.Automatic)
				Tell(context, model, NotificationLevel::Warning, text);
			Finish(work.Task, EditorCommandResult::Fail(fmt::format("{} Nothing was taken: say rate keep or use", text)));
			EndSync(model, &text);
			return;
		}
		if (work.Links && !hasClips)
			work.LinkRate = work.FileRate;
		if (!ratesDiffer)
			model.State.KeptRate.reset();
		else if (work.Request.KeepSpeed)
			model.State.KeptRate = *work.Request.KeepSpeed ? std::optional(work.FileRate) : std::nullopt;

		// Which clip each action belongs to, tried on a copy without the keys.
		ModelClipFile trial = clips;
		for (ModelClip& clip : trial.Clips)
		{
			if (Contains(work.Request.Clips, clip.Key))
				clip.Declined.clear();
		}
		std::vector<ModelClipFile::Action> actions;
		const nlohmann::json* list = JsonUtils::Find(answer, "clips");
		for (const nlohmann::json& entry : list && list->is_array() ? *list : nlohmann::json::array())
		{
			if (!entry.is_object())
				continue;
			SyncWork::Clip clip;
			clip.Action.Name = JsonUtils::GetString(entry, "action");
			clip.Action.Key = JsonUtils::GetString(entry, "key");
			clip.Action.Fingerprint = JsonUtils::GetString(entry, "fingerprint");
			clip.File = FileSystem::FromUTF8(JsonUtils::GetString(entry, "file"));
			actions.push_back(clip.Action);
			if (!clip.File.empty())
				actions.back().Keys = { 0 };
			work.Clips.push_back(std::move(clip));
		}
		const std::vector<ModelClipFile::ActionReport> report = trial.TakeActions(actions, work.Own);
		for (size_t index = 0; index < report.size(); index++)
		{
			const ModelClipFile::ActionReport& entry = report[index];
			if (index >= work.Clips.size())
			{
				work.Missing.push_back(entry.Key);
				continue;
			}
			SyncWork::Clip& clip = work.Clips[index];
			clip.Key = entry.Key;
			clip.Name = entry.Name;
			clip.Result = entry.Result;
			if (clip.File.empty() || entry.Result != ModelClipFile::ActionResult::Changed)
				continue;
			const ModelClip* present = clips.Find(clip.Key);
			if ((!present || present->Origin == ModelClipOrigin::Model) && (work.Links || !model.State.FindBaseline(clip.Key)))
				work.OwnClips.emplace(clip.Key, nullptr);
		}
		work.At = SyncWork::Phase::Load;
	}

	void BlenderBridge::Compare(const Model& model, SyncWork& work)
	{
		struct Input
		{
			std::vector<SyncWork::Clip> Clips;
			std::vector<BlenderLinkState::Baseline> Baselines;
			std::map<std::string, Ref<AnimationClip>> OwnClips;
			ModelClipFile Present;
		};
		// What Strata's own export of its file made says nothing about another file.
		Input input { std::move(work.Clips), work.Links ? std::vector<BlenderLinkState::Baseline>() : model.State.Baselines, work.OwnClips, work.Looked->Result.Clips };
		work.Compared = RunInBackground<std::vector<SyncWork::Clip>>([input = std::move(input), joints = work.Joints, scale = work.Scale, rate = work.Rate,
			folder = model.Folder / BlenderLinkState::c_BaselineFolder](std::vector<SyncWork::Clip>& clips, std::string& error)
		{
			clips = input.Clips;
			for (SyncWork::Clip& clip : clips)
			{
				if (clip.File.empty())
					continue;
				std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(clip.File);
				if (!bytes || bytes->empty())
				{
					error = fmt::format("What Blender wrote of {} cannot be read", clip.Action.Name);
					return;
				}
				clip.Action.Keys = std::move(*bytes);
				std::string reason;
				const Ref<AnimationClip> now = GltfImporter::ReadClip(clip.Action.Keys, clip.Action.Name, &reason);
				if (!now)
				{
					error = fmt::format("{} cannot be used: {}", clip.Action.Name, reason);
					return;
				}
				if (clip.Result != ModelClipFile::ActionResult::Changed)
					continue;

				// With the clip's last version from Blender, or with what Strata's own first export made of the model's clip: to the
				// hair. Else with the model's clip, which the leg controls of a prepared file never leave quite as it was.
				Ref<AnimationClip> before;
				float beforeScale = 1.0f;
				bool exact = true;
				const ModelClip* present = input.Present.Find(clip.Key);
				if (present && present->Origin == ModelClipOrigin::Blender)
					before = GltfImporter::ReadClip(present->Keys, present->Action);
				else if (!present || present->Origin == ModelClipOrigin::Model)
				{
					const auto baseline = std::find_if(input.Baselines.begin(), input.Baselines.end(), [&clip](const auto& entry) { return entry.Version.Key == clip.Key; });
					const std::optional<std::vector<uint8_t>> file = baseline != input.Baselines.end() ? FileSystem::ReadBytes(folder / FileSystem::FromUTF8(baseline->File)) : std::nullopt;
					if (file)
						before = GltfImporter::ReadClip(*file, baseline->Version.Action);
					else if (const auto own = input.OwnClips.find(clip.Key); own != input.OwnClips.end())
					{
						before = own->second;
						beforeScale = scale;
						exact = false;
					}
				}
				if (!before)
					continue; // A mirrored clip that became one of its own, or nothing to compare with: changed
				const ClipPoses::Difference difference = ClipPoses::Compare({ *before, beforeScale }, { *now }, *joints, scale, rate);
				const float halfFrame = 0.5f / static_cast<float>(rate);
				clip.Degrees = difference.Degrees;
				clip.Same = difference.IsWithin(c_SameDistance, c_SameDegrees, halfFrame);
				clip.Small = !clip.Same && !exact && difference.IsWithin(c_SmallDistance, c_SmallDegrees, halfFrame);
			}
		});
		work.At = SyncWork::Phase::Compare;
	}

	void BlenderBridge::Decide(EditorContext& context, Model& model, SyncWork& work)
	{
		using ActionResult = ModelClipFile::ActionResult;
		const SyncRequest& request = work.Request;
		std::vector<BlenderWaitingClip> waiting;
		std::vector<SyncWork::Clip>& clips = work.Compared->Result;
		const bool everything = request.All || request.KeepSpeed == false;
		const auto isNamed = [&request](const SyncWork::Clip& clip) { return Contains(request.Clips, clip.Key); };
		const auto isOpened = [&work](const SyncWork::Clip& clip)
		{
			return Contains(work.Opened, clip.Key) || Contains(work.Opened, clip.Action.Name) || (!clip.Action.Key.empty() && Contains(work.Opened, clip.Action.Key));
		};
		// A file Blender's importer made with Guess Original Bind Pose on rests elsewhere than the model, and what its clips key is right all
		// the same. That is only so when it is this model: a clip of the model's own that is still as it was shows it.
		if (work.Links && !work.RestsElsewhere.empty() && std::none_of(clips.begin(), clips.end(), [](const SyncWork::Clip& clip) { return clip.Same || clip.Small; }))
		{
			return Fail(context, model, fmt::format("The skeleton in the Blender file is not the model's: {}, and none of the model's clips is in it as it was.",
				work.RestsElsewhere));
		}
		// Replacing clips of a save the person did not see happen is asked about, unless it is the one thing that changed.
		size_t replaced = 0;
		for (const SyncWork::Clip& clip : clips)
			replaced += clip.Result == ActionResult::Changed && !clip.File.empty() && !clip.Same && !clip.Small ? 1 : 0;
		const bool onlyNamed = !request.Clips.empty();
		for (SyncWork::Clip& clip : clips)
		{
			if (clip.File.empty())
			{
				// Known: what waited goes on waiting, with the same version.
				for (const BlenderWaitingClip& earlier : model.State.Waiting)
				{
					if (earlier.Version.Fingerprint == clip.Action.Fingerprint && earlier.Version.Action == clip.Action.Name)
						waiting.push_back(earlier);
				}
				continue;
			}
			const BlenderActionVersion version { clip.Key, clip.Action.Name, clip.Action.Fingerprint };
			const bool added = clip.Result == ActionResult::Added;
			if (!added && clip.Result != ActionResult::Changed)
				continue;
			if (clip.Same)
			{
				if (std::find(model.State.Same.begin(), model.State.Same.end(), version) == model.State.Same.end())
				{
					std::erase_if(model.State.Same, [&version](const BlenderActionVersion& other) { return other.Key == version.Key; });
					model.State.Same.push_back(version);
				}
				continue;
			}
			if (work.Links)
				clip.Taken = false;
			else if (isNamed(clip) || everything)
				clip.Taken = true;
			else if (onlyNamed)
				clip.Taken = false;
			else if (added)
				clip.Taken = true;
			else if (work.Automatic)
				clip.Taken = !clip.Small && isOpened(clip);
			else
				clip.Taken = !clip.Small && (replaced == 1 || (work.FromWindow && isOpened(clip)));
			if (clip.Taken)
				continue;
			waiting.push_back({ version, clip.Name, added, clip.Small, clip.Degrees });
			work.NewlyWaiting.push_back(clip.Name);
		}

		work.NewlyWholeObject = !work.WholeObject.empty() && work.WholeObject != model.State.WholeObject;
		if (!work.Links)
		{
			model.State.ClearReport();
			model.State.Sha256 = work.Looked->Result.Sha256;
		}
		else
		{
			// The new file's own state: nothing of another one holds for it.
			model.State = BlenderLinkState();
			model.State.Blend = FileSystem::ToUTF8(work.Blend);
			model.State.Own = true;
			model.State.OtherRest = !work.RestsElsewhere.empty();
			model.State.Sha256 = work.Looked->Result.Sha256;
			for (const SyncWork::Clip& clip : clips)
			{
				if (clip.Same)
					model.State.Same.push_back({ clip.Key, clip.Action.Name, clip.Action.Fingerprint });
			}
		}
		model.State.Waiting = std::move(waiting);
		model.State.WholeObject = work.WholeObject;
		model.State.Missing = work.Missing;

		if (work.Links)
		{
			Link(context, model, work, work.Blend);
			return;
		}
		Take(context, model, work);
	}

	void BlenderBridge::Take(EditorContext& context, Model& model, SyncWork& work)
	{
		ModelClipEditQueue::Request request;
		request.Model = model.Handle;
		work.Taken = CreateRef<SyncWork::TakenClips>();
		work.Written = CreateRef<std::optional<ModelClipEditQueue::Outcome>>();
		std::optional<double> frameRate;
		if (work.Looked->Result.Clips.FrameRate <= 0.0 || work.Request.KeepSpeed == false)
			frameRate = work.Rate;
		request.Edit = [clips = std::move(work.Compared->Result), planned = model.State.Planned, taken = work.Taken, frameRate](ModelClipFile& file, std::span<const ModelOwnClip> own,
			std::string&)
		{
			std::vector<ModelClipFile::Action> actions;
			actions.reserve(clips.size());
			for (const SyncWork::Clip& clip : clips)
			{
				actions.push_back({ clip.Action.Name, clip.Action.Key, clip.Action.Fingerprint, clip.Taken ? clip.Action.Keys : std::vector<uint8_t>() });
				if (ModelClip* entry = FindClip(file, clip.Key); entry && clip.Taken)
					entry->Declined.clear();
			}
			const std::vector<ModelClipFile::ActionReport> report = file.TakeActions(actions, own);
			for (size_t index = 0; index < clips.size() && index < report.size(); index++)
			{
				const ModelClipFile::ActionReport& entry = report[index];
				if (!entry.RenamedFrom.empty())
					taken->Renamed.push_back(fmt::format("{} is now {}", entry.RenamedFrom, entry.Name));
				if (!clips[index].Taken)
					continue;
				if (entry.Result == ModelClipFile::ActionResult::Added)
					taken->Added.push_back(entry.Name);
				else if (entry.Result == ModelClipFile::ActionResult::Changed)
					taken->Changed.push_back(entry.Name);
				const auto plan = std::find_if(planned.begin(), planned.end(), [&](const BlenderPlannedClip& clip) { return clip.Key == clips[index].Action.Key || clip.Key == entry.Key; });
				if (plan == planned.end() || entry.Key.empty())
					continue;
				taken->Keys.emplace_back(plan->Key, entry.Key);
				if (ModelClip* clip = FindClip(file, entry.Key); clip && clip->Name != plan->Name && clip->Action == plan->Key)
					file.Rename(entry.Key, plan->Name, own); // An unusable name leaves the action's
				if (plan->Mirror.empty())
					continue;
				std::string reason;
				if (const std::string mirror = file.AddMirror(entry.Key, plan->Mirror, own, &reason); mirror.empty())
					taken->Problems.push_back(fmt::format("The mirrored clip {} was not made: {}", plan->Mirror, reason));
				else
				{
					taken->Added.push_back(plan->Mirror);
					taken->Mirrors.emplace_back(plan->Key, mirror);
				}
			}
			if (frameRate)
				file.FrameRate = *frameRate;
			return true;
		};
		request.Finished = [written = work.Written](EditorContext&, ModelClipEditQueue::Outcome outcome) { *written = std::move(outcome); };
		context.GetModelClipEdits().Submit(context, std::move(request));
		if (work.Task)
			work.Task->Step = "Importing the clips...";
		work.At = SyncWork::Phase::Take;
	}

	void BlenderBridge::FinishTake(EditorContext& context, Model& model, SyncWork& work)
	{
		if (work.Request.Link)
		{
			Finish(work.Task, EditorCommandResult::Ok(DescribeModel(model)));
			return EndSync(model, nullptr);
		}
		const SyncWork::TakenClips none;
		const SyncWork::TakenClips& taken = work.Taken ? *work.Taken : none;
		for (const auto& [planned, key] : taken.Keys)
		{
			const auto plan = std::find_if(model.State.Planned.begin(), model.State.Planned.end(), [&planned](const BlenderPlannedClip& clip) { return clip.Key == planned; });
			if (plan == model.State.Planned.end())
				continue;
			if (!plan->Use.empty())
			{
				model.State.Uses.emplace_back(key, plan->Use);
				for (const auto& [mirrored, mirror] : taken.Mirrors)
				{
					if (mirrored == planned)
						model.State.Uses.emplace_back(mirror, SwapSides(plan->Use));
				}
			}
			model.State.Planned.erase(plan);
		}

		std::string text = DescribeTaken(taken.Added, taken.Changed);
		for (const std::string& sentence : taken.Renamed)
			text += fmt::format("{}{}", text.empty() ? "" : ", ", sentence);
		const bool took = !text.empty();
		if (took)
			text += ".";
		auto add = [&text](const std::string& sentence) { text += fmt::format("{}{}", text.empty() ? "" : " ", sentence); };
		NotificationLevel level = NotificationLevel::Success;
		for (const std::string& problem : taken.Problems)
		{
			level = NotificationLevel::Warning;
			add(fmt::format("{}.", problem));
		}
		// Once: while they wait, they are lines in the Asset tab.
		const std::vector<std::string>& names = work.NewlyWaiting;
		if (!names.empty())
		{
			level = NotificationLevel::Warning;
			add(fmt::format("{} changed too and {} for you.", Blender::ListNames(names), names.size() == 1 ? "waits" : "wait"));
		}
		if (work.NewlyWholeObject && work.FromWindow)
		{
			level = NotificationLevel::Warning;
			add(DescribeWholeObject(model.State.WholeObject));
		}
		if (text.empty())
			text = "Nothing changed in the clips.";
		if (work.Automatic && (took || level == NotificationLevel::Warning))
			Tell(context, model, level, text);
		if (work.Task)
		{
			nlohmann::json result = DescribeModel(model);
			result["added"] = taken.Added;
			result["changed"] = taken.Changed;
			result["renamed"] = taken.Renamed;
			result["problems"] = taken.Problems;
			result["text"] = text;
			Finish(work.Task, EditorCommandResult::Ok(std::move(result)));
		}
		if (work.Looked && work.Request.KeepSpeed == true && model.Window.Open)
			SetWindowRate(model, work.Looked->Result.Clips.FrameRate);
		EndSync(model, &text);
	}

	void BlenderBridge::SetWindowRate(const Model& model, double rate)
	{
		const int64_t id = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		JobSystem::SubmitIO([folder = model.Private, request = nlohmann::json { { "id", id }, { "rate", rate } }]()
		{
			std::string error;
			if (!BlenderWindow::Write(folder, "request.json", request, &error))
				ST_WARN("Blender's window was not told to go back to the clips' frame rate: {}", error);
		});
	}

	void BlenderBridge::Leave(EditorContext& context, Model& model, SyncWork& work)
	{
		for (std::string& clip : work.Request.Leave)
		{
			const BlenderWaitingClip* waiting = FindWaiting(model.State, clip);
			if (!waiting)
				return Fail(context, model, fmt::format("No clip '{}' waits", clip));
			clip = waiting->Version.Key;
		}
		std::vector<BlenderActionVersion> declined;
		for (const BlenderWaitingClip& clip : model.State.Waiting)
		{
			if (Contains(work.Request.Leave, clip.Version.Key))
				declined.push_back(clip.Version);
		}
		std::erase_if(model.State.Waiting, [&work](const BlenderWaitingClip& clip) { return Contains(work.Request.Leave, clip.Version.Key); });
		ModelClipEditQueue::Request request;
		request.Model = model.Handle;
		request.Edit = [declined = std::move(declined)](ModelClipFile& file, std::span<const ModelOwnClip> own, std::string&)
		{
			for (const BlenderActionVersion& version : declined)
				file.Decline(version.Key, version.Action, version.Fingerprint, own);
			return true;
		};
		work.Written = CreateRef<std::optional<ModelClipEditQueue::Outcome>>();
		request.Finished = [written = work.Written](EditorContext&, ModelClipEditQueue::Outcome outcome) { *written = std::move(outcome); };
		context.GetModelClipEdits().Submit(context, std::move(request));
		work.At = SyncWork::Phase::Take;
	}

	void BlenderBridge::Link(EditorContext& context, Model& model, SyncWork& work, const std::filesystem::path& blend)
	{
		std::error_code error;
		const std::filesystem::path relative = blend.empty() ? std::filesystem::path() : std::filesystem::relative(blend, model.Default.parent_path(), error);
		const std::string link = error || relative.is_absolute() ? std::string() : FileSystem::ToUTF8(relative.generic_wstring());
		// The clips' file goes with the project; a path to another drive would lead nowhere on another machine, so this one keeps it.
		const std::string elsewhere = link.empty() ? FileSystem::ToUTF8(blend) : std::string();
		if (!elsewhere.empty() && model.Private.empty())
			return Fail(context, model, "The file is on another drive than the project, and this system has no folder of your own to remember that in");
		if (blend.empty())
			model.State = BlenderLinkState();
		model.Blend = blend;
		model.Stamp = work.Looked ? std::optional(work.Looked->Result.Stamp) : std::nullopt;
		ModelClipEditQueue::Request request;
		request.Model = model.Handle;
		request.Edit = [link, rate = work.LinkRate](ModelClipFile& file, std::span<const ModelOwnClip>, std::string&)
		{
			file.Blend = link;
			if (rate)
				file.FrameRate = *rate;
			return true;
		};
		work.Written = CreateRef<std::optional<ModelClipEditQueue::Outcome>>();
		request.Finished = [written = work.Written, handle = model.Handle, name = blend.empty() ? std::string("Unlink the Blender File")
			: fmt::format("Use {}", GetFileName(blend))](EditorContext& context, ModelClipEditQueue::Outcome outcome)
		{
			if (!outcome.Failure && !outcome.Change.IsEmpty())
				context.GetUndoStack().Record(CreateScope<ModelClipAction>(context, *context.GetAssetManager(), name, handle, outcome.Change));
			*written = std::move(outcome);
		};
		if (!model.Private.empty())
		{
			JobSystem::SubmitIO([folder = model.Private, elsewhere]()
			{
				std::string error;
				if ((!elsewhere.empty() || FileSystem::Exists(folder / "link.json")) && !BlenderWindow::Write(folder, "link.json", { { "blend", elsewhere } }, &error))
					ST_WARN("The link to a Blender file on another drive was not kept: {}", error);
			});
		}
		context.GetModelClipEdits().Submit(context, std::move(request));
		work.At = SyncWork::Phase::Take;
	}

}
