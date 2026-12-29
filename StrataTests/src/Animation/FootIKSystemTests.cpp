#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/IKTestUtils.h"
#include "Asset/AssetTestUtils.h"
#include "Strata/Animation/AnimationComponents.h"
#include "Strata/Animation/AnimationSystem.h"
#include "Strata/Animation/Graph/FootIKNode.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"
#include "TestHelpers.h"

#if ST_WITH_PHYSICS
	#include "Strata/Physics/PhysicsComponents.h"
#endif

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// Foot IK as games run it: the Animation system casts the FootIK node's probes into box3d colliders after physics and
// runs its post-physics task, for animators of any uniform scale, with the node turned on by a real Bool parameter node.
#if ST_WITH_PHYSICS
namespace
{

	using Json = nlohmann::json;

	constexpr uint64_t c_LegsSkeleton = 0xF001;
	constexpr uint64_t c_FootIKGraph = 0xF002;
	constexpr JointIndex c_Pelvis = 1;
	constexpr JointIndex c_LeftFoot = 4;
	constexpr JointIndex c_RightFoot = 7;
	// The legs' ankles stand this high above the character's origin (CreateLegsSkeleton).
	constexpr float c_AnkleHeight = 0.1f;
	constexpr float c_SlopeDegrees = 20.0f;

	// Rest -> FootIK -> result, FootIK's Enable from the Bool parameter Grounded (off by default), blending over half a
	// second, the pelvis moving at once.
	Json FootIKGraphContent(float gapWidth)
	{
		Json nodes = Json::array();
		nodes.push_back(NodeJson("Rest", "ReferencePose"));
		nodes.push_back(NodeJson("Grounded", "BoolParameter", { { "Parameter", "Grounded" } }));
		nodes.push_back(NodeJson("Feet", "FootIK", { { "LeftFoot", "Foot.L" }, { "RightFoot", "Foot.R" }, { "Pelvis", "Pelvis" }, { "MaxStepDown", 0.5 },
			{ "MaxPelvisDrop", 0.4 }, { "PelvisSpeed", 0.0 }, { "GapWidth", gapWidth }, { "BlendInTime", 0.5 }, { "BlendOutTime", 0.5 } }));
		Json links = Json::array();
		links.push_back(LinkJson("Rest", "Feet", "Input"));
		links.push_back(LinkJson("Grounded", "Feet", "Enable"));
		links.push_back(LinkJson("Feet", "$Result", "Pose"));
		Json parameters = Json::array();
		parameters.push_back({ { "Name", "Grounded" }, { "Type", "Bool" }, { "Default", false } });
		return GraphContentJson(nodes, links, parameters);
	}

	// A playing scene of static box colliders and animators of the legs, at a uniform scale: every length of the ground
	// below is scaled with the animators, so their poses (in their model space) are the same at any scale.
	class FootIKScene
	{
	public:
		explicit FootIKScene(float scale, float gapWidth = 0.25f)
			: m_Scale(scale)
		{
			AssetManager::SetActive(Manager);
			Manager->AddStored(c_LegsSkeleton, AssetType::Skeleton, CreateLegsSkeleton()->Serialize(), "Legs/Skeleton");
			const std::string text = JsonUtils::Dump(GraphControllerJson(FootIKGraphContent(gapWidth)));
			Manager->AddStored(c_FootIKGraph, AssetType::AnimationController, std::vector<uint8_t>(text.begin(), text.end()), "Legs/FootIK.stanimator");
			REQUIRE(Manager->LoadAssetSync(UUID(c_LegsSkeleton)));
			REQUIRE(Manager->LoadAssetSync(UUID(c_FootIKGraph)));
		}

		~FootIKScene()
		{
			if (SceneRef->IsRunning())
				SceneRef->OnRuntimeStop();
			AssetManager::SetActive(nullptr);
		}

		FootIKScene(const FootIKScene&) = delete;
		FootIKScene& operator=(const FootIKScene&) = delete;

		// A static box whose top face's center is at `top` (world), turned about Z by `angle`.
		void AddGround(const glm::vec3& top, const glm::vec3& halfExtents, float angle = 0.0f)
		{
			Entity box = SceneRef->CreateEntity("Ground");
			const glm::quat rotation = glm::angleAxis(angle, glm::vec3(0.0f, 0.0f, 1.0f));
			box.GetTransform().Translation = top - rotation * glm::vec3(0.0f, halfExtents.y, 0.0f);
			box.GetTransform().Rotation = rotation;
			box.MarkModified<TransformComponent>();
			box.AddComponent<BoxColliderComponent>().HalfExtents = halfExtents;
		}

