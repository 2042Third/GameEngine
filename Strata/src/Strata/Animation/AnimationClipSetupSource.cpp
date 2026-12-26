#include "stpch.h"
#include "Strata/Animation/AnimationClipSetup.h"

#include "Strata/Animation/AnimationClip.h"

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

// The clip source half of AnimationClipSetup: its bound form and event sampling (the document half is in
// AnimationClipSetup.cpp).
namespace Strata
{

	void AnimationClipSetup::FollowClip(AnimationClipSetupData& data, const ClipFacts& facts, float duration)
	{
		if (std::none_of(data.Tracks.begin(), data.Tracks.end(), [](const AnimationEventTrack& track) { return track.Measured; }))
			return;
		const std::array<AnimationEventTrack, 2> made = AnimationClip::MakeFeetTracks(facts, duration);
		for (AnimationEventTrack& track : data.Tracks)
		{
			if (track.Measured)
				track.Events = made[track.Type == AnimationEventType::Foot ? 0 : 1].Events;
		}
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
		if (const ClipFacts* facts = bound->m_Clip->GetFacts())
			FollowClip(bound->m_Data, *facts, bound->m_Clip->GetDuration());
		// A measured track begins with its first mark: until then the clip is in the phase that began before its end, as it is
		// without a setup (AnimationClip::SetFacts).
		std::vector<AnimationEventTrack> tracks = bound->m_Data.Tracks;
		for (const AnimationEventTrack& track : bound->m_Data.Tracks)
		{
			if (!track.Measured || track.Type != AnimationEventType::Foot || track.Events.empty() || !(track.Events.front().StartTime > 0.0f))
				continue;
			AnimationEventTrack before;
			before.Name = "Feet Before";
			before.Type = AnimationEventType::Foot;
			before.Kind = AnimationEventTrackKind::Duration;
			before.Events.push_back(AnimationClipEvent { .Duration = track.Events.front().StartTime, .Foot = track.Events.back().Foot });
			tracks.push_back(std::move(before));
		}
		bound->m_Events = AnimationClipEventList(tracks, bound->m_Clip->GetDuration());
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
		if (!m_Clip)
			return SyncTrack::GetDefault();
		return m_Data.FindSyncTrack() ? m_Events.GetSyncTrack() : m_Clip->GetSyncTrack();
	}

	void AnimationClipSetup::SampleEvents(const AnimationClipEventQuery& query, SampledEventBuffer& events) const
	{
		if (m_Clip && m_Data.Tracks.empty())
			m_Clip->SampleEvents(query, events);
		else
			m_Events.Sample(query, events);
	}

}
