#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/RuntimeGraphTestNodes.h"
#include "Strata/Animation/AnimatorInstance.h"
#include "Strata/Animation/Graph/PoseNodeResults.h"
#include "Strata/Animation/RootMotion.h"
#include "Strata/Core/JobSystem.h"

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

	constexpr float c_Steps[] = { 0.1f, 0.37f, 1.0f / 60.0f, 0.25f, 0.6f, 0.05f };

	// The clip at speed 1.3 through Test.Freeze, its PlayInReverse, ResetTime and Freeze computed by every value node type
	// from the Speed (1) and Stance (Walk) parameters, all of them false while the parameters keep their defaults.
	Json ValueDrivenClipGraph()
	{
		return GraphContentJson(
			Array({ NodeJson("Clip", "Clip", { { "Clip", "00000000000000C1" }, { "Speed", 1.3 } }), NodeJson("Freeze", "Test.Freeze"),
				NodeJson("Speed", "FloatParameter", { { "Parameter", "Speed" } }), NodeJson("Stance", "IDParameter", { { "Parameter", "Stance" } }),
				NodeJson("Two", "ConstFloat", { { "Value", 2.0 } }), NodeJson("Doubled", "FloatMath", { { "Operator", "Multiply" } }),
				NodeJson("Eased", "FloatEase", { { "EaseTime", 0.5 }, { "Easing", "InOutSine" } }),
				NodeJson("Remapped", "FloatRemap", { { "InputBegin", 0.0 }, { "InputEnd", 4.0 }, { "OutputBegin", 0.0 }, { "OutputEnd", 1.0 } }),
				NodeJson("Clamped", "FloatClamp", { { "Min", 0.0 }, { "Max", 0.75 } }),
				NodeJson("Reverse", "FloatCompare", { { "Comparison", "Less" }, { "Value", 0.0 } }),
				NodeJson("OutOfRange", "FloatRangeCompare", { { "Min", 0.9 }, { "Max", 1.0 } }),
				NodeJson("Chosen", "FloatSwitch", { { "TrueValue", 5.0 }, { "FalseValue", -5.0 } }),
				NodeJson("Positive", "FloatCompare", { { "Comparison", "Greater" }, { "Value", 0.0 } }), NodeJson("True", "ConstBool", { { "Value", true } }),
				NodeJson("NotTrue", "Not"), NodeJson("Crouched", "IDCompare", { { "IDs", Array({ { { "ID", "Crouch" } } }) } }),
				NodeJson("Reset", "And"), NodeJson("Frozen", "Or"), NodeJson("Heading", "ConstVector", { { "Value", { 0.0, 0.0, 1.0 } } }),
				NodeJson("Walk", "ConstID", { { "Value", "Walk" } }), NodeJson("Recorder", "Test.ValueRecorder") }),
			Array({ LinkJson("Speed", "Doubled", "A"), LinkJson("Two", "Doubled", "B"), LinkJson("Doubled", "Eased", "Input"), LinkJson("Eased", "Remapped", "Input"),
				LinkJson("Remapped", "Clamped", "Input"), LinkJson("Clamped", "Reverse", "Input"), LinkJson("Clamped", "OutOfRange", "Input"),
				LinkJson("OutOfRange", "Chosen", "Switch"), LinkJson("Chosen", "Positive", "Input"), LinkJson("True", "NotTrue", "Input"),
				LinkJson("Stance", "Crouched", "Input"), LinkJson("NotTrue", "Reset", "Input0"), LinkJson("Crouched", "Reset", "Input1"),
				LinkJson("Positive", "Frozen", "Input0"), LinkJson("Crouched", "Frozen", "Input1"), LinkJson("Reverse", "Clip", "PlayInReverse"),
				LinkJson("Reset", "Clip", "ResetTime"), LinkJson("Clip", "Freeze", "Input"), LinkJson("Frozen", "Freeze", "Freeze"),
				LinkJson("Freeze", "Recorder", "Input"), LinkJson("Heading", "Recorder", "Vector"), LinkJson("Walk", "Recorder", "ID"),
				LinkJson("Recorder", "$Result", "Pose") }),
			Array({ { { "Name", "Speed" }, { "Type", "Float" }, { "Default", 1.0 } }, { { "Name", "Stance" }, { "Type", "ID" }, { "Default", "Walk" } } }));
	}

	Ref<AnimationController> CreateOneStateController()
	{
		AnimationControllerData data;
		AnimationState state;
		state.Name = "Play";
		state.Clip = UUID(0xC1);
		state.Speed = 1.3f;
		data.States.push_back(state);
		return CreateController(std::move(data));
	}

	std::vector<glm::mat4> ModelOf(const Skeleton& skeleton, std::span<const JointPose> pose)
	{
		std::vector<glm::mat4> model(pose.size());
		skeleton.ComputeModelTransforms(pose, model);
		return model;
	}

	// Two event clips blended by a weight eased towards the Blend parameter, the source a branch being left, frozen while
	// Hold is set, under the value-driven freeze's caches; every update's pose, root motion and events, as numbers.
	Json BusyGraph()
	{
		return GraphContentJson(
			Array({ NodeJson("Source", "Clip", { { "Clip", "00000000000000C1" } }), NodeJson("Target", "Clip", { { "Clip", "00000000000000C2" }, { "Speed", 0.8 } }),
				NodeJson("ReadBlend", "FloatParameter", { { "Parameter", "Blend" } }), NodeJson("Eased", "FloatEase", { { "EaseTime", 0.3 }, { "Easing", "OutCubic" } }),
				NodeJson("Mix", "Test.ResultBlend", { { "RootMotion", "Additive" }, { "SourceLeaving", true } }),
				NodeJson("ReadHold", "BoolParameter", { { "Parameter", "Hold" } }), NodeJson("Hold", "Test.Freeze") }),
			Array({ LinkJson("Source", "Mix", "Source"), LinkJson("Target", "Mix", "Target"), LinkJson("ReadBlend", "Eased", "Input"), LinkJson("Eased", "Mix", "Weight"),
				LinkJson("Mix", "Hold", "Input"), LinkJson("ReadHold", "Hold", "Freeze"), LinkJson("Hold", "$Result", "Pose") }),
			Array({ { { "Name", "Blend" }, { "Type", "Float" } }, { { "Name", "Hold" }, { "Type", "Bool" } } }));
	}

	// Every number an update produced: the pose, the root motion delta and each event's id, weight, progress and flags.
	void Record(const PoseNodeResult& result, const AnimationGraphInstance& instance, std::span<const JointPose> pose, std::vector<float>& history)
	{
		for (const JointPose& joint : pose)
		{
			history.insert(history.end(), { joint.Translation.x, joint.Translation.y, joint.Translation.z, joint.Rotation.x, joint.Rotation.y, joint.Rotation.z,
											  joint.Rotation.w, joint.Scale.x, joint.Scale.y, joint.Scale.z });
		}
		const AnimationTransform& delta = result.RootMotionDelta;
		history.insert(history.end(), { delta.Translation.x, delta.Translation.y, delta.Translation.z, delta.Rotation.x, delta.Rotation.y, delta.Rotation.z,
										  delta.Rotation.w });
		for (const SampledEvent& event : instance.GetSampledEvents().GetEvents(result.Events))
		{
			history.insert(history.end(), { static_cast<float>(event.ID & 0xFFFFu), event.Weight, event.PercentageThrough, event.IsFromActiveBranch ? 1.0f : 0.0f,
											  event.IsIgnored ? 1.0f : 0.0f });
		}
	}

}

