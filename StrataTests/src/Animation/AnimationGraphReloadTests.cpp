#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Asset/AssetTestUtils.h"
#include "Strata/Animation/AnimationComponents.h"
#include "Strata/Animation/AnimationController.h"
#include "Strata/Animation/AnimationControllerUpgrade.h"
#include "Strata/Animation/AnimationSystem.h"
#include "Strata/Animation/Graph/AnimationGraphDebug.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"
#include "TestHelpers.h"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// Hot reloads of a graph controller in a playing scene: the instance an animator has plays on while the new graph's
// assets load, and the new instance takes over with its parameters, its state machines' states and where they were,
// and the events it was receiving.
namespace
{

	using Json = nlohmann::json;

	constexpr uint64_t c_ReloadedGraph = 0xA3D1;  // Reloaded during the tests
	constexpr uint64_t c_ReferenceGraph = 0xA3D2; // Never reloaded: what the reloaded one must keep doing
	constexpr uint64_t c_ForcedGraph = 0xA3D3;    // An upgraded version 1 controller (one state machine)
	constexpr uint64_t c_SteppedGraph = 0xA3D4;   // The same, its Walk emitting the graph event Stride
	constexpr uint64_t c_LateWave = 0xA1D1;       // The wave clip again, loaded only when a reloaded graph asks for it

	// A Clip node playing `clip` that emits the graph event Footfall while it plays; `extra` adds a Float parameter.
	Json ClipGraph(uint64_t clip, bool extra)
	{
		Json parameters = Json::array();
		parameters.push_back({ { "Name", "Speed" }, { "Type", "Float" }, { "Default", 1.0 } });
		if (extra)
			parameters.push_back({ { "Name", "Extra" }, { "Type", "Float" }, { "Default", 3.0 } });
		Json events = Json::array();
		events.push_back({ { "EventID", "Footfall" } });
		Json nodes = Json::array();
		nodes.push_back(NodeJson("Clip", "Clip", { { "Clip", fmt::format("{:016X}", clip) }, { "GraphEvents", events } }));
		Json links = Json::array();
		links.push_back(LinkJson("Clip", "$Result", "Pose"));
		return GraphContentJson(nodes, links, parameters);
	}

	std::vector<uint8_t> Store(const Json& content)
	{
		const std::string text = JsonUtils::Dump(GraphControllerJson(content));
		return std::vector<uint8_t>(text.begin(), text.end());
	}

	// Adds the graph event `event` to the Clip node of every state named `state` under `json` (an upgraded document).
	void AddStateGraphEvent(Json& json, const std::string& state, const std::string& event)
	{
		if (json.is_object())
		{
			if (json.contains("Name") && json["Name"] == state && json.contains("Graph"))
			{
				for (Json& node : json["Graph"]["Nodes"])
				{
					if (node["Type"] == "Clip")
						node["Properties"]["GraphEvents"] = Json::array({ Json { { "EventID", event } } });
				}
			}
			for (auto& [key, value] : json.items())
				AddStateGraphEvent(value, state, event);
		}
		else if (json.is_array())
		{
			for (Json& value : json)
				AddStateGraphEvent(value, state, event);
		}
	}

	// Idle (2 s, or the clip `idle`), Walk (1 s) and Jump (0.5 s), without transitions: what plays changes only when asked.
	// With `stride`, Walk emits the graph event Stride while it plays.
	std::vector<uint8_t> StoreForced(uint64_t idle = AnimationTestAssets::Idle, bool stride = false)
	{
		using namespace AnimationTestAssets;
		AnimationControllerData data;
		data.States = { AnimationState { "Idle", UUID(idle), 1.0f, true, {} }, AnimationState { "Walk", UUID(Walk), 1.0f, true, {} },
			AnimationState { "Jump", UUID(Jump), 1.0f, false, {} } };
		std::string document = AnimationControllerUpgrade::Upgrade(data, {}).Document;
		if (stride)
		{
			std::optional<Json> json = JsonUtils::Parse(document);
			REQUIRE(json);
			AddStateGraphEvent(*json, "Walk", "Stride");
			document = JsonUtils::Dump(*json);
		}
		return std::vector<uint8_t>(document.begin(), document.end());
	}

