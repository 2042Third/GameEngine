// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/Events/AnimationEventTracks.h,
// Code/EngineTools/Timeline/Timeline.h, Code/Engine/Animation/AnimationClip.h (GetEventsForRange)
#pragma once

#include "Strata/Animation/AnimationClipSource.h"
#include "Strata/Animation/AnimationEventTypes.h"
#include "Strata/Animation/SyncTrack.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	// Whether a track's events are moments (immediate: a footstep sound) or spans (duration: a foot phase, a window where
	// transitions are allowed). Esoterica's Timeline::ItemType: ID tracks may be either, Foot and Transition tracks hold
	// spans.
	enum class AnimationEventTrackKind : uint8_t
	{
		Immediate = 0,
		Duration
	};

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
		// What the clip's feet do, as they were measured (AnimationClip::MakeFeetTracks): it follows the clip when that is exported again
		// (AnimationClipSetup::FollowClip) until somebody changes an event.
		bool Measured = false;
		std::vector<AnimationClipEvent> Events; // Sorted by start time (Create sorts them, keeping the order of equal starts)

		bool operator==(const AnimationEventTrack&) const = default;
	};

	// An event of a clip as graphs sample it: start and end as fractions of the clip (equal
	// for immediate events), its length in seconds, its id (the ID event's id, the foot phase's name, the transition
	// marker's optional id) and type.
	struct AnimationClipSourceEvent
	{
		float StartTime = 0.0f; // Fraction of the clip
		float EndTime = 0.0f;   // Fraction of the clip (StartTime for immediate events)
		float Duration = 0.0f;  // Seconds (0 for immediate events)
		AnimationID ID = c_NoAnimationID;
		std::string_view Name; // Text the list keeps (one string per event)
		AnimationEventType Type = AnimationEventType::ID;
		FootPhase Foot = FootPhase::None;
		TransitionRule Rule = TransitionRule::AllowTransition;
		uint16_t Track = 0; // Index of its track

		bool IsDurationEvent() const { return EndTime > StartTime; }
	};

	// The events of a clip's tracks as its playback asks for them: fractions of the clip, sorted by start (Esoterica's
	// compiled clip), and the sync track. A clip setup has one of its authored tracks, a clip one of what was measured of it.
	// Immutable once made: jobs read it on any thread, and sampling never allocates.
	class AnimationClipEventList
	{
	public:
		AnimationClipEventList() = default;
		// `duration`: the clip's, in seconds. Events starting past its end are left out (and counted), those ending past it end at it.
		AnimationClipEventList(std::span<const AnimationEventTrack> tracks, float duration);

		// Each event's Name views the list's own strings: moving keeps them, copying would not.
		AnimationClipEventList(const AnimationClipEventList&) = delete;
		AnimationClipEventList& operator=(const AnimationClipEventList&) = delete;
		AnimationClipEventList(AnimationClipEventList&&) = default;
		AnimationClipEventList& operator=(AnimationClipEventList&&) = default;

		float GetDuration() const { return m_Duration; }
		std::span<const AnimationClipSourceEvent> GetEvents() const { return m_Events; }
		uint32_t GetDroppedEventCount() const { return m_DroppedEvents; }
		// The sync track's markers; the default track of one event without them.
		const SyncTrack& GetSyncTrack() const { return m_SyncTrack; }
		void Sample(const AnimationClipEventQuery& query, SampledEventBuffer& events) const; // AnimationClipSource::SampleEvents
		uint64_t GetMemoryUsage() const; // Beside the object itself
	private:
		// An event's start and end in playing time (mirrored in reverse).
		static float GetPlayStart(const AnimationClipSourceEvent& event, bool reverse) { return reverse ? 1.0f - event.EndTime : event.StartTime; }
		static float GetPlayEnd(const AnimationClipSourceEvent& event, bool reverse) { return reverse ? 1.0f - event.StartTime : event.EndTime; }
		// The index in m_Events of the event playing time meets `order`th (by start forward, by end in reverse).
		uint32_t GetPlayIndex(size_t order, bool reverse) const { return reverse ? m_ReverseOrder[order] : static_cast<uint32_t>(order); }
	private:
		float m_Duration = 0.0f;
		std::vector<AnimationClipSourceEvent> m_Events; // By start time
		std::vector<std::string> m_EventNames;          // Per event: what its Name views
		std::vector<uint32_t> m_ReverseOrder;           // Event indices by end time, latest first
		SyncTrack m_SyncTrack;
		uint32_t m_DroppedEvents = 0;
	};

}
