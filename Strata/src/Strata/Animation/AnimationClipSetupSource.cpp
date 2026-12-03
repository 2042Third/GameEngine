// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/AnimationClip.cpp (GetEventsForRange),
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_AnimationClip.cpp (SampleEvents),
// Code/EngineTools/Animation/ResourceCompilers/ResourceCompiler_AnimationClip.cpp (ProcessEventsData)
#include "stpch.h"
#include "Strata/Animation/AnimationClipSetup.h"

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/Graph/SampledEvents.h"

#include <algorithm>
#include <cmath>

// The clip source half of AnimationClipSetup: its bound form and event sampling (the document half is in
// AnimationClipSetup.cpp).
namespace Strata
{

	namespace
	{

		// Events starting this little after the clip's end (seconds) still count as at its end: authored on the last frame
		// of a clip whose duration was rounded on import.
		constexpr float c_EndTolerance = 1.0e-4f;

	}

	Ref<const AnimationClipSetup> AnimationClipSetup::Bind(const AnimationClipSetup& setup, Ref<const AnimationClip> clip)
	{
		if (!clip)
			return nullptr;
		if (clip->Handle.IsValid() && clip->Handle != setup.GetClip())
			return nullptr;

		Ref<AnimationClipSetup> bound(new AnimationClipSetup());
		bound->Handle = setup.Handle;
		bound->m_Data = setup.m_Data;
		bound->m_Clip = std::move(clip);
		const float duration = bound->m_Clip->GetDuration();
		bound->m_Duration = std::isfinite(duration) && duration > 0.0f ? duration : 0.0f;

		std::vector<SyncTrack::EventMarker> markers;
		std::vector<std::string> names;
		const std::vector<AnimationEventTrack>& tracks = bound->m_Data.Tracks;
		for (size_t trackIndex = 0; trackIndex < tracks.size(); trackIndex++)
		{
			const AnimationEventTrack& track = tracks[trackIndex];
			for (const AnimationClipEvent& authored : track.Events)
			{
				AnimationClipSourceEvent event;
				if (bound->m_Duration > 0.0f)
				{
					// Esoterica's compiler: events outside the clip are left out, those reaching past its end are clamped.
					if (authored.StartTime > bound->m_Duration + c_EndTolerance)
					{
						bound->m_DroppedEvents++;
						continue;
					}
					const float start = std::min(authored.StartTime, bound->m_Duration);
					const float end = std::min(authored.StartTime + authored.Duration, bound->m_Duration);
					event.StartTime = start / bound->m_Duration;
					event.EndTime = event.StartTime;
					if (track.Kind == AnimationEventTrackKind::Duration && end > start)
					{
						event.EndTime = end / bound->m_Duration;
						event.Duration = end - start;
					}
				}
				event.Type = track.Type;
				event.Track = static_cast<uint16_t>(trackIndex);
				std::string name;
				switch (track.Type)
				{
					case AnimationEventType::ID:
						name = authored.ID;
						break;
					case AnimationEventType::Foot:
						event.Foot = authored.Foot;
						name = FootPhaseToString(authored.Foot);
						break;
					case AnimationEventType::Transition:
						event.Rule = authored.Rule;
						name = authored.ID;
						break;
				}
				event.ID = MakeAnimationID(name);
				if (track.IsSyncTrack)
					markers.push_back(SyncTrack::EventMarker { event.StartTime, event.ID });
				// Its Name is set once the events are in their final order.
				bound->m_Events.push_back(event);
				names.push_back(std::move(name));
			}
		}

		// Sort the events with their names, then point each event at its own string (the vector does not change again).
		std::vector<uint32_t> order(bound->m_Events.size());
		for (uint32_t index = 0; index < order.size(); index++)
			order[index] = index;
		std::stable_sort(order.begin(), order.end(),
			[&events = bound->m_Events](uint32_t a, uint32_t b) { return events[a].StartTime < events[b].StartTime; });
		std::vector<AnimationClipSourceEvent> sorted;
		sorted.reserve(order.size());
		bound->m_EventNames.reserve(order.size());
		for (const uint32_t index : order)
		{
			sorted.push_back(bound->m_Events[index]);
			bound->m_EventNames.push_back(std::move(names[index]));
		}
		bound->m_Events = std::move(sorted);
		for (size_t index = 0; index < bound->m_Events.size(); index++)
			bound->m_Events[index].Name = bound->m_EventNames[index];

		bound->m_ReverseOrder.resize(bound->m_Events.size());
		for (uint32_t index = 0; index < bound->m_ReverseOrder.size(); index++)
			bound->m_ReverseOrder[index] = index;
		std::stable_sort(bound->m_ReverseOrder.begin(), bound->m_ReverseOrder.end(),
			[&events = bound->m_Events](uint32_t a, uint32_t b) { return events[a].EndTime > events[b].EndTime; });
		bound->m_SyncTrack = SyncTrack::FromMarkers(markers);
		return bound;
	}

