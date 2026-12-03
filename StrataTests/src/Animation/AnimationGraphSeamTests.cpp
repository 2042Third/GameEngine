#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/IKTestUtils.h"
#include "Asset/AssetTestUtils.h"
#include "Strata/Animation/AnimationComponents.h"
#include "Strata/Animation/AnimationSystem.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Math/AABB.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"
#include "TestHelpers.h"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// What the Animation system publishes for graphs whose nodes move joints beyond their clips: the clips' reach grown by how far
// the nodes move joints (none when that has no bound: no culling bound), and attachments placed once per frame, with the
// pose the post-physics stage finished.
namespace
{

	using Json = nlohmann::json;

	constexpr uint64_t c_ClipGraph = 0xA3A1;
	constexpr uint64_t c_IKGraph = 0xA3A2;
	constexpr uint64_t c_ReachGraph = 0xA3A3;
	constexpr uint64_t c_OverlayGraph = 0xA3A4;
	constexpr uint64_t c_AdditiveGraph = 0xA3A5;

	Json ClipNode()
	{
		return NodeJson("Clip", "Clip", { { "Clip", fmt::format("{:016X}", AnimationTestAssets::Wave) } });
	}

	// The wave alone.
	Json ClipGraphContent()
	{
		return GraphContentJson(Json::array({ ClipNode() }), Json::array({ LinkJson("Clip", "$Result", "Pose") }));
	}

	// The wave, then foot IK on the wrist (no ground: its probes miss, so the wrist keeps the wave's place), whose task
	// runs after physics.
	Json IKGraphContent()
	{
		return GraphContentJson(Json::array({ ClipNode(), NodeJson("Ground", "FootIK", { { "LeftFoot", "Wrist" }, { "RightFoot", "Wrist" } }) }),
			Json::array({ LinkJson("Clip", "Ground", "Input"), LinkJson("Ground", "$Result", "Pose") }));
	}

	// The wave, then two-bone IK of the wrist towards the elbow (a joint target: the chain turns about the shoulder).
	Json ReachGraphContent()
	{
		return GraphContentJson(Json::array({ ClipNode(), NodeJson("Reach", "TwoBoneIK", { { "Effector", "Wrist" }, { "TargetJoint", "Elbow" } }) }),
			Json::array({ LinkJson("Clip", "Reach", "Input"), LinkJson("Reach", "$Result", "Pose") }));
	}

	// The wave laid over itself by a layer of the blend mode.
	Json LayerGraphContent(const char* blendMode)
	{
		return GraphContentJson(Json::array({ ClipNode(), NodeJson("Over", "Clip", { { "Clip", fmt::format("{:016X}", AnimationTestAssets::Wave) } }),
										NodeJson("Layer", "Layer", { { "BlendMode", blendMode } }), NodeJson("Blend", "LayerBlend") }),
			Json::array({ LinkJson("Over", "Layer", "Input"), LinkJson("Clip", "Blend", "Base"), LinkJson("Layer", "Blend", "Layer0"),
				LinkJson("Blend", "$Result", "Pose") }));
	}

	std::vector<uint8_t> StoreGraph(const Json& content)
	{
		const std::string text = JsonUtils::Dump(GraphControllerJson(content));
		return std::vector<uint8_t>(text.begin(), text.end());
	}

	class SeamScene
	{
	public:
		SeamScene()
		{
			AssetManager::SetActive(Manager);
			AddAnimationTestAssets(*Manager, true);
			Manager->AddStored(c_ClipGraph, AssetType::AnimationController, StoreGraph(ClipGraphContent()), "Arm/Clip.stanimator");
			Manager->AddStored(c_IKGraph, AssetType::AnimationController, StoreGraph(IKGraphContent()), "Arm/IK.stanimator");
			Manager->AddStored(c_ReachGraph, AssetType::AnimationController, StoreGraph(ReachGraphContent()), "Arm/Reach.stanimator");
			Manager->AddStored(c_OverlayGraph, AssetType::AnimationController, StoreGraph(LayerGraphContent("Overlay")), "Arm/Overlay.stanimator");
			Manager->AddStored(c_AdditiveGraph, AssetType::AnimationController, StoreGraph(LayerGraphContent("Additive")), "Arm/Additive.stanimator");
			for (const uint64_t handle : { c_ClipGraph, c_IKGraph, c_ReachGraph, c_OverlayGraph, c_AdditiveGraph })
				REQUIRE(Manager->LoadAssetSync(UUID(handle)));
		}

		~SeamScene()
		{
			if (SceneRef->IsRunning())
				SceneRef->OnRuntimeStop();
			AssetManager::SetActive(nullptr);
		}

		SeamScene(const SeamScene&) = delete;
		SeamScene& operator=(const SeamScene&) = delete;

		Entity CreateAnimator(const std::string& name, uint64_t controller, AnimatorCullingMode culling)
		{
			Entity entity = SceneRef->CreateEntity(name);
			AnimatorComponent& animator = entity.AddComponent<AnimatorComponent>();
			animator.Skeleton = UUID(AnimationTestAssets::Skeleton);
			animator.Controller = UUID(controller);
			animator.CullingMode = culling;
			return entity;
		}

