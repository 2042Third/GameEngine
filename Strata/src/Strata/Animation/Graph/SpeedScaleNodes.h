// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_SpeedScale.h,
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Passthrough.h
#pragma once

#include "Strata/Animation/Graph/GraphNode.h"

#include <cstdint>

namespace Strata
{

	class AnimationNodeRegistry;
	class ClipReferenceNode;

	// The speed scale nodes (Esoterica's SpeedScaleBaseNode family): each passes its Input through, playing it faster or
	// slower by a multiplier it computes every update. Unsynchronized, the input updates with the time step times the
	// multiplier (0: it holds its pose); the node's duration is the input's over the multiplier, which is what a parent
	// blending or synchronizing it sees. Synchronized, the input follows the parent's range (as Esoterica's, the multiplier
	// then only changes the duration the parent reads). Negative or non-finite values count as 0.
	class SpeedScaleBaseNode : public PoseNode
	{
	public:
		static constexpr uint32_t c_InputPin = 0;
		static constexpr uint32_t c_ValuePin = 1;
		static constexpr uint32_t c_DefaultValueProperty = 0;

		explicit SpeedScaleBaseNode(const AnimationNodeInstantiation& instantiation);

		const SyncTrack& GetSyncTrack() const override { return m_Input->GetSyncTrack(); }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;
		// The multiplier of the last update.
		float GetSpeedMultiplier() const { return m_Multiplier; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
		// The value input's value (the DefaultValue property when it is unconnected), at least 0.
		float ReadValue(GraphContext& context) const;
		virtual float CalculateSpeedMultiplier(GraphContext& context) const = 0;
	protected:
		PoseNode* m_Input = nullptr;
	private:
		FloatValueNode* m_Value = nullptr;
		float m_DefaultValue = 1.0f;
		float m_Multiplier = 1.0f;
	};

	// "SpeedScale": the multiplier is the Scale input (or DefaultScale).
	class SpeedScaleNode : public SpeedScaleBaseNode
	{
	public:
		static constexpr const char* c_TypeName = "SpeedScale";
		using SpeedScaleBaseNode::SpeedScaleBaseNode;
	protected:
		float CalculateSpeedMultiplier(GraphContext& context) const override;
	};

	// "DurationScale": plays the input in the Duration input's seconds (or DefaultDuration): the multiplier is the input's
	// duration over it (1 for an input without duration; 0, holding the pose, for a duration of 0).
	class DurationScaleNode : public SpeedScaleBaseNode
	{
	public:
		static constexpr const char* c_TypeName = "DurationScale";
		using SpeedScaleBaseNode::SpeedScaleBaseNode;
	protected:
		float CalculateSpeedMultiplier(GraphContext& context) const override;
	};

	// "VelocityBasedSpeedScale": plays a clip at the speed that moves its root at the DesiredVelocity input (or
	// DefaultVelocity, units per second): the multiplier is the desired velocity over the clip's average linear velocity
	// (ClipReferenceNode::GetAverageLinearVelocity; 0 for a clip that does not move or a desired velocity of 0). Its input
	// must play one clip at a time (a Clip node, a ClipSelector or ParameterizedClipSelector): the graph does not compile
	// otherwise.
	class VelocityBasedSpeedScaleNode : public SpeedScaleBaseNode
	{
	public:
		static constexpr const char* c_TypeName = "VelocityBasedSpeedScale";
		explicit VelocityBasedSpeedScaleNode(const AnimationNodeInstantiation& instantiation);
	protected:
		float CalculateSpeedMultiplier(GraphContext& context) const override;
	private:
		const ClipReferenceNode* m_Clip = nullptr;
	};

	// Registers the SpeedScale, DurationScale and VelocityBasedSpeedScale node types.
	void RegisterSpeedScaleNodes(AnimationNodeRegistry& registry);

}
