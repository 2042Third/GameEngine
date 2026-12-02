// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Selector.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/SelectorNodes.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/ClipReferenceNode.h"
#include "Strata/Core/Assert.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace Strata
{

	namespace
	{

		constexpr uint32_t c_WeightOptionProperty = 0;
		constexpr uint32_t c_IgnoreInvalidOptionsProperty = 0;

		void RegisterOrVerify(AnimationNodeRegistry& registry, AnimationNodeDescriptor descriptor)
		{
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			ST_CORE_VERIFY(registered, "{}", error);
		}

		// Initializes the chosen option and takes its times (a selector is a passthrough of it).
		PoseNode* StartOption(std::span<PoseNode* const> options, int32_t selected, GraphContext& context, const SyncTrackTime& initialTime)
		{
			if (selected < 0 || static_cast<size_t>(selected) >= options.size())
				return nullptr;
			PoseNode* option = options[static_cast<size_t>(selected)];
			option->Initialize(context, initialTime);
			return option;
		}

	}

	SelectorNode::SelectorNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation)
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_Options.reserve(node.DynamicInputCount);
		m_Conditions.reserve(node.DynamicInputCount);
		for (uint32_t option = 0; option < node.DynamicInputCount && option < c_MaxOptions; option++)
		{
			m_Options.push_back(instantiation.GetInput<PoseNode>(c_MaxOptions + option));
			m_Conditions.push_back(instantiation.GetInput<BoolValueNode>(option));
		}
	}

	const SyncTrack& SelectorNode::GetSyncTrack() const
	{
		return m_Selected >= 0 ? m_Options[static_cast<size_t>(m_Selected)]->GetSyncTrack() : SyncTrack::GetDefault();
	}

	int32_t SelectorNode::SelectOption(GraphContext& context) const
	{
		// The conditions run only for the choice, as Esoterica's: started, read in order, shut down again.
		for (BoolValueNode* condition : m_Conditions)
		{
			if (condition)
				condition->Initialize(context);
		}
		int32_t selected = -1;
		for (size_t option = 0; option < m_Conditions.size(); option++)
		{
			if (m_Conditions[option] && m_Conditions[option]->GetValue<bool>(context))
			{
				selected = static_cast<int32_t>(option);
				break;
			}
		}
		for (BoolValueNode* condition : m_Conditions)
		{
			if (condition)
				condition->Shutdown(context);
		}
		return selected;
	}

	void SelectorNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Selected = SelectOption(context);
		if (PoseNode* option = StartOption(m_Options, m_Selected, context, initialTime))
		{
			m_Duration = option->GetDuration();
			m_PreviousTime = option->GetPreviousTime();
			m_CurrentTime = option->GetCurrentTime();
		}
	}

	void SelectorNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Selected >= 0)
			m_Options[static_cast<size_t>(m_Selected)]->Shutdown(context);
		m_Selected = -1;
		PoseNode::ShutdownInternal(context);
	}

	PoseNodeResult SelectorNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		PoseNodeResult result;
		result.Events = context.GetEmptySampledEventRange();
		if (m_Selected < 0)
			return result;
		MarkNodeActive(context);
		PoseNode* option = m_Options[static_cast<size_t>(m_Selected)];
		result = option->Update(context, updateRange);
		m_Duration = option->GetDuration();
		m_PreviousTime = option->GetPreviousTime();
		m_CurrentTime = option->GetCurrentTime();
		return result;
	}

	ParameterizedSelectorNode::ParameterizedSelectorNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation), m_Parameter(instantiation.GetInput<FloatValueNode>(0))
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_IgnoreInvalidOptions = node.GetBool(c_IgnoreInvalidOptionsProperty);
		m_Options.reserve(node.DynamicInputCount);
		m_Weights.reserve(node.DynamicInputCount);
		for (uint32_t option = 0; option < node.DynamicInputCount && option < c_MaxOptions; option++)
		{
			m_Options.push_back(instantiation.GetInput<PoseNode>(1 + option));
			const int32_t weight = node.GetDynamicInputProperties(option).GetInt(c_WeightOptionProperty);
			m_Weights.push_back(static_cast<uint8_t>(std::clamp(weight, 0, 255)));
		}
	}

	const SyncTrack& ParameterizedSelectorNode::GetSyncTrack() const
	{
		return m_Selected >= 0 ? m_Options[static_cast<size_t>(m_Selected)]->GetSyncTrack() : SyncTrack::GetDefault();
	}

	int32_t ParameterizedSelectorNode::PickOption(std::span<const uint8_t> weights, float parameterValue)
	{
		uint32_t total = 0;
		for (uint8_t weight : weights)
			total += weight;
		if (total == 0)
			return -1;
		// Esoterica floors the absolute value into an int64 seed (it asserts the value fits an int32); values out of that
		// range or not finite count as 0.
		const float magnitude = std::abs(parameterValue);
		const int64_t seed = std::isfinite(magnitude) && magnitude < 2147483647.0f ? static_cast<int64_t>(std::floor(magnitude)) : 0;
		int64_t count = seed % static_cast<int64_t>(total);
		for (size_t option = 0; option < weights.size(); option++)
		{
			count -= weights[option];
			if (count < 0)
				return static_cast<int32_t>(option);
		}
		return -1;
	}

	int32_t ParameterizedSelectorNode::SelectOption(GraphContext& context) const
	{
		std::array<uint8_t, c_MaxOptions> weights {};
		for (size_t option = 0; option < m_Options.size(); option++)
		{
			weights[option] = m_Weights[option];
			if (m_IgnoreInvalidOptions)
			{
				const ClipReferenceNode* clip = dynamic_cast<const ClipReferenceNode*>(m_Options[option]);
				if (clip && !clip->HasClip())
					weights[option] = 0;
			}
		}
		m_Parameter->Initialize(context);
		const float value = m_Parameter->GetValue<float>(context);
		m_Parameter->Shutdown(context);
		return PickOption(std::span<const uint8_t>(weights.data(), m_Options.size()), value);
	}

	void ParameterizedSelectorNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Selected = SelectOption(context);
		if (PoseNode* option = StartOption(m_Options, m_Selected, context, initialTime))
		{
			m_Duration = option->GetDuration();
			m_PreviousTime = option->GetPreviousTime();
			m_CurrentTime = option->GetCurrentTime();
		}
	}

	void ParameterizedSelectorNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Selected >= 0)
			m_Options[static_cast<size_t>(m_Selected)]->Shutdown(context);
		m_Selected = -1;
		PoseNode::ShutdownInternal(context);
	}

	PoseNodeResult ParameterizedSelectorNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		PoseNodeResult result;
		result.Events = context.GetEmptySampledEventRange();
		if (m_Selected < 0)
			return result;
		MarkNodeActive(context);
		PoseNode* option = m_Options[static_cast<size_t>(m_Selected)];
		result = option->Update(context, updateRange);
		m_Duration = option->GetDuration();
		m_PreviousTime = option->GetPreviousTime();
		m_CurrentTime = option->GetCurrentTime();
		return result;
	}

	void RegisterSelectorNodes(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor selector = MakeAnimationNodeDescriptor<SelectorNode>(SelectorNode::c_TypeName, "Selectors", GraphValueType::Pose,
			"Plays the first Option whose Condition (ConditionN for OptionN) is true when the node starts, until it stops");
		for (uint32_t condition = 0; condition < SelectorNode::c_MaxOptions; condition++)
		{
			selector.Inputs.push_back({ "Condition" + std::to_string(condition), GraphValueType::Bool, false,
				"Whether Option" + std::to_string(condition) + " is chosen (connect one per option)" });
		}
		AnimationDynamicPins options;
		options.Prefix = "Option";
		options.Type = GraphValueType::Pose;
		options.Min = 1;
		options.Max = SelectorNode::c_MaxOptions;
		options.Description = "A pose to choose, chosen when its Condition is the first that is true";
		selector.DynamicInputs = std::move(options);
		selector.Prepare = [](const AnimationNodePreparation& preparation, Ref<const AnimationNodeSharedData>&, std::string& outError)
		{
			const AnimationNodeDefinition& node = preparation.Node;
			for (uint32_t condition = 0; condition < SelectorNode::c_MaxOptions; condition++)
			{
				const bool connected = node.GetInput(condition) != c_NoGraphNode;
				if (condition < node.DynamicInputCount && !connected)
				{
					outError = "Option" + std::to_string(condition) + " has no condition: connect Condition" + std::to_string(condition);
					return false;
				}
				if (condition >= node.DynamicInputCount && connected)
				{
					outError = "Condition" + std::to_string(condition) + " is connected, but the node has no Option" + std::to_string(condition);
					return false;
				}
			}
			return true;
		};
		RegisterOrVerify(registry, std::move(selector));

		AnimationNodeDescriptor parameterized = MakeAnimationNodeDescriptor<ParameterizedSelectorNode>(ParameterizedSelectorNode::c_TypeName, "Selectors",
			GraphValueType::Pose,
			"Plays the Option the Parameter picks when the node starts: the whole part of its absolute value counts through the options by their "
			"Weights, wrapping around (feed it a random number for a random pick by weight)");
		parameterized.Inputs = { { "Parameter", GraphValueType::Float, true, "The value that picks the option" } };
		AnimationDynamicPins choices;
		choices.Prefix = "Option";
		choices.Type = GraphValueType::Pose;
		choices.Min = 1;
		choices.Max = ParameterizedSelectorNode::c_MaxOptions;
		choices.Description = "A pose to choose";
		choices.Properties.push_back(AnimationNodeProperty::Int("Weight", 1, 0, 255, "How many counts of the parameter pick this option (0: never)"));
		parameterized.DynamicInputs = std::move(choices);
		parameterized.Properties.push_back(AnimationNodeProperty::Bool("IgnoreInvalidOptions", false, "Whether Clip options without a clip are left out"));
		RegisterOrVerify(registry, std::move(parameterized));
	}

}
