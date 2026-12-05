// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_Instance.h
#pragma once

#include "Strata/Animation/Graph/AnimationGraphBinding.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/CachedPose.h"
#include "Strata/Animation/Graph/GraphContext.h"
#include "Strata/Animation/Graph/GraphNode.h"
#include "Strata/Animation/Graph/PoseTask.h"
#include "Strata/Animation/Graph/SampledEvents.h"
#include "Strata/Animation/SyncTrack.h"
#include "Strata/Asset/Asset.h"
#include "Strata/Core/Base.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class Skeleton;

	// A node of an instance that cannot do its work (GraphNode::DescribeProblem), such as a Clip node whose clip is missing.
	struct AnimationGraphNodeProblem
	{
		GraphNodeIndex Node = c_NoGraphNode;
		std::string Message;
	};

	// One animator's running graph: every compiled node in one block (laid out by the definition), the parameter values,
	// the task list, the event and probe buffers of the current update, and a pose pool of its own for tasks that wait for
	// physics, all allocated when it is made (the own pool when it first waits) and never while it runs.
	//
	// An update walks the nodes from the root (they register pose tasks, emit events and request probes). The pre-physics
	// stage then runs the tasks with a pool the caller provides (each worker its own), which is free again when it returns:
	// results that tasks after physics still need move into the instance's own pool. The post-physics stage (after the
	// probes are cast, on any worker) runs the rest with them. It knows nothing about scenes: the animation system and
	// tests (GraphTestHarness) drive it.
	class AnimationGraphInstance
	{
	public:
		// `resources` are the definition's resources, loaded, in its order (missing ones null; shorter: the rest missing).
		// `binding` is the definition's on the skeleton; null makes one.
		AnimationGraphInstance(Ref<const AnimationGraphDefinition> definition, Ref<const Skeleton> skeleton, std::span<const Ref<Asset>> resources = {},
			Ref<const AnimationGraphBinding> binding = nullptr);
		~AnimationGraphInstance();

		AnimationGraphInstance(const AnimationGraphInstance&) = delete;
		AnimationGraphInstance& operator=(const AnimationGraphInstance&) = delete;

		// False when a node type failed to instantiate or the binding is for another pair (the instance then does nothing:
		// updates register no tasks).
		bool IsValid() const { return m_Valid; }
		const AnimationGraphDefinition& GetDefinition() const { return *m_Definition; }
		const Ref<const AnimationGraphDefinition>& GetSharedDefinition() const { return m_Definition; }
		const Skeleton& GetSkeleton() const { return *m_Skeleton; }
		const AnimationGraphBinding& GetBinding() const { return *m_Binding; }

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

		// Root motion: the skeleton's setup while the animator applies root motion (clips then report their root's motion and
		// hold it out of their poses), null while it does not (the default). A setup made for another skeleton is ignored
		// (as null). The caller keeps it alive while the instance updates and its tasks execute (tasks read it).
		void SetRootMotion(const RootMotionSetup* setup);
		const RootMotionSetup* GetRootMotion() const { return m_Context.RootMotion; }

		// Updates the graph by deltaTime seconds at the animator's world transform: the task list and the event and probe
		// buffers start empty, the root node (initialized at the first update) updates its inputs. Returns the root's
		// result (its task, root motion and events).
		PoseNodeResult Update(float deltaTime, const AnimationTransform& worldTransform = AnimationTransform());
		// Runs the update's tasks that may run before physics, with `pool` (prepared here for the skeleton and the
		// definition's buffer count), which is free again when this returns. PostPhysicsPending: call
		// ExecutePostPhysicsTasks once physics has run and the probe results are in.
		PoseTaskStatus ExecutePrePhysicsTasks(PoseBufferPool& pool, std::span<JointPose> outPose);
		// Runs the tasks that wait for physics, with the instance's own pool, at the world transform physics left the
		// animator at. Runs every task when the pre-physics stage did not run; after a complete run, returns its status.
		PoseTaskStatus ExecutePostPhysicsTasks(const AnimationTransform& worldTransform, std::span<JointPose> outPose);
		bool IsPostPhysicsPending() const { return m_PostPhysicsPending; }
		// The pool the post-physics stage runs with (holding the results the waiting tasks read while it is pending).
		const PoseBufferPool& GetPostPhysicsPool() const { return m_PostPhysicsPool; }

		// The probes the update requested, and their results (misses until whoever casts them writes them).
		std::span<const GraphProbeRequest> GetProbeRequests() const { return m_Probes.GetRequests(); }
		std::span<GraphProbeResult> GetProbeResults() { return m_Probes.GetResults(); }
		const GraphProbeBuffer& GetProbes() const { return m_Probes; }
		// The poses nodes keep across updates (sized by the definition's GetCachedPoseCapacity when the instance is made).
		const CachedPoseStore& GetCachedPoses() const { return m_CachedPoses; }

		uint32_t GetUpdateID() const { return m_Context.UpdateID; }
		// Where the root pose node is: its sync track's time at its current time (the start before the first update, and for
		// an instance that cannot update).
		SyncTrackTime GetRootTime() const;
		// Where the first update starts the root pose node (the start by default): an instance made again for a hot reload
		// goes on from where the instance it replaces was (GetRootTime). Ignored once the instance has updated.
		void SetStartTime(const SyncTrackTime& time) { m_StartTime = time; }
		const PoseTaskList& GetTaskList() const { return m_Tasks; }
		const SampledEventBuffer& GetSampledEvents() const { return m_Events; }
		const PoseNodeResult& GetLastResult() const { return m_LastResult; }
		// The nodes the last update updated, in order.
		std::span<const GraphNodeIndex> GetActiveNodes() const { return m_ActiveNodes; }
		// The nodes that cannot do their work, in node order, as found when the instance was made (tools show them: a typo
		// in a graph would otherwise only show as a character in its rest pose).
		std::span<const AnimationGraphNodeProblem> GetProblems() const { return m_Problems; }
		GraphNode* GetNode(GraphNodeIndex index) const;

		// Debugging (AnimationGraphSnapshot): whether the instance keeps what debuggers read (off by default; set between
		// updates): the tasks' execution times (PoseTaskList::SetTimed) and the parameters as each update began
		// (GetUpdateParameters), copied at the start of Update into storage sized here.
		void SetDebugging(bool debugging);
		bool IsDebugging() const { return m_Debugging; }
		// The parameters as the latest update began while debugging (the current ones otherwise): a Trigger the update
		// consumed is still set here, so that a debugger shows what the update saw.
		std::span<const GraphParameterValue> GetUpdateParameters() const
		{
			return m_Debugging ? std::span<const GraphParameterValue>(m_UpdateParameters) : GetParameters();
		}
		// The value of a value node the latest update used, written to the member of its type (bools and triggers: Bool):
		// what it cached in the update, or for nodes that cache nothing (parameters, parameter and event conditions) what they
		// compute from the parameters GetUpdateParameters gives (while debugging, a trigger the update consumed reads set).
		// False for nodes that are no value nodes (pose, layer and bone mask outputs) or that the update did not use: reading
		// those would update them now. Reading changes nothing the next update sees.
		bool ReadNodeValue(GraphNodeIndex index, GraphParameterValue& outValue);
	private:
		void DestroyNodes();
		PoseTaskStageContext MakeStageContext(const AnimationTransform& worldTransform);
	private:
		Ref<const AnimationGraphDefinition> m_Definition;
		Ref<const Skeleton> m_Skeleton;
		Ref<const AnimationGraphBinding> m_Binding;
		std::vector<Ref<Asset>> m_Resources;
		std::byte* m_Memory = nullptr;
		std::vector<GraphNode*> m_Nodes;
		std::vector<GraphParameterValue> m_Parameters;
		std::vector<GraphParameterValue> m_UpdateParameters; // While debugging: m_Parameters as the latest update began
		bool m_Debugging = false;
		PoseTaskList m_Tasks;
		SampledEventBuffer m_Events;
		GraphProbeBuffer m_Probes;
		PoseBufferPool m_PostPhysicsPool;
		CachedPoseStore m_CachedPoses;
		std::vector<GraphNodeIndex> m_ActiveNodes;
		std::vector<AnimationGraphNodeProblem> m_Problems;
		GraphContext m_Context;
		PoseNodeResult m_LastResult;
		SyncTrackTime m_StartTime;
		bool m_PrePhysicsRan = false;
		bool m_PostPhysicsPending = false;
		bool m_Valid = false;
	};

}
