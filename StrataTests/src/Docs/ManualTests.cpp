#include <doctest/doctest.h>

#include "ManualBuild.h"
#include "ManualPages.h"
#include "TestHelpers.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Platform.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

// The Manual's pages: what CMake/StrataManualTool makes of Docs/Manual (Docs/DeveloperGuide.md, "The Manual").

using namespace Strata;
using namespace Strata::ManualTool;

namespace
{

	constexpr const char* c_GuidePath = "Docs/Manual/Guide.md";
	constexpr const char* c_SkillPath = ".claude/skills/strata-scripting/SKILL.md";

	std::string ReadText(const std::filesystem::path& path)
	{
		const std::optional<std::string> text = FileSystem::ReadText(path);
		REQUIRE_MESSAGE(text.has_value(), "cannot read ", FileSystem::ToUTF8(path));
		return *text;
	}

	std::string Join(const std::vector<std::string>& lines)
	{
		std::string text;
		for (const std::string& line : lines)
			text += "\n  " + line;
		return text;
	}

	ConvertOptions MakeOptions()
	{
		ConvertOptions options;
		options.Version = "1.2.3";
		options.RepositoryURL = "https://example.com/blob/v1.2.3/";
		options.RepositoryHas = [](std::string_view path) { return path == "Docs/Architecture.md"; };
		options.ReadDocument = [](std::string_view path) -> std::optional<std::string>
		{
			if (path != "Docs/Architecture.md")
				return std::nullopt;
			return "# How the engine fits together\n\n## X\n";
		};
		return options;
	}

	// An index that lists the guide, the guide with this text, and a skill.
	ConvertResult ConvertGuide(const std::string& guide)
	{
		return Convert({
			{ std::string(c_IndexPage), "# The Manual\n\n## All guides\n\n### Building\n\n- [Guide](Guide.md)\n" },
			{ c_GuidePath, guide },
			{ c_SkillPath, "---\nname: strata-scripting\n---\n\n# Scripting for agents\n\n## Audio\n\nCalls.\n" }
		}, MakeOptions());
	}

	const std::string& FindFile(const std::vector<OutputFile>& files, std::string_view path)
	{
		const auto found = std::find_if(files.begin(), files.end(), [path](const OutputFile& file) { return file.Path == path; });
		REQUIRE_MESSAGE(found != files.end(), "no ", std::string(path));
		return found->Text;
	}

	// What the page shows between its <main> tags for the Markdown after the title "# Guide".
	std::string Show(const std::string& markdown)
	{
		const ConvertResult result = ConvertGuide("# Guide\n\n" + markdown);
		INFO("Problems:", Join(result.Errors));
		CHECK(result.Errors.empty());
		const std::string& page = FindFile(result.Pages, "Guide.html");
		const std::string title = "<h1 id=\"guide\">Guide</h1>\n";
		const size_t start = page.find(title);
		const size_t end = page.find("</main>");
		REQUIRE(start != std::string::npos);
		REQUIRE(end != std::string::npos);
		return page.substr(start + title.size(), end - start - title.size());
	}

	std::vector<SourcePage> ReadRepositoryPages()
	{
		const std::filesystem::path root = FileSystem::FromUTF8(STRATA_SOURCE_DIR);
		std::vector<SourcePage> pages;
		std::error_code error;
		for (std::filesystem::directory_iterator entry(root / "Docs" / "Manual", error), end; !error && entry != end; entry.increment(error))
		{
			if (entry->path().extension() == ".md")
				pages.push_back({ "Docs/Manual/" + FileSystem::ToUTF8(entry->path().filename()), ReadText(entry->path()) });
		}
		REQUIRE(!error);
		for (const char* skill : { "strata-editor-automation", "strata-make-a-game", "strata-scripting" })
		{
			const std::string path = std::string(".claude/skills/") + skill + "/SKILL.md";
			pages.push_back({ path, ReadText(root / path) });
		}
		return pages;
	}

}

