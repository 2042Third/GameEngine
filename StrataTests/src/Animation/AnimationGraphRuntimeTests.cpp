#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/TestGraphNodes.h"
#include "Strata/Animation/Graph/AnimationGraphBinding.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/BoneMaskTask.h"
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

	PoseTaskStageContext StageContext(const Skeleton& skeleton)
	{
		PoseTaskStageContext context;
		context.AnimatedSkeleton = &skeleton;
		return context;
	}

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
		// Nodes know where they sit: a transition's condition finds its transition (and through it the state it leaves).
		const AnimationNodeOwner go = definition.GetNode(definition.FindNode("Go")).Owner;
		CHECK(go.StateMachine == 0);
		CHECK(go.State == -1);
		CHECK(go.Transition == 0);
		const AnimationNodeOwner walkPose = definition.GetNode(definition.FindNode("WalkPose")).Owner;
		CHECK(walkPose.StateMachine == 0);
		CHECK(walkPose.State == 1);
		CHECK(walkPose.Transition == -1);
		CHECK(definition.GetNode(definition.GetRootNode()).Owner.StateMachine == -1);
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
		// The pre-physics result waits for the post-physics task in the instance's pool; the worker's is free again.
		CHECK(harness.GetPool().GetInUseCount() == 0);
		CHECK(harness.GetInstance().GetPostPhysicsPool().GetInUseCount() == 1);
		CHECK(harness.GetInstance().IsPostPhysicsPending());
		CHECK(harness.GetInstance().GetTaskList().GetTask(1).ActualStage == PoseTaskStage::PrePhysics);
		CHECK(harness.ExecuteStage(PoseTaskStage::PostPhysics) == PoseTaskStatus::Complete);
		CHECK(harness.GetPose()[0].Translation.x == doctest::Approx(1.0f));
		CHECK(harness.GetInstance().GetPostPhysicsPool().GetInUseCount() == 0);
		CHECK_FALSE(harness.GetInstance().IsPostPhysicsPending());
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
		CHECK(tasks.Execute(PoseTaskStage::PrePhysics, pool, StageContext(*skeleton), pose) == PoseTaskStatus::Complete);
		CHECK(pose == skeleton->GetRestPose());

		// An exhausted pool fails the run with the rest pose, releasing what it held.
		PoseTaskList greedy(2);
		const PoseTaskIndex base = greedy.Register(0, PlainTask {});
		greedy.Register(0, GreedyTask {}, { base });
		pose[0].Translation = glm::vec3(5.0f);
		CHECK(greedy.Execute(PoseTaskStage::PrePhysics, pool, StageContext(*skeleton), pose) == PoseTaskStatus::Failed);
		CHECK(pose == skeleton->GetRestPose());
		CHECK(pool.GetInUseCount() == 0);
		// A pose of the wrong size fails too.
		PoseTaskList one(1);
		one.Register(0, PlainTask {});
		std::vector<JointPose> wrong(1);
		pool.Prepare(skeleton->GetJointCount(), 2);
		CHECK(one.Execute(PoseTaskStage::PrePhysics, pool, StageContext(*skeleton), wrong) == PoseTaskStatus::Failed);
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

