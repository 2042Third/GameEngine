#include <doctest/doctest.h>

#include "Animation/WalkerTestUtils.h"
#include "Strata/Animation/AnimationClipSetup.h"
#include "Strata/Animation/ClipAnalysis.h"
#include "Strata/Animation/Graph/SampledEvents.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;

namespace
{

	ClipFacts Analyze(const AnimationClip& clip, const Skeleton& skeleton)
	{
		std::string reason;
		const std::optional<ClipFacts> facts = ClipAnalysis(skeleton).Analyze(clip, &reason);
		REQUIRE_MESSAGE(facts, reason);
		return *facts;
	}

	std::string FindReason(const AnimationClip& clip, const Skeleton& skeleton)
	{
		std::string reason;
		CHECK_FALSE(ClipAnalysis(skeleton).Analyze(clip, &reason));
		return reason;
	}

	// "LeftFootDown RightFootPassing..." from the clip's start.
	std::string ListPhases(const ClipFacts& facts)
	{
		std::string list;
		for (const ClipFootMark& mark : facts.Feet)
			list += (list.empty() ? "" : " ") + std::string(FootPhaseToString(mark.Phase));
		return list;
	}

	// The names of the events in a stretch of a source.
	std::string ListEvents(const AnimationClipSource& source, float from, float to)
	{
		SampledEventBuffer buffer;
		source.SampleEvents(AnimationClipEventQuery::ForStretch(from, to, false), buffer);
		std::string list;
		for (const SampledEvent& event : buffer.GetEvents())
			list += (list.empty() ? "" : " ") + std::string(event.Name);
		return list;
	}

}