TEST_SUITE("Animation.Graph.Exactness")
{
	TEST_CASE("A Clip driven by every value node type, through a cached pose, poses bit for bit as a version 1 state")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const RootMotionSetup setup = RootMotionSetup::Create(*skeleton);
		const Ref<AnimationClip> clip = CreateWaveClip(1.3f, 2.0f);
		TestAnimatorAssets assets(skeleton, CreateOneStateController(), { clip });
		for (const bool rootMotion : { false, true })
		{
			CAPTURE(rootMotion);
			AnimatorInstance animator;
			animator.Start();
			AnimatorSettings settings;
			settings.ApplyRootMotion = rootMotion;
			std::vector<AnimatorFiredEvent> fired;
			std::vector<JointPose> scratch;
			std::vector<glm::mat4> expected;

			const std::vector<Ref<Asset>> resources { clip };
			GraphTestHarness harness(GraphTestHarness::Compile(ValueDrivenClipGraph(), GetRuntimeTestNodeRegistry()), skeleton, resources);
			if (rootMotion)
				harness.GetInstance().SetRootMotion(&setup);
			for (int round = 0; round < 3; round++)
			{
				for (const float step : c_Steps)
				{
					CAPTURE(step);
					fired.clear();
					REQUIRE(animator.Advance(step, assets.Get(), settings, fired));
					const PoseNodeResult result = harness.Update(step);
					REQUIRE(animator.Evaluate(assets.Get(), settings, scratch, expected));
					CHECK(ModelOf(*skeleton, harness.GetPose()) == expected);
					const RootMotionDelta delta = PoseNodeResults::ToRootMotionDelta(result.RootMotionDelta);
					CHECK(delta.Translation == glm::vec3(animator.GetRootMotion().Translation.x, 0.0f, animator.GetRootMotion().Translation.z));
					// Every value node ran: the recorder read the constants, and the freeze held a cached pose.
					const auto& values = static_cast<TestValueRecorderNode*>(harness.GetInstance().GetNode(harness.GetDefinition().FindNode("Recorder")))->GetValues();
					CHECK(values.ID == MakeAnimationID("Walk"));
					CHECK(values.Vector == glm::vec3(0.0f, 0.0f, 1.0f));
					CHECK(harness.GetInstance().GetCachedPoses().GetInUseCount() == 1);
				}
			}
			if (rootMotion)
			{
				CHECK(animator.GetRootMotion().Translation != glm::vec3(0.0f));
			}
		}
	}

	TEST_CASE("Value nodes, cached poses, events and root motion give bit-identical results on any number of worker threads")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const RootMotionSetup setup = RootMotionSetup::Create(*skeleton);
		const Ref<RuntimeTestClipSource> source = CreateRef<RuntimeTestClipSource>(CreateWaveClip(1.0f, 2.0f, "Walk"),
			std::vector<RuntimeTestClipSource::Event> { { "Step", 0.25f, 0.0f }, { "Swing", 0.5f, 0.3f } });
		const Ref<RuntimeTestClipSource> target = CreateRef<RuntimeTestClipSource>(CreateTurnClip(), std::vector<RuntimeTestClipSource::Event> { { "Land", 0.1f, 0.0f } });
		const std::vector<Ref<Asset>> resources { source, target };
		const Ref<const AnimationGraphDefinition> definition = GraphTestHarness::Compile(BusyGraph(), GetRuntimeTestNodeRegistry());
		const uint32_t blendParameter = static_cast<uint32_t>(definition->FindParameter("Blend"));
		const uint32_t holdParameter = static_cast<uint32_t>(definition->FindParameter("Hold"));
		constexpr uint32_t c_Animators = 8;
		constexpr uint32_t c_Updates = 40;

		auto run = [&](bool jobs)
		{
			std::vector<Scope<AnimationGraphInstance>> instances;
			std::vector<PoseBufferPool> pools(c_Animators);
			std::vector<std::vector<JointPose>> poses(c_Animators, std::vector<JointPose>(skeleton->GetJointCount()));
			std::vector<uint8_t> complete(c_Animators, 1);
			for (uint32_t animator = 0; animator < c_Animators; animator++)
			{
				instances.push_back(CreateScope<AnimationGraphInstance>(definition, skeleton, resources));
				instances.back()->SetRootMotion(&setup);
			}
			std::vector<std::vector<float>> history(c_Animators);
			auto step = [&](uint32_t animator, uint32_t update)
			{
				AnimationGraphInstance& instance = *instances[animator];
				instance.SetFloat(blendParameter, static_cast<float>((update / 5 + animator) % 3) * 0.5f);
				instance.SetBool(holdParameter, (update + animator) % 11 >= 8);
				const PoseNodeResult result = instance.Update(0.01f * static_cast<float>(1 + (update + animator) % 7));
				if (instance.ExecutePrePhysicsTasks(pools[animator], poses[animator]) != PoseTaskStatus::Complete)
					complete[animator] = 0;
				Record(result, instance, poses[animator], history[animator]);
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

		const std::vector<std::vector<float>> reference = run(false);
		REQUIRE(reference.size() == c_Animators);
		for (const uint32_t threads : { 1u, 7u })
		{
			CAPTURE(threads);
			ScopedJobSystem jobs(threads, 1);
			CHECK(run(true) == reference);
		}
	}
}
