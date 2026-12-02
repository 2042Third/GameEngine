// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Selector.h
#pragma once

#include "Strata/Animation/Graph/GraphNode.h"

#include <cstdint>
#include <span>
#include <vector>

namespace Strata
{

	class AnimationNodeRegistry;

	// The selectors (Esoterica's): each chooses one of its Option inputs when it starts (it is initialized: when the graph
	// starts, when a state is entered) and plays that option until it stops; the options it did not choose are never
	// started. It passes the chosen option's pose, time, sync track, root motion and events through; without a choice it
	// plays nothing.

	// "Selector": the first Option whose Condition input (ConditionN for OptionN) is true. Conditions are read only when it
	// starts.
	class SelectorNode : public PoseNode
	{
	public:
		static constexpr const char* c_TypeName = "Selector";
		static constexpr uint32_t c_MaxOptions = 8;

		explicit SelectorNode(const AnimationNodeInstantiation& instantiation);

		const SyncTrack& GetSyncTrack() const override;
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;
		// The chosen option (-1: none).
		int32_t GetSelectedOption() const { return m_Selected; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		int32_t SelectOption(GraphContext& context) const;
	private:
		std::vector<PoseNode*> m_Options;
		std::vector<BoolValueNode*> m_Conditions;
		int32_t m_Selected = -1;
	};

	// "ParameterizedSelector": the option the Parameter input picks: its whole part (of its absolute value) counts through
	// the options, each Option taking as many counts as its Weight (Weight 0: never chosen), wrapping around (a random
	// number picks randomly by weight; 0, 1, 2... pick the options in turn). With IgnoreInvalidOptions, Clip options without a
	// clip are left out.
	class ParameterizedSelectorNode : public PoseNode
	{
	public:
		static constexpr const char* c_TypeName = "ParameterizedSelector";
		static constexpr uint32_t c_MaxOptions = 16;

		explicit ParameterizedSelectorNode(const AnimationNodeInstantiation& instantiation);

		const SyncTrack& GetSyncTrack() const override;
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;
		int32_t GetSelectedOption() const { return m_Selected; }

		// The option a parameter value picks among options with these weights (Esoterica's PickOption): -1 when every weight
		// is 0 (or there are none).
		static int32_t PickOption(std::span<const uint8_t> weights, float parameterValue);
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		int32_t SelectOption(GraphContext& context) const;
	private:
		FloatValueNode* m_Parameter = nullptr;
		std::vector<PoseNode*> m_Options;
		std::vector<uint8_t> m_Weights;
		bool m_IgnoreInvalidOptions = false;
		int32_t m_Selected = -1;
	};

	// Registers the Selector and ParameterizedSelector node types.
	void RegisterSelectorNodes(AnimationNodeRegistry& registry);

}
