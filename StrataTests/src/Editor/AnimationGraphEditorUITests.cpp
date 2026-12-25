#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/TestGraphNodes.h"
#include "Asset/AssetTestUtils.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "EditorLayer.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#include "Editor/AnimationGraphEdit.h"
#include "Editor/EditorKeymap.h"
#include "Panels/AnimationGraphPanel.h"
#include "UI/AnimationBoneMaskView.h"
#include "UI/AnimationGraphEditor.h"
#include "UI/AnimationGraphViews.h"
#include "UI/AnimationStateMachineCanvas.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"

#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr AssetHandle c_ArmGraph = UUID(0xF7A0000000000013ull);

	enum class SideView
	{
		None,
		Parameters,
		Properties,
		Validation,
		BoneMasks
	};

	// The graph editor's views over a document of the test registry's types: the graph (breadcrumbs and canvases) on the
	// left, one side view on the right; edits apply AnimationGraphEdit actions to the document, as the commands do.
	struct GraphEditorHarness
	{
		ImGuiHarness Harness;
		AnimationGraphEditorState State;
		AnimationGraphView View;
		AnimationGraphParametersView Parameters;
		AnimationGraphPropertiesView Properties;
		AnimationGraphValidationView Validation;
		AnimationBoneMaskView Masks;
		AnimationGraphData Data;
		uint64_t Version = 1;
		std::vector<std::string> Edits; // The actions asked for, refused ones too
		Ref<Scene> EditedScene = CreateRef<Scene>();
		Ref<Skeleton> MaskSkeleton;
		AnimationBoneMaskPose MaskPose = AnimationBoneMaskPose::Moving; // What the Scene view colors, as the panel says
		Ref<Skeleton> PropertiesSkeleton; // The joints the Properties view offers (none: joints are typed)
		SideView Side = SideView::None;
		float SideWidth = 0.0f; // Of the side view in pixels (0: 45% of the display)
		bool ShowGraph = true;  // False: the Graph window draws nothing, as when another dock tab covers the panel

		explicit GraphEditorHarness(AnimationGraphData data, SideView side = SideView::None)
			: Data(std::move(data)), Side(side)
		{
			Frames(2);
		}

		void Edit(std::string_view action, const nlohmann::json& parameters)
		{
			AnimationGraphEdit::Result result = AnimationGraphEdit::Apply(Data, GetTestNodeRegistry(), action, parameters);
			REQUIRE_MESSAGE(result.Success, action, ": ", result.Error);
			Data = std::move(*result.Data);
			Version++;
		}

		AnimationGraphDocument Document()
		{
			AnimationGraphDocument document;
			document.Data = &Data;
			document.Registry = &GetTestNodeRegistry();
			document.Version = Version;
			document.Edit = [this](std::string_view action, const nlohmann::json& parameters) -> std::optional<nlohmann::json>
			{
				Edits.emplace_back(action);
				AnimationGraphEdit::Result result = AnimationGraphEdit::Apply(Data, GetTestNodeRegistry(), action, parameters);
				if (!result.Success)
					return std::nullopt;
				Data = std::move(*result.Data);
				Version++;
				return result.Value;
			};
			return document;
		}

		void Frames(int count, float deltaTime = ImGuiHarness::c_DeltaTime)
		{
			for (int frame = 0; frame < count; frame++)
			{
				Harness.Frame([this]()
				{
					const ImVec2 display = ImGui::GetIO().DisplaySize;
					const float split = Side == SideView::None ? display.x : SideWidth > 0.0f ? display.x - SideWidth : display.x * 0.55f;
					constexpr ImGuiWindowFlags c_Flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings;
					ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
					ImGui::SetNextWindowSize(ImVec2(split, display.y));
					ImGui::Begin("Graph", nullptr, c_Flags);
					if (ShowGraph)
						View.Draw(State, Document());
					ImGui::End();
					if (Side == SideView::None)
						return;
					ImGui::SetNextWindowPos(ImVec2(split, 0.0f));
					ImGui::SetNextWindowSize(ImVec2(display.x - split, display.y));
					ImGui::Begin("Side", nullptr, c_Flags);
					switch (Side)
					{
						case SideView::Parameters: Parameters.Draw(State, Document(), *EditedScene); break;
						case SideView::Properties: Properties.Draw(State, Document(), *EditedScene, PropertiesSkeleton); break;
						case SideView::Validation: Validation.Draw(State, Document()); break;
						case SideView::BoneMasks: Masks.Draw(State, Document(), *EditedScene, MaskSkeleton, MaskPose); break;
						case SideView::None: break;
					}
					ImGui::End();
				}, deltaTime);
			}
		}

		void Press(const ImVec2& position, ImGuiMouseButton button = ImGuiMouseButton_Left)
		{
			Harness.MoveMouse(position);
			Frames(1);
			Harness.SetMouseButton(button, true);
			Frames(1);
			Harness.SetMouseButton(button, false);
			Frames(1);
		}

		void Click(const ImVec2& position, ImGuiMouseButton button = ImGuiMouseButton_Left)
		{
			// Longer than ImGui's double-click time since the last click: two clicks on one place are no double click.
			Frames(1, 0.5f);
			Press(position, button);
			Frames(1);
		}

		void Click(std::string_view probe)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(probe);
			REQUIRE_MESSAGE(item.has_value(), "No item ", probe);
			Click(item->GetCenter());
		}

		void DoubleClick(const ImVec2& position)
		{
			Press(position);
			Press(position);
			Frames(2);
		}

		void Drag(const ImVec2& from, const ImVec2& to, ImGuiMouseButton button = ImGuiMouseButton_Left)
		{
			Frames(1, 0.5f); // No double click with the last click (see Click)
			Harness.MoveMouse(from);
			Frames(1);
			Harness.SetMouseButton(button, true);
			Frames(1);
			for (int step = 1; step <= 4; step++)
			{
				const float t = static_cast<float>(step) / 4.0f;
				Harness.MoveMouse(ImVec2(from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t));
				Frames(1);
			}
			Harness.SetMouseButton(button, false);
			Frames(2);
		}

		// Clicks into a text field, replaces its text and presses Enter.
		void Type(std::string_view probe, std::string_view text)
		{
			Click(probe);
			Harness.SetKey(ImGuiMod_Ctrl, true);
			Harness.SetKey(ImGuiKey_A, true);
			Frames(1);
			Harness.SetKey(ImGuiKey_A, false);
			Harness.SetKey(ImGuiMod_Ctrl, false);
			Frames(1);
			Harness.TypeText(text);
			Frames(1);
			Harness.SetKey(ImGuiKey_Enter, true);
			Frames(1);
			Harness.SetKey(ImGuiKey_Enter, false);
			Frames(2);
		}

		// An empty place of a canvas, away from its items and the breadcrumbs: a click there commits a drag still under way.
		void ClickEmpty(const ImVec2& canvasMax)
		{
			Click(ImVec2(canvasMax.x - 8.0f, canvasMax.y - 8.0f));
		}

		// Zooms out a notch and pans by a right drag over an empty place near the canvas's bottom right, as a person looks
		// around: the view is then neither the fitted one nor that of another level.
		void ChangeView(const ImVec2& canvasMax)
		{
			const ImVec2 at(canvasMax.x - 200.0f, canvasMax.y - 40.0f);
			Frames(1, 0.5f);
			Harness.MoveMouse(at);
			Frames(1);
			Harness.ScrollMouse(-1.0f);
			Frames(1);
			Drag(at, ImVec2(at.x - 80.0f, at.y - 30.0f), ImGuiMouseButton_Right);
		}

		ImVec2 NodeAt(std::string_view id) const
		{
			const std::optional<ImVec2> title = View.GetCanvas().FindNodeTitle(id);
			REQUIRE_MESSAGE(title.has_value(), "No node ", id);
			return *title;
		}

		ImVec2 StateAt(std::string_view id) const
		{
			const std::optional<ImVec2> position = View.GetStateMachineCanvas().FindState(id);
			REQUIRE_MESSAGE(position.has_value(), "No state ", id);
			return *position;
		}

		const AnimationStateMachine& Machine() const
		{
			REQUIRE_FALSE(Data.StateMachines.empty());
			return Data.StateMachines[0];
		}

		// A node of the root graph and a state of the first machine, as the document has them.
		const AnimationGraphNode& RootNode(std::string_view id) const
		{
			const std::vector<AnimationGraphNode>& nodes = Data.Graphs.front().Nodes;
			const auto node = std::find_if(nodes.begin(), nodes.end(), [id](const AnimationGraphNode& item) { return item.Id == id; });
			REQUIRE_MESSAGE(node != nodes.end(), "No node ", id);
			return *node;
		}

		const AnimationGraphState& MachineState(std::string_view id) const
		{
			const std::vector<AnimationGraphState>& states = Machine().States;
			const auto state = std::find_if(states.begin(), states.end(), [id](const AnimationGraphState& item) { return item.Id == id; });
			REQUIRE_MESSAGE(state != states.end(), "No state ", id);
			return *state;
		}
	};

	AnimationGraphData MakeDocument(const nlohmann::json& parameters = nlohmann::json::array())
	{
		const nlohmann::json content = { { "Parameters", parameters }, { "BoneMasks", nlohmann::json::array() }, { "Graph", nlohmann::json::object() } };
		AnimationGraphProblem problem;
		std::optional<AnimationGraphData> data = AnimationGraphData::FromJson(content, GetTestNodeRegistry(), &problem);
		REQUIRE_MESSAGE(data.has_value(), problem.ToString());
		return std::move(*data);
	}

	void Apply(AnimationGraphData& data, std::string_view action, const nlohmann::json& parameters)
	{
		AnimationGraphEdit::Result result = AnimationGraphEdit::Apply(data, GetTestNodeRegistry(), action, parameters);
		REQUIRE_MESSAGE(result.Success, action, ": ", result.Error);
		data = std::move(*result.Data);
	}

	// The machine Locomotion (in the root graph, at the origin) with the states State (entry, at the origin) and Run (to its
	// right), and the transition StateToRun.
	AnimationGraphData MakeMachineDocument()
	{
		AnimationGraphData data = MakeDocument();
		Apply(data, "addNode", { { "type", "Test.StateMachine" }, { "id", "Locomotion" }, { "position", { -400, 0 } } });
		Apply(data, "addState", { { "machine", "Locomotion" }, { "name", "Run" }, { "id", "Run" }, { "position", { 360, 0 } } });
		Apply(data, "addTransition", { { "machine", "Locomotion" }, { "from", "State" }, { "to", "Run" } });
		return data;
	}

	const AnimationGraphTransition* FindTransition(const AnimationStateMachine& machine, std::string_view from, std::string_view to)
	{
		const auto transition = std::find_if(machine.Transitions.begin(), machine.Transitions.end(),
			[&](const AnimationGraphTransition& item) { return item.From == from && item.To == to; });
		return transition != machine.Transitions.end() ? &*transition : nullptr;
	}

	bool IsEnabled(std::string_view probe)
	{
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(probe);
		REQUIRE_MESSAGE(item.has_value(), "No item ", probe);
		return item->Enabled;
	}

	std::string ProbeText(std::string_view probe)
	{
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(probe);
		REQUIRE_MESSAGE(item.has_value(), "No item ", probe);
		return item->Text;
	}

}

