#include "Animation/CoreGraphTestNodes.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationGraphNodes.h"
#include "Strata/Animation/Graph/BlendTasks.h"
#include "Strata/Animation/Graph/PoseTask.h"

#include <doctest/doctest.h>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <string>

namespace Strata::Tests
{

	namespace
	{

		glm::quat Turn(float degrees, const glm::vec3& axis)
		{
			return glm::angleAxis(glm::radians(degrees), axis);
		}

		struct FixedPoseTask
		{
			static constexpr const char* c_Name = "Test.FixedPose";
			static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;

			int32_t Variant = 0;

			static bool Execute(const FixedPoseTask& task, PoseTaskExecution& execution)
			{
				PoseBuffer* buffer = execution.GetNewPoseBuffer();
				if (!buffer)
					return false;
				// Variant 3 leaves the new buffer without a pose (Unset).
				if (task.Variant == 3)
					return true;
				const std::vector<JointPose> pose = GetFixedPose(task.Variant);
				if (pose.size() != buffer->Joints.size())
					return false;
				std::copy(pose.begin(), pose.end(), buffer->Joints.begin());
				buffer->State = task.Variant == 2 ? PoseState::Additive : PoseState::Pose;
				return true;
			}
		};

		class TestFixedPoseNode : public PoseNode
		{
		public:
			explicit TestFixedPoseNode(const AnimationNodeInstantiation& instantiation)
				: PoseNode(instantiation), m_Variant(instantiation.Node.GetInt(0))
			{
			}

			const SyncTrack& GetSyncTrack() const override { return SyncTrack::GetDefault(); }
			PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange*) override
			{
				MarkNodeActive(context);
				PoseNodeResult result;
				result.Task = context.Tasks->Register(GetNodeIndex(), FixedPoseTask { m_Variant });
				result.Events = context.GetEmptySampledEventRange();
				return result;
			}
		private:
			int32_t m_Variant = 0;
		};

		class TestBlendDriverNode : public PoseNode
		{
		public:
			explicit TestBlendDriverNode(const AnimationNodeInstantiation& instantiation)
				: PoseNode(instantiation), m_Source(instantiation.GetInput<PoseNode>(0)), m_Target(instantiation.GetInput<PoseNode>(1)),
				  m_Mode(instantiation.Node.GetInt(0)), m_Weight(instantiation.Node.GetFloat(1))
			{
				const int32_t mask = instantiation.Node.GetInt(2);
				if (mask >= 0)
					m_Mask = BoneMaskTaskList(BoneMaskTask::MakeMask(static_cast<uint8_t>(mask)));
			}

