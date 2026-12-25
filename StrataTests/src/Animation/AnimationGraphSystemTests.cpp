#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/TestGraphNodes.h"
#include "Animation/WalkerTestUtils.h"
#include "Asset/AssetTestUtils.h"
#include "Strata/Animation/AnimationComponents.h"
#include "Strata/Animation/AnimationController.h"
#include "Strata/Animation/AnimationPreview.h"
#include "Strata/Animation/AnimationSystem.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/ClipNode.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Core/Log.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"
#include "TestHelpers.h"

#if ST_WITH_PHYSICS
	#include "Strata/Physics/PhysicsComponents.h"
#endif

#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// Animators whose controller is an animation graph (version 2), as the Animation system runs them beside version 1 ones.
namespace
{

	using Json = nlohmann::json;

	constexpr uint64_t c_GraphHandle = 0xA301;
	constexpr uint64_t c_RootMotionGraphHandle = 0xA302;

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

	// A graph that plays a clip (emitting the graph event Footfall while it plays); Reverse plays it backwards, Restart
	// starts it over. Speed is declared for the scripts that set it (no node reads it); `extra` adds a Float parameter.
	Json ClipGraphContent(uint64_t clip, bool extra = false)
	{
		Json parameters = Array({ { { "Name", "Speed" }, { "Type", "Float" }, { "Default", 1.0 } }, { { "Name", "Reverse" }, { "Type", "Bool" } },
			{ { "Name", "Restart" }, { "Type", "Trigger" } } });
		if (extra)
			parameters.push_back({ { "Name", "Extra" }, { "Type", "Float" }, { "Default", 3.0 } });
		return GraphContentJson(Array({ NodeJson("Clip", "Clip", { { "Clip", HandleText(clip) }, { "GraphEvents", Array({ { { "EventID", "Footfall" } } }) } }),
									NodeJson("Reverse", "BoolParameter", { { "Parameter", "Reverse" } }), NodeJson("Restart", "TriggerParameter", { { "Parameter", "Restart" } }) }),
			Array({ LinkJson("Reverse", "Clip", "PlayInReverse"), LinkJson("Restart", "Clip", "ResetTime"), LinkJson("Clip", "$Result", "Pose") }), parameters);
	}

	// The clip graph with three parameters that fill themselves.
	Json MotionGraphContent()
	{
		Json content = ClipGraphContent(AnimationTestAssets::Wave);
		content["Parameters"] = Array({ { { "Name", "Side" }, { "Type", "Float" }, { "Fill", "SidewaysSpeed" } }, { { "Name", "Forward" }, { "Type", "Float" }, { "Fill", "ForwardSpeed" } },
			{ { "Name", "Pace" }, { "Type", "Float" }, { "Fill", "Speed" } } });
		content["Graph"] = GraphContentJson(Array({ NodeJson("Clip", "Clip", { { "Clip", HandleText(AnimationTestAssets::Wave) } }) }), Array({ LinkJson("Clip", "$Result", "Pose") }))["Graph"];
		return content;
	}

	std::vector<uint8_t> StoreGraph(const Json& content)
	{
		const std::string text = JsonUtils::Dump(GraphControllerJson(content));
		return std::vector<uint8_t>(text.begin(), text.end());
	}

	// A playing scene over the arm's assets and two graph controllers: c_GraphHandle plays the wave, c_RootMotionGraphHandle
	// the walk (the shoulder travels 2 along +Z per second).
	class GraphScene
	{
	public:
		explicit GraphScene(bool preload = true)
		{
			AssetManager::SetActive(Manager);
			AddAnimationTestAssets(*Manager, preload);
			Manager->AddStored(c_GraphHandle, AssetType::AnimationController, StoreGraph(ClipGraphContent(AnimationTestAssets::Wave)), "Arm/WaveGraph.stanimator");
			Manager->AddStored(c_RootMotionGraphHandle, AssetType::AnimationController, StoreGraph(ClipGraphContent(AnimationTestAssets::Walk)), "Arm/WalkGraph.stanimator");
			if (preload)
			{
				REQUIRE(Manager->LoadAssetSync(UUID(c_GraphHandle)));
				REQUIRE(Manager->LoadAssetSync(UUID(c_RootMotionGraphHandle)));
			}
		}

		~GraphScene()
		{
			if (SceneRef->IsRunning())
				SceneRef->OnRuntimeStop();
			AssetManager::SetActive(nullptr);
		}

		GraphScene(const GraphScene&) = delete;
		GraphScene& operator=(const GraphScene&) = delete;

		Entity CreateAnimator(const std::string& name, uint64_t clip, uint64_t controller = 0)
		{
			Entity entity = SceneRef->CreateEntity(name);
			AnimatorComponent& animator = entity.AddComponent<AnimatorComponent>();
			animator.Skeleton = UUID(AnimationTestAssets::Skeleton);
			animator.Clip = UUID(clip);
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

		glm::mat4 GetJoint(Entity animator, uint32_t joint) const
		{
			const ISkinningPoses* poses = SceneRef->GetService<ISkinningPoses>();
			REQUIRE(poses);
			SkeletonPose pose;
			REQUIRE(poses->GetPose(animator.GetHandle(), pose));
			REQUIRE(joint < pose.Joints.size());
			return pose.Joints[joint];
		}

		Ref<FakeAssetManager> Manager = CreateRef<FakeAssetManager>();
		Ref<Scene> SceneRef = CreateRef<Scene>("Graphs");
	};

	bool SameMatrices(const glm::mat4& a, const glm::mat4& b, float tolerance)
	{
		for (int column = 0; column < 4; column++)
		{
			for (int row = 0; row < 4; row++)
			{
				if (std::abs(a[column][row] - b[column][row]) > tolerance)
					return false;
			}
		}
		return true;
	}

	float ElbowDegrees(const glm::mat4& elbow)
	{
		return glm::degrees(glm::angle(glm::quat_cast(glm::mat3(elbow))));
	}

	float FindParameter(const std::vector<AnimatorParameterValue>& parameters, std::string_view name)
	{
		for (const AnimatorParameterValue& parameter : parameters)
		{
			if (parameter.Name == name)
				return parameter.Value;
		}
		FAIL("No parameter ", name);
		return 0.0f;
	}

	// Loads controllers against the test node registry (Test.Probe) while it lives.
	class ScopedTestControllerLoader
	{
	public:
		ScopedTestControllerLoader()
		{
			const AssetLoadFunction* previous = AssetLoaderRegistry::Find(AssetType::AnimationController);
			REQUIRE(previous);
			m_Previous = *previous;
			AssetLoaderRegistry::Register(AssetType::AnimationController, [](const AssetMetadata&, std::span<const uint8_t> data, std::string* outError) -> Ref<Asset>
			{
				const std::optional<Json> json = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(data.data()), data.size()), outError);
				if (!json)
					return nullptr;
				return AnimationController::FromJson(*json, GetTestNodeRegistry(), outError);
			});
		}

		~ScopedTestControllerLoader()
		{
			AssetLoaderRegistry::Register(AssetType::AnimationController, m_Previous);
		}

		ScopedTestControllerLoader(const ScopedTestControllerLoader&) = delete;
		ScopedTestControllerLoader& operator=(const ScopedTestControllerLoader&) = delete;
	private:
		AssetLoadFunction m_Previous;
	};

}

