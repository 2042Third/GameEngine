#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/TestGraphNodes.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/ReferencePoseNode.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <initializer_list>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	using Json = nlohmann::json;

	Json Array(std::initializer_list<Json> items)
	{
		Json array = Json::array();
		for (const Json& item : items)
			array.push_back(item);
		return array;
	}

	// Rest -> Offset(Amount: Speed parameter + 1) -> result, with a blend of three rest poses beside it.
	Json OffsetContent()
	{
		return GraphContentJson(
			Array({ NodeJson("Rest", "ReferencePose"), NodeJson("Speed", "Test.Parameter", { { "Parameter", "Speed" } }), NodeJson("One", "Test.ConstFloat", { { "Value", 1.0 } }),
				NodeJson("Sum", "Test.Add"), NodeJson("Move", "Test.Offset") }),
			Array({ LinkJson("Speed", "Sum", "A"), LinkJson("One", "Sum", "B"), LinkJson("Rest", "Move", "Input"), LinkJson("Sum", "Move", "Amount"),
				LinkJson("Move", "$Result", "Pose") }),
			Array({ { { "Name", "Speed" }, { "Type", "Float" }, { "Default", 0.5 } } }));
	}

	struct PlainTask
	{
		static constexpr const char* c_Name = "Plain";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;
		static bool Execute(const PlainTask&, PoseTaskExecution& execution) { return execution.GetNewPoseBuffer() != nullptr; }
	};

	struct PostTask
	{
		static constexpr const char* c_Name = "Post";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::PostPhysics;
		static bool Execute(const PostTask&, PoseTaskExecution& execution) { return execution.GetNewPoseBuffer() != nullptr; }
	};

	struct PreTask
	{
		static constexpr const char* c_Name = "Pre";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::PrePhysics;
		static bool Execute(const PreTask&, PoseTaskExecution& execution) { return execution.TransferDependencyPoseBuffer(0) != nullptr; }
	};

	// Holds a temporary buffer and never releases its dependencies: it exhausts small pools.
	struct GreedyTask
	{
		static constexpr const char* c_Name = "Greedy";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;
		static bool Execute(const GreedyTask&, PoseTaskExecution& execution)
		{
			int16_t temporary = -1;
			return execution.GetTemporaryPoseBuffer(temporary) != nullptr && execution.GetNewPoseBuffer() != nullptr;
		}
	};

}

