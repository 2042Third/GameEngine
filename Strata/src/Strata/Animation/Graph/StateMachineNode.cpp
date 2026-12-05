// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_StateMachine.cpp,
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_State.cpp,
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Transition.cpp,
// Code/EngineTools/Animation/ToolsGraph/Nodes/Animation_ToolsGraphNode_StateMachine.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/StateMachineNode.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/BlendTasks.h"
#include "Strata/Animation/Graph/CachedPose.h"
#include "Strata/Animation/Graph/ClipNode.h"
#include "Strata/Animation/Graph/ParameterNodes.h"
#include "Strata/Animation/Graph/StateConditionNodes.h"
#include "Strata/Core/Assert.h"

#include <algorithm>
#include <cmath>

namespace Strata
{

	namespace
	{

		constexpr float c_MaxTransitionDuration = StateMachineNode::c_MaxTransitionDuration;

		// A fraction that wraps past 1 (Esoterica's Percentage::Clamp with looping).
		float WrapFraction(float value)
		{
			if (!std::isfinite(value))
				return 0.0f;
			return value - std::floor(value);
		}

		// A weight a value node gives, within [0, 1] (0 for values that are not finite).
		float ClampWeight(float value)
		{
			return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : 0.0f;
		}

		GraphNodeIndex ResultOf(const std::vector<GraphNodeIndex>& results, uint32_t pin)
		{
			return pin < results.size() ? results[pin] : c_NoGraphNode;
		}

		const std::vector<AnimationPropertyValues>* ListOf(const std::vector<std::vector<AnimationPropertyValues>>& lists, uint32_t list)
		{
			return list < lists.size() ? &lists[list] : nullptr;
		}

		std::vector<std::string> TimeMatchNames()
		{
			return { "None", "Synchronized", "MatchSourceSyncEventIndex", "MatchSourceSyncEventPercentage", "MatchSourceSyncEventIndexAndPercentage",
				"MatchSyncEventID", "MatchClosestSyncEventID", "MatchSyncEventIDAndPercentage", "MatchClosestSyncEventIDAndPercentage", "MatchTimeInSeconds",
				"OffsetTimeInSeconds" };
		}

		constexpr uint32_t c_TimeMatchCount = static_cast<uint32_t>(TransitionTimeMatch::OffsetTimeInSeconds) + 1;
		constexpr uint32_t c_RootMotionBlendCount = static_cast<uint32_t>(RootMotionBlendMode::IgnoreTarget) + 1;

	}

	////////////////////////////////////////////////////////////////////////////////
	// StateMachineState
	////////////////////////////////////////////////////////////////////////////////

	StateMachineState::StateMachineState(const AnimationNodeInstantiation& machine, uint32_t index, const AnimationStateDefinition& state)
		: PoseNode(machine), m_Index(index), m_Name(&state.Name)
	{
		m_Child = machine.GetNode<PoseNode>(ResultOf(state.Results, StateMachineNode::c_PoseResult));
		m_EntryCondition = machine.GetNode<BoolValueNode>(ResultOf(state.Results, StateMachineNode::c_EntryConditionResult));
		m_LayerWeight = machine.GetNode<FloatValueNode>(ResultOf(state.Results, StateMachineNode::c_LayerWeightResult));
		m_LayerRootMotionWeight = machine.GetNode<FloatValueNode>(ResultOf(state.Results, StateMachineNode::c_LayerRootMotionWeightResult));
		m_LayerBoneMask = machine.GetNode<BoneMaskValueNode>(ResultOf(state.Results, StateMachineNode::c_LayerBoneMaskResult));
		m_IsOffState = state.Properties.GetBool(StateMachineNode::c_IsOffStateProperty);
		m_UseElapsedTimeForTimedEvents = state.Properties.GetBool(StateMachineNode::c_UseElapsedTimeProperty);
		m_ChildClip = dynamic_cast<const ClipReferenceNode*>(m_Child);
		if (const ClipNode* clip = dynamic_cast<const ClipNode*>(m_Child))
			m_ChildPlaysBackwards = clip->GetDefinition().GetFloat(ClipNode::c_SpeedProperty) < 0.0f;

		auto readEvents = [&state](uint32_t list, std::vector<NamedEvent>& outEvents)
		{
			if (const std::vector<AnimationPropertyValues>* items = ListOf(state.Lists, list))
			{
				for (const AnimationPropertyValues& item : *items)
					outEvents.push_back(NamedEvent { MakeAnimationID(item.GetString(0)), item.GetString(0) });
			}
		};
		auto readTimedEvents = [&state](uint32_t list, std::vector<TimedEvent>& outEvents)
		{
			if (const std::vector<AnimationPropertyValues>* items = ListOf(state.Lists, list))
			{
				for (const AnimationPropertyValues& item : *items)
				{
					const TimedComparison comparison = item.GetInt(2) == 0 ? TimedComparison::LessThanEqual : TimedComparison::GreaterThanEqual;
					outEvents.push_back(TimedEvent { MakeAnimationID(item.GetString(0)), item.GetString(0), item.GetFloat(1), comparison });
				}
			}
		};
		readEvents(StateMachineNode::c_EntryEventsList, m_EntryEvents);
		readEvents(StateMachineNode::c_ExecuteEventsList, m_ExecuteEvents);
		readEvents(StateMachineNode::c_ExitEventsList, m_ExitEvents);
		readTimedEvents(StateMachineNode::c_TimedElapsedEventsList, m_TimedElapsedEvents);
		readTimedEvents(StateMachineNode::c_TimedRemainingEventsList, m_TimedRemainingEvents);
	}

	const SyncTrack& StateMachineState::GetSyncTrack() const
	{
		if (m_Child && !m_IsOffState)
			return m_Child->GetSyncTrack();
		return SyncTrack::GetDefault();
	}

	bool StateMachineState::IsLooping() const
	{
		return m_ChildClip && !m_IsOffState && m_ChildClip->IsLooping();
	}

