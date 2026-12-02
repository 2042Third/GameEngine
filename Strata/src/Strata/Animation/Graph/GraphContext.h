// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_Context.h
#pragma once

#include "Strata/Animation/Graph/AnimationGraphTypes.h"
#include "Strata/Animation/Graph/SampledEvents.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace Strata
{

	class AnimationGraphDefinition;
	class PoseTaskList;
	class Skeleton;
	struct GraphLayerContext; // The layer a node updates in (the layer blend nodes define it)

	// Whether a node's output belongs to the state the graph is in, or to one it is leaving (a transition's source).
	enum class BranchState : uint8_t
	{
		Active = 0,
		Inactive
	};

	// The current value of a graph parameter (the fields of its type are used).
	struct GraphParameterValue
	{
		float Float = 0.0f;
		bool Bool = false;
		AnimationID ID = c_NoAnimationID;
		glm::vec3 Vector = glm::vec3(0.0f);
		AnimationTarget Target;

		bool operator==(const GraphParameterValue&) const = default;
	};

	// What nodes read and write while an instance updates: the update's id and time step, the skeleton, the parameters,
	// the task list they register pose tasks into and the buffer they emit events into, the branch and layer they are in.
	// The instance owns it; nodes change Branch and Layer only for their inputs' updates and restore them.
	struct GraphContext
	{
		const AnimationGraphDefinition* Definition = nullptr;
		const Skeleton* AnimatedSkeleton = nullptr;
		uint32_t UpdateID = 0;
		float DeltaTime = 0.0f;
		BranchState Branch = BranchState::Active;
		AnimationTransform WorldTransform; // The animator's entity in the world (without scale)
		std::span<GraphParameterValue> Parameters;
		PoseTaskList* Tasks = nullptr;
		SampledEventBuffer* Events = nullptr;
		GraphLayerContext* Layer = nullptr;
		// The nodes updated in this update, in order (debug views); its capacity is the node count, so it never allocates.
		std::vector<GraphNodeIndex>* ActiveNodes = nullptr;

		bool IsInLayer() const { return Layer != nullptr; }
		// An empty range where the next event will go.
		SampledEventRange GetEmptySampledEventRange() const { return Events ? Events->GetEmptyRange() : SampledEventRange(); }
		void TrackActiveNode(GraphNodeIndex node)
		{
			if (ActiveNodes && ActiveNodes->size() < ActiveNodes->capacity())
				ActiveNodes->push_back(node);
		}
	};

}
