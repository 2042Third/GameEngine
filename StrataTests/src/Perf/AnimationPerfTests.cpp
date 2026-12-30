#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/IKTestUtils.h"
#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Asset/AssetTestUtils.h"
#include "Perf/PerfUtils.h"
#include "Perf/SceneGenerators.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Animation/AnimationComponents.h"
#include "Strata/Animation/AnimationSystem.h"
#include "Strata/Animation/ClipAnalysis.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Asset/EditorAssetManager.h"
#include "Strata/Asset/GltfImporter.h"
#include "Strata/Asset/ModelClipFiles.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"
#include "TestHelpers.h"

#if ST_WITH_PHYSICS
	#include "Strata/Physics/PhysicsComponents.h"
#endif

#include <glm/gtc/quaternion.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The animation system's frame (Perf: Release and Dist) with the job system as applications start it, and the renderer's
// cost of skinned characters (PerfGPU). Statistics: medians of 60 frames (a frame of a thousand animators takes about a
// millisecond, so frames are timed one by one).

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Joints = 60;
	constexpr uint64_t c_SkeletonHandle = 0xB001;
	constexpr uint64_t c_SwayHandle = 0xB101;
	constexpr uint64_t c_NodHandle = 0xB102;
	constexpr uint64_t c_ControllerHandle = 0xB201;
	constexpr uint64_t c_GraphHandle = 0xB202;
	constexpr uint64_t c_LegsHandle = 0xB003;
	constexpr uint64_t c_FootIKHandle = 0xB203;
	constexpr uint64_t c_FillingGraphHandle = 0xB204;

	// A chain of 60 joints, 0.1 apart.
	Ref<Skeleton> CreateLongSkeleton()
	{
		std::vector<std::string> names;
		std::vector<JointIndex> parents;
		std::vector<JointPose> rest(c_Joints);
		for (uint32_t joint = 0; joint < c_Joints; joint++)
		{
			names.push_back("Joint" + std::to_string(joint));
			parents.push_back(joint == 0 ? c_NoJoint : static_cast<JointIndex>(joint - 1));
			if (joint > 0)
				rest[joint].Translation = glm::vec3(0.0f, 0.1f, 0.0f);
		}
		std::string error;
		Ref<Skeleton> skeleton = Skeleton::Create(std::move(names), std::move(parents), std::move(rest), c_NoJoint, &error);
		REQUIRE_MESSAGE(skeleton, error);
		return skeleton;
	}

	// A second of every joint turning back and forth about `axis` (linear keys at 30 per second, each joint a little later
	// than its parent), and the root travelling along +Z.
	Ref<AnimationClip> CreateWholeBodyClip(const glm::vec3& axis, std::string name)
	{
		std::vector<float> times;
		for (int key = 0; key <= 30; key++)
			times.push_back(static_cast<float>(key) / 30.0f);
		std::vector<AnimationChannelData> channels;
		for (uint32_t joint = 0; joint < c_Joints; joint++)
		{
			std::vector<float> rotations;
			for (const float time : times)
			{
				const float angle = glm::radians(20.0f) * std::sin(glm::two_pi<float>() * time + 0.1f * static_cast<float>(joint));
				const glm::quat rotation = glm::angleAxis(angle, axis);
				rotations.insert(rotations.end(), { rotation.x, rotation.y, rotation.z, rotation.w });
			}
			channels.push_back(MakeChannel("Joint" + std::to_string(joint), AnimationPath::Rotation, AnimationInterpolation::Linear, times, rotations));
		}
		channels.push_back(MakeChannel("Joint0", AnimationPath::Translation, AnimationInterpolation::Linear, { 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f }));
		std::string error;
		Ref<AnimationClip> clip = AnimationClip::Create(std::move(name), std::move(channels), &error);
		REQUIRE_MESSAGE(clip, error);
		return clip;
	}

	// Two states that cross-fade into each other at every half loop for half a second: every animator always blends two
	// clips.
	Ref<AnimationController> CreateCrossFadeController()
	{
		AnimationControllerData data;
		AnimationState sway;
		sway.Name = "Sway";
		sway.Clip = UUID(c_SwayHandle);
		AnimationState nod;
		nod.Name = "Nod";
		nod.Clip = UUID(c_NodHandle);
		data.States = { sway, nod };
		AnimationTransition toNod;
		toNod.From = 0;
		toNod.To = 1;
		toNod.ExitTime = 0.5f;
		toNod.Duration = 0.5f;
		AnimationTransition toSway = toNod;
		toSway.From = 1;
		toSway.To = 0;
		data.Transitions = { toNod, toSway };
		return CreateController(std::move(data));
	}

	// An animation graph (version 2) of value nodes feeding a clip: Sway, played backwards while Speed is below 0 and the
	// Hold flag is not set (FloatCompare, Not, And), restarted while Speed reaches 10 (never). Its parameters are compared
	// every update: a graph's fixed costs over the clip's sampling.
	std::vector<uint8_t> StoreValueGraph(bool fills = false)
	{
		using Json = nlohmann::json;
		Json nodes = Json::array();
		nodes.push_back(NodeJson("Clip", "Clip", { { "Clip", "000000000000B101" } }));
		nodes.push_back(NodeJson("Speed", "FloatParameter", { { "Parameter", "Speed" } }));
		nodes.push_back(NodeJson("Hold", "BoolParameter", { { "Parameter", "Hold" } }));
		nodes.push_back(NodeJson("Backwards", "FloatCompare", { { "Comparison", "Less" }, { "Value", 0.0 } }));
		nodes.push_back(NodeJson("Free", "Not"));
		nodes.push_back(NodeJson("Reverse", "And"));
		nodes.push_back(NodeJson("Restart", "FloatCompare", { { "Comparison", "GreaterOrEqual" }, { "Value", 10.0 } }));
		Json links = Json::array();
		links.push_back(LinkJson("Speed", "Backwards", "Input"));
		links.push_back(LinkJson("Hold", "Free", "Input"));
		links.push_back(LinkJson("Backwards", "Reverse", "Input0"));
		links.push_back(LinkJson("Free", "Reverse", "Input1"));
		links.push_back(LinkJson("Speed", "Restart", "Input"));
		links.push_back(LinkJson("Reverse", "Clip", "PlayInReverse"));
		links.push_back(LinkJson("Restart", "Clip", "ResetTime"));
		links.push_back(LinkJson("Clip", "$Result", "Pose"));
		Json parameters = Json::array();
		parameters.push_back({ { "Name", "Speed" }, { "Type", "Float" }, { "Default", 1.0 } });
		if (fills)
			parameters.back()["Fill"] = "Speed";
		parameters.push_back({ { "Name", "Hold" }, { "Type", "Bool" } });
		const std::string text = JsonUtils::Dump(GraphControllerJson(GraphContentJson(std::move(nodes), std::move(links), std::move(parameters))));
		return std::vector<uint8_t>(text.begin(), text.end());
	}

	// The legs' rest pose through a FootIK node that is on (the Grounded parameter's default): two probes per animator after
	// physics, the legs' IK and the pelvis every update.
	std::vector<uint8_t> StoreFootIKGraph()
	{
		using Json = nlohmann::json;
		Json nodes = Json::array();
		nodes.push_back(NodeJson("Rest", "ReferencePose"));
		nodes.push_back(NodeJson("Grounded", "BoolParameter", { { "Parameter", "Grounded" } }));
		nodes.push_back(NodeJson("Feet", "FootIK", { { "LeftFoot", "Foot.L" }, { "RightFoot", "Foot.R" }, { "Pelvis", "Pelvis" }, { "MaxStepDown", 0.5 },
			{ "MaxPelvisDrop", 0.4 }, { "BlendInTime", 0.2 }, { "BlendOutTime", 0.2 } }));
		Json links = Json::array();
		links.push_back(LinkJson("Rest", "Feet", "Input"));
		links.push_back(LinkJson("Grounded", "Feet", "Enable"));
		links.push_back(LinkJson("Feet", "$Result", "Pose"));
		Json parameters = Json::array();
		parameters.push_back({ { "Name", "Grounded" }, { "Type", "Bool" }, { "Default", true } });
		const std::string text = JsonUtils::Dump(GraphControllerJson(GraphContentJson(std::move(nodes), std::move(links), std::move(parameters))));
		return std::vector<uint8_t>(text.begin(), text.end());
	}

	// The assets of the animators, loaded, in the active asset manager while it exists.
	class PerfAnimationAssets
	{
	public:
		PerfAnimationAssets()
		{
			AssetManager::SetActive(m_Manager);
			m_Manager->AddStored(c_SkeletonHandle, AssetType::Skeleton, CreateLongSkeleton()->Serialize(), "Perf/Skeleton");
			m_Manager->AddStored(c_SwayHandle, AssetType::AnimationClip, CreateWholeBodyClip(glm::vec3(0.0f, 0.0f, 1.0f), "Sway")->Serialize(), "Perf/Sway");
			m_Manager->AddStored(c_NodHandle, AssetType::AnimationClip, CreateWholeBodyClip(glm::vec3(1.0f, 0.0f, 0.0f), "Nod")->Serialize(), "Perf/Nod");
			m_Manager->AddStored(c_ControllerHandle, AssetType::AnimationController, StoreController(*CreateCrossFadeController()), "Perf/CrossFade.stanimator");
			m_Manager->AddStored(c_GraphHandle, AssetType::AnimationController, StoreValueGraph(), "Perf/Values.stanimator");
			m_Manager->AddStored(c_FillingGraphHandle, AssetType::AnimationController, StoreValueGraph(true), "Perf/FillingValues.stanimator");
			m_Manager->AddStored(c_LegsHandle, AssetType::Skeleton, CreateLegsSkeleton()->Serialize(), "Perf/Legs");
			m_Manager->AddStored(c_FootIKHandle, AssetType::AnimationController, StoreFootIKGraph(), "Perf/FootIK.stanimator");
			for (const uint64_t handle : { c_SkeletonHandle, c_SwayHandle, c_NodHandle, c_ControllerHandle, c_GraphHandle, c_FillingGraphHandle, c_LegsHandle, c_FootIKHandle })
				REQUIRE(m_Manager->LoadAssetSync(UUID(handle)));
		}

		~PerfAnimationAssets()
		{
			AssetManager::SetActive(nullptr);
		}

		PerfAnimationAssets(const PerfAnimationAssets&) = delete;
		PerfAnimationAssets& operator=(const PerfAnimationAssets&) = delete;
	private:
		Ref<FakeAssetManager> m_Manager = CreateRef<FakeAssetManager>();
	};

	// `count` animators in a grid, playing the cross-fading controller (or another) at slightly different speeds.
	void CreateAnimators(Scene& scene, uint32_t count, AnimatorCullingMode culling, uint64_t controller = c_ControllerHandle)
	{
		for (uint32_t index = 0; index < count; index++)
		{
			Entity entity = scene.CreateEntity("Animator");
			entity.GetComponent<TransformComponent>().Translation = glm::vec3(static_cast<float>(index % 100) * 2.0f, 0.0f, static_cast<float>(index / 100) * 2.0f);
			AnimatorComponent& animator = entity.AddComponent<AnimatorComponent>();
			animator.Skeleton = UUID(c_SkeletonHandle);
			animator.Controller = UUID(controller);
			animator.Speed = 0.9f + 0.2f * static_cast<float>(index) / static_cast<float>(count);
			animator.CullingMode = culling;
		}
	}

