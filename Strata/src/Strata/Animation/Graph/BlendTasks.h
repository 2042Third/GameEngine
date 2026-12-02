// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/TaskSystem/Tasks/Animation_Task_Blend.h
#pragma once

#include "Strata/Animation/Graph/PoseTask.h"

namespace Strata
{

	struct BoneMaskTaskList;

	// The blend tasks. Each reads two dependencies, the source (0) and the target (1), and leaves its result in the
	// source's buffer (ModelSpaceBlendTask: in the target's). Weight is the target's share (sanitized when made:
	// AnimationBlender::SanitizeWeight); Mask, when not null, weighs it per joint: a bone mask a node built, evaluated on the
	// graph's binding when the task runs. The task holds only a pointer (its payload has no room for the list), so the list
	// must live in a member of the node or in the definition's shared data, never in a local or per-update scratch, and
	// stay unchanged until the update's last stage ran (Any-stage tasks may run after physics). A task whose mask names masks the binding lacks fails. A dependency without a pose (Unset) stands for the rest
	// pose, or for the zero pose beside an additive one. Blending an additive pose with a full one is an error that gives
	// the rest pose (Esoterica leaves no pose there).

	// Blends the source towards the target (transitions, blend spaces). Weight 1 is the target (also with a mask).
	struct BlendTask
	{
		static constexpr const char* c_Name = "Blend";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;

		const BoneMaskTaskList* Mask = nullptr;
		float Weight = 0.0f;

		static BlendTask Make(float weight, const BoneMaskTaskList* mask = nullptr);
		static bool Execute(const BlendTask& task, PoseTaskExecution& execution);
	};

	// Lays the target over the source (an overlay layer): joints the masked weight leaves at 0 keep the source's transforms
	// bit for bit; a target without a pose changes nothing.
	struct OverlayBlendTask
	{
		static constexpr const char* c_Name = "OverlayBlend";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;

		const BoneMaskTaskList* Mask = nullptr;
		float Weight = 0.0f;

		static OverlayBlendTask Make(float weight, const BoneMaskTaskList* mask = nullptr);
		static bool Execute(const OverlayBlendTask& task, PoseTaskExecution& execution);
	};

	// Adds the target, an additive pose, onto the source (onto the rest pose when the source has none). A target without a
	// pose, or the zero pose, changes nothing; a full pose as the target is an error.
	struct AdditiveBlendTask
	{
		static constexpr const char* c_Name = "AdditiveBlend";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;

		const BoneMaskTaskList* Mask = nullptr;
		float Weight = 0.0f;

		static AdditiveBlendTask Make(float weight, const BoneMaskTaskList* mask = nullptr);
		static bool Execute(const AdditiveBlendTask& task, PoseTaskExecution& execution);
	};

	// Lays the target (the layer) over the source (the base) in model space (AnimationBlender::ModelSpaceBlend): masked
	// chains keep the layer's orientation in the model whatever the base does above them. Without a mask every joint takes
	// the layer fully; additive poses are an error. Uses two temporary buffers.
	struct ModelSpaceBlendTask
	{
		static constexpr const char* c_Name = "ModelSpaceBlend";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;

		const BoneMaskTaskList* Mask = nullptr;
		float Weight = 0.0f;

		static ModelSpaceBlendTask Make(float weight, const BoneMaskTaskList* mask);
		static bool Execute(const ModelSpaceBlendTask& task, PoseTaskExecution& execution);
	};

}
