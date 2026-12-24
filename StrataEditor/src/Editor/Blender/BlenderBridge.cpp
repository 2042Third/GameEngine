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
		// A state that cannot be written: Windows replaces no file another program reads at that moment (a virus scanner, a search index).
		constexpr std::chrono::milliseconds c_WriteAgainAfter { 100 };
		constexpr uint32_t c_MostWriteAttempts = 50;
		constexpr size_t c_ModelsPerFrame = 32; // Whose import records are read
		constexpr std::chrono::seconds c_GoneAfter { 2 };
		constexpr size_t c_MostNoteButtons = 3; // For single clips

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
		// It may have moved, and a link is relative to it.
		std::filesystem::path path = context.GetAssetManager()->GetAbsolutePath(handle);
		path.replace_extension(".blend");
		if (path != model->Default)
		{
			model->Default = std::move(path);
			if (model->Loaded)
				Follow(*model, model->LinkText);
		}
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
			std::erase_if(m_Models, [&assets](const auto& entry)
			{
				Model& model = *entry.second;
				if (assets.IsHandleValid(entry.first) || model.Editing || model.Syncing)
					return false;
				CancelAll(model, "The model is no longer in the project");
				return true;
			});
		}
		for (size_t count = std::min(c_ModelsPerFrame, m_ToLookAt.size()); count > 0; count--)
		{
			const AssetHandle handle = m_ToLookAt.front();
			m_ToLookAt.pop_front();
			if (!assets.IsHandleValid(handle))
				continue;
			if (assets.IsImportPending(handle) && m_Models.contains(handle))
			{
				m_ToLookAt.push_back(handle); // What the last import says no longer holds
				continue;
			}
			const std::optional<nlohmann::json> record = assets.GetImportRecord(handle);
			if (!record || (!GltfImporter::HasBones(*record) && !m_Models.contains(handle)))
				continue;
			Model& model = Ensure(context, handle);
			if (std::string link = GltfImporter::FindBlend(*record); link != model.LinkText)
				Follow(model, std::move(link));
			if (!assets.IsImportPending(handle))
				FindLostClips(context, model);
			model.Dirty = true;
		}
	}

	void BlenderBridge::Follow(Model& model, std::string link)
	{
		model.LinkText = std::move(link);
		model.LinkVersion++;
		model.Relink = true;
		m_NextPoll = Clock::now();
	}

	bool BlenderBridge::FollowImport(EditorContext& context, Model& model)
	{
		const EditorAssetManager& assets = *context.GetAssetManager();
		if (context.GetModelClipEdits().HasEdits(model.Handle) || assets.IsImportPending(model.Handle))
			return false;
		if (const std::optional<nlohmann::json> record = assets.GetImportRecord(model.Handle))
		{
			if (std::string link = GltfImporter::FindBlend(*record); link != model.LinkText)
				Follow(model, std::move(link));
		}
		return model.IsReady();
	}

	std::optional<std::map<std::string, std::string>> BlenderBridge::GetImportedClips(const EditorAssetManager& assets, AssetHandle model)
	{
		const AssetImportInfo info = assets.GetImportInfo(model);
		if (!info.Imported || !info.Error.empty())
			return std::nullopt;
		std::map<std::string, std::string> clips;
		for (AssetHandle subAsset : info.SubAssets)
		{
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(subAsset);
			if (metadata && metadata->Type == AssetType::AnimationClip && metadata->SubAssetKey.starts_with(ModelClipFile::c_SubAssetPrefix))
				clips.emplace(metadata->SubAssetKey.substr(ModelClipFile::c_SubAssetPrefix.size()), metadata->Name);
		}
		return clips;
	}

	void BlenderBridge::FindLostClips(EditorContext& context, Model& model)
	{
		if (!model.Loaded)
			return; // Looked at again then: the state holds what was lost before
		std::optional<std::map<std::string, std::string>> found = GetImportedClips(*context.GetAssetManager(), model.Handle);
		if (!found)
			return;
		std::map<std::string, std::string>& clips = *found;
		const auto findUsers = [&](const std::string& key) { return AssetReferences::Find(context, { GetClipHandle(model.Handle, key) }, { model.Handle }); };
		const size_t known = std::erase_if(model.State.Lost, [&](const auto& entry) { return clips.contains(entry.first) || findUsers(entry.first).empty(); });
		std::vector<std::string> lost;
		std::vector<AssetReferencer> users;
		for (const auto& [key, name] : model.Clips)
		{
			if (clips.contains(key) || std::any_of(model.State.Lost.begin(), model.State.Lost.end(), [&key](const auto& entry) { return entry.first == key; }))
				continue;
			std::vector<AssetReferencer> referencers = findUsers(key);
			if (referencers.empty())
				continue;
			model.State.Lost.emplace_back(key, name);
			lost.push_back(name);
			users.insert(users.end(), referencers.begin(), referencers.end());
		}
		model.Clips = std::move(clips);
		if (known > 0 || !lost.empty())
			SaveState(model);
		if (!lost.empty())
		{
			// Whatever made the clips go, it was no command of the person here: those refuse while a clip is used.
			Tell(context, model, NotificationLevel::Warning, fmt::format("The model's file no longer has {}, which {} uses. Bring the clip in from its Blender file "
				"(Use My .blend...), bring the model's file back from version control, or choose another clip there.", Blender::ListNames(lost), AssetReferences::Describe(users)));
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
			// A model that moved finds its file only by the link its next import reads: until then its folder and its link do not
			// belong together.
			if (model->Loaded && !model->IsReady())
			{
				if (context.GetAssetManager()->IsImportPending(handle))
					continue;
				FollowImport(context, *model);
			}
			const bool follows = !model->IsReady();
			if (!follows && !model->IsLinked())
				continue;
			window |= model->Window.Open || model->Syncing;
			waiting |= model->Editing != nullptr || follows;
			PollItem& item = poll->Items.emplace_back();
			item.Handle = handle;
			item.Folder = model->Folder;
			item.Private = model->Private;
			item.Default = model->Default;
			item.LinkText = model->LinkText;
			item.LinkVersion = model->LinkVersion;
			item.Load = !model->Loaded;
			item.Follow = follows;
			item.Blend = model->Blend;
		}
		m_NextPoll = now + (waiting ? c_PollWhileWaiting : window ? c_PollWithWindow : c_PollWithoutWindow);
		if (poll->Items.empty())
			return;
		m_Poll = poll;
		JobSystem::SubmitIO([poll]()
		{
			for (PollItem& item : poll->Items)
			{
				try
				{
					if (item.Load)
					{
						const std::optional<std::string> text = FileSystem::ReadText(item.Folder / BlenderLinkState::c_FileName);
						const std::optional<nlohmann::json> json = text ? JsonUtils::Parse(*text) : std::nullopt;
						item.State = json ? BlenderLinkState::FromJson(*json) : BlenderLinkState();
					}
					if (item.Follow)
					{
						item.Blend.clear();
						if (!item.LinkText.empty())
						{
							item.Blend = ModelClipFile::ResolveLink(item.LinkText, item.Default.parent_path());
							if (item.Blend.empty())
								ST_WARN("The Blender file '{}' that the clips of '{}' name is not looked at: it shares no folder with the model", item.LinkText, FileSystem::ToUTF8(item.Default.stem()));
						}
						else if (!item.Private.empty())
							item.Blend = FileSystem::FromUTF8(BlenderWindow::ReadElsewhere(item.Private));
						// "models/robot.blend" can be the same file, or a link to it.
						item.Own = !item.Blend.empty() && item.Blend != item.Default && !FileSystem::IsSameFile(item.Blend, item.Default);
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
		for (PollItem& item : m_Poll->Items)
		{
			Model* model = Find(item.Handle);
			// Linked anew meanwhile: the next look tells.
			if (!model || item.LinkVersion != model->LinkVersion)
				continue;
			if (item.Follow)
			{
				if (model->Editing || model->Syncing)
					continue; // It ends with a state of its own, or gives way
				if (item.Load)
					model->State = std::move(*item.State);
				ApplyLink(*model, item);
				if (item.Load)
					m_ToLookAt.push_back(model->Handle); // FindLostClips
				model->Loaded = true;
				model->Relink = false;
				model->Dirty = true;
			}
			if (model->Window.Open != item.Window.Open || model->Stamp.has_value() != item.Stamp.has_value())
				model->Dirty = true;
			model->Stamp = item.Stamp;
			if (!model->IsLinked() || model->Stamp)
				model->GoneSince.reset();
			else if (!model->GoneSince)
				model->GoneSince = Clock::now();
			model->Window = std::move(item.Window);
			if (model->Window.Open)
				model->WindowSeen = Clock::now();
			if (model->Stamp && *model->Stamp != model->State.Seen && !model->Syncing && !model->Editing && model->NextSyncs.empty() && model->NextEdits.empty()
				&& !context.GetAssetManager()->IsImportPending(model->Handle) && !context.GetModelClipEdits().HasEdits(model->Handle))
			{
				SyncRequest request;
				request.Model = model->Handle;
				StartSync(context, *model, std::move(request), true, nullptr);
			}
		}
	}

	void BlenderBridge::ApplyLink(Model& model, const PollItem& item)
	{
		model.Blend = item.Blend;
		const std::string blend = FileSystem::ToUTF8(model.Blend);
		// The same file by its place (the model moved, and its link with it) or by its link (the whole project moved, or its folders
		// are spelled another way now). Else nothing is known about it but how it is now: a clone, an undone link.
		const bool known = model.IsLinked() && !model.State.Blend.empty() && (model.State.Blend == blend || (!item.LinkText.empty() && model.State.Link == item.LinkText));
		if (known && model.State.Blend == blend && model.State.Link == item.LinkText)
			return;
		if (known)
		{
			model.State.Blend = blend;
			model.State.Link = item.LinkText;
		}
		else
		{
			if (!model.IsLinked() && model.State.Blend.empty())
				return;
			model.State = model.State.StartOver(blend, item.LinkText);
			model.State.Own = item.Own;
			if (item.Stamp)
				model.State.Seen = *item.Stamp;
		}
		SaveState(model);
	}

	//////////////////////////////////////////////////////////////////////////
	// What the person sees of it
	//////////////////////////////////////////////////////////////////////////

	void BlenderBridge::Tell(EditorContext& context, Model& model, NotificationLevel level, std::string text, bool away)
	{
		EditorNotification notification;
		notification.Level = level;
		notification.Title = GetModelName(*context.GetAssetManager(), model.Handle);
		notification.Message = std::move(text);
		notification.Asset = model.Handle;
		notification.WaitsForPerson = away;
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

		if (!state.Lost.empty())
		{
			std::vector<std::string> names;
			for (const auto& [key, name] : state.Lost)
				names.push_back(name);
			notes.push_back({ "lost", NotificationLevel::Warning, fmt::format("The model's file no longer has {}, which something still uses", Blender::ListNames(names)), {} });
		}
		const bool idle = !model.Syncing && !model.Editing;
		if (idle && model.GoneSince && Clock::now() - *model.GoneSince >= c_GoneAfter)
		{
			if (state.Own)
				notes.push_back({ "gone", NotificationLevel::Warning, fmt::format("{} is not there any more. Bring it back, or choose another file (Use My .blend...)", file), {} });
			else
			{
				notes.push_back({ "gone", NotificationLevel::Info, fmt::format("{} is gone. The clips stay, and Strata can make the file again", file), {
					{ "make", "Make It Again", "From the model and the clips you made", "blender.edit", sync({ { "open", false } }), true } } });
			}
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
				state.Problem.empty() ? fmt::format("Changes in {} that are not here yet", file) : state.Problem,
				{ { "bringIn", state.Problem.empty() ? "Bring In" : "Try Again", "Take the clips that changed in the Blender file", "blender.sync", sync(nlohmann::json::object()), true } } });
		}
		// Asked for, and Blender closed without a save that has it.
		if (idle && model.IsLinked() && model.Stamp == state.Seen && !model.Window.Open)
		{
			for (const BlenderPlannedClip& clip : state.Planned)
			{
				if (clip.Saved)
					continue;
				nlohmann::json again = sync({ { "name", clip.Name } });
				for (const auto& [name, value] : { std::pair("use", &clip.Use), std::pair("from", &clip.From), std::pair("mirror", &clip.Mirror) })
				{
					if (!value->empty())
						again[name] = *value;
				}
				if (clip.Seconds > 0.0 && !clip.From.empty())
					again["time"] = clip.Seconds;
				if (clip.Frames > 0)
					again["frames"] = clip.Frames;
				notes.push_back({ fmt::format("unsaved.{}", clip.Key), NotificationLevel::Info, fmt::format("Blender was closed before {} was saved", clip.Name), {
					{ "again", "Open Blender Again", fmt::format("Start {} once more", clip.Name), "blender.newClip", again, true },
					{ "leave", "Forget It", "", "blender.sync", sync({ { "leave", { clip.Key } } }) } } });
			}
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
		addWaiting("small", "differs a little in the Blender file, no more than a trip through Blender can do by itself", "differ a little in the Blender file, no more than a trip through Blender can do by itself",
			[](const BlenderWaitingClip& clip) { return !clip.New && clip.Small; });
		if (!state.WholeObject.empty() && !model.Syncing)
		{
			nlohmann::json names = nlohmann::json::array();
			for (const BlenderActionVersion& action : state.WholeObject)
				names.push_back(action.Action);
			notes.push_back({ "wholeObject", NotificationLevel::Warning, DescribeWholeObject(state.WholeObject), {
				{ "leave", "Leave", "Say nothing of it until it changes in Blender", "blender.sync", sync({ { "leave", names } }) } } });
		}
		std::vector<std::pair<std::string, std::string>> missing; // {key, name}, without what the model has no more either
		for (const std::string& key : state.Missing)
		{
			if (const auto clip = model.Clips.find(key); clip != model.Clips.end())
				missing.push_back(*clip);
		}
		if (!missing.empty() && !model.Syncing)
		{
			std::vector<std::string> names;
			nlohmann::json keys = nlohmann::json::array();
			std::vector<BlenderNote::Button> buttons;
			for (const auto& [key, name] : missing)
			{
				names.push_back(name);
				keys.push_back(key);
				if (buttons.size() < c_MostNoteButtons)
				{
					buttons.push_back({ fmt::format("remove.{}", key), fmt::format("Remove {}", name), "Remove the clip from the model too", "clip.remove",
						{ { "clip", UUIDToJson(GetClipHandle(model.Handle, key)) } } });
				}
			}
			buttons.push_back({ "keep", "Keep", "The clip stays, and is as it was", "blender.sync", sync({ { "leave", keys } }), true });
			if (missing.size() > 1)
				buttons.back() = { "keep", "Keep All", "The clips stay, and are as they were", "blender.sync", sync({ { "leave", keys } }), true };
			notes.push_back({ "missing", NotificationLevel::Info, fmt::format("{} {} no longer in the Blender file; Strata keeps {}", Blender::ListNames(names),
				names.size() == 1 ? "is" : "are", names.size() == 1 ? "it" : "them"), std::move(buttons) });
		}

		if (!model.Unused.empty())
		{
			std::vector<std::string> names;
			std::vector<BlenderNote::Button> buttons;
			for (AssetHandle clip : model.Unused)
			{
				const std::optional<AssetMetadata> metadata = assets.GetMetadata(clip);
				if (!metadata)
					continue;
				names.push_back(metadata->Name);
				if (buttons.size() < c_MostNoteButtons)
				{
					buttons.push_back({ fmt::format("play.{}", metadata->SubAssetKey.substr(ModelClipFile::c_SubAssetPrefix.size())), fmt::format("Play {}", metadata->Name),
						"Play it on the character in the Scene view", "clip.play", { { "clip", UUIDToJson(clip) } }, buttons.empty() });
				}
			}
			notes.push_back({ "unused", NotificationLevel::Success, fmt::format("New, not used yet: {}", Blender::ListNames(names)), std::move(buttons) });
		}

		const auto same = [](const BlenderNote& first, const BlenderNote& second)
		{
			return first.ID == second.ID && first.Level == second.Level && first.Text == second.Text && first.Buttons.size() == second.Buttons.size()
				&& std::equal(first.Buttons.begin(), first.Buttons.end(), second.Buttons.begin(), [](const BlenderNote::Button& a, const BlenderNote::Button& b)
				{
					return a.ID == b.ID && a.Label == b.Label && a.Parameters == b.Parameters;
				});
		};
		if (!std::equal(notes.begin(), notes.end(), model.Notes.begin(), model.Notes.end(), same))
			m_Version++;
		model.Notes = std::move(notes);
	}

	void BlenderBridge::FindMadeClips(const EditorAssetManager& assets, Model& model)
	{
		model.Made.clear();
		const std::optional<nlohmann::json> record = assets.GetImportRecord(model.Handle);
		if (!record)
			return;
		const std::vector<ModelOwnClip> own = GltfImporter::FindOwnClips(*record);
		// The newest are the last in the file, a mirrored one after the clip it follows: so they stay when the list is turned round.
		size_t group = 0;
		for (AssetHandle subAsset : assets.GetImportInfo(model.Handle).SubAssets)
		{
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(subAsset);
			if (!metadata || metadata->Type != AssetType::AnimationClip || !metadata->SubAssetKey.starts_with(ModelClipFile::c_SubAssetPrefix))
				continue;
			const ModelClipOrigin origin = GltfImporter::FindClipOrigin(*record, metadata->SubAssetKey);
			if (origin == ModelClipOrigin::Model || ModelClipFile::IsOwn(std::string_view(metadata->SubAssetKey).substr(ModelClipFile::c_SubAssetPrefix.size()), own))
				continue;
			const std::vector<AssetHandle> referencers = assets.GetReferencers(subAsset);
			const bool used = std::any_of(referencers.begin(), referencers.end(), [&](AssetHandle referencer)
			{
				const std::optional<AssetMetadata> user = assets.GetMetadata(referencer);
				return referencer != model.Handle && (!user || user->Parent != model.Handle);
			});
			if (origin != ModelClipOrigin::Mirror)
				group = 0;
			if (used)
				continue;
			model.Made.insert(model.Made.begin() + static_cast<std::ptrdiff_t>(group), subAsset);
			group++;
		}
	}

	void BlenderBridge::FindUnusedClips(EditorContext& context, Model& model)
	{
		std::vector<AssetHandle> unused = model.Made;
		const Ref<Scene>& scene = context.GetEditScene();
		model.UsesScene = scene;
		model.UsesVersion = context.GetUndoStack().GetVersion();
		if (scene && !unused.empty())
		{
			const std::unordered_set<AssetHandle> wanted(unused.begin(), unused.end());
			for (const SceneEntityReference& reference : AssetReferences::FindInScene(*scene, wanted))
				std::erase(unused, reference.Asset);
		}
		if (unused != model.Unused)
			m_Version++;
		model.Unused = std::move(unused);
	}

	const std::vector<BlenderNote>& BlenderBridge::GetNotes(EditorContext& context, AssetHandle handle)
	{
		static const std::vector<BlenderNote> s_None;
		Model* model = Find(handle);
		if (!model || !context.GetAssetManager())
			return s_None;
		// Now and then also by the clock: a file that is gone is told after a while.
		const Clock::time_point now = Clock::now();
		const uint64_t version = context.GetAssetManager()->GetChangeVersion();
		const bool assetsChanged = version != model->AssetsVersion || (model->Dirty && !context.GetAssetManager()->IsImportPending(handle));
		// The scene is walked only after an edit of it, or when another one is open.
		const bool usesChanged = assetsChanged || model->UsesVersion != context.GetUndoStack().GetVersion() || model->UsesScene.lock() != context.GetEditScene();
		if (model->Dirty || usesChanged || now >= model->NextNotes)
		{
			model->Dirty = false;
			model->AssetsVersion = version;
			model->NextNotes = now + std::chrono::seconds(1);
			if (assetsChanged)
				FindMadeClips(*context.GetAssetManager(), *model);
			if (usesChanged)
				FindUnusedClips(context, *model);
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
		nlohmann::json wholeObject = nlohmann::json::array();
		for (const BlenderActionVersion& action : model.State.WholeObject)
			wholeObject.push_back(action.Action);
		nlohmann::json waiting = nlohmann::json::array();
		for (const BlenderWaitingClip& clip : model.State.Waiting)
			waiting.push_back({ { "clip", clip.Version.Key }, { "name", clip.Name }, { "new", clip.New }, { "small", clip.Small }, { "degrees", clip.Degrees } });
		return { { "model", UUIDToJson(model.Handle) }, { "blend", model.IsLinked() ? nlohmann::json(FileSystem::ToUTF8(model.Blend)) : nlohmann::json(nullptr) },
			{ "own", model.IsOwn() }, { "windowOpen", model.Window.Open }, { "changed", model.State.Changed },
			{ "problem", model.State.Problem.empty() ? nlohmann::json(nullptr) : nlohmann::json(model.State.Problem) }, { "waiting", std::move(waiting) },
			{ "wholeObject", std::move(wholeObject) }, { "missing", model.State.Missing } };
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
		return model && model->IsOwn();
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
				const Ref<WriteJob> job = std::move(m_WriteJob);
				if (job->Written)
					continue;
				Write& write = job->Content;
				if (std::any_of(m_Writes.begin(), m_Writes.end(), [&write](const Write& newer) { return newer.Path == write.Path; }))
					continue;
				if (++write.Attempts < c_MostWriteAttempts)
				{
					m_Writes.push_back(std::move(write));
					m_NextWrite = Clock::now() + c_WriteAgainAfter;
				}
				else
					ST_WARN("'{}' cannot be written: what Strata knows about a Blender file is lost with the project's closing", FileSystem::ToUTF8(write.Path));
				continue;
			}
			if (!wait && Clock::now() < m_NextWrite)
				return;
			m_WriteJob = CreateRef<WriteJob>();
			m_WriteJob->Content = std::move(m_Writes.front());
			m_WriteJob->Handle = JobSystem::SubmitIO([job = m_WriteJob]()
			{
				job->Written = FileSystem::WriteText(job->Content.Path, job->Content.Text);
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

	void BlenderBridge::CancelAll(Model& model, const char* reason)
	{
		const auto cancel = [reason](const Ref<BlenderTask>& task) { Finish(task, EditorCommandResult::Fail(reason, EditorCommandError::Cancelled)); };
		if (model.Editing)
			cancel(model.Editing->Task);
		if (model.Syncing)
			cancel(model.Syncing->Task);
		for (const Scope<EditWork>& work : model.NextEdits)
			cancel(work->Task);
		for (const auto& [request, task] : model.NextSyncs)
			cancel(task);
	}

	void BlenderBridge::Close()
	{
		for (const auto& [handle, model] : m_Models)
			CancelAll(*model, "The project closed");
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
