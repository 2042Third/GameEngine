// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Vectors.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/VectorNodes.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Core/Assert.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr uint32_t c_InfoProperty = 0;
		constexpr uint32_t c_VectorInput = 0;
		constexpr uint32_t c_XInput = 1;
		constexpr uint32_t c_YInput = 2;
		constexpr uint32_t c_ZInput = 3;
		// Esoterica's Math::Epsilon, per component (Vector::IsNearZero3 and IsNearZero2).
		constexpr float c_NearZero = 1.0e-6f;

		bool IsNearZero(float x, float y, float z)
		{
			return std::abs(x) <= c_NearZero && std::abs(y) <= c_NearZero && std::abs(z) <= c_NearZero;
		}

	}

	////////////////////////////////////////////////////////////////////////////////
	// VectorInfo
	////////////////////////////////////////////////////////////////////////////////

	VectorInfoNode::VectorInfoNode(const AnimationNodeInstantiation& instantiation)
		: FloatValueNode(instantiation), m_Input(instantiation.GetInput<VectorValueNode>(c_VectorInput))
	{
		const int32_t info = instantiation.Node.GetInt(c_InfoProperty);
		m_Info = info >= 0 && info <= static_cast<int32_t>(Info::AngleVertical) ? static_cast<Info>(info) : Info::X;
	}

	float VectorInfoNode::Compute(Info info, const glm::vec3& vector)
	{
		float value = 0.0f;
		switch (info)
		{
			case Info::X: value = vector.x; break;
			case Info::Y: value = vector.y; break;
			case Info::Z: value = vector.z; break;
			case Info::Length: value = glm::length(vector); break;
			case Info::AngleHorizontal:
			case Info::AngleVertical:
			{
				// Esoterica's angles to its forward (-Y, Z up) in Strata's character space (forward +Z, Y up). A vector near zero has
				// no direction.
				if (IsNearZero(vector.x, vector.y, vector.z))
					break;
				const float length = glm::length(vector);
				if (!(length > 0.0f) || !std::isfinite(length))
					break;
				const glm::vec3 direction = vector / length;
				if (info == Info::AngleVertical)
				{
					// The elevation of the direction minus the forward's (0): Math::CalculatePitchAngleBetweenUnitVectors.
					value = glm::degrees(std::asin(std::clamp(direction.y, -1.0f, 1.0f)));
					break;
				}
				// Math::CalculateYawAngleBetweenVectors: the angle between the horizontal parts, negative when the turn from the
				// forward to the vector is clockwise about up (toward -X).
				if (IsNearZero(direction.x, 0.0f, direction.z))
					break;
				const glm::vec2 horizontal = glm::normalize(glm::vec2(direction.x, direction.z));
				const float angle = glm::degrees(std::acos(std::clamp(horizontal.y, -1.0f, 1.0f)));
				value = direction.x < 0.0f ? -angle : angle;
				break;
			}
		}
		// A length that overflows (components near the float limit) is no value a graph can use.
		return std::isfinite(value) ? value : 0.0f;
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
			m_Value = Compute(m_Info, m_Input ? m_Input->GetValue<glm::vec3>(context) : glm::vec3(0.0f));
		}
		*static_cast<float*>(outValue) = m_Value;
	}

	////////////////////////////////////////////////////////////////////////////////
	// VectorCreate
	////////////////////////////////////////////////////////////////////////////////

	VectorCreateNode::VectorCreateNode(const AnimationNodeInstantiation& instantiation)
		: VectorValueNode(instantiation),
		  m_Vector(instantiation.GetInput<VectorValueNode>(c_VectorInput)),
		  m_X(instantiation.GetInput<FloatValueNode>(c_XInput)),
		  m_Y(instantiation.GetInput<FloatValueNode>(c_YInput)),
		  m_Z(instantiation.GetInput<FloatValueNode>(c_ZInput))
	{
	}

	void VectorCreateNode::InitializeInternal(GraphContext& context)
	{
		VectorValueNode::InitializeInternal(context);
		for (GraphNode* input : { static_cast<GraphNode*>(m_Vector), static_cast<GraphNode*>(m_X), static_cast<GraphNode*>(m_Y), static_cast<GraphNode*>(m_Z) })
		{
			if (input)
				input->Initialize(context);
		}
		m_Value = glm::vec3(0.0f);
	}

	void VectorCreateNode::ShutdownInternal(GraphContext& context)
	{
		for (GraphNode* input : { static_cast<GraphNode*>(m_Vector), static_cast<GraphNode*>(m_X), static_cast<GraphNode*>(m_Y), static_cast<GraphNode*>(m_Z) })
		{
			if (input)
				input->Shutdown(context);
		}
		VectorValueNode::ShutdownInternal(context);
	}

	void VectorCreateNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			m_Value = m_Vector ? m_Vector->GetValue<glm::vec3>(context) : glm::vec3(0.0f);
			if (m_X)
				m_Value.x = m_X->GetValue<float>(context);
			if (m_Y)
				m_Value.y = m_Y->GetValue<float>(context);
			if (m_Z)
				m_Value.z = m_Z->GetValue<float>(context);
		}
		*static_cast<glm::vec3*>(outValue) = m_Value;
	}

	////////////////////////////////////////////////////////////////////////////////
	// VectorNegate
	////////////////////////////////////////////////////////////////////////////////

	VectorNegateNode::VectorNegateNode(const AnimationNodeInstantiation& instantiation)
		: VectorValueNode(instantiation), m_Input(instantiation.GetInput<VectorValueNode>(c_VectorInput))
	{
	}

	void VectorNegateNode::InitializeInternal(GraphContext& context)
	{
		VectorValueNode::InitializeInternal(context);
		if (m_Input)
			m_Input->Initialize(context);
		m_Value = glm::vec3(0.0f);
	}

	void VectorNegateNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Input)
			m_Input->Shutdown(context);
		VectorValueNode::ShutdownInternal(context);
	}

	void VectorNegateNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			m_Value = m_Input ? -m_Input->GetValue<glm::vec3>(context) : glm::vec3(0.0f);
		}
		*static_cast<glm::vec3*>(outValue) = m_Value;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Registration
	////////////////////////////////////////////////////////////////////////////////

	void RegisterVectorNodes(AnimationNodeRegistry& registry)
	{
		const auto add = [&registry](AnimationNodeDescriptor descriptor)
		{
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			ST_CORE_VERIFY(registered, "{}", error);
		};

		AnimationNodeDescriptor info = MakeAnimationNodeDescriptor<VectorInfoNode>(VectorInfoNode::c_TypeName, "Values/Vector", GraphValueType::Float,
			"A component of Vector, its length, or its angle to the character's forward (+Z) in degrees");
		info.Inputs = { { "Vector", GraphValueType::Vector, true, "The vector read (in character space for the angles)" } };
		info.Properties.push_back(AnimationNodeProperty::Enum("Info", { "X", "Y", "Z", "Length", "AngleHorizontal", "AngleVertical" }, 0,
			"What of the vector is output: a component, its length, the turn about +Y from +Z to it (positive toward +X) or its "
			"elevation above the horizontal plane"));
		add(std::move(info));

		AnimationNodeDescriptor create = MakeAnimationNodeDescriptor<VectorCreateNode>(VectorCreateNode::c_TypeName, "Values/Vector", GraphValueType::Vector,
			"A vector from Vector (zero when unconnected) with the components X, Y and Z give replaced");
		create.Inputs = { { "Vector", GraphValueType::Vector, false, "The vector the components start from (zero when unconnected)" },
			{ "X", GraphValueType::Float, false, "Replaces the X component when connected" },
			{ "Y", GraphValueType::Float, false, "Replaces the Y component when connected" },
			{ "Z", GraphValueType::Float, false, "Replaces the Z component when connected" } };
		add(std::move(create));

		AnimationNodeDescriptor negate = MakeAnimationNodeDescriptor<VectorNegateNode>(VectorNegateNode::c_TypeName, "Values/Vector", GraphValueType::Vector,
			"Vector negated");
		negate.Inputs = { { "Vector", GraphValueType::Vector, true, "The vector negated" } };
		add(std::move(negate));
	}

}
