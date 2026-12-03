#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Asset/AssetTestUtils.h"
#include "Strata/Animation/AnimationClipSetup.h"
#include "Strata/Animation/AnimationComponents.h"
#include "Strata/Animation/AnimationGraphResources.h"
#include "Strata/Animation/AnimationSystem.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/ClipNode.h"
#include "Strata/Animation/RootMotion.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Core/Log.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"
#include "TestHelpers.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// Graphs whose Clip nodes play clip setups (.stclip): the setups bound to their clips by AnimationGraphResources, as the
// Animation system and previews make instances, their loop and root motion options, and their events reaching listeners.
namespace
{

	using Json = nlohmann::json;

	constexpr uint64_t c_LoopingSetup = 0xA3C1;
	constexpr uint64_t c_HeldSetup = 0xA3C2;   // Neither loops nor samples root motion
	constexpr uint64_t c_OrphanSetup = 0xA3C3; // Names a clip the project does not have
	constexpr uint64_t c_LoopingGraph = 0xA3D1;
	constexpr uint64_t c_HeldGraph = 0xA3D2;
	constexpr uint64_t c_OrphanGraph = 0xA3D3;
	constexpr uint64_t c_MissingClip = 0xA3E0;

	std::string HandleText(uint64_t handle)
	{
		return fmt::format("{:016X}", handle);
	}

	// A setup of `clip`: the left foot down in its first half and the right one in its second (the sync track), a Step at a
	// quarter and a Land at three quarters, and a transition window without an ID over the whole clip (for a clip of 1
	// second).
	AnimationClipSetupData MakeStepsSetup(AssetHandle clip, bool loop = true, bool rootMotion = true)
	{
		AnimationClipSetupData data;
		data.Clip = clip;
		data.Loop = loop;
		data.RootMotion = rootMotion;
		AnimationEventTrack feet;
		feet.Name = "Feet";
		feet.Type = AnimationEventType::Foot;
		feet.Kind = AnimationEventTrackKind::Duration;
		feet.IsSyncTrack = true;
		AnimationClipEvent left;
		left.Duration = 0.5f;
		left.Foot = FootPhase::LeftFootDown;
		AnimationClipEvent right = left;
		right.StartTime = 0.5f;
		right.Foot = FootPhase::RightFootDown;
		feet.Events = { left, right };
		AnimationEventTrack steps;
		steps.Name = "Steps";
		steps.Type = AnimationEventType::ID;
		steps.Kind = AnimationEventTrackKind::Immediate;
		AnimationClipEvent step;
		step.StartTime = 0.25f;
		step.ID = "Step";
		AnimationClipEvent land;
		land.StartTime = 0.75f;
		land.ID = "Land";
		steps.Events = { step, land };
		AnimationEventTrack windows;
		windows.Name = "Windows";
		windows.Type = AnimationEventType::Transition;
		windows.Kind = AnimationEventTrackKind::Duration;
		AnimationClipEvent window;
		window.Duration = 1.0f;
		window.Rule = TransitionRule::AllowTransition;
		windows.Events = { window };
		data.Tracks = { feet, steps, windows };
		return data;
	}

	std::vector<uint8_t> StoreSetup(const AnimationClipSetupData& data)
	{
		std::string error;
		const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(data, &error);
		REQUIRE_MESSAGE(setup, error);
		const std::string text = JsonUtils::Dump(setup->Serialize());
		return std::vector<uint8_t>(text.begin(), text.end());
	}

	// A graph of one Clip node playing `clip` (an imported clip or a clip setup), looping and sampling root motion as far
	// as `clip` allows.
	Json ClipContent(uint64_t clip, bool loop = true)
	{
		return GraphContentJson(Json::array({ NodeJson("Clip", "Clip", { { "Clip", HandleText(clip) }, { "Loop", loop } }) }),
			Json::array({ LinkJson("Clip", "$Result", "Pose") }));
	}

