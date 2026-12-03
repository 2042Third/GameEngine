// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Selector.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/SelectorNodes.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/PoseNodeHelpers.h"
#include "Strata/Core/Assert.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace Strata
{

	namespace
	{

		void RegisterOrVerify(AnimationNodeRegistry& registry, AnimationNodeDescriptor descriptor)
		{
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			ST_CORE_VERIFY(registered, "{}", error);
		}

		// The index of the first condition that holds, or -1. The conditions run only for the choice, as Esoterica's:
		// started, read in order, shut down again.
		int32_t SelectByConditions(std::span<BoolValueNode* const> conditions, GraphContext& context)
		{
			for (BoolValueNode* condition : conditions)
			{
				if (condition)
					condition->Initialize(context);
			}
			int32_t selected = -1;
			for (size_t option = 0; option < conditions.size(); option++)
			{
				if (conditions[option] && conditions[option]->GetValue<bool>(context))
				{
					selected = static_cast<int32_t>(option);
					break;
				}
			}
			for (BoolValueNode* condition : conditions)
			{
				if (condition)
					condition->Shutdown(context);
			}
			return selected;
		}

		// Whether a clip option has a clip to play. A clip selector chooses its clip only when it starts, so an option
		// without a clip yet is started to see (Esoterica's ParameterizedAnimationClipSelectorNode does the same).
		bool HasPlayableClip(ClipReferenceNode& option, GraphContext& context)
		{
			if (option.HasClip())
				return true;
			if (option.IsInitialized())
				return false;
			option.Initialize(context, SyncTrackTime());
			const bool hasClip = option.HasClip();
			option.Shutdown(context);
			return hasClip;
		}

		// The option the parameter picks by the options' weights; with `ignoreInvalid`, clip options without a clip weigh 0.
		template<typename TOption>
		int32_t SelectByParameter(FloatValueNode& parameter, std::span<TOption* const> options, std::span<const uint8_t> optionWeights, bool ignoreInvalid,
			GraphContext& context)
		{
			std::array<uint8_t, ParameterizedSelectorNode::c_MaxOptions> weights {};
			const size_t count = std::min(options.size(), weights.size());
			for (size_t option = 0; option < count; option++)
			{
				weights[option] = optionWeights[option];
				if (ignoreInvalid && weights[option] > 0)
				{
					if (ClipReferenceNode* clip = dynamic_cast<ClipReferenceNode*>(options[option]); clip && !HasPlayableClip(*clip, context))
						weights[option] = 0;
				}
			}
			parameter.Initialize(context);
			const float value = parameter.GetValue<float>(context);
			parameter.Shutdown(context);
			return ParameterizedSelectorNode::PickOption(std::span<const uint8_t>(weights.data(), count), value);
		}

		std::vector<uint8_t> ReadOptionWeights(const AnimationNodeDefinition& node, uint32_t optionCount)
		{
			std::vector<uint8_t> weights;
			weights.reserve(optionCount);
			for (uint32_t option = 0; option < optionCount; option++)
			{
				const int32_t weight = node.GetDynamicInputProperties(option).GetInt(ParameterizedSelectorNode::c_WeightOptionProperty);
				weights.push_back(static_cast<uint8_t>(std::clamp(weight, 0, 255)));
			}
			return weights;
		}

		// Starts the chosen option (none for -1) and returns it.
		template<typename TOption>
		TOption* StartOption(std::span<TOption* const> options, int32_t selected, GraphContext& context, const SyncTrackTime& initialTime)
		{
			if (selected < 0 || static_cast<size_t>(selected) >= options.size())
				return nullptr;
			TOption* option = options[static_cast<size_t>(selected)];
			option->Initialize(context, initialTime);
			return option;
		}

		// A clip selector lets a chosen option without a clip go (Esoterica's): it then plays nothing.
		ClipReferenceNode* StartClipOption(std::span<ClipReferenceNode* const> options, int32_t& selected, GraphContext& context,
			const SyncTrackTime& initialTime)
		{
			ClipReferenceNode* option = StartOption(options, selected, context, initialTime);
			if (option && !option->HasClip())
			{
				option->Shutdown(context);
				option = nullptr;
			}
			if (!option)
				selected = -1;
			return option;
		}

		// Every option needs its condition, and only options have one.
		bool PrepareConditions(const AnimationNodeDefinition& node, std::string& outError)
		{
			for (uint32_t condition = 0; condition < SelectorNode::c_MaxOptions; condition++)
			{
				const bool connected = node.GetInput(SelectorNode::c_FirstConditionPin + condition) != c_NoGraphNode;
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
		}

		// A clip selector's options must each play one clip.
		bool PrepareClipOptions(const AnimationNodePreparation& preparation, uint32_t firstOptionPin, std::string& outError)
		{
			const AnimationNodeDefinition& node = preparation.Node;
			for (uint32_t option = 0; option < node.DynamicInputCount; option++)
			{
				if (!PoseNodeHelpers::IsClipReference(preparation.Graph, node.GetInput(firstOptionPin + option)))
				{
					outError = "Option" + std::to_string(option) + " must play one clip (a Clip node or a clip selector)";
					return false;
				}
			}
			return true;
		}

		void AddConditionPins(AnimationNodeDescriptor& descriptor, uint32_t maxOptions, const char* optionDescription)
		{
			for (uint32_t condition = 0; condition < maxOptions; condition++)
			{
				descriptor.Inputs.push_back({ "Condition" + std::to_string(condition), GraphValueType::Bool, false,
					"Whether Option" + std::to_string(condition) + " is chosen (connect one per option)" });
			}
			AnimationDynamicPins options;
			options.Prefix = "Option";
			options.Type = GraphValueType::Pose;
			options.Min = 1;
			options.Max = maxOptions;
			options.Description = optionDescription;
			descriptor.DynamicInputs = std::move(options);
		}

		void AddParameterizedPins(AnimationNodeDescriptor& descriptor, uint32_t maxOptions, const char* optionDescription, const char* ignoreDescription)
		{
			descriptor.Inputs = { { "Parameter", GraphValueType::Float, true, "The value that picks the option" } };
			AnimationDynamicPins choices;
			choices.Prefix = "Option";
			choices.Type = GraphValueType::Pose;
			choices.Min = 1;
			choices.Max = maxOptions;
			choices.Description = optionDescription;
			choices.Properties.push_back(AnimationNodeProperty::Int("Weight", 1, 0, 255, "How many counts of the parameter pick this option (0: never)"));
			descriptor.DynamicInputs = std::move(choices);
			descriptor.Properties.push_back(AnimationNodeProperty::Bool("IgnoreInvalidOptions", false, ignoreDescription));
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
			m_Options.push_back(instantiation.GetInput<PoseNode>(c_FirstOptionPin + option));
			m_Conditions.push_back(instantiation.GetInput<BoolValueNode>(c_FirstConditionPin + option));
		}
	}

	const SyncTrack& SelectorNode::GetSyncTrack() const
	{
		return m_Selected >= 0 ? m_Options[static_cast<size_t>(m_Selected)]->GetSyncTrack() : SyncTrack::GetDefault();
	}

	void SelectorNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Selected = SelectByConditions(m_Conditions, context);
		if (PoseNode* option = StartOption<PoseNode>(m_Options, m_Selected, context, initialTime))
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
		: PoseNode(instantiation),
		  m_Parameter(instantiation.GetInput<FloatValueNode>(c_ParameterPin))
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_IgnoreInvalidOptions = node.GetBool(c_IgnoreInvalidOptionsProperty);
		const uint32_t count = std::min(node.DynamicInputCount, c_MaxOptions);
		m_Options.reserve(count);
		for (uint32_t option = 0; option < count; option++)
			m_Options.push_back(instantiation.GetInput<PoseNode>(c_FirstOptionPin + option));
		m_Weights = ReadOptionWeights(node, count);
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

	void ParameterizedSelectorNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Selected = SelectByParameter<PoseNode>(*m_Parameter, m_Options, m_Weights, m_IgnoreInvalidOptions, context);
		if (PoseNode* option = StartOption<PoseNode>(m_Options, m_Selected, context, initialTime))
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

	ClipSelectorNode::ClipSelectorNode(const AnimationNodeInstantiation& instantiation)
		: ClipReferenceNode(instantiation)
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_Options.reserve(node.DynamicInputCount);
		m_Conditions.reserve(node.DynamicInputCount);
		for (uint32_t option = 0; option < node.DynamicInputCount && option < c_MaxOptions; option++)
		{
			// Prepare checked that every option plays one clip; a registry without that check leaves the others out.
			m_Options.push_back(dynamic_cast<ClipReferenceNode*>(instantiation.GetInput<PoseNode>(c_FirstOptionPin + option)));
			m_Conditions.push_back(instantiation.GetInput<BoolValueNode>(c_FirstConditionPin + option));
		}
	}

	const SyncTrack& ClipSelectorNode::GetSyncTrack() const
	{
		return m_SelectedNode ? m_SelectedNode->GetSyncTrack() : SyncTrack::GetDefault();
	}

	void ClipSelectorNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		ClipReferenceNode::InitializePoseInternal(context, initialTime);
		m_Selected = SelectByConditions(m_Conditions, context);
		if (m_Selected >= 0 && !m_Options[static_cast<size_t>(m_Selected)])
			m_Selected = -1;
		m_SelectedNode = StartClipOption(m_Options, m_Selected, context, initialTime);
		if (m_SelectedNode)
		{
			m_Duration = m_SelectedNode->GetDuration();
			m_PreviousTime = m_SelectedNode->GetPreviousTime();
			m_CurrentTime = m_SelectedNode->GetCurrentTime();
		}
	}

	void ClipSelectorNode::ShutdownInternal(GraphContext& context)
	{
		if (m_SelectedNode)
			m_SelectedNode->Shutdown(context);
		m_SelectedNode = nullptr;
		m_Selected = -1;
		ClipReferenceNode::ShutdownInternal(context);
	}

	PoseNodeResult ClipSelectorNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		PoseNodeResult result;
		result.Events = context.GetEmptySampledEventRange();
		if (!m_SelectedNode)
			return result;
		MarkNodeActive(context);
		result = m_SelectedNode->Update(context, updateRange);
		m_Duration = m_SelectedNode->GetDuration();
		m_PreviousTime = m_SelectedNode->GetPreviousTime();
		m_CurrentTime = m_SelectedNode->GetCurrentTime();
		return result;
	}

	bool ClipSelectorNode::HasClip() const
	{
		return m_SelectedNode && m_SelectedNode->HasClip();
	}

	const AnimationClipSource* ClipSelectorNode::GetSource() const
	{
		return m_SelectedNode ? m_SelectedNode->GetSource() : nullptr;
	}

	const AnimationClip* ClipSelectorNode::GetClip() const
	{
		return m_SelectedNode ? m_SelectedNode->GetClip() : nullptr;
	}

	void ClipSelectorNode::DisableRootMotionSampling()
	{
		if (m_SelectedNode)
			m_SelectedNode->DisableRootMotionSampling();
	}

	bool ClipSelectorNode::IsLooping() const
	{
		return m_SelectedNode && m_SelectedNode->IsLooping();
	}

	float ClipSelectorNode::GetAverageLinearVelocity(const GraphContext& context) const
	{
		return m_SelectedNode ? m_SelectedNode->GetAverageLinearVelocity(context) : 0.0f;
	}

	ParameterizedClipSelectorNode::ParameterizedClipSelectorNode(const AnimationNodeInstantiation& instantiation)
		: ClipReferenceNode(instantiation),
		  m_Parameter(instantiation.GetInput<FloatValueNode>(c_ParameterPin))
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_IgnoreInvalidOptions = node.GetBool(c_IgnoreInvalidOptionsProperty);
		const uint32_t count = std::min(node.DynamicInputCount, c_MaxOptions);
		m_Options.reserve(count);
		for (uint32_t option = 0; option < count; option++)
			m_Options.push_back(dynamic_cast<ClipReferenceNode*>(instantiation.GetInput<PoseNode>(c_FirstOptionPin + option)));
		m_Weights = ReadOptionWeights(node, count);
		// Prepare checked that every option plays one clip; a registry without that check never picks the others.
		for (size_t option = 0; option < m_Options.size(); option++)
		{
			if (!m_Options[option])
				m_Weights[option] = 0;
		}
	}

	const SyncTrack& ParameterizedClipSelectorNode::GetSyncTrack() const
	{
		return m_SelectedNode ? m_SelectedNode->GetSyncTrack() : SyncTrack::GetDefault();
	}

	void ParameterizedClipSelectorNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		ClipReferenceNode::InitializePoseInternal(context, initialTime);
		m_Selected = SelectByParameter<ClipReferenceNode>(*m_Parameter, m_Options, m_Weights, m_IgnoreInvalidOptions, context);
		m_SelectedNode = StartClipOption(m_Options, m_Selected, context, initialTime);
		if (m_SelectedNode)
		{
			m_Duration = m_SelectedNode->GetDuration();
			m_PreviousTime = m_SelectedNode->GetPreviousTime();
			m_CurrentTime = m_SelectedNode->GetCurrentTime();
		}
	}

	void ParameterizedClipSelectorNode::ShutdownInternal(GraphContext& context)
	{
		if (m_SelectedNode)
			m_SelectedNode->Shutdown(context);
		m_SelectedNode = nullptr;
		m_Selected = -1;
		ClipReferenceNode::ShutdownInternal(context);
	}

	PoseNodeResult ParameterizedClipSelectorNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		PoseNodeResult result;
		result.Events = context.GetEmptySampledEventRange();
		if (!m_SelectedNode)
			return result;
		MarkNodeActive(context);
		result = m_SelectedNode->Update(context, updateRange);
		m_Duration = m_SelectedNode->GetDuration();
		m_PreviousTime = m_SelectedNode->GetPreviousTime();
		m_CurrentTime = m_SelectedNode->GetCurrentTime();
		return result;
	}

	bool ParameterizedClipSelectorNode::HasClip() const
	{
		return m_SelectedNode && m_SelectedNode->HasClip();
	}

	const AnimationClipSource* ParameterizedClipSelectorNode::GetSource() const
	{
		return m_SelectedNode ? m_SelectedNode->GetSource() : nullptr;
	}

	const AnimationClip* ParameterizedClipSelectorNode::GetClip() const
	{
		return m_SelectedNode ? m_SelectedNode->GetClip() : nullptr;
	}

	void ParameterizedClipSelectorNode::DisableRootMotionSampling()
	{
		if (m_SelectedNode)
			m_SelectedNode->DisableRootMotionSampling();
	}

	bool ParameterizedClipSelectorNode::IsLooping() const
	{
		return m_SelectedNode && m_SelectedNode->IsLooping();
	}

	float ParameterizedClipSelectorNode::GetAverageLinearVelocity(const GraphContext& context) const
	{
		return m_SelectedNode ? m_SelectedNode->GetAverageLinearVelocity(context) : 0.0f;
	}

	void RegisterSelectorNodes(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor selector = MakeAnimationNodeDescriptor<SelectorNode>(SelectorNode::c_TypeName, "Selectors", GraphValueType::Pose,
			"Plays the first Option whose Condition (ConditionN for OptionN) is true when the node starts, until it stops");
		AddConditionPins(selector, SelectorNode::c_MaxOptions, "A pose to choose, chosen when its Condition is the first that is true");
		selector.Prepare = [](const AnimationNodePreparation& preparation, Ref<const AnimationNodeSharedData>&, std::string& outError)
		{
			return PrepareConditions(preparation.Node, outError);
		};
		RegisterOrVerify(registry, std::move(selector));

		AnimationNodeDescriptor parameterized = MakeAnimationNodeDescriptor<ParameterizedSelectorNode>(ParameterizedSelectorNode::c_TypeName, "Selectors",
			GraphValueType::Pose,
			"Plays the Option the Parameter picks when the node starts: the whole part of its absolute value counts through the options by their "
			"Weights, wrapping around (feed it a random number for a random pick by weight)");
		AddParameterizedPins(parameterized, ParameterizedSelectorNode::c_MaxOptions, "A pose to choose", "Whether clip options without a clip are left out");
		RegisterOrVerify(registry, std::move(parameterized));

		AnimationNodeDescriptor clipSelector = MakeAnimationNodeDescriptor<ClipSelectorNode>(ClipSelectorNode::c_TypeName, "Selectors", GraphValueType::Pose,
			"Plays the first clip Option whose Condition is true when the node starts: a Selector of clips, so it can feed nodes that need one "
			"clip (VelocityBasedSpeedScale, VelocityBlend)");
		AddConditionPins(clipSelector, ClipSelectorNode::c_MaxOptions, "A clip to choose (a Clip node or a clip selector), chosen when its Condition is the first that is true");
		clipSelector.Prepare = [](const AnimationNodePreparation& preparation, Ref<const AnimationNodeSharedData>&, std::string& outError)
		{
			return PrepareConditions(preparation.Node, outError) && PrepareClipOptions(preparation, ClipSelectorNode::c_FirstOptionPin, outError);
		};
		RegisterOrVerify(registry, std::move(clipSelector));

		AnimationNodeDescriptor clipPicker = MakeAnimationNodeDescriptor<ParameterizedClipSelectorNode>(ParameterizedClipSelectorNode::c_TypeName,
			"Selectors", GraphValueType::Pose,
			"Plays the clip Option the Parameter picks when the node starts, by the options' Weights (a random walk variant): a "
			"ParameterizedSelector of clips, so it can feed nodes that need one clip (VelocityBasedSpeedScale, VelocityBlend)");
		AddParameterizedPins(clipPicker, ParameterizedClipSelectorNode::c_MaxOptions, "A clip to choose (a Clip node or a clip selector)",
			"Whether options without a clip are left out");
		clipPicker.Prepare = [](const AnimationNodePreparation& preparation, Ref<const AnimationNodeSharedData>&, std::string& outError)
		{
			return PrepareClipOptions(preparation, ParameterizedClipSelectorNode::c_FirstOptionPin, outError);
		};
		RegisterOrVerify(registry, std::move(clipPicker));
	}

}
