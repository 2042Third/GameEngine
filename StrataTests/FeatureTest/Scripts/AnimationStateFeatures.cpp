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

class AnimationStateFeatures : public FeatureScript
{
public:
	int32_t Stage = 0;
	int32_t Frames = 0;

	void OnCreate() override
	{
		Journal(*this, "AnimationStateFeatures", "OnCreate");
	}

	void OnUpdate(float) override
	{
		if (Completed)
			return;
		Animator animator = GetEntity().GetAnimator();
		Frames++;
		switch (Stage)
		{
			case 0:
				// The machine's entry state, once the graph plays.
				if (animator.GetCurrentState() != "Wave")
					break;
				Expect(animator.CrossFade("Wave", 0.25f), "a graph's state cross-fades into itself");
				Stage = 1;
				Frames = 0;
				break;
			case 1:
				if (Frames < 2)
					break;
				Expect(animator.GetCurrentState() == "Wave" && animator.IsInTransition(), "a graph fades into the state it plays");
				Stage = 2;
				break;
			case 2:
				if (animator.IsInTransition())
					break;
				Expect(animator.Play("Swing") && animator.GetCurrentState() == "Swing", "a graph's state plays by name");
				Stage = 3;
				Frames = 0;
				break;
			case 3:
				// Swing ends in Rest, and Rest goes back to Wave: the machine's own transitions run after a forced state.
				if (animator.GetCurrentState() != "Wave" || animator.IsInTransition())
				{
					Expect(Frames < 150, "the machine leaves a forced state by its transitions");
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
	ST_SCRIPT_FIELD(Frames);
}
