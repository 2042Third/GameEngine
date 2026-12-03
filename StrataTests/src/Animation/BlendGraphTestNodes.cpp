#include "Animation/BlendGraphTestNodes.h"

#include "Animation/CoreGraphTestNodes.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationGraphNodes.h"
#include "Strata/Animation/Graph/GraphContext.h"
#include "Strata/Animation/Graph/PoseTask.h"
#include "Strata/Animation/Graph/SampledEvents.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>

namespace Strata::Tests
{

	namespace
	{

		struct BlendTestPoseTask
		{
			static constexpr const char* c_Name = "TestBlends.Pose";
			static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;

			int32_t Variant = 0;

			static bool Execute(const BlendTestPoseTask& task, PoseTaskExecution& execution)
			{
				PoseBuffer* buffer = execution.GetNewPoseBuffer();
				if (!buffer)
					return false;
				const std::vector<JointPose> pose = GetFixedPose(task.Variant);
				if (pose.size() != buffer->Joints.size())
					return false;
				std::copy(pose.begin(), pose.end(), buffer->Joints.begin());
				buffer->State = task.Variant == 2 ? PoseState::Additive : PoseState::Pose;
				return true;
			}
		};

		SyncTrack MakeMarkerTrack(int32_t markers)
		{
			if (markers <= 0)
				return SyncTrack();
			std::vector<SyncTrack::EventMarker> list;
			for (int32_t marker = 0; marker < markers; marker++)
				list.push_back(SyncTrack::EventMarker { static_cast<float>(marker) / static_cast<float>(markers), MakeAnimationID(marker % 2 == 0 ? "L" : "R") });
			return SyncTrack::FromMarkers(list);
		}

		class BlendTestPoseNode : public PoseNode
		{
		public:
			explicit BlendTestPoseNode(const AnimationNodeInstantiation& instantiation)
				: PoseNode(instantiation), m_Variant(instantiation.Node.GetInt(0)), m_Seconds(instantiation.Node.GetFloat(1)),
				  m_SyncTrack(MakeMarkerTrack(instantiation.Node.GetInt(2))), m_EventName(instantiation.Node.GetString(3)), m_Move(instantiation.Node.GetFloat(4)),
				  m_Probe(instantiation.Node.GetBool(5))
			{
			}

			const SyncTrack& GetSyncTrack() const override { return m_SyncTrack; }
			PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange) override
			{
				MarkNodeActive(context);
				if (updateRange)
				{
					m_PreviousTime = m_SyncTrack.GetPercentageThrough(updateRange->StartTime);
					m_CurrentTime = m_SyncTrack.GetPercentageThrough(updateRange->EndTime);
				}
				else
				{
					m_PreviousTime = m_CurrentTime;
					const float next = m_CurrentTime + context.DeltaTime / m_Seconds;
					m_CurrentTime = next - std::floor(next);
				}
				PoseNodeResult result;
				result.Events = context.GetEmptySampledEventRange();
				if (m_Variant >= 0)
					result.Task = context.Tasks->Register(GetNodeIndex(), BlendTestPoseTask { m_Variant });
				result.RootMotionDelta.Translation = glm::vec3(m_Move, 0.0f, 0.0f);
				if (m_Probe)
					context.RequestProbe(GraphProbeRequest { glm::vec3(0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 1.0f, 0xFFFFFFFFu, GetNodeIndex() });
				if (!m_EventName.empty() && context.Events)
				{
					SampledEvent event;
					event.ID = MakeAnimationID(m_EventName);
					event.Name = m_EventName;
					event.IsGraphEvent = true;
					event.SourceNode = GetNodeIndex();
					if (context.Events->Add(event))
						result.Events.End++;
				}
				return result;
			}
		protected:
			void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override
			{
				PoseNode::InitializePoseInternal(context, initialTime);
				m_Duration = m_Seconds;
				m_PreviousTime = m_SyncTrack.GetPercentageThrough(initialTime);
				m_CurrentTime = m_PreviousTime;
			}
		private:
			int32_t m_Variant = 0;
			float m_Seconds = 1.0f;
			SyncTrack m_SyncTrack;
			std::string m_EventName;
			float m_Move = 0.0f;
			bool m_Probe = false;
		};