	void StateMachineState::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_TransitionState = TransitionState::None;
		m_EventRange = SampledEventRange();
		m_ElapsedTime = 0.0f;
		m_Loops = 0;
		if (m_Child && !m_IsOffState)
		{
			m_Child->Initialize(context, initialTime);
			m_Duration = m_Child->GetDuration();
			m_PreviousTime = m_Child->GetPreviousTime();
			m_CurrentTime = m_Child->GetCurrentTime();
		}
		m_NormalizedTime = m_CurrentTime;
		m_PreviousNormalizedTime = m_CurrentTime;
		if (m_LayerBoneMask)
			m_LayerBoneMask->Initialize(context);
		if (m_LayerWeight)
			m_LayerWeight->Initialize(context);
		if (m_LayerRootMotionWeight)
			m_LayerRootMotionWeight->Initialize(context);
		// Entry events are sampled in the first update even when nothing transitions in (the machine's start).
		m_IsFirstUpdate = true;
	}

	void StateMachineState::ShutdownInternal(GraphContext& context)
	{
		if (m_LayerRootMotionWeight)
			m_LayerRootMotionWeight->Shutdown(context);
		if (m_LayerWeight)
			m_LayerWeight->Shutdown(context);
		if (m_LayerBoneMask)
			m_LayerBoneMask->Shutdown(context);
		if (m_Child && !m_IsOffState)
			m_Child->Shutdown(context);
		m_ElapsedTime = 0.0f;
		m_TransitionState = TransitionState::None;
		PoseNode::ShutdownInternal(context);
	}

	void StateMachineState::Reenter()
	{
		m_TransitionState = TransitionState::TransitioningIn;
		m_ElapsedTime = 0.0f;
	}

	SampledEventRange StateMachineState::StartTransitionOut(GraphContext& context, bool instant)
	{
		m_TransitionState = TransitionState::TransitioningOut;
		// States update before transitions start, so what the state emitted this update came from the branch being left.
		if (context.Events)
			context.Events->MarkInactiveBranch(m_EventRange);
		// An instant transition gives the state no further update: its exit events go out now.
		if (instant)
		{
			const BranchState branch = context.Branch;
			context.Branch = BranchState::Inactive;
			SampleStateEvents(context);
			context.Branch = branch;
		}
		return m_EventRange;
	}

	void StateMachineState::AddGraphEvent(GraphContext& context, GraphEventType type, const NamedEvent& event)
	{
		SampledEvent sampled;
		sampled.ID = event.ID;
		sampled.Name = event.Name;
		sampled.SourceNode = GetNodeIndex();
		sampled.IsGraphEvent = true;
		sampled.GraphType = type;
		sampled.IsFromActiveBranch = context.Branch == BranchState::Active;
		context.Events->Add(sampled);
	}

	void StateMachineState::SampleStateEvents(GraphContext& context)
	{
		if (!context.Events)
			return;
		const bool active = context.Branch == BranchState::Active;
		if (m_IsFirstUpdate || (m_TransitionState == TransitionState::TransitioningIn && active))
		{
			for (const NamedEvent& event : m_EntryEvents)
				AddGraphEvent(context, GraphEventType::Entry, event);
		}
		else if (m_TransitionState == TransitionState::None && active)
		{
			for (const NamedEvent& event : m_ExecuteEvents)
				AddGraphEvent(context, GraphEventType::FullyInState, event);
		}
		else if (m_TransitionState == TransitionState::TransitioningOut)
		{
			for (const NamedEvent& event : m_ExitEvents)
				AddGraphEvent(context, GraphEventType::Exit, event);
		}

		auto passes = [](const TimedEvent& event, float time)
		{
			return event.Comparison == TimedComparison::GreaterThanEqual ? time >= event.Time : time <= event.Time;
		};
		const float elapsed = m_UseElapsedTimeForTimedEvents ? m_ElapsedTime : m_Duration * m_CurrentTime;
		for (const TimedEvent& event : m_TimedElapsedEvents)
		{
			if (passes(event, elapsed))
				AddGraphEvent(context, GraphEventType::Timed, NamedEvent { event.ID, event.Name });
		}
		const float remaining = (1.0f - m_CurrentTime) * m_Duration;
		for (const TimedEvent& event : m_TimedRemainingEvents)
		{
			if (passes(event, remaining))
				AddGraphEvent(context, GraphEventType::Timed, NamedEvent { event.ID, event.Name });
		}
		m_EventRange.End = static_cast<uint16_t>(context.Events->GetCount());
	}

	void StateMachineState::UpdateLayerContext(GraphContext& context)
	{
		if (!context.IsInLayer())
			return;
		GraphLayerContext& layer = *context.Layer;
		if (m_IsOffState)
		{
			layer.LayerWeight = 0.0f;
			layer.RootMotionLayerWeight = 0.0f;
		}
		else
		{
			if (m_LayerWeight)
				layer.LayerWeight *= ClampWeight(m_LayerWeight->GetValue<float>(context));
			if (m_LayerRootMotionWeight)
				layer.RootMotionLayerWeight *= ClampWeight(m_LayerRootMotionWeight->GetValue<float>(context));
		}
		if (m_LayerBoneMask)
		{
			if (const BoneMaskTaskList* mask = m_LayerBoneMask->GetValue<const BoneMaskTaskList*>(context))
			{
				// The state's mask, or its product with the mask the layer has already.
				if (!layer.LayerMaskTaskList.HasTasks())
					layer.LayerMaskTaskList.CopyFrom(*mask);
				else
					layer.LayerMaskTaskList.CombineWith(*mask);
			}
		}
	}

	PoseNodeResult StateMachineState::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		m_ElapsedTime += context.DeltaTime;
		m_PreviousNormalizedTime = m_NormalizedTime;
		m_EventRange = context.GetEmptySampledEventRange();
		PoseNodeResult result;
		result.Events = m_EventRange;
		if (m_Child && !m_IsOffState)
		{
			result = m_Child->Update(context, updateRange);
			m_Duration = m_Child->GetDuration();
			m_PreviousTime = m_Child->GetPreviousTime();
			m_CurrentTime = m_Child->GetCurrentTime();
			// The child's events follow the state's start; an empty range stays where the state's starts.
			if (!result.Events.IsEmpty())
				m_EventRange = result.Events;
			// Loops of the pose: its time wraps forward (or backward, for a clip played at a negative speed).
			if (!m_ChildPlaysBackwards && m_CurrentTime < m_PreviousTime)
				m_Loops++;
			else if (m_ChildPlaysBackwards && m_CurrentTime > m_PreviousTime)
				m_Loops--;
			m_NormalizedTime = std::max(0.0, static_cast<double>(m_Loops) + static_cast<double>(m_CurrentTime));
		}
		SampleStateEvents(context);
		result.Events = m_EventRange;
		UpdateLayerContext(context);
		m_IsFirstUpdate = false;
		return result;
	}

	////////////////////////////////////////////////////////////////////////////////
	// StateMachineTransition
	////////////////////////////////////////////////////////////////////////////////

	StateMachineTransition::StateMachineTransition(const AnimationNodeInstantiation& machine, int32_t index, const AnimationTransitionDefinition* transition,
		StateMachineState* target)
		: PoseNode(machine), m_Index(index), m_Target(target)
	{
		if (!transition)
			return;
		m_Condition = machine.GetNode<BoolValueNode>(ResultOf(transition->Results, StateMachineNode::c_ConditionResult));
		m_DurationOverride = machine.GetNode<FloatValueNode>(ResultOf(transition->Results, StateMachineNode::c_DurationOverrideResult));
		m_TimeOffsetOverride = machine.GetNode<FloatValueNode>(ResultOf(transition->Results, StateMachineNode::c_TimeOffsetOverrideResult));
		m_StartBoneMask = machine.GetNode<BoneMaskValueNode>(ResultOf(transition->Results, StateMachineNode::c_StartBoneMaskResult));
		m_TargetSyncID = machine.GetNode<IDValueNode>(ResultOf(transition->Results, StateMachineNode::c_TargetSyncIDResult));

		const AnimationPropertyValues& properties = transition->Properties;
		const float duration = properties.GetFloat(StateMachineNode::c_DurationProperty);
		m_DurationSetting = std::isfinite(duration) ? std::clamp(duration, 0.0f, c_MaxTransitionDuration) : 0.0f;
		m_ClampDuration = properties.GetBool(StateMachineNode::c_ClampDurationProperty);
		const uint32_t timeMatch = static_cast<uint32_t>(properties.GetInt(StateMachineNode::c_TimeMatchProperty));
		m_TimeMatch = timeMatch < c_TimeMatchCount ? static_cast<TransitionTimeMatch>(timeMatch) : TransitionTimeMatch::None;
		const float offset = properties.GetFloat(StateMachineNode::c_TimeOffsetProperty);
		m_TimeOffset = std::isfinite(offset) ? offset : 0.0f;
		const uint32_t easing = static_cast<uint32_t>(properties.GetInt(StateMachineNode::c_EasingProperty));
		m_Easing = easing < Easing::c_OperationCount ? static_cast<EasingOperation>(easing) : EasingOperation::Linear;
		const uint32_t rootMotion = static_cast<uint32_t>(properties.GetInt(StateMachineNode::c_RootMotionBlendProperty));
		m_RootMotionBlend = rootMotion < c_RootMotionBlendCount ? static_cast<RootMotionBlendMode>(rootMotion) : RootMotionBlendMode::Blend;
		const float blendIn = properties.GetFloat(StateMachineNode::c_BoneMaskBlendInTimeProperty);
		m_BoneMaskBlendInTime = std::isfinite(blendIn) ? std::clamp(blendIn, 0.01f, 1.0f) : 0.33f;
		m_CanTransitionToSelf = properties.GetBool(StateMachineNode::c_CanTransitionToSelfProperty);
	}

	void StateMachineTransition::ConfigureForced(StateMachineState* target, float seconds)
	{
		ST_CORE_ASSERT(!IsInitialized(), "A forced transition is configured while it plays");
		m_Target = target;
		m_DurationSetting = std::isfinite(seconds) ? std::clamp(seconds, 0.0f, c_MaxTransitionDuration) : 0.0f;
	}

	void StateMachineTransition::TakeSourceOf(StateMachineTransition& removed)
	{
		m_Source = removed.m_Source;
		m_SourceType = removed.m_SourceType;
		m_CachedPose = removed.m_CachedPose;
		m_CachedLayer = removed.m_CachedLayer;
		removed.m_Source = nullptr;
		removed.m_SourceType = SourceType::State;
		removed.m_CachedPose = c_NoCachedPose;
	}

	void StateMachineTransition::SetSourceState(StateMachineState* state)
	{
		m_Source = state;
		m_SourceType = SourceType::State;
	}

	void StateMachineTransition::DropSource()
	{
		m_Source = nullptr;
	}

	bool StateMachineTransition::HasTimedSource() const
	{
		if (!m_Source)
			return false;
		return m_SourceType != SourceType::State || !static_cast<const StateMachineState*>(m_Source)->IsOffState();
	}

	bool StateMachineTransition::ShouldMatchSourceTime() const
	{
		return m_TimeMatch != TransitionTimeMatch::None && m_TimeMatch != TransitionTimeMatch::Synchronized && m_TimeMatch != TransitionTimeMatch::OffsetTimeInSeconds;
	}

	bool StateMachineTransition::ShouldMatchSyncEventIndex() const
	{
		return m_TimeMatch == TransitionTimeMatch::MatchSourceSyncEventIndex || m_TimeMatch == TransitionTimeMatch::MatchSourceSyncEventIndexAndPercentage;
	}

	bool StateMachineTransition::ShouldMatchSyncEventID() const
	{
		return m_TimeMatch == TransitionTimeMatch::MatchSyncEventID || m_TimeMatch == TransitionTimeMatch::MatchClosestSyncEventID
			|| m_TimeMatch == TransitionTimeMatch::MatchSyncEventIDAndPercentage || m_TimeMatch == TransitionTimeMatch::MatchClosestSyncEventIDAndPercentage;
	}

	bool StateMachineTransition::ShouldMatchSyncEventPercentage() const
	{
		return m_TimeMatch == TransitionTimeMatch::MatchSourceSyncEventPercentage || m_TimeMatch == TransitionTimeMatch::MatchSourceSyncEventIndexAndPercentage
			|| m_TimeMatch == TransitionTimeMatch::MatchSyncEventIDAndPercentage || m_TimeMatch == TransitionTimeMatch::MatchClosestSyncEventIDAndPercentage;
	}

	bool StateMachineTransition::ShouldPreferClosestSyncEventID() const
	{
		return m_TimeMatch == TransitionTimeMatch::MatchClosestSyncEventID || m_TimeMatch == TransitionTimeMatch::MatchClosestSyncEventIDAndPercentage;
	}

	float StateMachineTransition::ReadFloat(GraphContext& context, FloatValueNode* node, float fallback) const
	{
		if (!node)
			return fallback;
		node->Initialize(context);
		const float value = node->GetValue<float>(context);
		node->Shutdown(context);
		return std::isfinite(value) ? value : fallback;
	}

	float StateMachineTransition::GetStartDuration(GraphContext& context) const
	{
		return m_DurationOverride ? std::clamp(ReadFloat(context, m_DurationOverride, m_DurationSetting), 0.0f, c_MaxTransitionDuration) : m_DurationSetting;
	}

	void StateMachineTransition::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Source = nullptr;
		m_SourceType = SourceType::State;
		m_CachedPose = c_NoCachedPose;
		m_SyncEventOffset = 0.0f;
		m_TransitionDuration = GetStartDuration(context);
		m_Progress = 0.0f;
		m_BlendWeight = 0.0f;
		m_StartWeight = 0.0f;
		m_BlendedDuration = 0.0f;
		m_SyncTrack = SyncTrack();
		if (m_StartBoneMask)
			m_StartBoneMask->Initialize(context);
	}

	void StateMachineTransition::ShutdownInternal(GraphContext& context)
	{
		if (m_StartBoneMask)
			m_StartBoneMask->Shutdown(context);
		if (m_Target)
			m_Target->SetTransitionState(StateMachineState::TransitionState::None);
		m_CurrentTime = 1.0f;
		if (m_Source)
		{
			if (IsSourceATransition())
				EndSourceTransition(context);
			m_Source->Shutdown(context);
			m_Source = nullptr;
		}
		if (m_CachedPose != c_NoCachedPose && context.CachedPoses)
			context.CachedPoses->Destroy(m_CachedPose);
		m_CachedPose = c_NoCachedPose;
		m_SourceType = SourceType::State;
		PoseNode::ShutdownInternal(context);
	}

	void StateMachineTransition::EndSourceTransition(GraphContext& context)
	{
		StateMachineTransition* source = GetSourceTransition();
		if (!source)
			return;
		// The source transition's target stays initialized (a transition does not shut its target down) and becomes the
		// source; shutting the transition down cleared the target's transition state, which leaving it sets again.
		StateMachineState* target = source->m_Target;
		m_Source->Shutdown(context);
		m_Source = target;
		m_SourceType = SourceType::State;
		if (target)
			target->SetTransitionState(StateMachineState::TransitionState::TransitioningOut);
	}

	bool StateMachineTransition::IsComplete(const GraphContext& context) const
	{
		if (m_TransitionDuration <= 0.0f)
			return true;
		return m_Progress + context.DeltaTime / m_TransitionDuration >= 1.0f;
	}

	void StateMachineTransition::CalculateBlendWeight()
	{
		if (m_TransitionDuration <= 0.0f)
			m_BlendWeight = 1.0f;
		else
			m_BlendWeight = m_StartWeight + (1.0f - m_StartWeight) * ClampWeight(Easing::Evaluate(m_Easing, m_Progress));
	}

	SampledEventRange StateMachineTransition::BlendEventRanges(GraphContext& context, SampledEventRange source, SampledEventRange target, float weight)
	{
		if (!context.Events)
			return SampledEventRange();
		if (source.IsEmpty() && target.IsEmpty())
			return context.GetEmptySampledEventRange();
		context.Events->ScaleWeights(source, 1.0f - weight);
		context.Events->ScaleWeights(target, weight);
		if (source.IsEmpty())
			return target;
		if (target.IsEmpty())
			return source;
		// The source's events come before the target's (it updated first).
		return SampledEventRange { std::min(source.Start, target.Start), std::max(source.End, target.End) };
	}

	void StateMachineTransition::RegisterPoseTasksAndUpdateRootMotion(GraphContext& context, const PoseNodeResult& sourceResult, const PoseNodeResult& targetResult,
		PoseNodeResult& outResult)
	{
		// An instant transition left its source: the target alone.
		if (!m_Source && !IsSourceACachedPose())
		{
			outResult.Task = targetResult.Task;
			outResult.RootMotionDelta = targetResult.RootMotionDelta;
			return;
		}
		if (!sourceResult.HasRegisteredTasks() || !targetResult.HasRegisteredTasks())
		{
			const PoseNodeResult& kept = sourceResult.HasRegisteredTasks() ? sourceResult : targetResult;
			outResult.Task = kept.Task;
			outResult.RootMotionDelta = kept.RootMotionDelta;
			return;
		}

		outResult.RootMotionDelta = AnimationBlender::BlendRootMotionDeltas(sourceResult.RootMotionDelta, targetResult.RootMotionDelta, m_BlendWeight, m_RootMotionBlend);
		float poseWeight = m_BlendWeight;
		const BoneMaskTaskList* mask = nullptr;
		// A target that played already (StartToPlayingTarget) has its share in every joint: no joint blends in first.
		if (m_StartBoneMask && m_StartWeight <= 0.0f)
		{
			if (const BoneMaskTaskList* start = m_StartBoneMask->GetValue<const BoneMaskTaskList*>(context))
			{
				// The masked joints blend in over the first part of the transition, then the mask opens to every joint.
				float maskWeight = 0.0f;
				if (m_Progress >= m_BoneMaskBlendInTime)
				{
					poseWeight = 1.0f;
					maskWeight = m_BoneMaskBlendInTime < 1.0f ? (m_Progress - m_BoneMaskBlendInTime) / (1.0f - m_BoneMaskBlendInTime) : 1.0f;
				}
				else
				{
					poseWeight = m_Progress / m_BoneMaskBlendInTime;
				}
				m_BoneMaskTaskList.CopyFrom(*start);
				if (m_BoneMaskTaskList.BlendToGeneratedMask(1.0f, ClampWeight(maskWeight)))
					mask = &m_BoneMaskTaskList;
			}
		}
		// A blend at weight 1 is the target whatever its mask says (Esoterica's contract, which made its masks open at once):
		// the overlay blend weighs every joint by the mask also at weight 1, so the rest of the joints follow over the rest of
		// the transition.
		if (mask)
			outResult.Task = context.Tasks->Register(GetNodeIndex(), OverlayBlendTask::Make(poseWeight, mask), { sourceResult.Task, targetResult.Task });
		else
			outResult.Task = context.Tasks->Register(GetNodeIndex(), BlendTask::Make(poseWeight, nullptr), { sourceResult.Task, targetResult.Task });
	}

	void StateMachineTransition::UpdateLayerContext(GraphLayerContext& sourceAndResult, const GraphLayerContext& target) const
	{
		sourceAndResult.LayerWeight += (target.LayerWeight - sourceAndResult.LayerWeight) * m_BlendWeight;
		sourceAndResult.RootMotionLayerWeight += (target.RootMotionLayerWeight - sourceAndResult.RootMotionLayerWeight) * m_BlendWeight;
		if (sourceAndResult.LayerMaskTaskList.HasTasks() && target.LayerMaskTaskList.HasTasks())
		{
			sourceAndResult.LayerMaskTaskList.BlendTo(target.LayerMaskTaskList, m_BlendWeight);
		}
		else if (sourceAndResult.LayerMaskTaskList.HasTasks())
		{
			// Leaving towards an off state keeps the source's mask; otherwise it opens towards every joint.
			if (!m_Target->IsOffState())
				sourceAndResult.LayerMaskTaskList.BlendToGeneratedMask(1.0f, m_BlendWeight);
		}
		else if (target.LayerMaskTaskList.HasTasks())
		{
			// From an off state the target's mask holds the whole way; otherwise it closes in from every joint.
			const bool fromOffState = m_Source && m_SourceType == SourceType::State && static_cast<const StateMachineState*>(m_Source)->IsOffState();
			sourceAndResult.LayerMaskTaskList = target.LayerMaskTaskList;
			if (!fromOffState)
				sourceAndResult.LayerMaskTaskList.BlendFromGeneratedMask(1.0f, m_BlendWeight);
		}
	}

	PoseNodeResult StateMachineTransition::Start(GraphContext& context, const StartOptions& options)
	{
		ST_CORE_ASSERT(IsInitialized() && options.Source && options.SourceResult && m_Target, "A transition starts initialized, from a source, to a target");
		m_Source = options.Source;
		m_SourceType = options.IsSourceATransition ? SourceType::Transition : SourceType::State;
		PoseNodeResult result;
		PoseNodeResult sourceResult = *options.SourceResult;

		// Leaving the source may emit its exit events (its range grows). An instant transition drops it at once, with what it
		// recorded in this update (Esoterica's task rollback); one from a cached pose drops it too, keeping its pose.
		auto startTransitionOutForSource = [&]()
		{
			const bool instant = m_TransitionDuration <= 0.0f;
			const bool endSource = instant || options.CacheSourcePose;
			if (m_SourceType == SourceType::State)
				sourceResult.Events = static_cast<StateMachineState*>(m_Source)->StartTransitionOut(context, endSource);
			else
				sourceResult.Events.End = GetSourceTransition()->m_Target->StartTransitionOut(context, endSource).End;
			if (!endSource)
				return;
			if (IsSourceATransition())
				EndSourceTransition(context);
			m_Source->Shutdown(context);
			m_Source = nullptr;
			if (instant)
			{
				if (options.SourceTasks && context.Tasks)
					context.Tasks->Rollback(*options.SourceTasks);
				if (options.SourceProbes && context.Probes)
					context.Probes->Rollback(*options.SourceProbes);
				sourceResult.Task = c_NoPoseTask;
				return;
			}
			m_SourceType = SourceType::CachedPose;
			m_CachedPose = context.CachedPoses ? context.CachedPoses->Create() : c_NoCachedPose;
			if (m_CachedPose != c_NoCachedPose && sourceResult.HasRegisteredTasks() && context.Tasks)
			{
				const PoseTaskIndex written = context.Tasks->Register(GetNodeIndex(), CachedPoseWriteTask { m_CachedPose }, { sourceResult.Task });
				if (written != c_NoPoseTask)
					sourceResult.Task = written;
			}
		};

		// The target's states change what the layer gave the machine (its connected weights and mask), as the source's did.
		GraphLayerContext targetLayer;
		GraphLayerContext* sourceLayer = context.Layer;
		if (sourceLayer)
		{
			if (options.LayerBase)
				targetLayer = *options.LayerBase;
			context.Layer = &targetLayer;
		}

		SyncTrackTimeRange targetRange;
		PoseNodeResult targetResult;
		// A machine updated synchronized follows its parent's range. Otherwise a synchronized transition starts its target at
		// the source's phase, except from an off state (no time to follow) or a cached pose (the target starts over).
		const bool synchronized = options.UpdateRange || (IsSynchronized() && HasTimedSource() && !options.CacheSourcePose);
		if (synchronized)
		{
			// The target takes over the source's update in sync time (offset by whole events): it starts at the source's phase.
			const SyncTrack& sourceTrack = m_Source->GetSyncTrack();
			SyncTrackTimeRange sourceRange(sourceTrack.GetTime(m_Source->GetPreviousTime()), sourceTrack.GetTime(m_Source->GetCurrentTime()));
			if (m_ClampDuration)
			{
				// No longer than what is left of the source (to the end of its last sync event).
				const float realEnd = sourceTrack.GetPercentageThrough(sourceTrack.GetEndTime());
				const float current = sourceTrack.GetPercentageThrough(sourceRange.StartTime);
				const float left = realEnd > current ? realEnd - current : 1.0f - (current - realEnd);
				const float sourceDuration = m_Source->GetDuration();
				if (sourceDuration > 0.0f)
					m_TransitionDuration = std::min(m_TransitionDuration, sourceDuration * left);
			}
			// A synchronized update of the machine keeps the phase as it is (no offset).
			m_SyncEventOffset = options.UpdateRange ? 0.0f : std::floor(ReadFloat(context, m_TimeOffsetOverride, m_TimeOffset));
			targetRange = sourceRange;
			targetRange.StartTime.EventIndex += static_cast<int32_t>(m_SyncEventOffset);
			targetRange.EndTime.EventIndex += static_cast<int32_t>(m_SyncEventOffset);

			startTransitionOutForSource();
			m_Target->Initialize(context, targetRange.StartTime);
			m_Target->StartTransitionIn();
			targetResult = m_Target->Update(context, &targetRange);
		}
		else
		{
			m_SyncEventOffset = ReadFloat(context, m_TimeOffsetOverride, m_TimeOffset);
			const float sourceDuration = m_Source->GetDuration();
			if (m_ClampDuration && sourceDuration > 0.0f)
				m_TransitionDuration = std::min(m_TransitionDuration, (1.0f - m_Source->GetCurrentTime()) * sourceDuration);

			const bool matchSourceTime = ShouldMatchSourceTime();
			// An offset in seconds starts the target where it says also at 0 (Esoterica plays the update from the start
			// then): the update that starts it shows its start, as version 1 controllers start their states.
			if (matchSourceTime || m_SyncEventOffset != 0.0f || m_TimeMatch == TransitionTimeMatch::OffsetTimeInSeconds)
			{
				SyncTrackTime targetStart;
				const bool matchSeconds = m_TimeMatch == TransitionTimeMatch::MatchTimeInSeconds;
				if (matchSeconds || m_TimeMatch == TransitionTimeMatch::OffsetTimeInSeconds)
				{
					// In seconds: the target's duration is known once it is initialized.
					const float sourceSeconds = matchSeconds ? sourceDuration * m_Source->GetCurrentTime() : 0.0f;
					const float desiredSeconds = sourceSeconds + m_SyncEventOffset;
					m_SyncEventOffset = 0.0f;
					m_Target->Initialize(context, SyncTrackTime());
					const float targetDuration = m_Target->GetDuration();
					const float fraction = targetDuration > 0.0f ? std::clamp(desiredSeconds / targetDuration, 0.0f, 1.0f) : 0.0f;
					targetStart = m_Target->GetSyncTrack().GetTime(fraction);
					m_Target->Shutdown(context);
				}
				else
				{
					if (matchSourceTime)
					{
						const SyncTrack& sourceTrack = m_Source->GetSyncTrack();
						const SyncTrackTime sourceTime = sourceTrack.GetTime(m_Source->GetCurrentTime());
						if (ShouldMatchSyncEventIndex())
						{
							targetStart.EventIndex = sourceTime.EventIndex;
						}
						else if (ShouldMatchSyncEventID())
						{
							AnimationID id = sourceTrack.GetEventID(sourceTime.EventIndex);
							if (m_TargetSyncID)
							{
								m_TargetSyncID->Initialize(context);
								id = m_TargetSyncID->GetValue<AnimationID>(context);
								m_TargetSyncID->Shutdown(context);
							}
							if (id != c_NoAnimationID)
							{
								m_Target->Initialize(context, targetStart);
								const SyncTrack& targetTrack = m_Target->GetSyncTrack();
								targetStart.EventIndex = ShouldPreferClosestSyncEventID() ? targetTrack.GetClosestEventIndexForID(sourceTime, id) : targetTrack.GetEventIndexForID(id);
								m_Target->Shutdown(context);
							}
						}
						if (ShouldMatchSyncEventPercentage())
							targetStart.PercentageThrough = sourceTime.PercentageThrough;
					}
					// The offset in sync events (whole and fractional). Esoterica takes the fraction's magnitude, which moves
					// negative offsets the wrong way; the floor keeps them backwards.
					const float value = targetStart.ToFloat() + m_SyncEventOffset;
					const float index = std::floor(value);
					targetStart = SyncTrackTime { static_cast<int32_t>(index), std::clamp(value - index, 0.0f, 1.0f) };
				}

				startTransitionOutForSource();
				m_Target->Initialize(context, targetStart);
				m_Target->StartTransitionIn();
				// The target's pose where it starts: no time passes for it in this update.
				const float deltaTime = context.DeltaTime;
				context.DeltaTime = 0.0f;
				targetResult = m_Target->Update(context, nullptr);
				context.DeltaTime = deltaTime;
			}
			else
			{
				startTransitionOutForSource();
				m_Target->Initialize(context, SyncTrackTime());
				m_Target->StartTransitionIn();
				targetResult = m_Target->Update(context, nullptr);
			}
		}

		CalculateBlendWeight();
		RegisterPoseTasksAndUpdateRootMotion(context, sourceResult, targetResult, result);
		if (sourceLayer)
		{
			// A cached pose keeps the layer's weights and mask as the source left them.
			if (IsSourceACachedPose())
				m_CachedLayer = *sourceLayer;
			UpdateLayerContext(*sourceLayer, targetLayer);
			context.Layer = sourceLayer;
		}

		if (!m_Source)
		{
			// Instant, or from a cached pose (which has no duration: Esoterica blends from 0 seconds).
			m_PreviousTime = 0.0f;
			m_CurrentTime = 0.0f;
			m_BlendedDuration = IsSourceACachedPose() ? m_Target->GetDuration() * m_BlendWeight : m_Target->GetDuration();
			m_SyncTrack = m_Target->GetSyncTrack();
		}
		else if (synchronized)
		{
			const SyncTrack& sourceTrack = m_Source->GetSyncTrack();
			const SyncTrack& targetTrack = m_Target->GetSyncTrack();
			m_SyncTrack = SyncTrack::Blend(sourceTrack, targetTrack, m_BlendWeight);
			m_BlendedDuration = SyncTrack::CalculateDurationSynchronized(m_Source->GetDuration(), m_Target->GetDuration(), sourceTrack.GetEventCount(),
				targetTrack.GetEventCount(), m_SyncTrack.GetEventCount(), m_BlendWeight);
			m_PreviousTime = m_SyncTrack.GetPercentageThrough(targetRange.StartTime);
			m_CurrentTime = m_SyncTrack.GetPercentageThrough(targetRange.EndTime);
		}
		else
		{
			// An off state has no duration of its own (the blend runs at the target's).
			const float sourceDuration = HasTimedSource() ? m_Source->GetDuration() : 0.0f;
			m_PreviousTime = 0.0f;
			m_CurrentTime = 0.0f;
			m_BlendedDuration = sourceDuration + (m_Target->GetDuration() - sourceDuration) * m_BlendWeight;
			m_SyncTrack = m_Target->GetSyncTrack();
		}
		// The target's duration, so that StateCompleted conditions read the state the machine is in.
		m_Duration = m_Target->GetDuration();
		result.Events = BlendEventRanges(context, sourceResult.Events, targetResult.Events, m_BlendWeight);
		return result;
	}

	SampledEventRange StateMachineTransition::StartToPlayingTarget(GraphContext& context, const StartOptions& options, float targetWeight)
	{
		ST_CORE_ASSERT(IsInitialized() && options.Source && m_Target && m_Target->IsInitialized(), "A transition to a playing state starts initialized, from a source");
		m_Source = options.Source;
		m_SourceType = options.IsSourceATransition ? SourceType::Transition : SourceType::State;
		m_StartWeight = ClampWeight(targetWeight);
		m_SyncEventOffset = 0.0f;
		const float sourceDuration = m_Source->GetDuration();
		if (m_ClampDuration && sourceDuration > 0.0f)
			m_TransitionDuration = std::min(m_TransitionDuration, (1.0f - m_Source->GetCurrentTime()) * sourceDuration);

		// The state being left: the source, or the target of the source transition. Its events of this update become inactive.
		const bool instant = m_TransitionDuration <= 0.0f;
		StateMachineState* left = m_SourceType == SourceType::State ? static_cast<StateMachineState*>(m_Source) : GetSourceTransition()->m_Target;
		const SampledEventRange leftEvents = left->StartTransitionOut(context, instant);
		m_Target->Reenter();
		if (instant)
		{
			if (IsSourceATransition())
				EndSourceTransition(context);
			m_Source->Shutdown(context);
			m_Source = nullptr;
		}
		CalculateBlendWeight();

		if (!m_Source)
		{
			m_PreviousTime = 0.0f;
			m_CurrentTime = 0.0f;
			m_BlendedDuration = m_Target->GetDuration();
			m_SyncTrack = m_Target->GetSyncTrack();
		}
		else if (HasTimedSource() && (IsSynchronized() || options.UpdateRange))
		{
			// From here on both move through the blended sync track from the source's sync time (the target follows it).
			const SyncTrack& sourceTrack = m_Source->GetSyncTrack();
			const SyncTrack& targetTrack = m_Target->GetSyncTrack();
			m_SyncTrack = SyncTrack::Blend(sourceTrack, targetTrack, m_BlendWeight);
			m_BlendedDuration = SyncTrack::CalculateDurationSynchronized(m_Source->GetDuration(), m_Target->GetDuration(), sourceTrack.GetEventCount(),
				targetTrack.GetEventCount(), m_SyncTrack.GetEventCount(), m_BlendWeight);
			m_CurrentTime = m_SyncTrack.GetPercentageThrough(sourceTrack.GetTime(m_Source->GetCurrentTime()));
			m_PreviousTime = m_CurrentTime;
		}
		else
		{
			m_PreviousTime = 0.0f;
			m_CurrentTime = 0.0f;
			m_BlendedDuration = sourceDuration + (m_Target->GetDuration() - sourceDuration) * m_BlendWeight;
			m_SyncTrack = m_Target->GetSyncTrack();
		}
		m_Duration = m_Target->GetDuration();
		return leftEvents;
	}

	PoseNodeResult StateMachineTransition::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		ST_CORE_ASSERT(IsInitialized() && m_Target, "A transition updates once started");
		bool synchronized = false;
		SyncTrackTimeRange range;
		if (updateRange)
		{
			// The machine is updated synchronized: the range is the parent's.
			synchronized = true;
			range = *updateRange;
		}
		else if (IsSynchronized() && HasTimedSource())
		{
			synchronized = true;
			const float delta = m_BlendedDuration > 0.0f ? context.DeltaTime / m_BlendedDuration : 0.0f;
			range.StartTime = m_SyncTrack.GetTime(m_CurrentTime);
			range.EndTime = m_SyncTrack.GetTime(WrapFraction(m_CurrentTime + delta));
		}

		if (IsSourceATransition() && GetSourceTransition()->IsComplete(context))
			EndSourceTransition(context);
		// In a layer, the source's states change the layer's weights and mask; the target's change what the layer gave.
		GraphLayerContext layerBase;
		if (context.Layer)
			layerBase = *context.Layer;

		if (m_TransitionDuration <= 0.0f)
		{
			m_Progress = 1.0f;
		}
		else if (synchronized && m_ClampDuration)
		{
			// The sync time the update covers, in seconds of the blend (Esoterica divides the fraction by the duration in
			// seconds, which mixes units).
			m_Progress += m_SyncTrack.CalculatePercentageCovered(range) * m_BlendedDuration / m_TransitionDuration;
		}
		else
		{
			m_Progress += context.DeltaTime / m_TransitionDuration;
		}
		m_Progress = std::isfinite(m_Progress) ? std::clamp(m_Progress, 0.0f, 1.0f) : 1.0f;
		CalculateBlendWeight();

		PoseNodeResult sourceResult;
		sourceResult.Events = context.GetEmptySampledEventRange();
		if (IsSourceACachedPose())
		{
			// The pose of what played when the transition started (the rest pose if none was cached); it does not move.
			if (context.Tasks)
				sourceResult.Task = context.Tasks->Register(GetNodeIndex(), CachedPoseReadTask { m_CachedPose });
			if (context.Layer)
				*context.Layer = m_CachedLayer;
		}
		else if (m_Source)
		{
			const BranchState branch = context.Branch;
			context.Branch = BranchState::Inactive;
			if (synchronized)
			{
				// The range is the target's: the source's is without the transition's offset (and stops at the source's end once
				// a clamped transition completes).
				const int32_t offset = static_cast<int32_t>(m_SyncEventOffset);
				SyncTrackTimeRange sourceRange(SyncTrackTime { range.StartTime.EventIndex - offset, range.StartTime.PercentageThrough },
					SyncTrackTime { range.EndTime.EventIndex - offset, range.EndTime.PercentageThrough });
				if (m_ClampDuration && m_Progress >= 1.0f)
				{
					sourceRange.EndTime.EventIndex = sourceRange.StartTime.EventIndex;
					sourceRange.EndTime.PercentageThrough = 1.0f;
				}
				sourceResult = m_Source->Update(context, &sourceRange);
			}
			else
			{
				sourceResult = m_Source->Update(context, nullptr);
			}
			context.Branch = branch;
		}

		GraphLayerContext targetLayer;
		GraphLayerContext* sourceLayer = context.Layer;
		if (sourceLayer)
		{
			targetLayer = layerBase;
			context.Layer = &targetLayer;
		}
		const PoseNodeResult targetResult = m_Target->Update(context, synchronized ? &range : nullptr);
		if (sourceLayer)
		{
			UpdateLayerContext(*sourceLayer, targetLayer);
			context.Layer = sourceLayer;
		}

		PoseNodeResult result;
		RegisterPoseTasksAndUpdateRootMotion(context, sourceResult, targetResult, result);

		if (synchronized && m_Source)
		{
			const SyncTrack& sourceTrack = m_Source->GetSyncTrack();
			const SyncTrack& targetTrack = m_Target->GetSyncTrack();
			m_SyncTrack = SyncTrack::Blend(sourceTrack, targetTrack, m_BlendWeight);
			m_BlendedDuration = SyncTrack::CalculateDurationSynchronized(m_Source->GetDuration(), m_Target->GetDuration(), sourceTrack.GetEventCount(),
				targetTrack.GetEventCount(), m_SyncTrack.GetEventCount(), m_BlendWeight);
			m_PreviousTime = m_SyncTrack.GetPercentageThrough(range.StartTime);
			m_CurrentTime = m_SyncTrack.GetPercentageThrough(range.EndTime);
		}
		else
		{
			const float sourceDuration = HasTimedSource() ? m_Source->GetDuration() : 0.0f;
			m_BlendedDuration = sourceDuration + (m_Target->GetDuration() - sourceDuration) * m_BlendWeight;
			m_PreviousTime = m_CurrentTime;
			if (m_BlendedDuration > 0.0f)
				m_CurrentTime = WrapFraction(m_CurrentTime + context.DeltaTime / m_BlendedDuration);
			else
				m_PreviousTime = m_CurrentTime = 1.0f;
		}
		m_Duration = m_Target->GetDuration();
		result.Events = BlendEventRanges(context, sourceResult.Events, targetResult.Events, m_BlendWeight);
		return result;
	}

	////////////////////////////////////////////////////////////////////////////////
	// StateMachineNode
	////////////////////////////////////////////////////////////////////////////////

	StateMachineNode::StateMachineNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation)
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_GlobalTransitionsFirst = node.GetBool(c_GlobalTransitionsFirstProperty);
		const std::span<const AnimationStateMachineDefinition> machines = instantiation.Graph.GetStateMachines();
		if (node.StateMachine < 0 || static_cast<size_t>(node.StateMachine) >= machines.size())
			return;
		m_MachineIndex = node.StateMachine;
		const AnimationStateMachineDefinition& machine = machines[static_cast<size_t>(m_MachineIndex)];
		m_EntryState = machine.EntryState < machine.States.size() ? machine.EntryState : 0;

		m_States.reserve(machine.States.size());
		for (uint32_t index = 0; index < machine.States.size(); index++)
			m_States.push_back(CreateScope<StateMachineState>(instantiation, index, machine.States[index]));
		m_Transitions.reserve(machine.Transitions.size());
		for (uint32_t index = 0; index < machine.Transitions.size(); index++)
		{
			const AnimationTransitionDefinition& transition = machine.Transitions[index];
			StateMachineState* target = transition.To >= 0 && static_cast<size_t>(transition.To) < m_States.size() ? m_States[static_cast<size_t>(transition.To)].get() : nullptr;
			m_Transitions.push_back(CreateScope<StateMachineTransition>(instantiation, static_cast<int32_t>(index), &transition, target));
		}
		for (uint32_t index = 0; index < c_MaxTransitionChain; index++)
			m_ForcedTransitions.push_back(CreateScope<StateMachineTransition>(instantiation, -1, nullptr, nullptr));

		// What each state tests, as Esoterica's compiler lists it: its own transitions, then those from any state, except to
		// itself (unless allowed) and to targets it has a transition of its own to. GlobalTransitionsFirst lists them as version 1
		// tests them: every transition from any state first.
		m_StateTransitions.resize(m_States.size());
		for (size_t state = 0; state < m_States.size(); state++)
		{
			std::vector<uint16_t> own;
			std::vector<uint16_t> global;
			for (size_t index = 0; index < machine.Transitions.size(); index++)
			{
				const AnimationTransitionDefinition& transition = machine.Transitions[index];
				if (!m_Transitions[index]->GetTarget())
					continue;
				if (transition.From == static_cast<int32_t>(state))
					own.push_back(static_cast<uint16_t>(index));
			}
			for (size_t index = 0; index < machine.Transitions.size(); index++)
			{
				const AnimationTransitionDefinition& transition = machine.Transitions[index];
				if (transition.From >= 0 || !m_Transitions[index]->GetTarget())
					continue;
				if (transition.To == static_cast<int32_t>(state) && !m_Transitions[index]->CanTransitionToSelf())
					continue;
				// Esoterica's rule; version 1 controllers (GlobalTransitionsFirst) test every transition from any state.
				const bool hasOwn = std::any_of(own.begin(), own.end(), [&](uint16_t mine) { return machine.Transitions[mine].To == transition.To; });
				if (m_GlobalTransitionsFirst || !hasOwn)
					global.push_back(static_cast<uint16_t>(index));
			}
			std::vector<uint16_t>& list = m_StateTransitions[state];
			const std::vector<uint16_t>& first = m_GlobalTransitionsFirst ? global : own;
			const std::vector<uint16_t>& second = m_GlobalTransitionsFirst ? own : global;
			list.insert(list.end(), first.begin(), first.end());
			list.insert(list.end(), second.begin(), second.end());
		}

		// The triggers each transition's graph reads, consumed when it fires (its nodes are made before the machine).
		m_TransitionTriggers.resize(m_Transitions.size());
		for (GraphNode* other : instantiation.Nodes)
		{
			if (!other)
				continue;
			const AnimationNodeOwner& owner = other->GetDefinition().Owner;
			if (owner.StateMachine != m_MachineIndex || owner.Transition < 0 || static_cast<size_t>(owner.Transition) >= m_TransitionTriggers.size())
				continue;
			TransitionTriggers& triggers = m_TransitionTriggers[static_cast<size_t>(owner.Transition)];
			if (const TriggerParameterNode* trigger = dynamic_cast<const TriggerParameterNode*>(other))
				triggers.Triggers.push_back(trigger);
			else if (const ParameterConditionsNode* conditions = dynamic_cast<const ParameterConditionsNode*>(other))
				triggers.Conditions.push_back(conditions);
		}
	}

	StateMachineNode::~StateMachineNode() = default;

	const SyncTrack& StateMachineNode::GetSyncTrack() const
	{
		if (m_ActiveTransition)
			return m_ActiveTransition->GetSyncTrack();
		if (m_ActiveState >= 0)
			return m_States[static_cast<size_t>(m_ActiveState)]->GetSyncTrack();
		return SyncTrack::GetDefault();
	}

	int32_t StateMachineNode::FindState(std::string_view name) const
	{
		for (size_t index = 0; index < m_States.size(); index++)
		{
			if (m_States[index]->GetName() == name)
				return static_cast<int32_t>(index);
		}
		return -1;
	}

	uint32_t StateMachineNode::GetTransitionChainLength() const
	{
		uint32_t length = 0;
		for (const StateMachineTransition* transition = m_ActiveTransition; transition; transition = transition->GetSourceTransition())
			length++;
		return length;
	}

	bool StateMachineNode::RequestState(int32_t state, float fadeSeconds, uint32_t updateID, const SyncTrackTime& startTime)
	{
		if (state < 0 || static_cast<size_t>(state) >= m_States.size() || !std::isfinite(fadeSeconds) || fadeSeconds < 0.0f)
			return false;
		m_RequestedState = state;
		m_RequestedUpdate = updateID;
		m_RequestedFade = std::min(fadeSeconds, c_MaxTransitionDuration);
		m_RequestedTime = startTime;
		return true;
	}

	int32_t StateMachineNode::SelectEntryState(GraphContext& context)
	{
		// Every condition is initialized before any is read, so values they share are computed once (as Esoterica does).
		for (const Scope<StateMachineState>& state : m_States)
		{
			if (BoolValueNode* condition = state->GetEntryCondition())
				condition->Initialize(context);
		}
		int32_t selected = static_cast<int32_t>(m_EntryState);
		for (size_t index = 0; index < m_States.size(); index++)
		{
			BoolValueNode* condition = m_States[index]->GetEntryCondition();
			if (condition && condition->GetValue<bool>(context))
			{
				selected = static_cast<int32_t>(index);
				break;
			}
		}
		for (const Scope<StateMachineState>& state : m_States)
		{
			if (BoolValueNode* condition = state->GetEntryCondition())
				condition->Shutdown(context);
		}
		return selected;
	}

	void StateMachineNode::InitializeTransitionConditions(GraphContext& context, int32_t state)
	{
		for (const uint16_t transition : m_StateTransitions[static_cast<size_t>(state)])
		{
			if (BoolValueNode* condition = m_Transitions[transition]->GetCondition())
				condition->Initialize(context);
		}
	}

	void StateMachineNode::ShutdownTransitionConditions(GraphContext& context, int32_t state)
	{
		for (const uint16_t transition : m_StateTransitions[static_cast<size_t>(state)])
		{
			if (BoolValueNode* condition = m_Transitions[transition]->GetCondition())
				condition->Shutdown(context);
		}
	}

	void StateMachineNode::ShutdownDeferredConditions(GraphContext& context)
	{
		if (m_DeferredConditionShutdown < 0)
			return;
		ShutdownTransitionConditions(context, m_DeferredConditionShutdown);
		m_DeferredConditionShutdown = -1;
	}

	void StateMachineNode::CopyTimes()
	{
		const PoseNode* source = m_ActiveTransition ? static_cast<const PoseNode*>(m_ActiveTransition) : GetActiveStateNode();
		if (!source)
			return;
		m_Duration = source->GetDuration();
		m_PreviousTime = source->GetPreviousTime();
		m_CurrentTime = source->GetCurrentTime();
	}

	void StateMachineNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_ActiveTransition = nullptr;
		m_DeferredConditionShutdown = -1;
		if (m_States.empty())
		{
			m_ActiveState = -1;
			return;
		}
		// A state forced before the machine started is where it starts, if it starts in the update after the request: a
		// request made before the graph's first update for a machine that first starts much later (its state was not
		// playing) is dropped, as it would be had the machine been running and stopped.
		if (m_RequestedState >= 0 && context.UpdateID != m_RequestedUpdate + 1)
			m_RequestedState = -1;
		// A forced state starts where it was asked to (its start, or where a reloaded graph's machine had it).
		SyncTrackTime stateTime = initialTime;
		if (m_RequestedState >= 0)
		{
			m_ActiveState = m_RequestedState;
			m_RequestedState = -1;
			stateTime = m_RequestedTime;
		}
		else
		{
			m_ActiveState = SelectEntryState(context);
		}
		m_States[static_cast<size_t>(m_ActiveState)]->Initialize(context, stateTime);
		CopyTimes();
		InitializeTransitionConditions(context, m_ActiveState);
	}

	void StateMachineNode::ShutdownInternal(GraphContext& context)
	{
		// A request for a machine that stops goes with it (it would apply whenever the machine starts again).
		m_RequestedState = -1;
		if (m_ActiveState >= 0)
		{
			if (m_ActiveTransition)
			{
				m_ActiveTransition->Shutdown(context);
				m_ActiveTransition = nullptr;
			}
			ShutdownDeferredConditions(context);
			ShutdownTransitionConditions(context, m_ActiveState);
			m_States[static_cast<size_t>(m_ActiveState)]->Shutdown(context);
			m_ActiveState = -1;
		}
		PoseNode::ShutdownInternal(context);
	}

	PoseNodeResult StateMachineNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		MarkNodeActive(context);
		if (m_ActiveState < 0)
		{
			PoseNodeResult result;
			result.Events = context.GetEmptySampledEventRange();
			return result;
		}

		// What the update records from here on is what plays: a cut drops it.
		if (context.Tasks)
			m_UpdateTasks = context.Tasks->GetMarker();
		if (context.Probes)
			m_UpdateProbes = context.Probes->GetMarker();
		if (context.Layer)
			m_LayerBase = *context.Layer;
		// The conditions of the state left in the previous update stay alive until now (Esoterica keeps them for debugging
		// the update the transition fired in).
		ShutdownDeferredConditions(context);
		if (m_ActiveTransition && m_ActiveTransition->IsComplete(context))
		{
			m_ActiveTransition->Shutdown(context);
			m_ActiveTransition = nullptr;
		}

		PoseNodeResult result;
		if (m_ActiveTransition)
			result = m_ActiveTransition->Update(context, updateRange);
		else
			result = m_States[static_cast<size_t>(m_ActiveState)]->Update(context, updateRange);
		CopyTimes();

		if (context.Branch == BranchState::Active)
			EvaluateTransitions(context, updateRange, result);
		return result;
	}

	void StateMachineNode::ConsumeTriggers(GraphContext& context, int32_t transition)
	{
		if (transition < 0 || static_cast<size_t>(transition) >= m_TransitionTriggers.size())
			return;
		const TransitionTriggers& triggers = m_TransitionTriggers[static_cast<size_t>(transition)];
		// Only triggers that read true in this update helped fire it: one an Or did not need, or that read false, stays.
		for (const TriggerParameterNode* trigger : triggers.Triggers)
		{
			if (trigger->WasReadTrue(context))
				trigger->Consume(context);
		}
		for (const ParameterConditionsNode* conditions : triggers.Conditions)
			conditions->ConsumeTriggers(context);
	}

	StateMachineTransition* StateMachineNode::FindFreeForcedTransition() const
	{
		for (const Scope<StateMachineTransition>& transition : m_ForcedTransitions)
		{
			if (!transition->IsInitialized())
				return transition.get();
		}
		return nullptr;
	}

	void StateMachineNode::EvaluateTransitions(GraphContext& context, const SyncTrackTimeRange* updateRange, PoseNodeResult& result)
	{
		if (m_RequestedState >= 0)
		{
			const int32_t requested = m_RequestedState;
			const float fade = m_RequestedFade;
			m_RequestedState = -1;
			StateMachineState& target = *m_States[static_cast<size_t>(requested)];
			if (target.IsInitialized())
			{
				// The active state restarts and fades in from a cached pose of what played; a cut asked for (or no room for
				// the fade) restarts it at once.
				if (requested == m_ActiveState || fade <= 0.0f)
				{
					if (fade > 0.0f)
					{
						if (StateMachineTransition* forced = FindFreeForcedTransition())
						{
							forced->ConfigureForced(&target, fade);
							if (StartFromCachedPose(context, *forced, updateRange, result))
								return;
						}
					}
					RestartInState(context, requested, updateRange, result);
					return;
				}
				// A state fading out blends back from its share; taking it out of the chain frees a forced transition.
				const float share = DetachPlayingState(context, target);
				StateMachineTransition* forced = FindFreeForcedTransition();
				if (!forced)
				{
					RestartInState(context, requested, updateRange, result);
					return;
				}
				forced->ConfigureForced(&target, fade);
				ReenterPlayingState(context, *forced, share, result);
				return;
			}
			// Every forced transition is in use only in a full chain of them: ending its oldest source transition frees one.
			StateMachineTransition* forced = FindFreeForcedTransition();
			if (!forced && GetTransitionChainLength() >= c_MaxTransitionChain)
			{
				EndOldestSourceTransition(context);
				forced = FindFreeForcedTransition();
			}
			if (!forced)
			{
				RestartInState(context, requested, updateRange, result);
				return;
			}
			forced->ConfigureForced(&target, fade);
			StartTransition(context, *forced, updateRange, result);
			return;
		}

		const StateMachineState& active = *m_States[static_cast<size_t>(m_ActiveState)];
		for (const uint16_t index : m_StateTransitions[static_cast<size_t>(m_ActiveState)])
		{
			StateMachineTransition& transition = *m_Transitions[index];
			StateMachineState* target = transition.GetTarget();
			const bool toSelf = target == &active;
			BoolValueNode* condition = transition.GetCondition();
			if (!condition || !condition->GetValue<bool>(context))
				continue;
			ConsumeTriggers(context, index);
			if (toSelf)
			{
				// The state starts over, fading in from a cached pose of what played (instant ones cut).
				if (!StartFromCachedPose(context, transition, updateRange, result))
					RestartInState(context, m_ActiveState, updateRange, result);
			}
			else if (target->IsInitialized())
			{
				// The target fades out in the chain (only the chain's states are initialized): a reversal. Esoterica refuses
				// these, so a quick change of mind waits for the fade to end; this blends back from the state's share.
				const float share = DetachPlayingState(context, *target);
				ReenterPlayingState(context, transition, share, result);
			}
			else
			{
				StartTransition(context, transition, updateRange, result);
			}
			return;
		}
	}

	void StateMachineNode::StartTransition(GraphContext& context, StateMachineTransition& transition, const SyncTrackTimeRange* updateRange, PoseNodeResult& result)
	{
		// Chains of interrupted transitions are bounded: one more starts from a cached pose of the chain (which freezes and
		// fades out: the pose stays continuous), or, without room for one, the oldest source transition ends early.
		if (GetTransitionChainLength() >= c_MaxTransitionChain)
		{
			if (StartFromCachedPose(context, transition, updateRange, result))
				return;
			EndOldestSourceTransition(context);
		}

		transition.Initialize(context, SyncTrackTime());
		StateMachineTransition::StartOptions options;
		const PoseNodeResult sourceResult = result;
		options.SourceResult = &sourceResult;
		options.UpdateRange = updateRange;
		options.IsSourceATransition = m_ActiveTransition != nullptr;
		options.Source = m_ActiveTransition ? static_cast<PoseNode*>(m_ActiveTransition) : m_States[static_cast<size_t>(m_ActiveState)].get();
		options.SourceTasks = context.Tasks ? &m_UpdateTasks : nullptr;
		options.SourceProbes = context.Probes ? &m_UpdateProbes : nullptr;
		options.LayerBase = context.Layer ? &m_LayerBase : nullptr;
		result = transition.Start(context, options);
		ActivateTransition(context, transition);
	}

	bool StateMachineNode::CanCachePose(const GraphContext& context) const
	{
		return context.CachedPoses && context.CachedPoses->GetInUseCount() < context.CachedPoses->GetCapacity();
	}

	void StateMachineNode::EndOldestSourceTransition(GraphContext& context)
	{
		if (!m_ActiveTransition)
			return;
		StateMachineTransition* newer = m_ActiveTransition;
		while (StateMachineTransition* source = newer->GetSourceTransition())
		{
			if (!source->IsSourceATransition())
			{
				newer->EndSourceTransition(context);
				return;
			}
			newer = source;
		}
	}

	bool StateMachineNode::StartFromCachedPose(GraphContext& context, StateMachineTransition& requested, const SyncTrackTimeRange* updateRange, PoseNodeResult& result)
	{
		const float duration = requested.GetStartDuration(context);
		if (!CanCachePose(context) || duration <= 0.0f)
			return false;
		// A transition that plays already (one from any state, firing again into the state it is fading to) is in the chain
		// this ends: a forced transition of the same length stands in for it.
		StateMachineTransition* transition = &requested;
		if (requested.IsInitialized())
		{
			transition = FindFreeForcedTransition();
			if (!transition)
				return false;
			transition->ConfigureForced(requested.GetTarget(), duration);
		}
		// The transition ends everything playing (the active state among it), so a transition to the active state starts it
		// over; the machine's bookkeeping then follows the transition's target as for any other.
		transition->Initialize(context, SyncTrackTime());
		StateMachineTransition::StartOptions options;
		const PoseNodeResult sourceResult = result;
		options.SourceResult = &sourceResult;
		options.UpdateRange = updateRange;
		options.IsSourceATransition = m_ActiveTransition != nullptr;
		options.Source = m_ActiveTransition ? static_cast<PoseNode*>(m_ActiveTransition) : m_States[static_cast<size_t>(m_ActiveState)].get();
		options.CacheSourcePose = true;
		options.LayerBase = context.Layer ? &m_LayerBase : nullptr;
		result = transition->Start(context, options);
		m_ActiveTransition = nullptr; // Shut down with the chain the transition ended
		ActivateTransition(context, *transition);
		return true;
	}

	void StateMachineNode::RollbackUpdate(GraphContext& context) const
	{
		if (context.Tasks)
			context.Tasks->Rollback(m_UpdateTasks);
		if (context.Probes)
			context.Probes->Rollback(m_UpdateProbes);
		// What the dropped states did to the layer's weights and mask goes too.
		if (context.Layer)
			*context.Layer = m_LayerBase;
	}

	float StateMachineNode::DetachPlayingState(GraphContext& context, StateMachineState& state)
	{
		// The chain: the active transition blends from its source (a transition or the oldest state) to the active state.
		// Each state's share of the pose is its weight in its transition times what every newer transition leaves to it.
		float newerShare = 1.0f;
		StateMachineTransition* newer = nullptr;
		for (StateMachineTransition* transition = m_ActiveTransition; transition; transition = transition->GetSourceTransition())
		{
			if (transition->GetTarget() == &state)
			{
				// The state is the target of an interrupted transition (never the active one's: that is the active state).
				ST_CORE_ASSERT(newer, "The active state is not detached from the chain");
				if (!newer)
					return 0.0f;
				const float share = transition->GetBlendWeight() * newerShare;
				newer->TakeSourceOf(*transition);
				transition->Shutdown(context);
				return share;
			}
			if (!transition->IsSourceATransition())
			{
				if (transition->GetSource() != &state)
					break;
				// The oldest source: its transition ends and the transition's target takes its place.
				const float share = (1.0f - transition->GetBlendWeight()) * newerShare;
				StateMachineState* target = transition->GetTarget();
				transition->DropSource();
				transition->Shutdown(context);
				target->SetTransitionState(StateMachineState::TransitionState::TransitioningOut);
				if (newer)
					newer->SetSourceState(target);
				else
					m_ActiveTransition = nullptr;
				return share;
			}
			newerShare *= 1.0f - transition->GetBlendWeight();
			newer = transition;
		}
		ST_CORE_ASSERT(false, "The state '{}' is not in the chain of transitions", state.GetName());
		return 0.0f;
	}

	void StateMachineNode::ReenterPlayingState(GraphContext& context, StateMachineTransition& transition, float targetWeight, PoseNodeResult& result)
	{
		transition.Initialize(context, SyncTrackTime());
		StateMachineTransition::StartOptions options;
		options.SourceResult = &result;
		options.UpdateRange = nullptr;
		options.IsSourceATransition = m_ActiveTransition != nullptr;
		options.Source = m_ActiveTransition ? static_cast<PoseNode*>(m_ActiveTransition) : m_States[static_cast<size_t>(m_ActiveState)].get();
		const SampledEventRange left = transition.StartToPlayingTarget(context, options, targetWeight);
		// The pose of this update is the chain's (its tasks are registered); the events of the state left may have grown.
		if (result.Events.IsEmpty())
			result.Events = left;
		else if (!left.IsEmpty())
			result.Events.End = std::max(result.Events.End, left.End);
		ActivateTransition(context, transition);
	}

	void StateMachineNode::ActivateTransition(GraphContext& context, StateMachineTransition& transition)
	{
		m_DeferredConditionShutdown = m_ActiveState;
		m_ActiveState = static_cast<int32_t>(transition.GetTarget()->GetIndex());
		// An instant transition has left its source: it ends now, and its target plays alone from the next update.
		if (transition.GetSource() || transition.IsSourceACachedPose())
		{
			m_ActiveTransition = &transition;
		}
		else
		{
			transition.Shutdown(context);
			m_ActiveTransition = nullptr;
		}
		InitializeTransitionConditions(context, m_ActiveState);
		const StateMachineState& target = *m_States[static_cast<size_t>(m_ActiveState)];
		m_Duration = target.GetDuration();
		m_PreviousTime = target.GetPreviousTime();
		m_CurrentTime = target.GetCurrentTime();
	}

	void StateMachineNode::RestartInState(GraphContext& context, int32_t state, const SyncTrackTimeRange* updateRange, PoseNodeResult& result)
	{
		// Everything playing is left at once, as by an instant transition: its events become inactive and the active state
		// emits its exit events.
		StateMachineState& left = *m_States[static_cast<size_t>(m_ActiveState)];
		if (context.Events)
			context.Events->MarkInactiveBranch(result.Events);
		SampledEventRange leftEvents = result.Events;
		const SampledEventRange exit = left.StartTransitionOut(context, true);
		if (leftEvents.IsEmpty())
			leftEvents = exit;
		else
			leftEvents.End = std::max(leftEvents.End, exit.End);

		if (m_ActiveTransition)
		{
			m_ActiveTransition->Shutdown(context);
			m_ActiveTransition = nullptr;
		}
		ShutdownDeferredConditions(context);
		ShutdownTransitionConditions(context, m_ActiveState);
		left.Shutdown(context);
		// Nothing of what played this update is shown: its tasks and probes go (Esoterica's task rollback).
		RollbackUpdate(context);

		m_ActiveState = state;
		StateMachineState& started = *m_States[static_cast<size_t>(state)];
		started.Initialize(context, SyncTrackTime());
		const PoseNodeResult startedResult = started.Update(context, updateRange);
		result.Task = startedResult.Task;
		result.RootMotionDelta = startedResult.RootMotionDelta;
		if (context.Events && !leftEvents.IsEmpty())
			context.Events->ScaleWeights(leftEvents, 0.0f);
		if (leftEvents.IsEmpty())
			result.Events = startedResult.Events;
		else if (startedResult.Events.IsEmpty())
			result.Events = leftEvents;
		else
			result.Events = SampledEventRange { leftEvents.Start, startedResult.Events.End };
		InitializeTransitionConditions(context, m_ActiveState);
		CopyTimes();
	}

	////////////////////////////////////////////////////////////////////////////////
	// AnimationGraphStates
	////////////////////////////////////////////////////////////////////////////////

	namespace AnimationGraphStates
	{

		namespace
		{

			// The instance's machines, root-graph machines first, in the definition's order.
			template<typename Visit>
			StateMachineNode* VisitMachines(const AnimationGraphInstance& instance, Visit&& visit)
			{
				const AnimationGraphDefinition& definition = instance.GetDefinition();
				for (int pass = 0; pass < 2; pass++)
				{
					for (const AnimationStateMachineDefinition& machine : definition.GetStateMachines())
					{
						const bool inRoot = definition.GetNode(machine.Node).Owner.StateMachine < 0;
						if (inRoot != (pass == 0))
							continue;
						StateMachineNode* node = dynamic_cast<StateMachineNode*>(instance.GetNode(machine.Node));
						if (node && visit(*node))
							return node;
					}
				}
				return nullptr;
			}

		}

		const char* RequestProblemToString(RequestProblem problem)
		{
			switch (problem)
			{
				case RequestProblem::None: return "none";
				case RequestProblem::UnknownState: return "no state machine of the graph has the state";
				case RequestProblem::AmbiguousState: return "several state machines have a state of that name (name it '<machine id>/<state>')";
				case RequestProblem::NotRunning: return "the state's machine does not run";
				case RequestProblem::InvalidFade: return "the fade is not a finite number of seconds of at least 0";
			}
			return "unknown";
		}

		StateMachineNode* FindMachine(const AnimationGraphInstance& instance, std::string_view state, int32_t* outState, bool* outAmbiguous)
		{
			int32_t found = -1;
			StateMachineNode* first = nullptr;
			bool ambiguous = false;
			VisitMachines(instance, [&](StateMachineNode& node)
			{
				const int32_t index = node.FindState(state);
				if (index < 0)
					return false;
				if (first)
				{
					ambiguous = true;
					return true;
				}
				first = &node;
				found = index;
				return false;
			});
			// A qualified name: "<machine id>/<state>".
			const size_t slash = state.rfind('/');
			if (!first && slash != std::string_view::npos)
			{
				const std::string_view machineId = state.substr(0, slash);
				const std::string_view stateName = state.substr(slash + 1);
				VisitMachines(instance, [&](StateMachineNode& node)
				{
					if (node.GetDefinition().Id != machineId)
						return false;
					found = node.FindState(stateName);
					if (found >= 0)
						first = &node;
					return true;
				});
			}
			if (outState)
				*outState = first ? found : -1;
			if (outAmbiguous)
				*outAmbiguous = ambiguous;
			return first;
		}

		namespace
		{

			bool RequestAt(AnimationGraphInstance& instance, std::string_view state, float fadeSeconds, const SyncTrackTime& startTime, RequestProblem* outProblem)
			{
				auto fail = [outProblem](RequestProblem problem)
				{
					if (outProblem)
						*outProblem = problem;
					return false;
				};
				if (!std::isfinite(fadeSeconds) || fadeSeconds < 0.0f)
					return fail(RequestProblem::InvalidFade);
				int32_t index = -1;
				bool ambiguous = false;
				StateMachineNode* machine = FindMachine(instance, state, &index, &ambiguous);
				if (!machine)
					return fail(RequestProblem::UnknownState);
				if (ambiguous)
					return fail(RequestProblem::AmbiguousState);
				// Before the first update no machine runs yet: those the graph starts begin in the state. Later a machine that
				// does not run would hold the request until it next starts, which may be much later.
				if (!machine->IsInitialized() && instance.GetUpdateID() != 0)
					return fail(RequestProblem::NotRunning);
				if (!machine->RequestState(index, fadeSeconds, instance.GetUpdateID(), startTime))
					return fail(RequestProblem::InvalidFade);
				if (outProblem)
					*outProblem = RequestProblem::None;
				return true;
			}

		}

		bool Request(AnimationGraphInstance& instance, std::string_view state, float fadeSeconds, RequestProblem* outProblem)
		{
			return RequestAt(instance, state, fadeSeconds, SyncTrackTime(), outProblem);
		}

		bool Resume(AnimationGraphInstance& instance, const HeldState& held)
		{
			// Only an instance that has not started: in a running one the state would be blended to from its start.
			return instance.GetUpdateID() == 0 && RequestAt(instance, held.State, held.Fade, held.Time, nullptr);
		}

		std::optional<Info> GetCurrent(const AnimationGraphInstance& instance)
		{
			StateMachineNode* machine = VisitMachines(instance, [](StateMachineNode& node) { return node.GetActiveState() >= 0; });
			if (!machine)
				return std::nullopt;
			// A request not yet applied names the state the machine is going to: from its start, or, fading back to a state that
			// fades out, from where that state is.
			if (machine->HasPendingRequest())
			{
				const int32_t index = machine->GetRequestedState();
				const StateMachineState& requested = machine->GetState(static_cast<uint32_t>(index));
				const bool fades = machine->GetRequestedFade() > 0.0f;
				const bool keepsTime = fades && index != machine->GetActiveState() && requested.IsInitialized();
				return Info { requested.GetName(), keepsTime ? requested.GetNormalizedTime() : 0.0, fades };
			}
			const StateMachineState& state = *machine->GetActiveStateNode();
			return Info { state.GetName(), state.GetNormalizedTime(), machine->IsInTransition() };
		}

		std::vector<HeldState> GetHeldStates(const AnimationGraphInstance& instance)
		{
			std::vector<HeldState> held;
			VisitMachines(instance, [&held](StateMachineNode& node)
			{
				const int32_t state = node.HasPendingRequest() ? node.GetRequestedState() : node.GetActiveState();
				if (state >= 0)
				{
					const StateMachineState& played = node.GetState(static_cast<uint32_t>(state));
					// A request not yet applied plays its state from the start; the state played goes on where it is.
					const float fade = node.HasPendingRequest() ? node.GetRequestedFade() : 0.0f;
					const SyncTrackTime time = node.HasPendingRequest() ? SyncTrackTime() : played.GetSyncTrack().GetTime(played.GetCurrentTime());
					held.push_back(HeldState { fmt::format("{}/{}", node.GetDefinition().Id, played.GetName()), fade, time });
				}
				return false;
			});
			return held;
		}

	}

	////////////////////////////////////////////////////////////////////////////////
	// Registration
	////////////////////////////////////////////////////////////////////////////////

	namespace
	{

		AnimationNodeListDescriptor MakeEventList(std::string name, std::string description)
		{
			AnimationNodeListDescriptor list;
			list.Name = std::move(name);
			list.Description = std::move(description);
			list.Fields.push_back(AnimationNodeProperty::EventID("EventID", "The graph event's id"));
			return list;
		}

		AnimationNodeListDescriptor MakeTimedEventList(std::string name, std::string description, const char* timeTooltip)
		{
			AnimationNodeListDescriptor list;
			list.Name = std::move(name);
			list.Description = std::move(description);
			list.Fields.push_back(AnimationNodeProperty::EventID("EventID", "The graph event's id"));
			list.Fields.push_back(AnimationNodeProperty::Float("Time", 0.0f, 0.0f, 3600.0f, timeTooltip));
			list.Fields.push_back(AnimationNodeProperty::Enum("Comparison", { "LessThanEqual", "GreaterThanEqual" }, 1,
				"Emitted while the state's time is at most (LessThanEqual) or at least (GreaterThanEqual) Time"));
			return list;
		}

		bool PrepareStateMachine(const AnimationNodePreparation& preparation, Ref<const AnimationNodeSharedData>&, std::string& outError)
		{
			const AnimationStateMachineDefinition* machine = preparation.StateMachine;
			if (!machine || machine->States.empty())
			{
				outError = "the state machine has no states";
				return false;
			}
			for (const AnimationTransitionDefinition& transition : machine->Transitions)
			{
				if (transition.To < 0 || static_cast<size_t>(transition.To) >= machine->States.size())
				{
					outError = fmt::format("the transition '{}' goes to no state of the machine", transition.Id);
					return false;
				}
			}
			return true;
		}

	}

	void RegisterStateMachineNode(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<StateMachineNode>(StateMachineNode::c_TypeName, "Pose", GraphValueType::Pose,
			"A state machine: plays one state (a graph with a Pose result) at a time and blends to another when a transition's Condition holds. "
			"Transitions (from a state, or from any state) set duration, easing, time matching (synchronized, by sync event index, id or "
			"percentage, or seconds), root motion blending and a start bone mask; states emit entry, execute, exit and timed graph events");
		descriptor.IsStateMachine = true;
		descriptor.Properties.push_back(AnimationNodeProperty::Bool("GlobalTransitionsFirst", false,
			"Test every transition from any state before the state's own, also those to targets it has a transition of its own to (as version 1 "
			"controllers do); else after them, skipping those, as Esoterica"));

		descriptor.StateProperties.push_back(AnimationNodeProperty::Bool("IsOffState", false,
			"An off state of a layer: it plays no pose (its Pose result is ignored) and sets the layer's weights to 0"));
		descriptor.StateProperties.push_back(AnimationNodeProperty::Bool("UseElapsedTimeForTimedEvents", false,
			"Timed events compare the seconds since the state started (else the time into its pose's current loop)"));
		descriptor.StateLists.push_back(MakeEventList("EntryEvents", "Graph events emitted while the state is entered (its first update, and while it blends in)"));
		descriptor.StateLists.push_back(MakeEventList("ExecuteEvents", "Graph events emitted every update the state plays alone"));
		descriptor.StateLists.push_back(MakeEventList("ExitEvents", "Graph events emitted while the state is left"));
		descriptor.StateLists.push_back(MakeTimedEventList("TimedElapsedEvents", "Graph events emitted by the state's elapsed time", "Seconds into the state"));
		descriptor.StateLists.push_back(MakeTimedEventList("TimedRemainingEvents", "Graph events emitted by the time left in the state's pose",
			"Seconds left in the state's current loop"));
		descriptor.StateResults = {
			{ "Pose", GraphValueType::Pose, true, "The state's pose" },
			{ "EntryCondition", GraphValueType::Bool, false,
				"When the machine starts, it starts in the first state (in order) whose EntryCondition holds, else in its entry state" },
			{ "LayerWeight", GraphValueType::Float, false, "In a layer: the layer's weight while the state plays (0 to 1)" },
			{ "LayerRootMotionWeight", GraphValueType::Float, false, "In a layer: the weight of the layer's root motion while the state plays (0 to 1)" },
			{ "LayerBoneMask", GraphValueType::BoneMask, false, "In a layer: the joints the layer covers while the state plays" }
		};

		descriptor.TransitionProperties.push_back(AnimationNodeProperty::Float("Duration", 0.2f, 0.0f, c_MaxTransitionDuration, "Seconds the blend takes (0: at once)"));
		descriptor.TransitionProperties.push_back(AnimationNodeProperty::Bool("ClampDuration", false,
			"No longer than what is left of the source (it does not loop the source)"));
		descriptor.TransitionProperties.push_back(AnimationNodeProperty::Enum("TimeMatch", TimeMatchNames(), 0,
			"Where the target starts: at its start (None), in step with the source through sync events (Synchronized), at the source's sync event "
			"index, percentage or both, at the first or closest sync event with the source's event's id (or TargetSyncID), optionally as far "
			"through it as the source, at the source's time in seconds, or TimeOffset seconds in"));
		descriptor.TransitionProperties.push_back(AnimationNodeProperty::Float("TimeOffset", 0.0f, -100.0f, 100.0f,
			"Added to the target's start: sync events (whole events when synchronized), or seconds with the seconds modes"));
		std::vector<std::string> easings;
		for (uint32_t index = 0; index < Easing::c_OperationCount; index++)
			easings.push_back(Easing::GetNames()[index]);
		descriptor.TransitionProperties.push_back(AnimationNodeProperty::Enum("Easing", std::move(easings), 0, "The curve of the blend weight over the transition"));
		descriptor.TransitionProperties.push_back(AnimationNodeProperty::Enum("RootMotionBlend", { "Blend", "Additive", "IgnoreSource", "IgnoreTarget" }, 0,
			"How the root motion of source and target combine"));
		descriptor.TransitionProperties.push_back(AnimationNodeProperty::Float("BoneMaskBlendInTime", 0.33f, 0.01f, 1.0f,
			"With a StartBoneMask: the fraction of the transition over which the masked joints blend in, before the rest follow"));
		descriptor.TransitionProperties.push_back(AnimationNodeProperty::Bool("CanTransitionToSelf", false,
			"A transition from any state: it also fires in its target, which then restarts at once (no blend)"));
		descriptor.TransitionResults = {
			{ "Condition", GraphValueType::Bool, false, "The transition fires when this holds (never while unconnected); triggers its graph reads are consumed" },
			{ "DurationOverride", GraphValueType::Float, false, "The duration in seconds, read when it starts (0 to 10)" },
			{ "TimeOffsetOverride", GraphValueType::Float, false, "The time offset, read when it starts" },
			{ "StartBoneMask", GraphValueType::BoneMask, false, "Joints that blend to the target first" },
			{ "TargetSyncID", GraphValueType::ID, false, "The sync event id the sync event id time matches look for in the target" }
		};
		// A blend per transition under way, one for a transition that starts in the update (after the oldest one ended), and a
		// cached pose's write (the update a fade from it starts) and read (the oldest transition blending from it).
		descriptor.MaxTasksPerUpdate = StateMachineNode::c_MaxTransitionChain + 3;
		descriptor.MaxCachedPoses = StateMachineNode::c_MaxCachedPoses;
		descriptor.Prepare = PrepareStateMachine;
		std::string error;
		const bool registered = registry.Register(std::move(descriptor), &error);
		ST_CORE_VERIFY(registered, "{}", error);
	}

}