#if ST_WITH_PHYSICS
	// A frame of 100 pairs of legs 2 m apart, through FootIK on the ground made for them, which rises by `rise` along X.
	void MeasureFootIK(const char* metric, uint32_t probes, const std::function<void(Scene& scene)>& addGround, float rise)
	{
		Perf::ScopedApplicationJobSystem jobs;
		PerfAnimationAssets assets;
		Scene scene("FootIK");
		addGround(scene);
		for (uint32_t index = 0; index < 100; index++)
		{
			Entity entity = scene.CreateEntity("Legs");
			const float x = static_cast<float>(index % 10) * 2.0f;
			entity.GetComponent<TransformComponent>().Translation = glm::vec3(x, x * rise, static_cast<float>(index / 10) * 2.0f);
			AnimatorComponent& animator = entity.AddComponent<AnimatorComponent>();
			animator.Skeleton = UUID(c_LegsHandle);
			animator.Controller = UUID(c_FootIKHandle);
		}
		scene.OnRuntimeStart(SceneRuntimeMode::Play);
		AnimationSystem* system = scene.GetSystem<AnimationSystem>();
		REQUIRE(system);
		for (int frame = 0; frame < 40; frame++)
			scene.OnUpdateRuntime(1.0f / 60.0f);
		Perf::CheckBudgetConfirmed(metric, [&]
		{
			const Perf::Measurement frame = Perf::Measure(metric, 10, 60, [&]
			{
				scene.OnUpdateRuntime(1.0f / 60.0f);
			});
			CHECK(system->GetStats().Graphs == 100);
			CHECK(system->GetStats().Probes == probes);
			CHECK(system->GetStats().PostPhysics == 100);
			return frame.MedianMs;
		});
		scene.OnRuntimeStop();
	}
