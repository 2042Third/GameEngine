#include "stpch.h"
#include "Strata/Animation/Graph/AnimationGraphNodes.h"

#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/Blend1DNode.h"
#include "Strata/Animation/Graph/Blend2DNode.h"
#include "Strata/Animation/Graph/BoneMaskNodes.h"
#include "Strata/Animation/Graph/ClipNode.h"
#include "Strata/Animation/Graph/LayerNodes.h"
#include "Strata/Animation/Graph/ParameterNodes.h"
#include "Strata/Animation/Graph/ReferencePoseNode.h"
#include "Strata/Animation/Graph/SelectorNodes.h"
#include "Strata/Animation/Graph/SpeedScaleNodes.h"
#include "Strata/Animation/Graph/ZeroPoseNode.h"

namespace Strata
{

	void RegisterAnimationGraphNodes(AnimationNodeRegistry& registry)
	{
		RegisterReferencePoseNode(registry);
		RegisterZeroPoseNode(registry);
		RegisterClipNode(registry);
		RegisterParameterNodes(registry);
		RegisterBlend1DNodes(registry);
		RegisterBlend2DNode(registry);
		RegisterLayerNodes(registry);
		RegisterBoneMaskNodes(registry);
		RegisterSpeedScaleNodes(registry);
		RegisterSelectorNodes(registry);
	}

}