		// Plays its entry state; in a layer it multiplies the state's LayerWeight result into the layer's weight and combines
		// the node's Mask with the layer's mask, as a state machine's states do (A2's StateMachineState::UpdateLayerContext).
		class BlendTestLayerMachineNode : public PoseNode
		{
		public:
			explicit BlendTestLayerMachineNode(const AnimationNodeInstantiation& instantiation)
				: PoseNode(instantiation), m_Mask(instantiation.Node.GetReference(0))
			{
				const AnimationStateMachineDefinition& machine = instantiation.Graph.GetStateMachines()[static_cast<size_t>(instantiation.Node.StateMachine)];
				const AnimationStateDefinition& entry = machine.States[machine.EntryState];
				m_Entry = instantiation.GetNode<PoseNode>(entry.Results[0]);
				if (entry.Results.size() > 1 && entry.Results[1] != c_NoGraphNode)
					m_Weight = instantiation.GetNode<FloatValueNode>(entry.Results[1]);
			}
			const SyncTrack& GetSyncTrack() const override { return m_Entry->GetSyncTrack(); }
			PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override
			{
				MarkNodeActive(context);
				if (context.Layer)
				{
					if (m_Weight)
						context.Layer->LayerWeight *= m_Weight->GetValue<float>(context);
					if (m_Mask >= 0)
					{
						const BoneMaskTaskList mask(BoneMaskTask::MakeMask(static_cast<uint8_t>(m_Mask)));
						if (context.Layer->LayerMaskTaskList.HasTasks())
							CHECK(context.Layer->LayerMaskTaskList.CombineWith(mask));
						else
							context.Layer->LayerMaskTaskList.CopyFrom(mask);
					}
				}
				const PoseNodeResult result = m_Entry->Update(context, updateRange);
				m_Duration = m_Entry->GetDuration();
				m_PreviousTime = m_Entry->GetPreviousTime();
				m_CurrentTime = m_Entry->GetCurrentTime();
				return result;
			}
		protected:
			void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override
			{
				PoseNode::InitializePoseInternal(context, initialTime);
				m_Entry->Initialize(context, initialTime);
				if (m_Weight)
					m_Weight->Initialize(context);
				m_Duration = m_Entry->GetDuration();
			}
			void ShutdownInternal(GraphContext& context) override
			{
				if (m_Weight)
					m_Weight->Shutdown(context);
				m_Entry->Shutdown(context);
				PoseNode::ShutdownInternal(context);
			}
		private:
			PoseNode* m_Entry = nullptr;
			FloatValueNode* m_Weight = nullptr;
			int32_t m_Mask = -1;
		};

		void RegisterOrFail(AnimationNodeRegistry& registry, AnimationNodeDescriptor descriptor)
		{
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			REQUIRE_MESSAGE(registered, error);
		}

	}

	TestSyncClipSource::TestSyncClipSource(Ref<AnimationClip> clip, std::vector<SyncTrack::EventMarker> markers, std::vector<Event> events)
		: m_Clip(std::move(clip)), m_SyncTrack(SyncTrack::FromMarkers(markers)), m_Events(std::move(events))
	{
	}

	AssetType TestSyncClipSource::GetType() const
	{
		return c_TestClipSourceType;
	}

	void TestSyncClipSource::SampleEvents(const AnimationClipEventQuery& query, SampledEventBuffer& events) const
	{
		for (size_t index = 0; index < m_Events.size(); index++)
		{
			const Event& event = m_Events[index];
			// From where the playhead was (included) to where it is (excluded unless the trailing edge counts), as the clip
			// source contract says: backwards the playhead runs from To to From.
			const float is = query.PlayInReverse ? query.From : query.To;
			const bool inside = event.Time >= query.From && event.Time <= query.To && (event.Time != is || query.IncludeTrailingEdge);
			if (!inside)
				continue;
			SampledEvent sampled;
			sampled.ID = MakeAnimationID(event.Name);
			sampled.Name = event.Name;
			sampled.SourceEvent = static_cast<uint32_t>(index);
			sampled.SourceNode = query.Node;
			sampled.IsFromActiveBranch = query.IsFromActiveBranch;
			events.Add(sampled);
		}
	}

