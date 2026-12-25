#include <doctest/doctest.h>

#include "Editor/LocomotionStart.h"

#include <glm/glm.hpp>

#include <cmath>
#include <cstddef>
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
		// Also where one name has it twice: what is left of both is "Walk", and the one with a letter is no plainer.
		CHECK(Guess({ "Hero|Walk_A", "Hero|Hero_Walk", "Hero|Idle" }) == Names { "Hero|Idle", "Hero|Hero_Walk", "", "", "", "" });
		CHECK(Guess({ "walkBack", "walk", "strafeL", "strafeR", "breathing idle" }) == Names { "breathing idle", "walk", "", "strafeL", "strafeR", "walkBack" });
		CHECK(Guess({ "idle", "walkforward", "walkback", "jog" }) == Names { "idle", "walkforward", "jog", "", "", "walkback" });
	}

	TEST_CASE("Of several names that fit, the plainest and the usual one wins, and a diagonal is no step to the side")
	{
		CHECK(Guess({ "Zombie_Walk", "Walk" })[1] == "Walk");
		CHECK(Guess({ "Standing", "Idle" })[0] == "Idle");
		CHECK(Guess({ "Standing", "Zombie_Idle" })[0] == "Standing");
		CHECK(Guess({ "Sprint", "Jog", "Run" })[2] == "Run");
		CHECK(Guess({ "Sprint", "Jog" })[2] == "Jog");
		CHECK(Guess({ "Run_Left", "Strafe_Left", "Walk_Left" })[3] == "Walk_Left");
		CHECK(Guess({ "Walk_Forward_Left", "Walk_Back_Left", "Look_Left", "Walk_Left_Right" }) == Names(6));
		CHECK(Guess({ "FBXWalk", "FBXIdle" }) == Names { "FBXIdle", "FBXWalk", "", "", "", "" });
	}

	TEST_CASE("Every word the guess knows says what it stands for")
	{
		const auto check = [](Use use, const std::vector<std::string>& words, const std::string& before = {})
		{
			for (const std::string& word : words)
			{
				CAPTURE(word);
				CHECK(Guess({ before + word })[static_cast<size_t>(use)] == before + word);
			}
		};
		check(Use::Idle, { "idle", "idling", "stand", "standing", "breathing", "breathe" });
		check(Use::Walk, { "walk", "walking", "walks" });
		check(Use::Run, { "run", "running", "runs", "jog", "jogging", "sprint", "sprinting" });
		check(Use::Left, { "strafe", "strafing", "step", "stepping", "sidestep", "side" }, "left_");
		check(Use::Left, { "left", "l" }, "strafe_");
		check(Use::Right, { "right", "r" }, "strafe_");
		check(Use::Back, { "back", "backward", "backwards", "bwd", "backpedal" }, "walk_");
		// A step that goes ahead too is none to the side.
		for (const std::string word : { "forward", "forwards", "fwd", "front", "ahead" })
		{
			CAPTURE(word);
			CHECK(Guess({ "walk_left_" + word }) == Names(6));
		}
		// Words that say nothing leave a name plainer than a number does.
		for (const std::string word : { "loop", "looped", "looping", "cycle", "in", "place", "inplace", "anim", "animation", "action", "armature", "rig", "normal", "basic", "default", "locomotion" })
		{
			CAPTURE(word);
			CHECK(Guess({ "Walk_1", "Walk_" + word })[1] == "Walk_" + word);
		}
		for (const std::string word : { "jump", "jumping", "turn", "turning", "dodge", "roll", "rolling", "attack", "attacking", "hit", "death", "dead", "die", "dying", "start", "stop", "stopping", "end",
			"to", "transition", "crouch", "crouched", "crouching", "sneak", "sneaking", "crawl", "crawling", "prone", "sit", "sitting", "lie", "lying", "sleep", "sleeping", "swim", "swimming", "climb",
			"climbing", "fly", "flying", "fall", "falling", "land", "landing", "slide", "sliding", "vault", "wall", "ladder", "stairs", "up", "down", "pose", "shoot", "shooting", "aim", "aiming", "reload",
			"block", "blocking", "punch", "kick", "slash", "throw", "dance", "dancing", "wave", "talk", "talking", "injured", "stun", "stunned", "knockback", "additive" })
		{
			CAPTURE(word);
			CHECK(Guess({ "Walk_" + word }) == Names(6));
		}
	}

	TEST_CASE("A long name made of words within words is read at once")
	{
		// Each "inplace" is one word or two: a search that tries every way doubles with each, and would not end here.
		std::string name = "walk";
		for (int count = 0; count < 200; count++)
			name += "inplace";
		CHECK(Guess({ name })[1] == name);
		CHECK(Guess({ name + "q" }) == Names(6));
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
		CHECK(LocomotionStart::FindMisfit(Use::Walk, "Walk", glm::vec2(0.1f, 1.4f), false).empty());
		CHECK(LocomotionStart::FindMisfit(Use::Run, "Run", glm::vec2(0.0f, 4.0f), true).empty());
		const std::string back = LocomotionStart::FindMisfit(Use::Walk, "Walk", glm::vec2(0.0f, -1.4f), false);
		CHECK(back.find("The feet of 'Walk' step back, not forward: choose another clip. If this one is a walk") != std::string::npos);
		CHECK(back.find("must face -Y") != std::string::npos);
		CHECK(LocomotionStart::FindMisfit(Use::Run, "Run", glm::vec2(4.0f, 0.5f), false).find("If this one is a run") != std::string::npos);
		CHECK(LocomotionStart::FindMisfit(Use::Left, "Left", glm::vec2(0.0f, 1.0f), false).empty());
		// Where another clip steps forward the model faces the right way.
		CHECK(LocomotionStart::FindMisfit(Use::Walk, "Walk", glm::vec2(0.0f, -1.4f), true) == "The feet of 'Walk' step back, not forward: choose another clip");
	}

	TEST_CASE("A step plays the way it is named for while its feet go within 60 degrees of it")
	{
		const auto step = [](float degreesAhead) { return glm::vec2(std::cos(glm::radians(degreesAhead)), std::sin(glm::radians(degreesAhead))); };
		CHECK(LocomotionStart::StepsAsMeant(Use::Left, step(0.0f)));
		CHECK(LocomotionStart::StepsAsMeant(Use::Left, step(59.0f)));
		CHECK(LocomotionStart::StepsAsMeant(Use::Left, step(-59.0f)));
		CHECK_FALSE(LocomotionStart::StepsAsMeant(Use::Left, step(61.0f)));
		CHECK_FALSE(LocomotionStart::StepsAsMeant(Use::Right, step(0.0f)));
		CHECK(LocomotionStart::StepsAsMeant(Use::Back, step(-90.0f)));
	}

	TEST_CASE("A run at nearly the speed of the walk is a problem, one of them alone is none")
	{
		CHECK(LocomotionStart::FindSpeedProblem(1.6f, 2.0f).empty());
		CHECK(LocomotionStart::FindSpeedProblem(1.6f, 1.99f).find("The run goes at 1.99 m/s and the walk at 1.60") != std::string::npos);
		CHECK_FALSE(LocomotionStart::FindSpeedProblem(2.0f, 1.0f).empty());
		CHECK(LocomotionStart::FindSpeedProblem(0.0f, 1.0f).empty());
		CHECK(LocomotionStart::FindSpeedProblem(1.6f, 0.0f).empty());
	}
}
