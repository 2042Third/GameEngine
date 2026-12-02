#pragma once

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/GraphContext.h"
#include "Strata/Animation/Graph/GraphNode.h"
#include "Strata/Animation/Graph/PoseTask.h"
#include "Strata/Animation/Graph/SampledEvents.h"
#include "Strata/Core/Base.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace Strata
{

	class Skeleton;

	// One animator's running graph: every compiled node in one block (laid out by the definition), the parameter values,
	// the task list and the event buffer of the current update, all allocated when it is made and never while it runs.
	// An update walks the nodes from the root (they register pose tasks and emit events); executing the tasks then makes
	// the pose with buffers of a pool the caller provides (each worker its own). It knows nothing about scenes: the
	// animation system and tests (GraphTestHarness) drive it.
	class AnimationGraphInstance
	{
	public:
		AnimationGraphInstance(Ref<const AnimationGraphDefinition> definition, Ref<const Skeleton> skeleton);
		~AnimationGraphInstance();

		AnimationGraphInstance(const AnimationGraphInstance&) = delete;
		AnimationGraphInstance& operator=(const AnimationGraphInstance&) = delete;

		// False when a node type failed to instantiate (the instance then does nothing: updates register no tasks).
		bool IsValid() const { return m_Valid; }
		const AnimationGraphDefinition& GetDefinition() const { return *m_Definition; }
		const Skeleton& GetSkeleton() const { return *m_Skeleton; }

		// Parameters by index (the definition's order). Setters refuse (false) an index out of range or a parameter of
		// another type; SetBool sets bools and triggers.
		int32_t FindParameter(std::string_view name) const { return m_Definition->FindParameter(name); }
		std::span<const GraphParameterValue> GetParameters() const { return m_Parameters; }
		bool SetFloat(uint32_t parameter, float value);
		bool SetBool(uint32_t parameter, bool value);
		bool SetID(uint32_t parameter, AnimationID value);
		bool SetVector(uint32_t parameter, const glm::vec3& value);
		bool SetTarget(uint32_t parameter, const AnimationTarget& value);
		// Every parameter back to its default.
		void ResetParameters();

		// Updates the graph by deltaTime seconds: the task list and the event buffer start empty, the root node (initialized
		// at the first update) updates its inputs. Returns the root's result (its task, root motion and events).
		PoseNodeResult Update(float deltaTime, const AnimationTransform& worldTransform = AnimationTransform());
		// Runs the update's pose tasks of a stage (PoseTaskList::Execute). The PrePhysics stage prepares the pool for the
		// skeleton and the definition's buffer count; the PostPhysics stage runs with the same pool.
		PoseTaskStatus ExecuteTasks(PoseTaskStage stage, PoseBufferPool& pool, std::span<JointPose> outPose);

		uint32_t GetUpdateID() const { return m_Context.UpdateID; }
		const PoseTaskList& GetTaskList() const { return m_Tasks; }
		const SampledEventBuffer& GetSampledEvents() const { return m_Events; }
		const PoseNodeResult& GetLastResult() const { return m_LastResult; }
		// The nodes the last update updated, in order.
		std::span<const GraphNodeIndex> GetActiveNodes() const { return m_ActiveNodes; }
		GraphNode* GetNode(GraphNodeIndex index) const;
	private:
		void DestroyNodes();
	private:
		Ref<const AnimationGraphDefinition> m_Definition;
		Ref<const Skeleton> m_Skeleton;
		std::byte* m_Memory = nullptr;
		std::vector<GraphNode*> m_Nodes;
		std::vector<GraphParameterValue> m_Parameters;
		PoseTaskList m_Tasks;
		SampledEventBuffer m_Events;
		std::vector<GraphNodeIndex> m_ActiveNodes;
		GraphContext m_Context;
		PoseNodeResult m_LastResult;
		bool m_Valid = false;
	};

}