TEST_SUITE("Editor.UI.AnimationGraph")
{
	TEST_CASE("The state machine view draws states and transitions; Alt and a drag adds a transition by Esoterica's rules")
	{
		GraphEditorHarness editor(MakeMachineDocument());
		editor.State.SetLocation({ {}, "Locomotion" });
		editor.Frames(2);
		const AnimationStateMachineCanvas& canvas = editor.View.GetStateMachineCanvas();
		CHECK(canvas.GetDrawnStateCount() == 2);
		CHECK(canvas.GetDrawnTransitionCount() == 1);
		CHECK(canvas.FindState(AnimationStateMachineCanvas::c_AnyState).has_value());
		CHECK(canvas.FindTransition("StateToRun").has_value());
		CHECK(UI::ItemProbe::Find("AnimationGraph.StateMachine").has_value());

		// Alt and a drag from Run to State adds that transition.
		editor.Harness.SetKey(ImGuiMod_Alt, true);
		editor.Drag(editor.StateAt("Run"), editor.StateAt("State"));
		editor.Harness.SetKey(ImGuiMod_Alt, false);
		editor.Frames(1);
		REQUIRE(FindTransition(editor.Machine(), "Run", "State") != nullptr);
		CHECK(editor.Edits == std::vector<std::string> { "addTransition" });
		CHECK(editor.State.GetSelection() == std::vector<std::string> { FindTransition(editor.Machine(), "Run", "State")->Id });
		CHECK(canvas.GetDrawnTransitionCount() == 2);

		// The same pair again, and a state to itself, are not even asked for.
		editor.Harness.SetKey(ImGuiMod_Alt, true);
		editor.Drag(editor.StateAt("Run"), editor.StateAt("State"));
		editor.Drag(editor.StateAt("Run"), ImVec2(editor.StateAt("Run").x + 4.0f, editor.StateAt("Run").y + 4.0f));
		editor.Harness.SetKey(ImGuiMod_Alt, false);
		editor.Frames(1);
		CHECK(editor.Edits.size() == 1);
		CHECK(editor.Machine().Transitions.size() == 2);

		// From the "Any state" box: a global transition.
		editor.Drag(editor.StateAt(AnimationStateMachineCanvas::c_AnyState), editor.StateAt("Run"));
		CHECK(FindTransition(editor.Machine(), "", "Run") != nullptr);
	}

	TEST_CASE("The state machine view's menus add states and set the entry state, and a drag moves a state in one edit")
	{
		GraphEditorHarness editor(MakeMachineDocument());
		editor.State.SetLocation({ {}, "Locomotion" });
		editor.Frames(2);

		editor.Click(editor.StateAt("State"), ImGuiMouseButton_Right);
		CHECK_FALSE(IsEnabled("AnimationGraph.StateMenu.Entry")); // Already the entry state
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(1);
		editor.Click(editor.StateAt("Run"), ImGuiMouseButton_Right);
		REQUIRE(IsEnabled("AnimationGraph.StateMenu.Entry"));
		editor.Click("AnimationGraph.StateMenu.Entry");
		CHECK(editor.Machine().EntryState == "Run");

		// The canvas' menu adds a state where it opened, selected, with a name no state has.
		const AnimationStateMachineCanvas& canvas = editor.View.GetStateMachineCanvas();
		const ImVec2 empty = canvas.CanvasToScreen(glm::vec2(0.0f, 300.0f));
		editor.Click(empty, ImGuiMouseButton_Right);
		editor.Click("AnimationGraph.StateMenu.AddState");
		REQUIRE(editor.Machine().States.size() == 3);
		const AnimationGraphState& added = editor.Machine().States.back();
		CHECK(added.Name == "State2");
		CHECK(std::abs(added.Position.y - 300.0f) <= 2.0f);
		CHECK(editor.State.GetSelection() == std::vector<std::string> { added.Id });

		// A drag of Run is one moveNodes when it ends.
		editor.Edits.clear();
		const float scale = canvas.GetZoom() * ImGui::GetFontSize() / AnimationGraphCanvas::c_UnitsPerText;
		const ImVec2 from = editor.StateAt("Run");
		editor.Drag(from, ImVec2(from.x + 40.0f * scale, from.y + 80.0f * scale));
		CHECK(editor.Edits == std::vector<std::string> { "moveNodes" });
		const auto run = std::find_if(editor.Machine().States.begin(), editor.Machine().States.end(), [](const AnimationGraphState& state) { return state.Id == "Run"; });
		REQUIRE(run != editor.Machine().States.end());
		CHECK(run->Position.x == doctest::Approx(400.0f).epsilon(0.02));
		CHECK(run->Position.y == doctest::Approx(80.0f).epsilon(0.05));
	}

	TEST_CASE("Double clicks open a machine and its states' graphs, breadcrumbs lead back, and a location that went away shows the root")
	{
		GraphEditorHarness editor(MakeMachineDocument());
		const std::optional<ImVec2> machine = editor.View.GetCanvas().FindNodeTitle("Locomotion");
		REQUIRE(machine.has_value());
		CHECK(ProbeText("AnimationGraph.Crumb.0") == "Graph");
		editor.DoubleClick(*machine);
		CHECK(editor.State.GetLocation() == AnimationGraphNavigation::Location { {}, "Locomotion" });
		CHECK(editor.View.GetStateMachineCanvas().GetDrawnStateCount() == 2);
		CHECK(UI::ItemProbe::Find("AnimationGraph.Crumb.1").has_value());

		editor.DoubleClick(editor.StateAt("Run"));
		CHECK(editor.State.GetLocation() == AnimationGraphNavigation::Location { "Run", {} });
		CHECK(ProbeText("AnimationGraph.Crumb.2") == "Run");
		// The state's graph: its results, nothing else.
		CHECK(editor.View.GetCanvas().GetDrawnNodeCount() == 1);

		editor.Click("AnimationGraph.Crumb.1");
		CHECK(editor.State.GetLocation() == AnimationGraphNavigation::Location { {}, "Locomotion" });
		editor.DoubleClick(*editor.View.GetStateMachineCanvas().FindTransition("StateToRun"));
		CHECK(editor.State.GetLocation() == AnimationGraphNavigation::Location { "StateToRun", {} });
		editor.Click("AnimationGraph.Crumb.0");
		CHECK(editor.State.GetLocation() == AnimationGraphNavigation::Location {});

		// Removed while shown (undo, another client): the root graph shows.
		editor.State.SetLocation({ "Run", {} });
		editor.Frames(1);
		editor.Edit("removeNodes", { { "nodes", { "Run" } } });
		editor.Frames(2);
		CHECK(editor.State.GetLocation() == AnimationGraphNavigation::Location {});
		CHECK(ProbeText("AnimationGraph.Crumb.0") == "Graph");
	}

	TEST_CASE("Alt+Up leads up a level, and with Blender's keys Tab leads into the selected machine or state and out again")
	{
		AnimationGraphData document = MakeMachineDocument();
		Apply(document, "addNode", { { "type", "Test.Clock" }, { "id", "Clock" }, { "position", { -400, 200 } } });
		GraphEditorHarness editor(std::move(document));
		using Location = AnimationGraphNavigation::Location;
		const AnimationGraphCanvas& canvas = editor.View.GetCanvas();
		auto press = [&editor](ImGuiKey key, bool alt = false)
		{
			if (alt)
			{
				editor.Harness.SetKey(ImGuiMod_Alt, true);
				editor.Harness.SetKey(ImGuiKey_LeftAlt, true);
				editor.Frames(1);
			}
			editor.Harness.SetKey(key, true);
			editor.Frames(1);
			editor.Harness.SetKey(key, false);
			editor.Frames(1);
			if (alt)
			{
				editor.Harness.SetKey(ImGuiKey_LeftAlt, false);
				editor.Harness.SetKey(ImGuiMod_Alt, false);
			}
			editor.Frames(2);
			// The key is the graph's alone: Tab moves no focus onto the buttons above it, nor do the arrows.
			CHECK_FALSE(ImGui::GetCurrentContext()->NavCursorVisible);
		};

		// Strata's keys: Alt+Up level by level, each time with what was left selected; at the root it does nothing. Tab enters
		// nothing there.
		editor.DoubleClick(editor.NodeAt("Locomotion"));
		editor.DoubleClick(editor.StateAt("Run"));
		REQUIRE(editor.State.GetLocation() == Location { "Run", {} });
		press(ImGuiKey_UpArrow, true);
		CHECK(editor.State.GetLocation() == Location { {}, "Locomotion" });
		CHECK(editor.State.GetSelection() == std::vector<std::string> { "Run" });
		press(ImGuiKey_Tab);
		CHECK(editor.State.GetLocation() == Location { {}, "Locomotion" });
		press(ImGuiKey_UpArrow, true);
		CHECK(editor.State.GetLocation() == Location {});
		CHECK(editor.State.GetSelection() == std::vector<std::string> { "Locomotion" });
		press(ImGuiKey_UpArrow, true);
		CHECK(editor.State.GetLocation() == Location {});
		CHECK(editor.State.GetSelection() == std::vector<std::string> { "Locomotion" });

		EditorKeymap keymap = EditorKeymap::CreateDefault();
		REQUIRE(keymap.SetPreset(EditorKeymap::c_BlenderPreset));
		// Given back however the case ends: the keymap is gone then.
		struct KeymapGuard
		{
			~KeymapGuard() { KeymapInput::SetKeymap(nullptr); }
		};
		const KeymapGuard guard;
		KeymapInput::SetKeymap(&keymap);
		// The machine node is still selected: in, into a state picked with a click, and out by Tab alone (a state's graph with
		// nothing selected in it).
		press(ImGuiKey_Tab);
		CHECK(editor.State.GetLocation() == Location { {}, "Locomotion" });
		editor.Click(editor.StateAt("Run"));
		REQUIRE(editor.State.GetSelection() == std::vector<std::string> { "Run" });
		press(ImGuiKey_Tab);
		CHECK(editor.State.GetLocation() == Location { "Run", {} });
		press(ImGuiKey_Tab);
		CHECK(editor.State.GetLocation() == Location { {}, "Locomotion" });
		CHECK(editor.State.GetSelection() == std::vector<std::string> { "Run" });
		// The state it came out of is selected, so the next Tab goes back in; an empty selection leads out.
		press(ImGuiKey_Tab);
		CHECK(editor.State.GetLocation() == Location { "Run", {} });
		press(ImGuiKey_Tab);
		editor.ClickEmpty(editor.View.GetStateMachineCanvas().GetCanvasMax());
		REQUIRE(editor.State.GetSelection().empty());
		press(ImGuiKey_Tab);
		CHECK(editor.State.GetLocation() == Location {});
		// A node without a level of its own, at the root: nothing to enter or leave.
		editor.Click(editor.NodeAt("Clock"));
		REQUIRE(editor.State.GetSelection() == std::vector<std::string> { "Clock" });
		press(ImGuiKey_Tab);
		CHECK(editor.State.GetLocation() == Location {});
		CHECK(canvas.TakesKeys());

		// A transition has a graph of its own too: in and out by Tab.
		editor.DoubleClick(editor.NodeAt("Locomotion"));
		editor.State.SetSelection({ "StateToRun" });
		editor.Frames(2);
		press(ImGuiKey_Tab);
		CHECK(editor.State.GetLocation() == Location { "StateToRun", {} });
		press(ImGuiKey_Tab);
		CHECK(editor.State.GetLocation() == Location { {}, "Locomotion" });
		CHECK(editor.State.GetSelection() == std::vector<std::string> { "StateToRun" });
		// After a click on a breadcrumb the keys are the graph's still.
		editor.DoubleClick(editor.StateAt("Run"));
		REQUIRE(editor.State.GetLocation() == Location { "Run", {} });
		editor.Click("AnimationGraph.Crumb.1");
		REQUIRE(editor.State.GetLocation() == Location { {}, "Locomotion" });
		press(ImGuiKey_UpArrow, true);
		CHECK(editor.State.GetLocation() == Location {});

		// With the mouse over another window Tab is that window's (the Scene view opens a prefab with it); Alt+Up, which no
		// window reads under the mouse, stays the graph's.
		editor.Side = SideView::Validation;
		editor.Frames(2);
		editor.DoubleClick(editor.NodeAt("Locomotion"));
		REQUIRE(editor.State.GetLocation() == Location { {}, "Locomotion" });
		editor.Harness.MoveMouse(ImVec2(ImGui::GetIO().DisplaySize.x - 10.0f, ImGui::GetIO().DisplaySize.y - 10.0f));
		editor.Frames(2);
		press(ImGuiKey_Tab);
		CHECK(editor.State.GetLocation() == Location { {}, "Locomotion" });
		press(ImGuiKey_UpArrow, true);
		CHECK(editor.State.GetLocation() == Location {});
		CHECK(editor.Edits.empty());
	}

	TEST_CASE("A machine node opened with a double click stays where it was when the Graph breadcrumb leads back, selected, in the root's view")
	{
		// The owner's report (2026-12-16): the second click of the double click that opened a machine was still pressed in the
		// root graph's canvas when the breadcrumb showed it again, so the canvas dragged the machine node to the breadcrumb.
		GraphEditorHarness editor(MakeMachineDocument());
		const AnimationGraphCanvas& canvas = editor.View.GetCanvas();
		const AnimationStateMachineCanvas& machineCanvas = editor.View.GetStateMachineCanvas();

		// The person moves the machine node (one moveNodes) and looks around the root graph.
		const float scale = canvas.GetZoom() * ImGui::GetFontSize() / AnimationGraphCanvas::c_UnitsPerText;
		const ImVec2 start = editor.NodeAt("Locomotion");
		editor.Drag(start, ImVec2(start.x + 60.0f * scale, start.y + 100.0f * scale));
		REQUIRE(editor.Edits == std::vector<std::string> { "moveNodes" });
		editor.Edits.clear();
		const glm::vec2 moved = editor.RootNode("Locomotion").Position;
		CHECK(moved != glm::vec2(-400.0f, 0.0f));
		const float fittedZoom = canvas.GetZoom();
		editor.ChangeView(canvas.GetCanvasMax());
		const float zoom = canvas.GetZoom();
		const glm::vec2 offset = canvas.GetViewOffset();
		CHECK(zoom != doctest::Approx(fittedZoom));
		const ImVec2 drawn = editor.NodeAt("Locomotion");

		// In with a double click; the machine's own view changes there; back with the root's breadcrumb.
		editor.DoubleClick(drawn);
		REQUIRE(editor.State.GetLocation() == AnimationGraphNavigation::Location { {}, "Locomotion" });
		editor.ChangeView(machineCanvas.GetCanvasMax());
		editor.Click("AnimationGraph.Crumb.0");
		REQUIRE(editor.State.GetLocation() == AnimationGraphNavigation::Location {});
		CHECK_FALSE(editor.View.IsInteracting());
		CHECK(editor.State.GetSelection() == std::vector<std::string> { "Locomotion" });
		CHECK(editor.NodeAt("Locomotion").x == doctest::Approx(drawn.x));
		CHECK(editor.NodeAt("Locomotion").y == doctest::Approx(drawn.y));

		// The mouse then moves over the canvas and clicks empty space: nothing moves, nothing is asked for.
		editor.ClickEmpty(canvas.GetCanvasMax());
		CHECK(editor.Edits.empty());
		CHECK(editor.RootNode("Locomotion").Position == moved);
		CHECK(editor.NodeAt("Locomotion").x == doctest::Approx(drawn.x));
		CHECK(editor.NodeAt("Locomotion").y == doctest::Approx(drawn.y));
		CHECK(canvas.GetZoom() == doctest::Approx(zoom));
		CHECK(canvas.GetViewOffset().x == doctest::Approx(offset.x));
		CHECK(canvas.GetViewOffset().y == doctest::Approx(offset.y));
	}

	TEST_CASE("States and transitions opened with a double click stay where they were when the machine's breadcrumb leads back, selected, in the machine's view")
	{
		GraphEditorHarness editor(MakeMachineDocument());
		editor.State.SetLocation({ {}, "Locomotion" });
		editor.Frames(2);
		const AnimationStateMachineCanvas& machineCanvas = editor.View.GetStateMachineCanvas();
		const glm::vec2 state = editor.MachineState("State").Position;
		const glm::vec2 run = editor.MachineState("Run").Position;
		const float fittedZoom = machineCanvas.GetZoom();
		editor.ChangeView(machineCanvas.GetCanvasMax());
		const float zoom = machineCanvas.GetZoom();
		const glm::vec2 offset = machineCanvas.GetViewOffset();
		CHECK(zoom != doctest::Approx(fittedZoom));
		const ImVec2 runDrawn = editor.StateAt("Run");

		// A state: in with a double click, back with the machine's breadcrumb, then a click on empty space.
		editor.DoubleClick(runDrawn);
		REQUIRE(editor.State.GetLocation() == AnimationGraphNavigation::Location { "Run", {} });
		editor.Click("AnimationGraph.Crumb.1");
		REQUIRE(editor.State.GetLocation() == AnimationGraphNavigation::Location { {}, "Locomotion" });
		CHECK_FALSE(editor.View.IsInteracting());
		CHECK(editor.State.GetSelection() == std::vector<std::string> { "Run" });
		CHECK(editor.StateAt("Run").x == doctest::Approx(runDrawn.x));
		CHECK(editor.StateAt("Run").y == doctest::Approx(runDrawn.y));
		editor.ClickEmpty(machineCanvas.GetCanvasMax());
		CHECK(editor.Edits.empty());
		CHECK(editor.MachineState("Run").Position == run);
		CHECK(editor.StateAt("Run").x == doctest::Approx(runDrawn.x));
		CHECK(editor.StateAt("Run").y == doctest::Approx(runDrawn.y));
		CHECK(machineCanvas.GetZoom() == doctest::Approx(zoom));
		CHECK(machineCanvas.GetViewOffset().x == doctest::Approx(offset.x));
		CHECK(machineCanvas.GetViewOffset().y == doctest::Approx(offset.y));

		// A transition the same way: it is selected when the breadcrumb leads back, and no state moves.
		const std::optional<ImVec2> transition = machineCanvas.FindTransition("StateToRun");
		REQUIRE(transition.has_value());
		editor.DoubleClick(*transition);
		REQUIRE(editor.State.GetLocation() == AnimationGraphNavigation::Location { "StateToRun", {} });
		editor.Click("AnimationGraph.Crumb.1");
		REQUIRE(editor.State.GetLocation() == AnimationGraphNavigation::Location { {}, "Locomotion" });
		CHECK_FALSE(editor.View.IsInteracting());
		CHECK(editor.State.GetSelection() == std::vector<std::string> { "StateToRun" });
		editor.ClickEmpty(machineCanvas.GetCanvasMax());
		CHECK(editor.Edits.empty());
		CHECK(editor.MachineState("State").Position == state);
		CHECK(editor.MachineState("Run").Position == run);

		// Up two levels at once, from Run's graph through the Graph breadcrumb: the machine node the person came out of.
		editor.DoubleClick(editor.StateAt("Run"));
		REQUIRE(editor.State.GetLocation() == AnimationGraphNavigation::Location { "Run", {} });
		editor.Click("AnimationGraph.Crumb.0");
		REQUIRE(editor.State.GetLocation() == AnimationGraphNavigation::Location {});
		CHECK(editor.State.GetSelection() == std::vector<std::string> { "Locomotion" });
		CHECK(editor.Edits.empty());
	}

	TEST_CASE("A press the canvas never saw released, while the Graph panel was hidden, moves nothing when the panel shows again")
	{
		GraphEditorHarness editor(MakeMachineDocument());
		// The person presses on an item, another dock tab covers the panel before the release, and the mouse moves on.
		const auto pressWhileHidden = [&editor](const ImVec2& item)
		{
			editor.Frames(1, 0.5f);
			editor.Harness.MoveMouse(item);
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			editor.Frames(1);
			editor.ShowGraph = false;
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			editor.Frames(1);
			editor.Harness.MoveMouse(ImVec2(item.x + 200.0f, item.y + 150.0f));
			editor.Frames(1);
			editor.ShowGraph = true;
			editor.Frames(2);
		};

		const glm::vec2 position = editor.RootNode("Locomotion").Position;
		const ImVec2 drawn = editor.NodeAt("Locomotion");
		pressWhileHidden(drawn);
		CHECK_FALSE(editor.View.IsInteracting());
		CHECK(editor.NodeAt("Locomotion").x == doctest::Approx(drawn.x));
		CHECK(editor.NodeAt("Locomotion").y == doctest::Approx(drawn.y));
		editor.ClickEmpty(editor.View.GetCanvas().GetCanvasMax());
		CHECK(editor.Edits.empty());
		CHECK(editor.RootNode("Locomotion").Position == position);

		// The same in a machine's view.
		editor.State.SetLocation({ {}, "Locomotion" });
		editor.Frames(2);
		const glm::vec2 run = editor.MachineState("Run").Position;
		const ImVec2 runDrawn = editor.StateAt("Run");
		pressWhileHidden(runDrawn);
		CHECK_FALSE(editor.View.IsInteracting());
		CHECK(editor.StateAt("Run").x == doctest::Approx(runDrawn.x));
		CHECK(editor.StateAt("Run").y == doctest::Approx(runDrawn.y));
		editor.ClickEmpty(editor.View.GetStateMachineCanvas().GetCanvasMax());
		CHECK(editor.Edits.empty());
		CHECK(editor.MachineState("Run").Position == run);
	}

	TEST_CASE("An undo or a reload of the document while a machine is open leaves its node where the document puts it at the root")
	{
		GraphEditorHarness editor(MakeMachineDocument());
		const AnimationGraphCanvas& canvas = editor.View.GetCanvas();
		const float scale = canvas.GetZoom() * ImGui::GetFontSize() / AnimationGraphCanvas::c_UnitsPerText;
		const ImVec2 start = editor.NodeAt("Locomotion");
		editor.Drag(start, ImVec2(start.x + 60.0f * scale, start.y + 100.0f * scale));
		REQUIRE(editor.Edits == std::vector<std::string> { "moveNodes" });
		editor.Edits.clear();
		const glm::vec2 moved = editor.RootNode("Locomotion").Position;
		const ImVec2 movedDrawn = editor.NodeAt("Locomotion");

		// Inside the machine: the move is undone (the document puts the node back, at a new version), then the document is
		// reloaded as it is (a hot reload: a new version, the same content).
		editor.DoubleClick(movedDrawn);
		REQUIRE(editor.State.GetLocation() == AnimationGraphNavigation::Location { {}, "Locomotion" });
		editor.Edit("moveNodes", { { "positions", { { "Locomotion", { -400, 0 } } } } });
		editor.Frames(1);
		editor.Version++;
		editor.Frames(1);

		// Back at the root the node is where the document puts it, and stays there.
		editor.Click("AnimationGraph.Crumb.0");
		REQUIRE(editor.State.GetLocation() == AnimationGraphNavigation::Location {});
		CHECK_FALSE(editor.View.IsInteracting());
		CHECK(editor.RootNode("Locomotion").Position == glm::vec2(-400.0f, 0.0f));
		CHECK(editor.NodeAt("Locomotion").x == doctest::Approx(start.x));
		CHECK(editor.NodeAt("Locomotion").y == doctest::Approx(start.y));
		editor.ClickEmpty(canvas.GetCanvasMax());
		CHECK(editor.Edits.empty());
		CHECK(editor.RootNode("Locomotion").Position == glm::vec2(-400.0f, 0.0f));

		// Redone at the root: drawn where the drag had put it.
		editor.Edit("moveNodes", { { "positions", { { "Locomotion", { moved.x, moved.y } } } } });
		editor.Frames(2);
		CHECK(editor.NodeAt("Locomotion").x == doctest::Approx(movedDrawn.x));
		CHECK(editor.NodeAt("Locomotion").y == doctest::Approx(movedDrawn.y));
		CHECK(editor.Edits.empty());
	}

	TEST_CASE("The canvas lays its graph out once per document version, not every frame")
	{
		GraphEditorHarness editor(MakeMachineDocument());
		const uint64_t builds = editor.View.GetCanvas().GetLayoutBuildCount();
		editor.Frames(10);
		CHECK(editor.View.GetCanvas().GetLayoutBuildCount() == builds);
		editor.Edit("addNode", { { "type", "Test.Clock" } });
		editor.Frames(3);
		CHECK(editor.View.GetCanvas().GetLayoutBuildCount() == builds + 1);
	}

	TEST_CASE("Nodes that play an asset name it after their type, follow its renames without a new layout and shorten long names")
	{
		// The action audit's Move blend: every Clip node was titled "Clip".
		struct ActiveAssets
		{
			Ref<FakeAssetManager> Manager = CreateRef<FakeAssetManager>();
			ActiveAssets() { AssetManager::SetActive(Manager); }
			~ActiveAssets() { AssetManager::SetActive(nullptr); }
		} assets;
		const AssetHandle walk = assets.Manager->AddStored(0xC1A1, AssetType::AnimationClip, {}, "Walk");
		AnimationGraphData data = MakeDocument();
		Apply(data, "addNode", { { "type", "Test.Clock" }, { "id", "Clock" }, { "position", { 0, 0 } }, { "properties", { { "Clip", UUIDToJson(walk) } } } });
		Apply(data, "addNode", { { "type", "Test.Clock" }, { "id", "Named" }, { "name", "Steps" }, { "position", { 0, 200 } },
			{ "properties", { { "Clip", UUIDToJson(walk) } } } });
		Apply(data, "addNode", { { "type", "Test.Clock" }, { "id", "Empty" }, { "position", { 0, 400 } } });
		GraphEditorHarness editor(std::move(data));
		AnimationGraphCanvas& canvas = editor.View.GetCanvas();
		const std::string type = GetTestNodeRegistry().Find("Test.Clock")->DisplayName;
		REQUIRE(canvas.FindNodeTitleText("Clock") != nullptr);
		CHECK(*canvas.FindNodeTitleText("Clock") == type + " \xC2\xB7 Walk");
		// A name of its own says what the node is; without an asset there is nothing to add.
		CHECK(*canvas.FindNodeTitleText("Named") == "Steps");
		CHECK(*canvas.FindNodeTitleText("Empty") == type);

		const uint64_t builds = canvas.GetLayoutBuildCount();
		assets.Manager->Rename(walk, "Run");
		editor.Frames(2);
		CHECK(*canvas.FindNodeTitleText("Clock") == type + " \xC2\xB7 Run");
		CHECK(canvas.GetLayoutBuildCount() == builds);

		// A long name widens the node only so far, then is shortened with an ellipsis.
		assets.Manager->Rename(walk, std::string(120, 'W'));
		editor.Frames(2);
		const std::string& shortened = *canvas.FindNodeTitleText("Clock");
		CHECK(shortened.starts_with(type + " \xC2\xB7 W"));
		CHECK(shortened.ends_with("\xE2\x80\xA6"));
		CHECK(shortened.size() < 120);
	}

	TEST_CASE("Tidy lays a machine out in columns from its entry state in one edit, and transitions from any state go around the states")
	{
		// The action audit's knight: a machine built by commands in one row, with transitions from any state drawn straight
		// across the states between.
		AnimationGraphData data = MakeDocument();
		Apply(data, "addNode", { { "type", "Test.StateMachine" }, { "id", "Locomotion" } });
		float x = 200.0f;
		for (const char* name : { "Jump", "Air", "Land", "Hit", "Death" })
		{
			Apply(data, "addState", { { "machine", "Locomotion" }, { "name", name }, { "id", name }, { "position", { x, 0 } } });
			x += 200.0f;
		}
		for (const auto& [from, to] : { std::pair("State", "Jump"), std::pair("Jump", "Air"), std::pair("Air", "Land"), std::pair("Land", "State") })
			Apply(data, "addTransition", { { "machine", "Locomotion" }, { "from", from }, { "to", to } });
		for (const char* to : { "Land", "Hit", "Death" })
			Apply(data, "addTransition", { { "machine", "Locomotion" }, { "anyState", true }, { "to", to }, { "id", fmt::format("AnyTo{}", to) } });
		GraphEditorHarness editor(std::move(data));
		editor.State.SetLocation({ {}, "Locomotion" });
		editor.Frames(2);

		editor.Click("AnimationGraph.Tidy");
		editor.Frames(2);
		CHECK(editor.Edits == std::vector<std::string> { "layout" });
		auto at = [&editor](std::string_view id)
		{
			const std::vector<AnimationGraphState>& states = editor.Machine().States;
			const auto state = std::find_if(states.begin(), states.end(), [id](const AnimationGraphState& item) { return item.Id == id; });
			REQUIRE(state != states.end());
			return state->Position;
		};
		CHECK(at("Jump").x > at("State").x);
		CHECK(at("Air").x > at("Jump").x);
		CHECK(at("Land").x > at("Air").x);
		CHECK(at("Death").x == at("Hit").x);
		CHECK(at("Death").y > at("Hit").y);

		// No route from the "Any state" box passes through a state; each ends on its target's border. Death has Hit above it,
		// so its route comes down beside the column.
		const AnimationStateMachineCanvas& machine = editor.View.GetStateMachineCanvas();
		const char* ids[] = { "State", "Jump", "Air", "Land", "Hit", "Death" };
		for (const char* target : { "Land", "Hit", "Death" })
		{
			CAPTURE(target);
			const std::vector<ImVec2> path = machine.FindTransitionPath(fmt::format("AnyTo{}", target));
			REQUIRE(path.size() >= 2);
			for (const char* id : ids)
			{
				const std::optional<std::pair<ImVec2, ImVec2>> box = machine.FindStateBox(id);
				REQUIRE(box.has_value());
				const bool isTarget = std::string_view(id) == target;
				for (size_t corner = 1; corner < path.size(); corner++)
				{
					for (int step = 0; step <= 32; step++)
					{
						const float t = static_cast<float>(step) / 32.0f;
						const ImVec2 point(path[corner - 1].x + (path[corner].x - path[corner - 1].x) * t, path[corner - 1].y + (path[corner].y - path[corner - 1].y) * t);
						const bool inside = point.x > box->first.x + 1.0f && point.x < box->second.x - 1.0f && point.y > box->first.y + 1.0f
							&& point.y < box->second.y - 1.0f;
						CHECK_FALSE_MESSAGE(inside, "passes through ", id);
					}
				}
				if (isTarget)
				{
					const ImVec2 end = path.back();
					const bool onBorder = (std::abs(end.y - box->first.y) < 1.5f && end.x >= box->first.x && end.x <= box->second.x)
						|| (std::abs(end.x - box->first.x) < 1.5f && end.y >= box->first.y && end.y <= box->second.y);
					CHECK(onBorder);
				}
			}
		}
		CHECK(machine.FindTransitionPath("AnyToDeath").size() == 5);
		CHECK(machine.FindTransitionPath("AnyToHit").size() == 4);

		// The route is what the mouse hits: a click on Death's last leg selects that transition.
		const std::vector<ImVec2> death = machine.FindTransitionPath("AnyToDeath");
		editor.Click(ImVec2((death[3].x + death[4].x) * 0.5f, (death[3].y + death[4].y) * 0.5f));
		CHECK(editor.State.GetSelection() == std::vector<std::string> { "AnyToDeath" });
	}

	TEST_CASE("After Tidy no transition of the action audit's knight is drawn through a state, and none reads as one that does not exist")
	{
		// The knight's machine (the person review's grid): straight arrows along a row ran through the states between, and
		// Land -> Move through Air read as "Air -> Move".
		AnimationGraphData data = MakeDocument();
		Apply(data, "addNode", { { "type", "Test.StateMachine" }, { "id", "Locomotion" } });
		float x = 200.0f;
		for (const char* name : { "JumpStart", "Air", "Land", "Attack", "Hit", "Death" })
		{
			Apply(data, "addState", { { "machine", "Locomotion" }, { "name", name }, { "id", name }, { "position", { x, 0 } } });
			x += 200.0f;
		}
		std::vector<std::tuple<std::string, std::string, std::string>> transitions = { { "JumpStart", "Air", "" }, { "State", "Air", "" },
			{ "Air", "Land", "" }, { "Land", "State", "" }, { "State", "Attack", "" }, { "Attack", "State", "" }, { "Hit", "State", "" } };
		for (auto& [from, to, id] : transitions)
		{
			id = from + "To" + to;
			Apply(data, "addTransition", { { "machine", "Locomotion" }, { "from", from }, { "to", to }, { "id", id } });
		}
		for (const char* to : { "JumpStart", "Hit", "Death" })
		{
			Apply(data, "addTransition", { { "machine", "Locomotion" }, { "anyState", true }, { "to", to }, { "id", fmt::format("AnyTo{}", to) } });
			transitions.emplace_back(std::string(AnimationStateMachineCanvas::c_AnyState), to, fmt::format("AnyTo{}", to));
		}
		GraphEditorHarness editor(std::move(data));
		editor.State.SetLocation({ {}, "Locomotion" });
		editor.Frames(2);
		editor.Click("AnimationGraph.Tidy");
		editor.Frames(2);
		REQUIRE(editor.Edits == std::vector<std::string> { "layout" });

		const AnimationStateMachineCanvas& machine = editor.View.GetStateMachineCanvas();
		const std::string_view ids[] = { "State", "JumpStart", "Air", "Land", "Attack", "Hit", "Death", AnimationStateMachineCanvas::c_AnyState };
		size_t routed = 0;
		for (const auto& [from, to, id] : transitions)
		{
			CAPTURE(id);
			const std::vector<ImVec2> path = machine.FindTransitionPath(id);
			REQUIRE(path.size() >= 2);
			routed += path.size() > 2 && from != AnimationStateMachineCanvas::c_AnyState ? 1 : 0;
			for (const std::string_view state : ids)
			{
				if (state == from || state == to)
					continue;
				const std::optional<std::pair<ImVec2, ImVec2>> box = machine.FindStateBox(state);
				REQUIRE(box.has_value());
				for (size_t corner = 1; corner < path.size(); corner++)
				{
					for (int step = 0; step <= 64; step++)
					{
						const float t = static_cast<float>(step) / 64.0f;
						const ImVec2 point(path[corner - 1].x + (path[corner].x - path[corner - 1].x) * t, path[corner - 1].y + (path[corner].y - path[corner - 1].y) * t);
						const bool inside = point.x > box->first.x + 1.0f && point.x < box->second.x - 1.0f && point.y > box->first.y + 1.0f
							&& point.y < box->second.y - 1.0f;
						CHECK_FALSE_MESSAGE(inside, "passes through ", std::string(state));
					}
				}
			}
			// The arrow's head ends on its target's border.
			const std::optional<std::pair<ImVec2, ImVec2>> target = machine.FindStateBox(to);
			REQUIRE(target.has_value());
			const ImVec2 end = path.back();
			const bool onBorder = end.x >= target->first.x - 1.5f && end.x <= target->second.x + 1.5f && end.y >= target->first.y - 1.5f
				&& end.y <= target->second.y + 1.5f;
			CHECK(onBorder);
		}
		// Land -> State and Hit -> State go around the states between them; the others are straight.
		CHECK(routed == 2);
		CHECK(machine.FindTransitionPath("LandToState").size() > 2);
		CHECK(machine.FindTransitionPath("HitToState").size() > 2);
		// A routed transition is what the mouse hits along its route: a click on its middle leg selects it.
		const std::vector<ImVec2> land = machine.FindTransitionPath("LandToState");
		const size_t middle = land.size() / 2;
		editor.Click(ImVec2((land[middle - 1].x + land[middle].x) * 0.5f, (land[middle - 1].y + land[middle].y) * 0.5f));
		CHECK(editor.State.GetSelection() == std::vector<std::string> { "LandToState" });
	}

	TEST_CASE("Tidy in a state's graph lays its nodes out in columns left of the results in one edit")
	{
		AnimationGraphData data = MakeMachineDocument();
		for (const char* id : { "Blend", "A", "B" })
			Apply(data, "addNode", { { "type", std::string_view(id) == "Blend" ? "Test.Blend" : "Test.Clock" }, { "id", id }, { "graph", "Run" }, { "position", { 0, 0 } } });
		Apply(data, "connect", { { "from", "A" }, { "to", "Blend" }, { "pin", "Source0" } });
		Apply(data, "connect", { { "from", "B" }, { "to", "Blend" }, { "pin", "Source1" } });
		Apply(data, "connect", { { "from", "Blend" }, { "to", "$Result" }, { "pin", "Pose" } });
		GraphEditorHarness editor(std::move(data));
		editor.State.SetLocation({ "Run", {} });
		editor.Frames(2);
		editor.Click("AnimationGraph.Tidy");
		editor.Frames(2);
		CHECK(editor.Edits == std::vector<std::string> { "layout" });
		const std::optional<uint32_t> graph = AnimationGraphEdit::FindGraph(editor.Data, "Run");
		REQUIRE(graph.has_value());
		const AnimationFlowGraph& flow = editor.Data.Graphs[*graph];
		auto at = [&flow](std::string_view id)
		{
			const auto node = std::find_if(flow.Nodes.begin(), flow.Nodes.end(), [id](const AnimationGraphNode& item) { return item.Id == id; });
			REQUIRE(node != flow.Nodes.end());
			return node->Position;
		};
		CHECK(at("Blend").x < flow.ResultPosition.x);
		CHECK(at("A").x < at("Blend").x);
		CHECK(at("B").x == at("A").x);
		CHECK(at("B").y > at("A").y);
		// The view fits the tidied graph: every node and the result are drawn.
		CHECK(editor.View.GetCanvas().GetDrawnNodeCount() == flow.Nodes.size() + 1);
	}

	TEST_CASE("Ctrl+C and Ctrl+V copy the selection and paste it at the mouse with new ids, selected")
	{
		AnimationGraphData data = MakeDocument();
		Apply(data, "addNode", { { "type", "Test.Clock" }, { "id", "Clock" } });
		Apply(data, "addNode", { { "type", "Test.Offset" }, { "id", "Offset" }, { "position", { 260, 0 } } });
		Apply(data, "connect", { { "from", "Clock" }, { "to", "Offset" }, { "pin", "Input" } });
		GraphEditorHarness editor(std::move(data));
		editor.State.SetSelection({ "Clock", "Offset" });
		editor.Frames(2);
		const AnimationGraphCanvas& canvas = editor.View.GetCanvas();
		editor.Click(canvas.CanvasToScreen(glm::vec2(-300.0f, 300.0f))); // Focus (clears the selection: select again)
		editor.State.SetSelection({ "Clock", "Offset" });
		editor.Frames(2);
		editor.Harness.SetKey(ImGuiMod_Ctrl, true);
		editor.Harness.SetKey(ImGuiKey_C, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_C, false);
		editor.Frames(1);
		const ImVec2 target = canvas.CanvasToScreen(glm::vec2(0.0f, 400.0f));
		editor.Harness.MoveMouse(target);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_V, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_V, false);
		editor.Harness.SetKey(ImGuiMod_Ctrl, false);
		editor.Frames(3);
		CHECK(editor.Edits == std::vector<std::string> { "paste" });
		REQUIRE(editor.Data.Graphs[0].Nodes.size() == 4);
		REQUIRE(editor.Data.Graphs[0].Links.size() == 2);
		const std::vector<std::string>& selection = editor.State.GetSelection();
		REQUIRE(selection.size() == 2);
		for (const std::string& id : selection)
		{
			CHECK(id != "Clock");
			CHECK(id != "Offset");
			REQUIRE(editor.Data.FindNode(id) != nullptr);
			CHECK(editor.Data.FindNode(id)->Position.y >= 390.0f);
		}
	}

	TEST_CASE("Copying a node whose name is not valid UTF-8 puts replacement characters on the clipboard instead of throwing")
	{
		AnimationGraphData data = MakeDocument();
		Apply(data, "addNode", { { "type", "Test.Clock" }, { "id", "Clock" } });
		// A hand-edited document: the name's last byte starts no UTF-8 sequence.
		data.Graphs[0].Nodes[0].Name = std::string("Clock") + static_cast<char>(0xFF);
		GraphEditorHarness editor(std::move(data));
		editor.Frames(2);
		const AnimationGraphCanvas& canvas = editor.View.GetCanvas();
		editor.Click(canvas.CanvasToScreen(glm::vec2(-300.0f, 300.0f)));
		editor.State.SetSelection({ "Clock" });
		editor.Frames(2);
		editor.Harness.SetKey(ImGuiMod_Ctrl, true);
		editor.Harness.SetKey(ImGuiKey_C, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_C, false);
		editor.Harness.SetKey(ImGuiMod_Ctrl, false);
		editor.Frames(1);
		CHECK(editor.Harness.GetClipboard().find("Clock\xEF\xBF\xBD") != std::string::npos); // U+FFFD, the replacement character
	}

	TEST_CASE("The Parameters view adds, renames and retypes parameters through setParameters; preview values stay in the editor")
	{
		GraphEditorHarness editor(MakeDocument(), SideView::Parameters);
		CHECK(UI::ItemProbe::Find("AnimationGraph.Parameters.Empty").has_value());
		editor.Click("AnimationGraph.Parameters.Add");
		editor.Click("AnimationGraph.Parameters.Add.Float");
		CHECK(editor.Edits == std::vector<std::string> { "setParameters" });
		REQUIRE(editor.Data.Parameters.size() == 1);
		CHECK(editor.Data.Parameters[0].Name == "Parameter");
		CHECK(editor.Data.Parameters[0].Type == GraphParameterType::Float);

		editor.Type("AnimationGraph.Parameters.Parameter.Name", "Speed");
		REQUIRE(editor.Data.Parameters.size() == 1);
		CHECK(editor.Data.Parameters[0].Name == "Speed");
		CHECK(editor.Edits.size() == 2);

		// Dragging the preview value changes what the preview plays, never the document.
		REQUIRE(editor.State.FindPreviewValue("Speed") != nullptr);
		const uint64_t previewVersion = editor.State.GetPreviewVersion();
		const std::optional<UI::ItemProbe::Item> preview = UI::ItemProbe::Find("AnimationGraph.Parameters.Speed.Preview");
		REQUIRE(preview.has_value());
		editor.Drag(preview->GetCenter(), ImVec2(preview->GetCenter().x + 60.0f, preview->GetCenter().y));
		CHECK(editor.State.FindPreviewValue("Speed")->Float > 0.0f);
		CHECK(editor.State.GetPreviewVersion() > previewVersion);
		CHECK(editor.Edits.size() == 2);
		CHECK(editor.Data.Parameters[0].DefaultFloat == 0.0f);

		// The default is the document's: a drag is one edit when it ends.
		const std::optional<UI::ItemProbe::Item> value = UI::ItemProbe::Find("AnimationGraph.Parameters.Speed.Default");
		REQUIRE(value.has_value());
		editor.Drag(value->GetCenter(), ImVec2(value->GetCenter().x + 60.0f, value->GetCenter().y));
		CHECK(editor.Edits.size() == 3);
		CHECK(editor.Data.Parameters[0].DefaultFloat > 0.0f);
		// The preview value is the editor's: edits of the document keep it.
		CHECK(editor.State.FindPreviewValue("Speed")->Float > 0.0f);

		// A trigger's preview is set by a click, until the preview consumes it.
		editor.Click("AnimationGraph.Parameters.Add");
		editor.Click("AnimationGraph.Parameters.Add.Trigger");
		REQUIRE(editor.Data.Parameters.size() == 2);
		CHECK(editor.Data.Parameters[1].Type == GraphParameterType::Trigger);
		editor.Click("AnimationGraph.Parameters.Parameter.Preview");
		CHECK(editor.State.FindPreviewValue("Parameter")->Bool);

		editor.Click("AnimationGraph.Parameters.Parameter.Delete");
		REQUIRE(editor.Data.Parameters.size() == 1);
		CHECK(editor.State.FindPreviewValue("Parameter") == nullptr);
	}

	TEST_CASE("The Properties view edits the selected node from its descriptor, greys out inactive properties and commits a drag once")
	{
		AnimationGraphData data = MakeMachineDocument();
		Apply(data, "addNode", { { "type", "Test.Offset" }, { "id", "Offset" }, { "position", { 0, 300 } } });
		Apply(data, "addNode", { { "type", "Test.Blend" }, { "id", "Blend" }, { "position", { 0, 600 } } });
		GraphEditorHarness editor(std::move(data), SideView::Properties);
		CHECK(UI::ItemProbe::Find("AnimationGraph.Properties.Empty").has_value());

		editor.State.SetSelection({ "Offset" });
		editor.Frames(2);
		CHECK(IsEnabled("AnimationGraph.Properties.Offset.Distance.Label"));
		editor.Click("AnimationGraph.Properties.Offset.Enabled");
		CHECK(editor.Edits == std::vector<std::string> { "setNodeProperties" });
		CHECK_FALSE(std::get<bool>(editor.Data.FindNode("Offset")->Properties[0]));
		CHECK_FALSE(IsEnabled("AnimationGraph.Properties.Offset.Distance.Label"));
		CHECK(ProbeText("AnimationGraph.Properties.Offset.Distance.Inactive") == "Enabled is off");

		// A drag of Distance shows as it goes and is one edit when it ends.
		const std::optional<UI::ItemProbe::Item> distance = UI::ItemProbe::Find("AnimationGraph.Properties.Offset.Distance");
		REQUIRE(distance.has_value());
		editor.Drag(distance->GetCenter(), ImVec2(distance->GetCenter().x + 80.0f, distance->GetCenter().y));
		CHECK(editor.Edits.size() == 2);
		CHECK(std::get<float>(editor.Data.FindNode("Offset")->Properties[1]) > 0.0f);

		editor.Type("AnimationGraph.Properties.Offset.Name", "Shift");
		CHECK(editor.Data.FindNode("Offset")->Name == "Shift");

		// Dynamic inputs within the type's range.
		editor.State.SetSelection({ "Blend" });
		editor.Frames(2);
		CHECK_FALSE(IsEnabled("AnimationGraph.Properties.Blend.Inputs.Remove"));
		editor.Click("AnimationGraph.Properties.Blend.Inputs.Add");
		CHECK(editor.Data.FindNode("Blend")->DynamicInputs == 3);

		// A transition: its ends and its machine's transition properties (selected where it is drawn: the selection is the shown graph's).
		editor.State.SetLocation({ {}, "Locomotion" });
		editor.State.SetSelection({ "StateToRun" });
		editor.Frames(2);
		CHECK(IsEnabled("AnimationGraph.Properties.StateToRun.Duration.Label"));
		editor.Click("AnimationGraph.Properties.StateToRun.Blend");
		CHECK_FALSE(std::get<bool>(editor.Machine().Transitions[0].Properties[0]));
		CHECK(ProbeText("AnimationGraph.Properties.StateToRun.Duration.Inactive") == "Blend is off");
		CHECK(editor.Edits.back() == "setTransition");

		// A state: its name and the entry state.
		editor.State.SetSelection({ "Run" });
		editor.Frames(2);
		editor.Click("AnimationGraph.Properties.Run.Entry");
		CHECK(editor.Machine().EntryState == "Run");
		CHECK(editor.Edits.back() == "setEntryState");
	}

	TEST_CASE("The Validation view lists the issues and a click shows the item in its graph")
	{
		AnimationGraphData data = MakeMachineDocument();
		Apply(data, "addNode", { { "type", "Test.Clock" }, { "id", "RunClock" }, { "graph", "Run" } });
		GraphEditorHarness editor(std::move(data), SideView::Validation);
		const std::vector<AnimationGraphIssue>& issues = editor.Validation.GetIssues();
		REQUIRE_FALSE(issues.empty());
		CHECK(ProbeText("AnimationGraph.Validation.Summary").rfind("0 ", 0) != 0); // Errors: the results are not linked
		const auto clock = std::find_if(issues.begin(), issues.end(), [](const AnimationGraphIssue& issue) { return issue.Target && issue.Target->Item == "RunClock"; });
		REQUIRE(clock != issues.end());
		editor.Click(fmt::format("AnimationGraph.Issue.{}", clock - issues.begin()));
		CHECK(editor.State.GetLocation() == AnimationGraphNavigation::Location { "Run", {} });
		CHECK(editor.State.GetSelection() == std::vector<std::string> { "RunClock" });
		CHECK(editor.View.GetCanvas().GetSelection() == std::vector<std::string> { "RunClock" });

		// Fixed, the list follows the document.
		editor.Edit("connect", { { "from", "Locomotion" }, { "to", "$Result" }, { "pin", "Pose" } });
		editor.Edit("connect", { { "from", "RunClock" }, { "to", "$Result" }, { "pin", "Pose" } });
		editor.Frames(2);
		const std::vector<AnimationGraphIssue>& after = editor.Validation.GetIssues();
		CHECK(std::none_of(after.begin(), after.end(), [](const AnimationGraphIssue& issue) { return issue.Target && issue.Target->Item == "RunClock"; }));
	}

	TEST_CASE("The Bone Masks view edits weights per joint, feathers along the chain and colors the joints")
	{
		GraphEditorHarness editor(MakeDocument(), SideView::BoneMasks);
		editor.MaskSkeleton = CreateArmSkeleton();
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("AnimationGraph.BoneMasks.Empty").has_value());
		editor.Click("AnimationGraph.BoneMasks.Add");
		REQUIRE(editor.Data.BoneMasks.size() == 1);
		CHECK(editor.Data.BoneMasks[0].Name == "Mask");
		CHECK(ProbeText("AnimationGraph.BoneMasks.Mask") == "Mask");
		CHECK(ProbeText("AnimationGraph.BoneMasks.Joint.Elbow") == "0.000");

		editor.Edit("setBoneMask", { { "name", "Mask" }, { "mask", { { "Default", 0.0 }, { "Weights", { { { "Joint", "Shoulder" }, { "Weight", 1.0 } },
			{ { "Joint", "Wrist" }, { "Weight", 0.0 } } } } } } });
		editor.Frames(2);
		CHECK(ProbeText("AnimationGraph.BoneMasks.Joint.Shoulder") == "1.000");
		editor.Click("AnimationGraph.BoneMasks.Joint.Elbow.Feather");
		CHECK(editor.Edits.back() == "setBoneMask");
		CHECK(ProbeText("AnimationGraph.BoneMasks.Joint.Elbow") == "0.500");
		CHECK(UI::ItemProbe::Find("AnimationGraph.BoneMasks.Joint.Elbow")->Color == UI::ToColorU32(AnimationBoneMaskView::GetWeightColor(0.5f)));
		const AnimationBoneMaskOverlay& overlay = editor.State.GetBoneMaskOverlay();
		CHECK(overlay.Enabled);
		CHECK(overlay.Mask == "Mask");
		CHECK(overlay.Weights.at("Elbow") == doctest::Approx(0.5f));

		// Back to the mask's default.
		editor.Click("AnimationGraph.BoneMasks.Joint.Shoulder.Reset");
		CHECK(ProbeText("AnimationGraph.BoneMasks.Joint.Shoulder") == "0.000");
		CHECK(overlay.Weights.at("Shoulder") == doctest::Approx(0.0f));

		editor.Click("AnimationGraph.BoneMasks.Delete");
		CHECK(editor.Data.BoneMasks.empty());
		CHECK_FALSE(editor.State.GetBoneMaskOverlay().Enabled);
	}

	TEST_CASE("The graph editor's panels share one state, open from the graph panel and edit through the commands")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorAnimationGraphPanels"));
		REQUIRE(editor.Context().SetInspectedAsset(c_ArmGraph));
		editor.Layer->GetPanels().Focus(EditorPanels::c_AnimationGraph);
		AnimationGraphPanel* panel = editor.Layer->GetPanels().Get<AnimationGraphPanel>(EditorPanels::c_AnimationGraph);
		REQUIRE(panel != nullptr);
		REQUIRE(editor.FramesUntil([&]() { return panel->GetCanvas().FindNodeTitle("Rest").has_value(); }));
		// The panel was just brought forward: let it settle before clicking its toolbar, as the canvas test does (a click in
		// the frames right after the feature graph's nodes first showed was lost).
		editor.Frames(3);

		const std::string show = fmt::format("AnimationGraph.Show.{}", AnimationGraphPanels::c_Parameters);
		REQUIRE(UI::ItemProbe::Find(show).has_value());
		editor.ClickAt(UI::ItemProbe::Find(show)->GetCenter());
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find("AnimationGraph.Parameters.Add").has_value(); }));
		CHECK(editor.Layer->GetPanels().IsOpen(AnimationGraphPanels::c_Parameters));
		// The panel takes its dock's width after its first frame, and the preview's note above the button wraps at it.
		editor.Frames(3);

		const size_t history = editor.Context().GetUndoStack().GetHistory().size();
		const size_t parameters = AssetManager::GetAsset<AnimationController>(c_ArmGraph)->GetGraphData()->Parameters.size();
		editor.ClickAt(UI::ItemProbe::Find("AnimationGraph.Parameters.Add")->GetCenter());
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Parameters.Add.Bool").has_value());
		editor.ClickAt(UI::ItemProbe::Find("AnimationGraph.Parameters.Add.Bool")->GetCenter());
		editor.Frames(2);
		CHECK(AssetManager::GetAsset<AnimationController>(c_ArmGraph)->GetGraphData()->Parameters.size() == parameters + 1);
		CHECK(editor.Context().GetUndoStack().GetHistory().size() == history + 1);

		// The Properties panel shows what the graph panel selected.
		panel->GetState().SetSelection({ "Rest" });
		editor.Layer->GetPanels().Focus(AnimationGraphPanels::c_Properties);
		CHECK(editor.FramesUntil([&]() { return UI::ItemProbe::Find("AnimationGraph.Properties.Rest.Name").has_value(); }));
		editor.Layer->GetPanels().Focus(AnimationGraphPanels::c_Validation);
		CHECK(editor.FramesUntil([&]() { return UI::ItemProbe::Find("AnimationGraph.Validation.Summary").has_value(); }));
		editor.Layer->GetPanels().Focus(AnimationGraphPanels::c_BoneMasks);
		CHECK(editor.FramesUntil([&]() { return UI::ItemProbe::Find("AnimationGraph.BoneMasks.Add").has_value(); }));
	}

	TEST_CASE("The Scene view colors the selected animator's joints by the bone mask the Bone Masks panel shows")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorAnimationGraphBoneMask"));
		editor.Run("scene.open", { { "scene", "Scenes/Feature.stscene" } });
		REQUIRE(editor.FramesUntil([&]() { return !editor.Context().IsSceneLoading(); }));
		LoadAllAssets(*editor.Context().GetAssetManager());
		const std::string rig = editor.Run("entity.find", { { "name", "Arm Rig" } })["entities"][0].get<std::string>();
		editor.Run("selection.set", { { "entities", { rig } } });
		// A preview's pose (edit mode otherwise shows the edit pose: AnimationSkeletonUITests).
		editor.RunToCompletion("animation.preview", { { "entity", rig }, { "state", "Wave" }, { "time", 0.5 } });
		editor.Run("animgraph.setBoneMask", { { "controller", UUIDToJson(c_ArmGraph) }, { "name", "Upper" }, { "mask", { { "Default", 1.0 } } } });
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.BoneMask").has_value());

		REQUIRE(editor.Context().SetInspectedAsset(c_ArmGraph));
		editor.Layer->GetPanels().Focus(AnimationGraphPanels::c_BoneMasks);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.BoneMasks.Mask").has_value(); }));
		// The controller has a mask of its own, shown first: choose Upper (as the panel's combo does).
		AnimationGraphPanel* graph = editor.Layer->GetPanels().Get<AnimationGraphPanel>(EditorPanels::c_AnimationGraph);
		REQUIRE(graph != nullptr);
		graph->GetState().SetBoneMask("Upper");
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.BoneMasks.Mask").has_value()
			&& UI::ItemProbe::Find("AnimationGraph.BoneMasks.Mask")->Text == "Upper"; }));
		// The Scene view draws before the panel: it shows the mask the frame after the panel chose it.
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Viewport.BoneMask").has_value()
			&& UI::ItemProbe::Find("Viewport.BoneMask")->Text.starts_with("Upper "); }));
		const UI::ItemProbe::Item joints = *UI::ItemProbe::Find("Viewport.BoneMask");
		CHECK(joints.Color == UI::ToColorU32(AnimationBoneMaskView::GetWeightColor(1.0f)));

		// Hidden, the panel shows no mask: the view draws none.
		editor.Layer->GetPanels().SetOpen(AnimationGraphPanels::c_BoneMasks, false);
		editor.Frames(3);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.BoneMask").has_value());
	}

	TEST_CASE("Panels asked for in one frame each come to the front of their dock node, whichever takes the keyboard focus")
	{
		// The feature capture's editor.showPanel commands run in one frame: the graph (beside the Scene view), its validation
		// log (with the Console), its parameters and bone masks (with the Hierarchy) and its properties (with the Inspector).
		// One window takes the keyboard focus, and ImGui brings a dock node's tab forward by that focus: the graph's tab must
		// still come forward in its own node.
		HarnessEditor editor({ ImVec2(1280.0f, 720.0f), 1.0f }, WithFeatureProject("EditorAnimationGraphFocus"));
		editor.Run("scene.open", { { "scene", "Scenes/Feature.stscene" } });
		EditorPanelRegistry& panels = editor.Layer->GetPanels();
		panels.Focus(EditorPanels::c_Inspector);
		editor.Frames(10);
		editor.Run("selection.set", { { "asset", UUIDToJson(c_ArmGraph) } });
		for (const char* id : { AnimationGraphPanels::c_Parameters, AnimationGraphPanels::c_Validation, AnimationGraphPanels::c_BoneMasks,
			AnimationGraphPanels::c_Properties, EditorPanels::c_AnimationGraph })
			panels.Focus(id);
		editor.Frames(10);
		ImGuiWindow* graph = editor.FindPanelWindow(EditorPanels::c_AnimationGraph);
		ImGuiWindow* validation = editor.FindPanelWindow(AnimationGraphPanels::c_Validation);
		REQUIRE(graph);
		REQUIRE(validation);
		CHECK(graph->DockTabIsVisible);
		CHECK(validation->DockTabIsVisible);
		CHECK(panels.GetShownWindowRect(EditorPanels::c_AnimationGraph).has_value());
		// The properties show beside the Inspector, and one of the parameters and the bone masks, which share the Hierarchy's node.
		ImGuiWindow* properties = editor.FindPanelWindow(AnimationGraphPanels::c_Properties);
		ImGuiWindow* parameters = editor.FindPanelWindow(AnimationGraphPanels::c_Parameters);
		ImGuiWindow* boneMasks = editor.FindPanelWindow(AnimationGraphPanels::c_BoneMasks);
		REQUIRE(properties);
		REQUIRE(parameters);
		REQUIRE(boneMasks);
		CHECK(properties->DockTabIsVisible);
		REQUIRE(parameters->DockNode);
		CHECK(parameters->DockNode == boneMasks->DockNode);
		CHECK(static_cast<bool>(parameters->DockTabIsVisible) != static_cast<bool>(boneMasks->DockTabIsVisible));
	}

	TEST_CASE("The Parameters view renames a parameter with the properties naming it and asks before deleting one in use")
	{
		AnimationGraphData data = MakeDocument({ { { "Name", "Speed" }, { "Type", "Float" } }, { { "Name", "Weight" }, { "Type", "Float" } } });
		Apply(data, "addNode", { { "type", "Test.Parameter" }, { "id", "Param" }, { "properties", { { "Parameter", "Speed" } } } });
		GraphEditorHarness editor(std::move(data), SideView::Parameters);

		// A rename is one setParameters that renames Param's property too.
		editor.Type("AnimationGraph.Parameters.Speed.Name", "Pace");
		CHECK(editor.Edits == std::vector<std::string> { "setParameters" });
		REQUIRE(editor.Data.Parameters.size() == 2);
		CHECK(editor.Data.Parameters[0].Name == "Pace");
		CHECK(std::get<std::string>(editor.Data.FindNode("Param")->Properties[0]) == "Pace");

		// Nothing names Weight: it goes at once.
		editor.Click("AnimationGraph.Parameters.Weight.Delete");
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Parameters.DeleteUsed.Confirm").has_value());
		REQUIRE(editor.Data.Parameters.size() == 1);

		// Param needs Pace: the question lists it and cannot clear it; Keep closes it without an edit.
		const size_t edits = editor.Edits.size();
		editor.Click("AnimationGraph.Parameters.Pace.Delete");
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Parameters.DeleteUsed.Confirm").has_value());
		CHECK_FALSE(IsEnabled("AnimationGraph.Parameters.DeleteUsed.Confirm"));
		editor.Click("AnimationGraph.Parameters.DeleteUsed.Cancel");
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Parameters.DeleteUsed.Confirm").has_value());
		CHECK(editor.Edits.size() == edits);
		CHECK(editor.Data.Parameters.size() == 1);
	}

	TEST_CASE("The Bone Masks view renames a mask with the properties naming it and deletes one in use after asking")
	{
		AnimationGraphData data = MakeDocument();
		Apply(data, "setBoneMask", { { "name", "Upper" }, { "mask", { { "Default", 1.0 } } } });
		Apply(data, "addNode", { { "type", "Test.Layers" }, { "id", "Layers" }, { "properties", { { "Mask", "Upper" } } } });
		GraphEditorHarness editor(std::move(data), SideView::BoneMasks);
		editor.MaskSkeleton = CreateArmSkeleton();
		editor.Frames(2);
		CHECK(ProbeText("AnimationGraph.BoneMasks.Mask") == "Upper");

		editor.Type("AnimationGraph.BoneMasks.Name", "Arms");
		CHECK(editor.Edits == std::vector<std::string> { "renameBoneMask" });
		REQUIRE(editor.Data.BoneMasks.size() == 1);
		CHECK(editor.Data.BoneMasks[0].Name == "Arms");
		CHECK(std::get<std::string>(editor.Data.FindNode("Layers")->Properties[0]) == "Arms");
		CHECK(ProbeText("AnimationGraph.BoneMasks.Mask") == "Arms");

		// Layers names it (its mask may be empty): Delete asks, and the confirmation clears the property in the same edit.
		editor.Click("AnimationGraph.BoneMasks.Delete");
		CHECK(editor.Data.BoneMasks.size() == 1);
		REQUIRE(IsEnabled("AnimationGraph.BoneMasks.DeleteUsed.Confirm"));
		editor.Click("AnimationGraph.BoneMasks.DeleteUsed.Confirm");
		CHECK(editor.Edits == std::vector<std::string> { "renameBoneMask", "setBoneMask" });
		CHECK(editor.Data.BoneMasks.empty());
		CHECK(std::get<std::string>(editor.Data.FindNode("Layers")->Properties[0]).empty());
	}

	TEST_CASE("The Bone Masks view rebuilds its joint rows for a new skeleton, also one allocated where the old one was")
	{
		AnimationGraphData data = MakeDocument();
		Apply(data, "setBoneMask", { { "name", "Mask" }, { "mask", { { "Default", 0.0 } } } });
		GraphEditorHarness editor(std::move(data), SideView::BoneMasks);
		editor.MaskSkeleton = CreateArmSkeleton();
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("AnimationGraph.BoneMasks.Joint.Elbow").has_value());

		// The old skeleton goes first, so the new one may well take its address: the rows follow the skeleton, not the address.
		editor.MaskSkeleton.reset();
		std::vector<JointPose> rest(2);
		std::string error;
		editor.MaskSkeleton = Skeleton::Create({ "Hip", "Knee" }, { c_NoJoint, 0 }, rest, c_NoJoint, &error);
		REQUIRE_MESSAGE(editor.MaskSkeleton, error);
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("AnimationGraph.BoneMasks.Joint.Knee").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.BoneMasks.Joint.Elbow").has_value());
	}

	TEST_CASE("A state's menu follows its state across edits that reorder the machine and closes when the state goes")
	{
		GraphEditorHarness editor(MakeMachineDocument());
		editor.Edit("addState", { { "machine", "Locomotion" }, { "name", "Walk" }, { "id", "Walk" }, { "position", { 0, 300 } } });
		editor.State.SetLocation({ {}, "Locomotion" });
		editor.Frames(2);
		editor.Click(editor.StateAt("Walk"), ImGuiMouseButton_Right);
		CHECK(ProbeText("AnimationGraph.StateMenu.Header") == "Walk");

		// Another client removes the state before it: the menu still belongs to Walk.
		editor.Edit("removeNodes", { { "nodes", { "Run" } } });
		editor.Frames(2);
		CHECK(ProbeText("AnimationGraph.StateMenu.Header") == "Walk");
		editor.Edit("removeNodes", { { "nodes", { "Walk" } } });
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.StateMenu.Header").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.StateMenu.Delete").has_value());
	}

	TEST_CASE("The Properties view edits a selected comment's text and size through setComment")
	{
		AnimationGraphData data = MakeDocument();
		Apply(data, "addComment", { { "text", "Locomotion" }, { "position", { 0, 0 } } });
		GraphEditorHarness editor(std::move(data), SideView::Properties);
		editor.State.SetSelection({ "Comment" });
		editor.Frames(2);

		// A multiline field: Enter starts a line, leaving the field is one edit.
		editor.Click("AnimationGraph.Properties.Comment.Text");
		editor.Harness.SetKey(ImGuiMod_Ctrl, true);
		editor.Harness.SetKey(ImGuiKey_A, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_A, false);
		editor.Harness.SetKey(ImGuiMod_Ctrl, false);
		editor.Frames(1);
		editor.Harness.TypeText("Upper body");
		editor.Harness.SetKey(ImGuiKey_Enter, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, false);
		editor.Harness.TypeText("Waves");
		editor.Frames(2);
		CHECK(editor.Edits.empty());
		const ImVec2 display = ImGui::GetIO().DisplaySize;
		editor.Click(ImVec2(display.x - 20.0f, display.y - 20.0f));
		CHECK(editor.Edits == std::vector<std::string> { "setComment" });
		REQUIRE(editor.Data.Graphs[0].Comments.size() == 1);
		CHECK(editor.Data.Graphs[0].Comments[0].Text == "Upper body\nWaves");

		// The width's drag is one edit when it ends.
		const std::optional<UI::ItemProbe::Item> width = UI::ItemProbe::Find("AnimationGraph.Properties.Comment.Size.X.Value");
		REQUIRE(width.has_value());
		editor.Drag(width->GetCenter(), ImVec2(width->GetCenter().x + 60.0f, width->GetCenter().y));
		CHECK(editor.Edits == std::vector<std::string> { "setComment", "setComment" });
		CHECK(editor.Data.Graphs[0].Comments[0].Size.x > 240.0f);
		CHECK(editor.Data.Graphs[0].Comments[0].Size.y == 120.0f);
	}

	TEST_CASE("The Properties view picks a joint of the skeleton through a searchable list, and takes a typed name it lacks")
	{
		AnimationGraphData data = MakeDocument();
		Apply(data, "addNode", { { "type", "Test.Offset" }, { "id", "Offset" } });
		GraphEditorHarness editor(std::move(data), SideView::Properties);
		editor.State.SetSelection({ "Offset" });
		editor.Frames(2);
		// No skeleton: the joint is typed.
		editor.Type("AnimationGraph.Properties.Offset.Joint", "Hand");
		CHECK(std::get<std::string>(editor.Data.FindNode("Offset")->Properties[2]) == "Hand");
		CHECK(editor.Edits == std::vector<std::string> { "setNodeProperties" });

		editor.PropertiesSkeleton = CreateArmSkeleton();
		editor.Frames(2);
		CHECK(ProbeText("AnimationGraph.Properties.Offset.Joint") == "Hand");
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Properties.Offset.Joint.Item.Elbow").has_value());
		editor.Click("AnimationGraph.Properties.Offset.Joint");
		// Every joint, and the search field has the keyboard: typing narrows the list.
		CHECK(UI::ItemProbe::Find("AnimationGraph.Properties.Offset.Joint.Item.Shoulder").has_value());
		CHECK(UI::ItemProbe::Find("AnimationGraph.Properties.Offset.Joint.Item.Wrist").has_value());
		editor.Harness.TypeText("elb");
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("AnimationGraph.Properties.Offset.Joint.Item.Elbow").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Properties.Offset.Joint.Item.Shoulder").has_value());
		CHECK(UI::ItemProbe::Find("AnimationGraph.Properties.Offset.Joint.Use").has_value());
		editor.Click("AnimationGraph.Properties.Offset.Joint.Item.Elbow");
		CHECK(std::get<std::string>(editor.Data.FindNode("Offset")->Properties[2]) == "Elbow");
		CHECK(editor.Edits.size() == 2);
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Properties.Offset.Joint.Item.Elbow").has_value());

		// A name the skeleton lacks (another skeleton's joint) is used as typed; picking the shown joint again is no edit.
		editor.Click("AnimationGraph.Properties.Offset.Joint");
		editor.Harness.TypeText("Toe");
		editor.Frames(2);
		editor.Click("AnimationGraph.Properties.Offset.Joint.Use");
		CHECK(std::get<std::string>(editor.Data.FindNode("Offset")->Properties[2]) == "Toe");
		CHECK(editor.Edits.size() == 3);
		editor.Click("AnimationGraph.Properties.Offset.Joint");
		editor.Click("AnimationGraph.Properties.Offset.Joint.Item.Wrist");
		editor.Click("AnimationGraph.Properties.Offset.Joint");
		editor.Click("AnimationGraph.Properties.Offset.Joint.Item.Wrist");
		CHECK(editor.Edits.size() == 4);
		CHECK(std::get<std::string>(editor.Data.FindNode("Offset")->Properties[2]) == "Wrist");
		// The property may be empty: None clears it.
		editor.Click("AnimationGraph.Properties.Offset.Joint");
		editor.Click("AnimationGraph.Properties.Offset.Joint.None");
		CHECK(editor.Edits.size() == 5);
		CHECK(std::get<std::string>(editor.Data.FindNode("Offset")->Properties[2]).empty());
		CHECK(ProbeText("AnimationGraph.Properties.Offset.Joint") == "None");
	}

	TEST_CASE("A parameter's name typed and left for another row's field is still renamed")
	{
		GraphEditorHarness editor(MakeDocument({ { { "Name", "Speed" }, { "Type", "Float" } }, { { "Name", "Weight" }, { "Type", "Float" } } }),
			SideView::Parameters);
		editor.Click("AnimationGraph.Parameters.Weight.Name");
		editor.Harness.SetKey(ImGuiMod_Ctrl, true);
		editor.Harness.SetKey(ImGuiKey_A, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_A, false);
		editor.Harness.SetKey(ImGuiMod_Ctrl, false);
		editor.Frames(1);
		editor.Harness.TypeText("Blend");
		editor.Frames(1);
		CHECK(editor.Edits.empty());
		// The row above is drawn first: its field takes the keyboard before Weight's ends its edit.
		editor.Click("AnimationGraph.Parameters.Speed.Name");
		CHECK(editor.Edits == std::vector<std::string> { "setParameters" });
		REQUIRE(editor.Data.Parameters.size() == 2);
		CHECK(editor.Data.Parameters[1].Name == "Blend");
		CHECK(editor.Data.Parameters[0].Name == "Speed");
	}

	TEST_CASE("A node's name being typed is dropped when another node is selected, never given to it")
	{
		AnimationGraphData data = MakeDocument();
		Apply(data, "addNode", { { "type", "Test.Offset" }, { "id", "Offset" } });
		Apply(data, "addNode", { { "type", "Test.Clock" }, { "id", "Clock" }, { "position", { 0, 300 } } });
		GraphEditorHarness editor(std::move(data), SideView::Properties);
		editor.State.SetSelection({ "Offset" });
		editor.Frames(2);
		editor.Click("AnimationGraph.Properties.Offset.Name");
		editor.Harness.TypeText("Shift");
		editor.Frames(1);
		CHECK(ImGui::GetIO().WantTextInput);

		// Another client (the graph) selects Clock: its field is another field, and the keyboard is let go.
		editor.State.SetSelection({ "Clock" });
		editor.Frames(3);
		CHECK_FALSE(ImGui::GetIO().WantTextInput);
		editor.Harness.SetKey(ImGuiKey_Enter, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, false);
		editor.Frames(2);
		CHECK(editor.Edits.empty());
		CHECK(editor.Data.FindNode("Clock")->Name.find("Shift") == std::string::npos);
		CHECK(editor.Data.FindNode("Offset")->Name.find("Shift") == std::string::npos);

		// Back on Offset, its field shows its name, not what was typed.
		editor.State.SetSelection({ "Offset" });
		editor.Frames(2);
		editor.Click("AnimationGraph.Properties.Offset.Name");
		editor.Harness.SetKey(ImGuiKey_Enter, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, false);
		editor.Frames(2);
		CHECK(editor.Edits.empty());
	}

	TEST_CASE("The Bone Masks view says what the Scene view shows the mask on")
	{
		AnimationGraphData data = MakeDocument();
		Apply(data, "setBoneMask", { { "name", "Mask" }, { "mask", { { "Default", 0.0 } } } });
		GraphEditorHarness editor(std::move(data), SideView::BoneMasks);
		editor.MaskSkeleton = CreateArmSkeleton();
		editor.MaskPose = AnimationBoneMaskPose::None;
		editor.Frames(2);
		CHECK(ProbeText("AnimationGraph.BoneMasks.ViewportHint") == "Select an animator to see the mask");

		// An animator that stands still while the scene is edited: one short line, the joints keep the panel.
		editor.MaskPose = AnimationBoneMaskPose::Still;
		editor.Frames(2);
		const std::string still = ProbeText("AnimationGraph.BoneMasks.ViewportHint");
		CHECK(still.find("play or preview") != std::string::npos);
		const std::optional<UI::ItemProbe::Item> hint = UI::ItemProbe::Find("AnimationGraph.BoneMasks.ViewportHint");
		CHECK(hint->Max.y - hint->Min.y <= ImGui::GetTextLineHeightWithSpacing());

		// No skeleton chosen: the field names the one the joints come from, the selected animator's (dimmed; this one has no
		// asset name), never "None".
		CHECK(ProbeText("AnimationGraph.BoneMasks.Skeleton") == "Selected animator's");
		editor.State.SetMaskSkeleton(UUID(0xF7A00000000000FFull));
		editor.Frames(2);
		CHECK(ProbeText("AnimationGraph.BoneMasks.Skeleton") != "Selected animator's");
		editor.State.SetMaskSkeleton(UUID::Null());

		// Moving: the Scene view shows what is wanted, nothing to say.
		editor.MaskPose = AnimationBoneMaskPose::Moving;
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.BoneMasks.ViewportHint").has_value());
	}

	TEST_CASE("The Bone Masks view keeps deep joints' names and its Viewport toggle in view in a narrow panel")
	{
		// A chain twelve joints deep with long names, as a character's fingers are.
		std::vector<std::string> names;
		std::vector<JointIndex> parents;
		for (uint32_t joint = 0; joint < 12; joint++)
		{
			names.push_back(fmt::format("LongJointName{}", joint));
			parents.push_back(joint == 0 ? c_NoJoint : JointIndex(joint - 1));
		}
		std::string error;
		Ref<Skeleton> skeleton = Skeleton::Create(names, parents, std::vector<JointPose>(names.size()), c_NoJoint, &error);
		REQUIRE_MESSAGE(skeleton, error);
		AnimationGraphData data = MakeDocument();
		Apply(data, "setBoneMask", { { "name", "Mask" }, { "mask", { { "Default", 0.0 } } } });
		GraphEditorHarness editor(std::move(data), SideView::BoneMasks);
		editor.SideWidth = 16.0f * ImGui::GetFontSize(); // Docked beside the Hierarchy
		editor.MaskSkeleton = skeleton;
		editor.Frames(3);

		const float right = ImGui::GetIO().DisplaySize.x;
		for (const std::string& name : names)
		{
			CAPTURE(name);
			const std::string key = fmt::format("AnimationGraph.BoneMasks.Joint.{}", name);
			const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find(key);
			const std::optional<UI::ItemProbe::Item> weight = UI::ItemProbe::Find(key + ".Weight");
			REQUIRE(label.has_value());
			REQUIRE(weight.has_value());
			// Room for at least ten characters of the name before the weight.
			CHECK(label->Min.x + ImGui::CalcTextSize("LongJointN").x <= weight->Min.x);
			CHECK(weight->Max.x <= right);
		}
		const std::optional<UI::ItemProbe::Item> toggle = UI::ItemProbe::Find("AnimationGraph.BoneMasks.ShowInViewport");
		REQUIRE(toggle.has_value());
		CHECK(toggle->Max.x <= right);
		CHECK(UI::ItemProbe::Find("AnimationGraph.BoneMasks.Add")->Max.x <= right);
		CHECK(UI::ItemProbe::Find("AnimationGraph.BoneMasks.Delete")->Max.x <= right);
		// It still turns the Scene view's colors off.
		editor.Click("AnimationGraph.BoneMasks.ShowInViewport");
		CHECK_FALSE(editor.State.GetBoneMaskOverlay().Enabled);
	}

	TEST_CASE("Enter in a joint picker's search picks the name typed, else the only match, else the text as typed")
	{
		AnimationGraphData data = MakeDocument();
		Apply(data, "addNode", { { "type", "Test.Offset" }, { "id", "Offset" } });
		GraphEditorHarness editor(std::move(data), SideView::Properties);
		editor.State.SetSelection({ "Offset" });
		Ref<Skeleton> skeleton = CreateArmSkeleton();
		editor.PropertiesSkeleton = skeleton;
		editor.Frames(2);
		auto pickByEnter = [&editor](std::string_view text)
		{
			editor.Click("AnimationGraph.Properties.Offset.Joint");
			editor.Harness.TypeText(text);
			editor.Frames(2);
			editor.Harness.SetKey(ImGuiKey_Enter, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_Enter, false);
			editor.Frames(2);
			// The list closed.
			CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Properties.Offset.Joint.Search").has_value());
			return std::get<std::string>(editor.Data.FindNode("Offset")->Properties[2]);
		};
		CHECK(pickByEnter("wrist") == "Wrist"); // The name, case ignored
		CHECK(pickByEnter("lbo") == "Elbow");   // The only match
		CHECK(pickByEnter("Toe") == "Toe");     // No match: as typed
		CHECK(editor.Edits.size() == 3);

		// The view keeps no skeleton between frames: once its owner lets go of it, it is gone.
		const WeakRef<Skeleton> weak = skeleton;
		skeleton.reset();
		editor.PropertiesSkeleton.reset();
		editor.Frames(1);
		CHECK(weak.expired());
	}

	TEST_CASE("Frame all fits the graph into the view again, from the bar's button and with F, in a flow graph and a state machine")
	{
		GraphEditorHarness editor(MakeMachineDocument());
		editor.Frames(2);
		AnimationGraphCanvas& canvas = editor.View.GetCanvas();
		const ImVec2 fitted = canvas.FindNodeTitle("Locomotion").value();
		const ImVec2 middle((canvas.GetCanvasMin().x + canvas.GetCanvasMax().x) * 0.5f, (canvas.GetCanvasMin().y + canvas.GetCanvasMax().y) * 0.5f);
		const ImVec2 panned(middle.x + 500.0f, middle.y + 250.0f);
		editor.Drag(middle, panned, ImGuiMouseButton_Right);
		REQUIRE(canvas.FindNodeTitle("Locomotion")->x > fitted.x + 400.0f);
		editor.Click("AnimationGraph.FrameAll");
		CHECK(canvas.FindNodeTitle("Locomotion")->x == doctest::Approx(fitted.x));
		CHECK(canvas.FindNodeTitle("Locomotion")->y == doctest::Approx(fitted.y));

		// F, with the canvas focused (a click on empty canvas).
		editor.Drag(middle, panned, ImGuiMouseButton_Right);
		editor.Click(ImVec2(canvas.GetCanvasMin().x + 10.0f, canvas.GetCanvasMax().y - 10.0f));
		REQUIRE(canvas.FindNodeTitle("Locomotion")->x > fitted.x + 400.0f);
		editor.Harness.SetKey(ImGuiKey_F, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_F, false);
		editor.Frames(2);
		CHECK(canvas.FindNodeTitle("Locomotion")->x == doctest::Approx(fitted.x));

		// The machine's states.
		editor.State.SetLocation({ {}, "Locomotion" });
		editor.Frames(3);
		const ImVec2 run = editor.StateAt("Run");
		AnimationStateMachineCanvas& machine = editor.View.GetStateMachineCanvas();
		const ImVec2 machineMiddle((machine.GetCanvasMin().x + machine.GetCanvasMax().x) * 0.5f, (machine.GetCanvasMin().y + machine.GetCanvasMax().y) * 0.5f);
		editor.Drag(machineMiddle, ImVec2(machineMiddle.x - 400.0f, machineMiddle.y + 200.0f), ImGuiMouseButton_Right);
		REQUIRE(editor.StateAt("Run").x < run.x - 300.0f);
		editor.Click("AnimationGraph.FrameAll");
		CHECK(editor.StateAt("Run").x == doctest::Approx(run.x));
		editor.Drag(machineMiddle, ImVec2(machineMiddle.x - 400.0f, machineMiddle.y + 200.0f), ImGuiMouseButton_Right);
		editor.Click(ImVec2(machine.GetCanvasMax().x - 10.0f, machine.GetCanvasMin().y + 10.0f));
		editor.Harness.SetKey(ImGuiKey_F, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_F, false);
		editor.Frames(2);
		CHECK(editor.StateAt("Run").x == doctest::Approx(run.x));
		CHECK(editor.Edits.empty());
	}
}
