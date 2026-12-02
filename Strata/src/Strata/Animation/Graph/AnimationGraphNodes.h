#pragma once

namespace Strata
{

	class AnimationNodeRegistry;

	// Registers the engine's animation graph node types (one call per node family) in `registry`; RegisterAnimationModule
	// fills the process registry with it.
	void RegisterAnimationGraphNodes(AnimationNodeRegistry& registry);

}
