#include <doctest/doctest.h>

#include "Animation/TestGraphNodes.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "EditorLayer.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#include "Editor/AnimationGraphEdit.h"
#include "Panels/AnimationGraphPanel.h"
#include "UI/AnimationGraphCanvas.h"
#include "UI/ItemProbe.h"

#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr AssetHandle c_ArmGraph = UUID(0xF7A0000000000013ull);

	// A canvas over a document of the test registry's types in a window filling the harness' display; edits apply
	// AnimationGraphEdit actions to the document, as the commands do.
	struct CanvasHarness
	{
		ImGuiHarness Harness;
		AnimationGraphCanvas Canvas;
		AnimationGraphData Data;
		uint64_t Version = 1;
		std::vector<std::string> Edits; // The actions asked for, refused ones too
		uint32_t Graph = 0;

		explicit CanvasHarness(const nlohmann::json& graph)
		{
			const nlohmann::json content = { { "Parameters", nlohmann::json::array() }, { "BoneMasks", nlohmann::json::array() }, { "Graph", graph } };
			AnimationGraphProblem problem;
			std::optional<AnimationGraphData> data = AnimationGraphData::FromJson(content, GetTestNodeRegistry(), &problem);
			REQUIRE_MESSAGE(data.has_value(), problem.ToString());
			Data = std::move(*data);
			Frames(2);
		}

		void Frames(int count)
		{
			for (int frame = 0; frame < count; frame++)
			{
				Harness.Frame([this]()
				{
					ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
					ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
					ImGui::Begin("Graph", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
					Canvas.Draw(Data, GetTestNodeRegistry(), Graph, Version, [this](std::string_view action, const nlohmann::json& parameters) -> std::optional<nlohmann::json>
					{
						Edits.emplace_back(action);
						AnimationGraphEdit::Result result = AnimationGraphEdit::Apply(Data, GetTestNodeRegistry(), action, parameters);
						if (!result.Success)
							return std::nullopt;
						Data = std::move(*result.Data);
						Version++;
						return result.Value;
					});
					ImGui::End();
				});
			}
		}

		// A press at `from`, moved past the drag threshold, to `to`, and released there.
		void Drag(const ImVec2& from, const ImVec2& to, ImGuiMouseButton button = ImGuiMouseButton_Left)
		{
			Harness.MoveMouse(from);
			Frames(1);
			Harness.SetMouseButton(button, true);
			Frames(1);
			Harness.MoveMouse(ImVec2((from.x * 3.0f + to.x) * 0.25f, (from.y * 3.0f + to.y) * 0.25f));
			Frames(1);
			Harness.MoveMouse(to);
			Frames(1);
			Harness.SetMouseButton(button, false);
			Frames(2);
		}

		void Click(const ImVec2& position, ImGuiMouseButton button = ImGuiMouseButton_Left)
		{
			Harness.MoveMouse(position);
			Frames(1);
			Harness.SetMouseButton(button, true);
			Frames(1);
			Harness.SetMouseButton(button, false);
			Frames(2);
		}

		bool HasLink(std::string_view from, std::string_view to, std::string_view pin) const
		{
			for (const AnimationGraphLink& link : Data.Graphs[Graph].Links)
			{
				if (link.From == from && link.To == to && link.Pin == pin)
					return true;
			}
			return false;
		}

		ImVec2 Input(std::string_view node, std::string_view pin) const
		{
			const std::optional<ImVec2> position = Canvas.FindInputPin(node, pin);
			REQUIRE_MESSAGE(position.has_value(), "No pin ", node, ".", pin);
			return *position;
		}

		ImVec2 Output(std::string_view node) const
		{
			const std::optional<ImVec2> position = Canvas.FindOutputPin(node);
			REQUIRE_MESSAGE(position.has_value(), "No output of ", node);
			return *position;
		}

		ImVec2 Title(std::string_view node) const
		{
			const std::optional<ImVec2> position = Canvas.FindNodeTitle(node);
			REQUIRE_MESSAGE(position.has_value(), "No node ", node);
			return *position;
		}
	};

	nlohmann::json FlowGraph()
	{
		return { { "Nodes", {
				{ { "Id", "Clock" }, { "Type", "Test.Clock" }, { "Position", { 0, 0 } } },
				{ { "Id", "Offset" }, { "Type", "Test.Offset" }, { "Position", { 260, 0 } } },
				{ { "Id", "One" }, { "Type", "Test.ConstFloat" }, { "Position", { 0, 160 } } } } },
			{ "ResultPosition", { 520, 0 } } };
	}

	ImVec2 Midpoint(const ImVec2& a, const ImVec2& b)
	{
		return ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
	}

}