	TestMaskSinkNode::TestMaskSinkNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation), m_Input(instantiation.GetInput<PoseNode>(0)), m_Mask(instantiation.GetInput<BoneMaskValueNode>(1))
	{
	}

	void TestMaskSinkNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Input->Initialize(context, initialTime);
		m_Mask->Initialize(context);
		m_Duration = m_Input->GetDuration();
	}

	void TestMaskSinkNode::ShutdownInternal(GraphContext& context)
	{
		m_Mask->Shutdown(context);
		m_Input->Shutdown(context);
		PoseNode::ShutdownInternal(context);
	}

	PoseNodeResult TestMaskSinkNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		MarkNodeActive(context);
		const BoneMaskTaskList* list = m_Mask->GetValue<const BoneMaskTaskList*>(context);
		m_List = list ? *list : BoneMaskTaskList();
		const PoseNodeResult result = m_Input->Update(context, updateRange);
		m_Duration = m_Input->GetDuration();
		m_PreviousTime = m_Input->GetPreviousTime();
		m_CurrentTime = m_Input->GetCurrentTime();
		return result;
	}

	AnimationNodeRegistry& GetBlendTestNodeRegistry()
	{
		static AnimationNodeRegistry s_Registry;
		static const bool s_Filled = []()
		{
			RegisterAnimationGraphNodes(s_Registry);

			AnimationNodeDescriptor pose = MakeAnimationNodeDescriptor<BlendTestPoseNode>("TestBlends.Pose", "Test/Pose", GraphValueType::Pose, "A pose by hand, with time");
			pose.Properties.push_back(AnimationNodeProperty::Int("Variant", 0, -1, 2, "0 and 1: full poses, 2: additive, -1: no task"));
			pose.Properties.push_back(AnimationNodeProperty::Float("Duration", 1.0f, 0.01f, 100.0f, "Seconds"));
			pose.Properties.push_back(AnimationNodeProperty::Int("Markers", 0, 0, 8, "Evenly spaced sync markers (0: the default track)"));
			pose.Properties.push_back(AnimationNodeProperty::EventID("Event", "A graph event every update"));
			pose.Properties.push_back(AnimationNodeProperty::Float("Move", 0.0f, -100.0f, 100.0f, "Root motion along +X per update"));
			pose.Properties.push_back(AnimationNodeProperty::Bool("Probe", false, "Requests a probe every update"));
			pose.MaxTasksPerUpdate = 1;
			pose.MaxProbesPerUpdate = 1;
			RegisterOrFail(s_Registry, std::move(pose));

			AnimationNodeDescriptor machine = MakeAnimationNodeDescriptor<BlendTestLayerMachineNode>("TestBlends.LayerMachine", "Test/Pose", GraphValueType::Pose,
				"Plays its entry state and multiplies its weight and mask into the layer's");
			machine.IsStateMachine = true;
			machine.Properties.push_back(AnimationNodeProperty::BoneMask("Mask", true, "The layer's mask"));
			machine.StateResults = { { "Pose", GraphValueType::Pose, true, "" }, { "LayerWeight", GraphValueType::Float, false, "" } };
			machine.TransitionResults = { { "Condition", GraphValueType::Bool, true, "" } };
			RegisterOrFail(s_Registry, std::move(machine));

			AnimationNodeDescriptor sink = MakeAnimationNodeDescriptor<TestMaskSinkNode>("TestBlends.MaskSink", "Test/Pose", GraphValueType::Pose, "Reads a mask");
			sink.Inputs = { { "Input", GraphValueType::Pose, true, "" }, { "Mask", GraphValueType::BoneMask, true, "" } };
			RegisterOrFail(s_Registry, std::move(sink));

			std::string error;
			const bool accepted = s_Registry.AcceptAssetType(AssetType::AnimationClip, c_TestClipSourceType, &error);
			REQUIRE_MESSAGE(accepted, error);
			s_Registry.Freeze();
			return true;
		}();
		// Filled once, on first use.
		(void)s_Filled;
		return s_Registry;
	}

}
