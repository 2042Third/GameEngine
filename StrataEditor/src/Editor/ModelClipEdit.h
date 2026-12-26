#pragma once

#include "Editor/AssetFileAction.h"
#include "Editor/EditorCommands.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/JobSystem.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorContext;

	// What an edit of the clips beside a model changed (ModelClipFile): the entries that differ, so that undoing it leaves later
	// changes of other clips alone and keeps no copy of every clip's keys.
	struct ModelClipChange
	{
		struct Entry
		{
			size_t Index = 0; // Its place in the version of the file that has it (the earlier one, when both do)
			std::optional<ModelClip> Before; // None: the edit added it
			std::optional<ModelClip> After;  // None: the edit removed it
			bool SameKeys = false;           // The edit left the keys (a rename): only Before holds them

			// The clip as the edit found (false) or left it (true), with its keys.
			std::optional<ModelClip> Get(bool after) const;
		};
		std::vector<Entry> Entries;
		std::string BlendBefore;
		std::string BlendAfter;
		double FrameRateBefore = 0.0;
		double FrameRateAfter = 0.0;

		static ModelClipChange Find(const ModelClipFile& before, const ModelClipFile& after);
		bool IsEmpty() const { return Entries.empty() && BlendBefore == BlendAfter && FrameRateBefore == FrameRateAfter; }
		// Makes the change in a file, or takes it back. An entry that is already as it should become stays (after an undo that could
		// not be written, redo finds the file as it was). False, with the reason and the file as it was, when an entry is neither.
		bool Apply(ModelClipFile& file, bool undo, std::string* outError) const;
	};

	// An edit of the clips beside a model as an undo step. Undo and redo fail rather than take a clip away that something uses;
	// then they hand the file to the ModelClipEditQueue, as undoing a change of an asset document saves it in the background. When
	// it cannot be written, or a clip was changed since by something else, the clips stay as they are and a notification says so.
	class ModelClipAction final : public AssetFileAction
	{
	public:
		ModelClipAction(EditorContext& context, EditorAssetManager& assets, std::string name, AssetHandle model, ModelClipChange change);

		bool Execute(std::string* outError) override { return Submit(false, outError); }
		bool Undo(std::string* outError) override { return Submit(true, outError); }
		// The running game takes the clips as it takes any changed asset.
		bool AppliesWhilePlaying() const override { return true; }
	private:
		bool Submit(bool undo, std::string* outError);
	private:
		EditorContext& m_Context; // Owns the history that owns this step
		AssetHandle m_Model;
		Ref<const ModelClipChange> m_Change; // Shared with the job that applies it
	};

	namespace ModelClipEdit
	{

		// Changes the clips in memory; false with what is wrong with the request. Runs on an I/O job: owns what it uses.
		using Edit = std::function<bool(ModelClipFile& file, std::span<const ModelOwnClip> own, std::string& outError)>;

	}

	// The edits of the clips beside models, each read, made and written on an I/O job, one after another for a model: no two edits
	// find each other's file changed. The version an edit replaces is kept (ModelClipHistory). Owned by the EditorContext, which
	// updates it every frame, counts it among the saves in flight and finishes it before the project closes. Main thread only.
	class ModelClipEditQueue
	{
	public:
		struct Outcome
		{
			std::optional<EditorCommandResult> Failure; // Why nothing was changed
			ModelClipChange Change;                     // What was written; empty when there was nothing to change
		};

		struct Request
		{
			AssetHandle Model = UUID::Null();
			// Waits for the model's imports first, so that `own` is what its file has now. Until then nothing is at stake: closing the
			// project drops the edit.
			bool AfterImport = true;
			// Asked on the main thread right before the edit (optional): a failure ends it.
			std::function<std::optional<EditorCommandResult>(EditorContext& context, std::span<const ModelOwnClip> own)> Check;
			ModelClipEdit::Edit Edit;
			// Told on the main thread how it ended, always, once an import of what was written is queued.
			std::function<void(EditorContext& context, Outcome outcome)> Finished;
		};

		// The model is one of the open project.
		void Submit(const EditorContext& context, Request request);
		void Update(EditorContext& context);
		// Waits for every edit that has begun or must happen (undo), and drops the others.
		void FinishAll(EditorContext& context);
		// Whether an edit is on its way to the disk.
		bool IsBusy() const;
		// Whether an edit of a model's clips is under way or waits: what its file says is about to change.
		bool HasEdits(AssetHandle model) const;
		// The keys of a model's clips from Blender of which an earlier version is kept on this machine (blender.restore), for menus
		// that offer it; read in the background, again after every change of the assets. Null while nothing is known.
		const std::vector<std::string>* FindRestorable(const EditorContext& context, AssetHandle model);
	private:
		// Written by the job, then Done; read afterwards.
		struct Job
		{
			std::atomic<bool> Done = false;
			std::optional<EditorAssetManager::CompanionFile> Companion;
			ModelClipChange Change;
			std::filesystem::path History; // Where the version it replaces is kept
			std::string Error;
			bool InvalidRequest = false;
		};
		// Read by a job, then Done.
		struct Restorable
		{
			std::atomic<bool> Done = false;
			std::vector<std::string> Keys;
		};
		struct Entry
		{
			Request Wanted;
			std::weak_ptr<AssetManagerBase> Assets;
			Ref<Job> Running; // Null until it begins
			JobHandle Handle;
		};

		// Begins an edit that can, and says how it ended once it has.
		std::optional<Outcome> Advance(EditorContext& context, Entry& entry);
		void Finish(EditorContext& context, size_t index, Outcome outcome);
	private:
		std::vector<Scope<Entry>> m_Entries; // In the order they were submitted
		AssetHandle m_RestorableModel = UUID::Null(); // Whom both are about
		uint64_t m_RestorableVersion = 0;             // EditorAssetManager::GetChangeVersion of the newer one
		Ref<Restorable> m_Restorable;                 // Known
		Ref<Restorable> m_NextRestorable;             // Being read
	};

	namespace ModelClipEdit
	{

		// The clips of a model's own file (GltfImporter::FindOwnClips of its last import); none while it was never imported.
		std::vector<ModelOwnClip> GetOwnClips(const EditorAssetManager& assets, AssetHandle model);

		// A clip of a model that a command names, and what it is called there.
		struct Target
		{
			AssetHandle Clip = UUID::Null();
			AssetHandle Model = UUID::Null();
			std::string Key;  // ModelClip::Key
			std::string Name;
			std::string Path; // The model's
		};
		// The clip a required parameter names; sets the arguments' error when it is no clip of a model that keeps clips beside it.
		Target ReadTarget(EditorContext& context, CommandArguments& arguments, std::string_view parameter);
		// What clip.rename, clip.remove and their kin answer: the clip as it is now; exists false once the model has none any more.
		nlohmann::json DescribeTarget(const EditorContext& context, const Target& target);

		// The project's own folder on this machine for what belongs to a model's clips and is not committed (".strata/Blender/<handle>"):
		// their earlier versions, and what the BlenderBridge keeps. Not created. Empty without a project.
		std::filesystem::path GetLocalDirectory(const EditorContext& context, AssetHandle model);

		// How many clips a model file of clips alone has (exported without a mesh, cameras or lights: nothing to draw or place); 0
		// for any other asset.
		size_t CountClipsAlone(const EditorAssetManager& assets, AssetHandle model);
		// Why an asset cannot be placed in a scene: it is a file of clips alone. Nothing for every other one.
		std::optional<std::string> DescribeUnplaceable(const EditorAssetManager& assets, AssetHandle asset);

		// A message naming what uses a clip that would go, with its referencers as asset.findReferences describes them; nothing when
		// nothing outside the model does.
		std::optional<EditorCommandResult> CheckUnused(EditorContext& context, AssetHandle model, AssetHandle clip, const std::string& name);

		// Edits the clips beside a model for a command, through the ModelClipEditQueue: records one undo step and answers with
		// `describe` once the clips are imported. `check` (optional): ModelClipEditQueue::Request::Check. An edit that changes nothing
		// records nothing. A file that is damaged is never written over. Commands that use it are registered with MayDefer.
		EditorCommandResult Run(EditorContext& context, AssetHandle model, std::string stepName, Edit edit,
			std::function<nlohmann::json(EditorContext& context)> describe,
			std::function<std::optional<EditorCommandResult>(EditorContext& context, std::span<const ModelOwnClip> own)> check = {});

	}

}