		SkeletonPose GetPose(Entity animator) const
		{
			const ISkinningPoses* poses = SceneRef->GetService<ISkinningPoses>();
			REQUIRE(poses);
			SkeletonPose pose;
			REQUIRE(poses->GetPose(animator.GetHandle(), pose));
			return pose;
		}

		void Start()
		{
			SceneRef->OnRuntimeStart(SceneRuntimeMode::Play);
			REQUIRE(SceneRef->GetSystem<AnimationSystem>());
		}

		void Update(float seconds) { SceneRef->OnUpdateRuntime(seconds); }
		AnimationSystemStats GetStats() const { return SceneRef->GetSystem<AnimationSystem>()->GetStats(); }

		Ref<FakeAssetManager> Manager = CreateRef<FakeAssetManager>();
		Ref<Scene> SceneRef = CreateRef<Scene>("Graph seams");
	};

}

TEST_SUITE("Animation.Graph.System")
{
	TEST_CASE("A graph's reach grows by how far its nodes move joints beyond its clips, and is none when that has no bound")
	{
		SeamScene scene;
		Entity clip = scene.CreateAnimator("Clip", c_ClipGraph, AnimatorCullingMode::WhenVisible);
		Entity ik = scene.CreateAnimator("IK", c_IKGraph, AnimatorCullingMode::WhenVisible);
		Entity reach = scene.CreateAnimator("Reach", c_ReachGraph, AnimatorCullingMode::WhenVisible);
		Entity overlay = scene.CreateAnimator("Overlay", c_OverlayGraph, AnimatorCullingMode::WhenVisible);
		Entity additive = scene.CreateAnimator("Additive", c_AdditiveGraph, AnimatorCullingMode::WhenVisible);
		scene.Start();
		scene.Update(0.1f);
		const SkeletonPose clipPose = scene.GetPose(clip);
		REQUIRE(clipPose.Reach.IsValid());
		REQUIRE(clipPose.ReachScale == doctest::Approx(1.0f));
		auto checkGrown = [&](Entity animator, float distance)
		{
			const SkeletonPose pose = scene.GetPose(animator);
			REQUIRE(pose.Reach.IsValid());
			CheckNear(pose.Reach.Min, clipPose.Reach.Min - glm::vec3(distance), 1.0e-5f);
			CheckNear(pose.Reach.Max, clipPose.Reach.Max + glm::vec3(distance), 1.0e-5f);
			CHECK(pose.ReachScale == clipPose.ReachScale);
		};
		// Foot IK on the wrist: the arm's two bones (1 m each) below the shoulder, plus the pelvis drop (0.4 m by default).
		checkGrown(ik, 2.4f);
		// Two-bone IK of the wrist: the chain below the shoulder.
		checkGrown(reach, 2.0f);
		// An overlay blends between poses of clips the reach holds.
		checkGrown(overlay, 0.0f);
		// An additive layer adds its pose to the base's: no bound, so no reach (never culled).
		CHECK_FALSE(scene.GetPose(additive).Reach.IsValid());
		CHECK(scene.GetPose(additive).ReachScale == 0.0f);
	}

	TEST_CASE("A skeleton's chain below a joint is its longest path of rest-pose bones to a joint under it")
	{
		const Ref<Skeleton> arm = CreateArmSkeleton();
		CHECK(arm->GetChainLengthBelow(0) == doctest::Approx(2.0f));
		CHECK(arm->GetChainLengthBelow(1) == doctest::Approx(1.0f));
		CHECK(arm->GetChainLengthBelow(2) == 0.0f);
		CHECK(arm->GetChainLengthBelow(c_NoJoint) == 0.0f);
		CHECK(arm->GetChainLengthBelow(3) == 0.0f);
	}

	TEST_CASE("Attachments of a graph whose pose waits for physics are placed once per frame, by the finished pose")
	{
		SeamScene scene;
		Entity arm = scene.CreateAnimator("Arm", c_IKGraph, AnimatorCullingMode::AlwaysAnimate);
		Entity hand = scene.SceneRef->CreateEntity("Hand");
		REQUIRE(scene.SceneRef->SetParent(hand, arm));
		hand.AddComponent<AttachToJointComponent>(AttachToJointComponent { arm.GetUUID(), "Wrist" });
		scene.Start();
		for (int frame = 0; frame < 5; frame++)
			scene.Update(0.1f);

		// Moved by something else, the hand goes back to the wrist once: in the update, the pose before the stage would
		// have placed it first, then the stage's pose again.
		hand.GetTransform().Translation = glm::vec3(5.0f, 5.0f, 5.0f);
		hand.MarkModified<TransformComponent>();
		scene.Update(0.1f);
		CHECK(scene.GetStats().PostPhysics == 1);
		CHECK(scene.GetStats().Attachments == 1);
		const SkeletonPose pose = scene.GetPose(arm);
		REQUIRE(pose.Joints.size() == 3);
		CheckNear(hand.GetTransform().Translation, glm::vec3(pose.Joints[2][3]), 1.0e-5f);
	}
}
