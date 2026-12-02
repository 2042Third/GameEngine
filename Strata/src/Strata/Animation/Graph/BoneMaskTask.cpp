// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/TaskSystem/Animation_BoneMaskTask.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/BoneMaskTask.h"

#include "Strata/Animation/Graph/AnimationGraphBinding.h"

#include <algorithm>
#include <cmath>

namespace Strata
{

	namespace
	{

		// Esoterica's Math::Epsilon: blend weights this close to 0 or 1 count as 0 or 1.
		constexpr float c_WeightEpsilon = 1.0e-6f;

		bool IsUnitWeight(float weight)
		{
			return std::isfinite(weight) && weight >= 0.0f && weight <= 1.0f;
		}

	}

	bool BoneMaskTask::IsValid() const
	{
		switch (TaskType)
		{
			case Type::Mask: return MaskIndex != 0xFF && Source == c_NoTask && Target == c_NoTask;
			case Type::GenerateMask: return Source == c_NoTask && Target == c_NoTask && IsUnitWeight(Weight);
			case Type::Scale: return Source != c_NoTask && Target == c_NoTask && IsUnitWeight(Weight);
			case Type::Combine: return Source != c_NoTask && Target != c_NoTask && Weight == -1.0f;
			case Type::Blend: return Source != c_NoTask && Target != c_NoTask && IsUnitWeight(Weight);
		}
		return false;
	}

	BoneMaskTaskList::BoneMaskTaskList(const BoneMaskTask& task)
	{
		m_Tasks[0] = task;
		m_Count = 1;
	}

	const BoneMaskTaskList& BoneMaskTaskList::GetDefault()
	{
		static const BoneMaskTaskList s_Default(BoneMaskTask::MakeGenerated(1.0f));
		return s_Default;
	}

	bool BoneMaskTaskList::IsValid() const
	{
		for (uint32_t index = 0; index < m_Count; index++)
		{
			const BoneMaskTask& task = m_Tasks[index];
			if (!task.IsValid())
				return false;
			// Operands come before the task that reads them, so the list runs in order.
			const int32_t self = static_cast<int32_t>(index);
			if ((task.Source != BoneMaskTask::c_NoTask && task.Source >= self) || (task.Target != BoneMaskTask::c_NoTask && task.Target >= self))
				return false;
			if (task.Source < BoneMaskTask::c_NoTask || task.Target < BoneMaskTask::c_NoTask)
				return false;
		}
		return true;
	}

	bool BoneMaskTaskList::Add(const BoneMaskTask& task)
	{
		if (m_Count >= c_MaxTasks)
			return false;
		m_Tasks[m_Count++] = task;
		return true;
	}

	int8_t BoneMaskTaskList::Append(const BoneMaskTaskList& list)
	{
		const int8_t offset = static_cast<int8_t>(m_Count);
		for (uint32_t index = 0; index < list.m_Count; index++)
		{
			BoneMaskTask task = list.m_Tasks[index];
			if (task.Source != BoneMaskTask::c_NoTask)
				task.Source = static_cast<int8_t>(task.Source + offset);
			if (task.Target != BoneMaskTask::c_NoTask)
				task.Target = static_cast<int8_t>(task.Target + offset);
			m_Tasks[m_Count++] = task;
		}
		return GetLastTaskIndex();
	}

	bool BoneMaskTaskList::BlendTo(const BoneMaskTaskList& target, float blendWeight)
	{
		// Esoterica asserts on these; lists come from graphs, so they are refused instead. Empty lists weigh every joint fully.
		const BoneMaskTaskList& resolvedTarget = target.HasTasks() ? target : GetDefault();
		BoneMaskTaskList result = HasTasks() ? *this : GetDefault();
		if (!IsUnitWeight(blendWeight) || result.m_Count + resolvedTarget.m_Count + 1 > c_MaxTasks)
			return false;
		const int8_t source = result.GetLastTaskIndex();
		const int8_t appended = result.Append(resolvedTarget);
		result.Add(BoneMaskTask::MakeBlend(source, appended, blendWeight));
		*this = result;
		return true;
	}

	bool BoneMaskTaskList::CombineWith(const BoneMaskTaskList& other)
	{
		const BoneMaskTaskList& resolvedOther = other.HasTasks() ? other : GetDefault();
		BoneMaskTaskList result = HasTasks() ? *this : GetDefault();
		if (result.m_Count + resolvedOther.m_Count + 1 > c_MaxTasks)
			return false;
		const int8_t source = result.GetLastTaskIndex();
		const int8_t appended = result.Append(resolvedOther);
		result.Add(BoneMaskTask::MakeCombine(source, appended));
		*this = result;
		return true;
	}