		Entity AddLegs(const std::string& name, const glm::vec3& position, AnimatorCullingMode culling = AnimatorCullingMode::AlwaysAnimate)
		{
			Entity entity = SceneRef->CreateEntity(name);
			entity.GetTransform().Translation = position;
			entity.GetTransform().Scale = glm::vec3(m_Scale);
			entity.MarkModified<TransformComponent>();
			AnimatorComponent& animator = entity.AddComponent<AnimatorComponent>();
			animator.Skeleton = UUID(c_LegsSkeleton);
			animator.Controller = UUID(c_FootIKGraph);
			animator.CullingMode = culling;
			return entity;
		}

		void Start()
		{
			SceneRef->OnRuntimeStart(SceneRuntimeMode::Play);
			REQUIRE(SceneRef->GetSystem<AnimationSystem>());
		}

		void Update(float seconds) { SceneRef->OnUpdateRuntime(seconds); }
		AnimationSystemStats GetStats() const { return SceneRef->GetSystem<AnimationSystem>()->GetStats(); }

		void SetGrounded(Entity legs, bool grounded)
		{
			IAnimatorControl* control = SceneRef->GetService<IAnimatorControl>();
			REQUIRE(control);
			REQUIRE(control->SetBool(legs, "Grounded", grounded));
		}

		// A joint in the animator's model space, as the frame draws it.
		glm::mat4 GetModelJoint(Entity legs, JointIndex joint) const
		{
			const ISkinningPoses* poses = SceneRef->GetService<ISkinningPoses>();
			REQUIRE(poses);
			SkeletonPose pose;
			REQUIRE(poses->GetPose(legs.GetHandle(), pose));
			REQUIRE(joint < pose.Joints.size());
			return pose.Joints[joint];
		}

		glm::vec3 GetModelPosition(Entity legs, JointIndex joint) const { return glm::vec3(GetModelJoint(legs, joint)[3]); }

		// Where the joint is drawn in the world.
		glm::vec3 GetWorldPosition(Entity legs, JointIndex joint) const
		{
			return glm::vec3(SceneRef->GetDrawnTransform(legs) * GetModelJoint(legs, joint)[3]);
		}

		float Scaled(float length) const { return length * m_Scale; }

		Ref<FakeAssetManager> Manager = CreateRef<FakeAssetManager>();
		Ref<Scene> SceneRef = CreateRef<Scene>("Foot IK");
	private:
		float m_Scale = 1.0f;
	};

	// Where the legs' joints are in their model space with the foot IK at `weight`, over ground at `left` and `right` model
	// heights (a step up, or down by at most the pelvis drop); the feet keep the rest pose's place in X and Z.
	void CheckLegs(const FootIKScene& scene, Entity legs, float left, float right, float weight)
	{
		const float pelvisDrop = std::max(std::min(std::min(left, right), 0.0f), -0.4f) * weight;
		CheckNear(scene.GetModelPosition(legs, c_Pelvis), glm::vec3(0.0f, 1.0f + pelvisDrop, 0.0f), 1.0e-4f);
		CheckNear(scene.GetModelPosition(legs, c_LeftFoot), glm::vec3(0.1f, c_AnkleHeight + left * weight, 0.0f), 1.0e-3f);
		CheckNear(scene.GetModelPosition(legs, c_RightFoot), glm::vec3(-0.1f, c_AnkleHeight + right * weight, 0.0f), 1.0e-3f);
	}

}

