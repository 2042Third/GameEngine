#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/IKTestUtils.h"
#include "Asset/AssetTestUtils.h"
#include "Strata/Animation/AnimationClipSetup.h"
#include "Strata/Animation/AnimationComponents.h"
#include "Strata/Animation/AnimationController.h"
#include "Strata/Animation/AnimationControllerUpgrade.h"
#include "Strata/Animation/AnimationSystem.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"
#include "TestHelpers.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// IAnimatorControl's states on animators whose controller is an animation graph, and upgraded version 1 controllers
// played by the Animation system beside the version 1 controllers they came from.
namespace
{

	constexpr uint64_t c_UpgradedHandle = 0xA3F1; // The locomotion controller, upgraded
	constexpr uint64_t c_ForcedHandle = 0xA3F2;   // Idle, Walk and Jump without transitions but one on a trigger, upgraded
	constexpr uint64_t c_FirstSetupHandle = 0xA3F3; // The clip setups of the upgraded controllers' states with events

	// The upgraded controller, with the clip setups its states' events need (stored and, with `preload`, loaded).
	std::vector<uint8_t> StoreUpgraded(FakeAssetManager& manager, const AnimationControllerData& data, uint64_t& nextSetup, bool preload)
	{
		std::vector<AssetHandle> setups;
		for (const AnimationControllerUpgrade::StateClipSetup& planned : AnimationControllerUpgrade::PlanClipSetups(data))
		{
			std::string error;
			const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(planned.Data, &error);
			REQUIRE_MESSAGE(setup, error);
			const std::string text = JsonUtils::Dump(setup->Serialize());
			const uint64_t handle = nextSetup++;
			manager.AddStored(handle, AssetType::AnimationClipSetup, std::vector<uint8_t>(text.begin(), text.end()), "Arm/" + data.States[planned.State].Name + ".stclip");
			if (preload)
				REQUIRE(manager.LoadAssetSync(UUID(handle)));
			setups.push_back(UUID(handle));
		}
		const std::string document = AnimationControllerUpgrade::Upgrade(data, setups).Document;
		return std::vector<uint8_t>(document.begin(), document.end());
	}

	// Idle, Walk and Jump; only Idle -> Walk on the trigger Go (0.2 s): what plays changes only when asked.
	AnimationControllerData ForcedControllerData()
	{
		using namespace AnimationTestAssets;
		AnimationControllerData data;
		data.Parameters = { AnimationParameter { "Go", AnimationParameterType::Trigger, 0.0f, false } };
		data.States = { AnimationState { "Idle", UUID(Idle), 1.0f, true, {} }, AnimationState { "Walk", UUID(Walk), 1.0f, true, {} },
			AnimationState { "Jump", UUID(Jump), 1.0f, false, {} } };
		AnimationTransition go;
		go.From = 0;
		go.To = 1;
		go.Conditions = { AnimationCondition { 0, AnimationConditionMode::Set, 0.0f } };
		go.Duration = 0.2f;
		data.Transitions = { go };
		return data;
	}

	class SeamScene
	{
	public:
		explicit SeamScene(bool preload = true)
		{
			AssetManager::SetActive(Manager);
			AddAnimationTestAssets(*Manager, preload);
			using namespace AnimationTestAssets;
			uint64_t nextSetup = c_FirstSetupHandle;
			Manager->AddStored(c_UpgradedHandle, AssetType::AnimationController,
				StoreUpgraded(*Manager, CreateLocomotionControllerData(UUID(Idle), UUID(Walk), UUID(Jump)), nextSetup, preload), "Arm/Upgraded.stanimator");
			Manager->AddStored(c_ForcedHandle, AssetType::AnimationController, StoreUpgraded(*Manager, ForcedControllerData(), nextSetup, preload),
				"Arm/Forced.stanimator");
			if (preload)
			{
				REQUIRE(Manager->LoadAssetSync(UUID(c_UpgradedHandle)));
				REQUIRE(Manager->LoadAssetSync(UUID(c_ForcedHandle)));
			}
		}

		~SeamScene()
		{
			if (SceneRef->IsRunning())
				SceneRef->OnRuntimeStop();
			AssetManager::SetActive(nullptr);
		}

		SeamScene(const SeamScene&) = delete;
		SeamScene& operator=(const SeamScene&) = delete;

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
			REQUIRE(SceneRef->GetSystem<AnimationSystem>());
		}

		void Update(float seconds) { SceneRef->OnUpdateRuntime(seconds); }

		std::vector<glm::mat4> GetPose(Entity animator) const
		{
			const ISkinningPoses* poses = SceneRef->GetService<ISkinningPoses>();
			REQUIRE(poses);
			SkeletonPose pose;
			REQUIRE(poses->GetPose(animator.GetHandle(), pose));
			return std::vector<glm::mat4>(pose.Joints.begin(), pose.Joints.end());
		}

		IAnimatorControl& Control() const
		{
			IAnimatorControl* control = SceneRef->GetService<IAnimatorControl>();
			REQUIRE(control);
			return *control;
		}

