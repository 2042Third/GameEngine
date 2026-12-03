#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/BlendGraphTestNodes.h"
#include "Animation/GraphTestHarness.h"
#include "Strata/Animation/AnimationClipSetup.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/Blend2DNode.h"
#include "Strata/Animation/Graph/BlendSpace2D.h"
#include "Strata/Animation/Graph/SampledEvents.h"
#include "Strata/Animation/RootMotion.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <array>
#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// The Blend2D's proof on a test character: directional locomotion (idle, forward, back and the two strafes, each a clip of
// its own length with its feet authored as Foot events in a clip setup), steered all the way around while it plays, as a
// character's stick would.
namespace
{

	using Json = nlohmann::json;

	struct DirectionalClip
	{
		const char* Name;
		uint64_t Setup;
		glm::vec2 Point;     // Where the Blend2D places it: (strafe, forward)
		float Duration;      // Seconds per cycle of two steps
	};

	// Every moving clip travels c_Stride per cycle in its direction (+X strafes right, +Z goes forward), so that a blend of
	// clips played in phase moves in the direction of the blended points.
	constexpr float c_Stride = 1.2f;
	constexpr size_t c_ClipCount = 5;
	const std::array<DirectionalClip, c_ClipCount> c_Clips = { DirectionalClip { "Idle", 0xB1, glm::vec2(0.0f, 0.0f), 2.0f },
		DirectionalClip { "Forward", 0xB2, glm::vec2(0.0f, 1.0f), 1.0f }, DirectionalClip { "Back", 0xB3, glm::vec2(0.0f, -1.0f), 1.25f },
		DirectionalClip { "Left", 0xB4, glm::vec2(-1.0f, 0.0f), 0.8f }, DirectionalClip { "Right", 0xB5, glm::vec2(1.0f, 0.0f), 0.9f } };

	// A clip of the arm skeleton that bends the elbow and moves the shoulder (the root motion joint) by `travel`.
	Ref<AnimationClip> CreateDirectionalClip(const DirectionalClip& clip)
	{
		const glm::vec2 travel = clip.Point * c_Stride;
		std::vector<AnimationChannelData> channels;
		channels.push_back(MakeChannel("Elbow", AnimationPath::Rotation, AnimationInterpolation::Linear, { 0.0f, clip.Duration * 0.5f, clip.Duration },
			Concat({ RotationZ(0.0f), RotationZ(45.0f), RotationZ(0.0f) })));
		channels.push_back(MakeChannel("Shoulder", AnimationPath::Translation, AnimationInterpolation::Linear, { 0.0f, clip.Duration },
			{ 0.0f, 0.0f, 0.0f, travel.x, 0.0f, travel.y }));
		std::string error;
		Ref<AnimationClip> result = AnimationClip::Create(clip.Name, std::move(channels), &error);
		REQUIRE_MESSAGE(result, error);
		result->Handle = UUID(clip.Setup + 0x100);
		return result;
	}

	// Its setup: the left foot down for the first half of the cycle and the right one for the second (the sync track).
	Ref<const AnimationClipSetup> CreateFootSetup(const Ref<AnimationClip>& clip, float duration)
	{
		AnimationClipSetupData data;
		data.Clip = clip->Handle;
		data.Loop = true;
		data.RootMotion = true;
		AnimationEventTrack feet;
		feet.Name = "Feet";
		feet.Type = AnimationEventType::Foot;
		feet.Kind = AnimationEventTrackKind::Duration;
		feet.IsSyncTrack = true;
		AnimationClipEvent left;
		left.Duration = duration * 0.5f;
		left.Foot = FootPhase::LeftFootDown;
		AnimationClipEvent right = left;
		right.StartTime = duration * 0.5f;
		right.Foot = FootPhase::RightFootDown;
		feet.Events = { left, right };
		data.Tracks = { feet };
		std::string error;
		const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(std::move(data), &error);
		REQUIRE_MESSAGE(setup, error);
		return setup->GetBound(clip);
	}

	struct DirectionalRig
	{
		Ref<Skeleton> SkeletonRef = CreateArmSkeleton();
		RootMotionSetup RootMotion = RootMotionSetup::Create(*SkeletonRef);
		Ref<const AnimationGraphDefinition> Definition;
		std::vector<Ref<Asset>> Resources;
	};

