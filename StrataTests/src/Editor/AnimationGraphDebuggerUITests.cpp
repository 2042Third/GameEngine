#include <doctest/doctest.h>

#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "EditorLayer.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#include "Editor/AnimationDebugger.h"
#include "Panels/AnimationGraphPanel.h"
#include "UI/AnimationGraphEditor.h"
#include "UI/AnimationStateMachineCanvas.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationSystem.h>
#include <Strata/Animation/Graph/AnimationGraphInstance.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <optional>
#include <string>
#include <string_view>

using namespace Strata;
using namespace Strata::Tests;

// The graph editor's debug mode and Debugger panel, driven with real input in a whole editor over the feature project.
namespace
{

	constexpr AssetHandle c_ArmGraph = UUID(0xF7A0000000000013ull);
	// A graph of one state machine: Wave until the trigger Swing, then Swing, Rest and Wave again.
	constexpr const char* c_ArmStates = "F7A00000000000A2";
	constexpr const char* c_GraphRig = "F7E0000000000093";

	std::string ProbeText(std::string_view key)
	{
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
		return item ? item->Text : std::string("<not drawn>");
	}

	bool StartsWith(const std::string& text, std::string_view prefix)
	{
		return text.rfind(prefix, 0) == 0;
	}

	// A parameter of the graph rig's in the running game.
	GraphParameterValue Parameter(HarnessEditor& editor, std::string_view name)
	{
		Scene& scene = *editor.Context().GetActiveScene();
		const AnimationSystem* system = scene.GetSystem<AnimationSystem>();
		REQUIRE(system);
		const AnimationGraphInstance* instance = system->FindGraphInstance(scene.GetEntityByUUID(*UUIDFromJson(nlohmann::json(c_GraphRig))));
		REQUIRE(instance);
		const int32_t index = instance->FindParameter(name);
		REQUIRE(index >= 0);
		return instance->GetParameters()[static_cast<size_t>(index)];
	}

	bool IsRaised(HarnessEditor& editor)
	{
		return Parameter(editor, "Raised").Bool;
	}

}

