// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/AnimationSyncTrack.cpp
#include "stpch.h"
#include "Strata/Animation/SyncTrack.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace Strata
{

	namespace
	{

		// Durations below this cannot be divided by (a degenerate event: the time is at its start).
		constexpr float c_MinEventDuration = 1.0e-6f;
		constexpr float c_TilingTolerance = 1.0e-4f;

		float Lerp(float a, float b, float t)
		{
			return a + (b - a) * t;
		}

	}

	namespace SyncTrackMath
	{

		void GetLoopCountAndNormalizedTime(float percentage, int32_t& outLoopCount, float& outNormalized)
		{
			if (!std::isfinite(percentage))
			{
				outLoopCount = 0;
				outNormalized = 0.0f;
				return;
			}
			const float loops = std::floor(percentage);
			// Esoterica takes the integer part (ModF), which leaves negative fractions for times before the start; the floor
			// keeps the fraction in [0, 1) for backwards updates too. Loop counts beyond the integer range are irrelevant:
			// only the fraction is used to find events.
			outLoopCount = static_cast<int32_t>(std::clamp(loops, -1.0e9f, 1.0e9f));
			outNormalized = percentage - loops;
			// The subtraction rounds up to 1 for tiny negative times (-1e-9 is 1 - 1e-9 = 1.0f): that is the start.
			if (outNormalized >= 1.0f)
			{
				outNormalized = 0.0f;
				outLoopCount++;
			}
		}

		float GetNormalizedTime(float percentage)
		{
			int32_t loops = 0;
			float normalized = 0.0f;
			GetLoopCountAndNormalizedTime(percentage, loops, normalized);
			if (loops > 0 && normalized == 0.0f)
				normalized = 1.0f;
			return normalized;
		}

	}

	SyncTrack::SyncTrack()
	{
		m_Events[0] = Event();
		m_EventCount = 1;
	}

	const SyncTrack& SyncTrack::GetDefault()
	{
		static const SyncTrack s_Default;
		return s_Default;
	}

	SyncTrack SyncTrack::FromMarkers(std::span<const EventMarker> markers, int32_t startEventOffset)
	{
		SyncTrack track;
		std::array<EventMarker, c_MaxEvents> sorted {};
		uint32_t count = 0;
		for (const EventMarker& marker : markers)
		{
			if (count == c_MaxEvents)
				break;
			if (!std::isfinite(marker.StartTime) || marker.StartTime < 0.0f || marker.StartTime >= 1.0f)
				continue;
			sorted[count++] = marker;
		}
		std::stable_sort(sorted.begin(), sorted.begin() + count, [](const EventMarker& a, const EventMarker& b) { return a.StartTime < b.StartTime; });
		// Markers at the time of an earlier one would make events of no duration.
		uint32_t unique = 0;
		for (uint32_t index = 0; index < count; index++)
		{
			if (unique > 0 && sorted[index].StartTime <= sorted[unique - 1].StartTime)
				continue;
			sorted[unique++] = sorted[index];
		}
		if (unique == 0)
			return track;

		track.m_EventCount = unique;
		for (uint32_t index = 0; index < unique; index++)
			track.m_Events[index] = Event { sorted[index].ID, sorted[index].StartTime, 0.0f };
		for (uint32_t index = 0; index + 1 < unique; index++)
			track.m_Events[index].Duration = track.m_Events[index + 1].StartTime - track.m_Events[index].StartTime;
		// The last event covers the rest of the loop, wrapping around to the first event's start.
		track.m_Events[unique - 1].Duration = 1.0f - (track.m_Events[unique - 1].StartTime - track.m_Events[0].StartTime);
		track.m_StartEventOffset = track.ClampIndexToTrack(startEventOffset);
		return track;
	}

	SyncTrack SyncTrack::FromEvents(std::span<const Event> events, int32_t startEventOffset)
	{
		SyncTrack track;
		if (events.empty() || events.size() > c_MaxEvents)
			return track;
		const float first = events[0].StartTime;
		if (!std::isfinite(first) || first < 0.0f || first >= 1.0f)
			return track;
		float expectedStart = first;
		for (const Event& event : events)
		{
			if (!std::isfinite(event.StartTime) || !std::isfinite(event.Duration) || event.Duration < c_MinEventDuration
				|| std::abs(event.StartTime - expectedStart) > c_TilingTolerance)
				return track;
			expectedStart = event.StartTime + event.Duration;
		}
		if (std::abs(expectedStart - (first + 1.0f)) > c_TilingTolerance)
			return track;

		track.m_EventCount = static_cast<uint32_t>(events.size());
		std::copy(events.begin(), events.end(), track.m_Events.begin());
		track.m_StartEventOffset = track.ClampIndexToTrack(startEventOffset);
		return track;
	}

	SyncTrack SyncTrack::Blend(const SyncTrack& track0, const SyncTrack& track1, float blendWeight)
	{
		blendWeight = std::isfinite(blendWeight) ? std::clamp(blendWeight, 0.0f, 1.0f) : 0.0f;
		const int32_t eventCount0 = track0.GetEventCount();
		const int32_t eventCount1 = track1.GetEventCount();
		const int32_t lcm = LeastCommonMultiple(eventCount0, eventCount1);
		if (lcm > static_cast<int32_t>(c_MaxEvents))
			return blendWeight > 0.5f ? track1 : track0;

		// Each source event spans lcm / count events of the blend: its duration is shared out over them.
		const float durationScale0 = static_cast<float>(eventCount0) / static_cast<float>(lcm);
		const float durationScale1 = static_cast<float>(eventCount1) / static_cast<float>(lcm);

		SyncTrack blended;
		blended.m_EventCount = static_cast<uint32_t>(lcm);
		float blendedStart = 0.0f;
		for (int32_t index = 0; index < lcm; index++)
		{
			// GetEvent counts from each track's start event, so the blend starts where both of them start.
			const Event& event0 = track0.GetEvent(index);
			const Event& event1 = track1.GetEvent(index);
			const float duration = Lerp(event0.Duration * durationScale0, event1.Duration * durationScale1, blendWeight);
			blended.m_Events[index] = Event { blendWeight > 0.5f ? event1.ID : event0.ID, blendedStart, duration };
			blendedStart += duration;
		}

		// blendedStart is now the blended track's whole length: normalize it to one loop.
		if (blendedStart > c_MinEventDuration)
		{
			const float scale = 1.0f / blendedStart;
			for (int32_t index = 0; index < lcm; index++)
			{
				blended.m_Events[index].StartTime *= scale;
				blended.m_Events[index].Duration *= scale;
			}
		}
		// The last event reaches the end of the track exactly.
		Event& last = blended.m_Events[lcm - 1];
		last.StartTime = std::min(last.StartTime, 1.0f);
		last.Duration = 1.0f - last.StartTime;
		return blended;
	}

	float SyncTrack::CalculateDurationSynchronized(float duration0, float duration1, int32_t eventCount0, int32_t eventCount1, int32_t eventsLCM, float blendWeight)
	{
		if (eventCount0 <= 0 || eventCount1 <= 0 || eventsLCM <= 0)
			return Lerp(duration0, duration1, blendWeight);
		const float scaledDuration0 = duration0 * (static_cast<float>(eventsLCM) / static_cast<float>(eventCount0));
		const float scaledDuration1 = duration1 * (static_cast<float>(eventsLCM) / static_cast<float>(eventCount1));
		return Lerp(scaledDuration0, scaledDuration1, blendWeight);
	}

	int32_t SyncTrack::LeastCommonMultiple(int32_t a, int32_t b)
	{
		if (a < 1 || b < 1)
			return 1;
		return (a / std::gcd(a, b)) * b;
	}

	bool SyncTrack::HasEventWithID(AnimationID id) const
	{
		for (uint32_t index = 0; index < m_EventCount; index++)
		{
			if (m_Events[index].ID == id)
				return true;
		}
		return false;
	}

	int32_t SyncTrack::GetEventIndexForID(AnimationID id) const
	{
		for (uint32_t index = 0; index < m_EventCount; index++)
		{
			if (m_Events[index].ID == id)
				return ClampIndexToTrack(static_cast<int32_t>(index) - m_StartEventOffset);
		}
		// Esoterica returns the raw offset here, which is the start event's index only without an offset; the start event
		// counted with the offset is 0.
		return 0;
	}

	int32_t SyncTrack::GetClosestEventIndexForID(const SyncTrackTime& time, AnimationID id) const
	{
		const int32_t specified = ClampIndexToTrack(time.EventIndex);
		if (m_Events[specified].ID == id)
			return ClampIndexToTrack(specified - m_StartEventOffset);

		// Esoterica's search of the earlier events stops before the first; this one includes it.
		int32_t lowerFound = -1;
		int32_t lowerDistance = 0;
		for (int32_t index = specified - 1; index >= 0; index--)
		{
			if (m_Events[index].ID == id)
			{
				lowerFound = index;
				lowerDistance = specified - index;
				break;
			}
		}
		int32_t upperFound = -1;
		int32_t upperDistance = 0;
		for (int32_t index = specified + 1; index < GetEventCount(); index++)
		{
			if (m_Events[index].ID == id)
			{
				upperFound = index;
				upperDistance = index - specified;
				break;
			}
		}

		if (lowerFound >= 0 && upperFound >= 0)
			return ClampIndexToTrack((lowerDistance < upperDistance ? lowerFound : upperFound) - m_StartEventOffset);
		if (lowerFound >= 0)
			return ClampIndexToTrack(lowerFound - m_StartEventOffset);
		if (upperFound >= 0)
			return ClampIndexToTrack(upperFound - m_StartEventOffset);
		return 0;
	}

	int32_t SyncTrack::GetEventIndexForIDWithoutOffset(AnimationID id) const
	{
		for (uint32_t index = 0; index < m_EventCount; index++)
		{
			if (m_Events[index].ID == id)
				return static_cast<int32_t>(index);
		}
		return 0;
	}

	SyncTrackTime SyncTrack::GetTime(float percentage, bool withOffset) const
	{
		const int32_t eventCount = GetEventCount();
		const int32_t offset = withOffset ? m_StartEventOffset : 0;
		// The end of the animation is the end of the last event, not the start of the first. (Esoterica assumes that the last
		// event ends at 1; one that wraps past it ends at the first event's start, and 1 is then a time within it. It also
		// returns the last event's index without the start offset, which names another event on tracks that have one.)
		if (percentage == 1.0f && m_Events[0].StartTime == 0.0f)
			return SyncTrackTime { ClampIndexToTrack(eventCount - 1 - offset), 1.0f };

		int32_t loopCount = 0;
		float through = 0.0f;
		SyncTrackMath::GetLoopCountAndNormalizedTime(percentage, loopCount, through);

		SyncTrackTime time;
		if (through < m_Events[0].StartTime)
		{
			// Before the first event's start: in the last event, which wraps around the loop.
			const Event& last = m_Events[eventCount - 1];
			time.EventIndex = eventCount - 1;
			const float eventDelta = m_Events[0].StartTime - through;
			time.PercentageThrough = last.Duration > c_MinEventDuration ? (last.Duration - eventDelta) / last.Duration : 0.0f;
		}
		else
		{
			// The first event that ends at or after the time; the last one when rounding leaves the time past every end.
			time.EventIndex = eventCount - 1;
			for (int32_t index = 0; index < eventCount; index++)
			{
				if (m_Events[index].StartTime + m_Events[index].Duration >= through)
				{
					time.EventIndex = index;
					break;
				}
			}
			const Event& event = m_Events[time.EventIndex];
			time.PercentageThrough = event.Duration > c_MinEventDuration ? (through - event.StartTime) / event.Duration : 0.0f;
		}
		time.PercentageThrough = std::clamp(time.PercentageThrough, 0.0f, 1.0f);

		// Esoterica adds the loop count's events before wrapping, which the wrap takes away again: only the offset counts.
		time.EventIndex = ClampIndexToTrack(time.EventIndex - offset);
		return time;
	}

	float SyncTrack::GetPercentageThrough(const SyncTrackTime& time, bool withOffset) const
	{
		const int32_t offset = withOffset ? m_StartEventOffset : 0;
		const int32_t eventIndex = ClampIndexToTrack(time.EventIndex + offset);
		const float through = std::isfinite(time.PercentageThrough) ? std::clamp(time.PercentageThrough, 0.0f, 1.0f) : 0.0f;
		const Event& event = m_Events[eventIndex];
		float percentage = event.StartTime + event.Duration * through;
		// Only the last event may wrap around the end of the track.
		if (percentage > 1.0f)
			percentage = SyncTrackMath::GetNormalizedTime(percentage);
		return percentage;
	}

	float SyncTrack::GetEventDuration(int32_t eventIndex, bool withOffset) const
	{
		const float start = GetPercentageThrough(SyncTrackTime { eventIndex, 0.0f }, withOffset);
		const float end = GetPercentageThrough(SyncTrackTime { eventIndex, 1.0f }, withOffset);
		if (end < start)
			return (1.0f - start) + end;
		return end - start;
	}

	float SyncTrack::CalculatePercentageCovered(const SyncTrackTime& startTime, const SyncTrackTime& endTime) const
	{
		const int32_t eventCount = GetEventCount();
		const int32_t startEvent = ClampIndexToTrack(startTime.EventIndex);
		const int32_t endEvent = ClampIndexToTrack(endTime.EventIndex);
		const float startThrough = std::isfinite(startTime.PercentageThrough) ? std::clamp(startTime.PercentageThrough, 0.0f, 1.0f) : 0.0f;
		const float endThrough = std::isfinite(endTime.PercentageThrough) ? std::clamp(endTime.PercentageThrough, 0.0f, 1.0f) : 0.0f;

		float distance = 0.0f;
		if (startEvent == endEvent && startThrough < endThrough)
		{
			distance = endThrough - startThrough;
		}
		else
		{
			// The rest of the start event, every whole event up to the end event (across the loop), then the end event's part.
			distance = 1.0f - startThrough;
			int32_t eventIndex = startEvent + 1;
			while (eventIndex != endEvent)
			{
				if (eventIndex == eventCount)
				{
					eventIndex = 0;
				}
				else
				{
					distance += 1.0f;
					eventIndex++;
				}
			}
			distance += endThrough;
		}
		return distance / static_cast<float>(eventCount);
	}

	bool SyncTrack::operator==(const SyncTrack& other) const
	{
		if (m_EventCount != other.m_EventCount || m_StartEventOffset != other.m_StartEventOffset)
			return false;
		return std::equal(m_Events.begin(), m_Events.begin() + m_EventCount, other.m_Events.begin());
	}

}
