// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/TaskSystem/Animation_PoseTask.h
#pragma once

#include "Strata/Animation/AnimationTypes.h"
#include "Strata/Animation/Graph/AnimationGraphTypes.h"
#include "Strata/Animation/Graph/GraphContext.h"
#include "Strata/Animation/Graph/SampledEvents.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <span>
#include <type_traits>
#include <vector>

namespace Strata
{

	class AnimationGraphBinding;
	class Skeleton;

	using PoseTaskIndex = int16_t;
	constexpr PoseTaskIndex c_NoPoseTask = -1;

	// When a pose task may run: Any (in the first stage that reaches it), only before physics, or only after it (IK on what
	// physics moved).
	enum class PoseTaskStage : uint8_t
	{
		Any = 0,
		PrePhysics,
		PostPhysics
	};

	// What a pose buffer holds.
	enum class PoseState : uint8_t
	{
		Unset = 0,
		Pose,      // A pose (joint transforms relative to their parents)
		Reference, // The skeleton's rest pose
		Zero,      // Identity transforms (an additive that adds nothing)
		Additive   // Differences to add to a pose (AnimationBlender)
	};

	// Whether a buffer in this state holds a pose (not Unset), and whether that pose is an additive one (Zero or Additive).
	constexpr bool IsPoseSet(PoseState state) { return state != PoseState::Unset; }
	constexpr bool IsAdditivePose(PoseState state) { return state == PoseState::Zero || state == PoseState::Additive; }

	// One pose of the pool: a transform per joint of the skeleton.
	struct PoseBuffer
	{
		std::span<JointPose> Joints;
		PoseState State = PoseState::Unset;
	};

	// Scratch poses for executing an instance's tasks. A worker's pool serves one instance's pre-physics stage at a time
	// and is free again when the stage returns (results that wait for physics move into the instance's own pool);
	// Prepare sizes it before a stage and allocates only when it grows.
	class PoseBufferPool
	{
	public:
		static constexpr uint32_t c_MaxBuffers = 64;

		// Makes `bufferCount` (at most c_MaxBuffers) poses of `jointCount` joints available, all released.
		void Prepare(uint32_t jointCount, uint32_t bufferCount);

		// A free buffer's index, or -1 when every buffer is taken.
		int16_t Acquire();
		void Release(int16_t index);
		void ReleaseAll();
		PoseBuffer* Get(int16_t index);
		const PoseBuffer* Get(int16_t index) const;

		uint32_t GetJointCount() const { return m_JointCount; }
		uint32_t GetCapacity() const { return static_cast<uint32_t>(m_Buffers.size()); }
		uint32_t GetInUseCount() const { return m_InUseCount; }
		// The most buffers taken at once since Prepare.
		uint32_t GetPeakInUseCount() const { return m_PeakInUseCount; }
	private:
		std::vector<JointPose> m_Storage;
		std::vector<PoseBuffer> m_Buffers;
		std::vector<uint8_t> m_InUse;
		uint32_t m_JointCount = 0;
		uint32_t m_InUseCount = 0;
		uint32_t m_PeakInUseCount = 0;
	};

	class PoseTaskList;
	struct PoseTask;

	// What tasks of a stage see of the world: the skeleton and the graph's binding to it (its bone masks), the update's time
	// step, the animator's world transform with its uniform scale (before physics the one the update ran with; after physics
	// where the frame draws it, after physics moved it) and its inverse, and after physics the results of the update's probe requests (GraphProbeBuffer), by the index the
	// request returned.
	struct PoseTaskStageContext
	{
		const Skeleton* AnimatedSkeleton = nullptr;
		const AnimationGraphBinding* Binding = nullptr;
		float DeltaTime = 0.0f;
		AnimationTransform WorldTransform;
		AnimationTransform WorldTransformInverse;
		std::span<const GraphProbeResult> ProbeResults;
		// The instance's cached poses (CachedPoseWriteTask and CachedPoseReadTask), or null.
		CachedPoseStore* CachedPoses = nullptr;
	};

