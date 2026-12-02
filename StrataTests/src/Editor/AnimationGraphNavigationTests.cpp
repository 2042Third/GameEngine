#include <doctest/doctest.h>

#include "Animation/TestGraphNodes.h"

#include "Editor/AnimationGraphEdit.h"
#include "Editor/AnimationGraphNavigation.h"
#include "Editor/AnimationGraphValidation.h"

#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	AnimationGraphData MakeDocument(const nlohmann::json& parameters = nlohmann::json::array())
	{
		const nlohmann::json content = { { "Parameters", parameters }, { "BoneMasks", nlohmann::json::array() }, { "Graph", nlohmann::json::object() } };
		AnimationGraphProblem problem;
		std::optional<AnimationGraphData> data = AnimationGraphData::FromJson(content, GetTestNodeRegistry(), &problem);
		REQUIRE_MESSAGE(data.has_value(), problem.ToString());
		return std::move(*data);
	}

	void Edit(AnimationGraphData& data, std::string_view action, const nlohmann::json& parameters)
	{
		AnimationGraphEdit::Result result = AnimationGraphEdit::Apply(data, GetTestNodeRegistry(), action, parameters);
		REQUIRE_MESSAGE(result.Success, action, ": ", result.Error);
		data = std::move(*result.Data);
	}

	// A machine "Locomotion" with the states State (entry) and Run, the transition StateToRun, a node in Run's graph and a
	// Clock in the root graph.
	AnimationGraphData MakeMachineDocument()
	{
		AnimationGraphData data = MakeDocument();
		Edit(data, "addNode", { { "type", "Test.StateMachine" }, { "id", "Locomotion" }, { "name", "Feet" } });
		Edit(data, "addState", { { "machine", "Locomotion" }, { "name", "Run" }, { "id", "Run" } });
		Edit(data, "addTransition", { { "machine", "Locomotion" }, { "from", "State" }, { "to", "Run" } });
		Edit(data, "addNode", { { "type", "Test.Clock" }, { "id", "RunClock" }, { "graph", "Run" } });
		Edit(data, "addNode", { { "type", "Test.Clock" }, { "id", "Clock" } });
		return data;
	}

	bool HasIssue(const std::vector<AnimationGraphIssue>& issues, AnimationGraphIssueSeverity severity, std::string_view text, std::string_view item = {})
	{
		return std::any_of(issues.begin(), issues.end(), [&](const AnimationGraphIssue& issue)
		{
			return issue.Severity == severity && issue.Message.find(text) != std::string::npos && (item.empty() || (issue.Target && issue.Target->Item == item));
		});
	}

}

