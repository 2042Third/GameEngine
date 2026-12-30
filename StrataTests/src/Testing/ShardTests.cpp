#include <doctest/doctest.h>

#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Core/Process.h"
#include "TestHelpers.h"

#include <spdlog/fmt/fmt.h>

#include <cctype>
#include <chrono>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace Strata;

// How CTest runs the suites: StrataTests/CoreShards.json against the suites this binary registers.
namespace
{

	// doctest's filter semantics: '*' any characters, '?' one, case-insensitive.
	bool MatchesFilter(std::string_view name, std::string_view filter)
	{
		size_t nameIndex = 0;
		size_t filterIndex = 0;
		size_t starFilter = std::string_view::npos;
		size_t starName = 0;
		const auto same = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); };
		while (nameIndex < name.size())
		{
			if (filterIndex < filter.size() && filter[filterIndex] == '*')
			{
				starFilter = filterIndex++;
				starName = nameIndex;
			}
			else if (filterIndex < filter.size() && (filter[filterIndex] == '?' || same(filter[filterIndex], name[nameIndex])))
			{
				filterIndex++;
				nameIndex++;
			}
			else if (starFilter != std::string_view::npos)
			{
				filterIndex = starFilter + 1;
				nameIndex = ++starName;
			}
			else
			{
				return false;
			}
		}
		while (filterIndex < filter.size() && filter[filterIndex] == '*')
			filterIndex++;
		return filterIndex == filter.size();
	}

	bool MatchesAny(std::string_view name, const std::vector<std::string>& filters)
	{
		for (const std::string& filter : filters)
		{
			if (MatchesFilter(name, filter))
				return true;
		}
		return false;
	}

	struct Shard
	{
		std::string Name; // "Core" for StrataTests.Core.Core, or an own CTest's name
		std::vector<std::string> Suites;
		std::vector<std::string> Exclude;
		std::string RaysTest;                 // The CTest that runs the suites again with --gi-rays; empty: none does
		std::vector<std::string> RaysExclude; // What it leaves out as well: suites it would only repeat
	};

	struct ShardTable
	{
		std::vector<Shard> Runs; // The Core shards, the own CTests and the named runs: each suite runs in exactly one
		std::vector<Shard> NamedRuns; // Of the runs, those no CTest makes: Name is the file that runs the suites
		std::vector<std::string> FuzzSuites;
	};

	std::vector<std::string> GetStrings(const nlohmann::json& object, const char* member)
	{
		std::vector<std::string> values;
		const auto it = object.find(member);
		if (it == object.end() || !it->is_array())
			return values;
		for (const nlohmann::json& value : *it)
		{
			if (value.is_string())
				values.push_back(value.get<std::string>());
		}
		return values;
	}

	std::optional<ShardTable> ParseShards(const nlohmann::json& json)
	{
		ShardTable table;
		const auto shards = json.find("Shards");
		const auto ownTests = json.find("OwnTests");
		if (shards == json.end() || !shards->is_array() || ownTests == json.end() || !ownTests->is_array())
			return std::nullopt;
		for (const nlohmann::json& own : *ownTests)
			table.Runs.push_back({ JsonUtils::GetString(own, "Test"), GetStrings(own, "Suites"), GetStrings(own, "Exclude"), JsonUtils::GetString(own, "RaysTest"),
				GetStrings(own, "RaysExclude") });
		// Suites no CTest runs, only the tool the entry names (none in a table without the member).
		const auto namedRuns = json.find("NamedRuns");
		if (namedRuns != json.end() && namedRuns->is_array())
		{
			for (const nlohmann::json& named : *namedRuns)
				table.NamedRuns.push_back({ JsonUtils::GetString(named, "Run"), GetStrings(named, "Suites"), GetStrings(named, "Exclude"), {}, {} });
			table.Runs.insert(table.Runs.end(), table.NamedRuns.begin(), table.NamedRuns.end());
		}
		for (const nlohmann::json& shard : *shards)
			table.Runs.push_back({ "StrataTests.Core." + JsonUtils::GetString(shard, "Name"), GetStrings(shard, "Suites"), GetStrings(shard, "Exclude"), {}, {} });
		table.FuzzSuites = GetStrings(json, "FuzzSuites");
		return table;
	}

	// A suite leaves CTest only for a file of the repository that runs it: what is wrong with the named runs.
	std::vector<std::string> CheckNamedRuns(const ShardTable& table, const std::filesystem::path& repository)
	{
		std::vector<std::string> problems;
		for (const Shard& run : table.NamedRuns)
		{
			const std::filesystem::path file = FileSystem::FromUTF8(run.Name);
			const std::optional<std::string> text = !run.Name.empty() && file.is_relative() ? FileSystem::ReadText(repository / file) : std::nullopt;
			if (!text)
			{
				problems.push_back(fmt::format("the named run \"{}\" is no file of the repository", run.Name));
				continue;
			}
			if (run.Suites.empty())
				problems.push_back(fmt::format("the named run {} lists no suites", run.Name));
			for (const std::string& suite : run.Suites)
			{
				if (suite.find_first_of("*?") != std::string::npos)
					problems.push_back(fmt::format("the named run {} lists {}: name each suite in full", run.Name, suite));
				else if (text->find(suite) == std::string::npos)
					problems.push_back(fmt::format("{} does not name the suite {} it is to run", run.Name, suite));
			}
		}
		return problems;
	}

	struct ShardReport
	{
		std::vector<std::string> Problems;      // Suites in no run or in several
		std::vector<std::string> UnusedFilters; // Filters that match no suite (reported, not failed: later suites)
	};

	ShardReport CheckShards(const ShardTable& table, const std::vector<std::string>& suites)
	{
		ShardReport report;
		for (const std::string& suite : suites)
		{
			std::vector<std::string> runs;
			for (const Shard& run : table.Runs)
			{
				if (MatchesAny(suite, run.Suites) && !MatchesAny(suite, run.Exclude))
					runs.push_back(run.Name);
			}
			if (runs.empty())
			{
				report.Problems.push_back(fmt::format("{} runs in no Core shard, no CTest of its own and no named run: add it to StrataTests/CoreShards.json", suite));
			}
			else if (runs.size() > 1)
			{
				std::string names;
				for (const std::string& run : runs)
					names += (names.empty() ? "" : ", ") + run;
				report.Problems.push_back(fmt::format("{} runs in several runs ({}): exclude it from all but one", suite, names));
			}
		}
		for (const Shard& run : table.Runs)
		{
			for (const std::string& filter : run.Suites)
			{
				bool used = false;
				for (const std::string& suite : suites)
					used = used || MatchesFilter(suite, filter);
				if (!used)
					report.UnusedFilters.push_back(fmt::format("{}: {}", run.Name, filter));
			}
		}
		return report;
	}

	// Global illumination's suites run marched and once more on rays: those no CTest runs on rays, though none says that this
	// would only repeat them.
	std::vector<std::string> CheckRaysTests(const ShardTable& table, const std::vector<std::string>& suites)
	{
		std::vector<std::string> problems;
		for (const std::string& suite : suites)
		{
			if (!MatchesFilter(suite, "GPU.SceneRenderer.GlobalIllumination*"))
				continue;
			for (const Shard& run : table.Runs)
			{
				if (run.RaysTest.empty() && MatchesAny(suite, run.Suites) && !MatchesAny(suite, run.Exclude))
					problems.push_back(fmt::format("{} runs in {}, which names no RaysTest", suite, run.Name));
			}
		}
		for (const Shard& run : table.Runs)
		{
			if (run.RaysTest.empty() && !run.RaysExclude.empty())
				problems.push_back(fmt::format("{} has a RaysExclude and no RaysTest", run.Name));
			// A pattern would leave out, unseen, the suites added later.
			for (const std::string& suite : run.RaysExclude)
			{
				if (suite.find_first_of("*?") != std::string::npos)
					problems.push_back(fmt::format("{} leaves {} out of its RaysTest: name each suite in full", run.Name, suite));
				// A suite renamed or moved to another entry: under its new name it runs on rays again, or nowhere says why it does not.
				else if (!MatchesAny(suite, suites) || !MatchesAny(suite, run.Suites) || MatchesAny(suite, run.Exclude))
					problems.push_back(fmt::format("{} leaves {} out of its RaysTest, which it does not run", run.Name, suite));
			}
		}
		return problems;
	}

	std::string JoinLines(const std::vector<std::string>& lines)
	{
		std::string text;
		for (const std::string& line : lines)
			text += "\n  " + line;
		return text;
	}

	// The names this binary prints for a doctest query (`--list-test-suites`, `--list-test-cases` and its filters), without
	// doctest's own lines (a child process: doctest's registry is not part of its interface).
	std::vector<std::string> ListNames(std::vector<std::string> arguments)
	{
		arguments.push_back("--no-intro=true");
		ProcessSpecification specification;
		specification.Executable = Tests::GetTestExecutablePath();
		specification.Arguments = std::move(arguments);
		const Process::RunResult result = Process::Run(specification, std::chrono::milliseconds(60000));
		REQUIRE(result.Started);
		REQUIRE_FALSE(result.TimedOut);
		REQUIRE(result.ExitCode == 0);
		std::vector<std::string> names;
		std::istringstream lines(result.Output);
		for (std::string line; std::getline(lines, line);)
		{
			while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
				line.pop_back();
			// doctest's own lines: "[doctest] ..." and its rulers.
			if (line.empty() || line.starts_with("[doctest]") || line.starts_with("==="))
				continue;
			names.push_back(line);
		}
		return names;
	}

}

