#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/PersonTestUtils.h"
#include "Animation/WalkerTestUtils.h"

#include "Editor/AnimationGraphMovement.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/ClipFacts.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Graph/AnimationGraphDefinition.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>
#include <Strata/Animation/Graph/BlendSpace2D.h>
#include <Strata/Animation/Graph/ClipNode.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scripting/ScriptingComponents.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;
using Json = nlohmann::json;

// What animgraph.useClip decides (AnimationGraphMovement::Use), on small graphs and clips measured by hand: no project, no
// model. EditorClipMovementTests has the command on the Third-Person sample.
namespace
{

	// The clips by handle: a velocity over the ground (x to the character's left, z ahead) in metres per second at scale 1.
	enum Handle : uint64_t
	{
		Idle = 0xE1, Walk, Run, Left, Right, Back, Stroll, Jog, Sprint, OtherWalk, Diagonal, WalkSetup, LeftSetup, Short, ShortRight, Dance, Stranger, Unmarked
	};

	class Clips
	{
	public:
		Clips()
		{
			Add(Idle, "Idle", glm::vec2(0.0f));
			Add(Walk, "Walk", glm::vec2(0.0f, 1.5f));
			Add(Run, "Run", glm::vec2(0.0f, 4.0f));
			Add(Left, "Left", glm::vec2(1.2f, 0.0f));
			Add(Right, "Right", glm::vec2(-1.2f, 0.0f));
			Add(Back, "Back", glm::vec2(0.0f, -1.2f));
			Add(Stroll, "Stroll", glm::vec2(0.0f, 0.8f));
			Add(Jog, "Jog", glm::vec2(0.0f, 2.5f));
			Add(Sprint, "Sprint", glm::vec2(0.0f, 6.0f));
			Add(OtherWalk, "OtherWalk", glm::vec2(0.05f, 1.7f));
			Add(Diagonal, "Diagonal", glm::vec2(1.0f, 1.0f));
			Add(Short, "Short", glm::vec2(0.5f, 0.0f));
			Add(ShortRight, "ShortRight", glm::vec2(-0.5f, 0.0f));
			Add(Dance, "Dance", glm::vec2(0.0f));
			Add(Stranger, "Stranger", glm::vec2(0.0f, 1.0f));
			Add(Unmarked, "Unmarked", glm::vec2(-1.0f, 0.0f));
			m_Clips[Stranger].JointCount = 3;
			m_Clips[Stranger].UnknownJoints = { "Fin", "Tail" };
			m_Clips[Unmarked].SyncEvents = { c_NoAnimationID, c_NoAnimationID };
			for (const auto& [setup, clip] : { std::pair(WalkSetup, Walk), std::pair(LeftSetup, Left) })
			{
				m_Clips[setup] = m_Clips[clip];
				m_Clips[setup].Asset = UUID(setup);
				m_Clips[setup].Setup = m_Clips[clip].Name + "Setup";
				m_Clips[setup].Events = { "Creak", "Footstep" };
			}
		}

		AnimationGraphMovement::Clip& Get(Handle handle) { return m_Clips.at(handle); }

		AnimationGraphMovement::Request Ask(const std::vector<Handle>& clips, float scale = 1.0f)
		{
			AnimationGraphMovement::Request request;
			for (const Handle clip : clips)
				request.Clips.push_back(m_Clips.at(clip));
			request.CharacterScale = scale;
			request.Measure = [this](AssetHandle asset) -> std::optional<AnimationGraphMovement::Clip>
			{
				const auto clip = m_Clips.find(static_cast<Handle>(static_cast<uint64_t>(asset)));
				return clip != m_Clips.end() ? std::optional(clip->second) : std::nullopt;
			};
			return request;
		}
	private:
		void Add(Handle handle, std::string name, const glm::vec2& velocity)
		{
			AnimationGraphMovement::Clip clip;
			clip.Asset = UUID(handle);
			clip.Played = clip.Asset;
			clip.Name = std::move(name);
			clip.JointCount = 2;
			if (velocity == glm::vec2(0.0f))
			{
				clip.Reason = "A foot never lifts";
			}
			else
			{
				clip.Facts = CreateRef<const ClipFacts>(ClipFacts { { { 0.0f, FootPhase::LeftFootDown }, { 0.25f, FootPhase::RightFootPassing },
					{ 0.5f, FootPhase::RightFootDown }, { 0.75f, FootPhase::LeftFootPassing } }, velocity });
				for (const char* phase : { "LeftFootDown", "RightFootPassing", "RightFootDown", "LeftFootPassing" })
					clip.SyncEvents.push_back(MakeAnimationID(phase));
				clip.Events = { "Footstep" };
			}
			m_Clips[handle] = std::move(clip);
		}
	private:
		std::map<Handle, AnimationGraphMovement::Clip> m_Clips;
	};

	struct Placed
	{
		Handle Clip;
		float At;
		float Speed = 1.0f;
	};

	Json ClipJson(const std::string& id, Handle clip, float speed = 1.0f)
	{
		return NodeJson(id, "Clip", { { "Clip", fmt::format("{:016X}", static_cast<uint64_t>(clip)) }, { "Speed", speed } });
	}

	// A flow graph that blends clips by the parameter Speed.
	Json BlendJson(const std::vector<Placed>& clips, const std::string& prefix = {})
	{
		Json nodes = Json::array({ NodeJson(prefix + "Value", "FloatParameter", { { "Parameter", "Speed" } }) });
		Json links = { LinkJson(prefix + "Value", prefix + "Blend", "Parameter"), LinkJson(prefix + "Blend", "$Result", "Pose") };
		Json inputs = Json::array();
		for (size_t index = 0; index < clips.size(); index++)
		{
			const std::string id = fmt::format("{}Clip{}", prefix, index);
			nodes.push_back(ClipJson(id, clips[index].Clip, clips[index].Speed));
			links.push_back(LinkJson(id, prefix + "Blend", fmt::format("Source{}", index)));
			inputs.push_back({ { "Value", clips[index].At } });
		}
		Json blend = NodeJson(prefix + "Blend", "Blend1D");
		blend["DynamicInputs"] = inputs;
		nodes.push_back(blend);
		return FlowGraphJson(std::move(nodes), std::move(links));
	}

	Json PlayJson(const std::string& id, Handle clip)
	{
		return FlowGraphJson(Json::array({ ClipJson(id, clip) }), Json::array({ LinkJson(id, "$Result", "Pose") }));
	}

	Json StateJson(const std::string& id, Json graph)
	{
		return { { "Id", id }, { "Name", id }, { "Graph", std::move(graph) } };
	}

	AnimationGraphData Make(const Json& graph)
	{
		AnimationGraphProblem problem;
		const Json content = { { "Parameters", Json::array({ { { "Name", "Speed" }, { "Type", "Float" } } }) }, { "Graph", graph } };
		std::optional<AnimationGraphData> data = AnimationGraphData::FromJson(content, AnimationNodeRegistry::GetProcessRegistry(), &problem);
		REQUIRE_MESSAGE(data, problem.ToString());
		return *data;
	}

	AnimationGraphData MakeMachine(const std::string& entry, Json states, Json transitions = Json::array())
	{
		const Json machine = { { "Id", "Machine" }, { "Type", "StateMachine" },
			{ "StateMachine", { { "EntryState", entry }, { "States", std::move(states) }, { "Transitions", std::move(transitions) } } } };
		return Make(FlowGraphJson(Json::array({ machine }), Json::array({ LinkJson("Machine", "$Result", "Pose") })));
	}

	AnimationGraphEdit::Result Use(const AnimationGraphData& data, const AnimationGraphMovement::Request& request)
	{
		return AnimationGraphMovement::Use(data, AnimationNodeRegistry::GetProcessRegistry(), request);
	}

	AnimationGraphEdit::Result MustUse(const AnimationGraphData& data, const AnimationGraphMovement::Request& request)
	{
		AnimationGraphEdit::Result result = Use(data, request);
		REQUIRE_MESSAGE(result.Success, result.Error);
		REQUIRE(result.Data);
		return result;
	}

