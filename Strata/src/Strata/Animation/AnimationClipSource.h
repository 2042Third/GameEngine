#pragma once

#include "Strata/Animation/Graph/AnimationGraphTypes.h"

namespace Strata
{

	class AnimationClip;
	class SampledEventBuffer;
	class SyncTrack;

	// What a Clip node asks a source for the events of one stretch of playback: a range of the clip in fractions of its
	// duration (From <= To), whether it plays backwards (the playhead moves from To to From) and what the events record
	// (the node, and whether it is in the branch the graph is in). In playing time (the clip's time, mirrored when it plays
	// backwards) the stretch runs from where the playhead was to where it is; IncludeTrailingEdge says that events exactly
	// where it is count too: ForStretch sets it when the stretch moved and reached the clip's end in the playing direction
	// (its end forward, its start backwards), so a clip held at its end does not repeat an event there.
	struct AnimationClipEventQuery
	{
		float From = 0.0f;
		float To = 0.0f;
		bool IncludeTrailingEdge = false;
		bool PlayInReverse = false;
		GraphNodeIndex Node = c_NoGraphNode;
		bool IsFromActiveBranch = true;

		// The query of the stretch [from, to] as a Clip node asks it (IncludeTrailingEdge as described above; the node and
		// branch left at their defaults).
		static AnimationClipEventQuery ForStretch(float from, float to, bool playInReverse)
		{
			AnimationClipEventQuery query;
			query.From = from;
			query.To = to;
			query.PlayInReverse = playInReverse;
			query.IncludeTrailingEdge = from < to && (playInReverse ? from == 0.0f : to == 1.0f);
			return query;
		}
	};

	// What a graph's Clip node plays: the keyframes, the sync track and the events of a clip. The node resolves it once,
	// when its instance is made, from the loaded asset its Clip property names: any asset class that implements this
	// interface (found with dynamic_cast) is a clip source. An imported clip (AnimationClip) is its own source, without
	// events and with the default sync track (one event spanning the clip); a clip setup (AnimationClipSetup, ".stclip")
	// adds events, sync markers and whether it may loop and sample root motion. Other asset types reach the Clip property
	// only through AnimationNodeRegistry::AcceptAssetType (the animation module accepts clip setups). The source must be
	// complete when the instance is made (the clip it plays loaded: graph resources are resolved through
	// AnimationGraphResources, which binds a clip setup to its loaded clip), and it is read from the animator's job, so it
	// does not change while instances use it.
	class AnimationClipSource
	{
	public:
		virtual ~AnimationClipSource() = default;

		// The keyframes; null when the source has none to play (the node then plays nothing).
		virtual const AnimationClip* GetAnimationClip() const = 0;
		virtual const SyncTrack& GetSyncTrack() const = 0;
		// Whether a Clip node playing it may loop it and sample its root motion: the node does what both these and its own
		// Loop and SampleRootMotion properties allow.
		virtual bool IsLooping() const { return true; }
		virtual bool SamplesRootMotion() const { return true; }
		// Appends the events of the query's stretch to `events`, sorted by where the playhead meets them, as Esoterica's
		// AnimationClipNode::SampleEvents asks its clip; in playing time (see AnimationClipEventQuery), from where the
		// playhead was (`was`) to where it is (`is`):
		// - an immediate event at t is sampled when was <= t < is, and at t == is when IncludeTrailingEdge is set;
		// - a duration event is sampled when it starts before `is` (or at it, with IncludeTrailingEdge) and ends after `was`,
		//   so a stretch starting exactly at its end does not sample it again, with PercentageThrough how far through it the
		//   playhead is now (at `is`, in the playing direction) and Duration its length in seconds.
		// Every sampled event carries SourceNode = query.Node, the query's branch flag and SourceEvent = its index in the
		// source (stable while the source lives): the node calls this once per stretch (twice across a loop boundary) and
		// keeps a duration event sampled on both sides once, by that index; event tracking tells events apart by it.
		virtual void SampleEvents(const AnimationClipEventQuery& query, SampledEventBuffer& events) const = 0;
	};

}