	bool BoneMaskTaskList::SetToBlendBetween(const BoneMaskTaskList& source, const BoneMaskTaskList& target, float blendWeight)
	{
		if (!IsUnitWeight(blendWeight) || &source == this || &target == this)
			return false;
		if (blendWeight == 0.0f)
		{
			*this = source;
			return true;
		}
		if (blendWeight == 1.0f)
		{
			*this = target;
			return true;
		}
		BoneMaskTaskList blended = source;
		if (!blended.BlendTo(target, blendWeight))
			return false;
		*this = blended;
		return true;
	}

	bool BoneMaskTaskList::BlendToGeneratedMask(float generatedWeight, float blendWeight)
	{
		if (!IsUnitWeight(generatedWeight) || !IsUnitWeight(blendWeight))
			return false;
		if (blendWeight == 0.0f)
			return true;
		if (blendWeight == 1.0f)
		{
			*this = BoneMaskTaskList(BoneMaskTask::MakeGenerated(generatedWeight));
			return true;
		}
		// The empty list weights every joint fully: blend from that.
		if (!HasTasks())
			*this = GetDefault();
		if (m_Count + 2 > c_MaxTasks)
			return false;
		const int8_t source = GetLastTaskIndex();
		Add(BoneMaskTask::MakeGenerated(generatedWeight));
		const int8_t target = GetLastTaskIndex();
		return Add(BoneMaskTask::MakeBlend(source, target, blendWeight));
	}

	bool BoneMaskTaskList::operator==(const BoneMaskTaskList& other) const
	{
		return m_Count == other.m_Count && std::equal(m_Tasks.begin(), m_Tasks.begin() + m_Count, other.m_Tasks.begin());
	}

	BoneMaskWeights::BoneMaskWeights(const BoneMaskTaskList& list, const AnimationGraphBinding* binding)
		: m_List(&list), m_Binding(binding)
	{
		m_Valid = list.IsValid();
		for (uint32_t index = 0; m_Valid && index < list.GetCount(); index++)
		{
			const BoneMaskTask& task = list.GetTask(index);
			if (task.TaskType == BoneMaskTask::Type::Mask && (!binding || task.MaskIndex >= binding->GetBoneMaskCount()))
				m_Valid = false;
		}
	}

	BoneMaskWeights::BoneMaskWeights(std::span<const float> weights)
		: m_Weights(weights)
	{
	}

	float BoneMaskWeights::GetWeight(JointIndex joint) const
	{
		if (!m_List)
			return joint < m_Weights.size() ? m_Weights[joint] : 0.0f;
		if (!m_Valid)
			return 0.0f;
		if (!m_List->HasTasks())
			return 1.0f;
		// Each task's weight for this joint, in order (tasks read only earlier ones).
		std::array<float, BoneMaskTaskList::c_MaxTasks> results {};
		for (uint32_t index = 0; index < m_List->GetCount(); index++)
		{
			const BoneMaskTask& task = m_List->GetTask(index);
			float& result = results[index];
			switch (task.TaskType)
			{
				case BoneMaskTask::Type::Mask:
				{
					const std::span<const float> weights = m_Binding->GetBoneMaskWeights(task.MaskIndex);
					result = joint < weights.size() ? weights[joint] : 0.0f;
					break;
				}
				case BoneMaskTask::Type::GenerateMask:
					result = task.Weight;
					break;
				case BoneMaskTask::Type::Scale:
					result = results[static_cast<size_t>(task.Source)] * task.Weight;
					break;
				case BoneMaskTask::Type::Combine:
					result = results[static_cast<size_t>(task.Source)] * results[static_cast<size_t>(task.Target)];
					break;
				case BoneMaskTask::Type::Blend:
				{
					// Esoterica's BoneMask::BlendFrom: weights near 0 or 1 take the source or the target as they are.
					const float source = results[static_cast<size_t>(task.Source)];
					const float target = results[static_cast<size_t>(task.Target)];
					if (std::abs(task.Weight - 1.0f) <= c_WeightEpsilon)
						result = target;
					else if (std::abs(task.Weight) <= c_WeightEpsilon)
						result = source;
					else
						result = source + (target - source) * task.Weight;
					break;
				}
			}
		}
		return results[m_List->GetCount() - 1];
	}

}
