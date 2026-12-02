#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "TestHelpers.h"

#include "Strata/Animation/AnimationClipSetup.h"
#include "Strata/Animation/AnimationClipSetupSource.h"
#include "Strata/Asset/AssetDependencies.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Reflection/PropertyJson.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	const AssetHandle c_SourceClip = UUID(0x5EC0000000000001ull);

	AnimationClipEvent MakeEvent(float start, float duration = 0.0f, std::string id = {})
	{
		AnimationClipEvent event;
		event.StartTime = start;
		event.Duration = duration;
		event.ID = std::move(id);
		return event;
	}

	AnimationEventTrack MakeTrack(std::string name, AnimationEventType type, AnimationEventTrackKind kind, std::vector<AnimationClipEvent> events,
		bool sync = false)
	{
		AnimationEventTrack track;
		track.Name = std::move(name);
		track.Type = type;
		track.Kind = kind;
		track.IsSyncTrack = sync;
		track.Events = std::move(events);
		return track;
	}

	// A setup of every kind of track, for a clip of 2 seconds: foot phases (the sync track), footsteps, a span and
	// transition windows.
	AnimationClipSetupData MakeWalkSetup()
	{
		AnimationClipSetupData data;
		data.Clip = c_SourceClip;
		data.RootMotion = false;
		AnimationClipEvent left = MakeEvent(0.0f, 1.0f);
		left.Foot = FootPhase::LeftFootDown;
		AnimationClipEvent right = MakeEvent(1.0f, 1.0f);
		right.Foot = FootPhase::RightFootDown;
		data.Tracks.push_back(MakeTrack("Feet", AnimationEventType::Foot, AnimationEventTrackKind::Duration, { left, right }, true));
		data.Tracks.push_back(MakeTrack("Steps", AnimationEventType::ID, AnimationEventTrackKind::Immediate, { MakeEvent(1.5f, 0.0f, "Step"),
			MakeEvent(0.5f, 0.0f, "Step") }));
		data.Tracks.push_back(MakeTrack("Swoosh", AnimationEventType::ID, AnimationEventTrackKind::Duration, { MakeEvent(0.5f, 0.5f, "Swoosh") }));
		AnimationClipEvent block = MakeEvent(0.0f, 0.4f);
		block.Rule = TransitionRule::BlockTransition;
		AnimationClipEvent allow = MakeEvent(0.4f, 1.2f, "Exit");
		data.Tracks.push_back(MakeTrack("Windows", AnimationEventType::Transition, AnimationEventTrackKind::Duration, { block, allow }));
		return data;
	}

	// A setup of one ID track (immediate events at the given seconds) of a clip of 1 second, and its source.
	Ref<const AnimationClipSetupSource> MakeSource(std::vector<AnimationEventTrack> tracks, float clipDuration = 1.0f, bool loop = true)
	{
		AnimationClipSetupData data;
		data.Clip = c_SourceClip;
		data.Loop = loop;
		data.Tracks = std::move(tracks);
		std::string error;
		const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(std::move(data), &error);
		REQUIRE_MESSAGE(setup, error);
		const Ref<const AnimationClipSetupSource> source = AnimationClipSetupSource::Create(setup, CreateWaveClip(clipDuration));
		REQUIRE(source);
		return source;
	}

	Ref<const AnimationClipSetupSource> MakeImmediateSource(std::vector<std::pair<float, const char*>> events, bool loop = true)
	{
		std::vector<AnimationClipEvent> list;
		for (const auto& [time, id] : events)
			list.push_back(MakeEvent(time, 0.0f, id));
		return MakeSource({ MakeTrack("Events", AnimationEventType::ID, AnimationEventTrackKind::Immediate, std::move(list)) }, 1.0f, loop);
	}

	// The names of an update's events, in order.
	std::vector<std::string> Sample(const AnimationClipSetupSource& source, float from, float delta, bool loop = true)
	{
		SampledEventBuffer buffer;
		const SampledEventRange range = source.SampleEvents(from, delta, loop, buffer);
		std::vector<std::string> names;
		for (const SampledEvent& event : buffer.GetEvents(range))
			names.emplace_back(event.Name);
		return names;
	}

	using Names = std::vector<std::string>;

	nlohmann::json ToDocument(const AnimationClipSetupData& data)
	{
		const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(data);
		REQUIRE(setup);
		return setup->Serialize();
	}

	std::optional<AnimationClipSetupData> ReadContent(const nlohmann::json& content, std::string& error)
	{
		return AnimationClipSetup::DataFromJson(content, &error);
	}

}

