// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/AnimationSyncTrack.h
#pragma once

#include "Strata/Animation/AnimationTypes.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <span>

namespace Strata
{

	// A position on a sync track in event time: the index of a sync event and how far through that event (0 to 1). This
	// is how animations are synchronized: two clips at the same sync time are at the same phase (the same foot down),
	// whatever their lengths.
	struct SyncTrackTime
	{
		int32_t EventIndex = 0;
		float PercentageThrough = 0.0f;

		bool IsValid() const { return std::isfinite(PercentageThrough) && PercentageThrough >= 0.0f && PercentageThrough <= 1.0f; }
		// The event index plus the percentage through it (1.25: a quarter through event 1).
		float ToFloat() const { return static_cast<float>(EventIndex) + PercentageThrough; }

		bool operator==(const SyncTrackTime&) const = default;
	};

	// An update range in sync time: a synchronized update moves a node from StartTime to EndTime (a leader's update, which
	// followers take over so that they keep its phase).
	struct SyncTrackTimeRange
	{
		SyncTrackTime StartTime;
		SyncTrackTime EndTime;

		SyncTrackTimeRange() = default;
		explicit SyncTrackTimeRange(const SyncTrackTime& time)
			: StartTime(time), EndTime(time)
		{
		}
		SyncTrackTimeRange(const SyncTrackTime& startTime, const SyncTrackTime& endTime)
			: StartTime(startTime), EndTime(endTime)
		{
		}

		bool IsValid() const { return StartTime.IsValid() && EndTime.IsValid(); }
		void Reset(const SyncTrackTime& time = SyncTrackTime())
		{
			StartTime = time;
			EndTime = time;
		}
	};

	// The sync events of an animation: periods that tile its timeline once (a loop), each with an id (the marker's name, a
	// foot phase) and a start and duration as fractions of the whole (percentages, 0 to 1). The last event wraps around to
	// the first when the first does not start at 0. A start event offset makes another event the track's first (a walk
	// that starts on its right foot), so event indices "with offset" count from it.
	//
	// Tracks have a fixed capacity (c_MaxEvents) and never allocate: nodes build blended tracks every update. Blending two
	// tracks yields the least common multiple of their event counts (2 and 3 events: 6), so that each event of the result
	// maps onto a whole event of each source. Where that would exceed c_MaxEvents, the blend keeps the track with the larger
	// weight unchanged (the phase of the other then follows it only approximately); authored tracks are far below it.
	class SyncTrack
	{
	public:
		static constexpr uint32_t c_MaxEvents = 64;

		// A sync marker: where an event starts (a fraction of the animation) and its id. Events last until the next marker.
		struct EventMarker
		{
			float StartTime = 0.0f;
			AnimationID ID = c_NoAnimationID;
		};

		struct Event
		{
			AnimationID ID = c_NoAnimationID;
			float StartTime = 0.0f; // Fraction of the track
			float Duration = 1.0f;  // Fraction of the track

			bool operator==(const Event&) const = default;
		};

		// The default track: one event over the whole animation.
		SyncTrack();

		// The track of sync markers: one event per marker, lasting until the next one (the last until the first, across the
		// loop). Markers may come in any order; those outside [0, 1), non-finite or at the time of an earlier one are left
		// out, and those past c_MaxEvents too. No markers: the default track. startEventOffset names the event the track
		// starts with (any integer: it is wrapped onto the events).
		static SyncTrack FromMarkers(std::span<const EventMarker> markers, int32_t startEventOffset = 0);
		// A track of events as they are (a stored track). Events must tile one loop: in order, with positive durations, each
		// starting where the previous ends, the last ending at the first's start plus 1 (within 1e-4); otherwise, and for no
		// events or more than c_MaxEvents, the default track (Esoterica trusts its compiler here; documents are untrusted).
		static SyncTrack FromEvents(std::span<const Event> events, int32_t startEventOffset = 0);
		// The blend of two tracks (weight 0: track0, 1: track1): durations blend, start times follow the blended durations
		// (blending start times would be meaningless). It has the least common multiple of their event counts, starts at
		// their offsets and has no offset itself; ids come from the track of the larger weight (track0 at 0.5).
		static SyncTrack Blend(const SyncTrack& track0, const SyncTrack& track1, float blendWeight);

		// The duration of a synchronized blend of two animations (seconds): each duration scaled to the events' least common
		// multiple, then blended.
		static float CalculateDurationSynchronized(float duration0, float duration1, int32_t eventCount0, int32_t eventCount1, int32_t eventsLCM, float blendWeight);
		// The least common multiple of two positive event counts (1 for counts below 1).
		static int32_t LeastCommonMultiple(int32_t a, int32_t b);
		// The shared default track (one event).
		static const SyncTrack& GetDefault();

		int32_t GetEventCount() const { return static_cast<int32_t>(m_EventCount); }
		std::span<const Event> GetEvents() const { return std::span<const Event>(m_Events.data(), m_EventCount); }

		bool HasStartOffset() const { return m_StartEventOffset != 0; }
		void ClearStartOffset() { m_StartEventOffset = 0; }
		int32_t GetStartEventOffset() const { return m_StartEventOffset; }