	// Where the sources of the graph's blend by direction are, by the clip they play.
	std::map<uint64_t, glm::vec2> GetPoints(const AnimationGraphData& data)
	{
		std::map<uint64_t, glm::vec2> points;
		for (const AnimationFlowGraph& graph : data.Graphs)
		{
			for (const AnimationGraphNode& blend : graph.Nodes)
			{
				if (blend.Type != "Blend2D")
					continue;
				for (const AnimationGraphLink& link : graph.Links)
				{
					if (link.To != blend.Id || !link.Pin.starts_with("Source"))
						continue;
					const std::vector<PropertyValue>& at = blend.DynamicInputProperties[std::stoul(link.Pin.substr(6))];
					const AnimationGraphNode* clip = data.FindNode(link.From);
					REQUIRE(clip);
					points[static_cast<uint64_t>(std::get<UUID>(clip->Properties[0]))] = glm::vec2(std::get<float>(at[0]), std::get<float>(at[1]));
				}
			}
		}
		return points;
	}

	bool HasText(const Json& texts, const std::string& text)
	{
		return std::any_of(texts.begin(), texts.end(), [&text](const Json& note) { return note.get<std::string>().find(text) != std::string::npos; });
	}

	// What the person should know or do, and what else changed.
	bool HasNote(const Json& value, const std::string& text) { return HasText(value["notes"], text); }
	bool HasDetail(const Json& value, const std::string& text) { return HasText(value["details"], text); }

	const std::vector<Placed> c_Locomotion = { { Idle, 0.0f }, { Walk, 1.5f }, { Run, 4.0f } };

	void CheckPoint(const std::map<uint64_t, glm::vec2>& points, Handle clip, const glm::vec2& expected)
	{
		CAPTURE(clip);
		REQUIRE(points.contains(clip));
		CAPTURE(points.at(clip).x);
		CAPTURE(points.at(clip).y);
		CHECK(glm::length(points.at(clip) - expected) < 0.01f);
	}

	// The states of the machine a node is, by name.
	const AnimationStateMachine& GetMachine(const AnimationGraphData& data, std::string_view node)
	{
		const auto machine = std::find_if(data.StateMachines.begin(), data.StateMachines.end(), [node](const AnimationStateMachine& item) { return item.Node == node; });
		REQUIRE(machine != data.StateMachines.end());
		return *machine;
	}

	// The transition between two states, by their names ("": from any).
	const AnimationGraphTransition* FindTransition(const AnimationStateMachine& machine, std::string_view from, std::string_view to)
	{
		const auto id = [&machine](std::string_view name) -> std::string
		{
			for (const AnimationGraphState& state : machine.States)
			{
				if (state.Name == name)
					return state.Id;
			}
			return {};
		};
		const auto found = std::find_if(machine.Transitions.begin(), machine.Transitions.end(), [&](const AnimationGraphTransition& transition) { return transition.From == id(from) && transition.To == id(to); });
		return found != machine.Transitions.end() ? &*found : nullptr;
	}

	void MustCompile(const AnimationGraphData& data)
	{
		AnimationGraphProblem problem;
		CHECK_MESSAGE(AnimationGraphDefinition::Compile(data, AnimationNodeRegistry::GetProcessRegistry(), &problem), problem.ToString());
	}

}

