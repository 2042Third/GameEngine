#include <doctest/doctest.h>

#include "Animation/TestGraphNodes.h"
#include "Editor/ImGuiHarness.h"
#include "Perf/PerfUtils.h"

#include "UI/AnimationGraphEditor.h"

#include <Strata/Animation/Graph/AnimationGraphData.h>

#include <glm/glm.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_GraphNodes = 500;
	constexpr uint32_t c_Columns = 25;
	constexpr uint32_t c_WarmupFrames = 30;
	constexpr uint32_t c_MeasuredFrames = 240;

	// A chain of 500 nodes on a grid: a clock, then offsets each taking the one before as its input (499 links).
	AnimationGraphData MakeLargeGraph()
	{
		nlohmann::json nodes = nlohmann::json::array();
		nlohmann::json links = nlohmann::json::array();
		for (uint32_t node = 0; node < c_GraphNodes; node++)
		{
			const std::string id = "Node" + std::to_string(node);
			nodes.push_back({ { "Id", id }, { "Type", node == 0 ? "Test.Clock" : "Test.Offset" },
				{ "Position", { static_cast<float>(node % c_Columns) * 300.0f, static_cast<float>(node / c_Columns) * 200.0f } } });
			if (node > 0)
				links.push_back({ { "From", "Node" + std::to_string(node - 1) }, { "To", id }, { "Pin", "Input" } });
		}
		links.push_back({ { "From", "Node" + std::to_string(c_GraphNodes - 1) }, { "To", AnimationGraphData::c_ResultNode }, { "Pin", "Pose" } });
		const nlohmann::json content = { { "Parameters", nlohmann::json::array() }, { "BoneMasks", nlohmann::json::array() },
			{ "Graph", { { "Nodes", std::move(nodes) }, { "Links", std::move(links) }, { "ResultPosition", { 7800, 0 } } } } };
		AnimationGraphProblem problem;
		std::optional<AnimationGraphData> data = AnimationGraphData::FromJson(content, GetTestNodeRegistry(), &problem);
		REQUIRE_MESSAGE(data.has_value(), problem.ToString());
		return std::move(*data);
	}

}

TEST_SUITE("Perf.EditorPanels")
{
	TEST_CASE("The animation graph view draws a 500-node graph from its cached layout within a fraction of the frame, also under the mouse")
	{
		ImGuiHarness harness;
		const AnimationGraphData data = MakeLargeGraph();
		AnimationGraphEditorState state;
		AnimationGraphView view;
		AnimationGraphDocument document;
		document.Data = &data;
		document.Registry = &GetTestNodeRegistry();
		document.Version = 1;

		auto measure = [&](uint32_t frames, bool hover)
		{
			std::vector<double> costs;
			costs.reserve(frames);
			for (uint32_t frame = 0; frame < frames; frame++)
			{
				// Over the canvas the view hit-tests the mouse every frame (nodes, pins, then the links near it); a small circle
				// over the middle of the view, where nodes, links and empty canvas alternate.
				if (hover)
				{
					const float angle = static_cast<float>(frame) * 0.1f;
					harness.MoveMouse(ImVec2(800.0f + 120.0f * std::cos(angle), 450.0f + 80.0f * std::sin(angle)));
				}
				double cost = 0.0;
				harness.Frame([&]()
				{
					ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
					ImGui::SetNextWindowSize(ImVec2(1600.0f, 900.0f));
					ImGui::Begin("Graph", nullptr, ImGuiWindowFlags_NoSavedSettings);
					const auto start = std::chrono::steady_clock::now();
					view.Draw(state, document);
					cost = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
					ImGui::End();
				});
				costs.push_back(cost);
			}
			return costs;
		};

		// The view the budgets were measured with: zoom 1 on the middle of the grid, a part of the graph in view (a graph shown
		// the first time is fitted, zoomed out, which a person sees once; the frames that follow are measured here).
		view.GetCanvas().SetView(glm::vec2(3960.0f, 1925.0f), 1.0f);
		measure(c_WarmupFrames, false);
		CHECK(view.GetCanvas().GetZoom() == 1.0f);
		const uint64_t builds = view.GetCanvas().GetLayoutBuildCount();
		REQUIRE(view.GetCanvas().GetDrawnNodeCount() > 0);
		Perf::CheckBudgetConfirmed("Perf.EditorPanels.AnimationGraph500NodesP95", [&]
		{
			const std::vector<double> costs = measure(c_MeasuredFrames, false);
			const Perf::Measurement stats = Perf::Summarize(costs);
			MESSAGE("Animation graph view, 500 nodes (", view.GetCanvas().GetDrawnNodeCount(), " drawn, ", view.GetCanvas().GetDrawnLinkCount(),
				" links): median ", stats.MedianMs, " ms, p95 ", stats.P95Ms, " ms, max ", stats.MaxMs, " ms per frame");
			return stats.P95Ms;
		});
		Perf::CheckBudgetConfirmed("Perf.EditorPanels.AnimationGraph500NodesHoveredP95", [&]
		{
			const std::vector<double> costs = measure(c_MeasuredFrames, true);
			const Perf::Measurement stats = Perf::Summarize(costs);
			MESSAGE("Animation graph view, 500 nodes, the mouse over the canvas: median ", stats.MedianMs, " ms, p95 ", stats.P95Ms, " ms, max ",
				stats.MaxMs, " ms per frame");
			return stats.P95Ms;
		});
		// The geometry was built once and only drawn since.
		CHECK(view.GetCanvas().GetLayoutBuildCount() == builds);
	}
}