	// What a task sees while it executes: its dependencies' results, new buffers from the pool, the stage's context. The
	// helpers are Esoterica's PoseTask protected functions.
	class PoseTaskExecution
	{
	public:
		const Skeleton& GetSkeleton() const { return *m_Context.AnimatedSkeleton; }
		// The graph's binding to the skeleton (bone masks), or null where tasks run without a graph.
		const AnimationGraphBinding* GetBinding() const { return m_Context.Binding; }
		float GetDeltaTime() const { return m_Context.DeltaTime; }
		const AnimationTransform& GetWorldTransform() const { return m_Context.WorldTransform; }
		const AnimationTransform& GetWorldTransformInverse() const { return m_Context.WorldTransformInverse; }
		// A probe's result (after physics), or null for an index the update did not request (c_NoGraphProbe).
		const GraphProbeResult* GetProbeResult(GraphProbeIndex probe) const
		{
			if (probe < 0 || static_cast<size_t>(probe) >= m_Context.ProbeResults.size())
				return nullptr;
			return &m_Context.ProbeResults[static_cast<size_t>(probe)];
		}
		// A cached pose of the instance (Graph/CachedPose.h), or null for one not in use.
		PoseBuffer* GetCachedPose(CachedPoseID id) const;
		PoseTaskStage GetStage() const { return m_Stage; }
		GraphNodeIndex GetNode() const;
		uint32_t GetDependencyCount() const;

		// A new buffer as the task's result; null when the pool is exhausted (the task then fails).
		PoseBuffer* GetNewPoseBuffer();
		// Takes over a dependency's result as the task's result (no copy); null for an invalid dependency.
		PoseBuffer* TransferDependencyPoseBuffer(uint32_t dependency);
		// A dependency's result, to read; null for an invalid dependency.
		const PoseBuffer* AccessDependencyPoseBuffer(uint32_t dependency) const;
		// Gives a dependency's result back to the pool (after reading it).
		void ReleaseDependencyPoseBuffer(uint32_t dependency);
		// A working buffer the task releases before it returns; null when the pool is exhausted.
		PoseBuffer* GetTemporaryPoseBuffer(int16_t& outIndex);
		void ReleaseTemporaryPoseBuffer(int16_t index);
	private:
		friend class PoseTaskList;
		PoseTaskExecution(PoseTaskList& list, PoseTask& task, PoseBufferPool& pool, const PoseTaskStageContext& context, PoseTaskStage stage)
			: m_List(list), m_Task(task), m_Pool(pool), m_Context(context), m_Stage(stage)
		{
		}
		PoseTask* GetDependency(uint32_t dependency) const;
	private:
		PoseTaskList& m_List;
		PoseTask& m_Task;
		PoseBufferPool& m_Pool;
		const PoseTaskStageContext& m_Context;
		PoseTaskStage m_Stage = PoseTaskStage::Any;
	};

	// A recorded pose task: a plain record (no heap, no virtual calls) whose payload is a trivially copyable task struct
	// and whose Execute function runs it. Registering a task struct T needs:
	//   static constexpr const char* c_Name;          // For debugging views
	//   static constexpr PoseTaskStage c_Stage;
	//   static bool Execute(const T& task, PoseTaskExecution& execution); // Leaves a result buffer; false on failure
	struct PoseTask
	{
		static constexpr uint32_t c_MaxDependencies = 4;
		static constexpr uint32_t c_MaxPayloadSize = 96;
		using ExecuteFunction = bool (*)(const void* payload, PoseTaskExecution& execution);

		ExecuteFunction Execute = nullptr;
		const char* Name = "";
		PoseTaskStage Stage = PoseTaskStage::Any;
		PoseTaskStage ActualStage = PoseTaskStage::Any; // The stage it ran in
		GraphNodeIndex Node = c_NoGraphNode;            // The node that registered it
		uint8_t DependencyCount = 0;
		bool Complete = false;
		int16_t Buffer = -1; // Its result in the pool, until a dependent takes it over or releases it
		std::array<PoseTaskIndex, c_MaxDependencies> Dependencies {};
		alignas(16) std::array<std::byte, c_MaxPayloadSize> Payload {};

		template<typename T>
		const T& GetPayload() const { return *reinterpret_cast<const T*>(Payload.data()); }
	};

	enum class PoseTaskStatus : uint8_t
	{
		Complete = 0,       // The final pose is written
		PostPhysicsPending, // Tasks wait for the post-physics stage (the results they read wait in a pool: MovePendingResults)
		Failed              // A task could not run (exhausted pool, failed task): the rest pose is written
	};

	// The pose tasks an instance's nodes registered in one update, in registration order (dependencies come first, so the
	// order executes them). The capacity is fixed when the instance is made (the definition's bound): registering never
	// allocates, and registrations past it, or with invalid dependencies, are refused (c_NoPoseTask) and counted. The
	// last registered task's result is the update's pose.
	class PoseTaskList
	{
	public:
		static constexpr uint32_t c_MaxTasks = 255;

