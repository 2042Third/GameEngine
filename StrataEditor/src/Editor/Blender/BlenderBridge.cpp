#include "Editor/Blender/BlenderBridge.h"

#include "Editor/Blender/BlenderBridgeParts.h"
#include "Editor/AssetReferences.h"

#include <Strata/Asset/GltfImporter.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Profiling.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/PropertyJson.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace Strata
{

	namespace
	{

		// How often the linked files are looked at: a save shows in the game within the shorter one and Blender's export.
		constexpr std::chrono::milliseconds c_PollWithWindow { 200 };
		constexpr std::chrono::milliseconds c_PollWithoutWindow { 1000 };
		constexpr std::chrono::milliseconds c_PollWhileWaiting { 50 };
		constexpr size_t c_ModelsPerFrame = 32; // Whose import records are read

	}

	BlenderBridge::BlenderBridge() = default;
	BlenderBridge::~BlenderBridge() = default;

	BlenderBridge::Model* BlenderBridge::Find(AssetHandle model) const
	{
		const auto found = m_Models.find(model);
		return found != m_Models.end() ? found->second.get() : nullptr;
	}

	BlenderBridge::Model& BlenderBridge::Ensure(const EditorContext& context, AssetHandle handle)
	{
		Scope<Model>& model = m_Models[handle];
		if (!model)
		{
			model = CreateScope<Model>();
			model->Handle = handle;
			model->Folder = ModelClipEdit::GetLocalDirectory(context, handle);
			model->Private = BlenderWindow::GetFolder(context.GetProject()->GetProjectDirectory(), handle);
		}
		// It may have moved.
		std::filesystem::path path = context.GetAssetManager()->GetAbsolutePath(handle);
		model->Default = path.replace_extension(".blend");
		return *model;
	}

	void BlenderBridge::Discover(EditorContext& context)
	{
		const EditorAssetManager& assets = *context.GetAssetManager();
		const Clock::time_point now = Clock::now();
		if (const uint64_t version = assets.GetChangeVersion(); version != m_AssetsVersion && now >= m_NextDiscovery && !assets.IsScanning())
		{
			m_AssetsVersion = version;
			m_NextDiscovery = now + std::chrono::milliseconds(500);
			m_ToLookAt.clear();
			for (const AssetMetadata& metadata : assets.GetAllMetadata(AssetType::Model))
			{
				if (!metadata.IsSubAsset())
					m_ToLookAt.push_back(metadata.Handle);
			}
			std::erase_if(m_Models, [&assets](const auto& entry) { return !assets.IsHandleValid(entry.first) && !entry.second->Editing && !entry.second->Syncing; });
		}
		for (size_t count = 0; count < c_ModelsPerFrame && !m_ToLookAt.empty(); count++)
		{
			const AssetHandle handle = m_ToLookAt.front();
			m_ToLookAt.pop_front();
			const std::optional<nlohmann::json> record = assets.GetImportRecord(handle);
			if (!record || (!GltfImporter::HasBones(*record) && !m_Models.contains(handle)))
				continue;
			Model& model = Ensure(context, handle);
			if (std::string link = GltfImporter::FindBlend(*record); link != model.LinkText)
			{
				model.LinkText = std::move(link);
				model.Relink = model.Loaded;
				if (model.Relink)
					m_NextPoll = now;
			}
			if (!assets.IsImportPending(handle))
				FindLostClips(context, model);
			model.Dirty = true;
		}
	}

	void BlenderBridge::FindLostClips(EditorContext& context, Model& model)
	{
		const EditorAssetManager& assets = *context.GetAssetManager();
		std::map<std::string, std::string> clips;
		const AssetImportInfo info = assets.GetImportInfo(model.Handle);
		if (!info.Imported || !info.Error.empty())
			return;
		for (AssetHandle subAsset : info.SubAssets)
		{
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(subAsset);
			if (metadata && metadata->Type == AssetType::AnimationClip && metadata->SubAssetKey.starts_with(ModelClipFile::c_SubAssetPrefix))
				clips.emplace(metadata->SubAssetKey.substr(ModelClipFile::c_SubAssetPrefix.size()), metadata->Name);
		}
		std::vector<std::string> lost;
		std::vector<AssetReferencer> users;
		for (const auto& [key, name] : model.Clips)
		{
			if (clips.contains(key) || model.Lost.contains(key))
				continue;
			std::vector<AssetReferencer> referencers = AssetReferences::Find(context, { GetClipHandle(model.Handle, key) }, { model.Handle });
			if (referencers.empty())
				continue;
			model.Lost.emplace(key, name);
			lost.push_back(name);
			users.insert(users.end(), referencers.begin(), referencers.end());
		}
		std::erase_if(model.Lost, [&clips](const auto& entry) { return clips.contains(entry.first); });
		model.Clips = std::move(clips);
		if (!lost.empty())
		{
			// Whatever made the clips go, it was no command of the person here: those refuse while a clip is used.
			Tell(context, model, NotificationLevel::Warning, fmt::format("The model's file no longer has {}, which {} uses. Bring the file back from version control, "
				"or choose another clip there.", Blender::ListNames(lost), AssetReferences::Describe(users)));
		}
	}

	//////////////////////////////////////////////////////////////////////////
	// Watching the files
	//////////////////////////////////////////////////////////////////////////

	void BlenderBridge::UpdatePoll(EditorContext& context)
	{
		if (m_Poll)
		{
			if (!m_Poll->Done.load(std::memory_order_acquire))
				return;
			ApplyPoll(context);
			m_Poll.reset();
		}
		const Clock::time_point now = Clock::now();
		if (now < m_NextPoll)
			return;
		const Ref<Poll> poll = CreateRef<Poll>();
		bool window = false;
		bool waiting = false;
		for (const auto& [handle, model] : m_Models)
		{
			if (model->Loaded && !model->IsLinked() && !model->Relink)
				continue;
			window |= model->Window.Open || model->Syncing;
			waiting |= model->Editing != nullptr || !model->Loaded;
			Poll::Item& item = poll->Items.emplace_back();
			item.Handle = handle;
			item.Folder = model->Folder;
			item.Private = model->Private;
			item.ModelFolder = model->Default.parent_path();
			item.LinkText = model->LinkText;
			item.Load = !model->Loaded || model->Relink;
			item.Blend = model->Blend;
			model->Relink = false;
		}
		m_NextPoll = now + (waiting ? c_PollWhileWaiting : window ? c_PollWithWindow : c_PollWithoutWindow);
		if (poll->Items.empty())
			return;
		m_Poll = poll;
		JobSystem::SubmitIO([poll]()
		{
			for (Poll::Item& item : poll->Items)
			{
				try
				{
					if (item.Load)
					{
						const std::optional<std::string> text = FileSystem::ReadText(item.Folder / BlenderLinkState::c_FileName);
						const std::optional<nlohmann::json> json = text ? JsonUtils::Parse(*text) : std::nullopt;
						item.State = json ? BlenderLinkState::FromJson(*json) : BlenderLinkState();
						item.Blend.clear();
						if (!item.LinkText.empty())
							item.Blend = (item.ModelFolder / FileSystem::FromUTF8(item.LinkText)).lexically_normal();
						else if (!item.Private.empty())
							item.Blend = FileSystem::FromUTF8(BlenderWindow::ReadElsewhere(item.Private));
					}
					if (item.Blend.empty())
						continue;
					item.Stamp = GetStamp(item.Blend);
					if (!item.Private.empty())
						item.Window = BlenderWindow::ReadState(item.Private, item.Blend);
				}
				catch (const std::exception& exception)
				{
					ST_WARN("'{}' could not be looked at: {}", FileSystem::ToUTF8(item.Blend), exception.what());
				}
			}
			poll->Done.store(true, std::memory_order_release);
		});
	}

	void BlenderBridge::ApplyPoll(EditorContext& context)
	{
		for (Poll::Item& item : m_Poll->Items)
		{
			Model* model = Find(item.Handle);
			// Linked anew meanwhile: the next look tells.
			if (!model || (!item.Load && item.Blend != model->Blend))
				continue;
			if (item.Load)
			{
				if (item.LinkText != model->LinkText)
				{
					model->Relink = true;
					continue;
				}
				// A link this editor makes sets the state itself, before the import that names it.
				if (!model->Loaded || item.Blend != model->Blend)
				{
					model->State = std::move(*item.State);
					model->Blend = item.Blend;
					const std::string blend = FileSystem::ToUTF8(model->Blend);
					if (model->State.Blend != blend)
					{
						// Another file than the state is about (a clone, an undone link): nothing is known about it but how it is now.
						model->State = BlenderLinkState();
						model->State.Blend = blend;
						model->State.Own = model->Blend != model->Default;
						if (item.Stamp)
							model->State.Seen = *item.Stamp;
						if (model->IsLinked())
							SaveState(*model);
					}
				}
				model->Loaded = true;
				model->Dirty = true;
			}
			if (model->Window.Open != item.Window.Open)
				model->Dirty = true;
			model->Stamp = item.Stamp;
			model->Window = std::move(item.Window);
			if (model->Window.Open)
				model->WindowSeen = Clock::now();
			if (model->Stamp && *model->Stamp != model->State.Seen && !model->Syncing && !model->Editing && model->NextSyncs.empty() && model->NextEdits.empty()
				&& !context.GetAssetManager()->IsImportPending(model->Handle))
			{
				SyncRequest request;
				request.Model = model->Handle;
				StartSync(context, *model, std::move(request), true, nullptr);
			}
		}
	}

	//////////////////////////////////////////////////////////////////////////
	// What the person sees of it
	//////////////////////////////////////////////////////////////////////////

	void BlenderBridge::Tell(EditorContext& context, Model& model, NotificationLevel level, std::string text)
	{
		EditorNotification notification;
		notification.Level = level;
		notification.Title = GetModelName(*context.GetAssetManager(), model.Handle);
		notification.Message = std::move(text);
		notification.Asset = model.Handle;
		notification.WaitsForPerson = true; // They are in Blender
		model.Notification = context.GetNotifications().Replace(model.Notification, std::move(notification));
		model.Dirty = true;
	}

	void BlenderBridge::RebuildNotes(EditorContext& context, Model& model)
	{
		const EditorAssetManager& assets = *context.GetAssetManager();
		const std::string asset = UUIDToJson(model.Handle).get<std::string>();
		const BlenderLinkState& state = model.State;
		std::vector<BlenderNote> notes;
		auto sync = [&asset](nlohmann::json parameters)
		{
			parameters["asset"] = asset;
			return parameters;
		};
		const std::string file = GetFileName(model.Blend);

		const Ref<BlenderTask> task = model.Editing ? model.Editing->Task : model.Syncing ? model.Syncing->Task : nullptr;
		if (task && !task->Step.empty())
			notes.push_back({ "working", NotificationLevel::Info, task->Step, {} });
		else if (model.Syncing)
			notes.push_back({ "working", NotificationLevel::Info, fmt::format("Looking at what changed in {}...", file), {} });

		if (!model.Lost.empty())
		{
			std::vector<std::string> names;
			for (const auto& [key, name] : model.Lost)
				names.push_back(name);
			notes.push_back({ "lost", NotificationLevel::Warning, fmt::format("The model's file no longer has {}, which something still uses", Blender::ListNames(names)), {} });
		}
		if (model.IsLinked() && state.AskedRate && !model.Syncing)
		{
			notes.push_back({ "rate", NotificationLevel::Warning, fmt::format("The file now runs at {} frames a second; all clips would play at another speed.",
				Blender::ToString(*state.AskedRate)), {
				{ "keep", "Keep Their Speed", "The clips stay as fast as they are. An open Blender window goes back to their frame rate.", "blender.sync", sync({ { "rate", "keep" } }), true },
				{ "use", "Use the New Speed", "Every clip is taken again as it plays in Blender now", "blender.sync", sync({ { "rate", "use" } }) } } });
		}
		else if (model.IsLinked() && state.Changed && !model.Syncing)
		{
			notes.push_back({ "changed", state.Problem.empty() ? NotificationLevel::Info : NotificationLevel::Warning,
				state.Problem.empty() ? fmt::format("Changes in {}", file) : state.Problem,
				{ { "bringIn", state.Problem.empty() ? "Bring In" : "Try Again", "Take the clips that changed in the Blender file", "blender.sync", sync(nlohmann::json::object()), true } } });
		}
		auto addWaiting = [&](const char* id, const char* one, const char* many, auto&& belongs)
		{
			std::vector<std::string> names;
			nlohmann::json keys = nlohmann::json::array();
			for (const BlenderWaitingClip& clip : state.Waiting)
			{
				if (!belongs(clip))
					continue;
				names.push_back(clip.Name);
				keys.push_back(clip.Version.Key);
			}
			if (names.empty() || model.Syncing)
				return;
			notes.push_back({ id, NotificationLevel::Info, fmt::format("{} {}", Blender::ListNames(names), names.size() == 1 ? one : many), {
				{ "bringIn", "Bring In", "Take what the Blender file has", "blender.sync", sync({ { "clips", keys } }), true },
				{ "leave", "Leave", "Keep the clips as they are here, until they change in Blender again", "blender.sync", sync({ { "leave", keys } }) } } });
		};
		addWaiting("newInFile", "is in the Blender file and not in the model yet", "are in the Blender file and not in the model yet", [](const BlenderWaitingClip& clip) { return clip.New; });
		addWaiting("replaces", "differs in the Blender file and was not open there. Replace it?", "differ in the Blender file and were not open there. Replace them?",
			[](const BlenderWaitingClip& clip) { return !clip.New && !clip.Small; });
		addWaiting("small", "differs a little in the Blender file, no more than its leg controls do", "differ a little in the Blender file, no more than its leg controls do",
			[](const BlenderWaitingClip& clip) { return !clip.New && clip.Small; });
		if (!state.WholeObject.empty())
			notes.push_back({ "wholeObject", NotificationLevel::Warning, DescribeWholeObject(state.WholeObject), {} });
		if (!state.Missing.empty())
		{
			notes.push_back({ "missing", NotificationLevel::Info, fmt::format("{} {} no longer in the Blender file; Strata keeps {}", Blender::ListNames(state.Missing),
				state.Missing.size() == 1 ? "is" : "are", state.Missing.size() == 1 ? "it" : "them"), {} });
		}

		// Clips made for the game that nothing plays yet.
		std::vector<AssetHandle> made;
		if (const std::optional<nlohmann::json> record = assets.GetImportRecord(model.Handle))
		{
			for (AssetHandle subAsset : assets.GetImportInfo(model.Handle).SubAssets)
			{
				const std::optional<AssetMetadata> metadata = assets.GetMetadata(subAsset);
				if (!metadata || metadata->Type != AssetType::AnimationClip || GltfImporter::FindClipOrigin(*record, metadata->SubAssetKey) == ModelClipOrigin::Model)
					continue;
				const std::vector<ModelOwnClip> own = GltfImporter::FindOwnClips(*record);
				const std::string_view key = std::string_view(metadata->SubAssetKey).substr(ModelClipFile::c_SubAssetPrefix.size());
				const std::vector<AssetHandle> referencers = assets.GetReferencers(subAsset);
				const bool used = std::any_of(referencers.begin(), referencers.end(), [&](AssetHandle referencer)
				{
					const std::optional<AssetMetadata> user = assets.GetMetadata(referencer);
					return referencer != model.Handle && (!user || user->Parent != model.Handle);
				});
				if (!used && !ModelClipFile::IsOwn(key, own))
					made.push_back(subAsset);
			}
		}
		if (const Ref<Scene>& scene = context.GetEditScene(); scene && !made.empty())
		{
			const std::unordered_set<AssetHandle> wanted(made.begin(), made.end());
			for (const SceneEntityReference& reference : AssetReferences::FindInScene(*scene, wanted))
				std::erase(made, reference.Asset);
		}
		if (!made.empty())
		{
			std::vector<std::string> names;
			for (AssetHandle clip : made)
				names.push_back(assets.GetMetadata(clip)->Name);
			notes.push_back({ "unused", NotificationLevel::Success, fmt::format("New, not used yet: {}", Blender::ListNames(names)), {
				{ "play", "Play", fmt::format("Play {} on the character in the Scene view", names.front()), "clip.play", { { "clip", UUIDToJson(made.front()) } }, true } } });
		}

		const auto same = [](const BlenderNote& first, const BlenderNote& second)
		{
			return first.ID == second.ID && first.Level == second.Level && first.Text == second.Text && first.Buttons.size() == second.Buttons.size()
				&& std::equal(first.Buttons.begin(), first.Buttons.end(), second.Buttons.begin(), [](const BlenderNote::Button& a, const BlenderNote::Button& b)
				{
					return a.ID == b.ID && a.Label == b.Label && a.Parameters == b.Parameters;
				});
		};
		if (!std::equal(notes.begin(), notes.end(), model.Notes.begin(), model.Notes.end(), same) || made != model.Unused)
			m_Version++;
		model.Notes = std::move(notes);
		model.Unused = std::move(made);
	}

	const std::vector<BlenderNote>& BlenderBridge::GetNotes(EditorContext& context, AssetHandle handle)
	{
		static const std::vector<BlenderNote> s_None;
		Model* model = Find(handle);
		if (!model || !context.GetAssetManager())
			return s_None;
		// What uses a clip changes with any edit of the scene, which has no version for that: looked up again now and then.
		const Clock::time_point now = Clock::now();
		const uint64_t version = context.GetAssetManager()->GetChangeVersion();
		if (model->Dirty || version != model->AssetsVersion || now >= model->NextNotes)
		{
			model->Dirty = false;
			model->AssetsVersion = version;
			model->NextNotes = now + std::chrono::seconds(1);
			RebuildNotes(context, *model);
		}
		return model->Notes;
	}

	const std::vector<AssetHandle>& BlenderBridge::GetUnusedClips(EditorContext& context, AssetHandle handle)
	{
		static const std::vector<AssetHandle> s_None;
		GetNotes(context, handle);
		const Model* model = Find(handle);
		return model ? model->Unused : s_None;
	}

	nlohmann::json BlenderBridge::DescribeModel(const Model& model)
	{
		nlohmann::json waiting = nlohmann::json::array();
		for (const BlenderWaitingClip& clip : model.State.Waiting)
			waiting.push_back({ { "clip", clip.Version.Key }, { "name", clip.Name }, { "new", clip.New }, { "small", clip.Small }, { "degrees", clip.Degrees } });
		return { { "model", UUIDToJson(model.Handle) }, { "blend", model.IsLinked() ? nlohmann::json(FileSystem::ToUTF8(model.Blend)) : nlohmann::json(nullptr) },
			{ "own", model.IsLinked() && model.State.Own }, { "windowOpen", model.Window.Open }, { "changed", model.State.Changed },
			{ "problem", model.State.Problem.empty() ? nlohmann::json(nullptr) : nlohmann::json(model.State.Problem) }, { "waiting", std::move(waiting) },
			{ "wholeObject", model.State.WholeObject }, { "missing", model.State.Missing } };
	}

	nlohmann::json BlenderBridge::Describe(EditorContext& context, AssetHandle handle)
	{
		const std::string unavailable = DescribeUnavailable(context, handle);
		const std::vector<BlenderNote>& notes = GetNotes(context, handle);
		const Model* model = Find(handle);
		nlohmann::json described = model ? DescribeModel(*model) : nlohmann::json { { "model", UUIDToJson(handle) }, { "blend", nullptr } };
		described["unavailable"] = unavailable.empty() ? nlohmann::json(nullptr) : nlohmann::json(unavailable);
		described["notes"] = nlohmann::json::array();
		for (const BlenderNote& note : notes)
		{
			nlohmann::json buttons = nlohmann::json::array();
			for (const BlenderNote::Button& button : note.Buttons)
				buttons.push_back({ { "label", button.Label }, { "command", button.Command }, { "parameters", button.Parameters } });
			described["notes"].push_back({ { "id", note.ID }, { "text", note.Text }, { "actions", std::move(buttons) } });
		}
		return described;
	}

	std::filesystem::path BlenderBridge::GetBlendFile(AssetHandle handle) const
	{
		const Model* model = Find(handle);
		return model ? model->Blend : std::filesystem::path();
	}

	bool BlenderBridge::IsOwnFile(AssetHandle handle) const
	{
		const Model* model = Find(handle);
		return model && model->IsLinked() && model->State.Own;
	}

	bool BlenderBridge::IsWindowOpen(AssetHandle handle) const
	{
		const Model* model = Find(handle);
		return model && model->Window.Open;
	}

	std::string BlenderBridge::GetUse(AssetHandle handle, std::string_view key) const
	{
		const Model* model = Find(handle);
		if (!model)
			return {};
		const auto found = std::find_if(model->State.Uses.begin(), model->State.Uses.end(), [key](const auto& entry) { return entry.first == key; });
		return found != model->State.Uses.end() ? found->second : std::string();
	}

	//////////////////////////////////////////////////////////////////////////
	// The frame
	//////////////////////////////////////////////////////////////////////////

	void BlenderBridge::SaveState(const Model& model)
	{
		const std::filesystem::path path = model.Folder / BlenderLinkState::c_FileName;
		std::string text = JsonUtils::Dump(model.State.ToJson());
		// Only the newest version of a file matters.
		if (const auto waiting = std::find_if(m_Writes.begin(), m_Writes.end(), [&path](const Write& write) { return write.Path == path; }); waiting != m_Writes.end())
			waiting->Text = std::move(text);
		else
			m_Writes.push_back({ path, std::move(text) });
	}

	void BlenderBridge::UpdateWrites(bool wait)
	{
		while (m_WriteJob || !m_Writes.empty())
		{
			if (m_WriteJob)
			{
				if (wait)
					JobSystem::Wait(m_WriteJob->Handle);
				else if (!m_WriteJob->Done.load(std::memory_order_acquire))
					return;
				m_WriteJob.reset();
				continue;
			}
			m_WriteJob = CreateRef<WriteJob>();
			m_WriteJob->Handle = JobSystem::SubmitIO([job = m_WriteJob.get(), keep = m_WriteJob, write = std::move(m_Writes.front())]()
			{
				if (!FileSystem::WriteText(write.Path, write.Text))
					ST_WARN("'{}' cannot be written: what Strata knows about a Blender file is lost with the project's closing", FileSystem::ToUTF8(write.Path));
				job->Done.store(true, std::memory_order_release);
			});
			m_Writes.pop_front();
			if (!wait)
				return;
		}
	}

	void BlenderBridge::Update(EditorContext& context)
	{
		if (!context.GetProject() || !context.GetAssetManager())
			return;
		ST_PROFILE_FUNCTION();
		Discover(context);
		UpdatePoll(context);
		for (const auto& [handle, model] : m_Models)
		{
			UpdateSync(context, *model);
			UpdateEdit(context, *model);
		}
		UpdateWrites(false);
	}

	void BlenderBridge::Close()
	{
		const auto cancel = [](const Ref<BlenderTask>& task) { Finish(task, EditorCommandResult::Fail("The project closed", EditorCommandError::Cancelled)); };
		for (const auto& [handle, model] : m_Models)
		{
			if (model->Editing)
				cancel(model->Editing->Task);
			if (model->Syncing)
				cancel(model->Syncing->Task);
			for (const Scope<EditWork>& work : model->NextEdits)
				cancel(work->Task);
			for (const auto& [request, task] : model->NextSyncs)
				cancel(task);
		}
		UpdateWrites(true);
		m_Models.clear();
		m_ToLookAt.clear();
		m_Poll.reset();
		m_AssetsVersion = 0;
		m_NextDiscovery = m_NextPoll = {};
		m_Version++;
	}

	bool BlenderBridge::IsBusy() const
	{
		return std::any_of(m_Models.begin(), m_Models.end(), [](const auto& entry)
		{
			const Model& model = *entry.second;
			return model.Editing || model.Syncing || !model.NextEdits.empty() || !model.NextSyncs.empty();
		});
	}

}
