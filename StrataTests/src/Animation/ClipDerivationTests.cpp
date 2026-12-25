#include <doctest/doctest.h>

#include "Animation/PersonTestUtils.h"
#include "Strata/Animation/ClipAnalysis.h"
#include "Strata/Animation/ClipDerivation.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;

namespace
{

	Ref<AnimationClip> CreateDraft(const Tests::Person& person, const AnimationClip& walk, const ClipDraftSettings& settings)
	{
		std::string error;
		std::optional<std::vector<AnimationChannelData>> channels = ClipDerivation(*person.Rig).Derive(walk, settings, {}, &error);
		REQUIRE_MESSAGE(channels, error);
		for (const AnimationChannelData& channel : *channels)
			CHECK(channel.Path != AnimationPath::Scale); // Nothing scales
		Ref<AnimationClip> draft = AnimationClip::Create("Draft", std::move(*channels), &error);
		REQUIRE_MESSAGE(draft, error);
		return draft;
	}

	// What is measured of a draft of a person's walk, over the whole clip.
	struct Measured
	{
		float LeastApart = std::numeric_limits<float>::max(); // The left foot minus the right one, to the left
		float Lowest = std::numeric_limits<float>::max(); // A sole above the lowest one of the walk: below 0 it goes deeper into the ground
		float Hover = 0.0f;   // How much further from the ground the lower sole of the two gets than at that moment of the walk
		float Bones = 0.0f;   // The largest change of a bone's length
		float Joint = 0.0f;   // Between the shin's end and the foot
		float Hinge = 0.0f;   // Degrees between the knee's axis in the walk and in the draft, in the thigh's space
		float Forward = std::numeric_limits<float>::max(); // How far the knee stands before the line from hip to foot
		float Slide = 0.0f;   // The farthest the end a planted foot stands on gets from an even way over the ground
	};

