// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Blend2D.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/Blend2DNode.h"

#include "Strata/Animation/AnimationBlender.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/BlendTasks.h"
#include "Strata/Animation/Graph/PoseNodeHelpers.h"
#include "Strata/Core/Assert.h"

#include <array>

namespace Strata
{

	Blend2DNode::Blend2DNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation)
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_X = instantiation.GetInput<FloatValueNode>(c_XInput);
		m_Y = instantiation.GetInput<FloatValueNode>(c_YInput);
		m_AllowLooping = node.GetBool(c_AllowLoopingProperty);
		m_KeepStepPace = node.GetBool(c_KeepStepPaceProperty);
		m_Sources.reserve(node.DynamicInputCount);
		for (uint32_t source = 0; source < node.DynamicInputCount; source++)
			m_Sources.push_back(instantiation.GetInput<PoseNode>(c_FirstSourceInput + source));
		m_Shared = dynamic_cast<const Blend2DSharedData*>(node.Shared.get());
	}

	PoseNode* Blend2DNode::GetSource(uint32_t slot) const
	{
		const int16_t source = m_Weights.Sources[slot];
		return source >= 0 && static_cast<size_t>(source) < m_Sources.size() ? m_Sources[static_cast<size_t>(source)] : nullptr;
	}

	bool Blend2DNode::IsSynchronized(const PoseNode& source) const
	{
		if (!m_KeepStepPace)
			return true;
		const SyncTrack& track = source.GetSyncTrack();
		return track.GetEventCount() > 1 || track.GetEventID(0) != c_NoAnimationID;
	}

	bool Blend2DNode::EvaluateStepPace()
	{
		const std::array<float, 3> shares { (1.0f - m_Weights.Weight01) * (1.0f - m_Weights.Weight12), m_Weights.Weight01 * (1.0f - m_Weights.Weight12),
			m_Weights.Weight12 };
		float share = 0.0f;
		bool found = false;
		for (uint32_t slot = 0; slot < shares.size(); slot++)
		{
			const PoseNode* source = GetSource(slot);
			if (!source || !IsSynchronized(*source))
				continue;
			const SyncTrack& track = source->GetSyncTrack();
			if (!found)
			{
				m_BlendedSyncTrack = SyncTrack::Blend(track, track, 0.0f);
				m_Duration = source->GetDuration();
			}
			else
			{
				const float sum = share + shares[slot];
				const float weight = sum > 0.0f ? shares[slot] / sum : 0.0f;
				const SyncTrack others = m_BlendedSyncTrack;
				m_BlendedSyncTrack = SyncTrack::Blend(others, track, weight);
				m_Duration = SyncTrack::CalculateDurationSynchronized(m_Duration, source->GetDuration(), others.GetEventCount(), track.GetEventCount(),
					m_BlendedSyncTrack.GetEventCount(), weight);
			}
			share += shares[slot];
			found = true;
		}
		return found;
	}

	void Blend2DNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_X->Initialize(context);
		m_Y->Initialize(context);
		for (PoseNode* source : m_Sources)
			source->Initialize(context, initialTime);
		m_EvaluatedUpdateID = 0xFFFFFFFFu;
		EvaluateBlendSpace(context);
		m_CurrentTime = m_BlendedSyncTrack.GetPercentageThrough(initialTime);
		m_PreviousTime = m_CurrentTime;
	}

	void Blend2DNode::ShutdownInternal(GraphContext& context)
	{
		for (PoseNode* source : m_Sources)
			source->Shutdown(context);
		m_Y->Shutdown(context);
		m_X->Shutdown(context);
		m_Weights = BlendSpaceWeights();
		m_EvaluatedUpdateID = 0xFFFFFFFFu;
		PoseNode::ShutdownInternal(context);
	}

	void Blend2DNode::EvaluateBlendSpace(GraphContext& context)
	{
		if (m_EvaluatedUpdateID == context.UpdateID)
			return;
		m_EvaluatedUpdateID = context.UpdateID;
		m_Weights = BlendSpaceWeights();
		if (m_Shared)
		{
			const glm::vec2 point(m_X->GetValue<float>(context), m_Y->GetValue<float>(context));
			m_Weights = BlendSpace2D::CalculateWeights(m_Shared->Points, m_Shared->Triangulation, point);
		}
		const PoseNode* source0 = GetSource(0);
		if (!source0)
		{
			m_BlendedSyncTrack = SyncTrack::GetDefault();
			m_Duration = 0.0f;
			return;
		}
		if (m_KeepStepPace && EvaluateStepPace())
			return;
		const SyncTrack& track0 = source0->GetSyncTrack();
		const PoseNode* source1 = GetSource(1);
		if (!source1)
		{
			// One source: its track without the start offset (a blend with itself).
			m_BlendedSyncTrack = SyncTrack::Blend(track0, track0, 0.0f);
			m_Duration = source0->GetDuration();
		}
		else
		{
			const SyncTrack& track1 = source1->GetSyncTrack();
			m_BlendedSyncTrack = SyncTrack::Blend(track0, track1, m_Weights.Weight01);
			m_Duration = SyncTrack::CalculateDurationSynchronized(source0->GetDuration(), source1->GetDuration(), track0.GetEventCount(), track1.GetEventCount(),
				m_BlendedSyncTrack.GetEventCount(), m_Weights.Weight01);
		}
		if (const PoseNode* source2 = GetSource(2))
		{
			const SyncTrack& track2 = source2->GetSyncTrack();
			const float twoWayDuration = m_Duration;
			const int32_t twoWayEvents = m_BlendedSyncTrack.GetEventCount();
			const SyncTrack twoWayTrack = m_BlendedSyncTrack;
			m_BlendedSyncTrack = SyncTrack::Blend(twoWayTrack, track2, m_Weights.Weight12);
			m_Duration = SyncTrack::CalculateDurationSynchronized(twoWayDuration, source2->GetDuration(), twoWayEvents, track2.GetEventCount(),
				m_BlendedSyncTrack.GetEventCount(), m_Weights.Weight12);
		}
	}

	PoseNodeResult Blend2DNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		MarkNodeActive(context);
		EvaluateBlendSpace(context);
		PoseNodeResult result;
		result.Events = context.GetEmptySampledEventRange();
		PoseNode* source0 = GetSource(0);
		if (!source0)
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

		// What stands moves on by itself.
		const auto updateSource = [&](PoseNode& source) { return source.Update(context, IsSynchronized(source) ? &range : nullptr); };
		PoseNode* source1 = GetSource(1);
		if (!source1)
		{
			result = updateSource(*source0);
		}
		else
		{
			// A source without a pose stands as the rest pose (the zero pose in an additive layer), as in Blend1D, so poses
			// and events keep the same shares.
			PoseNodeResult result0 = updateSource(*source0);
			PoseNodeResult result1 = updateSource(*source1);
			if (!result0.HasRegisteredTasks())
				result0.Task = PoseNodeHelpers::RegisterDefaultPose(context, GetNodeIndex());
			if (!result1.HasRegisteredTasks())
				result1.Task = PoseNodeHelpers::RegisterDefaultPose(context, GetNodeIndex());
			result.Task = context.Tasks->Register(GetNodeIndex(), BlendTask::Make(m_Weights.Weight01), { result0.Task, result1.Task });
			result.RootMotionDelta = AnimationBlender::BlendRootMotionDeltas(result0.RootMotionDelta, result1.RootMotionDelta, m_Weights.Weight01);
			result.Events = PoseNodeHelpers::BlendEventRanges(context, result0.Events, result1.Events, m_Weights.Weight01);
		}

		if (PoseNode* source2 = GetSource(2))
		{
			PoseNodeResult base = result;
			PoseNodeResult result2 = updateSource(*source2);
			if (!base.HasRegisteredTasks())
				base.Task = PoseNodeHelpers::RegisterDefaultPose(context, GetNodeIndex());
			if (!result2.HasRegisteredTasks())
				result2.Task = PoseNodeHelpers::RegisterDefaultPose(context, GetNodeIndex());
			result.Task = context.Tasks->Register(GetNodeIndex(), BlendTask::Make(m_Weights.Weight12), { base.Task, result2.Task });
			result.RootMotionDelta = AnimationBlender::BlendRootMotionDeltas(base.RootMotionDelta, result2.RootMotionDelta, m_Weights.Weight12);
			result.Events = PoseNodeHelpers::BlendEventRanges(context, base.Events, result2.Events, m_Weights.Weight12);
		}

		m_PreviousTime = m_BlendedSyncTrack.GetPercentageThrough(range.StartTime);
		m_CurrentTime = m_BlendedSyncTrack.GetPercentageThrough(range.EndTime);
		return result;
	}

	void RegisterBlend2DNode(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<Blend2DNode>(Blend2DNode::c_TypeName, "Blends", GraphValueType::Pose,
			"Blends the sources around the point (X, Y) of a 2D blend space: the three corners of the triangle holding it (the sources' points are "
			"triangulated at load), or the two ends of the closest edge when it lies outside; synchronized as Blend1D is (strafing locomotion: X "
			"sideways speed, Y forward speed)");
		// Not "Blend2 D": the digit and the dimension are one word.
		descriptor.DisplayName = "Blend 2D";
		descriptor.Inputs = { { "X", GraphValueType::Float, true, "The point's first coordinate" },
			{ "Y", GraphValueType::Float, true, "The point's second coordinate" } };
		AnimationDynamicPins sources;
		sources.Prefix = "Source";
		sources.Type = GraphValueType::Pose;
		// One source plays alone: a character that has only one clip so far.
		sources.Min = 1;
		sources.Initial = 2;
		sources.Max = BlendSpaceTriangulation::c_MaxPoints;
		sources.Description = "A pose to blend, placed at its point (X, Y) of the blend space";
		sources.Properties.push_back(AnimationNodeProperty::Float("X", 0.0f, 0.0f, 0.0f, "The source's point: first coordinate"));
		sources.Properties.push_back(AnimationNodeProperty::Float("Y", 0.0f, 0.0f, 0.0f, "The source's point: second coordinate"));
		descriptor.DynamicInputs = std::move(sources);
		descriptor.Properties.push_back(AnimationNodeProperty::Bool("AllowLooping", true,
			"Whether the blend starts over at its end when it updates on its own (synchronized by a parent, it follows the parent)"));
		descriptor.Properties.push_back(AnimationNodeProperty::Bool("KeepStepPace", false,
			"For movement: a source without sync markers, such as a character standing, plays at its own speed and does not slow down the steps of "
			"the others, which would glide between standing and walking"));
		// Three default poses for sources without a pose, and two chained blends.
		descriptor.MaxTasksPerUpdate = 5;
		descriptor.Prepare = [](const AnimationNodePreparation& preparation, Ref<const AnimationNodeSharedData>& outShared, std::string& outError)
		{
			const AnimationNodeDefinition& node = preparation.Node;
			Ref<Blend2DSharedData> shared = CreateRef<Blend2DSharedData>();
			for (uint32_t source = 0; source < node.DynamicInputCount; source++)
			{
				const AnimationPropertyValues& values = node.GetDynamicInputProperties(source);
				shared->Points.emplace_back(values.GetFloat(Blend2DNode::c_XSourceProperty), values.GetFloat(Blend2DNode::c_YSourceProperty));
			}
			std::string error;
			if (!BlendSpace2D::Triangulate(shared->Points, shared->Triangulation, error))
			{
				// The triangulation names points by index: they are the sources.
				outError = "the blend space's sources cannot be triangulated: " + error;
				return false;
			}
			outShared = std::move(shared);
			return true;
		};
		std::string error;
		const bool registered = registry.Register(std::move(descriptor), &error);
		ST_CORE_VERIFY(registered, "{}", error);
	}

}
