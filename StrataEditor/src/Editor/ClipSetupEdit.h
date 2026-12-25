#pragma once

#include "Editor/EditorCommands.h"

#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Asset/AssetTypes.h>

#include <optional>
#include <string>
#include <string_view>

namespace Strata
{

	class EditorContext;

	// Edits of animation clip setups (".stclip") with undo: what the clip.* commands and the clip timeline call. Each edit
	// publishes the document as the loaded setup at once and saves its file in the background (AssetEdit::SaveDocument),
	// so previews and animators show it in the same frame, and records one AssetDocumentAction (consecutive edits with the
	// same non-empty merge key are one step: a timeline drag commits one step).
	namespace ClipSetupEdit
	{

		// A clip setup document with `data` as its content, validated (AnimationClipSetup::Create) and written in the
		// canonical form (tabs, a final newline). Invalid content fails with the reason.
		std::optional<std::string> BuildDocument(const AnimationClipSetupData& data, std::string* outError = nullptr);

		// The setup's data as saved, its measured tracks as they follow the clip: read from its file (or what a save in flight writes into it), not from the loaded asset, which a timeline drag may be previewing
		// (an edit made meanwhile must not save the drag's data). Fails without a project, for assets that are not clip
		// setups of the project (InvalidParameters) and for files that cannot be read or are not valid (Failed).
		std::optional<AnimationClipSetupData> GetData(EditorContext& context, AssetHandle setup, std::string* outError = nullptr,
			EditorCommandError* outErrorKind = nullptr);

		// Fills the measured tracks with what the feet of the setup's clip do, and with `add` adds both (AnimationClip::MakeFeetTracks) when it steps.
		// False, with the reason, when the setup has a measured track and its clip no steps, or the clip does not load.
		bool MeasureTracks(const EditorContext& context, AnimationClipSetupData& data, bool add, std::string* outError = nullptr);

		// The duration of the animation clip a setup names, loading it if needed; fails (InvalidParameters) when the handle
		// is no animation clip of the project, and (Failed) when the clip does not load.
		std::optional<float> GetClipDuration(AssetHandle clip, std::string* outError = nullptr, EditorCommandError* outErrorKind = nullptr);

		// Every event must start within the clip and end by its end (with a tolerance of a hundredth of a millisecond):
		// commands refuse what the runtime would drop or cut short.
		bool CheckEventTimes(const AnimationClipSetupData& data, float clipDuration, std::string* outError = nullptr);

		// Replaces a clip setup's data; a measured track whose events were changed is no longer one, and follows nothing: the file is saved, the loaded setup replaced and one undo step named `name`
		// recorded (none when nothing changes). Fails, changing nothing, as GetData does and for invalid content
		// (InvalidParameters, with the reason).
		bool SetData(EditorContext& context, AssetHandle setup, const AnimationClipSetupData& data, const std::string& name,
			const std::string& mergeKey = {}, std::string* outError = nullptr, EditorCommandError* outErrorKind = nullptr);

		// Publishes `data` as the loaded setup without writing the file or recording a step: the live state of a timeline
		// drag, until SetData commits it (or undo or a reload of the file replaces it).
		bool PreviewData(EditorContext& context, AssetHandle setup, const AnimationClipSetupData& data, std::string* outError = nullptr);

		// The setup as clip.info and the other clip.* commands answer: its content, the source clip's name and duration, the
		// sync track it makes (events with ids, starts and durations as fractions) and the events the clip leaves out.
		nlohmann::json Describe(AssetHandle setup, const Ref<const AnimationClipSetup>& asset);

	}

}
