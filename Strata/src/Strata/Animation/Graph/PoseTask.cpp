// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/TaskSystem/Animation_PoseTask.h
#include "stpch.h"
#include "Strata/Animation/Graph/PoseTask.h"

#include "Strata/Animation/AnimationBlender.h"
#include "Strata/Animation/Graph/CachedPose.h"
#include "Strata/Animation/Skeleton.h"

#include <algorithm>
#include <chrono>

namespace Strata
{

	namespace
	{

		void WriteRestPose(const Skeleton& skeleton, std::span<JointPose> outPose)
		{
			const std::vector<JointPose>& rest = skeleton.GetRestPose();
			const size_t count = std::min(rest.size(), outPose.size());
			std::copy_n(rest.begin(), count, outPose.begin());
		}

	}

	void PoseBufferPool::Prepare(uint32_t jointCount, uint32_t bufferCount)
	{
		bufferCount = std::min(bufferCount, c_MaxBuffers);
		const size_t needed = static_cast<size_t>(jointCount) * bufferCount;
		if (m_Storage.size() < needed)
			m_Storage.resize(needed);
		m_Buffers.resize(bufferCount);
		m_InUse.assign(bufferCount, 0);
		for (uint32_t index = 0; index < bufferCount; index++)
			m_Buffers[index] = PoseBuffer { std::span<JointPose>(m_Storage.data() + static_cast<size_t>(index) * jointCount, jointCount), PoseState::Unset };
		m_JointCount = jointCount;
		m_InUseCount = 0;
		m_PeakInUseCount = 0;
	}

	int16_t PoseBufferPool::Acquire()
	{
		for (size_t index = 0; index < m_InUse.size(); index++)
		{
			if (!m_InUse[index])
			{
				m_InUse[index] = 1;
				m_Buffers[index].State = PoseState::Unset;
				m_InUseCount++;
				m_PeakInUseCount = std::max(m_PeakInUseCount, m_InUseCount);
				return static_cast<int16_t>(index);
			}
		}
		return -1;
	}

	void PoseBufferPool::Release(int16_t index)
	{
		if (index < 0 || static_cast<size_t>(index) >= m_InUse.size() || !m_InUse[static_cast<size_t>(index)])
			return;
		m_InUse[static_cast<size_t>(index)] = 0;
		m_InUseCount--;
	}

	void PoseBufferPool::ReleaseAll()
	{
		std::fill(m_InUse.begin(), m_InUse.end(), uint8_t(0));
		m_InUseCount = 0;
	}

	PoseBuffer* PoseBufferPool::Get(int16_t index)
	{
		if (index < 0 || static_cast<size_t>(index) >= m_Buffers.size())
			return nullptr;
		return &m_Buffers[static_cast<size_t>(index)];
	}

	const PoseBuffer* PoseBufferPool::Get(int16_t index) const
	{
		if (index < 0 || static_cast<size_t>(index) >= m_Buffers.size())
			return nullptr;
		return &m_Buffers[static_cast<size_t>(index)];
	}

	GraphNodeIndex PoseTaskExecution::GetNode() const
	{
		return m_Task.Node;
	}

	PoseBuffer* PoseTaskExecution::GetCachedPose(CachedPoseID id) const
	{
		return m_Context.CachedPoses ? m_Context.CachedPoses->Get(id) : nullptr;
	}

	uint32_t PoseTaskExecution::GetDependencyCount() const
	{
		return m_Task.DependencyCount;
	}

	PoseTask* PoseTaskExecution::GetDependency(uint32_t dependency) const
	{
		if (dependency >= m_Task.DependencyCount)
			return nullptr;
		PoseTask& task = m_List.m_Tasks[static_cast<size_t>(m_Task.Dependencies[dependency])];
		return task.Complete && task.Buffer >= 0 ? &task : nullptr;
	}

	PoseBuffer* PoseTaskExecution::GetNewPoseBuffer()
	{
		if (m_Task.Buffer >= 0)
			return m_Pool.Get(m_Task.Buffer);
		m_Task.Buffer = m_Pool.Acquire();
		return m_Pool.Get(m_Task.Buffer);
	}

