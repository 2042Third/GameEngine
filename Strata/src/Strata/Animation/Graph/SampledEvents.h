// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_SampledEvents.h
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
	private:
		std::vector<SampledEvent> m_Events;
		uint32_t m_Capacity = 0;
		uint32_t m_Dropped = 0;
	};

}
