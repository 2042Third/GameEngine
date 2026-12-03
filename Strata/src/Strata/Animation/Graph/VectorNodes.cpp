// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Vectors.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/VectorNodes.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Core/Assert.h"

#include <glm/glm.hpp>

#include <cmath>
#include <string>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr uint32_t c_InfoProperty = 0;
		constexpr uint32_t c_VectorInput = 0;

	}

	VectorInfoNode::VectorInfoNode(const AnimationNodeInstantiation& instantiation)
		: FloatValueNode(instantiation), m_Input(instantiation.GetInput<VectorValueNode>(c_VectorInput))
	{
		const int32_t info = instantiation.Node.GetInt(c_InfoProperty);
		m_Info = info >= 0 && info <= static_cast<int32_t>(Info::Length) ? static_cast<Info>(info) : Info::X;
	}

	void VectorInfoNode::InitializeInternal(GraphContext& context)
	{
		FloatValueNode::InitializeInternal(context);
		if (m_Input)
			m_Input->Initialize(context);
		m_Value = 0.0f;
	}

	void VectorInfoNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Input)
			m_Input->Shutdown(context);
		FloatValueNode::ShutdownInternal(context);
	}

	void VectorInfoNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			const glm::vec3 vector = m_Input ? m_Input->GetValue<glm::vec3>(context) : glm::vec3(0.0f);
			switch (m_Info)
			{
				case Info::X: m_Value = vector.x; break;
				case Info::Y: m_Value = vector.y; break;
				case Info::Z: m_Value = vector.z; break;
				case Info::Length: m_Value = glm::length(vector); break;
			}
			// A length that overflows (components near the float limit) is no value a graph can use.
			if (!std::isfinite(m_Value))
				m_Value = 0.0f;
		}
		*static_cast<float*>(outValue) = m_Value;
	}

	void RegisterVectorNodes(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<VectorInfoNode>(VectorInfoNode::c_TypeName, "Values/Vector", GraphValueType::Float,
			"A component of Vector, or its length");
		descriptor.Inputs = { { "Vector", GraphValueType::Vector, true, "The vector read" } };
		descriptor.Properties.push_back(AnimationNodeProperty::Enum("Info", { "X", "Y", "Z", "Length" }, 0, "What of the vector is output"));
		std::string error;
		const bool registered = registry.Register(std::move(descriptor), &error);
		ST_CORE_VERIFY(registered, "{}", error);
	}

}
