#include <doctest/doctest.h>

#include "Editor/LocomotionStart.h"

#include <glm/glm.hpp>

#include <optional>
#include <string>
#include <vector>

// Which clip is for what by its name, and whether its feet do that (LocomotionStart); EditorClipMovementTests has the command.

using namespace Strata;
using LocomotionStart::Use;

namespace
{

	// The names chosen for Idle, Walk, Run, Left, Right and Back; "" for none.
	std::vector<std::string> Guess(const std::vector<std::string>& names)
	{
		std::vector<std::string> chosen;
		for (const std::optional<size_t>& index : LocomotionStart::Guess(names))
			chosen.push_back(index ? names[*index] : std::string());
		return chosen;
	}

	using Names = std::vector<std::string>;

}

TEST_SUITE("Editor.Animation.LocomotionStart")
{
	TEST_CASE("The names of a character's clips tell what it stands, walks and runs with")
	{
		// A knight of 78 clips.
		CHECK(Guess({ "1H_Melee_Attack_Chop", "2H_Melee_Idle", "Block", "Dodge_Left", "Dodge_Right", "Idle", "Jump_Idle", "Lie_Idle", "Running_A", "Running_B", "Running_Strafe_Left",
			"Running_Strafe_Right", "Sit_Chair_Idle", "Unarmed_Idle", "Walking_A", "Walking_B", "Walking_Backwards", "Walking_C", "Walking_Strafe_Left", "Walking_Strafe_Right" })
			== Names { "Idle", "Walking_A", "Running_A", "Walking_Strafe_Left", "Walking_Strafe_Right", "Walking_Backwards" });
		// The sample's robot.
		CHECK(Guess({ "Dance", "Death", "Idle", "Jump", "No", "Punch", "Running", "Sitting", "Standing", "ThumbsUp", "Walking", "WalkJump", "Wave", "Yes", "StepLeft", "StepRight", "StepBack" })
			== Names { "Idle", "Walking", "Running", "StepLeft", "StepRight", "StepBack" });
		// What every name begins with says nothing.
		CHECK(Guess({ "Hero|Hero|Jump", "Hero|Hero|Walk_Fwd_Loop", "Hero|Hero|Idle_Loop", "Hero|Hero|Run_Fwd_Loop", "Hero|Hero|Walk_Bwd_Loop", "Hero|Hero|Walk_Left_Loop" })
			== Names { "Hero|Hero|Idle_Loop", "Hero|Hero|Walk_Fwd_Loop", "Hero|Hero|Run_Fwd_Loop", "Hero|Hero|Walk_Left_Loop", "", "Hero|Hero|Walk_Bwd_Loop" });
		CHECK(Guess({ "walkBack", "walk", "strafeL", "strafeR", "breathing idle" }) == Names { "breathing idle", "walk", "", "strafeL", "strafeR", "walkBack" });
		CHECK(Guess({ "idle", "walkforward", "walkback", "jog" }) == Names { "idle", "walkforward", "jog", "", "", "walkback" });
	}

	TEST_CASE("Names of something else are guessed for nothing")
	{
		CHECK(Guess({}) == Names(6));
		CHECK(Guess({ "" }) == Names(6));
		CHECK(Guess({ "Take 001" }) == Names(6));
		CHECK(Guess({ "Jump_Idle", "WalkStart", "Walk_To_Run", "RunStop", "Turn_Left", "Dodge_Right", "Fall_Back", "Crouch_Walk", "\xC3\x84" "ffchen" }) == Names(6));
		CHECK(Guess({ "Open", "Close" }) == Names(6));
	}

	TEST_CASE("A walk or run whose feet go another way is a misfit, a step aside is not looked at")
	{
		// x to the character's left, y ahead.
		CHECK(LocomotionStart::FindMisfit(Use::Walk, "Walk", glm::vec2(0.1f, 1.4f)).empty());
		CHECK(LocomotionStart::FindMisfit(Use::Run, "Run", glm::vec2(0.0f, 4.0f)).empty());
		const std::string back = LocomotionStart::FindMisfit(Use::Walk, "Walk", glm::vec2(0.0f, -1.4f));
		CHECK(back.find("The feet of 'Walk' step back, not forward. If it is a walk") != std::string::npos);
		CHECK(back.find("must face -Y") != std::string::npos);
		CHECK(LocomotionStart::FindMisfit(Use::Run, "Run", glm::vec2(4.0f, 0.5f)).find("If it is a run") != std::string::npos);
		CHECK(LocomotionStart::FindMisfit(Use::Left, "Left", glm::vec2(0.0f, 1.0f)).empty());
	}
}