TEST_SUITE("Animation.ClipSetup")
{
	TEST_CASE("Clip setup documents round-trip every track type, kind and option, with events sorted by start")
	{
		const AnimationClipSetupData data = MakeWalkSetup();
		const nlohmann::json document = ToDocument(data);
		CHECK(document["Strata"]["Format"] == "AnimationClipSetup");
		CHECK(document["Strata"]["Version"] == 1);
		const std::string text = JsonUtils::Dump(document);
		std::string error;
		const Ref<AnimationClipSetup> loaded = AnimationClipSetup::Deserialize(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()), &error);
		REQUIRE_MESSAGE(loaded, error);
		CHECK(loaded->GetType() == AssetType::AnimationClipSetup);
		CHECK(loaded->GetClip() == c_SourceClip);
		CHECK(loaded->IsLooping());
		CHECK_FALSE(loaded->SamplesRootMotion());
		REQUIRE(loaded->GetTracks().size() == 4);
		// Sorted by start: the step at 0.5 seconds comes first.
		CHECK(loaded->GetTracks()[1].Events[0].StartTime == 0.5f);
		CHECK(loaded->GetTracks()[1].Events[1].StartTime == 1.5f);
		CHECK(loaded->GetTracks()[0].Events[1].Foot == FootPhase::RightFootDown);
		CHECK(loaded->GetTracks()[3].Events[0].Rule == TransitionRule::BlockTransition);
		CHECK(loaded->GetData().FindSyncTrack() == &loaded->GetTracks()[0]);
		CHECK(loaded->GetMemoryUsage().Cpu > 0);

		// The canonical form reads back to the same data.
		AnimationClipSetupData sorted = data;
		AnimationClipSetup::SortEvents(sorted);
		CHECK(loaded->GetData() == sorted);
		const std::optional<AnimationClipSetupData> again = ReadContent(AnimationClipSetup::DataToJson(loaded->GetData()), error);
		REQUIRE_MESSAGE(again, error);
		CHECK(*again == sorted);

		// What may be left out: options, tracks, kinds (ID: immediate, others: duration), sync flags and durations.
		const std::optional<AnimationClipSetupData> minimal = ReadContent({ { "Clip", UUIDToJson(c_SourceClip) }, { "Tracks", {
			{ { "Name", "Steps" }, { "Events", { { { "Start", 0.25 }, { "ID", "Step" } } } } },
			{ { "Name", "Feet" }, { "Type", "Foot" }, { "Events", { { { "Start", 0.0 }, { "Duration", 0.5 } } } } } } } }, error);
		REQUIRE_MESSAGE(minimal, error);
		CHECK(minimal->Loop);
		CHECK(minimal->RootMotion);
		CHECK(minimal->Tracks[0].Type == AnimationEventType::ID);
		CHECK(minimal->Tracks[0].Kind == AnimationEventTrackKind::Immediate);
		CHECK(minimal->Tracks[1].Kind == AnimationEventTrackKind::Duration);
		CHECK(minimal->Tracks[1].Events[0].Foot == FootPhase::LeftFootDown);
		CHECK_FALSE(minimal->Tracks[1].IsSyncTrack);
	}

	TEST_CASE("Clip setup documents refuse invalid content with the reason")
	{
		const nlohmann::json valid = AnimationClipSetup::DataToJson(MakeWalkSetup());
		std::string error;
		REQUIRE(ReadContent(valid, error));

		const auto refuse = [](const nlohmann::json& content, std::string_view expected)
		{
			std::string message;
			CAPTURE(content.dump());
			CHECK_FALSE(AnimationClipSetup::DataFromJson(content, &message));
			CHECK_MESSAGE(message.find(expected) != std::string::npos, message);
		};
		nlohmann::json content = valid;
		content["Unknown"] = 1;
		refuse(content, "unknown member \"Unknown\"");
		content = valid;
		content.erase("Clip");
		refuse(content, "\"Clip\"");
		content = valid;
		content["Clip"] = nullptr;
		refuse(content, "\"Clip\"");
		content = valid;
		content["Loop"] = 1;
		refuse(content, "\"Loop\"");
		content = valid;
		content["Tracks"] = nlohmann::json::object();
		refuse(content, "\"Tracks\" must be an array");
		content = valid;
		content["Tracks"][1]["Name"] = "Feet";
		refuse(content, "Two tracks are named 'Feet'");
		content = valid;
		content["Tracks"][1]["Name"] = "";
		refuse(content, "Track name");
		content = valid;
		content["Tracks"][1]["Sync"] = true;
		refuse(content, "both the sync track");
		content = valid;
		content["Tracks"][0]["Kind"] = "Immediate";
		refuse(content, "unknown member \"Duration\""); // Duration is not a member of immediate events
		content = valid;
		content["Tracks"][0]["Kind"] = "Sometimes";
		refuse(content, "unknown kind 'Sometimes'");
		content = valid;
		content["Tracks"][0]["Type"] = "Ragdoll";
		refuse(content, "unknown type 'Ragdoll'");
		content = valid;
		content["Tracks"][3]["Kind"] = "Immediate";
		for (nlohmann::json& event : content["Tracks"][3]["Events"])
			event.erase("Duration");
		refuse(content, "Transition tracks hold duration events");
		content = valid;
		content["Tracks"][1]["Events"][0]["Duration"] = 0.5;
		refuse(content, "unknown member \"Duration\"");
		content = valid;
		content["Tracks"][2]["Events"][0]["Duration"] = 0.0;
		refuse(content, "last longer than 0 seconds");
		content = valid;
		content["Tracks"][1]["Events"][0].erase("Start");
		refuse(content, "\"Start\"");
		content = valid;
		content["Tracks"][1]["Events"][0]["Start"] = -1.0;
		refuse(content, "\"Start\" must be 0 to");
		content = valid;
		content["Tracks"][1]["Events"][0]["Start"] = 1.0e9;
		refuse(content, "\"Start\" must be 0 to");
		content = valid;
		content["Tracks"][1]["Events"][0]["ID"] = "";
		refuse(content, "the ID must be 1 to");
		content = valid;
		content["Tracks"][1]["Events"][0]["ID"] = "Tab\there";
		refuse(content, "the ID must be 1 to");
		content = valid;
		content["Tracks"][0]["Events"][0]["ID"] = "Left";
		refuse(content, "unknown member \"ID\"");
		content = valid;
		content["Tracks"][0]["Events"][0]["Foot"] = "LeftHand";
		refuse(content, "unknown foot phase 'LeftHand'");
		content = valid;
		content["Tracks"][3]["Events"][0]["Rule"] = "Maybe";
		refuse(content, "unknown transition rule 'Maybe'");
		content = valid;
		content["Tracks"][0]["Events"][1]["Start"] = 0.00001;
		refuse(content, "two events starting at");
		content = valid;
		content["Tracks"][1]["Events"] = nlohmann::json::array();
		for (uint32_t index = 0; index <= AnimationClipSetup::c_MaxEventsPerTrack; index++)
			content["Tracks"][1]["Events"].push_back({ { "Start", 0.0 }, { "ID", "E" } });
		refuse(content, "at most 1024");
		content = valid;
		content["Tracks"][0]["Events"] = nlohmann::json::array();
		for (uint32_t index = 0; index <= SyncTrack::c_MaxEvents; index++)
			content["Tracks"][0]["Events"].push_back({ { "Start", index * 0.01 }, { "Duration", 0.01 } });
		refuse(content, "a sync track has at most");

		// Documents: the header, the version and the content object.
		nlohmann::json document = { { "Strata", { { "Format", "AnimationClipSetup" }, { "Version", 1 } } }, { "AnimationClipSetup", valid } };
		CHECK(AnimationClipSetup::FromJson(document, &error));
		document["Strata"]["Version"] = 2;
		CHECK_FALSE(AnimationClipSetup::FromJson(document, &error));
		CHECK(error.find("Unsupported animation clip setup version 2") != std::string::npos);
		document["Strata"]["Format"] = "AnimationController";
		CHECK_FALSE(AnimationClipSetup::FromJson(document, &error));
		document = { { "Strata", { { "Format", "AnimationClipSetup" }, { "Version", 1 } } } };
		CHECK_FALSE(AnimationClipSetup::FromJson(document, &error));
		CHECK_FALSE(AnimationClipSetup::Deserialize(std::span<const uint8_t>(), &error));

		// Data built in code is checked by the same rules.
		AnimationClipSetupData data = MakeWalkSetup();
		data.Tracks[1].Events[0].Duration = 0.1f;
		CHECK_FALSE(AnimationClipSetup::Create(data, &error));
		data = MakeWalkSetup();
		data.Tracks[1].Events[0].StartTime = std::nanf("");
		CHECK_FALSE(AnimationClipSetup::Create(data, &error));
		data = MakeWalkSetup();
		data.Clip = UUID::Null();
		CHECK_FALSE(AnimationClipSetup::Create(data, &error));
		data = MakeWalkSetup();
		data.Tracks[0].Events[0].ID = "Left";
		CHECK_FALSE(AnimationClipSetup::Create(data, &error));
		CHECK(error.find("foot events have no ID") != std::string::npos);
		data = MakeWalkSetup();
		data.Tracks.resize(AnimationClipSetup::c_MaxTracks + 1, data.Tracks[1]);
		CHECK_FALSE(AnimationClipSetup::Create(data, &error));
	}

	TEST_CASE("A clip setup references its source clip, and the dependency scan records it")
	{
		const nlohmann::json document = ToDocument(MakeWalkSetup());
		std::vector<AssetHandle> references;
		std::string error;
		REQUIRE(AnimationClipSetup::CollectReferences(document, references, &error));
		CHECK(references == std::vector<AssetHandle> { c_SourceClip });
		references.clear();
		REQUIRE(AssetDependencies::ScanDocument(AssetType::AnimationClipSetup, document, references, &error));
		CHECK(references == std::vector<AssetHandle> { c_SourceClip });
		nlohmann::json broken = document;
		broken["AnimationClipSetup"]["Clip"] = "not a handle";
		references.clear();
		CHECK_FALSE(AssetDependencies::ScanDocument(AssetType::AnimationClipSetup, broken, references, &error));
		CHECK(references.empty());
	}

	TEST_CASE("The source turns events into fractions of the loaded clip, leaving out those past its end")
	{
		AnimationClipSetupData data = MakeWalkSetup();
		data.Tracks[1].Events.push_back(MakeEvent(3.0f, 0.0f, "Late")); // Past the end of a 2 second clip
		data.Tracks[2].Events[0].Duration = 2.0f;                        // Reaches past the end: cut at it
		const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(data);
		REQUIRE(setup);
		const Ref<AnimationClip> clip = CreateWaveClip(2.0f);
		const Ref<const AnimationClipSetupSource> source = AnimationClipSetupSource::Create(setup, clip);
		REQUIRE(source);
		CHECK(source->GetDuration() == 2.0f);
		CHECK(source->GetDroppedEventCount() == 1);
		CHECK(source->IsLooping());
		CHECK_FALSE(source->SamplesRootMotion());
		CHECK(&source->GetClip() == clip.get());

		const std::span<const AnimationClipSourceEvent> events = source->GetEvents();
		REQUIRE(events.size() == 7);
		for (size_t index = 1; index < events.size(); index++)
			CHECK(events[index - 1].StartTime <= events[index].StartTime);
		for (const AnimationClipSourceEvent& event : events)
		{
			if (event.Name == "Swoosh")
			{
				CHECK(event.StartTime == 0.25f);
				CHECK(event.EndTime == 1.0f);
				CHECK(event.Duration == 1.5f);
			}
			if (event.Type == AnimationEventType::Foot)
			{
				CHECK(event.ID == MakeAnimationID(FootPhaseToString(event.Foot)));
				CHECK(event.Duration == 1.0f);
			}
			if (event.Name == "Step")
				CHECK_FALSE(event.IsDurationEvent());
		}

		// The sync track: a marker at each foot phase's start, named by the phase.
		const SyncTrack& sync = source->GetSyncTrack();
		REQUIRE(sync.GetEventCount() == 2);
		CHECK(sync.GetEvents()[0].ID == MakeAnimationID("LeftFootDown"));
		CHECK(sync.GetEvents()[0].StartTime == 0.0f);
		CHECK(sync.GetEvents()[0].Duration == doctest::Approx(0.5f));
		CHECK(sync.GetEvents()[1].ID == MakeAnimationID("RightFootDown"));

		// A setup of another clip, or a missing one, makes no source.
		const Ref<AnimationClip> other = CreateWaveClip(2.0f);
		other->Handle = UUID(0x5EC0000000000002ull);
		CHECK_FALSE(AnimationClipSetupSource::Create(setup, other));
		CHECK_FALSE(AnimationClipSetupSource::Create(setup, nullptr));
		CHECK_FALSE(AnimationClipSetupSource::Create(nullptr, clip));
		other->Handle = c_SourceClip;
		CHECK(AnimationClipSetupSource::Create(setup, other));
	}

	TEST_CASE("The sync track comes from the marked track's starts: offsets, one marker, none")
	{
		// Markers not starting at 0: the last event wraps around to the first.
		const Ref<const AnimationClipSetupSource> offset = MakeSource({ MakeTrack("Sync", AnimationEventType::ID, AnimationEventTrackKind::Immediate,
			{ MakeEvent(0.25f, 0.0f, "A"), MakeEvent(0.75f, 0.0f, "B") }, true) });
		REQUIRE(offset->GetSyncTrack().GetEventCount() == 2);
		CHECK(offset->GetSyncTrack().GetEvents()[0].StartTime == 0.25f);
		CHECK(offset->GetSyncTrack().GetEvents()[0].Duration == doctest::Approx(0.5f));
		CHECK(offset->GetSyncTrack().GetEvents()[1].ID == MakeAnimationID("B"));
		CHECK(offset->GetSyncTrack().GetEvents()[1].Duration == doctest::Approx(0.5f));

		// One marker: one event over the whole loop, starting at it.
		const Ref<const AnimationClipSetupSource> single = MakeSource({ MakeTrack("Sync", AnimationEventType::ID, AnimationEventTrackKind::Immediate,
			{ MakeEvent(0.4f, 0.0f, "Only") }, true) });
		REQUIRE(single->GetSyncTrack().GetEventCount() == 1);
		CHECK(single->GetSyncTrack().GetEvents()[0].ID == MakeAnimationID("Only"));
		CHECK(single->GetSyncTrack().GetEvents()[0].StartTime == doctest::Approx(0.4f));
		CHECK(single->GetSyncTrack().GetEvents()[0].Duration == doctest::Approx(1.0f));

		// No sync track (or an empty one): the default track of one event.
		const Ref<const AnimationClipSetupSource> none = MakeImmediateSource({ { 0.5f, "A" } });
		CHECK(none->GetSyncTrack() == SyncTrack::GetDefault());
		const Ref<const AnimationClipSetupSource> empty = MakeSource({ MakeTrack("Sync", AnimationEventType::Foot, AnimationEventTrackKind::Duration, {}, true) });
		CHECK(empty->GetSyncTrack() == SyncTrack::GetDefault());

		// Transition markers name sync events by their optional id.
		AnimationClipEvent marker = MakeEvent(0.0f, 0.5f, "Window");
		const Ref<const AnimationClipSetupSource> transitions = MakeSource({ MakeTrack("Sync", AnimationEventType::Transition,
			AnimationEventTrackKind::Duration, { marker, MakeEvent(0.5f, 0.5f) }, true) });
		REQUIRE(transitions->GetSyncTrack().GetEventCount() == 2);
		CHECK(transitions->GetSyncTrack().GetEvents()[0].ID == MakeAnimationID("Window"));
		CHECK(transitions->GetSyncTrack().GetEvents()[1].ID == c_NoAnimationID);
	}

	TEST_CASE("Immediate events are sampled once as the playhead passes them, forward, across loops and backwards")
	{
		const Ref<const AnimationClipSetupSource> source = MakeImmediateSource({ { 0.0f, "Start" }, { 0.25f, "A" }, { 0.5f, "B" }, { 0.75f, "C" } });
		// From where the playhead was (included) to where it is (excluded).
		CHECK(Sample(*source, 0.0f, 0.25f) == Names { "Start" });
		CHECK(Sample(*source, 0.25f, 0.25f) == Names { "A" });
		CHECK(Sample(*source, 0.3f, 0.1f).empty());
		CHECK(Sample(*source, 0.0f, 0.0f).empty());
		// Across the loop: to the end, then from the start, in that order.
		CHECK(Sample(*source, 0.6f, 0.5f) == Names { "C", "Start" });
		CHECK(Sample(*source, 0.8f, 0.5f) == Names { "Start", "A" });
		// A whole loop or more: every event once, in the order the playhead reaches them.
		CHECK(Sample(*source, 0.6f, 2.5f) == Names { "C", "Start", "A", "B" });
		CHECK(Sample(*source, 0.25f, 1.0f) == Names { "A", "B", "C", "Start" });
		CHECK(Sample(*source, 0.0f, 1000.0f) == Names { "Start", "A", "B", "C" });

		// Backwards: mirrored, ends first.
		CHECK(Sample(*source, 0.6f, -0.2f) == Names { "B" });
		CHECK(Sample(*source, 0.5f, -0.25f) == Names { "B" });
		CHECK(Sample(*source, 0.25f, -0.5f) == Names { "A", "Start" });
		CHECK(Sample(*source, 0.6f, -3.0f) == Names { "B", "A", "Start", "C" });

		// Not looping: the playhead stops at the ends, where the end's events fire once.
		CHECK(Sample(*source, 0.6f, 5.0f, false) == Names { "C" });
		CHECK(Sample(*source, 0.1f, -5.0f, false) == Names { "Start" });
		const Ref<const AnimationClipSetupSource> end = MakeImmediateSource({ { 1.0f, "End" } }, false);
		CHECK(Sample(*end, 0.5f, 0.5f, false) == Names { "End" });
		CHECK(Sample(*end, 0.9f, 0.5f) == Names { "End" });
		// Invalid times sample nothing.
		CHECK(Sample(*source, std::nanf(""), 0.1f).empty());
		CHECK(Sample(*source, 0.1f, INFINITY).empty());
	}

	TEST_CASE("A clip held at its end does not repeat its last frame's events (Esoterica's trailing edge)")
	{
		// Esoterica includes the trailing edge whenever an update ends at 1, so a clip that stopped at its end sampled its
		// last frame's events again in every update that followed. Only the update that reaches the end does here.
		const Ref<const AnimationClipSetupSource> source = MakeImmediateSource({ { 1.0f, "End" } }, false);
		CHECK(Sample(*source, 0.75f, 0.25f, false) == Names { "End" });
		CHECK(Sample(*source, 1.0f, 0.25f, false).empty());
		CHECK(Sample(*source, 1.0f, 0.0f, false).empty());
		// A looping clip at its end samples it once too: the next update starts past it.
		CHECK(Sample(*source, 1.0f, 0.25f, true).empty());
	}

	TEST_CASE("Duration events enter, continue and exit, once per update, in either direction")
	{
		// A span over [0.25, 0.75] of the clip, sampled in steps of an eighth (exact in floats).
		const Ref<const AnimationClipSetupSource> source = MakeSource({ MakeTrack("Spans", AnimationEventType::ID, AnimationEventTrackKind::Duration,
			{ MakeEvent(0.25f, 0.5f, "Span") }) });
		std::vector<float> forward;
		for (int step = 0; step < 8; step++)
		{
			SampledEventBuffer buffer;
			const SampledEventRange range = source->SampleEvents(step * 0.125f, 0.125f, buffer, 7, false);
			for (const SampledEvent& event : buffer.GetEvents(range))
			{
				CHECK(event.Name == "Span");
				CHECK(event.Duration == 0.5f);
				CHECK(event.SourceNode == 7);
				CHECK_FALSE(event.IsFromActiveBranch);
				CHECK_FALSE(event.IsGraphEvent);
				CHECK(event.EventType == AnimationEventType::ID);
				forward.push_back(event.PercentageThrough);
			}
		}
		CHECK(forward == std::vector<float> { 0.25f, 0.5f, 0.75f, 1.0f });

		// Backwards the playhead meets the end first; the percentage counts in the playing direction.
		std::vector<float> backward;
		for (int step = 0; step < 8; step++)
		{
			SampledEventBuffer buffer;
			const SampledEventRange range = source->SampleEvents(1.0f - step * 0.125f, -0.125f, buffer);
			for (const SampledEvent& event : buffer.GetEvents(range))
				backward.push_back(event.PercentageThrough);
		}
		CHECK(backward == std::vector<float> { 0.25f, 0.5f, 0.75f, 1.0f });

		// A playhead standing inside it keeps sampling it; one standing at its start or end does not.
		CHECK(Sample(*source, 0.5f, 0.0f) == Names { "Span" });
		CHECK(Sample(*source, 0.25f, 0.0f).empty());
		CHECK(Sample(*source, 0.75f, 0.0f).empty());
		// Left in the update that passes its end: exit once, never again from its end (Esoterica's inclusive overlap
		// sampled it again in an update starting exactly at its end).
		CHECK(Sample(*source, 0.75f, 0.125f).empty());

		// A span over the whole clip comes once in an update across the loop, as far through as the playhead is now.
		const Ref<const AnimationClipSetupSource> whole = MakeSource({ MakeTrack("Spans", AnimationEventType::ID, AnimationEventTrackKind::Duration,
			{ MakeEvent(0.0f, 1.0f, "Whole") }) });
		SampledEventBuffer buffer;
		SampledEventRange range = whole->SampleEvents(0.875f, 0.25f, buffer);
		REQUIRE(range.GetLength() == 1);
		CHECK(buffer.GetEvents(range)[0].PercentageThrough == 0.125f);
		// Over a whole loop it comes once too, the events active where the update began first.
		const Ref<const AnimationClipSetupSource> mixed = MakeSource({
			MakeTrack("Spans", AnimationEventType::ID, AnimationEventTrackKind::Duration, { MakeEvent(0.25f, 0.5f, "Span") }),
			MakeTrack("Points", AnimationEventType::ID, AnimationEventTrackKind::Immediate, { MakeEvent(0.125f, 0.0f, "Early"), MakeEvent(0.875f, 0.0f, "Late") }) });
		buffer.Reset();
		range = mixed->SampleEvents(0.5f, 1.25f, buffer);
		std::vector<std::string> names;
		for (const SampledEvent& event : buffer.GetEvents(range))
			names.emplace_back(event.Name);
		CHECK(names == Names { "Span", "Late", "Early" });
		// The update ends at 0.75, the span's end: it was left.
		CHECK(buffer.GetEvents(range)[0].PercentageThrough == 1.0f);
		buffer.Reset();
		range = mixed->SampleEvents(0.0f, 1.375f, buffer);
		REQUIRE(range.GetLength() == 3);
		CHECK(buffer.GetEvents(range)[0].Name == "Early");
		CHECK(buffer.GetEvents(range)[1].PercentageThrough == 0.25f);
	}

	TEST_CASE("Sampled events carry their type, foot phase, transition rule and length; a full buffer drops and counts")
	{
		const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(MakeWalkSetup());
		REQUIRE(setup);
		const Ref<const AnimationClipSetupSource> source = AnimationClipSetupSource::Create(setup, CreateWaveClip(2.0f));
		REQUIRE(source);
		SampledEventBuffer buffer;
		const SampledEventRange range = source->SampleEvents(0.0f, 0.3f, buffer);
		bool foot = false;
		bool block = false;
		bool exitWindow = false;
		bool step = false;
		for (const SampledEvent& event : buffer.GetEvents(range))
		{
			if (event.EventType == AnimationEventType::Foot)
			{
				foot = true;
				CHECK(event.Foot == FootPhase::LeftFootDown);
				CHECK(event.Name == "LeftFootDown");
				CHECK(event.Duration == 1.0f);
				CHECK(event.PercentageThrough == doctest::Approx(0.6f));
			}
			else if (event.EventType == AnimationEventType::Transition)
			{
				CHECK(event.Foot == FootPhase::None);
				if (event.Rule == TransitionRule::BlockTransition)
					block = true;
				else if (event.Name == "Exit" && event.Rule == TransitionRule::AllowTransition)
					exitWindow = true;
			}
			else if (event.Name == "Step")
			{
				step = true;
				CHECK(event.Duration == 0.0f);
				CHECK(event.PercentageThrough == 1.0f);
				CHECK(event.ID == MakeAnimationID("Step"));
			}
			CHECK(event.Weight == 1.0f);
		}
		CHECK(foot);
		CHECK(block);
		CHECK(exitWindow);
		CHECK(step);

		SampledEventBuffer small(2);
		const SampledEventRange clipped = source->SampleEvents(0.0f, 1.5f, small);
		CHECK(clipped.GetLength() == 2);
		CHECK(small.GetDroppedCount() > 0);
	}

	TEST_CASE("Over 100,000 updates of any size, every passed event comes exactly once and in order")
	{
		// Events at odd 128ths, steps of whole 64ths (exact in floats, so no event sits on an update's edge): every
		// crossing of an event's position by the playhead samples it once.
		const std::vector<std::pair<float, const char*>> events = { { 3.0f / 128.0f, "A" }, { 37.0f / 128.0f, "B" }, { 77.0f / 128.0f, "C" },
			{ 121.0f / 128.0f, "D" } };
		const Ref<const AnimationClipSetupSource> source = MakeImmediateSource(events);
		uint32_t random = 12345u;
		int64_t position = 0; // In 64ths of the clip, unwrapped
		std::vector<int64_t> counts(events.size(), 0);
		SampledEventBuffer buffer;
		for (int update = 0; update < 100000; update++)
		{
			random = random * 1664525u + 1013904223u;
			// Mostly small steps, sometimes several loops, a quarter of them backwards.
			int64_t step = static_cast<int64_t>((random >> 8) % 24u);
			if ((random >> 4) % 97u == 0)
				step += 64 * static_cast<int64_t>(1 + (random >> 12) % 3u);
			if ((random >> 20) % 4u == 0)
				step = -step;
			const int64_t wrapped = ((position % 64) + 64) % 64;
			buffer.Reset();
			const SampledEventRange range = source->SampleEvents(static_cast<float>(wrapped) / 64.0f, static_cast<float>(step) / 64.0f, buffer);

			// Expected: per event, how often the playhead crosses it; the order is the order of the first crossings.
			std::vector<std::pair<int64_t, size_t>> expected;
			for (size_t index = 0; index < events.size(); index++)
			{
				const int64_t at = static_cast<int64_t>(events[index].first * 128.0f); // In 128ths
				const int64_t from = position * 2;
				const int64_t to = (position + step) * 2;
				// Distance (in 128ths) from the start to the first crossing in the playing direction.
				int64_t distance = step >= 0 ? (((at - from) % 128) + 128) % 128 : (((from - at) % 128) + 128) % 128;
				const int64_t length = step >= 0 ? to - from : from - to;
				if (distance < length)
					expected.emplace_back(distance, index);
			}
			std::sort(expected.begin(), expected.end());
			const std::span<SampledEvent> sampled = buffer.GetEvents(range);
			REQUIRE(sampled.size() == expected.size());
			for (size_t index = 0; index < expected.size(); index++)
			{
				CHECK(sampled[index].Name == events[expected[index].second].second);
				counts[expected[index].second]++;
			}
			position += step;
		}
		for (const int64_t count : counts)
			CHECK(count > 1000);
	}

}