	Measured Measure(const Tests::Person& person, const AnimationClip& walk, const AnimationClip& draft, const Tests::GaitOptions& gait)
	{
		Measured measured;
		const std::array<std::string, 2> sides = { person.Options.Left, person.Options.Right };
		constexpr int c_Steps = 120;
		std::array<std::vector<glm::vec3>, 2> feet;
		std::array<std::vector<std::array<glm::vec3, 2>>, 2> soles;
		float walkLowest = std::numeric_limits<float>::max();
		for (int step = 0; step <= c_Steps; step++)
		{
			const float time = gait.Duration * static_cast<float>(step) / static_cast<float>(c_Steps);
			const std::vector<glm::mat4> before = person.PoseClip(walk, time);
			const std::vector<glm::mat4> after = person.PoseClip(draft, time);
			for (size_t side = 0; side < 2; side++)
			{
				const JointIndex thigh = person.Find("Thigh" + sides[side]);
				const JointIndex shin = person.Find("Shin" + sides[side]);
				const JointIndex foot = person.Find("Foot" + sides[side]);
				const auto place = [](const std::vector<glm::mat4>& pose, JointIndex joint) { return glm::vec3(pose[joint][3]); };
				feet[side].push_back(place(after, foot));
				soles[side].push_back(person.GetSole(after, side == 0));
				const auto measureHinge = [&](const std::vector<glm::mat4>& pose)
				{
					const glm::vec3 hinge = glm::cross(place(pose, shin) - place(pose, thigh), place(pose, foot) - place(pose, shin));
					return glm::normalize(glm::transpose(glm::mat3(pose[thigh])) * hinge);
				};
				measured.Hinge = std::max(measured.Hinge, glm::degrees(std::acos(std::min(glm::dot(measureHinge(before), measureHinge(after)), 1.0f))));
				measured.Bones = std::max(measured.Bones, std::abs(glm::length(place(after, shin) - place(after, thigh)) - glm::length(place(before, shin) - place(before, thigh))));
				const glm::vec3 end = after[shin] * (glm::inverse(before[shin]) * before[foot][3]);
				measured.Joint = std::max(measured.Joint, glm::length(end - place(after, foot)));
				const glm::vec3 whole = glm::normalize(place(after, foot) - place(after, thigh));
				const glm::vec3 knee = place(after, shin) - place(after, thigh);
				measured.Forward = std::min(measured.Forward, (knee - whole * glm::dot(knee, whole)).z);
			}
			const auto getLower = [&](const std::vector<glm::mat4>& pose)
			{
				float lower = std::numeric_limits<float>::max();
				for (const bool left : { true, false })
				{
					for (const glm::vec3& end : person.GetSole(pose, left))
						lower = std::min(lower, end.y);
				}
				return lower;
			};
			walkLowest = std::min(walkLowest, getLower(before));
			measured.Lowest = std::min(measured.Lowest, getLower(after));
			measured.Hover = std::max(measured.Hover, getLower(after) - std::max(getLower(before), 0.0f));
			measured.LeastApart = std::min(measured.LeastApart, feet[0].back().x - feet[1].back().x);
		}
		measured.Lowest -= walkLowest;
		const float interval = gait.Duration / static_cast<float>(c_Steps);
		for (size_t side = 0; side < 2; side++)
		{
			std::vector<glm::vec3> velocities;
			glm::vec3 mean(0.0f);
			for (int step = 0; step < c_Steps; step++)
			{
				const float time = interval * static_cast<float>(step);
				// Both ends well inside of the stance: keys lie beside the moments a foot lands and leaves.
				const auto isDown = [&](float moment) { return Tests::GetGaitOffset(gait, moment, side == 0).y == 0.0f; };
				if (isDown(time - 0.04f) && isDown(time + 0.05f))
				{
					// Of the end it stands on.
					const std::array<glm::vec3, 2>& from = soles[side][static_cast<size_t>(step)];
					const size_t end = from[0].y < from[1].y ? 0 : 1;
					velocities.push_back((soles[side][static_cast<size_t>(step) + 1][end] - from[end]) / interval);
					mean += velocities.back();
				}
			}
			REQUIRE(velocities.size() > 20);
			mean /= static_cast<float>(velocities.size());
			// Its way against an even one: what is seen as sliding.
			glm::vec3 slid(0.0f);
			for (const glm::vec3& velocity : velocities)
			{
				slid += (velocity - mean) * interval;
				measured.Slide = std::max(measured.Slide, glm::length(slid));
			}
		}
		return measured;
	}

}