TEST_SUITE("Animation.Graph.Runtime")
{
	TEST_CASE("Instances waiting for physics give the worker's pool back")
	{
		// Two animators on one worker: A and B run before physics with the worker's pool, then B and A after it. Their
		// waiting results must not share the worker's buffers.
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		auto offsetThenLate = [](double distance)
		{
			return GraphContentJson(Array({ NodeJson("Rest", "ReferencePose"), NodeJson("Move", "Test.Offset", { { "Distance", distance } }), NodeJson("Late", "Test.PostPhysics") }),
				Array({ LinkJson("Rest", "Move", "Input"), LinkJson("Move", "Late", "Input"), LinkJson("Late", "$Result", "Pose") }));
		};
		AnimationGraphInstance first(GraphTestHarness::Compile(offsetThenLate(1.0), GetTestNodeRegistry()), skeleton);
		AnimationGraphInstance second(GraphTestHarness::Compile(offsetThenLate(2.0), GetTestNodeRegistry()), skeleton);
		REQUIRE(first.IsValid());
		REQUIRE(second.IsValid());
		PoseBufferPool worker;
		std::vector<JointPose> firstPose(skeleton->GetJointCount());
		std::vector<JointPose> secondPose(skeleton->GetJointCount());
		first.Update(0.1f);
		second.Update(0.1f);
		CHECK(first.ExecutePrePhysicsTasks(worker, firstPose) == PoseTaskStatus::PostPhysicsPending);
		CHECK(worker.GetInUseCount() == 0);
		CHECK(second.ExecutePrePhysicsTasks(worker, secondPose) == PoseTaskStatus::PostPhysicsPending);
		CHECK(worker.GetInUseCount() == 0);
		CHECK(second.ExecutePostPhysicsTasks(AnimationTransform(), secondPose) == PoseTaskStatus::Complete);
		CHECK(first.ExecutePostPhysicsTasks(AnimationTransform(), firstPose) == PoseTaskStatus::Complete);
		CHECK(firstPose[0].Translation.x == doctest::Approx(1.0f));
		CHECK(secondPose[0].Translation.x == doctest::Approx(2.0f));

		// A pre-physics stage asked again while the instance waits leaves the pool alone.
		first.Update(0.1f);
		CHECK(first.ExecutePrePhysicsTasks(worker, firstPose) == PoseTaskStatus::PostPhysicsPending);
		second.Update(0.1f);
		CHECK(second.ExecutePrePhysicsTasks(worker, secondPose) == PoseTaskStatus::PostPhysicsPending);
		CHECK(first.ExecutePrePhysicsTasks(worker, firstPose) == PoseTaskStatus::PostPhysicsPending);
		CHECK(first.ExecutePostPhysicsTasks(AnimationTransform(), firstPose) == PoseTaskStatus::Complete);
		CHECK(firstPose[0].Translation.x == doctest::Approx(1.0f));

		// Without a pre-physics stage, the post-physics stage runs everything with the instance's pool.
		first.Update(0.1f);
		CHECK(first.ExecutePostPhysicsTasks(AnimationTransform(), firstPose) == PoseTaskStatus::Complete);
		CHECK(firstPose[0].Translation.x == doctest::Approx(1.0f));
	}

	TEST_CASE("Post-physics tasks read the world transform after physics and the probes' results")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Json content = GraphContentJson(Array({ NodeJson("Rest", "ReferencePose"), NodeJson("Feet", "Test.Probe", { { "MaxDistance", 3.0 } }) }),
			Array({ LinkJson("Rest", "Feet", "Input"), LinkJson("Feet", "$Result", "Pose") }));
		GraphTestHarness harness(content, skeleton, GetTestNodeRegistry());
		CHECK(harness.GetDefinition().GetProbeCapacity() == 1);
		harness.SetWorldTransform(AnimationTransform { glm::vec3(10.0f, 5.0f, 0.0f) });
		harness.UpdateGraph(0.1f);
		REQUIRE(harness.GetInstance().GetProbeRequests().size() == 1);
		const GraphProbeRequest& request = harness.GetInstance().GetProbeRequests()[0];
		CHECK(request.Origin == glm::vec3(10.0f, 5.0f, 0.0f));
		CHECK(request.Direction == glm::vec3(0.0f, -1.0f, 0.0f));
		CHECK(request.MaxDistance == 3.0f);
		CHECK(request.Node == harness.GetDefinition().FindNode("Feet"));
		CHECK(harness.ExecuteStage(PoseTaskStage::PrePhysics) == PoseTaskStatus::PostPhysicsPending);

		// Physics moved the animator down by one, and the probe hit the ground at a height of 2.
		harness.SetPostPhysicsWorldTransform(AnimationTransform { glm::vec3(10.0f, 4.0f, 0.0f) });
		GraphProbeResult hit;
		hit.Hit = true;
		hit.Position = glm::vec3(10.0f, 2.0f, 0.0f);
		hit.Distance = 3.0f;
		harness.SetProbeResult(0, hit);
		CHECK(harness.ExecuteStage(PoseTaskStage::PostPhysics) == PoseTaskStatus::Complete);
		CHECK(harness.GetPose()[0].Translation.x == doctest::Approx(0.0f));
		CHECK(harness.GetPose()[0].Translation.y == doctest::Approx(-2.0f));

		// A miss leaves the pose as it was.
		GraphTestHarness miss(content, skeleton, GetTestNodeRegistry());
		miss.Update(0.1f);
		CHECK(miss.GetPose()[0] == skeleton->GetRestPose()[0]);
		CHECK(miss.GetInstance().GetProbes().GetRefusedCount() == 0);
	}

	TEST_CASE("Nodes bind to the skeleton and get the clips they name")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		Json content = GraphContentJson(
			Array({ NodeJson("Clock", "Test.Clock", { { "Clip", "00000000000000AB" } }), NodeJson("Move", "Test.Offset", { { "Distance", 1.0 }, { "Joint", "Wrist" } }) }),
			Array({ LinkJson("Clock", "Move", "Input"), LinkJson("Move", "$Result", "Pose") }));
		const Ref<const AnimationGraphDefinition> definition = GraphTestHarness::Compile(content, GetTestNodeRegistry());
		REQUIRE(definition->GetResources().size() == 1);
		CHECK(definition->GetResources()[0].Handle == UUID(0xAB));
		CHECK(definition->GetResources()[0].Type == AssetType::AnimationClip);
		CHECK(definition->GetNode(definition->FindNode("Clock")).GetReference(2) == 0);

		const Ref<AnimationClip> clip = CreateWaveClip();
		const std::vector<Ref<Asset>> resources { clip };
		GraphTestHarness harness(definition, skeleton, resources);
		const auto* clock = static_cast<const TestClockNode*>(harness.GetInstance().GetNode(definition->FindNode("Clock")));
		CHECK(clock->GetClip() == clip.get());
		CHECK(harness.GetInstance().GetBinding().GetProblems().empty());
		harness.Update(0.1f);
		CHECK(harness.GetPose()[0].Translation.x == 0.0f);
		CHECK(harness.GetPose()[2].Translation.x == doctest::Approx(1.0f));

		// A missing asset, or one of another type, is null to the node.
		const std::vector<Ref<Asset>> wrongType { skeleton };
		GraphTestHarness wrong(definition, skeleton, wrongType);
		CHECK(static_cast<const TestClockNode*>(wrong.GetInstance().GetNode(definition->FindNode("Clock")))->GetClip() == nullptr);
		GraphTestHarness missing(definition, skeleton);
		CHECK(static_cast<const TestClockNode*>(missing.GetInstance().GetNode(definition->FindNode("Clock")))->GetClip() == nullptr);

		// A joint the skeleton does not have is a problem of the binding; the node gets c_NoJoint (and moves joint 0).
		content["Graph"]["Nodes"][1]["Properties"]["Joint"] = "Tail";
		GraphTestHarness lacking(content, skeleton, GetTestNodeRegistry());
		REQUIRE(lacking.GetInstance().GetBinding().GetProblems().size() == 1);
		CHECK(lacking.GetInstance().GetBinding().GetProblems()[0] == "Move: property 'Joint' names the joint 'Tail', which the skeleton does not have");
		lacking.Update(0.1f);
		CHECK(lacking.GetPose()[0].Translation.x == doctest::Approx(1.0f));

		// A binding made for another skeleton makes an invalid instance.
		const Ref<const AnimationGraphBinding> binding = AnimationGraphBinding::Create(*definition, CreateArmSkeleton());
		AnimationGraphInstance mismatched(definition, skeleton, resources, binding);
		CHECK_FALSE(mismatched.IsValid());
		CHECK_FALSE(mismatched.Update(0.1f).HasRegisteredTasks());
	}

	TEST_CASE("Per-input properties, lists, optional layer inputs and bone masks reach the nodes")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Json masks = Array({ { { "Name", "Upper" },
			{ "Weights", Array({ { { "Joint", "Shoulder" }, { "Weight", 0.0 } }, { { "Joint", "Elbow" }, { "Weight", -1.0 } }, { { "Joint", "Wrist" }, { "Weight", 1.0 } } }) } } });
		Json layers = NodeJson("Layers", "Test.Layers", { { "Mask", "Upper" }, { "Events", Array({ { { "ID", "Step" }, { "Time", 0.5 } } }) } });
		layers["DynamicInputs"] = Array({ { { "Weight", 0.25 }, { "Joint", "Elbow" } }, { { "Weight", 0.75 } } });
		const Json content = GraphContentJson(Array({ NodeJson("Base", "ReferencePose"), NodeJson("Over", "ReferencePose"), NodeJson("Layer", "Test.Layer"), layers }),
			Array({ LinkJson("Over", "Layer", "Input"), LinkJson("Base", "Layers", "Base"), LinkJson("Layer", "Layers", "Layer0"), LinkJson("Layers", "$Result", "Pose") }),
			Json::array(), masks);
		GraphTestHarness harness(content, skeleton, GetTestNodeRegistry());
		const auto* node = static_cast<const TestLayersNode*>(harness.GetInstance().GetNode(harness.GetDefinition().FindNode("Layers")));
		REQUIRE(node);
		REQUIRE(node->GetLayers().size() == 2);
		CHECK(node->GetLayers()[0].Connected);
		CHECK(node->GetLayers()[0].Weight == 0.25f);
		CHECK(node->GetLayers()[0].Joint == 1);
		// The second layer input is optional and left unconnected; its Joint is empty.
		CHECK_FALSE(node->GetLayers()[1].Connected);
		CHECK(node->GetLayers()[1].Weight == 0.75f);
		CHECK(node->GetLayers()[1].Joint == c_NoJoint);
		REQUIRE(node->GetEvents().size() == 1);
		CHECK(node->GetEvents()[0].ID == MakeAnimationID("Step"));
		CHECK(node->GetEvents()[0].Time == 0.5f);
		// The Elbow feathers between the Shoulder (0) and the Wrist (1).
		REQUIRE(node->GetMaskWeights().size() == 3);
		CHECK(node->GetMaskWeights()[0] == 0.0f);
		CHECK(node->GetMaskWeights()[1] == doctest::Approx(0.5f));
		CHECK(node->GetMaskWeights()[2] == 1.0f);
		harness.Update(0.1f);
		CHECK(std::vector<JointPose>(harness.GetPose().begin(), harness.GetPose().end()) == skeleton->GetRestPose());
	}

	TEST_CASE("Bone masks feather along chains")
	{
		constexpr float c_F = AnimationGraphBoneMaskWeight::c_Feather;
		const std::vector<JointIndex> parents { c_NoJoint, 0, 1, 2, 3 };
		std::vector<float> weights { 0.0f, c_F, c_F, 1.0f, c_F };
		AnimationGraphBinding::FeatherWeights(parents, weights);
		CHECK(weights[0] == 0.0f);
		CHECK(weights[1] == doctest::Approx(1.0f / 3.0f));
		CHECK(weights[2] == doctest::Approx(2.0f / 3.0f));
		CHECK(weights[3] == 1.0f);
		// Below the last weighted joint: its weight; above every weighted joint: 0.
		CHECK(weights[4] == 1.0f);
		std::vector<float> orphan { c_F, 0.5f };
		const std::vector<JointIndex> pair { c_NoJoint, 0 };
		AnimationGraphBinding::FeatherWeights(pair, orphan);
		CHECK(orphan == std::vector<float> { 0.0f, 0.5f });
	}

	TEST_CASE("Bone mask task lists have a fixed capacity and refuse what does not fit")
	{
		BoneMaskTaskList list;
		CHECK_FALSE(list.HasTasks());
		CHECK(list.GetLastTaskIndex() == BoneMaskTask::c_NoTask);
		CHECK(list.IsValid());
		// The empty list weighs every joint fully: blending from it starts with a generated mask of weight 1.
		CHECK(list.BlendTo(BoneMaskTaskList(BoneMaskTask::MakeMask(0)), 0.5f));
		REQUIRE(list.GetCount() == 3);
		CHECK(list.GetTask(0) == BoneMaskTask::MakeGenerated(1.0f));
		CHECK(list.GetTask(1) == BoneMaskTask::MakeMask(0));
		CHECK(list.GetTask(2) == BoneMaskTask::MakeBlend(0, 1, 0.5f));
		CHECK(list.IsValid());
		const BoneMaskTaskList blended = list;
		CHECK_FALSE(list.BlendTo(BoneMaskTaskList(), 1.5f));
		CHECK(list == blended);

		BoneMaskTaskList full;
		for (uint32_t index = 0; index < BoneMaskTaskList::c_MaxTasks; index++)
			CHECK(full.Add(BoneMaskTask::MakeMask(0)));
		const BoneMaskTaskList before = full;
		CHECK_FALSE(full.Add(BoneMaskTask::MakeMask(0)));
		CHECK_FALSE(full.CombineWith(blended));
		CHECK_FALSE(full.BlendToGeneratedMask(0.5f, 0.5f));
		CHECK(full == before);

		CHECK(list.BlendToGeneratedMask(0.25f, 1.0f));
		CHECK(list == BoneMaskTaskList(BoneMaskTask::MakeGenerated(0.25f)));
	}

	TEST_CASE("Animation transforms invert and compose")
	{
		const AnimationTransform world { glm::vec3(1.0f, 2.0f, 3.0f), glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f)) };
		const glm::vec3 point(0.5f, -1.0f, 2.0f);
		const glm::vec3 there = world.TransformPoint(point);
		CHECK(there.x == doctest::Approx(3.0f));
		CHECK(there.y == doctest::Approx(1.0f));
		CHECK(there.z == doctest::Approx(2.5f));
		const glm::vec3 back = world.GetInverse().TransformPoint(there);
		CHECK(back.x == doctest::Approx(point.x));
		CHECK(back.y == doctest::Approx(point.y));
		CHECK(back.z == doctest::Approx(point.z));
		const AnimationTransform identity = world.Compose(world.GetInverse());
		CHECK(glm::length(identity.Translation) == doctest::Approx(0.0f));
		CHECK(std::abs(identity.Rotation.w) == doctest::Approx(1.0f));
		const glm::vec3 direction = world.TransformDirection(glm::vec3(1.0f, 0.0f, 0.0f));
		CHECK(direction.z == doctest::Approx(-1.0f));
	}

	TEST_CASE("Sampled events carry their type")
	{
		SampledEventBuffer events(1);
		SampledEvent foot;
		foot.EventType = AnimationEventType::Foot;
		foot.Foot = FootPhase::LeftFootDown;
		REQUIRE(events.Add(foot));
		CHECK(events.GetEvents()[0].EventType == AnimationEventType::Foot);
		CHECK(events.GetEvents()[0].Foot == FootPhase::LeftFootDown);
		CHECK(events.GetEvents()[0].Rule == TransitionRule::AllowTransition);
		CHECK(SampledEvent().EventType == AnimationEventType::ID);
	}
}
