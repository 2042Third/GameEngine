// A state machine graph's states forced by script, on "States Rig": an Animator with the arm's skeleton and the ArmStates
// controller (an animation graph whose StateMachine starts in Wave; Swing ends in Rest, which goes back to Wave). Scripts
// play and cross-fade a graph's states by name as they do a version 1 controller's: a cross-fade into the playing state
// fades it in again over a frozen pose of what played.
//
// The scenario advances by what the animator reports, not by frame numbers: exported games load the animation assets
// asynchronously, so the graph may start a few frames after the scene does.

#include "FeatureScript.h"

using namespace Strata;
using namespace FeatureTest;

namespace
{

	// Swing (the arm clip, a second) and Rest (until RestOver) take about two seconds of the scene's time: a bound well
	// above that.
	constexpr float c_LeaveSeconds = 10.0f;

}

class AnimationStateFeatures : public FeatureScript
{
public:
	int32_t Stage = 0;
	// Seconds since the latest command: the cross-fade checked within its length, the forced state left within a bound.
	float Seconds = 0.0f;

	void OnCreate() override
	{
		Journal(*this, "AnimationStateFeatures", "OnCreate");
	}

	void OnUpdate(float deltaTime) override
	{
		if (Completed)
			return;
		Animator animator = GetEntity().GetAnimator();
		Seconds += deltaTime;
		switch (Stage)
		{
			case 0:
				// The machine's entry state, once the graph plays.
				if (animator.GetCurrentState() != "Wave")
					break;
				Expect(animator.CrossFade("Wave", 0.25f), "a graph's state cross-fades into itself");
				Stage = 1;
				Seconds = deltaTime;
				break;
			case 1:
				// The fade has run at most the time of the frame that asked for it and of this one (the animators update by the
				// frame's time). Frames that took most of the fade (a hitch) ask again rather than check a fade about to end.
				if (Seconds >= 0.2f)
				{
					Stage = 0;
					break;
				}
				Expect(animator.GetCurrentState() == "Wave" && animator.IsInTransition(), "a graph fades into the state it plays");
				Stage = 2;
				break;
			case 2:
				if (animator.IsInTransition())
					break;
				Expect(animator.Play("Swing") && animator.GetCurrentState() == "Swing", "a graph's state plays by name");
				Stage = 3;
				Seconds = 0.0f;
				break;
			case 3:
				// Swing ends in Rest, and Rest goes back to Wave: the machine's own transitions run after a forced state.
				if (animator.GetCurrentState() != "Wave" || animator.IsInTransition())
				{
					Expect(Seconds < c_LeaveSeconds, "the machine leaves a forced state by its transitions");
					break;
				}
				Completed = true;
				break;
			default:
				break;
		}
	}
};

ST_SCRIPT_CLASS(AnimationStateFeatures)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Completed);
	ST_SCRIPT_FIELD(Stage);
	ST_SCRIPT_FIELD(Seconds);
}
