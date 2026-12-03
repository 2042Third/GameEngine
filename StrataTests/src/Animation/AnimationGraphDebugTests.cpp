#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/TestGraphNodes.h"
#include "Asset/AssetTestUtils.h"
#include "Strata/Animation/AnimationComponents.h"
#include "Strata/Animation/AnimationController.h"
#include "Strata/Animation/AnimationSystem.h"
#include "Strata/Animation/Graph/AnimationGraphDebug.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "TestHelpers.h"

#if ST_WITH_PHYSICS
	#include "Strata/Physics/PhysicsComponents.h"
#endif

#include <nlohmann/json.hpp>

#include <cmath>
#include <limits>
#include <set>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// The animation system's graph debugging: snapshots of debugged animators, recordings of their updates, and the parameter
// values a debugger sets.
namespace
{

	using Json = nlohmann::json;

	constexpr uint64_t c_DebugGraph = 0xA3D1;

	Json Array(std::initializer_list<Json> items)
	{
		Json array = Json::array();
		for (const Json& item : items)
			array.push_back(item);
		return array;
	}

	std::string HandleText(uint64_t handle)
	{
		return fmt::format("{:016X}", handle);
	}

	// A state machine: Idle plays the wave (the graph event Footfall while it plays), Move blends the wave and the walk by
	// Speed (0 to 1); Idle -> Move while Go is set, over 0.4 s. Tag and Aim are for the setters of every type.
	Json DebugGraphContent()
	{
		const Json idle = { { "Id", "Idle" }, { "Name", "Idle" }, { "Properties", Json::object() },
			{ "Graph", FlowGraphJson(Array({ NodeJson("IdleClip", "Clip", { { "Clip", HandleText(AnimationTestAssets::Wave) }, { "Loop", true },
										 { "GraphEvents", Array({ { { "EventID", "Footfall" } } }) } }) }),
						   Array({ LinkJson("IdleClip", "$Result", "Pose") })) } };
		const Json move = { { "Id", "Move" }, { "Name", "Move" }, { "Properties", Json::object() },
			{ "Graph", FlowGraphJson(Array({ NodeJson("MoveWave", "Clip", { { "Clip", HandleText(AnimationTestAssets::Wave) }, { "Loop", true } }),
										 NodeJson("MoveWalk", "Clip", { { "Clip", HandleText(AnimationTestAssets::Walk) }, { "Loop", true } }),
										 NodeJson("MoveSpeed", "FloatParameter", { { "Parameter", "Speed" } }),
										 { { "Id", "MoveBlend" }, { "Type", "Blend1D" }, { "DynamicInputs", Array({ { { "Value", 0.0 } }, { { "Value", 1.0 } } }) } } }),
						   Array({ LinkJson("MoveSpeed", "MoveBlend", "Parameter"), LinkJson("MoveWave", "MoveBlend", "Source0"),
							   LinkJson("MoveWalk", "MoveBlend", "Source1"), LinkJson("MoveBlend", "$Result", "Pose") })) } };
		const Json go = { { "Id", "Go" }, { "From", "Idle" }, { "To", "Move" }, { "Properties", { { "Duration", 0.4 } } },
			{ "Graph", FlowGraphJson(Array({ NodeJson("GoCondition", "BoolParameter", { { "Parameter", "Go" } }) }),
						   Array({ LinkJson("GoCondition", "$Result", "Condition") })) } };
		const Json machine = { { "Id", "Machine" }, { "Type", "StateMachine" }, { "Properties", Json::object() },
			{ "StateMachine", { { "EntryState", "Idle" }, { "States", Array({ idle, move }) }, { "Transitions", Array({ go }) } } } };
		const Json parameters = Array({ { { "Name", "Go" }, { "Type", "Bool" } }, { { "Name", "Speed" }, { "Type", "Float" } },
			{ { "Name", "Tag" }, { "Type", "ID" } }, { { "Name", "Aim" }, { "Type", "Vector" } } });
		return GraphContentJson(Array({ machine }), Array({ LinkJson("Machine", "$Result", "Pose") }), parameters);
	}

