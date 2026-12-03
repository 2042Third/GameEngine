#include "Animation/RuntimeGraphTestNodes.h"

#include "Strata/Animation/AnimationBlender.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationGraphNodes.h"
#include "Strata/Animation/Graph/BlendTasks.h"
#include "Strata/Animation/Graph/PoseNodeResults.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <string>

namespace Strata::Tests
{

	namespace
	{

		// Passes its input through, holding (and never using) four cached poses: fills a definition's bound.
		class TestHoardNode : public PoseNode
		{
		public:
			explicit TestHoardNode(const AnimationNodeInstantiation& instantiation)
				: PoseNode(instantiation), m_Input(instantiation.GetInput<PoseNode>(0))
			{
			}

			const SyncTrack& GetSyncTrack() const override { return m_Input->GetSyncTrack(); }
			PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange) override
			{
				MarkNodeActive(context);
				return m_Input->Update(context, updateRange);
			}
		protected:
			void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override
			{
				PoseNode::InitializePoseInternal(context, initialTime);
				m_Input->Initialize(context, initialTime);
				for (CachedPoseID& cache : m_Caches)
					cache = context.CachedPoses->Create();
			}
			void ShutdownInternal(GraphContext& context) override
			{
				for (CachedPoseID& cache : m_Caches)
				{
					context.CachedPoses->Destroy(cache);
					cache = c_NoCachedPose;
				}
				m_Input->Shutdown(context);
				PoseNode::ShutdownInternal(context);
			}
		private:
			PoseNode* m_Input = nullptr;
			std::array<CachedPoseID, 4> m_Caches { c_NoCachedPose, c_NoCachedPose, c_NoCachedPose, c_NoCachedPose };
		};

		class TestResultBlendNode : public PoseNode
		{
		public:
			explicit TestResultBlendNode(const AnimationNodeInstantiation& instantiation)
				: PoseNode(instantiation), m_Source(instantiation.GetInput<PoseNode>(0)), m_Target(instantiation.GetInput<PoseNode>(1)),
				  m_WeightInput(instantiation.GetInput<FloatValueNode>(2)), m_Weight(instantiation.Node.GetFloat(0)),
				  m_Mode(static_cast<RootMotionBlendMode>(instantiation.Node.GetInt(1))), m_SourceLeaving(instantiation.Node.GetBool(2))
			{
			}

