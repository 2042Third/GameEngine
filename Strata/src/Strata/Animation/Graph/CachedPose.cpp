// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/TaskSystem/Tasks/Animation_Task_CachedPose.cpp,
// Code/Engine/Animation/TaskSystem/Animation_TaskPosePool.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/CachedPose.h"

#include <algorithm>

namespace Strata
{

	void CachedPoseStore::Prepare(uint32_t jointCount, uint32_t capacity)
	{
		capacity = std::min(capacity, c_MaxCachedPoses);
		m_Storage.assign(static_cast<size_t>(jointCount) * capacity, JointPose());
		m_Buffers.resize(capacity);
		m_Slots.assign(capacity, Slot::Free);
		for (uint32_t index = 0; index < capacity; index++)
			m_Buffers[index] = PoseBuffer { std::span<JointPose>(m_Storage.data() + static_cast<size_t>(index) * jointCount, jointCount), PoseState::Unset };
		m_JointCount = jointCount;
		m_InUseCount = 0;
		m_Refused = 0;
	}

	CachedPoseID CachedPoseStore::Create()
	{
		for (size_t index = 0; index < m_Slots.size(); index++)
		{
			if (m_Slots[index] == Slot::Free)
			{
				m_Slots[index] = Slot::InUse;
				m_Buffers[index].State = PoseState::Unset;
				m_InUseCount++;
				return static_cast<CachedPoseID>(index);
			}
		}
		m_Refused++;
		return c_NoCachedPose;
	}

	void CachedPoseStore::Destroy(CachedPoseID id)
	{
		if (id < 0 || static_cast<size_t>(id) >= m_Slots.size() || m_Slots[static_cast<size_t>(id)] != Slot::InUse)
			return;
		m_Slots[static_cast<size_t>(id)] = Slot::Destroyed;
	}

	void CachedPoseStore::ReleaseDestroyed()
	{
		for (size_t index = 0; index < m_Slots.size(); index++)
		{
			if (m_Slots[index] != Slot::Destroyed)
				continue;
			m_Slots[index] = Slot::Free;
			m_Buffers[index].State = PoseState::Unset;
			m_InUseCount--;
		}
	}

	PoseBuffer* CachedPoseStore::Get(CachedPoseID id)
	{
		if (id < 0 || static_cast<size_t>(id) >= m_Slots.size() || m_Slots[static_cast<size_t>(id)] == Slot::Free)
			return nullptr;
		return &m_Buffers[static_cast<size_t>(id)];
	}

	const PoseBuffer* CachedPoseStore::Get(CachedPoseID id) const
	{
		if (id < 0 || static_cast<size_t>(id) >= m_Slots.size() || m_Slots[static_cast<size_t>(id)] == Slot::Free)
			return nullptr;
		return &m_Buffers[static_cast<size_t>(id)];
	}

	bool CachedPoseWriteTask::Execute(const CachedPoseWriteTask& task, PoseTaskExecution& execution)
	{
		const PoseBuffer* pose = execution.TransferDependencyPoseBuffer(0);
		if (!pose)
			return false;
		PoseBuffer* cached = execution.GetCachedPose(task.Cache);
		if (cached && cached->Joints.size() == pose->Joints.size())
		{
			std::copy(pose->Joints.begin(), pose->Joints.end(), cached->Joints.begin());
			cached->State = pose->State;
		}
		return true;
	}

	bool CachedPoseReadTask::Execute(const CachedPoseReadTask& task, PoseTaskExecution& execution)
	{
		PoseBuffer* buffer = execution.GetNewPoseBuffer();
		if (!buffer)
			return false;
		const PoseBuffer* cached = execution.GetCachedPose(task.Cache);
		if (cached && IsPoseSet(cached->State) && cached->Joints.size() == buffer->Joints.size())
		{
			std::copy(cached->Joints.begin(), cached->Joints.end(), buffer->Joints.begin());
			buffer->State = cached->State;
		}
		else
		{
			buffer->State = PoseState::Unset;
		}
		return true;
	}

}
