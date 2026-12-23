#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/CoreGraphTestNodes.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/WalkerTestUtils.h"
#include "Animation/TestGraphNodes.h"
#include "Strata/Animation/AnimationClipSource.h"
#include "Strata/Animation/AnimationController.h"
#include "Strata/Animation/AnimationControllerUpgrade.h"
#include "Strata/Animation/Graph/AnimationGraphNodes.h"
#include "Strata/Animation/Graph/ClipNode.h"
#include "Strata/Animation/Graph/Easing.h"
#include "Strata/Animation/Graph/StateMachineNode.h"
#include "Strata/Animation/RootMotion.h"

#include <spdlog/fmt/fmt.h>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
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

	// A clip with sync markers and events of every kind (ids, foot phases, transition markers), as a clip document will be:
	// events in fractions of the clip, sampled with the semantics AnimationClipSource documents.
	class EventClipSource : public Asset, public AnimationClipSource
	{
	public:
		struct Event
		{
			std::string Name;
			float Start = 0.0f;
			float Duration = 0.0f;
			AnimationEventType Type = AnimationEventType::ID;
			FootPhase Foot = FootPhase::None;
			TransitionRule Rule = TransitionRule::AllowTransition;
		};

		EventClipSource(uint64_t handle, Ref<AnimationClip> clip, std::vector<Event> events, SyncTrack syncTrack)
			: m_Clip(std::move(clip)), m_Events(std::move(events)), m_SyncTrack(syncTrack)
		{
			Handle = UUID(handle);
		}

		AssetType GetType() const override { return c_TestClipSourceType; }
		const AnimationClip* GetAnimationClip() const override { return m_Clip.get(); }
		const SyncTrack& GetSyncTrack() const override { return m_SyncTrack; }
		void SampleEvents(const AnimationClipEventQuery& query, SampledEventBuffer& events) const override
		{
			for (size_t index = 0; index < m_Events.size(); index++)
			{
				const Event& event = m_Events[index];
				const float end = event.Start + event.Duration;
				if (!(query.From <= end && event.Start <= query.To))
					continue;
				// Where the playhead is (the range's start when it plays backwards) only with the trailing edge.
				if (!query.IncludeTrailingEdge && event.Start == (query.PlayInReverse ? query.From : query.To))
					continue;
				SampledEvent sampled;
				sampled.ID = MakeAnimationID(event.Name);
				sampled.Name = event.Name;
				sampled.EventType = event.Type;
				sampled.Foot = event.Foot;
				sampled.Rule = event.Rule;
				sampled.SourceEvent = static_cast<uint32_t>(index);
				sampled.SourceNode = query.Node;
				sampled.IsFromActiveBranch = query.IsFromActiveBranch;
				sampled.Duration = m_Clip->GetDuration() * event.Duration;
				events.Add(sampled);
			}
		}
	private:
		Ref<AnimationClip> m_Clip;
		std::vector<Event> m_Events;
		SyncTrack m_SyncTrack;
	};

	constexpr uint64_t c_WalkHandle = 0xA1;
	constexpr uint64_t c_RunHandle = 0xA2;
	constexpr uint64_t c_IdleHandle = 0xA3;
	constexpr uint64_t c_JumpHandle = 0xA4;

	std::string HandleText(uint64_t handle)
	{
		return fmt::format("{:016X}", handle);
	}

	SyncTrack FootTrack(const char* first, const char* second)
	{
		const SyncTrack::EventMarker markers[] = { { 0.0f, MakeAnimationID(first) }, { 0.5f, MakeAnimationID(second) } };
		return SyncTrack::FromMarkers(markers);
	}

	// Walk (1 s, feet LeftDown then RightDown, travelling 2 m), Run (1.2 s, its feet the other way round), Idle (2 s) and
	// Jump (0.5 s): wave clips (the elbow rises to 90 degrees halfway).
	struct ClipSet
	{
		Ref<EventClipSource> Walk;
		Ref<EventClipSource> Run;
		Ref<EventClipSource> Idle;
		Ref<EventClipSource> Jump;

		explicit ClipSet(std::vector<EventClipSource::Event> walkEvents = {})
		{
			Walk = CreateRef<EventClipSource>(c_WalkHandle, CreateWaveClip(1.0f, 2.0f, "Walk"), std::move(walkEvents), FootTrack("LeftDown", "RightDown"));
			Run = CreateRef<EventClipSource>(c_RunHandle, CreateWaveClip(1.2f, 0.0f, "Run"), std::vector<EventClipSource::Event> {}, FootTrack("RightDown", "LeftDown"));
			Idle = CreateRef<EventClipSource>(c_IdleHandle, CreateWaveClip(2.0f, 0.0f, "Idle"), std::vector<EventClipSource::Event> {}, SyncTrack());
			Jump = CreateRef<EventClipSource>(c_JumpHandle, CreateWaveClip(0.5f, 0.0f, "Jump"), std::vector<EventClipSource::Event> {}, SyncTrack());
		}

		// The definition's resources, in its order.
		std::vector<Ref<Asset>> ResourcesFor(const AnimationGraphDefinition& definition) const
		{
			std::vector<Ref<Asset>> resources;
			for (const AnimationGraphResource& resource : definition.GetResources())
			{
				Ref<Asset> found;
				for (const Ref<EventClipSource>& clip : { Walk, Run, Idle, Jump })
				{
					if (clip->Handle == resource.Handle)
						found = clip;
				}
				resources.push_back(found);
			}
			return resources;
		}
	};

	// A state playing a clip (node "<id>Clip"); `nodes` and `links` join its graph.
	Json ClipStateJson(const std::string& id, uint64_t clip, Json stateProperties = Json::object(), Json clipProperties = Json::object(), Json nodes = Json::array(),
		Json links = Json::array())
	{
		Json properties = { { "Clip", HandleText(clip) }, { "Loop", true } };
		for (auto it = clipProperties.begin(); it != clipProperties.end(); ++it)
			properties[it.key()] = it.value();
		nodes.push_back(NodeJson(id + "Clip", "Clip", properties));
		links.push_back(LinkJson(id + "Clip", "$Result", "Pose"));
		return { { "Id", id }, { "Name", id }, { "Properties", stateProperties }, { "Graph", FlowGraphJson(std::move(nodes), std::move(links)) } };
	}

	// A state playing a fixed pose of the core test nodes.
	Json FixedStateJson(const std::string& id, int variant)
	{
		return { { "Id", id }, { "Name", id },
			{ "Graph", FlowGraphJson(Array({ NodeJson(id + "Pose", "Test.FixedPose", { { "Variant", variant } }) }), Array({ LinkJson(id + "Pose", "$Result", "Pose") })) } };
	}

	// A transition ("" from: any state) whose condition is `condition`'s node `conditionNode` (none: it never fires).
	Json TransitionJson(const std::string& id, const std::string& from, const std::string& to, Json properties, Json nodes = Json::array(),
		const std::string& conditionNode = "", Json links = Json::array())
	{
		if (!conditionNode.empty())
			links.push_back(LinkJson(conditionNode, "$Result", "Condition"));
		Json transition = { { "Id", id }, { "To", to }, { "Properties", std::move(properties) }, { "Graph", FlowGraphJson(std::move(nodes), std::move(links)) } };
		if (from.empty())
			transition["AnyState"] = true;
		else
			transition["From"] = from;
		return transition;
	}

	// A transition on a Bool (or Trigger) parameter.
	Json ParameterTransitionJson(const std::string& id, const std::string& from, const std::string& to, const std::string& parameter, Json properties,
		const char* type = "BoolParameter")
	{
		return TransitionJson(id, from, to, std::move(properties), Array({ NodeJson(id + "Condition", type, { { "Parameter", parameter } }) }), id + "Condition");
	}

	Json MachineContentJson(const std::string& entry, Json states, Json transitions, Json parameters = Json::array(), Json machineProperties = Json::object(),
		Json boneMasks = Json::array())
	{
		Json machine = { { "Id", "Machine" }, { "Type", "StateMachine" }, { "Properties", std::move(machineProperties) },
			{ "StateMachine", { { "EntryState", entry }, { "States", std::move(states) }, { "Transitions", std::move(transitions) } } } };
		return GraphContentJson(Array({ machine }), Array({ LinkJson("Machine", "$Result", "Pose") }), std::move(parameters), std::move(boneMasks));
	}

	Json BoolParameters(std::initializer_list<const char*> names, const char* type = "Bool")
	{
		Json parameters = Json::array();
		for (const char* name : names)
			parameters.push_back({ { "Name", name }, { "Type", type } });
		return parameters;
	}

	// A harness running `content` with the clips (the core test registry, or `registry`).
	struct MachineRun
	{
		Ref<const AnimationGraphDefinition> Definition;
		Scope<GraphTestHarness> Harness;

		MachineRun(const Json& content, const ClipSet& clips, const AnimationNodeRegistry& registry = GetCoreTestNodeRegistry())
		{
			Definition = GraphTestHarness::Compile(content, registry);
			const std::vector<Ref<Asset>> resources = clips.ResourcesFor(*Definition);
			Harness = CreateScope<GraphTestHarness>(Definition, CreateArmSkeleton(), resources);
		}

		StateMachineNode& Machine() const
		{
			GraphNode* node = Harness->GetInstance().GetNode(Definition->FindNode("Machine"));
			REQUIRE(node);
			return *static_cast<StateMachineNode*>(node);
		}

		ClipNode& Clip(std::string_view id) const
		{
			GraphNode* node = Harness->GetInstance().GetNode(Definition->FindNode(id));
			REQUIRE(node);
			return *static_cast<ClipNode*>(node);
		}

		std::string ActiveState() const
		{
			const StateMachineState* state = Machine().GetActiveStateNode();
			return state ? state->GetName() : std::string();
		}

		bool ParameterSet(std::string_view name) const
		{
			const int32_t index = Harness->GetInstance().FindParameter(name);
			REQUIRE(index >= 0);
			return Harness->GetInstance().GetParameters()[static_cast<size_t>(index)].Bool;
		}

		// The graph events of the last update with this id and kind.
		uint32_t CountGraphEvents(std::string_view name, GraphEventType type, bool activeOnly = false) const
		{
			uint32_t count = 0;
			for (const SampledEvent& event : Harness->GetInstance().GetSampledEvents().GetEvents())
			{
				if (event.IsGraphEvent && event.ID == MakeAnimationID(name) && event.GraphType == type && (!activeOnly || event.IsFromActiveBranch))
					count++;
			}
			return count;
		}
	};

	// The clip's sync time (its event index within the track, and how far through it).
	SyncTrackTime SyncTimeOf(const ClipNode& clip)
	{
		return clip.GetSyncTrack().GetTime(clip.GetCurrentTime());
	}

	std::vector<glm::mat4> ModelOf(const Skeleton& skeleton, std::span<const JointPose> pose)
	{
		std::vector<glm::mat4> model(pose.size());
		skeleton.ComputeModelTransforms(pose, model);
		return model;
	}

	float MaxDifference(const std::vector<glm::mat4>& a, const std::vector<glm::mat4>& b)
	{
		float difference = 0.0f;
		for (size_t joint = 0; joint < a.size() && joint < b.size(); joint++)
		{
			for (int column = 0; column < 4; column++)
			{
				for (int row = 0; row < 4; row++)
					difference = std::max(difference, std::abs(a[joint][column][row] - b[joint][column][row]));
			}
		}
		return difference;
	}

	// The core test registry with a bone mask node: "Test.Mask" outputs the graph's bone mask its Mask property names.
	class TestMaskNode : public BoneMaskValueNode
	{
	public:
		explicit TestMaskNode(const AnimationNodeInstantiation& instantiation)
			: BoneMaskValueNode(instantiation)
		{
			const int32_t mask = instantiation.Node.GetReference(0);
			if (mask >= 0)
				m_Mask = BoneMaskTaskList(BoneMaskTask::MakeMask(static_cast<uint8_t>(mask)));
		}
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override
		{
			MarkNodeActive(context);
			*static_cast<const BoneMaskTaskList**>(outValue) = m_Mask.HasTasks() ? &m_Mask : nullptr;
		}
	private:
		BoneMaskTaskList m_Mask;
	};

	// "Test.LayerProbe" updates its Input in a layer of its own, as a layer blend node does, and keeps what the layer's nodes
	// set it to (a state machine layer's states set its weights and mask).
	class TestLayerProbeNode : public PoseNode
	{
	public:
		explicit TestLayerProbeNode(const AnimationNodeInstantiation& instantiation)
			: PoseNode(instantiation), m_Input(instantiation.GetInput<PoseNode>(0))
		{
		}

		const SyncTrack& GetSyncTrack() const override { return m_Input->GetSyncTrack(); }

		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override
		{
			MarkNodeActive(context);
			m_Layer.Reset();
			GraphLayerContext* outer = context.Layer;
			context.Layer = &m_Layer;
			const PoseNodeResult result = m_Input->Update(context, updateRange);
			context.Layer = outer;
			m_Duration = m_Input->GetDuration();
			m_PreviousTime = m_Input->GetPreviousTime();
			m_CurrentTime = m_Input->GetCurrentTime();
			return result;
		}

		const GraphLayerContext& GetLayer() const { return m_Layer; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override
		{
			PoseNode::InitializePoseInternal(context, initialTime);
			m_Input->Initialize(context, initialTime);
		}

		void ShutdownInternal(GraphContext& context) override
		{
			m_Input->Shutdown(context);
			PoseNode::ShutdownInternal(context);
		}
	private:
		PoseNode* m_Input = nullptr;
		GraphLayerContext m_Layer;
	};

	const AnimationNodeRegistry& GetMaskTestRegistry()
	{
		static AnimationNodeRegistry s_Registry;
		static const bool s_Filled = []()
		{
			RegisterAnimationGraphNodes(s_Registry);
			AnimationNodeDescriptor mask = MakeAnimationNodeDescriptor<TestMaskNode>("Test.Mask", "Test/Values", GraphValueType::BoneMask, "A bone mask of the graph");
			mask.Properties.push_back(AnimationNodeProperty::BoneMask("Mask", false, "The mask"));
			std::string error;
			REQUIRE_MESSAGE(s_Registry.Register(std::move(mask), &error), error);
			AnimationNodeDescriptor probe = MakeAnimationNodeDescriptor<TestLayerProbeNode>("Test.LayerProbe", "Test/Layers", GraphValueType::Pose,
				"Its Input, updated in a layer");
			probe.Inputs = { { "Input", GraphValueType::Pose, true, "" } };
			REQUIRE_MESSAGE(s_Registry.Register(std::move(probe), &error), error);
			REQUIRE_MESSAGE(s_Registry.AcceptAssetType(AssetType::AnimationClip, c_TestClipSourceType, &error), error);
			s_Registry.Freeze();
			return true;
		}();
		(void)s_Filled;
		return s_Registry;
	}

	constexpr float c_Frame = 1.0f / 60.0f;

}