	DirectionalRig CreateDirectionalRig()
	{
		DirectionalRig rig;
		Json nodes = JsonArray({ NodeJson("Strafe", "FloatParameter", { { "Parameter", "Strafe" } }),
			NodeJson("Forward", "FloatParameter", { { "Parameter", "Forward" } }) });
		Json links = JsonArray({ LinkJson("Strafe", "Move", "X"), LinkJson("Forward", "Move", "Y"), LinkJson("Move", "$Result", "Pose") });
		Json points = Json::array();
		std::map<uint64_t, Ref<Asset>> setups;
		for (size_t index = 0; index < c_Clips.size(); index++)
		{
			const DirectionalClip& clip = c_Clips[index];
			const std::string id = std::string(clip.Name) + "Clip";
			nodes.push_back(NodeJson(id, "Clip", { { "Clip", fmt::format("{:016X}", clip.Setup) } }));
			links.push_back(LinkJson(id, "Move", "Source" + std::to_string(index)));
			points.push_back({ { "X", clip.Point.x }, { "Y", clip.Point.y } });
			setups[clip.Setup] = std::const_pointer_cast<AnimationClipSetup>(CreateFootSetup(CreateDirectionalClip(clip), clip.Duration));
		}
		nodes.push_back({ { "Id", "Move" }, { "Type", "Blend2D" }, { "DynamicInputs", points } });
		const Json parameters = JsonArray({ { { "Name", "Strafe" }, { "Type", "Float" }, { "Default", 0.0f } },
			{ { "Name", "Forward" }, { "Type", "Float" }, { "Default", 0.0f } } });
		rig.Definition = GraphTestHarness::Compile(GraphContentJson(nodes, links, parameters));
		REQUIRE(rig.Definition);
		for (const AnimationGraphResource& resource : rig.Definition->GetResources())
		{
			const auto found = setups.find(static_cast<uint64_t>(resource.Handle));
			REQUIRE(found != setups.end());
			rig.Resources.push_back(found->second);
		}
		return rig;
	}

	float WrappedFraction(float previous, float current)
	{
		const float fraction = current - previous;
		return fraction < 0.0f ? fraction + 1.0f : fraction;
	}

}

