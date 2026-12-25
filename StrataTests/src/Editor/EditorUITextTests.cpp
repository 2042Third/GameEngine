#include <doctest/doctest.h>

#include "Editor/ImGuiHarness.h"
#include "UI/ItemProbe.h"
#include "UI/Markdown.h"
#include "UI/TextFormat.h"
#include "UI/Widgets.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/PlatformDetection.h>

#include <imgui.h>

#include <cstdint>
#include <limits>
#include <optional>
#include <string>

using namespace Strata;
using namespace Strata::Tests;

TEST_SUITE("Editor.UI.Text")
{
	TEST_CASE("Markdown blocks: headings, paragraphs, list items and tables")
	{
		const std::vector<UI::MarkdownBlock> blocks = UI::ParseMarkdown(
			"# Third-Party Notices\r\n"
			"\n"
			"Strata includes the following\n"
			"software as `submodules`.\n"
			"\n"
			"| Library | License |\n"
			"| --- | :-: |\n"
			"| [GLFW](https://github.com/glfw/glfw) | zlib |\n"
			"| **ImGui** \\| docking | MIT |\n"
			"- one item\n"
			"  continued\n"
			"* two <https://example.com>\n"
			"## Fonts\n"
			"#notaheading\n");
		REQUIRE(blocks.size() == 7);
		CHECK(blocks[0].Type == UI::MarkdownBlockType::Heading);
		CHECK(blocks[0].Level == 1);
		CHECK(blocks[0].Text == "Third-Party Notices");
		CHECK(blocks[1].Type == UI::MarkdownBlockType::Paragraph);
		CHECK(blocks[1].Text == "Strata includes the following software as submodules.");
		REQUIRE(blocks[2].Type == UI::MarkdownBlockType::Table);
		REQUIRE(blocks[2].Rows.size() == 3);
		CHECK(blocks[2].Rows[0] == std::vector<std::string> { "Library", "License" });
		CHECK(blocks[2].Rows[1] == std::vector<std::string> { "GLFW", "zlib" });
		CHECK(blocks[2].Rows[2] == std::vector<std::string> { "ImGui | docking", "MIT" });
		CHECK(blocks[3].Type == UI::MarkdownBlockType::ListItem);
		CHECK(blocks[3].Text == "one item continued");
		CHECK(blocks[4].Text == "two https://example.com");
		CHECK(blocks[5].Type == UI::MarkdownBlockType::Heading);
		CHECK(blocks[5].Level == 2);
		// "#" without a space is text.
		CHECK(blocks[6].Type == UI::MarkdownBlockType::Paragraph);
		CHECK(blocks[6].Text == "#notaheading");
	}

	TEST_CASE("Inline Markdown keeps the text")
	{
		CHECK(UI::StripInlineMarkdown("[spdlog](https://x) (bundles [fmt](https://y))") == "spdlog (bundles fmt)");
		CHECK(UI::StripInlineMarkdown("[Inter](https://x) by `The Authors`") == "Inter by The Authors");
		CHECK(UI::StripInlineMarkdown("**bold** and \\*star\\*") == "bold and *star*");
		// Unclosed markup stays as it is.
		CHECK(UI::StripInlineMarkdown("[open (and `tick") == "[open (and `tick");
		CHECK(UI::StripInlineMarkdown("a < b > c") == "a < b > c");
		CHECK(UI::ParseMarkdown("").empty());
		CHECK(UI::ParseMarkdown("| --- |\n").empty());
	}

	TEST_CASE("The real notices parse into headings and tables")
	{
		const std::optional<std::string> notices = FileSystem::ReadText(FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "ThirdPartyNotices.md");
		REQUIRE(notices.has_value());
		const std::vector<UI::MarkdownBlock> blocks = UI::ParseMarkdown(*notices);
		REQUIRE_FALSE(blocks.empty());
		CHECK(blocks.front().Type == UI::MarkdownBlockType::Heading);
		size_t tables = 0;
		bool glfw = false;
		for (const UI::MarkdownBlock& block : blocks)
		{
			if (block.Type != UI::MarkdownBlockType::Table)
				continue;
			tables++;
			for (const std::vector<std::string>& row : block.Rows)
				glfw |= !row.empty() && row.front() == "GLFW";
		}
		CHECK(tables >= 2);
		CHECK(glfw);

		// And draw without a GPU.
		ImGuiHarness harness;
		harness.Frame([&]()
		{
			ImGui::Begin("Notices");
			UI::DrawMarkdown("Notices", blocks);
			ImGui::End();
		});
	}

	TEST_CASE("Times ago, initials and paths read naturally")
	{
		const int64_t now = 1'800'000'000;
		CHECK(UI::DescribeTimeAgo(now, now) == "just now");
		CHECK(UI::DescribeTimeAgo(now + 100, now) == "just now");
		CHECK(UI::DescribeTimeAgo(now - 90, now) == "a minute ago");
		CHECK(UI::DescribeTimeAgo(now - 5 * 60, now) == "5 minutes ago");
		CHECK(UI::DescribeTimeAgo(now - 90 * 60, now) == "an hour ago");
		CHECK(UI::DescribeTimeAgo(now - 3 * 3600, now) == "3 hours ago");
		CHECK(UI::DescribeTimeAgo(now - 30 * 3600, now) == "yesterday");
		CHECK(UI::DescribeTimeAgo(now - 4 * 86400, now) == "4 days ago");
		// 2026-01-01 00:00:00 UTC.
		CHECK(UI::DescribeTimeAgo(1'767'225'600, 1'767'225'600 + 60 * 86400) == "2026-01-01");
		// Times beyond the calendar (a list of recent projects is a file anyone can edit) neither overflow nor make dates
		// that do not exist: they count from 1970 or the year 9999.
		CHECK(UI::DescribeTimeAgo(std::numeric_limits<int64_t>::min(), now) == "1970-01-01");
		CHECK(UI::DescribeTimeAgo(-9'000'000'000'000'000'000, now) == "1970-01-01");
		CHECK(UI::DescribeTimeAgo(std::numeric_limits<int64_t>::max(), now) == "just now");
		CHECK(UI::DescribeTimeAgo(now - 4 * 86400, std::numeric_limits<int64_t>::max()) == "2027-01-11");
		CHECK(UI::DescribeTimeAgo(0, std::numeric_limits<int64_t>::max()) == "1970-01-01");
		CHECK(UI::DescribeTimeAgo(UI::c_LatestTime - 90, std::numeric_limits<int64_t>::max()) == "a minute ago");

		// Short ages, for what just happened (the viewport's agent chip, the Activity panel).
		CHECK(UI::DescribeSecondsAgo(0.4) == "now");
		CHECK(UI::DescribeSecondsAgo(-3.0) == "now");
		CHECK(UI::DescribeSecondsAgo(std::numeric_limits<double>::quiet_NaN()) == "now");
		CHECK(UI::DescribeSecondsAgo(3.7) == "3 s ago");
		CHECK(UI::DescribeSecondsAgo(125.0) == "2 min ago");
		CHECK(UI::DescribeSecondsAgo(7300.0) == "2 h ago");
		CHECK(UI::DescribeSecondsAgo(std::numeric_limits<double>::infinity()) == "277777777 h ago");

		CHECK(UI::GetInitials("Space Game") == "SG");
		CHECK(UI::GetInitials("FeatureTest") == "FT");
		CHECK(UI::GetInitials("tetris") == "T");
		CHECK(UI::GetInitials("MYGAME") == "M");
		CHECK(UI::GetInitials("my-cool_game") == "MC");
		CHECK(UI::GetInitials("\xC3\xA9t\xC3\xA9") == "\xC3\xA9");
		CHECK(UI::GetInitials("  ") == "?");

#if defined(ST_PLATFORM_WINDOWS)
		CHECK(UI::DisplayPath(FileSystem::FromUTF8("C:/Projects/Game")) == "C:\\Projects\\Game");
#else
		CHECK(UI::DisplayPath(FileSystem::FromUTF8("/home/me/Game")) == "/home/me/Game");
#endif
	}

	TEST_CASE("Ctrl+A in a text field selects its text, also with macOS key behaviors")
	{
		// ImGui swaps Cmd and Ctrl on macOS; the harness's Ctrl must still be ImGui's shortcut modifier there, or typing
		// after Ctrl+A would append instead of replacing (as the launcher tests found on macOS).
		for (const bool macBehaviors : { false, true })
		{
			CAPTURE(macBehaviors);
			ImGuiHarness harness;
			ImGui::GetIO().ConfigMacOSXBehaviors = macBehaviors;
			std::string value = "My Project";
			const auto draw = [&value]()
			{
				ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
				ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
				ImGui::Begin("Fields");
				UI::TextField("Test.Name", "Name", value);
				ImGui::End();
			};
			harness.Frame(draw);
			const std::optional<UI::ItemProbe::Item> field = UI::ItemProbe::Find("Test.Name");
			REQUIRE(field);
			harness.MoveMouse(field->GetCenter());
			harness.Frame(draw);
			harness.SetMouseButton(ImGuiMouseButton_Left, true);
			harness.Frame(draw);
			harness.SetMouseButton(ImGuiMouseButton_Left, false);
			harness.Frame(draw);

			harness.SetKey(ImGuiMod_Ctrl, true);
			harness.SetKey(ImGuiKey_A, true);
			harness.Frame(draw);
			harness.SetKey(ImGuiKey_A, false);
			harness.SetKey(ImGuiMod_Ctrl, false);
			harness.Frame(draw);
			harness.TypeText("Launcher Game");
			harness.Frame(draw);
			CHECK(value == "Launcher Game");
		}
	}

	TEST_CASE("Long paths are shortened at their start")
	{
		ImGuiHarness harness;
		harness.Frame([]()
		{
			const std::string path = "C:/Users/someone/Projects/Strata/Games/A Very Long Project Name/Game.stproj";
			const float full = ImGui::CalcTextSize(path.c_str()).x;
			CHECK(UI::ElideStart(path, full + 1.0f) == path);
			const float limit = full * 0.5f;
			const std::string shortened = UI::ElideStart(path, limit);
			CHECK(shortened.rfind("\xE2\x80\xA6", 0) == 0);
			CHECK(ImGui::CalcTextSize(shortened.c_str()).x <= limit);
			// The end is kept, and as much of it as fits.
			const std::string kept = shortened.substr(3);
			CHECK(path.size() >= kept.size());
			CHECK(path.compare(path.size() - kept.size(), kept.size(), kept) == 0);
			CHECK(ImGui::CalcTextSize(("\xE2\x80\xA6" + path.substr(path.size() - kept.size() - 1)).c_str()).x > limit);
			// Multibyte characters are never cut.
			const std::string accents = "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9";
			const std::string cut = UI::ElideStart(accents, ImGui::CalcTextSize(accents.c_str()).x * 0.5f);
			CHECK((cut.size() - 3) % 2 == 0);
		});
	}

	TEST_CASE("Long names are shortened at their end")
	{
		ImGuiHarness harness;
		harness.Frame([]()
		{
			const std::string name = "5 \xC2\xB7 EnemyProjectilesAndHazards";
			const float full = ImGui::CalcTextSize(name.c_str()).x;
			CHECK(UI::ElideEnd(name, full + 1.0f) == name);
			const float limit = full * 0.5f;
			const std::string shortened = UI::ElideEnd(name, limit);
			CHECK(shortened.ends_with("\xE2\x80\xA6"));
			CHECK(ImGui::CalcTextSize(shortened.c_str()).x <= limit);
			// The start is kept, and as much of it as fits.
			const std::string kept = shortened.substr(0, shortened.size() - 3);
			CHECK(name.starts_with(kept));
			CHECK(ImGui::CalcTextSize((name.substr(0, kept.size() + 1) + "\xE2\x80\xA6").c_str()).x > limit);
			// Multibyte characters are never cut, also where only one fits before a wide one.
			const std::string accents = "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9";
			const std::string cut = UI::ElideEnd(accents, ImGui::CalcTextSize(accents.c_str()).x * 0.5f);
			CHECK((cut.size() - 3) % 2 == 0);
			CHECK(UI::ElideEnd("a\xF0\x9F\x98\x80\xF0\x9F\x98\x80", ImGui::CalcTextSize("a\xE2\x80\xA6").x) == "a\xE2\x80\xA6");
			// Nothing fits: the ellipsis alone.
			CHECK(UI::ElideEnd(name, 0.0f) == "\xE2\x80\xA6");
		});
	}

	TEST_CASE("Names of a series are shortened in their middle, so that both ends tell them apart")
	{
		ImGuiHarness harness;
		harness.Frame([]()
		{
			const std::string left = "Walking_A_InPlace_Left";
			const std::string right = "Walking_A_InPlace_Right";
			const float full = ImGui::CalcTextSize(left.c_str()).x;
			CHECK(UI::ElideMiddle(left, full + 1.0f) == left);
			const float limit = full * 0.65f;
			for (const std::string& name : { left, right })
			{
				const std::string shortened = UI::ElideMiddle(name, limit);
				CAPTURE(shortened);
				CHECK(ImGui::CalcTextSize(shortened.c_str()).x <= limit);
				const size_t ellipsis = shortened.find("\xE2\x80\xA6");
				REQUIRE(ellipsis != std::string::npos);
				const std::string head = shortened.substr(0, ellipsis);
				const std::string tail = shortened.substr(ellipsis + 3);
				CHECK(name.starts_with(head));
				CHECK(name.ends_with(tail));
				CHECK(head.size() - tail.size() <= 1);
				CHECK(tail.size() >= 5);
				// As much of it as fits: a character more does not.
				const std::string longer = head.size() == tail.size() ? name.substr(0, head.size() + 1) + "\xE2\x80\xA6" + tail
					: head + "\xE2\x80\xA6" + name.substr(name.size() - tail.size() - 1);
				CHECK(ImGui::CalcTextSize(longer.c_str()).x > limit);
			}
			CHECK(UI::ElideMiddle(left, limit) != UI::ElideMiddle(right, limit));
			// Multibyte characters are never cut, and nothing that fits leaves the ellipsis alone.
			const std::string accents = "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9";
			for (float share = 0.1f; share < 1.0f; share += 0.1f)
			{
				const std::string cut = UI::ElideMiddle(accents, ImGui::CalcTextSize(accents.c_str()).x * share);
				CHECK((cut.find("\xE2\x80\xA6") % 2 == 0 && (cut.size() - 3) % 2 == 0));
			}
			CHECK(UI::ElideMiddle(left, 0.0f) == "\xE2\x80\xA6");
			CHECK(UI::ElideMiddle("", 0.0f).empty());
		});
	}

	TEST_CASE("Names under pictures take two lines, broken where a part of the name ends, and keep both their ends when that is not enough")
	{
		ImGuiHarness harness;
		harness.Frame([]()
		{
			auto width = [](std::string_view text) { return ImGui::CalcTextSize(text.data(), text.data() + text.size()).x; };
			CHECK(UI::WrapName("Rock", width("Rock") + 1.0f) == "Rock");
			// The break that keeps the most on the first line, at a separator or a capital.
			CHECK(UI::WrapName("Walking_A_InPlace_Left", width("Walking_A_InPl")) == "Walking_A_\nInPlace_Left");
			CHECK(UI::WrapName("Walking_A_InPlace_Right", width("Walking_A_InPl")) == "Walking_A_\nInPlace_Right");
			CHECK(UI::WrapName("RockWallMossy", width("RockWallM")) == "RockWall\nMossy");
			// None in the first line's second half: as much as fits.
			CHECK(UI::WrapName("abcdefghijklmnop", width("abcdefghij")) == "abcdefghij\nklmnop");
			CHECK(UI::WrapName("A_bcdefghijklmnop", width("A_bcdefghij")) == "A_bcdefghij\nklmnop");
			// Longer than two lines: the first is full, the second has the end.
			const std::string longest = "Pistol_Walk_Backward_Strafe_Diagonal_Left";
			const float limit = width("Pistol_Walk_Bac");
			const std::string wrapped = UI::WrapName(longest, limit);
			CAPTURE(wrapped);
			const size_t line = wrapped.find('\n');
			REQUIRE(line != std::string::npos);
			CHECK(wrapped.substr(0, line) == "Pistol_Walk_Bac");
			CHECK(wrapped.substr(line + 1).starts_with("\xE2\x80\xA6"));
			CHECK(wrapped.ends_with("_Left"));
			CHECK(width(std::string_view(wrapped).substr(line + 1)) <= limit);
			// Multibyte characters are never cut, nor in a width no character fits.
			const std::string accents = "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9";
			for (float share = 0.0f; share < 1.0f; share += 0.1f)
			{
				const std::string cut = UI::WrapName(accents, width(accents) * share);
				const size_t end = cut.find('\n');
				REQUIRE(end != std::string::npos);
				CHECK(end % 2 == 0);
				CHECK(end > 0);
			}
			CHECK(UI::WrapName("", 0.0f).empty());
		});
	}
}
