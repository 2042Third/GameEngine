#include <doctest/doctest.h>

#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapSettings.h"

#include <Strata/Core/FileSystem.h>

#include <spdlog/fmt/fmt.h>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

using namespace Strata;

namespace
{

	// The text between "<!-- keymap-table: <preset> -->" and the next "<!-- end keymap-table -->" (both on lines of their
	// own), without them; nullopt without both.
	std::optional<std::string> FindTable(const std::string& manual, std::string_view preset)
	{
		const std::string begin = fmt::format("<!-- keymap-table: {} -->\n", preset);
		const std::string end = "<!-- end keymap-table -->";
		const size_t start = manual.find(begin);
		if (start == std::string::npos)
			return std::nullopt;
		const size_t tableStart = start + begin.size();
		const size_t stop = manual.find(end, tableStart);
		if (stop == std::string::npos)
			return std::nullopt;
		return manual.substr(tableStart, stop - tableStart);
	}

}

TEST_SUITE("Docs.Manual.Keymap")
{
	TEST_CASE("Docs/Manual/Keymap.md lists each preset's keys as the keymap has them")
	{
		const std::filesystem::path path = FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "Docs" / "Manual" / "Keymap.md";
		const std::optional<std::string> manual = FileSystem::ReadText(path);
		REQUIRE(manual.has_value());
		const EditorKeymap keymap = EditorKeymap::CreateDefault();
		for (const char* preset : { EditorKeymap::c_StrataPreset, EditorKeymap::c_BlenderPreset })
		{
			CAPTURE(preset);
			const std::string expected = EditorKeymapSettings::FormatMarkdownTable(keymap, preset);
			REQUIRE_FALSE(expected.empty());
			const std::optional<std::string> table = FindTable(*manual, preset);
			REQUIRE_MESSAGE(table.has_value(), "the manual has no table of the preset between its markers");
			// The failure prints the table as the manual should hold it (editor.shortcuts {"preset": ..., "markdown": true}
			// answers it too), between lines that make it easy to copy.
			if (*table != expected)
				FAIL_CHECK(fmt::format("The manual's {0} table differs from the keymap's, which reads:\n<!-- keymap-table: {0} -->\n{1}"
					"<!-- end keymap-table -->", preset, expected));
		}
	}

	TEST_CASE("The keymap's Markdown tables have a row per action and say what a preset leaves unbound")
	{
		const EditorKeymap keymap = EditorKeymap::CreateDefault();
		const std::string strata = EditorKeymapSettings::FormatMarkdownTable(keymap, EditorKeymap::c_StrataPreset);
		CHECK(strata.starts_with("| Action | Where | Keys |\n| --- | --- | --- |\n| "));
		size_t rows = 0;
		for (char character : strata)
			rows += character == '\n' ? 1 : 0;
		CHECK(rows == keymap.GetActions().size() + 2);
		CHECK(strata.find("| Undo | Everywhere | Ctrl+Z |\n") != std::string::npos);
		CHECK(strata.find("| Move (Modal) | Scene view | unbound |\n") != std::string::npos);
		const std::string blender = EditorKeymapSettings::FormatMarkdownTable(keymap, EditorKeymap::c_BlenderPreset);
		CHECK(blender.find("| Move (Modal) | Scene view | G |\n") != std::string::npos);
		CHECK(EditorKeymapSettings::FormatMarkdownTable(keymap, "Maya").empty());
	}
}
