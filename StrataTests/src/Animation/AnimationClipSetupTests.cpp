#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"

#include "TestHelpers.h"

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationClipSetup.h"
#include "Strata/Animation/AnimationClipSource.h"
#include "Strata/Animation/Graph/AnimationGraphNodes.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/SampledEvents.h"
#include "Strata/Asset/AssetDependencies.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Reflection/PropertyJson.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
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

	// A setup of the given tracks for a clip of `clipDuration` seconds, bound to such a clip.
	Ref<const AnimationClipSetup> MakeSource(std::vector<AnimationEventTrack> tracks, float clipDuration = 1.0f)
	{
		AnimationClipSetupData data;
		data.Clip = c_SourceClip;
		data.Tracks = std::move(tracks);
		std::string error;
		const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(std::move(data), &error);
		REQUIRE_MESSAGE(setup, error);
		const Ref<const AnimationClipSetup> source = AnimationClipSetup::Bind(*setup, CreateWaveClip(clipDuration));
		REQUIRE(source);
		return source;
	}

	// A bound setup of one ID track (immediate events at the given fractions) of a clip of 1 second.
	Ref<const AnimationClipSetup> MakeImmediateSource(std::vector<std::pair<float, const char*>> events)
	{
		std::vector<AnimationClipEvent> list;
		for (const auto& [time, id] : events)
			list.push_back(MakeEvent(time, 0.0f, id));
		return MakeSource({ MakeTrack("Events", AnimationEventType::ID, AnimationEventTrackKind::Immediate, std::move(list)) });
	}

	// Whether two sampled events are one duration event of the source sampled on both sides of a loop boundary: the Clip
	// node's test, by the event's index in the source.
	bool IsSameSourceEvent(const SampledEvent& a, const SampledEvent& b)
	{
		return !a.IsGraphEvent && !b.IsGraphEvent && a.Duration > 0.0f && b.Duration > 0.0f && a.SourceEvent != SampledEvent::c_NoSourceEvent
			&& a.SourceEvent == b.SourceEvent && a.SourceNode == b.SourceNode;
	}

	// An update that moves the playhead from `from` by `delta` (fractions of the clip; less than a loop either way), asked
	// of the source as the Clip node asks (Esoterica's AnimationClipNode): one stretch, or across the loop boundary the
	// stretch to the end and the one from the start in the playing direction, keeping a duration event sampled in both
	// once (its later sample). A clip that does not loop stops at its ends.
	std::vector<SampledEvent> SampleUpdate(const AnimationClipSource& source, float from, float delta, bool loop = true)
	{
		SampledEventBuffer buffer;
		const bool backwards = delta < 0.0f;
		auto stretch = [&](float start, float end)
		{
			source.SampleEvents(AnimationClipEventQuery::ForStretch(start, end, backwards), buffer);
		};
		float to = from + delta;
		if (!loop)
			to = std::clamp(to, 0.0f, 1.0f);
		if (to >= 0.0f && to <= 1.0f)
		{
			stretch(std::min(from, to), std::max(from, to));
		}
		else if (!backwards)
		{
			stretch(from, 1.0f);
			stretch(0.0f, to - 1.0f);
		}
		else
		{
			stretch(0.0f, from);
			stretch(to + 1.0f, 1.0f);
		}
		std::vector<SampledEvent> events(buffer.GetEvents().begin(), buffer.GetEvents().end());
		for (size_t later = events.size(); later-- > 0;)
		{
			for (size_t earlier = 0; earlier < later; earlier++)
			{
				if (IsSameSourceEvent(events[earlier], events[later]))
				{
					events.erase(events.begin() + static_cast<std::ptrdiff_t>(earlier));
					break;
				}
			}
		}
		return events;
	}

	using Names = std::vector<std::string>;

	// The names of an update's events, in order.
	Names Sample(const AnimationClipSource& source, float from, float delta, bool loop = true)
	{
		Names names;
		for (const SampledEvent& event : SampleUpdate(source, from, delta, loop))
			names.emplace_back(event.Name);
		return names;
	}

	// The events of one stretch, asked as the Clip node asks (AnimationClipEventQuery::ForStretch).
	std::vector<SampledEvent> SampleStretch(const AnimationClipSource& source, float from, float to, bool reverse = false)
	{
		SampledEventBuffer buffer;
		source.SampleEvents(AnimationClipEventQuery::ForStretch(from, to, reverse), buffer);
		return std::vector<SampledEvent>(buffer.GetEvents().begin(), buffer.GetEvents().end());
	}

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
	TEST_CASE("The tracks of a clip's feet hold a phase from each mark to the next, and a footstep where a foot lands")
	{
		const ClipFacts facts { { { 0.1f, FootPhase::LeftFootDown }, { 0.4f, FootPhase::RightFootPassing }, { 0.7f, FootPhase::RightFootDown }, { 1.0f, FootPhase::LeftFootPassing } },
			glm::vec2(0.0f, 1.0f) };
		AnimationClipSetupData data;
		data.Clip = c_SourceClip;
		for (AnimationEventTrack& track : AnimationClip::MakeFeetTracks(facts, 1.2f))
			data.Tracks.push_back(std::move(track));
		std::string error;
		CHECK_MESSAGE(AnimationClipSetup::Validate(data, &error), error);
		REQUIRE(data.Tracks.size() == 2);
		const AnimationEventTrack& feet = data.Tracks[0];
		CHECK(data.FindSyncTrack() == &feet);
		CHECK(feet.Type == AnimationEventType::Foot);
		CHECK(feet.Kind == AnimationEventTrackKind::Duration);
		REQUIRE(feet.Events.size() == 4);
		for (size_t index = 0; index < 4; index++)
		{
			CAPTURE(index);
			CHECK(feet.Events[index].Foot == facts.Feet[index].Phase);
			CHECK(feet.Events[index].StartTime == facts.Feet[index].Time);
			CHECK(feet.Events[index].StartTime + feet.Events[index].Duration == doctest::Approx(index < 3 ? facts.Feet[index + 1].Time : 1.2f)); // The last to the clip's end
		}
		const AnimationEventTrack& footsteps = data.Tracks[1];
		CHECK_FALSE(footsteps.IsSyncTrack);
		REQUIRE(footsteps.Events.size() == 2);
		CHECK(footsteps.Events[0].StartTime == 0.1f);
		CHECK(footsteps.Events[1].StartTime == 0.7f);
		CHECK(footsteps.Events[0].ID == AnimationClip::c_FootstepEvent);
		CHECK(footsteps.Events[1].ID == AnimationClip::c_FootstepEvent);
	}

	TEST_CASE("Measured tracks are kept in documents of version 2, and follow the steps their clip carries when it is bound")
	{
		const ClipFacts before { { { 0.1f, FootPhase::LeftFootDown }, { 0.6f, FootPhase::RightFootDown } }, glm::vec2(0.0f, 1.0f) };
		const ClipFacts after { { { 0.3f, FootPhase::LeftFootDown }, { 0.5f, FootPhase::RightFootPassing }, { 0.8f, FootPhase::RightFootDown } }, glm::vec2(0.0f, 1.0f) };
		AnimationClipSetupData data;
		data.Clip = c_SourceClip;
		for (AnimationEventTrack& track : AnimationClip::MakeFeetTracks(before, 1.0f))
		{
			track.Measured = true;
			data.Tracks.push_back(std::move(track));
		}
		AnimationEventTrack sounds;
		sounds.Name = "Sounds";
		sounds.Events.push_back(AnimationClipEvent { .StartTime = 0.2f, .ID = "Creak" });
		data.Tracks.push_back(sounds);

		const nlohmann::json document = ToDocument(data);
		CHECK(document["Strata"]["Version"] == 2);
		std::string error;
		const Ref<AnimationClipSetup> loaded = AnimationClipSetup::FromJson(document, &error);
		REQUIRE_MESSAGE(loaded, error);
		CHECK(loaded->GetData() == data);
		CHECK(loaded->GetTracks()[0].Measured);
		CHECK_FALSE(loaded->GetTracks()[2].Measured);

		// A clip that carries no steps leaves the events as they were stored.
		const Ref<AnimationClip> clip = CreateWaveClip(1.0f);
		CHECK(AnimationClipSetup::Bind(*loaded, clip)->GetData() == data);
		// One that does gives them: the setup's own events beside them stay.
		REQUIRE(clip->SetFacts(after));
		const Ref<const AnimationClipSetup> bound = AnimationClipSetup::Bind(*loaded, clip);
		REQUIRE(bound);
		const std::array<AnimationEventTrack, 2> made = AnimationClip::MakeFeetTracks(after, clip->GetDuration());
		CHECK(bound->GetTracks()[0].Events == made[0].Events);
		CHECK(bound->GetTracks()[1].Events == made[1].Events);
		CHECK(bound->GetTracks()[2] == sounds);
		CHECK(bound->GetSyncTrack().GetEventCount() == 3);
		CHECK(Sample(*bound, 0.35f, 0.1f) == Names { "LeftFootDown" });
		CHECK(Sample(*bound, 0.25f, 0.1f) == Names { "RightFootDown", "LeftFootDown", "Footstep" });
		// Before the first mark it stands on the foot of the last one, as the clip does without a setup.
		CHECK(Sample(*bound, 0.05f, 0.1f) == Names { "RightFootDown" });
		// Once somebody changed them they are theirs.
		data.Tracks[0].Measured = false;
		data.Tracks[1].Measured = false;
		CHECK(AnimationClipSetup::Bind(*AnimationClipSetup::Create(data), clip)->GetData() == data);
		CHECK(ToDocument(data)["Strata"]["Version"] == 1);

		// Only what feet make is measured.
		data.Tracks[2].Measured = true;
		CHECK(AnimationClipSetup::Validate(data));
		data.Tracks[2].Kind = AnimationEventTrackKind::Duration;
		data.Tracks[2].Events[0].Duration = 0.1f;
		CHECK_FALSE(AnimationClipSetup::Validate(data, &error));
		CHECK_MESSAGE(error.find("are measured") != std::string::npos, error);
	}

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
		document["Strata"]["Version"] = 3;
		CHECK_FALSE(AnimationClipSetup::FromJson(document, &error));
		CHECK(error.find("Unsupported animation clip setup version 3") != std::string::npos);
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

	TEST_CASE("A setup bound to its loaded clip is the clip source a Clip node plays, in fractions of the clip")
	{
		AnimationClipSetupData data = MakeWalkSetup();
		data.Tracks[1].Events.push_back(MakeEvent(3.0f, 0.0f, "Late")); // Past the end of a 2 second clip
		data.Tracks[2].Events[0].Duration = 2.0f;                        // Reaches past the end: cut at it
		const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(data);
		REQUIRE(setup);
		setup->Handle = UUID(0x5EC0000000000010ull);
		// As loaded it is unbound: no clip to play, the default sync track and no events.
		CHECK_FALSE(setup->IsBound());
		CHECK(setup->GetAnimationClip() == nullptr);
		CHECK(setup->GetSyncTrack() == SyncTrack::GetDefault());
		CHECK(SampleStretch(*setup, 0.0f, 1.0f).empty());

		const Ref<AnimationClip> clip = CreateWaveClip(2.0f);
		const Ref<const AnimationClipSetup> source = AnimationClipSetup::Bind(*setup, clip);
		REQUIRE(source);
		CHECK(source->Handle == setup->Handle);
		CHECK(source->GetData() == setup->GetData());
		CHECK(source->IsBound());
		CHECK(source->GetDuration() == 2.0f);
		CHECK(source->GetDroppedEventCount() == 1);
		CHECK(source->GetBoundClip() == clip);
		// What a Clip node does with its resource: a clip setup asset that is an AnimationClipSource playing the clip.
		const Ref<Asset> resource = std::const_pointer_cast<AnimationClipSetup>(source);
		CHECK(resource->GetType() == AssetType::AnimationClipSetup);
		const AnimationClipSource* clipSource = dynamic_cast<const AnimationClipSource*>(resource.get());
		REQUIRE(clipSource);
		CHECK(clipSource->GetAnimationClip() == clip.get());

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
				CHECK(event.Name == FootPhaseToString(event.Foot));
				CHECK(event.Duration == 1.0f);
			}
			if (event.Name == "Step")
				CHECK_FALSE(event.IsDurationEvent());
		}
		// Every event views text of its own.
		for (size_t index = 1; index < events.size(); index++)
			CHECK(events[index - 1].Name.data() != events[index].Name.data());

		// The sync track: a marker at each foot phase's start, named by the phase.
		const SyncTrack& sync = clipSource->GetSyncTrack();
		REQUIRE(sync.GetEventCount() == 2);
		CHECK(sync.GetEvents()[0].ID == MakeAnimationID("LeftFootDown"));
		CHECK(sync.GetEvents()[0].StartTime == 0.0f);
		CHECK(sync.GetEvents()[0].Duration == doctest::Approx(0.5f));
		CHECK(sync.GetEvents()[1].ID == MakeAnimationID("RightFootDown"));

		// Another clip than the one named, or none, binds nothing.
		const Ref<AnimationClip> other = CreateWaveClip(2.0f);
		other->Handle = UUID(0x5EC0000000000002ull);
		CHECK_FALSE(AnimationClipSetup::Bind(*setup, other));
		CHECK_FALSE(AnimationClipSetup::Bind(*setup, nullptr));
		other->Handle = c_SourceClip;
		CHECK(AnimationClipSetup::Bind(*setup, other));
	}

	TEST_CASE("GetBound shares one bound setup per clip object and binds again when the clip is replaced")
	{
		const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(MakeWalkSetup());
		REQUIRE(setup);
		const Ref<AnimationClip> clip = CreateWaveClip(2.0f);
		const Ref<const AnimationClipSetup> first = setup->GetBound(clip);
		REQUIRE(first);
		CHECK(setup->GetBound(clip) == first);
		CHECK(setup->GetBound(nullptr) == nullptr);

		// A re-imported clip is another object: the setup is bound to it, and instances holding the first keep it whole.
		const Ref<AnimationClip> reimported = CreateWaveClip(1.0f);
		const Ref<const AnimationClipSetup> second = setup->GetBound(reimported);
		REQUIRE(second);
		CHECK(second != first);
		CHECK(second->GetBoundClip() == reimported);
		CHECK(second->GetDuration() == 1.0f);
		CHECK(setup->GetBound(reimported) == second);
		CHECK(first->GetBoundClip() == clip);
		CHECK(first->GetDuration() == 2.0f);
	}

	TEST_CASE("The sync track comes from the marked track's starts: offsets, one marker, none")
	{
		// Markers not starting at 0: the last event wraps around to the first.
		const Ref<const AnimationClipSetup> offset = MakeSource({ MakeTrack("Sync", AnimationEventType::ID, AnimationEventTrackKind::Immediate,
			{ MakeEvent(0.25f, 0.0f, "A"), MakeEvent(0.75f, 0.0f, "B") }, true) });
		REQUIRE(offset->GetSyncTrack().GetEventCount() == 2);
		CHECK(offset->GetSyncTrack().GetEvents()[0].StartTime == 0.25f);
		CHECK(offset->GetSyncTrack().GetEvents()[0].Duration == doctest::Approx(0.5f));
		CHECK(offset->GetSyncTrack().GetEvents()[1].ID == MakeAnimationID("B"));
		CHECK(offset->GetSyncTrack().GetEvents()[1].Duration == doctest::Approx(0.5f));

		// One marker: one event over the whole loop, starting at it.
		const Ref<const AnimationClipSetup> single = MakeSource({ MakeTrack("Sync", AnimationEventType::ID, AnimationEventTrackKind::Immediate,
			{ MakeEvent(0.4f, 0.0f, "Only") }, true) });
		REQUIRE(single->GetSyncTrack().GetEventCount() == 1);
		CHECK(single->GetSyncTrack().GetEvents()[0].ID == MakeAnimationID("Only"));
		CHECK(single->GetSyncTrack().GetEvents()[0].StartTime == doctest::Approx(0.4f));
		CHECK(single->GetSyncTrack().GetEvents()[0].Duration == doctest::Approx(1.0f));

		// No sync track (or an empty one): the default track of one event.
		const Ref<const AnimationClipSetup> none = MakeImmediateSource({ { 0.5f, "A" } });
		CHECK(none->GetSyncTrack() == SyncTrack::GetDefault());
		const Ref<const AnimationClipSetup> empty = MakeSource({ MakeTrack("Sync", AnimationEventType::Foot, AnimationEventTrackKind::Duration, {}, true) });
		CHECK(empty->GetSyncTrack() == SyncTrack::GetDefault());

		// Transition markers name sync events by their optional id.
		AnimationClipEvent marker = MakeEvent(0.0f, 0.5f, "Window");
		const Ref<const AnimationClipSetup> transitions = MakeSource({ MakeTrack("Sync", AnimationEventType::Transition,
			AnimationEventTrackKind::Duration, { marker, MakeEvent(0.5f, 0.5f) }, true) });
		REQUIRE(transitions->GetSyncTrack().GetEventCount() == 2);
		CHECK(transitions->GetSyncTrack().GetEvents()[0].ID == MakeAnimationID("Window"));
		CHECK(transitions->GetSyncTrack().GetEvents()[1].ID == c_NoAnimationID);
	}

	TEST_CASE("Immediate events are sampled once as the playhead passes them, forward, across the loop and backwards")
	{
		const Ref<const AnimationClipSetup> source = MakeImmediateSource({ { 0.0f, "Start" }, { 0.25f, "A" }, { 0.5f, "B" }, { 0.75f, "C" } });
		// From where the playhead was (included) to where it is (excluded).
		CHECK(Sample(*source, 0.0f, 0.25f) == Names { "Start" });
		CHECK(Sample(*source, 0.25f, 0.25f) == Names { "A" });
		CHECK(Sample(*source, 0.3f, 0.1f).empty());
		CHECK(Sample(*source, 0.0f, 0.0f).empty());
		// Across the loop: the stretch to the end, then the one from the start.
		CHECK(Sample(*source, 0.6f, 0.5f) == Names { "C", "Start" });
		CHECK(Sample(*source, 0.8f, 0.5f) == Names { "Start", "A" });

		// Backwards: mirrored, the playhead meets ends first and the clip's start is the trailing edge.
		CHECK(Sample(*source, 0.6f, -0.2f) == Names { "B" });
		CHECK(Sample(*source, 0.5f, -0.25f) == Names { "B" });
		CHECK(Sample(*source, 0.25f, -0.5f) == Names { "A", "Start" });

		// Not looping: the playhead stops at the ends, where the end's events fire once.
		CHECK(Sample(*source, 0.6f, 5.0f, false) == Names { "C" });
		CHECK(Sample(*source, 0.1f, -5.0f, false) == Names { "Start" });
		const Ref<const AnimationClipSetup> end = MakeImmediateSource({ { 1.0f, "End" } });
		CHECK(Sample(*end, 0.5f, 0.5f, false) == Names { "End" });
		CHECK(Sample(*end, 0.9f, 0.5f) == Names { "End" });
		// Invalid stretches sample nothing.
		CHECK(Sample(*source, std::nanf(""), 0.1f).empty());
		CHECK(SampleStretch(*source, 0.6f, 0.4f).empty());
		CHECK(SampleStretch(*source, 0.0f, INFINITY).empty());
	}

	TEST_CASE("A clip held at its end does not repeat its last frame's events (Esoterica's trailing edge)")
	{
		// Esoterica includes the trailing edge whenever a stretch ends at 1, so a clip that stopped at its end sampled its
		// last frame's events again in every update that followed (the Clip node asks for [1, 1] then). Only the stretch
		// that reaches the end does here.
		const Ref<const AnimationClipSetup> source = MakeImmediateSource({ { 1.0f, "End" } });
		CHECK(Sample(*source, 0.75f, 0.25f, false) == Names { "End" });
		CHECK(Sample(*source, 1.0f, 0.25f, false).empty());
		CHECK(Sample(*source, 1.0f, 0.0f, false).empty());
		CHECK(SampleStretch(*source, 1.0f, 1.0f).empty());
		// A looping clip at its end samples it once too: the next update starts past it.
		CHECK(Sample(*source, 1.0f, 0.25f, true).empty());
		// Playing in reverse the start is the end: held there, its events do not repeat either.
		const Ref<const AnimationClipSetup> start = MakeImmediateSource({ { 0.0f, "Start" } });
		CHECK(SampleStretch(*start, 0.0f, 0.25f, true).size() == 1);
		CHECK(SampleStretch(*start, 0.0f, 0.0f, true).empty());
	}

	TEST_CASE("Duration events enter, continue and exit, once per stretch, in either direction")
	{
		// A span over [0.25, 0.75] of the clip, sampled in steps of an eighth (exact in floats).
		const Ref<const AnimationClipSetup> source = MakeSource({ MakeTrack("Spans", AnimationEventType::ID, AnimationEventTrackKind::Duration,
			{ MakeEvent(0.25f, 0.5f, "Span") }) });
		std::vector<float> forward;
		for (int step = 0; step < 8; step++)
		{
			SampledEventBuffer buffer;
			AnimationClipEventQuery query = AnimationClipEventQuery::ForStretch(step * 0.125f, (step + 1) * 0.125f, false);
			query.Node = 7;
			query.IsFromActiveBranch = false;
			source->SampleEvents(query, buffer);
			for (const SampledEvent& event : buffer.GetEvents())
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

		// In reverse the playhead meets the end first; the percentage counts in the playing direction.
		std::vector<float> backward;
		for (int step = 0; step < 8; step++)
		{
			for (const SampledEvent& event : SampleStretch(*source, 1.0f - (step + 1) * 0.125f, 1.0f - step * 0.125f, true))
				backward.push_back(event.PercentageThrough);
		}
		CHECK(backward == std::vector<float> { 0.25f, 0.5f, 0.75f, 1.0f });

		// A playhead standing inside it keeps sampling it; one standing at its start or end does not.
		CHECK(Sample(*source, 0.5f, 0.0f) == Names { "Span" });
		CHECK(Sample(*source, 0.25f, 0.0f).empty());
		CHECK(Sample(*source, 0.75f, 0.0f).empty());
		// Left in the stretch that passes its end: exit once, never again from its end (Esoterica's inclusive overlap
		// sampled it again in a stretch starting exactly at its end), in either direction.
		CHECK(SampleStretch(*source, 0.75f, 0.875f).empty());
		CHECK(SampleStretch(*source, 0.125f, 0.25f, true).empty());

		// A span over the whole clip comes once in an update across the loop, as far through as the playhead is now.
		const Ref<const AnimationClipSetup> whole = MakeSource({ MakeTrack("Spans", AnimationEventType::ID, AnimationEventTrackKind::Duration,
			{ MakeEvent(0.0f, 1.0f, "Whole") }) });
		std::vector<SampledEvent> events = SampleUpdate(*whole, 0.875f, 0.25f);
		REQUIRE(events.size() == 1);
		CHECK(events[0].PercentageThrough == 0.125f);
		events = SampleUpdate(*whole, 0.125f, -0.25f);
		REQUIRE(events.size() == 1);
		CHECK(events[0].PercentageThrough == 0.125f);
	}

	TEST_CASE("Two events of one foot phase sampled across the loop boundary both come")
	{
		// The Clip node keeps an event sampled on both sides of the boundary once, telling events apart by their index in
		// the source (SourceEvent): events of the same phase and name stay apart.
		AnimationClipEvent first = MakeEvent(0.0f, 0.25f);
		first.Foot = FootPhase::LeftFootDown;
		AnimationClipEvent passing = MakeEvent(0.25f, 0.25f);
		passing.Foot = FootPhase::RightFootPassing;
		AnimationClipEvent second = MakeEvent(0.5f, 0.5f);
		second.Foot = FootPhase::LeftFootDown;
		const Ref<const AnimationClipSetup> source = MakeSource({ MakeTrack("Feet", AnimationEventType::Foot, AnimationEventTrackKind::Duration,
			{ first, passing, second }) });
		const std::vector<SampledEvent> events = SampleUpdate(*source, 0.875f, 0.25f);
		REQUIRE(events.size() == 2);
		CHECK(events[0].Foot == FootPhase::LeftFootDown);
		CHECK(events[0].PercentageThrough == 1.0f); // The second one, left at the end
		CHECK(events[1].Foot == FootPhase::LeftFootDown);
		CHECK(events[1].PercentageThrough == 0.5f); // The first one, entered from the start
	}

	TEST_CASE("Sampled events carry their type, foot phase, transition rule and length; a full buffer drops and counts")
	{
		const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(MakeWalkSetup());
		REQUIRE(setup);
		const Ref<const AnimationClipSetup> source = AnimationClipSetup::Bind(*setup, CreateWaveClip(2.0f));
		REQUIRE(source);
		bool foot = false;
		bool block = false;
		bool exitWindow = false;
		bool step = false;
		for (const SampledEvent& event : SampleStretch(*source, 0.0f, 0.3f))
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
		AnimationClipEventQuery query;
		query.To = 1.0f;
		source->SampleEvents(query, small);
		CHECK(small.GetCount() == 2);
		CHECK(small.GetDroppedCount() > 0);
	}

	TEST_CASE("The Clip node's property names clips and clip setups: the schema names both, the definition records the filter")
	{
		// Every registry with the Clip node accepts setups where a clip is asked for (AcceptAssetType, by the filter).
		AnimationNodeRegistry registry;
		RegisterAnimationGraphNodes(registry);
		registry.Freeze();
		CHECK(registry.AcceptsAssetType(AssetType::AnimationClip, AssetType::AnimationClipSetup));
		CHECK_FALSE(registry.AcceptsAssetType(AssetType::AnimationClip, AssetType::Skeleton));
		const AnimationNodeDescriptor* clip = registry.Find("Clip");
		REQUIRE(clip);
		const std::string description = clip->PropertiesSchema["properties"]["Clip"]["description"].get<std::string>();
		CHECK_MESSAGE(description.find("of an AnimationClip or AnimationClipSetup, or null") != std::string::npos, description);
		// Without a registry a schema names the filter alone.
		CHECK(GetAnimationPropertySchema(clip->Properties[0])["description"].get<std::string>().find("of an AnimationClip, or null") != std::string::npos);

		const nlohmann::json content = GraphContentJson(nlohmann::json::array({ NodeJson("Clip", "Clip", { { "Clip", "00000000000000AB" } }) }),
			nlohmann::json::array({ LinkJson("Clip", "$Result", "Pose") }));
		const Ref<const AnimationGraphDefinition> definition = GraphTestHarness::Compile(content, registry);
		REQUIRE(definition);
		REQUIRE(definition->GetResources().size() == 1);
		CHECK(definition->GetResources()[0].Handle == UUID(0xAB));
		CHECK(definition->GetResources()[0].Type == AssetType::AnimationClip);
	}

	TEST_CASE("Sampled events carry their index in the setup, and the trailing edge only when the query asks for it")
	{
		const Ref<const AnimationClipSetup> source = MakeImmediateSource({ { 0.25f, "A" }, { 0.5f, "B" }, { 1.0f, "End" } });
		const std::vector<SampledEvent> all = SampleStretch(*source, 0.0f, 1.0f);
		REQUIRE(all.size() == 3);
		for (uint32_t index = 0; index < all.size(); index++)
		{
			CHECK(all[index].SourceEvent == index);
			CHECK(source->GetEvents()[index].Name == all[index].Name);
		}
		// The same stretch without the trailing edge, and a stretch ending inside the clip that asks for it.
		SampledEventBuffer buffer;
		AnimationClipEventQuery query;
		query.To = 1.0f;
		source->SampleEvents(query, buffer);
		CHECK(buffer.GetCount() == 2);
		buffer.Reset();
		query.To = 0.5f;
		query.IncludeTrailingEdge = true;
		source->SampleEvents(query, buffer);
		REQUIRE(buffer.GetCount() == 2);
		CHECK(buffer.GetEvents()[1].Name == "B");
		// Backwards the playing end is the clip's start: ForStretch asks for the trailing edge there.
		CHECK(AnimationClipEventQuery::ForStretch(0.0f, 0.5f, true).IncludeTrailingEdge);
		CHECK_FALSE(AnimationClipEventQuery::ForStretch(0.5f, 1.0f, true).IncludeTrailingEdge);
		CHECK(AnimationClipEventQuery::ForStretch(0.5f, 1.0f, false).IncludeTrailingEdge);
		CHECK_FALSE(AnimationClipEventQuery::ForStretch(1.0f, 1.0f, false).IncludeTrailingEdge);
		CHECK_FALSE(AnimationClipEventQuery::ForStretch(0.0f, 0.0f, true).IncludeTrailingEdge);
	}

	TEST_CASE("A clip's frame rate is estimated from its shortest key step, for editors counting in its frames")
	{
		auto clipWithTimes = [](std::vector<float> times)
		{
			std::vector<float> values(times.size() * 3, 0.0f);
			for (size_t index = 0; index < times.size(); index++)
				values[index * 3] = static_cast<float>(index);
			std::vector<AnimationChannelData> channels;
			channels.push_back(MakeChannel("Shoulder", AnimationPath::Translation, AnimationInterpolation::Linear, std::move(times), std::move(values)));
			std::string error;
			Ref<AnimationClip> clip = AnimationClip::Create("Steps", std::move(channels), &error);
			REQUIRE_MESSAGE(clip, error);
			return clip;
		};
		// Baked at 24 frames per second, with keys the reduction removed between.
		CHECK(clipWithTimes({ 0.0f, 1.0f / 24.0f, 2.0f / 24.0f, 10.0f / 24.0f, 11.0f / 24.0f })->EstimateFrameRate() == 24.0f);
		CHECK(clipWithTimes({ 0.0f, 1.0f / 30.0f, 0.5f })->EstimateFrameRate() == 30.0f);
		CHECK(clipWithTimes({ 0.0f, 3.0f / 60.0f, 4.0f / 60.0f })->EstimateFrameRate() == 60.0f);
		// Keys that are no sampling: hand-placed ones half a second apart, a single key, a step finer than 240 per second.
		CHECK(CreateWaveClip(1.0f)->EstimateFrameRate() == 0.0f);
		CHECK(clipWithTimes({ 0.0f })->EstimateFrameRate() == 0.0f);
		CHECK(clipWithTimes({ 0.0f, 0.001f, 1.0f })->EstimateFrameRate() == 0.0f);
	}

	TEST_CASE("Over 100,000 updates of up to a loop, asked as the Clip node asks, every passed event comes exactly once and in order")
	{
		// Events at odd 128ths, steps of whole 64ths (exact in floats, so no event sits on an update's edge): every
		// crossing of an event's position by the playhead samples it once.
		const std::vector<std::pair<float, const char*>> events = { { 3.0f / 128.0f, "A" }, { 37.0f / 128.0f, "B" }, { 77.0f / 128.0f, "C" },
			{ 121.0f / 128.0f, "D" } };
		const Ref<const AnimationClipSetup> source = MakeImmediateSource(events);
		uint32_t random = 12345u;
		int64_t position = 0; // In 64ths of the clip, unwrapped
		std::vector<int64_t> counts(events.size(), 0);
		for (int update = 0; update < 100000; update++)
		{
			random = random * 1664525u + 1013904223u;
			// Mostly small steps, sometimes almost a whole loop, a quarter of them backwards.
			int64_t step = static_cast<int64_t>((random >> 8) % 24u);
			if ((random >> 4) % 97u == 0)
				step += 40;
			if ((random >> 20) % 4u == 0)
				step = -step;
			const int64_t wrapped = ((position % 64) + 64) % 64;
			const std::vector<SampledEvent> sampled = SampleUpdate(*source, static_cast<float>(wrapped) / 64.0f, static_cast<float>(step) / 64.0f);

			// Expected: the events the playhead crosses, in the order it crosses them.
			std::vector<std::pair<int64_t, size_t>> expected;
			for (size_t index = 0; index < events.size(); index++)
			{
				const int64_t at = static_cast<int64_t>(events[index].first * 128.0f); // In 128ths
				const int64_t from = position * 2;
				const int64_t to = (position + step) * 2;
				// Distance (in 128ths) from the start to the crossing in the playing direction.
				int64_t distance = step >= 0 ? (((at - from) % 128) + 128) % 128 : (((from - at) % 128) + 128) % 128;
				const int64_t length = step >= 0 ? to - from : from - to;
				if (distance < length)
					expected.emplace_back(distance, index);
			}
			std::sort(expected.begin(), expected.end());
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
		AnimationClipSetupData measured = MakeWalkSetup();
		measured.Tracks[0].Measured = true;
		measured.Tracks[1].Measured = true;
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
			const Ref<const AnimationClipSetup> source = AnimationClipSetup::Bind(*setup, CreateWaveClip(2.0f));
			REQUIRE(source);
			SampleUpdate(*source, 0.5f, 0.75f);
			SampleUpdate(*source, 0.5f, -0.3f);
			SampleStretch(*source, 0.0f, 1.0f, true);
		};
		// Both versions of the document.
		for (const AnimationClipSetupData& data : { MakeWalkSetup(), measured })
		{
			const std::string text = JsonUtils::Dump(ToDocument(data), 1, '\t');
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
}
