#include "Editor/ModelClipEdit.h"

#include "Editor/AssetReferences.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorContext.h"
#include "Editor/ModelClipHistory.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/GltfImporter.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/PropertyJson.h>

#include <algorithm>
#include <exception>
#include <utility>

namespace Strata
{

	namespace
	{

		bool Fail(std::string* outError, std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		}

		// The clips of a companion's bytes. False for a file that could not be written again without losing something.
		bool ReadClips(const std::optional<std::vector<uint8_t>>& bytes, const std::string& name, ModelClipFile& outFile, std::string* outError)
		{
			outFile = ModelClipFile();
			if (!bytes)
				return true;
			std::string error;
			std::vector<std::string> damaged;
			std::optional<ModelClipFile> file = ModelClipFile::Deserialize(*bytes, &error, &damaged);
			if (!file)
				return Fail(outError, fmt::format("'{}' cannot be read ({}); bring it back from version control or delete it", name, error));
			if (!damaged.empty())
				return Fail(outError, fmt::format("The keys of '{}' in '{}' are damaged, and writing the file would lose them; bring it back from version control", damaged.front(), name));
			outFile = std::move(*file);
			return true;
		}

		// No file for no clips.
		std::optional<std::vector<uint8_t>> WriteClips(const ModelClipFile& file)
		{
			return file == ModelClipFile() ? std::nullopt : std::optional<std::vector<uint8_t>>(file.Serialize());
		}

		const std::string& DescribeEntry(const ModelClipChange::Entry& entry)
		{
			return entry.After ? entry.After->Name : entry.Before->Name;
		}

		AssetHandle GetClipHandle(AssetHandle model, std::string_view key)
		{
			return DeriveSubAssetHandle(model, fmt::format("{}{}", ModelClipFile::c_SubAssetPrefix, key));
		}

	}

	////////////////////////////////////////////////////////////////////////////////
	// ModelClipChange
	////////////////////////////////////////////////////////////////////////////////

	ModelClipChange ModelClipChange::Find(const ModelClipFile& before, const ModelClipFile& after)
	{
		ModelClipChange change;
		change.BlendBefore = before.Blend;
		change.BlendAfter = after.Blend;
		change.FrameRateBefore = before.FrameRate;
		change.FrameRateAfter = after.FrameRate;
		for (size_t index = 0; index < before.Clips.size(); index++)
		{
			const ModelClip& clip = before.Clips[index];
			const ModelClip* now = after.Find(clip.Key);
			if (now && *now == clip)
				continue;
			Entry& entry = change.Entries.emplace_back(Entry { index, clip, now ? std::optional<ModelClip>(*now) : std::nullopt });
			if (now && now->Keys == clip.Keys)
			{
				entry.SameKeys = true;
				std::vector<uint8_t>().swap(entry.After->Keys);
			}
		}
		for (size_t index = 0; index < after.Clips.size(); index++)
		{
			if (!before.Find(after.Clips[index].Key))
				change.Entries.push_back(Entry { index, std::nullopt, after.Clips[index] });
		}
		return change;
	}

	std::optional<ModelClip> ModelClipChange::Entry::Get(bool after) const
	{
		std::optional<ModelClip> clip = after ? After : Before;
		if (after && SameKeys)
			clip->Keys = Before->Keys;
		return clip;
	}

	bool ModelClipChange::Apply(ModelClipFile& file, bool undo, std::string* outError) const
	{
		struct Step
		{
			size_t Index;
			std::string Key;
			std::optional<ModelClip> To;
			bool Present;
		};
		std::vector<Step> steps;
		for (const Entry& entry : Entries)
		{
			const std::string& key = (entry.Before ? entry.Before : entry.After)->Key;
			const ModelClip* current = file.Find(key);
			const std::optional<ModelClip> from = entry.Get(undo);
			std::optional<ModelClip> to = entry.Get(!undo);
			auto matches = [current](const std::optional<ModelClip>& clip) { return clip ? current && *current == *clip : !current; };
			if (matches(from))
				steps.push_back({ entry.Index, key, std::move(to), current != nullptr });
			else if (!matches(to))
				return Fail(outError, fmt::format("The clip '{}' {}", DescribeEntry(entry), current ? "was changed since" : "is no longer there"));
		}
		// Removals first, then insertions in the order of their places: each finds the list it was taken from.
		for (Step& step : steps)
		{
			if (!step.Present)
				continue;
			const auto it = std::find_if(file.Clips.begin(), file.Clips.end(), [&step](const ModelClip& clip) { return clip.Key == step.Key; });
			if (step.To)
				*it = std::move(*step.To);
			else
				file.Clips.erase(it);
		}
		for (Step& step : steps)
		{
			if (step.To && !step.Present)
				file.Clips.insert(file.Clips.begin() + static_cast<std::ptrdiff_t>(std::min(step.Index, file.Clips.size())), std::move(*step.To));
		}
		// A link to a Blender file made since stays.
		if (file.Blend == (undo ? BlendAfter : BlendBefore))
			file.Blend = undo ? BlendBefore : BlendAfter;
		if (file.FrameRate == (undo ? FrameRateAfter : FrameRateBefore))
			file.FrameRate = undo ? FrameRateBefore : FrameRateAfter;
		return true;
	}

