// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Bools.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/BoolNodes.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Core/Assert.h"

#include <algorithm>
#include <span>

namespace Strata
{

	namespace
	{

		// The dynamic Bool inputs of And and Or (they have no fixed inputs, so input i is pin i).
		uint32_t GatherInputs(const AnimationNodeInstantiation& instantiation, std::span<BoolValueNode*> outInputs)
		{
			const uint32_t count = std::min<uint32_t>(instantiation.Node.DynamicInputCount, static_cast<uint32_t>(outInputs.size()));
			uint32_t gathered = 0;
			for (uint32_t pin = 0; pin < count; pin++)
			{
				if (BoolValueNode* input = instantiation.GetInput<BoolValueNode>(pin))
					outInputs[gathered++] = input;
			}
			return gathered;
		}

		void Register(AnimationNodeRegistry& registry, AnimationNodeDescriptor descriptor)
		{
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			ST_CORE_VERIFY(registered, "{}", error);
		}

		AnimationDynamicPins MakeConditionPins()
		{
			AnimationDynamicPins pins;
			pins.Prefix = "Input";
			pins.Type = GraphValueType::Bool;
			pins.Min = 2;
			pins.Max = AndNode::c_MaxInputs;
			pins.Description = "A condition";
			return pins;
		}

	}

	AndNode::AndNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation)
	{
		m_InputCount = GatherInputs(instantiation, m_Inputs);
	}

	void AndNode::InitializeInternal(GraphContext& context)
	{
		BoolValueNode::InitializeInternal(context);
		for (uint32_t index = 0; index < m_InputCount; index++)
			m_Inputs[index]->Initialize(context);
		m_Result = false;
	}

	void AndNode::ShutdownInternal(GraphContext& context)
	{
		for (uint32_t index = 0; index < m_InputCount; index++)
			m_Inputs[index]->Shutdown(context);
		BoolValueNode::ShutdownInternal(context);
	}

	void AndNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			m_Result = true;
			for (uint32_t index = 0; index < m_InputCount; index++)
			{
				if (!m_Inputs[index]->GetValue<bool>(context))
				{
					m_Result = false;
					break;
				}
			}
		}
		*static_cast<bool*>(outValue) = m_Result;
	}

	OrNode::OrNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation)
	{
		m_InputCount = GatherInputs(instantiation, m_Inputs);
	}

	void OrNode::InitializeInternal(GraphContext& context)
	{
		BoolValueNode::InitializeInternal(context);
		for (uint32_t index = 0; index < m_InputCount; index++)
			m_Inputs[index]->Initialize(context);
		m_Result = false;
	}

	void OrNode::ShutdownInternal(GraphContext& context)
	{
		for (uint32_t index = 0; index < m_InputCount; index++)
			m_Inputs[index]->Shutdown(context);
		BoolValueNode::ShutdownInternal(context);
	}

	void OrNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			m_Result = false;
			for (uint32_t index = 0; index < m_InputCount; index++)
			{
				if (m_Inputs[index]->GetValue<bool>(context))
				{
					m_Result = true;
					break;
				}
			}
		}
		*static_cast<bool*>(outValue) = m_Result;
	}

	NotNode::NotNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation), m_Input(instantiation.GetInput<BoolValueNode>(0))
	{
	}

	void NotNode::InitializeInternal(GraphContext& context)
	{
		BoolValueNode::InitializeInternal(context);
		if (m_Input)
			m_Input->Initialize(context);
		m_Result = false;
	}

	void NotNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Input)
			m_Input->Shutdown(context);
		BoolValueNode::ShutdownInternal(context);
	}

	void NotNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			m_Result = m_Input ? !m_Input->GetValue<bool>(context) : true;
		}
		*static_cast<bool*>(outValue) = m_Result;
	}

	void RegisterBoolNodes(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor andNode = MakeAnimationNodeDescriptor<AndNode>(AndNode::c_TypeName, "Values/Bool", GraphValueType::Bool,
			"True when every input is true (read in order, stopping at the first false)");
		andNode.DynamicInputs = MakeConditionPins();
		Register(registry, std::move(andNode));

		AnimationNodeDescriptor orNode = MakeAnimationNodeDescriptor<OrNode>(OrNode::c_TypeName, "Values/Bool", GraphValueType::Bool,
			"True when any input is true (read in order, stopping at the first true)");
		orNode.DynamicInputs = MakeConditionPins();
		Register(registry, std::move(orNode));

		AnimationNodeDescriptor notNode = MakeAnimationNodeDescriptor<NotNode>(NotNode::c_TypeName, "Values/Bool", GraphValueType::Bool, "The input negated");
		notNode.Inputs = { { "Input", GraphValueType::Bool, true, "The condition to negate" } };
		Register(registry, std::move(notNode));
	}

}
