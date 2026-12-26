#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/CoreGraphTestNodes.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/WalkerTestUtils.h"
#include "Strata/Animation/AnimationClipSource.h"
#include "Strata/Animation/AnimatorInstance.h"
#include "Strata/Animation/Graph/ClipNode.h"
#include "Strata/Animation/Graph/SampleTask.h"
#include "Strata/Animation/RootMotion.h"

#include <glm/gtc/quaternion.hpp>

#include <cmath>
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

	constexpr uint64_t c_ClipHandle = 0xC1;
	const char* const c_ClipHandleText = "00000000000000C1";

	// A clip source with events and sync markers, as a clip document will be: of another asset type than imported clips
	// (which the core test registry accepts for the Clip property), events in fractions of the clip, sampled with the
	// semantics AnimationClipSource documents (Esoterica's). Events with equal names share their text, as a document's
	// interned names may.
	class TestClipSource : public Asset, public AnimationClipSource
	{
	public:
		struct Event
		{
			std::string Name;
			float Start = 0.0f;
			float Duration = 0.0f;
		};

		TestClipSource(Ref<AnimationClip> clip, std::vector<Event> events, SyncTrack syncTrack)
			: m_Clip(std::move(clip)), m_Events(std::move(events)), m_SyncTrack(syncTrack)
		{
			for (size_t index = 0; index < m_Events.size(); index++)
			{
				size_t first = 0;
				while (m_Events[first].Name != m_Events[index].Name)
					first++;
				m_NameOf.push_back(first);
			}
		}

		AssetType GetType() const override { return c_TestClipSourceType; }
		const AnimationClip* GetAnimationClip() const override { return m_Clip.get(); }
		const SyncTrack& GetSyncTrack() const override { return m_SyncTrack; }
		void SampleEvents(const AnimationClipEventQuery& query, SampledEventBuffer& events) const override
		{
			for (size_t index = 0; index < m_Events.size(); index++)
			{
				const Event& event = m_Events[index];
				if (event.Start > query.To)
					break;
				const float end = event.Start + event.Duration;
				if (!(query.From <= end && event.Start <= query.To))
					continue;
				// Where the playhead is (the range's start when it plays backwards) only with the trailing edge.
				if (!query.IncludeTrailingEdge && event.Start == (query.PlayInReverse ? query.From : query.To))
					continue;
				SampledEvent sampled;
				sampled.ID = MakeAnimationID(event.Name);
				sampled.Name = m_Events[m_NameOf[index]].Name;
				sampled.SourceEvent = static_cast<uint32_t>(index);
				sampled.SourceNode = query.Node;
				sampled.IsFromActiveBranch = query.IsFromActiveBranch;
				if (event.Duration > 0.0f)
				{
					sampled.PercentageThrough = std::clamp((query.To - event.Start) / event.Duration, 0.0f, 1.0f);
					if (query.PlayInReverse)
						sampled.PercentageThrough = 1.0f - sampled.PercentageThrough;
				}
				sampled.Duration = m_Clip->GetDuration() * event.Duration;
				events.Add(sampled);
			}
		}
	private:
		Ref<AnimationClip> m_Clip;
		std::vector<Event> m_Events;
		std::vector<size_t> m_NameOf; // Per event: the first event with its name (whose text it shares)
		SyncTrack m_SyncTrack;
	};

	Json ClipNodeJson(float speed, bool loop, Json extra = Json::object())
	{
		Json properties = { { "Clip", c_ClipHandleText }, { "Speed", speed }, { "Loop", loop } };
		for (auto it = extra.begin(); it != extra.end(); ++it)
			properties[it.key()] = it.value();
		return NodeJson("Clip", "Clip", properties);
	}

	// A graph playing one clip node (with `nodes` and `links` around it), compiled against the core test registry.
	Ref<const AnimationGraphDefinition> CompileClipGraph(Json clipNode, Json nodes = Json::array(), Json links = Json::array(), Json parameters = Json::array())
	{
		nodes.push_back(std::move(clipNode));
		bool rootLinked = false;
		for (const Json& link : links)
			rootLinked = rootLinked || link.value("To", std::string()) == "$Result";
		if (!rootLinked)
			links.push_back(LinkJson("Clip", "$Result", "Pose"));
		return GraphTestHarness::Compile(GraphContentJson(std::move(nodes), std::move(links), std::move(parameters)), GetCoreTestNodeRegistry());
	}

	ClipNode& GetClipNode(GraphTestHarness& harness, std::string_view id = "Clip")
	{
		GraphNode* node = harness.GetInstance().GetNode(harness.GetDefinition().FindNode(id));
		REQUIRE(node);
		return *static_cast<ClipNode*>(node);
	}

	// A version 1 controller of one state playing the clip, as the graph's Clip node is set.
	Ref<AnimationController> CreateOneStateController(float speed, bool loop)
	{
		AnimationControllerData data;
		AnimationState state;
		state.Name = "Play";
		state.Clip = UUID(c_ClipHandle);
		state.Speed = speed;
		state.Loop = loop;
		data.States.push_back(state);
		return CreateController(std::move(data));
	}

	std::vector<glm::mat4> ModelOf(const Skeleton& skeleton, std::span<const JointPose> pose)
	{
		std::vector<glm::mat4> model(pose.size());
		skeleton.ComputeModelTransforms(pose, model);
		return model;
	}

	std::vector<JointPose> SampleAt(const Skeleton& skeleton, const AnimationClip& clip, float time)
	{
		std::vector<JointPose> pose = skeleton.GetRestPose();
		clip.Sample(clip.Bind(skeleton), time, pose);
		return pose;
	}

	bool NearlyEqual(const glm::mat4& a, const glm::mat4& b, float epsilon)
	{
		for (int column = 0; column < 4; column++)
		{
			for (int row = 0; row < 4; row++)
			{
				if (std::abs(a[column][row] - b[column][row]) > epsilon)
					return false;
			}
		}
		return true;
	}

	// Time steps of every kind: zero, frames, long steps across several loops and past the event loop bound.
	const std::vector<float> c_Steps = { 0.0f, 1.0f / 60.0f, 0.1f, 0.37f, 1.0f / 30.0f, 2.5f, 0.016f, 13.0f, 0.25f, 0.6f, 1.0f / 144.0f, 0.9f };

}

