// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Floats.h
#pragma once

#include "Strata/Animation/Graph/Easing.h"
#include "Strata/Animation/Graph/GraphNode.h"

#include <cstdint>

namespace Strata
{

	class AnimationNodeRegistry;

	// The Float value nodes (Esoterica's). Each computes its value once per update (cached: a value several nodes read is
	// computed once) and outputs finite values only: a result that is not finite (an overflow) is 0.

	// "FloatCompare": Value compared with Comparand (or, unconnected, the Comparison Value property).
	class FloatCompareNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "FloatCompare";
		enum class Comparison : uint8_t
		{
			GreaterOrEqual = 0,
			LessOrEqual,
			NearEqual, // |a - b| <= Epsilon
			Greater,
			Less
		};

		explicit FloatCompareNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		FloatValueNode* m_Input = nullptr;
		FloatValueNode* m_Comparand = nullptr;
		Comparison m_Comparison = Comparison::GreaterOrEqual;
		float m_Epsilon = 0.0f;
		float m_Value = 0.0f;
		bool m_Result = false;
	};

	// "FloatRangeCompare": whether Value lies in [Min, Max] (Inclusive) or (Min, Max).
	class FloatRangeCompareNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "FloatRangeCompare";
		explicit FloatRangeCompareNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		FloatValueNode* m_Input = nullptr;
		float m_Min = 0.0f;
		float m_Max = 1.0f;
		bool m_Inclusive = true;
		bool m_Result = false;
	};

	// "FloatMath": A op B (B: the input, or, unconnected, the ValueB property; unary operators read A alone), then
	// optionally made absolute and negated. Division and modulo by (nearly) zero give 0.
	class FloatMathNode : public FloatValueNode
	{
	public:
		static constexpr const char* c_TypeName = "FloatMath";
		enum class Operator : uint8_t
		{
			Add = 0,
			Subtract,
			Multiply,
			Divide,
			Modulo,                // fmod (the sign of A)
			Abs,
			Negate,
			Floor,
			Ceiling,
			IntegerPart,           // Floor, as Esoterica's
			FractionalPart,        // modf's fraction (the sign of A)
			InverseFractionalPart  // 1 - FractionalPart
		};

		explicit FloatMathNode(const AnimationNodeInstantiation& instantiation);
		// The operation without a node (what an update computes before ReturnAbsolute and ReturnNegated).
		static float Compute(Operator op, float a, float b);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		FloatValueNode* m_A = nullptr;
		FloatValueNode* m_B = nullptr;
		Operator m_Operator = Operator::Add;
		float m_ValueB = 0.0f;
		bool m_ReturnAbsolute = false;
		bool m_ReturnNegated = false;
		float m_Value = 0.0f;
	};

	// "FloatRemap": Value's place in [InputBegin, InputEnd] (clamped to it) carried to [OutputBegin, OutputEnd]. Either range
	// may run downwards. An input range of no length gives OutputBegin below InputBegin and OutputEnd from it on.
	class FloatRemapNode : public FloatValueNode
	{
	public:
		static constexpr const char* c_TypeName = "FloatRemap";
		explicit FloatRemapNode(const AnimationNodeInstantiation& instantiation);
		static float Remap(float value, float inputBegin, float inputEnd, float outputBegin, float outputEnd);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		FloatValueNode* m_Input = nullptr;
		float m_InputBegin = 0.0f;
		float m_InputEnd = 1.0f;
		float m_OutputBegin = 0.0f;
		float m_OutputEnd = 1.0f;
		float m_Value = 0.0f;
	};

	// "FloatClamp": Value clamped to [Min, Max] (the two in either order).
	class FloatClampNode : public FloatValueNode
	{
	public:
		static constexpr const char* c_TypeName = "FloatClamp";
		explicit FloatClampNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		FloatValueNode* m_Input = nullptr;
		float m_Min = 0.0f;
		float m_Max = 1.0f;
		float m_Value = 0.0f;
	};

	// "FloatEase": follows Value over EaseTime seconds along the Easing curve. It starts at the input's value (or StartValue
	// when UseStartValue is set) when it is initialized; when the input changes, it eases from where it is to the new value
	// from the start of the curve; within 0.01 of the input it snaps to it (Esoterica's). An EaseTime of 0 follows at once.
	class FloatEaseNode : public FloatValueNode
	{
	public:
		static constexpr const char* c_TypeName = "FloatEase";
		static constexpr float c_SnapDistance = 0.01f;
		explicit FloatEaseNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		FloatValueNode* m_Input = nullptr;
		EasingOperation m_Easing = EasingOperation::Linear;
		float m_EaseTime = 1.0f;
		float m_StartValue = 0.0f;
		bool m_UseStartValue = false;
		float m_EaseBegin = 0.0f;
		float m_EaseEnd = 0.0f;
		float m_CurrentValue = 0.0f;
		float m_CurrentEaseTime = 0.0f;
	};

	// "FloatSwitch": the True input (or TrueValue) while Switch is true, else the False input (or FalseValue). Only the
	// chosen input is read.
	class FloatSwitchNode : public FloatValueNode
	{
	public:
		static constexpr const char* c_TypeName = "FloatSwitch";
		explicit FloatSwitchNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		BoolValueNode* m_Switch = nullptr;
		FloatValueNode* m_True = nullptr;
		FloatValueNode* m_False = nullptr;
		float m_TrueValue = 1.0f;
		float m_FalseValue = 0.0f;
		float m_Value = 0.0f;
	};

	// Registers the Float value node types.
	void RegisterFloatNodes(AnimationNodeRegistry& registry);

}
