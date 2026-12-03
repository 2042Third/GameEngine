#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/RuntimeGraphTestNodes.h"
#include "Strata/Animation/AnimationBlender.h"
#include "Strata/Animation/AnimatorInstance.h"
#include "Strata/Animation/Graph/PoseNodeResults.h"
#include "Strata/Animation/Graph/SampledEvents.h"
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

	SampledEvent ClipEventSample(const char* name, GraphNodeIndex node, uint32_t sourceEvent, float duration = 0.0f)
	{
		SampledEvent event;
		event.ID = MakeAnimationID(name);
		event.Name = name;
		event.SourceNode = node;
		event.SourceEvent = sourceEvent;
		event.Duration = duration;
		return event;
	}

	SampledEvent GraphEventSample(const char* name, GraphNodeIndex node, GraphEventType type = GraphEventType::Generic)
	{
		SampledEvent event;
		event.ID = MakeAnimationID(name);
		event.Name = name;
		event.SourceNode = node;
		event.IsGraphEvent = true;
		event.GraphType = type;
		return event;
	}

	std::vector<std::string> NamesOf(std::span<const SampledEvent> events)
	{
		std::vector<std::string> names;
		for (const SampledEvent& event : events)
			names.emplace_back(event.Name);
		return names;
	}

	const char* const c_SourceHandleText = "00000000000000C1";
	const char* const c_TargetHandleText = "00000000000000C2";

	// Two clips (with events) blended by Test.ResultBlend, the source a branch being left.
	Json BlendedClipsGraph(float weight, const char* rootMotion, bool sourceLeaving)
	{
		return GraphContentJson(Array({ NodeJson("Source", "Clip", { { "Clip", c_SourceHandleText } }), NodeJson("Target", "Clip", { { "Clip", c_TargetHandleText }, { "Speed", 0.8 } }),
									NodeJson("Blend", "Test.ResultBlend", { { "Weight", weight }, { "RootMotion", rootMotion }, { "SourceLeaving", sourceLeaving } }) }),
			Array({ LinkJson("Source", "Blend", "Source"), LinkJson("Target", "Blend", "Target"), LinkJson("Blend", "$Result", "Pose") }));
	}

	Json OneClipGraph(const char* handle, float speed)
	{
		return GraphContentJson(Array({ NodeJson("Clip", "Clip", { { "Clip", handle }, { "Speed", speed } }) }), Array({ LinkJson("Clip", "$Result", "Pose") }));
	}

	std::vector<Ref<Asset>> EventClipSources()
	{
		const Ref<RuntimeTestClipSource> source = CreateRef<RuntimeTestClipSource>(CreateWaveClip(1.0f, 2.0f, "Walk"),
			std::vector<RuntimeTestClipSource::Event> { { "Step", 0.25f, 0.0f }, { "Swing", 0.5f, 0.3f } });
		const Ref<RuntimeTestClipSource> target = CreateRef<RuntimeTestClipSource>(CreateTurnClip(), std::vector<RuntimeTestClipSource::Event> { { "Land", 0.1f, 0.0f } });
		return { source, target };
	}

}