TEST_SUITE("Animation.Graph.Clip")
{
	TEST_CASE("A Clip node poses bit for bit as a version 1 state playing the clip, at every speed, looping or not")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		struct Case
		{
			float Speed;
			bool Loop;
		};
		for (const Case& playback : { Case { 1.0f, true }, Case { 1.0f, false }, Case { 1.7f, true }, Case { -1.3f, true }, Case { -0.8f, false }, Case { 0.35f, false },
				 Case { 0.0f, true } })
		{
			CAPTURE(playback.Speed);
			CAPTURE(playback.Loop);
			const Ref<AnimationClip> clip = CreateWaveClip(1.3f, 2.0f);
			TestAnimatorAssets assets(skeleton, CreateOneStateController(playback.Speed, playback.Loop), { clip });
			AnimatorInstance animator;
			animator.Start();
			AnimatorSettings settings;
			std::vector<AnimatorFiredEvent> fired;
			std::vector<JointPose> scratch;
			std::vector<glm::mat4> expected;

			const std::vector<Ref<Asset>> resources { clip };
			GraphTestHarness harness(CompileClipGraph(ClipNodeJson(playback.Speed, playback.Loop)), skeleton, resources);
			REQUIRE(GetClipNode(harness).HasClip());
			for (int round = 0; round < 3; round++)
			{
				for (const float step : c_Steps)
				{
					CAPTURE(step);
					fired.clear();
					REQUIRE(animator.Advance(step, assets.Get(), settings, fired));
					harness.Update(step);
					REQUIRE(animator.Evaluate(assets.Get(), settings, scratch, expected));
					REQUIRE(animator.GetPlaying().size() == 1);
					CHECK(GetClipNode(harness).GetClipTime() == animator.GetPlaying()[0].Time);
					CHECK(ModelOf(*skeleton, harness.GetPose()) == expected);
				}
			}
		}
	}

	TEST_CASE("Match Ground Speed plays a clip as fast as its stride takes for a character of its size")
	{
		const Ref<Skeleton> skeleton = CreateWalkerSkeleton();
		const Ref<AnimationClip> clip = CreateGaitClip({ .Velocity = glm::vec2(0.0f, 1.0f) });
		const std::vector<Ref<Asset>> resources { clip };
		// Speed counts for nothing, not even its direction.
		GraphTestHarness harness(CompileClipGraph(ClipNodeJson(-3.0f, true, { { "MatchGroundSpeed", 2.0 } })), skeleton, resources);
		harness.Update(0.0f);
		CHECK(GetClipNode(harness).GetPlaybackSpeed() == doctest::Approx(2.0f).epsilon(0.01));
		CHECK(GetClipNode(harness).GetDuration() == doctest::Approx(0.5f).epsilon(0.01));
		harness.Update(0.1f);
		CHECK(GetClipNode(harness).GetClipTime() == doctest::Approx(0.2f).epsilon(0.01));
		// Half as tall, it takes twice the steps; the clip goes on from where it is.
		harness.SetWorldTransform(AnimationTransform { .Scale = 0.5f });
		harness.Update(0.1f);
		CHECK(GetClipNode(harness).GetPlaybackSpeed() == doctest::Approx(4.0f).epsilon(0.01));
		CHECK(GetClipNode(harness).GetDuration() == doctest::Approx(0.25f).epsilon(0.01));
		CHECK(GetClipNode(harness).GetClipTime() == doctest::Approx(0.6f).epsilon(0.01));

		// The same node with a longer stride slows down by itself.
		const std::vector<Ref<Asset>> longer { CreateGaitClip({ .Velocity = glm::vec2(1.6f, 0.0f) }) };
		GraphTestHarness replaced(CompileClipGraph(ClipNodeJson(1.0f, true, { { "MatchGroundSpeed", 2.0 } })), skeleton, longer);
		replaced.Update(0.0f);
		CHECK(GetClipNode(replaced).GetPlaybackSpeed() == doctest::Approx(1.25f).epsilon(0.01));

		// A clip without steps plays at Speed.
		const std::vector<Ref<Asset>> standing { CreateGaitClip({ .Velocity = glm::vec2(0.0f) }) };
		GraphTestHarness still(CompileClipGraph(ClipNodeJson(0.75f, true, { { "MatchGroundSpeed", 2.0 } })), skeleton, standing);
		still.Update(0.0f);
		CHECK(GetClipNode(still).GetPlaybackSpeed() == 0.75f);

		CHECK(ClipNode::ComputeMatchedSpeed(3.0f, 0.0f, 1.0f) == 1.0f);
		CHECK(ClipNode::ComputeMatchedSpeed(100.0f, 0.001f, 1.0f) == 100.0f);
	}

	TEST_CASE("With root motion the Clip node reports the root's travel a version 1 state reports, and holds the root")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const RootMotionSetup setup = RootMotionSetup::Create(*skeleton);
		for (const Ref<AnimationClip>& clip : { CreateWaveClip(1.0f, 2.0f, "Walk"), CreateTurnClip() })
		{
			for (const float speed : { 1.0f, -0.7f })
			{
				CAPTURE(clip->GetName());
				CAPTURE(speed);
				TestAnimatorAssets assets(skeleton, CreateOneStateController(speed, true), { clip });
				AnimatorInstance animator;
				animator.Start();
				AnimatorSettings settings;
				settings.ApplyRootMotion = true;
				std::vector<AnimatorFiredEvent> fired;
				std::vector<JointPose> scratch;
				std::vector<glm::mat4> expected;

				const std::vector<Ref<Asset>> resources { clip };
				GraphTestHarness harness(CompileClipGraph(ClipNodeJson(speed, true)), skeleton, resources);
				harness.GetInstance().SetRootMotion(&setup);
				REQUIRE(harness.GetInstance().GetRootMotion() == &setup);
				bool moved = false;
				for (const float step : c_Steps)
				{
					CAPTURE(step);
					fired.clear();
					REQUIRE(animator.Advance(step, assets.Get(), settings, fired));
					const PoseNodeResult result = harness.Update(step);
					const RootMotionDelta& delta = animator.GetRootMotion();
					CHECK(result.RootMotionDelta.Translation == glm::vec3(delta.Translation.x, 0.0f, delta.Translation.z));
					CHECK(result.RootMotionDelta.Rotation == glm::angleAxis(delta.Yaw, glm::vec3(0.0f, 1.0f, 0.0f)));
					moved = moved || !delta.IsZero();

					REQUIRE(animator.Evaluate(assets.Get(), settings, scratch, expected));
					const std::vector<glm::mat4> model = ModelOf(*skeleton, harness.GetPose());
					for (size_t joint = 0; joint < model.size(); joint++)
						CHECK(NearlyEqual(model[joint], expected[joint], 1.0e-5f));
				}
				CHECK(moved);
			}
		}
	}

	TEST_CASE("Without a root motion setup, or with SampleRootMotion off, the pose keeps the root's motion and no delta is reported")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const RootMotionSetup setup = RootMotionSetup::Create(*skeleton);
		const Ref<AnimationClip> clip = CreateWaveClip(1.0f, 2.0f, "Walk");
		const std::vector<Ref<Asset>> resources { clip };
		for (const bool sampleRootMotion : { true, false })
		{
			CAPTURE(sampleRootMotion);
			GraphTestHarness harness(CompileClipGraph(ClipNodeJson(1.0f, true, { { "SampleRootMotion", sampleRootMotion } })), skeleton, resources);
			if (!sampleRootMotion)
				harness.GetInstance().SetRootMotion(&setup);
			const PoseNodeResult result = harness.Update(0.25f);
			CHECK(result.RootMotionDelta.Translation == glm::vec3(0.0f));
			CHECK(result.RootMotionDelta.Rotation == glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
			CHECK(std::vector<JointPose>(harness.GetPose().begin(), harness.GetPose().end()) == SampleAt(*skeleton, *clip, 0.25f));
		}

		// A setup made for another skeleton is ignored, also one with as many joints (its subtree would be another's).
		const Ref<Skeleton> other = Skeleton::Create({ "Root" }, { c_NoJoint }, { JointPose() }, c_NoJoint);
		REQUIRE(other);
		const RootMotionSetup otherSetup = RootMotionSetup::Create(*other);
		GraphTestHarness harness(CompileClipGraph(ClipNodeJson(1.0f, true)), skeleton, resources);
		harness.GetInstance().SetRootMotion(&otherSetup);
		CHECK(harness.GetInstance().GetRootMotion() == nullptr);
		const Ref<Skeleton> twin = CreateArmSkeleton();
		REQUIRE(twin->GetJointCount() == skeleton->GetJointCount());
		const RootMotionSetup twinSetup = RootMotionSetup::Create(*twin);
		CHECK_FALSE(twinSetup.IsFor(*skeleton));
		CHECK(twinSetup.IsFor(*twin));
		harness.GetInstance().SetRootMotion(&twinSetup);
		CHECK(harness.GetInstance().GetRootMotion() == nullptr);
	}

	TEST_CASE("PlayInReverse mirrors the playhead and ResetTime restarts the clip, read from Bool parameters")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Ref<AnimationClip> clip = CreateWaveClip(1.0f, 0.0f);
		const std::vector<Ref<Asset>> resources { clip };
		const Ref<const AnimationGraphDefinition> definition = CompileClipGraph(ClipNodeJson(1.0f, true),
			Array({ NodeJson("Reverse", "BoolParameter", { { "Parameter", "Reverse" } }), NodeJson("Reset", "TriggerParameter", { { "Parameter", "Reset" } }) }),
			Array({ LinkJson("Reverse", "Clip", "PlayInReverse"), LinkJson("Reset", "Clip", "ResetTime") }),
			Array({ { { "Name", "Reverse" }, { "Type", "Bool" } }, { { "Name", "Reset" }, { "Type", "Trigger" } } }));
		GraphTestHarness harness(definition, skeleton, resources);
		ClipNode& node = GetClipNode(harness);

		harness.Update(0.25f);
		CHECK(node.GetClipTime() == 0.25f);
		CHECK_FALSE(node.IsPlayingInReverse());

		// Reversing keeps the pose where it is and plays towards the start.
		harness.SetBool("Reverse", true);
		harness.Update(0.0f);
		CHECK(node.IsPlayingInReverse());
		CHECK(node.GetClipTime() == doctest::Approx(0.25f));
		harness.Update(0.1f);
		CHECK(node.GetClipTime() == doctest::Approx(0.15f));
		CHECK(std::vector<JointPose>(harness.GetPose().begin(), harness.GetPose().end()) == SampleAt(*skeleton, *clip, node.GetClipTime()));

		// Backwards past the start: it loops to the end.
		harness.Update(0.25f);
		CHECK(node.HasLooped());
		CHECK(node.GetClipTime() == doctest::Approx(0.9f));

		// Resetting while reversed restarts at the (reversed) start: the clip's end. The trigger is consumed when it acts, so
		// one SetTrigger restarts the clip once.
		const int32_t reset = harness.GetInstance().FindParameter("Reset");
		REQUIRE(reset >= 0);
		harness.SetBool("Reset", true);
		harness.Update(0.1f);
		CHECK(node.GetClipTime() == doctest::Approx(0.9f));
		CHECK_FALSE(harness.GetInstance().GetParameters()[static_cast<size_t>(reset)].Bool);
		harness.Update(0.1f);
		CHECK(node.GetClipTime() == doctest::Approx(0.8f));

		// Forward again.
		harness.SetBool("Reverse", false);
		harness.Update(0.1f);
		CHECK_FALSE(node.IsPlayingInReverse());
		CHECK(node.GetClipTime() == doctest::Approx(0.9f));
	}

	TEST_CASE("A Bool on ResetTime holds the clip at its start while true and is not consumed")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Ref<AnimationClip> clip = CreateWaveClip(1.0f, 0.0f);
		const std::vector<Ref<Asset>> resources { clip };
		const Ref<const AnimationGraphDefinition> definition = CompileClipGraph(ClipNodeJson(1.0f, true),
			Array({ NodeJson("Reset", "BoolParameter", { { "Parameter", "Reset" } }) }), Array({ LinkJson("Reset", "Clip", "ResetTime") }),
			Array({ { { "Name", "Reset" }, { "Type", "Bool" } } }));
		GraphTestHarness harness(definition, skeleton, resources);
		ClipNode& node = GetClipNode(harness);
		const int32_t reset = harness.GetInstance().FindParameter("Reset");
		REQUIRE(reset >= 0);
		harness.Update(0.3f);
		CHECK(node.GetClipTime() == doctest::Approx(0.3f));
		harness.SetBool("Reset", true);
		harness.Update(0.1f);
		CHECK(node.GetClipTime() == doctest::Approx(0.1f));
		harness.Update(0.1f);
		CHECK(node.GetClipTime() == doctest::Approx(0.1f));
		CHECK(harness.GetInstance().GetParameters()[static_cast<size_t>(reset)].Bool);
		harness.SetBool("Reset", false);
		harness.Update(0.1f);
		CHECK(node.GetClipTime() == doctest::Approx(0.2f));
	}

	TEST_CASE("A non-looping Clip node stops at its end and reports times as fractions of the clip; its duration follows the speed")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Ref<AnimationClip> clip = CreateWaveClip(2.0f, 0.0f);
		const std::vector<Ref<Asset>> resources { clip };
		GraphTestHarness harness(CompileClipGraph(ClipNodeJson(-2.0f, false)), skeleton, resources);
		ClipNode& node = GetClipNode(harness);
		harness.Update(0.0f);
		CHECK(node.GetDuration() == 1.0f);
		CHECK_FALSE(node.IsLooping());
		CHECK(node.GetCurrentTime() == 0.0f);

		GraphTestHarness forward(CompileClipGraph(ClipNodeJson(0.5f, false)), skeleton, resources);
		ClipNode& forwardNode = GetClipNode(forward);
		forward.Update(1.0f);
		CHECK(forwardNode.GetDuration() == 4.0f);
		CHECK(forwardNode.GetPreviousTime() == 0.0f);
		CHECK(forwardNode.GetCurrentTime() == 0.25f);
		forward.Update(100.0f);
		CHECK(forwardNode.GetPreviousTime() == 0.25f);
		CHECK(forwardNode.GetCurrentTime() == 1.0f);
		CHECK_FALSE(forwardNode.HasLooped());
		CHECK(forwardNode.GetClipTime() == 2.0f);
	}

	TEST_CASE("A synchronized Clip node goes where its parent's range ends on its sync track, the start offset applied")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Ref<AnimationClip> clip = CreateWaveClip(2.0f, 0.0f);
		const std::vector<SyncTrack::EventMarker> markers { { 0.0f, MakeAnimationID("Left") }, { 0.5f, MakeAnimationID("Right") } };
		const Ref<TestClipSource> source = CreateRef<TestClipSource>(clip, std::vector<TestClipSource::Event>(), SyncTrack::FromMarkers(markers));
		const std::vector<Ref<Asset>> resources { source };
		for (const int32_t offset : { 0, 1 })
		{
			CAPTURE(offset);
			const Ref<const AnimationGraphDefinition> definition = CompileClipGraph(ClipNodeJson(1.0f, true, { { "StartSyncEventOffset", offset } }),
				Array({ NodeJson("Sync", "Test.SyncDriver") }), Array({ LinkJson("Clip", "Sync", "Input"), LinkJson("Sync", "$Result", "Pose") }));
			GraphTestHarness harness(definition, skeleton, resources);
			ClipNode& node = GetClipNode(harness);
			auto& driver = *static_cast<TestSyncDriverNode*>(harness.GetInstance().GetNode(definition->FindNode("Sync")));
			CHECK(node.GetSyncTrack().GetEventCount() == 2);
			CHECK(node.GetSyncTrack().GetStartEventOffset() == offset);

			driver.SetRange(SyncTrackTimeRange(SyncTrackTime { 0, 0.5f }, SyncTrackTime { 1, 0.5f }));
			harness.Update(0.0f);
			const float shift = offset == 0 ? 0.0f : 0.5f;
			CHECK(node.GetPreviousTime() == doctest::Approx(0.25f + shift));
			CHECK(node.GetCurrentTime() == doctest::Approx(std::fmod(0.75f + shift, 1.0f)));
			CHECK(node.HasLooped() == (offset == 1));
			CHECK(node.GetClipTime() == doctest::Approx(node.GetCurrentTime() * 2.0f));
			CHECK(std::vector<JointPose>(harness.GetPose().begin(), harness.GetPose().end()) == SampleAt(*skeleton, *clip, node.GetClipTime()));

			// Unsynchronized again: on from there by the time step.
			driver.SetRange(std::nullopt);
			const float before = node.GetClipTime();
			harness.Update(0.5f);
			CHECK(node.GetClipTime() == doctest::Approx(std::fmod(before + 0.5f, 2.0f)));
		}
	}

	TEST_CASE("A Clip node samples its source's events over the update, across loop boundaries once each, and its graph events")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Ref<AnimationClip> clip = CreateWaveClip(1.0f, 0.0f);
		const std::vector<TestClipSource::Event> events { { "Start", 0.0f, 0.0f }, { "Long", 0.1f, 0.85f }, { "Step", 0.25f, 0.0f } };
		const Ref<TestClipSource> source = CreateRef<TestClipSource>(clip, events, SyncTrack());
		const std::vector<Ref<Asset>> resources { source };
		const Ref<const AnimationGraphDefinition> definition = CompileClipGraph(ClipNodeJson(1.0f, true, { { "GraphEvents", Array({ { { "EventID", "Footfall" } } }) } }));
		GraphTestHarness harness(definition, skeleton, resources);
		const GraphNodeIndex clipIndex = definition->FindNode("Clip");

		auto names = [&](const PoseNodeResult& result)
		{
			std::vector<std::string> sampled;
			for (const SampledEvent& event : harness.GetInstance().GetSampledEvents().GetEvents())
			{
				CHECK(event.SourceNode == clipIndex);
				sampled.push_back(std::string(event.Name) + (event.IsGraphEvent ? "!" : ""));
			}
			CHECK(result.Events.GetLength() == sampled.size());
			return sampled;
		};

		// [0, 0]: an event at the start is not reached yet ([from, to)).
		CHECK(names(harness.Update(0.0f)) == std::vector<std::string> { "Footfall!" });
		CHECK(names(harness.Update(0.3f)) == std::vector<std::string> { "Start", "Long", "Step", "Footfall!" });
		CHECK(names(harness.Update(0.65f)) == std::vector<std::string> { "Long", "Footfall!" });
		// Across the loop boundary: the long event is sampled on both sides and kept once (its later sample).
		const PoseNodeResult looped = harness.Update(0.2f);
		CHECK(names(looped) == std::vector<std::string> { "Start", "Long", "Footfall!" });
		const SampledEvent& longEvent = harness.GetInstance().GetSampledEvents().GetEvents()[1];
		CHECK(longEvent.PercentageThrough == doctest::Approx((0.15f - 0.1f) / 0.85f));
		CHECK(longEvent.Duration == doctest::Approx(0.85f));
		const SampledEvent& graphEvent = harness.GetInstance().GetSampledEvents().GetEvents()[2];
		CHECK(graphEvent.ID == MakeAnimationID("Footfall"));
		CHECK(graphEvent.GraphType == GraphEventType::Generic);
		CHECK(graphEvent.IsFromActiveBranch);
	}

	TEST_CASE("Two duration events of one name sampled across a loop boundary stay two events")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Ref<AnimationClip> clip = CreateWaveClip(1.0f, 0.0f);
		// Both span both sides of the boundary the second update crosses, and they share their name's text.
		const std::vector<TestClipSource::Event> events { { "Long", 0.05f, 0.92f }, { "Long", 0.1f, 0.85f } };
		const Ref<TestClipSource> source = CreateRef<TestClipSource>(clip, events, SyncTrack());
		const std::vector<Ref<Asset>> resources { source };
		GraphTestHarness harness(CompileClipGraph(ClipNodeJson(1.0f, true)), skeleton, resources);
		harness.Update(0.9f);
		harness.Update(0.25f);
		std::vector<uint32_t> sampled;
		for (const SampledEvent& event : harness.GetInstance().GetSampledEvents().GetEvents())
			sampled.push_back(event.SourceEvent);
		CHECK(sampled == std::vector<uint32_t> { 0, 1 });
	}

	TEST_CASE("A non-looping Clip node held at its end samples an event there once; a duration event reaching the end lasts")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Ref<AnimationClip> clip = CreateWaveClip(1.0f, 0.0f);
		const std::vector<TestClipSource::Event> events { { "Tail", 0.8f, 0.2f }, { "End", 1.0f, 0.0f } };
		const Ref<TestClipSource> source = CreateRef<TestClipSource>(clip, events, SyncTrack());
		const std::vector<Ref<Asset>> resources { source };
		GraphTestHarness harness(CompileClipGraph(ClipNodeJson(1.0f, false)), skeleton, resources);
		auto names = [&]()
		{
			std::vector<std::string> sampled;
			for (const SampledEvent& event : harness.GetInstance().GetSampledEvents().GetEvents())
				sampled.push_back(std::string(event.Name));
			return sampled;
		};
		harness.Update(0.5f);
		CHECK(names().empty());
		harness.Update(0.6f);
		CHECK(names() == std::vector<std::string> { "Tail", "End" });
		for (int update = 0; update < 3; update++)
		{
			harness.Update(0.1f);
			CHECK(names() == std::vector<std::string> { "Tail" });
		}
	}

	TEST_CASE("The static SampleEvents asks the source for a range, refusing reversed ranges")
	{
		const Ref<AnimationClip> clip = CreateWaveClip(1.0f, 0.0f);
		const TestClipSource source(clip, { { "Step", 0.5f, 0.0f } }, SyncTrack());
		SampledEventBuffer events;
		GraphContext context;
		context.Events = &events;
		ClipNode::SampleEvents(context, 3, source, 0.4f, 0.6f, false);
		REQUIRE(events.GetCount() == 1);
		CHECK(events.GetEvents()[0].SourceNode == 3);
		ClipNode::SampleEvents(context, 3, source, 0.6f, 0.4f, false);
		CHECK(events.GetCount() == 1);
		context.Branch = BranchState::Inactive;
		ClipNode::SampleEvents(context, 3, source, 0.0f, 1.0f, true);
		REQUIRE(events.GetCount() == 2);
		CHECK_FALSE(events.GetEvents()[1].IsFromActiveBranch);

		// An imported clip is a source without events, with the default sync track.
		const AnimationClipSource& imported = *clip;
		CHECK(imported.GetAnimationClip() == clip.get());
		CHECK(&imported.GetSyncTrack() == &SyncTrack::GetDefault());
		ClipNode::SampleEvents(context, 3, imported, 0.0f, 1.0f, false);
		CHECK(events.GetCount() == 2);
	}

	TEST_CASE("A clip of a single pose goes from 0 to 1 in its first update and stays there")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		std::vector<AnimationChannelData> channels;
		channels.push_back(MakeChannel("Elbow", AnimationPath::Rotation, AnimationInterpolation::Linear, { 0.0f }, RotationZ(30.0f)));
		std::string error;
		const Ref<AnimationClip> clip = AnimationClip::Create("Pose", std::move(channels), &error);
		REQUIRE_MESSAGE(clip, error);
		REQUIRE(clip->GetDuration() == 0.0f);
		const std::vector<Ref<Asset>> resources { clip };
		GraphTestHarness harness(CompileClipGraph(ClipNodeJson(1.0f, true)), skeleton, resources);
		ClipNode& node = GetClipNode(harness);
		const PoseNodeResult result = harness.Update(0.1f);
		CHECK(result.HasRegisteredTasks());
		CHECK(node.GetPreviousTime() == 0.0f);
		CHECK(node.GetCurrentTime() == 1.0f);
		CHECK(node.GetDuration() == 0.0f);
		CHECK(std::vector<JointPose>(harness.GetPose().begin(), harness.GetPose().end()) == SampleAt(*skeleton, *clip, 0.0f));
		harness.Update(0.1f);
		CHECK(node.GetPreviousTime() == 1.0f);
		CHECK(node.GetCurrentTime() == 1.0f);
	}

	TEST_CASE("A Clip node without a clip plays nothing: no task, no events, the rest pose")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Ref<const AnimationGraphDefinition> definition = CompileClipGraph(ClipNodeJson(1.0f, true, { { "GraphEvents", Array({ { { "EventID", "Footfall" } } }) } }));
		// The clip is missing, then an asset that is no clip source.
		for (const Ref<Asset>& resource : { Ref<Asset>(), Ref<Asset>(skeleton) })
		{
			const std::vector<Ref<Asset>> resources { resource };
			GraphTestHarness harness(definition, skeleton, resources);
			CHECK_FALSE(GetClipNode(harness).HasClip());
			const PoseNodeResult result = harness.Update(0.1f);
			CHECK_FALSE(result.HasRegisteredTasks());
			CHECK(result.Events.IsEmpty());
			CHECK(harness.GetInstance().GetSampledEvents().GetCount() == 0);
			CHECK(std::vector<JointPose>(harness.GetPose().begin(), harness.GetPose().end()) == skeleton->GetRestPose());
		}
	}

	TEST_CASE("The Clip node is a ClipReferenceNode that reports its clip and the root's average speed")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const RootMotionSetup setup = RootMotionSetup::Create(*skeleton);
		// 3 units along +Z in 2 seconds, and a clip that turns in place.
		const Ref<AnimationClip> walk = CreateWaveClip(2.0f, 3.0f, "Walk");
		CHECK(RootMotionMath::ComputeAverageLinearVelocity(*walk, walk->Bind(*skeleton), *skeleton, setup) == doctest::Approx(1.5f));
		const Ref<AnimationClip> turn = CreateTurnClip();
		CHECK(RootMotionMath::ComputeAverageLinearVelocity(*turn, turn->Bind(*skeleton), *skeleton, setup) == doctest::Approx(0.0f));

		const std::vector<Ref<Asset>> resources { walk };
		GraphTestHarness harness(CompileClipGraph(ClipNodeJson(1.0f, false)), skeleton, resources);
		ClipReferenceNode* reference = dynamic_cast<ClipReferenceNode*>(&GetClipNode(harness));
		REQUIRE(reference);
		CHECK(reference->HasClip());
		CHECK(reference->GetClip() == walk.get());
		CHECK(reference->GetSource() == static_cast<const AnimationClipSource*>(walk.get()));
		CHECK_FALSE(reference->IsLooping());
		GraphContext context;
		context.AnimatedSkeleton = skeleton.get();
		CHECK(reference->GetAverageLinearVelocity(context) == doctest::Approx(1.5f));
		// With the instance's root motion setup the same.
		context.RootMotion = &setup;
		CHECK(reference->GetAverageLinearVelocity(context) == doctest::Approx(1.5f));
		reference->DisableRootMotionSampling();
		CHECK_FALSE(GetClipNode(harness).IsSamplingRootMotion());

		const std::vector<Ref<Asset>> none { Ref<Asset>() };
		GraphTestHarness empty(CompileClipGraph(ClipNodeJson(1.0f, true)), skeleton, none);
		const ClipReferenceNode& missing = GetClipNode(empty);
		CHECK_FALSE(missing.HasClip());
		CHECK(missing.GetSource() == nullptr);
		CHECK(missing.GetAverageLinearVelocity(context) == 0.0f);
	}

	TEST_CASE("Asset properties accept the types the registry adds for their filter, and their schemas name them")
	{
		AnimationNodeRegistry registry;
		// The Clip node's registration lets clip properties name clip setups (.stclip), as every registry with it does.
		RegisterClipNode(registry);
		const AnimationNodeDescriptor* clip = registry.Find(ClipNode::c_TypeName);
		REQUIRE(clip);
		auto describe = [&]() { return clip->PropertiesSchema["properties"]["Clip"]["description"].get<std::string>(); };
		CHECK(describe().find("AnimationClip or AnimationClipSetup, or null") != std::string::npos);
		CHECK(registry.AcceptsAssetType(AssetType::AnimationClip, AssetType::AnimationClip));
		CHECK(registry.AcceptsAssetType(AssetType::AnimationClip, AssetType::AnimationClipSetup));
		CHECK_FALSE(registry.AcceptsAssetType(AssetType::AnimationClip, AssetType::Prefab));
		CHECK_FALSE(registry.AcceptsAssetType(AssetType::Skeleton, AssetType::AnimationClipSetup));
		CHECK(registry.GetAcceptedAssetTypes(AssetType::AnimationClip) == std::vector<AssetType> { AssetType::AnimationClip, AssetType::AnimationClipSetup });

		std::string error;
		REQUIRE(registry.AcceptAssetType(AssetType::AnimationClip, AssetType::Prefab, &error));
		CHECK(registry.AcceptsAssetType(AssetType::AnimationClip, AssetType::Prefab));
		CHECK_FALSE(registry.AcceptsAssetType(AssetType::Prefab, AssetType::AnimationClip));
		CHECK(registry.GetAcceptedAssetTypes(AssetType::AnimationClip)
			== std::vector<AssetType> { AssetType::AnimationClip, AssetType::AnimationClipSetup, AssetType::Prefab });
		// The schema of the type registered before is rebuilt.
		CHECK(describe().find("AnimationClip, AnimationClipSetup or Prefab, or null") != std::string::npos);
		CHECK(registry.AcceptsAssetType(AssetType::None, AssetType::Scene));
		CHECK(registry.GetAcceptedAssetTypes(AssetType::None).empty());

		CHECK_FALSE(registry.AcceptAssetType(AssetType::AnimationClip, AssetType::Prefab, &error));
		CHECK(error.find("accepted already") != std::string::npos);
		CHECK_FALSE(registry.AcceptAssetType(AssetType::AnimationClip, AssetType::AnimationClip, &error));
		CHECK_FALSE(registry.AcceptAssetType(AssetType::None, AssetType::Prefab, &error));
		CHECK_FALSE(registry.AcceptAssetType(AssetType::AnimationClip, AssetType::None, &error));
		registry.Freeze();
		CHECK_FALSE(registry.AcceptAssetType(AssetType::AnimationClip, AssetType::Scene, &error));
		CHECK(error.find("frozen") != std::string::npos);
		CHECK_FALSE(registry.AcceptsAssetType(AssetType::AnimationClip, AssetType::Scene));
	}

	TEST_CASE("The Sample task writes the clip's pose on the rest pose, and fails without a clip or with a time that is not finite")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Ref<AnimationClip> clip = CreateWaveClip(1.0f, 0.0f);
		const AnimationClipBinding binding = clip->Bind(*skeleton);
		PoseBufferPool pool;
		pool.Prepare(skeleton->GetJointCount(), 2);
		PoseTaskStageContext stage;
		stage.AnimatedSkeleton = skeleton.get();
		for (const SampleTask& task : { SampleTask { clip.get(), &binding, nullptr, 0.4f }, SampleTask { nullptr, &binding, nullptr, 0.4f },
				 SampleTask { clip.get(), &binding, nullptr, std::nanf("") } })
		{
			PoseTaskList tasks(4);
			tasks.Register(0, task);
			std::vector<JointPose> pose(skeleton->GetJointCount());
			const PoseTaskStatus status = tasks.Execute(PoseTaskStage::PrePhysics, pool, stage, pose);
			if (task.Clip && std::isfinite(task.Time))
			{
				CHECK(status == PoseTaskStatus::Complete);
				CHECK(pose == SampleAt(*skeleton, *clip, 0.4f));
			}
			else
			{
				CHECK(status == PoseTaskStatus::Failed);
				CHECK(pose == skeleton->GetRestPose());
			}
		}
	}
}
