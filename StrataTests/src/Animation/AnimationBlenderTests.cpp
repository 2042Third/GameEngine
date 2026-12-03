#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/CoreGraphTestNodes.h"
#include "Animation/GraphTestHarness.h"
#include "Asset/AssetTestUtils.h"
#include "Strata/Animation/AnimationBlender.h"
#include "Strata/Animation/Graph/AnimationGraphBinding.h"
#include "Strata/Animation/Graph/BoneMaskTask.h"
#include "Strata/Animation/Graph/ZeroPoseNode.h"
#include "Strata/Core/JobSystem.h"

#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <limits>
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

	glm::quat Turn(float degrees, const glm::vec3& axis)
	{
		return glm::angleAxis(glm::radians(degrees), axis);
	}

	const glm::vec3 c_X(1.0f, 0.0f, 0.0f);
	const glm::vec3 c_Y(0.0f, 1.0f, 0.0f);
	const glm::vec3 c_Z(0.0f, 0.0f, 1.0f);

	bool SameRotation(const glm::quat& a, const glm::quat& b)
	{
		return std::abs(glm::dot(a, b)) > 1.0f - 1.0e-6f;
	}

	bool SameVector(const glm::vec3& a, const glm::vec3& b)
	{
		return glm::all(glm::lessThanEqual(glm::abs(a - b), glm::vec3(1.0e-5f)));
	}

	void CheckJoint(const JointPose& actual, const glm::vec3& translation, const glm::quat& rotation, const glm::vec3& scale)
	{
		CHECK(SameVector(actual.Translation, translation));
		CHECK(SameRotation(actual.Rotation, rotation));
		CHECK(SameVector(actual.Scale, scale));
	}

	std::vector<JointPose> PoseOf(std::span<const JointPose> pose)
	{
		return std::vector<JointPose>(pose.begin(), pose.end());
	}

	// A graph blending two Test.FixedPose variants with Test.BlendDriver; bone mask 0 weighs the elbow 1 and the wrist 0.5.
	Json BlendGraph(int32_t source, int32_t target, const char* mode, float weight, int32_t mask = -1)
	{
		return GraphContentJson(Array({ NodeJson("Source", "Test.FixedPose", { { "Variant", source } }), NodeJson("Target", "Test.FixedPose", { { "Variant", target } }),
									NodeJson("Blend", "Test.BlendDriver", { { "Mode", mode }, { "Weight", weight }, { "Mask", mask } }) }),
			Array({ LinkJson("Source", "Blend", "Source"), LinkJson("Target", "Blend", "Target"), LinkJson("Blend", "$Result", "Pose") }), Json::array(),
			Array({ { { "Name", "Arm" }, { "Weights", Array({ { { "Joint", "Elbow" }, { "Weight", 1.0 } }, { { "Joint", "Wrist" }, { "Weight", 0.5 } } }) } } }));
	}

	std::vector<JointPose> RunBlendGraph(const Json& content)
	{
		GraphTestHarness harness(content, CreateArmSkeleton(), GetCoreTestNodeRegistry());
		harness.Update(0.1f);
		return PoseOf(harness.GetPose());
	}

}

