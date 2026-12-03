#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/RuntimeGraphTestNodes.h"
#include "Strata/Animation/Graph/CachedPose.h"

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

	const char* const c_ClipHandleText = "00000000000000C1";

	Json FrozenParameter(bool frozen)
	{
		return Array({ { { "Name", "Frozen" }, { "Type", "Bool" }, { "Default", frozen } } });
	}

	// A clip played through Test.Freeze, frozen by the Frozen parameter.
	Ref<const AnimationGraphDefinition> CompileFreezeGraph(bool frozen = false)
	{
		return GraphTestHarness::Compile(
			GraphContentJson(Array({ NodeJson("Clip", "Clip", { { "Clip", c_ClipHandleText }, { "Speed", 1.3 } }), NodeJson("ReadFrozen", "BoolParameter", { { "Parameter", "Frozen" } }),
								 NodeJson("Freeze", "Test.Freeze") }),
				Array({ LinkJson("Clip", "Freeze", "Input"), LinkJson("ReadFrozen", "Freeze", "Freeze"), LinkJson("Freeze", "$Result", "Pose") }), FrozenParameter(frozen)),
			GetRuntimeTestNodeRegistry());
	}

	Ref<const AnimationGraphDefinition> CompilePlainClipGraph()
	{
		return GraphTestHarness::Compile(GraphContentJson(Array({ NodeJson("Clip", "Clip", { { "Clip", c_ClipHandleText }, { "Speed", 1.3 } }) }),
											 Array({ LinkJson("Clip", "$Result", "Pose") })),
			GetRuntimeTestNodeRegistry());
	}

	std::vector<JointPose> PoseOf(std::span<const JointPose> pose)
	{
		return std::vector<JointPose>(pose.begin(), pose.end());
	}

	// A chain of `count` Test.Hoard nodes over the rest pose.
	Json HoardGraph(uint32_t count)
	{
		Json nodes = Array({ NodeJson("Rest", "ReferencePose") });
		Json links = Json::array();
		std::string previous = "Rest";
		for (uint32_t index = 0; index < count; index++)
		{
			const std::string id = "Hoard" + std::to_string(index);
			nodes.push_back(NodeJson(id, "Test.Hoard"));
			links.push_back(LinkJson(previous, id, "Input"));
			previous = id;
		}
		links.push_back(LinkJson(previous, "$Result", "Pose"));
		return GraphContentJson(nodes, links);
	}

}

