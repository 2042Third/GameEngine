#include "Editor/ClipSetupEdit.h"

#include "Editor/AssetEdit.h"
#include "Editor/ClipMotion.h"
#include "Editor/EditorContext.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/ClipFacts.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Reflection/PropertyJson.h>

#include <algorithm>
#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		// Events may end this far past the clip's end (seconds): a clip's duration is a float the importer rounded.
		constexpr float c_ClipEndTolerance = 1.0e-5f;

		bool Fail(std::string* outError, EditorCommandError* outErrorKind, std::string message, EditorCommandError kind)
		{
			if (outError)
				*outError = std::move(message);
			if (outErrorKind)
				*outErrorKind = kind;
			return false;
		}

		// A stored setup's data as it plays: measured tracks with the steps that the clip carries now.
		AnimationClipSetupData FollowClip(AnimationClipSetupData data)
		{
			const bool measured = std::any_of(data.Tracks.begin(), data.Tracks.end(), [](const AnimationEventTrack& track) { return track.Measured; });
			const Ref<AnimationClip> clip = measured && AssetManager::GetAssetType(data.Clip) == AssetType::AnimationClip ? AssetManager::LoadAssetSync<AnimationClip>(data.Clip) : nullptr;
			if (clip && clip->GetFacts())
				AnimationClipSetup::FollowClip(data, *clip->GetFacts(), clip->GetDuration());
			return data;
		}

		// What somebody changed is theirs: a track stays measured with the events it had, or with those its clip has now.
		void ReleaseEditedTracks(const EditorContext& context, AnimationClipSetupData& data, const AnimationClipSetupData& before)
		{
			for (size_t index = 0; index < data.Tracks.size(); index++)
			{
				AnimationEventTrack& track = data.Tracks[index];
				if (!track.Measured || std::any_of(before.Tracks.begin(), before.Tracks.end(), [&](const AnimationEventTrack& other)
					{ return other.Measured && other.Type == track.Type && other.Events == track.Events && before.Clip == data.Clip; }))
					continue;
				AnimationClipSetupData measured;
				measured.Clip = data.Clip;
				measured.Tracks = { track };
				track.Measured = ClipSetupEdit::MeasureTracks(context, measured, false) && measured.Tracks[0].Events == track.Events;
			}
		}

	}

	namespace ClipSetupEdit
	{

		bool MeasureTracks(const EditorContext& context, AnimationClipSetupData& data, bool add, std::string* outError)
		{
			const bool measured = std::any_of(data.Tracks.begin(), data.Tracks.end(), [](const AnimationEventTrack& track) { return track.Measured; });
			const EditorAssetManager* assets = context.GetAssetManager();
			if (!assets || (!measured && !add))
				return true;
			std::string error;
			const std::optional<ClipMotion> motion = ClipMotion::Measure(*assets, data.Clip, &error);
			if (!motion || !motion->Facts)
			{
				if (outError && measured)
					*outError = motion ? fmt::format("'{}' has no steps to measure: {}", motion->Name, motion->Reason) : error;
				return !measured;
			}
			if (add)
			{
				for (AnimationEventTrack& track : AnimationClip::MakeFeetTracks(*motion->Facts, motion->Duration))
				{
					track.Measured = true;
					data.Tracks.push_back(std::move(track));
				}
			}
			AnimationClipSetup::FollowClip(data, *motion->Facts, motion->Duration);
			return true;
		}

		std::optional<std::string> BuildDocument(const AnimationClipSetupData& data, std::string* outError)
		{
			const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(data, outError);
			if (!setup)
				return std::nullopt;
			return JsonUtils::Dump(setup->Serialize(), 1, '\t') + "\n";
		}

		std::optional<AnimationClipSetupData> GetData(EditorContext& context, AssetHandle setup, std::string* outError, EditorCommandError* outErrorKind)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
			{
				Fail(outError, outErrorKind, "No project is open (project.open or project.create)", EditorCommandError::Failed);
				return std::nullopt;
			}
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(setup);
			if (!metadata || metadata->Type != AssetType::AnimationClipSetup)
			{
				Fail(outError, outErrorKind, fmt::format("{} is not an animation clip setup (.stclip) of the project", setup.ToString()),
					EditorCommandError::InvalidParameters);
				return std::nullopt;
			}
			// The saved document (the file, or what a save in flight writes into it), not the loaded asset: a timeline drag may be
			// previewing other data there, which an edit must not save.
			std::vector<uint8_t> document;
			std::string error;
			if (!AssetEdit::ReadDocument(context, setup, document, &error))
			{
				Fail(outError, outErrorKind, error, EditorCommandError::Failed);
				return std::nullopt;
			}
			const Ref<AnimationClipSetup> saved = AnimationClipSetup::Deserialize(document, &error);
			if (!saved)
			{
				Fail(outError, outErrorKind, fmt::format("The clip setup's file is not valid: {}", error), EditorCommandError::Failed);
				return std::nullopt;
			}
			return FollowClip(saved->GetData());
		}

		std::optional<float> GetClipDuration(AssetHandle clip, std::string* outError, EditorCommandError* outErrorKind)
		{
			if (!clip.IsValid() || AssetManager::GetAssetType(clip) != AssetType::AnimationClip)
			{
				Fail(outError, outErrorKind, fmt::format("{} is not an animation clip (animation.info lists a model's clips)", clip.ToString()),
					EditorCommandError::InvalidParameters);
				return std::nullopt;
			}
			const Ref<AnimationClip> loaded = AssetManager::LoadAssetSync<AnimationClip>(clip);
			if (!loaded)
			{
				const Ref<AssetManagerBase>& manager = AssetManager::GetActive();
				Fail(outError, outErrorKind, fmt::format("Loading the animation clip failed: {}", manager ? manager->GetAssetError(clip) : "no asset manager"),
					EditorCommandError::Failed);
				return std::nullopt;
			}
			return loaded->GetDuration();
		}

		bool CheckEventTimes(const AnimationClipSetupData& data, float clipDuration, std::string* outError)
		{
			for (const AnimationEventTrack& track : data.Tracks)
			{
				for (size_t index = 0; index < track.Events.size(); index++)
				{
					const AnimationClipEvent& event = track.Events[index];
					if (event.StartTime + event.Duration > clipDuration + c_ClipEndTolerance)
					{
						if (outError)
						{
							*outError = fmt::format("Track '{}', event {}: it ends at {} seconds, after the clip's end ({} seconds)", track.Name, index,
								event.StartTime + event.Duration, clipDuration);
						}
						return false;
					}
				}
			}
			return true;
		}

		bool SetData(EditorContext& context, AssetHandle setup, const AnimationClipSetupData& data, const std::string& name, const std::string& mergeKey,
			std::string* outError, EditorCommandError* outErrorKind)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return Fail(outError, outErrorKind, "No project is open (project.open or project.create)", EditorCommandError::Failed);
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(setup);
			if (!metadata || metadata->Type != AssetType::AnimationClipSetup)
			{
				return Fail(outError, outErrorKind, fmt::format("{} is not an animation clip setup (.stclip) of the project", setup.ToString()),
					EditorCommandError::InvalidParameters);
			}

			std::string error;
			std::vector<uint8_t> before;
			if (!AssetEdit::ReadDocument(context, setup, before, &error))
				return Fail(outError, outErrorKind, error, EditorCommandError::Failed);
			const Ref<AnimationClipSetup> saved = AnimationClipSetup::Deserialize(before);
			AnimationClipSetupData edited = data;
			AnimationClipSetup::SortEvents(edited);
			ReleaseEditedTracks(context, edited, saved ? FollowClip(saved->GetData()) : AnimationClipSetupData());
			const std::optional<std::string> document = BuildDocument(edited, &error);
			if (!document)
				return Fail(outError, outErrorKind, fmt::format("Invalid clip setup: {}", error), EditorCommandError::InvalidParameters);
			std::vector<uint8_t> after(document->begin(), document->end());
			// The same data in another form (a document written by hand) is no change either: the file keeps its form.
			if (before == after || (saved && FollowClip(saved->GetData()) == edited))
			{
				after = before;
				// A preview may have published other data meanwhile: the saved document is what stays loaded.
				if (!AssetEdit::PreviewDocument(*assets, setup, after, &error))
					return Fail(outError, outErrorKind, error, EditorCommandError::Failed);
				return true;
			}
			if (!AssetEdit::SaveDocument(context, setup, after, &error))
				return Fail(outError, outErrorKind, error, EditorCommandError::Failed);
			context.GetUndoStack().Record(CreateScope<AssetDocumentAction>(context, setup, name, std::move(before), std::move(after), mergeKey));
			return true;
		}

		bool PreviewData(EditorContext& context, AssetHandle setup, const AnimationClipSetupData& data, std::string* outError)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return Fail(outError, nullptr, "No project is open (project.open or project.create)", EditorCommandError::Failed);
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(setup);
			if (!metadata || metadata->Type != AssetType::AnimationClipSetup)
				return Fail(outError, nullptr, fmt::format("{} is not an animation clip setup (.stclip) of the project", setup.ToString()), EditorCommandError::Failed);
			std::string error;
			const std::optional<std::string> document = BuildDocument(data, &error);
			if (!document)
				return Fail(outError, nullptr, fmt::format("Invalid clip setup: {}", error), EditorCommandError::InvalidParameters);
			const std::vector<uint8_t> bytes(document->begin(), document->end());
			return AssetEdit::PreviewDocument(*assets, setup, bytes, outError);
		}

		nlohmann::json Describe(AssetHandle setup, const Ref<const AnimationClipSetup>& asset)
		{
			nlohmann::json result = { { "asset", UUIDToJson(setup) }, { "type", "AnimationClipSetup" }, { "setup", AnimationClipSetup::DataToJson(asset->GetData()) } };
			nlohmann::json clip = { { "asset", UUIDToJson(asset->GetClip()) }, { "loaded", false } };
			const Ref<AnimationClip> loaded = AssetManager::GetAssetType(asset->GetClip()) == AssetType::AnimationClip
				? AssetManager::LoadAssetSync<AnimationClip>(asset->GetClip()) : nullptr;
			if (!loaded)
			{
				result["clip"] = std::move(clip);
				return result;
			}
			clip["loaded"] = true;
			clip["name"] = loaded->GetName();
			clip["duration"] = loaded->GetDuration();
			result["clip"] = std::move(clip);

			// What graphs play: the setup bound to the loaded clip (sync events as fractions of the clip).
			const Ref<const AnimationClipSetup> source = AnimationClipSetup::Bind(*asset, loaded);
			if (!source)
				return result;
			result["setup"] = AnimationClipSetup::DataToJson(source->GetData());
			nlohmann::json syncEvents = nlohmann::json::array();
			for (const SyncTrack::Event& event : source->GetSyncTrack().GetEvents())
			{
				// Ids are hashes; the names come from the sync track's events, whose order the markers follow.
				std::string_view name;
				for (const AnimationClipSourceEvent& sourceEvent : source->GetEvents())
				{
					if (sourceEvent.ID == event.ID && sourceEvent.ID != c_NoAnimationID)
					{
						name = sourceEvent.Name;
						break;
					}
				}
				syncEvents.push_back({ { "id", std::string(name) }, { "start", event.StartTime }, { "duration", event.Duration } });
			}
			result["syncTrack"] = std::move(syncEvents);
			result["droppedEvents"] = source->GetDroppedEventCount();
			return result;
		}

	}

}
