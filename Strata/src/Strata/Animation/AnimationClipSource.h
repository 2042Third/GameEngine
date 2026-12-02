#pragma once

#include "Strata/Animation/Graph/AnimationGraphTypes.h"

namespace Strata
{

	class AnimationClip;
	class SampledEventBuffer;
	class SyncTrack;

	// What a Clip node asks a source for the events of one stretch of playback: a range of the clip in fractions of its
	// duration (From <= To), whether events starting at To count (IncludeTrailingEdge: To is 1 and the playhead reached it
	// in this stretch, so a clip held at its end does not repeat an event there), whether it plays backwards, and what the
	// events record (the node, and whether it is in the branch the graph is in).
	struct AnimationClipEventQuery
	{
		float From = 0.0f;
		float To = 0.0f;
		bool IncludeTrailingEdge = false;
		bool PlayInReverse = false;
		GraphNodeIndex Node = c_NoGraphNode;
		bool IsFromActiveBranch = true;
	};

	// What a graph's Clip node plays: the keyframes, the sync track and the events of a clip. The node resolves it once,
	// when its instance is made, from the loaded asset its Clip property names: any asset class that implements this
	// interface (found with dynamic_cast) is a clip source, so a new kind of clip document needs nothing registered. An
	// imported clip (AnimationClip) is its own source, without events and with the default sync track (one event spanning
	// the clip); clip documents with events and sync markers implement it the same way. The source must be complete when
	// the instance is made (the clip it plays loaded), and it is read from the animator's job, so it does not change while
	// instances use it.
	class AnimationClipSource
	{
	public:
		virtual ~AnimationClipSource() = default;

		// The keyframes; null when the source has none to play (the node then plays nothing).
		virtual const AnimationClip* GetAnimationClip() const = 0;
		virtual const SyncTrack& GetSyncTrack() const = 0;
		// Appends the events of the query's range to `events`, as Esoterica's AnimationClipNode::SampleEvents does: events
		// sorted by start time whose range [Start, End] meets [From, To], except those starting at To unless
		// IncludeTrailingEdge is set; duration events with how far through them To is (from the end when playing backwards)
		// and their length in seconds. Every sampled event carries SourceNode = query.Node, the query's branch flag and
		// SourceEvent = its index in the source (stable while the source lives): the node calls this once per stretch
		// (twice across a loop boundary) and keeps a duration event sampled on both sides once, by that index.
		virtual void SampleEvents(const AnimationClipEventQuery& query, SampledEventBuffer& events) const = 0;
	};

}
