// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/AnimationBoneMask.cpp
#pragma once

#include "Strata/Animation/AnimationTypes.h"
#include "Strata/Core/Base.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class AnimationGraphDefinition;
	class Skeleton;

	// What a graph's names mean on one skeleton: the bone masks as per-joint weights (feathered as Esoterica's are) and
	// the joints its Joint properties name. Graphs name joints, so one definition runs on any skeleton; a binding is made
	// once per definition and skeleton (never per update) and shared by the instances of the pair. Names the skeleton does
	// not have are problems, reported with their paths; masks weigh such joints as if they were not listed, and nodes get
	// c_NoJoint for them.
	class AnimationGraphBinding
	{
	public:
		static Ref<const AnimationGraphBinding> Create(const AnimationGraphDefinition& definition, Ref<const Skeleton> skeleton);

		const AnimationGraphDefinition* GetDefinition() const { return m_Definition; }
		const Skeleton& GetSkeleton() const { return *m_Skeleton; }
		bool IsFor(const AnimationGraphDefinition& definition, const Skeleton& skeleton) const { return m_Definition == &definition && m_Skeleton.get() == &skeleton; }

		// The weights (0 to 1) of a bone mask of the graph (AnimationGraphDefinition::GetBoneMasks' order), one per joint;
		// empty for an index out of range.
		std::span<const float> GetBoneMaskWeights(uint32_t mask) const;
		uint32_t GetBoneMaskCount() const { return static_cast<uint32_t>(m_BoneMasks.size()); }
		// The joint with this name, or c_NoJoint.
		JointIndex FindJoint(std::string_view name) const;

		// Names the skeleton does not have ("BoneMasks/Upper: joint 'Spine3' ...", "Arm/IK: property 'Joint' ..."), at
		// most c_MaxProblems of them.
		std::span<const std::string> GetProblems() const { return m_Problems; }
		static constexpr uint32_t c_MaxProblems = 32;

		// Esoterica's feathering: given a weight per joint (c_Feather where the mask leaves it to its chain, parents before
		// children), joints between a weighted joint and its nearest weighted ancestor are interpolated along the chain;
		// feathered joints with no weighted descendant take their nearest weighted ancestor's weight (0 without one).
		static void FeatherWeights(std::span<const JointIndex> parents, std::span<float> weights);
	private:
		AnimationGraphBinding() = default;
	private:
		const AnimationGraphDefinition* m_Definition = nullptr;
		Ref<const Skeleton> m_Skeleton;
		std::vector<std::vector<float>> m_BoneMasks;
		std::vector<std::string> m_Problems;
	};

}
