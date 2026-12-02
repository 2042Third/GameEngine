// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/AnimationClip.h (GetEventsForRange),
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_AnimationClip.cpp (SampleEvents),
// Code/EngineTools/Animation/ResourceCompilers/ResourceCompiler_AnimationClip.cpp (ProcessEventsData)
#pragma once

#include "Strata/Animation/AnimationClipSetup.h"
#include "Strata/Animation/AnimationTypes.h"
#include "Strata/Animation/SyncTrack.h"
#include "Strata/Animation/Graph/SampledEvents.h"
#include "Strata/Core/Base.h"

#include <span>
#include <string_view>
#include <vector>

namespace Strata
{

	class AnimationClip;

	// An event of a clip setup on its loaded clip: start and end as fractions of the clip (equal for immediate events), its
	// length in seconds, its id (the ID event's id, the foot phase's name, the transition marker's optional id) and type.
	struct AnimationClipSourceEvent
	{
		float StartTime = 0.0f; // Fraction of the clip
		float EndTime = 0.0f;   // Fraction of the clip (StartTime for immediate events)
		float Duration = 0.0f;  // Seconds (0 for immediate events)
		AnimationID ID = c_NoAnimationID;
		std::string_view Name;  // Text of the setup (or a static phase name), which the source keeps alive
		AnimationEventType Type = AnimationEventType::ID;
		FootPhase Foot = FootPhase::None;
		TransitionRule Rule = TransitionRule::AllowTransition;
		uint16_t Track = 0;     // Index of its track in the setup

		bool IsDurationEvent() const { return EndTime > StartTime; }
	};

	// What a Clip node plays when its resource is a clip setup (".stclip"): the imported clip with the setup's events, sync
	// track, looping and root motion choices. Made once per setup and loaded clip (Create) and shared by every graph
	// instance that plays it; immutable, so jobs read it on any thread, and sampling never allocates.
	//
	// It turns Esoterica's compiled clip into a runtime object: events become fractions of the loaded clip, sorted by start
	// (Esoterica's compiler); events starting past the clip's end are left out and those ending past it end at it (the
	// clip may have been re-imported shorter since the events were authored). The sync track is made from the sync track's
	// events (a marker at each start, with the event's id; SyncTrack::FromMarkers); without one it is the default track of
	// one event.
	class AnimationClipSetupSource
	{
	public:
		// Null when either is missing or the setup names another clip.
		static Ref<const AnimationClipSetupSource> Create(Ref<const AnimationClipSetup> setup, Ref<const AnimationClip> clip);

		const AnimationClipSetup& GetSetup() const { return *m_Setup; }
		const AnimationClip& GetClip() const { return *m_Clip; }
		const Ref<const AnimationClip>& GetClipRef() const { return m_Clip; }
		float GetDuration() const { return m_Duration; }
		const SyncTrack& GetSyncTrack() const { return m_SyncTrack; }
		bool IsLooping() const { return m_Setup->IsLooping(); }
		bool SamplesRootMotion() const { return m_Setup->SamplesRootMotion(); }
		std::span<const AnimationClipSourceEvent> GetEvents() const { return m_Events; }
		// The events Create left out because they start after the clip ends.
		uint32_t GetDroppedEventCount() const { return m_DroppedEvents; }

		// Esoterica's GetEventsForRange and the clip node's SampleEvents in one: the events of an update that moved the
		// playhead from `fromTime` (a fraction of the clip, 0 to 1) by `delta` (fractions; negative plays backwards; a
		// looping clip wraps at the ends, any number of times; one that does not loop stops at them). They are added to
		// `buffer` in the order the playhead meets them, each at most once per update:
		// - An immediate event is sampled when the playhead passes it: in the range from where it was (included) to where
		//   it is (excluded), and at the end when the update reaches the clip's end (the last frame's events fire). An update
		//   that does not move samples none, so a clip held at its end does not repeat them (Esoterica did).
		// - A duration event is sampled in every update whose range overlaps it (its start before where the playhead is,
		//   its end after where it was): PercentageThrough says how far through it the playhead is (1 in the update that
		//   leaves it), so listeners see it enter, continue and exit. A playhead that stands inside one keeps sampling it.
		// - An update that wraps samples the part to the end, then the part from the start; a duration event in both comes
		//   once, where the playhead is now. An update covering a whole loop or more samples every event once: those
		//   active where it began first, then in the order the playhead reaches their starts.
		// Playing backwards mirrors all of it (the playhead meets ends first; PercentageThrough counts in the playing
		// direction), as Esoterica's reversed clips do. Events carry the node, branch state, type, foot phase, transition
		// rule and length in seconds; weights start at 1. Returns the range added (events past the buffer's capacity are
		// dropped and counted by the buffer).
		SampledEventRange SampleEvents(float fromTime, float delta, SampledEventBuffer& buffer, GraphNodeIndex sourceNode = c_NoGraphNode,
			bool isFromActiveBranch = true) const;
		// The same with the setup's looping choice overridden (a Clip node that does not loop a looping setup).
		SampledEventRange SampleEvents(float fromTime, float delta, bool loop, SampledEventBuffer& buffer, GraphNodeIndex sourceNode = c_NoGraphNode,
			bool isFromActiveBranch = true) const;
	private:
		AnimationClipSetupSource() = default;

		// Samples a forward range [from, to] of playing time (fractions; mirrored when playing backwards).
		void SampleRange(float from, float to, bool backward, float skipDurationsBefore, SampledEventBuffer& buffer, GraphNodeIndex sourceNode,
			bool isFromActiveBranch) const;
		void SampleWholeLoop(float from, float end, bool backward, SampledEventBuffer& buffer, GraphNodeIndex sourceNode, bool isFromActiveBranch) const;
		void AddEvent(const AnimationClipSourceEvent& event, float percentageThrough, SampledEventBuffer& buffer, GraphNodeIndex sourceNode,
			bool isFromActiveBranch) const;
		// An event's start and end in playing time (mirrored when playing backwards).
		static float GetPlayStart(const AnimationClipSourceEvent& event, bool backward) { return backward ? 1.0f - event.EndTime : event.StartTime; }
		static float GetPlayEnd(const AnimationClipSourceEvent& event, bool backward) { return backward ? 1.0f - event.StartTime : event.EndTime; }
		// The events in the order playing time meets their starts.
		const AnimationClipSourceEvent& GetPlayEvent(size_t index, bool backward) const { return m_Events[backward ? m_BackwardOrder[index] : index]; }
	private:
		Ref<const AnimationClipSetup> m_Setup;
		Ref<const AnimationClip> m_Clip;
		float m_Duration = 0.0f;
		std::vector<AnimationClipSourceEvent> m_Events; // By start time
		std::vector<uint32_t> m_BackwardOrder;          // Event indices by end time, latest first
		SyncTrack m_SyncTrack;
		uint32_t m_DroppedEvents = 0;
	};

}
