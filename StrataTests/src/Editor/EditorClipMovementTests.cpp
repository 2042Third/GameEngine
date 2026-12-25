#include <doctest/doctest.h>

#include "Animation/GraphTestHarness.h"
#include "Animation/RobotGaitKeys.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/SampleImports.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#include "Editor/AnimationGraphMovement.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Animation/Graph/Blend2DNode.h>
#include <Strata/Animation/Graph/ClipNode.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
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

		// `today`: the sample as it is, with its own steps to the side and back, and the clips somebody made besides.
		explicit RobotHarness(bool today = false, std::vector<ModelClip> made = {})
		{
			std::string error;
			Project = CopySampleProject("ThirdPerson", &error);
			REQUIRE_MESSAGE(!Project.empty(), error);
			if (today)
			{
				if (!made.empty())
					AddRobotClips(Project, std::move(made));
				Open();
				return;
			}
			MakeOlderThirdPerson(Project);
			WriteRobotClips(Project, { CreateRobotGait("StrafeLeft", { .Velocity = glm::vec2(2.5f, 0.05f), .Start = 0.3f, .Lift = 0.4f }),
				CreateMirroredClip("StrafeRight", "StrafeLeft"), CreateRobotGait("Back", { .Velocity = glm::vec2(0.0f, -2.5f), .Lift = 0.4f }),
				CreateRobotGait("Stride", { .Velocity = glm::vec2(0.0f, 3.9f), .Lift = 0.4f }), CreateRobotGait("Creep", { .Velocity = glm::vec2(1.2f, 0.0f), .Lift = 0.4f }) });
			Open();
		}

		void Open()
		{
			SampleImports::Give(Project);
			Run("project.open", { { "path", FileSystem::ToUTF8(Project) } });
			SampleImports::Keep(Project);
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

	bool HasParameter(const nlohmann::json& document, std::string_view name)
	{
		const nlohmann::json& parameters = document["Parameters"];
		return std::any_of(parameters.begin(), parameters.end(), [name](const nlohmann::json& parameter) { return parameter["Name"] == name; });
	}

	// How fast the lower foot goes over the ground below a robot that moves this way (side to its right), on average.
	float MeasureSlide(RobotHarness& harness, const nlohmann::json& document, float side, float forward)
	{
		GraphTestHarness graph = harness.Play(document);
		if (HasParameter(document, "Speed"))
			graph.SetFloat("Speed", glm::length(glm::vec2(side, forward)));
		if (HasParameter(document, "Side"))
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
		MESSAGE("Slide at ", side, " aside and ", forward, " ahead: ", glm::length(slide), " m/s; the foot covers ", -covered.x / seconds, " and ", covered.y / seconds);
		return glm::length(slide);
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

		harness.Run("project.close");
		CHECK(harness.Try("clip.analyze", { { "clip", c_WalkClip } }).Error.find("No project is open") != std::string::npos);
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

	TEST_CASE("The robot walks and runs ahead in the converted graph as it did, but for how it eases from a stand")
	{
		RobotHarness harness;
		const nlohmann::json original = harness.GetDocument();
		harness.UseForMoving({ harness.FindClip("StrafeLeft"), harness.FindClip("StrafeRight"), harness.FindClip("Back") });
		// As the Blend1D did, the idle takes part in the steps' cycle here, and slows them (the next test has it as it is made).
		nlohmann::json converted = harness.GetDocument();
		nlohmann::json* blended = const_cast<nlohmann::json*>(FindNode(converted, "MoveBlend"));
		REQUIRE(blended);
		CHECK((*blended)["Properties"]["KeepStepPace"] == true);
		(*blended)["Properties"]["KeepStepPace"] = false;
		// The walk now plays at the rate its stride asks for, not at the hand-set one: apart from that nothing changed.
		nlohmann::json adjusted = original;
		for (const char* id : { "WalkClip", "RunClip" })
		{
			const nlohmann::json* matched = FindNode(converted, id);
			nlohmann::json* node = const_cast<nlohmann::json*>(FindNode(adjusted, id));
			REQUIRE(matched);
			REQUIRE(node);
			const float covered = harness.Run("clip.analyze", { { "clip", (*node)["Properties"]["Clip"] } })["groundSpeed"].get<float>() * 0.4f;
			const float pace = (*matched)["Properties"]["MatchGroundSpeed"].get<float>();
			(*node)["Properties"]["Speed"] = pace / covered;
			// Each stays at the speed the person gave it.
			CHECK(pace == (std::string_view(id) == "WalkClip" ? 3.0f : 6.5f));
			const nlohmann::json& sources = (*FindNode(converted, "MoveBlend"))["DynamicInputs"];
			CHECK(std::any_of(sources.begin(), sources.end(), [pace](const nlohmann::json& source) { return source["X"] == 0.0f && source["Y"] == pace; }));
			GraphTestHarness graph = harness.Play(converted);
			graph.SetBool("Grounded", true);
			graph.SetFloat("Speed", pace);
			graph.SetFloat("Forward", pace);
			for (int update = 0; update < 60; update++)
				graph.Update(1.0f / 60.0f);
			const auto* playing = static_cast<const ClipNode*>(graph.GetInstance().GetNode(graph.GetDefinition().FindNode(id)));
			REQUIRE(playing);
			CHECK(playing->GetPlaybackSpeed() * covered == doctest::Approx(pace).epsilon(0.01));
		}
		constexpr float c_Step = 1.0f / 60.0f;
		struct Difference
		{
			float Pose = 0.0f; // The largest of a joint, its translation (model units) and rotation (radians) together
			float Lag = 0.0f;  // Seconds between the strides
		};
		const auto measure = [&](const nlohmann::json& document, const std::vector<float>& speeds)
		{
			GraphTestHarness before = harness.Play(document);
			GraphTestHarness after = harness.Play(converted);
			before.SetBool("Grounded", true);
			after.SetBool("Grounded", true);
			const PoseNode* strides[2] = {};
			for (GraphTestHarness* graph : { &before, &after })
				strides[graph == &after ? 1 : 0] = static_cast<const PoseNode*>(graph->GetInstance().GetNode(graph->GetDefinition().FindNode("MoveBlend")));
			REQUIRE(strides[0]);
			REQUIRE(strides[1]);
			Difference worst;
			for (const float target : speeds)
			{
				before.SetFloat("Speed", target);
				after.SetFloat("Speed", target);
				after.SetFloat("Forward", target);
				for (float time = 0.0f; time < 1.4f; time += c_Step)
				{
					before.Update(c_Step);
					after.Update(c_Step);
					if (target > 0.0f)
					{
						const float apart = std::abs(strides[0]->GetCurrentTime() - strides[1]->GetCurrentTime());
						worst.Lag = std::max(worst.Lag, std::min(apart, 1.0f - apart) * strides[0]->GetDuration());
					}
					for (size_t joint = 0; joint < before.GetPose().size(); joint++)
					{
						const JointPose& one = before.GetPose()[joint];
						const JointPose& other = after.GetPose()[joint];
						// The rotation between them, in radians (a quaternion and its negative are the same).
						const glm::quat between = glm::conjugate(one.Rotation) * other.Rotation;
						worst.Pose = std::max(worst.Pose, glm::length(one.Translation - other.Translation)
							+ 2.0f * std::asin(std::min(glm::length(glm::vec3(between.x, between.y, between.z)), 1.0f)));
					}
				}
			}
			MESSAGE(std::string(speeds.size() == 1 ? "Moving at " : "From a stand to "), *std::max_element(speeds.begin(), speeds.end()), " m/s the joints differ by ", worst.Pose, ", the strides by ", worst.Lag, " s");
			return worst;
		};
		for (const float speed : { 1.5f, 3.0f, 4.75f, 6.5f })
		{
			CAPTURE(speed);
			// Once moving, the same poses.
			CHECK(measure(adjusted, { speed }).Pose < 1.0e-3f);
			// The new parameters ease evenly (they change every frame), not as the curve the person chose for Speed, so a start and a
			// stop take the strides a moment apart: 25 ms at most were measured, less than two frames of the game.
			CHECK(measure(adjusted, { 0.0f, speed, 0.0f }).Lag < 0.035f);
		}
		// With the paces of before.
		measure(original, { 0.0f, 3.0f, 0.0f });
	}

	TEST_CASE("In the converted graph the lower foot goes with the ground to both sides and back, on the diagonals too, and ahead no worse than before")
	{
		RobotHarness harness;
		const nlohmann::json before = harness.GetDocument();
		harness.UseForMoving({ harness.FindClip("StrafeLeft"), harness.FindClip("StrafeRight"), harness.FindClip("Back") });
		const nlohmann::json after = harness.GetDocument();
		const auto measureSlide = [&harness](const nlohmann::json& document, float side, float forward) { return MeasureSlide(harness, document, side, forward); };
		// No worse than the speed set by hand before. (A run has no planted foot most of the time.)
		CHECK(measureSlide(after, 0.0f, 3.0f) < measureSlide(before, 0.0f, 3.0f) + 0.02f);
		CHECK(measureSlide(after, -2.0f, 0.0f) < 0.2f);
		CHECK(measureSlide(after, 2.0f, 0.0f) < 0.2f);
		CHECK(measureSlide(after, 0.0f, -2.0f) < 0.2f);
		// Slower than a clip's place it blends with Idle, whose slow cycle does not hold the steps up: the shorter steps cover the
		// ground, where the blend by speed nearly stopped the legs and slid.
		for (const float share : { 0.4f, 0.7f })
		{
			CAPTURE(share);
			CHECK(measureSlide(before, 0.0f, 3.0f * share) > 2.0f * share);
			CHECK(measureSlide(after, 0.0f, 3.0f * share) < 0.75f * share); // The walk itself: 0.68 at 3 m/s
			CHECK(measureSlide(after, -2.0f * share, 0.0f) < 0.3f);
			CHECK(measureSlide(after, 0.0f, -2.0f * share) < 0.3f);
		}
		// Between two of them their clips blend, never Idle: no pose of a standing robot while it moves.
		const float unit = std::sqrt(0.5f);
		for (const float speed : { 2.0f, 3.0f })
		{
			for (const glm::vec2 way : { glm::vec2(-unit, unit), glm::vec2(unit, unit), glm::vec2(-unit, -unit), glm::vec2(unit, -unit) })
			{
				CAPTURE(speed);
				CAPTURE(way.x);
				CAPTURE(way.y);
				const float slide = measureSlide(after, way.x * speed, way.y * speed);
				// At their own pace two of them together step about right. Faster than they can (and the run has no planted foot most
				// of the time) a diagonal needs a clip of its own.
				if (speed == 2.0f)
					CHECK(slide < (way.y > 0.0f ? 1.1f : 0.8f));
				GraphTestHarness graph = harness.Play(after);
				graph.SetBool("Grounded", true);
				graph.SetFloat("Speed", speed);
				graph.SetFloat("Side", way.x * speed);
				graph.SetFloat("Forward", way.y * speed);
				for (int update = 0; update < 60; update++)
					graph.Update(1.0f / 60.0f);
				const auto* blend = static_cast<const Blend2DNode*>(graph.GetInstance().GetNode(graph.GetDefinition().FindNode("MoveBlend")));
				REQUIRE(blend);
				const nlohmann::json& sources = (*FindNode(after, "MoveBlend"))["DynamicInputs"];
				std::vector<float> weights(sources.size());
				blend->GetWeights().GetSourceWeights(weights);
				for (size_t source = 0; source < sources.size(); source++)
				{
					if (sources[source]["X"] == 0.0f && sources[source]["Y"] == 0.0f)
						CHECK(weights[source] < 1.0e-3f);
				}
			}
		}
	}

	TEST_CASE("The sample's robot steps to the side and back over the ground, at the speed its player aims with and slower")
	{
		RobotHarness harness(true);
		const nlohmann::json document = harness.GetDocument();
		REQUIRE(HasParameter(document, "Side"));
		CHECK((*FindNode(document, "MoveBlend"))["Properties"]["KeepStepPace"] == true);
		// ThirdPersonPlayer::StrafeSpeed.
		constexpr float c_StrafeSpeed = 1.9f;
		for (const float speed : { c_StrafeSpeed, c_StrafeSpeed * 0.5f })
		{
			CAPTURE(speed);
			// As the walk's do, which they were made from: the average takes in the moments a foot lands and leaves. Measured, as shares
			// of the speed: 0.24 and 0.21 to the sides, 0.24 back and 0.21 ahead, at either speed.
			for (const glm::vec2 way : { glm::vec2(-1.0f, 0.0f), glm::vec2(1.0f, 0.0f), glm::vec2(0.0f, -1.0f), glm::vec2(0.0f, 1.0f) })
				CHECK(MeasureSlide(harness, document, way.x * speed, way.y * speed) < 0.25f * speed);
		}
		// Its steps sound, as the walk's do.
		for (const char* setup : { "StepLeft", "StepRight", "StepBack" })
		{
			const nlohmann::json clip = harness.Run("clip.analyze", { { "clip", std::string("Animations/Robot.") + setup + ".stclip" } });
			CHECK(clip["steps"] == true);
			const std::optional<std::string> content = FileSystem::ReadText(harness.Project / "Assets" / "Animations" / (std::string("Robot.") + setup + ".stclip"));
			REQUIRE(content);
			CHECK(content->find("Footstep") != std::string::npos);
		}
	}

	TEST_CASE("Somebody's own steps take the place of the sample's, both sides, and one undo brings the sample's back")
	{
		RobotHarness harness(true, { CreateRobotGait("StrafeLeft", { .Velocity = glm::vec2(2.5f, 0.0f), .Start = 0.3f, .Lift = 0.4f }), CreateMirroredClip("StrafeRight", "StrafeLeft") });
		const nlohmann::json before = harness.GetDocument();
		REQUIRE((*FindNode(before, "MoveBlend"))["DynamicInputs"].size() == 6);
		const nlohmann::json used = harness.UseForMoving({ harness.FindClip("StrafeLeft"), harness.FindClip("StrafeRight") });
		INFO(used.dump(1, '\t'));
		CHECK(used["compiles"] == true);
		REQUIRE(used["clips"].size() == 2);
		CHECK(used["clips"][0]["replaces"] == "StepLeft");
		CHECK(used["clips"][1]["replaces"] == "StepRight");
		// Nothing to do: the sample's play through setups that raise the footsteps, and a clip from Blender whose feet step raises them itself.
		CHECK_MESSAGE(used["notes"].empty(), used["notes"].dump());
		// Its player strafes already.
		CHECK(used["script"] == "In the game 'StrafeLeft' and 'StrafeRight' show while Aim is held (Gameplay/Aim)");

		const nlohmann::json after = harness.GetDocument();
		const nlohmann::json& sources = (*FindNode(after, "MoveBlend"))["DynamicInputs"];
		CHECK(sources.size() == 6);
		for (const nlohmann::json& clip : used["clips"])
		{
			const nlohmann::json* node = FindNode(after, clip["node"].get<std::string>());
			REQUIRE(node);
			CHECK((*node)["Properties"]["Clip"] == clip["clip"]);
			CHECK(std::count_if(sources.begin(), sources.end(), [&clip](const nlohmann::json& source) { return source["X"] == clip["side"] && source["Y"] == clip["forward"]; }) == 1);
		}
		CHECK(used["clips"][0]["side"].get<float>() == doctest::Approx(-2.0f).epsilon(0.03));
		CHECK(used["clips"][1]["side"].get<float>() == doctest::Approx(2.0f).epsilon(0.03));
		CHECK(MeasureSlide(harness, after, -1.9f, 0.0f) < 0.2f);
		CHECK(MeasureSlide(harness, after, 1.9f, 0.0f) < 0.2f);

		harness.Run("edit.undo");
		CHECK(harness.GetDocument() == before);
		CHECK_FALSE(harness.Context.GetUndoStack().CanUndo());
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
		CHECK(stride["details"].dump().find("'Stride' plays in place of 'Walking'") != std::string::npos);
		CHECK_FALSE(stride.contains("script")); // Ahead: any script moves it so

		// To the side both may stay, when the person says so.
		const nlohmann::json slow = harness.Run("animgraph.useClip", { { "controller", c_RobotGraph }, { "clips", { harness.FindClip("Creep") } }, { "as", "Moving" }, { "beside", true } });
		CHECK_FALSE(slow["clips"][0].contains("replaces"));
		CHECK((*FindNode(harness.GetDocument(), "MoveBlend"))["DynamicInputs"].size() == 7);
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
		const nlohmann::json made = harness.GetDocument("Animations/Empty.stanimator");
		const nlohmann::json* blend = FindNode(made, "Movement2"); // In the machine Movement
		REQUIRE(blend);
		CHECK((*blend)["Type"] == "Blend2D");
		CHECK((*blend)["Properties"]["KeepStepPace"] == true);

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
		CHECK(one["reached"] == false); // No transition leads there yet
		CHECK(one["notes"].dump().find("a state of their own, 'Moving'") != std::string::npos);
		const nlohmann::json after = harness.GetDocument("Animations/Dancer.stanimator");
		const nlohmann::json& states = (*FindNode(after, "Machine"))["StateMachine"]["States"];
		REQUIRE(states.size() == 2);
		CHECK(states[0] == (*FindNode(before, "Machine"))["StateMachine"]["States"][0]);
		harness.Run("edit.undo");
		CHECK(harness.GetDocument("Animations/Dancer.stanimator") == before);
	}

	TEST_CASE("A clip from a file of its own, without a mesh, moves a character that has its joints")
	{
		RobotHarness harness;
		EditorAssetManager& assets = *harness.Context.GetAssetManager();
		const ModelClip gait = CreateRobotGait("Sidestep", { .Velocity = glm::vec2(2.5f, 0.0f), .Lift = 0.4f });
		REQUIRE(FileSystem::WriteBytes(harness.Project / "Assets" / "Animations" / "Sidestep.gltf", gait.Keys));
		// A figure with other joints.
		std::string other(gait.Keys.begin(), gait.Keys.end());
		for (const char* side : { "L", "R" })
		{
			const std::string name = std::string("Foot.") + side;
			other.replace(other.find(name), name.size(), std::string("ankle_") + side);
		}
		REQUIRE(FileSystem::WriteBytes(harness.Project / "Assets" / "Animations" / "Stranger.gltf", std::vector<uint8_t>(other.begin(), other.end())));
		assets.Scan();
		LoadAllAssets(assets);
		const auto findOnlyClip = [&](const char* model) { return harness.Run("animation.info", { { "asset", model } })["clips"][0]["asset"].get<std::string>(); };
		const std::string sidestep = findOnlyClip("Animations/Sidestep.gltf");
		const std::string stranger = findOnlyClip("Animations/Stranger.gltf");
		harness.Run("scene.open", { { "scene", "Scenes/Course.stscene" } });

		const AssetHandle robot = *UUIDFromJson(harness.Run("asset.info", { { "asset", c_RobotGraph } })["asset"]);
		CHECK(AnimationGraphMovement::FindControllers(harness.Context, *UUIDFromJson(nlohmann::json(harness.FindClip("StrafeLeft")))) == std::vector<AssetHandle> { robot });
		CHECK(AnimationGraphMovement::FindControllers(harness.Context, *UUIDFromJson(nlohmann::json(sidestep))) == std::vector<AssetHandle> { robot });
		CHECK(AnimationGraphMovement::FindControllers(harness.Context, *UUIDFromJson(nlohmann::json(stranger))).empty());

		const EditorCommandResult refused = harness.Try("animgraph.useClip", { { "controller", c_RobotGraph }, { "clips", { stranger } }, { "as", "Moving" } });
		CHECK(refused.Error == "'Sidestep' is for another model: it moves ankle_L and ankle_R, which the character does not have");
		const nlohmann::json used = harness.UseForMoving({ sidestep });
		INFO(used.dump(1, '\t'));
		// On the robot's own skeleton at its size: a metre a second.
		CHECK(used["clips"][0]["direction"] == "left");
		CHECK(used["clips"][0]["side"].get<float>() == doctest::Approx(-2.0f).epsilon(0.02));
		CHECK(used["clips"][0]["playingSpeed"].get<float>() == doctest::Approx(2.0f).epsilon(0.02));
		CHECK(used["reached"] == true);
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

	TEST_CASE("animgraph.startLocomotion makes the robot walk with the clips its names tell, in one undo step")
	{
		RobotHarness harness(true);
		harness.Run("scene.open", { { "scene", "Scenes/Course.stscene" } });
		const size_t steps = harness.Context.GetUndoStack().GetHistory().size();
		// The player plays the sample's graph: nobody is given another one unless asked to.
		const nlohmann::json started = harness.Run("animgraph.startLocomotion", { { "model", "Models/Robot/RobotExpressive.glb" }, { "path", "Animations/Started.stanimator" } });
		INFO(started.dump(1, '\t'));
		CHECK(started["entity"].is_null());
		CHECK(started["compiles"] == true);
		CHECK(started["problem"] == "");
		CHECK(started["path"] == "Animations/Started.stanimator");
		CHECK(started["idle"]["name"] == "Idle");
		CHECK(started["actions"].empty());
		std::map<std::string, glm::vec2> points;
		for (const nlohmann::json& clip : started["clips"])
			points[clip["name"].get<std::string>()] = glm::vec2(clip["side"].get<float>(), clip["forward"].get<float>());
		REQUIRE(points.size() == 5);
		CHECK(points["Walking"].y == doctest::Approx(3.7f).epsilon(0.03));
		CHECK(points["Running"].y > points["Walking"].y);
		CHECK(points["StepLeft"].x < 0.0f);
		CHECK(points["StepRight"].x > 0.0f);
		CHECK(points["StepBack"].y < 0.0f);
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == steps + 1);

		// The foot stands still under the body at the walk's pace, ahead and aside, as in the graph made by hand: the average takes in the
		// moments a foot lands and leaves (there 0.21 to 0.24 of the speed).
		const nlohmann::json document = harness.GetDocument("Animations/Started.stanimator");
		for (const glm::vec2& way : { points["Walking"], points["StepLeft"], points["StepRight"], points["StepBack"] })
			CHECK(MeasureSlide(harness, document, way.x * 0.4f, way.y * 0.4f) < 0.25f * glm::length(way) * 0.4f);

		// Nothing stays of it, and it comes back with the handles it had.
		const nlohmann::json files = harness.Run("asset.list", { { "type", "AnimationClipSetup" } });
		harness.Run("edit.undo");
		CHECK_FALSE(harness.Try("asset.info", { { "asset", "Animations/Started.stanimator" } }).Success);
		for (const nlohmann::json& setup : started["setups"])
			CHECK_FALSE(harness.Try("asset.info", { { "asset", setup["path"] } }).Success);
		harness.Run("edit.redo");
		CHECK(harness.Run("asset.info", { { "asset", "Animations/Started.stanimator" } })["asset"] == started["controller"]);
		CHECK(harness.Run("asset.list", { { "type", "AnimationClipSetup" } }) == files);
		CHECK(harness.GetDocument("Animations/Started.stanimator") == document);
	}

	TEST_CASE("animgraph.startLocomotion marks the steps of bare clips in clip setups, which keep step and raise footsteps")
	{
		RobotHarness harness(true);
		harness.Run("scene.open", { { "scene", "Scenes/Course.stscene" } });
		harness.Run("scene.new", { { "force", true } });
		const nlohmann::json body = harness.Run("entity.create", { { "name", "Body" }, { "components", { { "Transform", { { "Scale", { 0.4, 0.4, 0.4 } } } },
			{ "Animator", { { "Skeleton", harness.Run("animation.info", { { "asset", "Models/Robot/RobotExpressive.glb" } })["skeletons"][0]["asset"] } } } } } });
		const nlohmann::json created = harness.Run("animgraph.create", { { "path", "Animations/Empty.stanimator" } });

		// Filled, and played by the one character that has no graph yet; the names win over the guess, and null leaves one out.
		const nlohmann::json started = harness.Run("animgraph.startLocomotion", { { "model", "Models/Robot/RobotExpressive.glb" }, { "controller", "Animations/Empty.stanimator" },
			{ "walk", "walking" }, { "left", nullptr }, { "right", nullptr }, { "back", nullptr }, { "others", { "Wave", "Jump" } } });
		INFO(started.dump(1, '\t'));
		CHECK(started["controller"] == created["controller"]);
		CHECK(started["entity"] == body["id"]);
		REQUIRE(started["clips"].size() == 2);
		CHECK(started["clips"][0]["forward"].get<float>() == doctest::Approx(3.7f * 0.4f).epsilon(0.03));
		CHECK(started["notes"].empty());
		REQUIRE(started["actions"].size() == 2);
		CHECK(started["actions"][0]["trigger"] == "Wave");
		const nlohmann::json animator = harness.Run("component.get", { { "entity", body["id"] }, { "component", "Animator" } });
		CHECK(animator.dump().find(created["controller"].get<std::string>()) != std::string::npos);

		// Every clip that steps marks its feet, wherever its setup came from.
		EditorAssetManager& assets = *harness.Context.GetAssetManager();
		for (const nlohmann::json& clip : started["clips"])
		{
			const AssetHandle handle = *UUIDFromJson(clip["clip"]);
			REQUIRE(assets.GetAssetType(handle) == AssetType::AnimationClipSetup);
			const Ref<AnimationClipSetup> setup = std::dynamic_pointer_cast<AnimationClipSetup>(assets.LoadAssetSync(handle));
			REQUIRE(setup);
			const AnimationEventTrack* sync = setup->GetData().FindSyncTrack();
			REQUIRE(sync);
			CHECK(sync->Type == AnimationEventType::Foot);
			CHECK(sync->Events.size() >= 4);
		}
		// The trigger starts the wave, which ends by itself.
		GraphTestHarness graph = harness.Play(harness.GetDocument("Animations/Empty.stanimator"));
		for (int update = 0; update < 30; update++)
			graph.Update(1.0f / 60.0f);
		const GraphNodeIndex wave = graph.GetDefinition().FindNode("WaveClip");
		const auto isWaving = [&]()
		{
			const std::span<const GraphNodeIndex> active = graph.GetInstance().GetActiveNodes();
			return std::find(active.begin(), active.end(), wave) != active.end();
		};
		CHECK_FALSE(isWaving());
		graph.SetBool("Wave", true);
		graph.Update(1.0f / 60.0f);
		graph.Update(1.0f / 60.0f);
		CHECK(isWaving());
		for (int update = 0; update < 600 && isWaving(); update++)
			graph.Update(1.0f / 60.0f);
		CHECK_FALSE(isWaving());

		// A second start finds the setups made, and its graph gets a name of its own beside the model.
		const nlohmann::json again = harness.Run("animgraph.startLocomotion", { { "model", "Models/Robot/RobotExpressive.glb" }, { "entity", nullptr } });
		CHECK(again["path"] == "Models/Robot/RobotExpressive.stanimator");
		CHECK(std::none_of(again["setups"].begin(), again["setups"].end(), [](const nlohmann::json& setup) { return setup["name"] == "Walking" || setup["name"] == "Running"; }));
		CHECK(harness.Run("animgraph.startLocomotion", { { "model", "Models/Robot/RobotExpressive.glb" }, { "entity", nullptr } })["path"] != again["path"]);

		// The first takes everything back at once, the controller of the character too.
		harness.Run("edit.undo");
		harness.Run("edit.undo");
		harness.Run("edit.undo");
		CHECK(harness.GetDocument("Animations/Empty.stanimator")["Graph"].value("Nodes", nlohmann::json::array()).empty());
		CHECK(harness.Run("component.get", { { "entity", body["id"] }, { "component", "Animator" } }).dump().find(created["controller"].get<std::string>()) == std::string::npos);
	}

	TEST_CASE("animgraph.startLocomotion marks a clip anew whose clip setup would not keep step")
	{
		RobotHarness harness(true);
		harness.Run("scene.new", { { "force", true } });
		// Marked by hand from the clip's start to its end: the last mark is the first again, so a cycle has five of the four.
		const auto mark = [](const char* foot, double start) { return nlohmann::json { { "Start", start }, { "Duration", 0.05 }, { "Foot", foot } }; };
		const nlohmann::json tracks = { { { "Name", "Feet" }, { "Kind", "Duration" }, { "Type", "Foot" }, { "Sync", true },
			{ "Events", { mark("LeftFootPassing", 0.0), mark("LeftFootDown", 0.1), mark("RightFootPassing", 0.2), mark("RightFootDown", 0.3), mark("LeftFootPassing", 0.4) } } } };
		const nlohmann::json marked = harness.Run("clip.create", { { "path", "Animations/ByHand.stclip" }, { "source", harness.FindClip("Walking") }, { "tracks", tracks } });

		const nlohmann::json started = harness.Run("animgraph.startLocomotion", { { "model", "Models/Robot/RobotExpressive.glb" } });
		INFO(started.dump(1, '\t'));
		CHECK(started["notes"].empty());
		REQUIRE(started["clips"].size() == 5);
		CHECK(std::none_of(started["clips"].begin(), started["clips"].end(), [&marked](const nlohmann::json& clip) { return clip["clip"] == marked["asset"]; }));
	}

	TEST_CASE("animgraph.startLocomotion refuses what cannot walk and leaves nothing behind")
	{
		RobotHarness harness; // Its own steps are StrafeLeft, StrafeRight, Back, Stride and Creep
		harness.Run("scene.new", { { "force", true } });
		const nlohmann::json files = harness.Run("asset.list");
		const size_t steps = harness.Context.GetUndoStack().GetHistory().size();
		const auto refuse = [&](nlohmann::json parameters)
		{
			if (!parameters.contains("model"))
				parameters["model"] = "Models/Robot/RobotExpressive.glb";
			const EditorCommandResult result = harness.Try("animgraph.startLocomotion", parameters);
			CHECK_FALSE_MESSAGE(result.Success, parameters.dump());
			return result.Error;
		};
		CHECK(refuse({ { "walk", nullptr }, { "run", nullptr } }) == "Choose the clip the character walks with");
		CHECK(refuse({ { "walk", "Back" } }).find("The feet of 'Back' step back, not forward") != std::string::npos);
		CHECK(refuse({ { "walk", "StrafeLeft" } }).find("faces the wrong way") != std::string::npos);
		CHECK(refuse({ { "walk", "Moonwalk" } }).find("Parameter 'walk': 'Moonwalk' is no clip of the model") != std::string::npos);
		CHECK(refuse({ { "others", { "Moonwalk" } } }).find("Parameter 'others'") != std::string::npos);
		CHECK(refuse({ { "walk", "Walking" }, { "run", "Walking" } }).find("chosen twice") != std::string::npos);
		CHECK(refuse({ { "others", { "Wave", "Wave" } } }).find("chosen twice") != std::string::npos);
		CHECK(refuse({ { "controller", c_RobotGraph } }).find("The graph has nodes already") != std::string::npos);
		CHECK_FALSE(refuse({ { "model", c_RobotGraph } }).empty());
		CHECK(refuse({ { "walk", 3 } }).find("walk") != std::string::npos);
		CHECK(harness.Run("asset.list") == files);
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == steps);

		// One that stands still is no walk to measure: it plays at a usual pace, and that is said.
		const nlohmann::json guessed = harness.Run("animgraph.startLocomotion", { { "model", "Models/Robot/RobotExpressive.glb" }, { "walk", "Dance" }, { "run", nullptr }, { "left", "StrafeLeft" },
			{ "idle", nullptr } });
		INFO(guessed.dump(1, '\t'));
		REQUIRE(guessed["notes"].size() >= 2);
		CHECK(guessed["notes"][0].get<std::string>().find("The steps of 'Dance' cannot be measured (A foot never lifts)") != std::string::npos);
		CHECK(std::any_of(guessed["notes"].begin(), guessed["notes"].end(), [](const nlohmann::json& note) { return note.get<std::string>().find("walks on the spot while it stands") != std::string::npos; }));
		CHECK(guessed["compiles"] == true);
	}
}