TEST_SUITE("Testing.Shards")
{
	TEST_CASE("Filters match like doctest's: wildcards, any case")
	{
		CHECK(MatchesFilter("Asset.Pack", "Asset*"));
		CHECK(MatchesFilter("Asset", "Asset*"));
		CHECK(MatchesFilter("asset.pack.sweep", "*.Sweep"));
		CHECK(MatchesFilter("Editor.UI.Hierarchy", "Editor.UI*"));
		CHECK(MatchesFilter("Perf.Scene", "Perf.?cene"));
		CHECK(MatchesFilter("FeatureTest", "FeatureTest"));
		CHECK_FALSE(MatchesFilter("Editor.FeatureTest", "FeatureTest"));
		CHECK_FALSE(MatchesFilter("PerfLab", "Perf.*"));
		CHECK_FALSE(MatchesFilter("PerfGPU.Editor", "Perf.*"));
		CHECK_FALSE(MatchesFilter("Assets", "Asset"));
		CHECK(MatchesFilter("a.b.c", "*b*"));
		CHECK_FALSE(MatchesFilter("abc", "a?"));
	}

	TEST_CASE("Suites in no shard or in several are found, filters that match nothing only reported")
	{
		ShardTable table;
		table.Runs.push_back({ "StrataTests.GPU", { "GPU*" }, {} });
		table.Runs.push_back({ "StrataTests.Core.Editor", { "Editor*" }, { "Editor.UI*" } });
		table.Runs.push_back({ "StrataTests.Core.EditorUI", { "Editor.UI*" }, {} });
		table.Runs.push_back({ "StrataTests.Core.Scene", { "Scene*", "World*" }, {} });
		table.Runs.push_back({ "StrataTests.Core.Core", { "Core*", "Scene.Odd" }, {} });

		const ShardReport good = CheckShards(table, { "GPU.Renderer", "Editor.Commands", "Editor.UI.Hierarchy", "Scene.Loader", "Core.Log" });
		CHECK(good.Problems.empty());
		CHECK(good.UnusedFilters == std::vector<std::string> { "StrataTests.Core.Scene: World*", "StrataTests.Core.Core: Scene.Odd" });

		const ShardReport bad = CheckShards(table, { "Audio.Engine", "Scene.Odd" });
		REQUIRE(bad.Problems.size() == 2);
		CHECK(bad.Problems[0].find("Audio.Engine runs in no Core shard") != std::string::npos);
		CHECK(bad.Problems[1].find("Scene.Odd runs in several runs (StrataTests.Core.Scene, StrataTests.Core.Core)") != std::string::npos);
	}

	TEST_CASE("Own CTests leave out the suites their Exclude filters match")
	{
		const std::optional<ShardTable> table = ParseShards(nlohmann::json::parse(R"({
			"OwnTests": [
				{ "Test": "StrataTests.PerfGPU", "Suites": [ "PerfGPU.*" ], "Exclude": [ "PerfGPU.Samples*" ] },
				{ "Test": "StrataTests.PerfGPU.Samples", "Suites": [ "PerfGPU.Samples*" ] }
			],
			"Shards": [ { "Name": "Core", "Suites": [ "Core*" ] } ],
			"FuzzSuites": []
		})"));
		REQUIRE(table);
		CHECK(CheckShards(*table, { "PerfGPU.Editor", "PerfGPU.Samples", "Core.Log" }).Problems.empty());
		REQUIRE(table->Runs.size() == 3);
		CHECK(table->Runs[0].Exclude == std::vector<std::string> { "PerfGPU.Samples*" });
	}

	TEST_CASE("Global illumination's suites run on rays too")
	{
		const auto check = [](const char* ownTests)
		{
			const std::optional<ShardTable> table = ParseShards(nlohmann::json { { "OwnTests", nlohmann::json::parse(ownTests) }, { "Shards", nlohmann::json::array() } });
			REQUIRE(table);
			return CheckRaysTests(*table, { "GPU.Renderer", "GPU.SceneRenderer.GlobalIllumination", "GPU.SceneRenderer.GlobalIlluminationVoxels" });
		};
		CHECK(check(R"([ { "Test": "GPU", "Suites": [ "GPU*" ], "Exclude": [ "*GlobalIllumination*" ] },
			{ "Test": "GI", "RaysTest": "Rays", "Suites": [ "*GlobalIllumination*" ], "RaysExclude": [ "GPU.SceneRenderer.GlobalIlluminationVoxels" ] } ])").empty());
		const std::vector<std::string> marchedOnly = check(R"([ { "Test": "GPU", "Suites": [ "GPU*" ], "Exclude": [ "*GlobalIllumination" ] },
			{ "Test": "GI", "RaysTest": "Rays", "Suites": [ "*GlobalIllumination" ] } ])");
		REQUIRE(marchedOnly.size() == 1);
		CHECK(marchedOnly[0] == "GPU.SceneRenderer.GlobalIlluminationVoxels runs in GPU, which names no RaysTest");
		CHECK(check(R"([ { "Test": "GI", "RaysTest": "Rays", "Suites": [ "GPU*" ], "RaysExclude": [ "*Voxels" ] } ])").size() == 1);
		CHECK(check(R"([ { "Test": "Renderer", "Suites": [ "GPU.Renderer" ], "RaysExclude": [ "GPU.Renderer" ] } ])").size() == 1);
		// Suites it leaves out for nothing: one no binary has, one it does not match and one it excludes itself.
		const std::vector<std::string> renamed = check(R"([ { "Test": "GI", "RaysTest": "Rays", "Suites": [ "*GlobalIllumination*" ], "RaysExclude": [ "GPU.SceneRenderer.GlobalIlluminationVoxel" ] } ])");
		REQUIRE(renamed.size() == 1);
		CHECK(renamed[0] == "GI leaves GPU.SceneRenderer.GlobalIlluminationVoxel out of its RaysTest, which it does not run");
		CHECK(check(R"([ { "Test": "GI", "RaysTest": "Rays", "Suites": [ "*GlobalIllumination*" ], "RaysExclude": [ "GPU.Renderer" ] } ])").size() == 1);
		CHECK(check(R"([ { "Test": "GI", "RaysTest": "Rays", "Suites": [ "*GlobalIllumination*" ], "Exclude": [ "*Voxels" ], "RaysExclude": [ "GPU.SceneRenderer.GlobalIlluminationVoxels" ] },
			{ "Test": "Voxels", "RaysTest": "VoxelRays", "Suites": [ "*Voxels" ] } ])").size() == 1);
	}

	TEST_CASE("Suites of a named run belong to no CTest")
	{
		const std::optional<ShardTable> table = ParseShards(nlohmann::json::parse(R"({
			"OwnTests": [ { "Test": "StrataTests.GPU", "Suites": [ "GPU*" ] } ],
			"NamedRuns": [ { "Run": "Tools/Pictures.py", "Suites": [ "Pictures", "GPU.Pictures" ] } ],
			"Shards": [ { "Name": "Core", "Suites": [ "Core*" ] } ],
			"FuzzSuites": []
		})"));
		REQUIRE(table);
		CHECK(CheckShards(*table, { "Pictures", "GPU.Renderer", "Core.Log" }).Problems.empty());
		const ShardReport both = CheckShards(*table, { "GPU.Pictures" });
		REQUIRE(both.Problems.size() == 1);
		CHECK(both.Problems[0].find("GPU.Pictures runs in several runs (StrataTests.GPU, Tools/Pictures.py)") != std::string::npos);
	}

	TEST_CASE("A named run is a file that names its suites")
	{
		const std::filesystem::path repository = Tests::CreateTemporaryDirectory("NamedRuns");
		REQUIRE(FileSystem::WriteText(repository / "Pictures.py", "c_Suite = 'Pictures'\n"));
		const auto check = [&](const char* namedRuns)
		{
			const std::optional<ShardTable> table = ParseShards(nlohmann::json { { "OwnTests", nlohmann::json::array() }, { "Shards", nlohmann::json::array() },
				{ "NamedRuns", nlohmann::json::parse(namedRuns) } });
			REQUIRE(table);
			return CheckNamedRuns(*table, repository);
		};
		CHECK(check(R"([ { "Run": "Pictures.py", "Suites": [ "Pictures" ] } ])").empty());
		for (const char* wrong : { R"([ { "Run": "by hand", "Suites": [ "Pictures" ] } ])", R"([ { "Suites": [ "Pictures" ] } ])",
			R"([ { "Run": "Pictures.py", "Suites": [ "Scene.Slow" ] } ])", R"([ { "Run": "Pictures.py", "Suites": [ "Pic*" ] } ])",
			R"([ { "Run": "Pictures.py", "Suites": [] } ])" })
		{
			CAPTURE(wrong);
			CHECK(check(wrong).size() == 1);
		}
	}

	TEST_CASE("Every suite runs in exactly one Core shard, in its own CTest or in a named run")
	{
		const std::optional<std::string> text = FileSystem::ReadText(FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "StrataTests" / "CoreShards.json");
		REQUIRE(text);
		const std::optional<nlohmann::json> json = JsonUtils::Parse(*text);
		REQUIRE(json);
		const std::optional<ShardTable> table = ParseShards(*json);
		REQUIRE(table);
		CHECK_FALSE(table->FuzzSuites.empty());
		const std::vector<std::string> namedRunProblems = CheckNamedRuns(*table, FileSystem::FromUTF8(STRATA_SOURCE_DIR));
		INFO("StrataTests/CoreShards.json, NamedRuns:", JoinLines(namedRunProblems));
		CHECK(namedRunProblems.empty());

		const std::vector<std::string> suites = ListNames({ "--list-test-suites" });
		REQUIRE(suites.size() > 100);
		const ShardReport report = CheckShards(*table, suites);
		INFO("StrataTests/CoreShards.json:", JoinLines(report.Problems));
		CHECK(report.Problems.empty());
		const std::vector<std::string> raysProblems = CheckRaysTests(*table, suites);
		INFO("StrataTests/CoreShards.json, RaysTest:", JoinLines(raysProblems));
		CHECK(raysProblems.empty());
		// A TEST_CASE outside any TEST_SUITE has the suite "": --list-test-suites leaves it out and no CTest's --test-suite
		// filter matches it, so it would run nowhere.
		const std::vector<std::string> suiteless = ListNames({ "--list-test-cases", "--test-suite-exclude=?*" });
		INFO("Test cases outside any TEST_SUITE (they run in no CTest):", JoinLines(suiteless));
		CHECK(suiteless.empty());
		// Filters for suites this build does not have (other streams' layers, modules a build leaves out) are allowed.
		if (!report.UnusedFilters.empty())
			MESSAGE("Shard filters that match no suite of this build:", JoinLines(report.UnusedFilters));

		// Every sweep runs in StrataTests.Fuzz too.
		for (const std::string& suite : suites)
		{
			if (MatchesFilter(suite, "*.Sweep"))
			{
				CAPTURE(suite);
				CHECK(MatchesAny(suite, table->FuzzSuites));
			}
		}
	}
}
