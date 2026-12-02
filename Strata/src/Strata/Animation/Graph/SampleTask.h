// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/TaskSystem/Tasks/Animation_Task_Sample.h
#pragma once

#include "Strata/Animation/Graph/PoseTask.h"

namespace Strata
{

	class AnimationClip;
	struct AnimationClipBinding;
	struct RootMotionSetup;

	// Samples a clip at a time into a new pose: the skeleton's rest pose with every channel the clip binds written at
	// `Time` (seconds), exactly as AnimatorInstance samples a state's clip, so a graph playing one clip poses bit for bit as
	// a version 1 animator does. With RootMotion (the skeleton's setup, while the animator applies root motion) the root
	// motion joint is then held where, and turned as, the clip started (RootMotionMath::HoldLocal), since the animator's
	// entity moves instead. The clip, its binding and the setup outlive the update's tasks (the node and the animation
	// system own them).
	struct SampleTask
	{
		static constexpr const char* c_Name = "Sample";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;

		const AnimationClip* Clip = nullptr;
		const AnimationClipBinding* Binding = nullptr;
		const RootMotionSetup* RootMotion = nullptr;
		float Time = 0.0f;

		static bool Execute(const SampleTask& task, PoseTaskExecution& execution);
	};

}