	class ReloadScene
	{
	public:
		ReloadScene()
		{
			AssetManager::SetActive(Manager);
			AddAnimationTestAssets(*Manager, true);
			Manager->AddStored(c_LateWave, AssetType::AnimationClip, CreateWaveClip(1.0f)->Serialize(), "Arm/LateWave");
			Manager->AddStored(c_ReloadedGraph, AssetType::AnimationController, Store(ClipGraph(AnimationTestAssets::Wave, false)), "Arm/Reloaded.stanimator");
			Manager->AddStored(c_ReferenceGraph, AssetType::AnimationController, Store(ClipGraph(AnimationTestAssets::Wave, false)), "Arm/Reference.stanimator");
			Manager->AddStored(c_ForcedGraph, AssetType::AnimationController, StoreForced(), "Arm/Forced.stanimator");
			Manager->AddStored(c_SteppedGraph, AssetType::AnimationController, StoreForced(AnimationTestAssets::Idle, true), "Arm/Stepped.stanimator");
			for (const uint64_t handle : { c_ReloadedGraph, c_ReferenceGraph, c_ForcedGraph, c_SteppedGraph })
				REQUIRE(Manager->LoadAssetSync(UUID(handle)));
		}

		~ReloadScene()
		{
			Manager->OpenGate();
			if (SceneRef->IsRunning())
				SceneRef->OnRuntimeStop();
			AssetManager::SetActive(nullptr);
		}

		ReloadScene(const ReloadScene&) = delete;
		ReloadScene& operator=(const ReloadScene&) = delete;

		Entity CreateAnimator(const std::string& name, uint64_t controller)
		{
			Entity entity = SceneRef->CreateEntity(name);
			AnimatorComponent& animator = entity.AddComponent<AnimatorComponent>();
			animator.Skeleton = UUID(AnimationTestAssets::Skeleton);
			animator.Controller = UUID(controller);
			return entity;
		}

		void Start()
		{
			SceneRef->OnRuntimeStart(SceneRuntimeMode::Play);
			REQUIRE(System());
		}

		void Update(float seconds) { SceneRef->OnUpdateRuntime(seconds); }
		AnimationSystem* System() const { return SceneRef->GetSystem<AnimationSystem>(); }
		IAnimatorControl& Control() const
		{
			IAnimatorControl* control = SceneRef->GetService<IAnimatorControl>();
			REQUIRE(control);
			return *control;
		}

		std::vector<glm::mat4> GetPose(Entity animator) const
		{
			const ISkinningPoses* poses = SceneRef->GetService<ISkinningPoses>();
			REQUIRE(poses);
			SkeletonPose pose;
			REQUIRE(poses->GetPose(animator.GetHandle(), pose));
			return std::vector<glm::mat4>(pose.Joints.begin(), pose.Joints.end());
		}

		// Replaces the graph's document and reloads it, letting only the controller's read through the gate: the clips the
		// new version names wait at the gate (still loading) until the test opens it.
		void ReloadHoldingClips(uint64_t controller, std::vector<uint8_t> document)
		{
			Manager->CloseGate();
			Manager->SetStoredData(UUID(controller), std::move(document));
			Manager->ReloadAsset(UUID(controller));
			Manager->AllowReads(1);
			REQUIRE(Manager->WaitForPendingLoads());
		}

		Ref<FakeAssetManager> Manager = CreateRef<FakeAssetManager>();
		Ref<Scene> SceneRef = CreateRef<Scene>("Reload");
	};

	void CheckSamePose(const std::vector<glm::mat4>& actual, const std::vector<glm::mat4>& expected)
	{
		REQUIRE(actual.size() == expected.size());
		for (size_t joint = 0; joint < expected.size(); joint++)
		{
			CAPTURE(joint);
			for (int column = 0; column < 4; column++)
				CHECK(glm::distance(glm::vec3(actual[joint][column]), glm::vec3(expected[joint][column])) < 1.0e-4f);
		}
	}

