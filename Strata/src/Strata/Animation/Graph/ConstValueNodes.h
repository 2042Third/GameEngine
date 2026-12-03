// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_ConstValues.h
#pragma once

#include "Strata/Animation/Graph/GraphNode.h"

#include <glm/glm.hpp>

namespace Strata
{

	class AnimationNodeRegistry;

	// The constant value nodes: each outputs its Value property (ConstID the id of its text, MakeAnimationID).

	class ConstBoolNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "ConstBool";
		explicit ConstBoolNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		bool m_Value = false;
	};

	class ConstFloatNode : public FloatValueNode
	{
	public:
		static constexpr const char* c_TypeName = "ConstFloat";
		explicit ConstFloatNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		float m_Value = 0.0f;
	};

	class ConstIDNode : public IDValueNode
	{
	public:
		static constexpr const char* c_TypeName = "ConstID";
		explicit ConstIDNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		AnimationID m_Value = c_NoAnimationID;
	};

	class ConstVectorNode : public VectorValueNode
	{
	public:
		static constexpr const char* c_TypeName = "ConstVector";
		explicit ConstVectorNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		glm::vec3 m_Value = glm::vec3(0.0f);
	};

	// Registers the constant value node types.
	void RegisterConstValueNodes(AnimationNodeRegistry& registry);

}