		PoseTaskList() = default;
		explicit PoseTaskList(uint32_t capacity) { SetCapacity(capacity); }

		// Allocates room for `capacity` tasks (at most c_MaxTasks); clears the list.
		void SetCapacity(uint32_t capacity);
		void Reset();

		template<typename T>
		PoseTaskIndex Register(GraphNodeIndex node, const T& task, std::initializer_list<PoseTaskIndex> dependencies = {})
		{
			static_assert(std::is_trivially_copyable_v<T>, "Pose task structs are plain data");
			static_assert(sizeof(T) <= PoseTask::c_MaxPayloadSize && alignof(T) <= 16, "Pose task structs fit PoseTask::Payload");
			PoseTask* record = Add(node, T::c_Name, T::c_Stage, dependencies);
			if (!record)
				return c_NoPoseTask;
			record->Execute = [](const void* payload, PoseTaskExecution& execution) { return T::Execute(*static_cast<const T*>(payload), execution); };
			std::memcpy(record->Payload.data(), &task, sizeof(T));
			return static_cast<PoseTaskIndex>(m_Count - 1);
		}

		uint32_t GetCount() const { return m_Count; }
		uint32_t GetCapacity() const { return static_cast<uint32_t>(m_Tasks.size()); }
		uint32_t GetRefusedCount() const { return m_Refused; }
		// Where the list stands, and dropping what was registered after (Esoterica's GetCurrentTaskIndexMarker and
		// RollbackToTaskIndexMarker: a layer that turned out to be off): the tasks after the marker go, and so do the
		// refusals counted after it (they asked for room the dropped tasks no longer take). Only while the update records
		// tasks, before they execute; tasks registered later may depend only on the ones kept.
		struct Marker
		{
			uint32_t Count = 0;
			uint32_t Refused = 0;
		};
		Marker GetMarker() const { return Marker { m_Count, m_Refused }; }
		void Rollback(const Marker& marker);
		const PoseTask& GetTask(PoseTaskIndex index) const { return m_Tasks[static_cast<size_t>(index)]; }
		bool HasPostPhysicsTasks() const { return m_HasPostPhysics; }
		// Whether Execute measures how long each task takes: for debuggers (Esoterica's task execution times), off by
		// default, so that lists nobody watches read no clock. Turning it on allocates the times once.
		void SetTimed(bool timed);
		bool IsTimed() const { return m_Timed; }
		// How long a task's Execute took in its stage, in microseconds (0 while not timed, or for a task that did not run).
		float GetTaskMicroseconds(PoseTaskIndex index) const
		{
			return m_Timed && index >= 0 && static_cast<size_t>(index) < m_Microseconds.size() ? m_Microseconds[static_cast<size_t>(index)] : 0.0f;
		}

		// Runs the tasks the stage may run, in order, with buffers from `pool` (prepared for the skeleton). PrePhysics runs
		// every task of stage Any or PrePhysics whose dependencies are complete; PostPhysics runs the rest. When the last
		// task completes, its pose is written to outPose and the pool released: no pose (Unset) is the rest pose, an
		// additive one is added onto the rest pose (as Esoterica's graphs end). No tasks: the rest pose.
		PoseTaskStatus Execute(PoseTaskStage stage, PoseBufferPool& pool, const PoseTaskStageContext& context, std::span<JointPose> outPose);
		// Moves the results completed tasks still hold from `from` into `to` (prepared here with as many buffers), and
		// releases `from`: after a pre-physics stage that left tasks pending, so that the worker's pool serves other
		// instances while this one waits for physics. The post-physics stage then executes with `to`.
		void MovePendingResults(PoseBufferPool& from, PoseBufferPool& to);
	private:
		PoseTask* Add(GraphNodeIndex node, const char* name, PoseTaskStage stage, std::initializer_list<PoseTaskIndex> dependencies);
		PoseTaskStatus Fail(PoseBufferPool& pool, const Skeleton& skeleton, std::span<JointPose> outPose);
	private:
		friend class PoseTaskExecution;
		std::vector<PoseTask> m_Tasks;
		std::vector<float> m_Microseconds; // Per task, while timed
		uint32_t m_Count = 0;
		uint32_t m_Refused = 0;
		bool m_HasPostPhysics = false;
		bool m_Timed = false;
		bool m_Finished = false;
		PoseTaskStatus m_FinishedStatus = PoseTaskStatus::Complete;
	};

}