	float FindParameter(const std::vector<AnimatorParameterValue>& parameters, const std::string& name)
	{
		for (const AnimatorParameterValue& parameter : parameters)
		{
			if (parameter.Name == name)
				return parameter.Value;
		}
		FAIL("no parameter ", name);
		return 0.0f;
	}

	// The events of a snapshot: each must be Stride (names are copied from what the instance's tracker held), and how many.
	uint32_t CheckStrideEvents(const AnimationGraphSnapshot& snapshot, AnimationEventDebugStatus status)
	{
		uint32_t strides = 0;
		for (uint32_t index = 0; index < snapshot.EventCount; index++)
		{
			const AnimationGraphEventDebug& event = snapshot.Events[index];
			CAPTURE(index);
			CHECK(event.GetName() == "Stride");
			CHECK(event.IsGraphEvent);
			strides += event.Status == status ? 1u : 0u;
		}
		return strides;
	}

}

TEST_SUITE("Animation.Graph.System")
{
	TEST_CASE("A reloaded graph plays on while its new clips load, then the new graph takes over where it was without new events")
	{
		ScopedJobSystem jobs(2, 1); // Loads run on the job system, so a read held at the gate holds no update
		ReloadScene scene;
		Entity reloaded = scene.CreateAnimator("Reloaded", c_ReloadedGraph);
		Entity reference = scene.CreateAnimator("Reference", c_ReferenceGraph);
		scene.Start();
		IAnimationEventSource* events = scene.SceneRef->GetService<IAnimationEventSource>();
		REQUIRE(events);
		uint32_t reloadedFootfalls = 0;
		uint32_t referenceFootfalls = 0;
		const AnimationEventListenerID listener = events->AddAnimationEventListener([&](const AnimationEventInfo& info)
		{
			if (info.Name == "Footfall")
				(info.AnimatorID == reloaded.GetUUID() ? reloadedFootfalls : referenceFootfalls)++;
		});
		AnimationSystem& system = *scene.System();
		IAnimatorControl& control = scene.Control();
		CHECK(control.SetFloat(reloaded, "Speed", 0.5f));
		for (int update = 0; update < 3; update++)
			scene.Update(0.1f);
		CHECK(reloadedFootfalls == 1);
		CheckSamePose(scene.GetPose(reloaded), scene.GetPose(reference));
		const AnimationGraphInstance* before = system.FindGraphInstance(reloaded);
		REQUIRE(before);

		// A new version that plays a clip not loaded yet: until it is in, the instance the animator has plays on (its pose
		// moves with the reference's, it is not waiting), and values set meanwhile carry over.
		scene.ReloadHoldingClips(c_ReloadedGraph, Store(ClipGraph(c_LateWave, true)));
		for (int update = 0; update < 3; update++)
		{
			CAPTURE(update);
			scene.Update(0.1f);
			CHECK(system.FindGraphInstance(reloaded) == before);
			CHECK(system.GetStats().Waiting == 0);
			CHECK(system.GetStats().Advanced == 2);
			CheckSamePose(scene.GetPose(reloaded), scene.GetPose(reference));
			// The parameters answer as the new graph will have them (Extra its default).
			const std::vector<AnimatorParameterValue> parameters = system.GetParameters(reloaded);
			CHECK(parameters.size() == 2);
			CHECK(FindParameter(parameters, "Speed") == 0.5f);
			CHECK(FindParameter(parameters, "Extra") == 3.0f);
		}
		CHECK(control.SetFloat(reloaded, "Speed", 0.25f));

		// The clip comes: the new graph is made, continues the clip where the old one was and keeps the values.
		scene.Manager->OpenGate();
		REQUIRE(scene.Manager->WaitForPendingLoads());
		scene.Update(0.1f);
		const AnimationGraphInstance* after = system.FindGraphInstance(reloaded);
		REQUIRE(after);
		CHECK(after != before);
		CHECK(after->GetUpdateID() == 1);
		CHECK(after->GetDefinition().GetParameters().size() == 2);
		const std::vector<AnimatorParameterValue> parameters = system.GetParameters(reloaded);
		CHECK(FindParameter(parameters, "Speed") == 0.25f);
		CHECK(FindParameter(parameters, "Extra") == 3.0f);
		for (int update = 0; update < 4; update++)
		{
			CAPTURE(update);
			CheckSamePose(scene.GetPose(reloaded), scene.GetPose(reference));
			scene.Update(0.1f);
		}
		// The graph event lasted through the reload: heard once, as the reference's.
		CHECK(reloadedFootfalls == 1);
		CHECK(referenceFootfalls == 1);
		CHECK(events->RemoveAnimationEventListener(listener));
	}

	TEST_CASE("A graph made again resumes its state machines' states where they were; a state played meanwhile starts at its start")
	{
		ReloadScene scene;
		Entity animator = scene.CreateAnimator("Forced", c_ForcedGraph);
		scene.Start();
		IAnimatorControl& control = scene.Control();
		AnimationSystem& system = *scene.System();
		scene.Update(0.1f);
		CHECK(control.Play(animator, "Walk"));
		scene.Update(0.35f);
		CHECK(control.GetNormalizedTime(animator) == doctest::Approx(0.35f).epsilon(1.0e-3));

		// Idle's clip is re-imported: the graph is made again with it, in Walk, 0.35 s into its 1 s.
		scene.Manager->SetStoredData(UUID(AnimationTestAssets::Idle), CreateWaveClip(3.0f, 0.0f, "Idle")->Serialize());
		scene.Manager->ReloadAsset(UUID(AnimationTestAssets::Idle));
		REQUIRE(scene.Manager->WaitForPendingLoads());
		scene.Update(0.1f);
		REQUIRE(system.FindGraphInstance(animator));
		CHECK(system.FindGraphInstance(animator)->GetUpdateID() == 1); // Made again
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Walk"));
		CHECK(control.GetNormalizedTime(animator) == doctest::Approx(0.45f).epsilon(1.0e-3));

		// Again, with Jump played before the new graph is made: Jump plays from its start.
		scene.Manager->SetStoredData(UUID(AnimationTestAssets::Idle), CreateWaveClip(2.0f, 0.0f, "Idle")->Serialize());
		scene.Manager->ReloadAsset(UUID(AnimationTestAssets::Idle));
		REQUIRE(scene.Manager->WaitForPendingLoads());
		CHECK(control.Play(animator, "Jump"));
		scene.Update(0.1f);
		CHECK(system.FindGraphInstance(animator)->GetUpdateID() == 1);
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Jump"));
		CHECK(control.GetNormalizedTime(animator) == doctest::Approx(0.2f).epsilon(1.0e-3)); // 0.1 s of Jump's 0.5 s
	}

	TEST_CASE("A state machine graph debugged and recorded plays states asked for while its reload loads, and goes on after it with its events")
	{
		ScopedJobSystem jobs(2, 1);
		ReloadScene scene;
		Entity animator = scene.CreateAnimator("Stepped", c_SteppedGraph);
		scene.Start();
		IAnimationEventSource* events = scene.SceneRef->GetService<IAnimationEventSource>();
		REQUIRE(events);
		uint32_t strides = 0;
		const AnimationEventListenerID listener = events->AddAnimationEventListener([&](const AnimationEventInfo& info)
		{
			if (info.Name == "Stride" && info.AnimatorID == animator.GetUUID())
				strides++;
		});
		AnimationSystem& system = *scene.System();
		IAnimatorControl& control = scene.Control();
		REQUIRE(system.SetGraphDebugging(animator, true));
		scene.Update(0.1f);
		const Ref<AnimationGraphRecording> recording = system.StartGraphRecording(animator); // Of the instance made
		REQUIRE(recording);
		CHECK(control.Play(animator, "Walk"));
		scene.Update(0.3f);
		CHECK(strides == 1);
		const AnimationGraphInstance* before = system.FindGraphInstance(animator);
		REQUIRE(before);

		// The new version's Idle plays a clip held at the gate: the instance the animator has plays on, takes the states
		// asked for meanwhile at once (Jump, then Walk again from its start) and is debugged and recorded as before.
		scene.ReloadHoldingClips(c_SteppedGraph, StoreForced(c_LateWave, true));
		scene.Update(0.1f);
		CHECK(system.FindGraphInstance(animator) == before);
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Walk"));
		CHECK(control.GetNormalizedTime(animator) == doctest::Approx(0.4f).epsilon(1.0e-3));
		CHECK(control.Play(animator, "Jump"));
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Jump"));
		scene.Update(0.1f);
		CHECK(system.FindGraphInstance(animator) == before);
		CHECK(system.GetStats().Waiting == 0);
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Jump"));
		CHECK(control.GetNormalizedTime(animator) == doctest::Approx(0.2f).epsilon(1.0e-3)); // 0.1 s of Jump's 0.5 s
		// The cut's update still samples Walk's last stretch (Stride from the inactive branch); the next one has no Stride.
		scene.Update(0.1f);
		CHECK(control.GetNormalizedTime(animator) == doctest::Approx(0.4f).epsilon(1.0e-3));
		CHECK(CheckStrideEvents(*system.FindGraphSnapshot(animator), AnimationEventDebugStatus::Exited) == 1);
		CHECK(control.Play(animator, "Walk"));
		scene.Update(0.2f);
		CHECK(system.FindGraphInstance(animator) == before);
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Walk"));
		CHECK(control.GetNormalizedTime(animator) == doctest::Approx(0.2f).epsilon(1.0e-3));
		CHECK(strides == 2); // Walk entered again
		const AnimationGraphSnapshot* snapshot = system.FindGraphSnapshot(animator);
		REQUIRE(snapshot);
		CHECK(snapshot->Definition == before->GetSharedDefinition());
		CHECK(CheckStrideEvents(*snapshot, AnimationEventDebugStatus::Entered) == 1);
		CHECK(recording->GetRestartCount() == 0);
		CHECK(recording->GetRecordedCount() == 5);

		// The clip comes: the new graph takes over in Walk where it was. The debugger and the recording follow it, and Stride,
		// which the old instance was emitting, goes on in the updates after the swap (while the replaced instance is kept)
		// without being heard again.
		scene.Manager->OpenGate();
		REQUIRE(scene.Manager->WaitForPendingLoads());
		for (uint32_t update = 0; update < 3; update++)
		{
			CAPTURE(update);
			scene.Update(0.1f);
			const AnimationGraphInstance* after = system.FindGraphInstance(animator);
			REQUIRE(after);
			CHECK(after != before);
			CHECK(after->GetUpdateID() == update + 1);
			CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Walk"));
			CHECK(control.GetNormalizedTime(animator) == doctest::Approx(0.3f + 0.1f * static_cast<float>(update)).epsilon(1.0e-3));
			snapshot = system.FindGraphSnapshot(animator);
			REQUIRE(snapshot);
			CHECK(snapshot->Update == system.GetUpdateIndex());
			CHECK(snapshot->GraphUpdateID == update + 1);
			CHECK(snapshot->Definition == after->GetSharedDefinition());
			CHECK(CheckStrideEvents(*snapshot, AnimationEventDebugStatus::Continued) == 1);
			CHECK(recording->IsActive());
			CHECK(recording->GetRestartCount() == 1);
			REQUIRE(recording->GetCount() == update + 1);
			CHECK(CheckStrideEvents(recording->Get(update), AnimationEventDebugStatus::Continued) == 1);
		}
		CHECK(strides == 2);
		CHECK(system.StopGraphRecording(animator) == recording);
		CHECK(events->RemoveAnimationEventListener(listener));
	}
}
