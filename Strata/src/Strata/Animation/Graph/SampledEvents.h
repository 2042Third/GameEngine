// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_SampledEvents.h,
// Code/Engine/Animation/Graph/Animation_RuntimeGraph_SampledEvents.cpp
#pragma once

#include "Strata/Animation/AnimationEventTypes.h"
#include "Strata/Animation/Graph/AnimationGraphTypes.h"

#include <algorithm>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace Strata
{

	// What emitted a graph event.
	enum class GraphEventType : uint8_t
	{
		Entry = 0,    // A state was entered (a transition into it started)
		FullyInState, // A state is the only one playing
		Exit,         // A state is being left (a transition out of it started)
		Timed,        // A state's timed event
		Generic       // A node other than a state
	};

	// An event sampled during an update: an animation event (from a clip, in its range of the update; its EventType says
	// what it means, with its foot phase or transition rule) or a graph event (from a node; GraphType says which). Weights follow the blends and transitions the event passed through; events from a branch being left
	// are inactive, and nodes may mark events ignored (a layer that ignores its events). Name views text of the asset that
	// holds the event, which outlives the update.
	struct SampledEvent
	{
		static constexpr uint32_t c_NoSourceEvent = 0xFFFFFFFFu;

		AnimationID ID = c_NoAnimationID;
		std::string_view Name;
		GraphNodeIndex SourceNode = c_NoGraphNode;
		bool IsGraphEvent = false;
		GraphEventType GraphType = GraphEventType::Generic;       // Graph events
		AnimationEventType EventType = AnimationEventType::ID;    // Animation events
		FootPhase Foot = FootPhase::None;                         // Animation events of type Foot
		TransitionRule Rule = TransitionRule::AllowTransition;    // Animation events of type Transition
		bool IsFromActiveBranch = true;
		bool IsIgnored = false;
		float Weight = 1.0f;
		float PercentageThrough = 1.0f; // Animation events: how far through the event when sampled (duration events)
		float Duration = 0.0f;          // Animation events: the event's length in seconds (0: immediate)
		// Animation events: which event of its source this is (its index there; c_NoSourceEvent when unknown). A clip
		// node matches the samples of one duration event on both sides of a loop boundary by it (with SourceNode).
		uint32_t SourceEvent = c_NoSourceEvent;

		// An animation event without a duration (fired once; event tracking never counts it as continuing).
		bool IsImmediate() const { return !IsGraphEvent && !(Duration > 0.0f); }
		// Whether this sample counts less than another of the same event (Esoterica's): ignored below not ignored, from an
		// inactive branch below from the active one, else the lower weight.
		bool IsLessRelevant(const SampledEvent& other) const;
		// Whether two samples are of one event (Esoterica's unique id): the same node and kind, and for graph events the same
		// id and graph event type, for animation events the same source event (and id). Weights, flags and how far through
		// the event they are do not count.
		static bool IsSameEvent(const SampledEvent& a, const SampledEvent& b);
	};

	// A range [Start, End) of the sampled event buffer: what a node and its inputs emitted in an update.
	struct SampledEventRange
	{
		uint16_t Start = 0;
		uint16_t End = 0;

		uint32_t GetLength() const { return End > Start ? static_cast<uint32_t>(End - Start) : 0u; }
		bool IsEmpty() const { return End <= Start; }
	};

	// The events of one update of one graph instance, in the order nodes emitted them. Its capacity is fixed when the
	// instance is made: it never allocates while updating, and events past it are dropped (and counted).
	class SampledEventBuffer
	{
	public:
		static constexpr uint32_t c_DefaultCapacity = 256;

		explicit SampledEventBuffer(uint32_t capacity = c_DefaultCapacity)
			: m_Capacity(std::min<uint32_t>(capacity, 0xFFFF))
		{
			m_Events.reserve(m_Capacity);
		}

		void Reset()
		{
			m_Events.clear();
			m_Dropped = 0;
		}

		uint32_t GetCount() const { return static_cast<uint32_t>(m_Events.size()); }
		uint32_t GetCapacity() const { return m_Capacity; }
		uint32_t GetDroppedCount() const { return m_Dropped; }
		// An empty range at the end of the buffer (where the next event will go).
		SampledEventRange GetEmptyRange() const { return SampledEventRange { static_cast<uint16_t>(m_Events.size()), static_cast<uint16_t>(m_Events.size()) }; }

		// Adds an event; null (and the event counted as dropped) when the buffer is full.
		SampledEvent* Add(const SampledEvent& event)
		{
			if (m_Events.size() >= m_Capacity)
			{
				m_Dropped++;
				return nullptr;
			}
			m_Events.push_back(event);
			return &m_Events.back();
		}

		// Removes the event at an index (later events move down); nothing for an index out of range.
		void Erase(uint32_t index)
		{
			if (index < m_Events.size())
				m_Events.erase(m_Events.begin() + index);
		}

		std::span<const SampledEvent> GetEvents() const { return m_Events; }
		std::span<SampledEvent> GetEvents(SampledEventRange range)
		{
			const size_t end = std::min<size_t>(range.End, m_Events.size());
			const size_t start = std::min<size_t>(range.Start, end);
			return std::span<SampledEvent>(m_Events.data() + start, end - start);
		}

		// Scales the weights of a range (a blend's or transition's share).
		void ScaleWeights(SampledEventRange range, float weight)
		{
			for (SampledEvent& event : GetEvents(range))
				event.Weight *= weight;
		}
		void MarkIgnored(SampledEventRange range)
		{
			for (SampledEvent& event : GetEvents(range))
				event.IsIgnored = true;
		}
		void MarkInactiveBranch(SampledEventRange range)
		{
			for (SampledEvent& event : GetEvents(range))
				event.IsFromActiveBranch = false;
		}
		// Sets both flags on a range (a node passing its input's events on as ignored or from another branch).
		void MarkEvents(SampledEventRange range, bool isIgnored, bool isFromActiveBranch)
		{
			for (SampledEvent& event : GetEvents(range))
			{
				event.IsIgnored = isIgnored;
				event.IsFromActiveBranch = isFromActiveBranch;
			}
		}
		void MarkIgnoredAndClearWeights(SampledEventRange range)
		{
			for (SampledEvent& event : GetEvents(range))
			{
				event.IsIgnored = true;
				event.Weight = 0.0f;
			}
		}

		// Blends the events of two inputs a node blends by `weight` (the second's share; Esoterica's BlendEventRanges): the
		// first range's weights are scaled by 1 - weight and the second's by weight, and the range of both is returned. The
		// second range starts where the first ends (the node updated its inputs one after the other); empty ranges are
		// allowed, and two empty ones give the empty range at the end of the buffer.
		SampledEventRange BlendEventRanges(SampledEventRange first, SampledEventRange second, float weight);

		// Whether the buffer (or a range of it) holds a graph event with this id that is not ignored, from the active branch
		// only if asked; ContainsSpecificGraphEvent also asks for its type.
		bool ContainsGraphEvent(AnimationID id, bool onlyFromActiveBranch = false) const;
		bool ContainsGraphEvent(SampledEventRange range, AnimationID id, bool onlyFromActiveBranch = false) const;
		bool ContainsSpecificGraphEvent(GraphEventType type, AnimationID id, bool onlyFromActiveBranch = false) const;
		bool ContainsSpecificGraphEvent(SampledEventRange range, GraphEventType type, AnimationID id, bool onlyFromActiveBranch = false) const;
		// The same for animation events (from clips) with this id.
		bool ContainsAnimationEvent(SampledEventRange range, AnimationID id, bool onlyFromActiveBranch = false) const;
		std::span<const SampledEvent> GetEvents(SampledEventRange range) const
		{
			const size_t end = std::min<size_t>(range.End, m_Events.size());
			const size_t start = std::min<size_t>(range.Start, end);
			return std::span<const SampledEvent>(m_Events.data() + start, end - start);
		}
		// The whole buffer as a range.
		SampledEventRange GetFullRange() const { return SampledEventRange { 0, static_cast<uint16_t>(m_Events.size()) }; }
	private:
		std::vector<SampledEvent> m_Events;
		uint32_t m_Capacity = 0;
		uint32_t m_Dropped = 0;
	};

	// What an animator's events did from one update to the next (Esoterica's event tracking): events received for the first
	// time (every immediate event, and duration and graph events that were not being received), events still being received
	// (duration and graph events received in the previous update too) and events no longer received (being received in the
	// previous update, not in this one). Ignored events do not count; when one event is sampled several times (a state left
	// and entered again in a transition), the most relevant sample counts (SampledEvent::IsLessRelevant). Lists keep the
	// order events were sampled in. The capacity is fixed when it is made: it never allocates while updating, and events past
	// it are dropped (and counted). Events carry views of their assets' names, so a tracker lives no longer than the
	// instance whose events it tracks.
	class SampledEventTracker
	{
	public:
		explicit SampledEventTracker(uint32_t capacity = SampledEventBuffer::c_DefaultCapacity);

		// Takes one update's events (SampledEventBuffer::GetEvents).
		void Update(std::span<const SampledEvent> events);
		// Forgets every event (an animator that restarts).
		void Reset();
		// Starts over from what `previous` was receiving (the tracker of an instance this one's instance replaces, a hot
		// reload): its continuing events and its new events that last count as received in the previous update, so that the
		// same events (SampledEvent::IsSameEvent) continue in the next update rather than start again, and those that do not
		// come again end. Their names view the previous instance's assets: it lives until this tracker updated twice.
		void TakeOver(const SampledEventTracker& previous);

		std::span<const SampledEvent> GetNewEvents() const { return m_New; }
		std::span<const SampledEvent> GetContinuingEvents() const { return m_Continuing; }
		std::span<const SampledEvent> GetEndedEvents() const { return m_Ended; }
		uint32_t GetCapacity() const { return m_Capacity; }
		uint32_t GetDroppedCount() const { return m_Dropped; }
	private:
		bool Push(std::vector<SampledEvent>& list, const SampledEvent& event);
		// Adds the event, or replaces a less relevant sample of it.
		void AddMostRelevant(std::vector<SampledEvent>& list, const SampledEvent& event);
	private:
		std::vector<SampledEvent> m_New;
		std::vector<SampledEvent> m_Continuing;
		std::vector<SampledEvent> m_Ended;
		std::vector<SampledEvent> m_Previous; // Scratch: what was being received before this update
		uint32_t m_Capacity = 0;
		uint32_t m_Dropped = 0;
	};

}
