// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Blend1D.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/Blend1DNode.h"

#include "Strata/Animation/AnimationBlender.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/BlendTasks.h"
#include "Strata/Animation/Graph/ClipReferenceNode.h"
#include "Strata/Animation/Graph/PoseNodeHelpers.h"
#include "Strata/Core/Assert.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace Strata
{

	namespace
	{

		// Esoterica's Math::Epsilon: weights this close to 0 or 1 play one source.
		constexpr float c_SingleSourceEpsilon = 1.0e-6f;

		class Blend1DSharedData : public AnimationNodeSharedData
		{
		public:
			BlendParameterization Parameterization;
		};

	}

	bool BlendParameterization::Create(std::span<const float> values, BlendParameterization& outParameterization)
	{
		outParameterization = BlendParameterization();
		if (values.size() < 2 || values.size() > c_MaxSources)
			return false;
		struct IndexValue
		{
			int16_t Index;
			float Value;
		};
		std::array<IndexValue, c_MaxSources> sorted {};
		const size_t count = values.size();
		for (size_t index = 0; index < count; index++)
		{
			if (!std::isfinite(values[index]))
				return false;
			sorted[index] = IndexValue { static_cast<int16_t>(index), values[index] };
		}
		// Equal values keep their input order, as Esoterica's sort predicate does.
		std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(count), [](const IndexValue& a, const IndexValue& b)
		{
			return a.Value == b.Value ? a.Index < b.Index : a.Value < b.Value;
		});
		for (size_t index = 0; index + 1 < count; index++)
			outParameterization.Ranges[index] = Range { sorted[index].Index, sorted[index + 1].Index, sorted[index].Value, sorted[index + 1].Value };
		outParameterization.RangeCount = static_cast<uint32_t>(count - 1);
		outParameterization.Min = sorted[0].Value;
		outParameterization.Max = sorted[count - 1].Value;
		return true;
	}

	BlendParameterization::Selection BlendParameterization::Evaluate(float value) const
	{
		Selection selection;
		if (RangeCount == 0)
			return selection;
		const float clamped = std::isfinite(value) ? std::clamp(value, Min, Max) : Min;
		const Range* chosen = &Ranges[0];
		float weight = 0.0f;
		for (uint32_t index = 0; index < RangeCount; index++)
		{
			const Range& range = Ranges[index];
			if (clamped >= range.Begin && clamped <= range.End)
			{
				chosen = &range;
				const float length = range.End - range.Begin;
				weight = length != 0.0f ? (clamped - range.Begin) / length : 0.0f;
				break;
			}
		}
		weight = std::clamp(weight, 0.0f, 1.0f);
		if (weight <= c_SingleSourceEpsilon)
		{
			selection.Source0 = chosen->Source0;
		}
		else if (weight >= 1.0f - c_SingleSourceEpsilon)
		{
			selection.Source0 = chosen->Source1;
		}
		else
		{
			selection.Source0 = chosen->Source0;
			selection.Source1 = chosen->Source1;
			selection.Weight = weight;
		}
		return selection;
	}

	Blend1DNode::Blend1DNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation)
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_Parameter = instantiation.GetInput<FloatValueNode>(c_ParameterInput);
		m_AllowLooping = node.GetBool(c_AllowLoopingProperty);
		m_Sources.reserve(node.DynamicInputCount);
		for (uint32_t source = 0; source < node.DynamicInputCount; source++)
			m_Sources.push_back(instantiation.GetInput<PoseNode>(c_FirstSourceInput + source));
		if (const Blend1DSharedData* shared = dynamic_cast<const Blend1DSharedData*>(node.Shared.get()))
			m_Parameterization = shared->Parameterization;
	}

	void Blend1DNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Parameter->Initialize(context);
		for (PoseNode* source : m_Sources)
			source->Initialize(context, initialTime);
		OnSourcesInitialized(context);
		m_EvaluatedUpdateID = 0xFFFFFFFFu;
		EvaluateBlendSpace(context);
		m_CurrentTime = m_BlendedSyncTrack.GetPercentageThrough(initialTime);
		m_PreviousTime = m_CurrentTime;
	}

	void Blend1DNode::ShutdownInternal(GraphContext& context)
	{
		for (PoseNode* source : m_Sources)
			source->Shutdown(context);
		m_Parameter->Shutdown(context);
		m_Selection = BlendParameterization::Selection();
		m_EvaluatedUpdateID = 0xFFFFFFFFu;
		PoseNode::ShutdownInternal(context);
	}

	void Blend1DNode::EvaluateBlendSpace(GraphContext& context)
	{
		// Once per update, also when the node is initialized in the update it first runs in.
		if (m_EvaluatedUpdateID == context.UpdateID)
			return;
		m_EvaluatedUpdateID = context.UpdateID;
		m_Selection = m_Parameterization.Evaluate(m_Parameter->GetValue<float>(context));
		if (m_Selection.Source0 < 0)
		{
			m_BlendedSyncTrack = SyncTrack::GetDefault();
			m_Duration = 0.0f;
			return;
		}
		const PoseNode* source0 = m_Sources[static_cast<size_t>(m_Selection.Source0)];
		const SyncTrack& track0 = source0->GetSyncTrack();
		if (m_Selection.Source1 < 0)
		{
			// A blend of the track with itself: the same events, starting at its start event, without the offset.
			m_BlendedSyncTrack = SyncTrack::Blend(track0, track0, 0.0f);
			m_Duration = source0->GetDuration();
			return;
		}
		const PoseNode* source1 = m_Sources[static_cast<size_t>(m_Selection.Source1)];
		const SyncTrack& track1 = source1->GetSyncTrack();
		m_BlendedSyncTrack = SyncTrack::Blend(track0, track1, m_Selection.Weight);
		m_Duration = SyncTrack::CalculateDurationSynchronized(source0->GetDuration(), source1->GetDuration(), track0.GetEventCount(), track1.GetEventCount(),
			m_BlendedSyncTrack.GetEventCount(), m_Selection.Weight);
	}

	PoseNodeResult Blend1DNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		MarkNodeActive(context);
		EvaluateBlendSpace(context);
		PoseNodeResult result;
		result.Events = context.GetEmptySampledEventRange();
		if (m_Selection.Source0 < 0)
			return result;

		SyncTrackTimeRange range;
		if (updateRange)
		{
			range = *updateRange;
		}
		else
		{
			const float delta = m_Duration > 0.0f ? context.DeltaTime / m_Duration : 0.0f;
			range.StartTime = m_BlendedSyncTrack.GetTime(m_CurrentTime);
			range.EndTime = m_BlendedSyncTrack.GetTime(PoseNodeHelpers::AdvancePercentage(m_CurrentTime, delta, m_AllowLooping));
		}

		PoseNode* source0 = m_Sources[static_cast<size_t>(m_Selection.Source0)];
		if (m_Selection.Source1 < 0)
		{
			result = source0->Update(context, &range);
		}
		else
		{
			PoseNode* source1 = m_Sources[static_cast<size_t>(m_Selection.Source1)];
			PoseNodeResult result0 = source0->Update(context, &range);
			PoseNodeResult result1 = source1->Update(context, &range);
			if (!result0.HasRegisteredTasks())
				result0.Task = PoseNodeHelpers::RegisterDefaultPose(context, GetNodeIndex());
			if (!result1.HasRegisteredTasks())
				result1.Task = PoseNodeHelpers::RegisterDefaultPose(context, GetNodeIndex());
			result.Task = context.Tasks->Register(GetNodeIndex(), BlendTask::Make(m_Selection.Weight), { result0.Task, result1.Task });
			result.RootMotionDelta = AnimationBlender::BlendRootMotionDeltas(result0.RootMotionDelta, result1.RootMotionDelta, m_Selection.Weight);
			result.Events = PoseNodeHelpers::BlendEventRanges(context, result0.Events, result1.Events, m_Selection.Weight);
		}
		m_PreviousTime = m_BlendedSyncTrack.GetPercentageThrough(range.StartTime);
		m_CurrentTime = m_BlendedSyncTrack.GetPercentageThrough(range.EndTime);
		return result;
	}

	VelocityBlendNode::VelocityBlendNode(const AnimationNodeInstantiation& instantiation)
		: Blend1DNode(instantiation)
	{
		// Prepare checked that every source plays one clip; a registry without that check gets 0 for the others.
		m_Clips.reserve(m_Sources.size());
		for (const PoseNode* source : m_Sources)
			m_Clips.push_back(dynamic_cast<const ClipReferenceNode*>(source));
	}

	void VelocityBlendNode::OnSourcesInitialized(GraphContext& context)
	{
		std::array<float, BlendParameterization::c_MaxSources> speeds {};
		const size_t count = std::min(m_Clips.size(), speeds.size());
		for (size_t source = 0; source < count; source++)
		{
			const float speed = m_Clips[source] ? m_Clips[source]->GetAverageLinearVelocity(context) : 0.0f;
			speeds[source] = std::isfinite(speed) ? speed : 0.0f;
		}
		// Finite values of 2 to 16 sources (the descriptor's pins): Create cannot refuse them.
		[[maybe_unused]] const bool created = BlendParameterization::Create(std::span<const float>(speeds.data(), count), m_Parameterization);
		ST_CORE_ASSERT(created, "VelocityBlend with {} sources", count);
	}

	void RegisterBlend1DNodes(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<Blend1DNode>(Blend1DNode::c_TypeName, "Blends", GraphValueType::Pose,
			"Blends the two sources whose Values bracket the Parameter (clamped to the smallest and largest Value), synchronized: the sources "
			"move through one blended sync track, so they keep their phase (a walk and a run keep their feet in step)");
		// Not "Blend1 D": the digit and the dimension are one word.
		descriptor.DisplayName = "Blend 1D";
		descriptor.Inputs = { { "Parameter", GraphValueType::Float, true, "The value that picks the sources and their blend" } };
		AnimationDynamicPins sources;
		sources.Prefix = "Source";
		sources.Type = GraphValueType::Pose;
		sources.Min = 2;
		sources.Max = BlendParameterization::c_MaxSources;
		sources.Description = "A pose to blend, placed at its Value on the parameter's axis";
		sources.Properties.push_back(AnimationNodeProperty::Float("Value", 0.0f, 0.0f, 0.0f, "Where the source sits on the parameter's axis"));
		descriptor.DynamicInputs = std::move(sources);
		descriptor.Properties.push_back(AnimationNodeProperty::Bool("AllowLooping", true,
			"Whether the blend starts over at its end when it updates on its own (synchronized by a parent, it follows the parent)"));
		// Two default poses for sources without a pose, and the blend.
		descriptor.MaxTasksPerUpdate = 3;
		descriptor.Prepare = [](const AnimationNodePreparation& preparation, Ref<const AnimationNodeSharedData>& outShared, std::string& outError)
		{
			const AnimationNodeDefinition& node = preparation.Node;
			std::array<float, BlendParameterization::c_MaxSources> values {};
			const uint32_t count = std::min(node.DynamicInputCount, BlendParameterization::c_MaxSources);
			for (uint32_t source = 0; source < count; source++)
				values[source] = node.GetDynamicInputProperties(source).GetFloat(Blend1DNode::c_ValueSourceProperty);
			Ref<Blend1DSharedData> shared = CreateRef<Blend1DSharedData>();
			if (!BlendParameterization::Create(std::span<const float>(values.data(), count), shared->Parameterization))
			{
				outError = "a Blend1D needs 2 to 16 sources with finite values";
				return false;
			}
			outShared = std::move(shared);
			return true;
		};
		std::string error;
		bool registered = registry.Register(std::move(descriptor), &error);
		ST_CORE_VERIFY(registered, "{}", error);

		AnimationNodeDescriptor velocity = MakeAnimationNodeDescriptor<VelocityBlendNode>(VelocityBlendNode::c_TypeName, "Blends", GraphValueType::Pose,
			"Blends clips by speed: each Source sits at its clip's average root speed, and the Parameter is the speed to move at (clamped to the "
			"slowest and fastest); synchronized as Blend1D (a walk and a run keep their feet in step)");
		velocity.Inputs = { { "Parameter", GraphValueType::Float, true, "The speed to move at (units per second)" } };
		AnimationDynamicPins clips;
		clips.Prefix = "Source";
		clips.Type = GraphValueType::Pose;
		clips.Min = 2;
		clips.Max = BlendParameterization::c_MaxSources;
		clips.Description = "A clip to blend (a Clip node or a clip selector), placed at its average root speed";
		velocity.DynamicInputs = std::move(clips);
		velocity.Properties.push_back(AnimationNodeProperty::Bool("AllowLooping", true,
			"Whether the blend starts over at its end when it updates on its own (synchronized by a parent, it follows the parent)"));
		// Two default poses for sources without a pose, and the blend.
		velocity.MaxTasksPerUpdate = 3;
		velocity.Prepare = [](const AnimationNodePreparation& preparation, Ref<const AnimationNodeSharedData>&, std::string& outError)
		{
			const AnimationNodeDefinition& node = preparation.Node;
			for (uint32_t source = 0; source < node.DynamicInputCount; source++)
			{
				if (!PoseNodeHelpers::IsClipReference(preparation.Graph, node.GetInput(Blend1DNode::c_FirstSourceInput + source)))
				{
					outError = "Source" + std::to_string(source) + " must play one clip (a Clip node or a clip selector), whose root speed places it";
					return false;
				}
			}
			return true;
		};
		registered = registry.Register(std::move(velocity), &error);
		ST_CORE_VERIFY(registered, "{}", error);
	}

}
