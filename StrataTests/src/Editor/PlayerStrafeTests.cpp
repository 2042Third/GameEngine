#include <doctest/doctest.h>

#include "Animation/RobotGaitKeys.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/SampleImports.h"
#include "TestHelpers.h"

#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/PlayerStrafe.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Input/InputActionSet.h>
#include <Strata/Project/Project.h>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr const char* c_RobotGraph = "Animations/Robot.stanimator";
	constexpr const char* c_PlayerFiles[] = { "ThirdPersonPlayer.h", "ThirdPersonPlayer.cpp" };

	std::filesystem::path GetSamples()
	{
		return FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "Samples";
	}

	std::string Read(const std::filesystem::path& file)
	{
		const std::optional<std::string> text = FileSystem::ReadText(file);
		REQUIRE_MESSAGE(text, FileSystem::ToUTF8(file));
		return *text;
	}

	// Without the carriage returns git may give the files on Windows.
	std::string ReadLF(const std::filesystem::path& file)
	{
		std::string text = Read(file);
		std::erase(text, '\r');
		return text;
	}

	EditorContextSpecification MakeSpecification()
	{
		EditorContextSpecification specification;
		specification.WatchAssetFiles = false;
		specification.HotReloadScripts = false;
		specification.SamplesDirectory = GetSamples();
		return specification;
	}

	// A copy of the Third-Person sample with its course open: today's, or one made with 0.10.0.
	struct PlayerHarness
	{
		EditorContext Context { MakeSpecification() };
		EditorCommandRegistry Commands;
		std::filesystem::path Project;

		// Takes a map away from the project's input actions (before it is opened).
		void RemoveMap(std::string_view name)
		{
			const std::filesystem::path path = Project / "ThirdPerson.stproj";
			std::optional<nlohmann::json> document = JsonUtils::Parse(Read(path));
			REQUIRE(document);
			nlohmann::json& maps = document->at("Settings").at("Input.Actions").at("Value").at("Maps");
			REQUIRE(std::erase_if(maps.get_ref<nlohmann::json::array_t&>(), [name](const nlohmann::json& map) { return map.at("Name") == name; }) == 1);
			REQUIRE(FileSystem::WriteText(path, JsonUtils::Dump(*document, 1, '\t')));
		}

		explicit PlayerHarness(bool older = true)
		{
			std::string error;
			Project = CopySampleProject("ThirdPerson", &error);
			REQUIRE_MESSAGE(!Project.empty(), error);
			if (older)
				MakeOlderThirdPerson(Project);
		}

		void Open()
		{
			SampleImports::Give(Project);
			Run("project.open", { { "path", FileSystem::ToUTF8(Project) } });
			SampleImports::Keep(Project);
			Run("scene.open", { { "scene", "Scenes/Course.stscene" } });
		}

		std::filesystem::path GetScript(const char* name) const { return Project / "Scripts" / name; }

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object()) { return RunCommandToCompletion(Context, Commands, name, parameters); }

		EditorCommandResult Try(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return CompleteCommand(Context, Commands.Execute(Context, name, parameters));
		}

		nlohmann::json Strafe() { return Run("script.strafe", { { "controller", c_RobotGraph } }); }

		nlohmann::json GetAim()
		{
			const nlohmann::json* actions = Context.GetProject()->GetSettings().FindSection(InputActionSet::c_SectionId);
			REQUIRE(actions);
			const std::optional<InputActionSet> set = InputActionSet::FromJson(*actions);
			REQUIRE(set);
			const std::optional<InputActionLocation> aim = set->FindAction(PlayerStrafe::c_AimAction);
			if (!aim)
				return nullptr;
			nlohmann::json bindings = nlohmann::json::array();
			for (const InputBinding& binding : set->GetAction(*aim).Bindings)
				bindings.push_back(binding.ToString());
			return bindings;
		}
	};

}

