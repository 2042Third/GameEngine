#pragma once

#include "Editor/AssetFileAction.h"
#include "Editor/EditorCommands.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Asset/ModelClipFiles.h>

#include <nlohmann/json.hpp>

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	class EditorAssetManager;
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
		};
		std::vector<Entry> Entries;
		std::string BlendBefore;
		std::string BlendAfter;
		double FrameRateBefore = 0.0;
		double FrameRateAfter = 0.0;

		static ModelClipChange Find(const ModelClipFile& before, const ModelClipFile& after);
		bool IsEmpty() const { return Entries.empty() && BlendBefore == BlendAfter && FrameRateBefore == FrameRateAfter; }
		// Makes the change in a file, or takes it back. False, with the reason and the file as it was, when an entry is not what
		// the change expects.
		bool Apply(ModelClipFile& file, bool undo, std::string* outError) const;
	};

	// An edit of the clips beside a model as an undo step. Undo and redo write the file and import the clips again; they fail
	// when the clips they change were changed since, and rather than take a clip away that something uses.
	class ModelClipAction final : public AssetFileAction
	{
	public:
		ModelClipAction(EditorContext& context, EditorAssetManager& assets, std::string name, AssetHandle model, ModelClipChange change);

		bool Execute(std::string* outError) override { return Apply(false, outError); }
		bool Undo(std::string* outError) override { return Apply(true, outError); }
		// The running game takes the clips as it takes any changed asset.
		bool AppliesWhilePlaying() const override { return true; }
	private:
		bool Apply(bool undo, std::string* outError);
	private:
		EditorContext& m_Context; // Owns the history that owns this step
		AssetHandle m_Model;
		ModelClipChange m_Change;
	};

	namespace ModelClipEdit
	{

		// The clips of a model's own file (GltfImporter::FindOwnClips of its last import); none while it was never imported.
		std::vector<ModelOwnClip> GetOwnClips(const EditorAssetManager& assets, AssetHandle model);

		// How many clips a model file of clips alone has (exported without a mesh: nothing to draw or place); 0 for any other asset.
		size_t CountClipsAlone(const EditorAssetManager& assets, AssetHandle model);

		// A message naming what uses a clip that would go, with its referencers as asset.findReferences describes them; nothing when
		// nothing outside the model does.
		std::optional<EditorCommandResult> CheckUnused(EditorContext& context, AssetHandle model, AssetHandle clip, const std::string& name);

		// Changes the clips in memory; false with what is wrong with the request. Runs on an I/O job: owns what it uses.
		using Edit = std::function<bool(ModelClipFile& file, std::span<const ModelOwnClip> own, std::string& outError)>;
		// Edits the clips beside a model for a command: once the model's imports are done, reads, edits and writes the file on an I/O
		// job, records one undo step and answers with `describe` once the clips are imported. An edit that changes nothing records
		// nothing. A file that is damaged is never written over. Commands that use it are registered with MayDefer.
		EditorCommandResult Run(EditorContext& context, AssetHandle model, std::string stepName, Edit edit,
			std::function<nlohmann::json(EditorContext& context)> describe);

	}

}
