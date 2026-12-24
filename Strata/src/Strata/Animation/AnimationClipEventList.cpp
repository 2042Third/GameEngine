// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/AnimationClip.cpp (GetEventsForRange),
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_AnimationClip.cpp (SampleEvents),
// Code/EngineTools/Animation/ResourceCompilers/ResourceCompiler_AnimationClip.cpp (ProcessEventsData)
#include "stpch.h"
#include "Strata/Animation/AnimationClipEventList.h"

#include "Strata/Animation/AnimationClipSetup.h"
#include "Strata/Animation/Graph/SampledEvents.h"

#include <algorithm>
#include <cmath>

namespace Strata
{

	namespace
	{

		// Events starting this little after the clip's end (seconds) still count as at its end: authored on the last frame
		// of a clip whose duration was rounded on import.
		constexpr float c_EndTolerance = 1.0e-4f;

	}

	AnimationClipEventList::AnimationClipEventList(std::span<const AnimationEventTrack> tracks, float duration)
		: m_Duration(std::isfinite(duration) && duration > 0.0f ? duration : 0.0f)
	{
		std::vector<SyncTrack::EventMarker> markers;
		std::vector<std::string> names;
		for (size_t trackIndex = 0; trackIndex < tracks.size(); trackIndex++)
		{
			const AnimationEventTrack& track = tracks[trackIndex];
			for (const AnimationClipEvent& authored : track.Events)
			{
				AnimationClipSourceEvent event;
				if (m_Duration > 0.0f)
				{
					// Esoterica's compiler: events outside the clip are left out, those reaching past its end are clamped.
					if (authored.StartTime > m_Duration + c_EndTolerance)
					{
						m_DroppedEvents++;
						continue;
					}
					const float start = std::min(authored.StartTime, m_Duration);
					const float end = std::min(authored.StartTime + authored.Duration, m_Duration);
					event.StartTime = start / m_Duration;
					event.EndTime = event.StartTime;
					if (track.Kind == AnimationEventTrackKind::Duration && end > start)
					{
						event.EndTime = end / m_Duration;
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
				m_Events.push_back(event);
				names.push_back(std::move(name));
			}
		}

		// Sort the events with their names, then point each event at its own string (the vector does not change again).
		std::vector<uint32_t> order(m_Events.size());
		for (uint32_t index = 0; index < order.size(); index++)
			order[index] = index;
		std::stable_sort(order.begin(), order.end(),
			[&events = m_Events](uint32_t a, uint32_t b) { return events[a].StartTime < events[b].StartTime; });
		std::vector<AnimationClipSourceEvent> sorted;
		sorted.reserve(order.size());
		m_EventNames.reserve(order.size());
		for (const uint32_t index : order)
		{
			sorted.push_back(m_Events[index]);
			m_EventNames.push_back(std::move(names[index]));
		}
		m_Events = std::move(sorted);
		for (size_t index = 0; index < m_Events.size(); index++)
			m_Events[index].Name = m_EventNames[index];

		m_ReverseOrder.resize(m_Events.size());
		for (uint32_t index = 0; index < m_ReverseOrder.size(); index++)
			m_ReverseOrder[index] = index;
		std::stable_sort(m_ReverseOrder.begin(), m_ReverseOrder.end(),
			[&events = m_Events](uint32_t a, uint32_t b) { return events[a].EndTime > events[b].EndTime; });
		m_SyncTrack = SyncTrack::FromMarkers(markers);
	}

	void AnimationClipEventList::Sample(const AnimationClipEventQuery& query, SampledEventBuffer& events) const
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

	uint64_t AnimationClipEventList::GetMemoryUsage() const
	{
		uint64_t bytes = m_Events.capacity() * sizeof(AnimationClipSourceEvent) + m_EventNames.capacity() * sizeof(std::string)
			+ m_ReverseOrder.capacity() * sizeof(uint32_t) + m_SyncTrack.GetEventCount() * sizeof(SyncTrack::Event);
		for (const std::string& name : m_EventNames)
			bytes += name.capacity();
		return bytes;
	}

}
