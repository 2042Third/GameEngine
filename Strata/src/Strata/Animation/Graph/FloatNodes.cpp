// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Floats.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/FloatNodes.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Core/Assert.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace Strata
{

	namespace
	{

		// Divisors closer to 0 than this give 0 (Esoterica's Math::IsNearZero).
		constexpr float c_NearZero = 1.0e-6f;

		float Finite(float value)
		{
			return std::isfinite(value) ? value : 0.0f;
		}

		void Register(AnimationNodeRegistry& registry, AnimationNodeDescriptor descriptor)
		{
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			ST_CORE_VERIFY(registered, "{}", error);
		}

		template<typename T>
		T EnumOf(int32_t value, T last)
		{
			return value >= 0 && value <= static_cast<int32_t>(last) ? static_cast<T>(value) : T {};
		}

		AnimationNodePropertyDescriptor UnboundedFloat(std::string name, float defaultValue, std::string tooltip)
		{
			// Equal bounds leave a Float property unbounded (finite).
			return AnimationNodeProperty::Float(std::move(name), defaultValue, 0.0f, 0.0f, std::move(tooltip));
		}

		std::vector<std::string> GetEasingOptions()
		{
			std::vector<std::string> options;
			for (uint32_t index = 0; index < Easing::c_OperationCount; index++)
				options.emplace_back(Easing::GetNames()[index]);
			return options;
		}

		// Property and input indices of the descriptors below.
		namespace CompareIndex
		{
			constexpr uint32_t c_Comparison = 0, c_Value = 1, c_Epsilon = 2;
			constexpr uint32_t c_Input = 0, c_Comparand = 1;
		}
		namespace RangeCompareIndex
		{
			constexpr uint32_t c_Min = 0, c_Max = 1, c_Inclusive = 2;
		}
		namespace MathIndex
		{
			constexpr uint32_t c_Operator = 0, c_ValueB = 1, c_ReturnAbsolute = 2, c_ReturnNegated = 3;
			constexpr uint32_t c_A = 0, c_B = 1;
		}
		namespace RemapIndex
		{
			constexpr uint32_t c_InputBegin = 0, c_InputEnd = 1, c_OutputBegin = 2, c_OutputEnd = 3;
		}
		namespace ClampIndex
		{
			constexpr uint32_t c_Min = 0, c_Max = 1;
		}
		namespace EaseIndex
		{
			constexpr uint32_t c_Easing = 0, c_EaseTime = 1, c_UseStartValue = 2, c_StartValue = 3;
		}
		namespace SwitchIndex
		{
			constexpr uint32_t c_TrueValue = 0, c_FalseValue = 1;
			constexpr uint32_t c_Switch = 0, c_True = 1, c_False = 2;
		}

		bool IsUnaryOperator(FloatMathNode::Operator op)
		{
			return op >= FloatMathNode::Operator::Abs;
		}

	}

	// FloatCompare

	FloatCompareNode::FloatCompareNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation), m_Input(instantiation.GetInput<FloatValueNode>(CompareIndex::c_Input)),
		  m_Comparand(instantiation.GetInput<FloatValueNode>(CompareIndex::c_Comparand))
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_Comparison = EnumOf(node.GetInt(CompareIndex::c_Comparison), Comparison::Less);
		m_Value = node.GetFloat(CompareIndex::c_Value);
		m_Epsilon = std::abs(node.GetFloat(CompareIndex::c_Epsilon));
	}

	void FloatCompareNode::InitializeInternal(GraphContext& context)
	{
		BoolValueNode::InitializeInternal(context);
		if (m_Input)
			m_Input->Initialize(context);
		if (m_Comparand)
			m_Comparand->Initialize(context);
		m_Result = false;
	}

	void FloatCompareNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Comparand)
			m_Comparand->Shutdown(context);
		if (m_Input)
			m_Input->Shutdown(context);
		BoolValueNode::ShutdownInternal(context);
	}

	void FloatCompareNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			const float a = m_Input ? m_Input->GetValue<float>(context) : 0.0f;
			const float b = m_Comparand ? m_Comparand->GetValue<float>(context) : m_Value;
			switch (m_Comparison)
			{
				case Comparison::GreaterOrEqual: m_Result = a >= b; break;
				case Comparison::LessOrEqual: m_Result = a <= b; break;
				case Comparison::NearEqual: m_Result = std::abs(a - b) <= m_Epsilon; break;
				case Comparison::Greater: m_Result = a > b; break;
				case Comparison::Less: m_Result = a < b; break;
			}
		}
		*static_cast<bool*>(outValue) = m_Result;
	}

	// FloatRangeCompare

	FloatRangeCompareNode::FloatRangeCompareNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation), m_Input(instantiation.GetInput<FloatValueNode>(0))
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_Min = node.GetFloat(RangeCompareIndex::c_Min);
		m_Max = node.GetFloat(RangeCompareIndex::c_Max);
		m_Inclusive = node.GetBool(RangeCompareIndex::c_Inclusive);
	}

	void FloatRangeCompareNode::InitializeInternal(GraphContext& context)
	{
		BoolValueNode::InitializeInternal(context);
		if (m_Input)
			m_Input->Initialize(context);
		m_Result = false;
	}

	void FloatRangeCompareNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Input)
			m_Input->Shutdown(context);
		BoolValueNode::ShutdownInternal(context);
	}

	void FloatRangeCompareNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			const float value = m_Input ? m_Input->GetValue<float>(context) : 0.0f;
			m_Result = m_Inclusive ? (value >= m_Min && value <= m_Max) : (value > m_Min && value < m_Max);
		}
		*static_cast<bool*>(outValue) = m_Result;
	}

	// FloatMath

	FloatMathNode::FloatMathNode(const AnimationNodeInstantiation& instantiation)
		: FloatValueNode(instantiation), m_A(instantiation.GetInput<FloatValueNode>(MathIndex::c_A)), m_B(instantiation.GetInput<FloatValueNode>(MathIndex::c_B))
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_Operator = EnumOf(node.GetInt(MathIndex::c_Operator), Operator::InverseFractionalPart);
		m_ValueB = node.GetFloat(MathIndex::c_ValueB);
		m_ReturnAbsolute = node.GetBool(MathIndex::c_ReturnAbsolute);
		m_ReturnNegated = node.GetBool(MathIndex::c_ReturnNegated);
	}

	float FloatMathNode::Compute(Operator op, float a, float b)
	{
		switch (op)
		{
			case Operator::Add: return a + b;
			case Operator::Subtract: return a - b;
			case Operator::Multiply: return a * b;
			case Operator::Divide: return std::abs(b) <= c_NearZero ? 0.0f : a / b;
			case Operator::Modulo: return std::abs(b) <= c_NearZero ? 0.0f : std::fmod(a, b);
			case Operator::Abs: return std::abs(a);
			case Operator::Negate: return -a;
			case Operator::Floor: return std::floor(a);
			case Operator::Ceiling: return std::ceil(a);
			case Operator::IntegerPart: return std::floor(a);
			case Operator::FractionalPart:
			{
				float integer = 0.0f;
				return std::modf(a, &integer);
			}
			case Operator::InverseFractionalPart:
			{
				float integer = 0.0f;
				return 1.0f - std::modf(a, &integer);
			}
		}
		return 0.0f;
	}

	void FloatMathNode::InitializeInternal(GraphContext& context)
	{
		FloatValueNode::InitializeInternal(context);
		if (m_A)
			m_A->Initialize(context);
		if (m_B)
			m_B->Initialize(context);
	}

	void FloatMathNode::ShutdownInternal(GraphContext& context)
	{
		if (m_B)
			m_B->Shutdown(context);
		if (m_A)
			m_A->Shutdown(context);
		FloatValueNode::ShutdownInternal(context);
	}

	void FloatMathNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			const float a = m_A ? m_A->GetValue<float>(context) : 0.0f;
			// Unary operators read A alone (B is not updated, as Esoterica reads it but ignores it).
			const float b = IsUnaryOperator(m_Operator) ? 0.0f : (m_B ? m_B->GetValue<float>(context) : m_ValueB);
			float value = Compute(m_Operator, a, b);
			if (m_ReturnAbsolute)
				value = std::abs(value);
			if (m_ReturnNegated)
				value = -value;
			m_Value = Finite(value);
		}
		*static_cast<float*>(outValue) = m_Value;
	}

	// FloatRemap

	FloatRemapNode::FloatRemapNode(const AnimationNodeInstantiation& instantiation)
		: FloatValueNode(instantiation), m_Input(instantiation.GetInput<FloatValueNode>(0))
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_InputBegin = node.GetFloat(RemapIndex::c_InputBegin);
		m_InputEnd = node.GetFloat(RemapIndex::c_InputEnd);
		m_OutputBegin = node.GetFloat(RemapIndex::c_OutputBegin);
		m_OutputEnd = node.GetFloat(RemapIndex::c_OutputEnd);
	}

	float FloatRemapNode::Remap(float value, float inputBegin, float inputEnd, float outputBegin, float outputEnd)
	{
		const float inputLength = inputEnd - inputBegin;
		float fraction = 0.0f;
		if (inputLength == 0.0f)
			fraction = value < inputBegin ? 0.0f : 1.0f;
		else
			fraction = std::clamp((value - inputBegin) / inputLength, 0.0f, 1.0f);
		return Finite(outputBegin + fraction * (outputEnd - outputBegin));
	}

	void FloatRemapNode::InitializeInternal(GraphContext& context)
	{
		FloatValueNode::InitializeInternal(context);
		if (m_Input)
			m_Input->Initialize(context);
	}

	void FloatRemapNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Input)
			m_Input->Shutdown(context);
		FloatValueNode::ShutdownInternal(context);
	}

	void FloatRemapNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			const float value = m_Input ? m_Input->GetValue<float>(context) : 0.0f;
			m_Value = Remap(value, m_InputBegin, m_InputEnd, m_OutputBegin, m_OutputEnd);
		}
		*static_cast<float*>(outValue) = m_Value;
	}

	// FloatClamp

	FloatClampNode::FloatClampNode(const AnimationNodeInstantiation& instantiation)
		: FloatValueNode(instantiation), m_Input(instantiation.GetInput<FloatValueNode>(0))
	{
		const float a = instantiation.Node.GetFloat(ClampIndex::c_Min);
		const float b = instantiation.Node.GetFloat(ClampIndex::c_Max);
		// std::clamp needs lo <= hi.
		m_Min = std::min(a, b);
		m_Max = std::max(a, b);
	}

	void FloatClampNode::InitializeInternal(GraphContext& context)
	{
		FloatValueNode::InitializeInternal(context);
		if (m_Input)
			m_Input->Initialize(context);
	}

	void FloatClampNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Input)
			m_Input->Shutdown(context);
		FloatValueNode::ShutdownInternal(context);
	}

	void FloatClampNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			const float value = m_Input ? m_Input->GetValue<float>(context) : 0.0f;
			m_Value = std::clamp(value, m_Min, m_Max);
		}
		*static_cast<float*>(outValue) = m_Value;
	}

	// FloatEase

	FloatEaseNode::FloatEaseNode(const AnimationNodeInstantiation& instantiation)
		: FloatValueNode(instantiation), m_Input(instantiation.GetInput<FloatValueNode>(0))
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_Easing = EnumOf(node.GetInt(EaseIndex::c_Easing), EasingOperation::InOutCirc);
		m_EaseTime = std::max(0.0f, node.GetFloat(EaseIndex::c_EaseTime));
		m_UseStartValue = node.GetBool(EaseIndex::c_UseStartValue);
		m_StartValue = node.GetFloat(EaseIndex::c_StartValue);
	}

	void FloatEaseNode::InitializeInternal(GraphContext& context)
	{
		FloatValueNode::InitializeInternal(context);
		if (m_Input)
			m_Input->Initialize(context);
		const float start = m_UseStartValue ? m_StartValue : (m_Input ? m_Input->GetValue<float>(context) : 0.0f);
		m_EaseBegin = start;
		m_EaseEnd = start;
		m_CurrentValue = start;
		m_CurrentEaseTime = 0.0f;
	}

	void FloatEaseNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Input)
			m_Input->Shutdown(context);
		FloatValueNode::ShutdownInternal(context);
	}

	void FloatEaseNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			const float target = m_Input ? m_Input->GetValue<float>(context) : 0.0f;
			if (std::abs(m_CurrentValue - target) <= c_SnapDistance)
			{
				m_EaseBegin = target;
				m_EaseEnd = target;
				m_CurrentValue = target;
				m_CurrentEaseTime = 0.0f;
			}
			else
			{
				// A new target eases from where the value is now, from the start of the curve.
				if (target != m_EaseEnd)
				{
					m_EaseEnd = target;
					m_EaseBegin = m_CurrentValue;
					m_CurrentEaseTime = 0.0f;
				}
				m_CurrentEaseTime += context.DeltaTime;
				const float fraction = m_EaseTime > 0.0f ? std::clamp(m_CurrentEaseTime / m_EaseTime, 0.0f, 1.0f) : 1.0f;
				m_CurrentValue = Finite(m_EaseBegin + Easing::Evaluate(m_Easing, fraction) * (m_EaseEnd - m_EaseBegin));
			}
		}
		*static_cast<float*>(outValue) = m_CurrentValue;
	}

	// FloatSwitch

	FloatSwitchNode::FloatSwitchNode(const AnimationNodeInstantiation& instantiation)
		: FloatValueNode(instantiation), m_Switch(instantiation.GetInput<BoolValueNode>(SwitchIndex::c_Switch)),
		  m_True(instantiation.GetInput<FloatValueNode>(SwitchIndex::c_True)), m_False(instantiation.GetInput<FloatValueNode>(SwitchIndex::c_False))
	{
		m_TrueValue = instantiation.Node.GetFloat(SwitchIndex::c_TrueValue);
		m_FalseValue = instantiation.Node.GetFloat(SwitchIndex::c_FalseValue);
	}

	void FloatSwitchNode::InitializeInternal(GraphContext& context)
	{
		FloatValueNode::InitializeInternal(context);
		if (m_Switch)
			m_Switch->Initialize(context);
		if (m_True)
			m_True->Initialize(context);
		if (m_False)
			m_False->Initialize(context);
	}

	void FloatSwitchNode::ShutdownInternal(GraphContext& context)
	{
		if (m_False)
			m_False->Shutdown(context);
		if (m_True)
			m_True->Shutdown(context);
		if (m_Switch)
			m_Switch->Shutdown(context);
		FloatValueNode::ShutdownInternal(context);
	}

	void FloatSwitchNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			if (m_Switch && m_Switch->GetValue<bool>(context))
				m_Value = m_True ? m_True->GetValue<float>(context) : m_TrueValue;
			else
				m_Value = m_False ? m_False->GetValue<float>(context) : m_FalseValue;
		}
		*static_cast<float*>(outValue) = m_Value;
	}

	void RegisterFloatNodes(AnimationNodeRegistry& registry)
	{
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<FloatCompareNode>(FloatCompareNode::c_TypeName, "Values/Float", GraphValueType::Bool,
				"Compares Input with Comparand (or, unconnected, with Value)");
			descriptor.Inputs = { { "Input", GraphValueType::Float, true, "The value compared" },
				{ "Comparand", GraphValueType::Float, false, "What it is compared with (unconnected: the Value property)" } };
			descriptor.Properties.push_back(AnimationNodeProperty::Enum("Comparison", { "GreaterOrEqual", "LessOrEqual", "NearEqual", "Greater", "Less" }, 0,
				"How Input is compared: NearEqual is true within Epsilon"));
			descriptor.Properties.push_back(UnboundedFloat("Value", 0.0f, "What Input is compared with while Comparand is not connected"));
			AnimationNodePropertyDescriptor epsilon = AnimationNodeProperty::Float("Epsilon", 0.0f, 0.0f, 1.0e6f, "How far apart NearEqual values may be");
			epsilon.InactiveReason = [](const AnimationNodePropertyView& node) -> std::string
			{
				return node.Get<int32_t>("Comparison", 0) == static_cast<int32_t>(FloatCompareNode::Comparison::NearEqual) ? std::string()
																														  : std::string("Only NearEqual uses it");
			};
			descriptor.Properties.push_back(std::move(epsilon));
			Register(registry, std::move(descriptor));
		}
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<FloatRangeCompareNode>(FloatRangeCompareNode::c_TypeName, "Values/Float",
				GraphValueType::Bool, "Whether Input lies between Min and Max");
			descriptor.Inputs = { { "Input", GraphValueType::Float, true, "The value tested" } };
			descriptor.Properties.push_back(UnboundedFloat("Min", 0.0f, "The range's lower end"));
			descriptor.Properties.push_back(UnboundedFloat("Max", 1.0f, "The range's upper end"));
			descriptor.Properties.push_back(AnimationNodeProperty::Bool("Inclusive", true, "Whether the ends belong to the range"));
			Register(registry, std::move(descriptor));
		}
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<FloatMathNode>(FloatMathNode::c_TypeName, "Values/Float", GraphValueType::Float,
				"A op B (unary operators read A alone); division and modulo by zero give 0");
			descriptor.Inputs = { { "A", GraphValueType::Float, true, "The first operand" },
				{ "B", GraphValueType::Float, false, "The second operand (unconnected: the ValueB property)" } };
			descriptor.Properties.push_back(AnimationNodeProperty::Enum("Operator",
				{ "Add", "Subtract", "Multiply", "Divide", "Modulo", "Abs", "Negate", "Floor", "Ceiling", "IntegerPart", "FractionalPart", "InverseFractionalPart" }, 0,
				"The operation"));
			AnimationNodePropertyDescriptor valueB = UnboundedFloat("ValueB", 0.0f, "B while the B input is not connected");
			valueB.InactiveReason = [](const AnimationNodePropertyView& node) -> std::string
			{
				return IsUnaryOperator(EnumOf(node.Get<int32_t>("Operator", 0), FloatMathNode::Operator::InverseFractionalPart))
					? std::string("The operator reads A alone")
					: std::string();
			};
			descriptor.Properties.push_back(std::move(valueB));
			descriptor.Properties.push_back(AnimationNodeProperty::Bool("ReturnAbsolute", false, "Whether the result is made absolute"));
			descriptor.Properties.push_back(AnimationNodeProperty::Bool("ReturnNegated", false, "Whether the result is negated (after ReturnAbsolute)"));
			Register(registry, std::move(descriptor));
		}
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<FloatRemapNode>(FloatRemapNode::c_TypeName, "Values/Float", GraphValueType::Float,
				"Carries Input's place in the input range (clamped to it) to the output range");
			descriptor.Inputs = { { "Input", GraphValueType::Float, true, "The value remapped" } };
			descriptor.Properties.push_back(UnboundedFloat("InputBegin", 0.0f, "The input range's start"));
			descriptor.Properties.push_back(UnboundedFloat("InputEnd", 1.0f, "The input range's end"));
			descriptor.Properties.push_back(UnboundedFloat("OutputBegin", 0.0f, "What InputBegin becomes"));
			descriptor.Properties.push_back(UnboundedFloat("OutputEnd", 1.0f, "What InputEnd becomes"));
			Register(registry, std::move(descriptor));
		}
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<FloatClampNode>(FloatClampNode::c_TypeName, "Values/Float", GraphValueType::Float,
				"Input clamped to [Min, Max]");
			descriptor.Inputs = { { "Input", GraphValueType::Float, true, "The value clamped" } };
			descriptor.Properties.push_back(UnboundedFloat("Min", 0.0f, "The lowest value"));
			descriptor.Properties.push_back(UnboundedFloat("Max", 1.0f, "The highest value"));
			Register(registry, std::move(descriptor));
		}
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<FloatEaseNode>(FloatEaseNode::c_TypeName, "Values/Float", GraphValueType::Float,
				"Follows Input over EaseTime seconds along an easing curve, starting over when Input changes");
			descriptor.Inputs = { { "Input", GraphValueType::Float, true, "The value followed" } };
			descriptor.Properties.push_back(AnimationNodeProperty::Enum("Easing", GetEasingOptions(), 0, "The curve the value eases along"));
			descriptor.Properties.push_back(AnimationNodeProperty::Float("EaseTime", 1.0f, 0.0f, 3600.0f, "Seconds to reach a new value (0: at once)"));
			descriptor.Properties.push_back(AnimationNodeProperty::Bool("UseStartValue", false, "Whether it starts at StartValue (else at Input's value)"));
			AnimationNodePropertyDescriptor startValue = UnboundedFloat("StartValue", 0.0f, "The value it starts at when UseStartValue is set");
			startValue.InactiveReason = [](const AnimationNodePropertyView& node) -> std::string
			{
				return node.Get<bool>("UseStartValue", false) ? std::string() : std::string("UseStartValue is off");
			};
			descriptor.Properties.push_back(std::move(startValue));
			Register(registry, std::move(descriptor));
		}
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<FloatSwitchNode>(FloatSwitchNode::c_TypeName, "Values/Float", GraphValueType::Float,
				"True's value while Switch is true, else False's (unconnected: TrueValue and FalseValue)");
			descriptor.Inputs = { { "Switch", GraphValueType::Bool, true, "Which value to output" },
				{ "True", GraphValueType::Float, false, "The value while Switch is true (unconnected: TrueValue)" },
				{ "False", GraphValueType::Float, false, "The value while Switch is false (unconnected: FalseValue)" } };
			descriptor.Properties.push_back(UnboundedFloat("TrueValue", 1.0f, "The value while Switch is true and True is not connected"));
			descriptor.Properties.push_back(UnboundedFloat("FalseValue", 0.0f, "The value while Switch is false and False is not connected"));
			Register(registry, std::move(descriptor));
		}
	}

}
