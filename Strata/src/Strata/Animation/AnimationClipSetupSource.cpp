// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/AnimationClip.cpp (GetEventsForRange),
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_AnimationClip.cpp (SampleEvents),
// Code/EngineTools/Animation/ResourceCompilers/ResourceCompiler_AnimationClip.cpp (ProcessEventsData)
#include "stpch.h"
#include "Strata/Animation/AnimationClipSetupSource.h"

#include "Strata/Animation/AnimationClip.h"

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

	Ref<const AnimationClipSetupSource> AnimationClipSetupSource::Create(Ref<const AnimationClipSetup> setup, Ref<const AnimationClip> clip)
	{
		if (!setup || !clip)
			return nullptr;
		if (clip->Handle.IsValid() && clip->Handle != setup->GetClip())
			return nullptr;

		Ref<AnimationClipSetupSource> source(new AnimationClipSetupSource());
		source->m_Setup = std::move(setup);
		source->m_Clip = std::move(clip);
		const float duration = source->m_Clip->GetDuration();
		source->m_Duration = std::isfinite(duration) && duration > 0.0f ? duration : 0.0f;

		std::vector<SyncTrack::EventMarker> markers;
		const std::vector<AnimationEventTrack>& tracks = source->m_Setup->GetTracks();
		for (size_t trackIndex = 0; trackIndex < tracks.size(); trackIndex++)
		{
			const AnimationEventTrack& track = tracks[trackIndex];
			for (const AnimationClipEvent& authored : track.Events)
			{
				AnimationClipSourceEvent event;
				if (source->m_Duration > 0.0f)
				{
					// Esoterica's compiler: events outside the clip are left out, those reaching past its end are clamped.
					if (authored.StartTime > source->m_Duration + c_EndTolerance)
					{
						source->m_DroppedEvents++;
						continue;
					}
					const float start = std::min(authored.StartTime, source->m_Duration);
					const float end = std::min(authored.StartTime + authored.Duration, source->m_Duration);
					event.StartTime = start / source->m_Duration;
					event.EndTime = event.StartTime;
					if (track.Kind == AnimationEventTrackKind::Duration && end > start)
					{
						event.EndTime = end / source->m_Duration;
						event.Duration = end - start;
					}
				}
				event.Type = track.Type;
				event.Track = static_cast<uint16_t>(trackIndex);
				switch (track.Type)
				{
					case AnimationEventType::ID:
						event.Name = authored.ID;
						break;
					case AnimationEventType::Foot:
						event.Foot = authored.Foot;
						event.Name = FootPhaseToString(authored.Foot);
						break;
					case AnimationEventType::Transition:
						event.Rule = authored.Rule;
						event.Name = authored.ID;
						break;
				}
				event.ID = MakeAnimationID(event.Name);
				if (track.IsSyncTrack)
					markers.push_back(SyncTrack::EventMarker { event.StartTime, event.ID });
				source->m_Events.push_back(event);
			}
		}

		std::stable_sort(source->m_Events.begin(), source->m_Events.end(),
			[](const AnimationClipSourceEvent& a, const AnimationClipSourceEvent& b) { return a.StartTime < b.StartTime; });
		source->m_BackwardOrder.resize(source->m_Events.size());
		for (uint32_t index = 0; index < source->m_BackwardOrder.size(); index++)
			source->m_BackwardOrder[index] = index;
		std::stable_sort(source->m_BackwardOrder.begin(), source->m_BackwardOrder.end(),
			[&events = source->m_Events](uint32_t a, uint32_t b) { return events[a].EndTime > events[b].EndTime; });
		source->m_SyncTrack = SyncTrack::FromMarkers(markers);
		return source;
	}

	SampledEventRange AnimationClipSetupSource::SampleEvents(float fromTime, float delta, SampledEventBuffer& buffer, GraphNodeIndex sourceNode,
		bool isFromActiveBranch) const
	{
		return SampleEvents(fromTime, delta, IsLooping(), buffer, sourceNode, isFromActiveBranch);
	}

	SampledEventRange AnimationClipSetupSource::SampleEvents(float fromTime, float delta, bool loop, SampledEventBuffer& buffer, GraphNodeIndex sourceNode,
		bool isFromActiveBranch) const
	{
		SampledEventRange range = buffer.GetEmptyRange();
		if (m_Events.empty() || !std::isfinite(fromTime) || !std::isfinite(delta))
			return range;

		// Everything runs forward in playing time: a backward update is a forward one over the mirrored clip.
		const bool backward = delta < 0.0f;
		const float from = std::clamp(fromTime, 0.0f, 1.0f);
		const float start = backward ? 1.0f - from : from;
		float covered = std::abs(delta);
		if (!loop)
			covered = std::min(covered, 1.0f - start);

		if (loop && covered >= 1.0f)
		{
			const double end = static_cast<double>(start) + static_cast<double>(covered);
			SampleWholeLoop(start, static_cast<float>(end - std::floor(end)), backward, buffer, sourceNode, isFromActiveBranch);
		}
		else if (start + covered <= 1.0f)
		{
			SampleRange(start, start + covered, backward, -1.0f, buffer, sourceNode, isFromActiveBranch);
		}
		else
		{
			// Wrapped once: to the end, then from the start. A duration event the second part samples again comes only there.
			const float wrapped = start + covered - 1.0f;
			SampleRange(start, 1.0f, backward, wrapped, buffer, sourceNode, isFromActiveBranch);
			SampleRange(0.0f, wrapped, backward, -1.0f, buffer, sourceNode, isFromActiveBranch);
		}
		range.End = buffer.GetEmptyRange().End;
		return range;
	}

	void AnimationClipSetupSource::SampleRange(float from, float to, bool backward, float skipDurationsBefore, SampledEventBuffer& buffer,
		GraphNodeIndex sourceNode, bool isFromActiveBranch) const
	{
		// Esoterica's [from, to) check, with the trailing edge only for an update that reaches the end.
		const bool includeTrailingEdge = to >= 1.0f && from < to;
		for (size_t index = 0; index < m_Events.size(); index++)
		{
			const AnimationClipSourceEvent& event = GetPlayEvent(index, backward);
			const float playStart = GetPlayStart(event, backward);
			// In order of their starts: past the range's end, nothing more is in it.
			if (playStart > to)
				break;
			if (!event.IsDurationEvent())
			{
				if ((playStart >= from && playStart < to) || (includeTrailingEdge && playStart >= to))
					AddEvent(event, 1.0f, buffer, sourceNode, isFromActiveBranch);
				continue;
			}
			const float playEnd = GetPlayEnd(event, backward);
			if (playStart >= to || playEnd <= from)
				continue;
			if (playStart < skipDurationsBefore)
				continue;
			const float percentageThrough = std::clamp((to - playStart) / (playEnd - playStart), 0.0f, 1.0f);
			AddEvent(event, percentageThrough, buffer, sourceNode, isFromActiveBranch);
		}
	}

	void AnimationClipSetupSource::SampleWholeLoop(float from, float end, bool backward, SampledEventBuffer& buffer, GraphNodeIndex sourceNode,
		bool isFromActiveBranch) const
	{
		auto percentageAtEnd = [end, backward](const AnimationClipSourceEvent& event)
		{
			if (!event.IsDurationEvent())
				return 1.0f;
			const float playStart = GetPlayStart(event, backward);
			const float playEnd = GetPlayEnd(event, backward);
			// Inside it where the update ends; otherwise it was left within the update.
			if (playStart < end && end < playEnd)
				return (end - playStart) / (playEnd - playStart);
			return 1.0f;
		};
		auto isActiveAtStart = [from, backward](const AnimationClipSourceEvent& event)
		{
			return event.IsDurationEvent() && GetPlayStart(event, backward) < from && GetPlayEnd(event, backward) > from;
		};

		// The events the playhead is inside when the update begins, then the starts it reaches: those after it, then (past
		// the loop) those before it.
		for (size_t index = 0; index < m_Events.size(); index++)
		{
			const AnimationClipSourceEvent& event = GetPlayEvent(index, backward);
			if (isActiveAtStart(event))
				AddEvent(event, percentageAtEnd(event), buffer, sourceNode, isFromActiveBranch);
		}
		for (size_t index = 0; index < m_Events.size(); index++)
		{
			const AnimationClipSourceEvent& event = GetPlayEvent(index, backward);
			if (GetPlayStart(event, backward) >= from)
				AddEvent(event, percentageAtEnd(event), buffer, sourceNode, isFromActiveBranch);
		}
		for (size_t index = 0; index < m_Events.size(); index++)
		{
			const AnimationClipSourceEvent& event = GetPlayEvent(index, backward);
			if (GetPlayStart(event, backward) < from && !isActiveAtStart(event))
				AddEvent(event, percentageAtEnd(event), buffer, sourceNode, isFromActiveBranch);
		}
	}

	void AnimationClipSetupSource::AddEvent(const AnimationClipSourceEvent& event, float percentageThrough, SampledEventBuffer& buffer,
		GraphNodeIndex sourceNode, bool isFromActiveBranch) const
	{
		SampledEvent sampled;
		sampled.ID = event.ID;
		sampled.Name = event.Name;
		sampled.SourceNode = sourceNode;
		sampled.IsGraphEvent = false;
		sampled.EventType = event.Type;
		sampled.Foot = event.Type == AnimationEventType::Foot ? event.Foot : FootPhase::None;
		sampled.Rule = event.Rule;
		sampled.IsFromActiveBranch = isFromActiveBranch;
		sampled.PercentageThrough = percentageThrough;
		sampled.Duration = event.Duration;
		buffer.Add(sampled);
	}

}