TEST_SUITE("Animation.ClipAnalysis")
{
	TEST_CASE("A walk's landings, passing moments and ground velocity are measured, whichever way it goes")
	{
		const Ref<Skeleton> skeleton = Tests::CreateWalkerSkeleton();
		const ClipAnalysis analysis(*skeleton);
		REQUIRE(analysis.HasFeet());
		CHECK(analysis.GetLeftFoot() == skeleton->FindJoint("Foot.L"));
		CHECK(analysis.GetRightFoot() == skeleton->FindJoint("Foot.R"));
		for (const glm::vec2 velocity : { glm::vec2(0.0f, 1.0f), glm::vec2(0.0f, -0.8f), glm::vec2(1.2f, 0.0f), glm::vec2(-0.7f, 0.7f) })
		{
			CAPTURE(velocity.x);
			CAPTURE(velocity.y);
			const ClipFacts facts = Analyze(*Tests::CreateGaitClip({ .Velocity = velocity }), *skeleton);
			CHECK(ListPhases(facts) == "LeftFootDown RightFootPassing RightFootDown LeftFootPassing");
			CHECK(std::abs(facts.Feet[0].Time - 0.1f) < 0.02f);
			CHECK(std::abs(facts.Feet[2].Time - 0.6f) < 0.02f);
			// Each foot is planted for 0.6 s and swings for 0.4 s: it passes the other in the middle of both.
			CHECK(std::abs(facts.Feet[1].Time - 0.4f) < 0.02f);
			CHECK(std::abs(facts.Feet[3].Time - 0.9f) < 0.02f);
			CHECK(glm::length(facts.GroundVelocity - velocity) < 0.01f);
		}
	}

	TEST_CASE("Long clips have every stride, clips that travel measure as those on the spot, and marks wrap around the loop")
	{
		const Ref<Skeleton> skeleton = Tests::CreateWalkerSkeleton();
		const ClipFacts strides = Analyze(*Tests::CreateGaitClip({ .Duration = 3.0f, .Strides = 3 }), *skeleton);
		REQUIRE(strides.Feet.size() == 12);
		for (size_t mark = 4; mark < strides.Feet.size(); mark++)
		{
			CHECK(strides.Feet[mark].Phase == strides.Feet[mark - 4].Phase);
			CHECK(std::abs(strides.Feet[mark].Time - strides.Feet[mark - 4].Time - 1.0f) < 0.02f);
		}

		const ClipFacts travels = Analyze(*Tests::CreateGaitClip({ .Travels = true }), *skeleton);
		CHECK(glm::length(travels.GroundVelocity - glm::vec2(0.0f, 1.0f)) < 0.01f);

		const ClipFacts wrapped = Analyze(*Tests::CreateGaitClip({ .Start = 0.7f }), *skeleton);
		CHECK(ListPhases(wrapped) == "RightFootPassing RightFootDown LeftFootPassing LeftFootDown");
		CHECK(std::abs(wrapped.Feet[1].Time - 0.2f) < 0.02f);
		CHECK(std::abs(wrapped.Feet[3].Time - 0.7f) < 0.02f);
	}

	TEST_CASE("A foot that skims the ground while it swings ahead does not land there")
	{
		const Ref<Skeleton> skeleton = Tests::CreateWalkerSkeleton();
		const ClipFacts facts = Analyze(*Tests::CreateGaitClip({ .Down = 0.3f, .Skims = true }), *skeleton);
		CHECK(ListPhases(facts) == "LeftFootDown RightFootPassing RightFootDown LeftFootPassing");
		CHECK(std::abs(facts.Feet[0].Time - 0.1f) < 0.02f);
		CHECK(std::abs(facts.Feet[2].Time - 0.6f) < 0.02f);
		CHECK(glm::length(facts.GroundVelocity - glm::vec2(0.0f, 1.0f)) < 0.01f);
	}

	TEST_CASE("A planted foot that comes off the ground for a moment lands once, wherever the clip starts")
	{
		const Ref<Skeleton> skeleton = Tests::CreateWalkerSkeleton();
		// The walk over the stances starts at the first moment a foot is up: with some of these starts that is the hop itself.
		for (int start = 0; start < 20; start++)
		{
			CAPTURE(start);
			const float landing = static_cast<float>(start) / 20.0f;
			const ClipFacts facts = Analyze(*Tests::CreateGaitClip({ .Start = landing, .Hops = 0.04f }), *skeleton);
			CHECK(facts.Feet.size() == 4);
			for (const ClipFootMark& mark : facts.Feet)
			{
				if (mark.Phase != FootPhase::LeftFootDown)
					continue;
				const float apart = std::abs(mark.Time - landing);
				CHECK(std::min(apart, 1.0f - apart) < 0.03f);
			}
		}
	}

	TEST_CASE("Clips whose feet do not step say why, and cancelling ends the measuring")
	{
		const Ref<Skeleton> skeleton = Tests::CreateWalkerSkeleton();
		CHECK(FindReason(*Tests::CreateGaitClip({ .Lift = 0.0f }), *skeleton) == "A foot never lifts");
		CHECK(FindReason(*Tests::CreateGaitClip({ .Velocity = glm::vec2(0.0f) }), *skeleton) == "The planted feet stay where they are: the clip covers no ground");
		CHECK(FindReason(*Tests::CreateGaitClip({ .Apart = 0.0f }), *skeleton) == "Both feet land together");
		CHECK(FindReason(*Tests::CreateGaitClip({ .RightTurns = 2 }), *skeleton) == "The feet do not take turns");
		CHECK(FindReason(*Tests::CreateGaitClip({ .Against = true }), *skeleton) == "The planted feet slide different ways");
		CHECK(FindReason(*Tests::CreateGaitClip({ .Duration = 0.96f, .Strides = 12, .Down = 0.02f, .Start = 0.0f, .KeysPerSecond = 1000.0f }), *skeleton)
			== "The feet touch the ground for a moment only");
		CHECK(FindReason(*Tests::CreateGaitClip({ .Duration = 20.0f, .Strides = static_cast<int>(AnimationClip::c_MaxFootMarks) / 4 + 1 }), *skeleton) == "The clip has too many steps");
		CHECK(FindReason(*Tests::CreateGaitClip({ .Velocity = glm::vec2(0.84e38f, 0.0f), .Duration = 4.0f, .Travels = true }), *skeleton) == "The feet move out of all bounds");
		const Ref<AnimationClip> still = AnimationClip::Create("Still", { Tests::MakeChannel("Foot.L", AnimationPath::Translation, AnimationInterpolation::Linear,
			{ 0.0f }, { 0.2f, 0.1f, 0.0f }) });
		CHECK(FindReason(*still, *skeleton) == "The clip is a single pose");
		CHECK(FindReason(*Tests::CreateWaveClip(), *Tests::CreateArmSkeleton()) == "The model has no left and right joint named foot or ankle: its import settings Left Foot and Right Foot name them");
		// Both feet end a little ahead of where they start.
		const Ref<AnimationClip> open = AnimationClip::Create("Open", {
			Tests::MakeChannel("Foot.L", AnimationPath::Translation, AnimationInterpolation::Linear, { 0.0f, 1.0f }, { 0.2f, 0.1f, 0.0f, 0.2f, 0.1f, 0.6f }),
			Tests::MakeChannel("Foot.R", AnimationPath::Translation, AnimationInterpolation::Linear, { 0.0f, 1.0f }, { -0.2f, 0.1f, 0.0f, -0.2f, 0.4f, 0.0f }) });
		CHECK(FindReason(*open, *skeleton) == "The clip does not loop: a foot ends elsewhere than it starts");

		std::string reason;
		CHECK_FALSE(ClipAnalysis(*skeleton).Analyze(*Tests::CreateGaitClip(), &reason, []() { return true; }));
		CHECK(reason == "Cancelled");
	}

	TEST_CASE("Feet are found by the names programs give them, and the shorter name is the foot")
	{
		const auto find = [](const std::vector<std::string>& names)
		{
			std::vector<JointPose> rest(names.size());
			rest.back().Translation = glm::vec3(0.0f, 1.0f, 0.0f);
			const Ref<Skeleton> skeleton = Skeleton::Create(names, std::vector<JointIndex>(names.size(), c_NoJoint), rest);
			REQUIRE(skeleton);
			const ClipAnalysis analysis(*skeleton);
			return analysis.HasFeet() ? names[analysis.GetLeftFoot()] + " " + names[analysis.GetRightFoot()] : std::string("none");
		};
		CHECK(find({ "mixamorig:RightFootEnd", "mixamorig:LeftFootEnd", "mixamorig:RightFoot", "mixamorig:LeftFoot", "Head" }) == "mixamorig:LeftFoot mixamorig:RightFoot");
		CHECK(find({ "foot_r", "foot_l", "Head" }) == "foot_l foot_r");
		CHECK(find({ "ankle.R", "ankle.L", "Head" }) == "ankle.L ankle.R");
		CHECK(find({ "Foot", "Hand.L", "Hand.R", "Head" }) == "none");
	}

	TEST_CASE("Feet that somebody named are taken whatever the joints are called")
	{
		const Ref<Skeleton> walker = Tests::CreateWalkerSkeleton();
		const Ref<AnimationClip> clip = Tests::CreateGaitClip();
		const std::string expected = ListPhases(Analyze(*clip, *walker));
		// The names say one thing, the settings another: the feet named are the ones that count.
		REQUIRE(walker->SetFeet(walker->FindJoint("Foot.R"), walker->FindJoint("Foot.L")));
		const ClipAnalysis analysis(*walker);
		CHECK(walker->GetJointName(analysis.GetLeftFoot()) == "Foot.R");
		CHECK(walker->GetJointName(analysis.GetRightFoot()) == "Foot.L");
		CHECK(ListPhases(Analyze(*clip, *walker)) != expected);
	}

	TEST_CASE("A clip with facts keeps them stored, raises its steps and has their sync track; one without is stored as before")
	{
		const Ref<Skeleton> skeleton = Tests::CreateWalkerSkeleton();
		const Ref<AnimationClip> clip = Tests::CreateGaitClip();
		const std::vector<uint8_t> plain = clip->Serialize();
		CHECK(plain[4] == 1); // The version old games stored
		CHECK(clip->GetFacts() == nullptr);
		CHECK(clip->GetSyncTrack() == SyncTrack::GetDefault());
		CHECK(ListEvents(*clip, 0.0f, 1.0f).empty());

		const ClipFacts facts = Analyze(*clip, *skeleton);
		std::string error;
		REQUIRE_MESSAGE(clip->SetFacts(facts, &error), error);
		CHECK(clip->GetSyncTrack().GetEventCount() == 4);
		CHECK(clip->GetSyncTrack().GetEvent(0).ID == MakeAnimationID("LeftFootDown"));
		CHECK(ListEvents(*clip, 0.05f, 0.2f) == "LeftFootPassing LeftFootDown Footstep");
		CHECK(ListEvents(*clip, 0.55f, 0.7f) == "RightFootPassing RightFootDown Footstep");
		// At every moment the feet are in one phase, before the first mark in the one that began before the clip's end.
		for (int hundredth = 0; hundredth < 99; hundredth++)
		{
			const float at = (static_cast<float>(hundredth) + 0.5f) / 100.0f;
			CAPTURE(at);
			FootPhase phase = facts.Feet.back().Phase;
			for (const ClipFootMark& mark : facts.Feet)
			{
				if (mark.Time <= at * clip->GetDuration())
					phase = mark.Phase;
			}
			CHECK(ListEvents(*clip, at, at).starts_with(FootPhaseToString(phase)));
			CHECK(ListEvents(*clip, at, at).find(' ') == std::string::npos);
		}

		const std::vector<uint8_t> cooked = clip->Serialize();
		CHECK(cooked[4] == 2);
		const Ref<AnimationClip> loaded = AnimationClip::Deserialize(cooked, &error);
		REQUIRE_MESSAGE(loaded, error);
		REQUIRE(loaded->GetFacts());
		CHECK(*loaded->GetFacts() == facts);
		CHECK(loaded->GetSyncTrack() == clip->GetSyncTrack());
		CHECK(loaded->Serialize() == cooked);
		CHECK_FALSE(AnimationClip::Deserialize(plain)->GetFacts());

		CHECK_FALSE(clip->SetFacts({}, &error));
		CHECK_FALSE(clip->SetFacts({ { { 0.5f, FootPhase::LeftFootDown }, { 0.5f, FootPhase::RightFootDown } }, glm::vec2(1.0f) }));
		CHECK_FALSE(clip->SetFacts({ { { 1.0f, FootPhase::LeftFootDown } }, glm::vec2(1.0f) }));
		CHECK_FALSE(clip->SetFacts({ { { 0.5f, FootPhase::None } }, glm::vec2(1.0f) }));
		ClipFacts crowded;
		for (size_t mark = 0; mark <= AnimationClip::c_MaxFootMarks; mark++)
			crowded.Feet.push_back({ static_cast<float>(mark) / static_cast<float>(AnimationClip::c_MaxFootMarks + 2), FootPhase::LeftFootDown });
		CHECK_FALSE(clip->SetFacts(crowded, &error));
		CHECK(error.find("foot marks") != std::string::npos);
		CHECK_FALSE(clip->SetFacts({ { { 0.5f, FootPhase::LeftFootDown } }, glm::vec2(NAN, 0.0f) }));
		CHECK(*clip->GetFacts() == facts); // A refusal changes nothing
	}

	TEST_CASE("A clip setup's own tracks take the place of the clip's facts")
	{
		const Ref<Skeleton> skeleton = Tests::CreateWalkerSkeleton();
		const Ref<AnimationClip> clip = Tests::CreateGaitClip();
		REQUIRE(clip->SetFacts(Analyze(*clip, *skeleton)));
		AnimationClipSetupData data;
		data.Clip = UUID(7);
		const auto bind = [&]() { return AnimationClipSetup::Bind(*AnimationClipSetup::Create(data), clip); };
		CHECK(ListEvents(*bind(), 0.05f, 0.2f) == "LeftFootPassing LeftFootDown Footstep");
		CHECK(bind()->GetSyncTrack() == clip->GetSyncTrack());

		// Events of its own: none of the clip's, whose landings still keep it in step.
		AnimationEventTrack track;
		track.Name = "Sounds";
		track.Events.push_back(AnimationClipEvent { .StartTime = 0.1f, .ID = "Creak" });
		data.Tracks.push_back(track);
		CHECK(ListEvents(*bind(), 0.05f, 0.2f) == "Creak");
		CHECK(bind()->GetSyncTrack() == clip->GetSyncTrack());

		data.Tracks[0].IsSyncTrack = true;
		CHECK(bind()->GetSyncTrack().GetEventCount() == 1);
	}

	TEST_CASE("Measuring asks once per clip and skeleton, and answers with the stored facts where there are some")
	{
		const Ref<Skeleton> skeleton = Tests::CreateWalkerSkeleton();
		const Ref<AnimationClip> clip = Tests::CreateGaitClip();
		const Ref<const ClipFacts> facts = ClipAnalysis::Measure(*clip, *skeleton);
		REQUIRE(facts);
		CHECK(ClipAnalysis::Measure(*clip, *skeleton) == facts);
		CHECK(clip->GetFacts() == nullptr); // Only measured: it raises no events
		// Why there are none is remembered too.
		const Ref<Skeleton> arm = Tests::CreateArmSkeleton();
		for (int time = 0; time < 2; time++)
		{
			std::string reason;
			CHECK_FALSE(ClipAnalysis::Measure(*clip, *arm, &reason));
			CHECK(reason == "The model has no left and right joint named foot or ankle: its import settings Left Foot and Right Foot name them");
		}
		CHECK(ClipAnalysis::Measure(*clip, *skeleton) == facts);
		// Skeletons that come and go (a model imported again) do not pile up: the first asked for goes first.
		std::vector<Ref<Skeleton>> others;
		for (int other = 0; other < 4; other++)
			CHECK(ClipAnalysis::Measure(*clip, *others.emplace_back(Tests::CreateWalkerSkeleton())));
		const Ref<const ClipFacts> again = ClipAnalysis::Measure(*clip, *skeleton);
		REQUIRE(again);
		CHECK(again != facts);
		CHECK(*again == *facts);

		ClipFacts stored = *facts;
		stored.GroundVelocity = glm::vec2(0.0f, 5.0f);
		REQUIRE(clip->SetFacts(stored));
		CHECK(ClipAnalysis::Measure(*clip, *Tests::CreateWalkerSkeleton())->GroundVelocity.y == 5.0f);
	}
}
