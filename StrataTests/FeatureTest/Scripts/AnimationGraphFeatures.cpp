// Animation graphs (version 2 controllers) in a playing scene, on "Graph Rig": an Animator with the arm's skeleton and the
// ArmGraph controller, whose Clip node plays the arm clip (played backwards while Raised is set, restarted by the trigger
// Swing) and emits the graph event Wave while it plays. "Values Rig" runs the ArmValues graph (every value node) without a
// script. Scripts set a graph's parameters by name as they set a state machine's; a graph is in no state.
//
// The scenario advances by what the animator reports, not by frame numbers: exported games load the animation assets
// asynchronously, so the graph may start a few frames after the parameters were set (they wait for it).

#include "FeatureScript.h"

#include <optional>
#include <string_view>

using namespace Strata;
using namespace FeatureTest;

class AnimationGraphFeatures : public FeatureScript
{
public:
	int32_t Stage = 0;
	float Seconds = 0.0f;
	int32_t Waves = 0;
	bool JournaledEvent = false;

	void OnCreate() override
	{
		Journal(*this, "AnimationGraphFeatures", "OnCreate");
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
				// Set before the graph is loaded (or after): the values wait for it.
				Expect(animator.SetFloat("Speed", 0.75f), "a graph's Float parameter");
				Expect(animator.SetBool("Raised", false), "a graph's Bool parameter");
				// The types only graphs have: a Vector, an ID by name, a Target in the world, on a joint, and unset.
				Expect(animator.SetVector("Heading", glm::vec3(0.0f, 0.0f, 1.0f)), "a graph's Vector parameter");
				Expect(animator.SetID("Stance", "Calm"), "a graph's ID parameter");
				Expect(animator.SetTarget("LookAt", GetEntity().GetTransform().GetWorldPosition() + glm::vec3(0.0f, 2.0f, 1.0f)), "a graph's Target parameter");
				Expect(animator.SetJointTarget("LookAt", "Wrist", glm::vec3(0.0f, 0.1f, 0.0f)), "a graph's Target parameter on a joint");
				Expect(animator.ClearTarget("LookAt"), "a graph's Target parameter unset");
				Stage = 1;
				break;
			case 1:
			{
				// The graph event Wave starts once, when the clip starts playing; the pose is the graph's.
				if (Waves == 0)
					break;
				Expect(animator.GetCurrentState().empty(), "a graph is in no state");
				Expect(!animator.IsInTransition(), "a graph is in no transition");
				const std::optional<JointTransform> wrist = animator.GetJointTransform("Wrist");
				Expect(wrist.has_value(), "a graph poses the joints");
				Expect(animator.SetTrigger("Swing"), "a graph's Trigger parameter");
				Expect(animator.SetBool("Raised", true), "the clip plays backwards");
				Stage = 2;
				Seconds = 0.0f;
				break;
			}
			case 2:
				if (Seconds < 0.5f)
					break;
				// Half a second of the clip played on (backwards, restarted): its event was not received again.
				Expect(Waves == 1, "a graph event reaches OnAnimationEvent once while it lasts");
				Expect(animator.ResetTrigger("Swing"), "a graph's trigger is reset");
				Completed = true;
				break;
			default:
				break;
		}
	}

	void OnAnimationEvent(std::string_view name) override
	{
		if (!JournaledEvent)
		{
			JournaledEvent = true;
			Journal(*this, "AnimationGraphFeatures", "OnAnimationEvent");
		}
		if (name == "Wave")
			Waves++;
	}
};

ST_SCRIPT_CLASS(AnimationGraphFeatures)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Completed);
	ST_SCRIPT_FIELD(Stage);
	ST_SCRIPT_FIELD(Seconds);
	ST_SCRIPT_FIELD(Waves);
	ST_SCRIPT_FIELD(JournaledEvent);
}
