// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_IDs.h
#pragma once

#include "Strata/Animation/Graph/GraphNode.h"

#include <cstdint>
#include <vector>

namespace Strata
{

	class AnimationNodeRegistry;

	// "IDCompare": whether the ID input is one of the IDs list's (Matches; with an empty list: whether it is no id) or none
	// of them (DoesNotMatch).
	class IDCompareNode : public BoolValueNode
	{
	public:
		static constexpr const char* c_TypeName = "IDCompare";
		enum class Comparison : uint8_t
		{
			Matches = 0,
			DoesNotMatch
		};

		explicit IDCompareNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		IDValueNode* m_Input = nullptr;
		std::vector<AnimationID> m_IDs; // Filled when the instance is made, never resized after
		Comparison m_Comparison = Comparison::Matches;
		bool m_Result = false;
	};

	// Registers the ID value node types.
	void RegisterIDNodes(AnimationNodeRegistry& registry);

}
