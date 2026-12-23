#include <doctest/doctest.h>

#include "Animation/RobotGaitKeys.h"
#include "Editor/CommandTestUtils.h"
#include "TestHelpers.h"

#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"

#include <Strata/Core/FileSystem.h>

#include <filesystem>
#include <string>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr const char* c_WalkClip = "57D5825B3AB8DCFD";
	constexpr const char* c_DanceClip = "D2261DDA1C78AC15";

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
				CreateMirroredClip("StrafeRight", "StrafeLeft"), CreateRobotGait("Back", { .Velocity = glm::vec2(0.0f, -2.5f), .Lift = 0.4f }) });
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
	};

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
}
