#include <doctest/doctest.h>

#include "Editor/Blender/BlenderProgram.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "EditorLayer.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"

#include <Strata/Core/FileSystem.h>

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

#if defined(ST_PLATFORM_WINDOWS)
	constexpr const char* c_ProgramName = "blender.exe";
#else
	constexpr const char* c_ProgramName = "blender";
#endif

	std::filesystem::path MakeProgram(const std::filesystem::path& path, const std::string& contents)
	{
		std::error_code error;
		std::filesystem::create_directories(path.parent_path(), error);
		REQUIRE(FileSystem::WriteText(path, contents));
		std::filesystem::permissions(path, std::filesystem::perms::owner_exec, std::filesystem::perm_options::add, error);
		REQUIRE_FALSE(error);
		return path;
	}

	// An editor on a machine where these files stand for Blenders of the versions they hold.
	EditorOptions WithBlenders(std::vector<std::filesystem::path> programs)
	{
		EditorOptions options;
		options.Blenders = CreateRef<const BlenderMachine>(BlenderMachine { [programs = std::move(programs)]() { return programs; },
			[](const std::filesystem::path& program)
		{
			BlenderInstallation installation;
			installation.Program = program;
			installation.Version = Blender::ParseVersion(FileSystem::ReadText(program).value_or(std::string()));
			if (!installation.Version || *installation.Version < Blender::c_OldestVersion)
				installation.Problem = "Strata needs Blender 4.5 or newer.";
			return installation;
		} });
		return options;
	}

	std::string GetText(const char* key)
	{
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
		return item ? item->Text : std::string("(not drawn)");
	}

	void OpenPage(HarnessEditor& editor)
	{
		editor.Layer->ShowPreferencesDialog("Editor.Blender");
		editor.Frames(2);
		REQUIRE(editor.Layer->GetPreferencesDialog().IsOpen());
		REQUIRE(editor.FramesUntil([&editor]() { return editor.Context().GetBlenderPrograms().HasSearched() && !editor.Context().GetBlenderPrograms().IsSearching(); }));
		editor.Frames(2);
	}

}

TEST_SUITE("Editor.UI.BlenderPage")
{
	TEST_CASE("The Blender page finds the Blenders here, and a click chooses one")
	{
		ScopedEnvironmentVariable noOverride(Blender::c_EnvironmentVariable, "");
		const std::filesystem::path root = CreateTemporaryDirectory("BlenderPage");
		const std::filesystem::path lts = MakeProgram(root / "4.5" / c_ProgramName, "Blender 4.5.18 LTS");
		const std::filesystem::path newest = MakeProgram(root / "5.3" / c_ProgramName, "Blender 5.3.1");
		const std::filesystem::path old = MakeProgram(root / "4.2" / c_ProgramName, "Blender 4.2.9 LTS");
		HarnessEditor editor({}, WithBlenders({ old, lts, newest }));
		editor.Frames(1);
		CHECK_FALSE(editor.Context().GetBlenderPrograms().HasSearched());
		OpenPage(editor);
		const BlenderPrograms& programs = editor.Context().GetBlenderPrograms();

		CHECK(GetText("Blender.Status") == "Uses Blender 5.3.1");
		CHECK(GetText("Blender.Found.0").starts_with("Blender 5.3.1 "));
		CHECK(GetText("Blender.Found.1").starts_with("Blender 4.5.18 "));
		CHECK(GetText("Blender.Found.2").starts_with("Blender 4.2.9 "));
		CHECK_FALSE(UI::ItemProbe::Find("Blender.Found.2")->Enabled); // Too old: shown, not offered
		CHECK_FALSE(UI::ItemProbe::Find("Blender.Browse")->Enabled);  // The harness has no window for the system's picker

		const auto settle = [&editor, &programs]()
		{
			REQUIRE(editor.FramesUntil([&]() { return !programs.IsSearching() && editor.Layer->GetCommandRunner().GetPendingCount() == 0; }));
			editor.Frames(2);
		};
		REQUIRE(editor.Click("Blender.Found.1"));
		settle();
		CHECK(programs.GetUserProgram() == FileSystem::ToUTF8(lts));
		CHECK(GetText("Blender.Status") == "Uses Blender 4.5.18");
		REQUIRE(editor.Click("Blender.Newest"));
		settle();
		CHECK(programs.GetUserProgram().empty());
		CHECK(GetText("Blender.Status") == "Uses Blender 5.3.1");

		// A path typed in: one that is not there or too old changes nothing, a good one is kept.
		CHECK_FALSE(UI::ItemProbe::Find("Blender.Apply")->Enabled);
		REQUIRE(editor.ReplaceText("Blender.Program", FileSystem::ToUTF8(old)));
		editor.Frames(1);
		REQUIRE(editor.Click("Blender.Apply"));
		settle();
		CHECK(programs.GetUserProgram().empty());
		REQUIRE(editor.ReplaceText("Blender.Program", FileSystem::ToUTF8(lts.parent_path())));
		editor.Frames(1);
		REQUIRE(editor.Click("Blender.Apply"));
		settle();
		CHECK(programs.GetUserProgram() == FileSystem::ToUTF8(lts.parent_path()));
		CHECK(GetText("Blender.Status") == "Uses Blender 4.5.18");
	}

	TEST_CASE("The Blender page says what is wrong with the person's Blender, and where to get one")
	{
		ScopedEnvironmentVariable noOverride(Blender::c_EnvironmentVariable, "");
		for (const float scale : { 1.0f, 1.5f })
		{
			CAPTURE(scale);
			ImGuiHarness::Specification specification;
			specification.ContentScale = scale;
			HarnessEditor bare(specification);
			bare.Frames(1);
			OpenPage(bare);
			CHECK(GetText("Blender.Status") == "No Blender was found");
			CHECK(UI::ItemProbe::Find("Blender.Download"));
			CHECK_FALSE(UI::ItemProbe::Find("Blender.Newest"));
			CHECK(UI::ItemProbe::Find("Blender.Search")->Enabled);
			// Everything of the page is within the dialog, one below or beside the other.
			CHECK(UI::ItemProbe::Find("Blender.Program")->Max.x < UI::ItemProbe::Find("Blender.Browse")->Min.x);
			CHECK(UI::ItemProbe::Find("Blender.Browse")->Max.x < UI::ItemProbe::Find("Blender.Apply")->Min.x);
			CHECK(UI::ItemProbe::Find("Blender.Search")->Max.y < UI::ItemProbe::Find("Blender.Program")->Min.y);
		}

		// STRATA_BLENDER names one that is not there.
		const std::filesystem::path missing = CreateTemporaryDirectory("BlenderPageMissing") / c_ProgramName;
		ScopedEnvironmentVariable environment(Blender::c_EnvironmentVariable, FileSystem::ToUTF8(missing));
		HarnessEditor editor;
		editor.Frames(1);
		OpenPage(editor);
		CHECK(GetText("Blender.Status") == "This program cannot be used");
		CHECK(GetText("Blender.Problem").find("there is no program") != std::string::npos);
	}
}
