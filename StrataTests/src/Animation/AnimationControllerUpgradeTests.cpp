#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationClipSetup.h"
#include "Strata/Animation/AnimationController.h"
#include "Strata/Animation/AnimationControllerUpgrade.h"
#include "Strata/Animation/AnimatorInstance.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/AnimationGraphNodes.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/SampledEvents.h"
#include "Strata/Animation/Graph/StateMachineNode.h"

#include <nlohmann/json.hpp>

#include <span>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// Upgraded version 1 controllers whose states carry events: the clip setups the converter plans carry them, and the graph
// playing those setups emits what AnimatorInstance fires.
namespace
{

	// The engine's node types, with clip setups accepted where clips are (as the clip seam lets the process registry).
	const AnimationNodeRegistry& GetSetupRegistry()
	{
		static AnimationNodeRegistry s_Registry;
		static const bool s_Filled = []()
		{
			RegisterAnimationGraphNodes(s_Registry);
			std::string error;
			const bool accepted = s_Registry.AcceptAssetType(AssetType::AnimationClip, AssetType::AnimationClipSetup, &error);
			REQUIRE_MESSAGE(accepted, error);
			s_Registry.Freeze();
			return true;
		}();
		// Filled once, on first use.
		(void)s_Filled;
		return s_Registry;
	}

	// The names of the events an update fired, in order.
	std::vector<std::string> FiredNames(const AnimationControllerData& data, const std::vector<AnimatorFiredEvent>& fired)
	{
		std::vector<std::string> names;
		for (const AnimatorFiredEvent& event : fired)
			names.push_back(data.States[event.State].Events[event.Event].Name);
		return names;
	}

	// The names of the ID events of the active branch an update sampled, in order.
	std::vector<std::string> SampledNames(const AnimationGraphInstance& instance)
	{
		std::vector<std::string> names;
		for (const SampledEvent& event : instance.GetSampledEvents().GetEvents())
		{
			if (!event.IsGraphEvent && event.EventType == AnimationEventType::ID && event.IsFromActiveBranch && !event.IsIgnored)
				names.emplace_back(event.Name);
		}
		return names;
	}

}

TEST_SUITE("Animation.Graph.StateMachine")
{
	TEST_CASE("An upgraded version 1 controller emits its states' events through the clip setups the upgrade plans, as AnimatorInstance fires them")
	{
		constexpr uint64_t c_IdleHandle = 0xB1;
		constexpr uint64_t c_WalkHandle = 0xB2;
		constexpr uint64_t c_JumpHandle = 0xB3;
		AnimationControllerData data = CreateLocomotionControllerData(UUID(c_IdleHandle), UUID(c_WalkHandle), UUID(c_JumpHandle));
		// Idle carries an event at its start, which version 1 fires when the state starts afresh.
		data.States[0].Events = { AnimationEvent { "Settle", 0.0f }, AnimationEvent { "Breathe", 1.5f } };
		const Ref<AnimationClip> idle = CreateWaveClip(2.0f, 0.0f, "Idle");
		const Ref<AnimationClip> walk = CreateWaveClip(1.0f, 2.0f, "Walk");
		const Ref<AnimationClip> jumpClip = CreateWaveClip(0.5f, 0.0f, "Jump");
		idle->Handle = UUID(c_IdleHandle);
		walk->Handle = UUID(c_WalkHandle);
		jumpClip->Handle = UUID(c_JumpHandle);
		const Ref<AnimationController> version1 = CreateController(data);
		TestAnimatorAssets assets(CreateArmSkeleton(), version1, { idle, walk, jumpClip });
		AnimatorInstance animator;
		const AnimatorSettings settings;
		animator.Start();

		// The setups, made and bound to their clips as the system hands them to graphs.
		const std::vector<AnimationControllerUpgrade::StateClipSetup> planned = AnimationControllerUpgrade::PlanClipSetups(version1->GetData());
		REQUIRE(planned.size() == 2);
		std::vector<AssetHandle> handles;
		std::vector<Ref<Asset>> bound;
		for (size_t index = 0; index < planned.size(); index++)
		{
			std::string error;
			const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(planned[index].Data, &error);
			REQUIRE_MESSAGE(setup, error);
			const Ref<AnimationClip> clip = planned[index].Data.Clip == idle->Handle ? idle : walk;
			Ref<const AnimationClipSetup> bindable = setup->GetBound(clip);
			REQUIRE(bindable);
			handles.push_back(UUID(0xC0 + index));
			bound.push_back(std::const_pointer_cast<AnimationClipSetup>(bindable));
		}
		const AnimationControllerUpgrade::Result upgrade = AnimationControllerUpgrade::Upgrade(version1->GetData(), handles);
		for (const std::string& note : upgrade.Notes)
			CHECK(note.find("dropped") == std::string::npos);
		std::string error;
		const Ref<AnimationController> controller = AnimationController::FromJson(nlohmann::json::parse(upgrade.Document), GetSetupRegistry(), &error);
		REQUIRE_MESSAGE(controller, error);
		REQUIRE_MESSAGE(controller->GetGraph(), controller->GetGraphProblem());
		std::vector<Ref<Asset>> resources;
		for (const AnimationGraphResource& resource : controller->GetGraph()->GetResources())
		{
			Ref<Asset> found;
			for (size_t index = 0; index < handles.size(); index++)
			{
				if (handles[index] == resource.Handle)
					found = bound[index];
			}
			if (resource.Handle == jumpClip->Handle)
				found = jumpClip;
			REQUIRE(found);
			resources.push_back(found);
		}
		GraphTestHarness harness(controller->GetGraph(), CreateArmSkeleton(), resources);

		// Idle's events, Walk's steps (fading in and looping), Jump (no events) and back to Idle afresh.
		constexpr float c_Step = 0.03f;
		uint32_t firedCount = 0;
		for (int frame = 0; frame < 200; frame++)
		{
			CAPTURE(frame);
			if (frame == 60)
			{
				CHECK(animator.SetFloat(assets.Get(), "Speed", 1.0f));
				harness.SetFloat("Speed", 1.0f);
			}
			if (frame == 150)
			{
				CHECK(animator.SetTrigger(assets.Get(), "Jump", true));
				harness.SetBool("Jump", true);
				CHECK(animator.SetFloat(assets.Get(), "Speed", 0.0f));
				harness.SetFloat("Speed", 0.0f);
			}
			std::vector<AnimatorFiredEvent> fired;
			REQUIRE(animator.Advance(c_Step, assets.Get(), settings, fired));
			harness.Update(c_Step);
			const std::vector<std::string> expected = FiredNames(version1->GetData(), fired);
			CHECK(SampledNames(harness.GetInstance()) == expected);
			firedCount += static_cast<uint32_t>(expected.size());
		}
		// Settle (at the start), Breathe, and Walk's steps every half second for about 3 s.
		CHECK(firedCount >= 8);
	}
}
