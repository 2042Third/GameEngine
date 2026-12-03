// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Selector.h
#pragma once

#include "Strata/Animation/Graph/ClipReferenceNode.h"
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
	// plays nothing. The clip selectors choose among clips (each option a Clip node or another clip selector) and play one
	// clip, so nodes that need a clip behind their input (VelocityBasedSpeedScale, VelocityBlend) take them as one.
	//
	// Not ported: Esoterica's IDBasedSelector and IDBasedAnimationClipSelector (an option per ID parameter value).

	// "Selector": the first Option whose Condition input (ConditionN for OptionN) is true. Conditions are read only when it
	// starts.
	class SelectorNode : public PoseNode
	{
	public:
		static constexpr const char* c_TypeName = "Selector";
		static constexpr uint32_t c_MaxOptions = 8;
		static constexpr uint32_t c_FirstConditionPin = 0;
		static constexpr uint32_t c_FirstOptionPin = c_FirstConditionPin + c_MaxOptions;

		explicit SelectorNode(const AnimationNodeInstantiation& instantiation);

		const SyncTrack& GetSyncTrack() const override;
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;
		// The chosen option (-1: none).
		int32_t GetSelectedOption() const { return m_Selected; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		std::vector<PoseNode*> m_Options;
		std::vector<BoolValueNode*> m_Conditions;
		int32_t m_Selected = -1;
	};

	// "ParameterizedSelector": the option the Parameter input picks: its whole part (of its absolute value) counts through
	// the options, each Option taking as many counts as its Weight (Weight 0: never chosen), wrapping around (a random
	// number picks randomly by weight; 0, 1, 2... pick the options in turn). With IgnoreInvalidOptions, clip options
	// without a clip are left out.
	class ParameterizedSelectorNode : public PoseNode
	{
	public:
		static constexpr const char* c_TypeName = "ParameterizedSelector";
		static constexpr uint32_t c_MaxOptions = 16;
		static constexpr uint32_t c_ParameterPin = 0;
		static constexpr uint32_t c_FirstOptionPin = 1;
		static constexpr uint32_t c_IgnoreInvalidOptionsProperty = 0;
		static constexpr uint32_t c_WeightOptionProperty = 0; // Per Option pin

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
		FloatValueNode* m_Parameter = nullptr;
		std::vector<PoseNode*> m_Options;
		std::vector<uint8_t> m_Weights;
		bool m_IgnoreInvalidOptions = false;
		int32_t m_Selected = -1;
	};

	// "ClipSelector" (Esoterica's AnimationClipSelectorNode): a Selector whose options are clips. A chosen option without a
	// clip is let go, and the node plays nothing.
	class ClipSelectorNode : public ClipReferenceNode
	{
	public:
		static constexpr const char* c_TypeName = "ClipSelector";
		static constexpr uint32_t c_MaxOptions = SelectorNode::c_MaxOptions;
		static constexpr uint32_t c_FirstConditionPin = SelectorNode::c_FirstConditionPin;
		static constexpr uint32_t c_FirstOptionPin = SelectorNode::c_FirstOptionPin;

		explicit ClipSelectorNode(const AnimationNodeInstantiation& instantiation);

		const SyncTrack& GetSyncTrack() const override;
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;
		int32_t GetSelectedOption() const { return m_Selected; }

		bool HasClip() const override;
		const AnimationClipSource* GetSource() const override;
		const AnimationClip* GetClip() const override;
		void DisableRootMotionSampling() override;
		bool IsLooping() const override;
		float GetAverageLinearVelocity(const GraphContext& context) const override;
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		std::vector<ClipReferenceNode*> m_Options;
		std::vector<BoolValueNode*> m_Conditions;
		ClipReferenceNode* m_SelectedNode = nullptr;
		int32_t m_Selected = -1;
	};

	// "ParameterizedClipSelector" (Esoterica's ParameterizedAnimationClipSelectorNode): a ParameterizedSelector whose
	// options are clips (a random walk variant a VelocityBasedSpeedScale plays at the character's speed). A chosen option
	// without a clip is let go, and the node plays nothing.
	class ParameterizedClipSelectorNode : public ClipReferenceNode
	{
	public:
		static constexpr const char* c_TypeName = "ParameterizedClipSelector";
		static constexpr uint32_t c_MaxOptions = ParameterizedSelectorNode::c_MaxOptions;
		static constexpr uint32_t c_ParameterPin = ParameterizedSelectorNode::c_ParameterPin;
		static constexpr uint32_t c_FirstOptionPin = ParameterizedSelectorNode::c_FirstOptionPin;
		static constexpr uint32_t c_IgnoreInvalidOptionsProperty = ParameterizedSelectorNode::c_IgnoreInvalidOptionsProperty;
		static constexpr uint32_t c_WeightOptionProperty = ParameterizedSelectorNode::c_WeightOptionProperty;

		explicit ParameterizedClipSelectorNode(const AnimationNodeInstantiation& instantiation);

		const SyncTrack& GetSyncTrack() const override;
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;
		int32_t GetSelectedOption() const { return m_Selected; }

		bool HasClip() const override;
		const AnimationClipSource* GetSource() const override;
		const AnimationClip* GetClip() const override;
		void DisableRootMotionSampling() override;
		bool IsLooping() const override;
		float GetAverageLinearVelocity(const GraphContext& context) const override;
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		FloatValueNode* m_Parameter = nullptr;
		std::vector<ClipReferenceNode*> m_Options;
		std::vector<uint8_t> m_Weights;
		bool m_IgnoreInvalidOptions = false;
		ClipReferenceNode* m_SelectedNode = nullptr;
		int32_t m_Selected = -1;
	};

	// Registers the Selector, ParameterizedSelector, ClipSelector and ParameterizedClipSelector node types.
	void RegisterSelectorNodes(AnimationNodeRegistry& registry);

}
