#include "Editor/ModelClipEdit.h"

#include "Editor/AssetReferences.h"
#include "Editor/EditorContext.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/GltfImporter.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <unordered_set>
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
			if (!now || *now != clip)
				change.Entries.push_back({ index, clip, now ? std::optional<ModelClip>(*now) : std::nullopt });
		}
		for (size_t index = 0; index < after.Clips.size(); index++)
		{
			if (!before.Find(after.Clips[index].Key))
				change.Entries.push_back({ index, std::nullopt, after.Clips[index] });
		}
		return change;
	}

	bool ModelClipChange::Apply(ModelClipFile& file, bool undo, std::string* outError) const
	{
		for (const Entry& entry : Entries)
		{
			const std::optional<ModelClip>& expected = undo ? entry.After : entry.Before;
			const ModelClip* current = file.Find(expected ? expected->Key : (undo ? entry.Before : entry.After)->Key);
			if (expected ? !current || *current != *expected : current != nullptr)
				return Fail(outError, fmt::format("The clip '{}' was changed since", DescribeEntry(entry)));
		}
		// Removals first, then insertions in the order of their places: each finds the list it was taken from.
		for (const Entry& entry : Entries)
		{
			const std::optional<ModelClip>& from = undo ? entry.After : entry.Before;
			const std::optional<ModelClip>& to = undo ? entry.Before : entry.After;
			if (!from)
				continue;
			const auto it = std::find_if(file.Clips.begin(), file.Clips.end(), [&from](const ModelClip& clip) { return clip.Key == from->Key; });
			if (to)
				*it = *to;
			else
				file.Clips.erase(it);
		}
		for (const Entry& entry : Entries)
		{
			if (const std::optional<ModelClip>& to = undo ? entry.Before : entry.After; to && !(undo ? entry.After : entry.Before))
				file.Clips.insert(file.Clips.begin() + static_cast<std::ptrdiff_t>(std::min(entry.Index, file.Clips.size())), *to);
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
		: AssetFileAction(assets, std::move(name)), m_Context(context), m_Model(model), m_Change(std::move(change))
	{
	}

	bool ModelClipAction::Apply(bool undo, std::string* outError)
	{
		EditorAssetManager* assets = GetAssets(outError);
		if (!assets)
			return false;
		const std::optional<EditorAssetManager::CompanionFile> companion = assets->GetCompanion(m_Model, ModelClipFile::c_Extension);
		if (!companion)
			return Fail(outError, "The model is no longer in the project");
		std::optional<std::vector<uint8_t>> bytes;
		ModelClipFile file;
		if (!companion->Read(bytes, outError) || !ReadClips(bytes, FileSystem::ToUTF8(companion->GetPath().filename()), file, outError))
			return false;

		const std::vector<ModelOwnClip> own = ModelClipEdit::GetOwnClips(*assets, m_Model);
		std::vector<std::pair<std::string, std::string>> clips; // Keys and names, before
		for (ModelClipFile::ListedClip& clip : file.List(own))
			clips.emplace_back(std::move(clip.Key), std::move(clip.Name));
		if (!m_Change.Apply(file, undo, outError))
			return false;
		const std::vector<ModelClipFile::ListedClip> after = file.List(own);
		for (const auto& [key, name] : clips)
		{
			if (std::any_of(after.begin(), after.end(), [&key](const ModelClipFile::ListedClip& clip) { return clip.Key == key; }))
				continue;
			if (const std::optional<EditorCommandResult> used = ModelClipEdit::CheckUnused(m_Context, m_Model, GetClipHandle(m_Model, key), name))
				return Fail(outError, used->Error);
		}
		return assets->WriteCompanion(m_Model, ModelClipFile::c_Extension, WriteClips(file), bytes, outError);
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
			return clips;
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

		EditorCommandResult Run(EditorContext& context, AssetHandle model, std::string stepName, Edit edit, std::function<nlohmann::json(EditorContext& context)> describe)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return EditorCommandResult::Fail("No project is open (project.open or project.create)");

			enum class Stage : uint8_t { WaitForModel, Edit, Import };
			// Written by the job, then Done; read by the poll afterwards.
			struct EditJob
			{
				std::atomic<bool> Done = false;
				std::optional<EditorAssetManager::CompanionFile> Companion;
				ModelClipChange Change;
				std::string Error;
				bool InvalidRequest = false;
			};
			struct State
			{
				Stage Current = Stage::WaitForModel;
				std::weak_ptr<AssetManagerBase> Assets;
				std::string StepName;
				ModelClipEdit::Edit Edit;
				std::function<nlohmann::json(EditorContext& context)> Describe;
				Ref<EditJob> Job;
			};
			const Ref<State> state = CreateRef<State>();
			state->Assets = assets->weak_from_this();
			state->StepName = std::move(stepName);
			state->Edit = std::move(edit);
			state->Describe = std::move(describe);
			return EditorCommandResult::Defer([state, model](EditorContext& context) -> std::optional<EditorCommandResult>
			{
				const Ref<AssetManagerBase> manager = state->Assets.lock();
				EditorAssetManager* current = context.GetAssetManager();
				if (!manager || manager.get() != current)
					return EditorCommandResult::Fail("The project was closed before the clip was changed", EditorCommandError::Cancelled);
				if (state->Current != Stage::Edit && current->IsImportPending(model))
					return std::nullopt;
				if (state->Current == Stage::WaitForModel)
				{
					state->Job = CreateRef<EditJob>();
					state->Job->Companion = current->GetCompanion(model, ModelClipFile::c_Extension);
					if (!state->Job->Companion)
						return EditorCommandResult::Fail("The model is no longer in the project");
					state->Current = Stage::Edit;
					JobSystem::SubmitIO([job = state->Job, own = GetOwnClips(*current, model), edit = std::move(state->Edit)]()
					{
						std::optional<std::vector<uint8_t>> bytes;
						ModelClipFile before;
						if (job->Companion->Read(bytes, &job->Error) && ReadClips(bytes, FileSystem::ToUTF8(job->Companion->GetPath().filename()), before, &job->Error))
						{
							ModelClipFile after = before;
							if (!edit(after, own, job->Error))
								job->InvalidRequest = true;
							else if (ModelClipChange change = ModelClipChange::Find(before, after); !change.IsEmpty() && job->Companion->Write(WriteClips(after), bytes, &job->Error))
								job->Change = std::move(change);
						}
						job->Done.store(true, std::memory_order_release);
					});
					return std::nullopt;
				}
				if (state->Current == Stage::Edit)
				{
					if (!state->Job->Done.load(std::memory_order_acquire))
						return std::nullopt;
					if (!state->Job->Error.empty())
						return EditorCommandResult::Fail(state->Job->Error, state->Job->InvalidRequest ? EditorCommandError::InvalidParameters : EditorCommandError::Failed);
					if (state->Job->Change.IsEmpty())
						return EditorCommandResult::Ok(state->Describe(context));
					context.GetUndoStack().Record(CreateScope<ModelClipAction>(context, *current, state->StepName, model, std::move(state->Job->Change)));
					current->ApplyCompanionWrite(*state->Job->Companion);
					state->Current = Stage::Import;
					return std::nullopt;
				}
				if (const AssetImportInfo info = current->GetImportInfo(model); !info.Error.empty())
					return EditorCommandResult::Fail(fmt::format("The clip was changed, but importing its model failed: {}", info.Error));
				return EditorCommandResult::Ok(state->Describe(context));
			});
		}

	}

}
