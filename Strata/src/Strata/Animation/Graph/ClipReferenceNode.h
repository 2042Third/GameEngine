// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_AnimationClip.h
#pragma once

#include "Strata/Animation/Graph/GraphNode.h"

namespace Strata
{

	class AnimationClip;
	class AnimationClipSource;

	// A pose node that plays one clip at a time (Esoterica's AnimationClipReferenceNode): the Clip node, and nodes that
	// choose among clip nodes (clip selectors) and forward to the chosen one. Nodes that need to know the clip behind an
	// input (a velocity blend's speeds, a state that turns root motion off) read it through this class, found with
	// dynamic_cast on the input's PoseNode, so they never depend on one node type.
	class ClipReferenceNode : public PoseNode
	{
	public:
		using PoseNode::PoseNode;

		// Whether the node has a clip to play (else it plays nothing and the accessors below return null and 0).
		virtual bool HasClip() const = 0;
		virtual const AnimationClipSource* GetSource() const = 0;
		virtual const AnimationClip* GetClip() const = 0;
		// Stops sampling root motion until the node is initialized again (states that ignore root motion).
		virtual void DisableRootMotionSampling() = 0;
		virtual bool IsLooping() const = 0;
		// The root's mean speed in the plane over the clip, in units per second at the node's speed of 1 (Esoterica's
		// AnimationClip::GetAverageLinearVelocity, measured on the context's skeleton: RootMotionMath); 0 without a clip.
		virtual float GetAverageLinearVelocity(const GraphContext& context) const = 0;
	};

}
