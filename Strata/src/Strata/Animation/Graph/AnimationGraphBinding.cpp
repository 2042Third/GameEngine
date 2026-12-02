// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/AnimationBoneMask.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/AnimationGraphBinding.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Skeleton.h"

#include <algorithm>

namespace Strata
{

	namespace
	{

		constexpr float c_Feather = AnimationGraphBoneMaskWeight::c_Feather;

		void AddProblem(std::vector<std::string>& problems, std::string problem)
		{
			if (problems.size() < AnimationGraphBinding::c_MaxProblems)
				problems.push_back(std::move(problem));
		}

		void CheckJoints(const Skeleton& skeleton, std::span<const AnimationNodePropertyDescriptor> descriptors, const AnimationPropertyValues& values,
			const std::string& path, std::vector<std::string>& problems)
		{
			for (size_t index = 0; index < descriptors.size(); index++)
			{
				if (descriptors[index].Role != AnimationPropertyRole::Joint)
					continue;
				const std::string& name = values.GetString(static_cast<uint32_t>(index));
				if (!name.empty() && skeleton.FindJoint(name) == c_NoJoint)
					AddProblem(problems, fmt::format("{}: property '{}' names the joint '{}', which the skeleton does not have", path, descriptors[index].Info.Name, name));
			}
		}

		void CheckListJoints(const Skeleton& skeleton, std::span<const AnimationNodeListDescriptor> descriptors, const std::vector<std::vector<AnimationPropertyValues>>& lists,
			const std::string& path, std::vector<std::string>& problems)
		{
			for (size_t list = 0; list < descriptors.size() && list < lists.size(); list++)
			{
				for (size_t item = 0; item < lists[list].size(); item++)
					CheckJoints(skeleton, descriptors[list].Fields, lists[list][item], fmt::format("{}/{}/{}", path, descriptors[list].Name, item), problems);
			}
		}

	}

	void AnimationGraphBinding::FeatherWeights(std::span<const JointIndex> parents, std::span<float> weights)
	{
		const size_t count = std::min(parents.size(), weights.size());
		const std::vector<float> original(weights.begin(), weights.begin() + static_cast<std::ptrdiff_t>(count));

		// Feathered joints take their nearest weighted ancestor's weight (0 without one): parents come first, so one pass
		// down the skeleton finds it. (Esoterica walks each chain up; this is the same result.)
		for (size_t joint = 0; joint < count; joint++)
		{
			if (original[joint] != c_Feather)
				continue;
			const JointIndex parent = parents[joint];
			weights[joint] = parent == c_NoJoint || parent >= joint ? 0.0f : weights[parent];
		}

		// Chains of feathered joints between a weighted joint and its nearest weighted ancestor blend from one weight to the
		// other. Esoterica tests the parent in the weights it is changing, so a chain shared with a branch handled earlier
		// was left unfeathered depending on joint order; this reads the authored weights.
		std::vector<size_t> chain;
		for (size_t joint = count; joint-- > 1;)
		{
			const JointIndex parent = parents[joint];
			if (original[joint] == c_Feather || parent == c_NoJoint || parent >= joint || original[parent] != c_Feather)
				continue;
			chain.clear();
			chain.push_back(joint);
			size_t ancestor = parent;
			bool found = false;
			while (true)
			{
				chain.push_back(ancestor);
				if (original[ancestor] != c_Feather)
				{
					found = true;
					break;
				}
				const JointIndex next = parents[ancestor];
				if (next == c_NoJoint || next >= ancestor)
					break;
				ancestor = next;
			}
			if (!found)
				continue;
			const float endWeight = original[joint];
			const float startWeight = original[ancestor];
			const size_t length = chain.size();
			for (size_t link = 1; link + 1 < length; link++)
			{
				const float through = static_cast<float>(link) / static_cast<float>(length - 1);
				weights[chain[link]] = endWeight + (startWeight - endWeight) * through;
			}
		}
	}

	Ref<const AnimationGraphBinding> AnimationGraphBinding::Create(const AnimationGraphDefinition& definition, Ref<const Skeleton> skeleton)
	{
		if (!skeleton)
			return nullptr;
		Ref<AnimationGraphBinding> binding(new AnimationGraphBinding());
		binding->m_Definition = &definition;
		binding->m_Skeleton = skeleton;
		const uint32_t jointCount = skeleton->GetJointCount();

		for (const AnimationGraphBoneMask& mask : definition.GetBoneMasks())
		{
			std::vector<float> weights(jointCount, std::clamp(mask.DefaultWeight, 0.0f, 1.0f));
			for (const AnimationGraphBoneMaskWeight& weight : mask.Weights)
			{
				const JointIndex joint = skeleton->FindJoint(weight.Joint);
				if (joint == c_NoJoint || joint >= jointCount)
				{
					AddProblem(binding->m_Problems, fmt::format("BoneMasks/{}: joint '{}' is not in the skeleton", mask.Name, weight.Joint));
					continue;
				}
				weights[joint] = weight.Weight == c_Feather ? c_Feather : std::clamp(weight.Weight, 0.0f, 1.0f);
			}
			FeatherWeights(skeleton->GetParents(), weights);
			binding->m_BoneMasks.push_back(std::move(weights));
		}

		for (const AnimationNodeDefinition& node : definition.GetNodes())
		{
			const AnimationNodeDescriptor& descriptor = *node.Descriptor;
			CheckJoints(*skeleton, descriptor.Properties, node.Properties, node.Path, binding->m_Problems);
			CheckListJoints(*skeleton, descriptor.Lists, node.Lists, node.Path, binding->m_Problems);
			if (descriptor.DynamicInputs)
			{
				for (uint32_t input = 0; input < node.DynamicInputProperties.size(); input++)
				{
					CheckJoints(*skeleton, descriptor.DynamicInputs->Properties, node.DynamicInputProperties[input],
						fmt::format("{}/{}", node.Path, descriptor.DynamicInputs->GetPinName(input)), binding->m_Problems);
				}
			}
			if (node.StateMachine < 0)
				continue;
			const AnimationStateMachineDefinition& machine = definition.GetStateMachines()[static_cast<size_t>(node.StateMachine)];
			for (const AnimationStateDefinition& state : machine.States)
			{
				const std::string path = node.Path + "/" + state.Id;
				CheckJoints(*skeleton, descriptor.StateProperties, state.Properties, path, binding->m_Problems);
				CheckListJoints(*skeleton, descriptor.StateLists, state.Lists, path, binding->m_Problems);
			}
			for (const AnimationTransitionDefinition& transition : machine.Transitions)
			{
				const std::string path = node.Path + "/" + transition.Id;
				CheckJoints(*skeleton, descriptor.TransitionProperties, transition.Properties, path, binding->m_Problems);
				CheckListJoints(*skeleton, descriptor.TransitionLists, transition.Lists, path, binding->m_Problems);
			}
		}
		return binding;
	}

	std::span<const float> AnimationGraphBinding::GetBoneMaskWeights(uint32_t mask) const
	{
		if (mask >= m_BoneMasks.size())
			return {};
		return m_BoneMasks[mask];
	}

	JointIndex AnimationGraphBinding::FindJoint(std::string_view name) const
	{
		return m_Skeleton->FindJoint(name);
	}

}
