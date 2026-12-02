// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/TaskSystem/Animation_BoneMaskTask.h
#pragma once

#include "Strata/Animation/AnimationTypes.h"

#include <array>
#include <cstdint>
#include <span>

namespace Strata
{

	class AnimationGraphBinding;

	// One operation of a bone mask command list: a mask of the graph (bound to the skeleton: AnimationGraphBinding), a mask
	// of one weight for every joint, or a scale, product or blend of earlier results (by their task index).
	struct BoneMaskTask
	{
		enum class Type : uint8_t
		{
			Mask = 0,     // The graph's bone mask MaskIndex
			GenerateMask, // Weight for every joint
			Blend,        // Source blended towards Target by Weight
			Scale,        // Source scaled by Weight
			Combine       // Source times Target, joint by joint
		};

		static constexpr int8_t c_NoTask = -1;

		Type TaskType = Type::Mask;
		uint8_t MaskIndex = 0xFF;
		int8_t Source = c_NoTask;
		int8_t Target = c_NoTask;
		float Weight = 0.0f;

		static BoneMaskTask MakeMask(uint8_t maskIndex) { return BoneMaskTask { Type::Mask, maskIndex, c_NoTask, c_NoTask, 0.0f }; }
		static BoneMaskTask MakeGenerated(float weight) { return BoneMaskTask { Type::GenerateMask, 0xFF, c_NoTask, c_NoTask, weight }; }
		static BoneMaskTask MakeScale(int8_t source, float scale) { return BoneMaskTask { Type::Scale, 0xFF, source, c_NoTask, scale }; }
		static BoneMaskTask MakeCombine(int8_t source, int8_t target) { return BoneMaskTask { Type::Combine, 0xFF, source, target, -1.0f }; }
		static BoneMaskTask MakeBlend(int8_t source, int8_t target, float blendWeight) { return BoneMaskTask { Type::Blend, 0xFF, source, target, blendWeight }; }

		// Whether the task is well formed on its own: weights in [0, 1], the operands its type needs (their order is the
		// list's to check).
		bool IsValid() const;
		bool operator==(const BoneMaskTask&) const = default;
	};

	// The value of a bone mask pin: a small command list that builds a per-joint weight mask when a blend needs it, so that
	// masks blend and combine as the graph's weights change without building weight arrays per node. Lists are plain data
	// of fixed capacity (they live in nodes and in GraphLayerContext and are copied freely); an operation that would not fit
	// is refused (false) and leaves the list as it was. The empty list means "every joint fully weighted".
	struct BoneMaskTaskList
	{
		static constexpr uint32_t c_MaxTasks = 32;

		BoneMaskTaskList() = default;
		explicit BoneMaskTaskList(const BoneMaskTask& task);

		// The list of one generated mask of weight 1.
		static const BoneMaskTaskList& GetDefault();

		bool HasTasks() const { return m_Count > 0; }
		uint32_t GetCount() const { return m_Count; }
		const BoneMaskTask& GetTask(uint32_t index) const { return m_Tasks[index]; }
		// The index of the last task (the list's result), or BoneMaskTask::c_NoTask for an empty list.
		int8_t GetLastTaskIndex() const { return static_cast<int8_t>(static_cast<int32_t>(m_Count) - 1); }
		void Reset() { m_Count = 0; }

		// Whether every task is valid and reads only tasks before it.
		bool IsValid() const;

		bool Add(const BoneMaskTask& task);
		void CopyFrom(const BoneMaskTaskList& list) { *this = list; }
		// This list's result blended towards another list's (its tasks are appended).
		bool BlendTo(const BoneMaskTaskList& target, float blendWeight);
		// This list's result times another list's.
		bool CombineWith(const BoneMaskTaskList& other);
		// Becomes the blend from source to target (only one of them at weight 0 or 1).
		bool SetToBlendBetween(const BoneMaskTaskList& source, const BoneMaskTaskList& target, float blendWeight);
		// This list's result blended towards (or from) a generated mask of one weight; weight 1 replaces the list.
		bool BlendToGeneratedMask(float generatedWeight, float blendWeight);
		bool BlendFromGeneratedMask(float generatedWeight, float blendWeight) { return BlendToGeneratedMask(generatedWeight, 1.0f - blendWeight); }

		bool operator==(const BoneMaskTaskList& other) const;
	private:
		// Appends another list's tasks, moving their operands past this list's tasks; the appended result's index.
		int8_t Append(const BoneMaskTaskList& list);
	private:
		std::array<BoneMaskTask, c_MaxTasks> m_Tasks {};
		uint32_t m_Count = 0;
	};

	// The per-joint weights (0 to 1) a blend reads: a bone mask task list evaluated on a binding (the graph's masks on the
	// animator's skeleton; Esoterica's BoneMaskTaskList::GenerateBoneMask), or weights given per joint. Weights are computed
	// joint by joint as the list says (masks, generated weights, scales, products and blends of earlier results), so nothing
	// is allocated; the empty list weighs every joint fully. Joints past the given weights weigh 0. It refers to the list,
	// binding and weights it is made from, which outlive it (a blend task's run).
	class BoneMaskWeights
	{
	public:
		// `binding` resolves the list's Mask tasks (lists without them need none).
		BoneMaskWeights(const BoneMaskTaskList& list, const AnimationGraphBinding* binding);
		explicit BoneMaskWeights(std::span<const float> weights);

		// Whether the list is valid and every mask it names is the binding's (blends refuse to run otherwise).
		bool IsValid() const { return m_Valid; }
		float GetWeight(JointIndex joint) const;
	private:
		const BoneMaskTaskList* m_List = nullptr;
		const AnimationGraphBinding* m_Binding = nullptr;
		std::span<const float> m_Weights;
		bool m_Valid = true;
	};

}
