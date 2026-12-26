#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Editor/Blender/BlenderProgram.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "EditorLayer.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"

#include <Strata/Core/FileSystem.h>

#include <atomic>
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
			[](const std::filesystem::path& program, const std::atomic<bool>&)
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

		// A path typed in: one that is not there or too old changes nothing and is told why, a good one is kept.
		CHECK_FALSE(UI::ItemProbe::Find("Blender.Apply")->Enabled);
		const std::filesystem::path missing = root / "Missing" / c_ProgramName;
		REQUIRE(editor.ReplaceText("Blender.Program", FileSystem::ToUTF8(missing)));
		editor.Frames(1);
		REQUIRE(editor.Click("Blender.Apply"));
		settle();
		CHECK(programs.GetUserProgram().empty());
		CHECK(GetText("Blender.Error") == "There is no program '" + FileSystem::ToUTF8(missing) + "'. Name the program, or the folder it is in.");
		REQUIRE(editor.ReplaceText("Blender.Program", FileSystem::ToUTF8(old)));
		editor.Frames(1);
		REQUIRE(editor.Click("Blender.Apply"));
		settle();
		CHECK(programs.GetUserProgram().empty());
		CHECK(GetText("Blender.Error").find("is Blender 4.2.9: Strata needs Blender 4.5 or newer.") != std::string::npos);
		// As Windows Explorer's Copy as Path gives it, and confirmed with Enter
		REQUIRE(editor.ReplaceText("Blender.Program", "\"" + FileSystem::ToUTF8(newest) + "\""));
		editor.Harness.SetKey(ImGuiKey_Enter, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, false);
		editor.Frames(1);
		settle();
		CHECK(programs.GetUserProgram() == FileSystem::ToUTF8(newest));
		CHECK_FALSE(UI::ItemProbe::Find("Blender.Error"));
		REQUIRE(editor.ReplaceText("Blender.Program", FileSystem::ToUTF8(lts.parent_path())));
		editor.Frames(1);
		REQUIRE(editor.Click("Blender.Apply"));
		settle();
		CHECK(programs.GetUserProgram() == FileSystem::ToUTF8(lts.parent_path()));
		CHECK(GetText("Blender.Status") == "Uses Blender 4.5.18");

		// Typed, left with a click, and confirmed with Enter afterwards
		REQUIRE(editor.ReplaceText("Blender.Program", FileSystem::ToUTF8(newest)));
		REQUIRE(editor.Click("Blender.Status"));
		editor.Frames(1);
		REQUIRE_FALSE(ImGui::IsAnyItemActive());
		REQUIRE(editor.Click("Blender.Program"));
		editor.Harness.SetKey(ImGuiKey_Enter, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, false);
		editor.Frames(1);
		settle();
		CHECK(programs.GetUserProgram() == FileSystem::ToUTF8(newest));
		editor.RunToCompletion("blender.setProgram", { { "program", FileSystem::ToUTF8(lts) } });
		editor.Frames(2);

		// Changed elsewhere while the page is open: the field follows, so Apply has nothing to do.
		editor.RunToCompletion("blender.setProgram", { { "program", FileSystem::ToUTF8(newest) } });
		editor.Frames(2);
		CHECK(GetText("Blender.Status") == "Uses Blender 5.3.1");
		CHECK_FALSE(UI::ItemProbe::Find("Blender.Apply")->Enabled);

		// Installed meanwhile: Search Again finds it.
		const uint64_t version = programs.GetVersion();
		REQUIRE(editor.Click("Blender.Search"));
		settle();
		CHECK(programs.GetVersion() == version + 1);
	}

	TEST_CASE("The list of Blenders stays within the page")
	{
		ScopedEnvironmentVariable noOverride(Blender::c_EnvironmentVariable, "");
		const std::filesystem::path program = MakeProgram(CreateTemporaryDirectory("BlenderPageLong") / std::string(60, 'a') / std::string(60, 'b') / c_ProgramName,
			"Blender 5.3.1");
		for (const float scale : { 1.0f, 1.5f })
		{
			CAPTURE(scale);
			ImGuiHarness::Specification specification;
			specification.ContentScale = scale;
			HarnessEditor editor(specification, WithBlenders({ program }));
			editor.Frames(1);
			OpenPage(editor);
			// A row's highlight reaches half the space between items past its text.
			const float right = UI::ItemProbe::Find("Blender.Apply")->Max.x + ImGui::GetStyle().ItemSpacing.x * 0.5f;
			for (const char* key : { "Blender.Newest", "Blender.Found.0", "Blender.Search", "Blender.Status" })
			{
				CAPTURE(key);
				REQUIRE(UI::ItemProbe::Find(key));
				CHECK(UI::ItemProbe::Find(key)->Max.x <= right + 1.0f);
			}
			CHECK(UI::ItemProbe::Find("Blender.Found.0")->Max.y <= UI::ItemProbe::Find("Blender.Search")->Min.y);
		}
	}

	TEST_CASE("While a named Blender is asked, the page offers no other")
	{
		ScopedEnvironmentVariable noOverride(Blender::c_EnvironmentVariable, "");
		const std::filesystem::path program = MakeProgram(CreateTemporaryDirectory("BlenderPageAsking") / c_ProgramName, "Blender 5.3.1");
		const Ref<std::atomic<bool>> answer = CreateRef<std::atomic<bool>>(false);
		EditorOptions options;
		options.Blenders = CreateRef<const BlenderMachine>(BlenderMachine { []() { return std::vector<std::filesystem::path>(); },
			[answer](const std::filesystem::path& asked, const std::atomic<bool>& cancelled)
		{
			WaitUntil([&]() { return answer->load() || cancelled.load(); }, std::chrono::minutes(1));
			return BlenderInstallation { asked, BlenderVersion { 5, 3, 1 }, {}, {} };
		} });
		ScopedJobSystem jobs(2, 1);
		HarnessEditor editor({}, options);
		editor.Frames(1);
		REQUIRE(editor.Context().GetBlenderPrograms().SetUserProgram(FileSystem::ToUTF8(program)));
		editor.Layer->ShowPreferencesDialog("Editor.Blender");
		editor.Frames(3);
		CHECK(GetText("Blender.Status") == "Asking Blender for its version...");
		CHECK_FALSE(UI::ItemProbe::Find("Blender.Download"));
		answer->store(true);
		REQUIRE(editor.FramesUntil([&editor]() { return !editor.Context().GetBlenderPrograms().IsSearching(); }));
		editor.Frames(2);
		CHECK(GetText("Blender.Status") == "Uses Blender 5.3.1");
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
			// One below or beside the other.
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
		// The way out is the variable's, so nothing here pretends to help.
		CHECK(GetText("Blender.Environment") == "The environment variable STRATA_BLENDER names this program. Remove it and restart Strata to choose one here.");
		CHECK_FALSE(UI::ItemProbe::Find("Blender.Download"));
		CHECK_FALSE(UI::ItemProbe::Find("Blender.Browse")->Enabled);
		CHECK_FALSE(UI::ItemProbe::Find("Blender.Apply")->Enabled);
		CHECK(UI::ItemProbe::Find("Blender.Search")->Enabled);
	}
}