TEST_SUITE("Animation.Graph.StateMachine")
{
	TEST_CASE("Transitions offer the graph's easing curves, which start at 0, end at 1 and keep Esoterica's shapes")
	{
		AnimationNodeRegistry registry;
		RegisterAnimationGraphNodes(registry);
		const AnimationNodeDescriptor* machine = registry.Find(StateMachineNode::c_TypeName);
		REQUIRE(machine);
		const auto easing = std::find_if(machine->TransitionProperties.begin(), machine->TransitionProperties.end(),
			[](const AnimationNodePropertyDescriptor& property) { return property.Info.Name == "Easing"; });
		REQUIRE(easing != machine->TransitionProperties.end());
		REQUIRE(easing->Info.EnumValues.size() == Easing::c_OperationCount);
		for (uint32_t index = 0; index < Easing::c_OperationCount; index++)
		{
			const EasingOperation operation = static_cast<EasingOperation>(index);
			CAPTURE(Easing::GetNames()[index]);
			CHECK(easing->Info.EnumValues[index].Name == Easing::GetNames()[index]);
			CHECK(Easing::Evaluate(operation, 0.0f) == doctest::Approx(0.0f).epsilon(0.002));
			CHECK(Easing::Evaluate(operation, 1.0f) == doctest::Approx(1.0f).epsilon(0.002));
		}
		CHECK(Easing::Evaluate(EasingOperation::Linear, 0.3f) == doctest::Approx(0.3f));
		CHECK(Easing::Evaluate(EasingOperation::InQuad, 0.5f) == doctest::Approx(0.25f));
		CHECK(Easing::Evaluate(EasingOperation::OutQuad, 0.5f) == doctest::Approx(0.75f));
		CHECK(Easing::Evaluate(EasingOperation::InOutCubic, 0.25f) == doctest::Approx(0.0625f));
		CHECK(Easing::Evaluate(EasingOperation::InSine, 0.5f) == doctest::Approx(1.0f - std::cos(0.25f * 3.14159265f)));
		CHECK(std::none_of(easing->Info.EnumValues.begin(), easing->Info.EnumValues.end(), [](const EnumValue& value) { return value.Name == "Bounce"; }));
	}

	TEST_CASE("A state machine starts in its entry state, or in the first state whose entry condition holds")
	{
		const ClipSet clips;
		const Json walk = ClipStateJson("Walk", c_WalkHandle, Json::object(), Json::object(), Array({ NodeJson("WalkFirst", "BoolParameter", { { "Parameter", "Moving" } }) }),
			Array({ LinkJson("WalkFirst", "$Result", "EntryCondition") }));
		for (const bool moving : { false, true })
		{
			CAPTURE(moving);
			Json parameters = Array({ { { "Name", "Moving" }, { "Type", "Bool" }, { "Default", moving } } });
			MachineRun run(MachineContentJson("Idle", Array({ ClipStateJson("Idle", c_IdleHandle), walk }), Json::array(), parameters), clips);
			run.Harness->Update(c_Frame);
			CHECK(run.ActiveState() == (moving ? "Walk" : "Idle"));
			CHECK_FALSE(run.Machine().IsInTransition());
			const std::optional<AnimationGraphStates::Info> current = AnimationGraphStates::GetCurrent(run.Harness->GetInstance());
			REQUIRE(current);
			CHECK(current->State == (moving ? "Walk" : "Idle"));
		}
	}

	TEST_CASE("A transition fires on its condition, blends over its duration and consumes the triggers it reads")
	{
		const ClipSet clips;
		Json content = MachineContentJson("Idle", Array({ ClipStateJson("Idle", c_IdleHandle), ClipStateJson("Walk", c_WalkHandle) }),
			Array({ ParameterTransitionJson("Start", "Idle", "Walk", "Go", { { "Duration", 0.2 } }, "TriggerParameter"),
				// Without a condition a transition never fires.
				TransitionJson("Never", "Walk", "Idle", { { "Duration", 0.0 } }) }),
			BoolParameters({ "Go" }, "Trigger"));
		MachineRun run(content, clips);
		run.Harness->Update(c_Frame);
		CHECK(run.ActiveState() == "Idle");

		run.Harness->SetBool("Go", true);
		run.Harness->Update(0.05f);
		CHECK(run.ActiveState() == "Walk");
		REQUIRE(run.Machine().IsInTransition());
		CHECK_FALSE(run.ParameterSet("Go"));
		CHECK(run.Machine().GetActiveTransition()->GetBlendWeight() == doctest::Approx(0.0f));
		run.Harness->Update(0.05f);
		CHECK(run.Machine().GetActiveTransition()->GetBlendWeight() == doctest::Approx(0.25f));
		run.Harness->Update(0.1f);
		CHECK(run.Machine().GetActiveTransition()->GetBlendWeight() == doctest::Approx(0.75f));
		run.Harness->Update(0.1f);
		CHECK_FALSE(run.Machine().IsInTransition());
		for (int frame = 0; frame < 120; frame++)
			run.Harness->Update(c_Frame);
		CHECK(run.ActiveState() == "Walk");
	}

	TEST_CASE("A transition's easing shapes its blend weight")
	{
		const ClipSet clips;
		Json content = MachineContentJson("Idle", Array({ ClipStateJson("Idle", c_IdleHandle), ClipStateJson("Walk", c_WalkHandle) }),
			Array({ ParameterTransitionJson("Start", "Idle", "Walk", "Go", { { "Duration", 0.4 }, { "Easing", "InQuad" } }) }), BoolParameters({ "Go" }));
		MachineRun run(content, clips);
		run.Harness->SetBool("Go", true);
		run.Harness->Update(c_Frame);
		REQUIRE(run.Machine().IsInTransition());
		run.Harness->Update(0.2f);
		CHECK(run.Machine().GetActiveTransition()->GetProgress() == doctest::Approx(0.5f));
		CHECK(run.Machine().GetActiveTransition()->GetBlendWeight() == doctest::Approx(0.25f));
	}

	TEST_CASE("A synchronized transition keeps the feet's phase: its target starts and moves at the source's sync time")
	{
		const ClipSet clips;
		for (const bool synchronized : { true, false })
		{
			CAPTURE(synchronized);
			Json content = MachineContentJson("Walk", Array({ ClipStateJson("Walk", c_WalkHandle), ClipStateJson("Run", c_RunHandle) }),
				Array({ ParameterTransitionJson("ToRun", "Walk", "Run", "Run", { { "Duration", 0.4 }, { "TimeMatch", synchronized ? "Synchronized" : "None" } }) }),
				BoolParameters({ "Run" }));
			MachineRun run(content, clips);
			for (int step = 0; step < 6; step++)
				run.Harness->Update(0.05f);
			run.Harness->SetBool("Run", true);
			bool phaseKept = true;
			int transitionUpdates = 0;
			for (int frame = 0; frame < 40; frame++)
			{
				run.Harness->Update(c_Frame);
				if (!run.Machine().IsInTransition())
					break;
				transitionUpdates++;
				// Walk's markers are LeftDown, RightDown; Run's RightDown, LeftDown: the same foot is down where the indices
				// differ by one.
				const SyncTrackTime walk = SyncTimeOf(run.Clip("WalkClip"));
				const SyncTrackTime runTime = SyncTimeOf(run.Clip("RunClip"));
				const AnimationID walkFoot = run.Clip("WalkClip").GetSyncTrack().GetEventID(walk.EventIndex);
				const AnimationID runFoot = run.Clip("RunClip").GetSyncTrack().GetEventID(runTime.EventIndex);
				phaseKept = phaseKept && walk.EventIndex == runTime.EventIndex && std::abs(walk.PercentageThrough - runTime.PercentageThrough) < 1.0e-3f;
				if (synchronized)
					CHECK(walkFoot != runFoot);
			}
			CHECK(transitionUpdates > 10);
			CHECK(phaseKept == synchronized);
		}
	}

	TEST_CASE("Time-matched transitions start their target at the matched sync event, percentage or time")
	{
		const ClipSet clips;
		struct Case
		{
			const char* Match;
			float TimeOffset;
			float Expected; // The target's time (fraction of Run), started when Walk is at 0.6 (RightDown, 20% through)
		};
		// Run's markers: RightDown at 0, LeftDown at 0.5.
		const Case cases[] = {
			{ "MatchSourceSyncEventIndex", 0.0f, 0.5f },
			{ "MatchSourceSyncEventPercentage", 0.0f, 0.1f },
			{ "MatchSourceSyncEventIndexAndPercentage", 0.0f, 0.6f },
			{ "MatchSyncEventID", 0.0f, 0.0f },
			{ "MatchClosestSyncEventID", 0.0f, 0.0f },
			{ "MatchSyncEventIDAndPercentage", 0.0f, 0.1f },
			{ "MatchClosestSyncEventIDAndPercentage", 0.0f, 0.1f },
			{ "MatchSyncEventID", 1.0f, 0.5f },
			{ "MatchTimeInSeconds", 0.0f, 0.5f },
			{ "MatchTimeInSeconds", 0.12f, 0.6f },
			{ "OffsetTimeInSeconds", 0.3f, 0.25f },
			{ "None", 1.5f, 0.75f },
			// A quarter event back: the last event, three quarters through (Esoterica's Abs(ModF) gives event 0, a quarter in).
			{ "None", -0.25f, 0.875f },
			{ "None", 0.0f, 0.25f }, // No match: the target starts at its start and plays the update
			{ "OffsetTimeInSeconds", 0.0f, 0.0f }, // At its start, also without an offset: no time passes for it in the update
		};
		for (const Case& match : cases)
		{
			CAPTURE(match.Match);
			CAPTURE(match.TimeOffset);
			Json content = MachineContentJson("Walk", Array({ ClipStateJson("Walk", c_WalkHandle), ClipStateJson("Run", c_RunHandle) }),
				Array({ ParameterTransitionJson("ToRun", "Walk", "Run", "Run", { { "Duration", 0.3 }, { "TimeMatch", match.Match }, { "TimeOffset", match.TimeOffset } }) }),
				BoolParameters({ "Run" }));
			MachineRun run(content, clips);
			run.Harness->Update(0.3f);
			run.Harness->SetBool("Run", true);
			run.Harness->Update(0.3f);
			REQUIRE(run.Machine().IsInTransition());
			CHECK(run.Clip("WalkClip").GetCurrentTime() == doctest::Approx(0.6f));
			CHECK(run.Clip("RunClip").GetCurrentTime() == doctest::Approx(match.Expected).epsilon(1.0e-4));
		}
	}

	TEST_CASE("A transition interrupted by another keeps the pose continuous, and chains of interruptions stay bounded")
	{
		const ClipSet clips;
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const float jump = MaxDifference(ModelOf(*skeleton, GetFixedPose(0)), ModelOf(*skeleton, GetFixedPose(1)));
		REQUIRE(jump > 0.5f);
		Json content = MachineContentJson("A", Array({ FixedStateJson("A", 0), FixedStateJson("B", 1), FixedStateJson("C", 0) }),
			Array({ ParameterTransitionJson("AB", "A", "B", "ToB", { { "Duration", 0.4 } }), ParameterTransitionJson("BC", "B", "C", "ToC", { { "Duration", 0.4 } }) }),
			BoolParameters({ "ToB", "ToC" }));
		MachineRun run(content, clips);
		run.Harness->Update(c_Frame);
		std::vector<glm::mat4> previous = ModelOf(*skeleton, run.Harness->GetPose());
		float largestStep = 0.0f;
		uint32_t longestChain = 0;
		run.Harness->SetBool("ToB", true);
		for (int frame = 0; frame < 90; frame++)
		{
			// Halfway from A to B, C interrupts: the blend to C starts from the blend of A and B.
			if (frame == 12)
				run.Harness->SetBool("ToC", true);
			run.Harness->Update(c_Frame);
			const std::vector<glm::mat4> model = ModelOf(*skeleton, run.Harness->GetPose());
			largestStep = std::max(largestStep, MaxDifference(previous, model));
			previous = model;
			longestChain = std::max(longestChain, run.Machine().GetTransitionChainLength());
		}
		CHECK(longestChain == 2);
		CHECK(run.ActiveState() == "C");
		CHECK_FALSE(run.Machine().IsInTransition());
		CHECK(largestStep < jump * 0.15f);

		// A ring of states, each leaving at once for the next: every update interrupts, and the chain stops growing at its
		// bound (the oldest source transition ends), within the task budget.
		Json states = Json::array();
		Json transitions = Json::array();
		constexpr int c_Ring = 12;
		for (int index = 0; index < c_Ring; index++)
		{
			states.push_back(FixedStateJson(fmt::format("S{}", index), index % 2));
			transitions.push_back(ParameterTransitionJson(fmt::format("T{}", index), fmt::format("S{}", index), fmt::format("S{}", (index + 1) % c_Ring), "Spin",
				{ { "Duration", 2.0 } }));
		}
		MachineRun ring(MachineContentJson("S0", states, transitions, BoolParameters({ "Spin" })), clips);
		ring.Harness->Update(c_Frame);
		ring.Harness->SetBool("Spin", true);
		uint32_t longest = 0;
		float ringStep = 0.0f;
		std::vector<glm::mat4> ringPrevious = ModelOf(*skeleton, ring.Harness->GetPose());
		for (int frame = 0; frame < 40; frame++)
		{
			ring.Harness->Update(c_Frame);
			longest = std::max(longest, ring.Machine().GetTransitionChainLength());
			CHECK(ring.Machine().GetTransitionChainLength() <= StateMachineNode::c_MaxTransitionChain);
			CHECK(ring.Harness->GetInstance().GetTaskList().GetCount() <= ring.Definition->GetTaskCapacity());
			CHECK(ring.Harness->GetInstance().GetTaskList().GetRefusedCount() == 0);
			// A full chain freezes into a cached pose the next transition fades from: no source's share drops out at once.
			const std::vector<glm::mat4> model = ModelOf(*skeleton, ring.Harness->GetPose());
			ringStep = std::max(ringStep, MaxDifference(ringPrevious, model));
			ringPrevious = model;
		}
		CHECK(longest == StateMachineNode::c_MaxTransitionChain);
		CHECK(ringStep < jump * 0.1f);
		CHECK(ring.Harness->GetInstance().GetCachedPoses().GetRefusedCount() == 0);
	}

	TEST_CASE("Transitions from any state fire in every state but their target, after the state's own, and skip states with their own (Esoterica's order)")
	{
		const ClipSet clips;
		for (const bool globalFirst : { false, true })
		{
			CAPTURE(globalFirst);
			Json content = MachineContentJson("Idle",
				Array({ ClipStateJson("Idle", c_IdleHandle), ClipStateJson("Walk", c_WalkHandle), ClipStateJson("Jump", c_JumpHandle), ClipStateJson("Run", c_RunHandle) }),
				Array({ ParameterTransitionJson("IdleWalk", "Idle", "Walk", "Go", { { "Duration", 0.0 } }),
					ParameterTransitionJson("AnyJump", "", "Jump", "Jump", { { "Duration", 0.0 } }, "TriggerParameter"),
					// Run has a transition of its own to Jump: the one from any state does not fire there.
					ParameterTransitionJson("RunJump", "Run", "Jump", "Never", { { "Duration", 0.0 } }),
					ParameterTransitionJson("ToRun", "", "Run", "Sprint", { { "Duration", 0.0 } }) }),
				Json::parse(R"([{ "Name": "Go", "Type": "Bool" }, { "Name": "Jump", "Type": "Trigger" }, { "Name": "Never", "Type": "Bool" },
					{ "Name": "Sprint", "Type": "Bool" }])"),
				{ { "GlobalTransitionsFirst", globalFirst } });
			MachineRun run(content, clips);
			run.Harness->Update(c_Frame);
			// Both hold: the state's own transition wins, unless transitions from any state come first.
			run.Harness->SetBool("Go", true);
			run.Harness->SetBool("Jump", true);
			run.Harness->Update(c_Frame);
			CHECK(run.ActiveState() == (globalFirst ? "Jump" : "Walk"));
			CHECK(run.ParameterSet("Jump") == !globalFirst);
			run.Harness->SetBool("Go", false);
			run.Harness->Update(c_Frame);
			CHECK(run.ActiveState() == "Jump");
			// In its target a transition from any state does not fire (CanTransitionToSelf is off): the trigger waits.
			run.Harness->SetBool("Jump", true);
			run.Harness->Update(c_Frame);
			CHECK(run.ActiveState() == "Jump");
			CHECK(run.ParameterSet("Jump"));
			run.Harness->SetBool("Jump", false);

			run.Harness->SetBool("Sprint", true);
			run.Harness->Update(c_Frame);
			CHECK(run.ActiveState() == "Run");
			run.Harness->SetBool("Sprint", false);
			run.Harness->SetBool("Jump", true);
			for (int frame = 0; frame < 5; frame++)
				run.Harness->Update(c_Frame);
			// Version 1's order tests every transition from any state, also those the state has a transition of its own for.
			CHECK(run.ActiveState() == (globalFirst ? "Jump" : "Run"));
		}
	}

	TEST_CASE("A transition to the state it leaves restarts the state and fades in from a cached pose of what played; an instant one cuts")
	{
		const ClipSet clips;
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		for (const bool fromAnyState : { true, false })
		{
			// The cut's pose (the state at its start) measures the gap a fade must bridge, and the state's own motion after it
			// the steps any pose takes.
			std::vector<glm::mat4> cutPose;
			float cutMotion = 0.0f;
			for (const float duration : { 0.0f, 0.2f })
			{
				CAPTURE(fromAnyState);
				CAPTURE(duration);
				const Json again = fromAnyState
					? ParameterTransitionJson("Again", "", "Jump", "Jump", { { "Duration", duration }, { "CanTransitionToSelf", true } }, "TriggerParameter")
					: ParameterTransitionJson("Again", "Jump", "Jump", "Jump", { { "Duration", duration } }, "TriggerParameter");
				Json content = MachineContentJson("Jump", Array({ ClipStateJson("Jump", c_JumpHandle, Json::object(), { { "Loop", false } }) }), Array({ again }),
					BoolParameters({ "Jump" }, "Trigger"));
				// The same graph, never triggered: the pose the state would have had.
				MachineRun run(content, clips);
				MachineRun untouched(content, clips);
				for (MachineRun* each : { &run, &untouched })
				{
					each->Harness->Update(0.15f);
					each->Harness->Update(0.1f);
				}
				CHECK(run.Clip("JumpClip").GetCurrentTime() == doctest::Approx(0.5f));
				const uint32_t steadyTasks = run.Harness->GetInstance().GetTaskList().GetCount();
				run.Harness->SetBool("Jump", true);
				run.Harness->Update(0.1f);
				untouched.Harness->Update(0.1f);
				CHECK_FALSE(run.ParameterSet("Jump"));
				CHECK(run.ActiveState() == "Jump");
				// Restarted in the update: it played the update from its start.
				CHECK(run.Clip("JumpClip").GetCurrentTime() == doctest::Approx(0.2f));
				CHECK(run.Harness->GetInstance().GetTaskList().GetRefusedCount() == 0);
				if (duration == 0.0f)
				{
					cutPose = ModelOf(*skeleton, run.Harness->GetPose());
					// A cut: what the state recorded before it restarted is dropped, so the update holds one state's tasks.
					CHECK_FALSE(run.Machine().IsInTransition());
					CHECK(run.Harness->GetInstance().GetTaskList().GetCount() == steadyTasks);
					CHECK(run.Harness->GetInstance().GetCachedPoses().GetInUseCount() == 0);
					std::vector<glm::mat4> cutPrevious = cutPose;
					for (int frame = 0; frame < 15; frame++)
					{
						run.Harness->Update(0.02f);
						const std::vector<glm::mat4> model = ModelOf(*skeleton, run.Harness->GetPose());
						cutMotion = std::max(cutMotion, MaxDifference(cutPrevious, model));
						cutPrevious = model;
					}
					CHECK(run.Clip("JumpClip").GetCurrentTime() == doctest::Approx(0.8f));
					continue;
				}
				// A fade from the pose the state had: this update shows that pose, then the restarted state blends in.
				REQUIRE(run.Machine().IsInTransition());
				CHECK(run.Machine().GetActiveTransition()->IsSourceACachedPose());
				CHECK(run.Machine().GetActiveTransition()->GetTransitionDuration() == doctest::Approx(0.2f));
				CHECK(run.Harness->GetInstance().GetCachedPoses().GetInUseCount() == 1);
				std::vector<glm::mat4> previous = ModelOf(*skeleton, run.Harness->GetPose());
				CHECK(MaxDifference(previous, ModelOf(*skeleton, untouched.Harness->GetPose())) < 1.0e-5f);
				const float gap = MaxDifference(previous, cutPose);
				REQUIRE(gap > 0.05f);
				float largestStep = 0.0f;
				for (int frame = 0; frame < 15; frame++)
				{
					// The trigger again while it fades (from any state the playing transition fires again).
					if (frame == 4)
						run.Harness->SetBool("Jump", true);
					run.Harness->Update(0.02f);
					const std::vector<glm::mat4> model = ModelOf(*skeleton, run.Harness->GetPose());
					largestStep = std::max(largestStep, MaxDifference(previous, model));
					previous = model;
					CHECK(run.Harness->GetInstance().GetCachedPoses().GetInUseCount() <= StateMachineNode::c_MaxCachedPoses);
					CHECK(run.Machine().GetTransitionChainLength() <= 1);
				}
				CHECK(largestStep < cutMotion + 0.35f * gap);
				for (int frame = 0; frame < 15; frame++)
					run.Harness->Update(0.02f);
				CHECK_FALSE(run.Machine().IsInTransition());
				CHECK(run.Harness->GetInstance().GetCachedPoses().GetInUseCount() == 0);
				CHECK(run.Harness->GetInstance().GetCachedPoses().GetRefusedCount() == 0);
			}
		}
	}

	TEST_CASE("Transition markers in the source's clip allow, conditionally allow or block a transition")
	{
		using Event = EventClipSource::Event;
		// Walk: blocked until 0.4, conditionally allowed from 0.52 to 0.7, allowed from 0.82 (marker "Late"). The markers start
		// between updates: updates of 0.05 s add up to slightly more than 0.5 after ten of them.
		const ClipSet clips({ Event { "Marker", 0.0f, 0.4f, AnimationEventType::Transition, FootPhase::None, TransitionRule::BlockTransition },
			Event { "Marker", 0.52f, 0.18f, AnimationEventType::Transition, FootPhase::None, TransitionRule::ConditionallyAllowTransition },
			Event { "Late", 0.82f, 0.18f, AnimationEventType::Transition, FootPhase::None, TransitionRule::AllowTransition } });
		struct Case
		{
			const char* Rule;
			const char* RequiredID;
			float FiresAfter; // Seconds of Walk after which the transition has fired (the update reaching the marker)
		};
		for (const Case& test : { Case { "AnyAllowed", "", 0.55f }, Case { "FullyAllowed", "", 0.85f }, Case { "ConditionallyAllowed", "", 0.55f },
				 Case { "Blocked", "", 0.05f }, Case { "AnyAllowed", "Late", 0.85f } })
		{
			CAPTURE(test.Rule);
			CAPTURE(test.RequiredID);
			const Json condition = NodeJson("Markers", "TransitionEventCondition",
				{ { "Rule", test.Rule }, { "RequireRuleID", test.RequiredID }, { "LimitSearchToSourceState", true } });
			Json content = MachineContentJson("Walk", Array({ ClipStateJson("Walk", c_WalkHandle), ClipStateJson("Idle", c_IdleHandle) }),
				Array({ TransitionJson("Stop", "Walk", "Idle", { { "Duration", 0.2 } }, Array({ condition }), "Markers") }));
			MachineRun run(content, clips);
			float fired = -1.0f;
			for (int step = 1; step <= 20 && fired < 0.0f; step++)
			{
				run.Harness->Update(0.05f);
				if (run.ActiveState() == "Idle")
					fired = static_cast<float>(step) * 0.05f;
			}
			CHECK(fired == doctest::Approx(test.FiresAfter));
		}
	}

	TEST_CASE("States emit entry, execute, exit and timed events, which state event conditions read")
	{
		const ClipSet clips;
		const Json walkProperties = { { "EntryEvents", Array({ { { "EventID", "WalkIn" } } }) }, { "ExecuteEvents", Array({ { { "EventID", "Walking" } } }) },
			{ "ExitEvents", Array({ { { "EventID", "WalkOut" } } }) },
			{ "TimedElapsedEvents", Array({ { { "EventID", "Settled" }, { "Time", 0.25 }, { "Comparison", "GreaterThanEqual" } } }) },
			{ "TimedRemainingEvents", Array({ { { "EventID", "Ending" }, { "Time", 0.1 }, { "Comparison", "LessThanEqual" } } }) },
			{ "UseElapsedTimeForTimedEvents", true } };
		const Json condition = NodeJson("Settled", "StateEventCondition",
			{ { "Conditions", Array({ { { "EventID", "Settled" }, { "Type", "Timed" } } }) }, { "LimitSearchToSourceState", true } });
		Json content = MachineContentJson("Walk", Array({ ClipStateJson("Walk", c_WalkHandle, walkProperties), ClipStateJson("Idle", c_IdleHandle) }),
			Array({ TransitionJson("Stop", "Walk", "Idle", { { "Duration", 0.2 } }, Array({ condition }), "Settled") }));
		MachineRun run(content, clips);
		run.Harness->Update(0.1f);
		CHECK(run.CountGraphEvents("WalkIn", GraphEventType::Entry) == 1);
		CHECK(run.CountGraphEvents("Walking", GraphEventType::FullyInState) == 0);
		run.Harness->Update(0.1f);
		CHECK(run.CountGraphEvents("WalkIn", GraphEventType::Entry) == 0);
		CHECK(run.CountGraphEvents("Walking", GraphEventType::FullyInState) == 1);
		CHECK(run.CountGraphEvents("Settled", GraphEventType::Timed) == 0);
		CHECK(run.ActiveState() == "Walk");
		// At 0.3 s the timed event fires the transition: the state's events of the update become inactive, and it exits.
		run.Harness->Update(0.1f);
		CHECK(run.ActiveState() == "Idle");
		CHECK(run.CountGraphEvents("Settled", GraphEventType::Timed) == 1);
		CHECK(run.CountGraphEvents("Settled", GraphEventType::Timed, true) == 0);
		run.Harness->Update(0.1f);
		CHECK(run.CountGraphEvents("WalkOut", GraphEventType::Exit) == 1);
		CHECK(run.CountGraphEvents("Walking", GraphEventType::FullyInState) == 0);
	}

	TEST_CASE("ID and foot event conditions read the events the update sampled")
	{
		using Event = EventClipSource::Event;
		const ClipSet clips({ Event { "Step", 0.25f, 0.0f, AnimationEventType::ID }, Event { "LeftDown", 0.0f, 0.5f, AnimationEventType::Foot, FootPhase::LeftFootDown },
			Event { "RightDown", 0.5f, 0.5f, AnimationEventType::Foot, FootPhase::RightFootDown } });
		struct Case
		{
			Json Condition;
			float FiresAfter;
		};
		const Case cases[] = {
			{ NodeJson("When", "IDEventCondition", { { "Events", Array({ { { "EventID", "Step" } } }) } }), 0.3f },
			{ NodeJson("When", "IDEventCondition", { { "Events", Array({ { { "EventID", "Step" } }, { { "EventID", "Missing" } } }) }, { "Operator", "And" } }), -1.0f },
			{ NodeJson("When", "IDEventCondition", { { "Events", Array({ { { "EventID", "Step" } } }) }, { "Search", "GraphEvents" } }), -1.0f },
			{ NodeJson("When", "FootEventCondition", { { "Phase", "RightFootDown" } }), 0.6f },
			{ NodeJson("When", "FootEventCondition", { { "Phase", "LeftPhase" } }), 0.6f },
			{ NodeJson("When", "FootEventCondition", { { "Phase", "RightPhase" } }), 0.1f },
		};
		for (const Case& test : cases)
		{
			CAPTURE(test.Condition.dump());
			Json content = MachineContentJson("Walk", Array({ ClipStateJson("Walk", c_WalkHandle), ClipStateJson("Idle", c_IdleHandle) }),
				Array({ TransitionJson("Stop", "Walk", "Idle", { { "Duration", 0.2 } }, Array({ test.Condition }), "When") }));
			MachineRun run(content, clips);
			float fired = -1.0f;
			for (int step = 1; step <= 9 && fired < 0.0f; step++)
			{
				run.Harness->Update(0.1f);
				if (run.ActiveState() == "Idle")
					fired = static_cast<float>(step) * 0.1f;
			}
			CHECK(fired == doctest::Approx(test.FiresAfter));
		}
	}

	TEST_CASE("StateCompleted and Time conditions read the state the transition leaves")
	{
		const ClipSet clips;
		struct Case
		{
			Json Condition;
			Json Properties;
			float FiresAfter;
		};
		const Case cases[] = {
			// Jump lasts 0.5 s: with a 0.12 s transition it completes from 0.38 s, without one when it ends.
			{ NodeJson("When", "StateCompletedCondition"), { { "Duration", 0.12 } }, 0.4f },
			{ NodeJson("When", "StateCompletedCondition"), { { "Duration", 0.0 } }, 0.5f },
			{ NodeJson("When", "TimeCondition", { { "Type", "ElapsedTime" }, { "Operator", "GreaterThanEqual" }, { "Comparand", 0.18 } }), { { "Duration", 0.1 } }, 0.2f },
			{ NodeJson("When", "TimeCondition", { { "Type", "PercentageThroughState" }, { "Operator", "GreaterThan" }, { "Comparand", 0.55 } }), { { "Duration", 0.1 } }, 0.3f },
		};
		for (const Case& test : cases)
		{
			CAPTURE(test.Condition.dump());
			Json content = MachineContentJson("Jump", Array({ ClipStateJson("Jump", c_JumpHandle, Json::object(), { { "Loop", false } }), ClipStateJson("Idle", c_IdleHandle) }),
				Array({ TransitionJson("Land", "Jump", "Idle", test.Properties, Array({ test.Condition }), "When") }));
			MachineRun run(content, clips);
			float fired = -1.0f;
			for (int step = 1; step <= 12 && fired < 0.0f; step++)
			{
				run.Harness->Update(0.05f);
				if (run.ActiveState() == "Idle")
					fired = static_cast<float>(step) * 0.05f;
			}
			CHECK(fired == doctest::Approx(test.FiresAfter));
		}
		// A clip that matches the ground plays ahead whatever its Speed says, so the state's time goes on and it completes at its
		// end: a second at twice its speed.
		Json content = MachineContentJson("Step", Array({ ClipStateJson("Step", c_WalkHandle, Json::object(), { { "Loop", false }, { "Speed", -1.0 }, { "MatchGroundSpeed", 2.0 } }),
			ClipStateJson("Idle", c_IdleHandle) }), Array({ TransitionJson("End", "Step", "Idle", { { "Duration", 0.0 } }, Array({ NodeJson("When", "StateCompletedCondition") }), "When") }));
		const Ref<const AnimationGraphDefinition> definition = GraphTestHarness::Compile(content, GetCoreTestNodeRegistry());
		const std::vector<Ref<Asset>> steps(definition->GetResources().size(), CreateGaitClip());
		GraphTestHarness stepping(definition, CreateWalkerSkeleton(), steps);
		float completed = -1.0f;
		for (int step = 1; step <= 24 && completed < 0.0f; step++)
		{
			stepping.Update(0.05f);
			const auto* machine = static_cast<const StateMachineNode*>(stepping.GetInstance().GetNode(definition->FindNode("Machine")));
			REQUIRE(machine);
			if (machine->GetActiveState() == 1)
				completed = static_cast<float>(step) * 0.05f;
			else
				CHECK(machine->GetActiveStateNode()->GetNormalizedTime() == doctest::Approx(static_cast<double>(step) * 0.1).epsilon(0.01));
		}
		CHECK(completed == doctest::Approx(0.5f).epsilon(0.05));

		// A condition reading a state outside every state machine is refused.
		const std::string problem = GraphTestHarness::GetProblem(GraphContentJson(Array({ NodeJson("Pose", "ReferencePose"), NodeJson("Done", "StateCompletedCondition"),
			NodeJson("Sink", "Test.ValueSink") }), Array({ LinkJson("Pose", "Sink", "Input"), LinkJson("Done", "Sink", "Bool"), LinkJson("Sink", "$Result", "Pose") })),
			GetCoreTestNodeRegistry());
		CHECK(problem.find("StateMachine") != std::string::npos);
	}

	TEST_CASE("ParameterConditions test parameters as version 1 conditions do, with version 1's exit times")
	{
		const ClipSet clips;
		const Json conditions = NodeJson("When", "ParameterConditions",
			{ { "UseExitTime", true }, { "ExitTime", 0.45 },
				{ "Conditions", Array({ { { "Parameter", "Speed" }, { "Mode", "Greater" }, { "Threshold", 0.5 } }, { { "Parameter", "Go" }, { "Mode", "Set" } } }) } });
		Json content = MachineContentJson("Walk", Array({ ClipStateJson("Walk", c_WalkHandle), ClipStateJson("Idle", c_IdleHandle) }),
			Array({ TransitionJson("Stop", "Walk", "Idle", { { "Duration", 0.0 } }, Array({ conditions }), "When") }),
			Json::parse(R"([{ "Name": "Speed", "Type": "Float" }, { "Name": "Go", "Type": "Trigger" }])"));
		MachineRun run(content, clips);
		run.Harness->SetFloat("Speed", 1.0f);
		run.Harness->SetBool("Go", true);
		// Walk loops: the exit time is every loop's 0.45. Before it nothing fires; the parameters hold from the start.
		run.Harness->Update(0.3f);
		CHECK(run.ActiveState() == "Walk");
		run.Harness->SetFloat("Speed", 0.0f);
		run.Harness->Update(0.3f);
		CHECK(run.ActiveState() == "Walk");
		// The parameters hold again after 0.45 passed: the next loop's 0.45 (1.45 s).
		run.Harness->SetFloat("Speed", 1.0f);
		run.Harness->Update(0.3f);
		run.Harness->Update(0.3f);
		CHECK(run.ActiveState() == "Walk");
		CHECK(run.ParameterSet("Go"));
		run.Harness->Update(0.3f);
		CHECK(run.ActiveState() == "Idle");
		CHECK_FALSE(run.ParameterSet("Go"));
		// An instant transition ends in the update it fires in (as version 1's cut does).
		CHECK_FALSE(run.Machine().IsInTransition());
	}

	TEST_CASE("Root motion blends as the transition's mode says")
	{
		const ClipSet clips;
		struct Case
		{
			const char* Mode;
			float Expected; // The share of Walk's travel in the update halfway through
		};
		for (const Case& test : { Case { "Blend", 0.5f }, Case { "IgnoreSource", 0.0f }, Case { "IgnoreTarget", 1.0f }, Case { "Additive", 1.0f } })
		{
			CAPTURE(test.Mode);
			Json content = MachineContentJson("Walk", Array({ ClipStateJson("Walk", c_WalkHandle), ClipStateJson("Idle", c_IdleHandle) }),
				Array({ ParameterTransitionJson("Stop", "Walk", "Idle", "Stop", { { "Duration", 0.2 }, { "RootMotionBlend", test.Mode } }) }), BoolParameters({ "Stop" }));
			MachineRun run(content, clips);
			// The setup of the run's skeleton (a setup is for the skeleton object it was made from).
			const RootMotionSetup setup = RootMotionSetup::Create(run.Harness->GetInstance().GetSkeleton());
			run.Harness->GetInstance().SetRootMotion(&setup);
			run.Harness->Update(0.1f);
			const float walkStep = std::abs(run.Harness->Update(0.1f).RootMotionDelta.Translation.z);
			REQUIRE(walkStep > 0.05f);
			run.Harness->SetBool("Stop", true);
			run.Harness->Update(0.0f);
			REQUIRE(run.Machine().IsInTransition());
			const PoseNodeResult halfway = run.Harness->Update(0.1f);
			CHECK(run.Machine().GetActiveTransition()->GetBlendWeight() == doctest::Approx(0.5f));
			CHECK(std::abs(halfway.RootMotionDelta.Translation.z) == doctest::Approx(walkStep * test.Expected).epsilon(0.01));
		}
	}

	TEST_CASE("A start bone mask blends its joints to the target first")
	{
		const ClipSet clips;
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Json masks = Array({ { { "Name", "Elbow" }, { "Weights", Array({ { { "Joint", "Elbow" }, { "Weight", 1.0 } } }) } } });
		const Json transition = TransitionJson("Stop", "Walk", "Idle", { { "Duration", 1.0 }, { "BoneMaskBlendInTime", 0.5 } },
			Array({ NodeJson("Go", "BoolParameter", { { "Parameter", "Stop" } }), NodeJson("Mask", "Test.Mask", { { "Mask", "Elbow" } }) }), "Go",
			Array({ LinkJson("Mask", "$Result", "StartBoneMask") }));
		Json content = MachineContentJson("Walk", Array({ ClipStateJson("Walk", c_WalkHandle), ClipStateJson("Idle", c_IdleHandle) }), Array({ transition }),
			BoolParameters({ "Stop" }), Json::object(), masks);
		MachineRun run(content, clips, GetMaskTestRegistry());
		run.Harness->SetBool("Stop", true);
		run.Harness->Update(0.0f);
		REQUIRE(run.Machine().IsInTransition());
		const ClipNode& walk = run.Clip("WalkClip");
		const ClipNode& idle = run.Clip("IdleClip");
		auto sample = [&](const ClipNode& clip)
		{
			std::vector<JointPose> pose = skeleton->GetRestPose();
			clip.GetClip()->Sample(clip.GetClip()->Bind(*skeleton), clip.GetClipTime(), pose);
			return pose;
		};

		// A quarter through: the elbow is halfway to Idle, the shoulder (outside the mask) still Walk's.
		run.Harness->Update(0.25f);
		std::vector<JointPose> source = sample(walk);
		std::vector<JointPose> target = sample(idle);
		REQUIRE(glm::length(source[0].Translation - target[0].Translation) > 0.1f);
		CHECK(glm::length(run.Harness->GetPose()[0].Translation - source[0].Translation) < 1.0e-5f);
		const glm::quat halfElbow = glm::slerp(source[1].Rotation, target[1].Rotation, 0.5f);
		CHECK(std::abs(glm::dot(run.Harness->GetPose()[1].Rotation, halfElbow)) == doctest::Approx(1.0f).epsilon(1.0e-4));

		// Three quarters through: the elbow is Idle's, the mask has opened halfway to the shoulder.
		run.Harness->Update(0.5f);
		source = sample(walk);
		target = sample(idle);
		CHECK(std::abs(glm::dot(run.Harness->GetPose()[1].Rotation, target[1].Rotation)) == doctest::Approx(1.0f).epsilon(1.0e-4));
		const glm::vec3 halfShoulder = glm::mix(source[0].Translation, target[0].Translation, 0.5f);
		CHECK(glm::length(run.Harness->GetPose()[0].Translation - halfShoulder) < 1.0e-4f);
	}

	TEST_CASE("Forcing a state blends to it by name, restarts a state that plays, and refuses unknown states")
	{
		const ClipSet clips;
		Json content = MachineContentJson("Idle", Array({ ClipStateJson("Idle", c_IdleHandle), ClipStateJson("Walk", c_WalkHandle), ClipStateJson("Jump", c_JumpHandle) }),
			Json::array());
		MachineRun run(content, clips);
		GraphTestHarness& harness = *run.Harness;
		// Before the machine starts, a forced state is where it starts.
		CHECK(AnimationGraphStates::Request(harness.GetInstance(), "Walk", 0.3f));
		harness.Update(c_Frame);
		CHECK(run.ActiveState() == "Walk");
		CHECK_FALSE(run.Machine().IsInTransition());

		CHECK_FALSE(AnimationGraphStates::Request(harness.GetInstance(), "Swim", 0.3f));
		CHECK_FALSE(AnimationGraphStates::Request(harness.GetInstance(), "Jump", -1.0f));
		CHECK_FALSE(AnimationGraphStates::Request(harness.GetInstance(), "Jump", std::nanf("")));
		CHECK_FALSE(run.Machine().HasPendingRequest());

		CHECK(AnimationGraphStates::Request(harness.GetInstance(), "Jump", 0.2f));
		harness.Update(c_Frame);
		CHECK(run.ActiveState() == "Jump");
		REQUIRE(run.Machine().IsInTransition());
		CHECK(run.Machine().GetActiveTransition()->GetTransitionDuration() == doctest::Approx(0.2f));
		// Forced again into Idle halfway: the blend to Idle starts from the blend under way.
		harness.Update(0.1f);
		CHECK(AnimationGraphStates::Request(harness.GetInstance(), "Idle", 0.2f));
		harness.Update(c_Frame);
		CHECK(run.ActiveState() == "Idle");
		CHECK(run.Machine().GetTransitionChainLength() == 2);
		for (int frame = 0; frame < 30; frame++)
			harness.Update(c_Frame);
		CHECK_FALSE(run.Machine().IsInTransition());

		// A fade of 0 cuts; the playing state restarts.
		harness.Update(0.5f);
		CHECK(run.Clip("IdleClip").GetCurrentTime() > 0.2f);
		CHECK(AnimationGraphStates::Request(harness.GetInstance(), "Idle", 0.0f));
		harness.Update(0.0f);
		CHECK(run.ActiveState() == "Idle");
		CHECK_FALSE(run.Machine().IsInTransition());
		CHECK(run.Clip("IdleClip").GetCurrentTime() == doctest::Approx(0.0f));
		const std::optional<AnimationGraphStates::Info> current = AnimationGraphStates::GetCurrent(harness.GetInstance());
		REQUIRE(current);
		CHECK(current->State == "Idle");
		CHECK(current->NormalizedTime == doctest::Approx(0.0));
	}

	TEST_CASE("Upgraded version 1 controllers are graphs of one state machine that play their states and transitions")
	{
		AnimationControllerData data = CreateLocomotionControllerData(UUID(c_IdleHandle), UUID(c_WalkHandle), UUID(c_JumpHandle));
		data.States.push_back(AnimationState { "Rest", UUID::Null(), 1.0f, true, {} });
		AnimationTransition again;
		again.From = AnimationTransition::c_AnyState;
		again.To = 2;
		again.CanTransitionToSelf = true;
		again.Duration = 30.0f;
		again.Conditions = { AnimationCondition { 0, AnimationConditionMode::Greater, 100.0f } };
		data.Transitions.push_back(again);
		REQUIRE(AnimationController::Create(data));

		// Walk's events (by time) go to a clip setup of its clip: one ID track of an event per version 1 event.
		const std::vector<AnimationControllerUpgrade::StateClipSetup> setups = AnimationControllerUpgrade::PlanClipSetups(data);
		REQUIRE(setups.size() == 1);
		CHECK(setups[0].State == 1);
		CHECK(setups[0].Data.Clip == UUID(c_WalkHandle));
		CHECK(setups[0].Data.Loop);
		REQUIRE(setups[0].Data.Tracks.size() == 1);
		const AnimationEventTrack& track = setups[0].Data.Tracks[0];
		CHECK(track.Name == AnimationControllerUpgrade::c_EventTrackName);
		CHECK(track.Type == AnimationEventType::ID);
		CHECK(track.Kind == AnimationEventTrackKind::Immediate);
		REQUIRE(track.Events.size() == data.States[1].Events.size());
		for (size_t index = 0; index < track.Events.size(); index++)
		{
			CHECK(track.Events[index].ID == data.States[1].Events[index].Name);
			CHECK(track.Events[index].StartTime == data.States[1].Events[index].Time);
		}
		std::string error;
		CHECK_MESSAGE(AnimationClipSetup::Validate(setups[0].Data, &error), error);

		// Without the setup's handle Walk plays its bare clip and its events are dropped; with it, its Clip node plays the
		// setup. The long cross-fade is shortened, and the cross-fade into itself fades from a frozen pose.
		const AnimationControllerUpgrade::Result bare = AnimationControllerUpgrade::Upgrade(data, {});
		REQUIRE(bare.Notes.size() == 3);
		CHECK(bare.Notes[0].find("Walk") != std::string::npos);
		CHECK(bare.Notes[0].find("dropped") != std::string::npos);
		const AssetHandle setupHandle = UUID(0x5E7);
		const AnimationControllerUpgrade::Result upgrade = AnimationControllerUpgrade::Upgrade(data, std::span<const AssetHandle>(&setupHandle, 1));
		REQUIRE(upgrade.Notes.size() == 2);
		CHECK(upgrade.Notes[0].find("at most") != std::string::npos);
		CHECK(upgrade.Notes[1].find("frozen pose") != std::string::npos);
		const Json document = Json::parse(upgrade.Document);
		CHECK(Json::parse(bare.Document).dump().find(UUID(c_WalkHandle).ToString()) != std::string::npos);
		CHECK(document.dump().find(setupHandle.ToString()) != std::string::npos);
		CHECK(document.dump().find(UUID(c_WalkHandle).ToString()) == std::string::npos);
		const Ref<AnimationController> controller = AnimationController::FromJson(document, GetCoreTestNodeRegistry(), &error);
		REQUIRE_MESSAGE(controller, error);
		REQUIRE(controller->IsGraph());
		REQUIRE_MESSAGE(controller->GetGraph(), controller->GetGraphProblem());
		const AnimationGraphDefinition& definition = *controller->GetGraph();
		REQUIRE(definition.GetStateMachines().size() == 1);
		const AnimationStateMachineDefinition& machine = definition.GetStateMachines()[0];
		REQUIRE(machine.States.size() == 4);
		CHECK(machine.States[0].Name == "Idle");
		CHECK(machine.States[3].Name == "Rest");
		CHECK(definition.GetNode(machine.States[3].Results[0]).Descriptor->Name == "ReferencePose");
		CHECK(machine.EntryState == 0);
		REQUIRE(machine.Transitions.size() == 5);
		CHECK(machine.Transitions[2].From == -1);
		CHECK(machine.Transitions[2].Properties.GetFloat(StateMachineNode::c_DurationProperty) == doctest::Approx(0.1f));
		CHECK(machine.Transitions[4].Properties.GetFloat(StateMachineNode::c_DurationProperty) == doctest::Approx(StateMachineNode::c_MaxTransitionDuration));
		CHECK(definition.GetParameters().size() == 3);
		CHECK(definition.GetParameters()[1].Type == GraphParameterType::Bool);
		CHECK(definition.GetParameters()[1].Default.Bool);
		CHECK(definition.GetParameters()[2].Type == GraphParameterType::Trigger);
		// The document round-trips through the controller's serialized form.
		CHECK(AnimationController::FromJson(controller->Serialize(), GetCoreTestNodeRegistry(), &error));

		// It plays: Idle; Walk once Speed passes 0.5; Jump on the trigger while Grounded (consumed); Idle when Jump ends.
		std::vector<Ref<Asset>> resources;
		const Ref<AnimationClip> idle = CreateWaveClip(2.0f, 0.0f, "Idle");
		const Ref<AnimationClip> walk = CreateWaveClip(1.0f, 2.0f, "Walk");
		const Ref<AnimationClip> jump = CreateWaveClip(0.5f, 0.0f, "Jump");
		idle->Handle = UUID(c_IdleHandle);
		walk->Handle = UUID(c_WalkHandle);
		jump->Handle = UUID(c_JumpHandle);
		for (const AnimationGraphResource& resource : definition.GetResources())
		{
			Ref<Asset> found;
			for (const Ref<AnimationClip>& clip : { idle, walk, jump })
			{
				if (clip->Handle == resource.Handle)
					found = clip;
			}
			resources.push_back(found);
		}
		GraphTestHarness harness(controller->GetGraph(), CreateArmSkeleton(), resources);
		auto current = [&harness]() { return std::string(AnimationGraphStates::GetCurrent(harness.GetInstance()).value_or(AnimationGraphStates::Info {}).State); };
		harness.Update(0.1f);
		CHECK(current() == "Idle");
		harness.SetFloat("Speed", 1.0f);
		harness.Update(0.1f);
		CHECK(current() == "Walk");
		for (int frame = 0; frame < 10; frame++)
			harness.Update(0.05f);
		harness.SetBool("Jump", true);
		harness.Update(0.05f);
		CHECK(current() == "Jump");
		CHECK_FALSE(harness.GetInstance().GetParameters()[2].Bool);
		for (int frame = 0; frame < 8; frame++)
			harness.Update(0.05f);
		CHECK(current() == "Jump");
		harness.Update(0.1f);
		CHECK(current() == "Idle");
	}

	TEST_CASE("A transition back to a state that fades out blends back from its share and keeps the state's time")
	{
		const ClipSet clips;
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const float jump = MaxDifference(ModelOf(*skeleton, GetFixedPose(0)), ModelOf(*skeleton, GetFixedPose(1)));
		REQUIRE(jump > 0.5f);
		{
			Json content = MachineContentJson("A", Array({ FixedStateJson("A", 0), FixedStateJson("B", 1) }),
				Array({ ParameterTransitionJson("AB", "A", "B", "ToB", { { "Duration", 0.4 } }), ParameterTransitionJson("BA", "B", "A", "ToA", { { "Duration", 0.4 } }) }),
				BoolParameters({ "ToB", "ToA" }));
			MachineRun run(content, clips);
			run.Harness->Update(c_Frame);
			run.Harness->SetBool("ToB", true);
			std::vector<glm::mat4> previous = ModelOf(*skeleton, run.Harness->GetPose());
			float largestStep = 0.0f;
			for (int frame = 0; frame < 60; frame++)
			{
				float shareOfB = 0.0f;
				if (frame == 12)
				{
					// Halfway to B, back to A, which fades out: the blend turns at once (Esoterica waits for the fade to end).
					REQUIRE(run.Machine().IsInTransition());
					shareOfB = run.Machine().GetActiveTransition()->GetBlendWeight();
					REQUIRE(shareOfB > 0.3f);
					REQUIRE(shareOfB < 0.7f);
					run.Harness->SetBool("ToB", false);
					run.Harness->SetBool("ToA", true);
				}
				run.Harness->Update(c_Frame);
				if (frame == 12)
				{
					CHECK(run.ActiveState() == "A");
					REQUIRE(run.Machine().IsInTransition());
					CHECK(run.Machine().GetTransitionChainLength() == 1);
					// A's share when the reversal fired (B's grew in the update first) is where the blend back starts.
					CHECK(run.Machine().GetActiveTransition()->GetBlendWeight() == doctest::Approx(1.0f - (shareOfB + c_Frame / 0.4f)).epsilon(1.0e-3));
					run.Harness->SetBool("ToA", false);
				}
				const std::vector<glm::mat4> model = ModelOf(*skeleton, run.Harness->GetPose());
				largestStep = std::max(largestStep, MaxDifference(previous, model));
				previous = model;
			}
			CHECK(run.ActiveState() == "A");
			CHECK_FALSE(run.Machine().IsInTransition());
			CHECK(largestStep < jump * 0.1f);
		}
		{
			Json content = MachineContentJson("Idle", Array({ ClipStateJson("Idle", c_IdleHandle), ClipStateJson("Walk", c_WalkHandle) }),
				Array({ ParameterTransitionJson("Go", "Idle", "Walk", "Go", { { "Duration", 0.4 } }),
					ParameterTransitionJson("Stop", "Walk", "Idle", "Stop", { { "Duration", 0.4 } }) }),
				BoolParameters({ "Go", "Stop" }));
			MachineRun run(content, clips);
			run.Harness->Update(0.5f);
			run.Harness->SetBool("Go", true);
			run.Harness->Update(0.1f);
			run.Harness->Update(0.1f);
			REQUIRE(run.ActiveState() == "Walk");
			const float idleTime = run.Clip("IdleClip").GetCurrentTime();
			run.Harness->SetBool("Go", false);
			run.Harness->SetBool("Stop", true);
			run.Harness->Update(0.1f);
			CHECK(run.ActiveState() == "Idle");
			REQUIRE(run.Machine().IsInTransition());
			// Idle played on while it faded out and goes on from there; it entered again, so its elapsed time restarted.
			CHECK(run.Clip("IdleClip").GetCurrentTime() == doctest::Approx(idleTime + 0.05f));
			run.Harness->SetBool("Stop", false);
			run.Harness->Update(0.1f);
			CHECK(run.Clip("IdleClip").GetCurrentTime() == doctest::Approx(idleTime + 0.1f));
			CHECK(run.Machine().GetActiveStateNode()->GetElapsedTime() == doctest::Approx(0.1f));
			for (int step = 0; step < 4; step++)
				run.Harness->Update(0.1f);
			CHECK(run.ActiveState() == "Idle");
			CHECK_FALSE(run.Machine().IsInTransition());
		}
	}

	TEST_CASE("A transition back to a state in the middle of a chain of interruptions closes the chain around it")
	{
		const ClipSet clips;
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const float jump = MaxDifference(ModelOf(*skeleton, GetFixedPose(0)), ModelOf(*skeleton, GetFixedPose(1)));
		Json content = MachineContentJson("A", Array({ FixedStateJson("A", 0), FixedStateJson("B", 1), FixedStateJson("C", 0) }),
			Array({ ParameterTransitionJson("AB", "A", "B", "ToB", { { "Duration", 0.4 } }), ParameterTransitionJson("BC", "B", "C", "ToC", { { "Duration", 0.4 } }),
				ParameterTransitionJson("CB", "C", "B", "Back", { { "Duration", 0.4 } }) }),
			BoolParameters({ "ToB", "ToC", "Back" }));
		MachineRun run(content, clips);
		run.Harness->Update(c_Frame);
		run.Harness->SetBool("ToB", true);
		std::vector<glm::mat4> previous = ModelOf(*skeleton, run.Harness->GetPose());
		float largestStep = 0.0f;
		for (int frame = 0; frame < 80; frame++)
		{
			if (frame == 10)
				run.Harness->SetBool("ToC", true);
			if (frame == 16)
			{
				// A blends to B, which blends to C: back to B, the target of the interrupted transition.
				REQUIRE(run.Machine().GetTransitionChainLength() == 2);
				run.Harness->SetBool("ToC", false);
				run.Harness->SetBool("Back", true);
			}
			run.Harness->Update(c_Frame);
			if (frame == 16)
			{
				CHECK(run.ActiveState() == "B");
				// A to B ended: B to C blends from A now, and the blend back to B from that.
				REQUIRE(run.Machine().GetTransitionChainLength() == 2);
				const StateMachineTransition* source = run.Machine().GetActiveTransition()->GetSourceTransition();
				REQUIRE(source);
				CHECK(source->GetTarget()->GetName() == "C");
				CHECK(source->GetSource() == &run.Machine().GetState(0));
				run.Harness->SetBool("Back", false);
			}
			const std::vector<glm::mat4> model = ModelOf(*skeleton, run.Harness->GetPose());
			largestStep = std::max(largestStep, MaxDifference(previous, model));
			previous = model;
		}
		CHECK(run.ActiveState() == "B");
		CHECK_FALSE(run.Machine().IsInTransition());
		CHECK(largestStep < jump * 0.1f);
	}

	TEST_CASE("Forcing a state that fades out blends back to it; forcing the active state restarts it")
	{
		const ClipSet clips;
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const float jump = MaxDifference(ModelOf(*skeleton, GetFixedPose(0)), ModelOf(*skeleton, GetFixedPose(1)));
		MachineRun run(MachineContentJson("A", Array({ FixedStateJson("A", 0), FixedStateJson("B", 1) }), Json::array()), clips);
		GraphTestHarness& harness = *run.Harness;
		harness.Update(c_Frame);
		REQUIRE(AnimationGraphStates::Request(harness.GetInstance(), "B", 0.4f));
		std::vector<glm::mat4> previous = ModelOf(*skeleton, harness.GetPose());
		float largestStep = 0.0f;
		for (int frame = 0; frame < 60; frame++)
		{
			// A cross-fade back to A while A fades out (a game's CrossFade("Idle") during Idle to Attack).
			if (frame == 12)
				REQUIRE(AnimationGraphStates::Request(harness.GetInstance(), "A", 0.4f));
			harness.Update(c_Frame);
			if (frame == 12)
			{
				CHECK(run.ActiveState() == "A");
				REQUIRE(run.Machine().IsInTransition());
				CHECK(run.Machine().GetTransitionChainLength() == 1);
				CHECK(run.Machine().GetActiveTransition()->GetTransitionDuration() == doctest::Approx(0.4f));
			}
			const std::vector<glm::mat4> model = ModelOf(*skeleton, harness.GetPose());
			largestStep = std::max(largestStep, MaxDifference(previous, model));
			previous = model;
		}
		CHECK(run.ActiveState() == "A");
		CHECK_FALSE(run.Machine().IsInTransition());
		CHECK(largestStep < jump * 0.1f);

		// The active state forced with a fade restarts and fades in from a cached pose of what played; until the next
		// update the request is what the state queries answer.
		REQUIRE(AnimationGraphStates::Request(harness.GetInstance(), "B", 0.0f));
		harness.Update(c_Frame);
		CHECK(run.ActiveState() == "B");
		REQUIRE(AnimationGraphStates::Request(harness.GetInstance(), "B", 0.4f));
		const std::optional<AnimationGraphStates::Info> pending = AnimationGraphStates::GetCurrent(harness.GetInstance());
		REQUIRE(pending);
		CHECK(pending->State == "B");
		CHECK(pending->IsInTransition);
		CHECK(pending->NormalizedTime == 0.0);
		harness.Update(c_Frame);
		CHECK(run.ActiveState() == "B");
		REQUIRE(run.Machine().IsInTransition());
		CHECK(run.Machine().GetActiveTransition()->IsSourceACachedPose());
		CHECK(run.Machine().GetActiveTransition()->GetTransitionDuration() == doctest::Approx(0.4f));
		CHECK(harness.GetInstance().GetCachedPoses().GetInUseCount() == 1);
		for (int frame = 0; frame < 30; frame++)
			harness.Update(c_Frame);
		CHECK_FALSE(run.Machine().IsInTransition());
		CHECK(harness.GetInstance().GetCachedPoses().GetInUseCount() == 0);
	}

	TEST_CASE("An upgraded version 1 controller plays as AnimatorInstance does: states, fades, reversals, triggers and exit times")
	{
		const AnimationControllerData data = CreateLocomotionControllerData(UUID(c_IdleHandle), UUID(c_WalkHandle), UUID(c_JumpHandle));
		const Ref<AnimationClip> idle = CreateWaveClip(2.0f, 0.0f, "Idle");
		const Ref<AnimationClip> walk = CreateWaveClip(1.0f, 2.0f, "Walk");
		const Ref<AnimationClip> jumpClip = CreateWaveClip(0.5f, 0.0f, "Jump");
		idle->Handle = UUID(c_IdleHandle);
		walk->Handle = UUID(c_WalkHandle);
		jumpClip->Handle = UUID(c_JumpHandle);
		TestAnimatorAssets assets(CreateArmSkeleton(), CreateController(data), { idle, walk, jumpClip });
		AnimatorInstance animator;
		const AnimatorSettings settings;
		std::vector<AnimatorFiredEvent> fired;
		animator.Start();

		const AnimationControllerUpgrade::Result upgrade = AnimationControllerUpgrade::Upgrade(data, {});
		std::string error;
		const Ref<AnimationController> controller = AnimationController::FromJson(Json::parse(upgrade.Document), GetCoreTestNodeRegistry(), &error);
		REQUIRE_MESSAGE(controller, error);
		REQUIRE_MESSAGE(controller->GetGraph(), controller->GetGraphProblem());
		std::vector<Ref<Asset>> resources;
		for (const AnimationGraphResource& resource : controller->GetGraph()->GetResources())
		{
			Ref<Asset> found;
			for (const Ref<AnimationClip>& clip : { idle, walk, jumpClip })
			{
				if (clip->Handle == resource.Handle)
					found = clip;
			}
			resources.push_back(found);
		}
		GraphTestHarness harness(controller->GetGraph(), CreateArmSkeleton(), resources);

		// Speed crosses 0.5 during fades (Walk back to Idle while Idle fades to Walk, and back again), Jump fires from Walk
		// and during a fade and lands by its exit time. Updates of 0.03 s end no fade or clip exactly on an update.
		constexpr float c_Step = 0.03f;
		for (int frame = 0; frame < 140; frame++)
		{
			CAPTURE(frame);
			float speed = -1.0f;
			if (frame == 10 || frame == 15)
				speed = 1.0f;
			else if (frame == 13 || frame == 90)
				speed = 0.0f;
			if (speed >= 0.0f)
			{
				CHECK(animator.SetFloat(assets.Get(), "Speed", speed));
				harness.SetFloat("Speed", speed);
			}
			if (frame == 40 || frame == 92)
			{
				CHECK(animator.SetTrigger(assets.Get(), "Jump", true));
				harness.SetBool("Jump", true);
			}
			fired.clear();
			REQUIRE(animator.Advance(c_Step, assets.Get(), settings, fired));
			harness.Update(c_Step);

			const std::optional<AnimationGraphStates::Info> graph = AnimationGraphStates::GetCurrent(harness.GetInstance());
			REQUIRE(graph);
			const std::string& state = data.States[animator.GetCurrentState()].Name;
			CHECK(graph->State == state);
			CHECK(graph->IsInTransition == animator.IsInTransition());
			// States entered afresh keep version 1's times (a state entered again while it fades out keeps its time in the
			// graph, where version 1 fades in a second copy from its start).
			if (frame < 13 || state == "Jump")
				CHECK(graph->NormalizedTime == doctest::Approx(animator.GetNormalizedTime()).epsilon(1.0e-4));
		}
	}

	TEST_CASE("In a layer, states set the layer's weights and mask, off states silence it, and transitions blend them")
	{
		const ClipSet clips;
		const Json masks = Array({ { { "Name", "Elbow" }, { "Weights", Array({ { { "Joint", "Elbow" }, { "Weight", 1.0 } } }) } } });
		const Json off = ClipStateJson("Off", c_IdleHandle, { { "IsOffState", true } });
		const Json wave = ClipStateJson("Wave", c_WalkHandle, Json::object(), Json::object(),
			Array({ NodeJson("Weight", "FloatParameter", { { "Parameter", "Weight" } }), NodeJson("RootWeight", "FloatParameter", { { "Parameter", "RootWeight" } }),
				NodeJson("Mask", "Test.Mask", { { "Mask", "Elbow" } }) }),
			Array({ LinkJson("Weight", "$Result", "LayerWeight"), LinkJson("RootWeight", "$Result", "LayerRootMotionWeight"), LinkJson("Mask", "$Result", "LayerBoneMask") }));
		const Json full = ClipStateJson("Full", c_RunHandle);
		const Json machine = { { "Id", "Machine" }, { "Type", "StateMachine" }, { "Properties", Json::object() },
			{ "StateMachine",
				{ { "EntryState", "Off" }, { "States", Array({ off, wave, full }) },
					{ "Transitions",
						Array({ ParameterTransitionJson("OffWave", "Off", "Wave", "ToWave", { { "Duration", 1.0 } }),
							ParameterTransitionJson("WaveOff", "Wave", "Off", "ToOff", { { "Duration", 1.0 } }),
							ParameterTransitionJson("WaveFull", "Wave", "Full", "ToFull", { { "Duration", 1.0 } }) }) } } } };
		const Json parameters = Json::parse(R"([{ "Name": "ToWave", "Type": "Bool" }, { "Name": "ToOff", "Type": "Bool" }, { "Name": "ToFull", "Type": "Bool" },
			{ "Name": "Weight", "Type": "Float", "Default": 0.6 }, { "Name": "RootWeight", "Type": "Float", "Default": 0.3 }])");
		const Json content = GraphContentJson(Array({ machine, NodeJson("Layer", "Test.LayerProbe") }),
			Array({ LinkJson("Machine", "Layer", "Input"), LinkJson("Layer", "$Result", "Pose") }), parameters, masks);
		MachineRun run(content, clips, GetMaskTestRegistry());
		const GraphNode* probeNode = run.Harness->GetInstance().GetNode(run.Definition->FindNode("Layer"));
		REQUIRE(probeNode);
		const TestLayerProbeNode& probe = *static_cast<const TestLayerProbeNode*>(probeNode);
		auto expect = [&](float weight, float rootWeight, float shoulder, float elbow)
		{
			const GraphLayerContext& layer = probe.GetLayer();
			CHECK(layer.LayerWeight == doctest::Approx(weight));
			CHECK(layer.RootMotionLayerWeight == doctest::Approx(rootWeight));
			const BoneMaskWeights weights(layer.LayerMaskTaskList, &run.Harness->GetInstance().GetBinding());
			REQUIRE(weights.IsValid());
			CHECK(weights.GetWeight(0) == doctest::Approx(shoulder));
			CHECK(weights.GetWeight(1) == doctest::Approx(elbow));
		};
		// Starts the transition on `parameter` and goes halfway through it.
		auto halfway = [&](const char* parameter)
		{
			run.Harness->SetBool(parameter, true);
			run.Harness->Update(0.0f);
			REQUIRE(run.Machine().IsInTransition());
			run.Harness->SetBool(parameter, false);
			run.Harness->Update(0.5f);
		};

		// The off state: the layer weighs nothing (its pose is not read), whatever its mask says.
		run.Harness->Update(c_Frame);
		expect(0.0f, 0.0f, 1.0f, 1.0f);
		// From an off state the target's mask holds the whole way while the weights rise.
		halfway("ToWave");
		expect(0.3f, 0.15f, 0.0f, 1.0f);
		run.Harness->Update(0.6f);
		REQUIRE_FALSE(run.Machine().IsInTransition());
		expect(0.6f, 0.3f, 0.0f, 1.0f);
		// Towards an off state the source's mask holds while the weights fall.
		halfway("ToOff");
		expect(0.3f, 0.15f, 0.0f, 1.0f);
		run.Harness->Update(0.6f);
		REQUIRE_FALSE(run.Machine().IsInTransition());
		expect(0.0f, 0.0f, 1.0f, 1.0f);
		// To a state without a mask the mask opens towards every joint.
		run.Harness->SetBool("ToWave", true);
		run.Harness->Update(0.0f);
		run.Harness->SetBool("ToWave", false);
		run.Harness->Update(1.0f);
		REQUIRE_FALSE(run.Machine().IsInTransition());
		halfway("ToFull");
		expect(0.8f, 0.65f, 0.5f, 1.0f);
	}

	TEST_CASE("ClampDuration keeps a transition within what is left of its source, in seconds also when synchronized")
	{
		const ClipSet clips;
		for (const bool clamp : { false, true })
		{
			CAPTURE(clamp);
			Json content = MachineContentJson("Walk", Array({ ClipStateJson("Walk", c_WalkHandle), ClipStateJson("Idle", c_IdleHandle) }),
				Array({ ParameterTransitionJson("Stop", "Walk", "Idle", "Stop", { { "Duration", 0.5 }, { "ClampDuration", clamp } }) }), BoolParameters({ "Stop" }));
			MachineRun run(content, clips);
			for (int step = 0; step < 3; step++)
				run.Harness->Update(0.3f);
			run.Harness->SetBool("Stop", true);
			run.Harness->Update(0.0f);
			REQUIRE(run.Machine().IsInTransition());
			// Walk (1 s) is 0.9 through: 0.1 s of it are left.
			CHECK(run.Machine().GetActiveTransition()->GetTransitionDuration() == doctest::Approx(clamp ? 0.1f : 0.5f));
		}

		// Synchronized, the sync time an update covers counts in seconds of the blend. Run (1.2 s) 0.9 through leaves 0.12 s,
		// and an update of 0.05 s moves the transition 0.05 / 0.12 of the way (Esoterica divides the fraction of the track by
		// the duration, 0.05 / 1.2 / 0.12, which takes 1.2 times as long).
		Json content = MachineContentJson("Run", Array({ ClipStateJson("Run", c_RunHandle), ClipStateJson("Walk", c_WalkHandle) }),
			Array({ ParameterTransitionJson("Slow", "Run", "Walk", "Slow", { { "Duration", 0.4 }, { "ClampDuration", true }, { "TimeMatch", "Synchronized" } }) }),
			BoolParameters({ "Slow" }));
		MachineRun run(content, clips);
		for (int step = 0; step < 3; step++)
			run.Harness->Update(0.36f);
		REQUIRE(run.Clip("RunClip").GetCurrentTime() == doctest::Approx(0.9f));
		run.Harness->SetBool("Slow", true);
		run.Harness->Update(0.0f);
		REQUIRE(run.Machine().IsInTransition());
		CHECK(run.Machine().GetActiveTransition()->GetTransitionDuration() == doctest::Approx(0.12f).epsilon(1.0e-3));
		run.Harness->Update(0.05f);
		CHECK(run.Machine().GetActiveTransition()->GetProgress() == doctest::Approx(0.05f / 0.12f).epsilon(1.0e-3));
	}

	TEST_CASE("Duration and time offset overrides and the target sync id are read when the transition starts")
	{
		const ClipSet clips;
		struct DurationCase
		{
			float Fade;
			float Expected;
		};
		for (const DurationCase& test : { DurationCase { 0.6f, 0.6f }, DurationCase { 50.0f, 10.0f } })
		{
			CAPTURE(test.Fade);
			const Json transition = TransitionJson("Stop", "Walk", "Idle", { { "Duration", 0.2 } },
				Array({ NodeJson("Go", "BoolParameter", { { "Parameter", "Stop" } }), NodeJson("Fade", "FloatParameter", { { "Parameter", "Fade" } }) }), "Go",
				Array({ LinkJson("Fade", "$Result", "DurationOverride") }));
			const Json parameters = Json::parse(R"([{ "Name": "Stop", "Type": "Bool" }, { "Name": "Fade", "Type": "Float" }])");
			MachineRun run(MachineContentJson("Walk", Array({ ClipStateJson("Walk", c_WalkHandle), ClipStateJson("Idle", c_IdleHandle) }), Array({ transition }), parameters),
				clips);
			run.Harness->SetFloat("Fade", test.Fade);
			run.Harness->SetBool("Stop", true);
			run.Harness->Update(c_Frame);
			REQUIRE(run.Machine().IsInTransition());
			// The longest transition takes c_MaxTransitionDuration.
			CHECK(run.Machine().GetActiveTransition()->GetTransitionDuration() == doctest::Approx(test.Expected));
		}

		struct StartCase
		{
			const char* Match;
			const char* Foot;
			float Offset;
			float Expected; // Run's time (fraction), started when Walk is at 0.6 (RightDown, 20% through)
		};
		// Run's markers: RightDown at 0, LeftDown at 0.5.
		const StartCase cases[] = {
			{ "OffsetTimeInSeconds", "", 0.3f, 0.25f },                       // The override's seconds
			{ "None", "", 1.5f, 0.75f },                                      // The override's sync events
			{ "MatchSyncEventID", "LeftDown", 0.0f, 0.5f },                   // TargetSyncID's event, not the source's RightDown
			{ "MatchClosestSyncEventIDAndPercentage", "LeftDown", 0.0f, 0.6f },
		};
		for (const StartCase& test : cases)
		{
			CAPTURE(test.Match);
			CAPTURE(test.Foot);
			Json nodes = Array({ NodeJson("Go", "BoolParameter", { { "Parameter", "Run" } }), NodeJson("Offset", "FloatParameter", { { "Parameter", "Offset" } }) });
			Json links = Array({ LinkJson("Offset", "$Result", "TimeOffsetOverride") });
			if (*test.Foot)
			{
				nodes.push_back(NodeJson("Foot", "IDParameter", { { "Parameter", "Foot" } }));
				links.push_back(LinkJson("Foot", "$Result", "TargetSyncID"));
			}
			const Json transition = TransitionJson("ToRun", "Walk", "Run", { { "Duration", 0.3 }, { "TimeMatch", test.Match }, { "TimeOffset", 0.0 } }, nodes, "Go", links);
			const Json parameters = Json::parse(R"([{ "Name": "Run", "Type": "Bool" }, { "Name": "Offset", "Type": "Float" }, { "Name": "Foot", "Type": "ID" }])");
			MachineRun run(MachineContentJson("Walk", Array({ ClipStateJson("Walk", c_WalkHandle), ClipStateJson("Run", c_RunHandle) }), Array({ transition }), parameters),
				clips);
			run.Harness->Update(0.3f);
			run.Harness->SetFloat("Offset", test.Offset);
			if (*test.Foot)
				run.Harness->SetID("Foot", test.Foot);
			run.Harness->SetBool("Run", true);
			run.Harness->Update(0.3f);
			REQUIRE(run.Machine().IsInTransition());
			CHECK(run.Clip("WalkClip").GetCurrentTime() == doctest::Approx(0.6f));
			CHECK(run.Clip("RunClip").GetCurrentTime() == doctest::Approx(test.Expected).epsilon(1.0e-4));
		}
	}
}

