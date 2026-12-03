// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Parameters.h
#pragma once

#include "Strata/Animation/Graph/GraphNode.h"

#include <cstdint>

namespace Strata
{

	class AnimationNodeRegistry;

	// The parameter nodes (Esoterica's control parameters): each outputs the current value of the graph parameter its
	// Parameter property names (GraphContext::Parameters), of its own type. FloatParameter, BoolParameter, VectorParameter,
	// IDParameter and TargetParameter read parameters of their type; TriggerParameter reads a Trigger as a Bool, which the
	// node that acts on it consumes (Consume: a transition that fires, a Clip node it restarts).

	// The parameter a parameter node reads: its index in the definition's order, or -1.
	class ParameterNodeIndex
	{
	public:
		explicit ParameterNodeIndex(const AnimationNodeInstantiation& instantiation);
		int32_t Get() const { return m_Index; }
		// The parameter's value in this update, or null without one.
		GraphParameterValue* Find(GraphContext& context) const;
	private:
		int32_t m_Index = -1;
	};

	class FloatParameterNode : public FloatValueNode
	{
	public:
		static constexpr const char* c_TypeName = "FloatParameter";
		explicit FloatParameterNode(const AnimationNodeInstantiation& instantiation);
		int32_t GetParameterIndex() const { return m_Parameter.Get(); }
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		ParameterNodeIndex m_Parameter;
	};

	class BoolParameterNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "BoolParameter";
		explicit BoolParameterNode(const AnimationNodeInstantiation& instantiation);
		int32_t GetParameterIndex() const { return m_Parameter.Get(); }
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		ParameterNodeIndex m_Parameter;
	};

	class TriggerParameterNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "TriggerParameter";
		explicit TriggerParameterNode(const AnimationNodeInstantiation& instantiation);
		int32_t GetParameterIndex() const { return m_Parameter.Get(); }
		// Resets the trigger: it reads false until it is set again.
		void Consume(GraphContext& context) const;
		// Whether it was read in the context's update and read true (a transition consumes only the triggers that helped it
		// fire).
		bool WasReadTrue(const GraphContext& context) const { return m_ReadTrue && m_ReadUpdateID == context.UpdateID; }
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		ParameterNodeIndex m_Parameter;
		uint32_t m_ReadUpdateID = 0; // The update it was last read in, and what it read
		bool m_ReadTrue = false;
	};

	class VectorParameterNode : public VectorValueNode
	{
	public:
		static constexpr const char* c_TypeName = "VectorParameter";
		explicit VectorParameterNode(const AnimationNodeInstantiation& instantiation);
		int32_t GetParameterIndex() const { return m_Parameter.Get(); }
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		ParameterNodeIndex m_Parameter;
	};

	class IDParameterNode : public IDValueNode
	{
	public:
		static constexpr const char* c_TypeName = "IDParameter";
		explicit IDParameterNode(const AnimationNodeInstantiation& instantiation);
		int32_t GetParameterIndex() const { return m_Parameter.Get(); }
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		ParameterNodeIndex m_Parameter;
	};

	class TargetParameterNode : public TargetValueNode
	{
	public:
		static constexpr const char* c_TypeName = "TargetParameter";
		explicit TargetParameterNode(const AnimationNodeInstantiation& instantiation);
		int32_t GetParameterIndex() const { return m_Parameter.Get(); }
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		ParameterNodeIndex m_Parameter;
	};

	// Registers the parameter node types.
	void RegisterParameterNodes(AnimationNodeRegistry& registry);

}
