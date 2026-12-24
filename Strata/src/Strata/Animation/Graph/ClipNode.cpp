// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_AnimationClip.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/ClipNode.h"

#include "Strata/Animation/AnimationPlayhead.h"
#include "Strata/Animation/ClipAnalysis.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/ParameterNodes.h"
#include "Strata/Animation/Graph/SampleTask.h"
#include "Strata/Animation/RootMotion.h"
#include "Strata/Asset/Asset.h"
#include "Strata/Core/Assert.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>

namespace Strata
{

	namespace
	{

		// Whether two sampled events are one duration event of the source sampled on both sides of a loop boundary: the same
		// source event (its index there) of the same node. Immediate events are sampled on one side only, and events
		// without a source index are never merged.
		bool IsSameSourceEvent(const SampledEvent& a, const SampledEvent& b)
		{
			return !a.IsGraphEvent && !b.IsGraphEvent && a.Duration > 0.0f && b.Duration > 0.0f && a.SourceEvent != SampledEvent::c_NoSourceEvent
				&& a.SourceEvent == b.SourceEvent && a.SourceNode == b.SourceNode;
		}

	}

	ClipNode::ClipNode(const AnimationNodeInstantiation& instantiation)
		: ClipReferenceNode(instantiation)
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_Loop = node.GetBool(c_LoopProperty);
		m_SampleRootMotionSetting = node.GetBool(c_SampleRootMotionProperty);
		m_Speed = node.GetFloat(c_SpeedProperty);
		if (!std::isfinite(m_Speed))
			m_Speed = 0.0f;
		m_PlayInReverseNode = instantiation.GetInput<BoolValueNode>(c_PlayInReverseInput);
		m_ResetTimeNode = instantiation.GetInput<BoolValueNode>(c_ResetTimeInput);
		m_ResetTrigger = dynamic_cast<const TriggerParameterNode*>(m_ResetTimeNode);

		// The source: any loaded asset that is one (an imported clip, a clip document).
		const int32_t reference = node.GetReference(c_ClipProperty);
		if (reference >= 0 && static_cast<size_t>(reference) < instantiation.Graph.GetResources().size())
			m_ClipHandle = instantiation.Graph.GetResources()[static_cast<size_t>(reference)].Handle;
		if (reference >= 0 && static_cast<size_t>(reference) < instantiation.Resources.size())
		{
			if (const Ref<Asset>& asset = instantiation.Resources[static_cast<size_t>(reference)])
			{
				m_ClipAssetLoaded = true;
				m_Source = dynamic_cast<const AnimationClipSource*>(asset.get());
			}
		}
		m_Clip = m_Source ? m_Source->GetAnimationClip() : nullptr;
		if (m_Clip)
		{
			// A clip setup may forbid looping and root motion whatever the node says.
			m_Loop = m_Loop && m_Source->IsLooping();
			m_SampleRootMotionSetting = m_SampleRootMotionSetting && m_Source->SamplesRootMotion();
			m_Binding = m_Clip->Bind(instantiation.AnimatedSkeleton);
			const int32_t offset = node.GetInt(c_StartSyncEventOffsetProperty);
			if (offset != 0)
				m_OffsetSyncTrack = CreateScope<SyncTrack>(SyncTrack::FromEvents(m_Source->GetSyncTrack().GetEvents(), offset));
			if (const float groundSpeed = node.GetFloat(c_MatchGroundSpeedProperty); groundSpeed > 0.0f)
			{
				if (const Ref<const ClipFacts> facts = ClipAnalysis::Measure(*m_Clip, instantiation.AnimatedSkeleton); facts && facts->GetGroundSpeed() > 0.0f)
				{
					m_MatchedSpeed = groundSpeed;
					m_ClipGroundSpeed = facts->GetGroundSpeed();
					m_Speed = 1.0f; // Until it is initialized, in the entity's world
				}
			}
		}

