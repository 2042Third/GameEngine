// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Vectors.h
#pragma once

#include "Strata/Animation/Graph/GraphNode.h"

#include <glm/glm.hpp>

#include <cstdint>

namespace Strata
{

	class AnimationNodeRegistry;

	// "VectorInfo" (Esoterica's VectorInfoNode): a Float from a Vector, computed once per update: one of its components, its
	// length, or its angle in degrees to the character's forward. The vector is taken in character space, where the forward
	// is +Z and up is +Y (the axes root motion turns about): AngleHorizontal is the turn about +Y from the forward to the
	// vector's horizontal part (positive toward +X, in (-180, 180]), AngleVertical the vector's elevation above the
	// horizontal plane (positive up, in [-90, 90]). The angles of a vector near zero (every component within 1e-6), and the
	// horizontal angle of one pointing straight up or down, are 0. A value that is not finite is 0.
	class VectorInfoNode : public FloatValueNode
	{
	public:
		static constexpr const char* c_TypeName = "VectorInfo";
		enum class Info : uint8_t
		{
			X = 0,
			Y,
			Z,
			Length,
			AngleHorizontal,
			AngleVertical
		};

		explicit VectorInfoNode(const AnimationNodeInstantiation& instantiation);

		// What the node outputs for `vector` (exposed for tests).
		static float Compute(Info info, const glm::vec3& vector);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		VectorValueNode* m_Input = nullptr;
		Info m_Info = Info::X;
		float m_Value = 0.0f;
	};

	// "VectorCreate" (Esoterica's VectorCreateNode): a Vector made of its optional Vector input (zero without one) with the
	// components its optional X, Y and Z Float inputs give replaced, computed once per update.
	class VectorCreateNode : public VectorValueNode
	{
	public:
		static constexpr const char* c_TypeName = "VectorCreate";

		explicit VectorCreateNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		VectorValueNode* m_Vector = nullptr;
		FloatValueNode* m_X = nullptr;
		FloatValueNode* m_Y = nullptr;
		FloatValueNode* m_Z = nullptr;
		glm::vec3 m_Value = glm::vec3(0.0f);
	};

	// "VectorNegate" (Esoterica's VectorNegateNode): its Vector input negated, computed once per update.
	class VectorNegateNode : public VectorValueNode
	{
	public:
		static constexpr const char* c_TypeName = "VectorNegate";

		explicit VectorNegateNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		VectorValueNode* m_Input = nullptr;
		glm::vec3 m_Value = glm::vec3(0.0f);
	};

	// Registers the Vector value node types.
	void RegisterVectorNodes(AnimationNodeRegistry& registry);

}
