#include <doctest/doctest.h>

#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#if ST_WITH_ANIMATION
	#include "Strata/Animation/AnimationClip.h"
	#include "Strata/Animation/AnimationClipSetup.h"
	#include "Strata/Animation/AnimationClipSource.h"
	#include "Strata/Animation/Graph/SampledEvents.h"
#endif

#include <array>
#include <set>
#include <string>
#include <utility>

using namespace Strata;
using namespace Strata::Tests;

#if ST_WITH_ANIMATION
TEST_SUITE("FeatureTest")
{
	TEST_CASE("The feature project's clip setups use every event type, kind and option, and sample each event once per loop")
	{
		LogCapture log;
		FeatureProject project;
		const Ref<EditorAssetManager>& manager = project.GetAssetManager();

		std::set<std::pair<AnimationEventType, AnimationEventTrackKind>> trackKinds;
		std::set<FootPhase> phases;
		std::set<TransitionRule> rules;
		bool syncTrack = false;
		bool notLooping = false;
		bool noRootMotion = false;
		bool measured = false;
		uint32_t setups = 0;
		for (const AssetMetadata& metadata : manager->GetAllMetadata(AssetType::AnimationClipSetup))
		{
			INFO("Clip setup ", metadata.Path);
			const Ref<AnimationClipSetup> setup = std::dynamic_pointer_cast<AnimationClipSetup>(manager->LoadAssetSync(metadata.Handle));
			REQUIRE(setup);
			setups++;
			notLooping |= !setup->IsLooping();
			noRootMotion |= !setup->SamplesRootMotion();
			for (const AnimationEventTrack& track : setup->GetTracks())
			{
				trackKinds.insert({ track.Type, track.Kind });
				syncTrack |= track.IsSyncTrack;
				for (const AnimationClipEvent& event : track.Events)
				{
					if (track.Type == AnimationEventType::Foot)
						phases.insert(event.Foot);
					if (track.Type == AnimationEventType::Transition)
						rules.insert(event.Rule);
				}
			}

			// On its clip, as a graph plays it: every event within the clip, the marked track as the sync track, and a loop in
			// small steps samples each event once (duration events in several updates, but entered once).
			const Ref<AnimationClip> clip = std::dynamic_pointer_cast<AnimationClip>(manager->LoadAssetSync(setup->GetClip()));
			REQUIRE(clip);
			// What a Clip node gets for the setup: the setup bound to its clip, a clip source playing that clip.
			const Ref<const AnimationClipSetup> source = setup->GetBound(clip);
			REQUIRE(source);
			const Ref<Asset> resource = std::const_pointer_cast<AnimationClipSetup>(source);
			const AnimationClipSource* clipSource = dynamic_cast<const AnimationClipSource*>(resource.get());
			REQUIRE(clipSource);
			CHECK(clipSource->GetAnimationClip() == clip.get());
			CHECK(source->GetDroppedEventCount() == 0);
			if (const AnimationEventTrack* sync = setup->GetData().FindSyncTrack())
				CHECK(clipSource->GetSyncTrack().GetEventCount() == static_cast<int32_t>(sync->Events.size()));
			// Measured tracks play the steps the clip has now, whatever they were when the setup was made.
			for (size_t track = 0; track < setup->GetTracks().size(); track++)
			{
				if (!setup->GetTracks()[track].Measured)
					continue;
				REQUIRE(clip->GetFacts());
				const std::array<AnimationEventTrack, 2> made = AnimationClip::MakeFeetTracks(*clip->GetFacts(), clip->GetDuration());
				CHECK(source->GetTracks()[track].Events == made[setup->GetTracks()[track].Type == AnimationEventType::Foot ? 0 : 1].Events);
				measured |= setup->GetTracks()[track].Events != source->GetTracks()[track].Events;
			}
			uint32_t immediate = 0;
			uint32_t exits = 0;
			SampledEventBuffer buffer;
			for (int step = 0; step < 64; step++)
			{
				buffer.Reset();
				// As the Clip node asks: the last step reaches the clip's end, so an event there is sampled too.
				clipSource->SampleEvents(AnimationClipEventQuery::ForStretch(step / 64.0f, (step + 1) / 64.0f, false), buffer);
				for (const SampledEvent& event : buffer.GetEvents())
				{
					if (event.Duration == 0.0f)
						immediate++;
					else if (event.PercentageThrough == 1.0f)
						exits++;
				}
			}
			uint32_t expectedImmediate = 0;
			uint32_t expectedDuration = 0;
			for (const AnimationClipSourceEvent& event : source->GetEvents())
				(event.IsDurationEvent() ? expectedDuration : expectedImmediate)++;
			CHECK(immediate == expectedImmediate);
			CHECK(exits == expectedDuration);
		}

		CHECK(setups > 0);
		INFO("A setup whose measured tracks (Stride.stclip) were stored before its clip was made again");
		CHECK(measured);
		for (const AnimationEventType type : { AnimationEventType::ID, AnimationEventType::Foot, AnimationEventType::Transition })
		{
			INFO("Event type ", AnimationEventTypeToString(type), ": add a track of it to a .stclip of StrataTests/FeatureTest/Assets");
			CHECK(trackKinds.contains({ type, AnimationEventTrackKind::Duration }));
		}
		INFO("Immediate ID events, a sync track, a setup that does not loop or sample root motion, two foot phases and two transition rules");
		CHECK(trackKinds.contains({ AnimationEventType::ID, AnimationEventTrackKind::Immediate }));
		CHECK(syncTrack);
		CHECK((notLooping || noRootMotion));
		CHECK(phases.size() >= 2);
		CHECK(rules.size() >= 2);
		for (const LogEntry& entry : log.GetEntries())
		{
			if (entry.Level >= LogLevel::Warn)
				FAIL_CHECK("Unexpected ", std::string(LogLevelToString(entry.Level)), " from ", entry.Logger, ": ", entry.Message);
		}
	}
}
#endif