TEST_SUITE("Animation.Graph.StateMachine")
{
	TEST_CASE("An instant transition and a cut drop the tasks and probes the state they leave recorded in the update")
	{
		const ClipSet clips;
		// Every state plays the rest pose through a probe node (a task and a probe per update).
		auto probeState = [](const std::string& id)
		{
			return Json { { "Id", id }, { "Name", id },
				{ "Graph", FlowGraphJson(Array({ NodeJson(id + "Rest", "ReferencePose"), NodeJson(id + "Probe", "Test.Probe", { { "MaxDistance", 2.0 } }) }),
					Array({ LinkJson(id + "Rest", id + "Probe", "Input"), LinkJson(id + "Probe", "$Result", "Pose") })) } };
		};
		const Json content = MachineContentJson("A", Array({ probeState("A"), probeState("B") }),
			Array({ ParameterTransitionJson("AB", "A", "B", "Go", { { "Duration", 0.0 } }),
				ParameterTransitionJson("Again", "B", "B", "Again", { { "Duration", 0.0 } }, "TriggerParameter") }),
			Json::parse(R"([{ "Name": "Go", "Type": "Bool" }, { "Name": "Again", "Type": "Trigger" }])"));
		MachineRun run(content, clips, GetTestNodeRegistry());
		AnimationGraphInstance& instance = run.Harness->GetInstance();
		run.Harness->Update(c_Frame);
		const uint32_t steadyTasks = instance.GetTaskList().GetCount();
		REQUIRE(instance.GetProbeRequests().size() == 1);

		run.Harness->SetBool("Go", true);
		run.Harness->Update(c_Frame);
		CHECK(run.ActiveState() == "B");
		CHECK(instance.GetTaskList().GetCount() == steadyTasks);
		CHECK(instance.GetProbeRequests().size() == 1);
		CHECK(instance.GetProbeRequests()[0].Node == run.Definition->FindNode("BProbe"));

		run.Harness->SetBool("Again", true);
		run.Harness->Update(c_Frame);
		CHECK(run.ActiveState() == "B");
		CHECK_FALSE(run.ParameterSet("Again"));
		CHECK(instance.GetTaskList().GetCount() == steadyTasks);
		CHECK(instance.GetTaskList().GetRefusedCount() == 0);
		CHECK(instance.GetProbeRequests().size() == 1);
		CHECK(instance.GetProbes().GetRefusedCount() == 0);
	}

	TEST_CASE("A transition consumes only the triggers that read true when it fired")
	{
		const ClipSet clips;
		// Attack or Dodge: the Or stops at Attack, so a Dodge set in the same update stays for whoever reads it next.
		Json anyNode = NodeJson("Any", "Or");
		anyNode["DynamicInputs"] = 2;
		const Json attack = TransitionJson("Attack", "Idle", "Walk", { { "Duration", 0.0 } },
			Array({ NodeJson("ReadAttack", "TriggerParameter", { { "Parameter", "Attack" } }), NodeJson("ReadDodge", "TriggerParameter", { { "Parameter", "Dodge" } }),
				anyNode }),
			"Any", Array({ LinkJson("ReadAttack", "Any", "Input0"), LinkJson("ReadDodge", "Any", "Input1") }));
		const Json content = MachineContentJson("Idle", Array({ ClipStateJson("Idle", c_IdleHandle), ClipStateJson("Walk", c_WalkHandle) }), Array({ attack }),
			BoolParameters({ "Attack", "Dodge" }, "Trigger"));
		MachineRun run(content, clips);
		run.Harness->Update(c_Frame);
		run.Harness->SetBool("Attack", true);
		run.Harness->SetBool("Dodge", true);
		run.Harness->Update(c_Frame);
		CHECK(run.ActiveState() == "Walk");
		CHECK_FALSE(run.ParameterSet("Attack"));
		CHECK(run.ParameterSet("Dodge"));
	}

	TEST_CASE("A synchronized transition out of an off state moves its target at the target's own pace")
	{
		const ClipSet clips;
		Json off = FixedStateJson("Off", 0);
		off["Properties"] = { { "IsOffState", true } };
		const Json content = MachineContentJson("Off", Array({ off, ClipStateJson("Walk", c_WalkHandle) }),
			Array({ ParameterTransitionJson("On", "Off", "Walk", "Go", { { "Duration", 0.5 }, { "TimeMatch", "Synchronized" } }) }), BoolParameters({ "Go" }));
		MachineRun run(content, clips);
		run.Harness->Update(c_Frame);
		run.Harness->SetBool("Go", true);
		constexpr float c_Step = 0.03f;
		run.Harness->Update(c_Step);
		REQUIRE(run.Machine().IsInTransition());
		for (int frame = 0; frame < 10; frame++)
			run.Harness->Update(c_Step);
		// Walk lasts 1 s: 11 updates of 0.03 s (an off state has no time of its own to keep it in step with).
		CHECK(run.Clip("WalkClip").GetCurrentTime() == doctest::Approx(0.33f).epsilon(1.0e-3));
	}

	TEST_CASE("Forcing a state by name refuses ambiguous names unless qualified, and machines that do not run; a machine that stops drops its request")
	{
		const ClipSet clips;
		// The root machine's Deep state plays a nested machine; both machines have a state named Idle.
		Json nestedIdle = ClipStateJson("NestedIdle", c_JumpHandle);
		nestedIdle["Name"] = "Idle";
		const Json nested = { { "Id", "Nested" }, { "Type", "StateMachine" },
			{ "StateMachine", { { "EntryState", "Stand" }, { "States", Array({ ClipStateJson("Stand", c_IdleHandle), nestedIdle, ClipStateJson("Stride", c_WalkHandle) }) },
				{ "Transitions", Json::array() } } } };
		const Json deep = { { "Id", "Deep" }, { "Name", "Deep" }, { "Graph", FlowGraphJson(Array({ nested }), Array({ LinkJson("Nested", "$Result", "Pose") })) } };
		const Json content = MachineContentJson("Deep", Array({ deep, ClipStateJson("Idle", c_IdleHandle) }),
			Array({ ParameterTransitionJson("Out", "Deep", "Idle", "Out", { { "Duration", 0.2 } }), ParameterTransitionJson("In", "Idle", "Deep", "In", { { "Duration", 0.0 } }) }),
			BoolParameters({ "Out", "In" }));
		MachineRun run(content, clips);
		AnimationGraphInstance& instance = run.Harness->GetInstance();
		auto nestedMachine = [&]() -> StateMachineNode& { return *static_cast<StateMachineNode*>(instance.GetNode(run.Definition->FindNode("Nested"))); };
		auto nestedState = [&]() { return std::string(nestedMachine().GetActiveStateNode() ? nestedMachine().GetActiveStateNode()->GetName() : ""); };

		AnimationGraphStates::RequestProblem problem = AnimationGraphStates::RequestProblem::None;
		CHECK_FALSE(AnimationGraphStates::Request(instance, "Idle", 0.0f, &problem));
		CHECK(problem == AnimationGraphStates::RequestProblem::AmbiguousState);
		CHECK_FALSE(AnimationGraphStates::Request(instance, "Swim", 0.0f, &problem));
		CHECK(problem == AnimationGraphStates::RequestProblem::UnknownState);
		CHECK_FALSE(AnimationGraphStates::Request(instance, "Stride", -1.0f, &problem));
		CHECK(problem == AnimationGraphStates::RequestProblem::InvalidFade);
		// Qualified by the machine's node id.
		CHECK(AnimationGraphStates::Request(instance, "Nested/Idle", 0.0f, &problem));
		CHECK(problem == AnimationGraphStates::RequestProblem::None);
		run.Harness->Update(c_Frame);
		CHECK(nestedState() == "Idle");
		CHECK(run.ActiveState() == "Deep");

		// Deep fades out: its machine still runs, takes the request, and drops it when it stops before applying it (its
		// transitions do not run while it fades out).
		run.Harness->SetBool("Out", true);
		run.Harness->Update(c_Frame);
		REQUIRE(run.Machine().IsInTransition());
		CHECK(AnimationGraphStates::Request(instance, "Stride", 0.0f));
		for (int frame = 0; frame < 20; frame++)
			run.Harness->Update(c_Frame);
		CHECK(run.ActiveState() == "Idle");
		CHECK_FALSE(nestedMachine().IsInitialized());
		CHECK_FALSE(nestedMachine().HasPendingRequest());
		// It does not run now: refused.
		CHECK_FALSE(AnimationGraphStates::Request(instance, "Stride", 0.0f, &problem));
		CHECK(problem == AnimationGraphStates::RequestProblem::NotRunning);
		run.Harness->SetBool("Out", false);
		run.Harness->SetBool("In", true);
		run.Harness->Update(c_Frame);
		CHECK(run.ActiveState() == "Deep");
		CHECK(nestedState() == "Stand");
	}

	TEST_CASE("A state forced before the first update on a machine that does not start then is dropped, not applied when it starts later")
	{
		const ClipSet clips;
		// As above, but the root machine starts in Idle: Deep's nested machine does not run in the first update.
		const Json nested = { { "Id", "Nested" }, { "Type", "StateMachine" },
			{ "StateMachine", { { "EntryState", "Stand" }, { "States", Array({ ClipStateJson("Stand", c_IdleHandle), ClipStateJson("Stride", c_WalkHandle) }) },
				{ "Transitions", Json::array() } } } };
		const Json deep = { { "Id", "Deep" }, { "Name", "Deep" }, { "Graph", FlowGraphJson(Array({ nested }), Array({ LinkJson("Nested", "$Result", "Pose") })) } };
		const Json content = MachineContentJson("Idle", Array({ deep, ClipStateJson("Idle", c_IdleHandle) }),
			Array({ ParameterTransitionJson("In", "Idle", "Deep", "In", { { "Duration", 0.0 } }) }), BoolParameters({ "In" }));
		MachineRun run(content, clips);
		AnimationGraphInstance& instance = run.Harness->GetInstance();
		auto nestedMachine = [&]() -> StateMachineNode& { return *static_cast<StateMachineNode*>(instance.GetNode(run.Definition->FindNode("Nested"))); };

		// Accepted before the first update (any machine may start then), but Deep does not play in it.
		CHECK(AnimationGraphStates::Request(instance, "Stride", 0.0f));
		run.Harness->Update(c_Frame);
		CHECK(run.ActiveState() == "Idle");
		CHECK_FALSE(nestedMachine().IsInitialized());
		for (int frame = 0; frame < 30; frame++)
			run.Harness->Update(c_Frame);
		// Deep starts half a second later: its machine starts in its entry state.
		run.Harness->SetBool("In", true);
		run.Harness->Update(c_Frame);
		CHECK(run.ActiveState() == "Deep");
		REQUIRE(nestedMachine().GetActiveStateNode());
		CHECK(nestedMachine().GetActiveStateNode()->GetName() == "Stand");
		CHECK_FALSE(nestedMachine().HasPendingRequest());
	}
}
