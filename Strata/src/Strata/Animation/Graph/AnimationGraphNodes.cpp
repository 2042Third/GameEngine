#include "stpch.h"
#include "Strata/Animation/Graph/AnimationGraphNodes.h"

#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/BoolNodes.h"
#include "Strata/Animation/Graph/ClipNode.h"
#include "Strata/Animation/Graph/ConstValueNodes.h"
#include "Strata/Animation/Graph/EventConditionNodes.h"
#include "Strata/Animation/Graph/FloatNodes.h"
#include "Strata/Animation/Graph/IDNodes.h"
#include "Strata/Animation/Graph/ParameterNodes.h"
#include "Strata/Animation/Graph/ReferencePoseNode.h"
#include "Strata/Animation/Graph/StateConditionNodes.h"
#include "Strata/Animation/Graph/StateMachineNode.h"
#include "Strata/Animation/Graph/ZeroPoseNode.h"

namespace Strata
{

	void RegisterAnimationGraphNodes(AnimationNodeRegistry& registry)
	{
		RegisterReferencePoseNode(registry);
		RegisterZeroPoseNode(registry);
		RegisterClipNode(registry);
		RegisterParameterNodes(registry);
		RegisterConstValueNodes(registry);
		RegisterBoolNodes(registry);
		RegisterFloatNodes(registry);
		RegisterIDNodes(registry);
		RegisterStateMachineNode(registry);
		RegisterStateConditionNodes(registry);
		RegisterEventConditionNodes(registry);
	}

}
