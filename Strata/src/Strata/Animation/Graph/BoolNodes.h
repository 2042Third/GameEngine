// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Bools.h
#pragma once

#include "Strata/Animation/Graph/GraphNode.h"

#include <array>
#include <cstdint>

namespace Strata
{

	class AnimationNodeRegistry;

	// "And" and "Or": the conjunction and disjunction of their Bool inputs Input0, Input1... (2 to c_MaxInputs). Inputs are
	// read in order and the reading stops at the first that decides the result (as Esoterica's), so a trigger behind a
	// later input is not read then.
	class AndNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "And";
		static constexpr uint32_t c_MaxInputs = 16;
		explicit AndNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		std::array<BoolValueNode*, c_MaxInputs> m_Inputs {};
		uint32_t m_InputCount = 0;
		bool m_Result = false;
	};

	class OrNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "Or";
		static constexpr uint32_t c_MaxInputs = AndNode::c_MaxInputs;
		explicit OrNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		std::array<BoolValueNode*, c_MaxInputs> m_Inputs {};
		uint32_t m_InputCount = 0;
		bool m_Result = false;
	};

	// "Not": the negation of its Bool input.
	class NotNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "Not";
		explicit NotNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		BoolValueNode* m_Input = nullptr;
		bool m_Result = false;
	};

	// Registers And, Or and Not.
	void RegisterBoolNodes(AnimationNodeRegistry& registry);

}