	////////////////////////////////////////////////////////////////////////////////
	// ModelClipAction
	////////////////////////////////////////////////////////////////////////////////

	ModelClipAction::ModelClipAction(EditorContext& context, EditorAssetManager& assets, std::string name, AssetHandle model, ModelClipChange change)
		: AssetFileAction(assets, std::move(name)), m_Context(context), m_Model(model), m_Change(CreateRef<ModelClipChange>(std::move(change)))
	{
	}

	bool ModelClipAction::Submit(bool undo, std::string* outError)
	{
		EditorAssetManager* assets = GetAssets(outError);
		if (!assets)
			return false;
		const std::optional<EditorAssetManager::CompanionFile> companion = assets->GetCompanion(m_Model, ModelClipFile::c_Extension);
		if (!companion)
			return Fail(outError, "The model is no longer in the project");
		// Of the clips that change, those the model would no longer have.
		const std::vector<ModelOwnClip> own = ModelClipEdit::GetOwnClips(*assets, m_Model);
		for (const ModelClipChange::Entry& entry : m_Change->Entries)
		{
			const std::optional<ModelClip>& from = undo ? entry.After : entry.Before;
			const std::optional<ModelClip>& to = undo ? entry.Before : entry.After;
			if (!from || from->Origin == ModelClipOrigin::Model || (to && to->Origin != ModelClipOrigin::Model) || ModelClipFile::IsOwn(from->Key, own))
				continue;
			if (const std::optional<EditorCommandResult> used = ModelClipEdit::CheckUnused(m_Context, m_Model, GetClipHandle(m_Model, from->Key), from->Name))
				return Fail(outError, used->Error);
		}

		ModelClipEditQueue::Request request;
		request.Model = m_Model;
		request.AfterImport = false; // It asks nothing of the model's own clips
		request.Edit = [change = m_Change, undo](ModelClipFile& file, std::span<const ModelOwnClip>, std::string& error) { return change->Apply(file, undo, &error); };
		request.Finished = [model = m_Model, step = GetName(), undo, file = FileSystem::ToUTF8(companion->GetPath().filename())](EditorContext& context,
			ModelClipEditQueue::Outcome outcome)
		{
			if (!outcome.Failure)
				return;
			const std::string message = fmt::format("{} of '{}' changed nothing: {}", undo ? "Undo" : "Redo", step, outcome.Failure->Error);
			ST_ERROR("{}", message);
			context.NotifySaveFailed(file, message, model);
		};
		m_Context.GetModelClipEdits().Submit(m_Context, std::move(request));
		return true;
	}

	////////////////////////////////////////////////////////////////////////////////
	// ModelClipEditQueue
	////////////////////////////////////////////////////////////////////////////////

	void ModelClipEditQueue::Submit(const EditorContext& context, Request request)
	{
		Scope<Entry> entry = CreateScope<Entry>();
		entry->Wanted = std::move(request);
		if (const EditorAssetManager* assets = context.GetAssetManager())
			entry->Assets = std::const_pointer_cast<AssetManagerBase>(assets->shared_from_this());
		m_Entries.push_back(std::move(entry));
	}