TEST_SUITE("Animation.Graph.Blend2D")
{
	TEST_CASE("Directional locomotion steered all the way around moves where the stick points with its clips' feet in step")
	{
		DirectionalRig rig = CreateDirectionalRig();
		GraphTestHarness harness(rig.Definition, rig.SkeletonRef, rig.Resources);
		harness.GetInstance().SetRootMotion(&rig.RootMotion);
		const Blend2DNode& blend = FindGraphNode<Blend2DNode>(harness, "Move");
		std::array<const PoseNode*, c_ClipCount> sources {};
		for (size_t index = 0; index < c_Clips.size(); index++)
			sources[index] = &FindGraphNode<PoseNode>(harness, std::string(c_Clips[index].Name) + "Clip");

		// The stick turns a full circle in four seconds at full and at half deflection, in steps of uneven lengths.
		constexpr std::array<float, 5> c_TimeSteps = { 1.0f / 60.0f, 0.05f, 1.0f / 144.0f, 0.12f, 1.0f / 30.0f };
		std::array<int, 4> quadrantsMoved {};
		std::map<FootPhase, int> footPhasesSeen;
		for (const float deflection : { 1.0f, 0.5f })
		{
			float angle = 0.0f;
			size_t stepIndex = 0;
			while (angle < glm::two_pi<float>())
			{
				const float step = c_TimeSteps[stepIndex++ % c_TimeSteps.size()];
				angle += step * glm::half_pi<float>();
				const glm::vec2 stick = deflection * glm::vec2(std::sin(angle), std::cos(angle));
				CAPTURE(deflection);
				CAPTURE(angle);
				harness.SetFloat("Strafe", stick.x);
				harness.SetFloat("Forward", stick.y);
				const PoseNodeResult result = harness.Update(step);

				std::array<float, c_ClipCount> weights {};
				blend.GetWeights().GetSourceWeights(weights);
				// Full deflection is on the diamond's edges, where standing still has no share; half is inside it.
				CHECK((weights[0] > 1.0e-4f) == (deflection < 1.0f));

				// Every source with a share is at the same foot, as far through it as the others.
				const PoseNode* reference = nullptr;
				for (size_t index = 0; index < c_Clips.size(); index++)
				{
					if (weights[index] <= 0.0f)
						continue;
					const PoseNode& source = *sources[index];
					if (!reference)
					{
						reference = &source;
						continue;
					}
					const SyncTrackTime time = source.GetSyncTrack().GetTime(source.GetCurrentTime());
					const SyncTrackTime referenceTime = reference->GetSyncTrack().GetTime(reference->GetCurrentTime());
					CHECK(source.GetSyncTrack().GetEventID(time.EventIndex) == reference->GetSyncTrack().GetEventID(referenceTime.EventIndex));
					CHECK(time.PercentageThrough == doctest::Approx(referenceTime.PercentageThrough).epsilon(1.0e-3));
				}
				REQUIRE(reference);

				// The root moves by the blended points times the stride, as far as the sources went through their cycle.
				glm::vec2 blendedPoint(0.0f);
				for (size_t index = 0; index < c_Clips.size(); index++)
					blendedPoint += weights[index] * c_Clips[index].Point;
				const float fraction = WrappedFraction(reference->GetPreviousTime(), reference->GetCurrentTime());
				const glm::vec2 expected = blendedPoint * c_Stride * fraction;
				const glm::vec3 moved = result.RootMotionDelta.Translation;
				CHECK(moved.x == doctest::Approx(expected.x).epsilon(1.0e-3));
				CHECK(moved.z == doctest::Approx(expected.y).epsilon(1.0e-3));
				CHECK(moved.y == doctest::Approx(0.0f));
				// And it moves the way the stick points (within the diamond's rounding of the circle).
				if (fraction > 0.0f)
				{
					const glm::vec2 direction = glm::normalize(glm::vec2(moved.x, moved.z));
					CHECK(glm::dot(direction, glm::normalize(stick)) > std::cos(glm::radians(10.0f)));
					quadrantsMoved[static_cast<size_t>(std::fmod(angle, glm::two_pi<float>()) / glm::half_pi<float>()) % 4]++;
				}

				// The feet's events are the blend's: every source is at the same phase (two of them where the step crosses from one
				// foot to the other), so each phase sampled carries the whole weight of the sources.
				std::map<FootPhase, float> phaseWeights;
				for (const SampledEvent& event : harness.GetInstance().GetSampledEvents().GetEvents())
				{
					if (event.EventType != AnimationEventType::Foot || event.IsGraphEvent)
						continue;
					CHECK((event.Foot == FootPhase::LeftFootDown || event.Foot == FootPhase::RightFootDown));
					phaseWeights[event.Foot] += event.Weight;
				}
				CHECK_FALSE(phaseWeights.empty());
				for (const auto& [phase, weight] : phaseWeights)
				{
					CHECK(weight == doctest::Approx(1.0f).epsilon(1.0e-3));
					footPhasesSeen[phase]++;
				}
			}
		}
		for (const int moved : quadrantsMoved)
			CHECK(moved > 10);
		CHECK(footPhasesSeen[FootPhase::LeftFootDown] > 10);
		CHECK(footPhasesSeen[FootPhase::RightFootDown] > 10);
	}

	TEST_CASE("Directional locomotion stands still with the stick at rest and plays one clip alone at its point")
	{
		DirectionalRig rig = CreateDirectionalRig();
		GraphTestHarness harness(rig.Definition, rig.SkeletonRef, rig.Resources);
		harness.GetInstance().SetRootMotion(&rig.RootMotion);
		const Blend2DNode& blend = FindGraphNode<Blend2DNode>(harness, "Move");
		for (size_t index = 0; index < c_Clips.size(); index++)
		{
			CAPTURE(c_Clips[index].Name);
			harness.SetFloat("Strafe", c_Clips[index].Point.x);
			harness.SetFloat("Forward", c_Clips[index].Point.y);
			harness.Update(0.1f);
			const PoseNodeResult result = harness.Update(0.1f);
			std::array<float, c_ClipCount> weights {};
			blend.GetWeights().GetSourceWeights(weights);
			CHECK(weights[index] == doctest::Approx(1.0f));
			// A clip alone plays at its own length: a tenth of a second is that share of its cycle.
			const glm::vec2 expected = c_Clips[index].Point * c_Stride * (0.1f / c_Clips[index].Duration);
			CHECK(result.RootMotionDelta.Translation.x == doctest::Approx(expected.x).epsilon(1.0e-3));
			CHECK(result.RootMotionDelta.Translation.z == doctest::Approx(expected.y).epsilon(1.0e-3));
		}
	}
}
