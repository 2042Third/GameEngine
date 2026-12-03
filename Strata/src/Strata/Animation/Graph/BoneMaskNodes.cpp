// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_BoneMasks.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/BoneMaskNodes.h"

#include "Strata/Animation/AnimationBlender.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Core/Assert.h"

#include <algorithm>
#include <cmath>

namespace Strata
{

	namespace
	{

		// A mask input's list (the default list, every joint fully, for an input that gives none).
		const BoneMaskTaskList& ReadMask(BoneMaskValueNode* node, GraphContext& context)
		{
			const BoneMaskTaskList* list = node ? node->GetValue<const BoneMaskTaskList*>(context) : nullptr;
			return list ? *list : BoneMaskTaskList::GetDefault();
		}

		// `out` becomes source blended towards target; a blend that does not fit a list keeps the side of the larger weight.
		void BlendMasks(BoneMaskTaskList& out, const BoneMaskTaskList& source, const BoneMaskTaskList& target, float weight)
		{
			weight = AnimationBlender::SanitizeWeight(weight);
			if (!out.SetToBlendBetween(source, target, weight))
				out = weight < 0.5f ? source : target;
		}

		// How far a timed blend is (its weight), 1 at its end.
		float GetBlendWeight(float timeInBlend, float blendTime)
		{
			return blendTime > 0.0f ? std::clamp(timeInBlend / blendTime, 0.0f, 1.0f) : 1.0f;
		}

		void RegisterOrVerify(AnimationNodeRegistry& registry, AnimationNodeDescriptor descriptor)
		{
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			ST_CORE_VERIFY(registered, "{}", error);
		}

		void AddSwitchProperties(AnimationNodeDescriptor& descriptor)
		{
			descriptor.Properties.push_back(AnimationNodeProperty::Bool("SwitchDynamically", false,
				"Whether the mask follows the input while the node runs (else it is chosen when the node starts)"));
			AnimationNodePropertyDescriptor blendTime = AnimationNodeProperty::Float("BlendTime", 0.1f, 0.0f, 10.0f,
				"Seconds a dynamic switch blends from the old mask to the new one (0: at once)");
			blendTime.InactiveReason = [](const AnimationNodePropertyView& node)
			{
				return node.Get<bool>("SwitchDynamically", false) ? std::string() : std::string("SwitchDynamically is off: the mask never switches");
			};
			descriptor.Properties.push_back(std::move(blendTime));
		}

		constexpr uint32_t c_MaskProperty = 0;
		constexpr uint32_t c_WeightProperty = 0;
		constexpr uint32_t c_SwitchDynamicallyProperty = 0;
		constexpr uint32_t c_BlendTimeProperty = 1;
		constexpr uint32_t c_OptionIDProperty = 0;

	}

	BoneMaskNode::BoneMaskNode(const AnimationNodeInstantiation& instantiation)
		: BoneMaskValueNode(instantiation)
	{
		// The property names a mask of the document (validated), so the reference is its index in the binding.
		const int32_t mask = instantiation.Node.GetReference(c_MaskProperty);
		if (mask >= 0 && mask < 0xFF)
			m_List = BoneMaskTaskList(BoneMaskTask::MakeMask(static_cast<uint8_t>(mask)));
		else
			m_List = BoneMaskTaskList(BoneMaskTask::MakeGenerated(0.0f));
	}

