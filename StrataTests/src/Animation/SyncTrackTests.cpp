#include <doctest/doctest.h>

#include "Strata/Animation/SyncTrack.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

using namespace Strata;

namespace
{

	constexpr float c_Tolerance = 1.0e-5f;

	SyncTrack MakeTrack(std::vector<float> starts, int32_t offset = 0)
	{
		std::vector<SyncTrack::EventMarker> markers;
		for (size_t index = 0; index < starts.size(); index++)
			markers.push_back(SyncTrack::EventMarker { starts[index], MakeAnimationID("Event" + std::to_string(index)) });
		return SyncTrack::FromMarkers(markers, offset);
	}

	float SumDurations(const SyncTrack& track)
	{
		float sum = 0.0f;
		for (const SyncTrack::Event& event : track.GetEvents())
			sum += event.Duration;
		return sum;
	}

	// The distance between two fractions of a loop, across the loop's end.
	float LoopDistance(float a, float b)
	{
		const float distance = std::abs(a - b);
		return std::min(distance, 1.0f - distance);
	}

}

TEST_SUITE("Animation.Graph.Sync")
{
	TEST_CASE("The default track is one event over the whole animation")
	{
		const SyncTrack track;
		REQUIRE(track.GetEventCount() == 1);
		CHECK(track.GetEvents()[0] == SyncTrack::Event { c_NoAnimationID, 0.0f, 1.0f });
		CHECK(track.GetTime(0.25f) == SyncTrackTime { 0, 0.25f });
		CHECK(track.GetPercentageThrough(SyncTrackTime { 0, 0.75f }) == doctest::Approx(0.75f));
		// The end is the last event at 100%, not the first at 0%.
		CHECK(track.GetTime(1.0f) == SyncTrackTime { 0, 1.0f });
		CHECK(track.GetTime(1.25f) == SyncTrackTime { 0, 0.25f });
		CHECK(SyncTrack::GetDefault() == track);
	}

	TEST_CASE("Markers make events that tile the loop, the last wrapping to the first")
	{
		const SyncTrack track = MakeTrack({ 0.2f, 0.7f });
		REQUIRE(track.GetEventCount() == 2);
		CHECK(track.GetEvents()[0].StartTime == doctest::Approx(0.2f));
		CHECK(track.GetEvents()[0].Duration == doctest::Approx(0.5f));
		CHECK(track.GetEvents()[1].StartTime == doctest::Approx(0.7f));
		CHECK(track.GetEvents()[1].Duration == doctest::Approx(0.5f));
		CHECK(SumDurations(track) == doctest::Approx(1.0f));
		CHECK(track.GetEventID(1) == MakeAnimationID("Event1"));

		// Before the first marker the time is in the last event, which wraps around the loop.
		const SyncTrackTime early = track.GetTime(0.1f);
		CHECK(early.EventIndex == 1);
		CHECK(early.PercentageThrough == doctest::Approx(0.8f));
		CHECK(track.GetPercentageThrough(early) == doctest::Approx(0.1f));
		CHECK(track.GetTime(0.45f).EventIndex == 0);
		CHECK(track.GetTime(0.45f).PercentageThrough == doctest::Approx(0.5f));
		CHECK(track.GetEventDuration(1) == doctest::Approx(0.5f));
		// The end of the loop is its start: in the wrapping last event, not at its end.
		CHECK(track.GetTime(1.0f).EventIndex == 1);
		CHECK(track.GetTime(1.0f).PercentageThrough == doctest::Approx(0.6f));
	}

	TEST_CASE("Markers are sorted, and those out of range, repeated or non-finite are left out")
	{
		const std::vector<SyncTrack::EventMarker> markers = { { 0.5f, MakeAnimationID("B") }, { 0.0f, MakeAnimationID("A") }, { 0.5f, MakeAnimationID("C") },
			{ 1.0f, MakeAnimationID("D") }, { -0.1f, MakeAnimationID("E") }, { std::nanf(""), MakeAnimationID("F") } };
		const SyncTrack track = SyncTrack::FromMarkers(markers);
		REQUIRE(track.GetEventCount() == 2);
		CHECK(track.GetEventIDWithoutOffset(0) == MakeAnimationID("A"));
		CHECK(track.GetEventIDWithoutOffset(1) == MakeAnimationID("B"));
		CHECK(SyncTrack::FromMarkers({}) == SyncTrack());

		// A single marker: one event over the loop, starting at the marker.
		const SyncTrack single = MakeTrack({ 0.3f });
		REQUIRE(single.GetEventCount() == 1);
		CHECK(single.GetEvents()[0].Duration == doctest::Approx(1.0f));
		CHECK(single.GetTime(0.3f) == SyncTrackTime { 0, 0.0f });
		CHECK(single.GetTime(0.2f).PercentageThrough == doctest::Approx(0.9f));

		// Offsets wrap onto the events.
		CHECK(MakeTrack({ 0.0f, 0.5f, 0.75f }, -1).GetStartEventOffset() == 2);
		CHECK(MakeTrack({ 0.0f, 0.5f, 0.75f }, 7).GetStartEventOffset() == 1);
	}

	TEST_CASE("Stored events load only when they tile one loop")
	{
		const std::vector<SyncTrack::Event> good = { { MakeAnimationID("A"), 0.1f, 0.4f }, { MakeAnimationID("B"), 0.5f, 0.6f } };
		const SyncTrack track = SyncTrack::FromEvents(good, 1);
		CHECK(track.GetEventCount() == 2);
		CHECK(track.GetStartEventOffset() == 1);
		const std::vector<SyncTrack::Event> gap = { { 0, 0.0f, 0.4f }, { 0, 0.5f, 0.5f } };
		CHECK(SyncTrack::FromEvents(gap) == SyncTrack());
		const std::vector<SyncTrack::Event> zero = { { 0, 0.0f, 0.0f }, { 0, 0.0f, 1.0f } };
		CHECK(SyncTrack::FromEvents(zero) == SyncTrack());
		CHECK(SyncTrack::FromEvents({}) == SyncTrack());
	}

	TEST_CASE("Percentages and sync times convert both ways, with and without offsets")
	{
		const SyncTrack track = MakeTrack({ 0.0f, 0.3f, 0.45f, 0.8f }, 1);
		for (int32_t step = 0; step < 200; step++)
		{
			const float percentage = static_cast<float>(step) / 200.0f;
			CAPTURE(percentage);
			const SyncTrackTime withOffset = track.GetTime(percentage);
			CHECK(withOffset.IsValid());
			CHECK(track.GetPercentageThrough(withOffset) == doctest::Approx(percentage).epsilon(1.0e-5));
			const SyncTrackTime withoutOffset = track.GetTimeWithoutOffset(percentage);
			CHECK(track.GetPercentageThroughWithoutOffset(withoutOffset) == doctest::Approx(percentage).epsilon(1.0e-5));
			// The offset only renumbers the events.
			CHECK(withOffset.EventIndex == (withoutOffset.EventIndex + 3) % 4);
			CHECK(withOffset.PercentageThrough == doctest::Approx(withoutOffset.PercentageThrough));
		}
		// With an offset of 1, sync time 0 is the start of the second event.
		CHECK(track.GetPercentageThrough(track.GetStartTime()) == doctest::Approx(0.3f));
		CHECK(track.GetOffsetStartTime() == SyncTrackTime { 1, 0.0f });
		CHECK(track.GetOffsetEndTime() == SyncTrackTime { 0, 1.0f });
		CHECK(track.GetEventDuration(0) == doctest::Approx(0.15f));
		CHECK(track.GetEventDurationWithoutOffset(0) == doctest::Approx(0.3f));
		// Times before the start count backwards (Esoterica leaves negative fractions there).
		CHECK(track.GetTimeWithoutOffset(-0.25f) == track.GetTimeWithoutOffset(0.75f));
	}

	TEST_CASE("Updates move through events and across the loop")
	{
		const SyncTrack track = MakeTrack({ 0.0f, 0.5f });
		// Half way through the last event, half the track on: half way through the first event of the next loop.
		const SyncTrackTime moved = track.UpdateEventTime(SyncTrackTime { 1, 0.5f }, 0.5f);
		CHECK(moved.EventIndex == 0);
		CHECK(moved.PercentageThrough == doctest::Approx(0.5f));
		const SyncTrackTime many = track.UpdateEventTime(SyncTrackTime { 0, 0.0f }, 3.25f);
		CHECK(many == SyncTrackTime { 0, 0.5f });
		const SyncTrackTime backwards = track.UpdateEventTime(SyncTrackTime { 0, 0.5f }, -0.5f);
		CHECK(backwards.EventIndex == 1);
		CHECK(backwards.PercentageThrough == doctest::Approx(0.5f));
	}

	TEST_CASE("Updates and the end of the track keep the start offset")
	{
		// Esoterica's UpdateEventTime read the start time with the offset and returned the new time without it (and the other
		// way round), and its end of the track named the last event without the offset: both move offset tracks to the wrong
		// event.
		const SyncTrack track = MakeTrack({ 0.0f, 0.3f, 0.45f, 0.8f }, 1);
		for (const SyncTrackTime& start : { SyncTrackTime { 0, 0.0f }, SyncTrackTime { 1, 0.5f }, SyncTrackTime { 3, 0.25f } })
		{
			CAPTURE(start.EventIndex);
			// No time: the same instant (an event's start may come back as the end of the event before it).
			const SyncTrackTime same = track.UpdateEventTime(start, 0.0f);
			CHECK(track.GetPercentageThrough(same) == doctest::Approx(track.GetPercentageThrough(start)).epsilon(1.0e-4));
			const SyncTrackTime moved = track.UpdateEventTime(start, 0.1f);
			CHECK(track.GetPercentageThrough(moved) == doctest::Approx(track.GetPercentageThrough(start) + 0.1f).epsilon(1.0e-4));
			const SyncTrackTime movedWithoutOffset = track.UpdateEventTimeWithoutOffset(start, 0.1f);
			CHECK(track.GetPercentageThroughWithoutOffset(movedWithoutOffset)
				== doctest::Approx(track.GetPercentageThroughWithoutOffset(start) + 0.1f).epsilon(1.0e-4));
		}
		// Within an event, no time names the same event.
		CHECK(track.UpdateEventTime(SyncTrackTime { 1, 0.5f }, 0.0f).EventIndex == 1);
		CHECK(track.UpdateEventTimeWithoutOffset(SyncTrackTime { 1, 0.5f }, 0.0f).EventIndex == 1);
		CHECK(track.GetTime(1.0f) == SyncTrackTime { 2, 1.0f });
		CHECK(track.GetTimeWithoutOffset(1.0f) == SyncTrackTime { 3, 1.0f });
		CHECK(track.GetPercentageThrough(track.GetTime(1.0f)) == doctest::Approx(1.0f));
	}

	TEST_CASE("The share a range covers counts events, across the loop")
	{
		const SyncTrack track = MakeTrack({ 0.0f, 0.1f, 0.6f, 0.9f });
		CHECK(track.CalculatePercentageCovered(SyncTrackTime { 1, 0.25f }, SyncTrackTime { 1, 0.75f }) == doctest::Approx(0.125f));
		CHECK(track.CalculatePercentageCovered(SyncTrackTime { 0, 0.5f }, SyncTrackTime { 2, 0.5f }) == doctest::Approx(0.5f));
		// From the last event into the next loop.
		CHECK(track.CalculatePercentageCovered(SyncTrackTime { 3, 0.5f }, SyncTrackTime { 1, 0.0f }) == doctest::Approx(0.375f));
		// The same time is a whole loop (Esoterica's convention); a later time in the same event is not.
		CHECK(track.CalculatePercentageCovered(SyncTrackTimeRange(SyncTrackTime { 2, 0.4f })) == doctest::Approx(1.0f));
		CHECK(track.CalculatePercentageCovered(SyncTrackTime { 2, 0.6f }, SyncTrackTime { 2, 0.4f }) == doctest::Approx(0.95f));
		// Event indices past the track wrap instead of looping for ever.
		CHECK(track.CalculatePercentageCovered(SyncTrackTime { 9, 0.0f }, SyncTrackTime { 6, 0.0f }) == doctest::Approx(0.25f));
	}

	TEST_CASE("Blended tracks have the least common multiple of the events")
	{
		const SyncTrack two = MakeTrack({ 0.0f, 0.4f });
		const SyncTrack three = MakeTrack({ 0.0f, 0.2f, 0.5f });
		CHECK(SyncTrack::LeastCommonMultiple(2, 3) == 6);
		CHECK(SyncTrack::LeastCommonMultiple(4, 6) == 12);
		CHECK(SyncTrack::LeastCommonMultiple(0, 3) == 1);

		for (float weight : { 0.0f, 0.3f, 0.5f, 0.8f, 1.0f })
		{
			CAPTURE(weight);
			const SyncTrack blended = SyncTrack::Blend(two, three, weight);
			REQUIRE(blended.GetEventCount() == 6);
			CHECK(SumDurations(blended) == doctest::Approx(1.0f));
			CHECK(blended.GetEvents()[0].StartTime == 0.0f);
			CHECK_FALSE(blended.HasStartOffset());
			for (int32_t index = 0; index < 6; index++)
			{
				// Ids follow the track with the larger weight (track 0 at 0.5); durations blend the sources' events, each
				// scaled to its share of the six.
				const AnimationID id = weight > 0.5f ? three.GetEventID(index) : two.GetEventID(index);
				CHECK(blended.GetEventID(index) == id);
				const float expected = two.GetEvent(index).Duration / 3.0f * (1.0f - weight) + three.GetEvent(index).Duration / 2.0f * weight;
				CHECK(blended.GetEvents()[static_cast<size_t>(index)].Duration == doctest::Approx(expected).epsilon(1.0e-5));
			}
		}

		// Sources with offsets: the blend starts where both start.
		const SyncTrack offset = SyncTrack::Blend(MakeTrack({ 0.0f, 0.4f }, 1), three, 0.0f);
		CHECK(offset.GetEventID(0) == MakeAnimationID("Event1"));
		CHECK(offset.GetEvents()[0].Duration == doctest::Approx(0.6f / 3.0f));

		// Past the capacity the dominant track stays as it is.
		std::vector<float> starts37;
		for (int32_t index = 0; index < 37; index++)
			starts37.push_back(static_cast<float>(index) / 37.0f);
		const SyncTrack large = MakeTrack(starts37);
		CHECK(SyncTrack::Blend(large, two, 0.4f) == large);
		CHECK(SyncTrack::Blend(large, two, 0.6f) == two);

		CHECK(SyncTrack::CalculateDurationSynchronized(1.0f, 1.5f, 2, 3, 6, 0.0f) == doctest::Approx(3.0f));
		CHECK(SyncTrack::CalculateDurationSynchronized(1.0f, 1.5f, 2, 3, 6, 1.0f) == doctest::Approx(3.0f));
		CHECK(SyncTrack::CalculateDurationSynchronized(1.0f, 3.0f, 2, 3, 6, 0.5f) == doctest::Approx(4.5f));
	}

	TEST_CASE("Events are found by id, the closest one first, including the first event")
	{
		const std::vector<SyncTrack::EventMarker> markers = { { 0.0f, MakeAnimationID("Left") }, { 0.25f, MakeAnimationID("Right") }, { 0.5f, MakeAnimationID("Left") },
			{ 0.75f, MakeAnimationID("Right") } };
		const SyncTrack track = SyncTrack::FromMarkers(markers);
		CHECK(track.HasEventWithID(MakeAnimationID("Right")));
		CHECK_FALSE(track.HasEventWithID(MakeAnimationID("Jump")));
		CHECK(track.GetEventIndexForID(MakeAnimationID("Right")) == 1);
		CHECK(track.GetEventIndexForID(MakeAnimationID("Jump")) == 0);
		CHECK(track.GetClosestEventIndexForID(SyncTrackTime { 3, 0.5f }, MakeAnimationID("Right")) == 3);
		CHECK(track.GetClosestEventIndexForID(SyncTrackTime { 2, 0.5f }, MakeAnimationID("Right")) == 3);
		// Esoterica's search of earlier events stops before event 0 (it would answer 3 here); the port finds it.
		const std::vector<SyncTrack::EventMarker> edges = { { 0.0f, MakeAnimationID("Left") }, { 0.25f, MakeAnimationID("Right") }, { 0.5f, MakeAnimationID("Right") },
			{ 0.75f, MakeAnimationID("Left") } };
		CHECK(SyncTrack::FromMarkers(edges).GetClosestEventIndexForID(SyncTrackTime { 1, 0.5f }, MakeAnimationID("Left")) == 0);

		// With an offset, indices count from the start event.
		const SyncTrack offset = SyncTrack::FromMarkers(markers, 1);
		CHECK(offset.GetEventIndexForID(MakeAnimationID("Left")) == 3);
		CHECK(offset.GetEventIndexForIDWithoutOffset(MakeAnimationID("Right")) == 1);
		CHECK(offset.GetEventIndexForID(MakeAnimationID("Jump")) == 0);
	}

	TEST_CASE("Synchronized animations stay phase locked over 100,000 updates")
	{
		// A walk with two sync events (0.8 s) and a run with three (1.3 s) blended 40/60, updated as a synchronized blend
		// does: the blend's time moves by the time step over the synchronized duration, and each source takes the sync time
		// of the blended track (an event index wraps onto a track with fewer events).
		const SyncTrack walk = MakeTrack({ 0.05f, 0.55f });
		const SyncTrack run = MakeTrack({ 0.0f, 0.3f, 0.7f });
		const float weight = 0.6f;
		const SyncTrack blended = SyncTrack::Blend(walk, run, weight);
		REQUIRE(blended.GetEventCount() == 6);
		const float duration = SyncTrack::CalculateDurationSynchronized(0.8f, 1.3f, 2, 3, 6, weight);

		std::mt19937 random(9);
		std::uniform_real_distribution<float> step(1.0f / 240.0f, 1.0f / 20.0f);
		float time = 0.0f;
		double elapsed = 0.0;
		float worstPhase = 0.0f;
		for (int32_t update = 0; update < 100000; update++)
		{
			const float deltaTime = step(random);
			elapsed += deltaTime;
			const SyncTrackTime start = blended.GetTime(time);
			time = SyncTrackMath::GetNormalizedTime(time + deltaTime / duration);
			const SyncTrackTimeRange range(start, blended.GetTime(time));
			REQUIRE(range.IsValid());

			// Each source follows the range's end, so neither drifts from the other however long it runs.
			const float walkTime = walk.GetPercentageThrough(range.EndTime);
			const float runTime = run.GetPercentageThrough(range.EndTime);
			const SyncTrackTime walkSync = walk.GetTime(walkTime);
			const SyncTrackTime runSync = run.GetTime(runTime);
			// (At an event's very end or start, rounding may name the neighbouring event: the same instant.)
			if (range.EndTime.PercentageThrough > 1.0e-3f && range.EndTime.PercentageThrough < 1.0f - 1.0e-3f)
			{
				CHECK(walkSync.EventIndex == range.EndTime.EventIndex % 2);
				CHECK(runSync.EventIndex == range.EndTime.EventIndex % 3);
				worstPhase = std::max(worstPhase, std::abs(walkSync.PercentageThrough - runSync.PercentageThrough));
				worstPhase = std::max(worstPhase, std::abs(walkSync.PercentageThrough - range.EndTime.PercentageThrough));
			}
		}
		CHECK(worstPhase < 1.0e-3f);
		// The blend kept time: the loops it ran match the time that passed (to float precision of one loop's fraction).
		const double loops = elapsed / duration;
		CHECK(LoopDistance(static_cast<float>(loops - std::floor(loops)), time) < 0.02f);
	}
}