TEST_SUITE("Editor.UI.AnimationGraph")
{
	TEST_CASE("The canvas draws a graph's nodes, pins and links from the registry, and only those in view")
	{
		CanvasHarness canvas(FlowGraph());
		CHECK(canvas.Canvas.GetDrawnNodeCount() == 4); // The three nodes and the results
		CHECK(canvas.Canvas.GetDrawnLinkCount() == 0);
		// Pins follow the types' descriptors: Offset's Input and Amount, the root graph's Pose result, no output on the results.
		canvas.Input("Offset", "Input");
		canvas.Input("Offset", "Amount");
		canvas.Input(AnimationGraphData::c_ResultNode, "Pose");
		CHECK_FALSE(canvas.Canvas.FindOutputPin(AnimationGraphData::c_ResultNode).has_value());
		CHECK(UI::ItemProbe::Find("AnimationGraph.Canvas").has_value());

		// Panned far away, nothing is drawn.
		const ImVec2 middle = Midpoint(canvas.Canvas.GetCanvasMin(), canvas.Canvas.GetCanvasMax());
		canvas.Drag(middle, ImVec2(middle.x - 5000.0f, middle.y), ImGuiMouseButton_Middle);
		CHECK(canvas.Canvas.GetDrawnNodeCount() == 0);
		CHECK(canvas.Edits.empty());
	}

	TEST_CASE("Dragging from a pin links it, a link of the wrong type is refused, and Alt and a click breaks a link")
	{
		CanvasHarness canvas(FlowGraph());
		canvas.Drag(canvas.Output("Clock"), canvas.Input("Offset", "Input"));
		CHECK(canvas.HasLink("Clock", "Offset", "Input"));
		CHECK(canvas.Canvas.GetDrawnLinkCount() == 1);

		// A float output into a pose input is not even asked for.
		const size_t edits = canvas.Edits.size();
		canvas.Drag(canvas.Output("One"), canvas.Input("Offset", "Input"));
		CHECK(canvas.Edits.size() == edits);
		CHECK(canvas.HasLink("Clock", "Offset", "Input"));
		CHECK_FALSE(canvas.HasLink("One", "Offset", "Input"));

		// From an input to an output works as well.
		canvas.Drag(canvas.Input("Offset", "Amount"), canvas.Output("One"));
		CHECK(canvas.HasLink("One", "Offset", "Amount"));
		canvas.Drag(canvas.Output("Offset"), canvas.Input(AnimationGraphData::c_ResultNode, "Pose"));
		CHECK(canvas.HasLink("Offset", AnimationGraphData::c_ResultNode, "Pose"));

		canvas.Harness.SetKey(ImGuiMod_Alt, true);
		canvas.Click(canvas.Input("Offset", "Amount"));
		canvas.Click(canvas.Input(AnimationGraphData::c_ResultNode, "Pose"));
		canvas.Harness.SetKey(ImGuiMod_Alt, false);
		canvas.Frames(1);
		CHECK_FALSE(canvas.HasLink("One", "Offset", "Amount"));
		CHECK_FALSE(canvas.HasLink("Offset", AnimationGraphData::c_ResultNode, "Pose"));
		CHECK(canvas.HasLink("Clock", "Offset", "Input"));
	}

	TEST_CASE("Clicks and boxes select, a drag moves the selection in one edit, and Delete removes it")
	{
		CanvasHarness canvas(FlowGraph());
		canvas.Click(canvas.Title("Clock"));
		CHECK(canvas.Canvas.GetSelection() == std::vector<std::string> { "Clock" });
		canvas.Harness.SetKey(ImGuiMod_Ctrl, true);
		canvas.Click(canvas.Title("One"));
		canvas.Harness.SetKey(ImGuiMod_Ctrl, false);
		CHECK(canvas.Canvas.GetSelection().size() == 2);
		// A click on empty canvas clears the selection.
		const ImVec2 empty = canvas.Canvas.CanvasToScreen(glm::vec2(-400.0f, -300.0f));
		canvas.Click(empty);
		CHECK(canvas.Canvas.GetSelection().empty());

		// A box from empty canvas over Clock and One.
		canvas.Drag(empty, canvas.Canvas.CanvasToScreen(glm::vec2(40.0f, 180.0f)));
		CHECK(canvas.Canvas.GetSelection() == std::vector<std::string> { "Clock", "One" });
		CHECK(canvas.Edits.empty());

		// Dragging one of them moves both, in one moveNodes when the drag ends.
		const float scale = canvas.Canvas.GetZoom() * ImGui::GetFontSize() / AnimationGraphCanvas::c_UnitsPerText;
		const ImVec2 from = canvas.Title("Clock");
		canvas.Drag(from, ImVec2(from.x + 60.0f * scale, from.y + 30.0f * scale));
		CHECK(canvas.Edits == std::vector<std::string> { "moveNodes" });
		CHECK(canvas.Data.FindNode("Clock")->Position.x == doctest::Approx(60.0f).epsilon(0.05));
		CHECK(canvas.Data.FindNode("Clock")->Position.y == doctest::Approx(30.0f).epsilon(0.05));
		CHECK(canvas.Data.FindNode("One")->Position.y == doctest::Approx(190.0f).epsilon(0.05));
		CHECK(canvas.Data.FindNode("Offset")->Position == glm::vec2(260.0f, 0.0f));

		canvas.Harness.SetKey(ImGuiKey_Delete, true);
		canvas.Frames(1);
		canvas.Harness.SetKey(ImGuiKey_Delete, false);
		canvas.Frames(2);
		CHECK(canvas.Data.FindNode("Clock") == nullptr);
		CHECK(canvas.Data.FindNode("One") == nullptr);
		CHECK(canvas.Data.FindNode("Offset") != nullptr);
		CHECK(canvas.Canvas.GetSelection().empty());
	}

	TEST_CASE("The wheel zooms around the mouse within Esoterica's range and a right drag pans without a menu")
	{
		CanvasHarness canvas(FlowGraph());
		const ImVec2 mouse = canvas.Title("Offset");
		canvas.Harness.MoveMouse(mouse);
		canvas.Frames(1);
		const glm::vec2 anchor = canvas.Canvas.ScreenToCanvas(mouse);
		canvas.Harness.ScrollMouse(1.0f);
		canvas.Frames(1);
		CHECK(canvas.Canvas.GetZoom() == doctest::Approx(1.0f + AnimationGraphCanvas::c_ZoomStep));
		const glm::vec2 after = canvas.Canvas.ScreenToCanvas(mouse);
		CHECK(after.x == doctest::Approx(anchor.x).epsilon(0.001));
		CHECK(after.y == doctest::Approx(anchor.y).epsilon(0.001));
		for (int notch = 0; notch < 30; notch++)
		{
			canvas.Harness.ScrollMouse(1.0f);
			canvas.Frames(1);
		}
		CHECK(canvas.Canvas.GetZoom() == doctest::Approx(AnimationGraphCanvas::c_MaxZoom));
		for (int notch = 0; notch < 40; notch++)
		{
			canvas.Harness.ScrollMouse(-1.0f);
			canvas.Frames(1);
		}
		CHECK(canvas.Canvas.GetZoom() == doctest::Approx(AnimationGraphCanvas::c_MinZoom));

		const glm::vec2 offset = canvas.Canvas.GetViewOffset();
		const ImVec2 start = canvas.Canvas.CanvasToScreen(glm::vec2(-600.0f, -600.0f));
		canvas.Drag(start, ImVec2(start.x + 100.0f, start.y + 50.0f), ImGuiMouseButton_Right);
		const float scale = canvas.Canvas.GetZoom() * ImGui::GetFontSize() / AnimationGraphCanvas::c_UnitsPerText;
		CHECK(canvas.Canvas.GetViewOffset().x == doctest::Approx(offset.x - 100.0f / scale).epsilon(0.001));
		CHECK(canvas.Canvas.GetViewOffset().y == doctest::Approx(offset.y - 50.0f / scale).epsilon(0.001));
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Menu.Search").has_value());
	}

	TEST_CASE("A right click opens the node types by category; choosing one adds it where the menu opened, selected")
	{
		CanvasHarness canvas(FlowGraph());
		const glm::vec2 target(80.0f, 400.0f);
		canvas.Click(canvas.Canvas.CanvasToScreen(target), ImGuiMouseButton_Right);
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Menu.Search").has_value());
		// Categories are menus by path: Test, then Test/Values when it opens.
		const std::optional<UI::ItemProbe::Item> category = UI::ItemProbe::Find("AnimationGraph.Menu.Category.Test");
		REQUIRE(category.has_value());
		canvas.Harness.MoveMouse(category->GetCenter());
		canvas.Frames(3);
		CHECK(UI::ItemProbe::Find("AnimationGraph.Menu.Category.Test/Values").has_value());

		// The search field (back in it: the submenu took the keyboard) lists the matching types without their categories.
		canvas.Click(UI::ItemProbe::Find("AnimationGraph.Menu.Search")->GetCenter());
		canvas.Harness.TypeText("const");
		canvas.Frames(2);
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find("AnimationGraph.Menu.Type.Test.ConstFloat");
		REQUIRE(item.has_value());
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Menu.Type.Test.Clock").has_value());
		canvas.Click(item->GetCenter());
		CHECK(canvas.Edits == std::vector<std::string> { "addNode" });
		REQUIRE(canvas.Canvas.GetSelection().size() == 1);
		const AnimationGraphNode* node = canvas.Data.FindNode(canvas.Canvas.GetSelection()[0]);
		REQUIRE(node != nullptr);
		CHECK(node->Type == "Test.ConstFloat");
		CHECK(std::abs(node->Position.x - target.x) <= 1.0f);
		CHECK(std::abs(node->Position.y - target.y) <= 1.0f);

		// On a node with dynamic inputs, the menu adds and removes inputs.
		canvas.Click(canvas.Title("Offset"), ImGuiMouseButton_Right);
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Menu.Delete").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Menu.AddInput").has_value());
		canvas.Click(UI::ItemProbe::Find("AnimationGraph.Menu.Delete")->GetCenter());
		CHECK(canvas.Data.FindNode("Offset") == nullptr);
	}

	TEST_CASE("The menu of a node with dynamic inputs adds and removes them within the type's range")
	{
		CanvasHarness canvas({ { "Nodes", { { { "Id", "Blend" }, { "Type", "Test.Blend" }, { "DynamicInputs", 2 } } } }, { "ResultPosition", { 400, 0 } } });
		canvas.Click(canvas.Title("Blend"), ImGuiMouseButton_Right);
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Menu.AddInput").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Menu.RemoveInput")->Enabled);
		canvas.Click(UI::ItemProbe::Find("AnimationGraph.Menu.AddInput")->GetCenter());
		CHECK(canvas.Data.FindNode("Blend")->DynamicInputs == 3);
		canvas.Input("Blend", "Source2");
	}

	TEST_CASE("Comments are boxes behind the nodes: the title selects and drags them with the nodes inside, and Delete removes them")
	{
		nlohmann::json graph = FlowGraph();
		graph["Comments"] = { { { "Id", "Group" }, { "Text", "Inputs\nThe clock and a constant" }, { "Position", { -40, -60 } }, { "Size", { 260, 400 } } } };
		CanvasHarness canvas(graph);
		CHECK(canvas.Canvas.GetDrawnNodeCount() == 5); // Three nodes, the results and the comment

		// The comment's body is the canvas': a click there selects nothing.
		canvas.Click(canvas.Canvas.CanvasToScreen(glm::vec2(180.0f, 320.0f)));
		CHECK(canvas.Canvas.GetSelection().empty());
		canvas.Click(canvas.Title("Group"));
		CHECK(canvas.Canvas.GetSelection() == std::vector<std::string> { "Group" });

		// A drag of the title moves the comment and the nodes inside it (Clock, One), in one moveNodes; Offset stays.
		const float scale = canvas.Canvas.GetZoom() * ImGui::GetFontSize() / AnimationGraphCanvas::c_UnitsPerText;
		const ImVec2 from = canvas.Title("Group");
		canvas.Drag(from, ImVec2(from.x + 40.0f * scale, from.y + 20.0f * scale));
		CHECK(canvas.Edits == std::vector<std::string> { "moveNodes" });
		REQUIRE(canvas.Data.Graphs[0].Comments.size() == 1);
		CHECK(canvas.Data.Graphs[0].Comments[0].Position.x == doctest::Approx(0.0f).epsilon(0.05));
		CHECK(canvas.Data.FindNode("Clock")->Position.x == doctest::Approx(40.0f).epsilon(0.05));
		CHECK(canvas.Data.FindNode("One")->Position.y == doctest::Approx(180.0f).epsilon(0.05));
		CHECK(canvas.Data.FindNode("Offset")->Position == glm::vec2(260.0f, 0.0f));

		// A box selects a comment only when it holds the whole comment.
		canvas.Drag(canvas.Canvas.CanvasToScreen(glm::vec2(-100.0f, -100.0f)), canvas.Canvas.CanvasToScreen(glm::vec2(200.0f, 200.0f)));
		CHECK(std::find(canvas.Canvas.GetSelection().begin(), canvas.Canvas.GetSelection().end(), "Group") == canvas.Canvas.GetSelection().end());
		CHECK(std::find(canvas.Canvas.GetSelection().begin(), canvas.Canvas.GetSelection().end(), "Clock") != canvas.Canvas.GetSelection().end());

		canvas.Click(canvas.Title("Group"));
		canvas.Harness.SetKey(ImGuiKey_Delete, true);
		canvas.Frames(1);
		canvas.Harness.SetKey(ImGuiKey_Delete, false);
		canvas.Frames(2);
		CHECK(canvas.Data.Graphs[0].Comments.empty());
		CHECK(canvas.Data.FindNode("Clock") != nullptr);
	}

	TEST_CASE("The canvas menu adds a comment where it opened, or around the selection")
	{
		CanvasHarness canvas(FlowGraph());
		const glm::vec2 target(-300.0f, 300.0f);
		canvas.Click(canvas.Canvas.CanvasToScreen(target), ImGuiMouseButton_Right);
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Menu.AddComment").has_value());
		canvas.Click(UI::ItemProbe::Find("AnimationGraph.Menu.AddComment")->GetCenter());
		CHECK(canvas.Edits == std::vector<std::string> { "addComment" });
		REQUIRE(canvas.Data.Graphs[0].Comments.size() == 1);
		const AnimationGraphComment first = canvas.Data.Graphs[0].Comments[0];
		CHECK(std::abs(first.Position.x - target.x) <= 1.0f);
		CHECK(std::abs(first.Position.y - target.y) <= 1.0f);
		CHECK(canvas.Canvas.GetSelection() == std::vector<std::string> { first.Id });

		// Around Clock: the new comment's box holds the node, so dragging the comment takes it along.
		canvas.Click(canvas.Title("Clock"));
		canvas.Click(canvas.Canvas.CanvasToScreen(glm::vec2(-300.0f, -300.0f)), ImGuiMouseButton_Right);
		canvas.Click(UI::ItemProbe::Find("AnimationGraph.Menu.AddComment")->GetCenter());
		REQUIRE(canvas.Data.Graphs[0].Comments.size() == 2);
		const AnimationGraphComment& around = canvas.Data.Graphs[0].Comments[1];
		const AnimationGraphNode& clock = *canvas.Data.FindNode("Clock");
		CHECK(around.Position.x < clock.Position.x);
		CHECK(around.Position.y < clock.Position.y);
		CHECK(around.Position.x + around.Size.x > clock.Position.x + 100.0f);
		CHECK(canvas.Canvas.GetSelection() == std::vector<std::string> { around.Id });
	}

	TEST_CASE("A node's menu stays with its node when edits rebuild the layout and closes when the node goes")
	{
		CanvasHarness canvas(FlowGraph());
		canvas.Click(canvas.Title("One"), ImGuiMouseButton_Right);
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Menu.Header").has_value());
		CHECK(UI::ItemProbe::Find("AnimationGraph.Menu.Header")->Text == "One");

		// Another client removes the node before it: the layout's indices shift, the menu still belongs to One.
		auto external = [&](std::string_view action, const nlohmann::json& parameters)
		{
			AnimationGraphEdit::Result result = AnimationGraphEdit::Apply(canvas.Data, GetTestNodeRegistry(), action, parameters);
			REQUIRE_MESSAGE(result.Success, result.Error);
			canvas.Data = std::move(*result.Data);
			canvas.Version++;
			canvas.Frames(2);
		};
		external("removeNodes", { { "nodes", { "Clock" } } });
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Menu.Header").has_value());
		CHECK(UI::ItemProbe::Find("AnimationGraph.Menu.Header")->Text == "One");
		external("removeNodes", { { "nodes", { "One" } } });
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Menu.Header").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Menu.Delete").has_value());
		CHECK(canvas.Edits.empty());
	}

	TEST_CASE("A link let go on empty canvas offers the node types it may join; the one picked is added there, linked, in one edit")
	{
		CanvasHarness canvas(FlowGraph());
		// A float output dropped on empty canvas: only types with a Float input are offered (searched: every test type).
		const glm::vec2 drop(80.0f, 420.0f);
		canvas.Drag(canvas.Output("One"), canvas.Canvas.CanvasToScreen(drop));
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Menu.Link").has_value());
		CHECK(UI::ItemProbe::Find("AnimationGraph.Menu.Link")->Text == "Node types with a Float input");
		CHECK(canvas.Edits.empty());
		canvas.Harness.TypeText("test");
		canvas.Frames(2);
		CHECK(UI::ItemProbe::Find("AnimationGraph.Menu.Type.Test.Offset").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Menu.Type.Test.Clock").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Menu.Type.Test.ConstFloat").has_value());
		const std::optional<UI::ItemProbe::Item> add = UI::ItemProbe::Find("AnimationGraph.Menu.Type.Test.Add");
		REQUIRE(add.has_value());
		canvas.Click(add->GetCenter());
		CHECK(canvas.Edits == std::vector<std::string> { "addNode" });
		REQUIRE(canvas.Canvas.GetSelection().size() == 1);
		const std::string sum = canvas.Canvas.GetSelection()[0];
		REQUIRE(canvas.Data.FindNode(sum) != nullptr);
		CHECK(canvas.Data.FindNode(sum)->Type == "Test.Add");
		CHECK(canvas.HasLink("One", sum, "A"));
		// Its input A sits where the link was let go.
		const ImVec2 pin = canvas.Input(sum, "A");
		const ImVec2 dropped = canvas.Canvas.CanvasToScreen(drop);
		CHECK(std::abs(pin.x - dropped.x) <= 2.0f);
		CHECK(std::abs(pin.y - dropped.y) <= 2.0f);
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Menu.Link").has_value());

		// From a pose input: the types whose output is a pose, the new node's output where the link was let go.
		const glm::vec2 left(-400.0f, 0.0f);
		canvas.Drag(canvas.Input("Offset", "Input"), canvas.Canvas.CanvasToScreen(left));
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Menu.Link").has_value());
		CHECK(UI::ItemProbe::Find("AnimationGraph.Menu.Link")->Text == "Node types with a Pose output");
		canvas.Harness.TypeText("test");
		canvas.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Menu.Type.Test.Add").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Menu.Type.Test.Layer").has_value());
		const std::optional<UI::ItemProbe::Item> clock = UI::ItemProbe::Find("AnimationGraph.Menu.Type.Test.Clock");
		REQUIRE(clock.has_value());
		canvas.Click(clock->GetCenter());
		REQUIRE(canvas.Canvas.GetSelection().size() == 1);
		const std::string source = canvas.Canvas.GetSelection()[0];
		CHECK(canvas.HasLink(source, "Offset", "Input"));
		const ImVec2 output = canvas.Output(source);
		CHECK(std::abs(output.x - canvas.Canvas.CanvasToScreen(left).x) <= 2.0f);
		CHECK(std::abs(output.y - canvas.Canvas.CanvasToScreen(left).y) <= 2.0f);
		CHECK(canvas.Edits.size() == 2);

		// Escape closes the menu without an edit; a link let go on a node's body (no pin) opens none.
		canvas.Drag(canvas.Output("Clock"), canvas.Canvas.CanvasToScreen(glm::vec2(-200.0f, 300.0f)));
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Menu.Link").has_value());
		// The first Escape leaves the search field the menu opened in, the second the menu.
		for (int press = 0; press < 2; press++)
		{
			canvas.Harness.SetKey(ImGuiKey_Escape, true);
			canvas.Frames(1);
			canvas.Harness.SetKey(ImGuiKey_Escape, false);
			canvas.Frames(2);
		}
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Menu.Link").has_value());
		const ImVec2 body = canvas.Canvas.CanvasToScreen(canvas.Data.FindNode(sum)->Position + glm::vec2(60.0f, 30.0f));
		canvas.Drag(canvas.Output("Clock"), body);
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Menu.Link").has_value());
		CHECK(canvas.Edits.size() == 2);
	}

	TEST_CASE("A layer dropped on empty canvas makes a layers node with the dynamic input it links into")
	{
		CanvasHarness canvas({ { "Nodes", { { { "Id", "Layer" }, { "Type", "Test.Layer" }, { "Position", { 0, 0 } } } } }, { "ResultPosition", { 400, 0 } } });
		canvas.Drag(canvas.Output("Layer"), canvas.Canvas.CanvasToScreen(glm::vec2(300.0f, 200.0f)));
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Menu.Link").has_value());
		canvas.Harness.TypeText("layers");
		canvas.Frames(2);
		const std::optional<UI::ItemProbe::Item> layers = UI::ItemProbe::Find("AnimationGraph.Menu.Type.Test.Layers");
		REQUIRE(layers.has_value());
		canvas.Click(layers->GetCenter());
		REQUIRE(canvas.Canvas.GetSelection().size() == 1);
		const AnimationGraphNode* node = canvas.Data.FindNode(canvas.Canvas.GetSelection()[0]);
		REQUIRE(node != nullptr);
		CHECK(node->DynamicInputs == 1);
		CHECK(canvas.HasLink("Layer", node->Id, "Layer0"));
	}

	TEST_CASE("The Animation Graph panel follows the inspected graph controller and edits it through the commands")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorAnimationGraphPanel"));
		REQUIRE(editor.Context().SetInspectedAsset(c_ArmGraph));
		editor.Layer->GetPanels().Focus(EditorPanels::c_AnimationGraph);
		AnimationGraphPanel* panel = editor.Layer->GetPanels().Get<AnimationGraphPanel>(EditorPanels::c_AnimationGraph);
		REQUIRE(panel != nullptr);
		REQUIRE(editor.FramesUntil([&]() { return panel->GetCanvas().FindNodeTitle("Rest").has_value(); }));
		const Ref<AnimationController> loaded = AssetManager::GetAsset<AnimationController>(c_ArmGraph);
		REQUIRE(loaded);
		const uint32_t nodeCount = loaded->GetGraphData()->GetNodeCount();
		const glm::vec2 restPosition = loaded->GetGraphData()->FindNode("Rest")->Position;
		// Every node, the results and the comment Note.
		REQUIRE(editor.FramesUntil([&]() { return panel->GetCanvas().GetDrawnNodeCount() == nodeCount + 2; }));
		CHECK(panel->GetController() == c_ArmGraph);
		editor.Frames(3);

		// A drag of the node is one undo step, written when the drag ends.
		const size_t history = editor.Context().GetUndoStack().GetHistory().size();
		const ImVec2 from = *panel->GetCanvas().FindNodeTitle("Rest");
		editor.Harness.MoveMouse(from);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		for (int step = 1; step <= 4; step++)
		{
			editor.Harness.MoveMouse(ImVec2(from.x + 20.0f * static_cast<float>(step), from.y + 10.0f * static_cast<float>(step)));
			editor.Frames(1);
		}
		CHECK(editor.Context().GetUndoStack().GetHistory().size() == history);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		REQUIRE(editor.Context().GetUndoStack().GetHistory().size() == history + 1);
		CHECK(editor.Context().GetUndoStack().GetHistory().back().find("Move 'Rest'") != std::string::npos);
		Ref<AnimationController> controller = AssetManager::GetAsset<AnimationController>(c_ArmGraph);
		REQUIRE(controller);
		CHECK(controller->GetGraphData()->FindNode("Rest")->Position.x > restPosition.x + 40.0f);

		editor.RunToCompletion("edit.undo");
		editor.Frames(2);
		CHECK(AssetManager::GetAsset<AnimationController>(c_ArmGraph)->GetGraphData()->FindNode("Rest")->Position == restPosition);
		CHECK(panel->GetCanvas().FindNodeTitle("Rest")->x == doctest::Approx(from.x));

		// The context menu adds a node through animgraph.addNode (opened on empty canvas: the feature graph's nodes lie up
		// and left of its bottom right corner).
		const ImVec2 canvasMax = panel->GetCanvas().GetCanvasMax();
		editor.Harness.MoveMouse(ImVec2(canvasMax.x - 80.0f, canvasMax.y - 80.0f));
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Menu.Search").has_value());
		editor.Harness.TypeText("Reference");
		editor.Frames(2);
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find("AnimationGraph.Menu.Type.ReferencePose");
		REQUIRE(item.has_value());
		editor.ClickAt(item->GetCenter());
		editor.Frames(2);
		CHECK(AssetManager::GetAsset<AnimationController>(c_ArmGraph)->GetGraphData()->GetNodeCount() == nodeCount + 1);
		CHECK(editor.Context().GetUndoStack().GetHistory().back().find("Add node") != std::string::npos);
		CHECK(panel->GetCanvas().GetSelection() == std::vector<std::string> { "ReferencePose" });
	}
}
