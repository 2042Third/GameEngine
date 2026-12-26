// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Blend2D.h
#pragma once

#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/BlendSpace2D.h"
#include "Strata/Animation/Graph/GraphNode.h"
#include "Strata/Animation/SyncTrack.h"

#include <cstdint>
#include <vector>

namespace Strata
{

	class FloatValueNode;

	// A Blend2D's blend space as compiled: its sources' points and their triangulation (BlendSpace2D), made once per
	// definition when the graph is compiled and shared by its instances.
	class Blend2DSharedData : public AnimationNodeSharedData
	{
	public:
		std::vector<glm::vec2> Points;
		BlendSpaceTriangulation Triangulation;
	};

	// "Blend2D": blends up to three sources around the point (X, Y) of a 2D blend space (Esoterica's Blend2DNode). Each
	// Source pin has a point (X, Y); the points are triangulated when the graph is compiled (Delaunay, Strata's own
	// Bowyer-Watson: at most 32 points, none two at one place). A point inside a triangle blends its three corners by their
	// barycentric weights; a point outside every triangle blends the two ends of the closest hull edge (it is projected onto
	// the hull). Synchronized as Blend1D is: the chosen sources move through one blended sync track (of the first two, then
	// of that and the third), and the duration blends as theirs do. Sources that register no pose stand as the rest pose
	// (the zero pose in an additive layer), as in Blend1D, so the pose and the events keep the same shares (Esoterica's
	// gives the other source the whole share of the pose but not of the events).
	//
	// With KeepStepPace (Strata's; off in graphs made without it) a source whose sync track has no markers, a character
	// standing, is left out of the synchronization: it plays at its own speed, and the track and the duration are those of
	// the others. Synchronized, its whole cycle would be stretched over one of their steps: at two thirds of the walk's speed a robot
	// that breathes once in three seconds would take ten seconds for a stride, and glide.
	class Blend2DNode : public PoseNode
	{
	public:
		static constexpr const char* c_TypeName = "Blend2D";
		static constexpr uint32_t c_XInput = 0;
		static constexpr uint32_t c_YInput = 1;
		static constexpr uint32_t c_FirstSourceInput = 2;
		static constexpr uint32_t c_AllowLoopingProperty = 0;
		static constexpr uint32_t c_KeepStepPaceProperty = 1;
		static constexpr uint32_t c_XSourceProperty = 0; // Per Source pin
		static constexpr uint32_t c_YSourceProperty = 1;

		explicit Blend2DNode(const AnimationNodeInstantiation& instantiation);

		const SyncTrack& GetSyncTrack() const override { return m_BlendedSyncTrack; }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;

		// What the last update blended (debug views and tests).
		const BlendSpaceWeights& GetWeights() const { return m_Weights; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		void EvaluateBlendSpace(GraphContext& context);
		PoseNode* GetSource(uint32_t slot) const;
		// Whether a source moves through the blended track with the others (KeepStepPace).
		bool IsSynchronized(const PoseNode& source) const;
		// The track and the duration of the synchronized sources by their shares; false when none is.
		bool EvaluateStepPace();
	private:
		FloatValueNode* m_X = nullptr;
		FloatValueNode* m_Y = nullptr;
		std::vector<PoseNode*> m_Sources;
		const Blend2DSharedData* m_Shared = nullptr; // The definition's (outlives the instance)
		BlendSpaceWeights m_Weights;
		SyncTrack m_BlendedSyncTrack;
		bool m_AllowLooping = true;
		bool m_KeepStepPace = false;
		uint32_t m_EvaluatedUpdateID = 0xFFFFFFFFu;
	};

	// Registers the Blend2D node type.
	void RegisterBlend2DNode(AnimationNodeRegistry& registry);

}