	PoseBuffer* PoseTaskExecution::TransferDependencyPoseBuffer(uint32_t dependency)
	{
		PoseTask* source = GetDependency(dependency);
		if (!source || m_Task.Buffer >= 0)
			return nullptr;
		m_Task.Buffer = source->Buffer;
		source->Buffer = -1;
		return m_Pool.Get(m_Task.Buffer);
	}

	const PoseBuffer* PoseTaskExecution::AccessDependencyPoseBuffer(uint32_t dependency) const
	{
		const PoseTask* source = GetDependency(dependency);
		return source ? m_Pool.Get(source->Buffer) : nullptr;
	}

	void PoseTaskExecution::ReleaseDependencyPoseBuffer(uint32_t dependency)
	{
		if (PoseTask* source = GetDependency(dependency))
		{
			m_Pool.Release(source->Buffer);
			source->Buffer = -1;
		}
	}

	PoseBuffer* PoseTaskExecution::GetTemporaryPoseBuffer(int16_t& outIndex)
	{
		outIndex = m_Pool.Acquire();
		return m_Pool.Get(outIndex);
	}

	void PoseTaskExecution::ReleaseTemporaryPoseBuffer(int16_t index)
	{
		if (index != m_Task.Buffer)
			m_Pool.Release(index);
	}

	void PoseTaskList::SetCapacity(uint32_t capacity)
	{
		m_Tasks.assign(std::min(capacity, c_MaxTasks), PoseTask());
		if (m_Timed)
			m_Microseconds.assign(m_Tasks.size(), 0.0f);
		Reset();
	}

	void PoseTaskList::SetTimed(bool timed)
	{
		m_Timed = timed;
		if (timed)
			m_Microseconds.assign(m_Tasks.size(), 0.0f);
		else
			m_Microseconds = std::vector<float>();
	}

	void PoseTaskList::Reset()
	{
		m_Count = 0;
		m_Refused = 0;
		m_HasPostPhysics = false;
		m_Finished = false;
	}

	void PoseTaskList::Rollback(const Marker& marker)
	{
		if (marker.Refused < m_Refused)
			m_Refused = marker.Refused;
		if (marker.Count >= m_Count)
			return;
		m_Count = marker.Count;
		m_HasPostPhysics = false;
		for (uint32_t index = 0; index < m_Count; index++)
		{
			if (m_Tasks[index].Stage == PoseTaskStage::PostPhysics)
				m_HasPostPhysics = true;
		}
	}

	PoseTask* PoseTaskList::Add(GraphNodeIndex node, const char* name, PoseTaskStage stage, std::initializer_list<PoseTaskIndex> dependencies)
	{
		bool valid = m_Count < m_Tasks.size() && dependencies.size() <= PoseTask::c_MaxDependencies;
		for (PoseTaskIndex dependency : dependencies)
		{
			// Dependencies come first; a task that must run before physics cannot wait for one that runs after it.
			if (!valid || dependency < 0 || static_cast<uint32_t>(dependency) >= m_Count
				|| (stage == PoseTaskStage::PrePhysics && m_Tasks[static_cast<size_t>(dependency)].Stage == PoseTaskStage::PostPhysics))
			{
				valid = false;
				break;
			}
		}
		if (!valid)
		{
			m_Refused++;
			return nullptr;
		}

		if (m_Timed)
			m_Microseconds[m_Count] = 0.0f;
		PoseTask& task = m_Tasks[m_Count++];
		task = PoseTask();
		task.Name = name;
		task.Stage = stage;
		task.Node = node;
		task.DependencyCount = static_cast<uint8_t>(dependencies.size());
		std::copy(dependencies.begin(), dependencies.end(), task.Dependencies.begin());
		if (stage == PoseTaskStage::PostPhysics)
			m_HasPostPhysics = true;
		return &task;
	}

	PoseTaskStatus PoseTaskList::Fail(PoseBufferPool& pool, const Skeleton& skeleton, std::span<JointPose> outPose)
	{
		WriteRestPose(skeleton, outPose);
		for (uint32_t index = 0; index < m_Count; index++)
			m_Tasks[index].Buffer = -1;
		pool.ReleaseAll();
		m_Finished = true;
		m_FinishedStatus = PoseTaskStatus::Failed;
		return PoseTaskStatus::Failed;
	}

