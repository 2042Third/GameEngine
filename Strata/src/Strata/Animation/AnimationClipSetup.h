// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceDescriptors/ResourceDescriptor_AnimationClip.h,
// Code/EngineTools/Animation/Events/AnimationEventTracks.h, Code/EngineTools/Timeline/Timeline.h,
// Code/Engine/Animation/AnimationClip.h (GetEventsForRange),
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_AnimationClip.cpp (SampleEvents),
// Code/EngineTools/Animation/ResourceCompilers/ResourceCompiler_AnimationClip.cpp (ProcessEventsData)
#pragma once

#include "Strata/Animation/AnimationClipSource.h"
#include "Strata/Animation/AnimationEventTypes.h"
#include "Strata/Animation/SyncTrack.h"
#include "Strata/Asset/Asset.h"
#include "Strata/Core/Base.h"

#include <nlohmann/json_fwd.hpp>

#include <mutex>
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

	class AnimationClip;

	// An event of a bound clip setup (AnimationClipSetup::Bind) on its clip: start and end as fractions of the clip (equal
	// for immediate events), its length in seconds, its id (the ID event's id, the foot phase's name, the transition
	// marker's optional id) and type.
	struct AnimationClipSourceEvent
	{
		float StartTime = 0.0f; // Fraction of the clip
		float EndTime = 0.0f;   // Fraction of the clip (StartTime for immediate events)
		float Duration = 0.0f;  // Seconds (0 for immediate events)
		AnimationID ID = c_NoAnimationID;
		// Text the bound setup keeps, one string per event: two events never share it, so a Clip node that removes an event
		// sampled on both sides of a loop boundary (same name, id and type) never takes another event of the same id for it.
		std::string_view Name;
		AnimationEventType Type = AnimationEventType::ID;
		FootPhase Foot = FootPhase::None;
		TransitionRule Rule = TransitionRule::AllowTransition;
		uint16_t Track = 0; // Index of its track in the setup

		bool IsDurationEvent() const { return EndTime > StartTime; }
	};

	// The setup of an imported animation clip for animation graphs: Esoterica's clip descriptor and, bound to its loaded
	// clip, its compiled clip. It names the source clip (a glTF sub-asset, which carries no events), holds typed event
	// tracks (ID, foot phase and transition markers; immediate or duration), marks one of them as the sync track and says
	// whether Clip nodes may loop it and sample its root motion. An engine-native document (".stclip",
	// AssetType::AnimationClipSetup):
	//   { "Strata": { "Format": "AnimationClipSetup", "Version": 1 },
	//     "AnimationClipSetup": { "Clip": "<animation clip handle>", "Loop": true, "RootMotion": true,
	//       "Tracks": [ { "Name", "Type": "ID" | "Foot" | "Transition", "Kind": "Immediate" | "Duration", "Sync": false,
	//         "Events": [ { "Start": seconds, "Duration": seconds (duration tracks), "ID": text (ID: required; Transition:
	//           optional), "Foot": "LeftFootDown" | "RightFootPassing" | "RightFootDown" | "LeftFootPassing" | "None" (Foot),
	//           "Rule": "AllowTransition" | "ConditionallyAllowTransition" | "BlockTransition" (Transition) } ] } ] } }
	// Members a type does not use and unknown members are refused; "Loop", "RootMotion", "Tracks", "Kind" (ID: Immediate,
	// others: Duration), "Sync" and "Duration" may be left out. Times are seconds of the source clip.
	//
	// A setup is a clip source for graphs' Clip nodes (AnimationClipSource, which the node finds with dynamic_cast on its
	// resource) once it is bound to its loaded clip. The loader makes it unbound (the clip is a reference that loads on
	// its own), and an unbound setup has no clip to play: a Clip node given one plays nothing. Whoever makes graph
	// instances therefore loads a setup's clip (GetClip) with it, waits until both are in, and hands instances
	// GetBound(clip) in place of the loaded setup. The bound form turns times into fractions of the loaded clip, sorted by
	// start (Esoterica's compiler): events starting past the clip's end are left out (and counted), those ending past it
	// end at it (the clip may have been re-imported shorter since the events were authored). Its sync track has a marker
	// at each start of the sync track's events, with the event's id (SyncTrack::FromMarkers); without one it is the
	// default track of one event. A bound setup is immutable: jobs read it on any thread, and sampling never allocates.
	class AnimationClipSetup : public Asset, public AnimationClipSource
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

		// The setup bound to its loaded clip: a new asset (the same handle and data) that plays it. Null when the clip is
		// missing or is another clip than the one the setup names (a clip without a handle, as tests make, is taken).
		static Ref<const AnimationClipSetup> Bind(const AnimationClipSetup& setup, Ref<const AnimationClip> clip);
		// Bind, made once and shared by every caller with the same clip object (made again when the clip object is
		// replaced: a re-import or reload). What graph instances get for a resource that is a clip setup. Any thread.
		Ref<const AnimationClipSetup> GetBound(const Ref<const AnimationClip>& clip) const;

		AssetMemoryUsage GetMemoryUsage() const override;

		const AnimationClipSetupData& GetData() const { return m_Data; }
		AssetHandle GetClip() const { return m_Data.Clip; }
		// Whether Clip nodes playing it may loop it and sample its root motion: a node does what both its own Loop and
		// SampleRootMotion properties and these allow.
		bool IsLooping() const { return m_Data.Loop; }
		bool SamplesRootMotion() const { return m_Data.RootMotion; }
		const std::vector<AnimationEventTrack>& GetTracks() const { return m_Data.Tracks; }

		// The bound form (empty while unbound).
		bool IsBound() const { return m_Clip != nullptr; }
		const Ref<const AnimationClip>& GetBoundClip() const { return m_Clip; }
		float GetDuration() const { return m_Duration; } // Seconds of the bound clip
		std::span<const AnimationClipSourceEvent> GetEvents() const { return m_Events; }
		// The events Bind left out because they start after the clip ends.
		uint32_t GetDroppedEventCount() const { return m_DroppedEvents; }

		// AnimationClipSource: the bound clip (null while unbound), the sync track and the events of one stretch of
		// playback. A stretch runs, in playing time (the clip's time, mirrored when the query plays in reverse), from where
		// the playhead was to where it is:
		// - An immediate event is sampled when the playhead passes it: from where it was (included) to where it is
		//   (excluded), plus at the trailing edge (the clip's end, or its start in reverse) in a stretch that reaches it. A
		//   stretch that does not move samples none, so a clip held at its end does not repeat its last frame's events
		//   (Esoterica's GetEventsForRange did).
		// - A duration event is sampled in every stretch that overlaps it, starting before where the playhead is and ending
		//   after where it was (a stretch starting exactly at its end does not sample it again, as Esoterica's inclusive
		//   overlap did), and while the playhead stands inside it. PercentageThrough says how far through it the playhead
		//   is now, in the playing direction (1 in the stretch that leaves it).
		// Events carry the query's node and branch state, their type, foot phase, transition rule and length in seconds;
		// weights start at 1; events past the buffer's capacity are dropped (the buffer counts them). Loop boundaries are
		// the Clip node's: it asks for the stretch to the end and the one from the start, and keeps a duration event
		// sampled in both once.
		const AnimationClip* GetAnimationClip() const override { return m_Clip.get(); }
		const SyncTrack& GetSyncTrack() const override;
		void SampleEvents(const AnimationClipEventQuery& query, SampledEventBuffer& events) const override;
	private:
		AnimationClipSetup() = default;

		// An event's start and end in playing time (mirrored in reverse).
		static float GetPlayStart(const AnimationClipSourceEvent& event, bool reverse) { return reverse ? 1.0f - event.EndTime : event.StartTime; }
		static float GetPlayEnd(const AnimationClipSourceEvent& event, bool reverse) { return reverse ? 1.0f - event.StartTime : event.EndTime; }
		// The events in the order playing time meets their starts.
		const AnimationClipSourceEvent& GetPlayEvent(size_t index, bool reverse) const { return m_Events[reverse ? m_ReverseOrder[index] : index]; }
	private:
		AnimationClipSetupData m_Data;

		// The bound form.
		Ref<const AnimationClip> m_Clip;
		float m_Duration = 0.0f;
		std::vector<AnimationClipSourceEvent> m_Events; // By start time
		std::vector<std::string> m_EventNames;          // Per event: what its Name views
		std::vector<uint32_t> m_ReverseOrder;           // Event indices by end time, latest first
		SyncTrack m_SyncTrack;
		uint32_t m_DroppedEvents = 0;

		// GetBound's shared bound form.
		mutable std::mutex m_BoundMutex;
		mutable Ref<const AnimationClipSetup> m_Bound;
	};

}