TEST_SUITE("Animation.Graph.Blend")
{
	TEST_CASE("Parent-space blends interpolate each joint's translation, rotation and non-uniform scale by the weight")
	{
		const std::vector<JointPose> a = GetFixedPose(0);
		const std::vector<JointPose> b = GetFixedPose(1);
		std::vector<JointPose> result(3);

		AnimationBlender::Blend(a, b, 0.5f, nullptr, result);
		CheckJoint(result[0], glm::vec3(1.0f, 0.0f, 0.0f), Turn(45.0f, c_Y), glm::vec3(1.0f, 1.0f, 2.0f));
		CheckJoint(result[1], glm::vec3(0.0f, 1.0f, 0.0f), Turn(45.0f, c_Z), glm::vec3(2.0f, 2.0f, 1.0f));
		CheckJoint(result[2], glm::vec3(0.0f, 1.5f, 0.0f), Turn(45.0f, c_X), glm::vec3(0.75f, 1.0f, 1.0f));

		// Weights 0 and 1 (and within 1e-6 of 1) are the poses as they are.
		AnimationBlender::Blend(a, b, 0.0f, nullptr, result);
		CHECK(result == a);
		AnimationBlender::Blend(a, b, 1.0f - 1.0e-7f, nullptr, result);
		CHECK(result == b);
		AnimationBlender::Blend(a, b, std::numeric_limits<float>::quiet_NaN(), nullptr, result);
		CHECK(result == a);

		// Per-joint weights: 0 keeps the source, 1 takes the target, between blends; weight 1 overall is the target.
		const std::vector<float> weights { 0.0f, 1.0f, 0.5f };
		const BoneMaskWeights mask(weights);
		AnimationBlender::Blend(a, b, 0.999f, &mask, result);
		CHECK(result[0] == a[0]);
		CHECK(result[1] == AnimationBlender::BlendJoint(a[1], b[1], 0.999f));
		CheckJoint(result[2], glm::vec3(0.0f, 1.4995f, 0.0f), Turn(90.0f * 0.4995f, c_X), glm::vec3(1.0f - 0.5f * 0.4995f, 1.0f, 1.0f));
		AnimationBlender::Blend(a, b, 1.0f, &mask, result);
		CHECK(result == b);

		// In place (the result is the source).
		std::vector<JointPose> inPlace = a;
		AnimationBlender::Blend(inPlace, b, 0.5f, nullptr, inPlace);
		AnimationBlender::Blend(a, b, 0.5f, nullptr, result);
		CHECK(inPlace == result);
	}

	TEST_CASE("Overlays leave joints outside the mask bit for bit, and interpolate the masked ones also at weight 1")
	{
		const std::vector<JointPose> a = GetFixedPose(0);
		const std::vector<JointPose> b = GetFixedPose(1);
		std::vector<JointPose> result(3);
		const std::vector<float> weights { 0.0f, 1.0f, 0.5f };
		const BoneMaskWeights mask(weights);
		AnimationBlender::OverlayBlend(a, b, 1.0f, &mask, result);
		CHECK(result[0] == a[0]);
		CHECK(result[1] == AnimationBlender::BlendJoint(a[1], b[1], 1.0f));
		CheckJoint(result[1], b[1].Translation, b[1].Rotation, b[1].Scale);
		CheckJoint(result[2], glm::vec3(0.0f, 1.5f, 0.0f), Turn(45.0f, c_X), glm::vec3(0.75f, 1.0f, 1.0f));
	}

	TEST_CASE("Additive blends add translations and scales and turn each joint in its own frame, by the weight")
	{
		const std::vector<JointPose> a = GetFixedPose(1);
		const std::vector<JointPose> additive = GetFixedPose(2);
		std::vector<JointPose> result(3);
		AnimationBlender::AdditiveBlend(a, additive, 0.5f, nullptr, result);
		CheckJoint(result[0], glm::vec3(2.5f, 0.0f, 0.0f), Turn(90.0f, c_Y), glm::vec3(1.0f, 1.0f, 3.0f));
		// The elbow's own quarter turn about +Z, half of it, after its 90 degrees about +Z.
		CheckJoint(result[1], glm::vec3(0.0f, 1.0f, 0.0f), Turn(135.0f, c_Z), glm::vec3(3.0f, 2.5f, 1.0f));
		CheckJoint(result[2], a[2].Translation, a[2].Rotation, a[2].Scale);

		// Turning in the joint's frame: the shoulder's additive turn about its own X after its turn about +Y.
		std::vector<JointPose> turned = additive;
		turned[0].Rotation = Turn(90.0f, c_X);
		AnimationBlender::AdditiveBlend(a, turned, 1.0f, nullptr, result);
		CHECK(SameRotation(result[0].Rotation, Turn(90.0f, c_Y) * Turn(90.0f, c_X)));

		// Masked per joint, and onto the rest pose.
		const std::vector<float> weights { 0.0f, 1.0f, 1.0f };
		const BoneMaskWeights mask(weights);
		AnimationBlender::AdditiveBlend(a, additive, 1.0f, &mask, result);
		CHECK(result[0] == a[0]);
		CheckJoint(result[1], glm::vec3(0.0f, 1.0f, 0.0f), Turn(180.0f, c_Z), glm::vec3(3.0f, 3.0f, 1.0f));
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		AnimationBlender::ApplyAdditiveToReferencePose(skeleton->GetRestPose(), additive, 1.0f, nullptr, result);
		CheckJoint(result[0], glm::vec3(1.0f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
		CheckJoint(result[1], glm::vec3(0.0f, 1.0f, 0.0f), Turn(90.0f, c_Z), glm::vec3(1.0f, 2.0f, 1.0f));
	}

	TEST_CASE("Model-space blends keep the layer's orientation in the model on masked joints, and the base elsewhere")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const std::vector<JointPose> base = GetFixedPose(1);  // The shoulder turned a quarter about +Y
		const std::vector<JointPose> layer = GetFixedPose(0); // Everything facing the model's axes
		std::vector<JointPose> result(3);
		std::vector<JointPose> scratch0(3);
		std::vector<JointPose> scratch1(3);
		const std::vector<float> weights { 0.0f, 1.0f, 0.0f };
		const BoneMaskWeights mask(weights);
		AnimationBlender::ModelSpaceBlend(skeleton->GetParents(), base, layer, 1.0f, &mask, result, scratch0, scratch1);
		// The root is masked out: the base's (Esoterica left it at the layer's).
		CHECK(result[0] == base[0]);
		// The elbow faces the model's axes, whatever the shoulder does: undoing the shoulder's turn.
		CheckJoint(result[1], layer[1].Translation, Turn(-90.0f, c_Y), layer[1].Scale);
		CHECK(SameRotation(base[0].Rotation * result[1].Rotation, layer[1].Rotation));
		CHECK(result[2] == base[2]);

		// Half the layer: the model-space result blended over the base.
		std::vector<JointPose> half(3);
		AnimationBlender::ModelSpaceBlend(skeleton->GetParents(), base, layer, 0.5f, &mask, half, scratch0, scratch1);
		CheckJoint(half[0], base[0].Translation, base[0].Rotation, base[0].Scale);
		CHECK(half[1] == AnimationBlender::BlendJoint(base[1], result[1], 0.5f));

		// Without a mask every joint takes the layer's model orientation (the root its own).
		AnimationBlender::ModelSpaceBlend(skeleton->GetParents(), base, layer, 1.0f, nullptr, result, scratch0, scratch1);
		for (size_t joint = 0; joint < result.size(); joint++)
			CheckJoint(result[joint], layer[joint].Translation, layer[joint].Rotation, layer[joint].Scale);
	}

	TEST_CASE("Model-space blends turn a masked joint below a gap in the mask against the result's parent")
	{
		// Shoulder and wrist masked in, the elbow between them out: the elbow keeps the base's local rotation under the
		// layer's shoulder, and the wrist still faces where the layer's does in the model.
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		std::vector<JointPose> base(3);
		std::vector<JointPose> layer(3);
		base[0].Rotation = Turn(30.0f, c_Z);
		base[1].Rotation = Turn(40.0f, c_X);
		base[2].Rotation = Turn(10.0f, c_Y);
		layer[0].Rotation = Turn(-20.0f, c_Y);
		layer[1].Rotation = Turn(60.0f, c_Z);
		layer[2].Rotation = Turn(25.0f, c_X);
		std::vector<JointPose> result(3);
		std::vector<JointPose> scratch0(3);
		std::vector<JointPose> scratch1(3);
		const std::vector<float> weights { 1.0f, 0.0f, 1.0f };
		const BoneMaskWeights mask(weights);
		AnimationBlender::ModelSpaceBlend(skeleton->GetParents(), base, layer, 1.0f, &mask, result, scratch0, scratch1);
		CHECK(SameRotation(result[0].Rotation, layer[0].Rotation));
		CHECK(result[1] == base[1]);
		CHECK(SameRotation(result[0].Rotation * result[1].Rotation * result[2].Rotation, layer[0].Rotation * layer[1].Rotation * layer[2].Rotation));
	}

	TEST_CASE("Root motion deltas blend, add or ignore one side")
	{
		const AnimationTransform source;
		const AnimationTransform target { glm::vec3(2.0f, 0.0f, 0.0f), Turn(90.0f, c_Y) };
		const AnimationTransform blended = AnimationBlender::BlendRootMotionDeltas(source, target, 0.5f);
		CHECK(SameVector(blended.Translation, glm::vec3(1.0f, 0.0f, 0.0f)));
		CHECK(SameRotation(blended.Rotation, Turn(45.0f, c_Y)));
		const AnimationTransform start { glm::vec3(0.0f, 0.0f, 1.0f), Turn(90.0f, c_Y) };
		const AnimationTransform added = AnimationBlender::BlendRootMotionDeltas(start, target, 0.5f, RootMotionBlendMode::Additive);
		CHECK(SameVector(added.Translation, glm::vec3(1.0f, 0.0f, 1.0f)));
		CHECK(SameRotation(added.Rotation, Turn(135.0f, c_Y)));
		CHECK(AnimationBlender::BlendRootMotionDeltas(start, target, 0.5f, RootMotionBlendMode::IgnoreSource).Translation == target.Translation);
		CHECK(AnimationBlender::BlendRootMotionDeltas(start, target, 0.5f, RootMotionBlendMode::IgnoreTarget).Translation == start.Translation);
		CHECK(AnimationBlender::BlendRootMotionDeltas(start, target, std::numeric_limits<float>::infinity()).Translation == start.Translation);
	}

	TEST_CASE("Weights are sanitized: not finite or below 0 is 0, above 1 or within 1e-6 of 1 is 1")
	{
		CHECK(AnimationBlender::SanitizeWeight(std::numeric_limits<float>::quiet_NaN()) == 0.0f);
		CHECK(AnimationBlender::SanitizeWeight(-0.5f) == 0.0f);
		CHECK(AnimationBlender::SanitizeWeight(0.3f) == 0.3f);
		CHECK(AnimationBlender::SanitizeWeight(1.0f - 5.0e-7f) == 1.0f);
		CHECK(AnimationBlender::SanitizeWeight(1.0f - 1.0e-3f) == 1.0f - 1.0e-3f);
		CHECK(AnimationBlender::SanitizeWeight(7.0f) == 1.0f);
	}

	TEST_CASE("Bone mask weights evaluate a mask task list per joint on the graph's binding")
	{
		GraphTestHarness harness(BlendGraph(0, 1, "Blend", 0.5f), CreateArmSkeleton(), GetCoreTestNodeRegistry());
		const AnimationGraphBinding& binding = harness.GetInstance().GetBinding();
		REQUIRE(binding.GetBoneMaskCount() == 1);

		const BoneMaskTaskList mask(BoneMaskTask::MakeMask(0));
		const BoneMaskWeights masked(mask, &binding);
		REQUIRE(masked.IsValid());
		CHECK(masked.GetWeight(0) == 0.0f);
		CHECK(masked.GetWeight(1) == 1.0f);
		CHECK(masked.GetWeight(2) == 0.5f);
		CHECK(masked.GetWeight(7) == 0.0f);

		// The mask blended halfway towards a generated mask of 0.25, then scaled by a half and combined with the mask.
		BoneMaskTaskList list = mask;
		REQUIRE(list.BlendToGeneratedMask(0.25f, 0.5f));
		REQUIRE(list.Add(BoneMaskTask::MakeScale(list.GetLastTaskIndex(), 0.5f)));
		REQUIRE(list.Add(BoneMaskTask::MakeCombine(list.GetLastTaskIndex(), 0)));
		const BoneMaskWeights combined(list, &binding);
		REQUIRE(combined.IsValid());
		auto expected = [](float weight)
		{
			const float blended = weight + (0.25f - weight) * 0.5f;
			return blended * 0.5f * weight;
		};
		CHECK(combined.GetWeight(0) == doctest::Approx(expected(0.0f)));
		CHECK(combined.GetWeight(1) == doctest::Approx(expected(1.0f)));
		CHECK(combined.GetWeight(2) == doctest::Approx(expected(0.5f)));

		// The empty list weighs every joint fully; masks the binding lacks make the weights invalid.
		const BoneMaskTaskList empty;
		CHECK(BoneMaskWeights(empty, &binding).GetWeight(2) == 1.0f);
		const BoneMaskTaskList missingMask(BoneMaskTask::MakeMask(3));
		const BoneMaskWeights missing(missingMask, &binding);
		CHECK_FALSE(missing.IsValid());
		CHECK_FALSE(BoneMaskWeights(mask, nullptr).IsValid());
	}

	TEST_CASE("The blend tasks blend their dependencies' poses as the blender does, with bone mask weights")
	{
		const std::vector<JointPose> a = GetFixedPose(0);
		const std::vector<JointPose> b = GetFixedPose(1);
		const std::vector<JointPose> additive = GetFixedPose(2);
		const std::vector<float> maskWeights { 0.0f, 1.0f, 0.5f };
		const BoneMaskWeights mask(maskWeights);
		std::vector<JointPose> expected(3);

		AnimationBlender::Blend(a, b, 0.3f, nullptr, expected);
		CHECK(RunBlendGraph(BlendGraph(0, 1, "Blend", 0.3f)) == expected);
		AnimationBlender::Blend(a, b, 0.3f, &mask, expected);
		CHECK(RunBlendGraph(BlendGraph(0, 1, "Blend", 0.3f, 0)) == expected);
		AnimationBlender::OverlayBlend(a, b, 1.0f, &mask, expected);
		CHECK(RunBlendGraph(BlendGraph(0, 1, "Overlay", 1.0f, 0)) == expected);
		AnimationBlender::AdditiveBlend(b, additive, 0.6f, &mask, expected);
		CHECK(RunBlendGraph(BlendGraph(1, 2, "Additive", 0.6f, 0)) == expected);

		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		std::vector<JointPose> scratch0(3);
		std::vector<JointPose> scratch1(3);
		AnimationBlender::ModelSpaceBlend(skeleton->GetParents(), b, a, 0.8f, &mask, expected, scratch0, scratch1);
		CHECK(RunBlendGraph(BlendGraph(1, 0, "ModelSpace", 0.8f, 0)) == expected);
	}

	TEST_CASE("Blend tasks read a missing pose as the rest pose (the zero pose beside an additive), and refuse to mix additive and full poses")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const std::vector<JointPose>& rest = skeleton->GetRestPose();
		const std::vector<JointPose> a = GetFixedPose(0);
		const std::vector<JointPose> additive = GetFixedPose(2);
		std::vector<JointPose> expected(3);

		// Variant 3 leaves no pose.
		AnimationBlender::Blend(rest, a, 0.25f, nullptr, expected);
		CHECK(RunBlendGraph(BlendGraph(3, 0, "Blend", 0.25f)) == expected);
		AnimationBlender::Blend(a, rest, 0.25f, nullptr, expected);
		CHECK(RunBlendGraph(BlendGraph(0, 3, "Blend", 0.25f)) == expected);
		// An overlay without a target and an additive of nothing change nothing.
		CHECK(RunBlendGraph(BlendGraph(0, 3, "Overlay", 1.0f)) == a);
		CHECK(RunBlendGraph(BlendGraph(0, 3, "Additive", 1.0f)) == a);
		// An additive onto no pose is added onto the rest pose.
		AnimationBlender::ApplyAdditiveToReferencePose(rest, additive, 0.5f, nullptr, expected);
		CHECK(RunBlendGraph(BlendGraph(3, 2, "Additive", 0.5f)) == expected);
		// Two missing poses are no pose: the graph's result is the rest pose.
		CHECK(RunBlendGraph(BlendGraph(3, 3, "Blend", 0.5f)) == rest);

		// Mixing kinds is an error: the rest pose.
		CHECK(RunBlendGraph(BlendGraph(0, 2, "Blend", 0.5f)) == rest);
		CHECK(RunBlendGraph(BlendGraph(0, 0, "Additive", 0.5f)) == rest);
		CHECK(RunBlendGraph(BlendGraph(2, 0, "ModelSpace", 0.5f)) == rest);
	}

	TEST_CASE("A blend task whose mask names a mask the graph lacks fails the update to the rest pose")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		GraphTestHarness harness(BlendGraph(0, 1, "Blend", 0.5f, 5), skeleton, GetCoreTestNodeRegistry());
		harness.UpdateGraph(0.1f);
		CHECK(harness.ExecuteStage(PoseTaskStage::PrePhysics) == PoseTaskStatus::Failed);
		CHECK(PoseOf(harness.GetPose()) == skeleton->GetRestPose());
	}

	TEST_CASE("The zero pose adds nothing, and a graph ending in an additive pose shows it on the rest pose")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const std::vector<JointPose>& rest = skeleton->GetRestPose();
		{
			GraphTestHarness harness(GraphContentJson(Array({ NodeJson("Zero", "ZeroPose") }), Array({ LinkJson("Zero", "$Result", "Pose") })), skeleton,
				GetCoreTestNodeRegistry());
			const PoseNodeResult result = harness.Update(0.1f);
			CHECK(result.HasRegisteredTasks());
			CHECK(result.Events.IsEmpty());
			for (size_t joint = 0; joint < rest.size(); joint++)
				CheckJoint(harness.GetPose()[joint], rest[joint].Translation, rest[joint].Rotation, rest[joint].Scale);
		}
		{
			const Json content = GraphContentJson(Array({ NodeJson("Pose", "Test.FixedPose", { { "Variant", 1 } }), NodeJson("Zero", "ZeroPose"),
													  NodeJson("Add", "Test.BlendDriver", { { "Mode", "Additive" }, { "Weight", 1.0 } }) }),
				Array({ LinkJson("Pose", "Add", "Source"), LinkJson("Zero", "Add", "Target"), LinkJson("Add", "$Result", "Pose") }));
			CHECK(RunBlendGraph(content) == GetFixedPose(1));
		}
		std::vector<JointPose> expected(3);
		AnimationBlender::ApplyAdditiveToReferencePose(rest, GetFixedPose(2), 1.0f, nullptr, expected);
		CHECK(RunBlendGraph(GraphContentJson(Array({ NodeJson("Additive", "Test.FixedPose", { { "Variant", 2 } }) }), Array({ LinkJson("Additive", "$Result", "Pose") })))
			== expected);
		CHECK(RunBlendGraph(GraphContentJson(Array({ NodeJson("None", "Test.FixedPose", { { "Variant", 3 } }) }), Array({ LinkJson("None", "$Result", "Pose") }))) == rest);
	}

	TEST_CASE("Blends and clips pose bit for bit alike on any number of worker threads")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Ref<AnimationClip> clip = CreateWaveClip(1.3f, 2.0f);
		const std::vector<Ref<Asset>> resources { clip };
		// A clip overlaid on a blend of two poses through the arm mask, and laid in model space over the result.
		const Json content = GraphContentJson(
			Array({ NodeJson("A", "Test.FixedPose", { { "Variant", 0 } }), NodeJson("B", "Test.FixedPose", { { "Variant", 1 } }),
				NodeJson("B2", "Test.FixedPose", { { "Variant", 1 } }),
				NodeJson("Clip", "Clip", { { "Clip", "00000000000000C1" }, { "Speed", 1.3 } }),
				NodeJson("Mix", "Test.BlendDriver", { { "Mode", "Blend" }, { "Weight", 0.35 } }),
				NodeJson("Layer", "Test.BlendDriver", { { "Mode", "Overlay" }, { "Weight", 0.8 }, { "Mask", 0 } }),
				NodeJson("Model", "Test.BlendDriver", { { "Mode", "ModelSpace" }, { "Weight", 0.6 }, { "Mask", 0 } }) }),
			Array({ LinkJson("A", "Mix", "Source"), LinkJson("B", "Mix", "Target"), LinkJson("Mix", "Layer", "Source"), LinkJson("Clip", "Layer", "Target"),
				LinkJson("Layer", "Model", "Source"), LinkJson("B2", "Model", "Target"), LinkJson("Model", "$Result", "Pose") }),
			Json::array(),
			Array({ { { "Name", "Arm" }, { "Weights", Array({ { { "Joint", "Shoulder" }, { "Weight", 0.25 } }, { { "Joint", "Elbow" }, { "Weight", 1.0 } } }) } } }));
		const Ref<const AnimationGraphDefinition> definition = GraphTestHarness::Compile(content, GetCoreTestNodeRegistry());
		constexpr uint32_t c_Animators = 8;
		constexpr uint32_t c_Updates = 40;

		// Every animator's poses over the updates, run on the calling thread or as one job each.
		auto run = [&](bool jobs)
		{
			std::vector<Scope<AnimationGraphInstance>> instances;
			std::vector<PoseBufferPool> pools(c_Animators);
			std::vector<std::vector<JointPose>> poses(c_Animators, std::vector<JointPose>(skeleton->GetJointCount()));
			std::vector<uint8_t> complete(c_Animators, 1);
			for (uint32_t animator = 0; animator < c_Animators; animator++)
				instances.push_back(CreateScope<AnimationGraphInstance>(definition, skeleton, resources));
			std::vector<std::vector<JointPose>> history(c_Animators);
			auto step = [&](uint32_t animator, uint32_t update)
			{
				AnimationGraphInstance& instance = *instances[animator];
				instance.Update(0.01f * static_cast<float>(1 + (update + animator) % 7));
				if (instance.ExecutePrePhysicsTasks(pools[animator], poses[animator]) != PoseTaskStatus::Complete)
					complete[animator] = 0;
				history[animator].insert(history[animator].end(), poses[animator].begin(), poses[animator].end());
			};
			for (uint32_t update = 0; update < c_Updates; update++)
			{
				if (!jobs)
				{
					for (uint32_t animator = 0; animator < c_Animators; animator++)
						step(animator, update);
					continue;
				}
				std::vector<JobHandle> handles;
				for (uint32_t animator = 0; animator < c_Animators; animator++)
					handles.push_back(JobSystem::Submit([&step, animator, update]() { step(animator, update); }));
				JobSystem::WaitAll(handles);
			}
			for (uint32_t animator = 0; animator < c_Animators; animator++)
				CHECK(complete[animator] == 1);
			return history;
		};

		const std::vector<std::vector<JointPose>> reference = run(false);
		REQUIRE(reference.size() == c_Animators);
		for (const uint32_t threads : { 1u, 7u })
		{
			CAPTURE(threads);
			ScopedJobSystem jobs(threads, 1);
			CHECK(run(true) == reference);
		}
	}
}