		// The event at an index counted from the start event (wrapped onto the track), and its id.
		const Event& GetEvent(int32_t index) const { return m_Events[ClampIndexToTrack(index + m_StartEventOffset)]; }
		AnimationID GetEventID(int32_t index) const { return GetEvent(index).ID; }
		// The same, counted from the track's first event.
		const Event& GetEventWithoutOffset(int32_t index) const { return m_Events[ClampIndexToTrack(index)]; }
		AnimationID GetEventIDWithoutOffset(int32_t index) const { return GetEventWithoutOffset(index).ID; }

		bool HasEventWithID(AnimationID id) const;
		// The index (with offset) of the first event with the id; the start event's index (0) when none has it.
		int32_t GetEventIndexForID(AnimationID id) const;
		// The index (with offset) of the event with the id closest to `time`'s event (searching earlier and later events
		// without wrapping, the nearer winning, the later on a tie); the start event's when none has it.
		int32_t GetClosestEventIndexForID(const SyncTrackTime& time, AnimationID id) const;
		// The index (without offset) of the first event with the id; 0 when none has it.
		int32_t GetEventIndexForIDWithoutOffset(AnimationID id) const;

		// An event's duration as a fraction of the track.
		float GetEventDuration(int32_t eventIndex) const { return GetEventDuration(eventIndex, true); }
		float GetEventDurationWithoutOffset(int32_t eventIndex) const { return GetEventDuration(eventIndex, false); }

		// The sync time a fraction `delta` of the track after `startTime` (with offset), and without offset. (Esoterica reads
		// the start with the offset and returns the end without it, and the other way round: tracks with a start offset would
		// jump by the offset on every update.)
		SyncTrackTime UpdateEventTime(const SyncTrackTime& startTime, float delta) const
		{
			return GetTime(GetPercentageThrough(startTime, true) + delta, true);
		}
		SyncTrackTime UpdateEventTimeWithoutOffset(const SyncTrackTime& startTime, float delta) const
		{
			return GetTime(GetPercentageThrough(startTime, false) + delta, false);
		}

		SyncTrackTime GetStartTime() const { return SyncTrackTime { 0, 0.0f }; }
		SyncTrackTime GetEndTime() const { return SyncTrackTime { GetEventCount() - 1, 1.0f }; }
		SyncTrackTime GetOffsetStartTime() const { return SyncTrackTime { m_StartEventOffset, 0.0f }; }
		SyncTrackTime GetOffsetEndTime() const { return SyncTrackTime { ClampIndexToTrack(GetEventCount() + m_StartEventOffset - 1), 1.0f }; }

		// The share of the track's events a range covers, counted in events (each event one share whatever its duration):
		// a range within one event covers the difference of its percentages over the event count; any other range runs
		// forward from its start to its end, across the loop. A range that starts and ends at the same time covers the
		// whole track (as Esoterica's: a sync update of zero length does not happen, a full loop does).
		float CalculatePercentageCovered(const SyncTrackTime& startTime, const SyncTrackTime& endTime) const;
		float CalculatePercentageCovered(const SyncTrackTimeRange& range) const { return CalculatePercentageCovered(range.StartTime, range.EndTime); }

		// The sync time at a fraction of the track (loops are wrapped away; on a track whose first event starts at 0,
		// 1 is the end of the last event rather than the start of the first), counted from the start event, and from the first event.
		SyncTrackTime GetTime(float percentage) const { return GetTime(percentage, true); }
		SyncTrackTime GetTimeWithoutOffset(float percentage) const { return GetTime(percentage, false); }
		// The fraction of the track a sync time is at (0 to 1), counted from the start event, and from the first event.
		float GetPercentageThrough(const SyncTrackTime& time) const { return GetPercentageThrough(time, true); }
		float GetPercentageThroughWithoutOffset(const SyncTrackTime& time) const { return GetPercentageThrough(time, false); }

		bool operator==(const SyncTrack& other) const;
	private:
		int32_t ClampIndexToTrack(int32_t eventIndex) const
		{
			const int32_t eventCount = GetEventCount();
			int32_t clamped = eventIndex % eventCount;
			if (clamped < 0)
				clamped += eventCount;
			return clamped;
		}

		SyncTrackTime GetTime(float percentage, bool withOffset) const;
		float GetPercentageThrough(const SyncTrackTime& time, bool withOffset) const;
		float GetEventDuration(int32_t eventIndex, bool withOffset) const;
	private:
		std::array<Event, c_MaxEvents> m_Events {};
		uint32_t m_EventCount = 1;
		int32_t m_StartEventOffset = 0;
	};

	namespace SyncTrackMath
	{

		// Splits a time in fractions of an animation into whole loops and the fraction through the current one, always in
		// [0, 1) (floor semantics, so times before the start count backwards: -0.25 is loop -1, 0.75 through).
		void GetLoopCountAndNormalizedTime(float percentage, int32_t& outLoopCount, float& outNormalized);
		// The fraction through the current loop, where the exact end of a later loop is 1 rather than 0.
		float GetNormalizedTime(float percentage);

	}

}
