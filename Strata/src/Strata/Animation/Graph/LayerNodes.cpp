// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Layers.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/LayerNodes.h"

#include "Strata/Animation/AnimationBlender.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/BlendTasks.h"
#include "Strata/Animation/Graph/PoseNodeHelpers.h"
#include "Strata/Core/Assert.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace Strata
{

	namespace
	{

		// Esoterica's Math::LargeEpsilon: layers this light are not blended.
		constexpr float c_LayerWeightEpsilon = 1.0e-4f;

		bool IsStateMachineInput(const AnimationGraphDefinition& graph, const AnimationNodeDefinition& layer)
		{
			const GraphNodeIndex input = layer.GetInput(PoseLayerNode::c_InputPin);
			if (input < 0 || static_cast<size_t>(input) >= graph.GetNodes().size())
				return false;
			const AnimationNodeDescriptor* descriptor = graph.GetNode(input).Descriptor;
			return descriptor && descriptor->IsStateMachine;
		}

	}

	PoseLayerNode::PoseLayerNode(const AnimationNodeInstantiation& instantiation)
		: LayerNode(instantiation),
		  m_Input(instantiation.GetInput<PoseNode>(c_InputPin)),
		  m_Weight(instantiation.GetInput<FloatValueNode>(c_WeightPin)),
		  m_RootMotionWeight(instantiation.GetInput<FloatValueNode>(c_RootMotionWeightPin)),
		  m_BoneMask(instantiation.GetInput<BoneMaskValueNode>(c_BoneMaskPin))
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		const int32_t mode = node.GetInt(c_BlendModeProperty);
		m_BlendMode = mode == 1 ? LayerBlendMode::Additive : mode == 2 ? LayerBlendMode::ModelSpace : LayerBlendMode::Overlay;
		m_IsSynchronized = node.GetBool(c_IsSynchronizedProperty);
		m_IgnoreEvents = node.GetBool(c_IgnoreEventsProperty);
		m_IsStateMachineLayer = IsStateMachineInput(instantiation.Graph, node);
	}

	void PoseLayerNode::InitializeInternal(GraphContext& context)
	{
		LayerNode::InitializeInternal(context);
		if (m_Weight)
			m_Weight->Initialize(context);
		if (m_RootMotionWeight)
			m_RootMotionWeight->Initialize(context);
		if (m_BoneMask)
			m_BoneMask->Initialize(context);
	}

	void PoseLayerNode::ShutdownInternal(GraphContext& context)
	{
		if (m_BoneMask)
			m_BoneMask->Shutdown(context);
		if (m_RootMotionWeight)
			m_RootMotionWeight->Shutdown(context);
		if (m_Weight)
			m_Weight->Shutdown(context);
		LayerNode::ShutdownInternal(context);
	}

	void PoseLayerNode::BeginUpdate(GraphContext& context, GraphLayerContext& layer)
	{
		MarkNodeActive(context);
		if (m_Weight)
			layer.LayerWeight = AnimationBlender::SanitizeWeight(m_Weight->GetValue<float>(context));
		if (m_RootMotionWeight)
		{
			const float weight = m_RootMotionWeight->GetValue<float>(context);
			layer.RootMotionLayerWeight = std::isfinite(weight) ? weight : 0.0f;
		}
		if (m_BoneMask)
		{
			if (const BoneMaskTaskList* list = m_BoneMask->GetValue<const BoneMaskTaskList*>(context))
				layer.LayerMaskTaskList.CopyFrom(*list);
		}
	}

	LayerBlendNode::LayerBlendNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation),
		  m_Base(instantiation.GetInput<PoseNode>(c_BasePin))
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_OnlySampleBaseRootMotion = node.GetBool(c_OnlySampleBaseRootMotionProperty);
		m_Layers.resize(std::min(node.DynamicInputCount, c_MaxLayers));
		for (size_t layer = 0; layer < m_Layers.size(); layer++)
			m_Layers[layer].Node = dynamic_cast<PoseLayerNode*>(instantiation.GetInput<LayerNode>(c_FirstLayerPin + static_cast<uint32_t>(layer)));
	}

	void LayerBlendNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Base->Initialize(context, initialTime);
		m_PreviousTime = m_Base->GetPreviousTime();
		m_CurrentTime = m_Base->GetCurrentTime();
		m_Duration = m_Base->GetDuration();
		for (LayerState& layer : m_Layers)
		{
			layer.Weight = 0.0f;
			layer.Context.Reset();
			if (!layer.Node)
				continue;
			layer.Node->Initialize(context);
			// Synchronized layers start where the base starts; the others at their own start.
			layer.Node->GetInput()->Initialize(context, layer.Node->IsSynchronized() ? initialTime : SyncTrackTime());
		}
	}

	void LayerBlendNode::ShutdownInternal(GraphContext& context)
	{
		for (LayerState& layer : m_Layers)
		{
			if (!layer.Node)
				continue;
			layer.Node->GetInput()->Shutdown(context);
			layer.Node->Shutdown(context);
		}
		m_Base->Shutdown(context);
		PoseNode::ShutdownInternal(context);
	}

	PoseNodeResult LayerBlendNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		MarkNodeActive(context);
		PoseNodeResult result;
		if (updateRange)
		{
			result = m_Base->Update(context, updateRange);
			m_PreviousTime = GetSyncTrack().GetPercentageThrough(updateRange->StartTime);
			m_CurrentTime = m_Base->GetCurrentTime();
		}
		else
		{
			m_PreviousTime = m_Base->GetCurrentTime();
			result = m_Base->Update(context);
			m_CurrentTime = m_Base->GetCurrentTime();
		}
		m_Duration = m_Base->GetDuration();
		// The layers are blended onto a task of the base in every case (in the layer this node may itself be in).
		if (!result.HasRegisteredTasks())
			result.Task = PoseNodeHelpers::RegisterDefaultPose(context, GetNodeIndex());
		UpdateLayers(context, result);
		return result;
	}

	void LayerBlendNode::UpdateLayers(GraphContext& context, PoseNodeResult& result)
	{
		const SyncTrack& baseTrack = m_Base->GetSyncTrack();
		const SyncTrackTimeRange layerRange(baseTrack.GetTime(m_Base->GetPreviousTime()), baseTrack.GetTime(m_Base->GetCurrentTime()));
		// This node may itself be inside a layer: its layers have contexts of their own, and the outer one comes back after.
		GraphLayerContext* outerLayer = context.Layer;

		for (LayerState& layer : m_Layers)
		{
			layer.Weight = 0.0f;
			if (!layer.Node)
				continue;
			PoseLayerNode& node = *layer.Node;
			layer.Context.Reset();
			layer.Context.IsAdditive = node.GetBlendMode() == LayerBlendMode::Additive;
			context.Layer = &layer.Context;
			const PoseTaskList::Marker taskMarker = context.Tasks->GetMarker();
			const GraphProbeBuffer::Marker probeMarker = context.Probes ? context.Probes->GetMarker() : GraphProbeBuffer::Marker();

			node.BeginUpdate(context, layer.Context);

			// State machine layers always update (their transitions run, and their states change the layer's weight).
			PoseNodeResult layerResult;
			layerResult.Events = context.GetEmptySampledEventRange();
			if (node.IsStateMachineLayer() || layer.Context.LayerWeight > 0.0f)
				layerResult = node.IsSynchronized() ? node.GetInput()->Update(context, &layerRange) : node.GetInput()->Update(context);
			layer.Weight = AnimationBlender::SanitizeWeight(layer.Context.LayerWeight);

			if (layerResult.HasRegisteredTasks() && layer.Weight > c_LayerWeightEpsilon)
			{
				const BoneMaskTaskList* mask = layer.Context.LayerMaskTaskList.HasTasks() ? &layer.Context.LayerMaskTaskList : nullptr;
				LayerBlendMode mode = node.GetBlendMode();
				// A model-space blend needs a mask: only a state machine layer whose states gave none gets here (Prepare
				// refuses the others), and it falls back as Esoterica's does.
				if (mode == LayerBlendMode::ModelSpace && !mask)
					mode = LayerBlendMode::Overlay;
				switch (mode)
				{
					case LayerBlendMode::Overlay:
						result.Task = context.Tasks->Register(GetNodeIndex(), OverlayBlendTask::Make(layer.Weight, mask), { result.Task, layerResult.Task });
						break;
					case LayerBlendMode::Additive:
						result.Task = context.Tasks->Register(GetNodeIndex(), AdditiveBlendTask::Make(layer.Weight, mask), { result.Task, layerResult.Task });
						break;
					case LayerBlendMode::ModelSpace:
						result.Task = context.Tasks->Register(GetNodeIndex(), ModelSpaceBlendTask::Make(layer.Weight, mask), { result.Task, layerResult.Task });
						break;
				}
				if (!m_OnlySampleBaseRootMotion)
				{
					const RootMotionBlendMode rootMotionMode = mode == LayerBlendMode::Additive ? RootMotionBlendMode::Additive : RootMotionBlendMode::Blend;
					result.RootMotionDelta = AnimationBlender::BlendRootMotionDeltas(result.RootMotionDelta, layerResult.RootMotionDelta,
						layer.Weight * layer.Context.RootMotionLayerWeight, rootMotionMode);
				}
			}
			else
			{
				// The layer turned out to be off (or posed nothing): whatever it registered goes, tasks and probes, so no ray
				// is cast for a task that will not run. The events of a layer that posed something stay but are ignored.
				if (layerResult.HasRegisteredTasks() && context.Events)
					context.Events->MarkIgnored(layerResult.Events);
				context.Tasks->Rollback(taskMarker);
				if (context.Probes)
					context.Probes->Rollback(probeMarker);
			}

			if (!layerResult.Events.IsEmpty() && context.Events)
			{
				context.Events->ScaleWeights(layerResult.Events, layer.Weight);
				if (node.IgnoresEvents())
					context.Events->MarkIgnored(layerResult.Events);
				result.Events = PoseNodeHelpers::CombineEventRanges(result.Events, layerResult.Events);
			}
			context.Layer = nullptr;
		}
		context.Layer = outerLayer;
	}

	void RegisterLayerNodes(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor layer = MakeAnimationNodeDescriptor<PoseLayerNode>(PoseLayerNode::c_TypeName, "Blends", GraphValueType::Layer,
			"One layer of a LayerBlend: a pose laid over the poses below it by weight and bone mask (a state machine as its input multiplies "
			"its states' weights and masks into the layer's)");
		layer.Inputs = { { "Input", GraphValueType::Pose, true, "The layer's pose" },
			{ "Weight", GraphValueType::Float, false, "How much of the layer shows, 0 to 1 (unconnected: 1)" },
			{ "RootMotionWeight", GraphValueType::Float, false, "How much of the layer's root motion is blended in, times its weight (unconnected: 1)" },
			{ "BoneMask", GraphValueType::BoneMask, false, "The joints the layer changes (unconnected: all)" } };
		layer.Properties.push_back(AnimationNodeProperty::Enum("BlendMode", { "Overlay", "Additive", "ModelSpace" }, 0,
			"Overlay blends towards the layer's pose; Additive adds the layer's additive pose; ModelSpace keeps the masked joints' orientation in the "
			"model (needs a bone mask)"));
		layer.Properties.push_back(AnimationNodeProperty::Bool("IsSynchronized", false,
			"Whether the layer follows the base's sync track (its feet in step with the base's) rather than its own time"));
		layer.Properties.push_back(AnimationNodeProperty::Bool("IgnoreEvents", false, "Whether the layer's events are marked ignored"));
		layer.Prepare = [](const AnimationNodePreparation& preparation, Ref<const AnimationNodeSharedData>&, std::string& outError)
		{
			// A model-space blend keeps the masked joints' orientation: without a mask it would quietly be an overlay (state
			// machine layers may get their mask from their states).
			const AnimationNodeDefinition& node = preparation.Node;
			const bool modelSpace = node.GetInt(PoseLayerNode::c_BlendModeProperty) == static_cast<int32_t>(LayerBlendMode::ModelSpace);
			if (modelSpace && node.GetInput(PoseLayerNode::c_BoneMaskPin) == c_NoGraphNode && !IsStateMachineInput(preparation.Graph, node))
			{
				outError = "a ModelSpace layer needs a bone mask: connect 'BoneMask' (or use Overlay)";
				return false;
			}
			return true;
		};
		// Additive and model-space layers move joints beyond any one clip's reach, by as much as the additive pose or the kept
		// orientations take them: no bound. An overlay blends between poses whose clips the reach already holds.
		layer.ExtendReach = [](const AnimationNodeDefinition& node, const Skeleton&) -> std::optional<float>
		{
			if (node.GetInt(PoseLayerNode::c_BlendModeProperty) == static_cast<int32_t>(LayerBlendMode::Overlay))
				return 0.0f;
			return std::nullopt;
		};
		std::string error;
		bool registered = registry.Register(std::move(layer), &error);
		ST_CORE_VERIFY(registered, "{}", error);

		AnimationNodeDescriptor blend = MakeAnimationNodeDescriptor<LayerBlendNode>(LayerBlendNode::c_TypeName, "Blends", GraphValueType::Pose,
			"Lays its Layers over its Base in order (upper body actions over locomotion, additive breathing): the base gives the time and sync track");
		blend.Inputs = { { "Base", GraphValueType::Pose, true, "The pose the layers are laid over" } };
		AnimationDynamicPins layers;
		layers.Prefix = "Layer";
		layers.Type = GraphValueType::Layer;
		layers.Min = 1;
		layers.Max = LayerBlendNode::c_MaxLayers;
		layers.Description = "A layer (a Layer node), laid over the base and the layers before it";
		blend.DynamicInputs = std::move(layers);
		blend.Properties.push_back(AnimationNodeProperty::Bool("OnlySampleBaseRootMotion", true,
			"Whether the root motion is the base's alone (else the layers' blends in by their weights and root motion weights)"));
		// The base's default pose and a blend per layer.
		blend.MaxTasksPerUpdate = 1 + LayerBlendNode::c_MaxLayers;
		registered = registry.Register(std::move(blend), &error);
		ST_CORE_VERIFY(registered, "{}", error);
	}

}