	std::vector<uint8_t> StoreGraph(const Json& content)
	{
		const std::string text = JsonUtils::Dump(GraphControllerJson(content));
		return std::vector<uint8_t>(text.begin(), text.end());
	}

	// A playing scene over the arm's assets with the debug graph.
	class DebugScene
	{
	public:
		DebugScene()
		{
			AssetManager::SetActive(Manager);
			AddAnimationTestAssets(*Manager, true);
			Manager->AddStored(c_DebugGraph, AssetType::AnimationController, StoreGraph(DebugGraphContent()), "Arm/DebugGraph.stanimator");
			REQUIRE(Manager->LoadAssetSync(UUID(c_DebugGraph)));
		}

		~DebugScene()
		{
			if (SceneRef->IsRunning())
				SceneRef->OnRuntimeStop();
			AssetManager::SetActive(nullptr);
		}

		DebugScene(const DebugScene&) = delete;
		DebugScene& operator=(const DebugScene&) = delete;

		Entity CreateAnimator(const std::string& name, uint64_t controller = c_DebugGraph)
		{
			Entity entity = SceneRef->CreateEntity(name);
			AnimatorComponent& animator = entity.AddComponent<AnimatorComponent>();
			animator.Skeleton = UUID(AnimationTestAssets::Skeleton);
			animator.Clip = UUID(AnimationTestAssets::Wave);
			animator.Controller = UUID(controller);
			return entity;
		}

		void Start()
		{
			SceneRef->OnRuntimeStart(SceneRuntimeMode::Play);
			REQUIRE(SceneRef->GetSystem<AnimationSystem>() != nullptr);
		}

		void Update(float seconds) { SceneRef->OnUpdateRuntime(seconds); }

		AnimationSystem& System() const
		{
			AnimationSystem* system = SceneRef->GetSystem<AnimationSystem>();
			REQUIRE(system);
			return *system;
		}

		Ref<FakeAssetManager> Manager = CreateRef<FakeAssetManager>();
		Ref<Scene> SceneRef = CreateRef<Scene>("Debugging");
	};

	GraphParameterValue FloatValue(float value)
	{
		GraphParameterValue parameter;
		parameter.Float = value;
		return parameter;
	}

	GraphParameterValue BoolValue(bool value)
	{
		GraphParameterValue parameter;
		parameter.Bool = value;
		return parameter;
	}

	GraphParameterValue IDValue(AnimationID value)
	{
		GraphParameterValue parameter;
		parameter.ID = value;
		return parameter;
	}

	GraphNodeIndex RequireNode(const AnimationGraphDefinition& definition, std::string_view id)
	{
		const GraphNodeIndex node = definition.FindNode(id);
		REQUIRE_MESSAGE(node != c_NoGraphNode, "No node ", std::string(id));
		return node;
	}

	float NodeWeight(const AnimationGraphSnapshot& snapshot, std::string_view id)
	{
		return snapshot.Nodes[static_cast<size_t>(RequireNode(*snapshot.Definition, id))].Weight;
	}

