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

// What the Animation system publishes for graphs whose nodes move joints beyond their clips: no reach (no culling bound),
// and attachments placed once per frame, with the pose the post-physics stage finished.
namespace
{

	using Json = nlohmann::json;

	constexpr uint64_t c_ClipGraph = 0xA3A1;
	constexpr uint64_t c_IKGraph = 0xA3A2;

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
			REQUIRE(Manager->LoadAssetSync(UUID(c_ClipGraph)));
			REQUIRE(Manager->LoadAssetSync(UUID(c_IKGraph)));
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
	TEST_CASE("A graph with nodes that move joints beyond its clips publishes no reach, so its meshes are never culled by it")
	{
		SeamScene scene;
		Entity clip = scene.CreateAnimator("Clip", c_ClipGraph, AnimatorCullingMode::WhenVisible);
		Entity ik = scene.CreateAnimator("IK", c_IKGraph, AnimatorCullingMode::WhenVisible);
		scene.Start();
		scene.Update(0.1f);
		// The clip's reach bounds the wave; foot IK may put the wrist anywhere its probes find ground.
		CHECK(scene.GetPose(clip).Reach.IsValid());
		CHECK_FALSE(scene.GetPose(ik).Reach.IsValid());
		CHECK(scene.GetPose(ik).ReachScale == 0.0f);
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
