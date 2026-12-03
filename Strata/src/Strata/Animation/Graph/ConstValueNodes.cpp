// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_ConstValues.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/ConstValueNodes.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Core/Assert.h"

namespace Strata
{

	namespace
	{

		// The Value property of every constant node.
		constexpr uint32_t c_ValueProperty = 0;

		template<typename Node>
		void RegisterConstNode(AnimationNodeRegistry& registry, GraphValueType output, AnimationNodePropertyDescriptor value, const char* description)
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<Node>(Node::c_TypeName, "Values/Constants", output, description);
			descriptor.Properties.push_back(std::move(value));
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			ST_CORE_VERIFY(registered, "{}", error);
		}

	}

	ConstBoolNode::ConstBoolNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation), m_Value(instantiation.Node.GetBool(c_ValueProperty))
	{
	}

	void ConstBoolNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		*static_cast<bool*>(outValue) = m_Value;
	}

	ConstFloatNode::ConstFloatNode(const AnimationNodeInstantiation& instantiation)
		: FloatValueNode(instantiation), m_Value(instantiation.Node.GetFloat(c_ValueProperty))
	{
	}

	void ConstFloatNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		*static_cast<float*>(outValue) = m_Value;
	}

	ConstIDNode::ConstIDNode(const AnimationNodeInstantiation& instantiation)
		: IDValueNode(instantiation), m_Value(MakeAnimationID(instantiation.Node.GetString(c_ValueProperty)))
	{
	}

	void ConstIDNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		*static_cast<AnimationID*>(outValue) = m_Value;
	}

	ConstVectorNode::ConstVectorNode(const AnimationNodeInstantiation& instantiation)
		: VectorValueNode(instantiation), m_Value(instantiation.Node.GetVector(c_ValueProperty))
	{
	}

	void ConstVectorNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		*static_cast<glm::vec3*>(outValue) = m_Value;
	}

	void RegisterConstValueNodes(AnimationNodeRegistry& registry)
	{
		RegisterConstNode<ConstBoolNode>(registry, GraphValueType::Bool, AnimationNodeProperty::Bool("Value", false, "The value"), "A constant Bool");
		RegisterConstNode<ConstFloatNode>(registry, GraphValueType::Float, AnimationNodeProperty::Float("Value", 0.0f, 0.0f, 0.0f, "The value"),
			"A constant Float");
		RegisterConstNode<ConstIDNode>(registry, GraphValueType::ID, AnimationNodeProperty::EventID("Value", "The id (empty: no id)"), "A constant ID");
		RegisterConstNode<ConstVectorNode>(registry, GraphValueType::Vector, AnimationNodeProperty::Vector("Value", glm::vec3(0.0f), "The value"),
			"A constant Vector");
	}

}
