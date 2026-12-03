// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Blend1D.h
#pragma once

#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/GraphNode.h"
#include "Strata/Animation/SyncTrack.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace Strata
{

	// How a parameter value picks two sources of a 1D blend (Esoterica's ParameterizedBlendNode::Parameterization): the
	// sources sorted by their values (equal values keep their input order), a range between each neighboring pair, and the
	// whole range values are clamped to.
	struct BlendParameterization
	{
		static constexpr uint32_t c_MaxSources = 16;

		struct Range
		{
			int16_t Source0 = -1;
			int16_t Source1 = -1;
			float Begin = 0.0f;
			float End = 0.0f;
		};

		// What a value selects: one source (Source1 -1) or two and the second's share.
		struct Selection
		{
			int16_t Source0 = -1;
			int16_t Source1 = -1;
			float Weight = 0.0f;
		};

		std::array<Range, c_MaxSources - 1> Ranges {};
		uint32_t RangeCount = 0;
		float Min = 0.0f;
		float Max = 0.0f;

		// From the sources' values in input order (2 to c_MaxSources, finite); false (and an empty parameterization) else.
		static bool Create(std::span<const float> values, BlendParameterization& outParameterization);
		// The sources a value blends (clamped to [Min, Max]; a value that is not finite counts as Min) and the weight. A
		// weight within 1e-6 of 0 or 1 selects one source.
		Selection Evaluate(float value) const;
	};

	class ClipReferenceNode;
	class FloatValueNode;

	// "Blend1D": blends the two sources whose values bracket the Parameter input (Esoterica's Blend1DNode). Each Source pin
	// has a Value; at load the sources are sorted by it. The blend is synchronized: its sync track is the blend of the two
	// sources' tracks (one source's track, without its start offset, when only one plays), its duration the synchronized
	// blend of theirs, and the chosen sources update through the same range of that track, so they keep their phase (feet
	// stay in step between a walk and a run of different lengths). Unsynchronized, the node moves through its blended track
	// by the time step over its duration, looping when AllowLooping is set. Sources that registered no pose stand as the
	// rest pose (the zero pose in an additive layer); events are weighted by the sources' shares, root motion blended.
	class Blend1DNode : public PoseNode
	{
	public:
		static constexpr const char* c_TypeName = "Blend1D";
		static constexpr uint32_t c_ParameterInput = 0;
		static constexpr uint32_t c_FirstSourceInput = 1;
		static constexpr uint32_t c_AllowLoopingProperty = 0;
		static constexpr uint32_t c_ValueSourceProperty = 0; // Per Source pin

		explicit Blend1DNode(const AnimationNodeInstantiation& instantiation);

		const SyncTrack& GetSyncTrack() const override { return m_BlendedSyncTrack; }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;

		// What the last update blended (debug views and tests).
		const BlendParameterization::Selection& GetSelection() const { return m_Selection; }
		const BlendParameterization& GetParameterization() const { return m_Parameterization; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
		// Called when the node starts, after its sources started and before the first evaluation: VelocityBlend places its
		// sources here.
		virtual void OnSourcesInitialized(GraphContext&) {}
	private:
		void EvaluateBlendSpace(GraphContext& context);
	protected:
		std::vector<PoseNode*> m_Sources;
		BlendParameterization m_Parameterization;
	private:
		FloatValueNode* m_Parameter = nullptr;
		BlendParameterization::Selection m_Selection;
		SyncTrack m_BlendedSyncTrack;
		bool m_AllowLooping = true;
		uint32_t m_EvaluatedUpdateID = 0xFFFFFFFFu;
	};

	// "VelocityBlend" (Esoterica's VelocityBlendNode): a Blend1D whose sources are clips (Clip nodes or clip selectors)
	// placed at their clips' average root speeds (ClipReferenceNode::GetAverageLinearVelocity), so the Parameter is the
	// speed the character moves at (a walk, a jog and a run blended by speed without placing them by hand). The speeds are
	// measured each time the node starts (a clip selector chooses its clip then); sources without a clip sit at 0. The
	// graph does not compile when a source does not play one clip.
	class VelocityBlendNode : public Blend1DNode
	{
	public:
		static constexpr const char* c_TypeName = "VelocityBlend";

		explicit VelocityBlendNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void OnSourcesInitialized(GraphContext& context) override;
	private:
		std::vector<const ClipReferenceNode*> m_Clips;
	};

	// Registers the Blend1D and VelocityBlend node types.
	void RegisterBlend1DNodes(AnimationNodeRegistry& registry);

}