TEST_SUITE("Animation.Graph.System")
{
	TEST_CASE("A graph controller plays its clip as a version 1 animator plays it, beside version 1 animators")
	{
		GraphScene scene;
		Entity graph = scene.CreateAnimator("Graph", AnimationTestAssets::Wave, c_GraphHandle);
		Entity clip = scene.CreateAnimator("Clip", AnimationTestAssets::Wave);
		Entity machine = scene.CreateAnimator("Machine", AnimationTestAssets::Wave, AnimationTestAssets::Controller);
		scene.Start();
		for (int update = 0; update < 3; update++)
		{
			scene.Update(0.1f);
			for (uint32_t joint = 0; joint < 3; joint++)
				CHECK(SameMatrices(scene.GetJoint(graph, joint), scene.GetJoint(clip, joint), 1e-6f));
		}
		CHECK(ElbowDegrees(scene.GetJoint(graph, 1)) == doctest::Approx(54.0f).epsilon(1e-3));
		const AnimationSystemStats stats = scene.System()->GetStats();
		CHECK(stats.Graphs == 1);
		CHECK(stats.Evaluated == 3);
		CHECK(stats.PostPhysics == 0);
		CHECK(scene.System()->FindGraphInstance(graph));
		CHECK_FALSE(scene.System()->FindGraphInstance(clip));
		CHECK_FALSE(scene.System()->FindGraphInstance(machine));
		CHECK(scene.Control().GetCurrentState(machine) == std::string("Idle"));

		// States are a state machine's: a graph is in none, and is not told to play one (until graphs have state machines).
		IAnimatorControl& control = scene.Control();
		CHECK(control.GetCurrentState(graph) == std::string());
		CHECK(control.GetNormalizedTime(graph) == 0.0f);
		CHECK_FALSE(control.IsInTransition(graph));
		CHECK_FALSE(control.Play(graph, "Idle"));
		CHECK_FALSE(control.CrossFade(graph, "Idle", 0.1f));
		CHECK_FALSE(control.PlayClip(graph, UUID(AnimationTestAssets::Walk)));
		CHECK(control.GetJointTransform(graph, "Elbow").has_value());

		// Parameters by name and type: Reverse plays the clip backwards from where it is.
		CHECK(control.SetBool(graph, "Reverse", true));
		CHECK_FALSE(control.SetFloat(graph, "Reverse", 1.0f));
		CHECK_FALSE(control.SetBool(graph, "Missing", true));
		CHECK_FALSE(control.SetFloat(graph, "Speed", std::nanf("")));
		CHECK(control.SetFloat(graph, "Speed", 2.0f));
		scene.Update(0.1f);
		CHECK(ElbowDegrees(scene.GetJoint(graph, 1)) == doctest::Approx(36.0f).epsilon(1e-3));
		const std::vector<AnimatorParameterValue> parameters = scene.System()->GetParameters(graph);
		REQUIRE(parameters.size() == 3);
		CHECK(FindParameter(parameters, "Speed") == 2.0f);
		CHECK(FindParameter(parameters, "Reverse") == 1.0f);
		// The trigger restarts the clip, and is consumed.
		CHECK(control.SetTrigger(graph, "Restart"));
		scene.Update(0.1f);
		CHECK(FindParameter(scene.System()->GetParameters(graph), "Restart") == 0.0f);
	}

	TEST_CASE("A graph's root motion moves its animator as the clip's moves a version 1 animator")
	{
		GraphScene scene;
		Entity graph = scene.CreateAnimator("Graph", AnimationTestAssets::Walk, c_RootMotionGraphHandle);
		Entity clip = scene.CreateAnimator("Clip", AnimationTestAssets::Walk);
		for (Entity entity : { graph, clip })
			entity.GetComponent<AnimatorComponent>().ApplyRootMotion = true;
		clip.GetTransform().Translation.x = 5.0f;
		clip.MarkModified<TransformComponent>();
		scene.Start();
		for (int update = 0; update < 8; update++)
			scene.Update(0.1f);
		const glm::vec3 moved = graph.GetTransform().Translation;
		CHECK(moved.z == doctest::Approx(1.6f).epsilon(1e-4));
		CHECK(moved.z == doctest::Approx(clip.GetTransform().Translation.z).epsilon(1e-5));
		// The pose keeps the root where the entity is (its motion went into the transform).
		for (uint32_t joint = 0; joint < 3; joint++)
			CHECK(SameMatrices(scene.GetJoint(graph, joint), scene.GetJoint(clip, joint), 1e-5f));
	}

	TEST_CASE("Graph events reach listeners once when they start, and unseen animators keep their events and root motion")
	{
		GraphScene scene;
		Entity seen = scene.CreateAnimator("Seen", AnimationTestAssets::Walk, c_RootMotionGraphHandle);
		Entity unseen = scene.CreateAnimator("Unseen", AnimationTestAssets::Walk, c_RootMotionGraphHandle);
		for (Entity entity : { seen, unseen })
			entity.GetComponent<AnimatorComponent>().ApplyRootMotion = true;
		unseen.GetComponent<AnimatorComponent>().CullingMode = AnimatorCullingMode::WhenVisible;
		unseen.GetTransform().Translation.x = 5.0f;
		unseen.MarkModified<TransformComponent>();
		scene.Start();
		IAnimationEventSource* events = scene.SceneRef->GetService<IAnimationEventSource>();
		REQUIRE(events);
		std::vector<std::pair<UUID, std::string>> heard;
		const AnimationEventListenerID listener = events->AddAnimationEventListener([&heard](const AnimationEventInfo& info)
		{
			heard.emplace_back(info.AnimatorID, std::string(info.Name));
			CHECK(info.State.empty());
		});
		const glm::mat4 firstPose = [&]()
		{
			scene.Update(0.1f);
			return scene.GetJoint(unseen, 1);
		}();
		for (int update = 0; update < 6; update++)
			scene.Update(0.1f);
		CHECK(scene.System()->GetStats().Culled == 1);
		REQUIRE(heard.size() == 2);
		CHECK(heard[0] == std::make_pair(seen.GetUUID(), std::string("Footfall")));
		CHECK(heard[1] == std::make_pair(unseen.GetUUID(), std::string("Footfall")));
		CHECK(unseen.GetTransform().Translation.z == doctest::Approx(seen.GetTransform().Translation.z).epsilon(1e-6));
		CHECK(seen.GetTransform().Translation.z == doctest::Approx(1.4f).epsilon(1e-4));
		// Its pose stayed the first one; a renderer's report poses it where the other is.
		CHECK(SameMatrices(scene.GetJoint(unseen, 1), firstPose, 0.0f));
		ISkinningPoses* poses = scene.SceneRef->GetService<ISkinningPoses>();
		CHECK(poses->ReportVisible(unseen.GetHandle()));
		scene.Update(0.1f);
		CHECK(scene.System()->GetStats().Culled == 0);
		CHECK(SameMatrices(scene.GetJoint(unseen, 1), scene.GetJoint(seen, 1), 1e-6f));

		// Unseen and paused: a report poses it at its time, without advancing it (no events, no motion).
		scene.Update(0.1f);
		scene.Update(0.1f);
		scene.SceneRef->SetPaused(true);
		const float z = unseen.GetTransform().Translation.z;
		CHECK_FALSE(SameMatrices(scene.GetJoint(unseen, 1), scene.GetJoint(seen, 1), 1e-3f));
		CHECK(poses->ReportVisible(unseen.GetHandle()));
		scene.Update(0.1f);
		CHECK(scene.System()->GetStats().PausedEvaluations == 1);
		CHECK(SameMatrices(scene.GetJoint(unseen, 1), scene.GetJoint(seen, 1), 1e-6f));
		CHECK(unseen.GetTransform().Translation.z == z);
		CHECK(heard.size() == 2);
		CHECK(events->RemoveAnimationEventListener(listener));
	}

	TEST_CASE("Vector, ID and Target parameters are set by name while the graph loads and after, and version 1 controllers refuse them")
	{
		constexpr uint64_t c_ValuesHandle = 0xA303;
		GraphScene scene(false);
		Json content = ClipGraphContent(AnimationTestAssets::Wave);
		content["Parameters"].push_back({ { "Name", "Heading" }, { "Type", "Vector" } });
		content["Parameters"].push_back({ { "Name", "Stance" }, { "Type", "ID" } });
		content["Parameters"].push_back({ { "Name", "Reach" }, { "Type", "Target" } });
		scene.Manager->AddStored(c_ValuesHandle, AssetType::AnimationController, StoreGraph(content), "Arm/ValuesGraph.stanimator");
		Entity graph = scene.CreateAnimator("Graph", AnimationTestAssets::Wave, c_ValuesHandle);
		Entity version1 = scene.CreateAnimator("Version1", AnimationTestAssets::Wave, AnimationTestAssets::Controller);
		scene.Start();
		IAnimatorControl& control = scene.Control();

		// Not loaded: the values wait for the graph (the joint is checked once the skeleton is in).
		const glm::quat turn = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		CHECK(control.SetVector(graph, "Heading", glm::vec3(1.0f, 2.0f, 3.0f)));
		CHECK(control.SetID(graph, "Stance", "Calm"));
		CHECK(control.SetTarget(graph, "Reach", glm::vec3(0.5f, 1.0f, 0.0f), turn * 2.0f));
		for (int attempt = 0; attempt < 4 && !scene.System()->FindGraphInstance(graph); attempt++)
		{
			REQUIRE(scene.Manager->WaitForPendingLoads());
			scene.Update(0.1f);
		}
		const AnimationGraphInstance* instance = scene.System()->FindGraphInstance(graph);
		REQUIRE(instance);
		auto value = [&](std::string_view name) -> const GraphParameterValue&
		{
			const int32_t index = instance->FindParameter(name);
			REQUIRE(index >= 0);
			return instance->GetParameters()[static_cast<size_t>(index)];
		};
		CHECK(value("Heading").Vector == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(value("Stance").ID == MakeAnimationID("Calm"));
		CHECK(value("Reach").Target.TargetKind == AnimationTarget::Kind::Transform);
		CHECK(value("Reach").Target.Transform.Translation == glm::vec3(0.5f, 1.0f, 0.0f));
		CHECK(std::abs(glm::dot(value("Reach").Target.Transform.Rotation, turn) - 1.0f) < 1.0e-5f); // Normalized

		// Loaded: on the instance at once; a joint target, a cleared one, an empty id.
		CHECK(control.SetJointTarget(graph, "Reach", "Elbow", glm::vec3(0.0f, 0.5f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
		CHECK(value("Reach").Target.TargetKind == AnimationTarget::Kind::Joint);
		CHECK(value("Reach").Target.Joint == MakeAnimationID("Elbow"));
		CHECK(value("Reach").Target.UseJointOffset);
		CHECK(value("Reach").Target.Transform.Translation == glm::vec3(0.0f, 0.5f, 0.0f));
		CHECK(control.ClearTarget(graph, "Reach"));
		CHECK_FALSE(value("Reach").Target.IsSet());
		CHECK(control.SetID(graph, "Stance", ""));
		CHECK(value("Stance").ID == c_NoAnimationID);

		// Refused, changing nothing: other types, missing names, values that are not finite, a rotation of no length, a joint
		// the skeleton lacks, and version 1 controllers.
		const float nan = std::nanf("");
		CHECK_FALSE(control.SetVector(graph, "Stance", glm::vec3(1.0f)));
		CHECK_FALSE(control.SetVector(graph, "Missing", glm::vec3(1.0f)));
		CHECK_FALSE(control.SetVector(graph, "Heading", glm::vec3(nan, 0.0f, 0.0f)));
		CHECK_FALSE(control.SetTarget(graph, "Reach", glm::vec3(0.0f), glm::quat(0.0f, 0.0f, 0.0f, 0.0f)));
		CHECK_FALSE(control.SetTarget(graph, "Reach", glm::vec3(0.0f, nan, 0.0f), turn));
		CHECK_FALSE(control.SetJointTarget(graph, "Reach", "Tail", glm::vec3(0.0f), turn));
		CHECK_FALSE(control.SetJointTarget(graph, "Heading", "Elbow", glm::vec3(0.0f), turn));
		CHECK_FALSE(control.SetID(graph, "Heading", "Calm"));
		CHECK(value("Heading").Vector == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK_FALSE(value("Reach").Target.IsSet());
		// The version 1 controller is in (the system looks at the assets once per update): it is known to have no such parameters.
		REQUIRE(scene.Manager->WaitForPendingLoads());
		scene.Update(0.1f);
		CHECK_FALSE(control.SetVector(version1, "Speed", glm::vec3(1.0f)));
		CHECK_FALSE(control.SetID(version1, "Speed", "Calm"));
		CHECK_FALSE(control.SetTarget(version1, "Speed", glm::vec3(0.0f), turn));
		CHECK_FALSE(control.ClearTarget(version1, "Speed"));
	}

	TEST_CASE("A reloaded graph keeps its parameter values, and values given while the controller loads apply")
	{
		GraphScene scene(false);
		Entity graph = scene.CreateAnimator("Graph", AnimationTestAssets::Wave, c_GraphHandle);
		scene.Start();
		// Not loaded: whether it is a graph is not known yet, the values wait for it.
		CHECK(scene.Control().SetFloat(graph, "Speed", 0.75f));
		CHECK(scene.Control().SetBool(graph, "Reverse", true));
		for (int attempt = 0; attempt < 4 && !scene.System()->FindGraphInstance(graph); attempt++)
		{
			REQUIRE(scene.Manager->WaitForPendingLoads());
			scene.Update(0.1f);
		}
		const AnimationGraphInstance* instance = scene.System()->FindGraphInstance(graph);
		REQUIRE(instance);
		std::vector<AnimatorParameterValue> parameters = scene.System()->GetParameters(graph);
		CHECK(FindParameter(parameters, "Speed") == 0.75f);
		CHECK(FindParameter(parameters, "Reverse") == 1.0f);

		// A new version with one more parameter: the values of the others stay, the new one has its default.
		CHECK(scene.Control().SetFloat(graph, "Speed", 0.25f));
		scene.Manager->SetStoredData(UUID(c_GraphHandle), StoreGraph(ClipGraphContent(AnimationTestAssets::Wave, true)));
		scene.Manager->ReloadAsset(UUID(c_GraphHandle));
		REQUIRE(scene.Manager->WaitForPendingLoads());
		scene.Update(0.1f);
		REQUIRE(scene.System()->FindGraphInstance(graph));
		CHECK(scene.System()->FindGraphInstance(graph)->GetDefinition().GetParameters().size() == 4);
		parameters = scene.System()->GetParameters(graph);
		REQUIRE(parameters.size() == 4);
		CHECK(FindParameter(parameters, "Speed") == 0.25f);
		CHECK(FindParameter(parameters, "Reverse") == 1.0f);
		CHECK(FindParameter(parameters, "Extra") == 3.0f);

		// Back to a state machine: the animator plays it, and the graph is gone.
		graph.GetComponent<AnimatorComponent>().Controller = UUID(AnimationTestAssets::Controller);
		REQUIRE(scene.Manager->WaitForPendingLoads());
		for (int attempt = 0; attempt < 4 && scene.Control().GetCurrentState(graph) != std::string("Idle"); attempt++)
		{
			REQUIRE(scene.Manager->WaitForPendingLoads());
			scene.Update(0.1f);
		}
		CHECK(scene.Control().GetCurrentState(graph) == std::string("Idle"));
		CHECK_FALSE(scene.System()->FindGraphInstance(graph));
	}

	TEST_CASE("Parameters fill themselves with how an entity moves over the ground, until the game sets them")
	{
		GraphScene scene;
		constexpr uint64_t c_MotionGraph = 0xA303;
		scene.Manager->AddStored(c_MotionGraph, AssetType::AnimationController, StoreGraph(MotionGraphContent()), "Arm/Motion.stanimator");
		REQUIRE(scene.Manager->LoadAssetSync(UUID(c_MotionGraph)));
		Entity walker = scene.CreateAnimator("Walker", AnimationTestAssets::Wave, c_MotionGraph);
		scene.Start();
		const auto move = [&](const glm::vec3& velocity, int updates)
		{
			for (int update = 0; update < updates; update++)
			{
				walker.GetTransform().Translation += velocity * (1.0f / 60.0f);
				walker.MarkModified<TransformComponent>();
				scene.Update(1.0f / 60.0f);
			}
		};
		const auto check = [&](float side, float forward, float speed)
		{
			const std::vector<AnimatorParameterValue> parameters = scene.System()->GetParameters(walker);
			CHECK(FindParameter(parameters, "Side") == doctest::Approx(side).epsilon(0.01));
			CHECK(FindParameter(parameters, "Forward") == doctest::Approx(forward).epsilon(0.01));
			CHECK(FindParameter(parameters, "Pace") == doctest::Approx(speed).epsilon(0.01));
		};
		scene.Update(1.0f / 60.0f);
		check(0.0f, 0.0f, 0.0f);
		// Facing +z: its right is -x. Rising (a jump) is no walking.
		move(glm::vec3(-1.5f, 3.0f, 2.0f), 12);
		check(1.5f, 2.0f, 2.5f);
		// Turned a quarter to the left it faces +x: the same way over the ground is now back and to its right.
		walker.GetTransform().Rotation = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
		move(glm::vec3(-1.5f, 0.0f, 2.0f), 12);
		check(2.0f, -1.5f, 2.5f);
		// A jump to another place is no motion, a step to the side by a script's teleport either.
		for (const float jump : { 30.0f, 2.0f })
		{
			walker.GetTransform().Translation += glm::vec3(jump, 0.0f, 0.0f);
			move(glm::vec3(0.0f), 1);
			check(2.0f, -1.5f, 2.5f);
			move(glm::vec3(-1.5f, 0.0f, 2.0f), 12);
			check(2.0f, -1.5f, 2.5f);
		}
		move(glm::vec3(0.0f), 12);
		check(0.0f, 0.0f, 0.0f);

		// What the game sets stays; the others go on by themselves, through a reload too.
		CHECK(scene.Control().SetFloat(walker, "Side", 0.5f));
		move(glm::vec3(1.0f, 0.0f, 0.0f), 12);
		check(0.5f, 1.0f, 1.0f);
		Json content = MotionGraphContent();
		content["Parameters"].push_back({ { "Name", "Extra" }, { "Type", "Float" } });
		scene.Manager->SetStoredData(UUID(c_MotionGraph), StoreGraph(content));
		scene.Manager->ReloadAsset(UUID(c_MotionGraph));
		REQUIRE(scene.Manager->WaitForPendingLoads());
		move(glm::vec3(1.0f, 0.0f, 0.0f), 1);
		REQUIRE(scene.System()->GetParameters(walker).size() == 4);
		check(0.5f, 1.0f, 1.0f);
		move(glm::vec3(2.0f, 0.0f, 0.0f), 12);
		check(0.5f, 2.0f, 2.0f);
	}

	TEST_CASE("Giving a parameter something to follow, or taking it away, reaches a game that runs")
	{
		GraphScene scene;
		constexpr uint64_t c_MotionGraph = 0xA305;
		const auto store = [&](const char* sideFill, const char* forwardFill)
		{
			Json content = MotionGraphContent();
			for (const auto& [index, fill] : { std::pair(0, sideFill), std::pair(1, forwardFill) })
			{
				if (fill)
					content["Parameters"][index]["Fill"] = fill;
				else
					content["Parameters"][index].erase("Fill");
			}
			return StoreGraph(content);
		};
		scene.Manager->AddStored(c_MotionGraph, AssetType::AnimationController, store(nullptr, nullptr), "Arm/Followed.stanimator");
		REQUIRE(scene.Manager->LoadAssetSync(UUID(c_MotionGraph)));
		Entity walker = scene.CreateAnimator("Walker", AnimationTestAssets::Wave, c_MotionGraph);
		scene.Start();
		const auto move = [&]()
		{
			for (int update = 0; update < 12; update++)
			{
				walker.GetTransform().Translation += glm::vec3(-1.0f, 0.0f, 2.0f) * (1.0f / 60.0f);
				walker.MarkModified<TransformComponent>();
				scene.Update(1.0f / 60.0f);
			}
			const std::vector<AnimatorParameterValue> parameters = scene.System()->GetParameters(walker);
			return glm::vec2(FindParameter(parameters, "Side"), FindParameter(parameters, "Forward"));
		};
		const auto reload = [&](const char* sideFill, const char* forwardFill)
		{
			scene.Manager->SetStoredData(UUID(c_MotionGraph), store(sideFill, forwardFill));
			scene.Manager->ReloadAsset(UUID(c_MotionGraph));
			REQUIRE(scene.Manager->WaitForPendingLoads());
		};
		// The game sets one of them, before anything follows.
		CHECK(scene.Control().SetFloat(walker, "Forward", 7.0f));
		CHECK(move() == glm::vec2(0.0f, 7.0f));
		reload("SidewaysSpeed", "ForwardSpeed");
		CHECK(glm::length(move() - glm::vec2(1.0f, 7.0f)) < 0.02f);
		// What a parameter took from the motion goes with what it followed; what the game set stays.
		reload(nullptr, nullptr);
		CHECK(move() == glm::vec2(0.0f, 7.0f));
	}

	TEST_CASE("A longer stride under a graph that plays slows its clip down, at the character's size")
	{
		GraphScene scene;
		constexpr uint64_t c_WalkerSkeleton = 0xA3B1;
		constexpr uint64_t c_Gait = 0xA3B2;
		constexpr uint64_t c_GaitGraph = 0xA3B3;
		scene.Manager->AddStored(c_WalkerSkeleton, AssetType::Skeleton, CreateWalkerSkeleton()->Serialize(), "Walker/Skeleton");
		scene.Manager->AddStored(c_Gait, AssetType::AnimationClip, CreateGaitClip({ .Velocity = glm::vec2(0.0f, 1.0f) })->Serialize(), "Walker/Gait");
		scene.Manager->AddStored(c_GaitGraph, AssetType::AnimationController, StoreGraph(GraphContentJson(
			Array({ NodeJson("Clip", "Clip", { { "Clip", HandleText(c_Gait) }, { "MatchGroundSpeed", 3.0 } }) }), Array({ LinkJson("Clip", "$Result", "Pose") }))), "Walker/Gait.stanimator");
		for (const uint64_t handle : { c_WalkerSkeleton, c_Gait, c_GaitGraph })
			REQUIRE(scene.Manager->LoadAssetSync(UUID(handle)));
		Entity walker = scene.CreateAnimator("Walker", 0, c_GaitGraph);
		walker.GetComponent<AnimatorComponent>().Skeleton = UUID(c_WalkerSkeleton);
		// Of factors that differ, a graph takes the mean.
		walker.GetTransform().Scale = glm::vec3(1.0f, 2.5f, 1.0f);
		scene.Start();
		const auto getSpeed = [&]()
		{
			scene.Update(1.0f / 60.0f);
			const AnimationGraphInstance* instance = scene.System()->FindGraphInstance(walker);
			REQUIRE(instance);
			return static_cast<const ClipNode*>(instance->GetNode(instance->GetDefinition().FindNode("Clip")))->GetPlaybackSpeed();
		};
		CHECK(getSpeed() == doctest::Approx(2.0f).epsilon(0.01));
		scene.Manager->SetStoredData(UUID(c_Gait), CreateGaitClip({ .Velocity = glm::vec2(0.0f, 1.6f) })->Serialize());
		scene.Manager->ReloadAsset(UUID(c_Gait));
		REQUIRE(scene.Manager->WaitForPendingLoads());
		CHECK(getSpeed() == doctest::Approx(1.25f).epsilon(0.01));
	}

	TEST_CASE("The controllers whose characters always face their way are told, unless one of them moves aside")
	{
		GraphScene scene;
		constexpr uint64_t c_MotionGraph = 0xA306;
		scene.Manager->AddStored(c_MotionGraph, AssetType::AnimationController, StoreGraph(MotionGraphContent()), "Arm/Facing.stanimator");
		REQUIRE(scene.Manager->LoadAssetSync(UUID(c_MotionGraph)));
		Entity turning = scene.CreateAnimator("Turning", AnimationTestAssets::Wave, c_MotionGraph);
		Entity other = scene.CreateAnimator("Other", AnimationTestAssets::Wave, c_MotionGraph);
		scene.Start();
		const auto walk = [&](Entity walker, const glm::vec3& way, bool turns, float seconds)
		{
			if (turns)
				walker.GetTransform().Rotation = glm::angleAxis(std::atan2(way.x, way.z), glm::vec3(0.0f, 1.0f, 0.0f));
			for (float time = 0.0f; time < seconds; time += 1.0f / 60.0f)
			{
				walker.GetTransform().Translation += way * (2.0f / 60.0f);
				walker.MarkModified<TransformComponent>();
				scene.Update(1.0f / 60.0f);
			}
		};
		walk(turning, glm::vec3(0.0f, 0.0f, 1.0f), true, 5.0f);
		CHECK(scene.System()->FindAlwaysFacing().empty()); // Straight on says nothing yet
		walk(turning, glm::vec3(1.0f, 0.0f, 0.0f), true, 1.0f);
		CHECK(scene.System()->FindAlwaysFacing() == std::vector<AssetHandle> { UUID(c_MotionGraph) });
		// The other one plays the same graph and does move aside: its steps show there.
		walk(other, glm::vec3(1.0f, 0.0f, 0.0f), false, 1.5f);
		CHECK(scene.System()->FindAlwaysFacing().empty());
	}

#if ST_WITH_PHYSICS
	TEST_CASE("Parameters fill themselves from the character controller above the animator, over the ground it rides")
	{
		GraphScene scene;
		constexpr uint64_t c_MotionGraph = 0xA304;
		scene.Manager->AddStored(c_MotionGraph, AssetType::AnimationController, StoreGraph(MotionGraphContent()), "Arm/RiderMotion.stanimator");
		REQUIRE(scene.Manager->LoadAssetSync(UUID(c_MotionGraph)));
		Scene& world = *scene.SceneRef;
		Entity ground = world.CreateEntity("Ground");
		ground.GetTransform().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
		ground.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(50.0f, 0.5f, 50.0f);
		RigidBodyComponent& body = ground.AddComponent<RigidBodyComponent>();
		body.Type = RigidBodyType::Kinematic;
		Entity walker = world.CreateEntity("Walker");
		walker.GetTransform().Translation = glm::vec3(0.0f, 0.05f, 0.0f);
		CharacterControllerComponent& controller = walker.AddComponent<CharacterControllerComponent>();
		controller.Height = 1.8f;
		controller.Radius = 0.3f;
		// Its mesh faces the other way in the character, as the Third-Person robot's does.
		Entity rider = scene.CreateAnimator("Rider", AnimationTestAssets::Wave, c_MotionGraph);
		world.SetParent(rider, walker);
		rider.GetTransform().Rotation = glm::angleAxis(glm::pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
		rider.GetTransform().Scale = glm::vec3(0.4f);
		rider.MarkModified<TransformComponent>();
		scene.Start();
		ICharacterControl* characters = world.GetService<ICharacterControl>();
		REQUIRE(characters);
		const auto walk = [&](const glm::vec3& velocity, const glm::vec3& platform)
		{
			for (int update = 0; update < 60; update++)
			{
				ground.GetTransform().Translation += platform * (1.0f / 60.0f);
				ground.MarkModified<TransformComponent>();
				REQUIRE(characters->MoveCharacter(walker, velocity));
				scene.Update(1.0f / 60.0f);
			}
			const std::vector<AnimatorParameterValue> parameters = scene.System()->GetParameters(rider);
			return glm::vec2(FindParameter(parameters, "Side"), FindParameter(parameters, "Forward"));
		};
		// Metres per second in the world, whatever the mesh's scale.
		const glm::vec2 forward = walk(glm::vec3(0.0f, 0.0f, -3.0f), glm::vec3(0.0f));
		CHECK(glm::length(forward - glm::vec2(0.0f, 3.0f)) < 0.05f);
		const glm::vec2 right = walk(glm::vec3(2.0f, 0.0f, 0.0f), glm::vec3(0.0f));
		CHECK(glm::length(right - glm::vec2(2.0f, 0.0f)) < 0.05f);
		// Standing on a platform that carries it, its feet stand still.
		const glm::vec2 carried = walk(glm::vec3(0.0f), glm::vec3(1.5f, 0.0f, 0.0f));
		CHECK(world.GetWorldTransform(walker)[3].x > 3.0f);
		CHECK(glm::length(carried) < 0.1f);
	}

	TEST_CASE("A body that physics moves feeds its speed evenly at a frame rate above the fixed step's")
	{
		GraphScene scene;
		constexpr uint64_t c_MotionGraph = 0xA307;
		scene.Manager->AddStored(c_MotionGraph, AssetType::AnimationController, StoreGraph(MotionGraphContent()), "Arm/BodyMotion.stanimator");
		REQUIRE(scene.Manager->LoadAssetSync(UUID(c_MotionGraph)));
		Entity walker = scene.CreateAnimator("Walker", AnimationTestAssets::Wave, c_MotionGraph);
		RigidBodyComponent& body = walker.AddComponent<RigidBodyComponent>();
		body.Type = RigidBodyType::Dynamic;
		body.GravityScale = 0.0f;
		body.LinearDamping = 0.0f;
		walker.AddComponent<BoxColliderComponent>();
		scene.SceneRef->SetInterpolation(true); // As projects have it: drawn between the steps
		scene.Start();
		scene.Update(1.0f / 60.0f);
		IBodyControl* bodies = scene.SceneRef->GetService<IBodyControl>();
		REQUIRE(bodies);
		REQUIRE(bodies->SetLinearVelocity(walker, glm::vec3(0.0f, 0.0f, 3.0f)));
		float lowest = 100.0f;
		float highest = 0.0f;
		for (int frame = 0; frame < 288; frame++)
		{
			scene.Update(1.0f / 144.0f);
			if (frame < 72)
				continue;
			const float speed = FindParameter(scene.System()->GetParameters(walker), "Forward");
			lowest = std::min(lowest, speed);
			highest = std::max(highest, speed);
		}
		MESSAGE("A body at 3 m/s reads ", lowest, " to ", highest);
		CHECK(lowest > 2.95f);
		CHECK(highest < 3.05f);
	}

	TEST_CASE("Probes are cast after the physics step and the pose is published with them, none for unseen animators")
	{
		ScopedTestControllerLoader loader;
		GraphScene scene;
		constexpr uint64_t c_ProbeGraph = 0xA3F1;
		const Json content = GraphContentJson(Array({ NodeJson("Rest", "ReferencePose"), NodeJson("Feet", "Test.Probe", { { "MaxDistance", 3.0 } }) }),
			Array({ LinkJson("Rest", "Feet", "Input"), LinkJson("Feet", "$Result", "Pose") }));
		scene.Manager->AddStored(c_ProbeGraph, AssetType::AnimationController, StoreGraph(content), "Arm/Probe.stanimator");
		REQUIRE(scene.Manager->LoadAssetSync(UUID(c_ProbeGraph)));
		Scene& world = *scene.SceneRef;
		Entity ground = world.CreateEntity("Ground");
		ground.GetTransform().Translation = glm::vec3(0.0f, -0.5f, 0.0f); // Its top at y = 0
		ground.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(50.0f, 0.5f, 50.0f);

		const auto createProber = [&scene](const char* name, const glm::vec3& position, AnimatorCullingMode culling)
		{
			Entity entity = scene.CreateAnimator(name, AnimationTestAssets::Wave, c_ProbeGraph);
			entity.GetTransform().Translation = position;
			entity.MarkModified<TransformComponent>();
			entity.GetComponent<AnimatorComponent>().CullingMode = culling;
			return entity;
		};
		Entity standing = createProber("Standing", glm::vec3(1.0f, 2.0f, 0.0f), AnimatorCullingMode::AlwaysAnimate);
		Entity flying = createProber("Flying", glm::vec3(-1.0f, 10.0f, 0.0f), AnimatorCullingMode::AlwaysAnimate);
		Entity unseen = createProber("Unseen", glm::vec3(3.0f, 1.0f, 0.0f), AnimatorCullingMode::WhenVisible);
		scene.Start();
		scene.Update(0.1f);
		AnimationSystemStats stats = scene.System()->GetStats();
		CHECK(stats.Graphs == 3);
		CHECK(stats.Probes == 3);
		CHECK(stats.PostPhysics == 3);
		CHECK(stats.Evaluated == 3);
		// The frame's poses have the probes' hits: the root on the ground, 2 below the standing animator; the flying one's
		// probe misses (the rest pose); the unseen one's first pose is posed too.
		CHECK(scene.GetJoint(standing, 0)[3].y == doctest::Approx(-2.0f).epsilon(1e-4));
		CHECK(scene.GetJoint(flying, 0)[3].y == 0.0f);
		CHECK(scene.GetJoint(unseen, 0)[3].y == doctest::Approx(-1.0f).epsilon(1e-4));

		// Moved by physics' time (the transform the post-physics stage reads): the probe follows.
		standing.GetTransform().Translation.y = 1.5f;
		standing.MarkModified<TransformComponent>();
		scene.Update(0.1f);
		stats = scene.System()->GetStats();
		CHECK(stats.Probes == 2);
		CHECK(stats.PostPhysics == 2);
		CHECK(stats.Culled == 1);
		CHECK(scene.GetJoint(standing, 0)[3].y == doctest::Approx(-1.5f).epsilon(1e-4));
	}

	TEST_CASE("Probes and the post-physics stage follow where a scaled mesh riding an interpolated character is drawn")
	{
		ScopedTestControllerLoader loader;
		GraphScene scene;
		constexpr uint64_t c_ProbeGraph = 0xA3F2;
		const Json content = GraphContentJson(Array({ NodeJson("Rest", "ReferencePose"), NodeJson("Feet", "Test.Probe", { { "MaxDistance", 10.0 } }) }),
			Array({ LinkJson("Rest", "Feet", "Input"), LinkJson("Feet", "$Result", "Pose") }));
		scene.Manager->AddStored(c_ProbeGraph, AssetType::AnimationController, StoreGraph(content), "Arm/RiderProbe.stanimator");
		REQUIRE(scene.Manager->LoadAssetSync(UUID(c_ProbeGraph)));
		Scene& world = *scene.SceneRef;
		world.GetSettings().FixedTimestep = 1.0f / 64.0f;
		Entity ground = world.CreateEntity("Ground");
		ground.GetTransform().Translation = glm::vec3(0.0f, -0.5f, 0.0f); // Its top at y = 0
		ground.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(50.0f, 0.5f, 50.0f);
		// A character moved by fixed steps, and its mesh: an animator above the capsule (its probe crosses the capsule on the
		// way to the ground) at the Third-Person robot's scale.
		Entity walker = world.CreateEntity("Walker");
		walker.GetTransform().Translation = glm::vec3(-10.0f, 0.0f, 0.0f);
		walker.MarkModified<TransformComponent>();
		CharacterControllerComponent& controller = walker.AddComponent<CharacterControllerComponent>();
		controller.Height = 1.8f;
		controller.Radius = 0.3f;
		Entity rider = scene.CreateAnimator("Rider", AnimationTestAssets::Wave, c_ProbeGraph);
		world.SetParent(rider, walker);
		rider.GetTransform().Translation = glm::vec3(0.0f, 3.0f, 0.0f);
		rider.GetTransform().Scale = glm::vec3(0.4f);
		rider.MarkModified<TransformComponent>();
		world.SetInterpolation(true);
		scene.Start();
		ICharacterControl* characters = world.GetService<ICharacterControl>();
		REQUIRE(characters);

		uint32_t between = 0;
		uint32_t trailing = 0;
		uint32_t wrong = 0;
		float worst = 0.0f;
		for (int update = 0; update < 120; update++)
		{
			REQUIRE(characters->MoveCharacter(walker, glm::vec3(6.5f, 0.0f, 0.0f)));
			const uint64_t steps = world.GetFixedStepCount();
			scene.Update(0.004f);
			CHECK(scene.System()->GetStats().PostPhysics == 1);
			// The probed joint, in the world as the frame draws the mesh, is on the ground below where the mesh is drawn.
			const glm::mat4 drawn = world.GetDrawnTransform(rider);
			const glm::vec3 joint(drawn * scene.GetJoint(rider, 0)[3]);
			const glm::vec3 expected(drawn[3].x, 0.0f, drawn[3].z);
			const float error = glm::length(joint - expected);
			worst = std::max(worst, error);
			wrong += error <= 1.0e-3f ? 0u : 1u;
			between += world.GetFixedStepCount() == steps ? 1u : 0u;
			trailing += std::abs(drawn[3].x - world.GetWorldTransform(rider)[3].x) > 1.0e-3f ? 1u : 0u;
		}
		MESSAGE("Largest distance of the probed joint from the ground below the drawn mesh: ", worst, " m");
		CHECK(wrong == 0);
		CHECK(between > 60);
		CHECK(trailing > 60);
	}
#endif

	TEST_CASE("Graph world transforms carry the entity's uniform scale, and with a scale of 1 act as rigid transforms")
	{
		const AnimationTransform world { glm::vec3(1.0f, 2.0f, 3.0f), glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f)), 0.4f };
		const glm::vec3 point(0.5f, -1.0f, 2.0f);
		const glm::vec3 there = world.TransformPoint(point);
		CHECK(there.x == doctest::Approx(1.8f));
		CHECK(there.y == doctest::Approx(1.6f));
		CHECK(there.z == doctest::Approx(2.8f));
		const glm::vec3 back = world.GetInverse().TransformPoint(there);
		CHECK(back.x == doctest::Approx(point.x));
		CHECK(back.y == doctest::Approx(point.y));
		CHECK(back.z == doctest::Approx(point.z));
		const AnimationTransform identity = world.Compose(world.GetInverse());
		CHECK(glm::length(identity.Translation) == doctest::Approx(0.0f));
		CHECK(identity.Scale == doctest::Approx(1.0f));
		const glm::vec3 offset = world.TransformVector(glm::vec3(1.0f, 0.0f, 0.0f));
		CHECK(offset.z == doctest::Approx(-0.4f));
		CHECK(glm::length(world.TransformDirection(glm::vec3(1.0f, 0.0f, 0.0f))) == doctest::Approx(1.0f));

		const AnimationTransform rigid { world.Translation, world.Rotation };
		CHECK(rigid.TransformPoint(point) == rigid.Translation + rigid.Rotation * point);
		const glm::quat inverse = glm::conjugate(rigid.Rotation);
		CHECK(rigid.GetInverse() == AnimationTransform { inverse * -rigid.Translation, inverse });
	}

	TEST_CASE("A paused frame poses an unseen graph by the tasks its update recorded, without updating it again")
	{
		GraphScene scene;
		Entity unseen = scene.CreateAnimator("Unseen", AnimationTestAssets::Wave, c_GraphHandle);
		unseen.GetComponent<AnimatorComponent>().CullingMode = AnimatorCullingMode::WhenVisible;
		Entity clip = scene.CreateAnimator("Clip", AnimationTestAssets::Wave);
		scene.Start();
		scene.Update(0.1f);
		scene.Update(0.1f);
		CHECK(scene.System()->GetStats().Culled == 1);
		CHECK_FALSE(SameMatrices(scene.GetJoint(unseen, 1), scene.GetJoint(clip, 1), 1e-3f));

		// A trigger set before the pause waits for the game: the paused pose consumes nothing and takes no transition.
		REQUIRE(scene.Control().SetTrigger(unseen, "Restart"));
		const AnimationGraphInstance* instance = scene.System()->FindGraphInstance(unseen);
		REQUIRE(instance);
		const uint32_t updateID = instance->GetUpdateID();
		scene.SceneRef->SetPaused(true);
		ISkinningPoses* poses = scene.SceneRef->GetService<ISkinningPoses>();
		REQUIRE(poses);
		CHECK(poses->ReportVisible(unseen.GetHandle()));
		scene.Update(0.1f);
		CHECK(scene.System()->GetStats().PausedEvaluations == 1);
		CHECK(SameMatrices(scene.GetJoint(unseen, 1), scene.GetJoint(clip, 1), 1e-6f));
		CHECK(scene.System()->FindGraphInstance(unseen)->GetUpdateID() == updateID);
		CHECK(FindParameter(scene.System()->GetParameters(unseen), "Restart") == 1.0f);

		// Going on, the trigger restarts the clip and is consumed.
		scene.SceneRef->SetPaused(false);
		poses->ReportVisible(unseen.GetHandle()); // Seen again (its pose is current: nothing to report back)
		scene.Update(0.1f);
		CHECK(FindParameter(scene.System()->GetParameters(unseen), "Restart") == 0.0f);
		CHECK_FALSE(SameMatrices(scene.GetJoint(unseen, 1), scene.GetJoint(clip, 1), 1e-3f));
	}
}

TEST_SUITE("Animation.Graph.Preview")
{
	TEST_CASE("Previews play a graph from its start with the parameter values asked for")
	{
		GraphScene assets;
		Scene scene("Preview");
		Entity rig = scene.CreateEntity("Rig");
		AnimatorComponent& animator = rig.AddComponent<AnimatorComponent>();
		animator.Skeleton = UUID(AnimationTestAssets::Skeleton);
		animator.Clip = UUID(AnimationTestAssets::Wave);
		animator.Controller = UUID(c_RootMotionGraphHandle);
		AnimationPreview preview(scene);

		AnimationPreview::Request request;
		request.Time = 0.25f;
		REQUIRE(preview.Set(rig, request));
		preview.Update();
		REQUIRE(preview.GetStatus(rig) == AnimationPreview::Status::Posed);
		SkeletonPose pose;
		REQUIRE(preview.GetPose(rig.GetHandle(), pose));
		CHECK(ElbowDegrees(pose.Joints[1]) == doctest::Approx(45.0f).epsilon(1e-3));
		CHECK(pose.Joints[0][3].z == doctest::Approx(0.5f).epsilon(1e-4));

		// Backwards from the start: the walk's end comes first (the root near its end).
		std::string error;
		AnimationPreviewParameter reverse;
		reverse.Name = "Reverse";
		reverse.Type = GraphParameterType::Bool;
		reverse.Value.Bool = true;
		REQUIRE(preview.SetParameters(rig, { reverse }, &error));
		preview.Update();
		REQUIRE(preview.GetStatus(rig) == AnimationPreview::Status::Posed);
		REQUIRE(preview.GetPose(rig.GetHandle(), pose));
		CHECK(pose.Joints[0][3].z == doctest::Approx(1.5f).epsilon(1e-4));

		// Values the graph does not take fail the request, as do states (a graph has none) and duplicates.
		AnimationPreviewParameter wrong = reverse;
		wrong.Type = GraphParameterType::Float;
		REQUIRE(preview.SetParameters(rig, { wrong }));
		preview.Update();
		bool invalid = false;
		CHECK(preview.GetStatus(rig, &error, &invalid) == AnimationPreview::Status::Failed);
		CHECK(invalid);
		CHECK(error.find("is a Bool") != std::string::npos);
		wrong.Name = "Nothing";
		REQUIRE(preview.SetParameters(rig, { wrong }));
		preview.Update();
		CHECK(preview.GetStatus(rig, &error, &invalid) == AnimationPreview::Status::Failed);
		CHECK(error.find("no parameter 'Nothing'") != std::string::npos);
		CHECK_FALSE(preview.SetParameters(rig, { reverse, reverse }, &error));
		AnimationPreview::Request state;
		state.State = "Idle";
		REQUIRE(preview.Set(rig, state));
		preview.Update();
		CHECK(preview.GetStatus(rig, &error, &invalid) == AnimationPreview::Status::Failed);
		CHECK(invalid);

		// A version 1 controller takes no parameter values.
		rig.GetComponent<AnimatorComponent>().Controller = UUID(AnimationTestAssets::Controller);
		REQUIRE(assets.Manager->LoadAssetSync(UUID(AnimationTestAssets::Controller)));
		REQUIRE(preview.SetParameters(rig, { reverse }));
		preview.Update();
		CHECK(preview.GetStatus(rig, &error, &invalid) == AnimationPreview::Status::Failed);
		CHECK(invalid);
	}

	TEST_CASE("A preview plays a clip that matches the ground at the pace of a character of the entity's size")
	{
		GraphScene assets;
		constexpr uint64_t c_WalkerSkeleton = 0xA3A1;
		constexpr uint64_t c_Gait = 0xA3A2;
		constexpr uint64_t c_GaitGraph = 0xA3A3;
		assets.Manager->AddStored(c_WalkerSkeleton, AssetType::Skeleton, CreateWalkerSkeleton()->Serialize(), "Walker/Skeleton");
		assets.Manager->AddStored(c_Gait, AssetType::AnimationClip, CreateGaitClip()->Serialize(), "Walker/Gait");
		assets.Manager->AddStored(c_GaitGraph, AssetType::AnimationController, StoreGraph(GraphContentJson(
			Array({ NodeJson("Clip", "Clip", { { "Clip", HandleText(c_Gait) }, { "MatchGroundSpeed", 1.5 } }) }), Array({ LinkJson("Clip", "$Result", "Pose") }))), "Walker/Gait.stanimator");
		for (const uint64_t handle : { c_WalkerSkeleton, c_Gait, c_GaitGraph })
			REQUIRE(assets.Manager->LoadAssetSync(UUID(handle)));
		Scene scene("Preview");
		Entity rig = scene.CreateEntity("Rig");
		AnimatorComponent& animator = rig.AddComponent<AnimatorComponent>();
		animator.Skeleton = UUID(c_WalkerSkeleton);
		animator.Controller = UUID(c_GaitGraph);
		AnimationPreview preview(scene);
		AnimationPreview::Request request;
		request.Time = 0.16f;
		REQUIRE(preview.Set(rig, request));
		const auto getLift = [&]()
		{
			preview.Update();
			REQUIRE(preview.GetStatus(rig) == AnimationPreview::Status::Posed);
			SkeletonPose pose;
			REQUIRE(preview.GetPose(rig.GetHandle(), pose));
			return pose.Joints[4][3].y; // The right foot: it swings from 0.2 to 0.6 of the gait's one second
		};
		const auto expected = [](float time) { return 0.1f + GetGaitOffset({}, time, false).y; };
		CHECK(getLift() == doctest::Approx(expected(0.24f)).epsilon(0.02));
		rig.GetTransform().Scale = glm::vec3(0.5f);
		rig.MarkModified<TransformComponent>();
		CHECK(getLift() == doctest::Approx(expected(0.48f)).epsilon(0.02));
		// Of factors that differ, the mean, as in the running game.
		rig.GetTransform().Scale = glm::vec3(0.25f, 0.5f, 0.75f);
		rig.MarkModified<TransformComponent>();
		CHECK(getLift() == doctest::Approx(expected(0.48f)).epsilon(0.02));
	}

	TEST_CASE("A live preview keeps its graph running, and parameter changes reach it without starting it over")
	{
		GraphScene assets;
		Scene scene("Preview");
		Entity rig = scene.CreateEntity("Rig");
		AnimatorComponent& animator = rig.AddComponent<AnimatorComponent>();
		animator.Skeleton = UUID(AnimationTestAssets::Skeleton);
		animator.Clip = UUID(AnimationTestAssets::Wave);
		animator.Controller = UUID(c_RootMotionGraphHandle);
		AnimationPreview preview(scene);
		const auto rootZ = [&preview, &rig]()
		{
			SkeletonPose pose;
			REQUIRE(preview.GetPose(rig.GetHandle(), pose));
			return pose.Joints[0][3].z; // The walk's root: 2 per second
		};

		// Played to its time once, then by the time each update gives it.
		AnimationPreview::Request request;
		request.Time = 0.25f;
		request.Live = true;
		REQUIRE(preview.Set(rig, request));
		preview.Update(0.1f);
		REQUIRE(preview.GetStatus(rig) == AnimationPreview::Status::Posed);
		CHECK(rootZ() == doctest::Approx(0.5f).epsilon(1e-4));
		const uint64_t played = preview.GetStats().GraphUpdates;
		preview.Update(0.1f);
		CHECK(preview.GetStats().GraphUpdates == played + 1);
		CHECK(rootZ() == doctest::Approx(0.7f).epsilon(1e-4));
		// Nothing changed and no time: no update.
		preview.Update();
		CHECK(preview.GetStats().GraphUpdates == played + 1);

		// A trigger given to the running graph restarts its clip from where it is, once, in one update.
		AnimationPreviewParameter restart;
		restart.Name = "Restart";
		restart.Type = GraphParameterType::Trigger;
		restart.Value.Bool = true;
		REQUIRE(preview.SetParameters(rig, { restart }));
		CHECK(preview.GetStatus(rig) == AnimationPreview::Status::Waiting);
		preview.Update();
		CHECK(preview.GetStatus(rig) == AnimationPreview::Status::Posed);
		CHECK(preview.GetStats().GraphUpdates == played + 2);
		CHECK(rootZ() == doctest::Approx(0.0f).epsilon(1e-4));
		preview.Update(0.1f);
		CHECK(rootZ() == doctest::Approx(0.2f).epsilon(1e-4));
		// The same values again change nothing, but a trigger the graph consumed fires again.
		REQUIRE(preview.SetParameters(rig, { restart }));
		preview.Update();
		CHECK(rootZ() == doctest::Approx(0.0f).epsilon(1e-4));
		preview.Update(0.15f);
		CHECK(rootZ() == doctest::Approx(0.3f).epsilon(1e-4));

		// Paused it holds; a step advances it; a long frame advances it by at most c_MaxLiveStep.
		CHECK(preview.SetPaused(rig, true));
		CHECK(preview.IsPaused(rig));
		preview.Update(0.1f);
		CHECK(rootZ() == doctest::Approx(0.3f).epsilon(1e-4));
		std::string error;
		CHECK_FALSE(preview.Step(rig, 0.0f, &error));
		CHECK_FALSE(preview.Step(rig, AnimationPreview::c_MaxLiveStep * 2.0f, &error));
		CHECK(preview.Step(rig, 0.05f, &error));
		preview.Update(0.1f);
		CHECK(rootZ() == doctest::Approx(0.4f).epsilon(1e-4));
		CHECK(preview.SetPaused(rig, false));
		preview.Update(5.0f);
		CHECK(rootZ() == doctest::Approx(0.4f + 2.0f * AnimationPreview::c_MaxLiveStep).epsilon(1e-4));

		// A new request plays from its time again; one that is not live cannot be paused or stepped.
		request.Live = false;
		REQUIRE(preview.Set(rig, request));
		preview.Update(0.1f);
		CHECK(rootZ() == doctest::Approx(0.5f).epsilon(1e-4));
		CHECK_FALSE(preview.SetPaused(rig, true));
		CHECK_FALSE(preview.Step(rig, 0.1f, &error));
		CHECK(error.find("no live preview") != std::string::npos);
	}
}

TEST_SUITE("Animation.Sweep")
{
	TEST_CASE("Truncated or flipped version 2 controller documents are refused, or load, save again and run")
	{
		// The clip graph with value nodes on its parameters and parameters of every type.
		Json content = ClipGraphContent(AnimationTestAssets::Wave);
		content["Parameters"].push_back({ { "Name", "Stance" }, { "Type", "ID" }, { "Default", "Walk" } });
		content["Parameters"].push_back({ { "Name", "Heading" }, { "Type", "Vector" } });
		content["Parameters"].push_back({ { "Name", "LookAt" }, { "Type", "Target" } });
		const std::vector<uint8_t> document = StoreGraph(content);
		std::string error;
		REQUIRE_MESSAGE(AnimationController::Deserialize(document, &error), error);

		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Ref<AnimationClip> wave = CreateWaveClip(1.0f);
		const AnimationNodeRegistry& registry = AnimationNodeRegistry::GetProcessRegistry();
		PoseBufferPool pool;
		std::vector<JointPose> pose;
		uint32_t accepted = 0;
		uint32_t played = 0;
		const auto check = [&](std::span<const uint8_t> bytes)
		{
			std::string problem;
			const Ref<AnimationController> controller = AnimationController::Deserialize(bytes, &problem);
			if (!controller)
			{
				CHECK_FALSE(problem.empty());
				return;
			}
			accepted++;
			// What loads saves again to a document that loads.
			const std::string saved = JsonUtils::Dump(controller->Serialize());
			const std::vector<uint8_t> savedBytes(saved.begin(), saved.end());
			CHECK(AnimationController::Deserialize(savedBytes));
			if (!controller->IsGraph() || !controller->GetGraph())
				return;
			// A graph that compiles runs: the resources it names that are the wave (where a clip is taken), others missing.
			const Ref<const AnimationGraphDefinition>& graph = controller->GetGraph();
			std::vector<Ref<Asset>> resources(graph->GetResources().size());
			for (size_t index = 0; index < resources.size(); index++)
			{
				const AnimationGraphResource& resource = graph->GetResources()[index];
				if (resource.Handle == UUID(AnimationTestAssets::Wave) && registry.AcceptsAssetType(resource.Type, AssetType::AnimationClip))
					resources[index] = wave;
			}
			AnimationGraphInstance instance(graph, skeleton, resources);
			if (!instance.IsValid())
				return;
			played++;
			pose = skeleton->GetRestPose();
			for (int update = 0; update < 3; update++)
			{
				instance.Update(0.1f);
				if (instance.ExecutePrePhysicsTasks(pool, pose) == PoseTaskStatus::PostPhysicsPending)
					instance.ExecutePostPhysicsTasks(AnimationTransform(), pose);
				for (const JointPose& joint : pose)
					CHECK((std::isfinite(joint.Translation.x) && std::isfinite(joint.Rotation.w) && std::isfinite(joint.Scale.y)));
			}
		};

		for (const size_t length : Tests::SelectSweepOffsets(document.size(), {}, 0, 128))
			check(std::span<const uint8_t>(document.data(), length));
		for (const size_t offset : Tests::SelectSweepOffsets(document.size(), {}, 0, 256))
		{
			for (const uint8_t flip : { uint8_t(0xFF), uint8_t(0x20), uint8_t(0x01) })
			{
				std::vector<uint8_t> damaged = document;
				damaged[offset] ^= flip;
				check(damaged);
			}
		}
		// Flips inside names and numbers leave documents that load (the sweep reached the runtime).
		CHECK(accepted > 0);
		CHECK(played > 0);
	}
}
