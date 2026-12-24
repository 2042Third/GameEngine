// Clips that follow a character's motion, on "Walker Rig": an Animator at half size with the walker's skeleton and the graph
// Walker.stanimator, as "Use for Movement" (animgraph.useClip) made it of a step to the left and its mirror image, both then
// set to a metre a second, with a step back and a standing pose added. The script moves the entity slowly to its right and never
// says so to the graph: the parameter Side fills itself. Forward follows the motion too, until the script sets it to going back a
// little: the step to the right, the step back and the standing pose each have a share. Scripts cannot read parameters, so the
// engine-side runner checks both and the pace of the clips (StrataTests/src/FeatureTest/FeatureTestUtils.cpp) while the entity still
// moves.

#include "FeatureScript.h"

using namespace Strata;
using namespace FeatureTest;

class MovementFeatures : public FeatureScript
{
public:
	void OnCreate() override
	{
		Journal(*this, "MovementFeatures", "OnCreate");
	}

	void OnUpdate(float deltaTime) override
	{
		// A character faces +z: its right is -x.
		TransformComponent transform = GetEntity().GetTransform();
		transform.SetTranslation(transform.GetTranslation() + glm::vec3(-0.5f * deltaTime, 0.0f, 0.0f));
		if (Completed)
			return;
		Expect(GetEntity().GetAnimator().SetFloat("Forward", -0.25f), "a graph's parameter that follows the motion, set by the game");
		Completed = true;
	}
};

ST_SCRIPT_CLASS(MovementFeatures)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Completed);
}