TEST_SUITE("Editor.UI.AnimationGraph.Debugger")
{
	TEST_CASE("The graph canvas debugs the selected animator: nodes lit, weights and values, live parameters, a recording to scrub")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorAnimationGraphDebugger"));
		editor.Run("scene.open", { { "scene", "Scenes/Feature.stscene" } });
		REQUIRE(editor.FramesUntil([&]() { return !editor.Context().IsSceneLoading(); }));
		LoadAllAssets(*editor.Context().GetAssetManager());
		REQUIRE(editor.Context().SetInspectedAsset(c_ArmGraph));
		EditorPanelRegistry& panels = editor.Layer->GetPanels();
		panels.Focus(EditorPanels::c_AnimationGraph);
		AnimationGraphPanel* graph = panels.Get<AnimationGraphPanel>(EditorPanels::c_AnimationGraph);
		REQUIRE(graph);
		REQUIRE(editor.FramesUntil([&]() { return graph->GetCanvas().FindNodeTitle("Clip").has_value(); }));
		editor.Frames(3);

		// Not playing, nothing recorded: no debug mode.
		editor.Run("selection.set", { { "entities", { c_GraphRig } } });
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Debug.Node.Clip").has_value());

		// Playing with the animator selected: the canvas shows its updates.
		editor.Run("play.start");
		editor.Run("selection.set", { { "entities", { c_GraphRig } } });
		panels.Focus(EditorPanels::c_AnimationGraph);
		REQUIRE(editor.FramesUntil([&]() { return StartsWith(ProbeText("AnimationGraph.Debug.Node.Clip"), "active"); }));
		CHECK(ProbeText("AnimationGraph.Debug.Node.Clip") == "active 1.00");
		CHECK(ProbeText("AnimationGraph.Debug.Node.Raised") == "active true");
		CHECK(ProbeText("AnimationGraph.Debug.Node.Rest") == "inactive");
		CHECK(ProbeText("AnimationGraph.Debug.Node.Speed") == "inactive");
		Scene& running = *editor.Context().GetActiveScene();
		const Entity rig = running.GetEntityByUUID(*UUIDFromJson(nlohmann::json(c_GraphRig)));
		CHECK(running.GetSystem<AnimationSystem>()->IsGraphDebugging(rig));

		// The Debugger panel, opened from the graph's toolbar: a click on Raised's box sets it in the running game.
		const std::string show = fmt::format("AnimationGraph.Show.{}", AnimationGraphPanels::c_Debugger);
		REQUIRE(UI::ItemProbe::Find(show).has_value());
		editor.ClickAt(UI::ItemProbe::Find(show)->GetCenter());
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find("AnimationGraph.Debugger.Parameter.Raised").has_value(); }));
		CHECK(ProbeText("AnimationGraph.Debugger.Mode") == "Live");
		CHECK(ProbeText("AnimationGraph.Debugger.Parameter.Raised") == "true");
		CHECK(ProbeText("AnimationGraph.Debugger.Task.0") != "<not drawn>");
		// In the bottom dock (beside the Console) the stages fit their column, and the node column shows each node's own id
		// whole (a long path loses its start).
		for (size_t task = 0; UI::ItemProbe::Find(fmt::format("AnimationGraph.Debugger.Stage.{}", task)).has_value(); task++)
		{
			const UI::ItemProbe::Item stage = *UI::ItemProbe::Find(fmt::format("AnimationGraph.Debugger.Stage.{}", task));
			CAPTURE(stage.Text);
			CHECK(ImGui::CalcTextSize(stage.Text.c_str()).x <= stage.Max.x - stage.Min.x + 0.5f);
			const std::string node = ProbeText(fmt::format("AnimationGraph.Debugger.Node.{}", task));
			CAPTURE(node);
			CHECK(node != "<not drawn>");
			const size_t slash = node.rfind('/');
			CHECK(node.substr(slash == std::string::npos ? 0 : slash + 1).find("â¦") == std::string::npos);
		}
		CHECK(UI::ItemProbe::Find("AnimationGraph.Debugger.Stage.0").has_value());
		CHECK(IsRaised(editor));

		// Record a few updates raised, then lowered through the panel.
		REQUIRE(editor.Click("AnimationGraph.Debugger.Record"));
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find("AnimationGraph.Debugger.Stop").has_value(); }));
		editor.Frames(3);
		REQUIRE(editor.Click("AnimationGraph.Debugger.Parameter.Raised"));
		REQUIRE(editor.FramesUntil([&]() { return !IsRaised(editor); }));
		REQUIRE(editor.FramesUntil([&]() { return ProbeText("AnimationGraph.Debug.Node.Raised") == "active false"; }));
		editor.Frames(3);
		REQUIRE(editor.Click("AnimationGraph.Debugger.Stop"));
		editor.Frames(2);
		const Ref<AnimationGraphRecording> recording = editor.Context().GetAnimationDebugger().FindRecording(rig.GetUUID());
		REQUIRE(recording);
		CHECK_FALSE(recording->IsActive());
		const uint32_t count = recording->GetCount();
		REQUIRE(count >= 6);
		CHECK(recording->Get(0).Parameters[static_cast<size_t>(recording->GetDefinition()->FindParameter("Raised"))].Bool);
		CHECK_FALSE(recording->Get(count - 1).Parameters[static_cast<size_t>(recording->GetDefinition()->FindParameter("Raised"))].Bool);

		// Scrubbing: the slider's left end shows the first recorded update, raised, on the canvas and in the panel.
		const std::optional<UI::ItemProbe::Item> scrub = UI::ItemProbe::Find("AnimationGraph.Debugger.Scrub");
		REQUIRE(scrub.has_value());
		editor.ClickAt(ImVec2(scrub->Min.x + 2.0f, scrub->GetCenter().y));
		REQUIRE(editor.FramesUntil([&]() { return ProbeText("AnimationGraph.Debugger.Scrub") == fmt::format("Update 1/{}", count); }));
		CHECK(graph->GetState().GetReviewIndex() == 0);
		CHECK(ProbeText("AnimationGraph.Debugger.Mode") == "Review");
		CHECK(ProbeText("AnimationGraph.Debug.Node.Raised") == "active true");
		CHECK(ProbeText("AnimationGraph.Debugger.Parameter.Raised") == "true");
		// Recorded values are shown, not set.
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Debugger.Parameter.Raised")->Enabled);

		// Stepping forward through the recording, and to its end.
		REQUIRE(editor.Click("AnimationGraph.Debugger.StepForward"));
		CHECK(editor.FramesUntil([&]() { return ProbeText("AnimationGraph.Debugger.Scrub") == fmt::format("Update 2/{}", count); }));
		for (uint32_t step = 2; step < count; step++)
			REQUIRE(editor.Click("AnimationGraph.Debugger.StepForward"));
		REQUIRE(editor.FramesUntil([&]() { return ProbeText("AnimationGraph.Debugger.Scrub") == fmt::format("Update {}/{}", count, count); }));
		CHECK(ProbeText("AnimationGraph.Debug.Node.Raised") == "active false");
		REQUIRE(editor.Click("AnimationGraph.Debugger.StepBack"));
		CHECK(editor.FramesUntil([&]() { return graph->GetState().GetReviewIndex() == static_cast<int32_t>(count) - 2; }));

		// Back to the running game.
		REQUIRE(editor.Click("AnimationGraph.Debugger.Live"));
		CHECK(editor.FramesUntil([&]() { return ProbeText("AnimationGraph.Debugger.Mode") == "Live"; }));
		CHECK(UI::ItemProbe::Find("AnimationGraph.Debugger.Parameter.Raised")->Enabled);
		CHECK(StartsWith(ProbeText("AnimationGraph.Debugger.RootMotion"), "Root motion ("));

		// Paused, the live values still edit: a drag moves Speed as far as the mouse goes, and is sent once, when it ends.
		editor.Run("play.pause", { { "paused", true } });
		editor.Frames(2);
		const float before = Parameter(editor, "Speed").Float;
		const std::optional<UI::ItemProbe::Item> speed = UI::ItemProbe::Find("AnimationGraph.Debugger.Parameter.Speed");
		REQUIRE(speed.has_value());
		REQUIRE(speed->Enabled);
		const ImVec2 start = speed->GetCenter();
		editor.Harness.MoveMouse(start);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		for (int step = 1; step <= 5; step++)
		{
			editor.Harness.MoveMouse(ImVec2(start.x + 20.0f * static_cast<float>(step), start.y));
			editor.Frames(1);
		}
		CHECK(Parameter(editor, "Speed").Float == before);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK(Parameter(editor, "Speed").Float > before + 0.5f);

		// Cancelled, a drag sends nothing, and the value the game has shows again (a number's row and a vector's).
		for (const char* name : { "Speed", "Heading" })
		{
			CAPTURE(std::string_view(name));
			const GraphParameterValue kept = Parameter(editor, name);
			const std::string key = std::string("AnimationGraph.Debugger.Parameter.") + name;
			const std::string shown = ProbeText(key);
			REQUIRE(UI::ItemProbe::Find(key));
			const ImVec2 middle = UI::ItemProbe::Find(key)->GetCenter();
			editor.Frames(30); // Later than a double click, which would type into the field
			editor.Harness.MoveMouse(middle);
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			editor.Frames(1);
			for (int step = 1; step <= 5; step++)
			{
				editor.Harness.MoveMouse(ImVec2(middle.x + 20.0f * static_cast<float>(step), middle.y));
				editor.Frames(1);
			}
			CHECK(ProbeText(key) != shown);
			editor.Harness.SetKey(ImGuiKey_Escape, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_Escape, false);
			CHECK(ProbeText(key) == shown);
			editor.Harness.MoveMouse(ImVec2(middle.x + 40.0f, middle.y));
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			editor.Frames(2);
			CHECK(ProbeText(key) == shown);
			CHECK(Parameter(editor, name) == kept);
		}
		editor.Run("play.pause", { { "paused", false } });

		// After play stops, the recording stays to be reviewed: its newest update.
		editor.Run("play.stop");
		REQUIRE(editor.FramesUntil([&]() { return ProbeText("AnimationGraph.Debugger.Mode") == "Review"; }));
		CHECK(ProbeText("AnimationGraph.Debug.Node.Raised") == "active false");

		// An animator the game spawned, recorded while it played, stays the debugger's after it is gone with the game.
		editor.Run("play.start");
		Scene& again = *editor.Context().GetActiveScene();
		Entity spawned = again.CreateEntity("Spawned");
		spawned.AddComponent<AnimatorComponent>(again.GetEntityByUUID(*UUIDFromJson(nlohmann::json(c_GraphRig))).GetComponent<AnimatorComponent>());
		const UUID spawnedID = spawned.GetUUID();
		editor.Run("selection.set", { { "entities", { UUIDToJson(spawnedID) } } });
		REQUIRE(editor.FramesUntil([&]() { return graph->GetState().GetDebugTarget() == spawnedID && ProbeText("AnimationGraph.Debugger.Mode") == "Live"; }));
		editor.Run("animation.record", { { "entity", UUIDToJson(spawnedID) }, { "action", "start" }, { "updates", 4 } });
		editor.Frames(4);
		editor.Run("play.stop");
		REQUIRE(editor.FramesUntil([&]() { return ProbeText("AnimationGraph.Debugger.Mode") == "Review"; }));
		CHECK(graph->GetState().GetDebugTarget() == spawnedID);
		CHECK(ProbeText("AnimationGraph.Debugger.Recordings") == "Spawned");
		CHECK(ProbeText("AnimationGraph.Debug.Node.Clip") == "active 1.00");
	}

	TEST_CASE("The state machine canvas debugs the selected animator: the active state, its weight and a transition's progress")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorAnimationMachineDebugger"));
		editor.Run("scene.open", { { "scene", "Scenes/Feature.stscene" } });
		REQUIRE(editor.FramesUntil([&]() { return !editor.Context().IsSceneLoading(); }));
		LoadAllAssets(*editor.Context().GetAssetManager());
		editor.Run("component.set", { { "entity", c_GraphRig }, { "component", "Animator" }, { "values", { { "Controller", c_ArmStates } } } });
		REQUIRE(editor.Context().SetInspectedAsset(*UUIDFromJson(nlohmann::json(c_ArmStates))));
		EditorPanelRegistry& panels = editor.Layer->GetPanels();
		panels.Focus(EditorPanels::c_AnimationGraph);
		AnimationGraphPanel* graph = panels.Get<AnimationGraphPanel>(EditorPanels::c_AnimationGraph);
		REQUIRE(graph);
		REQUIRE(editor.FramesUntil([&]() { return graph->GetCanvas().FindNodeTitle("Machine").has_value(); }));
		graph->GetState().SetLocation({ {}, "Machine" });
		REQUIRE(editor.FramesUntil([&]() { return graph->GetView().GetStateMachineCanvas().FindState("Wave").has_value(); }));
		editor.Frames(3);
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Debug.State.Wave").has_value());

		editor.Run("play.start");
		editor.Run("selection.set", { { "entities", { c_GraphRig } } });
		REQUIRE(editor.FramesUntil([&]() { return ProbeText("AnimationGraph.Debug.State.Wave") == "active 1.00"; }));
		CHECK(ProbeText("AnimationGraph.Debug.State.Swing") == "inactive");
		CHECK(ProbeText("AnimationGraph.Debug.State.Rest") == "inactive");
		CHECK(ProbeText("AnimationGraph.Debug.Transition.WaveToSwing") == "idle");

		// The trigger, set through the Debugger panel: the transition to Swing shows its progress while Wave blends out.
		const std::string show = fmt::format("AnimationGraph.Show.{}", AnimationGraphPanels::c_Debugger);
		REQUIRE(UI::ItemProbe::Find(show).has_value());
		editor.ClickAt(UI::ItemProbe::Find(show)->GetCenter());
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find("AnimationGraph.Debugger.Parameter.Swing").has_value(); }));
		REQUIRE(editor.Click("AnimationGraph.Debugger.Parameter.Swing"));
		std::string waveDuringTransition;
		REQUIRE(editor.FramesUntil([&]()
		{
			if (!StartsWith(ProbeText("AnimationGraph.Debug.Transition.WaveToSwing"), "progress"))
				return false;
			waveDuringTransition = ProbeText("AnimationGraph.Debug.State.Wave");
			return true;
		}));
		CHECK(waveDuringTransition != "inactive");
		CHECK_FALSE(StartsWith(waveDuringTransition, "active"));
		CHECK(StartsWith(ProbeText("AnimationGraph.Debug.State.Swing"), "active"));
		// The swing completes: Rest follows.
		CHECK(editor.FramesUntil([&]() { return StartsWith(ProbeText("AnimationGraph.Debug.State.Rest"), "active"); }));
		editor.Run("play.stop");
	}
}
