#include "stpch.h"
#include "Strata/Animation/Graph/AnimationGraphNodes.h"

#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/ReferencePoseNode.h"

namespace Strata
{

	void RegisterAnimationGraphNodes(AnimationNodeRegistry& registry)
	{
		RegisterReferencePoseNode(registry);
	}

}