		Ref<FakeAssetManager> Manager = CreateRef<FakeAssetManager>();
		Ref<Scene> SceneRef = CreateRef<Scene>("States");
	};

}

TEST_SUITE("Animation.Graph.System")
{
	TEST_CASE("Play and CrossFade force a graph animator's states, and the state queries answer for graphs")
	{
		SeamScene scene;
		Entity animator = scene.CreateAnimator("Forced", c_ForcedHandle);
		scene.Start();
		IAnimatorControl& control = scene.Control();
		scene.Update(0.1f);
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Idle"));
		CHECK_FALSE(control.IsInTransition(animator));
		CHECK(control.GetNormalizedTime(animator) == doctest::Approx(0.05f).epsilon(1.0e-3)); // 0.1 s of Idle's 2 s

		// Play cuts: until the next update the queries answer with the request.
		CHECK(control.Play(animator, "Walk"));
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Walk"));
		CHECK(control.GetNormalizedTime(animator) == 0.0f);
		CHECK_FALSE(control.IsInTransition(animator));
		scene.Update(0.25f);
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Walk"));
		CHECK_FALSE(control.IsInTransition(animator));
		CHECK(control.GetNormalizedTime(animator) == doctest::Approx(0.25f).epsilon(1.0e-3));

		// CrossFade blends over its seconds, from the update that starts it (which plays the target at its start, as the
		// machine's own transitions do).
		CHECK(control.CrossFade(animator, "Jump", 0.3f));
		CHECK(control.IsInTransition(animator));
		scene.Update(0.1f);
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Jump"));
		CHECK(control.IsInTransition(animator));
		scene.Update(0.2f);
		CHECK(control.IsInTransition(animator));
		scene.Update(0.15f);
		CHECK_FALSE(control.IsInTransition(animator));

		// A cross-fade into the playing state restarts it and fades in over a frozen pose of what played.
		scene.Update(0.05f);
		CHECK(control.CrossFade(animator, "Jump", 0.2f));
		scene.Update(0.05f);
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Jump"));
		CHECK(control.IsInTransition(animator));
		CHECK(control.GetNormalizedTime(animator) == doctest::Approx(0.1f).epsilon(1.0e-3)); // 0.05 s of Jump's 0.5 s

		// Unknown states, invalid fades and clips are refused and change nothing.
		CHECK_FALSE(control.Play(animator, "Swim"));
		CHECK_FALSE(control.CrossFade(animator, "Walk", -1.0f));
		CHECK_FALSE(control.CrossFade(animator, "Walk", std::nanf("")));
		CHECK_FALSE(control.PlayClip(animator, UUID(AnimationTestAssets::Wave)));
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Jump"));

		// The machine's own transitions keep running after a forced state.
		CHECK(control.Play(animator, "Idle"));
		scene.Update(0.05f);
		CHECK(control.SetTrigger(animator, "Go"));
		scene.Update(0.05f);
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Walk"));
		CHECK(control.IsInTransition(animator));
	}

	TEST_CASE("A state played while a graph animator's controller loads plays once it has loaded")
	{
		SeamScene scene(false);
		Entity animator = scene.CreateAnimator("Loading", c_ForcedHandle);
		scene.Start();
		IAnimatorControl& control = scene.Control();
		// The state's name is checked once the controller has loaded.
		CHECK(control.Play(animator, "Walk"));
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Walk"));
		for (int attempt = 0; attempt < 4; attempt++)
		{
			REQUIRE(scene.Manager->WaitForPendingLoads());
			scene.Update(0.1f);
		}
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Walk"));
		CHECK(control.GetNormalizedTime(animator) > 0.0f);
	}

	TEST_CASE("A graph made again for a re-imported clip keeps its states, and a state played meanwhile plays in the new graph")
	{
		SeamScene scene;
		Entity animator = scene.CreateAnimator("Forced", c_ForcedHandle);
		scene.Start();
		IAnimatorControl& control = scene.Control();
		AnimationSystem& system = *scene.SceneRef->GetSystem<AnimationSystem>();
		scene.Update(0.1f);
		CHECK(control.Play(animator, "Walk"));
		scene.Update(0.1f);
		REQUIRE(system.FindGraphInstance(animator));
		CHECK(system.FindGraphInstance(animator)->GetUpdateID() == 2);

		// Idle's clip is re-imported: the graph is made again with it, in the state it was in (not its entry state, Idle).
		scene.Manager->SetStoredData(UUID(AnimationTestAssets::Idle), CreateWaveClip(3.0f, 0.0f, "Idle")->Serialize());
		scene.Manager->ReloadAsset(UUID(AnimationTestAssets::Idle));
		REQUIRE(scene.Manager->WaitForPendingLoads());
		scene.Update(0.1f);
		REQUIRE(system.FindGraphInstance(animator));
		CHECK(system.FindGraphInstance(animator)->GetUpdateID() == 1); // Made again
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Walk"));

		// Again, and Jump is played after the reload resolved (the call resolves the assets) and before the graph is made again:
		// the new graph plays it, the old one does not take it with it.
		scene.Manager->SetStoredData(UUID(AnimationTestAssets::Idle), CreateWaveClip(2.0f, 0.0f, "Idle")->Serialize());
		scene.Manager->ReloadAsset(UUID(AnimationTestAssets::Idle));
		REQUIRE(scene.Manager->WaitForPendingLoads());
		CHECK(control.Play(animator, "Jump"));
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Jump"));
		scene.Update(0.1f);
		REQUIRE(system.FindGraphInstance(animator));
		CHECK(system.FindGraphInstance(animator)->GetUpdateID() == 1);
		CHECK(control.GetCurrentState(animator) == std::optional<std::string>("Jump"));
		CHECK(control.GetNormalizedTime(animator) == doctest::Approx(0.2f).epsilon(1.0e-3)); // 0.1 s of Jump's 0.5 s
	}

	TEST_CASE("An upgraded version 1 controller plays through the Animation system as the version 1 controller does")
	{
		SeamScene scene;
		Entity version1 = scene.CreateAnimator("Version1", AnimationTestAssets::Controller);
		Entity graph = scene.CreateAnimator("Graph", c_UpgradedHandle);
		scene.Start();
		IAnimatorControl& control = scene.Control();
		// The events of each update, per animator (the graph's come from the clip setups the upgrade made of Walk's events).
		IAnimationEventSource* events = scene.SceneRef->GetService<IAnimationEventSource>();
		REQUIRE(events);
		std::vector<std::string> version1Heard;
		std::vector<std::string> graphHeard;
		const AnimationEventListenerID listener = events->AddAnimationEventListener([&](const AnimationEventInfo& info)
		{
			(info.AnimatorID == graph.GetUUID() ? graphHeard : version1Heard).emplace_back(info.Name);
		});
		uint32_t comparedPoses = 0;
		uint32_t comparedEvents = 0;
		std::vector<std::string> comparedNames;

		// Speed crosses 0.5 during fades, Jump fires from Walk and during a fade and lands by its exit time, Walk starts
		// afresh. Updates of 0.03 s end no fade or clip exactly on an update.
		constexpr float c_Step = 0.03f;
		for (int frame = 0; frame < 160; frame++)
		{
			CAPTURE(frame);
			float speed = -1.0f;
			if (frame == 10 || frame == 15)
				speed = 1.0f;
			else if (frame == 13 || frame == 90)
				speed = 0.0f;
			for (Entity animator : { version1, graph })
			{
				if (speed >= 0.0f)
					CHECK(control.SetFloat(animator, "Speed", speed));
				if (frame == 40 || frame == 92)
					CHECK(control.SetTrigger(animator, "Jump"));
				if (frame == 125)
					CHECK(control.SetFloat(animator, "Speed", 1.0f));
			}
			version1Heard.clear();
			graphHeard.clear();
			scene.Update(c_Step);

			const std::optional<std::string> state = control.GetCurrentState(version1);
			REQUIRE(state);
			CHECK(control.GetCurrentState(graph) == state);
			CHECK(control.IsInTransition(graph) == control.IsInTransition(version1));
			// States entered afresh keep version 1's times (a state entered again while it fades out keeps its time in the
			// graph, where version 1 fades in a second copy from its start), and so their events and, outside fades (version
			// 1 blends its copies, the graph its frozen pose), their poses.
			if (frame < 13 || *state == "Jump" || frame > 125)
			{
				CHECK(control.GetNormalizedTime(graph) == doctest::Approx(control.GetNormalizedTime(version1)).epsilon(1.0e-4));
				CHECK(graphHeard == version1Heard);
				comparedEvents += static_cast<uint32_t>(version1Heard.size());
				for (const std::string& name : graphHeard)
				{
					if (std::find(comparedNames.begin(), comparedNames.end(), name) == comparedNames.end())
						comparedNames.push_back(name);
				}
				if (!control.IsInTransition(version1))
				{
					const std::vector<glm::mat4> expected = scene.GetPose(version1);
					const std::vector<glm::mat4> actual = scene.GetPose(graph);
					REQUIRE(actual.size() == expected.size());
					for (size_t joint = 0; joint < expected.size(); joint++)
					{
						for (int column = 0; column < 4; column++)
							CheckNear(glm::vec3(actual[joint][column]), glm::vec3(expected[joint][column]), 1.0e-4f);
					}
					comparedPoses++;
				}
			}
		}
		CHECK(events->RemoveAnimationEventListener(listener));
		// The windows hold poses of every state and Walk's steps after it starts again at frame 125.
		CHECK(comparedPoses > 20);
		CHECK(comparedEvents >= 2);
		// Both of Walk's events, which the graph hears from the clip setup (.stclip) the upgrade wrote, not from a state.
		std::sort(comparedNames.begin(), comparedNames.end());
		CHECK(comparedNames == std::vector<std::string> { "StepLeft", "StepRight" });
	}
}