	std::vector<uint8_t> StoreGraph(const Json& content)
	{
		const std::string text = JsonUtils::Dump(GraphControllerJson(content));
		return std::vector<uint8_t>(text.begin(), text.end());
	}

	const ClipNode* FindClipNode(const AnimationGraphInstance& instance)
	{
		const GraphNodeIndex index = instance.GetDefinition().FindNode("Clip");
		REQUIRE(index != c_NoGraphNode);
		return dynamic_cast<const ClipNode*>(instance.GetNode(index));
	}

	// A playing scene over the arm's assets, the three setups and a graph playing each.
	class SetupScene
	{
	public:
		explicit SetupScene(bool preloadClips = true)
		{
			AssetManager::SetActive(Manager);
			AddAnimationTestAssets(*Manager, false);
			Manager->AddStored(c_LoopingSetup, AssetType::AnimationClipSetup, StoreSetup(MakeStepsSetup(UUID(AnimationTestAssets::Wave))), "Arm/Steps.stclip");
			Manager->AddStored(c_HeldSetup, AssetType::AnimationClipSetup, StoreSetup(MakeStepsSetup(UUID(AnimationTestAssets::Wave), false, false)),
				"Arm/Held.stclip");
			Manager->AddStored(c_OrphanSetup, AssetType::AnimationClipSetup, StoreSetup(MakeStepsSetup(UUID(c_MissingClip))), "Arm/Orphan.stclip");
			Manager->AddStored(c_LoopingGraph, AssetType::AnimationController, StoreGraph(ClipContent(c_LoopingSetup)), "Arm/Steps.stanimator");
			Manager->AddStored(c_HeldGraph, AssetType::AnimationController, StoreGraph(ClipContent(c_HeldSetup)), "Arm/Held.stanimator");
			Manager->AddStored(c_OrphanGraph, AssetType::AnimationController, StoreGraph(ClipContent(c_OrphanSetup)), "Arm/Orphan.stanimator");
			for (const uint64_t handle : { AnimationTestAssets::Skeleton, c_LoopingSetup, c_HeldSetup, c_OrphanSetup, c_LoopingGraph, c_HeldGraph, c_OrphanGraph })
				REQUIRE(Manager->LoadAssetSync(UUID(handle)));
			if (preloadClips)
				REQUIRE(Manager->LoadAssetSync(UUID(AnimationTestAssets::Wave)));
		}

		~SetupScene()
		{
			if (SceneRef->IsRunning())
				SceneRef->OnRuntimeStop();
			AssetManager::SetActive(nullptr);
		}

		SetupScene(const SetupScene&) = delete;
		SetupScene& operator=(const SetupScene&) = delete;

		Entity CreateAnimator(const std::string& name, uint64_t controller)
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
			REQUIRE(System());
		}

		void Update(float seconds) { SceneRef->OnUpdateRuntime(seconds); }

		AnimationSystem* System() const { return SceneRef->GetSystem<AnimationSystem>(); }

		Ref<FakeAssetManager> Manager = CreateRef<FakeAssetManager>();
		Ref<Scene> SceneRef = CreateRef<Scene>("Setups");
	};

}

