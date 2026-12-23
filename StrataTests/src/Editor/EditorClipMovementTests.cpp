#include <doctest/doctest.h>

#include "Animation/GraphTestHarness.h"
#include "Animation/RobotGaitKeys.h"
#include "Editor/CommandTestUtils.h"
#include "TestHelpers.h"

#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr const char* c_WalkClip = "57D5825B3AB8DCFD";
	constexpr const char* c_DanceClip = "D2261DDA1C78AC15";
	constexpr const char* c_RobotGraph = "Animations/Robot.stanimator";

	// A copy of the Third-Person sample whose robot has two clips from Blender, a step to the left and one back, and the
	// mirror image of the first.
	struct RobotHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		std::filesystem::path Project;

		RobotHarness()
		{
			std::string error;
			Project = CopySampleProject("ThirdPerson", &error);
			REQUIRE_MESSAGE(!Project.empty(), error);
			WriteRobotClips(Project, { CreateRobotGait("StrafeLeft", { .Velocity = glm::vec2(2.5f, 0.05f), .Start = 0.3f, .Lift = 0.4f }),
				CreateMirroredClip("StrafeRight", "StrafeLeft"), CreateRobotGait("Back", { .Velocity = glm::vec2(0.0f, -2.5f), .Lift = 0.4f }),
				CreateRobotGait("Stride", { .Velocity = glm::vec2(0.0f, 3.9f), .Lift = 0.4f }) });
			Run("project.open", { { "path", FileSystem::ToUTF8(Project) } });
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return RunCommandToCompletion(Context, Commands, name, parameters);
		}

		EditorCommandResult Try(std::string_view name, const nlohmann::json& parameters)
		{
			return CompleteCommand(Context, Commands.Execute(Context, name, parameters));
		}

		// The handle of a clip of the robot, by its name.
		std::string FindClip(const std::string& name)
		{
			const nlohmann::json model = Run("animation.info", { { "asset", "Models/Robot/RobotExpressive.glb" } });
			for (const nlohmann::json& clip : model["clips"])
			{
				if (clip["name"] == name)
					return clip["asset"].get<std::string>();
			}
			FAIL_CHECK("The robot has no clip ", name);
			return {};
		}

		nlohmann::json UseForMoving(const std::vector<std::string>& clips, const char* controller = c_RobotGraph)
		{
			return Run("animgraph.useClip", { { "controller", controller }, { "clips", clips }, { "as", "Moving" } });
		}

		nlohmann::json GetDocument(const char* controller = c_RobotGraph)
		{
			return Run("animgraph.info", { { "controller", controller } })["document"];
		}

		// Plays a graph's document on the robot, at the size and in the state the sample's player has on the ground.
		GraphTestHarness Play(const nlohmann::json& document)
		{
			EditorAssetManager& assets = *Context.GetAssetManager();
			Ref<const AnimationGraphDefinition> definition = GraphTestHarness::Compile(document);
			std::vector<Ref<Asset>> resources;
			for (const AnimationGraphResource& resource : definition->GetResources())
			{
				Ref<Asset> asset = assets.LoadAssetSync(resource.Handle);
				// A clip setup plays once it is bound to its clip, as the animation system gives it to graphs.
				if (const Ref<AnimationClipSetup> setup = std::dynamic_pointer_cast<AnimationClipSetup>(asset))
					asset = std::const_pointer_cast<AnimationClipSetup>(setup->GetBound(std::dynamic_pointer_cast<AnimationClip>(assets.LoadAssetSync(setup->GetClip()))));
				REQUIRE(asset);
				resources.push_back(std::move(asset));
			}
			Ref<const Skeleton> skeleton;
			for (const AssetHandle asset : assets.GetImportInfo(assets.GetMetadata(*UUIDFromJson(nlohmann::json(c_WalkClip)))->Parent).SubAssets)
			{
				if (assets.GetAssetType(asset) == AssetType::Skeleton)
					skeleton = std::dynamic_pointer_cast<Skeleton>(assets.LoadAssetSync(asset));
			}
			REQUIRE(skeleton);
			GraphTestHarness harness(std::move(definition), std::move(skeleton), resources);
			harness.SetWorldTransform(AnimationTransform { .Scale = 0.4f });
			return harness;
		}
	};

	// The node with an id anywhere in a graph document.
	const nlohmann::json* FindNode(const nlohmann::json& json, const std::string& id)
	{
		if (json.is_object() && json.contains("Id") && json["Id"] == id && json.contains("Type"))
			return &json;
		if (json.is_structured())
		{
			for (const nlohmann::json& child : json)
			{
				if (const nlohmann::json* found = FindNode(child, id))
					return found;
			}
		}
		return nullptr;
	}

}

