// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/TaskSystem/Tasks/Animation_Task_CachedPose.h,
// Code/Engine/Animation/TaskSystem/Animation_TaskPosePool.h
#pragma once

#include "Strata/Animation/Graph/GraphContext.h"
#include "Strata/Animation/Graph/PoseTask.h"

#include <cstdint>
#include <vector>

namespace Strata
{

	// Poses an instance keeps across updates (Esoterica's cached pose buffers): a transition interrupted mid-blend freezes
	// its source's last pose in one and blends from it afterwards. A node creates a cached pose when it needs one
	// (GraphContext::CachedPoses: Create), registers a CachedPoseWriteTask to copy a pose into it and CachedPoseReadTasks to
	// read it in later updates, and destroys it when it is done (at the latest when it shuts down). Each instance has its
	// own store, sized when it is made by the definition's bound (the MaxCachedPoses of its node types): creating never
	// allocates, and creations past the bound are refused (c_NoCachedPose) and counted. Destroying is deferred to the next
	// update (ReleaseDestroyed), as Esoterica's is: tasks registered in the update that destroys a cached pose may still read
	// it (a transition that freezes a chain holding an older cached pose reads that pose once more to write its own). Tasks
	// reach the store through PoseTaskExecution::GetCachedPose; an animator's tasks run in one job at a time, so the store
	// needs no lock.
	class CachedPoseStore
	{
	public:
		static constexpr uint32_t c_MaxCachedPoses = 64;

		// Makes room for `capacity` (at most c_MaxCachedPoses) poses of `jointCount` joints; every cached pose is destroyed.
		void Prepare(uint32_t jointCount, uint32_t capacity);

		// A new cached pose without a pose (Unset), or c_NoCachedPose when the store is full.
		CachedPoseID Create();
		// Frees a cached pose at the next ReleaseDestroyed (nothing for one that is not in use); until then it keeps its pose
		// and its place.
		void Destroy(CachedPoseID id);
		// Frees the destroyed cached poses; the instance calls it when an update begins (the last update's tasks have run).
		void ReleaseDestroyed();
		// A cached pose in use (destroyed ones included until released), or null.
		PoseBuffer* Get(CachedPoseID id);
		const PoseBuffer* Get(CachedPoseID id) const;

		uint32_t GetJointCount() const { return m_JointCount; }
		uint32_t GetCapacity() const { return static_cast<uint32_t>(m_Buffers.size()); }
		// The cached poses that hold a place (destroyed ones included until released).
		uint32_t GetInUseCount() const { return m_InUseCount; }
		uint32_t GetRefusedCount() const { return m_Refused; }
	private:
		enum class Slot : uint8_t
		{
			Free = 0,
			InUse,
			Destroyed // Freed at the next ReleaseDestroyed
		};

		std::vector<JointPose> m_Storage;
		std::vector<PoseBuffer> m_Buffers;
		std::vector<Slot> m_Slots;
		uint32_t m_JointCount = 0;
		uint32_t m_InUseCount = 0;
		uint32_t m_Refused = 0;
	};

	// Copies its dependency's pose (0) into a cached pose and passes the pose on as its result. Without the cached pose (not
	// created, destroyed, or refused) it only passes the pose on.
	struct CachedPoseWriteTask
	{
		static constexpr const char* c_Name = "CachedPoseWrite";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;

		CachedPoseID Cache = c_NoCachedPose;

		static bool Execute(const CachedPoseWriteTask& task, PoseTaskExecution& execution);
	};

	// A new pose: the cached pose as it was last written (by a task that ran before it), or no pose (Unset: the rest pose,
	// or the zero pose beside an additive) when it has none or does not exist.
	struct CachedPoseReadTask
	{
		static constexpr const char* c_Name = "CachedPoseRead";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;

		CachedPoseID Cache = c_NoCachedPose;

		static bool Execute(const CachedPoseReadTask& task, PoseTaskExecution& execution);
	};

}