	// The snapshot shows what the instance's latest update did: its active nodes, parameters and tasks.
	void CheckMatchesInstance(const AnimationGraphSnapshot& snapshot, const AnimationGraphInstance& instance)
	{
		REQUIRE(snapshot.IsPreparedFor(instance.GetDefinition()));
		CHECK(snapshot.GraphUpdateID == instance.GetUpdateID());
		const std::span<const GraphNodeIndex> activeNodes = instance.GetActiveNodes();
		const std::set<GraphNodeIndex> active(activeNodes.begin(), activeNodes.end());
		for (size_t index = 0; index < snapshot.Nodes.size(); index++)
			CHECK_MESSAGE(snapshot.Nodes[index].Active == (active.count(static_cast<GraphNodeIndex>(index)) != 0), instance.GetDefinition().GetNodes()[index].Path);
		REQUIRE(snapshot.Parameters.size() == instance.GetParameters().size());
		for (size_t index = 0; index < snapshot.Parameters.size(); index++)
		{
			CHECK(snapshot.Parameters[index].Float == instance.GetParameters()[index].Float);
			CHECK(snapshot.Parameters[index].Bool == instance.GetParameters()[index].Bool);
		}
		const PoseTaskList& tasks = instance.GetTaskList();
		REQUIRE(snapshot.TaskCount == tasks.GetCount());
		float total = 0.0f;
		for (uint32_t index = 0; index < snapshot.TaskCount; index++)
		{
			const AnimationGraphTaskDebug& task = snapshot.Tasks[index];
			CHECK(std::string(task.Name) == tasks.GetTask(static_cast<PoseTaskIndex>(index)).Name);
			CHECK(task.Node == tasks.GetTask(static_cast<PoseTaskIndex>(index)).Node);
			CHECK(task.Microseconds >= 0.0f);
			total += task.Microseconds;
		}
		CHECK(snapshot.TaskMicroseconds == doctest::Approx(total));
	}

}