TEST_SUITE("Animation.Graph.CachedPose")
{
	TEST_CASE("A cached pose store creates poses up to its capacity, refuses more and reuses destroyed ones")
	{
		CachedPoseStore store;
		store.Prepare(3, 2);
		CHECK(store.GetCapacity() == 2);
		const CachedPoseID first = store.Create();
		const CachedPoseID second = store.Create();
		REQUIRE(first != c_NoCachedPose);
		REQUIRE(second != c_NoCachedPose);
		CHECK(first != second);
		CHECK(store.Create() == c_NoCachedPose);
		CHECK(store.GetRefusedCount() == 1);
		CHECK(store.GetInUseCount() == 2);
		REQUIRE(store.Get(first));
		CHECK(store.Get(first)->Joints.size() == 3);
		CHECK(store.Get(first)->State == PoseState::Unset);

		store.Get(first)->State = PoseState::Pose;
		store.Destroy(first);
		// Until the next release the destroyed pose keeps its pose and its place: tasks of the update may still read it.
		REQUIRE(store.Get(first));
		CHECK(store.Get(first)->State == PoseState::Pose);
		CHECK(store.GetInUseCount() == 2);
		CHECK(store.Create() == c_NoCachedPose);
		store.ReleaseDestroyed();
		CHECK(store.Get(first) == nullptr);
		CHECK(store.GetInUseCount() == 1);
		// Destroying what is not in use changes nothing.
		store.Destroy(first);
		store.Destroy(c_NoCachedPose);
		store.Destroy(99);
		store.ReleaseDestroyed();
		CHECK(store.GetInUseCount() == 1);
		const CachedPoseID again = store.Create();
		CHECK(again == first);
		CHECK(store.Get(again)->State == PoseState::Unset);
		CHECK(store.Get(c_NoCachedPose) == nullptr);

		store.Prepare(3, CachedPoseStore::c_MaxCachedPoses + 10);
		CHECK(store.GetCapacity() == CachedPoseStore::c_MaxCachedPoses);
		CHECK(store.GetInUseCount() == 0);
	}

	TEST_CASE("A cached pose holds the last pose written into it while time goes on, bit for bit")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const std::vector<Ref<Asset>> resources { CreateWaveClip(1.3f, 2.0f) };
		const Ref<const AnimationGraphDefinition> definition = CompileFreezeGraph();
		CHECK(definition->GetCachedPoseCapacity() == 1);
		GraphTestHarness frozen(definition, skeleton, resources);
		GraphTestHarness plain(CompilePlainClipGraph(), skeleton, resources);
		CHECK(plain.GetInstance().GetCachedPoses().GetCapacity() == 0);

		const float steps[] = { 0.1f, 0.37f, 1.0f / 60.0f, 0.25f };
		for (const float step : steps)
		{
			frozen.Update(step);
			plain.Update(step);
			CHECK(PoseOf(frozen.GetPose()) == PoseOf(plain.GetPose()));
		}
		CHECK(frozen.GetInstance().GetCachedPoses().GetInUseCount() == 1);
		const std::vector<JointPose> held = PoseOf(frozen.GetPose());
		frozen.SetBool("Frozen", true);
		for (const float step : steps)
		{
			frozen.Update(step);
			CHECK(PoseOf(frozen.GetPose()) == held);
		}
		// Unfrozen, the clip goes on from where it stopped (it was not updated while frozen).
		frozen.SetBool("Frozen", false);
		for (const float step : steps)
		{
			frozen.Update(step);
			plain.Update(step);
			CHECK(PoseOf(frozen.GetPose()) == PoseOf(plain.GetPose()));
		}
	}

	TEST_CASE("Reading a cached pose nothing was written into gives no pose: the rest pose")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const std::vector<Ref<Asset>> resources { CreateWaveClip(1.3f, 2.0f) };
		GraphTestHarness harness(CompileFreezeGraph(true), skeleton, resources);
		harness.Update(0.2f);
		CHECK(PoseOf(harness.GetPose()) == skeleton->GetRestPose());
	}

	TEST_CASE("Cached poses belong to their instance, not to the pool workers lend")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const std::vector<Ref<Asset>> resources { CreateWaveClip(1.3f, 2.0f) };
		const Ref<const AnimationGraphDefinition> definition = CompileFreezeGraph();
		AnimationGraphInstance a(definition, skeleton, resources);
		AnimationGraphInstance b(definition, skeleton, resources);
		PoseBufferPool pool;
		std::vector<JointPose> poseA(skeleton->GetJointCount());
		std::vector<JointPose> poseB(skeleton->GetJointCount());

		a.Update(0.3f);
		REQUIRE(a.ExecutePrePhysicsTasks(pool, poseA) == PoseTaskStatus::Complete);
		const std::vector<JointPose> heldA = poseA;
		const uint32_t frozenParameter = static_cast<uint32_t>(a.FindParameter("Frozen"));
		REQUIRE(a.SetBool(frozenParameter, true));
		for (int update = 0; update < 5; update++)
		{
			// B plays on through the same pool between A's updates.
			b.Update(0.13f);
			REQUIRE(b.ExecutePrePhysicsTasks(pool, poseB) == PoseTaskStatus::Complete);
			a.Update(0.2f);
			REQUIRE(a.ExecutePrePhysicsTasks(pool, poseA) == PoseTaskStatus::Complete);
			CHECK(poseA == heldA);
			CHECK(poseB != heldA);
		}
	}

	TEST_CASE("The definition bounds the cached poses its nodes hold, and types declare theirs")
	{
		const Ref<const AnimationGraphDefinition> full = GraphTestHarness::Compile(HoardGraph(16), GetRuntimeTestNodeRegistry());
		CHECK(full->GetCachedPoseCapacity() == CachedPoseStore::c_MaxCachedPoses);
		GraphTestHarness harness(full, CreateArmSkeleton());
		harness.Update(0.1f);
		CHECK(harness.GetInstance().GetCachedPoses().GetInUseCount() == CachedPoseStore::c_MaxCachedPoses);
		CHECK(harness.GetInstance().GetCachedPoses().GetRefusedCount() == 0);

		const std::string problem = GraphTestHarness::GetProblem(HoardGraph(17), GetRuntimeTestNodeRegistry());
		CHECK(problem.find("cached poses") != std::string::npos);

		AnimationNodeRegistry registry;
		AnimationNodeDescriptor greedy = MakeAnimationNodeDescriptor<TestFreezeNode>("Greedy", "Test", GraphValueType::Pose, "");
		greedy.MaxCachedPoses = AnimationNodeRegistry::c_MaxCachedPosesPerNode + 1;
		std::string error;
		CHECK_FALSE(registry.Register(std::move(greedy), &error));
		CHECK(error.find("cached poses") != std::string::npos);
		AnimationNodeDescriptor value = MakeAnimationNodeDescriptor<TestFreezeNode>("Value", "Test", GraphValueType::Float, "");
		value.MaxCachedPoses = 1;
		CHECK_FALSE(registry.Register(std::move(value), &error));
		CHECK(error.find("pose nodes") != std::string::npos);
	}
}
