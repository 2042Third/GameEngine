// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Parameters.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/ParameterNodes.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Core/Assert.h"

namespace Strata
{

	namespace
	{

		// The parameter property of every parameter node.
		constexpr uint32_t c_ParameterProperty = 0;

		template<typename Node>
		void RegisterParameterNode(AnimationNodeRegistry& registry, GraphValueType output, GraphParameterType type, const char* description)
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<Node>(Node::c_TypeName, "Parameters", output, description);
			descriptor.Properties.push_back(AnimationNodeProperty::Parameter("Parameter", GraphParameterTypeBit(type), false, "The parameter to read"));
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			ST_CORE_VERIFY(registered, "{}", error);
		}

	}

	ParameterNodeIndex::ParameterNodeIndex(const AnimationNodeInstantiation& instantiation)
		: m_Index(instantiation.Node.GetReference(c_ParameterProperty))
	{
	}

	GraphParameterValue* ParameterNodeIndex::Find(GraphContext& context) const
	{
		if (m_Index < 0 || static_cast<size_t>(m_Index) >= context.Parameters.size())
			return nullptr;
		return &context.Parameters[static_cast<size_t>(m_Index)];
	}

	FloatParameterNode::FloatParameterNode(const AnimationNodeInstantiation& instantiation)
		: FloatValueNode(instantiation), m_Parameter(instantiation)
	{
	}

	void FloatParameterNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		const GraphParameterValue* value = m_Parameter.Find(context);
		*static_cast<float*>(outValue) = value ? value->Float : 0.0f;
	}

	BoolParameterNode::BoolParameterNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation), m_Parameter(instantiation)
	{
	}

	void BoolParameterNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		const GraphParameterValue* value = m_Parameter.Find(context);
		*static_cast<bool*>(outValue) = value ? value->Bool : false;
	}

	TriggerParameterNode::TriggerParameterNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation), m_Parameter(instantiation)
	{
	}

	void TriggerParameterNode::Consume(GraphContext& context) const
	{
		if (GraphParameterValue* value = m_Parameter.Find(context))
			value->Bool = false;
	}

	void TriggerParameterNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		const GraphParameterValue* value = m_Parameter.Find(context);
		const bool set = value ? value->Bool : false;
		*static_cast<bool*>(outValue) = set;
		m_ReadUpdateID = context.UpdateID;
		m_ReadTrue = set;
	}

	VectorParameterNode::VectorParameterNode(const AnimationNodeInstantiation& instantiation)
		: VectorValueNode(instantiation), m_Parameter(instantiation)
	{
	}

	void VectorParameterNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		const GraphParameterValue* value = m_Parameter.Find(context);
		*static_cast<glm::vec3*>(outValue) = value ? value->Vector : glm::vec3(0.0f);
	}

	IDParameterNode::IDParameterNode(const AnimationNodeInstantiation& instantiation)
		: IDValueNode(instantiation), m_Parameter(instantiation)
	{
	}

	void IDParameterNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		const GraphParameterValue* value = m_Parameter.Find(context);
		*static_cast<AnimationID*>(outValue) = value ? value->ID : c_NoAnimationID;
	}

	TargetParameterNode::TargetParameterNode(const AnimationNodeInstantiation& instantiation)
		: TargetValueNode(instantiation), m_Parameter(instantiation)
	{
	}

	void TargetParameterNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		const GraphParameterValue* value = m_Parameter.Find(context);
		*static_cast<AnimationTarget*>(outValue) = value ? value->Target : AnimationTarget();
	}

	void RegisterParameterNodes(AnimationNodeRegistry& registry)
	{
		RegisterParameterNode<FloatParameterNode>(registry, GraphValueType::Float, GraphParameterType::Float, "The value of a Float parameter");
		RegisterParameterNode<BoolParameterNode>(registry, GraphValueType::Bool, GraphParameterType::Bool, "The value of a Bool parameter");
		RegisterParameterNode<TriggerParameterNode>(registry, GraphValueType::Bool, GraphParameterType::Trigger,
			"The value of a Trigger parameter: true once set, until a node acting on it (a transition, a Clip's ResetTime) consumes it");
		RegisterParameterNode<VectorParameterNode>(registry, GraphValueType::Vector, GraphParameterType::Vector, "The value of a Vector parameter");
		RegisterParameterNode<IDParameterNode>(registry, GraphValueType::ID, GraphParameterType::ID, "The value of an ID parameter");
		RegisterParameterNode<TargetParameterNode>(registry, GraphValueType::Target, GraphParameterType::Target, "The value of a Target parameter");
	}

}
