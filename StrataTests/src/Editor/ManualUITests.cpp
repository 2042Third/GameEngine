#include <doctest/doctest.h>

#include "Editor/EditorContext.h"
#include "Editor/HarnessEditor.h"
#include "TestHelpers.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Log.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// Help > Manual: the first page of the Manual in the person's browser.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	bool HasLogged(std::string_view text)
	{
		const std::vector<LogEntry> entries = Log::GetBuffer().GetEntries();
		return std::any_of(entries.begin(), entries.end(), [text](const LogEntry& entry) { return entry.Message.find(text) != std::string::npos; });
	}

}

TEST_SUITE("Editor.UI.Manual")
{
	TEST_CASE("Help > Manual and F1 open the Manual's first page, in the launcher and in a project")
	{
		const std::filesystem::path page = EditorContext::GetDefaultManualDirectory() / "index.html";
		REQUIRE(FileSystem::IsRegularFile(page));
		for (const bool launcher : { true, false })
		{
			CAPTURE(launcher);
			HarnessEditor editor({}, launcher ? EditorOptions() : WithFeatureProject("ManualUI"));
			editor.Frames(3);
			REQUIRE(editor.Click("Menu.Help"));
			REQUIRE(editor.Click("Menu.Help.Manual"));
			REQUIRE(editor.Host->OpenedFiles.size() == 1);
			CHECK(editor.Host->OpenedFiles.back() == page);
			editor.Frames(2);
			editor.Harness.SetKey(ImGuiKey_F1, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_F1, false);
			editor.Frames(2);
			REQUIRE(editor.Host->OpenedFiles.size() == 2);
			CHECK(editor.Host->OpenedFiles.back() == page);
			CHECK_FALSE(HasLogged("No browser opened the Manual"));
		}
	}

	TEST_CASE("Without a browser the editor says which page to open")
	{
		HarnessEditor editor;
		editor.Host->CanOpenFiles = false;
		editor.Frames(3);
		REQUIRE(editor.Click("Menu.Help"));
		REQUIRE(editor.Click("Menu.Help.Manual"));
		CHECK(HasLogged("No browser opened the Manual: open "));
	}

	TEST_CASE("An installation without the Manual says where it belongs, and opens nothing")
	{
		EditorOptions options;
		options.ManualDirectory = CreateTemporaryDirectory("NoManual");
		HarnessEditor editor({}, options);
		editor.Frames(3);
		REQUIRE(editor.Click("Menu.Help"));
		REQUIRE(editor.Click("Menu.Help.Manual"));
		CHECK(HasLogged("The Manual is not where it belongs"));
		CHECK(editor.Host->OpenedFiles.empty());
	}
}