TEST_SUITE("Docs.Manual")
{
	TEST_CASE("Paragraphs, emphasis, code and characters HTML reserves")
	{
		CHECK(Show("One\ntwo **bold *and* `co*de`** end.\n\nThree\n") == "<p>One\ntwo <strong>bold <em>and</em> <code>co*de</code></strong> end.</p>\n<p>Three</p>\n");
		CHECK(Show("a < b & \"c\" <id> 2 * 3 * 4 snake_case_name\n") == "<p>a &lt; b &amp; &quot;c&quot; &lt;id&gt; 2 * 3 * 4 snake_case_name</p>\n");
		CHECK(Show("`` a ` b `` and \\*stars\\*, _this_ and ` alone\n") == "<p><code>a ` b</code> and *stars*, <em>this</em> and ` alone</p>\n");
		CHECK(Show("**Bold with `**` in it**, and ** alone\n") == "<p><strong>Bold with <code>**</code> in it</strong>, and ** alone</p>\n");
		CHECK(Show("At https://example.com/a?b=c.\n")
			== "<p>At <a href=\"https://example.com/a?b=c\" target=\"_blank\" rel=\"noopener\">https://example.com/a?b=c</a>.</p>\n");
		CHECK(Show("<!-- a mark for a tool -->\nText\n<!-- end -->\n") == "<p>Text</p>\n");
		CHECK(Show("") == "");
	}

	TEST_CASE("Lists nest, count on and hold blocks")
	{
		CHECK(Show("- one\n  goes on\n- two\n  - inner\n") == "<ul>\n<li>one\ngoes on\n</li>\n<li>two\n<ul>\n<li>inner\n</li>\n</ul>\n</li>\n</ul>\n");
		// A blank line between items makes them paragraphs, as on GitHub.
		CHECK(Show("1. one\n\n2. two\n") == "<ol>\n<li><p>one</p>\n</li>\n<li><p>two</p>\n</li>\n</ol>\n");
		CHECK(Show("- item\n\n  | A | B |\n  | --- | ---: |\n  | `a\\|b` | 2 |\n\nAfter\n")
			== "<ul>\n<li><p>item</p>\n<div class=\"table\"><table>\n<thead>\n<tr><th>A</th><th class=\"right\">B</th></tr>\n</thead>\n<tbody>\n"
			   "<tr><td><code>a|b</code></td><td class=\"right\">2</td></tr>\n</tbody>\n</table></div>\n</li>\n</ul>\n<p>After</p>\n");
		// Code at the margin ends a list, and the list after it goes on with its number.
		CHECK(Show("3. three\n\n```cpp\nint a < b;\n\n\tb();\n```\n\n4. four\n")
			== "<ol start=\"3\">\n<li>three\n</li>\n</ol>\n<pre><code class=\"language-cpp\">int a &lt; b;\n\n\tb();\n</code></pre>\n<ol start=\"4\">\n<li>four\n</li>\n</ol>\n");
		CHECK(Show("- run\n\n  ```sh\n  a \\\n    b\n  ```\n") == "<ul>\n<li><p>run</p>\n<pre><code class=\"language-sh\">a \\\n  b\n</code></pre>\n</li>\n</ul>\n");
		// A number or a dash inside a sentence starts no list.
		CHECK(Show("At most\n16. That is all - really\n") == "<p>At most\n16. That is all - really</p>\n");
	}

	TEST_CASE("Headings get GitHub's anchors, repeated ones numbered, and the page lists them")
	{
		CHECK(MakeAnchor("Search for an action (F3)") == "search-for-an-action-f3");
		CHECK(MakeAnchor("Overrides: values of an instance's own") == "overrides-values-of-an-instances-own");
		CHECK(MakeAnchor("Caf\xC3\xA9 \xE2\x80\x94 `code`") == "caf\xC3\xA9--code");
		const ConvertResult result = ConvertGuide("# Guide\n\n## Notes\n\nA\n\n### Notes ##\n\n[up](#notes-1)\n");
		CHECK(result.Errors.empty());
		const std::string& page = FindFile(result.Pages, "Guide.html");
		CHECK(page.find("<h2 id=\"notes\">Notes</h2>") != std::string::npos);
		CHECK(page.find("<h3 id=\"notes-1\">Notes</h3>") != std::string::npos);
		CHECK(page.find("<a class=\"level3\" href=\"#notes-1\">Notes</a>") != std::string::npos);
	}

	TEST_CASE("Links lead to the pages, to the skills and to the repository on the web")
	{
		const std::string guide = "# Guide\n\n[Guide.md](Guide.md) [the **start**](README.md#all-guides) [a\nskill](../../.claude/skills/strata-scripting/SKILL.md#audio)\n"
			"[inside](../Architecture.md#x) [web](https://example.com/) `[code](gone.md)`\n\n```\n[code](gone.md)\n```\n";
		const ConvertResult result = ConvertGuide(guide);
		INFO("Problems:", Join(result.Errors));
		CHECK(result.Errors.empty());
		const std::string& page = FindFile(result.Pages, "Guide.html");
		// A file's name is no name to a reader of the pages: the guide's title.
		CHECK(page.find("<a href=\"Guide.html\">Guide</a> <a href=\"index.html#all-guides\">the <strong>start</strong></a> "
			"<a href=\"strata-scripting.html#audio\">a\nskill</a>") != std::string::npos);
		CHECK(page.find("<a href=\"https://example.com/blob/v1.2.3/Docs/Architecture.md#x\" target=\"_blank\" rel=\"noopener\">inside</a>") != std::string::npos);
		// The Markdown a release ships: its folders, everything else as it was written.
		CHECK(FindFile(result.Package, c_GuidePath)
			== "# Guide\n\n[Guide.md](Guide.md) [the **start**](README.md#all-guides) [a\nskill](../../Skills/strata-scripting/SKILL.md#audio)\n"
			   "[inside](https://example.com/blob/v1.2.3/Docs/Architecture.md#x) [web](https://example.com/) `[code](gone.md)`\n\n```\n[code](gone.md)\n```\n");
		CHECK(result.Package.size() == 2);
	}

	TEST_CASE("Links that lead nowhere and what a page cannot show are problems, each named once")
	{
		const ConvertResult result = ConvertGuide("# Guide\n\n[a](Gone.md) [b](#gone) [c](README.md#gone) [d](../../../out.md)\n\n![picture](a.png)\n\nText <!-- comment -->\n");
		INFO("Problems:", Join(result.Errors));
		REQUIRE(result.Errors.size() == 7);
		CHECK(result.Errors[0] == "Docs/Manual/Guide.md: the link 'Gone.md' names a file that does not exist");
		CHECK(result.Errors[1] == "Docs/Manual/Guide.md: the link '#gone' names no heading of Docs/Manual/Guide.md");
		CHECK(result.Errors[2] == "Docs/Manual/Guide.md: the link 'README.md#gone' names no heading of Docs/Manual/README.md");
		CHECK(result.Errors[3] == "Docs/Manual/Guide.md: the link '../../../out.md' leaves the repository");
		CHECK(result.Errors[4] == "Docs/Manual/Guide.md: the link 'a.png' names a file that does not exist");
		CHECK(result.Errors[5].find("picture") != std::string::npos);
		CHECK(result.Errors[6].find("comment") != std::string::npos);
		CHECK(Convert({ { c_GuidePath, "# Guide\n" } }, MakeOptions()).Errors.size() == 1);
		CHECK_FALSE(ConvertGuide("No heading\n").Errors.empty());
	}

	TEST_CASE("Links into a document that is no guide: its headings are checked, and its file's name shows its title")
	{
		CHECK(Show("[Architecture.md](../Architecture.md#x), [Docs/Architecture.md](../Architecture.md)\n")
			== "<p><a href=\"https://example.com/blob/v1.2.3/Docs/Architecture.md#x\" target=\"_blank\" rel=\"noopener\">How the engine fits together</a>, "
			   "<a href=\"https://example.com/blob/v1.2.3/Docs/Architecture.md\" target=\"_blank\" rel=\"noopener\">How the engine fits together</a></p>\n");
		const ConvertResult result = ConvertGuide("# Guide\n\n[a](../Architecture.md#layers)\n");
		INFO("Problems:", Join(result.Errors));
		REQUIRE(result.Errors.size() == 1);
		CHECK(result.Errors[0] == "Docs/Manual/Guide.md: the link '../Architecture.md#layers' names no heading of Docs/Architecture.md");
	}

	TEST_CASE("Links of a form that would be shown as text are problems; brackets that are no links are none")
	{
		for (const char* link : { "[a](README.md \"The start\")", "[a][start]", "[a](read me.md)" })
		{
			CAPTURE(link);
			const ConvertResult result = ConvertGuide("# Guide\n\nSee " + std::string(link) + ".\n");
			INFO("Problems:", Join(result.Errors));
			REQUIRE_FALSE(result.Errors.empty());
			CHECK(result.Errors[0].find("would be shown as text") != std::string::npos);
		}
		CHECK_FALSE(ConvertGuide("# Guide\n\nText\n\n[start]: README.md\n").Errors.empty());
		CHECK(Show("An array[3], a [note] and [x] (later), `[a][b]`\n") == "<p>An array[3], a [note] and [x] (later), <code>[a][b]</code></p>\n");
		// Parentheses in an address, in pairs, belong to it.
		CHECK(Show("[Z](https://example.com/Z_(depth)) (at https://example.com/Y_(up))\n")
			== "<p><a href=\"https://example.com/Z_(depth)\" target=\"_blank\" rel=\"noopener\">Z</a> "
			   "(at <a href=\"https://example.com/Y_(up)\" target=\"_blank\" rel=\"noopener\">https://example.com/Y_(up)</a>)</p>\n");
	}

	TEST_CASE("A backtick without its partner hides no link of another item, cell or heading from the release's Markdown")
	{
		const ConvertResult result = ConvertGuide("# Guide\n\n- the ` key\n- [inside](../Architecture.md#x) `code`\n\n| ` | [b](../Architecture.md) |\n| --- | --- |\n| 1 | `2` |\n");
		INFO("Problems:", Join(result.Errors));
		CHECK(result.Errors.empty());
		const std::string& markdown = FindFile(result.Package, c_GuidePath);
		CHECK(markdown.find("[inside](https://example.com/blob/v1.2.3/Docs/Architecture.md#x)") != std::string::npos);
		CHECK(markdown.find("[b](https://example.com/blob/v1.2.3/Docs/Architecture.md)") != std::string::npos);
		CHECK(markdown.find("../Architecture.md") == std::string::npos);
	}

	TEST_CASE("The list of guides follows the first page's groups; a guide it leaves out comes last")
	{
		const ConvertResult result = Convert({
			{ "Docs/Manual/B.md", "# Guide B\n" },
			{ "Docs/Manual/Lost.md", "# A lost guide\n" },
			{ std::string(c_IndexPage), "# Start\n\n[B](B.md)\n\n### Light & image\n\n- [A](A.md), [A again](A.md#more)\n\n### Rules\n\n- [B](B.md)\n\n## Words\n\n[Lost](Lost.md)\n" },
			{ "Docs/Manual/A.md", "# Guide `A`\n\n## More\n" }
		}, MakeOptions());
		INFO("Problems:", Join(result.Errors));
		CHECK(result.Errors.empty());
		CHECK(result.Pages.front().Path == "index.html");
		const std::string& page = FindFile(result.Pages, "B.html");
		CHECK(page.find("<a href=\"index.html\">Start</a>\n<h2>Light &amp; image</h2>\n<a href=\"A.html\">Guide `A`</a>\n<h2>Rules</h2>\n"
			"<a href=\"B.html\" class=\"current\">Guide B</a>\n<h2>More</h2>\n<a href=\"Lost.html\">A lost guide</a>\n</nav>") != std::string::npos);
	}

	TEST_CASE("The search has every section's text without its markup")
	{
		const ConvertResult result = ConvertGuide("# Guide\n\nIntro \"x\\\\y\".\n\n## Keys\n\nPress **F3**, or `a<b`.\n\n| A | B |\n| --- | --- |\n| one | two |\n");
		CHECK(result.Errors.empty());
		const std::string& index = FindFile(result.Pages, "ManualIndex.js");
		CHECK(index.find("{\"page\":\"Guide.html\",\"title\":\"Guide\",\"heading\":\"Guide\",\"anchor\":\"guide\",\"text\":\"Intro \\\"x\\\\y\\\".\"},") != std::string::npos);
		CHECK(index.find("\"heading\":\"Keys\",\"anchor\":\"keys\",\"text\":\"Press F3, or a<b. A B one two\"},") != std::string::npos);
		// Skills are for agents: the search covers the guides.
		CHECK(index.find("strata-scripting") == std::string::npos);
	}

	TEST_CASE("The repository's guides make pages without a dead link or leftover Markdown, and the first page lists each")
	{
		const std::filesystem::path root = FileSystem::FromUTF8(STRATA_SOURCE_DIR);
		ConvertOptions options = MakeOptions();
		options.RepositoryHas = [&root](std::string_view path) { return FileSystem::Exists(root / FileSystem::FromUTF8(std::string(path))); };
		options.ReadDocument = [&root](std::string_view path) { return FileSystem::ReadText(root / FileSystem::FromUTF8(std::string(path))); };
		const std::vector<SourcePage> sources = ReadRepositoryPages();
		REQUIRE(sources.size() >= 25);
		const ConvertResult result = Convert(sources, options);
		INFO("Problems:", Join(result.Errors));
		CHECK(result.Errors.empty());
		CHECK(result.Pages.size() == sources.size() + 1); // And the search's data
		CHECK(result.Package.size() == sources.size() - 3);
		for (const OutputFile& page : result.Pages)
		{
			if (!page.Path.ends_with(".html"))
				continue;
			CAPTURE(page.Path);
			CHECK_MESSAGE(page.Text.find("<h2>More</h2>") == std::string::npos, "Docs/Manual/README.md lists every guide under a group (All guides)");
			// Outside code, no mark of Markdown is left to read.
			std::string prose = page.Text;
			for (const auto& [open, close] : { std::pair { "<pre>", "</pre>" }, std::pair { "<code>", "</code>" } })
			{
				size_t start = prose.find(open);
				while (start != std::string::npos)
				{
					prose.erase(start, prose.find(close, start) - start);
					start = prose.find(open, start);
				}
			}
			for (const char* mark : { "**", "](", "`", "| ---" })
			{
				const size_t found = prose.find(mark);
				CHECK_MESSAGE(found == std::string::npos, mark, " is left in: ", prose.substr(found == std::string::npos ? 0 : found - std::min<size_t>(found, 60), 120));
			}
		}
	}

	TEST_CASE("The check of a folder names each link that leads nowhere")
	{
		const std::filesystem::path folder = Tests::CreateTemporaryDirectory("ManualLinks");
		std::filesystem::create_directories(folder / "Pages");
		std::filesystem::create_directories(folder / "Docs");
		REQUIRE(FileSystem::WriteText(folder / "Pages" / "a.html", "<link rel=\"stylesheet\" href=\"a.css\"><h2 id=\"one\">One</h2><a href=\"#one\">x</a><a href=\"#two\">x</a>"
			"<a href=\"b.html\">x</a><a href=\"../Docs/c.md#a-heading\">x</a><a href=\"https://example.com/gone\">x</a><script src=\"gone.js\"></script>"));
		REQUIRE(FileSystem::WriteText(folder / "Pages" / "a.css", "a {}\n"));
		REQUIRE(FileSystem::WriteText(folder / "Docs" / "c.md", "# A heading\n\n[a](../Pages/a.html#one) [b](../Pages/a.html#none) [c](../../out.md) `[d](gone.md)` [e](#nothing)\n"));
		size_t links = 0;
		const std::vector<std::string> problems = CheckLinks(folder, { "Pages/a.html", "Docs/c.md", "Docs/gone.md" }, &links);
		INFO("Problems:", Join(problems));
		CHECK(links == 10);
		REQUIRE(problems.size() == 7);
		CHECK(problems[0] == "Pages/a.html: the link '#two' names no heading of Pages/a.html");
		CHECK(problems[1] == "Pages/a.html: the link 'b.html' names a file that is not there");
		CHECK(problems[2] == "Pages/a.html: the link 'gone.js' names a file that is not there");
		CHECK(problems[3] == "Docs/c.md: the link '../Pages/a.html#none' names no heading of Pages/a.html");
		CHECK(problems[4] == "Docs/c.md: the link '../../out.md' names a file that is not there");
		CHECK(problems[5] == "Docs/c.md: the link '#nothing' names no heading of Docs/c.md");
		CHECK(problems[6] == "Docs/gone.md: it cannot be read");
	}

	TEST_CASE("The Manual is written once, without the pages of guides that are gone, and not at all while a link is dead")
	{
		// A folder whose name needs UTF-8, as a person's may.
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("ManualBuild") / FileSystem::FromUTF8("p\xC3\xA4\xE6\x97\xA5");
		const ManualFolders folders { root / "Repository", root / "Pages", root / "Package" };
		auto write = [&folders](const std::string& path, const std::string& text)
		{
			const std::filesystem::path file = folders.Repository / FileSystem::FromUTF8(path);
			std::filesystem::create_directories(file.parent_path());
			REQUIRE(FileSystem::WriteText(file, text));
		};
		write("Docs/Manual/README.md", "# Start\n\n### All\n\n- [Guide](Guide.md)\n- [Old](Old.md)\n");
		write("Docs/Manual/Guide.md", "# Guide\n\n[start](README.md)\n");
		write("Docs/Manual/Old.md", "# Old\n");
		for (const char* skill : { "strata-editor-automation", "strata-make-a-game", "strata-scripting" })
			write(std::string(".claude/skills/") + skill + "/SKILL.md", "# A skill\n");
		write("CMake/StrataManualTool/Manual.css", "a {}\n");
		write("CMake/StrataManualTool/Manual.js", "// Search\n");

		std::vector<std::string> problems = BuildManual(folders, "1.2.3", "https://example.com/blob/v1.2.3/");
		INFO("Problems:", Join(problems));
		REQUIRE(problems.empty());
		CHECK(FileSystem::IsRegularFile(folders.Pages / "index.html"));
		CHECK(FileSystem::IsRegularFile(folders.Pages / "Old.html"));
		CHECK(FileSystem::IsRegularFile(folders.Pages / "strata-scripting.html"));
		CHECK(FileSystem::IsRegularFile(folders.Pages / "Manual.css"));
		CHECK(FileSystem::IsRegularFile(folders.Package / "Docs" / "Manual" / "Old.md"));
		size_t links = 0;
		size_t files = 0;
		CHECK(CheckManual(folders.Pages, { "." }, &links, &files).empty());
		CHECK(links > 10);
		CHECK(files == 6);

		// A guide is gone and another changed; what did not change keeps its time.
		const std::filesystem::file_time_type before = std::filesystem::last_write_time(folders.Pages / "Manual.css") - std::chrono::hours(1);
		for (const std::filesystem::path& file : { folders.Pages / "Manual.css", folders.Pages / "index.html", folders.Package / "Docs" / "Manual" / "Guide.md" })
			std::filesystem::last_write_time(file, before);
		std::filesystem::remove(folders.Repository / "Docs" / "Manual" / "Old.md");
		write("Docs/Manual/README.md", "# Start\n\n### All\n\n- [Guide](Guide.md)\n");
		REQUIRE(BuildManual(folders, "1.2.3", "https://example.com/blob/v1.2.3/").empty());
		CHECK_FALSE(FileSystem::Exists(folders.Pages / "Old.html"));
		CHECK_FALSE(FileSystem::Exists(folders.Package / "Docs" / "Manual" / "Old.md"));
		CHECK(std::filesystem::last_write_time(folders.Pages / "Manual.css") == before);
		CHECK(std::filesystem::last_write_time(folders.Package / "Docs" / "Manual" / "Guide.md") == before);
		CHECK(std::filesystem::last_write_time(folders.Pages / "index.html") != before);

		// A dead link: named, and the pages stay as they were.
		const std::string page = ReadText(folders.Pages / "Guide.html");
		write("Docs/Manual/Guide.md", "# Guide\n\nNew text, [start](Gone.md)\n");
		problems = BuildManual(folders, "1.2.3", "https://example.com/blob/v1.2.3/");
		REQUIRE(problems.size() == 1);
		CHECK(problems[0] == "Docs/Manual/Guide.md: the link 'Gone.md' names a file that does not exist");
		CHECK(ReadText(folders.Pages / "Guide.html") == page);
		// A folder that is no repository, and a release without its Manual.
		CHECK(BuildManual({ root / "Nowhere", folders.Pages, folders.Package }, "1.2.3", "https://example.com/").size() == 1);
		CHECK(ReadText(folders.Pages / "Guide.html") == page);
		std::filesystem::create_directories(root / "Empty");
		problems = CheckManual(root / "Empty", { "." });
		REQUIRE(problems.size() == 1);
		CHECK(problems[0] == "no link was found to check");
		CHECK(CheckManual(root / "Empty", { "Manual" }).size() == 2);
	}

#if ST_TESTS_HAVE_EDITOR
	TEST_CASE("The pages beside the editor hold every guide, and their links lead somewhere")
	{
		const std::filesystem::path folder = Platform::GetExecutableDirectory() / "Manual";
		std::vector<std::filesystem::path> files;
		for (const SourcePage& source : ReadRepositoryPages())
		{
			const std::string name = GetPageName(source.Path);
			CAPTURE(name);
			CHECK(FileSystem::IsRegularFile(folder / name));
			files.push_back(FileSystem::FromUTF8(name));
		}
		size_t links = 0;
		const std::vector<std::string> problems = CheckLinks(folder, files, &links);
		INFO("Problems:", Join(problems));
		CHECK(problems.empty());
		CHECK(links > 500);
	}
#endif
}
