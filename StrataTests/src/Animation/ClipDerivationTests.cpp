#include <doctest/doctest.h>

#include "Animation/PersonTestUtils.h"
#include "Strata/Animation/ClipAnalysis.h"
#include "Strata/Animation/ClipDerivation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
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
		float Height = 0.0f;  // The largest difference of a foot's height from the walk's
		float Bones = 0.0f;   // The largest change of a bone's length
		float Joint = 0.0f;   // Between the shin's end and the foot
		float Hinge = 0.0f;   // Degrees between the knee's axis in the walk and in the draft, in the thigh's space
		float Forward = std::numeric_limits<float>::max(); // How far the knee stands before the line from hip to foot
		float Slide = 0.0f;   // The farthest a planted foot gets from an even way over the ground
	};

	Measured Measure(const Tests::Person& person, const AnimationClip& walk, const AnimationClip& draft, const Tests::GaitOptions& gait)
	{
		Measured measured;
		const std::array<std::string, 2> sides = { person.Options.Left, person.Options.Right };
		constexpr int c_Steps = 120;
		std::array<std::vector<glm::vec3>, 2> feet;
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
				measured.Height = std::max(measured.Height, std::abs(place(after, foot).y - place(before, foot).y));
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
			measured.LeastApart = std::min(measured.LeastApart, feet[0].back().x - feet[1].back().x);
		}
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
					velocities.push_back((feet[side][static_cast<size_t>(step) + 1] - feet[side][static_cast<size_t>(step)]) / interval);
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
		const Tests::PersonOptions kinds[] = { {}, { .Detached = true }, { .Twisted = true }, { .Apart = 0.03f }, { .Left = "_l", .Right = "_r" } };
		const Tests::GaitOptions gait = Tests::CreateWalkOptions();
		for (const Tests::PersonOptions& kind : kinds)
		{
			CAPTURE(kind.Detached);
			CAPTURE(kind.Twisted);
			CAPTURE(kind.Apart);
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
				const float speed = before->GetGroundSpeed() * settings.Stride;
				CHECK(std::abs(after->GroundVelocity.x - (turn > 0.0f ? speed : -speed)) < 0.03f * speed);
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
				CHECK(measured.Height < 0.004f);
				CHECK(measured.Bones < 0.001f);
				CHECK(measured.Joint < 0.004f);
				CHECK(measured.Hinge < 1.5f);
				CHECK(measured.Forward > 0.0f);
				CHECK(measured.Slide < 0.001f);
			}
		}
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
		CHECK(error == "its legs do not reach that far: take a smaller Stride");
		CHECK_FALSE(derivation.Derive(*walk, { .Stride = std::numeric_limits<float>::quiet_NaN() }, {}, &error));
		CHECK(error == "its settings are out of range");
		CHECK_FALSE(derivation.Derive(*walk, { .HipTurn = -1.0f }));

		// Feet without legs.
		const Ref<Skeleton> walker = Tests::CreateWalkerSkeleton();
		CHECK_FALSE(ClipDerivation(*walker).Derive(*Tests::CreateGaitClip(), {}, {}, &error));
		CHECK(error == "no thigh and shin were found that end at the joints 'Foot.L' and 'Foot.R'");

		size_t asked = 0;
		error.clear();
		CHECK_FALSE(derivation.Derive(*walk, {}, [&asked]() { return ++asked > 20; }, &error));
	}
}