TEST_SUITE("Editor.Animation.Movement")
{
	TEST_CASE("Clips go where they step at the walk's pace, at most twice their own, and the notes tell what is missing")
	{
		Clips clips;
		const AnimationGraphData graph = MakeMachine("Move", Json::array({ StateJson("Move", BlendJson(c_Locomotion)) }));
		const AnimationGraphEdit::Result result = MustUse(graph, clips.Ask({ Left, Short }));
		INFO(result.Value.dump(1, '\t'));
		// Both go left, one at less than half the other's pace: neither takes the other's place.
		const std::map<uint64_t, glm::vec2> points = GetPoints(*result.Data);
		CHECK(points.size() == 5);
		CheckPoint(points, Idle, glm::vec2(0.0f));
		CheckPoint(points, Walk, glm::vec2(0.0f, 1.5f));
		CheckPoint(points, Run, glm::vec2(0.0f, 4.0f));
		CheckPoint(points, Left, glm::vec2(-1.5f, 0.0f));
		CheckPoint(points, Short, glm::vec2(-0.5f * 1.5f / 1.2f, 0.0f)); // At the rate of the other
		CHECK(HasNote(result.Value, "Nothing steps to the right and back yet"));
		CHECK(HasNote(result.Value, "(for the other side the mirror image of a clip will do)"));
		CHECK(result.Value["script"].get<std::string>().find("always turns it to where it walks, 'Left' and 'Short' never show") != std::string::npos);
		CHECK(result.Value["reached"] == true);
		CHECK(AnimationGraphMovement::StepsAside(*result.Data));
		CHECK_FALSE(AnimationGraphMovement::StepsAside(graph));
		// The slowest of them says how fast the character may go aside, and nothing steps where no clip does.
		CHECK(AnimationGraphMovement::FindAsideReach(*result.Data) == doctest::Approx(0.5f * 1.5f / 1.2f).epsilon(0.01)); // Kept in hundredths
		CHECK(AnimationGraphMovement::FindAsideReach(graph) == 0.0f);
		CHECK(AnimationGraphMovement::FindSteps(*result.Data).size() == 4); // All but Idle
		CHECK(AnimationGraphMovement::StepsToward(*result.Data, glm::vec2(-1.0f, 0.1f)));
		CHECK_FALSE(AnimationGraphMovement::StepsToward(*result.Data, glm::vec2(1.0f, 0.0f)));

		// A script that does its part, and clips that need none of it.
		AnimationGraphMovement::Request strafing = clips.Ask({ Left });
		strafing.Strafes = true;
		CHECK(MustUse(graph, strafing).Value["script"] == "In the game 'Left' shows while Aim is held (Gameplay/Aim)");
		CHECK_FALSE(MustUse(graph, clips.Ask({ OtherWalk })).Value.contains("script"));

		// The first of its direction with too short a stride for the walk's pace.
		const AnimationGraphEdit::Result slow = MustUse(graph, clips.Ask({ Short, Right, Back }));
		CheckPoint(GetPoints(*slow.Data), Short, glm::vec2(-1.0f, 0.0f));
		CHECK(HasNote(slow.Value, "The stride of 'Short' covers 1.00 m a second at twice its own pace"));
		// Where to change it: without a known character in general, else on what moves it.
		CHECK(HasNote(slow.Value, "Lower that speed in the script that moves it, often on the object above it in the Hierarchy (a field in the Inspector"));
		CHECK(slow.Value["slides"] == true);
		AnimationGraphMovement::Request known = clips.Ask({ Short, Right, Back });
		known.Reach.Entity = "Player";
		CHECK(HasNote(MustUse(graph, known).Value, "Lower that speed on 'Player', whose script moves it (a field in the Inspector"));
		CHECK_FALSE(MustUse(graph, clips.Ask({ Left, Right, Back })).Value.contains("slides"));
		CHECK_FALSE(HasNote(slow.Value, "Nothing steps"));
	}

	TEST_CASE("Of one direction every clip keeps the place its own pace gives it, and one of the same pace takes the other's")
	{
		Clips clips;
		const AnimationGraphData graph = MakeMachine("Move", Json::array({ StateJson("Move", BlendJson({ { Idle, 0.0f }, { Walk, 3.0f, 2.0f }, { Run, 5.0f, 1.25f } })) }));
		// Between the walk (1.5 at 3) and the run (4 at 5), below and above them.
		const AnimationGraphEdit::Result result = MustUse(graph, clips.Ask({ Jog, Stroll, Sprint }));
		INFO(result.Value.dump(1, '\t'));
		const std::map<uint64_t, glm::vec2> points = GetPoints(*result.Data);
		CHECK(points.size() == 6);
		CheckPoint(points, Jog, glm::vec2(0.0f, 3.8f));
		CheckPoint(points, Stroll, glm::vec2(0.0f, 1.6f));
		CheckPoint(points, Sprint, glm::vec2(0.0f, 7.5f));

		const AnimationGraphEdit::Result other = MustUse(graph, clips.Ask({ OtherWalk }));
		const std::map<uint64_t, glm::vec2> replaced = GetPoints(*other.Data);
		CHECK_FALSE(replaced.contains(Walk));
		CheckPoint(replaced, OtherWalk, glm::vec2(0.0f, 3.0f));
		CHECK(other.Value["clips"][0]["replaces"] == "Walk");
		CHECK(HasDetail(other.Value, "'OtherWalk' plays in place of 'Walk'"));
		CHECK_FALSE(HasNote(other.Value, "does not raise"));

		// A diagonal clip is a direction of its own.
		const std::map<uint64_t, glm::vec2> diagonal = GetPoints(*MustUse(graph, clips.Ask({ Diagonal, Left })).Data);
		CHECK(diagonal.size() == 5);
		CHECK(diagonal.at(Diagonal).x == doctest::Approx(-diagonal.at(Diagonal).y));

		CHECK(Use(graph, clips.Ask({ Walk })).Error == "The state 'Move' already moves with 'Walk'");
		CHECK(Use(graph, clips.Ask({ Jog, Walk })).Error == "The state 'Move' already moves with 'Walk'");
		clips.Get(OtherWalk).Facts = clips.Get(Left).Facts;
		CHECK(Use(graph, clips.Ask({ Left, OtherWalk })).Error == "'Left' and 'OtherWalk' step the same way: use one of them");
	}

	TEST_CASE("To the side and back a clip of any pace takes the place of the one that steps there, unless both are to stay")
	{
		Clips clips;
		const AnimationGraphData graph = MakeMachine("Move", Json::array({ StateJson("Move", BlendJson(c_Locomotion)) }));
		const AnimationGraphData sides = *MustUse(graph, clips.Ask({ Short, Right })).Data;
		// Its own stride says where it goes, not the place of the clip before.
		const AnimationGraphEdit::Result better = MustUse(sides, clips.Ask({ Left }));
		const std::map<uint64_t, glm::vec2> points = GetPoints(*better.Data);
		CHECK(points.size() == 5);
		CHECK_FALSE(points.contains(Short));
		CheckPoint(points, Left, glm::vec2(-1.5f, 0.0f));
		CheckPoint(points, Right, glm::vec2(1.5f, 0.0f));
		CHECK(better.Value["clips"][0]["replaces"] == "Short");
		CHECK(HasDetail(better.Value, "'Left' plays in place of 'Short'"));
		// The other way round it goes no further than twice its pace, and says so.
		const AnimationGraphEdit::Result slower = MustUse(*better.Data, clips.Ask({ Short }));
		CheckPoint(GetPoints(*slower.Data), Short, glm::vec2(-1.0f, 0.0f));
		CHECK(HasNote(slower.Value, "The stride of 'Short' covers 1.00 m a second at twice its own pace"));

		// What holds for a clip and its mirror image is said once.
		const AnimationGraphEdit::Result pair = MustUse(*better.Data, clips.Ask({ Short, ShortRight }));
		CHECK(HasDetail(pair.Value, "'Short' and 'ShortRight' play in place of 'Left' and 'Right', which step the same way"));
		CHECK(HasNote(pair.Value, "The strides of 'Short' and 'ShortRight' cover 1.00 m a second at twice their own pace"));
		CHECK_FALSE(HasNote(pair.Value, "The stride of"));

		AnimationGraphMovement::Request request = clips.Ask({ Short });
		request.Beside = true;
		const std::map<uint64_t, glm::vec2> both = GetPoints(*MustUse(*better.Data, request).Data);
		CHECK(both.size() == 6);
		CheckPoint(both, Left, glm::vec2(-1.5f, 0.0f));
		CHECK(both.contains(Short));
	}

	TEST_CASE("A clip setup takes the place of its clip, a bare clip not that of its setup, and lost events are told")
	{
		Clips clips;
		const AnimationGraphData bare = MakeMachine("Move", Json::array({ StateJson("Move", BlendJson(c_Locomotion)) }));
		const AnimationGraphEdit::Result result = MustUse(bare, clips.Ask({ WalkSetup }));
		const std::map<uint64_t, glm::vec2> points = GetPoints(*result.Data);
		CHECK(points.size() == 3);
		CheckPoint(points, WalkSetup, glm::vec2(0.0f, 1.5f));
		CHECK(HasDetail(result.Value, "'Walk' plays through its clip setup 'WalkSetup' now"));

		const AnimationGraphData setup = MakeMachine("Move", Json::array({ StateJson("Move", BlendJson({ { Idle, 0.0f }, { WalkSetup, 1.5f }, { Run, 4.0f } })) }));
		CHECK(Use(setup, clips.Ask({ Walk })).Error == "The state 'Move' already moves with 'Walk' (through 'WalkSetup')");
		const AnimationGraphEdit::Result other = MustUse(setup, clips.Ask({ OtherWalk }));
		CHECK(HasNote(other.Value, "'OtherWalk' does not raise Creak, as 'WalkSetup' did"));
	}

	TEST_CASE("A blend from 0 to 1 becomes one in metres per second, and without a character its own speeds tell the size")
	{
		Clips clips;
		// The usual hand-made form: 0 stands, 0.5 walks, 1 runs. A character half as tall covers half the ground.
		const AnimationGraphData unit = MakeMachine("Move", Json::array({ StateJson("Move", BlendJson({ { Idle, 0.0f }, { Walk, 0.2f }, { Run, 0.5f } })) }));
		const AnimationGraphEdit::Result result = MustUse(unit, clips.Ask({ Left }, 2.0f));
		CHECK(HasDetail(result.Value, "were not metres per second"));
		CheckPoint(GetPoints(*result.Data), Walk, glm::vec2(0.0f, 3.0f));
		CheckPoint(GetPoints(*result.Data), Run, glm::vec2(0.0f, 8.0f));
		CheckPoint(GetPoints(*result.Data), Left, glm::vec2(-3.0f, 0.0f));

		// The walk at 0.75 covers 0.75 of its stride's 1.5: this character is half as tall.
		const AnimationGraphData small = MakeMachine("Move", Json::array({ StateJson("Move", BlendJson({ { Idle, 0.0f }, { Walk, 0.75f }, { Run, 2.0f } })) }));
		const AnimationGraphEdit::Result unknown = MustUse(small, clips.Ask({ Left }, 0.0f));
		CHECK_FALSE(HasNote(unknown.Value, "size is not known"));
		CheckPoint(GetPoints(*unknown.Data), Left, glm::vec2(-0.75f, 0.0f));
		CHECK(unknown.Value["clips"][0]["playingSpeed"].get<float>() == doctest::Approx(1.25f));
	}

	TEST_CASE("The clips join the state asked for, else the machine's entry state, else a root graph that blends by itself")
	{
		Clips clips;
		const Json states = Json::array({ StateJson("Sneak", BlendJson({ { Idle, 0.0f }, { Stroll, 0.8f } }, "Sneak")), StateJson("Move", BlendJson(c_Locomotion)) });
		const AnimationGraphData graph = MakeMachine("Move", states);
		CHECK(MustUse(graph, clips.Ask({ Left })).Value["state"] == "Move");
		AnimationGraphMovement::Request request = clips.Ask({ Left });
		request.State = "Sneak";
		const AnimationGraphEdit::Result sneaking = MustUse(graph, request);
		CHECK(sneaking.Value["state"] == "Sneak");
		CHECK(sneaking.Value["reached"] == false); // No transition leads there
		CheckPoint(GetPoints(*sneaking.Data), Left, glm::vec2(-0.8f, 0.0f));

		const AnimationGraphEdit::Result root = MustUse(Make(BlendJson(c_Locomotion)), clips.Ask({ Left }));
		CHECK(root.Value["state"] == "");
		CHECK(root.Value["added"] == true);
		CHECK(root.Value["reached"] == true);
		CHECK(root.Data->StateMachines.empty());
		CHECK(Use(*root.Data, clips.Ask({ Left })).Error == "The graph already moves with 'Left'");
	}

	TEST_CASE("Clips a graph has no place for get one state, which every later clip joins, and it says when nothing leads there")
	{
		Clips clips;
		AnimationGraphData graph = MakeMachine("Dance", Json::array({ StateJson("Dance", PlayJson("DanceClip", Dance)) }));
		const AnimationGraphData untouched = graph;
		for (const Handle clip : { Left, Right, Walk })
		{
			const AnimationGraphEdit::Result result = MustUse(graph, clips.Ask({ clip }));
			CHECK(result.Value["state"] == "Moving");
			CHECK(result.Value["added"] == (clip != Left));
			CHECK(result.Value["reached"] == false);
			CHECK(result.Value["parameters"] == Json({ { "side", "Side" }, { "forward", "Forward" } }));
			graph = *result.Data;
		}
		REQUIRE(graph.StateMachines.size() == 1);
		CHECK(graph.StateMachines[0].States.size() == 2);
		CHECK(graph.StateMachines[0].States[0] == untouched.StateMachines[0].States[0]);
		CHECK(GetPoints(graph).size() == 3);
		AnimationGraphProblem problem;
		CHECK_MESSAGE(AnimationGraphDefinition::Compile(graph, AnimationNodeRegistry::GetProcessRegistry(), &problem), problem.ToString());

		// Nothing in the graph yet: the state is its machine's entry.
		const AnimationGraphEdit::Result fresh = MustUse(Make(FlowGraphJson(Json::array(), Json::array())), clips.Ask({ Left }, 0.0f));
		CHECK(fresh.Value["reached"] == true);
		CHECK(HasNote(fresh.Value, "size is not known"));
		// A pose of its own keeps its place in the graph.
		const AnimationGraphEdit::Result posed = MustUse(Make(PlayJson("DanceClip", Dance)), clips.Ask({ Left }));
		CHECK(posed.Value["reached"] == false);
		CHECK(HasNote(posed.Value, "The graph already has a pose"));
	}

	TEST_CASE("Every clip starts on the foot the walk starts on, whichever that is")
	{
		Clips clips;
		std::vector<AnimationID>& walk = clips.Get(Walk).SyncEvents;
		std::rotate(walk.begin(), walk.begin() + 2, walk.end()); // It starts on the right foot
		const AnimationGraphData graph = MakeMachine("Move", Json::array({ StateJson("Move", BlendJson(c_Locomotion)) }));
		const AnimationGraphEdit::Result result = MustUse(graph, clips.Ask({ Left, Unmarked }));
		const AnimationGraphNode* left = result.Data->FindNode(result.Value["clips"][0]["node"].get<std::string>());
		REQUIRE(left);
		CHECK(std::get<int32_t>(left->Properties[ClipNode::c_StartSyncEventOffsetProperty]) == 2);
		CHECK(HasNote(result.Value, "The feet of 'Unmarked' do not keep step with the other clips"));
		CHECK_FALSE(HasNote(result.Value, "The feet of 'Left'"));
	}

	TEST_CASE("What a person set in a blend by direction stays, and so do the nodes of a graph with comments")
	{
		Clips clips;
		Json move = BlendJson(c_Locomotion);
		move["Comments"] = Json::array({ { { "Id", "Note" }, { "Text", "Walks" }, { "Position", { 0.0, 0.0 } }, { "Size", { 100.0, 100.0 } } } });
		move["Nodes"][1]["Position"] = { -777.0, 55.0 };
		AnimationGraphData graph = *MustUse(MakeMachine("Move", Json::array({ StateJson("Move", move) })), clips.Ask({ Left })).Data;
		const auto find = [&graph](const std::string& id) { return const_cast<AnimationGraphNode*>(graph.FindNode(id)); };
		REQUIRE(find("Clip0"));
		CHECK(find("Clip0")->Position == glm::vec2(-777.0f, 55.0f));
		// The run's rate set by hand, off its place on purpose, and the walk's back to Speed.
		find("Clip2")->Properties[ClipNode::c_MatchGroundSpeedProperty] = 6.0f;
		find("Clip1")->Properties[ClipNode::c_MatchGroundSpeedProperty] = 0.0f;
		graph = *MustUse(graph, clips.Ask({ Right })).Data;
		CHECK(std::get<float>(find("Clip2")->Properties[ClipNode::c_MatchGroundSpeedProperty]) == 6.0f);
		CHECK(std::get<float>(find("Clip1")->Properties[ClipNode::c_MatchGroundSpeedProperty]) == 0.0f);

		// A rate set by hand that its stride does not bear out changes when the blend becomes one by direction, and that is told.
		const AnimationGraphEdit::Result faster = MustUse(MakeMachine("Move", Json::array({ StateJson("Move", BlendJson({ { Idle, 0.0f }, { Walk, 1.5f }, { Run, 4.4f } })) })), clips.Ask({ Left }));
		CHECK(HasDetail(faster.Value, "'Run' plays at 1.10 times its own speed now, not at 1.00"));
		CHECK_FALSE(HasDetail(faster.Value, "'Walk' plays at"));
	}

	TEST_CASE("Clips that cannot be used are refused with the reason")
	{
		Clips clips;
		const AnimationGraphData graph = MakeMachine("Move", Json::array({ StateJson("Move", BlendJson(c_Locomotion)) }));
		CHECK(Use(graph, clips.Ask({ Dance })).Error == "'Dance' has no steps to move with. A foot never lifts");
		CHECK(Use(graph, clips.Ask({ Stranger })).Error == "'Stranger' is for another model: it moves Fin and Tail, which the character does not have");
		CHECK(Use(graph, clips.Ask({})).Error == "Name at least one clip");
		// A joint of three that the character lacks: the rest plays.
		clips.Get(Stranger).UnknownJoints = { "Tail" };
		CHECK(HasNote(MustUse(graph, clips.Ask({ Stranger })).Value, "'Stranger' also moves Tail, which the character does not have"));

		// As many clips as a blend takes, each a way of its own: no more.
		std::vector<Placed> many = { { Idle, 0.0f } };
		AnimationGraphMovement::Request request = clips.Ask({});
		for (uint32_t index = 0; index < BlendSpaceTriangulation::c_MaxPoints; index++)
		{
			AnimationGraphMovement::Clip clip = clips.Get(Left);
			clip.Asset = UUID(0x1000 + index);
			clip.Played = clip.Asset;
			clip.Name = fmt::format("Way{}", index);
			// Every 30 degrees, at three paces.
			const float angle = glm::radians(static_cast<float>(index % 12) * 30.0f);
			ClipFacts facts = *clip.Facts;
			facts.GroundVelocity = glm::vec2(std::sin(angle), std::cos(angle)) * static_cast<float>(1 + 2 * (index / 12));
			clip.Facts = CreateRef<const ClipFacts>(std::move(facts));
			request.Clips.push_back(std::move(clip));
		}
		CHECK(Use(graph, request).Error == "The blend has no room for more clips");
	}

	TEST_CASE("A start makes the first graph of a character: its idle in the center, its clips where they step, at their own pace")
	{
		Clips clips;
		AnimationGraphMovement::Request start = clips.Ask({ Walk, Run, Left, Right, Back }, 0.5f);
		start.Start = true;
		start.Idle = clips.Get(Idle);
		start.Strafes = true;
		const AnimationGraphData empty;
		const AnimationGraphEdit::Result result = MustUse(empty, start);
		INFO(result.Value.dump(1, '\t'));
		// At half the size every step covers half as much.
		const std::map<uint64_t, glm::vec2> points = GetPoints(*result.Data);
		CHECK(points.size() == 6);
		CheckPoint(points, Idle, glm::vec2(0.0f));
		CheckPoint(points, Walk, glm::vec2(0.0f, 0.75f));
		CheckPoint(points, Run, glm::vec2(0.0f, 2.0f));
		CheckPoint(points, Left, glm::vec2(-0.6f, 0.0f));
		CheckPoint(points, Right, glm::vec2(0.6f, 0.0f));
		CheckPoint(points, Back, glm::vec2(0.0f, -0.6f));
		CHECK(result.Value["clips"].size() == 5);
		CHECK(result.Value["actions"].empty());
		CHECK_FALSE(HasNote(result.Value, "Nothing steps"));
		// Two parameters that follow the character, and nothing else to set.
		REQUIRE(result.Data->Parameters.size() == 2);
		CHECK(std::all_of(result.Data->Parameters.begin(), result.Data->Parameters.end(), [](const AnimationGraphParameter& parameter) { return parameter.Fill != GraphParameterFill::None; }));
		AnimationGraphProblem problem;
		CHECK_MESSAGE(AnimationGraphDefinition::Compile(*result.Data, AnimationNodeRegistry::GetProcessRegistry(), &problem), problem.ToString());

		// A step to the side whose feet go ahead too plays to the side, at its own pace, and none of it shows straight ahead.
		AnimationGraphMovement::Request diagonal = clips.Ask({ Walk, Run, Diagonal }, 1.0f);
		diagonal.Start = true;
		diagonal.Clips.back().Way = glm::vec2(-1.0f, 0.0f);
		CheckPoint(GetPoints(*MustUse(empty, diagonal).Data), Diagonal, glm::vec2(-1.41f, 0.0f));

		// Only into an empty graph.
		CHECK(Use(*result.Data, start).Error.find("The graph has nodes already") != std::string::npos);
		// Another model's clip to stand with.
		start.Idle = clips.Get(Stranger);
		CHECK(Use(empty, start).Error.find("'Stranger' is for another model") != std::string::npos);
	}

	TEST_CASE("A start plays each clip at the speed it is asked for, with its feet on the ground there")
	{
		Clips clips;
		AnimationGraphMovement::Request start = clips.Ask({ Walk, Run, Left, Back }, 0.5f);
		start.Start = true;
		start.Idle = clips.Get(Idle);
		start.Clips[0].Pace = 1.2f; // By itself 0.75: 1.6 times
		start.Clips[2].Pace = 1.5f; // By itself 0.6: 2.5 times
		start.Clips[3].Pace = 0.2f; // By itself 0.6: a third
		const AnimationGraphEdit::Result result = MustUse(AnimationGraphData(), start);
		INFO(result.Value.dump(1, '\t'));
		const std::map<uint64_t, glm::vec2> points = GetPoints(*result.Data);
		CheckPoint(points, Walk, glm::vec2(0.0f, 1.2f));
		CheckPoint(points, Run, glm::vec2(0.0f, 2.0f));
		CheckPoint(points, Left, glm::vec2(-1.5f, 0.0f));
		CheckPoint(points, Back, glm::vec2(0.0f, -0.2f));
		REQUIRE(result.Value["clips"].size() == 4);
		const float rates[] = { 1.6f, 1.0f, 2.5f, 1.0f / 3.0f };
		for (size_t index = 0; index < 4; index++)
		{
			CAPTURE(index);
			const Json& clip = result.Value["clips"][index];
			CHECK(clip["playingSpeed"].get<float>() == doctest::Approx(rates[index]).epsilon(0.02));
			// The node plays at the speed of its place: a point alone would leave the feet at their own pace.
			const AnimationGraphNode* node = result.Data->FindNode(clip["node"].get<std::string>());
			REQUIRE(node);
			const AnimationNodeDescriptor* descriptor = AnimationNodeRegistry::GetProcessRegistry().Find("Clip");
			REQUIRE(descriptor);
			const auto match = std::find_if(descriptor->Properties.begin(), descriptor->Properties.end(), [](const auto& property) { return property.Info.Name == "MatchGroundSpeed"; });
			REQUIRE(match != descriptor->Properties.end());
			CHECK(std::get<float>(node->Properties[static_cast<size_t>(match - descriptor->Properties.begin())])
				== doctest::Approx(glm::length(glm::vec2(clip["side"].get<float>(), clip["forward"].get<float>()))).epsilon(0.01));
		}
		// More than twice as fast or slow is told, 1.6 times is not.
		CHECK(HasDetail(result.Value, "'Left' plays at 2.5 times its own speed to go 1.50 m a second (0.60 by itself), so its steps look hurried"));
		CHECK(HasDetail(result.Value, "'Back' plays at 0.3 times its own speed"));
		CHECK_FALSE(HasDetail(result.Value, "'Walk' plays at"));

		// What two clips are told apart by is the speed asked for too: a stroll may be the run.
		AnimationGraphMovement::Request slow = clips.Ask({ Run, Stroll }, 1.0f);
		slow.Start = true;
		slow.Clips[0].Pace = 1.5f;
		slow.Clips[1].Pace = 3.0f;
		const std::map<uint64_t, glm::vec2> swapped = GetPoints(*MustUse(AnimationGraphData(), slow).Data);
		CheckPoint(swapped, Run, glm::vec2(0.0f, 1.5f));
		CheckPoint(swapped, Stroll, glm::vec2(0.0f, 3.0f));
		slow.Clips[1].Pace = 1.6f;
		CHECK(Use(AnimationGraphData(), slow).Error == "'Run' and 'Stroll' step the same way: use one of them");
	}

	TEST_CASE("A clip travels when its root ends a tenth of the figure's size away, whatever its feet do")
	{
		const Ref<Skeleton> walker = CreateWalkerSkeleton(); // 1.8 tall
		CHECK_FALSE(AnimationGraphMovement::Travels(*CreateGaitClip({ .Velocity = glm::vec2(0.0f, 2.0f) }), *walker));
		CHECK(AnimationGraphMovement::Travels(*CreateGaitClip({ .Velocity = glm::vec2(0.0f, 2.0f), .Travels = true }), *walker));
		CHECK(AnimationGraphMovement::Travels(*CreateGaitClip({ .Velocity = glm::vec2(-0.19f, 0.0f), .Travels = true }), *walker));
		CHECK_FALSE(AnimationGraphMovement::Travels(*CreateGaitClip({ .Velocity = glm::vec2(-0.17f, 0.0f), .Travels = true }), *walker));
	}

	TEST_CASE("A start needs only a walk, and says what a clip that carries the character along does")
	{
		Clips clips;
		AnimationGraphMovement::Request start = clips.Ask({ Walk }, 1.0f);
		start.Start = true;
		start.Idle = clips.Get(Idle);
		// A character that turns to where it walks steps nowhere else.
		const AnimationGraphEdit::Result result = MustUse(AnimationGraphData(), start);
		CHECK(GetPoints(*result.Data).size() == 2);
		CHECK(result.Value["notes"].empty());
		CHECK_FALSE(result.Value.contains("script"));

		start.Clips.front().Travels = true;
		const AnimationGraphEdit::Result travels = MustUse(AnimationGraphData(), start);
		CHECK(HasNote(travels.Value, "'Walk' carries the character along by itself"));
		CHECK(HasNote(travels.Value, "Turn on Apply Root Motion"));

		// Steps that were guessed keep no step with others: said where they were guessed.
		start.Clips = { clips.Get(Walk), clips.Get(Unmarked) };
		CHECK(HasNote(MustUse(AnimationGraphData(), start).Value, "'Unmarked'"));
		start.Clips.back().Guessed = true;
		const AnimationGraphEdit::Result guessed = MustUse(AnimationGraphData(), start);
		CHECK(std::none_of(guessed.Value["notes"].begin(), guessed.Value["notes"].end(), [](const Json& note)
		{
			const std::string text = note.get<std::string>();
			return text.find("'Unmarked'") != std::string::npos && text.find("step") != std::string::npos && text.find("Nothing") == std::string::npos;
		}));
	}

	TEST_CASE("Each action of a start plays once when its trigger is set, from anywhere, and leads back to the steps")
	{
		Clips clips;
		AnimationGraphMovement::Request start = clips.Ask({ Walk }, 1.0f);
		start.Start = true;
		start.Idle = clips.Get(Idle);
		start.Actions = { clips.Get(Dance), clips.Get(OtherWalk) };
		start.Actions[0].Duration = 2.0f;
		start.Actions[1].Duration = 0.4f;
		start.Actions[1].Name = "Dance"; // A second one of that name
		const AnimationGraphEdit::Result result = MustUse(AnimationGraphData(), start);
		INFO(result.Value.dump(1, '\t'));
		REQUIRE(result.Value["actions"].size() == 2);
		CHECK(result.Value["actions"][0]["trigger"] == "Dance");
		CHECK(result.Value["actions"][1]["trigger"] == "Dance2");
		CHECK(result.Value["actions"][1]["state"] == "Dance2");
		REQUIRE(result.Data->StateMachines.size() == 1);
		const AnimationStateMachine& machine = result.Data->StateMachines.front();
		CHECK(machine.States.size() == 3);
		REQUIRE(machine.Transitions.size() == 4);
		for (size_t action = 0; action < 2; action++)
		{
			const AnimationGraphTransition& into = machine.Transitions[action * 2];
			const AnimationGraphTransition& back = machine.Transitions[action * 2 + 1];
			CHECK(into.From.empty()); // Any state
			CHECK(into.To == back.From);
			CHECK(back.To == machine.EntryState);
		}
		CHECK(std::count_if(result.Data->Parameters.begin(), result.Data->Parameters.end(), [](const AnimationGraphParameter& parameter) { return parameter.Type == GraphParameterType::Trigger; }) == 2);
		AnimationGraphProblem problem;
		CHECK_MESSAGE(AnimationGraphDefinition::Compile(*result.Data, AnimationNodeRegistry::GetProcessRegistry(), &problem), problem.ToString());

		start.Actions[1].Duration = 0.0f;
		CHECK(Use(AnimationGraphData(), start).Error == "'Dance' is a single pose, not something to do once");
	}

	TEST_CASE("A start takes clips with names of any length and any bytes")
	{
		Clips clips;
		AnimationGraphMovement::Request start = clips.Ask({ Walk }, 1.0f);
		start.Start = true;
		start.Idle = clips.Get(Idle);
		// Ids are cut at 56 characters, names at 256: these are the same up to there.
		const std::string prefix = "CharacterArmature|CharacterArmature|CharacterArmature|";
		start.Actions = { clips.Get(Dance), clips.Get(OtherWalk), clips.Get(Left), clips.Get(Right) };
		start.Actions[0].Name = prefix + "Wave_A";
		start.Actions[1].Name = prefix + "Wave_B";
		start.Actions[2].Name = std::string(300, 'x') + "1";
		start.Actions[3].Name = std::string(300, 'x') + "2";
		start.Clips[0].Name = std::string(247, 'w') + "\xC3\xA4" + std::string(100, 'w'); // A letter of two bytes where the name is cut
		start.Idle->Name = "Stand\nstill";
		for (AnimationGraphMovement::Clip& action : start.Actions)
			action.Duration = 1.0f;
		const AnimationGraphEdit::Result result = MustUse(AnimationGraphData(), start);
		INFO(result.Value.dump(1, '\t', false, Json::error_handler_t::replace));
		AnimationGraphProblem problem;
		CHECK_MESSAGE(AnimationGraphDefinition::Compile(*result.Data, AnimationNodeRegistry::GetProcessRegistry(), &problem), problem.ToString());
		// What is written is read again.
		CHECK_MESSAGE(AnimationGraphData::FromJson(result.Data->ToJson(AnimationNodeRegistry::GetProcessRegistry()), AnimationNodeRegistry::GetProcessRegistry(), &problem), problem.ToString());
		REQUIRE(result.Value["actions"].size() == 4);
		CHECK(result.Value["actions"][0]["trigger"] == prefix + "Wave_A");
		CHECK(result.Value["actions"][1]["trigger"] == prefix + "Wave_B");
		CHECK(result.Value["actions"][3]["trigger"] == result.Value["actions"][2]["trigger"].get<std::string>() + "2");

		CHECK(AnimationGraphEdit::MakeName(start.Clips[0].Name) == std::string(247, 'w'));
		CHECK(AnimationGraphEdit::MakeName("Stand\nstill") == "Stand still");
		CHECK(AnimationGraphEdit::MakeName("") == "Clip");
		CHECK(AnimationGraphEdit::MakeName("Wave") == "Wave");
	}

	TEST_CASE("A clip done once has a state its trigger starts from anywhere, and leads back where it is asked to")
	{
		Clips clips;
		clips.Get(Dance).Duration = 1.0f;
		clips.Get(Stroll).Duration = 1.0f;
		const AnimationGraphData before = MakeMachine("Moving", Json::array({ StateJson("Moving", BlendJson({ { Idle, 0.0f }, { Walk, 1.5f } })), StateJson("Sitting", PlayJson("Sit", Run)) }));
		AnimationGraphMovement::Request request = clips.Ask({ Dance });
		request.As = AnimationGraphMovement::Purpose::Once;
		const AnimationGraphEdit::Result result = MustUse(before, request);
		INFO(result.Value.dump(1, '\t'));
		CHECK(result.Value["added"] == true);
		CHECK(result.Value["reached"] == true);
		REQUIRE(result.Value["clips"].size() == 1);
		CHECK(result.Value["clips"][0]["state"] == "Dance");
		CHECK(result.Value["clips"][0]["parameter"] == "Dance");
		CHECK(result.Value["clips"][0]["returns"] == "Moving");
		CHECK(result.Value["script"] == "// At the end of OnUpdate in a script on the character. The key is an example.\n"
			"if (Strata::Input::IsKeyPressed(Strata::Key::K))\n\tGetEntity().GetAnimator().SetTrigger(\"Dance\");\n");
		CHECK(result.Description == "Use Dance once");
		CHECK(result.Value["notes"].empty());
		MustCompile(*result.Data);
		const AnimationStateMachine& machine = GetMachine(*result.Data, "Machine");
		CHECK(machine.States.size() == 3);
		CHECK(machine.EntryState == "Moving");
		CHECK(FindTransition(machine, "", "Dance"));
		CHECK(FindTransition(machine, "Dance", "Moving"));
		// What was there is there as it was.
		CHECK(result.Data->Graphs[before.StateMachines[0].States[0].Graph].Nodes == before.Graphs[before.StateMachines[0].States[0].Graph].Nodes);

		// A second one by a trigger that is there, back to another state.
		request = clips.Ask({ Stroll });
		request.As = AnimationGraphMovement::Purpose::Once;
		request.Parameter = "Dance";
		request.State = "Sitting";
		const AnimationGraphEdit::Result second = MustUse(*result.Data, request);
		CHECK(second.Value["clips"][0]["parameter"] == "Dance");
		CHECK(HasNote(second.Value, "The trigger 'Dance' was in the graph already, so what else it starts there starts too"));
		CHECK(second.Data->Parameters.size() == result.Data->Parameters.size());
		CHECK(FindTransition(GetMachine(*second.Data, "Machine"), "Stroll", "Sitting"));
		MustCompile(*second.Data);

		// What cannot be.
		CHECK(Use(*second.Data, request).Error == "The state 'Stroll' plays 'Stroll' already: the trigger Dance starts it");
		request = clips.Ask({ Dance });
		request.As = AnimationGraphMovement::Purpose::Once;
		request.State = "Nowhere";
		CHECK(Use(before, request).Error.find("no state 'Nowhere'") != std::string::npos);
		request.State.clear();
		request.Parameter = "Speed";
		CHECK(Use(before, request).Error == "The parameter 'Speed' is a Float, not a Trigger");
		request.Parameter = "Either";
		request.Clips.push_back(clips.Get(Stroll));
		CHECK(Use(before, request).Error.find("One parameter starts one clip") != std::string::npos);
		request = clips.Ask({ Dance });
		request.As = AnimationGraphMovement::Purpose::Once;
		request.Clips[0].Duration = 0.0f;
		CHECK(Use(before, request).Error == "'Dance' is a single pose, not something to do once");
	}

	TEST_CASE("A state the character stays in lasts while its switch is on, and never cuts short what is done once")
	{
		Clips clips;
		clips.Get(Stroll).Duration = 1.0f;
		AnimationGraphMovement::Request request = clips.Ask({ Dance }); // A pose held is enough
		request.As = AnimationGraphMovement::Purpose::Staying;
		const AnimationGraphEdit::Result result = MustUse(MakeMachine("Moving", Json::array({ StateJson("Moving", PlayJson("Stand", Idle)) })), request);
		INFO(result.Value.dump(1, '\t'));
		CHECK(result.Description == "Use Dance as a state");
		CHECK(result.Value["clips"][0]["loops"] == true);
		CHECK(result.Value["script"].get<std::string>().find("IsKeyReleased(Strata::Key::K))\n\tGetEntity().GetAnimator().SetBool(\"Dance\", false);") != std::string::npos);
		const auto loops = [](const AnimationGraphData& data, const Json& clip)
		{
			const Json document = data.ToJson(AnimationNodeRegistry::GetProcessRegistry());
			for (const Json& state : document["Graph"]["Nodes"][0]["StateMachine"]["States"])
			{
				for (const Json& node : state["Graph"]["Nodes"])
				{
					if (node["Id"] == clip["node"])
						return node["Properties"].value("Loop", true);
				}
			}
			FAIL("The clip has no node");
			return false;
		};
		CHECK(loops(*result.Data, result.Value["clips"][0]));
		// One that ends elsewhere than it starts, sitting down, plays once and stays there.
		AnimationGraphMovement::Request down = request;
		down.Clips[0].Closes = false;
		const AnimationGraphEdit::Result seated = MustUse(MakeMachine("Moving", Json::array({ StateJson("Moving", PlayJson("Stand", Idle)) })), down);
		CHECK(seated.Value["clips"][0]["loops"] == false);
		CHECK_FALSE(loops(*seated.Data, seated.Value["clips"][0]));
		MustCompile(*seated.Data);
		const AnimationStateMachine& machine = GetMachine(*result.Data, "Machine");
		REQUIRE(FindTransition(machine, "Moving", "Dance"));
		REQUIRE(FindTransition(machine, "Dance", "Moving"));
		CHECK_FALSE(FindTransition(machine, "", "Dance"));
		// Back when the switch is off: the condition is its Not.
		const AnimationFlowGraph& condition = result.Data->Graphs[FindTransition(machine, "Dance", "Moving")->Graph];
		CHECK(std::any_of(condition.Nodes.begin(), condition.Nodes.end(), [](const AnimationGraphNode& node) { return node.Type == "Not"; }));
		MustCompile(*result.Data);
		const auto dance = std::find_if(result.Data->Parameters.begin(), result.Data->Parameters.end(), [](const AnimationGraphParameter& parameter) { return parameter.Name == "Dance"; });
		REQUIRE(dance != result.Data->Parameters.end());
		CHECK(dance->Type == GraphParameterType::Bool);

		// An empty graph starts with the clip: nothing leads out of it, and that is said.
		const AnimationGraphEdit::Result first = MustUse(AnimationGraphData(), request);
		CHECK(first.Data->StateMachines.front().Transitions.empty());
		CHECK(first.Value["reached"] == true);
		CHECK(first.Value["clips"][0]["returns"] == "");
		CHECK_FALSE(first.Value.contains("script"));
		CHECK(first.Value["notes"].size() == 1);
		MustCompile(*first.Data);

		// A graph that poses without a state machine is left alone, and every later clip joins the machine beside it.
		const AnimationGraphData plain = Make(BlendJson({ { Idle, 0.0f }, { Walk, 1.5f } }));
		const AnimationGraphEdit::Result beside = MustUse(plain, request);
		CHECK(beside.Value["added"] == false);
		CHECK(beside.Value["reached"] == false);
		CHECK(beside.Value["notes"][0].get<std::string>().find("No state machine poses the character") != std::string::npos);
		for (const AnimationGraphLink& link : plain.Graphs[0].Links)
			CHECK(std::find(beside.Data->Graphs[0].Links.begin(), beside.Data->Graphs[0].Links.end(), link) != beside.Data->Graphs[0].Links.end());
		AnimationGraphMovement::Request later = clips.Ask({ Stroll });
		later.As = AnimationGraphMovement::Purpose::Once;
		CHECK(MustUse(*beside.Data, later).Data->StateMachines.size() == 1);
	}

	TEST_CASE("A gesture lies over the pose on the upper body, later ones join its layer, and foot IK stays last")
	{
		const Ref<Skeleton> person = Person().Rig;
		Clips clips;
		clips.Get(Dance).Duration = 1.0f;
		clips.Get(Stroll).Duration = 1.0f;
		AnimationGraphMovement::Request request = clips.Ask({ Dance });
		request.As = AnimationGraphMovement::Purpose::Gesture;
		const AnimationGraphData before = Make(BlendJson({ { Idle, 0.0f }, { Walk, 1.5f } }));
		CHECK(Use(before, request).Error.find("only its joints tell what is its upper body") != std::string::npos);
		request.Character = person.get();
		CHECK(Use(AnimationGraphData(), request).Error.find("no pose yet") != std::string::npos);
		const AnimationGraphEdit::Result result = MustUse(before, request);
		INFO(result.Value.dump(1, '\t'));
		CHECK(result.Value["added"] == true);
		CHECK(result.Value["reached"] == true);
		CHECK(result.Value["clips"][0]["returns"] == "None");
		MustCompile(*result.Data);
		const AnimationFlowGraph& root = result.Data->Graphs[0];
		const auto comesFrom = [](const AnimationFlowGraph& graph, std::string_view node, std::string_view pin)
		{
			for (const AnimationGraphLink& link : graph.Links)
			{
				if (link.To == node && link.Pin == pin)
					return link.From;
			}
			return std::string();
		};
		const std::string layers = comesFrom(root, "$Result", "Pose");
		CHECK(comesFrom(root, layers, "Base") == "Blend");
		CHECK_FALSE(comesFrom(root, layers, "Layer0").empty());
		REQUIRE(result.Data->BoneMasks.size() == 1);
		const AnimationGraphBoneMask& mask = result.Data->BoneMasks[0];
		CHECK(mask.Name == "UpperBody");
		CHECK(mask.DefaultWeight == 0.0f);
		const JointIndex upper = AnimationGraphMovement::FindUpperBody(*person);
		REQUIRE(upper != c_NoJoint);
		CHECK(mask.Weights.front().Joint == person->GetJointName(upper));
		std::vector<std::string> moved;
		for (const AnimationGraphBoneMaskWeight& weight : mask.Weights)
			moved.push_back(weight.Joint);
		CHECK(moved == std::vector<std::string> { "Spine", "Head", "Arm.L", "Hand.L", "Arm.R", "Hand.R" });

		request = clips.Ask({ Stroll });
		request.As = AnimationGraphMovement::Purpose::Gesture;
		request.Character = person.get();
		const AnimationGraphEdit::Result second = MustUse(*result.Data, request);
		CHECK(second.Data->BoneMasks.size() == 1);
		CHECK(second.Data->StateMachines.size() == result.Data->StateMachines.size());
		CHECK(second.Data->Graphs[0].Links.size() == root.Links.size());
		CHECK(second.Data->StateMachines.back().States.size() == 3);
		CHECK(FindTransition(second.Data->StateMachines.back(), "", "Stroll"));
		MustCompile(*second.Data);

		// A part somebody names, in the same layer with a mask of its own.
		request = clips.Ask({ Run });
		request.Clips[0].Duration = 1.0f;
		request.As = AnimationGraphMovement::Purpose::Gesture;
		request.Character = person.get();
		request.Joint = "Tail";
		CHECK(Use(*second.Data, request).Error == "The character has no joint 'Tail'");
		request.Joint = person->GetJointNames().back();
		const AnimationGraphEdit::Result part = MustUse(*second.Data, request);
		REQUIRE(part.Data->BoneMasks.size() == 2);
		CHECK(part.Data->BoneMasks[1].Weights.size() == 1);
		MustCompile(*part.Data);
	}

	TEST_CASE("A gesture's new layer goes under the foot IK, and beside layers that are for something else")
	{
		const Ref<Skeleton> person = Person().Rig;
		Clips clips;
		clips.Get(Dance).Duration = 1.0f;
		AnimationGraphMovement::Request request = clips.Ask({ Dance });
		request.As = AnimationGraphMovement::Purpose::Gesture;
		request.Character = person.get();
		// A blend whose one layer has no state that does nothing, then the foot IK.
		Json graph = BlendJson({ { Idle, 0.0f }, { Walk, 1.5f } });
		Json& links = graph["Links"];
		links.erase(std::remove_if(links.begin(), links.end(), [](const Json& link) { return link["To"] == "$Result"; }), links.end());
		graph["Nodes"].push_back(ClipJson("Aim", Run, 1.0f));
		graph["Nodes"].push_back(NodeJson("AimLayer", "Layer"));
		Json layers = NodeJson("Layers", "LayerBlend");
		layers["DynamicInputs"] = 1;
		graph["Nodes"].push_back(layers);
		graph["Nodes"].push_back(NodeJson("Feet", "FootIK", { { "LeftFoot", "Foot.L" }, { "RightFoot", "Foot.R" } }));
		for (const Json& link : { LinkJson("Blend", "Layers", "Base"), LinkJson("Aim", "AimLayer", "Input"), LinkJson("AimLayer", "Layers", "Layer0"), LinkJson("Layers", "Feet", "Input"),
			LinkJson("Feet", "$Result", "Pose") })
			links.push_back(link);
		const AnimationGraphData before = Make(graph);
		const AnimationGraphEdit::Result result = MustUse(before, request);
		const AnimationFlowGraph& root = result.Data->Graphs[0];
		const auto comesFrom = [&root](std::string_view node, std::string_view pin)
		{
			const auto link = std::find_if(root.Links.begin(), root.Links.end(), [&](const AnimationGraphLink& item) { return item.To == node && item.Pin == pin; });
			return link != root.Links.end() ? link->From : std::string();
		};
		CHECK(comesFrom("$Result", "Pose") == "Feet");
		CHECK(comesFrom("Feet", "Input") == "Layers");
		CHECK(comesFrom("Layers", "Base") == "Blend");
		CHECK(comesFrom("Layers", "Layer0") == "AimLayer");
		CHECK(comesFrom("AimLayer", "Input") == "Aim");
		const std::string gestures = comesFrom("Layers", "Layer1");
		REQUIRE_FALSE(gestures.empty());
		CHECK(comesFrom(gestures, "Input") == result.Data->StateMachines.back().Node);
		// Without layers of its own the new ones go between the pose and the foot IK.
		Json plain = BlendJson({ { Idle, 0.0f }, { Walk, 1.5f } });
		for (Json& link : plain["Links"])
		{
			if (link["To"] == "$Result")
				link = LinkJson("Blend", "Feet", "Input");
		}
		plain["Links"].push_back(LinkJson("Feet", "$Result", "Pose"));
		plain["Nodes"].push_back(NodeJson("Feet", "FootIK", { { "LeftFoot", "Foot.L" }, { "RightFoot", "Foot.R" } }));
		const AnimationGraphEdit::Result under = MustUse(Make(plain), request);
		const std::vector<AnimationGraphLink>& made = under.Data->Graphs[0].Links;
		const auto into = std::find_if(made.begin(), made.end(), [](const AnimationGraphLink& link) { return link.To == "Feet" && link.Pin == "Input"; });
		REQUIRE(into != made.end());
		CHECK(std::any_of(made.begin(), made.end(), [&](const AnimationGraphLink& link) { return link.From == "Blend" && link.To == into->From && link.Pin == "Base"; }));
		CHECK(std::any_of(made.begin(), made.end(), [](const AnimationGraphLink& link) { return link.From == "Feet" && link.To == "$Result"; }));
	}

	TEST_CASE("A clip closes when it ends in the pose it starts in, wherever it carries the character")
	{
		const Person person;
		const JointIndex head = person.Rig->FindJoint("Head");
		REQUIRE(head != c_NoJoint);
		// The body goes down by `down` and ahead by `ahead`.
		const auto make = [&](float down, float ahead)
		{
			const JointIndex root = person.Rig->GetRootMotionJoint() != c_NoJoint ? person.Rig->GetRootMotionJoint() : 0;
			const glm::vec3 rest = person.Rig->GetRestPose()[root].Translation;
			AnimationChannelData channel;
			channel.Target = person.Rig->GetJointName(root);
			channel.Path = AnimationPath::Translation;
			channel.Times = { 0.0f, 0.5f, 1.0f };
			for (const glm::vec3& at : { rest, rest - glm::vec3(0.0f, 0.4f, 0.0f), rest + glm::vec3(0.0f, -down, ahead) })
				channel.Values.insert(channel.Values.end(), { at.x, at.y, at.z });
			const Ref<AnimationClip> clip = AnimationClip::Create("Clip", { channel });
			REQUIRE(clip);
			return clip;
		};
		CHECK(AnimationGraphMovement::Closes(*make(0.0f, 0.0f), *person.Rig));
		CHECK(AnimationGraphMovement::Closes(*make(0.0f, 2.0f), *person.Rig));
		CHECK(AnimationGraphMovement::Closes(*make(0.02f, 0.0f), *person.Rig));
		CHECK_FALSE(AnimationGraphMovement::Closes(*make(0.4f, 0.0f), *person.Rig));
	}

	TEST_CASE("The lines that start a clip reach the animator from the entity that has the script")
	{
		Scene scene;
		const auto addScript = [](Entity entity) { entity.AddComponent<ScriptComponent>().Scripts.push_back(ScriptEntry { "Mover" }); };
		Entity player = scene.CreateEntity("Player");
		scene.SetParent(scene.CreateEntity("Camera Arm"), player);
		Entity body = scene.CreateEntity("Body");
		scene.SetParent(body, player);
		Entity robot = scene.CreateEntity("Ro\"bot");
		scene.SetParent(robot, body);
		const auto find = [&]() { return AnimationGraphMovement::FindScriptReach(scene, robot); };
		CHECK(AnimationGraphMovement::FindScriptReach(scene, Entity()).Entity.empty());
		// Nobody has a script yet: the character's own is where the line works as it is.
		CHECK(find().Entity == "Ro\"bot");
		CHECK(find().Animator == "GetEntity().GetAnimator()");
		addScript(player);
		CHECK(find().Entity == "Player");
		CHECK(find().ID == player.GetUUID());
		CHECK(find().Animator == "Strata::Scene::FindEntityByName(\"Ro\\\"bot\").GetAnimator()");
		// Another one of that name came first: the way down from the script instead.
		robot.GetComponent<NameComponent>().Name = "Camera Arm";
		robot.MarkModified<NameComponent>();
		CHECK(find().Animator == "GetEntity().GetChildren()[1].GetChildren()[0].GetAnimator()");
		addScript(robot);
		CHECK(find().Entity == "Camera Arm");
		CHECK(find().ID == robot.GetUUID());
		CHECK(find().Animator == "GetEntity().GetAnimator()");
		// The one that moves the character comes before the one on its model.
		player.AddComponent<CharacterControllerComponent>();
		CHECK(find().Entity == "Player");
	}

	TEST_CASE("The upper body begins above the joint the legs hang from")
	{
		// Also with the feet hanging from the root, and with helper joints in the legs.
		for (const PersonOptions& options : { PersonOptions(), PersonOptions { .Detached = true }, PersonOptions { .Twisted = true }, PersonOptions { .Left = "Left", .Right = "Right" } })
		{
			const Person person(options);
			const JointIndex upper = AnimationGraphMovement::FindUpperBody(*person.Rig);
			REQUIRE(upper != c_NoJoint);
			CHECK(person.Rig->GetJointName(upper) == "Spine");
		}
		// A figure without two sides has none.
		CHECK(AnimationGraphMovement::FindUpperBody(*CreateArmSkeleton()) == c_NoJoint);
	}
}