	std::optional<ModelClipEditQueue::Outcome> ModelClipEditQueue::Advance(EditorContext& context, Entry& entry)
	{
		auto fail = [](std::string error, EditorCommandError kind = EditorCommandError::Failed)
		{
			Outcome outcome;
			outcome.Failure = EditorCommandResult::Fail(std::move(error), kind);
			return outcome;
		};
		const Ref<AssetManagerBase> manager = entry.Assets.lock();
		EditorAssetManager* assets = context.GetAssetManager();
		if (!manager || manager.get() != assets)
			return fail("The project was closed before the clip was changed", EditorCommandError::Cancelled);
		if (!entry.Running)
		{
			if (entry.Wanted.AfterImport && assets->IsImportPending(entry.Wanted.Model))
				return std::nullopt;
			std::optional<EditorAssetManager::CompanionFile> companion = assets->GetCompanion(entry.Wanted.Model, ModelClipFile::c_Extension);
			if (!companion)
				return fail("The model is no longer in the project");
			std::vector<ModelOwnClip> own = ModelClipEdit::GetOwnClips(*assets, entry.Wanted.Model);
			if (entry.Wanted.Check)
			{
				if (std::optional<EditorCommandResult> refused = entry.Wanted.Check(context, own))
				{
					Outcome outcome;
					outcome.Failure = std::move(refused);
					return outcome;
				}
			}
			entry.Running = CreateRef<Job>();
			entry.Running->Companion = std::move(companion);
			entry.Running->History = ModelClipEdit::GetLocalDirectory(context, entry.Wanted.Model) / ModelClipHistory::c_Folder;
			entry.Handle = JobSystem::SubmitIO([job = entry.Running, own = std::move(own), edit = std::move(entry.Wanted.Edit)]()
			{
				try
				{
					std::optional<std::vector<uint8_t>> bytes;
					ModelClipFile before;
					if (job->Companion->Read(bytes, &job->Error) && ReadClips(bytes, FileSystem::ToUTF8(job->Companion->GetPath().filename()), before, &job->Error))
					{
						ModelClipFile after = before;
						if (!edit(after, own, job->Error))
							job->InvalidRequest = true;
						else if (ModelClipChange change = ModelClipChange::Find(before, after); !change.IsEmpty() && job->Companion->Write(WriteClips(after), bytes, &job->Error))
						{
							job->Change = std::move(change);
							std::string error;
							if (bytes && !ModelClipHistory(job->History).Add(*bytes, &error))
								ST_WARN("The earlier version of '{}' was not kept: {}", FileSystem::ToUTF8(job->Companion->GetPath().filename()), error);
						}
					}
				}
				catch (const std::exception& exception)
				{
					// Out of memory: the edit ends all the same, and the clips are as they were (the file is replaced in one step, last).
					job->Error = fmt::format("The clips could not be changed: {}", exception.what());
				}
				job->Done.store(true, std::memory_order_release);
			});
		}
		Job& job = *entry.Running;
		if (!job.Done.load(std::memory_order_acquire))
			return std::nullopt;
		if (!job.Error.empty())
			return fail(job.Error, job.InvalidRequest ? EditorCommandError::InvalidParameters : EditorCommandError::Failed);
		Outcome outcome;
		outcome.Change = std::move(job.Change);
		if (!outcome.Change.IsEmpty())
			assets->ApplyCompanionWrite(*job.Companion);
		return outcome;
	}

	void ModelClipEditQueue::Finish(EditorContext& context, size_t index, Outcome outcome)
	{
		// Out of the queue first: what is told may submit another edit.
		const Scope<Entry> entry = std::move(m_Entries[index]);
		m_Entries.erase(m_Entries.begin() + static_cast<std::ptrdiff_t>(index));
		if (entry->Wanted.Finished)
			entry->Wanted.Finished(context, std::move(outcome));
	}

	void ModelClipEditQueue::Update(EditorContext& context)
	{
		for (size_t index = 0; index < m_Entries.size();)
		{
			const auto position = m_Entries.begin() + static_cast<std::ptrdiff_t>(index);
			const bool waits = std::any_of(m_Entries.begin(), position, [&](const Scope<Entry>& earlier) { return earlier->Wanted.Model == m_Entries[index]->Wanted.Model; });
			std::optional<Outcome> outcome = waits ? std::nullopt : Advance(context, *m_Entries[index]);
			if (outcome)
				Finish(context, index, std::move(*outcome));
			else
				index++;
		}
	}

	void ModelClipEditQueue::FinishAll(EditorContext& context)
	{
		while (!m_Entries.empty())
		{
			Entry& entry = *m_Entries.front();
			std::optional<Outcome> outcome;
			if (!entry.Running && entry.Wanted.AfterImport)
			{
				outcome.emplace();
				outcome->Failure = EditorCommandResult::Fail("The project was closed before the clip was changed", EditorCommandError::Cancelled);
			}
			else
			{
				outcome = Advance(context, entry);
				if (!outcome)
				{
					JobSystem::Wait(entry.Handle);
					outcome = Advance(context, entry);
				}
			}
			ST_CORE_VERIFY(outcome, "An edit of a model's clips did not end with its job");
			Finish(context, 0, std::move(*outcome));
		}
	}