TEST_SUITE("Animation.Graph.Events")
{
	TEST_CASE("Blending two neighboring event ranges scales their weights and returns the range of both")
	{
		SampledEventBuffer buffer;
		const SampledEventRange first { 0, 2 };
		buffer.Add(ClipEventSample("A", 0, 0));
		buffer.Add(ClipEventSample("B", 0, 1));
		const SampledEventRange second { 2, 3 };
		buffer.Add(ClipEventSample("C", 1, 0));
		const SampledEventRange both = buffer.BlendEventRanges(first, second, 0.25f);
		CHECK(both.Start == 0);
		CHECK(both.End == 3);
		CHECK(buffer.GetEvents()[0].Weight == 0.75f);
		CHECK(buffer.GetEvents()[1].Weight == 0.75f);
		CHECK(buffer.GetEvents()[2].Weight == 0.25f);

		// Nested blends multiply.
		const SampledEventRange outer = buffer.BlendEventRanges(both, buffer.GetEmptyRange(), 0.5f);
		CHECK(outer.Start == 0);
		CHECK(outer.End == 3);
		CHECK(buffer.GetEvents()[2].Weight == 0.125f);

		// One side empty: the other's range; both empty: the empty range at the end.
		const SampledEventRange onlySecond = buffer.BlendEventRanges(SampledEventRange { 2, 2 }, SampledEventRange { 2, 3 }, 1.0f);
		CHECK(onlySecond.Start == 2);
		CHECK(onlySecond.End == 3);
		const SampledEventRange none = buffer.BlendEventRanges(buffer.GetEmptyRange(), buffer.GetEmptyRange(), 0.5f);
		CHECK(none.IsEmpty());
		CHECK(none.Start == 3);
	}

	TEST_CASE("Events are marked ignored or inactive, and queried by id, type, range and branch")
	{
		SampledEventBuffer buffer;
		buffer.Add(GraphEventSample("Enter", 0, GraphEventType::Entry));
		buffer.Add(GraphEventSample("Hit", 1));
		buffer.Add(ClipEventSample("Step", 2, 0));
		buffer.Add(GraphEventSample("Hit", 3));

		CHECK(buffer.ContainsGraphEvent(MakeAnimationID("Hit")));
		CHECK(buffer.ContainsSpecificGraphEvent(GraphEventType::Entry, MakeAnimationID("Enter")));
		CHECK_FALSE(buffer.ContainsSpecificGraphEvent(GraphEventType::Exit, MakeAnimationID("Enter")));
		// Animation events are not graph events, and the other way round.
		CHECK_FALSE(buffer.ContainsGraphEvent(MakeAnimationID("Step")));
		CHECK(buffer.ContainsAnimationEvent(buffer.GetFullRange(), MakeAnimationID("Step")));
		CHECK_FALSE(buffer.ContainsAnimationEvent(buffer.GetFullRange(), MakeAnimationID("Hit")));
		CHECK_FALSE(buffer.ContainsGraphEvent(SampledEventRange { 2, 3 }, MakeAnimationID("Hit")));

		buffer.MarkInactiveBranch(SampledEventRange { 1, 2 });
		CHECK(buffer.ContainsGraphEvent(MakeAnimationID("Hit"), true));
		buffer.MarkEvents(SampledEventRange { 3, 4 }, false, false);
		CHECK_FALSE(buffer.ContainsGraphEvent(MakeAnimationID("Hit"), true));
		CHECK(buffer.ContainsGraphEvent(MakeAnimationID("Hit"), false));
		buffer.MarkIgnoredAndClearWeights(SampledEventRange { 1, 4 });
		CHECK_FALSE(buffer.ContainsGraphEvent(MakeAnimationID("Hit")));
		CHECK_FALSE(buffer.ContainsAnimationEvent(buffer.GetFullRange(), MakeAnimationID("Step")));
		CHECK(buffer.GetEvents()[3].Weight == 0.0f);
		CHECK(buffer.GetEvents()[3].IsIgnored);
		// Ranges past the buffer are cut to it.
		CHECK(buffer.GetEvents(SampledEventRange { 3, 90 }).size() == 1);
	}

	TEST_CASE("Samples are of one event by node and source event, and relevance prefers not ignored, active, heavier")
	{
		SampledEvent a = ClipEventSample("Step", 2, 0);
		SampledEvent b = a;
		b.Weight = 0.2f;
		b.PercentageThrough = 0.5f;
		b.IsFromActiveBranch = false;
		CHECK(SampledEvent::IsSameEvent(a, b));
		CHECK_FALSE(SampledEvent::IsSameEvent(a, ClipEventSample("Step", 3, 0)));
		CHECK_FALSE(SampledEvent::IsSameEvent(a, ClipEventSample("Step", 2, 1)));
		CHECK_FALSE(SampledEvent::IsSameEvent(a, GraphEventSample("Step", 2)));
		CHECK(SampledEvent::IsSameEvent(GraphEventSample("Hit", 1), GraphEventSample("Hit", 1)));
		CHECK_FALSE(SampledEvent::IsSameEvent(GraphEventSample("Hit", 1, GraphEventType::Entry), GraphEventSample("Hit", 1, GraphEventType::Exit)));

		CHECK(b.IsLessRelevant(a));
		CHECK_FALSE(a.IsLessRelevant(b));
		SampledEvent ignored = a;
		ignored.IsIgnored = true;
		CHECK(ignored.IsLessRelevant(b));
		SampledEvent light = a;
		light.Weight = 0.5f;
		CHECK(light.IsLessRelevant(a));
		CHECK(a.IsImmediate());
		CHECK_FALSE(ClipEventSample("Swing", 2, 1, 0.4f).IsImmediate());
		CHECK_FALSE(GraphEventSample("Hit", 1).IsImmediate());
	}

	TEST_CASE("Event tracking reports events new, continuing and ended across updates")
	{
		SampledEventTracker tracker(8);
		const SampledEvent step = ClipEventSample("Step", 2, 0);
		const SampledEvent swing = ClipEventSample("Swing", 2, 1, 0.4f);
		const SampledEvent hit = GraphEventSample("Hit", 1);

		std::vector<SampledEvent> update { step, swing, hit };
		tracker.Update(update);
		CHECK(NamesOf(tracker.GetNewEvents()) == std::vector<std::string> { "Step", "Swing", "Hit" });
		CHECK(tracker.GetContinuingEvents().empty());
		CHECK(tracker.GetEndedEvents().empty());

		// Immediate events are new every time they are sampled; lasting ones continue.
		update = { step, swing, hit };
		tracker.Update(update);
		CHECK(NamesOf(tracker.GetNewEvents()) == std::vector<std::string> { "Step" });
		CHECK(NamesOf(tracker.GetContinuingEvents()) == std::vector<std::string> { "Swing", "Hit" });

		// Sampled twice (a state left and entered again), the more relevant sample counts.
		SampledEvent leaving = swing;
		leaving.Weight = 0.3f;
		leaving.IsFromActiveBranch = false;
		SampledEvent entering = swing;
		entering.Weight = 0.7f;
		update = { leaving, entering };
		tracker.Update(update);
		CHECK(tracker.GetNewEvents().empty());
		REQUIRE(tracker.GetContinuingEvents().size() == 1);
		CHECK(tracker.GetContinuingEvents()[0].Weight == 0.7f);
		CHECK(NamesOf(tracker.GetEndedEvents()) == std::vector<std::string> { "Hit" });

		// Ignored events do not count: Swing ends.
		SampledEvent ignored = swing;
		ignored.IsIgnored = true;
		update = { ignored };
		tracker.Update(update);
		CHECK(tracker.GetNewEvents().empty());
		CHECK(tracker.GetContinuingEvents().empty());
		CHECK(NamesOf(tracker.GetEndedEvents()) == std::vector<std::string> { "Swing" });

		tracker.Update({});
		CHECK(tracker.GetEndedEvents().empty());

		// Sampled twice in the update it starts in (both sides of a loop seam, a state entered again), an event is new once,
		// with the more relevant sample; so is an immediate one.
		SampledEvent before = swing;
		before.Weight = 0.2f;
		before.IsFromActiveBranch = false;
		SampledEvent after = swing;
		after.Weight = 0.8f;
		update = { before, step, after, step };
		tracker.Update(update);
		REQUIRE(tracker.GetNewEvents().size() == 2);
		CHECK(NamesOf(tracker.GetNewEvents()) == std::vector<std::string> { "Swing", "Step" });
		CHECK(tracker.GetNewEvents()[0].Weight == 0.8f);
		CHECK(tracker.GetNewEvents()[0].IsFromActiveBranch);
		update = { after };
		tracker.Update(update);
		CHECK(tracker.GetNewEvents().empty());
		CHECK(NamesOf(tracker.GetContinuingEvents()) == std::vector<std::string> { "Swing" });
		tracker.Update({});
		CHECK(NamesOf(tracker.GetEndedEvents()) == std::vector<std::string> { "Swing" });
		tracker.Update({});

		// Past its capacity events are dropped and counted.
		std::vector<SampledEvent> many;
		for (uint32_t index = 0; index < 10; index++)
			many.push_back(ClipEventSample("Step", 2, index));
		tracker.Update(many);
		CHECK(tracker.GetNewEvents().size() == 8);
		CHECK(tracker.GetDroppedCount() == 2);
		tracker.Reset();
		CHECK(tracker.GetNewEvents().empty());
		CHECK(tracker.GetDroppedCount() == 0);
	}

	TEST_CASE("A blend's events are weighted by its weight, and a branch being left samples inactive events")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const std::vector<Ref<Asset>> resources = EventClipSources();
		GraphTestHarness harness(GraphTestHarness::Compile(BlendedClipsGraph(0.25f, "Blend", true), GetRuntimeTestNodeRegistry()), skeleton, resources);
		bool sawSource = false;
		bool sawTarget = false;
		for (int update = 0; update < 12; update++)
		{
			const PoseNodeResult result = harness.Update(0.1f);
			for (const SampledEvent& event : harness.GetInstance().GetSampledEvents().GetEvents(result.Events))
			{
				CAPTURE(std::string(event.Name));
				const bool fromSource = event.Name == "Step" || event.Name == "Swing";
				sawSource = sawSource || fromSource;
				sawTarget = sawTarget || !fromSource;
				CHECK(event.Weight == (fromSource ? 0.75f : 0.25f));
				CHECK(event.IsFromActiveBranch == !fromSource);
			}
			CHECK(result.Events.GetLength() == harness.GetInstance().GetSampledEvents().GetCount());
		}
		CHECK(sawSource);
		CHECK(sawTarget);
	}

	TEST_CASE("Root motion goes through a blend by its mode, as BlendRootMotionDeltas combines the inputs' deltas")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const RootMotionSetup setup = RootMotionSetup::Create(*skeleton);
		const std::vector<Ref<Asset>> resources = EventClipSources();
		const struct
		{
			const char* Name;
			RootMotionBlendMode Mode;
		} modes[] = { { "Blend", RootMotionBlendMode::Blend }, { "Additive", RootMotionBlendMode::Additive }, { "IgnoreSource", RootMotionBlendMode::IgnoreSource },
			{ "IgnoreTarget", RootMotionBlendMode::IgnoreTarget } };
		for (const auto& mode : modes)
		{
			CAPTURE(std::string(mode.Name));
			// A definition's resources are the assets it references, in its order.
			GraphTestHarness blended(GraphTestHarness::Compile(BlendedClipsGraph(0.4f, mode.Name, false), GetRuntimeTestNodeRegistry()), skeleton, resources);
			GraphTestHarness source(GraphTestHarness::Compile(OneClipGraph(c_SourceHandleText, 1.0f), GetRuntimeTestNodeRegistry()), skeleton,
				std::vector<Ref<Asset>> { resources[0] });
			GraphTestHarness target(GraphTestHarness::Compile(OneClipGraph(c_TargetHandleText, 0.8f), GetRuntimeTestNodeRegistry()), skeleton,
				std::vector<Ref<Asset>> { resources[1] });
			for (GraphTestHarness* harness : { &blended, &source, &target })
				harness->GetInstance().SetRootMotion(&setup);
			bool moved = false;
			for (const float step : { 0.1f, 0.37f, 1.0f / 60.0f, 0.6f })
			{
				const PoseNodeResult result = blended.Update(step);
				const AnimationTransform expected = AnimationBlender::BlendRootMotionDeltas(source.Update(step).RootMotionDelta, target.Update(step).RootMotionDelta, 0.4f, mode.Mode);
				CHECK(result.RootMotionDelta == expected);
				moved = moved || result.RootMotionDelta.Translation != glm::vec3(0.0f) || result.RootMotionDelta.Rotation != glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			}
			CHECK(moved);
		}
	}

	TEST_CASE("The graph's root motion converts to the animator's delta a version 1 state reports")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const RootMotionSetup setup = RootMotionSetup::Create(*skeleton);
		const Ref<AnimationClip> clip = CreateTurnClip();
		AnimationControllerData data;
		AnimationState state;
		state.Name = "Turn";
		state.Clip = UUID(0xC1);
		data.States.push_back(state);
		TestAnimatorAssets assets(skeleton, CreateController(std::move(data)), { clip });
		AnimatorInstance animator;
		animator.Start();
		AnimatorSettings settings;
		settings.ApplyRootMotion = true;
		std::vector<AnimatorFiredEvent> fired;

		const std::vector<Ref<Asset>> resources { clip };
		GraphTestHarness harness(GraphTestHarness::Compile(OneClipGraph(c_SourceHandleText, 1.0f), GetRuntimeTestNodeRegistry()), skeleton, resources);
		harness.GetInstance().SetRootMotion(&setup);
		bool turned = false;
		for (const float step : { 0.1f, 0.25f, 1.0f / 60.0f, 0.4f, 0.05f })
		{
			CAPTURE(step);
			REQUIRE(animator.Advance(step, assets.Get(), settings, fired));
			const RootMotionDelta delta = PoseNodeResults::ToRootMotionDelta(harness.Update(step).RootMotionDelta);
			const RootMotionDelta& expected = animator.GetRootMotion();
			CHECK(delta.Translation == glm::vec3(expected.Translation.x, 0.0f, expected.Translation.z));
			CHECK(delta.Yaw == doctest::Approx(expected.Yaw).epsilon(1.0e-5));
			turned = turned || expected.Yaw != 0.0f;
		}
		CHECK(turned);
		CHECK(PoseNodeResults::ToRootMotionDelta(AnimationTransform()).IsZero());
	}
}