			const SyncTrack& GetSyncTrack() const override { return SyncTrack::GetDefault(); }
			PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange*) override
			{
				MarkNodeActive(context);
				const PoseNodeResult source = m_Source->Update(context);
				const PoseNodeResult target = m_Target->Update(context);
				const BoneMaskTaskList* mask = m_Mask.HasTasks() ? &m_Mask : nullptr;
				PoseNodeResult result;
				result.Events = context.GetEmptySampledEventRange();
				switch (m_Mode)
				{
					case 0:
						result.Task = context.Tasks->Register(GetNodeIndex(), BlendTask::Make(m_Weight, mask), { source.Task, target.Task });
						break;
					case 1:
						result.Task = context.Tasks->Register(GetNodeIndex(), OverlayBlendTask::Make(m_Weight, mask), { source.Task, target.Task });
						break;
					case 2:
						result.Task = context.Tasks->Register(GetNodeIndex(), AdditiveBlendTask::Make(m_Weight, mask), { source.Task, target.Task });
						break;
					default:
						result.Task = context.Tasks->Register(GetNodeIndex(), ModelSpaceBlendTask::Make(m_Weight, mask), { source.Task, target.Task });
						break;
				}
				return result;
			}
		protected:
			void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override
			{
				PoseNode::InitializePoseInternal(context, initialTime);
				m_Source->Initialize(context, initialTime);
				m_Target->Initialize(context, initialTime);
			}
			void ShutdownInternal(GraphContext& context) override
			{
				m_Target->Shutdown(context);
				m_Source->Shutdown(context);
				PoseNode::ShutdownInternal(context);
			}
		private:
			PoseNode* m_Source = nullptr;
			PoseNode* m_Target = nullptr;
			int32_t m_Mode = 0;
			float m_Weight = 0.0f;
			BoneMaskTaskList m_Mask;
		};

		void RegisterOrFail(AnimationNodeRegistry& registry, AnimationNodeDescriptor descriptor)
		{
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			REQUIRE_MESSAGE(registered, error);
		}

	}

	std::vector<JointPose> GetFixedPose(int32_t variant)
	{
		const glm::vec3 x(1.0f, 0.0f, 0.0f);
		const glm::vec3 y(0.0f, 1.0f, 0.0f);
		const glm::vec3 z(0.0f, 0.0f, 1.0f);
		std::vector<JointPose> pose(3);
		switch (variant)
		{
			case 0:
				pose[0] = JointPose { glm::vec3(0.0f), Turn(0.0f, y), glm::vec3(1.0f) };
				pose[1] = JointPose { glm::vec3(0.0f, 1.0f, 0.0f), Turn(0.0f, z), glm::vec3(1.0f, 2.0f, 1.0f) };
				pose[2] = JointPose { glm::vec3(0.0f, 1.0f, 0.0f), Turn(0.0f, x), glm::vec3(1.0f) };
				break;
			case 1:
				pose[0] = JointPose { glm::vec3(2.0f, 0.0f, 0.0f), Turn(90.0f, y), glm::vec3(1.0f, 1.0f, 3.0f) };
				pose[1] = JointPose { glm::vec3(0.0f, 1.0f, 0.0f), Turn(90.0f, z), glm::vec3(3.0f, 2.0f, 1.0f) };
				pose[2] = JointPose { glm::vec3(0.0f, 2.0f, 0.0f), Turn(90.0f, x), glm::vec3(0.5f, 1.0f, 1.0f) };
				break;
			default:
				// The additive pose: the shoulder moves 1 along +X, the elbow turns a quarter about +Z and grows 1 along Y.
				pose[0] = JointPose { glm::vec3(1.0f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(0.0f) };
				pose[1] = JointPose { glm::vec3(0.0f), Turn(90.0f, z), glm::vec3(0.0f, 1.0f, 0.0f) };
				pose[2] = JointPose { glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(0.0f) };
				break;
		}
		return pose;
	}

	TestValueSinkNode::TestValueSinkNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation), m_Input(instantiation.GetInput<PoseNode>(0)), m_Float(instantiation.GetInput<FloatValueNode>(1)),
		  m_Bool(instantiation.GetInput<BoolValueNode>(2)), m_ID(instantiation.GetInput<IDValueNode>(3)), m_Vector(instantiation.GetInput<VectorValueNode>(4)),
		  m_Target(instantiation.GetInput<TargetValueNode>(5))
	{
	}

	void TestValueSinkNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Input->Initialize(context, initialTime);
		m_Duration = m_Input->GetDuration();
	}

	void TestValueSinkNode::ShutdownInternal(GraphContext& context)
	{
		m_Input->Shutdown(context);
		PoseNode::ShutdownInternal(context);
	}

	PoseNodeResult TestValueSinkNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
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
		if (m_Target)
			m_Values.Target = m_Target->GetValue<AnimationTarget>(context);
		return m_Input->Update(context, updateRange);
	}

	TestSyncDriverNode::TestSyncDriverNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation), m_Input(instantiation.GetInput<PoseNode>(0))
	{
	}

	void TestSyncDriverNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Input->Initialize(context, initialTime);
		m_Duration = m_Input->GetDuration();
	}

	void TestSyncDriverNode::ShutdownInternal(GraphContext& context)
	{
		m_Input->Shutdown(context);
		PoseNode::ShutdownInternal(context);
	}

	PoseNodeResult TestSyncDriverNode::Update(GraphContext& context, const SyncTrackTimeRange*)
	{
		MarkNodeActive(context);
		const PoseNodeResult result = m_Input->Update(context, m_Range ? &*m_Range : nullptr);
		m_PreviousTime = m_Input->GetPreviousTime();
		m_CurrentTime = m_Input->GetCurrentTime();
		return result;
	}

	AnimationNodeRegistry& GetCoreTestNodeRegistry()
	{
		static AnimationNodeRegistry s_Registry;
		static const bool s_Filled = []()
		{
			RegisterAnimationGraphNodes(s_Registry);

			AnimationNodeDescriptor fixed = MakeAnimationNodeDescriptor<TestFixedPoseNode>("Test.FixedPose", "Test/Pose", GraphValueType::Pose, "A pose by hand");
			fixed.Properties.push_back(AnimationNodeProperty::Int("Variant", 0, 0, 3, "0 and 1: full poses, 2: additive, 3: no pose"));
			fixed.MaxTasksPerUpdate = 1;
			RegisterOrFail(s_Registry, std::move(fixed));

			AnimationNodeDescriptor blend = MakeAnimationNodeDescriptor<TestBlendDriverNode>("Test.BlendDriver", "Test/Pose", GraphValueType::Pose, "Blends two poses");
			blend.Inputs = { { "Source", GraphValueType::Pose, true, "" }, { "Target", GraphValueType::Pose, true, "" } };
			blend.Properties.push_back(AnimationNodeProperty::Enum("Mode", { "Blend", "Overlay", "Additive", "ModelSpace" }, 0, "The task"));
			blend.Properties.push_back(AnimationNodeProperty::Float("Weight", 0.5f, -2.0f, 2.0f, "The target's share"));
			blend.Properties.push_back(AnimationNodeProperty::Int("Mask", -1, -1, 7, "The graph's bone mask (-1: none)"));
			blend.MaxTasksPerUpdate = 1;
			RegisterOrFail(s_Registry, std::move(blend));

			AnimationNodeDescriptor sync = MakeAnimationNodeDescriptor<TestSyncDriverNode>("Test.SyncDriver", "Test/Pose", GraphValueType::Pose, "Synchronizes its input");
			sync.Inputs = { { "Input", GraphValueType::Pose, true, "" } };
			RegisterOrFail(s_Registry, std::move(sync));

			AnimationNodeDescriptor sink = MakeAnimationNodeDescriptor<TestValueSinkNode>("Test.ValueSink", "Test/Pose", GraphValueType::Pose, "Reads values");
			sink.Inputs = { { "Input", GraphValueType::Pose, true, "" }, { "Float", GraphValueType::Float, false, "" }, { "Bool", GraphValueType::Bool, false, "" },
				{ "ID", GraphValueType::ID, false, "" }, { "Vector", GraphValueType::Vector, false, "" }, { "Target", GraphValueType::Target, false, "" } };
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