			const SyncTrack& GetSyncTrack() const override { return m_Target->GetSyncTrack(); }
			PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange*) override
			{
				MarkNodeActive(context);
				const float weight = m_WeightInput ? m_WeightInput->GetValue<float>(context) : m_Weight;
				// A branch being left updates as inactive (its clips sample inactive events) and its events are marked so.
				const BranchState branch = context.Branch;
				if (m_SourceLeaving)
					context.Branch = BranchState::Inactive;
				const PoseNodeResult source = m_Source->Update(context);
				context.Branch = branch;
				if (m_SourceLeaving && context.Events)
					context.Events->MarkInactiveBranch(source.Events);
				const PoseNodeResult target = m_Target->Update(context);
				const PoseTaskIndex task = context.Tasks->Register(GetNodeIndex(), BlendTask::Make(weight), { source.Task, target.Task });
				return PoseNodeResults::Blend(context, source, target, weight, m_Mode, task);
			}
		protected:
			void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override
			{
				PoseNode::InitializePoseInternal(context, initialTime);
				m_Source->Initialize(context, initialTime);
				m_Target->Initialize(context, initialTime);
				if (m_WeightInput)
					m_WeightInput->Initialize(context);
			}
			void ShutdownInternal(GraphContext& context) override
			{
				if (m_WeightInput)
					m_WeightInput->Shutdown(context);
				m_Target->Shutdown(context);
				m_Source->Shutdown(context);
				PoseNode::ShutdownInternal(context);
			}
		private:
			PoseNode* m_Source = nullptr;
			PoseNode* m_Target = nullptr;
			FloatValueNode* m_WeightInput = nullptr;
			float m_Weight = 0.0f;
			RootMotionBlendMode m_Mode = RootMotionBlendMode::Blend;
			bool m_SourceLeaving = false;
		};

		void RegisterOrFail(AnimationNodeRegistry& registry, AnimationNodeDescriptor descriptor)
		{
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			REQUIRE_MESSAGE(registered, error);
		}

	}

	RuntimeTestClipSource::RuntimeTestClipSource(Ref<AnimationClip> clip, std::vector<Event> events)
		: m_Clip(std::move(clip)), m_Events(std::move(events))
	{
		std::sort(m_Events.begin(), m_Events.end(), [](const Event& a, const Event& b) { return a.Start < b.Start; });
	}

	void RuntimeTestClipSource::SampleEvents(const AnimationClipEventQuery& query, SampledEventBuffer& events) const
	{
		for (size_t index = 0; index < m_Events.size(); index++)
		{
			const Event& event = m_Events[index];
			if (event.Start > query.To)
				break;
			const float end = event.Start + event.Duration;
			if (!(query.From <= end && event.Start <= query.To))
				continue;
			// Where the playhead is (the range's start when it plays backwards) only with the trailing edge.
			if (!query.IncludeTrailingEdge && event.Start == (query.PlayInReverse ? query.From : query.To))
				continue;
			SampledEvent sampled;
			sampled.ID = MakeAnimationID(event.Name);
			sampled.Name = event.Name;
			sampled.SourceEvent = static_cast<uint32_t>(index);
			sampled.SourceNode = query.Node;
			sampled.IsFromActiveBranch = query.IsFromActiveBranch;
			if (event.Duration > 0.0f)
			{
				sampled.PercentageThrough = std::clamp((query.To - event.Start) / event.Duration, 0.0f, 1.0f);
				if (query.PlayInReverse)
					sampled.PercentageThrough = 1.0f - sampled.PercentageThrough;
				sampled.Duration = m_Clip->GetDuration() * event.Duration;
			}
			events.Add(sampled);
		}
	}

	TestValueRecorderNode::TestValueRecorderNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation), m_Input(instantiation.GetInput<PoseNode>(0)), m_Float(instantiation.GetInput<FloatValueNode>(1)),
		  m_Bool(instantiation.GetInput<BoolValueNode>(2)), m_ID(instantiation.GetInput<IDValueNode>(3)), m_Vector(instantiation.GetInput<VectorValueNode>(4))
	{
	}

	void TestValueRecorderNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		if (m_Input)
			m_Input->Initialize(context, initialTime);
		for (ValueNode* value : { static_cast<ValueNode*>(m_Float), static_cast<ValueNode*>(m_Bool), static_cast<ValueNode*>(m_ID), static_cast<ValueNode*>(m_Vector) })
		{
			if (value)
				value->Initialize(context);
		}
	}

	void TestValueRecorderNode::ShutdownInternal(GraphContext& context)
	{
		for (ValueNode* value : { static_cast<ValueNode*>(m_Float), static_cast<ValueNode*>(m_Bool), static_cast<ValueNode*>(m_ID), static_cast<ValueNode*>(m_Vector) })
		{
			if (value)
				value->Shutdown(context);
		}
		if (m_Input)
			m_Input->Shutdown(context);
		PoseNode::ShutdownInternal(context);
	}

	PoseNodeResult TestValueRecorderNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		MarkNodeActive(context);
		m_Values = Values();
		if (m_Float)
			m_Values.Float = m_Float->GetValue<float>(context);
		if (m_Bool)
			m_Values.Bool = m_Bool->GetValue<bool>(context);
		if (m_ID)
			m_Values.ID = m_ID->GetValue<AnimationID>(context);
		if (m_Vector)
			m_Values.Vector = m_Vector->GetValue<glm::vec3>(context);
		if (m_Input)
			return m_Input->Update(context, updateRange);
		PoseNodeResult result;
		result.Events = context.GetEmptySampledEventRange();
		return result;
	}

	TestFreezeNode::TestFreezeNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation), m_Input(instantiation.GetInput<PoseNode>(0)), m_Freeze(instantiation.GetInput<BoolValueNode>(1))
	{
	}

	void TestFreezeNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Input->Initialize(context, initialTime);
		m_Freeze->Initialize(context);
		m_Cache = context.CachedPoses ? context.CachedPoses->Create() : c_NoCachedPose;
	}

	void TestFreezeNode::ShutdownInternal(GraphContext& context)
	{
		if (context.CachedPoses)
			context.CachedPoses->Destroy(m_Cache);
		m_Cache = c_NoCachedPose;
		m_Freeze->Shutdown(context);
		m_Input->Shutdown(context);
		PoseNode::ShutdownInternal(context);
	}

	PoseNodeResult TestFreezeNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		MarkNodeActive(context);
		if (m_Freeze->GetValue<bool>(context))
		{
			PoseNodeResult result;
			result.Events = context.GetEmptySampledEventRange();
			result.Task = context.Tasks->Register(GetNodeIndex(), CachedPoseReadTask { m_Cache });
			return result;
		}
		PoseNodeResult result = m_Input->Update(context, updateRange);
		if (result.HasRegisteredTasks())
			result.Task = context.Tasks->Register(GetNodeIndex(), CachedPoseWriteTask { m_Cache }, { result.Task });
		return result;
	}

	AnimationNodeRegistry& GetRuntimeTestNodeRegistry()
	{
		static AnimationNodeRegistry s_Registry;
		static const bool s_Filled = []()
		{
			RegisterAnimationGraphNodes(s_Registry);

			AnimationNodeDescriptor recorder = MakeAnimationNodeDescriptor<TestValueRecorderNode>("Test.ValueRecorder", "Test", GraphValueType::Pose, "Reads values");
			recorder.Inputs = { { "Input", GraphValueType::Pose, false, "" }, { "Float", GraphValueType::Float, false, "" }, { "Bool", GraphValueType::Bool, false, "" },
				{ "ID", GraphValueType::ID, false, "" }, { "Vector", GraphValueType::Vector, false, "" } };
			RegisterOrFail(s_Registry, std::move(recorder));

			AnimationNodeDescriptor freeze = MakeAnimationNodeDescriptor<TestFreezeNode>("Test.Freeze", "Test", GraphValueType::Pose, "Freezes its input's pose");
			freeze.Inputs = { { "Input", GraphValueType::Pose, true, "" }, { "Freeze", GraphValueType::Bool, true, "" } };
			freeze.MaxTasksPerUpdate = 1;
			freeze.MaxCachedPoses = 1;
			RegisterOrFail(s_Registry, std::move(freeze));

			AnimationNodeDescriptor hoard = MakeAnimationNodeDescriptor<TestHoardNode>("Test.Hoard", "Test", GraphValueType::Pose, "Holds four cached poses");
			hoard.Inputs = { { "Input", GraphValueType::Pose, true, "" } };
			hoard.MaxCachedPoses = 4;
			RegisterOrFail(s_Registry, std::move(hoard));

			AnimationNodeDescriptor blend = MakeAnimationNodeDescriptor<TestResultBlendNode>("Test.ResultBlend", "Test", GraphValueType::Pose, "Blends two results");
			blend.Inputs = { { "Source", GraphValueType::Pose, true, "" }, { "Target", GraphValueType::Pose, true, "" }, { "Weight", GraphValueType::Float, false, "" } };
			blend.Properties.push_back(AnimationNodeProperty::Float("Weight", 0.5f, 0.0f, 1.0f, "The target's share"));
			blend.Properties.push_back(AnimationNodeProperty::Enum("RootMotion", { "Blend", "Additive", "IgnoreSource", "IgnoreTarget" }, 0, "How deltas combine"));
			blend.Properties.push_back(AnimationNodeProperty::Bool("SourceLeaving", false, "Whether the source is a branch being left"));
			blend.MaxTasksPerUpdate = 1;
			RegisterOrFail(s_Registry, std::move(blend));

			std::string error;
			const bool accepted = s_Registry.AcceptAssetType(AssetType::AnimationClip, c_RuntimeTestClipSourceType, &error);
			REQUIRE_MESSAGE(accepted, error);
			s_Registry.Freeze();
			return true;
		}();
		// Filled once, on first use.
		(void)s_Filled;
		return s_Registry;
	}

}
