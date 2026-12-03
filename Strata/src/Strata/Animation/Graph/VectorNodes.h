// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Vectors.h
#pragma once

#include "Strata/Animation/Graph/GraphNode.h"

#include <cstdint>

namespace Strata
{

	class AnimationNodeRegistry;

	// "VectorInfo" (Esoterica's VectorInfoNode): a Float from a Vector, computed once per update: one of its components or
	// its length. Esoterica's horizontal and vertical angles to the character's forward are not ported: they need the
	// forward axis of a character, which Strata's graphs do not fix. A value that is not finite is 0.
	class VectorInfoNode : public FloatValueNode
	{
	public:
		static constexpr const char* c_TypeName = "VectorInfo";
		enum class Info : uint8_t
		{
			X = 0,
			Y,
			Z,
			Length
		};

		explicit VectorInfoNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		VectorValueNode* m_Input = nullptr;
		Info m_Info = Info::X;
		float m_Value = 0.0f;
	};

	// Registers the Vector value node types.
	void RegisterVectorNodes(AnimationNodeRegistry& registry);

}
