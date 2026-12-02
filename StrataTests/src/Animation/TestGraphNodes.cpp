#include "Animation/TestGraphNodes.h"

#include "Strata/Animation/Graph/AnimationGraphBinding.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationGraphNodes.h"
#include "Strata/Animation/Graph/ReferencePoseNode.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace Strata::Tests
{

	namespace
	{

		class TestAddNode : public FloatValueNode
		{
		public:
			explicit TestAddNode(const AnimationNodeInstantiation& instantiation)
				: FloatValueNode(instantiation), m_A(instantiation.GetInput<FloatValueNode>(0)), m_B(instantiation.GetInput<FloatValueNode>(1))
			{
			}
		protected:
			void InitializeInternal(GraphContext& context) override
			{
				FloatValueNode::InitializeInternal(context);
				m_A->Initialize(context);
				if (m_B)
					m_B->Initialize(context);
			}
			void ShutdownInternal(GraphContext& context) override
			{
				m_A->Shutdown(context);
				if (m_B)
					m_B->Shutdown(context);
				FloatValueNode::ShutdownInternal(context);
			}
			void GetValueInternal(GraphContext& context, void* outValue) override
			{
				if (!WasUpdated(context))
				{
					MarkNodeActive(context);
					m_Sum = m_A->GetValue<float>(context) + (m_B ? m_B->GetValue<float>(context) : 0.0f);
				}
				*static_cast<float*>(outValue) = m_Sum;
			}
		private:
			FloatValueNode* m_A = nullptr;
			FloatValueNode* m_B = nullptr;
			float m_Sum = 0.0f;
		};

		class TestBoolNode : public BoolValueNode
		{
		public:
			explicit TestBoolNode(const AnimationNodeInstantiation& instantiation)
				: BoolValueNode(instantiation), m_Value(instantiation.Node.GetBool(0))
			{
			}
		protected:
			void GetValueInternal(GraphContext& context, void* outValue) override
			{
				MarkNodeActive(context);
				*static_cast<bool*>(outValue) = m_Value;
			}
		private:
			bool m_Value = false;
		};

		// Moves a joint (0 by default) of its dependency's pose along +X.
		struct TestOffsetTask
		{
			static constexpr const char* c_Name = "Test.Offset";
			static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;
			float Distance = 0.0f;
			JointIndex Joint = 0;

			static bool Execute(const TestOffsetTask& task, PoseTaskExecution& execution)
			{
				PoseBuffer* buffer = execution.TransferDependencyPoseBuffer(0);
				if (!buffer || task.Joint >= buffer->Joints.size())
					return false;
				buffer->Joints[task.Joint].Translation.x += task.Distance;
				buffer->State = PoseState::Pose;
				return true;
			}
		};

		class TestOffsetNode : public PoseNode
		{
		public:
			explicit TestOffsetNode(const AnimationNodeInstantiation& instantiation)
				: PoseNode(instantiation), m_Input(instantiation.GetInput<PoseNode>(0)), m_Amount(instantiation.GetInput<FloatValueNode>(1)),
				m_Enabled(instantiation.Node.GetBool(0)), m_Distance(instantiation.Node.GetFloat(1)), m_Joint(instantiation.GetJoint(2))
			{
			}
			const SyncTrack& GetSyncTrack() const override { return m_Input->GetSyncTrack(); }
			PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override
			{
				MarkNodeActive(context);
				PoseNodeResult result = m_Input->Update(context, updateRange);
				m_Duration = m_Input->GetDuration();
				m_PreviousTime = m_Input->GetPreviousTime();
				m_CurrentTime = m_Input->GetCurrentTime();
				if (!m_Enabled || !result.HasRegisteredTasks())
					return result;
				const float distance = m_Amount ? m_Amount->GetValue<float>(context) : m_Distance;
				result.Task = context.Tasks->Register(GetNodeIndex(), TestOffsetTask { distance, m_Joint == c_NoJoint ? JointIndex(0) : m_Joint }, { result.Task });
				return result;
			}
		protected:
			void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override
			{
				PoseNode::InitializePoseInternal(context, initialTime);
				m_Input->Initialize(context, initialTime);
				if (m_Amount)
					m_Amount->Initialize(context);
			}
			void ShutdownInternal(GraphContext& context) override
			{
				m_Input->Shutdown(context);
				if (m_Amount)
					m_Amount->Shutdown(context);
				PoseNode::ShutdownInternal(context);
			}
		private:
			PoseNode* m_Input = nullptr;
			FloatValueNode* m_Amount = nullptr;
			bool m_Enabled = true;
			float m_Distance = 0.0f;
			JointIndex m_Joint = c_NoJoint;
		};

		// Averages the translations of its dependencies' poses (the first one's buffer becomes the result).
		struct TestBlendTask
		{
			static constexpr const char* c_Name = "Test.Blend";
			static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;

			static bool Execute(const TestBlendTask&, PoseTaskExecution& execution)
			{
				const uint32_t count = execution.GetDependencyCount();
				PoseBuffer* result = execution.TransferDependencyPoseBuffer(0);
				if (!result)
					return false;
				for (uint32_t dependency = 1; dependency < count; dependency++)
				{
					const PoseBuffer* source = execution.AccessDependencyPoseBuffer(dependency);
					if (!source || source->Joints.size() != result->Joints.size())
						return false;
					for (size_t joint = 0; joint < result->Joints.size(); joint++)
						result->Joints[joint].Translation += source->Joints[joint].Translation;
					execution.ReleaseDependencyPoseBuffer(dependency);
				}
				for (JointPose& joint : result->Joints)
					joint.Translation /= static_cast<float>(count);
				result->State = PoseState::Pose;
				return true;
			}
		};

		class TestBlendNode : public PoseNode
		{
		public:
			explicit TestBlendNode(const AnimationNodeInstantiation& instantiation)
				: PoseNode(instantiation)
			{
				for (uint32_t pin = 0; pin < instantiation.Node.DynamicInputCount; pin++)
					m_Sources[m_SourceCount++] = instantiation.GetInput<PoseNode>(pin);
			}
			const SyncTrack& GetSyncTrack() const override { return m_Sources[0]->GetSyncTrack(); }
			PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override
			{
				MarkNodeActive(context);
				std::array<PoseTaskIndex, 4> tasks {};
				PoseNodeResult result;
				for (uint32_t source = 0; source < m_SourceCount; source++)
				{
					const PoseNodeResult sourceResult = m_Sources[source]->Update(context, updateRange);
					if (!sourceResult.HasRegisteredTasks())
						return result;
					tasks[source] = sourceResult.Task;
				}
				switch (m_SourceCount)
				{
					case 2: result.Task = context.Tasks->Register(GetNodeIndex(), TestBlendTask {}, { tasks[0], tasks[1] }); break;
					case 3: result.Task = context.Tasks->Register(GetNodeIndex(), TestBlendTask {}, { tasks[0], tasks[1], tasks[2] }); break;
					case 4: result.Task = context.Tasks->Register(GetNodeIndex(), TestBlendTask {}, { tasks[0], tasks[1], tasks[2], tasks[3] }); break;
					default: break;
				}
				return result;
			}
		protected:
			void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override
			{
				PoseNode::InitializePoseInternal(context, initialTime);
				for (uint32_t source = 0; source < m_SourceCount; source++)
					m_Sources[source]->Initialize(context, initialTime);
			}
			void ShutdownInternal(GraphContext& context) override
			{
				for (uint32_t source = 0; source < m_SourceCount; source++)
					m_Sources[source]->Shutdown(context);
				PoseNode::ShutdownInternal(context);
			}
		private:
			std::array<PoseNode*, 4> m_Sources {};
			uint32_t m_SourceCount = 0;
		};

		struct TestPostPhysicsTask
		{
			static constexpr const char* c_Name = "Test.PostPhysics";
			static constexpr PoseTaskStage c_Stage = PoseTaskStage::PostPhysics;

			static bool Execute(const TestPostPhysicsTask&, PoseTaskExecution& execution)
			{
				return execution.TransferDependencyPoseBuffer(0) != nullptr;
			}
		};

		class TestPostPhysicsNode : public PoseNode
		{
		public:
			explicit TestPostPhysicsNode(const AnimationNodeInstantiation& instantiation)
				: PoseNode(instantiation), m_Input(instantiation.GetInput<PoseNode>(0))
			{
			}
			const SyncTrack& GetSyncTrack() const override { return m_Input->GetSyncTrack(); }
			PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override
			{
				MarkNodeActive(context);
				PoseNodeResult result = m_Input->Update(context, updateRange);
				if (result.HasRegisteredTasks())
					result.Task = context.Tasks->Register(GetNodeIndex(), TestPostPhysicsTask {}, { result.Task });
				return result;
			}
		protected:
			void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override
			{
				PoseNode::InitializePoseInternal(context, initialTime);
				m_Input->Initialize(context, initialTime);
			}
			void ShutdownInternal(GraphContext& context) override
			{
				m_Input->Shutdown(context);
				PoseNode::ShutdownInternal(context);
			}
		private:
			PoseNode* m_Input = nullptr;
		};

		// Places joint 0 at the probe's hit, in the character's space (the world transform after physics).
		struct TestProbeTask
		{
			static constexpr const char* c_Name = "Test.Probe";
			static constexpr PoseTaskStage c_Stage = PoseTaskStage::PostPhysics;
			GraphProbeIndex Probe = c_NoGraphProbe;

			static bool Execute(const TestProbeTask& task, PoseTaskExecution& execution)
			{
				PoseBuffer* buffer = execution.TransferDependencyPoseBuffer(0);
				if (!buffer || buffer->Joints.empty())
					return false;
				const GraphProbeResult* result = execution.GetProbeResult(task.Probe);
				if (result && result->Hit)
					buffer->Joints[0].Translation = execution.GetWorldTransformInverse().TransformPoint(result->Position);
				buffer->State = PoseState::Pose;
				return true;
			}
		};

		class TestProbeNode : public PoseNode
		{
		public:
			explicit TestProbeNode(const AnimationNodeInstantiation& instantiation)
				: PoseNode(instantiation), m_Input(instantiation.GetInput<PoseNode>(0)), m_Distance(instantiation.Node.GetFloat(0))
			{
			}
			const SyncTrack& GetSyncTrack() const override { return m_Input->GetSyncTrack(); }
			PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override
			{
				MarkNodeActive(context);
				PoseNodeResult result = m_Input->Update(context, updateRange);
				if (!result.HasRegisteredTasks())
					return result;
				GraphProbeRequest request;
				request.Origin = context.WorldTransform.Translation;
				request.Direction = context.WorldTransform.TransformDirection(glm::vec3(0.0f, -1.0f, 0.0f));
				request.MaxDistance = m_Distance;
				request.Node = GetNodeIndex();
				const GraphProbeIndex probe = context.RequestProbe(request);
				result.Task = context.Tasks->Register(GetNodeIndex(), TestProbeTask { probe }, { result.Task });
				return result;
			}
		protected:
			void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override
			{
				PoseNode::InitializePoseInternal(context, initialTime);
				m_Input->Initialize(context, initialTime);
			}
			void ShutdownInternal(GraphContext& context) override
			{
				m_Input->Shutdown(context);
				PoseNode::ShutdownInternal(context);
			}
		private:
			PoseNode* m_Input = nullptr;
			float m_Distance = 1.0f;
		};

		class TestLayerNode : public LayerNode
		{
		public:
			explicit TestLayerNode(const AnimationNodeInstantiation& instantiation)
				: LayerNode(instantiation), m_Input(instantiation.GetInput<PoseNode>(0))
			{
			}
			PoseNode* GetInput() const { return m_Input; }
		private:
			PoseNode* m_Input = nullptr;
		};

		class TestSharedValue : public AnimationNodeSharedData
		{
		public:
			explicit TestSharedValue(float value)
				: Value(value)
			{
			}
			float Value = 0.0f;
		};

		class TestPreparedNode : public PoseNode
		{
		public:
			explicit TestPreparedNode(const AnimationNodeInstantiation& instantiation)
				: PoseNode(instantiation), m_Shared(static_cast<const TestSharedValue*>(instantiation.Node.Shared.get()))
			{
			}
			const SyncTrack& GetSyncTrack() const override { return SyncTrack::GetDefault(); }
			PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange*) override
			{
				MarkNodeActive(context);
				PoseNodeResult result;
				result.Task = context.Tasks->Register(GetNodeIndex(), TestOffsetTask { m_Shared ? m_Shared->Value : 0.0f, 0 },
					{ context.Tasks->Register(GetNodeIndex(), ReferencePoseTask {}) });
				return result;
			}
		private:
			const TestSharedValue* m_Shared = nullptr;
		};

		// Plays its entry state's pose; transitions are compiled but never taken.
		class TestStateMachineNode : public PoseNode
		{
		public:
			explicit TestStateMachineNode(const AnimationNodeInstantiation& instantiation)
				: PoseNode(instantiation)
			{
				const AnimationStateMachineDefinition& machine = instantiation.Graph.GetStateMachines()[static_cast<size_t>(instantiation.Node.StateMachine)];
				m_Entry = instantiation.GetNode<PoseNode>(machine.States[machine.EntryState].Results[0]);
			}
			const SyncTrack& GetSyncTrack() const override { return m_Entry->GetSyncTrack(); }
			PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override
			{
				MarkNodeActive(context);
				return m_Entry->Update(context, updateRange);
			}
		protected:
			void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override
			{
				PoseNode::InitializePoseInternal(context, initialTime);
				m_Entry->Initialize(context, initialTime);
			}
			void ShutdownInternal(GraphContext& context) override
			{
				m_Entry->Shutdown(context);
				PoseNode::ShutdownInternal(context);
			}
		private:
			PoseNode* m_Entry = nullptr;
		};

		void RegisterOrFail(AnimationNodeRegistry& registry, AnimationNodeDescriptor descriptor)
		{
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			REQUIRE_MESSAGE(registered, error);
		}

	}

	TestConstFloatNode::TestConstFloatNode(const AnimationNodeInstantiation& instantiation)
		: FloatValueNode(instantiation), m_Value(instantiation.Node.GetFloat(0))
	{
	}

	void TestConstFloatNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			m_ComputeCount++;
			m_Cached = m_Value;
		}
		*static_cast<float*>(outValue) = m_Cached;
	}

	TestParameterNode::TestParameterNode(const AnimationNodeInstantiation& instantiation)
		: FloatValueNode(instantiation), m_Parameter(instantiation.Node.GetReference(0))
	{
	}

	void TestParameterNode::InitializeInternal(GraphContext& context)
	{
		FloatValueNode::InitializeInternal(context);
		s_LiveInitializations++;
	}

	void TestParameterNode::ShutdownInternal(GraphContext& context)
	{
		s_LiveInitializations--;
		FloatValueNode::ShutdownInternal(context);
	}

	void TestParameterNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		MarkNodeActive(context);
		*static_cast<float*>(outValue) = m_Parameter >= 0 ? context.Parameters[static_cast<size_t>(m_Parameter)].Float : 0.0f;
	}

	TestClockNode::TestClockNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation), m_DurationSetting(instantiation.Node.GetFloat(0)), m_Clip(instantiation.GetResource<AnimationClip>(instantiation.Node.GetReference(2)))
	{
		std::vector<SyncTrack::EventMarker> markers;
		const int32_t count = instantiation.Node.GetInt(1);
		for (int32_t marker = 0; marker < count; marker++)
			markers.push_back(SyncTrack::EventMarker { static_cast<float>(marker) / static_cast<float>(count), MakeAnimationID("Marker" + std::to_string(marker)) });
		m_SyncTrack = SyncTrack::FromMarkers(markers);
	}

	void TestClockNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Duration = m_DurationSetting;
		m_CurrentTime = m_SyncTrack.GetPercentageThrough(initialTime);
		m_PreviousTime = m_CurrentTime;
	}

	PoseNodeResult TestClockNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		MarkNodeActive(context);
		m_PreviousTime = m_CurrentTime;
		if (updateRange)
			m_CurrentTime = m_SyncTrack.GetPercentageThrough(updateRange->EndTime);
		else
			m_CurrentTime = SyncTrackMath::GetNormalizedTime(m_CurrentTime + context.DeltaTime / m_Duration);
		PoseNodeResult result;
		result.Task = context.Tasks->Register(GetNodeIndex(), ReferencePoseTask {});
		result.Events = context.GetEmptySampledEventRange();
		return result;
	}

	TestLayersNode::TestLayersNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation), m_Base(instantiation.GetInput<PoseNode>(0))
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		for (uint32_t input = 0; input < node.DynamicInputCount; input++)
		{
			const AnimationPropertyValues& values = node.GetDynamicInputProperties(input);
			const std::string& joint = values.GetString(1);
			m_Layers.push_back(LayerInfo { instantiation.GetInput<LayerNode>(1 + input) != nullptr, values.GetFloat(0),
				joint.empty() ? c_NoJoint : instantiation.Binding.FindJoint(joint) });
		}
		if (!node.Lists.empty())
		{
			for (const AnimationPropertyValues& item : node.Lists[0])
				m_Events.push_back(EventInfo { MakeAnimationID(item.GetString(0)), item.GetFloat(1) });
		}
		const int32_t mask = node.GetReference(0);
		if (mask >= 0)
			m_MaskWeights = instantiation.Binding.GetBoneMaskWeights(static_cast<uint32_t>(mask));
	}

	void TestLayersNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Base->Initialize(context, initialTime);
	}

	void TestLayersNode::ShutdownInternal(GraphContext& context)
	{
		m_Base->Shutdown(context);
		PoseNode::ShutdownInternal(context);
	}

	PoseNodeResult TestLayersNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		MarkNodeActive(context);
		PoseNodeResult result = m_Base->Update(context, updateRange);
		m_Duration = m_Base->GetDuration();
		m_PreviousTime = m_Base->GetPreviousTime();
		m_CurrentTime = m_Base->GetCurrentTime();
		return result;
	}

	void RegisterTestGraphNodes(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor constant = MakeAnimationNodeDescriptor<TestConstFloatNode>("Test.ConstFloat", "Test/Values", GraphValueType::Float, "A constant");
		constant.Properties.push_back(AnimationNodeProperty::Float("Value", 0.0f, -100.0f, 100.0f, "The value"));
		RegisterOrFail(registry, std::move(constant));

		AnimationNodeDescriptor add = MakeAnimationNodeDescriptor<TestAddNode>("Test.Add", "Test/Values", GraphValueType::Float, "A + B");
		add.Inputs = { { "A", GraphValueType::Float, true, "" }, { "B", GraphValueType::Float, false, "" } };
		RegisterOrFail(registry, std::move(add));

		AnimationNodeDescriptor boolean = MakeAnimationNodeDescriptor<TestBoolNode>("Test.Bool", "Test/Values", GraphValueType::Bool, "A constant bool");
		boolean.Properties.push_back(AnimationNodeProperty::Bool("Value", false, "The value"));
		RegisterOrFail(registry, std::move(boolean));

		AnimationNodeDescriptor parameter = MakeAnimationNodeDescriptor<TestParameterNode>("Test.Parameter", "Test/Values", GraphValueType::Float, "A Float parameter");
		parameter.Properties.push_back(AnimationNodeProperty::Parameter("Parameter", GraphParameterTypeBit(GraphParameterType::Float), false, "The parameter"));
		parameter.Persistent = true;
		RegisterOrFail(registry, std::move(parameter));

		AnimationNodeDescriptor clock = MakeAnimationNodeDescriptor<TestClockNode>("Test.Clock", "Test/Pose", GraphValueType::Pose, "Time without motion");
		clock.Properties.push_back(AnimationNodeProperty::Float("Duration", 1.0f, 0.01f, 100.0f, "Seconds"));
		clock.Properties.push_back(AnimationNodeProperty::Int("Markers", 1, 1, 8, "Sync events"));
		clock.Properties.push_back(AnimationNodeProperty::Asset("Clip", AssetType::AnimationClip, "A clip it names"));
		clock.MaxTasksPerUpdate = 1;
		RegisterOrFail(registry, std::move(clock));

		AnimationNodeDescriptor offset = MakeAnimationNodeDescriptor<TestOffsetNode>("Test.Offset", "Test/Pose", GraphValueType::Pose, "Moves joint 0");
		offset.Inputs = { { "Input", GraphValueType::Pose, true, "" }, { "Amount", GraphValueType::Float, false, "" } };
		offset.Properties.push_back(AnimationNodeProperty::Bool("Enabled", true, "Whether it moves"));
		offset.Properties.push_back(AnimationNodeProperty::Float("Distance", 0.0f, -10.0f, 10.0f, "How far"));
		offset.Properties.back().InactiveReason = [](const AnimationNodePropertyView& node)
		{
			return node.Get<bool>("Enabled", true) ? std::string() : std::string("Enabled is off");
		};
		offset.Properties.push_back(AnimationNodeProperty::Joint("Joint", true, "A joint"));
		offset.Properties.push_back(AnimationNodeProperty::Enum("Axis", { "X", "Y", "Z" }, 0, "An axis"));
		offset.MaxTasksPerUpdate = 1;
		RegisterOrFail(registry, std::move(offset));

		AnimationNodeDescriptor blend = MakeAnimationNodeDescriptor<TestBlendNode>("Test.Blend", "Test/Pose", GraphValueType::Pose, "Averages its sources");
		blend.DynamicInputs = AnimationDynamicPins { "Source", GraphValueType::Pose, 2, 4, "A pose" };
		blend.MaxTasksPerUpdate = 1;
		RegisterOrFail(registry, std::move(blend));

		AnimationNodeDescriptor post = MakeAnimationNodeDescriptor<TestPostPhysicsNode>("Test.PostPhysics", "Test/Pose", GraphValueType::Pose, "After physics");
		post.Inputs = { { "Input", GraphValueType::Pose, true, "" } };
		post.MaxTasksPerUpdate = 1;
		RegisterOrFail(registry, std::move(post));

		AnimationNodeDescriptor probe = MakeAnimationNodeDescriptor<TestProbeNode>("Test.Probe", "Test/Pose", GraphValueType::Pose, "Places joint 0 at a probe's hit");
		probe.Inputs = { { "Input", GraphValueType::Pose, true, "" } };
		probe.Properties.push_back(AnimationNodeProperty::Float("MaxDistance", 1.0f, 0.0f, 100.0f, "How far the probe reaches"));
		probe.MaxTasksPerUpdate = 1;
		probe.MaxProbesPerUpdate = 1;
		RegisterOrFail(registry, std::move(probe));

		AnimationNodeDescriptor layer = MakeAnimationNodeDescriptor<TestLayerNode>("Test.Layer", "Test/Layers", GraphValueType::Layer, "A layer");
		layer.Inputs = { { "Input", GraphValueType::Pose, true, "" } };
		RegisterOrFail(registry, std::move(layer));

		AnimationNodeDescriptor layers = MakeAnimationNodeDescriptor<TestLayersNode>("Test.Layers", "Test/Layers", GraphValueType::Pose, "Its base, with layers");
		layers.Inputs = { { "Base", GraphValueType::Pose, true, "" } };
		layers.DynamicInputs = AnimationDynamicPins { "Layer", GraphValueType::Layer, 0, 3, "A layer", false,
			{ AnimationNodeProperty::Float("Weight", 1.0f, 0.0f, 1.0f, "The layer's weight"), AnimationNodeProperty::Joint("Joint", true, "A joint") } };
		layers.Properties.push_back(AnimationNodeProperty::BoneMask("Mask", true, "A bone mask"));
		layers.Lists.push_back(AnimationNodeListDescriptor { "Events", "", "Timed events",
			{ AnimationNodeProperty::EventID("ID", "The event"), AnimationNodeProperty::Float("Time", 0.0f, 0.0f, 1.0f, "When") }, 4 });
		RegisterOrFail(registry, std::move(layers));

		AnimationNodeDescriptor prepared = MakeAnimationNodeDescriptor<TestPreparedNode>("Test.Prepared", "Test/Pose", GraphValueType::Pose, "Prepared at load");
		prepared.Properties.push_back(AnimationNodeProperty::Bool("Fail", false, "Whether Prepare fails"));
		prepared.Properties.push_back(AnimationNodeProperty::Float("Value", 0.0f, -10.0f, 10.0f, "The shared value"));
		prepared.MaxTasksPerUpdate = 2;
		prepared.Prepare = [](const AnimationNodePreparation& preparation, Ref<const AnimationNodeSharedData>& outShared, std::string& outError)
		{
			if (preparation.Node.GetBool(0))
			{
				outError = "the node was asked to fail";
				return false;
			}
			outShared = CreateRef<TestSharedValue>(preparation.Node.GetFloat(1));
			return true;
		};
		RegisterOrFail(registry, std::move(prepared));

		AnimationNodeDescriptor machine = MakeAnimationNodeDescriptor<TestStateMachineNode>("Test.StateMachine", "Test/Pose", GraphValueType::Pose, "Plays its entry state");
		machine.IsStateMachine = true;
		machine.Properties.push_back(AnimationNodeProperty::BoneMask("Mask", true, "A bone mask"));
		machine.StateProperties.push_back(AnimationNodeProperty::Float("Speed", 1.0f, 0.0f, 10.0f, "Playback rate"));
		machine.TransitionProperties.push_back(AnimationNodeProperty::Bool("Blend", true, "Whether it blends"));
		machine.TransitionProperties.push_back(AnimationNodeProperty::Float("Duration", 0.2f, 0.0f, 10.0f, "Seconds"));
		machine.TransitionProperties.back().InactiveReason = [](const AnimationNodePropertyView& node)
		{
			return node.Get<bool>("Blend", true) ? std::string() : std::string("Blend is off");
		};
		machine.StateResults = { { "Pose", GraphValueType::Pose, true, "" }, { "Weight", GraphValueType::Float, false, "" } };
		machine.TransitionResults = { { "Condition", GraphValueType::Bool, true, "" } };
		RegisterOrFail(registry, std::move(machine));
	}

	AnimationNodeRegistry& GetTestNodeRegistry()
	{
		static AnimationNodeRegistry s_Registry;
		static const bool s_Filled = []()
		{
			RegisterAnimationGraphNodes(s_Registry);
			RegisterTestGraphNodes(s_Registry);
			s_Registry.Freeze();
			return true;
		}();
		// Filled once, on first use.
		(void)s_Filled;
		return s_Registry;
	}

}