	void BoneMaskNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
			MarkNodeActive(context);
		*static_cast<const BoneMaskTaskList**>(outValue) = &m_List;
	}

	FixedWeightBoneMaskNode::FixedWeightBoneMaskNode(const AnimationNodeInstantiation& instantiation)
		: BoneMaskValueNode(instantiation),
		  m_List(BoneMaskTask::MakeGenerated(AnimationBlender::SanitizeWeight(instantiation.Node.GetFloat(c_WeightProperty))))
	{
	}

	void FixedWeightBoneMaskNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
			MarkNodeActive(context);
		*static_cast<const BoneMaskTaskList**>(outValue) = &m_List;
	}

	BoneMaskBlendNode::BoneMaskBlendNode(const AnimationNodeInstantiation& instantiation)
		: BoneMaskValueNode(instantiation),
		  m_Source(instantiation.GetInput<BoneMaskValueNode>(c_SourcePin)),
		  m_Target(instantiation.GetInput<BoneMaskValueNode>(c_TargetPin)),
		  m_Weight(instantiation.GetInput<FloatValueNode>(c_WeightPin))
	{
	}

	void BoneMaskBlendNode::InitializeInternal(GraphContext& context)
	{
		BoneMaskValueNode::InitializeInternal(context);
		m_Source->Initialize(context);
		m_Target->Initialize(context);
		m_Weight->Initialize(context);
	}

	void BoneMaskBlendNode::ShutdownInternal(GraphContext& context)
	{
		m_Weight->Shutdown(context);
		m_Target->Shutdown(context);
		m_Source->Shutdown(context);
		BoneMaskValueNode::ShutdownInternal(context);
	}

	void BoneMaskBlendNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			const float weight = AnimationBlender::SanitizeWeight(m_Weight->GetValue<float>(context));
			if (weight <= 0.0f)
				m_List = ReadMask(m_Source, context);
			else if (weight >= 1.0f)
				m_List = ReadMask(m_Target, context);
			else
				BlendMasks(m_List, ReadMask(m_Source, context), ReadMask(m_Target, context), weight);
		}
		*static_cast<const BoneMaskTaskList**>(outValue) = &m_List;
	}

	BoneMaskSelectorNode::BoneMaskSelectorNode(const AnimationNodeInstantiation& instantiation)
		: BoneMaskValueNode(instantiation),
		  m_Parameter(instantiation.GetInput<IDValueNode>(c_ParameterPin)),
		  m_Default(instantiation.GetInput<BoneMaskValueNode>(c_DefaultPin))
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_SwitchDynamically = node.GetBool(c_SwitchDynamicallyProperty);
		m_BlendTime = node.GetFloat(c_BlendTimeProperty);
		if (!std::isfinite(m_BlendTime) || m_BlendTime < 0.0f)
			m_BlendTime = 0.0f;
		const uint32_t count = std::min(node.DynamicInputCount, c_MaxOptions);
		m_Options.reserve(count);
		m_OptionIDs.reserve(count);
		for (uint32_t option = 0; option < count; option++)
		{
			m_Options.push_back(instantiation.GetInput<BoneMaskValueNode>(c_FirstOptionPin + option));
			const std::string& id = node.GetDynamicInputProperties(option).GetString(c_OptionIDProperty);
			m_OptionIDs.push_back(id.empty() ? c_NoAnimationID : MakeAnimationID(id));
		}
	}

	int32_t BoneMaskSelectorNode::SelectOption(GraphContext& context) const
	{
		const AnimationID value = m_Parameter->GetValue<AnimationID>(context);
		if (value == c_NoAnimationID)
			return -1;
		for (size_t option = 0; option < m_OptionIDs.size(); option++)
		{
			if (m_OptionIDs[option] == value)
				return static_cast<int32_t>(option);
		}
		return -1;
	}

	const BoneMaskTaskList& BoneMaskSelectorNode::GetOptionMask(GraphContext& context, int32_t option) const
	{
		if (option >= 0 && static_cast<size_t>(option) < m_Options.size())
			return ReadMask(m_Options[static_cast<size_t>(option)], context);
		return m_Default ? ReadMask(m_Default, context) : BoneMaskTaskList::GetDefault();
	}

	void BoneMaskSelectorNode::InitializeInternal(GraphContext& context)
	{
		BoneMaskValueNode::InitializeInternal(context);
		m_Parameter->Initialize(context);
		if (m_Default)
			m_Default->Initialize(context);
		for (BoneMaskValueNode* option : m_Options)
			option->Initialize(context);
		m_Selected = SelectOption(context);
		m_Next = -1;
		m_TimeInBlend = 0.0f;
		m_IsBlending = false;
	}

	void BoneMaskSelectorNode::ShutdownInternal(GraphContext& context)
	{
		m_Selected = -1;
		m_Next = -1;
		m_IsBlending = false;
		for (BoneMaskValueNode* option : m_Options)
			option->Shutdown(context);
		if (m_Default)
			m_Default->Shutdown(context);
		m_Parameter->Shutdown(context);
		BoneMaskValueNode::ShutdownInternal(context);
	}

	void BoneMaskSelectorNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			if (m_SwitchDynamically && !m_IsBlending)
			{
				const int32_t option = SelectOption(context);
				if (option != m_Selected)
				{
					if (m_BlendTime > 0.0f)
					{
						m_Next = option;
						m_TimeInBlend = 0.0f;
						m_IsBlending = true;
					}
					else
					{
						m_Selected = option;
					}
				}
			}
			if (m_IsBlending)
			{
				m_TimeInBlend += context.DeltaTime;
				const float weight = GetBlendWeight(m_TimeInBlend, m_BlendTime);
				if (weight >= 1.0f)
				{
					m_Selected = m_Next;
					m_Next = -1;
					m_IsBlending = false;
					m_List = GetOptionMask(context, m_Selected);
				}
				else
				{
					BlendMasks(m_List, GetOptionMask(context, m_Selected), GetOptionMask(context, m_Next), weight);
				}
			}
			else
			{
				m_List = GetOptionMask(context, m_Selected);
			}
		}
		*static_cast<const BoneMaskTaskList**>(outValue) = &m_List;
	}

	BoneMaskSwitchNode::BoneMaskSwitchNode(const AnimationNodeInstantiation& instantiation)
		: BoneMaskValueNode(instantiation),
		  m_Switch(instantiation.GetInput<BoolValueNode>(c_SwitchPin)),
		  m_True(instantiation.GetInput<BoneMaskValueNode>(c_TruePin)),
		  m_False(instantiation.GetInput<BoneMaskValueNode>(c_FalsePin))
	{
		m_SwitchDynamically = instantiation.Node.GetBool(c_SwitchDynamicallyProperty);
		m_BlendTime = instantiation.Node.GetFloat(c_BlendTimeProperty);
		if (!std::isfinite(m_BlendTime) || m_BlendTime < 0.0f)
			m_BlendTime = 0.0f;
	}

	const BoneMaskTaskList& BoneMaskSwitchNode::GetMask(GraphContext& context, bool value) const
	{
		return ReadMask(value ? m_True : m_False, context);
	}

	void BoneMaskSwitchNode::InitializeInternal(GraphContext& context)
	{
		BoneMaskValueNode::InitializeInternal(context);
		m_Switch->Initialize(context);
		m_True->Initialize(context);
		m_False->Initialize(context);
		m_Selected = m_Switch->GetValue<bool>(context);
		m_TimeInBlend = 0.0f;
		m_IsBlending = false;
	}

	void BoneMaskSwitchNode::ShutdownInternal(GraphContext& context)
	{
		m_IsBlending = false;
		m_False->Shutdown(context);
		m_True->Shutdown(context);
		m_Switch->Shutdown(context);
		BoneMaskValueNode::ShutdownInternal(context);
	}

	void BoneMaskSwitchNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			if (m_SwitchDynamically && !m_IsBlending)
			{
				const bool value = m_Switch->GetValue<bool>(context);
				if (value != m_Selected)
				{
					m_Selected = value;
					if (m_BlendTime > 0.0f)
					{
						m_TimeInBlend = 0.0f;
						m_IsBlending = true;
					}
				}
			}
			if (m_IsBlending)
			{
				m_TimeInBlend += context.DeltaTime;
				const float weight = GetBlendWeight(m_TimeInBlend, m_BlendTime);
				if (weight >= 1.0f)
				{
					m_IsBlending = false;
					m_List = GetMask(context, m_Selected);
				}
				else
				{
					BlendMasks(m_List, GetMask(context, !m_Selected), GetMask(context, m_Selected), weight);
				}
			}
			else
			{
				m_List = GetMask(context, m_Selected);
			}
		}
		*static_cast<const BoneMaskTaskList**>(outValue) = &m_List;
	}

	void RegisterBoneMaskNodes(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor mask = MakeAnimationNodeDescriptor<BoneMaskNode>(BoneMaskNode::c_TypeName, "Bone Masks", GraphValueType::BoneMask,
			"One of the graph's bone masks: per-joint weights (feathered along chains) that limit what a layer changes");
		mask.Properties.push_back(AnimationNodeProperty::BoneMask("Mask", false, "The bone mask of the graph"));
		RegisterOrVerify(registry, std::move(mask));

		AnimationNodeDescriptor fixed = MakeAnimationNodeDescriptor<FixedWeightBoneMaskNode>(FixedWeightBoneMaskNode::c_TypeName, "Bone Masks",
			GraphValueType::BoneMask, "A bone mask with the same weight for every joint");
		fixed.Properties.push_back(AnimationNodeProperty::Float("Weight", 1.0f, 0.0f, 1.0f, "Every joint's weight"));
		RegisterOrVerify(registry, std::move(fixed));

		AnimationNodeDescriptor blend = MakeAnimationNodeDescriptor<BoneMaskBlendNode>(BoneMaskBlendNode::c_TypeName, "Bone Masks", GraphValueType::BoneMask,
			"Blends two bone masks joint by joint: Source at Weight 0, Target at 1");
		blend.Inputs = { { "Source", GraphValueType::BoneMask, true, "The mask at weight 0" }, { "Target", GraphValueType::BoneMask, true, "The mask at weight 1" },
			{ "Weight", GraphValueType::Float, true, "The Target's share (clamped to [0, 1])" } };
		RegisterOrVerify(registry, std::move(blend));

		AnimationNodeDescriptor selector = MakeAnimationNodeDescriptor<BoneMaskSelectorNode>(BoneMaskSelectorNode::c_TypeName, "Bone Masks",
			GraphValueType::BoneMask, "The Option mask whose ID is the Parameter's value (else Default, or every joint fully)");
		selector.Inputs = { { "Parameter", GraphValueType::ID, true, "The ID that chooses the option" },
			{ "Default", GraphValueType::BoneMask, false, "The mask when no option's ID matches (unconnected: every joint fully)" } };
		AnimationDynamicPins options;
		options.Prefix = "Option";
		options.Type = GraphValueType::BoneMask;
		options.Min = 1;
		options.Max = BoneMaskSelectorNode::c_MaxOptions;
		options.Description = "A mask to choose, with the ID that chooses it";
		options.Properties.push_back(AnimationNodeProperty::EventID("ID", "The Parameter value that chooses this mask"));
		selector.DynamicInputs = std::move(options);
		AddSwitchProperties(selector);
		RegisterOrVerify(registry, std::move(selector));

		AnimationNodeDescriptor maskSwitch = MakeAnimationNodeDescriptor<BoneMaskSwitchNode>(BoneMaskSwitchNode::c_TypeName, "Bone Masks",
			GraphValueType::BoneMask, "The True mask while Switch is true, else the False mask");
		maskSwitch.Inputs = { { "Switch", GraphValueType::Bool, true, "Which mask" }, { "True", GraphValueType::BoneMask, true, "The mask while Switch is true" },
			{ "False", GraphValueType::BoneMask, true, "The mask while Switch is false" } };
		AddSwitchProperties(maskSwitch);
		RegisterOrVerify(registry, std::move(maskSwitch));
	}

}