	void PoseTaskList::MovePendingResults(PoseBufferPool& from, PoseBufferPool& to)
	{
		to.Prepare(from.GetJointCount(), from.GetCapacity());
		for (uint32_t index = 0; index < m_Count; index++)
		{
			PoseTask& task = m_Tasks[index];
			const PoseBuffer* source = task.Buffer >= 0 ? from.Get(task.Buffer) : nullptr;
			if (!source)
				continue;
			// `to` has as many buffers as `from`, so every held result finds one.
			const int16_t moved = to.Acquire();
			PoseBuffer* target = to.Get(moved);
			if (!target)
			{
				task.Buffer = -1;
				continue;
			}
			std::copy(source->Joints.begin(), source->Joints.end(), target->Joints.begin());
			target->State = source->State;
			task.Buffer = moved;
		}
		from.ReleaseAll();
	}

	PoseTaskStatus PoseTaskList::Execute(PoseTaskStage stage, PoseBufferPool& pool, const PoseTaskStageContext& context, std::span<JointPose> outPose)
	{
		if (!context.AnimatedSkeleton)
			return PoseTaskStatus::Failed;
		const Skeleton& skeleton = *context.AnimatedSkeleton;
		// Once the last task ran (or the run failed) the pose is written: later stages have nothing to do.
		if (m_Finished)
			return m_FinishedStatus;
		if (outPose.size() != skeleton.GetJointCount() || pool.GetJointCount() != skeleton.GetJointCount())
			return Fail(pool, skeleton, outPose);
		if (m_Count == 0)
		{
			WriteRestPose(skeleton, outPose);
			m_Finished = true;
			m_FinishedStatus = PoseTaskStatus::Complete;
			return PoseTaskStatus::Complete;
		}

		for (uint32_t index = 0; index < m_Count; index++)
		{
			PoseTask& task = m_Tasks[index];
			if (task.Complete)
				continue;
			if (stage != PoseTaskStage::PostPhysics && task.Stage == PoseTaskStage::PostPhysics)
				continue;
			bool ready = true;
			for (uint32_t dependency = 0; dependency < task.DependencyCount; dependency++)
				ready = ready && m_Tasks[static_cast<size_t>(task.Dependencies[dependency])].Complete;
			if (!ready)
			{
				// Before physics a task waits for its post-physics dependencies; after physics everything must run.
				if (stage == PoseTaskStage::PostPhysics)
					return Fail(pool, skeleton, outPose);
				continue;
			}

			PoseTaskExecution execution(*this, task, pool, context, stage);
			if (m_Timed)
			{
				const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
				const bool executed = task.Execute && task.Execute(task.Payload.data(), execution);
				m_Microseconds[index] = std::chrono::duration<float, std::micro>(std::chrono::steady_clock::now() - start).count();
				if (!executed || task.Buffer < 0)
					return Fail(pool, skeleton, outPose);
			}
			else if (!task.Execute || !task.Execute(task.Payload.data(), execution) || task.Buffer < 0)
				return Fail(pool, skeleton, outPose);
			task.Complete = true;
			task.ActualStage = stage;
		}

		PoseTask& last = m_Tasks[m_Count - 1];
		if (!last.Complete)
			return stage == PoseTaskStage::PostPhysics ? Fail(pool, skeleton, outPose) : PoseTaskStatus::PostPhysicsPending;
		const PoseBuffer* result = pool.Get(last.Buffer);
		if (!result || result->Joints.size() != outPose.size())
			return Fail(pool, skeleton, outPose);
		if (!IsPoseSet(result->State))
			WriteRestPose(skeleton, outPose);
		else if (IsAdditivePose(result->State))
			AnimationBlender::ApplyAdditiveToReferencePose(skeleton.GetRestPose(), result->Joints, 1.0f, nullptr, outPose);
		else
			std::copy(result->Joints.begin(), result->Joints.end(), outPose.begin());
		for (uint32_t index = 0; index < m_Count; index++)
			m_Tasks[index].Buffer = -1;
		pool.ReleaseAll();
		m_Finished = true;
		m_FinishedStatus = PoseTaskStatus::Complete;
		return PoseTaskStatus::Complete;
	}

}