TEST_SUITE("Animation.Graph.Runtime")
{
	TEST_CASE("The harness runs the smallest graph: the rest pose")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		GraphTestHarness harness(GraphContentJson(Array({ NodeJson("Rest", "ReferencePose") }), Array({ LinkJson("Rest", "$Result", "Pose") })), skeleton);
		const PoseNodeResult result = harness.Update(1.0f / 60.0f);
		CHECK(result.HasRegisteredTasks());
		CHECK(result.RootMotionDelta == AnimationTransform());
		CHECK(result.Events.IsEmpty());
		CHECK(std::vector<JointPose>(harness.GetPose().begin(), harness.GetPose().end()) == skeleton->GetRestPose());
		const AnimationGraphInstance& instance = harness.GetInstance();
		CHECK(instance.GetUpdateID() == 1);
		CHECK(instance.GetTaskList().GetCount() == 1);
		CHECK(std::string(instance.GetTaskList().GetTask(0).Name) == "ReferencePose");
		CHECK(instance.GetActiveNodes().size() == 1);
		CHECK(harness.GetDefinition().GetTaskCapacity() == 1);
		CHECK(harness.GetDefinition().GetPoseBufferCount() == 3);
		CHECK(harness.GetPool().GetInUseCount() == 0);
		CHECK(harness.GetPool().GetPeakInUseCount() == 1);
	}

	TEST_CASE("Definitions lay nodes out in dependency order in one aligned block")
	{
		const Ref<const AnimationGraphDefinition> definition = GraphTestHarness::Compile(OffsetContent(), GetTestNodeRegistry());
		const std::span<const AnimationNodeDefinition> nodes = definition->GetNodes();
		REQUIRE(nodes.size() == 5);
		CHECK(definition->GetRootNode() == 4);
		CHECK(nodes[4].Id == "Move");
		uint32_t end = 0;
		for (const AnimationNodeDefinition& node : nodes)
		{
			CAPTURE(node.Id);
			for (GraphNodeIndex input : node.Inputs)
				CHECK(input < node.Index);
			CHECK(node.InstanceOffset % node.Descriptor->InstanceAlignment == 0);
			CHECK(node.InstanceOffset >= end);
			end = node.InstanceOffset + node.Descriptor->InstanceSize;
			CHECK(definition->FindNode(node.Id) == node.Index);
			CHECK(node.Path == node.Id);
		}
		CHECK(definition->GetInstanceSize() >= end);
		CHECK(definition->GetInstanceSize() % definition->GetInstanceAlignment() == 0);
		// The optional input Amount is connected; Sum's B too.
		const AnimationNodeDefinition& move = definition->GetNode(definition->FindNode("Move"));
		CHECK(move.Inputs.size() == 2);
		CHECK(move.GetInput(1) == definition->FindNode("Sum"));
		CHECK(move.GetInput(7) == c_NoGraphNode);
		// The parameter node's reference names the parameter; it is persistent.
		const AnimationNodeDefinition& speed = definition->GetNode(definition->FindNode("Speed"));
		CHECK(speed.GetReference(0) == 0);
		CHECK(definition->GetPersistentNodes().size() == 1);
		CHECK(definition->GetPersistentNodes()[0] == speed.Index);
		REQUIRE(definition->GetParameters().size() == 1);
		CHECK(definition->GetParameters()[0].Default.Float == 0.5f);
		CHECK(definition->GetParameters()[0].ID == MakeAnimationID("Speed"));
		CHECK(definition->FindParameter("Speed") == 0);
		CHECK(definition->GetTaskCapacity() == 2);
	}

	TEST_CASE("Parameters drive values, which compute once per update")
	{
		GraphTestHarness harness(OffsetContent(), CreateArmSkeleton(), GetTestNodeRegistry());
		harness.Update(0.1f);
		CHECK(harness.GetPose()[0].Translation.x == doctest::Approx(1.5f));
		harness.SetFloat("Speed", 2.0f);
		harness.Update(0.1f);
		CHECK(harness.GetPose()[0].Translation.x == doctest::Approx(3.0f));
		CHECK(harness.GetPose()[1].Translation == glm::vec3(0.0f, 1.0f, 0.0f));

		AnimationGraphInstance& instance = harness.GetInstance();
		CHECK_FALSE(instance.SetBool(0, true));
		CHECK_FALSE(instance.SetFloat(1, 1.0f));
		CHECK_FALSE(instance.SetFloat(0, std::nanf("")));
		instance.ResetParameters();
		CHECK(instance.GetParameters()[0].Float == 0.5f);

		// A value read twice in an update computes once: One feeds both inputs of an Add.
		Json content = GraphContentJson(
			Array({ NodeJson("Rest", "ReferencePose"), NodeJson("One", "Test.ConstFloat", { { "Value", 1.0 } }), NodeJson("Twice", "Test.Add"), NodeJson("Move", "Test.Offset") }),
			Array({ LinkJson("One", "Twice", "A"), LinkJson("One", "Twice", "B"), LinkJson("Rest", "Move", "Input"), LinkJson("Twice", "Move", "Amount"),
				LinkJson("Move", "$Result", "Pose") }));
		GraphTestHarness twice(content, CreateArmSkeleton(), GetTestNodeRegistry());
		const TestConstFloatNode* one = static_cast<const TestConstFloatNode*>(twice.GetInstance().GetNode(twice.GetDefinition().FindNode("One")));
		for (int update = 0; update < 3; update++)
			twice.Update(0.1f);
		CHECK(one->GetComputeCount() == 3);
		CHECK(twice.GetPose()[0].Translation.x == doctest::Approx(2.0f));
		CHECK(twice.GetInstance().GetActiveNodes().size() == 4);
	}

	TEST_CASE("Persistent nodes live as long as the instance; the root initializes at the first update")
	{
		CHECK(TestParameterNode::GetLiveInitializations() == 0);
		{
			GraphTestHarness harness(OffsetContent(), CreateArmSkeleton(), GetTestNodeRegistry());
			CHECK(TestParameterNode::GetLiveInitializations() == 1);
			const GraphNode* root = harness.GetInstance().GetNode(harness.GetDefinition().GetRootNode());
			CHECK_FALSE(root->IsInitialized());
			harness.Update(0.1f);
			CHECK(root->IsInitialized());
			// The parameter node is initialized twice: as persistent and by the Add that reads it.
			CHECK(TestParameterNode::GetLiveInitializations() == 1);
		}
		CHECK(TestParameterNode::GetLiveInitializations() == 0);
	}

	TEST_CASE("Pose nodes start at a sync time and move by the time step")
	{
		Json content = GraphContentJson(Array({ NodeJson("Clock", "Test.Clock", { { "Duration", 2.0 }, { "Markers", 4 } }) }), Array({ LinkJson("Clock", "$Result", "Pose") }));
		GraphTestHarness harness(content, CreateArmSkeleton(), GetTestNodeRegistry());
		GraphContext context;
		context.Definition = &harness.GetDefinition();
		PoseNode* clock = static_cast<PoseNode*>(harness.GetInstance().GetNode(0));
		clock->Initialize(context, SyncTrackTime { 2, 0.5f });
		CHECK(clock->GetDuration() == 2.0f);
		CHECK(clock->GetCurrentTime() == doctest::Approx(0.625f));
		CHECK(clock->GetSyncTrack().GetEventCount() == 4);
		harness.Update(0.5f);
		CHECK(clock->GetPreviousTime() == doctest::Approx(0.625f));
		CHECK(clock->GetCurrentTime() == doctest::Approx(0.875f));
		harness.Update(0.5f);
		CHECK(clock->GetCurrentTime() == doctest::Approx(0.125f));
		// Initialized already, the instance did not initialize it again: the test shuts it down.
		clock->Shutdown(context);
		CHECK_FALSE(clock->IsInitialized());
	}

	TEST_CASE("Dynamic inputs, state machines and prepared data run in the harness")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		// Three sources averaged: one moved by 3 along +X.
		Json content = GraphContentJson(
			Array({ NodeJson("A", "ReferencePose"), NodeJson("B", "ReferencePose"), NodeJson("Rest", "ReferencePose"), NodeJson("Move", "Test.Offset", { { "Distance", 3.0 } }),
				{ { "Id", "Mix" }, { "Type", "Test.Blend" }, { "DynamicInputs", 3 } } }),
			Array({ LinkJson("Rest", "Move", "Input"), LinkJson("Move", "Mix", "Source0"), LinkJson("A", "Mix", "Source1"), LinkJson("B", "Mix", "Source2"),
				LinkJson("Mix", "$Result", "Pose") }));
		GraphTestHarness blend(content, skeleton, GetTestNodeRegistry());
		blend.Update(0.1f);
		CHECK(blend.GetPose()[0].Translation.x == doctest::Approx(1.0f));
		CHECK(blend.GetPool().GetPeakInUseCount() <= blend.GetDefinition().GetPoseBufferCount());
		CHECK(blend.GetInstance().GetTaskList().GetCount() == 5);

		// A state machine plays its entry state; its states and transitions compile to their result nodes.
		const Json walk = FlowGraphJson(Array({ NodeJson("WalkPose", "Test.Prepared", { { "Value", 2.0 } }) }), Array({ LinkJson("WalkPose", "$Result", "Pose") }));
		const Json idle = FlowGraphJson(Array({ NodeJson("IdlePose", "ReferencePose"), NodeJson("IdleWeight", "Test.ConstFloat") }),
			Array({ LinkJson("IdlePose", "$Result", "Pose"), LinkJson("IdleWeight", "$Result", "Weight") }));
		const Json condition = FlowGraphJson(Array({ NodeJson("Go", "Test.Bool") }), Array({ LinkJson("Go", "$Result", "Condition") }));
		const Json machine = { { "EntryState", "Walk" },
			{ "States", Array({ { { "Id", "Idle" }, { "Name", "Idle" }, { "Graph", idle } }, { { "Id", "Walk" }, { "Name", "Walk" }, { "Graph", walk } } }) },
			{ "Transitions", Array({ { { "Id", "Start" }, { "AnyState", true }, { "To", "Walk" }, { "Graph", condition } } }) } };
		Json machineContent = GraphContentJson(Array({ { { "Id", "Machine" }, { "Type", "Test.StateMachine" }, { "StateMachine", machine } } }),
			Array({ LinkJson("Machine", "$Result", "Pose") }));
		GraphTestHarness harness(machineContent, skeleton, GetTestNodeRegistry());
		const AnimationGraphDefinition& definition = harness.GetDefinition();
		REQUIRE(definition.GetStateMachines().size() == 1);
		const AnimationStateMachineDefinition& compiled = definition.GetStateMachines()[0];
		CHECK(compiled.Node == definition.GetRootNode());
		CHECK(compiled.EntryState == 1);
		CHECK(compiled.States[0].Results == std::vector<GraphNodeIndex> { definition.FindNode("IdlePose"), definition.FindNode("IdleWeight") });
		CHECK(compiled.States[1].Results == std::vector<GraphNodeIndex> { definition.FindNode("WalkPose"), c_NoGraphNode });
		CHECK(compiled.Transitions[0].From == -1);
		CHECK(compiled.Transitions[0].To == 1);
		CHECK(compiled.Transitions[0].Results == std::vector<GraphNodeIndex> { definition.FindNode("Go") });
		CHECK(definition.GetNode(definition.FindNode("Go")).Path == "Machine/Start/Go");
		CHECK(definition.GetNode(definition.FindNode("WalkPose")).Shared);
		harness.Update(0.1f);
		CHECK(harness.GetPose()[0].Translation.x == doctest::Approx(2.0f));
	}

	TEST_CASE("Post-physics tasks wait for their stage")
	{
		Json content = GraphContentJson(Array({ NodeJson("Rest", "ReferencePose"), NodeJson("Move", "Test.Offset", { { "Distance", 1.0 } }), NodeJson("Late", "Test.PostPhysics") }),
			Array({ LinkJson("Rest", "Move", "Input"), LinkJson("Move", "Late", "Input"), LinkJson("Late", "$Result", "Pose") }));
		GraphTestHarness harness(content, CreateArmSkeleton(), GetTestNodeRegistry());
		harness.UpdateGraph(0.1f);
		CHECK(harness.GetInstance().GetTaskList().HasPostPhysicsTasks());
		CHECK(harness.ExecuteStage(PoseTaskStage::PrePhysics) == PoseTaskStatus::PostPhysicsPending);
		CHECK(harness.GetPose()[0].Translation.x == 0.0f);
		// The pre-physics result waits in the pool for the post-physics task.
		CHECK(harness.GetPool().GetInUseCount() == 1);
		CHECK(harness.GetInstance().GetTaskList().GetTask(1).ActualStage == PoseTaskStage::PrePhysics);
		CHECK(harness.ExecuteStage(PoseTaskStage::PostPhysics) == PoseTaskStatus::Complete);
		CHECK(harness.GetPose()[0].Translation.x == doctest::Approx(1.0f));
		CHECK(harness.GetPool().GetInUseCount() == 0);
		// A finished list does nothing more.
		CHECK(harness.ExecuteStage(PoseTaskStage::PostPhysics) == PoseTaskStatus::Complete);
	}

	TEST_CASE("Task lists have a fixed capacity and refuse invalid registrations")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		PoseTaskList tasks(3);
		CHECK(tasks.GetCapacity() == 3);
		const PoseTaskIndex first = tasks.Register(0, PlainTask {});
		CHECK(first == 0);
		CHECK(tasks.Register(0, PlainTask {}, { 5 }) == c_NoPoseTask);
		CHECK(tasks.Register(0, PlainTask {}, { c_NoPoseTask }) == c_NoPoseTask);
		const PoseTaskIndex post = tasks.Register(0, PostTask {});
		CHECK(post == 1);
		// A pre-physics task cannot wait for a post-physics one.
		CHECK(tasks.Register(0, PreTask {}, { post }) == c_NoPoseTask);
		CHECK(tasks.Register(0, PreTask {}, { first }) == 2);
		CHECK(tasks.Register(0, PlainTask {}) == c_NoPoseTask);
		CHECK(tasks.GetCount() == 3);
		CHECK(tasks.GetRefusedCount() == 4);
		tasks.Reset();
		CHECK(tasks.GetCount() == 0);
		CHECK(PoseTaskList(1000).GetCapacity() == PoseTaskList::c_MaxTasks);

		// No tasks: the rest pose.
		PoseBufferPool pool;
		pool.Prepare(skeleton->GetJointCount(), 2);
		std::vector<JointPose> pose(skeleton->GetJointCount());
		CHECK(tasks.Execute(PoseTaskStage::PrePhysics, pool, *skeleton, 0.0f, pose) == PoseTaskStatus::Complete);
		CHECK(pose == skeleton->GetRestPose());

		// An exhausted pool fails the run with the rest pose, releasing what it held.
		PoseTaskList greedy(2);
		const PoseTaskIndex base = greedy.Register(0, PlainTask {});
		greedy.Register(0, GreedyTask {}, { base });
		pose[0].Translation = glm::vec3(5.0f);
		CHECK(greedy.Execute(PoseTaskStage::PrePhysics, pool, *skeleton, 0.0f, pose) == PoseTaskStatus::Failed);
		CHECK(pose == skeleton->GetRestPose());
		CHECK(pool.GetInUseCount() == 0);
		// A pose of the wrong size fails too.
		PoseTaskList one(1);
		one.Register(0, PlainTask {});
		std::vector<JointPose> wrong(1);
		pool.Prepare(skeleton->GetJointCount(), 2);
		CHECK(one.Execute(PoseTaskStage::PrePhysics, pool, *skeleton, 0.0f, wrong) == PoseTaskStatus::Failed);
	}

	TEST_CASE("Pose buffer pools hand out and take back buffers")
	{
		PoseBufferPool pool;
		pool.Prepare(4, 2);
		CHECK(pool.GetCapacity() == 2);
		CHECK(pool.GetJointCount() == 4);
		const int16_t first = pool.Acquire();
		const int16_t second = pool.Acquire();
		CHECK(first != second);
		CHECK(pool.Acquire() == -1);
		REQUIRE(pool.Get(first));
		CHECK(pool.Get(first)->Joints.size() == 4);
		CHECK(pool.Get(first)->Joints.data() != pool.Get(second)->Joints.data());
		pool.Release(first);
		pool.Release(first);
		CHECK(pool.GetInUseCount() == 1);
		CHECK(pool.Acquire() == first);
		CHECK(pool.GetPeakInUseCount() == 2);
		pool.ReleaseAll();
		CHECK(pool.GetInUseCount() == 0);
		CHECK_FALSE(pool.Get(7));
		pool.Prepare(2, 1000);
		CHECK(pool.GetCapacity() == PoseBufferPool::c_MaxBuffers);
	}

	TEST_CASE("Sampled event buffers keep a fixed capacity")
	{
		SampledEventBuffer events(2);
		const SampledEventRange empty = events.GetEmptyRange();
		CHECK(empty.IsEmpty());
		SampledEvent event;
		event.ID = MakeAnimationID("Step");
		event.Name = "Step";
		CHECK(events.Add(event));
		CHECK(events.Add(event));
		CHECK_FALSE(events.Add(event));
		CHECK(events.GetDroppedCount() == 1);
		const SampledEventRange all { 0, 2 };
		CHECK(all.GetLength() == 2);
		events.ScaleWeights(all, 0.5f);
		events.MarkIgnored(SampledEventRange { 1, 2 });
		events.MarkInactiveBranch(SampledEventRange { 0, 5 });
		CHECK(events.GetEvents()[0].Weight == 0.5f);
		CHECK_FALSE(events.GetEvents()[0].IsIgnored);
		CHECK(events.GetEvents()[1].IsIgnored);
		CHECK_FALSE(events.GetEvents()[1].IsFromActiveBranch);
		events.Reset();
		CHECK(events.GetCount() == 0);
		CHECK(events.GetDroppedCount() == 0);
		CHECK(events.GetCapacity() == 2);
	}
}
