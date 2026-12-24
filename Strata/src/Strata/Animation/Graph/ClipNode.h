// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_AnimationClip.h
#pragma once

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationClipSource.h"
#include "Strata/Animation/Graph/ClipReferenceNode.h"
#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/Base.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	class AnimationNodeRegistry;
	class TriggerParameterNode;

	// "Clip": plays a clip (Esoterica's AnimationClipNode). Its Clip property names an asset that is an AnimationClipSource
	// (an imported clip, or a clip setup with events and sync markers, bound to its clip by AnimationGraphResources); the
	// node resolves it when its instance is made, and without one (none named, not loaded, not a source, no keyframes) it
	// plays nothing: no task, no events. It loops and samples root motion where both its own Loop and SampleRootMotion
	// properties and the source (AnimationClipSource::IsLooping, SamplesRootMotion: a clip setup's options) allow.
	//
	// Time: the playhead moves in seconds as AnimatorInstance's states do (AnimationPlayhead), so a clip played by a graph
	// poses bit for bit as a version 1 state playing it: dt * Speed per update (a negative speed plays backwards), wrapping
	// when Loop is set and stopping at either end otherwise. Times are reported as fractions of the clip; the duration is
	// the clip's divided by |Speed|. A synchronized update takes the playhead to the end of the range its parent gives,
	// through the node's sync track (the source's, with StartSyncEventOffset applied). A clip of a single pose (duration 0)
	// goes from 0 to 1 in its first update and stays at 1.
	//
	// MatchGroundSpeed (above 0; metres per second) takes the place of Speed: the clip plays as fast as its planted feet have to
	// slide for a character of the animator's size that moves this fast, whatever stride the clip has (ClipAnalysis measures
	// it; a clip without steps plays at Speed). The rate follows the clip and the entity's scale.
	//
	// Inputs (optional Bool): PlayInReverse plays the clip from its end towards its start while true (switching keeps the
	// pose: the playhead is mirrored); ResetTime restarts the clip while true. Both are read in unsynchronized updates
	// only, as Esoterica's. A TriggerParameter linked straight to ResetTime is consumed when it restarts the clip, so one
	// SetTrigger restarts it once (a trigger reached through other value nodes is not: link it directly).
	//
	// Root motion: while the instance has a root motion setup (AnimationGraphInstance::SetRootMotion) and SampleRootMotion
	// is set, the result carries the root's motion over the update (RootMotionMath::ComputeTravel: a move in the plane, in
	// the frame the root faced where the update started, and a turn about +Y) and the pose holds the root where the clip
	// started; otherwise the pose keeps the root's motion and the delta is the identity.
	//
	// Events: the source's events over the update's range (split across a loop boundary; a duration event sampled on both
	// sides is kept once, matched by SampledEvent::SourceEvent), then a Generic graph event per GraphEvents item. A
	// non-looping clip held at an end samples a range of length 0, which repeats no immediate event (the trailing edge is
	// included only when the playhead reached the end in the update: AnimationClipEventQuery::ForStretch).
	class ClipNode : public ClipReferenceNode
	{
	public:
		static constexpr const char* c_TypeName = "Clip";

		// Property, input and list indices of the descriptor.
		static constexpr uint32_t c_ClipProperty = 0;
		static constexpr uint32_t c_LoopProperty = 1;
		static constexpr uint32_t c_SampleRootMotionProperty = 2;
		static constexpr uint32_t c_SpeedProperty = 3;
		static constexpr uint32_t c_StartSyncEventOffsetProperty = 4;
		static constexpr uint32_t c_MatchGroundSpeedProperty = 5;
		static constexpr uint32_t c_PlayInReverseInput = 0;
		static constexpr uint32_t c_ResetTimeInput = 1;
		static constexpr uint32_t c_GraphEventsList = 0;

		explicit ClipNode(const AnimationNodeInstantiation& instantiation);

		const SyncTrack& GetSyncTrack() const override;
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;

		bool HasClip() const override { return m_Clip != nullptr; }
		const AnimationClipSource* GetSource() const override { return m_Clip ? m_Source : nullptr; }
		const AnimationClip* GetClip() const override { return m_Clip; }
		bool IsLooping() const override { return m_Loop; }
		void DisableRootMotionSampling() override { m_SampleRootMotion = false; }
		// Measured once per node, on the first call (RootMotionMath::ComputeAverageLinearVelocity).
		float GetAverageLinearVelocity(const GraphContext& context) const override;
		bool IsSamplingRootMotion() const { return m_SampleRootMotion; }
		// How fast the clip plays: Speed, or what MatchGroundSpeed makes of it (as of the latest update).
		float GetPlaybackSpeed() const { return m_Speed; }
		// The rate at which a clip whose feet cover `clipGroundSpeed` (ClipFacts, units of the model per second) covers
		// `groundSpeed` metres per second on a character of `scale`, within what Speed allows; 1 when the clip covers no ground.
		static float ComputeMatchedSpeed(float groundSpeed, float clipGroundSpeed, float scale);
		// The time in the clip (seconds) the last update sampled.
		float GetClipTime() const { return SampleTimeOf(m_Progress); }
		// Whether the last update crossed the clip's loop boundary.
		bool HasLooped() const { return m_HasLooped; }
		bool IsPlayingInReverse() const { return m_PlayInReverse; }
		// Why the node plays nothing ("" while it plays a clip): no clip named, the asset missing (not loaded, or of a type
		// that is no clip source) or a source without keyframes.
		std::string DescribeProblem() const override;

		// Appends the source's events of a range of the clip (fractions; from <= to) to the context's buffer, as Esoterica's
		// AnimationClipNode::SampleEvents (also for state machines' Clip states).
		static void SampleEvents(GraphContext& context, GraphNodeIndex node, const AnimationClipSource& source, float from, float to, bool playInReverse);
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		float GetClipDuration() const { return m_Clip ? m_Clip->GetDuration() : 0.0f; }
		float SampleTimeOf(float progress) const { return m_PlayInReverse ? GetClipDuration() - progress : progress; }
		// `crossings`: the loop boundaries the playhead crossed (forward positive); `backwards`: whether the playhead moves
		// towards the clip's start in the clip's time.
		PoseNodeResult CalculateResult(GraphContext& context, float previousProgress, int64_t crossings, bool backwards);
		void SampleNodeEvents(GraphContext& context, int64_t crossings, bool backwards, PoseNodeResult& result);
		void MatchGroundSpeed(const GraphContext& context);
		float ComputePlayingDuration() const;
	private:
		const AnimationClipSource* m_Source = nullptr;
		AssetHandle m_ClipHandle = UUID::Null(); // What the Clip property names (for DescribeProblem)
		bool m_ClipAssetLoaded = false;          // Whether the instance was given an asset for it
		const AnimationClip* m_Clip = nullptr;
		AnimationClipBinding m_Binding;
		Scope<SyncTrack> m_OffsetSyncTrack; // The source's track with StartSyncEventOffset applied (null without an offset)
		BoolValueNode* m_PlayInReverseNode = nullptr;
		BoolValueNode* m_ResetTimeNode = nullptr;
		const TriggerParameterNode* m_ResetTrigger = nullptr; // m_ResetTimeNode when it is a trigger (consumed when it acts)
		std::vector<AnimationID> m_GraphEventIDs;
		float m_Speed = 1.0f;
		float m_MatchedSpeed = 0.0f;    // MatchGroundSpeed; 0: off, or the clip has no steps
		float m_ClipGroundSpeed = 0.0f; // While it is on
		float m_MatchedScale = 0.0f;    // The entity's scale m_Speed was worked out for
		bool m_Loop = true;
		bool m_SampleRootMotionSetting = true;

		bool m_SampleRootMotion = true;
		bool m_PlayInReverse = false;
		bool m_IsFirstUpdate = true;
		bool m_HasLooped = false;
		// Where the playhead is in the direction it plays (seconds; the clip's time when not reversed, its time from the end
		// when reversed), within [0, duration].
		float m_Progress = 0.0f;
		mutable float m_AverageLinearVelocity = -1.0f; // Below 0 until measured
	};

	// Registers the Clip node type.
	void RegisterClipNode(AnimationNodeRegistry& registry);

}