		if (c_GraphEventsList < node.Lists.size())
		{
			const std::vector<AnimationPropertyValues>& items = node.Lists[c_GraphEventsList];
			m_GraphEventIDs.reserve(items.size());
			for (const AnimationPropertyValues& item : items)
				m_GraphEventIDs.push_back(MakeAnimationID(item.GetString(0)));
		}
	}

	const SyncTrack& ClipNode::GetSyncTrack() const
	{
		if (!m_Clip)
			return SyncTrack::GetDefault();
		return m_OffsetSyncTrack ? *m_OffsetSyncTrack : m_Source->GetSyncTrack();
	}

	float ClipNode::GetAverageLinearVelocity(const GraphContext& context) const
	{
		if (!m_Clip || !context.AnimatedSkeleton)
			return 0.0f;
		if (m_AverageLinearVelocity < 0.0f)
		{
			const Skeleton& skeleton = *context.AnimatedSkeleton;
			if (context.RootMotion && context.RootMotion->IsFor(skeleton))
				m_AverageLinearVelocity = RootMotionMath::ComputeAverageLinearVelocity(*m_Clip, m_Binding, skeleton, *context.RootMotion);
			else
				m_AverageLinearVelocity = RootMotionMath::ComputeAverageLinearVelocity(*m_Clip, m_Binding, skeleton, RootMotionSetup::Create(skeleton));
		}
		return m_AverageLinearVelocity;
	}

	std::string ClipNode::DescribeProblem() const
	{
		if (m_Clip)
			return {};
		if (!m_ClipHandle.IsValid())
			return "names no clip: it plays nothing";
		if (!m_ClipAssetLoaded)
			return fmt::format("its clip {:016X} is missing (not loaded, or of a type the property does not take): it plays nothing",
				static_cast<uint64_t>(m_ClipHandle));
		if (!m_Source)
			return fmt::format("its clip {:016X} is no animation clip or clip setup: it plays nothing", static_cast<uint64_t>(m_ClipHandle));
		return fmt::format("its clip {:016X} has no keyframes (a clip setup whose clip is not bound): it plays nothing", static_cast<uint64_t>(m_ClipHandle));
	}

	float ClipNode::ComputeMatchedSpeed(float groundSpeed, float clipGroundSpeed, float scale)
	{
		constexpr float c_SlowestMatch = 0.01f;
		constexpr float c_FastestMatch = 100.0f; // Speed's own limit
		const float speed = groundSpeed / (clipGroundSpeed * scale);
		return std::isfinite(speed) ? std::clamp(speed, c_SlowestMatch, c_FastestMatch) : 1.0f;
	}

	void ClipNode::MatchGroundSpeed(const GraphContext& context)
	{
		if (!(m_MatchedSpeed > 0.0f) || context.WorldTransform.Scale == m_MatchedScale)
			return;
		m_MatchedScale = context.WorldTransform.Scale;
		m_Speed = ComputeMatchedSpeed(m_MatchedSpeed, m_ClipGroundSpeed, m_MatchedScale);
		m_Duration = ComputePlayingDuration();
	}

	float ClipNode::ComputePlayingDuration() const
	{
		const float speed = std::abs(m_Speed);
		return speed > 0.0f ? GetClipDuration() / speed : GetClipDuration();
	}

	void ClipNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		if (m_PlayInReverseNode)
			m_PlayInReverseNode->Initialize(context);
		if (m_ResetTimeNode)
			m_ResetTimeNode->Initialize(context);
		m_SampleRootMotion = m_SampleRootMotionSetting;
		m_PlayInReverse = false;
		m_IsFirstUpdate = true;
		m_HasLooped = false;
		m_Progress = 0.0f;
		if (!m_Clip)
			return;
		const float duration = m_Clip->GetDuration();
		MatchGroundSpeed(context);
		m_Duration = ComputePlayingDuration();
		const float start = GetSyncTrack().GetPercentageThrough(initialTime);
		m_CurrentTime = std::isfinite(start) ? std::clamp(start, 0.0f, 1.0f) : 0.0f;
		m_PreviousTime = m_CurrentTime;
		m_Progress = m_CurrentTime * duration;
	}

	void ClipNode::ShutdownInternal(GraphContext& context)
	{
		if (m_ResetTimeNode)
			m_ResetTimeNode->Shutdown(context);
		if (m_PlayInReverseNode)
			m_PlayInReverseNode->Shutdown(context);
		m_CurrentTime = 0.0f;
		m_PreviousTime = 0.0f;
		m_Progress = 0.0f;
		PoseNode::ShutdownInternal(context);
	}

	PoseNodeResult ClipNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		if (!m_Clip)
		{
			PoseNodeResult result;
			result.Events = context.GetEmptySampledEventRange();
			return result;
		}
		MarkNodeActive(context);
		MatchGroundSpeed(context);
		m_HasLooped = false;
		const float duration = m_Clip->GetDuration();
		float previousProgress = m_Progress;
		int64_t crossings = 0;
		// Synchronized updates move forward; unsynchronized ones as the speed says.
		const bool backwardProgress = !updateRange && m_Speed < 0.0f;

		if (updateRange)
		{
			// Synchronized: to where the range ends on the sync track (PlayInReverse and ResetTime are not read, as
			// Esoterica's; a reversed playhead stays reversed).
			if (!(duration > 0.0f))
			{
				m_PreviousTime = 1.0f;
				m_CurrentTime = 1.0f;
			}
			else
			{
				const SyncTrack& track = GetSyncTrack();
				m_PreviousTime = std::clamp(track.GetPercentageThrough(updateRange->StartTime), 0.0f, 1.0f);
				m_CurrentTime = std::clamp(track.GetPercentageThrough(updateRange->EndTime), 0.0f, 1.0f);
				m_HasLooped = m_CurrentTime < m_PreviousTime;
				crossings = m_HasLooped ? 1 : 0;
				previousProgress = m_PreviousTime * duration;
				m_Progress = m_CurrentTime * duration;
			}
		}
		else
		{
			// Switching direction mirrors the playhead, so the pose stays where it is (from the very start or end it starts
			// over from the other end's opposite: 0).
			if (m_PlayInReverseNode)
			{
				const bool reverse = m_PlayInReverseNode->GetValue<bool>(context);
				if (reverse != m_PlayInReverse)
				{
					m_PlayInReverse = reverse;
					m_Progress = duration - m_Progress;
					if (m_Progress >= duration)
						m_Progress = 0.0f;
				}
			}
			if (m_ResetTimeNode && m_ResetTimeNode->GetValue<bool>(context))
			{
				m_Progress = 0.0f;
				// A trigger restarts the clip once per SetTrigger (else it would hold the clip at its start until reset).
				if (m_ResetTrigger)
					m_ResetTrigger->Consume(context);
			}
			previousProgress = m_Progress;

			if (!(duration > 0.0f))
			{
				m_PreviousTime = m_IsFirstUpdate ? 0.0f : 1.0f;
				m_CurrentTime = 1.0f;
			}
			else
			{
				// The arithmetic of AnimatorInstance's states (the same expressions in the same order).
				const float seconds = context.DeltaTime * m_Speed;
				if (!m_Loop)
				{
					m_Progress = std::clamp(m_Progress + seconds, 0.0f, duration);
				}
				else
				{
					const PlayheadAdvance advance = AnimationPlayhead::AdvanceLooping(m_Progress, seconds, duration, false, AnimationPlayhead::c_MaxEventLoops,
						[](float, float, bool) {});
					m_Progress = advance.Time;
					crossings = advance.Crossings;
					m_HasLooped = crossings != 0;
				}
				m_PreviousTime = previousProgress / duration;
				m_CurrentTime = m_Progress / duration;
			}
		}
		m_IsFirstUpdate = false;
		return CalculateResult(context, previousProgress, crossings, backwardProgress != m_PlayInReverse);
	}

	PoseNodeResult ClipNode::CalculateResult(GraphContext& context, float previousProgress, int64_t crossings, bool backwards)
	{
		PoseNodeResult result;
		result.Events = context.GetEmptySampledEventRange();
		SampleNodeEvents(context, crossings, backwards, result);

		const float duration = m_Clip->GetDuration();
		const RootMotionSetup* rootMotion = m_SampleRootMotion && context.RootMotion && context.AnimatedSkeleton && context.RootMotion->IsFor(*context.AnimatedSkeleton)
			? context.RootMotion
			: nullptr;
		if (rootMotion && duration > 0.0f)
		{
			// In the clip's time a reversed playhead crosses the boundary the other way.
			const int64_t clipCrossings = m_PlayInReverse ? -crossings : crossings;
			const RootMotionTravel travel = RootMotionMath::ComputeTravel(*m_Clip, m_Binding, *context.AnimatedSkeleton, *rootMotion, SampleTimeOf(previousProgress),
				SampleTimeOf(m_Progress), clipCrossings, RootMotionMath::c_MaxLoops);
			result.RootMotionDelta.Translation = glm::vec3(travel.Translation.x, 0.0f, travel.Translation.z);
			result.RootMotionDelta.Rotation = glm::angleAxis(travel.Yaw, glm::vec3(0.0f, 1.0f, 0.0f));
		}

		SampleTask task;
		task.Clip = m_Clip;
		task.Binding = &m_Binding;
		task.RootMotion = rootMotion;
		task.Time = SampleTimeOf(m_Progress);
		result.Task = context.Tasks->Register(GetNodeIndex(), task);
		return result;
	}

	void ClipNode::SampleNodeEvents(GraphContext& context, int64_t crossings, bool backwards, PoseNodeResult& result)
	{
		if (!context.Events)
			return;
		SampledEventBuffer& events = *context.Events;
		const uint32_t first = events.GetCount();

		// The update's range in the clip's fractions (a reversed playhead runs from the end, as Esoterica's).
		const float from = m_PlayInReverse ? 1.0f - m_PreviousTime : m_PreviousTime;
		const float to = m_PlayInReverse ? 1.0f - m_CurrentTime : m_CurrentTime;
		if (crossings != 0)
		{
			// Across the loop boundary: to the clip's end and from its start, in the order the playhead passes them; a long
			// duration event can be sampled on both sides, and is kept once (its later sample).
			if (backwards)
			{
				SampleEvents(context, GetNodeIndex(), *m_Source, 0.0f, from, true);
				SampleEvents(context, GetNodeIndex(), *m_Source, to, 1.0f, true);
			}
			else
			{
				SampleEvents(context, GetNodeIndex(), *m_Source, from, 1.0f, false);
				SampleEvents(context, GetNodeIndex(), *m_Source, 0.0f, to, false);
			}
			for (uint32_t later = events.GetCount(); later-- > first;)
			{
				for (uint32_t earlier = first; earlier < later; earlier++)
				{
					if (IsSameSourceEvent(events.GetEvents()[earlier], events.GetEvents()[later]))
					{
						events.Erase(earlier);
						break;
					}
				}
			}
		}
		else
		{
			SampleEvents(context, GetNodeIndex(), *m_Source, std::min(from, to), std::max(from, to), backwards);
		}

		const bool active = context.Branch == BranchState::Active;
		const std::vector<AnimationPropertyValues>* items = c_GraphEventsList < GetDefinition().Lists.size() ? &GetDefinition().Lists[c_GraphEventsList] : nullptr;
		for (size_t index = 0; index < m_GraphEventIDs.size(); index++)
		{
			SampledEvent event;
			event.ID = m_GraphEventIDs[index];
			event.Name = items && index < items->size() ? std::string_view((*items)[index].GetString(0)) : std::string_view();
			event.SourceNode = GetNodeIndex();
			event.IsGraphEvent = true;
			event.GraphType = GraphEventType::Generic;
			event.IsFromActiveBranch = active;
			events.Add(event);
		}
		result.Events.End = static_cast<uint16_t>(events.GetCount());
	}

	void ClipNode::SampleEvents(GraphContext& context, GraphNodeIndex node, const AnimationClipSource& source, float from, float to, bool playInReverse)
	{
		if (!context.Events || !(from <= to))
			return;
		// Esoterica includes events at the clip's end whenever To is 1; a clip held there would repeat them every update.
		AnimationClipEventQuery query = AnimationClipEventQuery::ForStretch(from, to, playInReverse);
		query.Node = node;
		query.IsFromActiveBranch = context.Branch == BranchState::Active;
		source.SampleEvents(query, *context.Events);
	}

	void RegisterClipNode(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<ClipNode>(ClipNode::c_TypeName, "Pose", GraphValueType::Pose,
			"Plays a clip: its pose at the playhead, the root's motion and the clip's events. Times match a version 1 controller's state "
			"playing the clip exactly; a negative Speed plays backwards");
		descriptor.Inputs = {
			{ "PlayInReverse", GraphValueType::Bool, false, "While true the clip plays from its end towards its start (unsynchronized updates)" },
			{ "ResetTime", GraphValueType::Bool, false,
				"While true the clip restarts from its start (unsynchronized updates); a TriggerParameter linked here is consumed when it restarts the clip" }
		};
		descriptor.Properties.push_back(AnimationNodeProperty::Asset("Clip", AssetType::AnimationClip,
			"The clip to play: an imported clip, or a clip setup (.stclip) adding events, sync markers and its own loop and root motion options"));
		descriptor.Properties.push_back(AnimationNodeProperty::Bool("Loop", true,
			"Whether the clip starts over at its end (else it holds its last pose); a clip setup that does not loop holds it either way"));
		descriptor.Properties.push_back(AnimationNodeProperty::Bool("SampleRootMotion", true,
			"Whether the clip's root motion moves the animator (while it applies root motion); else the pose keeps it, as it does for a clip setup "
			"without root motion"));
		descriptor.Properties.push_back(AnimationNodeProperty::Float("Speed", 1.0f, -100.0f, 100.0f, "Playback rate (negative: backwards)"));
		descriptor.Properties.back().InactiveReason = [](const AnimationNodePropertyView& node)
		{
			return node.Get<float>("MatchGroundSpeed", 0.0f) > 0.0f ? std::string("MatchGroundSpeed sets the rate; Speed plays only a clip without steps") : std::string();
		};
		descriptor.Properties.push_back(AnimationNodeProperty::Int("StartSyncEventOffset", 0, -64, 64,
			"Which sync event of the clip counts as its first when it is synchronized with others"));
		descriptor.Properties.push_back(AnimationNodeProperty::Float("MatchGroundSpeed", 0.0f, 0.0f, 100.0f,
			"Metres per second the feet should cover: the clip plays as fast as that takes for its own stride and the character's size, instead of at "
			"Speed. 0: off"));
		AnimationNodeListDescriptor graphEvents;
		graphEvents.Name = "GraphEvents";
		graphEvents.Description = "Graph events the node emits every update it plays";
		graphEvents.Fields.push_back(AnimationNodeProperty::EventID("EventID", "The event's id"));
		descriptor.Lists.push_back(std::move(graphEvents));
		descriptor.MaxTasksPerUpdate = 1;
		std::string error;
		const bool registered = registry.Register(std::move(descriptor), &error);
		ST_CORE_VERIFY(registered, "{}", error);
		// Clip setups (.stclip) are clip sources too: every property asking for a clip may name one.
		const bool accepted = registry.AcceptAssetType(AssetType::AnimationClip, AssetType::AnimationClipSetup, &error);
		ST_CORE_VERIFY(accepted, "{}", error);
	}

}