#endif

	void MeasureGraphs(const char* metric, uint64_t graph)
	{
		Perf::ScopedApplicationJobSystem jobs;
		PerfAnimationAssets assets;
		Scene scene("Graphs");
		CreateAnimators(scene, 1'000, AnimatorCullingMode::AlwaysAnimate, graph);
		scene.OnRuntimeStart();
		AnimationSystem* system = scene.GetSystem<AnimationSystem>();
		REQUIRE(system);
		for (int frame = 0; frame < 40; frame++)
			scene.OnUpdateRuntime(1.0f / 60.0f);
		Perf::CheckBudgetConfirmed(metric, [&]
		{
			const Perf::Measurement frame = Perf::Measure(metric, 10, 60, [&]
			{
				scene.OnUpdateRuntime(1.0f / 60.0f);
			});
			CHECK(system->GetStats().Graphs == 1'000);
			CHECK(system->GetStats().Evaluated == 1'000);
			return frame.MedianMs;
		});
		scene.OnRuntimeStop();
	}
}

TEST_SUITE("Perf.Animation")
{
	TEST_CASE("A frame of 1,000 animators of 60 joints, each cross-fading two clips")
	{
		Perf::ScopedApplicationJobSystem jobs;
		PerfAnimationAssets assets;
		Scene scene("Animators");
		CreateAnimators(scene, 1'000, AnimatorCullingMode::AlwaysAnimate);
		scene.OnRuntimeStart();
		AnimationSystem* system = scene.GetSystem<AnimationSystem>();
		REQUIRE(system);
		// Into the steady state: the first half second plays one clip, then the cross-fades never end.
		for (int frame = 0; frame < 40; frame++)
			scene.OnUpdateRuntime(1.0f / 60.0f);
		Perf::CheckBudgetConfirmed("Perf.Animation.Evaluate1000", [&]
		{
			const Perf::Measurement frame = Perf::Measure("Perf.Animation.Evaluate1000", 10, 60, [&]
			{
				scene.OnUpdateRuntime(1.0f / 60.0f);
			});
			CHECK(system->GetStats().Evaluated == 1'000);
			return frame.MedianMs;
		});
		// Cross-fades all along.
		uint32_t blending = 0;
		for (const auto [handle, component] : scene.GetRegistry().view<AnimatorComponent>().each())
			blending += system->FindInstance(Entity(handle, &scene))->IsInTransition() ? 1 : 0;
		CHECK(blending > 900);
		scene.OnRuntimeStop();
	}

	TEST_CASE("A frame of 1,000 animators of 60 joints, each running an animation graph of value nodes and a clip")
	{
		MeasureGraphs("Perf.Animation.Graph1000", c_GraphHandle);
	}

	TEST_CASE("The same with a parameter that follows the animator's motion")
	{
		MeasureGraphs("Perf.Animation.GraphFill1000", c_FillingGraphHandle);
	}

#if ST_WITH_PHYSICS
	TEST_CASE("A frame of 100 animators standing their feet on box3d steps through FootIK")
	{
		// A floor, and a 0.1 m step under every left foot: the legs stand 2 m apart, in ten columns along Z, each column's left
		// feet (0.1 m to +X) over a step from 0.02 m to +X of its legs.
		const auto addGround = [](Scene& scene)
		{
			Entity floor = scene.CreateEntity("Floor");
			floor.GetComponent<TransformComponent>().Translation = glm::vec3(10.0f, -0.5f, 10.0f);
			floor.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(12.0f, 0.5f, 12.0f);
			for (uint32_t column = 0; column < 10; column++)
			{
				Entity step = scene.CreateEntity("Step");
				step.GetComponent<TransformComponent>().Translation = glm::vec3(static_cast<float>(column) * 2.0f + 0.52f, 0.05f, 10.0f);
				step.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(0.5f, 0.05f, 12.0f);
			}
		};
		// A ray a foot.
		MeasureFootIK("Perf.Animation.FootIK100", 200, addGround, 0.0f);
	}

	TEST_CASE("The same across a slope, where the rays that look for a gap are cast around every lower foot")
	{
		// 20 degrees up along X: each right foot is lower than its legs, and two of the three lines around it meet the slope, so their
		// other ends are cast too.
		constexpr float c_Rise = 0.36397f;
		const auto addGround = [](Scene& scene)
		{
			Entity slope = scene.CreateEntity("Slope");
			const glm::quat rotation = glm::angleAxis(std::atan(c_Rise), glm::vec3(0.0f, 0.0f, 1.0f));
			slope.GetComponent<TransformComponent>().Translation = glm::vec3(10.0f, 10.0f * c_Rise, 10.0f) - rotation * glm::vec3(0.0f, 0.5f, 0.0f);
			slope.GetComponent<TransformComponent>().Rotation = rotation;
			slope.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(14.0f, 0.5f, 12.0f);
		};
		MeasureFootIK("Perf.Animation.FootIKSlope100", 700, addGround, c_Rise);
	}
#endif

	TEST_CASE("A frame of 10,000 WhenVisible animators no renderer sees")
	{
		Perf::ScopedApplicationJobSystem jobs;
		PerfAnimationAssets assets;
		Scene scene("Unseen");
		CreateAnimators(scene, 10'000, AnimatorCullingMode::WhenVisible);
		scene.OnRuntimeStart();
		AnimationSystem* system = scene.GetSystem<AnimationSystem>();
		REQUIRE(system);
		for (int frame = 0; frame < 40; frame++)
			scene.OnUpdateRuntime(1.0f / 60.0f);
		Perf::CheckBudgetConfirmed("Perf.Animation.CulledAnimators10k", [&]
		{
			const Perf::Measurement frame = Perf::Measure("Perf.Animation.CulledAnimators10k", 10, 60, [&]
			{
				scene.OnUpdateRuntime(1.0f / 60.0f);
			});
			// Time goes on for all of them, poses for none.
			CHECK(system->GetStats().Advanced == 10'000);
			CHECK(system->GetStats().Evaluated == 0);
			CHECK(system->GetStats().Culled == 10'000);
			return frame.MedianMs;
		});
		scene.OnRuntimeStop();
	}
}

TEST_SUITE("Perf.Asset")
{
	TEST_CASE("The clips beside a model are imported again, without the model")
	{
		// What a clip saved beside the sample's robot costs until it is applied, without the file watcher's delay: every clip
		// is made again, here its 14 own ones and 42 mirrored ones (baked, the costly kind).
		const Perf::ScopedApplicationJobSystem jobs;
		const std::filesystem::path root = CreateTemporaryDirectory("PerfModelClips");
		std::string error;
		const std::filesystem::path sample = CopySampleProject("ThirdPerson", &error);
		REQUIRE_MESSAGE(!sample.empty(), error);
		EditorAssetManagerSpecification specification;
		specification.AssetDirectory = root / "Assets";
		specification.CacheDirectory = root / "Cache";
		specification.WatchFiles = false;
		const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(sample / "Assets/Models/Robot/RobotExpressive.glb");
		REQUIRE(bytes);
		REQUIRE(FileSystem::WriteBytes(specification.AssetDirectory / "Robot.glb", *bytes));
		EditorAssetManager manager(specification);
		manager.Scan();
		const AssetHandle robot = manager.FindAssetByPath("Robot.glb");
		REQUIRE(robot.IsValid());
		const std::vector<ModelOwnClip> own = GltfImporter::FindOwnClips(manager.GetImportRecord(robot).value());
		REQUIRE(own.size() == 14);
		ModelClipFile file;
		for (uint32_t copy = 0; copy < 3; copy++)
		{
			for (const ModelOwnClip& clip : own)
				REQUIRE_FALSE(file.AddMirror(clip.Key, clip.Name + " Mirrored " + std::to_string(copy), own).empty());
		}
		std::optional<std::vector<uint8_t>> written;
		bool renamed = false;
		// The median: single imports wait for the disk now and then.
		Perf::CheckBudgetConfirmed("Perf.Asset.ImportClipsBesideModel", [&]
		{
			const Perf::Measurement import = Perf::Measure("Perf.Asset.ImportClipsBesideModel", 2, 15, [&]
			{
				renamed = !renamed;
				file.Clips.front().Name = renamed ? "Renamed" : "Mirrored";
				std::vector<uint8_t> next = file.Serialize();
				REQUIRE(manager.WriteCompanion(robot, ModelClipFile::c_Extension, next, written));
				written = std::move(next);
				manager.WaitForImports();
			});
			return import.MedianMs;
		});
		CHECK(manager.GetMetadata(DeriveSubAssetHandle(robot, std::string(ModelClipFile::c_SubAssetPrefix) + file.Clips.front().Key))->Name == file.Clips.front().Name);

		// Finding the steps of one of the model's own clips, which a graph that matches it to the ground and the Asset tab do on the
		// main thread the first time they need them.
		const Ref<Skeleton> skeleton = std::static_pointer_cast<Skeleton>(manager.LoadAssetSync(DeriveSubAssetHandle(robot, "Skeleton")));
		const Ref<AnimationClip> walking = std::static_pointer_cast<AnimationClip>(manager.LoadAssetSync(DeriveSubAssetHandle(robot, "Animation/Walking")));
		REQUIRE(skeleton);
		REQUIRE(walking);
		bool found = true;
		Perf::CheckBudgetConfirmed("Perf.Asset.FindClipSteps", [&]
		{
			return Perf::Measure("Perf.Asset.FindClipSteps", 2, 30, [&] { found = found && ClipAnalysis(*skeleton).Analyze(*walking).has_value(); }).MedianMs;
		});
		CHECK(found);
	}
}

TEST_SUITE("PerfGPU.Renderer")
{
	TEST_CASE("Render cost of 1,000 skinned characters of about 5,000 vertices, posed anew every frame")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		// 20 joints and 161 rings of 32 vertices: 5,152 vertices.
		const AssetHandle character = assets.Add(CreateSkinnedTube({ .Joints = 20, .RingsPerJoint = 8, .Sides = 32, .JointLength = 0.1f, .Radius = 0.25f }), "Character");
		Scene scene("Characters");
		Perf::AddCameraAndLight(scene);
		TestSkinningPoses poses;
		REQUIRE(scene.RegisterService<ISkinningPoses>(poses));
		// Two poses the characters alternate between: every frame each one has a new pose.
		const std::vector<glm::mat4> poseA = BentChain(20, 6, 0.1f);
		const std::vector<glm::mat4> poseB = BentChain(20, 12, 0.1f);
		constexpr uint32_t c_Characters = 1'000;
		std::vector<entt::entity> characters;
		for (uint32_t index = 0; index < c_Characters; index++)
		{
			const glm::vec3 position((static_cast<float>(index % 40) - 20.0f) * Perf::c_GridSpacing, 0.0f, (static_cast<float>(index / 40) - 12.5f) * Perf::c_GridSpacing);
			Entity entity = AddMesh(scene, character, BuiltinAssets::DefaultMaterial, position, "Character");
			entity.AddComponent<SkinComponent>().Animator = entity.GetUUID();
			poses.Poses[entity.GetHandle()] = poseA;
			characters.push_back(entity.GetHandle());
		}
		const float half = 40.0f * Perf::c_GridSpacing * 0.5f;
		SceneCamera camera = LookAt(glm::vec3(0.0f, half * 1.2f, half * 1.6f), glm::vec3(0.0f), 1920.0f / 1080.0f);
		SceneRenderer renderer;
		renderer.SetViewportSize(1920, 1080);

		uint64_t frameIndex = 0;
		Perf::CheckBudgetConfirmed("PerfGPU.Renderer.Skinned1000", [&]
		{
			std::vector<double> samples;
			for (int frame = 0; frame < 70; frame++)
			{
				// The animation system's part: new poses (outside the measured renderer).
				frameIndex++;
				for (const entt::entity handle : characters)
					poses.Poses[handle] = (frameIndex & 1) ? poseB : poseA;
				poses.Version++;
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				const auto start = std::chrono::steady_clock::now();
				REQUIRE(renderer.Render(scene, camera));
				const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
				gpu.GetDevice().EndFrame();
				if (frame >= 10)
					samples.push_back(milliseconds);
			}
			const Perf::Measurement measurement = Perf::Summarize(samples);
			const SceneRendererStats& stats = renderer.GetStats();
			const uint32_t skinnedInstances = GetDrawnCounts(renderer).SkinnedInstances;
			MESSAGE("1000 skinned characters: ", measurement.MedianMs, " ms median (", skinnedInstances, " skinned instances, ", stats.PaletteBytesUploaded,
				" palette bytes uploaded, extract ", stats.ExtractMs, " ms)");
			CHECK(skinnedInstances == c_Characters);
			CHECK(stats.PaletteBytesUploaded > 0);
			return measurement.MedianMs;
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