TEST_SUITE("Animation.Graph.System")
{
	TEST_CASE("FootIK stands legs of any scale on box3d steps and slopes through the system's probes after physics")
	{
		for (const float scale : { 1.0f, 0.5f })
		{
			CAPTURE(scale);
			FootIKScene scene(scale);
			// A floor with a 0.2 m step (scaled with the legs) over x > 0.02, deep enough in Z for two of them.
			scene.AddGround(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(4.0f, 0.5f, 6.0f));
			scene.AddGround(glm::vec3(1.02f, scene.Scaled(0.2f), 0.0f), glm::vec3(1.0f, scene.Scaled(0.1f), 6.0f));
			// The left foot over the step (it climbs it); then the legs standing on the step with the right foot over the
			// floor (the pelvis drops for it).
			Entity climber = scene.AddLegs("Climber", glm::vec3(0.0f, 0.0f, -3.0f));
			Entity stander = scene.AddLegs("Stander", glm::vec3(0.0f, scene.Scaled(0.2f), 3.0f));
			// A 20 degree slope through (20, 0, 0) rising along +X.
			scene.AddGround(glm::vec3(20.0f, 0.0f, 0.0f), glm::vec3(4.0f, 0.5f, 4.0f), glm::radians(c_SlopeDegrees));
			Entity climbing = scene.AddLegs("Slope", glm::vec3(20.0f, 0.0f, 0.0f));
			// The right foot over a drop deeper than MaxStepDown (0.6 > 0.5, scaled): its probe reaches no ground, so the foot
			// keeps the animation's place (the probe's length is the world's: its reach scales with the legs).
			scene.AddGround(glm::vec3(40.0f, scene.Scaled(-0.6f), 0.0f), glm::vec3(4.0f, 0.5f, 4.0f));
			scene.AddGround(glm::vec3(41.02f, 0.0f, 0.0f), glm::vec3(1.0f, 0.5f, 4.0f));
			Entity edge = scene.AddLegs("Edge", glm::vec3(40.0f, 0.0f, 0.0f));
			// Legs nobody sees: they cast nothing.
			Entity unseen = scene.AddLegs("Unseen", glm::vec3(0.0f, 0.0f, 0.0f), AnimatorCullingMode::WhenVisible);
			const std::vector<Entity> seen = { climber, stander, climbing, edge };
			scene.Start();

			// Off: no probes, the rest pose.
			scene.Update(0.25f);
			CHECK(scene.GetStats().Probes == 0);
			CheckLegs(scene, climber, 0.2f, 0.0f, 0.0f);
			// On (the Grounded parameter, read by a BoolParameter node): it blends in over half a second, two probes per
			// animator that is seen, and level ones around the two feet whose ground is below the character's: one a line, and the
			// other way too where it met something. The slope's lower foot has the slope beside it on two lines; the stander's right
			// foot the step, 0.02 m from the legs' middle at every scale, on two lines (on one at half the size). The edge's right foot
			// has no ground: nothing is cast around it.
			const auto checkProbes = [&]()
			{
				CHECK(scene.GetStats().Probes == 2 * seen.size() + 5 + (scale == 1.0f ? 5 : 4));
			};
			for (const Entity legs : seen)
				scene.SetGrounded(legs, true);
			scene.SetGrounded(unseen, true);
			scene.Update(0.25f);
			checkProbes();
			CheckLegs(scene, climber, 0.2f, 0.0f, 0.5f);
			scene.Update(0.25f);
			checkProbes();
			CHECK(scene.GetStats().PostPhysics == seen.size());

			CheckLegs(scene, climber, 0.2f, 0.0f, 1.0f);
			CheckLegs(scene, stander, 0.0f, -0.2f, 1.0f);
			CheckLegs(scene, edge, 0.0f, 0.0f, 1.0f);
			const float rise = std::tan(glm::radians(c_SlopeDegrees)) * 0.1f;
			CheckLegs(scene, climbing, rise, -rise, 1.0f);
			// The feet stand on the colliders in the world: an ankle's height above the ground under it.
			const auto checkOnGround = [&](Entity legs, JointIndex foot, auto groundAt)
			{
				const glm::vec3 position = scene.GetWorldPosition(legs, foot);
				CHECK(position.y == doctest::Approx(groundAt(position.x) + scene.Scaled(c_AnkleHeight)).epsilon(1.0e-3));
			};
			checkOnGround(climber, c_LeftFoot, [&](float) { return scene.Scaled(0.2f); });
			checkOnGround(climber, c_RightFoot, [](float) { return 0.0f; });
			checkOnGround(stander, c_LeftFoot, [&](float) { return scene.Scaled(0.2f); });
			checkOnGround(stander, c_RightFoot, [](float) { return 0.0f; });
			for (const JointIndex foot : { c_LeftFoot, c_RightFoot })
			{
				checkOnGround(climbing, foot, [](float x) { return std::tan(glm::radians(c_SlopeDegrees)) * (x - 20.0f); });
				// Turned to the slope.
				const glm::vec3 up = glm::normalize(glm::vec3(scene.GetModelJoint(climbing, foot)[1]));
				CHECK(glm::degrees(std::acos(std::clamp(up.y, -1.0f, 1.0f))) == doctest::Approx(20.0f).epsilon(1.0e-3));
			}

			// Off again: it blends out over half a second.
			scene.SetGrounded(climber, false);
			scene.Update(0.25f);
			CheckLegs(scene, climber, 0.2f, 0.0f, 0.5f);
		}
	}

	TEST_CASE("FootIK passes over a gap no wider than GapWidth, and steps into a wider one once, as without it")
	{
		// The highest and lowest of either foot from the character's ground, and how often one of them jumps, for legs that walk across
		// two blocks with a gap between them that runs along Z, a floor 0.3 m below (lengths in the legs' model space).
		struct Track
		{
			float Highest = 0.0f;
			float Lowest = 0.0f;
			uint32_t Jumps = 0; // By more than 0.05 m between two updates, of both feet
			uint32_t MostProbes = 0;
		};
		constexpr float c_GapWidth = 0.25f;
		const auto walk = [](float gap, float scale, float gapWidth, float yaw = 0.0f)
		{
			FootIKScene scene(scale, gapWidth);
			const float side = scene.Scaled(gap * 0.5f + 1.0f);
			for (const float sign : { -1.0f, 1.0f })
				scene.AddGround(glm::vec3(sign * side, 0.0f, 0.0f), glm::vec3(scene.Scaled(1.0f), scene.Scaled(0.5f), 2.0f));
			scene.AddGround(glm::vec3(0.0f, scene.Scaled(-0.3f), 0.0f), glm::vec3(scene.Scaled(2.0f), 0.1f, 2.0f));
			Entity legs = scene.AddLegs("Walker", glm::vec3(scene.Scaled(-0.8f), 0.0f, 0.0f));
			legs.GetTransform().Rotation = glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f));
			legs.MarkModified<TransformComponent>();
			scene.Start();
			scene.SetGrounded(legs, true);
			scene.Update(0.5f);
			scene.Update(0.5f);
			Track track;
			std::array<float, 2> last { 0.0f, 0.0f };
			for (int step = 0; step <= 160; step++)
			{
				legs.GetTransform().Translation.x = scene.Scaled(-0.8f + 0.01f * static_cast<float>(step));
				legs.MarkModified<TransformComponent>();
				scene.Update(1.0f / 60.0f);
				track.MostProbes = std::max(track.MostProbes, scene.GetStats().Probes);
				for (const size_t foot : { size_t(0), size_t(1) })
				{
					const float height = scene.GetModelPosition(legs, foot == 0 ? c_LeftFoot : c_RightFoot).y - c_AnkleHeight;
					track.Highest = std::max(track.Highest, height);
					track.Lowest = std::min(track.Lowest, height);
					if (step > 0 && std::abs(height - last[foot]) > 0.05f)
						track.Jumps++;
					last[foot] = height;
				}
			}
			return track;
		};
		for (const float scale : { 1.0f, 0.5f })
		{
			CAPTURE(scale);
			for (const float gap : { 0.05f, 0.2f, 0.24f })
			{
				CAPTURE(gap);
				const Track notch = walk(gap, scale, c_GapWidth);
				CHECK(notch.Lowest > -1.0e-3f);
				CHECK(notch.Highest < 1.0e-3f);
				CHECK(notch.Jumps == 0);
				CHECK(notch.MostProbes > 2);
				CHECK(notch.MostProbes <= 2 + 2 * FootIKTask::c_GapProbes);
			}
			// Turned, a line still lies near the way across.
			CHECK(walk(0.2f, scale, c_GapWidth, glm::radians(30.0f)).Lowest > -1.0e-3f);
			// A foot goes into a wider ditch once and comes out once, however little wider it is.
			for (const float gap : { 1.05f * c_GapWidth, 1.125f * c_GapWidth, 1.25f * c_GapWidth, 1.45f * c_GapWidth, 3.0f * c_GapWidth })
			{
				CAPTURE(gap);
				const Track ditch = walk(gap, scale, c_GapWidth);
				const Track without = walk(gap, scale, 0.0f);
				CHECK(ditch.Lowest == doctest::Approx(-0.3f).epsilon(1.0e-2));
				CHECK(ditch.Jumps == 4); // Two feet, in and out
				CHECK(ditch.Jumps == without.Jumps);
				CHECK(ditch.Lowest == without.Lowest);
				CHECK(without.MostProbes == 2);
			}
		}
	}

	TEST_CASE("FootIK steps down stairs between curbs as down open ones")
	{
		// Steps of 0.2 m along X going down between curbs 0.4 m apart, for legs with a GapWidth of 0.35 m: a foot near a riser and a curb is
		// in a corner, not over a gap.
		const auto descend = [](bool curbs)
		{
			FootIKScene scene(1.0f, 0.35f);
			for (int step = 0; step < 4; step++)
				scene.AddGround(glm::vec3(0.2f + 0.4f * static_cast<float>(step), -0.1f * static_cast<float>(step), 0.0f), glm::vec3(0.2f, 0.5f, 1.0f));
			for (const float sign : { -1.0f, 1.0f })
			{
				if (curbs)
					scene.AddGround(glm::vec3(0.8f, 0.1f, sign * 0.25f), glm::vec3(0.8f, 1.0f, 0.05f));
			}
			Entity legs = scene.AddLegs("Walker", glm::vec3(0.1f, 0.0f, 0.12f));
			scene.Start();
			scene.SetGrounded(legs, true);
			scene.Update(0.5f);
			scene.Update(0.5f);
			std::vector<float> heights;
			for (int step = 0; step <= 120; step++)
			{
				const float x = 0.1f + 0.01f * static_cast<float>(step);
				legs.GetTransform().Translation = glm::vec3(x, -0.1f * std::floor(x / 0.4f), 0.12f);
				legs.MarkModified<TransformComponent>();
				scene.Update(1.0f / 60.0f);
				heights.push_back(scene.GetModelPosition(legs, c_LeftFoot).y);
				heights.push_back(scene.GetModelPosition(legs, c_RightFoot).y);
			}
			return heights;
		};
		const std::vector<float> open = descend(false);
		CHECK(*std::min_element(open.begin(), open.end()) < 0.01f); // A foot is a step below the character
		CHECK(descend(true) == open);
	}

	TEST_CASE("FootIK follows a body moved under a foot in the next update: its probes are cast after the step that moved it")
	{
		FootIKScene scene(1.0f);
		// A floor under the right foot (x < 0) and a kinematic platform under the left foot (x > 0.02), its top 0.05 above the
		// floor's.
		scene.AddGround(glm::vec3(-2.0f, 0.0f, 0.0f), glm::vec3(2.0f, 0.5f, 4.0f));
		Entity platform = scene.SceneRef->CreateEntity("Platform");
		constexpr glm::vec3 c_PlatformHalfExtents(0.5f, 0.05f, 1.0f);
		const auto placePlatform = [&](float top)
		{
			platform.GetTransform().Translation = glm::vec3(0.52f, top - c_PlatformHalfExtents.y, 0.0f);
			platform.MarkModified<TransformComponent>();
		};
		placePlatform(0.05f);
		platform.AddComponent<RigidBodyComponent>().Type = RigidBodyType::Kinematic;
		platform.AddComponent<BoxColliderComponent>().HalfExtents = c_PlatformHalfExtents;
		Entity legs = scene.AddLegs("Legs", glm::vec3(0.0f));
		scene.Start();
		scene.SetGrounded(legs, true);
		scene.Update(0.25f);
		scene.Update(0.25f);
		CheckLegs(scene, legs, 0.05f, 0.0f, 1.0f);

		// The platform rises, sinks, and sinks below the floor (the pelvis drops for the left foot): the left foot stands on it
		// in the update after each move, whose physics steps moved it.
		for (const float top : { 0.2f, 0.1f, -0.1f })
		{
			CAPTURE(top);
			placePlatform(top);
			scene.Update(0.25f);
			// Around the foot too while its ground is below the character's: one a line, and the other way on the one that met the
			// floor's edge.
			CHECK(scene.GetStats().Probes == (top < 0.0f ? 2 + 4 : 2));
			// Physics moves a kinematic body to its new transform by a velocity over the step, so it arrives within a tenth of
			// a millimetre of it: the legs are checked to a millimetre (CheckLegs holds the pelvis to a tenth).
			const float pelvisDrop = std::max(std::min(top, 0.0f), -0.4f);
			CheckNear(scene.GetModelPosition(legs, c_Pelvis), glm::vec3(0.0f, 1.0f + pelvisDrop, 0.0f), 1.0e-3f);
			CheckNear(scene.GetModelPosition(legs, c_LeftFoot), glm::vec3(0.1f, c_AnkleHeight + top, 0.0f), 1.0e-3f);
			CheckNear(scene.GetModelPosition(legs, c_RightFoot), glm::vec3(-0.1f, c_AnkleHeight, 0.0f), 1.0e-3f);
		}
	}
}
#endif
