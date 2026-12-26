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
#include "Editor/UndoStack.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/Graph/Blend2DNode.h>
#include <Strata/Animation/Graph/ClipNode.h>
#include <Strata/Animation/Graph/StateMachineNode.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr const char* c_WalkClip = "57D5825B3AB8DCFD";
	constexpr const char* c_DanceClip = "D2261DDA1C78AC15";
	constexpr const char* c_RobotGraph = "Animations/Robot.stanimator";
	constexpr const char* c_RobotModel = "Models/Robot/RobotExpressive.glb";

	// A copy of the Third-Person sample whose robot has two clips from Blender, a step to the left and one back, and the
	// mirror image of the first.
	struct RobotHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		std::filesystem::path Project;

		// `today`: the sample as it is, with its own steps to the side and back, and the clips somebody made besides; `bare`: without
		// the marks somebody gave its walk and run.
		explicit RobotHarness(bool today = false, std::vector<ModelClip> made = {}, bool bare = false)
		{
			std::string error;
			Project = CopySampleProject("ThirdPerson", &error);
			REQUIRE_MESSAGE(!Project.empty(), error);
			if (bare)
				RemoveRobotMarks(Project);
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

		// Another model's animator in the scene, at the size of the sample's player; its id.
		nlohmann::json AddRobot(const std::string& name, const nlohmann::json& controller = nullptr)
		{
			nlohmann::json animator = { { "Skeleton", Run("animation.info", { { "asset", c_RobotModel } })["skeletons"][0]["asset"] } };
			if (!controller.is_null())
				animator["Controller"] = controller;
			return Run("entity.create", { { "name", name }, { "components", { { "Transform", { { "Scale", { 0.4, 0.4, 0.4 } } } }, { "Animator", std::move(animator) } } } })["id"];
		}

		AssetHandle GetController(const nlohmann::json& entity)
		{
			return Context.GetEditScene()->GetEntityByUUID(*UUIDFromJson(entity)).GetComponent<AnimatorComponent>().Controller;
		}

		nlohmann::json Start(nlohmann::json parameters = nlohmann::json::object())
		{
			parameters["model"] = c_RobotModel;
			return Run("animgraph.startLocomotion", parameters);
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

	// Where the clips of a start stand (side, forward), by the use they were chosen for.
	std::map<std::string, glm::vec2> GetStarted(const nlohmann::json& started)
	{
		std::map<std::string, glm::vec2> points;
		for (const nlohmann::json& clip : started["clips"])
			points[clip["use"].get<std::string>()] = glm::vec2(clip["side"].get<float>(), clip["forward"].get<float>());
		return points;
	}

	bool HasNote(const nlohmann::json& notes, const std::string& text)
	{
		return std::any_of(notes.begin(), notes.end(), [&text](const nlohmann::json& note) { return note.get<std::string>().find(text) != std::string::npos; });
	}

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

	TEST_CASE("A clip that the sample's graph plays already is refused with what starts it there")
	{
		RobotHarness harness(true);
		const nlohmann::json before = harness.GetDocument();
		const EditorCommandResult refused = harness.Try("animgraph.useClip", { { "controller", c_RobotGraph }, { "clips", nlohmann::json::array({ harness.FindClip("Dance") }) }, { "as", "Staying" } });
		CHECK_FALSE(refused.Success);
		CHECK(refused.Error == "The state 'Dance' plays 'Dance' already: the switch Dance starts it");
		CHECK(harness.GetDocument() == before);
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

	TEST_CASE("animgraph.useClip gives today's sample a dance to stay in, a kick once and a gesture in the layer it has, each in one undo step")
	{
		RobotHarness harness(true);
		harness.Run("scene.open", { { "scene", "Scenes/Course.stscene" } });
		const nlohmann::json before = harness.GetDocument();
		const auto use = [&](const char* clip, const char* as, const nlohmann::json& more = nlohmann::json::object())
		{
			nlohmann::json parameters = { { "controller", c_RobotGraph }, { "clips", { harness.FindClip(clip) } }, { "as", as } };
			parameters.update(more);
			return harness.Run("animgraph.useClip", parameters);
		};
		const nlohmann::json sitting = use("Sitting", "Staying");
		INFO(sitting.dump(1, '\t'));
		CHECK(sitting["added"] == true);
		CHECK(sitting["reached"] == true);
		CHECK(sitting["compiles"] == true);
		CHECK(sitting["clips"][0]["returns"] == "Move");
		// It ends seated: looping, the robot would sit down over and over.
		CHECK(sitting["clips"][0]["loops"] == false);
		// The robot's script is on the entity above it, which reaches the animator by its name.
		CHECK(sitting["script"] == "// At the end of OnUpdate in a script on \"Player\". The key is an example.\n"
			"if (Strata::Input::IsKeyPressed(Strata::Key::K))\n\tStrata::Scene::FindEntityByName(\"Robot\").GetAnimator().SetBool(\"Sitting\", true);\n"
			"if (Strata::Input::IsKeyReleased(Strata::Key::K))\n\tStrata::Scene::FindEntityByName(\"Robot\").GetAnimator().SetBool(\"Sitting\", false);\n");
		// Lines a script module compiles.
		std::string compiled = FileSystem::ReadText(FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "StrataTests" / "Scripts" / "API" / "CharacterScripts.cpp").value_or(std::string());
		std::erase(compiled, '\r');
		CHECK(compiled.find(sitting["script"].get<std::string>()) != std::string::npos);
		const nlohmann::json punch = use("Punch", "Once");
		CHECK(punch["compiles"] == true);
		// The sample's gestures have a layer: this one joins it.
		const nlohmann::json nod = use("Yes", "Gesture", { { "parameter", "Nod" } });
		INFO(nod.dump(1, '\t'));
		CHECK(nod["compiles"] == true);
		CHECK(nod["reached"] == true);
		CHECK(nod["clips"][0]["returns"] == "None");
		CHECK(nod["script"].get<std::string>().find("FindEntityByName(\"Robot\").GetAnimator().SetTrigger(\"Nod\");") != std::string::npos);
		const nlohmann::json document = harness.GetDocument();
		const nlohmann::json* gestures = FindNode(document, "Gestures");
		REQUIRE(gestures);
		CHECK((*gestures)["StateMachine"]["States"].size() == 4);
		CHECK(document["Graph"]["Nodes"].size() == before["Graph"]["Nodes"].size());
		CHECK(document["Graph"]["Links"].size() == before["Graph"]["Links"].size());
		REQUIRE(document["BoneMasks"].size() == before["BoneMasks"].size() + 1);

		// It plays: the arms and the head move while the legs stand as they did, and later all is as before.
		const auto place = [](GraphTestHarness& graph, const char* joint)
		{
			std::vector<glm::mat4> model(graph.GetSkeleton().GetJointCount());
			graph.GetSkeleton().ComputeModelTransforms(graph.GetPose(), model);
			const JointIndex index = graph.GetSkeleton().FindJoint(joint);
			REQUIRE(index != c_NoJoint);
			return model[index];
		};
		const auto differ = [](const glm::mat4& a, const glm::mat4& b)
		{
			float most = 0.0f;
			for (int column = 0; column < 4; column++)
				most = std::max(most, glm::length(a[column] - b[column]));
			return most;
		};
		GraphTestHarness with = harness.Play(document);
		GraphTestHarness without = harness.Play(document);
		constexpr float c_Step = 1.0f / 60.0f;
		const auto step = [&](float seconds, float& head, float& leg)
		{
			head = leg = 0.0f;
			for (float time = 0.0f; time < seconds; time += c_Step)
			{
				with.Update(c_Step);
				without.Update(c_Step);
				with.SetBool("Nod", false);
				head = std::max(head, differ(place(with, "Head"), place(without, "Head")));
				leg = std::max(leg, differ(place(with, "LowerLeg.L"), place(without, "LowerLeg.L")));
			}
		};
		float head = 0.0f;
		float leg = 0.0f;
		step(0.5f, head, leg);
		CHECK(head < 1.0e-4f);
		with.SetBool("Nod", true);
		step(1.0f, head, leg);
		CHECK(head > 0.05f);
		CHECK(leg < 1.0e-3f);
		step(3.0f, head, leg);
		step(0.5f, head, leg);
		CHECK(head < 1.0e-3f);

		// A switch holds the state for as long as it is on, and a punch leads back to it through the steps.
		const auto getState = [&]()
		{
			const StateMachineNode* machine = AnimationGraphStates::FindMachine(with.GetInstance(), "Sitting");
			REQUIRE(machine);
			const StateMachineState* active = machine->GetActiveStateNode();
			return active ? active->GetName() : std::string();
		};
		with.SetBool("Sitting", true);
		step(3.0f, head, leg);
		CHECK(leg > 0.05f);
		CHECK(getState() == "Sitting");
		// It stays down: the pose does not change any more.
		const glm::mat4 seated = place(with, "Head");
		for (int update = 0; update < 60; update++)
		{
			with.Update(c_Step);
			CHECK(differ(place(with, "Head"), seated) < 1.0e-3f);
		}
		with.SetBool("Punch", true);
		std::vector<std::string> played;
		for (int update = 0; update < 300; update++)
		{
			with.Update(c_Step);
			with.SetBool("Punch", false);
			if (played.empty() || played.back() != getState())
				played.push_back(getState());
		}
		CHECK(played == std::vector<std::string> { "Punch", "Move", "Sitting" });
		with.SetBool("Sitting", false);
		step(1.0f, head, leg);
		CHECK(getState() == "Move"); // Its idle began anew, so its pose is not compared

		harness.Run("edit.undo");
		harness.Run("edit.undo");
		harness.Run("edit.undo");
		CHECK(harness.GetDocument() == before);
		CHECK_FALSE(harness.Context.GetUndoStack().CanUndo());

		// What each takes and what it does not.
		const auto refuse = [&](const nlohmann::json& changes)
		{
			nlohmann::json parameters = { { "controller", c_RobotGraph }, { "clips", { harness.FindClip("Punch") } } };
			parameters.update(changes);
			const EditorCommandResult result = harness.Try("animgraph.useClip", parameters);
			CHECK_FALSE(result.Success);
			CHECK(result.ErrorKind == EditorCommandError::InvalidParameters);
			return result.Error;
		};
		CHECK(refuse({ { "as", "Once" }, { "joint", "Head" } }).find("'joint' says what a \"Gesture\" moves") != std::string::npos);
		CHECK(refuse({ { "as", "Moving" }, { "parameter", "Hit" } }).find("'parameter' starts clips") != std::string::npos);
		CHECK(refuse({ { "as", "Gesture" }, { "state", "Move" } }).find("'state' is for the other uses") != std::string::npos);
		CHECK(refuse({ { "as", "Once" }, { "parameter", "Grounded" } }).find("is a Bool, not a Trigger") != std::string::npos);
		CHECK(harness.GetDocument() == before);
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

		// The sample's own marks of its walk and run are used, not made again.
		CHECK(started["setups"].empty());
		CHECK(started["scale"] == 1.0f);

		const nlohmann::json document = harness.GetDocument("Animations/Started.stanimator");
		harness.Run("edit.undo");
		CHECK_FALSE(harness.Try("asset.info", { { "asset", "Animations/Started.stanimator" } }).Success);
		harness.Run("edit.redo");
		CHECK(harness.Run("asset.info", { { "asset", "Animations/Started.stanimator" } })["asset"] == started["controller"]);
		CHECK(harness.GetDocument("Animations/Started.stanimator") == document);
	}

	TEST_CASE("In a graph animgraph.startLocomotion made the foot goes with the ground as in the one made by hand, at every clip's speed and half of it")
	{
		RobotHarness harness(true);
		harness.Run("scene.new", { { "force", true } });
		const nlohmann::json robot = harness.AddRobot("Robot");
		const nlohmann::json own = harness.GetDocument();
		const nlohmann::json measured = harness.Start({ { "path", "Animations/Own.stanimator" } });
		CHECK(measured["entity"] == robot);
		CHECK(measured["scale"].get<float>() == doctest::Approx(0.4f));
		std::map<std::string, glm::vec2> points = GetStarted(measured);
		CHECK(points["walk"].y == doctest::Approx(3.7f * 0.4f).epsilon(0.03));
		// And at the speeds the sample's player moves it at (ThirdPersonPlayer: WalkSpeed, StrafeSpeed).
		constexpr float c_WalkSpeed = 3.0f;
		constexpr float c_StrafeSpeed = 1.9f;
		const nlohmann::json asked = harness.Start({ { "path", "Animations/Asked.stanimator" }, { "entity", nullptr }, { "scale", 0.4 },
			{ "speeds", { { "walk", c_WalkSpeed }, { "run", 6.5 }, { "left", c_StrafeSpeed }, { "right", c_StrafeSpeed }, { "back", c_StrafeSpeed } } } });
		std::map<std::string, glm::vec2> askedPoints = GetStarted(asked);
		CHECK(askedPoints["walk"] == glm::vec2(0.0f, c_WalkSpeed));
		CHECK(askedPoints["left"] == glm::vec2(-c_StrafeSpeed, 0.0f));
		CHECK(askedPoints["back"] == glm::vec2(0.0f, -c_StrafeSpeed));
		// (A run has no planted foot most of the time.)
		for (const auto& [path, places] : { std::pair("Animations/Own.stanimator", points), std::pair("Animations/Asked.stanimator", askedPoints) })
		{
			CAPTURE(path);
			const nlohmann::json document = harness.GetDocument(path);
			for (const char* use : { "walk", "left", "right", "back" })
			{
				CAPTURE(use);
				for (const float share : { 1.0f, 0.5f })
				{
					CAPTURE(share);
					const glm::vec2 way = places.at(use) * share;
					CHECK(MeasureSlide(harness, document, way.x, way.y) < MeasureSlide(harness, own, way.x, way.y) + 0.03f * glm::length(way));
				}
			}
		}
	}

	TEST_CASE("animgraph.startLocomotion plays a step where it is named to go, unless its feet go another way altogether")
	{
		RobotHarness harness(true, { CreateRobotGait("Slanted", { .Velocity = glm::vec2(2.0f, 1.5f), .Lift = 0.4f }), CreateRobotGait("Other", { .Velocity = glm::vec2(-2.0f, 0.0f), .Lift = 0.4f }) });
		harness.Run("scene.new", { { "force", true } });
		// 37 degrees ahead, as many a step to the side.
		const nlohmann::json slanted = harness.Start({ { "left", "Slanted" } });
		std::map<std::string, glm::vec2> points = GetStarted(slanted);
		CHECK(points["left"].x == doctest::Approx(-2.5f).epsilon(0.03));
		CHECK(points["left"].y == 0.0f);
		CHECK(slanted["notes"].empty());

		const nlohmann::json other = harness.Start({ { "left", "Other" }, { "right", nullptr } });
		points = GetStarted(other);
		CHECK(points["left"].x == doctest::Approx(2.0f).epsilon(0.03));
		CHECK(HasNote(other["notes"], "The feet of 'Other' step right, so it plays while the character moves that way"));
	}

	TEST_CASE("animgraph.startLocomotion tells which clips carry the character along")
	{
		RobotHarness harness(true, { CreateRobotGait("Onward", { .Velocity = glm::vec2(0.0f, 2.5f), .Lift = 0.4f, .Travels = true }) });
		harness.Run("scene.new", { { "force", true } });
		CHECK(harness.Start()["notes"].empty());
		const nlohmann::json onward = harness.Start({ { "walk", "Onward" } });
		INFO(onward.dump(1, '\t'));
		CHECK(HasNote(onward["notes"], "'Onward' carries the character along by itself"));
	}

	TEST_CASE("animgraph.startLocomotion gives its graph to the character that has none, to nobody of two, and to none when told so")
	{
		RobotHarness harness(true);
		harness.Run("scene.new", { { "force", true } });
		const nlohmann::json first = harness.AddRobot("First");
		harness.Run("scene.saveAs", { { "path", "Scenes/Waiting.stscene" } });

		// Null is nobody, also with one that waits for a graph.
		const nlohmann::json nobody = harness.Start({ { "entity", nullptr } });
		CHECK(nobody["entity"].is_null());
		CHECK(nobody["scale"] == 1.0f);
		CHECK_FALSE(harness.GetController(first).IsValid());
		CHECK_FALSE(harness.Context.GetUndoStack().IsModified());
		// Nor one of another size, when a size is given.
		CHECK(harness.Start({ { "scale", 2.0 } })["entity"].is_null());

		const nlohmann::json second = harness.AddRobot("Second");
		CHECK(harness.Start()["entity"].is_null());
		// Of several the one that plays the graph to fill.
		const nlohmann::json empty = harness.Run("animgraph.create", { { "path", "Animations/Empty.stanimator" } });
		const nlohmann::json playing = harness.AddRobot("Playing", empty["controller"]);
		const nlohmann::json filled = harness.Start({ { "controller", "Animations/Empty.stanimator" } });
		CHECK(filled["entity"] == playing);
		CHECK_FALSE(filled.contains("replaced"));

		// The one asked for gives up the graph it had.
		const nlohmann::json replaced = harness.Start({ { "entity", playing } });
		CHECK(replaced["replaced"] == empty["controller"]);
		CHECK(harness.GetController(playing) == *UUIDFromJson(replaced["controller"]));
		harness.Run("edit.undo");
		CHECK(harness.GetController(playing) == *UUIDFromJson(empty["controller"]));
		CHECK_FALSE(harness.GetController(second).IsValid());

		// The sample's player shows the steps to the side while it aims.
		CHECK(filled["script"].get<std::string>().find("show while Aim is held") != std::string::npos);
		CHECK(filled["state"] == "Moving");
	}

	TEST_CASE("animgraph.startLocomotion marks the steps of bare clips in clip setups, which keep step and raise footsteps")
	{
		RobotHarness harness(true, {}, true);
		harness.Run("scene.new", { { "force", true } });
		const nlohmann::json body = harness.AddRobot("Body");
		const nlohmann::json created = harness.Run("animgraph.create", { { "path", "Animations/Empty.stanimator" } });

		// Filled, and played by the one character that has no graph yet; the names win over the guess, and null leaves one out.
		const nlohmann::json started = harness.Run("animgraph.startLocomotion", { { "model", "Models/Robot/RobotExpressive.glb" }, { "controller", "Animations/Empty.stanimator" },
			{ "walk", "walking" }, { "left", nullptr }, { "right", nullptr }, { "back", nullptr }, { "others", { "Wave", "Jump" } } });
		INFO(started.dump(1, '\t'));
		CHECK(started["controller"] == created["controller"]);
		CHECK(started["entity"] == body);
		REQUIRE(started["clips"].size() == 2);
		CHECK(started["clips"][0]["forward"].get<float>() == doctest::Approx(3.7f * 0.4f).epsilon(0.03));
		CHECK(started["notes"].empty());
		REQUIRE(started["actions"].size() == 2);
		CHECK(started["actions"][0]["trigger"] == "Wave");
		CHECK(harness.GetController(body) == *UUIDFromJson(created["controller"]));

		// Every clip that steps got one, beside the graph, with a phase after the other and a footstep where each foot lands.
		EditorAssetManager& assets = *harness.Context.GetAssetManager();
		REQUIRE(started["setups"].size() == 2);
		CHECK(started["setups"][0]["path"] == "Animations/Walking.Empty.stclip");
		CHECK(started["setups"][1]["path"] == "Animations/Running.Empty.stclip");
		for (size_t index = 0; index < 2; index++)
		{
			CAPTURE(index);
			CHECK(started["clips"][index]["clip"] == started["setups"][index]["setup"]);
			const AssetHandle handle = *UUIDFromJson(started["setups"][index]["setup"]);
			REQUIRE(assets.GetAssetType(handle) == AssetType::AnimationClipSetup);
			const Ref<AnimationClipSetup> setup = std::dynamic_pointer_cast<AnimationClipSetup>(assets.LoadAssetSync(handle));
			REQUIRE(setup);
			CHECK(setup->GetData().Clip == *UUIDFromJson(started["setups"][index]["clip"]));
			REQUIRE(setup->GetData().Tracks.size() == 2);
			const AnimationEventTrack* sync = setup->GetData().FindSyncTrack();
			REQUIRE(sync);
			CHECK(sync->Type == AnimationEventType::Foot);
			REQUIRE(sync->Events.size() >= 4);
			CHECK(sync->Events.size() % 4 == 0);
			constexpr FootPhase c_Phases[] = { FootPhase::LeftFootDown, FootPhase::RightFootPassing, FootPhase::RightFootDown, FootPhase::LeftFootPassing };
			const auto first = std::find(std::begin(c_Phases), std::end(c_Phases), sync->Events.front().Foot);
			size_t landings = 0;
			for (size_t event = 0; event < sync->Events.size(); event++)
			{
				CHECK(sync->Events[event].Foot == c_Phases[(static_cast<size_t>(first - std::begin(c_Phases)) + event) % 4]);
				landings += sync->Events[event].Foot == FootPhase::LeftFootDown || sync->Events[event].Foot == FootPhase::RightFootDown ? 1 : 0;
			}
			const auto footsteps = std::find_if(setup->GetData().Tracks.begin(), setup->GetData().Tracks.end(), [](const AnimationEventTrack& track) { return track.Name == "Footsteps"; });
			REQUIRE(footsteps != setup->GetData().Tracks.end());
			// Both follow the clip when it is exported again.
			CHECK(sync->Measured);
			CHECK(footsteps->Measured);
			CHECK(footsteps->Events.size() == landings);
			CHECK(std::all_of(footsteps->Events.begin(), footsteps->Events.end(), [](const AnimationClipEvent& event) { return event.ID == AnimationClip::c_FootstepEvent; }));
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
		CHECK(again["setups"].empty());
		for (size_t index = 0; index < 2; index++)
			CHECK(again["clips"][index]["clip"] == started["clips"][index]["clip"]);
		CHECK(harness.Run("animgraph.startLocomotion", { { "model", "Models/Robot/RobotExpressive.glb" }, { "entity", nullptr } })["path"] != again["path"]);

		// The first takes everything back at once, the controller of the character too.
		harness.Run("edit.undo");
		harness.Run("edit.undo");
		const nlohmann::json files = harness.Run("asset.list", { { "type", "AnimationClipSetup" } });
		const nlohmann::json document = harness.GetDocument("Animations/Empty.stanimator");
		harness.Run("edit.undo");
		CHECK(harness.GetDocument("Animations/Empty.stanimator")["Graph"].value("Nodes", nlohmann::json::array()).empty());
		CHECK_FALSE(harness.GetController(body).IsValid());
		for (const nlohmann::json& setup : started["setups"])
			CHECK_FALSE(harness.Try("asset.info", { { "asset", setup["path"] } }).Success);
		// And brings it back with the handles it had.
		harness.Run("edit.redo");
		CHECK(harness.Run("asset.list", { { "type", "AnimationClipSetup" } }) == files);
		CHECK(harness.GetDocument("Animations/Empty.stanimator") == document);
		for (const nlohmann::json& setup : started["setups"])
			CHECK(harness.Run("asset.info", { { "asset", setup["path"] } })["asset"] == setup["setup"]);
	}

	TEST_CASE("animgraph.startLocomotion marks a clip anew whose clip setup would not keep step")
	{
		RobotHarness harness(true, {}, true);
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
		REQUIRE(started["setups"].size() == 2);
		CHECK(started["setups"][0]["name"] == "Walking");
		CHECK(started["clips"][0]["clip"] == started["setups"][0]["setup"]);
	}

	TEST_CASE("animgraph.startLocomotion marks a clip anew that travels while its clip setup leaves the motion out")
	{
		// Beside the model, where its steps are measured, and in a file of its own, whose clips store none.
		const ModelClip gait = CreateRobotGait("Onward", { .Velocity = glm::vec2(0.0f, 2.5f), .Lift = 0.4f, .Travels = true });
		RobotHarness harness(true, { gait });
		REQUIRE(FileSystem::WriteBytes(harness.Project / "Assets" / "Animations" / "Onward.gltf", gait.Keys));
		harness.Context.GetAssetManager()->Scan();
		LoadAllAssets(*harness.Context.GetAssetManager());
		harness.Run("scene.new", { { "force", true } });
		const std::string onward = harness.Run("animation.info", { { "asset", "Animations/Onward.gltf" } })["clips"][0]["asset"].get<std::string>();
		const nlohmann::json analyzed = harness.Run("clip.analyze", { { "clip", harness.FindClip("Onward") } });
		INFO(analyzed.dump(1, '\t'));
		nlohmann::json events = nlohmann::json::array();
		for (const nlohmann::json& foot : analyzed["feet"])
			events.push_back({ { "Start", foot["time"] }, { "Duration", 0.05 }, { "Foot", foot["phase"] } });
		const nlohmann::json tracks = { { { "Name", "Feet" }, { "Kind", "Duration" }, { "Type", "Foot" }, { "Sync", true }, { "Events", events } } };
		const nlohmann::json still = harness.Run("clip.create", { { "path", "Animations/Still.stclip" }, { "source", onward }, { "tracks", tracks }, { "rootMotion", false } });
		const nlohmann::json anew = harness.Start({ { "walk", onward }, { "run", nullptr } });
		CHECK(anew["clips"][0]["clip"] != still["asset"]);
		REQUIRE(anew["setups"].size() == 1);
		CHECK(anew["clips"][0]["clip"] == anew["setups"][0]["setup"]);
		harness.Run("edit.undo");
		// One that differs only in that is used.
		const nlohmann::json moves = harness.Run("clip.create", { { "path", "Animations/Moves.stclip" }, { "source", onward }, { "tracks", tracks }, { "rootMotion", true } });
		CHECK(harness.Start({ { "walk", onward }, { "run", nullptr } })["clips"][0]["clip"] == moves["asset"]);
	}

	TEST_CASE("animgraph.startLocomotion refuses what cannot walk and leaves nothing behind")
	{
		RobotHarness harness; // Its own steps are StrafeLeft, StrafeRight, Back, Stride and Creep
		harness.Run("scene.new", { { "force", true } });
		const nlohmann::json files = harness.Run("asset.list");
		// The project's trash: what a failed start would leave there.
		const auto countTrash = [&harness]()
		{
			std::error_code error;
			const std::filesystem::path trash = harness.Context.GetProject()->GetIntermediateDirectory() / "Trash";
			return std::distance(std::filesystem::directory_iterator(trash, error), std::filesystem::directory_iterator());
		};
		const auto trashed = countTrash();
		const nlohmann::json document = harness.GetDocument();
		const nlohmann::json floor = harness.Run("entity.create", { { "name", "Floor" } })["id"];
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
		CHECK(refuse({ { "walk", "StrafeLeft" } }) == "The feet of 'StrafeLeft' step left, not forward: choose another clip"); // Running steps ahead
		CHECK(refuse({ { "walk", "StrafeLeft" }, { "run", nullptr } }).find("faces the wrong way") != std::string::npos);
		CHECK(refuse({ { "walk", "Moonwalk" } }).find("Parameter 'walk': 'Moonwalk' is no clip of the model") != std::string::npos);
		CHECK(refuse({ { "others", { "Moonwalk" } } }).find("Parameter 'others'") != std::string::npos);
		CHECK(refuse({ { "walk", "Walking" }, { "run", "Walking" } }).find("chosen twice") != std::string::npos);
		CHECK(refuse({ { "others", { "Wave", "Wave" } } }).find("chosen twice") != std::string::npos);
		CHECK(refuse({ { "controller", c_RobotGraph } }).find("The graph has nodes already") != std::string::npos);
		CHECK_FALSE(refuse({ { "model", c_RobotGraph } }).empty());
		CHECK(refuse({ { "model", "Models/Platformer/barrel.glb" } }).find("has no skeleton: only a model with an armature can be animated") != std::string::npos);
		CHECK(refuse({ { "walk", 3 } }).find("walk") != std::string::npos);
		CHECK(refuse({ { "model", "Models/Robot/RobotExpressive.glb" }, { "entity", floor } }).find("no entity of the edited scene with an Animator") != std::string::npos);

		// Speeds and sizes.
		CHECK(refuse({ { "speeds", { { "walk", 5.0 }, { "run", 6.0 } } } }).find("The run goes at 6.00 m/s and the walk at 5.00") != std::string::npos);
		CHECK(refuse({ { "speeds", { { "walk", 0 } } } }).find("Parameter 'speeds': 'walk'") != std::string::npos);
		CHECK(refuse({ { "speeds", { { "walk", "fast" } } } }).find("Parameter 'speeds': 'walk'") != std::string::npos);
		CHECK(refuse({ { "speeds", { { "walk", 101.0 } } } }).find("between 0.05 and 100") != std::string::npos);
		CHECK(refuse({ { "speeds", { { "idle", 1.0 } } } }).find("not 'idle'") != std::string::npos);
		CHECK(refuse({ { "back", nullptr }, { "speeds", { { "back", 1.0 } } } }).find("There is a speed for 'back', but no clip") != std::string::npos);
		CHECK(refuse({ { "speeds", 3.0 } }).find("speeds") != std::string::npos);
		CHECK(refuse({ { "scale", 0 } }).find("'scale' must be a number more than 0") != std::string::npos);

		// A place no graph can be made at, before anything else is.
		const auto refusePath = [&](const std::string& path)
		{
			const EditorCommandResult result = harness.Try("animgraph.startLocomotion", { { "model", "Models/Robot/RobotExpressive.glb" }, { "path", path } });
			CHECK_FALSE_MESSAGE(result.Success, path);
			CHECK(result.ErrorKind == EditorCommandError::InvalidParameters);
			return result.Error;
		};
		CHECK(refusePath(c_RobotGraph).find("already exists") != std::string::npos);
		CHECK(refusePath("../Hero.stanimator").find("outside the asset directory") != std::string::npos);
		CHECK(refusePath("New/../../Hero.stanimator").find("outside the asset directory") != std::string::npos);
		CHECK(refusePath("New/Hero.stprefab").find("it has to end in .stanimator") != std::string::npos);
		CHECK(refusePath("New/Hero").find("it has to end in .stanimator") != std::string::npos);
		CHECK(refuse({ { "controller", c_RobotGraph }, { "path", "New/Hero.stanimator" } }).find("not both") != std::string::npos);
		CHECK_FALSE(FileSystem::Exists(harness.Project / "Assets" / "New"));
		CHECK(harness.GetDocument() == document);

		CHECK(harness.Run("asset.list") == files);
		CHECK(countTrash() == trashed);
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == steps);

		// One that stands still is no walk to measure: it plays at a usual pace, and that is said.
		const nlohmann::json guessed = harness.Run("animgraph.startLocomotion", { { "model", "Models/Robot/RobotExpressive.glb" }, { "walk", "Dance" }, { "run", nullptr }, { "left", "StrafeLeft" },
			{ "idle", nullptr } });
		INFO(guessed.dump(1, '\t'));
		REQUIRE(guessed["notes"].size() >= 2);
		CHECK(guessed["notes"][0].get<std::string>().find("The steps of 'Dance' cannot be measured (A foot never lifts)") != std::string::npos);
		CHECK(HasNote(guessed["notes"], "walks on the spot while it stands"));
		// The older sample's player always turns to where it walks.
		CHECK(guessed["script"].get<std::string>().find("never show: it has to move without turning") != std::string::npos);
		CHECK(guessed["compiles"] == true);

		CHECK(refuse({ { "scale", 2.0 }, { "entity", harness.AddRobot("Robot") } }).find("has a size of its own") != std::string::npos);
		harness.Run("edit.undo");
		// Told a speed it plays there as it was made.
		const nlohmann::json told = harness.Start({ { "walk", "Dance" }, { "run", nullptr }, { "left", nullptr }, { "scale", 0.5 }, { "speeds", { { "walk", 2.0 } } } });
		CHECK(HasNote(told["notes"], "it plays ahead at 2.00 m a second as it was made"));
		CHECK(GetStarted(told)["walk"] == glm::vec2(0.0f, 2.0f));
		CHECK(told["clips"][0]["playingSpeed"].get<float>() == doctest::Approx(1.0f).epsilon(0.01));

		harness.Run("play.start", { { "build", false } });
		CHECK(refuse(nlohmann::json::object()).find("The game is running") != std::string::npos);
		harness.Run("play.stop");
	}

	TEST_CASE("A start that fails after its clip setups were made takes them back")
	{
		RobotHarness harness(true, {}, true);
		harness.Run("scene.new", { { "force", true } });
		harness.Run("animgraph.create", { { "path", "Animations/Gone.stanimator" } });
		const nlohmann::json empty = harness.GetDocument("Animations/Gone.stanimator"); // It is loaded
		CHECK(empty["Graph"].value("Nodes", nlohmann::json::array()).empty());
		const auto listSetups = [&]() { return harness.Run("asset.list", { { "type", "AnimationClipSetup" } }); };
		const nlohmann::json setups = listSetups();
		const size_t steps = harness.Context.GetUndoStack().GetHistory().size();
		// Its file goes away behind the editor's back, which shows when it is written.
		const std::filesystem::path file = harness.Project / "Assets" / "Animations" / "Gone.stanimator";
		const std::optional<std::string> text = FileSystem::ReadText(file);
		REQUIRE(text);
		REQUIRE(FileSystem::Remove(file));
		const EditorCommandResult failed = harness.Try("animgraph.startLocomotion", { { "model", c_RobotModel }, { "controller", "Animations/Gone.stanimator" } });
		CHECK_FALSE(failed.Success);
		CHECK(failed.Error.find("Gone.stanimator") != std::string::npos);
		CHECK(listSetups() == setups);
		CHECK_FALSE(FileSystem::Exists(harness.Project / "Assets" / "Animations" / "Walking.Gone.stclip"));
		CHECK_FALSE(FileSystem::Exists(harness.Project / "Assets" / "Animations" / "Walking.Gone.stclip.meta"));
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == steps);
		// With the file back the same start makes them.
		REQUIRE(FileSystem::WriteText(file, *text));
		CHECK(harness.Start({ { "controller", "Animations/Gone.stanimator" } })["setups"].size() == 2);
	}
}