TEST_SUITE("Animation.ClipDerivation")
{
	TEST_CASE("A strafe drafted from a walk steps to the side on whole legs that never cross")
	{
		const Tests::PersonOptions kinds[] = { {}, { .Detached = true }, { .Twisted = true }, { .Apart = 0.03f }, { .Left = "_l", .Right = "_r" }, { .HeelKick = 1.5f }, { .Detached = true, .HeelKick = 1.5f } };
		const Tests::GaitOptions gait = Tests::CreateWalkOptions();
		for (const Tests::PersonOptions& kind : kinds)
		{
			CAPTURE(kind.Detached);
			CAPTURE(kind.Twisted);
			CAPTURE(kind.Apart);
			CAPTURE(kind.HeelKick);
			const Tests::Person person(kind);
			const Ref<AnimationClip> walk = person.CreateWalk(gait);
			const ClipAnalysis analysis(*person.Rig);
			const std::optional<ClipFacts> before = analysis.Analyze(*walk);
			REQUIRE(before);
			for (const float turn : { 90.0f, -90.0f })
			{
				CAPTURE(turn);
				const ClipDraftSettings settings { .Turn = turn };
				const Ref<AnimationClip> draft = CreateDraft(person, *walk, settings);
				CHECK(draft->GetDuration() == walk->GetDuration());

				// It keeps step with the walk, and goes to the side as fast as its shorter steps take it.
				std::string reason;
				const std::optional<ClipFacts> after = analysis.Analyze(*draft, &reason);
				REQUIRE_MESSAGE(after, reason);
				// Where the walk's feet turn about their ankles instead of rolling, its soles are a little slower than what is measured.
				const float speed = gait.Velocity.y * settings.Stride;
				CHECK(std::abs(after->GroundVelocity.x - (turn > 0.0f ? speed : -speed)) < (kind.HeelKick > 0.0f ? 0.02f : 0.05f) * speed);
				CHECK(std::abs(after->GroundVelocity.y) < 0.03f * speed);
				REQUIRE(after->Feet.size() == before->Feet.size());
				for (const ClipFootMark& mark : before->Feet)
				{
					const auto same = std::find_if(after->Feet.begin(), after->Feet.end(), [&mark](const ClipFootMark& other) { return other.Phase == mark.Phase; });
					REQUIRE(same != after->Feet.end());
					CHECK(std::abs(same->Time - mark.Time) < 0.05f);
				}

				const Measured measured = Measure(person, *walk, *draft, gait);
				CHECK(measured.LeastApart > 0.065f);
				CHECK(measured.Lowest > -0.005f);
				CHECK(measured.Hover < 0.015f);
				CHECK(measured.Bones < 0.001f);
				CHECK(measured.Joint < 0.004f);
				CHECK(measured.Hinge < 1.5f);
				CHECK(measured.Forward > 0.0f);
				// A foot that is about to roll off its ball leaves a little sooner than one that stays flat.
				CHECK(measured.Slide < (kind.HeelKick > 0.0f ? 0.005f : 0.001f));
			}
		}
	}

	TEST_CASE("Drafts go any way on soles that stand on the ground, also with turned hips and with steps that make the body sink")
	{
		const Tests::GaitOptions gait = Tests::CreateWalkOptions();
		for (const bool detached : { false, true })
		{
			const Tests::Person person({ .Detached = detached, .Crouch = 0.05f, .HeelKick = 1.5f });
			const Ref<AnimationClip> walk = person.CreateWalk(gait);
			const ClipAnalysis analysis(*person.Rig);
			for (const ClipDraftSettings& settings : { ClipDraftSettings { .Turn = 45.0f }, { .Turn = -45.0f }, { .Turn = 135.0f }, { .Turn = 180.0f, .Stride = 0.9f },
				{ .Turn = 90.0f, .HipTurn = 60.0f }, { .Turn = -90.0f, .Stride = 0.3f, .HipTurn = 0.0f }, { .Turn = 90.0f, .Stride = 1.1f } })
			{
				CAPTURE(detached);
				CAPTURE(settings.Turn);
				CAPTURE(settings.Stride);
				CAPTURE(settings.HipTurn);
				const Ref<AnimationClip> draft = CreateDraft(person, *walk, settings);
				const Measured measured = Measure(person, *walk, *draft, gait);
				CHECK(measured.LeastApart > 0.065f);
				CHECK(measured.Lowest > -0.005f);
				CHECK(measured.Hover < 0.015f);
				CHECK(measured.Bones < 0.001f);
				CHECK(measured.Joint < 0.004f);
				CHECK(measured.Hinge < 1.5f);
				CHECK(measured.Slide < 0.0075f);
				std::string reason;
				const std::optional<ClipFacts> facts = analysis.Analyze(*draft, &reason);
				REQUIRE_MESSAGE(facts, reason);
				const float turn = glm::radians(settings.Turn);
				// What is measured is the ankles' way, which is a little shorter than the soles' where the feet roll.
				CHECK(glm::length(facts->GroundVelocity - gait.Velocity.y * settings.Stride * glm::vec2(std::sin(turn), std::cos(turn))) < 0.06f * gait.Velocity.y);
			}
		}
	}

	TEST_CASE("The body sinks when long steps need it, and what is above the hips looks where the walk does")
	{
		const Tests::Person person;
		const Tests::GaitOptions gait = Tests::CreateWalkOptions();
		const Ref<AnimationClip> walk = person.CreateWalk(gait);
		const auto sink = [&](const ClipDraftSettings& settings)
		{
			const JointIndex hips = person.Find("Hips");
			return person.PoseClip(*walk, 0.0f)[hips][3].y - person.PoseClip(*CreateDraft(person, *walk, settings), 0.0f)[hips][3].y;
		};
		CHECK(sink({ .Stride = 0.5f }) == doctest::Approx(0.0f));
		CHECK(sink({ .Stride = 1.2f }) > 0.08f);
		const Measured measured = Measure(person, *walk, *CreateDraft(person, *walk, { .Stride = 1.2f }), gait);
		CHECK(measured.Joint < 0.004f);
		CHECK(measured.Slide < 0.001f);
		// Further down than a body goes: the feet themselves would still be within reach.
		std::string error;
		CHECK_FALSE(ClipDerivation(*person.Rig).Derive(*walk, { .Stride = 1.5f }, {}, &error));
		CHECK(error == "its legs do not reach that far: take shorter steps");

		const Ref<AnimationClip> turned = CreateDraft(person, *walk, { .HipTurn = 60.0f });
		const auto facing = [&](const AnimationClip& clip, const char* joint)
		{
			const JointIndex index = person.Find(joint);
			const glm::vec3 ahead = glm::mat3(person.PoseClip(clip, 0.3f)[index]) * glm::transpose(glm::mat3(person.Bind[index])) * glm::vec3(0.0f, 0.0f, 1.0f);
			return glm::degrees(std::atan2(ahead.x, ahead.z));
		};
		CHECK(facing(*turned, "Hips") > 10.0f);
		CHECK(std::abs(facing(*turned, "Spine") - facing(*walk, "Spine")) < 1.0f);
		CHECK(std::abs(facing(*turned, "Head") - facing(*walk, "Head")) < 1.0f);
	}

	TEST_CASE("The usual stride is shorter for legs that would do the splits")
	{
		const Tests::Person person;
		const Tests::GaitOptions gait = Tests::CreateWalkOptions();
		CHECK(ClipDerivation(*person.Rig).FindUsualStride(*person.CreateWalk(gait), { .Turn = 90.0f }) == doctest::Approx(0.65f));
		CHECK(ClipDerivation(*person.Rig).FindUsualStride(*person.CreateWalk(gait), { .Turn = 180.0f }) == doctest::Approx(0.9f));

		const Tests::Person crouched({ .Crouch = 0.15f });
		Tests::GaitOptions wide = gait;
		wide.Velocity = glm::vec2(0.0f, 1.8f);
		const Ref<AnimationClip> steps = crouched.CreateWalk(wide);
		const ClipDerivation derivation(*crouched.Rig);
		const float stride = derivation.FindUsualStride(*steps, { .Turn = 90.0f });
		CHECK(stride < 0.6f);
		CHECK(stride > 0.3f);
		CHECK(derivation.FindUsualStride(*steps, { .Turn = 45.0f }) > stride);
		// Its feet stay within half a leg beside the hips.
		const Ref<AnimationClip> draft = CreateDraft(crouched, *steps, { .Stride = stride });
		float widest = 0.0f;
		for (int step = 0; step <= 60; step++)
		{
			const std::vector<glm::mat4> pose = crouched.PoseClip(*draft, static_cast<float>(step) / 60.0f);
			widest = std::max(widest, std::abs(pose[crouched.Find("Foot.L")][3].x - pose[crouched.Find("Foot.R")][3].x));
		}
		CHECK(widest < 0.2f + 0.874f);
		CHECK(widest > 0.8f);
	}

	TEST_CASE("A draft is the same bytes every time, and one that turns nothing is its walk")
	{
		const Tests::Person person({ .Detached = true });
		const Ref<AnimationClip> walk = person.CreateWalk(Tests::CreateWalkOptions());
		CHECK(CreateDraft(person, *walk, {})->Serialize() == CreateDraft(person, *walk, {})->Serialize());

		const Ref<AnimationClip> same = CreateDraft(person, *walk, { .Turn = 0.0f, .Stride = 1.0f });
		for (int step = 0; step <= 30; step++)
		{
			const float time = static_cast<float>(step) / 30.0f;
			const std::vector<glm::mat4> before = person.PoseClip(*walk, time);
			const std::vector<glm::mat4> after = person.PoseClip(*same, time);
			for (size_t joint = 0; joint < before.size(); joint++)
			{
				CAPTURE(person.Names[joint]);
				CHECK(glm::length(before[joint][3] - after[joint][3]) < 0.003f);
				CHECK(std::abs(glm::dot(glm::quat_cast(glm::mat3(before[joint])), glm::quat_cast(glm::mat3(after[joint])))) > 0.99999f);
			}
		}
	}

	TEST_CASE("A walk back rolls its feet the other way, and one that carries its character along carries it back")
	{
		const Tests::Person person;
		Tests::GaitOptions gait = Tests::CreateWalkOptions();
		gait.Travels = true;
		const Ref<AnimationClip> walk = person.CreateWalk(gait);
		const Ref<AnimationClip> draft = CreateDraft(person, *walk, { .Turn = 180.0f, .Stride = 0.8f });
		const std::optional<ClipFacts> facts = ClipAnalysis(*person.Rig).Analyze(*draft);
		REQUIRE(facts);
		CHECK(std::abs(facts->GroundVelocity.y + 0.72f) < 0.02f);
		const glm::vec4 end = person.PoseClip(*draft, gait.Duration)[0][3];
		CHECK(std::abs(end.x) < 0.001f);
		CHECK(std::abs(end.z + 0.72f) < 0.001f);

		// Over the stance the toes went from up to down in the walk: back they come down first.
		const JointIndex foot = person.Find("Foot.L");
		const auto pitch = [&](const AnimationClip& clip, float time)
		{
			const glm::quat turned = glm::quat_cast(glm::mat3(person.PoseClip(clip, time)[foot]) * glm::transpose(glm::mat3(person.Bind[foot])));
			return 2.0f * std::asin(turned.w < 0.0f ? -turned.x : turned.x);
		};
		const float landed = (gait.Start + 0.05f) * gait.Duration;
		CHECK(pitch(*walk, landed) < -0.05f);
		CHECK(pitch(*draft, landed) > 0.05f);

		// A walk's heel kicks up behind it, further than an ankle bends the other way.
		const Tests::Person kicking({ .Crouch = 0.05f, .HeelKick = 1.5f });
		const Ref<AnimationClip> kick = kicking.CreateWalk(gait);
		const Ref<AnimationClip> back = CreateDraft(kicking, *kick, { .Turn = 180.0f, .Stride = 0.8f });
		float mostDown = 0.0f;
		float mostUp = 0.0f;
		float leastBent = 180.0f; // Between the foot and the shin, in degrees
		for (int step = 0; step < 60; step++)
		{
			const float time = static_cast<float>(step) / 60.0f;
			mostDown = std::max(mostDown, pitch(*kick, time));
			mostUp = std::max(mostUp, -pitch(*back, time));
			const std::vector<glm::mat4> pose = kicking.PoseClip(*back, time);
			const JointIndex toes = kicking.Find("Toes.L");
			const JointIndex shin = kicking.Find("Shin.L");
			leastBent = std::min(leastBent, glm::degrees(std::acos(glm::dot(glm::normalize(glm::vec3(pose[toes][3] - pose[foot][3])), glm::normalize(glm::vec3(pose[shin][3] - pose[foot][3]))))));
		}
		CHECK(glm::degrees(mostDown) > 80.0f);
		CHECK(glm::degrees(mostUp) > 15.0f);
		CHECK(glm::degrees(mostUp) < 26.0f);
		CHECK(leastBent > 45.0f);
	}

	TEST_CASE("What cannot be drafted says why")
	{
		const Tests::Person person;
		const Tests::GaitOptions gait = Tests::CreateWalkOptions();
		const Ref<AnimationClip> walk = person.CreateWalk(gait);
		const ClipDerivation derivation(*person.Rig);
		std::string error;
		Tests::GaitOptions cut = gait;
		cut.Velocity = glm::vec2(0.0f, 0.02f);
		CHECK_FALSE(derivation.Derive(*person.CreateWalk(cut), {}, {}, &error));
		CHECK_MESSAGE(error.starts_with("the clip it is drafted from does not walk. "), error);

		// Crouched, it already steps nearly as far as its legs go.
		const Tests::Person crouched({ .Crouch = 0.3f });
		Tests::GaitOptions wide = gait;
		wide.Velocity = glm::vec2(0.0f, 2.1f);
		const Ref<AnimationClip> steps = crouched.CreateWalk(wide);
		CHECK_MESSAGE(ClipDerivation(*crouched.Rig).Derive(*steps, {}, {}, &error), error);
		CHECK_FALSE(ClipDerivation(*crouched.Rig).Derive(*steps, { .Stride = 1.5f }, {}, &error));
		CHECK(error == "its legs do not reach that far: take shorter steps");
		CHECK_FALSE(derivation.Derive(*walk, { .Stride = std::numeric_limits<float>::quiet_NaN() }, {}, &error));
		CHECK(error == "its settings are out of range");
		CHECK_FALSE(derivation.Derive(*walk, { .HipTurn = -1.0f }));

		// What it is asked to turn must be a walk ahead, whichever way its character faces.
		for (const auto& [velocity, way] : { std::pair(glm::vec2(0.0f, -0.9f), "back"), std::pair(glm::vec2(0.9f, 0.0f), "left"), std::pair(glm::vec2(-0.9f, 0.0f), "right"),
			std::pair(glm::vec2(0.7f, 0.7f), "ahead and left"), std::pair(glm::vec2(-0.7f, -0.7f), "back and right") })
		{
			Tests::GaitOptions other = gait;
			other.Velocity = velocity;
			const Ref<AnimationClip> aside = person.CreateWalk(other);
			CHECK_FALSE(derivation.Derive(*aside, {}, {}, &error));
			CHECK(error == fmt::format("the clip it is drafted from does not walk ahead (it goes {})", way));
			CHECK(derivation.FindUsualStride(*aside, { .Turn = 180.0f }) == doctest::Approx(0.9f));
		}

		// Feet without legs.
		const Ref<Skeleton> walker = Tests::CreateWalkerSkeleton();
		CHECK_FALSE(ClipDerivation(*walker).Derive(*Tests::CreateGaitClip(), {}, {}, &error));
		CHECK(error == "no thigh and shin were found that end at the joints 'Foot.L' and 'Foot.R'");

		size_t asked = 0;
		error.clear();
		CHECK_FALSE(derivation.Derive(*walk, {}, [&asked]() { return ++asked > 20; }, &error));
		CHECK(error.empty()); // Nothing went wrong
	}

	TEST_CASE("Legs are found up from feet that somebody named, where no name tells left from right")
	{
		const Tests::GaitOptions gait = Tests::CreateWalkOptions();
		const Tests::Person named;
		const Tests::Person person({ .Numbered = true });
		const Ref<AnimationClip> walk = person.CreateWalk(gait);
		std::string error;
		CHECK_FALSE(ClipDerivation(*person.Rig).Derive(*walk, {}, {}, &error));
		REQUIRE_MESSAGE(person.Rig->SetFeet(person.Find("Foot.L"), person.Find("Foot.R"), &error), error);
		// Its arms have no sides either and swing as in the walk; all else is as with names.
		const std::vector<glm::mat4> pose = person.PoseClip(*CreateDraft(person, *walk, {}), 0.3f);
		const std::vector<glm::mat4> same = named.PoseClip(*CreateDraft(named, *named.CreateWalk(gait), {}), 0.3f);
		for (const char* joint : { "Hips", "Thigh.L", "Shin.L", "Foot.L", "Toes.R", "Foot.R", "Head" })
		{
			CAPTURE(joint);
			CHECK(glm::length(pose[person.Find(joint)][3] - same[person.Find(joint)][3]) < 1.0e-4f);
		}
	}
}