	Ref<const AnimationClipSetup> AnimationClipSetup::GetBound(const Ref<const AnimationClip>& clip) const
	{
		if (!clip)
			return nullptr;
		std::scoped_lock lock(m_BoundMutex);
		if (!m_Bound || m_Bound->m_Clip != clip)
			m_Bound = Bind(*this, clip);
		return m_Bound;
	}

	const SyncTrack& AnimationClipSetup::GetSyncTrack() const
	{
		return m_Clip ? m_SyncTrack : SyncTrack::GetDefault();
	}

	void AnimationClipSetup::SampleEvents(const AnimationClipEventQuery& query, SampledEventBuffer& events) const
	{
		if (m_Events.empty() || !std::isfinite(query.From) || !std::isfinite(query.To) || !(query.From <= query.To))
			return;

		// The stretch in playing time (the clip's time, mirrored in reverse): from where the playhead was to where it is.
		const bool reverse = query.PlayInReverse;
		const float from = std::clamp(query.From, 0.0f, 1.0f);
		const float to = std::clamp(query.To, 0.0f, 1.0f);
		const float was = reverse ? 1.0f - to : from;
		const float is = reverse ? 1.0f - from : to;
		// Events exactly where the playhead is count only when asked (the stretch reached the clip's end in the playing
		// direction: not for a clip held there).
		const bool trailingEdge = query.IncludeTrailingEdge;

		auto add = [&](uint32_t index, float percentageThrough)
		{
			const AnimationClipSourceEvent& event = m_Events[index];
			SampledEvent sampled;
			sampled.ID = event.ID;
			sampled.Name = event.Name;
			sampled.SourceNode = query.Node;
			sampled.IsGraphEvent = false;
			sampled.EventType = event.Type;
			sampled.Foot = event.Type == AnimationEventType::Foot ? event.Foot : FootPhase::None;
			sampled.Rule = event.Rule;
			sampled.IsFromActiveBranch = query.IsFromActiveBranch;
			sampled.PercentageThrough = percentageThrough;
			sampled.Duration = event.Duration;
			sampled.SourceEvent = index;
			events.Add(sampled);
		};

		for (size_t order = 0; order < m_Events.size(); order++)
		{
			const uint32_t index = GetPlayIndex(order, reverse);
			const AnimationClipSourceEvent& event = m_Events[index];
			const float playStart = GetPlayStart(event, reverse);
			// In the order of their starts: past where the playhead is, nothing more is in the stretch.
			if (playStart > is)
				break;
			if (!event.IsDurationEvent())
			{
				if ((playStart >= was && playStart < is) || (trailingEdge && playStart >= is))
					add(index, 1.0f);
				continue;
			}
			const float playEnd = GetPlayEnd(event, reverse);
			// Not reached yet (it starts where the playhead is, unless the trailing edge counts), or left before the stretch.
			if ((playStart >= is && !trailingEdge) || playEnd <= was)
				continue;
			add(index, std::clamp((is - playStart) / (playEnd - playStart), 0.0f, 1.0f));
		}
	}

}