	bool ModelClipEditQueue::IsBusy() const
	{
		return std::any_of(m_Entries.begin(), m_Entries.end(), [](const Scope<Entry>& entry) { return entry->Running || !entry->Wanted.AfterImport; });
	}

	bool ModelClipEditQueue::HasEdits(AssetHandle model) const
	{
		return std::any_of(m_Entries.begin(), m_Entries.end(), [model](const Scope<Entry>& entry) { return entry->Wanted.Model == model; });
	}

	const std::vector<std::string>* ModelClipEditQueue::FindRestorable(const EditorContext& context, AssetHandle model)
	{
		const EditorAssetManager* assets = context.GetAssetManager();
		if (!assets)
			return nullptr;
		if (m_RestorableModel != model)
		{
			m_RestorableModel = model;
			m_RestorableVersion = 0;
			m_Restorable.reset();
			m_NextRestorable.reset();
		}
		if (m_NextRestorable && m_NextRestorable->Done.load(std::memory_order_acquire))
			m_Restorable = std::move(m_NextRestorable);
		if (!m_NextRestorable && (!m_Restorable || m_RestorableVersion != assets->GetChangeVersion()))
		{
			std::optional<EditorAssetManager::CompanionFile> companion = assets->GetCompanion(model, ModelClipFile::c_Extension);
			if (!companion)
				return nullptr;
			m_RestorableVersion = assets->GetChangeVersion();
			m_NextRestorable = CreateRef<Restorable>();
			JobSystem::SubmitIO([result = m_NextRestorable, companion = std::move(*companion), folder = ModelClipEdit::GetLocalDirectory(context, model) / ModelClipHistory::c_Folder]()
			{
				try
				{
					// A file that cannot be read is told by whoever changes it: here it has no clips.
					std::optional<std::vector<uint8_t>> bytes;
					ModelClipFile file;
					if (companion.Read(bytes) && ReadClips(bytes, FileSystem::ToUTF8(companion.GetPath().filename()), file, nullptr))
					{
						const ModelClipHistory history(folder);
						for (const ModelClip& clip : file.Clips)
						{
							if (clip.Origin == ModelClipOrigin::Blender && !history.FindEarlier(clip).empty())
								result->Keys.push_back(clip.Key);
						}
					}
				}
				catch (const std::exception& exception)
				{
					ST_WARN("The earlier versions of a model's clips could not be read: {}", exception.what());
				}
				result->Done.store(true, std::memory_order_release);
			});
		}
		return m_Restorable ? &m_Restorable->Keys : nullptr;
	}

	////////////////////////////////////////////////////////////////////////////////
	// ModelClipEdit
	////////////////////////////////////////////////////////////////////////////////

	namespace ModelClipEdit
	{

		std::vector<ModelOwnClip> GetOwnClips(const EditorAssetManager& assets, AssetHandle model)
		{
			const std::optional<nlohmann::json> record = assets.GetImportRecord(model);
			return record ? GltfImporter::FindOwnClips(*record) : std::vector<ModelOwnClip>();
		}

		Target ReadTarget(EditorContext& context, CommandArguments& arguments, std::string_view parameter)
		{
			Target target;
			target.Clip = CommandUtils::ResolveAsset(context, arguments, std::string(parameter).c_str(), AssetType::AnimationClip);
			if (!arguments.IsValid())
				return target;
			const EditorAssetManager* assets = context.GetAssetManager();
			const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(target.Clip) : std::nullopt;
			if (!metadata || !metadata->IsSubAsset() || !metadata->SubAssetKey.starts_with(ModelClipFile::c_SubAssetPrefix)
				|| !assets->GetCompanion(metadata->Parent, ModelClipFile::c_Extension))
			{
				arguments.SetError(fmt::format("Parameter '{}' must name a clip of a glTF model (animation.info lists a model's clips)", parameter));
				return target;
			}
			target.Model = metadata->Parent;
			target.Key = metadata->SubAssetKey.substr(ModelClipFile::c_SubAssetPrefix.size());
			target.Name = metadata->Name;
			target.Path = metadata->Path;
			return target;
		}

		nlohmann::json DescribeTarget(const EditorContext& context, const Target& target)
		{
			const EditorAssetManager* assets = context.GetAssetManager();
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(target.Clip);
			const std::optional<nlohmann::json> record = assets->GetImportRecord(target.Model);
			return { { "clip", UUIDToJson(target.Clip) }, { "model", UUIDToJson(target.Model) }, { "path", target.Path }, { "key", target.Key },
				{ "exists", metadata.has_value() }, { "name", metadata ? nlohmann::json(metadata->Name) : nlohmann::json(nullptr) },
				{ "origin", metadata && record ? nlohmann::json(ModelClipOriginToString(GltfImporter::FindClipOrigin(*record, metadata->SubAssetKey))) : nlohmann::json(nullptr) } };
		}