TEST_SUITE("Editor.ClipMovement")
{
	TEST_CASE("clip.analyze tells the steps of a clip, its setup and a clip from Blender, and why a dance has none")
	{
		RobotHarness harness;
		const nlohmann::json walk = harness.Run("clip.analyze", { { "clip", c_WalkClip } });
		CHECK(walk["name"] == "Walking");
		CHECK(walk["steps"] == true);
		CHECK(walk["stored"] == false); // The model's own clips raise no new events
		CHECK(walk["direction"] == "forward");
		CHECK(walk["feet"].size() == 4);
		CHECK(walk["groundSpeed"].get<float>() == doctest::Approx(3.7f).epsilon(0.03));
		CHECK(harness.Run("clip.analyze", { { "clip", "Animations/Robot.Walk.stclip" } }) == walk);

		const nlohmann::json left = harness.Run("clip.analyze", { { "clip", harness.FindClip("StrafeLeft") } });
		CHECK(left["direction"] == "left");
		CHECK(left["stored"] == true);
		CHECK(left["groundVelocity"][0].get<float>() == doctest::Approx(2.5f).epsilon(0.02));
		const nlohmann::json right = harness.Run("clip.analyze", { { "clip", harness.FindClip("StrafeRight") } });
		CHECK(right["direction"] == "right");
		CHECK(right["groundSpeed"].get<float>() == doctest::Approx(left["groundSpeed"].get<float>()).epsilon(0.01));
		CHECK(harness.Run("clip.analyze", { { "clip", harness.FindClip("Back") } })["direction"] == "back");

		const nlohmann::json dance = harness.Run("clip.analyze", { { "clip", c_DanceClip } });
		CHECK(dance["steps"] == false);
		CHECK(dance["reason"] == "A foot never lifts");
		CHECK_FALSE(dance.contains("feet"));
		CHECK(harness.Try("clip.analyze", { { "clip", "Animations/Robot.stanimator" } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK_FALSE(harness.Context.GetUndoStack().CanUndo());
	}
	TEST_CASE("animgraph.useClip turns the robot's blend by speed into one by direction, in one undo step")
	{
		RobotHarness harness;
		const nlohmann::json before = harness.GetDocument();
		const nlohmann::json used = harness.UseForMoving({ harness.FindClip("StrafeLeft"), harness.FindClip("StrafeRight"), harness.FindClip("Back") });
		INFO(used.dump(1, '\t'));
		CHECK(used["state"] == "Move");
		CHECK(used["added"] == true);
		CHECK(used["compiles"] == true);
		CHECK(used["parameters"] == nlohmann::json({ { "side", "Side" }, { "forward", "Forward" } }));
		REQUIRE(used["clips"].size() == 3);
		// The feet cover a metre a second at the robot's size; the walk's 3 would take three times that, so they go at twice.
		std::map<std::string, glm::vec2> points;
		for (const nlohmann::json& clip : used["clips"])
		{
			points[clip["name"].get<std::string>()] = glm::vec2(clip["side"].get<float>(), clip["forward"].get<float>());
			CHECK(clip["playingSpeed"].get<float>() == doctest::Approx(2.0f).epsilon(0.01));
		}
		CHECK(glm::length(points["StrafeLeft"] - glm::vec2(-2.0f, 0.0f)) < 0.05f);
		CHECK(glm::length(points["StrafeRight"] - glm::vec2(2.0f, 0.0f)) < 0.05f);
		CHECK(glm::length(points["Back"] - glm::vec2(0.0f, -2.0f)) < 0.05f);

		const nlohmann::json after = harness.GetDocument();
		const nlohmann::json* blend = FindNode(after, "MoveBlend");
		REQUIRE(blend);
		CHECK((*blend)["Type"] == "Blend2D");
		CHECK_FALSE(FindNode(after, "SpeedValue"));
		CHECK_FALSE(FindNode(after, "SpeedEase"));
		// The transitions still read Speed, which the player's script sets.
		CHECK(std::any_of(after["Parameters"].begin(), after["Parameters"].end(), [](const nlohmann::json& parameter) { return parameter["Name"] == "Speed" && !parameter.contains("Fill"); }));
		CHECK(std::any_of(after["Parameters"].begin(), after["Parameters"].end(), [](const nlohmann::json& parameter) { return parameter["Name"] == "Side" && parameter["Fill"] == "SidewaysSpeed"; }));

		// Every clip starts on the walk's foot, the mirrored one too.
		for (const nlohmann::json& clip : used["clips"])
		{
			const nlohmann::json* node = FindNode(after, clip["node"].get<std::string>());
			REQUIRE(node);
			CHECK((*node)["Properties"]["MatchGroundSpeed"].get<float>() == doctest::Approx(2.0f).epsilon(0.02));
			CHECK((*node)["Properties"]["SampleRootMotion"] == false); // As the walk
			const Ref<AnimationClip> loaded = AssetManager::LoadAssetSync<AnimationClip>(*UUIDFromJson(clip["clip"]));
			REQUIRE(loaded);
			CHECK(loaded->GetSyncTrack().GetEventIDWithoutOffset((*node)["Properties"]["StartSyncEventOffset"].get<int32_t>()) == MakeAnimationID("LeftFootDown"));
		}

		// One step.
		harness.Run("edit.undo");
		CHECK(harness.GetDocument() == before);
		CHECK_FALSE(harness.Context.GetUndoStack().CanUndo());
		harness.Run("edit.redo");
		CHECK(harness.GetDocument() == after);
	}

	TEST_CASE("The robot walks ahead in the converted graph as it did")
	{
		RobotHarness harness;
		const nlohmann::json original = harness.GetDocument();
		harness.UseForMoving({ harness.FindClip("StrafeLeft"), harness.FindClip("StrafeRight"), harness.FindClip("Back") });
		const nlohmann::json converted = harness.GetDocument();
		// The walk now plays at the rate its stride asks for, not at the hand-set one: apart from that nothing changed.
		nlohmann::json adjusted = original;
		for (const char* id : { "WalkClip", "RunClip" })
		{
			const nlohmann::json* matched = FindNode(converted, id);
			nlohmann::json* node = const_cast<nlohmann::json*>(FindNode(adjusted, id));
			REQUIRE(matched);
			REQUIRE(node);
			const float covered = harness.Run("clip.analyze", { { "clip", (*node)["Properties"]["Clip"] } })["groundSpeed"].get<float>() * 0.4f;
			(*node)["Properties"]["Speed"] = (*matched)["Properties"]["MatchGroundSpeed"].get<float>() / covered;
		}
		constexpr float c_Step = 1.0f / 60.0f;
		// The largest difference of a joint, its translation (model units) and rotation (radians) together, walking from a stand.
		const auto measure = [&](const nlohmann::json& document)
		{
			GraphTestHarness before = harness.Play(document);
			GraphTestHarness after = harness.Play(converted);
			for (GraphTestHarness* graph : { &before, &after })
			{
				graph->SetFloat("Speed", 3.0f);
				graph->SetBool("Grounded", true);
			}
			after.SetFloat("Forward", 3.0f);
			float worst = 0.0f;
			for (float time = 0.0f; time < 1.0f; time += c_Step)
			{
				before.Update(c_Step);
				after.Update(c_Step);
				for (size_t joint = 0; joint < before.GetPose().size(); joint++)
				{
					const JointPose& one = before.GetPose()[joint];
					const JointPose& other = after.GetPose()[joint];
					// The rotation between them, in radians (a quaternion and its negative are the same).
					worst = std::max(worst, glm::length(one.Translation - other.Translation) + 2.0f * std::asin(std::min(glm::length(glm::vec3(
						(glm::conjugate(one.Rotation) * other.Rotation).x, (glm::conjugate(one.Rotation) * other.Rotation).y, (glm::conjugate(one.Rotation) * other.Rotation).z)), 1.0f)));
				}
			}
			return worst;
		};
		const float walking = measure(adjusted);
		MESSAGE("Largest joint difference in a second of walking from a stand: ", walking, ", and ", measure(original), " with the hand-set rate");
		CHECK(walking < 1.0e-3f);
	}

	TEST_CASE("In the converted graph the lower foot goes with the ground, ahead, back and to both sides")
	{
		RobotHarness harness;
		const nlohmann::json before = harness.GetDocument();
		harness.UseForMoving({ harness.FindClip("StrafeLeft"), harness.FindClip("StrafeRight"), harness.FindClip("Back") });
		const nlohmann::json after = harness.GetDocument();
		// How fast the lower foot goes over the ground below a robot that moves this way (side to its right), on average.
		const auto measureSlide = [&](const nlohmann::json& document, float side, float forward)
		{
			GraphTestHarness graph = harness.Play(document);
			graph.SetFloat("Speed", glm::length(glm::vec2(side, forward)));
			if (&document == &after)
			{
				graph.SetFloat("Side", side);
				graph.SetFloat("Forward", forward);
			}
			constexpr float c_Step = 1.0f / 120.0f;
			const std::vector<JointIndex> feet = { graph.GetSkeleton().FindJoint("Foot.L"), graph.GetSkeleton().FindJoint("Foot.R") };
			REQUIRE(feet[0] != c_NoJoint);
			REQUIRE(feet[1] != c_NoJoint);
			std::vector<glm::mat4> model(graph.GetSkeleton().GetJointCount());
			const auto place = [&](JointIndex foot)
			{
				graph.GetSkeleton().ComputeModelTransforms(graph.GetPose(), model);
				return glm::vec3(model[foot][3]) * 0.4f;
			};
			for (float time = 0.0f; time < 1.0f; time += c_Step) // Into the state, and the eases
				graph.Update(c_Step);
			glm::vec2 covered(0.0f);
			float seconds = 0.0f;
			glm::vec3 last[2] = { place(feet[0]), place(feet[1]) };
			for (float time = 0.0f; time < 2.0f; time += c_Step)
			{
				graph.Update(c_Step);
				const glm::vec3 now[2] = { place(feet[0]), place(feet[1]) };
				const size_t planted = now[0].y < now[1].y ? 0 : 1;
				covered += glm::vec2(now[planted].x - last[planted].x, now[planted].z - last[planted].z);
				seconds += c_Step;
				last[0] = now[0];
				last[1] = now[1];
			}
			// The foot goes back under the body as fast as the body goes on.
			const glm::vec2 slide = covered / seconds + glm::vec2(-side, forward);
			MESSAGE("Slide at ", side, " aside and ", forward, " ahead: ", glm::length(slide), " m/s");
			return glm::length(slide);
		};
		// No worse than the speed set by hand before. (A run has no planted foot most of the time.)
		CHECK(measureSlide(after, 0.0f, 3.0f) < measureSlide(before, 0.0f, 3.0f) + 0.02f);
		CHECK(measureSlide(after, -2.0f, 0.0f) < 0.2f);
		CHECK(measureSlide(after, 2.0f, 0.0f) < 0.2f);
		CHECK(measureSlide(after, 0.0f, -2.0f) < 0.2f);
	}

	TEST_CASE("animgraph.useClip adds to a graph it already converted, and gives a longer stride the place of the walk")
	{
		RobotHarness harness;
		harness.UseForMoving({ harness.FindClip("StrafeLeft") });
		const nlohmann::json second = harness.UseForMoving({ harness.FindClip("StrafeRight"), harness.FindClip("Back") });
		CHECK(second["added"] == true);
		CHECK(second["parameters"]["side"] == "Side");
		const nlohmann::json document = harness.GetDocument();
		const nlohmann::json* blend = FindNode(document, "MoveBlend");
		REQUIRE(blend);
		CHECK((*blend)["DynamicInputs"].size() == 6); // Idle, walk, run and three
		CHECK(std::count_if(document["Parameters"].begin(), document["Parameters"].end(), [](const nlohmann::json& parameter) { return parameter.contains("Fill"); }) == 2);
		const EditorCommandResult again = harness.Try("animgraph.useClip", { { "controller", c_RobotGraph }, { "clips", { harness.FindClip("Back") } }, { "as", "Moving" } });
		CHECK(again.ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(again.Error.find("already moves with 'Back'") != std::string::npos);

		const nlohmann::json stride = harness.UseForMoving({ harness.FindClip("Stride") });
		REQUIRE(stride["clips"].size() == 1);
		CHECK(stride["clips"][0]["node"] == "WalkClip");
		CHECK(stride["clips"][0]["replaces"] == "Walking");
		CHECK(stride["clips"][0]["forward"].get<float>() == doctest::Approx(3.0f));
		INFO(stride["notes"].dump());
		CHECK(stride["notes"].size() == 1);
	}

	TEST_CASE("animgraph.useClip leaves a graph it does not understand alone and gives the clips a state of their own")
	{
		RobotHarness harness;
		harness.Run("animgraph.create", { { "path", "Animations/Empty.stanimator" } });
		const nlohmann::json fresh = harness.UseForMoving({ harness.FindClip("StrafeLeft"), harness.FindClip("StrafeRight") }, "Animations/Empty.stanimator");
		CHECK(fresh["added"] == false);
		CHECK(fresh["state"] == "Moving");
		CHECK(fresh["compiles"] == true);
		CHECK(fresh["notes"][0].get<std::string>().find("size is not known") != std::string::npos);

		// A state machine whose states only play clips: a state beside them, theirs unchanged.
		harness.Run("animgraph.create", { { "path", "Animations/Dancer.stanimator" } });
		harness.Run("animgraph.addNode", { { "controller", "Animations/Dancer.stanimator" }, { "type", "StateMachine" }, { "id", "Machine" } });
		harness.Run("animgraph.connect", { { "controller", "Animations/Dancer.stanimator" }, { "from", "Machine" }, { "to", "$Result" }, { "pin", "Pose" } });
		harness.Run("animgraph.addNode", { { "controller", "Animations/Dancer.stanimator" }, { "graph", "State" }, { "type", "Clip" }, { "id", "DanceClip" }, { "properties", { { "Clip", c_DanceClip } } } });
		harness.Run("animgraph.connect", { { "controller", "Animations/Dancer.stanimator" }, { "from", "DanceClip" }, { "to", "$Result" }, { "pin", "Pose" } });
		const nlohmann::json before = harness.GetDocument("Animations/Dancer.stanimator");
		const nlohmann::json one = harness.UseForMoving({ harness.FindClip("StrafeLeft") }, "Animations/Dancer.stanimator");
		CHECK(one["added"] == false);
		CHECK(one["state"] == "Moving");
		CHECK(one["compiles"] == true);
		CHECK_FALSE(one.contains("parameters")); // One clip needs no blend
		CHECK(one["notes"].dump().find("Add transitions to it") != std::string::npos);
		const nlohmann::json after = harness.GetDocument("Animations/Dancer.stanimator");
		const nlohmann::json& states = (*FindNode(after, "Machine"))["StateMachine"]["States"];
		REQUIRE(states.size() == 2);
		CHECK(states[0] == (*FindNode(before, "Machine"))["StateMachine"]["States"][0]);
		harness.Run("edit.undo");
		CHECK(harness.GetDocument("Animations/Dancer.stanimator") == before);
	}

	TEST_CASE("animgraph.useClip refuses what cannot be used, with the reason and without an undo step")
	{
		RobotHarness harness;
		const std::string left = harness.FindClip("StrafeLeft");
		const auto refuse = [&](const nlohmann::json& changes)
		{
			nlohmann::json parameters = { { "controller", c_RobotGraph }, { "clips", { left } }, { "as", "Moving" } };
			parameters.update(changes);
			const EditorCommandResult result = harness.Try("animgraph.useClip", parameters);
			CHECK_FALSE(result.Success);
			CHECK(result.ErrorKind == EditorCommandError::InvalidParameters);
			return result.Error;
		};
		CHECK(refuse({ { "clips", { c_DanceClip } } }).find("A foot never lifts") != std::string::npos);
		CHECK(refuse({ { "clips", { left, left } } }).find("named twice") != std::string::npos);
		CHECK_FALSE(refuse({ { "clips", nlohmann::json::array() } }).empty());
		CHECK(refuse({ { "clips", { "Models/Robot/RobotExpressive.glb" } } }).find("not an animation clip") != std::string::npos);
		CHECK(refuse({ { "state", "Nowhere" } }).find("no state 'Nowhere'") != std::string::npos);
		CHECK(refuse({ { "state", "Jump" } }).find("does not blend clips by speed") != std::string::npos);
		CHECK_FALSE(refuse({ { "as", "Reacting" } }).empty());
		CHECK_FALSE(harness.Context.GetUndoStack().CanUndo());
	}
}