TEST_SUITE("Animation.Graph.Debug")
{
	TEST_CASE("Snapshots of a debugged animator match its instance across a run: active nodes, weights, states and events")
	{
		DebugScene scene;
		Entity animator = scene.CreateAnimator("Debugged");
		Entity other = scene.CreateAnimator("Other");
		scene.Start();
		AnimationSystem& system = scene.System();
		// Asked before the graph is made: the snapshot follows the graph once it is.
		REQUIRE(system.SetGraphDebugging(animator, true));
		CHECK(system.IsGraphDebugging(animator));
		CHECK_FALSE(system.FindGraphSnapshot(animator));

		std::set<AnimationEventDebugStatus> footfall;
		bool sawTransition = false;
		const auto step = [&](float seconds)
		{
			scene.Update(seconds);
			const AnimationGraphInstance* instance = system.FindGraphInstance(animator);
			REQUIRE(instance);
			const AnimationGraphSnapshot* snapshot = system.FindGraphSnapshot(animator);
			REQUIRE(snapshot);
			CHECK(snapshot->Update == system.GetUpdateIndex());
			CHECK(snapshot->Posed);
			CHECK(snapshot->DeltaTime == doctest::Approx(seconds));
			CheckMatchesInstance(*snapshot, *instance);

			// The machine is the root: the whole pose; its states and the clips under them share it.
			const AnimationGraphDefinition& definition = *snapshot->Definition;
			CHECK(snapshot->Nodes[static_cast<size_t>(definition.GetRootNode())].Weight == doctest::Approx(1.0f));
			REQUIRE(snapshot->Machines.size() == 1);
			const AnimationGraphMachineDebug& machine = snapshot->Machines[0];
			float states = 0.0f;
			for (const float weight : snapshot->GetStateWeights(machine))
				states += weight;
			CHECK(states == doctest::Approx(1.0f));
			const float idle = NodeWeight(*snapshot, "IdleClip");
			const float wave = NodeWeight(*snapshot, "MoveWave");
			const float walk = NodeWeight(*snapshot, "MoveWalk");
			CHECK(idle + wave + walk == doctest::Approx(1.0f));
			CHECK(snapshot->GetStateWeights(machine)[0] == doctest::Approx(idle));
			for (size_t index = 0; index < snapshot->Nodes.size(); index++)
			{
				if (!snapshot->Nodes[index].Active)
					CHECK(snapshot->Nodes[index].Weight == 0.0f);
			}
			if (machine.TransitionCount > 0)
			{
				sawTransition = true;
				CHECK(machine.Transitions[0].Transition == 0);
				CHECK(machine.Transitions[0].Target == 1);
				CHECK(machine.Transitions[0].Duration == doctest::Approx(0.4f));
				CHECK(snapshot->GetStateWeights(machine)[1] == doctest::Approx(machine.Transitions[0].Weight));
				// Within Move the blend gives the walk a quarter (Speed 0.25).
				CHECK(walk == doctest::Approx(0.25f * (wave + walk)));
			}

			// Value nodes the update used show their values.
			const AnimationGraphNodeDebug& speed = snapshot->Nodes[static_cast<size_t>(RequireNode(definition, "MoveSpeed"))];
			if (speed.Active)
			{
				CHECK(speed.HasValue);
				CHECK(speed.Value.Float == 0.25f);
			}
			// Pose nodes show their time.
			const AnimationGraphNodeDebug& idleClip = snapshot->Nodes[static_cast<size_t>(RequireNode(definition, "IdleClip"))];
			if (idleClip.Active)
				CHECK(idleClip.Duration == doctest::Approx(1.0f));
			for (const AnimationGraphEventDebug& event : snapshot->GetEvents())
			{
				if (event.GetName() == "Footfall")
					footfall.insert(event.Status);
			}
			return snapshot;
		};

		const AnimationGraphSnapshot* snapshot = step(0.1f);
		CHECK(snapshot->Machines[0].ActiveState == 0);
		CHECK(NodeWeight(*snapshot, "IdleClip") == doctest::Approx(1.0f));
		CHECK(footfall.count(AnimationEventDebugStatus::Entered) == 1);
		snapshot = step(0.1f);
		CHECK(footfall.count(AnimationEventDebugStatus::Continued) == 1);
		// The graph's tasks are timed while it is debugged; others' are not.
		CHECK(system.FindGraphInstance(animator)->GetTaskList().IsTimed());
		REQUIRE(system.FindGraphInstance(other));
		CHECK_FALSE(system.FindGraphInstance(other)->GetTaskList().IsTimed());
		CHECK_FALSE(system.FindGraphSnapshot(other));

		CHECK(system.SetGraphParameterValue(animator, "Speed", GraphParameterType::Float, FloatValue(0.25f)));
		CHECK(system.SetGraphParameterValue(animator, "Go", GraphParameterType::Bool, BoolValue(true)));
		for (int update = 0; update < 8; update++)
			step(0.1f);
		CHECK(sawTransition);
		snapshot = system.FindGraphSnapshot(animator);
		CHECK(snapshot->Machines[0].ActiveState == 1);
		CHECK(snapshot->Machines[0].TransitionCount == 0);
		CHECK_FALSE(snapshot->Nodes[static_cast<size_t>(RequireNode(*snapshot->Definition, "IdleClip"))].Active);
		CHECK(footfall.count(AnimationEventDebugStatus::Exited) == 1);

		// Off again: no snapshot, untimed tasks.
		REQUIRE(system.SetGraphDebugging(animator, false));
		CHECK_FALSE(system.IsGraphDebugging(animator));
		CHECK_FALSE(system.FindGraphSnapshot(animator));
		CHECK_FALSE(system.FindGraphInstance(animator)->GetTaskList().IsTimed());
		scene.Update(0.1f);
		CHECK_FALSE(system.FindGraphSnapshot(animator));
	}

	TEST_CASE("Debugging costs nothing until asked, and a snapshot asked for once changes nothing")
	{
		DebugScene scene;
		Entity animator = scene.CreateAnimator("Plain");
		scene.Start();
		AnimationSystem& system = scene.System();
		scene.Update(0.1f);
		const AnimationGraphInstance* instance = system.FindGraphInstance(animator);
		REQUIRE(instance);
		CHECK_FALSE(system.IsGraphDebugging(animator));
		CHECK_FALSE(system.FindGraphSnapshot(animator));
		CHECK_FALSE(system.FindGraphRecording(animator));
		CHECK_FALSE(instance->GetTaskList().IsTimed());
		for (uint32_t task = 0; task < instance->GetTaskList().GetCount(); task++)
			CHECK(instance->GetTaskList().GetTaskMicroseconds(static_cast<PoseTaskIndex>(task)) == 0.0f);

		// Asked once: the latest update's state, the instance as it was (its active list, its parameters).
		const size_t activeNodes = instance->GetActiveNodes().size();
		AnimationGraphSnapshot snapshot;
		REQUIRE(system.CaptureGraphSnapshot(animator, snapshot));
		CHECK(instance->GetActiveNodes().size() == activeNodes);
		CheckMatchesInstance(snapshot, *instance);
		CHECK(snapshot.Update == system.GetUpdateIndex());
		CHECK(snapshot.TaskMicroseconds == 0.0f);
		CHECK_FALSE(system.FindGraphSnapshot(animator));

		// Entities without a graph animator have none.
		Entity empty = scene.SceneRef->CreateEntity("Empty");
		CHECK_FALSE(system.CaptureGraphSnapshot(empty, snapshot));
		CHECK_FALSE(system.SetGraphDebugging(empty, true));
		CHECK_FALSE(system.StartGraphRecording(empty));
		CHECK_FALSE(system.StopGraphRecording(animator));
	}

	TEST_CASE("A recording keeps the last updates of its animator, oldest first, without allocating as it goes")
	{
		DebugScene scene;
		Entity animator = scene.CreateAnimator("Recorded");
		scene.Start();
		AnimationSystem& system = scene.System();
		// Not made yet: nothing to record.
		CHECK_FALSE(system.StartGraphRecording(animator, 5));
		scene.Update(0.1f);
		const Ref<AnimationGraphRecording> recording = system.StartGraphRecording(animator, 5);
		REQUIRE(recording);
		CHECK(system.FindGraphRecording(animator) == recording);
		CHECK(recording->GetCapacity() == 5);
		CHECK(recording->GetCount() == 0);
		CHECK(recording->IsActive());
		// Recording alone snapshots and times the graph.
		CHECK(system.FindGraphInstance(animator)->GetTaskList().IsTimed());

		// The ring's slots were sized when it started: updates are copied into their storage, which stays where it is.
		const auto storage = [&recording]()
		{
			std::set<const void*> nodes;
			for (uint32_t index = 0; index < recording->GetCount(); index++)
				nodes.insert(recording->Get(index).Nodes.data());
			return nodes;
		};
		std::set<const void*> filled;
		std::vector<uint64_t> updates;
		for (int update = 0; update < 8; update++)
		{
			const float speed = 0.1f * static_cast<float>(update);
			REQUIRE(system.SetGraphParameterValue(animator, "Speed", GraphParameterType::Float, FloatValue(speed)));
			scene.Update(1.0f / 60.0f);
			updates.push_back(system.GetUpdateIndex());
			if (recording->GetCount() == 5 && filled.empty())
				filled = storage();
		}
		CHECK(filled.size() == 5);
		CHECK(storage() == filled);
		CHECK(recording->GetCount() == 5);
		CHECK(recording->GetRecordedCount() == 8);
		const int32_t speedParameter = recording->GetDefinition()->FindParameter("Speed");
		REQUIRE(speedParameter >= 0);
		for (uint32_t index = 0; index < recording->GetCount(); index++)
		{
			const AnimationGraphSnapshot& recorded = recording->Get(index);
			CHECK(recorded.Update == updates[3 + index]);
			CHECK(recorded.Parameters[static_cast<size_t>(speedParameter)].Float == doctest::Approx(0.1f * static_cast<float>(3 + index)));
		}

		// Stopped: it keeps what it has, the animator is no longer watched.
		CHECK(system.StopGraphRecording(animator) == recording);
		CHECK_FALSE(recording->IsActive());
		CHECK_FALSE(system.FindGraphRecording(animator));
		CHECK_FALSE(system.FindGraphInstance(animator)->GetTaskList().IsTimed());
		scene.Update(0.1f);
		CHECK(recording->GetRecordedCount() == 8);
		CHECK(recording->Get(4).Update == updates.back());

		// A new recording replaces one under way.
		const Ref<AnimationGraphRecording> first = system.StartGraphRecording(animator, 3);
		const Ref<AnimationGraphRecording> second = system.StartGraphRecording(animator, AnimationGraphRecording::c_MaxCapacity + 10);
		REQUIRE(second);
		CHECK_FALSE(first->IsActive());
		CHECK(second->GetCapacity() == AnimationGraphRecording::c_MaxCapacity);
		scene.Update(0.1f);
		CHECK(first->GetCount() == 0);
		CHECK(second->GetCount() == 1);
	}

	TEST_CASE("A recording restarts with its graph made again, and keeps its updates after the scene stops")
	{
		DebugScene scene;
		Entity animator = scene.CreateAnimator("Reloaded");
		scene.Start();
		AnimationSystem& system = scene.System();
		scene.Update(0.1f);
		const Ref<AnimationGraphRecording> recording = system.StartGraphRecording(animator, 10);
		REQUIRE(recording);
		scene.Update(0.1f);
		scene.Update(0.1f);
		CHECK(recording->GetCount() == 2);
		const Ref<const AnimationGraphDefinition> before = recording->GetDefinition();

		scene.Manager->SetStoredData(UUID(c_DebugGraph), StoreGraph(DebugGraphContent()));
		scene.Manager->ReloadAsset(UUID(c_DebugGraph));
		REQUIRE(scene.Manager->WaitForPendingLoads());
		scene.Update(0.1f);
		REQUIRE(system.FindGraphInstance(animator));
		CHECK(recording->GetDefinition() != before);
		CHECK(recording->GetDefinition() == system.FindGraphInstance(animator)->GetSharedDefinition());
		CHECK(recording->GetRestartCount() == 1);
		CHECK(recording->GetCount() == 1);
		CHECK(recording->Get(0).IsPreparedFor(*recording->GetDefinition()));

		scene.SceneRef->OnRuntimeStop();
		CHECK(recording->GetCount() == 1);
		CHECK(recording->Get(0).Nodes.size() == recording->GetDefinition()->GetNodes().size());
	}

	TEST_CASE("A debugger sets graph parameters of every type, and the setters refuse what the graph does not take")
	{
		DebugScene scene;
		Entity graph = scene.CreateAnimator("Graph");
		Entity stateMachine = scene.CreateAnimator("StateMachine", AnimationTestAssets::Controller);
		scene.Start();
		scene.Update(0.1f);
		AnimationSystem& system = scene.System();
		const AnimationGraphInstance* instance = system.FindGraphInstance(graph);
		REQUIRE(instance);
		const auto parameter = [instance](std::string_view name) { return instance->GetParameters()[static_cast<size_t>(instance->FindParameter(name))]; };

		CHECK(system.SetGraphParameterValue(graph, "Tag", GraphParameterType::ID, IDValue(MakeAnimationID("Left"))));
		CHECK(parameter("Tag").ID == MakeAnimationID("Left"));
		GraphParameterValue aim;
		aim.Vector = glm::vec3(1.0f, 2.0f, 3.0f);
		CHECK(system.SetGraphParameterValue(graph, "Aim", GraphParameterType::Vector, aim));
		CHECK(parameter("Aim").Vector == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(system.SetGraphParameterValue(graph, "Go", GraphParameterType::Bool, BoolValue(true)));
		CHECK(parameter("Go").Bool);

		// Another type, no such parameter, values the type refuses, animators without a graph.
		CHECK_FALSE(system.SetGraphParameterValue(graph, "Tag", GraphParameterType::Float, FloatValue(1.0f)));
		CHECK_FALSE(system.SetGraphParameterValue(graph, "Missing", GraphParameterType::Float, FloatValue(1.0f)));
		CHECK_FALSE(system.SetGraphParameterValue(graph, "Speed", GraphParameterType::Float, FloatValue(std::nanf(""))));
		aim.Vector.y = std::numeric_limits<float>::infinity();
		CHECK_FALSE(system.SetGraphParameterValue(graph, "Aim", GraphParameterType::Vector, aim));
		CHECK(parameter("Aim").Vector == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK_FALSE(system.SetGraphParameterValue(stateMachine, "Speed", GraphParameterType::Float, FloatValue(1.0f)));
	}

#if ST_WITH_PHYSICS
	TEST_CASE("The snapshot of a graph whose tasks wait for physics is complete after the post-physics stage")
	{
		// Loads controllers against the test node registry (Test.Probe) while it lives.
		const AssetLoadFunction* previous = AssetLoaderRegistry::Find(AssetType::AnimationController);
		REQUIRE(previous);
		const AssetLoadFunction restore = *previous;
		AssetLoaderRegistry::Register(AssetType::AnimationController, [](const AssetMetadata&, std::span<const uint8_t> data, std::string* outError) -> Ref<Asset>
		{
			const std::optional<Json> json = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(data.data()), data.size()), outError);
			if (!json)
				return nullptr;
			return AnimationController::FromJson(*json, GetTestNodeRegistry(), outError);
		});
		{
			DebugScene scene;
			constexpr uint64_t c_ProbeGraph = 0xA3D2;
			const Json content = GraphContentJson(Array({ NodeJson("Rest", "ReferencePose"), NodeJson("Feet", "Test.Probe", { { "MaxDistance", 3.0 } }) }),
				Array({ LinkJson("Rest", "Feet", "Input"), LinkJson("Feet", "$Result", "Pose") }));
			scene.Manager->AddStored(c_ProbeGraph, AssetType::AnimationController, StoreGraph(content), "Arm/DebugProbe.stanimator");
			REQUIRE(scene.Manager->LoadAssetSync(UUID(c_ProbeGraph)));
			Entity ground = scene.SceneRef->CreateEntity("Ground");
			ground.GetTransform().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
			ground.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(50.0f, 0.5f, 50.0f);
			Entity animator = scene.CreateAnimator("Prober", c_ProbeGraph);
			animator.GetTransform().Translation = glm::vec3(0.0f, 2.0f, 0.0f);
			animator.MarkModified<TransformComponent>();
			scene.Start();
			AnimationSystem& system = scene.System();
			scene.Update(0.1f);
			const Ref<AnimationGraphRecording> recording = system.StartGraphRecording(animator, 4);
			REQUIRE(recording);
			scene.Update(0.1f);
			CHECK(system.GetStats().PostPhysics == 1);
			REQUIRE(recording->GetCount() == 1);
			const AnimationGraphSnapshot& recorded = recording->Get(0);
			REQUIRE(recorded.TaskCount > 0);
			bool postPhysics = false;
			for (const AnimationGraphTaskDebug& task : recorded.GetTasks())
			{
				CHECK(task.Complete);
				postPhysics = postPhysics || task.ActualStage == PoseTaskStage::PostPhysics;
			}
			CHECK(postPhysics);
			CHECK(recorded.Posed);
			CheckMatchesInstance(recorded, *system.FindGraphInstance(animator));
		}
		AssetLoaderRegistry::Register(AssetType::AnimationController, restore);
	}
#endif

	TEST_CASE("Snapshots and recordings outlive the definitions' assets and refuse snapshots of other graphs")
	{
		DebugScene scene;
		Entity animator = scene.CreateAnimator("Graph");
		scene.Start();
		scene.Update(0.1f);
		AnimationSystem& system = scene.System();
		AnimationGraphSnapshot snapshot;
		REQUIRE(system.CaptureGraphSnapshot(animator, snapshot));
		AnimationGraphRecording recording(snapshot.Definition, 2);
		CHECK(recording.Add(snapshot));
		AnimationGraphSnapshot stranger;
		stranger.Prepare(nullptr);
		CHECK_FALSE(recording.Add(stranger));
		CHECK(recording.GetCount() == 1);
		CHECK(std::string(AnimationEventDebugStatusToString(AnimationEventDebugStatus::Exited)) == "Exited");
	}
}