		std::filesystem::path GetLocalDirectory(const EditorContext& context, AssetHandle model)
		{
			const Ref<Project>& project = context.GetProject();
			return project ? project->GetIntermediateDirectory() / "Blender" / UUIDToJson(model).get<std::string>() : std::filesystem::path();
		}

		size_t CountClipsAlone(const EditorAssetManager& assets, AssetHandle model)
		{
			size_t clips = 0;
			if (assets.GetAssetType(model) != AssetType::Model)
				return clips;
			for (AssetHandle subAsset : assets.GetImportInfo(model).SubAssets)
			{
				const AssetType type = assets.GetAssetType(subAsset);
				if (type == AssetType::AnimationClip)
					clips++;
				else if (type != AssetType::Skeleton)
					return 0;
			}
			if (clips > 0)
			{
				if (const std::optional<nlohmann::json> record = assets.GetImportRecord(model); record && GltfImporter::HasCamerasOrLights(*record))
					return 0;
			}
			return clips;
		}

		std::optional<std::string> DescribeUnplaceable(const EditorAssetManager& assets, AssetHandle asset)
		{
			if (CountClipsAlone(assets, asset) == 0)
				return std::nullopt;
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(asset);
			return fmt::format("{} holds only animations: choose its clips in an Animator or an animation graph", metadata ? metadata->Name : std::string("The file"));
		}

		std::optional<EditorCommandResult> CheckUnused(EditorContext& context, AssetHandle model, AssetHandle clip, const std::string& name)
		{
			const std::vector<AssetHandle> family = AssetReferences::WithSubAssets(context, { model });
			const std::vector<AssetReferencer> referencers = AssetReferences::Find(context, { clip }, { family.begin(), family.end() });
			if (referencers.empty())
				return std::nullopt;
			return EditorCommandResult::Fail(fmt::format("The clip '{}' is used by {}; give them another clip first (asset.findReferences lists them)", name,
				AssetReferences::Describe(referencers)), { { "referencedBy", AssetReferences::ToJson(referencers) } });
		}

		EditorCommandResult Run(EditorContext& context, AssetHandle model, std::string stepName, Edit edit, std::function<nlohmann::json(EditorContext& context)> describe,
			std::function<std::optional<EditorCommandResult>(EditorContext& context, std::span<const ModelOwnClip> own)> check)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return EditorCommandResult::Fail("No project is open (project.open or project.create)");

			struct State
			{
				std::weak_ptr<AssetManagerBase> Assets;
				std::function<nlohmann::json(EditorContext& context)> Describe;
				bool Ended = false;
				bool Changed = false;
				std::optional<EditorCommandResult> Failure;
			};
			const Ref<State> state = CreateRef<State>();
			state->Assets = assets->weak_from_this();
			state->Describe = std::move(describe);

			ModelClipEditQueue::Request request;
			request.Model = model;
			request.Check = std::move(check);
			request.Edit = std::move(edit);
			request.Finished = [state, model, stepName = std::move(stepName)](EditorContext& context, ModelClipEditQueue::Outcome outcome)
			{
				state->Ended = true;
				state->Failure = std::move(outcome.Failure);
				state->Changed = !outcome.Change.IsEmpty();
				if (state->Changed)
					context.GetUndoStack().Record(CreateScope<ModelClipAction>(context, *context.GetAssetManager(), stepName, model, std::move(outcome.Change)));
			};
			context.GetModelClipEdits().Submit(context, std::move(request));
			return EditorCommandResult::Defer([state, model](EditorContext& context) -> std::optional<EditorCommandResult>
			{
				if (!state->Ended)
					return std::nullopt;
				if (state->Failure)
					return std::move(*state->Failure);
				const Ref<AssetManagerBase> manager = state->Assets.lock();
				const EditorAssetManager* current = context.GetAssetManager();
				if (!manager || manager.get() != current)
					return EditorCommandResult::Fail("The clip was changed, but the project was closed before its model was imported", EditorCommandError::Cancelled);
				if (state->Changed && current->IsImportPending(model))
					return std::nullopt;
				if (const AssetImportInfo info = current->GetImportInfo(model); state->Changed && !info.Error.empty())
					return EditorCommandResult::Fail(fmt::format("The clip was changed, but importing its model failed: {}", info.Error));
				return EditorCommandResult::Ok(state->Describe(context));
			});
		}

	}

}