TEST_SUITE("Animation.Graph.ClipSetup")
{
	TEST_CASE("A Clip node plays a clip setup in a scene, and the setup's events reach listeners once each, in order")
	{
		SetupScene scene;
		Entity looping = scene.CreateAnimator("Looping", c_LoopingGraph);
		Entity held = scene.CreateAnimator("Held", c_HeldGraph);
		scene.Start();
		IAnimationEventSource* events = scene.SceneRef->GetService<IAnimationEventSource>();
		REQUIRE(events);
		std::vector<std::string> loopingHeard;
		std::vector<std::string> heldHeard;
		const AnimationEventListenerID listener = events->AddAnimationEventListener([&](const AnimationEventInfo& info)
		{
			CHECK(info.State.empty());
			(info.AnimatorID == looping.GetUUID() ? loopingHeard : heldHeard).emplace_back(info.Name);
		});
		for (int update = 0; update < 12; update++)
			scene.Update(0.1f);

		// Foot phases come as they start (duration events are reported once), ID events as the playhead passes them, the
		// transition window (it has no ID) not at all; the looping setup starts over after a second, the held one stays at its
		// end without repeating its last events.
		CHECK(loopingHeard == std::vector<std::string> { "LeftFootDown", "Step", "RightFootDown", "Land", "LeftFootDown" });
		CHECK(heldHeard == std::vector<std::string> { "LeftFootDown", "Step", "RightFootDown", "Land" });
		const AnimationGraphInstance* instance = scene.System()->FindGraphInstance(looping);
		REQUIRE(instance);
		const ClipNode* clip = FindClipNode(*instance);
		REQUIRE(clip);
		CHECK(clip->HasClip());
		CHECK(clip->IsLooping());
		CHECK(dynamic_cast<const AnimationClipSetup*>(clip->GetSource()));
		const AnimationGraphInstance* heldInstance = scene.System()->FindGraphInstance(held);
		REQUIRE(heldInstance);
		CHECK_FALSE(FindClipNode(*heldInstance)->IsLooping());
		CHECK_FALSE(FindClipNode(*heldInstance)->IsSamplingRootMotion());
		CHECK(events->RemoveAnimationEventListener(listener));
	}

	TEST_CASE("A graph waits for the clip its clip setup names, plays the new clip after a re-import, and reports a clip that is missing")
	{
		SetupScene scene(false);
		Entity animator = scene.CreateAnimator("Waiting", c_LoopingGraph);
		// The setup is in, its clip is not (loads are finalized only when the test waits for them): the graph waits for it.
		scene.Start();
		for (int update = 0; update < 3; update++)
		{
			scene.Update(0.1f);
			CHECK_FALSE(scene.System()->FindGraphInstance(animator));
		}
		CHECK(scene.Manager->HasPendingLoads());
		for (int attempt = 0; attempt < 4 && !scene.System()->FindGraphInstance(animator); attempt++)
		{
			REQUIRE(scene.Manager->WaitForPendingLoads());
			scene.Update(0.1f);
		}
		const AnimationGraphInstance* instance = scene.System()->FindGraphInstance(animator);
		REQUIRE(instance);
		REQUIRE(FindClipNode(*instance)->HasClip());
		CHECK(FindClipNode(*instance)->GetClip()->GetDuration() == 1.0f);

		// A re-import replaces the clip: the setup is bound to the new one and the instance is made again with it.
		scene.Manager->SetStoredData(UUID(AnimationTestAssets::Wave), CreateWaveClip(2.0f)->Serialize());
		scene.Manager->ReloadAsset(UUID(AnimationTestAssets::Wave));
		for (int attempt = 0; attempt < 4; attempt++)
		{
			REQUIRE(scene.Manager->WaitForPendingLoads());
			scene.Update(0.1f);
			instance = scene.System()->FindGraphInstance(animator);
			if (instance && FindClipNode(*instance)->HasClip() && FindClipNode(*instance)->GetClip()->GetDuration() == 2.0f)
				break;
		}
		REQUIRE(instance);
		REQUIRE(FindClipNode(*instance)->HasClip());
		CHECK(FindClipNode(*instance)->GetClip()->GetDuration() == 2.0f);

		// A setup whose clip the project does not have plays nothing, with a warning naming both.
		LogCapture log;
		Entity orphan = scene.CreateAnimator("Orphan", c_OrphanGraph);
		for (int update = 0; update < 3; update++)
			scene.Update(0.1f);
		const AnimationGraphInstance* orphanInstance = scene.System()->FindGraphInstance(orphan);
		REQUIRE(orphanInstance);
		CHECK_FALSE(FindClipNode(*orphanInstance)->HasClip());
		bool warned = false;
		for (const LogEntry& entry : log.GetEntries())
			warned |= entry.Level == LogLevel::Warn && entry.Message.find("the clip setup") != std::string::npos
				&& entry.Message.find(fmt::format("whose clip {:016X}", c_MissingClip)) != std::string::npos;
		CHECK(warned);
	}

	TEST_CASE("Resolving a graph's resources binds clip setups to their clips and refuses types the property does not take")
	{
		Ref<FakeAssetManager> manager = CreateRef<FakeAssetManager>();
		AddAnimationTestAssets(*manager, true);
		manager->AddStored(c_LoopingSetup, AssetType::AnimationClipSetup, StoreSetup(MakeStepsSetup(UUID(AnimationTestAssets::Wave))), "Arm/Steps.stclip");
		const AnimationNodeRegistry& registry = AnimationNodeRegistry::GetProcessRegistry();

		// An imported clip is what it is; a clip setup is bound to its clip, the same object while neither changes.
		const AnimationGraphResolvedResource clip = AnimationGraphResources::Resolve(manager.get(), registry, { UUID(AnimationTestAssets::Wave), AssetType::AnimationClip });
		CHECK(clip.State == AnimationGraphResourceState::Ready);
		CHECK(clip.LoadedAsset == manager->GetAsset(UUID(AnimationTestAssets::Wave)));
		REQUIRE(manager->LoadAssetSync(UUID(c_LoopingSetup)));
		const AnimationGraphResolvedResource setup = AnimationGraphResources::Resolve(manager.get(), registry, { UUID(c_LoopingSetup), AssetType::AnimationClip });
		REQUIRE(setup.State == AnimationGraphResourceState::Ready);
		const AnimationClipSetup* bound = dynamic_cast<const AnimationClipSetup*>(setup.LoadedAsset.get());
		REQUIRE(bound);
		CHECK(bound->IsBound());
		CHECK(bound->GetBoundClip() == manager->GetAsset(UUID(AnimationTestAssets::Wave)));
		CHECK(AnimationGraphResources::Resolve(manager.get(), registry, { UUID(c_LoopingSetup), AssetType::AnimationClip }).LoadedAsset == setup.LoadedAsset);

		// A skeleton where a clip is asked for, a setup where a skeleton is, an unknown asset, no manager.
		const AnimationGraphResolvedResource skeleton = AnimationGraphResources::Resolve(manager.get(), registry, { UUID(AnimationTestAssets::Skeleton), AssetType::AnimationClip });
		CHECK(skeleton.State == AnimationGraphResourceState::Failed);
		CHECK(skeleton.ActualType == AssetType::Skeleton);
		CHECK(skeleton.ExpectedType == AssetType::AnimationClip);
		CHECK(AnimationGraphResources::Resolve(manager.get(), registry, { UUID(c_LoopingSetup), AssetType::Skeleton }).ActualType == AssetType::AnimationClipSetup);
		const AnimationGraphResolvedResource unknown = AnimationGraphResources::Resolve(manager.get(), registry, { UUID(0xBAD), AssetType::AnimationClip });
		CHECK(unknown.State == AnimationGraphResourceState::Failed);
		CHECK(unknown.FailedHandle == UUID(0xBAD));
		CHECK(AnimationGraphResources::Resolve(nullptr, registry, { UUID(AnimationTestAssets::Wave), AssetType::AnimationClip }).State == AnimationGraphResourceState::Failed);
	}

	TEST_CASE("A Clip node that plays nothing says why, and its instance lists it")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Ref<AnimationClip> wave = CreateWaveClip(1.0f);
		wave->Handle = UUID(AnimationTestAssets::Wave);
		const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(MakeStepsSetup(wave->Handle));
		REQUIRE(setup);
		const Ref<const AnimationGraphDefinition> definition = GraphTestHarness::Compile(ClipContent(c_LoopingSetup));
		const GraphNodeIndex clipIndex = definition->FindNode("Clip");
		auto problemsWith = [&](std::vector<Ref<Asset>> resources)
		{
			GraphTestHarness harness(definition, skeleton, resources);
			std::vector<AnimationGraphNodeProblem> problems(harness.GetInstance().GetProblems().begin(), harness.GetInstance().GetProblems().end());
			return problems;
		};

		// Missing (not loaded or refused), a skeleton, a setup not bound to its clip: each named, with the setup's handle.
		const std::string handle = HandleText(c_LoopingSetup);
		const std::vector<std::pair<std::vector<Ref<Asset>>, std::string>> cases {
			{ {}, "is missing" }, { { skeleton }, "is no animation clip" }, { { setup }, "has no keyframes" } };
		for (const auto& [resources, reason] : cases)
		{
			CAPTURE(reason);
			const std::vector<AnimationGraphNodeProblem> problems = problemsWith(resources);
			REQUIRE(problems.size() == 1);
			CHECK(problems[0].Node == clipIndex);
			CHECK(problems[0].Message.find(handle) != std::string::npos);
			CHECK(problems[0].Message.find(reason) != std::string::npos);
		}
		// Bound, it plays: nothing to say.
		CHECK(problemsWith({ std::const_pointer_cast<AnimationClipSetup>(setup->GetBound(wave)) }).empty());

		// A Clip node naming nothing.
		const Ref<const AnimationGraphDefinition> unnamed = GraphTestHarness::Compile(
			GraphContentJson(Json::array({ NodeJson("Clip", "Clip") }), Json::array({ LinkJson("Clip", "$Result", "Pose") })));
		GraphTestHarness harness(unnamed, skeleton);
		REQUIRE(harness.GetInstance().GetProblems().size() == 1);
		CHECK(harness.GetInstance().GetProblems()[0].Message.find("names no clip") != std::string::npos);
	}

	TEST_CASE("A Clip node loops and samples root motion only where both it and its clip setup allow")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const RootMotionSetup rootMotion = RootMotionSetup::Create(*skeleton);
		// The walk moves the shoulder 2 along +Z per second.
		const Ref<AnimationClip> walk = CreateWaveClip(1.0f, 2.0f, "Walk");
		walk->Handle = UUID(AnimationTestAssets::Walk);
		struct Case
		{
			bool NodeLoops;
			bool SetupLoops;
			bool SetupRootMotion;
		};
		for (const Case& test : { Case { true, true, true }, Case { true, false, true }, Case { false, true, false }, Case { true, true, false } })
		{
			CAPTURE(test.NodeLoops);
			CAPTURE(test.SetupLoops);
			CAPTURE(test.SetupRootMotion);
			const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(MakeStepsSetup(walk->Handle, test.SetupLoops, test.SetupRootMotion));
			REQUIRE(setup);
			const std::vector<Ref<Asset>> resources { std::const_pointer_cast<AnimationClipSetup>(setup->GetBound(walk)) };
			GraphTestHarness harness(GraphTestHarness::Compile(ClipContent(c_LoopingSetup, test.NodeLoops)), skeleton, resources);
			harness.GetInstance().SetRootMotion(&rootMotion);
			const PoseNodeResult result = harness.Update(0.25f);
			const ClipNode* node = FindClipNode(harness.GetInstance());
			REQUIRE(node);
			CHECK(node->IsLooping() == (test.NodeLoops && test.SetupLoops));
			CHECK(node->IsSamplingRootMotion() == test.SetupRootMotion);
			CHECK((std::abs(result.RootMotionDelta.Translation.z) > 0.0f) == test.SetupRootMotion);
			// Past the end: a looping clip starts over, another holds its end.
			harness.Update(1.0f);
			CHECK(node->HasLooped() == node->IsLooping());
		}
	}
}
