// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceDescriptors/ResourceDescriptor_AnimationClip.h,
// Code/EngineTools/Animation/Events/AnimationEventTracks.h, Code/EngineTools/Timeline/Timeline.h
#pragma once

#include "Strata/Animation/AnimationEventTypes.h"
#include "Strata/Asset/Asset.h"

#include <nlohmann/json_fwd.hpp>

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	// Names of the event types, foot phases and transition rules as documents and commands write them ("ID", "Foot",
	// "Transition"; "LeftFootDown"...; "AllowTransition"...).
	const char* AnimationEventTypeToString(AnimationEventType type);
	std::optional<AnimationEventType> AnimationEventTypeFromString(std::string_view text);
	const char* FootPhaseToString(FootPhase phase);
	std::optional<FootPhase> FootPhaseFromString(std::string_view text);
	const char* TransitionRuleToString(TransitionRule rule);
	std::optional<TransitionRule> TransitionRuleFromString(std::string_view text);

	// Whether a track's events are moments (immediate: a footstep sound) or spans (duration: a foot phase, a window where
	// transitions are allowed). Esoterica's Timeline::ItemType: ID tracks may be either, Foot and Transition tracks hold
	// spans.
	enum class AnimationEventTrackKind : uint8_t
	{
		Immediate = 0,
		Duration
	};

	const char* AnimationEventTrackKindToString(AnimationEventTrackKind kind);
	std::optional<AnimationEventTrackKind> AnimationEventTrackKindFromString(std::string_view text);

	// An event of a clip as authored, in seconds of the source clip.
	struct AnimationClipEvent
	{
		float StartTime = 0.0f; // Seconds from the clip's start
		float Duration = 0.0f;  // Seconds; 0 in immediate tracks, above 0 in duration tracks
		// ID events: the id (required). Transition events: an optional marker id. Foot events: none.
		std::string ID;
		FootPhase Foot = FootPhase::LeftFootDown;               // Foot events
		TransitionRule Rule = TransitionRule::AllowTransition; // Transition events

		bool operator==(const AnimationClipEvent&) const = default;
	};

	// A track of events of one type and kind. The sync track (at most one per clip) makes the clip's sync track: one sync
	// event per event, starting at its start and lasting until the next one's (Esoterica's compiler).
	struct AnimationEventTrack
	{
		std::string Name; // Unique in the clip: commands and the timeline name tracks by it
		AnimationEventType Type = AnimationEventType::ID;
		AnimationEventTrackKind Kind = AnimationEventTrackKind::Immediate;
		bool IsSyncTrack = false;
		std::vector<AnimationClipEvent> Events; // Sorted by start time (Create sorts them, keeping the order of equal starts)

		bool operator==(const AnimationEventTrack&) const = default;
	};

	// Everything a clip setup holds, as plain data (commands, the timeline and tests build it; Create validates it).
	struct AnimationClipSetupData
	{
		AssetHandle Clip = UUID::Null(); // The imported animation clip it sets up (required)
		bool Loop = true;                // Whether a Clip node plays it looping
		bool RootMotion = true;          // Whether a Clip node samples its root motion
		std::vector<AnimationEventTrack> Tracks;

		bool operator==(const AnimationClipSetupData&) const = default;

		// The track with a name, or null.
		const AnimationEventTrack* FindTrack(std::string_view name) const;
		AnimationEventTrack* FindTrack(std::string_view name);
		// The sync track, or null.
		const AnimationEventTrack* FindSyncTrack() const;
	};

	// The setup of an imported animation clip for animation graphs: Esoterica's clip descriptor without its resource
	// compiler. It names the source clip (a glTF sub-asset, which carries no events), holds typed event tracks (ID, foot
	// phase and transition markers; immediate or duration) and marks one of them as the sync track, and says whether Clip
	// nodes loop it and sample its root motion. An engine-native document (".stclip", AssetType::AnimationClipSetup):
	//   { "Strata": { "Format": "AnimationClipSetup", "Version": 1 },
	//     "AnimationClipSetup": { "Clip": "<animation clip handle>", "Loop": true, "RootMotion": true,
	//       "Tracks": [ { "Name", "Type": "ID" | "Foot" | "Transition", "Kind": "Immediate" | "Duration", "Sync": false,
	//         "Events": [ { "Start": seconds, "Duration": seconds (duration tracks), "ID": text (ID: required; Transition:
	//           optional), "Foot": "LeftFootDown" | "RightFootPassing" | "RightFootDown" | "LeftFootPassing" | "None" (Foot),
	//           "Rule": "AllowTransition" | "ConditionallyAllowTransition" | "BlockTransition" (Transition) } ] } ] } }
	// Members a type does not use and unknown members are refused; "Loop", "RootMotion", "Tracks", "Kind" (ID: Immediate,
	// others: Duration), "Sync" and "Duration" may be left out. Times are seconds of the source clip; the runtime form
	// (AnimationClipSetupSource) turns them into fractions of the loaded clip, dropping events past its end.
	class AnimationClipSetup : public Asset
	{
	public:
		static AssetType GetStaticType() { return AssetType::AnimationClipSetup; }
		AssetType GetType() const override { return GetStaticType(); }

		static constexpr uint32_t c_FormatVersion = 1;
		static constexpr uint32_t c_MaxTracks = 64;
		static constexpr uint32_t c_MaxEventsPerTrack = 1024;
		static constexpr uint32_t c_MaxNameLength = 256;
		static constexpr float c_MaxTime = 3600.0f;        // Seconds: starts and ends of events
		static constexpr float c_SyncStartTolerance = 1.0e-4f; // Seconds: sync events closer than this start together

		// Validates (null with the first problem and where it is) and sorts every track's events by start time.
		static Ref<AnimationClipSetup> Create(AnimationClipSetupData data, std::string* outError = nullptr);
		// The checks of Create, without making an asset: false with the first problem.
		static bool Validate(const AnimationClipSetupData& data, std::string* outError = nullptr);
		// Sorts every track's events by start time (stable), as Create does.
		static void SortEvents(AnimationClipSetupData& data);

		static Ref<AnimationClipSetup> FromJson(const nlohmann::json& document, std::string* outError = nullptr);
		static Ref<AnimationClipSetup> Deserialize(std::span<const uint8_t> data, std::string* outError = nullptr);
		// The assets a stored document references: its source clip.
		static bool CollectReferences(const nlohmann::json& document, std::vector<AssetHandle>& outReferences, std::string* outError = nullptr);
		nlohmann::json Serialize() const;
		// The document's content object ("AnimationClipSetup"), as commands take it, and back (every member, so that
		// DataFromJson(DataToJson(data)) == data for valid data).
		static std::optional<AnimationClipSetupData> DataFromJson(const nlohmann::json& content, std::string* outError = nullptr);
		static nlohmann::json DataToJson(const AnimationClipSetupData& data);
		static nlohmann::json TrackToJson(const AnimationEventTrack& track);
		static nlohmann::json EventToJson(const AnimationEventTrack& track, const AnimationClipEvent& event);
		// One track or event object of the document's form (as commands take them; `what` names it in errors).
		static std::optional<AnimationEventTrack> TrackFromJson(const nlohmann::json& object, std::string* outError = nullptr);
		static std::optional<AnimationClipEvent> EventFromJson(const nlohmann::json& object, AnimationEventType type, AnimationEventTrackKind kind,
			std::string* outError = nullptr);

		AssetMemoryUsage GetMemoryUsage() const override;

		const AnimationClipSetupData& GetData() const { return m_Data; }
		AssetHandle GetClip() const { return m_Data.Clip; }
		bool IsLooping() const { return m_Data.Loop; }
		bool SamplesRootMotion() const { return m_Data.RootMotion; }
		const std::vector<AnimationEventTrack>& GetTracks() const { return m_Data.Tracks; }
	private:
		AnimationClipSetup() = default;
	private:
		AnimationClipSetupData m_Data;
	};

}
