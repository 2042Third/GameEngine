#include "stpch.h"
#include "Strata/Animation/Graph/AnimationGraphNodes.h"

#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/FootIKNode.h"
#include "Strata/Animation/Graph/ReferencePoseNode.h"
#include "Strata/Animation/Graph/TwoBoneIKNode.h"

namespace Strata
{

	void RegisterAnimationGraphNodes(AnimationNodeRegistry& registry)
	{
		RegisterReferencePoseNode(registry);
		RegisterTwoBoneIKNode(registry);
		RegisterFootIKNode(registry);
	}

}
