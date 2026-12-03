// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_SampledEvents.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/SampledEvents.h"

#include "Strata/Core/Assert.h"

#include <algorithm>
#include <cstddef>
#include <optional>

namespace Strata
{

	namespace
	{

		bool Matches(const SampledEvent& event, std::optional<GraphEventType> type, AnimationID id, bool onlyFromActiveBranch)
		{
			if (!event.IsGraphEvent || event.IsIgnored || (onlyFromActiveBranch && !event.IsFromActiveBranch))
				return false;
			return event.ID == id && (!type || event.GraphType == *type);
		}

	}

	bool SampledEvent::IsLessRelevant(const SampledEvent& other) const
	{
		if (IsIgnored && !other.IsIgnored)
			return true;
		if (!IsFromActiveBranch && other.IsFromActiveBranch)
			return true;
		return Weight < other.Weight;
	}

	bool SampledEvent::IsSameEvent(const SampledEvent& a, const SampledEvent& b)
	{
		if (a.IsGraphEvent != b.IsGraphEvent || a.SourceNode != b.SourceNode || a.ID != b.ID)
			return false;
		return a.IsGraphEvent ? a.GraphType == b.GraphType : a.SourceEvent == b.SourceEvent;
	}

	SampledEventRange SampledEventBuffer::BlendEventRanges(SampledEventRange first, SampledEventRange second, float weight)
	{
		ST_CORE_ASSERT(first.IsEmpty() || second.IsEmpty() || first.End == second.Start, "Blended event ranges [{}, {}) and [{}, {}) are not neighbors",
			first.Start, first.End, second.Start, second.End);
		ScaleWeights(first, 1.0f - weight);
		ScaleWeights(second, weight);
		if (!first.IsEmpty() && !second.IsEmpty())
			return SampledEventRange { std::min(first.Start, second.Start), std::max(first.End, second.End) };
		if (!first.IsEmpty())
			return first;
		if (!second.IsEmpty())
			return second;
		return GetEmptyRange();
	}

	bool SampledEventBuffer::ContainsGraphEvent(AnimationID id, bool onlyFromActiveBranch) const
	{
		return ContainsGraphEvent(GetFullRange(), id, onlyFromActiveBranch);
	}

	bool SampledEventBuffer::ContainsGraphEvent(SampledEventRange range, AnimationID id, bool onlyFromActiveBranch) const
	{
		for (const SampledEvent& event : GetEvents(range))
		{
			if (Matches(event, std::nullopt, id, onlyFromActiveBranch))
				return true;
		}
		return false;
	}

	bool SampledEventBuffer::ContainsSpecificGraphEvent(GraphEventType type, AnimationID id, bool onlyFromActiveBranch) const
	{
		return ContainsSpecificGraphEvent(GetFullRange(), type, id, onlyFromActiveBranch);
	}

	bool SampledEventBuffer::ContainsSpecificGraphEvent(SampledEventRange range, GraphEventType type, AnimationID id, bool onlyFromActiveBranch) const
	{
		for (const SampledEvent& event : GetEvents(range))
		{
			if (Matches(event, type, id, onlyFromActiveBranch))
				return true;
		}
		return false;
	}

	bool SampledEventBuffer::ContainsAnimationEvent(SampledEventRange range, AnimationID id, bool onlyFromActiveBranch) const
	{
		for (const SampledEvent& event : GetEvents(range))
		{
			if (!event.IsGraphEvent && !event.IsIgnored && (!onlyFromActiveBranch || event.IsFromActiveBranch) && event.ID == id)
				return true;
		}
		return false;
	}

	SampledEventTracker::SampledEventTracker(uint32_t capacity)
		: m_Capacity(capacity)
	{
		m_New.reserve(capacity);
		m_Continuing.reserve(capacity);
		m_Ended.reserve(capacity);
		m_Previous.reserve(capacity);
	}

	void SampledEventTracker::Reset()
	{
		m_New.clear();
		m_Continuing.clear();
		m_Ended.clear();
		m_Previous.clear();
		m_Dropped = 0;
	}

	void SampledEventTracker::TakeOver(const SampledEventTracker& previous)
	{
		Reset();
		// What Update counts as being received when it starts: the continuing events and the new ones that last.
		for (const SampledEvent& event : previous.m_Continuing)
			AddMostRelevant(m_Continuing, event);
		for (const SampledEvent& event : previous.m_New)
		{
			if (!event.IsImmediate())
				AddMostRelevant(m_Continuing, event);
		}
	}

	bool SampledEventTracker::Push(std::vector<SampledEvent>& list, const SampledEvent& event)
	{
		if (list.size() >= m_Capacity)
		{
			m_Dropped++;
			return false;
		}
		list.push_back(event);
		return true;
	}

	void SampledEventTracker::AddMostRelevant(std::vector<SampledEvent>& list, const SampledEvent& event)
	{
		for (SampledEvent& listed : list)
		{
			if (SampledEvent::IsSameEvent(listed, event))
			{
				if (listed.IsLessRelevant(event))
					listed = event;
				return;
			}
		}
		Push(list, event);
	}

	void SampledEventTracker::Update(std::span<const SampledEvent> events)
	{
		// What was being received when the update started: the events continuing, and those new in the last update that
		// last (immediate events are over once received).
		m_Previous.clear();
		for (const SampledEvent& event : m_Continuing)
			AddMostRelevant(m_Previous, event);
		for (const SampledEvent& event : m_New)
		{
			if (!event.IsImmediate())
				AddMostRelevant(m_Previous, event);
		}
		m_New.clear();
		m_Continuing.clear();
		m_Ended.clear();

		for (const SampledEvent& event : events)
		{
			if (event.IsIgnored)
				continue;
			bool found = false;
			for (SampledEvent& continuing : m_Continuing)
			{
				if (SampledEvent::IsSameEvent(continuing, event))
				{
					if (continuing.IsLessRelevant(event))
						continuing = event;
					found = true;
					break;
				}
			}
			if (found)
				continue;
			for (size_t index = 0; index < m_Previous.size(); index++)
			{
				if (SampledEvent::IsSameEvent(m_Previous[index], event))
				{
					Push(m_Continuing, event);
					m_Previous.erase(m_Previous.begin() + static_cast<std::ptrdiff_t>(index));
					found = true;
					break;
				}
			}
			// New: sampled twice in one update (a duration event on both sides of a loop seam, a state left and entered again
			// in a transition), it is new once, with its most relevant sample.
			if (!found)
				AddMostRelevant(m_New, event);
		}
		// What was being received and was not this update has ended.
		for (const SampledEvent& event : m_Previous)
			Push(m_Ended, event);
		m_Previous.clear();
	}

}