TEST_SUITE("Editor.AnimationGraphEdit")
{
	TEST_CASE("FindStateMachine and CheckTransition follow the machine's states and Esoterica's transition rules")
	{
		const AnimationGraphData data = MakeMachineDocument();
		const std::optional<uint32_t> machine = AnimationGraphEdit::FindStateMachine(data, "Locomotion");
		REQUIRE(machine.has_value());
		CHECK_FALSE(AnimationGraphEdit::FindStateMachine(data, "Clock").has_value());
		CHECK_FALSE(AnimationGraphEdit::FindStateMachine(data, "Missing").has_value());

		CHECK_FALSE(AnimationGraphEdit::CheckTransition(data, *machine, "Run", "State").has_value());
		CHECK_FALSE(AnimationGraphEdit::CheckTransition(data, *machine, "", "Run").has_value());
		CHECK(AnimationGraphEdit::CheckTransition(data, *machine, "State", "Run").has_value()); // Taken
		CHECK(AnimationGraphEdit::CheckTransition(data, *machine, "Run", "Run").has_value());
		CHECK(AnimationGraphEdit::CheckTransition(data, *machine, "Run", "").has_value());
		CHECK(AnimationGraphEdit::CheckTransition(data, *machine, "Nowhere", "Run").has_value());
		CHECK(AnimationGraphEdit::CheckTransition(data, *machine, "Run", "Clock").has_value());
	}

	TEST_CASE("Breadcrumbs name the way from the root graph into machines, states and transitions")
	{
		const AnimationGraphData data = MakeMachineDocument();
		using AnimationGraphNavigation::Location;
		std::vector<AnimationGraphNavigation::Crumb> crumbs = AnimationGraphNavigation::GetBreadcrumbs(data, GetTestNodeRegistry(), {});
		REQUIRE(crumbs.size() == 1);
		CHECK(crumbs[0].Label == "Graph");

		crumbs = AnimationGraphNavigation::GetBreadcrumbs(data, GetTestNodeRegistry(), { "Run", {} });
		REQUIRE(crumbs.size() == 3);
		CHECK(crumbs[1].Label == "Feet");
		CHECK(crumbs[1].Where == Location { {}, "Locomotion" });
		CHECK(crumbs[2].Label == "Run");
		CHECK(crumbs[2].Where == Location { "Run", {} });

		crumbs = AnimationGraphNavigation::GetBreadcrumbs(data, GetTestNodeRegistry(), { "StateToRun", {} });
		REQUIRE(crumbs.size() == 3);
		CHECK(crumbs[2].Label == "State -> Run");

		CHECK(AnimationGraphNavigation::GetParent(data, { "Run", {} }) == Location { {}, "Locomotion" });
		CHECK(AnimationGraphNavigation::GetParent(data, { {}, "Locomotion" }) == Location {});
		CHECK(AnimationGraphNavigation::Exists(data, { "Run", {} }));
		CHECK_FALSE(AnimationGraphNavigation::Exists(data, { "Gone", {} }));
		CHECK_FALSE(AnimationGraphNavigation::Exists(data, { {}, "Clock" }));
		CHECK(AnimationGraphNavigation::GetFlowGraph(data, { "Run", {} }) == AnimationGraphEdit::FindGraph(data, "Run"));
	}

	TEST_CASE("Items and problem paths resolve to where the editor shows them")
	{
		const AnimationGraphData data = MakeMachineDocument();
		using AnimationGraphNavigation::Location;
		std::optional<AnimationGraphNavigation::Target> target = AnimationGraphNavigation::FindItem(data, "RunClock");
		REQUIRE(target.has_value());
		CHECK(target->Where == Location { "Run", {} });
		target = AnimationGraphNavigation::FindItem(data, "StateToRun");
		REQUIRE(target.has_value());
		CHECK(target->Where == Location { {}, "Locomotion" });
		CHECK_FALSE(AnimationGraphNavigation::FindItem(data, "Missing").has_value());

		target = AnimationGraphNavigation::ResolvePath(data, "Locomotion/Run/RunClock");
		REQUIRE(target.has_value());
		CHECK(target->Item == "RunClock");
		target = AnimationGraphNavigation::ResolvePath(data, "Locomotion/Run/$Result");
		REQUIRE(target.has_value());
		CHECK(target->Where == Location { "Run", {} });
		CHECK(target->Item == AnimationGraphData::c_ResultNode);
		target = AnimationGraphNavigation::ResolvePath(data, "$Result");
		REQUIRE(target.has_value());
		CHECK(target->Where == Location {});
		CHECK_FALSE(AnimationGraphNavigation::ResolvePath(data, "Parameters/Speed").has_value());
		CHECK_FALSE(AnimationGraphNavigation::ResolvePath(data, "").has_value());
	}

	TEST_CASE("Validation lists what keeps the graph from compiling first, then what does nothing, each linked to its item")
	{
		AnimationGraphData data = MakeMachineDocument();
		Edit(data, "setParameters", { { "parameters", { { { "Name", "Unused" }, { "Type", "Float" } } } } });
		const std::vector<AnimationGraphIssue> issues = AnimationGraphValidation::Check(data, GetTestNodeRegistry());
		REQUIRE_FALSE(issues.empty());
		CHECK(issues[0].Severity == AnimationGraphIssueSeverity::Error);
		// Unlinked results of the root graph and Run's graph, a node that feeds nothing and a parameter no node reads.
		CHECK(HasIssue(issues, AnimationGraphIssueSeverity::Error, "is not connected", AnimationGraphData::c_ResultNode));
		CHECK(HasIssue(issues, AnimationGraphIssueSeverity::Warning, "feeds nothing", "Clock"));
		CHECK(HasIssue(issues, AnimationGraphIssueSeverity::Warning, "no node reads the parameter 'Unused'"));
		const bool errorsFirst = std::is_partitioned(issues.begin(), issues.end(), [](const AnimationGraphIssue& issue) { return issue.Severity == AnimationGraphIssueSeverity::Error; });
		CHECK(errorsFirst);

		// Linked up, the root graph's result is no longer reported; Run (not entered by any transition) would be if it were not.
		Edit(data, "connect", { { "from", "Locomotion" }, { "to", "$Result" }, { "pin", "Pose" } });
		Edit(data, "connect", { { "from", "RunClock" }, { "to", "$Result" }, { "pin", "Pose" } });
		Edit(data, "addState", { { "machine", "Locomotion" }, { "name", "Idle" }, { "id", "Idle" } });
		const std::vector<AnimationGraphIssue> after = AnimationGraphValidation::Check(data, GetTestNodeRegistry());
		CHECK(HasIssue(after, AnimationGraphIssueSeverity::Warning, "no transition enters the state 'Idle'", "Idle"));
		CHECK_FALSE(HasIssue(after, AnimationGraphIssueSeverity::Warning, "no transition enters the state 'Run'"));
		CHECK_FALSE(HasIssue(after, AnimationGraphIssueSeverity::Warning, "feeds nothing", "Locomotion"));
		CHECK_FALSE(HasIssue(after, AnimationGraphIssueSeverity::Warning, "feeds nothing", "RunClock"));
	}

	TEST_CASE("Validation stops at its cap with a line counting the rest")
	{
		AnimationGraphData data = MakeDocument();
		for (uint32_t node = 0; node < AnimationGraphValidation::c_MaxIssues + 10; node++)
			Edit(data, "addNode", { { "type", "Test.Clock" } });
		const std::vector<AnimationGraphIssue> issues = AnimationGraphValidation::Check(data, GetTestNodeRegistry());
		REQUIRE(issues.size() == AnimationGraphValidation::c_MaxIssues);
		CHECK(issues.back().Message.find("more issues are not listed") != std::string::npos);
	}
}