TEST_SUITE("Editor.ClipMovement.Player")
{
	TEST_CASE("An untouched player of 0.10.0 becomes today's with its action Aim, in one undo step and with the old files in the trash")
	{
		PlayerHarness harness;
		const std::string oldCode = Read(harness.GetScript("ThirdPersonPlayer.cpp"));
		harness.Open();
		const nlohmann::json before = harness.Strafe();
		INFO(before.dump());
		CHECK(before["strafes"] == false);
		CHECK(before["canUpdate"] == true);
		CHECK(before["hasAimMap"] == true);
		CHECK(before["hasAimAction"] == false);
		CHECK(before["class"] == "ThirdPersonPlayer"); // On the robot's parent
		CHECK(before["file"] == "Scripts/ThirdPersonPlayer.cpp");
		// Where it turns.
		size_t start = 0;
		for (int64_t line = 1; line < before["line"].get<int64_t>(); line++)
			start = oldCode.find('\n', start) + 1;
		CHECK(oldCode.substr(start, oldCode.find('\n', start) - start).find("SetWorldRotation(") != std::string::npos);

		const nlohmann::json updated = harness.Run("script.updatePlayer");
		CHECK(updated["files"] == nlohmann::json({ "Scripts/ThirdPersonPlayer.h", "Scripts/ThirdPersonPlayer.cpp" }));
		for (const char* file : c_PlayerFiles)
			CHECK(ReadLF(harness.GetScript(file)) == ReadLF(GetSamples() / "ThirdPerson" / "Scripts" / file));
		CHECK(harness.GetAim() == nlohmann::json(PlayerStrafe::GetAimControls()));
		CHECK_FALSE(harness.Context.IsSceneModified());
		const nlohmann::json after = harness.Strafe();
		CHECK(after["strafes"] == true);
		CHECK(after["hasAimAction"] == true);
		CHECK(after["canUpdate"] == false);
		CHECK_FALSE(harness.Try("script.updatePlayer").Success);
		size_t kept = 0;
		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(harness.Project / ".strata" / "Trash"))
			kept += FileSystem::Exists(entry.path() / "Trashed.json") && Read(entry.path() / "Scripts" / "ThirdPersonPlayer.cpp") == oldCode;
		CHECK(kept == 1);

		harness.Run("edit.undo");
		CHECK(Read(harness.GetScript("ThirdPersonPlayer.cpp")) == oldCode);
		CHECK(harness.GetAim().is_null());
		harness.Run("edit.redo");
		CHECK(harness.GetAim().size() == 2);
		// What somebody typed since is never written over.
		const std::string typed = Read(harness.GetScript("ThirdPersonPlayer.cpp")) + "// Mine\n";
		REQUIRE(FileSystem::WriteText(harness.GetScript("ThirdPersonPlayer.cpp"), typed));
		CHECK_FALSE(harness.Try("edit.undo").Success);
		CHECK(Read(harness.GetScript("ThirdPersonPlayer.cpp")) == typed);
		CHECK(harness.GetAim().size() == 2);
	}

	TEST_CASE("Updating the player adds the map Gameplay where the project has none, and keeps the bindings of an Aim it has")
	{
		PlayerHarness mapless;
		mapless.RemoveMap("Gameplay");
		mapless.Open();
		CHECK(mapless.Strafe()["hasAimMap"] == false);
		mapless.Run("script.updatePlayer");
		CHECK(mapless.GetAim() == nlohmann::json(PlayerStrafe::GetAimControls()));
		mapless.Run("edit.undo");
		CHECK(mapless.GetAim().is_null());
		CHECK(mapless.Strafe()["hasAimMap"] == false);

		PlayerHarness bound;
		bound.Open();
		bound.Run("inputActions.setAction", { { "action", PlayerStrafe::c_AimAction }, { "kind", "Button" }, { "bindings", { "Key/Q" } } });
		bound.Run("script.updatePlayer");
		CHECK(bound.GetAim() == nlohmann::json({ "Key/Q" }));
		CHECK(bound.Strafe()["controls"] == "Key/Q");
		// Bound to nothing: it is there, and nothing holds it.
		bound.Run("inputActions.setAction", { { "action", PlayerStrafe::c_AimAction }, { "kind", "Button" }, { "bindings", nlohmann::json::array() } });
		const PlayerStrafe unbound = PlayerStrafe::Find(bound.Context, UUID::Null());
		CHECK(unbound.HasAimAction);
		CHECK(unbound.AimControls.empty());
		CHECK(unbound.AimNames.empty());
	}

	TEST_CASE("The player's files are replaced together or not at all")
	{
		PlayerHarness harness;
		harness.Open();
		const std::filesystem::path code = harness.GetScript("ThirdPersonPlayer.cpp");
		const std::string header = Read(harness.GetScript("ThirdPersonPlayer.h"));
		const std::string text = Read(code);
		std::error_code error;
		std::filesystem::permissions(code, std::filesystem::perms::owner_write | std::filesystem::perms::group_write | std::filesystem::perms::others_write,
			std::filesystem::perm_options::remove, error);
		REQUIRE_FALSE(error);
		// Some systems replace a read-only file: there is nothing to refuse there.
		if (!FileSystem::WriteText(code, text))
		{
			const EditorCommandResult refused = harness.Try("script.updatePlayer");
			CHECK_FALSE(refused.Success);
			CHECK(refused.Error.find("could not be written") != std::string::npos);
			CHECK(Read(harness.GetScript("ThirdPersonPlayer.h")) == header);
			CHECK(Read(code) == text);
			CHECK(harness.GetAim().is_null());
			CHECK_FALSE(harness.Context.GetUndoStack().CanUndo());
		}
		std::filesystem::permissions(code, std::filesystem::perms::owner_write, std::filesystem::perm_options::add, error);
		harness.Run("script.updatePlayer");
		CHECK(Read(code) != text);
	}

	TEST_CASE("Controls are told in people's words")
	{
		const auto describe = [](const char* text)
		{
			const std::optional<InputBinding> binding = InputBinding::Parse(text);
			REQUIRE_MESSAGE(binding, text);
			return PlayerStrafe::DescribeBinding(*binding);
		};
		CHECK(describe("Mouse/Right") == "the right mouse button");
		CHECK(describe("Gamepad/LeftTrigger+") == "the left trigger");
		CHECK(describe("Gamepad/LeftBumper") == "the left bumper");
		CHECK(describe("Gamepad/RightX+") == "the right stick");
		CHECK(describe("Key/Q") == "the key Q");
		CHECK(describe("Key/LeftShift") == "the key Left Shift");
	}

	TEST_CASE("A player somebody changed stays as it is, and one with other line endings is still the sample's")
	{
		PlayerHarness harness;
		const std::filesystem::path code = harness.GetScript("ThirdPersonPlayer.cpp");
		std::string text = ReadLF(code);
		for (size_t at = text.find('\n'); at != std::string::npos; at = text.find('\n', at + 2))
			text.replace(at, 1, "\r\n");
		REQUIRE(FileSystem::WriteBytes(code, std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size())));
		harness.Open();
		CHECK(harness.Strafe()["canUpdate"] == true);

		const std::string changed = text + "// A change of my own\r\n";
		REQUIRE(FileSystem::WriteBytes(code, std::span(reinterpret_cast<const uint8_t*>(changed.data()), changed.size())));
		const nlohmann::json strafe = harness.Strafe();
		CHECK(strafe["canUpdate"] == false);
		CHECK(strafe["file"] == "Scripts/ThirdPersonPlayer.cpp");
		CHECK(strafe["lines"] == std::string(PlayerStrafe::c_Lines));
		const EditorCommandResult refused = harness.Try("script.updatePlayer");
		CHECK_FALSE(refused.Success);
		CHECK(refused.Error.find("it was changed") != std::string::npos);
		CHECK(Read(code) == changed);
		CHECK(harness.GetAim().is_null());
		CHECK_FALSE(harness.Context.GetUndoStack().CanUndo());
		CHECK_FALSE(FileSystem::Exists(harness.Project / ".strata" / "Trash"));

		// The lines in it are what the editor looks for.
		REQUIRE(FileSystem::WriteText(code, changed + "/*\n" + std::string(PlayerStrafe::c_Lines) + "*/\n"));
		CHECK(harness.Strafe()["strafes"] == true);
	}

	TEST_CASE("The sample's player strafes, and the lines for other scripts are those the Manual prints and the API test module compiles")
	{
		PlayerHarness harness(false);
		harness.Open();
		const nlohmann::json strafe = harness.Strafe();
		CHECK(strafe["strafes"] == true);
		CHECK(strafe["hasAimAction"] == true);
		CHECK(strafe["canUpdate"] == false);
		CHECK(harness.GetAim() == nlohmann::json(PlayerStrafe::GetAimControls()));
		// As fast as the sample's steps reach; the graph is found by the character's Animator or named.
		CHECK(strafe["reach"].get<float>() == doctest::Approx(1.92f).epsilon(0.01));
		CHECK(harness.Run("script.strafe")["reach"].is_null());

		const std::string compiled = ReadLF(FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "StrataTests" / "Scripts" / "API" / "CharacterScripts.cpp");
		CHECK(compiled.find(PlayerStrafe::c_Lines) != std::string::npos);
		// The Manual prints them too.
		const std::string manual = ReadLF(FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "Docs" / "Manual" / "AnimateInBlender.md");
		CHECK(manual.find(PlayerStrafe::c_Lines) != std::string::npos);

		// In the main menu the same robot dances: its script turns nothing, and the player is still the one of the course.
		harness.Run("scene.open", { { "scene", "Scenes/MainMenu.stscene" }, { "force", true } });
		CHECK(harness.Strafe()["strafes"] == true);
		CHECK(harness.Strafe()["class"] == "ThirdPersonPlayer");

		// A scene without the character, and a project without the class: nothing is known of its script.
		harness.Run("scene.new", { { "force", true } });
		CHECK(harness.Strafe()["file"] == "Scripts/ThirdPersonPlayer.cpp"); // The sample's by its name
		REQUIRE(FileSystem::Remove(harness.GetScript("ThirdPersonPlayer.cpp")));
		CHECK(harness.Strafe()["file"].is_null());
		CHECK(harness.Strafe()["strafes"] == false);
	}
}
