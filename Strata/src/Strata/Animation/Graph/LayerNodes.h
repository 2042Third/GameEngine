// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Layers.h
#pragma once

#include "Strata/Animation/Graph/GraphContext.h"
#include "Strata/Animation/Graph/GraphNode.h"

#include <cstdint>
#include <vector>

namespace Strata
{

	class AnimationNodeRegistry;

	// "Layer": one layer of a LayerBlend (Esoterica's LayerDefinition, a node of its own in Strata's documents): its pose
	// Input, how it is laid over the poses below it (BlendMode: Overlay, Additive, ModelSpace), its Weight (0 to 1), the
	// RootMotionWeight its root motion is blended with (times its weight), a BoneMask limiting it to some joints, whether
	// it is synchronized with the base (its input then updates through the base's sync range) and whether its events are
	// ignored. Unconnected, Weight and RootMotionWeight are 1 and the mask covers every joint. A ModelSpace layer needs a
	// BoneMask (the graph does not compile without one), except a state machine layer, whose states may give it one.
	//
	// A layer whose Input is a state machine is a state machine layer: its states change its weight, root motion weight and
	// mask (they multiply theirs into the GraphLayerContext the blend sets up for the layer from these inputs,
	// GraphContext::Layer, and transitions blend those of the states they leave and enter: A2's StateMachine), so a
	// connected Weight scales what every state gives; it updates every update, also at weight 0, so its transitions run.
	// Esoterica ignores these inputs on state machine layers; Strata multiplies them in.
	class PoseLayerNode : public LayerNode
	{
	public:
		static constexpr const char* c_TypeName = "Layer";
		static constexpr uint32_t c_InputPin = 0;
		static constexpr uint32_t c_WeightPin = 1;
		static constexpr uint32_t c_RootMotionWeightPin = 2;
		static constexpr uint32_t c_BoneMaskPin = 3;
		static constexpr uint32_t c_BlendModeProperty = 0;
		static constexpr uint32_t c_IsSynchronizedProperty = 1;
		static constexpr uint32_t c_IgnoreEventsProperty = 2;

		explicit PoseLayerNode(const AnimationNodeInstantiation& instantiation);

		PoseNode* GetInput() const { return m_Input; }
		LayerBlendMode GetBlendMode() const { return m_BlendMode; }
		bool IsSynchronized() const { return m_IsSynchronized; }
		bool IgnoresEvents() const { return m_IgnoreEvents; }
		bool IsStateMachineLayer() const { return m_IsStateMachineLayer; }

		// Starts the layer's update: marks it active and sets the layer context's weight, root motion weight and mask from the
		// inputs (a state machine input then multiplies its states' into them).
		void BeginUpdate(GraphContext& context, GraphLayerContext& layer);
	protected:
		// The value inputs; the layer blend starts and stops the pose input (at the time the layer's synchronization asks).
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		PoseNode* m_Input = nullptr;
		FloatValueNode* m_Weight = nullptr;
		FloatValueNode* m_RootMotionWeight = nullptr;
		BoneMaskValueNode* m_BoneMask = nullptr;
		LayerBlendMode m_BlendMode = LayerBlendMode::Overlay;
		bool m_IsSynchronized = false;
		bool m_IgnoreEvents = false;
		bool m_IsStateMachineLayer = false;
	};

	// "LayerBlend": its Base with Layers laid over it in order (Esoterica's LayerBlendNode). The base updates as the blend
	// does (synchronized through its parent's range or by the time step) and gives the blend its time, duration and sync
	// track; each layer then updates in a GraphLayerContext of its own (synchronized layers through the range the base
	// moved), and a layer of weight above 1e-4 that registered a pose is blended over the result: Overlay (masked joints
	// towards the layer's), Additive (its additive pose added by weight and mask) or ModelSpace (masked chains keep the
	// layer's orientation in the model; a state machine layer whose states give no mask falls back to Overlay). Joints a
	// mask leaves at 0 keep what was below bit for bit. A layer that ends at weight 0 (a state machine layer's state can
	// do that) or poses nothing drops the tasks it registered and the probes it requested, and the events of a layer that
	// posed something are marked ignored. Layer events are weighted by the layer's weight and marked ignored when the
	// layer ignores events. Root motion is the base's unless OnlySampleBaseRootMotion is off: then each blended layer's is
	// blended in (added for Additive layers) by its weight times its root motion weight.
	class LayerBlendNode : public PoseNode
	{
	public:
		static constexpr const char* c_TypeName = "LayerBlend";
		static constexpr uint32_t c_MaxLayers = 8;
		static constexpr uint32_t c_BasePin = 0;
		static constexpr uint32_t c_FirstLayerPin = 1;
		static constexpr uint32_t c_OnlySampleBaseRootMotionProperty = 0;

		explicit LayerBlendNode(const AnimationNodeInstantiation& instantiation);

		const SyncTrack& GetSyncTrack() const override { return m_Base->GetSyncTrack(); }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;

		uint32_t GetLayerCount() const { return static_cast<uint32_t>(m_Layers.size()); }
		// A layer's weight in the last update (0 when it did not play).
		float GetLayerWeight(uint32_t layer) const { return layer < m_Layers.size() ? m_Layers[layer].Weight : 0.0f; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		void UpdateLayers(GraphContext& context, PoseNodeResult& result);
	private:
		// What a layer's blend task reads lives here, in the node, until the update's last task stage ran: the context's
		// mask list (blend tasks hold a pointer to it).
		struct LayerState
		{
			PoseLayerNode* Node = nullptr;
			GraphLayerContext Context;
			float Weight = 0.0f;
		};

		PoseNode* m_Base = nullptr;
		std::vector<LayerState> m_Layers;
		bool m_OnlySampleBaseRootMotion = true;
	};

	// Registers the Layer and LayerBlend node types.
	void RegisterLayerNodes(AnimationNodeRegistry& registry);

}
