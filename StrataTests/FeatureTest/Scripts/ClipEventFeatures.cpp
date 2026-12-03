// Clip setups (.stclip) in a playing scene, on "Clip Rig": an Animator with the arm's skeleton and the ArmClipEvents graph,
// whose Clip node plays Swing.stclip (the Swing clip with a Foot sync track, LeftFootDown then RightFootDown, the ID event
// Step at a quarter and three quarters of the clip and the duration event Swoosh from 0.3 to 0.6, looping). Its events reach
// OnAnimationEvent through the Animation system as graph events do: Foot events by their phase's name, ID events by their
// ID, duration events once when they start.
//
// The scenario advances by the events heard, not by frame numbers: exported games load the animation assets
// asynchronously, so the graph may start a few frames after Play.

#include "FeatureScript.h"

#include <string_view>

using namespace Strata;
using namespace FeatureTest;

class ClipEventFeatures : public FeatureScript
{
public:
	int32_t LeftFeet = 0;
	int32_t RightFeet = 0;
	int32_t Steps = 0;
	int32_t Swooshes = 0;
	bool JournaledEvent = false;

	void OnCreate() override
	{
		Journal(*this, "ClipEventFeatures", "OnCreate");
	}

	void OnAnimationEvent(std::string_view name) override
	{
		if (!JournaledEvent)
		{
			JournaledEvent = true;
			Journal(*this, "ClipEventFeatures", "OnAnimationEvent");
			Expect(name == "LeftFootDown", "a clip setup's first event is the foot phase it starts in");
		}
		if (name == "LeftFootDown")
			LeftFeet++;
		else if (name == "RightFootDown")
			RightFeet++;
		else if (name == "Step")
			Steps++;
		else if (name == "Swoosh")
			Swooshes++;

		// The clip's first pass: both foot phases, both Steps and one Swoosh, each heard once.
		if (!Completed && Steps == 2)
		{
			Expect(LeftFeet == 1 && RightFeet == 1, "a clip setup's Foot events reach OnAnimationEvent once per phase");
			Expect(Swooshes == 1, "a clip setup's duration event reaches OnAnimationEvent once while it lasts");
			Completed = true;
		}
	}
};

ST_SCRIPT_CLASS(ClipEventFeatures)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Completed);
	ST_SCRIPT_FIELD(LeftFeet);
	ST_SCRIPT_FIELD(RightFeet);
	ST_SCRIPT_FIELD(Steps);
	ST_SCRIPT_FIELD(Swooshes);
	ST_SCRIPT_FIELD(JournaledEvent);
}