TEST_SUITE("Animation.ClipSetup.Sweep")
{
	TEST_CASE("Truncated or flipped clip setup documents are refused, or load as valid setups")
	{
		const std::string text = JsonUtils::Dump(ToDocument(MakeWalkSetup()), 1, '\t');
		const auto check = [](std::string_view bytes)
		{
			std::string error;
			const Ref<AnimationClipSetup> setup = AnimationClipSetup::Deserialize(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()), &error);
			if (!setup)
			{
				CHECK_FALSE(error.empty());
				return;
			}
			// What loads is valid, and reads back the same.
			CHECK(AnimationClipSetup::Validate(setup->GetData()));
			const Ref<AnimationClipSetup> again = AnimationClipSetup::FromJson(setup->Serialize());
			REQUIRE(again);
			CHECK(again->GetData() == setup->GetData());
			// And its source samples without trouble on any clip.
			const Ref<const AnimationClipSetupSource> source = AnimationClipSetupSource::Create(setup, CreateWaveClip(2.0f));
			REQUIRE(source);
			SampledEventBuffer buffer;
			source->SampleEvents(0.5f, 1.75f, buffer);
			source->SampleEvents(0.5f, -0.3f, buffer);
		};
		for (const size_t length : Tests::SelectSweepOffsets(text.size(), {}, 0, 256))
			check(std::string_view(text).substr(0, length));
		for (const size_t offset : Tests::SelectSweepOffsets(text.size(), {}, 0, 256))
		{
			for (const uint8_t flip : { uint8_t(0xFF), uint8_t(0x20), uint8_t(0x01) })
			{
				std::string damaged = text;
				damaged[offset] = static_cast<char>(static_cast<uint8_t>(damaged[offset]) ^ flip);
				check(damaged);
			}
		}
	}
}
