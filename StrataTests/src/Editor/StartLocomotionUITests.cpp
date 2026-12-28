#include <doctest/doctest.h>

#include "Animation/RobotGaitKeys.h"
#include "Editor/HarnessEditor.h"
#include "Editor/SampleImports.h"
#include "TestHelpers.h"

#include "Editor/EditorNotifications.h"
#include "Editor/LocomotionStart.h"
#include "Editor/UndoStack.h"
#include "Panels/AnimationGraphPanel.h"
#include "UI/ItemProbe.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/AnimationPreview.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Make It Walk (StartLocomotionDialog) through real clicks: from a model's clips to a character that walks in the preview.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr const char* c_Robot = "Models/Robot/RobotExpressive.glb";

	std::string ProbeText(std::string_view key)
	{
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
		return item ? item->Text : std::string("<not drawn>");
	}

	bool IsDrawn(std::string_view key)
	{
		return UI::ItemProbe::Find(key).has_value();
	}

	struct WalkEditor
	{
		std::filesystem::path Project;
		HarnessEditor Editor;

		// `made`: clips somebody made besides the robot's own; `bare`: without the marks the sample gives its walk and run.
		explicit WalkEditor(std::vector<ModelClip> made = {}, bool bare = false, ImVec2 size = ImVec2(1600.0f, 1000.0f), float scale = 1.0f)
			: Project(MakeProject(std::move(made), bare)), Editor({ size, scale }, MakeOptions(Project))
		{
			Editor.Run("scene.new", { { "force", true } });
			SampleImports::Keep(Project);
		}

		static std::filesystem::path MakeProject(std::vector<ModelClip> made, bool bare)
		{
			std::string error;
			const std::filesystem::path project = CopySampleProject("ThirdPerson", &error);
			REQUIRE_MESSAGE(!project.empty(), error);
			if (!made.empty())
				AddRobotClips(project, std::move(made));
			if (bare)
				RemoveRobotMarks(project);
			SampleImports::Give(project);
			return project;
		}

		static EditorOptions MakeOptions(const std::filesystem::path& project)
		{
			EditorOptions options;
			options.ProjectPath = project;
			return options;
		}

		AssetHandle GetRobot() { return Editor.Context().GetAssetManager()->FindAssetByPath(c_Robot); }
		Scene& GetScene() { return *Editor.Context().GetEditScene(); }
		size_t GetSteps() { return Editor.Context().GetUndoStack().GetHistory().size(); }

		void ShowRobot()
		{
			REQUIRE(Editor.Context().SetInspectedAsset(GetRobot()));
			Editor.Layer->GetPanels().Focus(EditorPanels::c_AssetInspector);
			REQUIRE(Editor.FramesUntil([]() { return IsDrawn("AssetInspector.MakeItWalk"); }));
			Editor.Frames(3);
		}

		// The form open, once it knows what the clips' feet do.
		void AwaitForm()
		{
			REQUIRE(Editor.FramesUntil([]() { return IsDrawn("StartLocomotion.back.Speed") && IsDrawn("StartLocomotion.run.Speed"); }));
			Editor.Frames(2);
		}

		// The form, from the button in the model's tab.
		void OpenForm()
		{
			ShowRobot();
			REQUIRE(Editor.Click("AssetInspector.MakeItWalk"));
			AwaitForm();
		}

		void Press(ImGuiKey key)
		{
			Editor.Harness.SetKey(key, true);
			Editor.Frames(1);
			Editor.Harness.SetKey(key, false);
			Editor.Frames(3);
		}

		// Puts the keyboard on an item, as Tab does.
		void FocusWithKeyboard(const char* key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item, key);
			Editor.Harness.MoveMouse(item->GetCenter());
			Editor.Frames(2);
			ImGuiContext& context = *ImGui::GetCurrentContext();
			const ImGuiID id = context.HoveredId;
			ImGuiWindow* window = context.HoveredWindow;
			REQUIRE(id != 0);
			REQUIRE(window);
			Editor.Harness.MoveMouse(ImVec2(1.0f, 1.0f));
			Editor.FrameWith([&]()
			{
				ImGui::FocusWindow(window);
				ImGui::SetNavID(id, ImGuiNavLayer_Main, 0, ImGui::WindowRectAbsToRel(window, ImRect(item->Min, item->Max)));
				context.NavCursorVisible = true;
			});
			REQUIRE(context.NavId == id);
		}

		// Types a speed into a row's field and leaves it with Enter.
		void SetSpeed(const std::string& use, const std::string& speed)
		{
			const std::string key = "StartLocomotion." + use + ".Speed";
			Editor.Harness.SetKey(ImGuiMod_Ctrl, true);
			REQUIRE(Editor.Click(key));
			Editor.Harness.SetKey(ImGuiMod_Ctrl, false);
			Editor.Frames(1);
			REQUIRE(ImGui::GetIO().WantTextInput);
			Editor.Harness.SetKey(ImGuiMod_Ctrl, true);
			Editor.Harness.SetKey(ImGuiKey_A, true);
			Editor.Frames(1);
			Editor.Harness.SetKey(ImGuiKey_A, false);
			Editor.Harness.SetKey(ImGuiMod_Ctrl, false);
			Editor.Frames(1);
			Editor.Harness.TypeText(speed);
			Editor.Frames(1);
			Press(ImGuiKey_Enter);
		}

		// Chooses a clip in a row's list.
		void Pick(const std::string& use, const std::string& clip)
		{
			REQUIRE(Editor.Click("StartLocomotion." + use));
			Editor.Frames(3);
			REQUIRE(Editor.ReplaceText("StartLocomotion." + use + ".Search", clip));
			REQUIRE(Editor.FramesUntil([&]() { return IsDrawn("StartLocomotion." + use + ".Item." + clip); }));
			Editor.Frames(2);
			REQUIRE(Editor.Click("StartLocomotion." + use + ".Item." + clip));
			Editor.Frames(3);
		}

		// The robot at the size of the sample's player; its animator plays `graph`, if any.
		Entity AddRobot(const std::string& name, AssetHandle graph = UUID::Null())
		{
			nlohmann::json animator = { { "Skeleton", UUIDToJson(LocomotionStart::FindSkeleton(*Editor.Context().GetAssetManager(), GetRobot())) } };
			if (graph.IsValid())
				animator["Controller"] = UUIDToJson(graph);
			const nlohmann::json made = Editor.Run("entity.create", { { "name", name }, { "components", { { "Transform", { { "Scale", { 0.4, 0.4, 0.4 } } } }, { "Animator", std::move(animator) } } } });
			return GetScene().GetEntityByUUID(*UUIDFromJson(made["id"]));
		}

		const EditorNotification* FindToast(const std::string& title)
		{
			const auto& toasts = Editor.Context().GetNotifications().GetActive();
			const auto toast = std::find_if(toasts.begin(), toasts.end(), [&title](const EditorNotification& item) { return item.Title == title; });
			return toast != toasts.end() ? &*toast : nullptr;
		}

		std::vector<Entity> GetAnimators()
		{
			std::vector<Entity> animators;
			for (const entt::entity handle : GetScene().GetRegistry().view<AnimatorComponent>())
				animators.emplace_back(handle, &GetScene());
			return animators;
		}
	};

}

TEST_SUITE("Editor.UI.AnimationGraph.StartLocomotion")
{
	TEST_CASE("Make It Walk and Create make a model with clips walk in the preview, and one undo takes it all back")
	{
		WalkEditor walk({}, true); // Clips without marks, as a downloaded character has
		HarnessEditor& editor = walk.Editor;
		const size_t steps = walk.GetSteps();
		walk.OpenForm();
		CHECK(ProbeText("StartLocomotion.idle") == "Idle");
		CHECK(ProbeText("StartLocomotion.walk") == "Walking");
		CHECK(ProbeText("StartLocomotion.run") == "Running");
		CHECK(ProbeText("StartLocomotion.left") == "StepLeft");
		CHECK(ProbeText("StartLocomotion.right") == "StepRight");
		CHECK(ProbeText("StartLocomotion.back") == "StepBack");
		CHECK(ProbeText("StartLocomotion.walk.Motion") == "forward");
		CHECK(ProbeText("StartLocomotion.walk.Speed").starts_with("3.7"));
		CHECK(ProbeText("StartLocomotion.left.Motion") == "left");
		CHECK_FALSE(IsDrawn("StartLocomotion.idle.Speed"));
		CHECK(ProbeText("StartLocomotion.Makes").find("Makes the graph RobotExpressive beside the model") != std::string::npos);
		// 4.4 of the model's units tall, and as many metres until somebody scales it.
		REQUIRE(editor.FramesUntil([]() { return IsDrawn("StartLocomotion.Size"); }));
		CHECK(ProbeText("StartLocomotion.Size").find("for its size now, 4.") != std::string::npos);
		CHECK(ProbeText("StartLocomotion.Others").find("left out") != std::string::npos);
		CHECK(ProbeText("StartLocomotion.Play") == "Add RobotExpressive to the scene and play it there: Checked");
		CHECK_FALSE(IsDrawn("StartLocomotion.Problem"));
		CHECK_FALSE(IsDrawn("StartLocomotion.StatePerClip"));

		REQUIRE(editor.Click("StartLocomotion.Create"));
		editor.Frames(3);
		CHECK_FALSE(IsDrawn("StartLocomotion.Create"));
		CHECK_FALSE(IsDrawn("StartLocomotion.Error"));
		CHECK(walk.GetSteps() == steps + 1);
		const std::vector<Entity> animators = walk.GetAnimators();
		REQUIRE(animators.size() == 1);
		const Entity robot = animators.front();
		const AssetHandle graph = robot.GetComponent<AnimatorComponent>().Controller;
		REQUIRE(graph.IsValid());
		CHECK(editor.Context().GetPrimarySelection() == robot);
		const auto findSetup = [&](const char* clip) { return editor.Context().GetAssetManager()->FindAssetByPath(std::string("Models/Robot/") + clip + ".RobotExpressive.stclip"); };
		const AssetHandle walking = findSetup("Walking");
		CHECK(walking.IsValid());
		CHECK(findSetup("Running").IsValid());

		// It walks at once: the preview runs the graph at the pace of its walk.
		AnimationGraphParametersPanel* parameters = editor.Layer->GetPanels().Get<AnimationGraphParametersPanel>(AnimationGraphPanels::c_Parameters);
		REQUIRE(parameters);
		REQUIRE(editor.FramesUntil([&]() { return parameters->GetPreview().GetPreviewedEntity() == robot.GetUUID(); }));
		AnimationPreview& preview = editor.Context().GetAnimationPreview();
		REQUIRE(editor.FramesUntil([&]() { return preview.GetStatus(robot) == AnimationPreview::Status::Posed; }));
		const std::vector<AnimationPreviewParameter>* live = preview.GetLiveValues(robot);
		REQUIRE(live);
		const auto given = std::find_if(live->begin(), live->end(), [](const AnimationPreviewParameter& value) { return value.Name == "Forward"; });
		REQUIRE(given != live->end());
		CHECK(given->Value.Float == doctest::Approx(3.7f).epsilon(0.05));
		AnimationGraphPanel* panel = editor.Layer->GetPanels().Get<AnimationGraphPanel>(EditorPanels::c_AnimationGraph);
		REQUIRE(panel);
		CHECK(panel->GetController() == graph);
		const AnimationGraphPreviewValue* forward = panel->GetState().FindPreviewValue("Forward");
		REQUIRE(forward);
		CHECK(forward->Float == doctest::Approx(3.7f).epsilon(0.05));
		CHECK(IsDrawn("AnimationGraph.Parameters.Forward.Name"));
		const EditorNotification* toast = walk.FindToast("RobotExpressive walks");
		REQUIRE(toast);
		CHECK(toast->Graph == graph);
		CHECK(toast->Message.find("Its feet fit the ground at 3.7") != std::string::npos);
		CHECK(toast->Message.find("it steps aside and back while Aim is held.") != std::string::npos);
		CHECK(toast->Message.size() <= 280); // More is cut

		// The model, its graph and the clip setups go together.
		editor.Run("edit.undo");
		CHECK(editor.Context().GetUndoStack().CanUndo() == (steps > 0));
		CHECK(walk.GetAnimators().empty());
		CHECK_FALSE(editor.Context().GetAssetManager()->IsHandleValid(graph));
		CHECK_FALSE(findSetup("Walking").IsValid());
		editor.Run("edit.redo");
		CHECK(findSetup("Walking") == walking);
		CHECK(walk.GetAnimators().size() == 1);
		CHECK(editor.Context().GetAssetManager()->IsHandleValid(graph));
	}

	TEST_CASE("At 150% the form with its other clips open keeps clear of the window's edges")
	{
		WalkEditor walk({}, false, ImVec2(2400.0f, 1350.0f), 1.5f);
		HarnessEditor& editor = walk.Editor;
		walk.OpenForm();
		const float text = ImGui::GetFontSize();
		REQUIRE(editor.Click("StartLocomotion.Others"));
		REQUIRE(editor.FramesUntil([]() { return IsDrawn("StartLocomotion.Others.Search"); }));
		editor.Frames(3);
		const UI::ItemProbe::Item create = *UI::ItemProbe::Find("StartLocomotion.Create");
		CAPTURE(text);
		CAPTURE(create.Max.y);
		// Below the buttons the dialog's own border follows, then the editor behind it.
		CHECK(create.Max.y < 1350.0f - 3.0f * text);
	}

	TEST_CASE("On a laptop's 1080 rows at 150% the form with its other clips open moves up and is whole")
	{
		WalkEditor walk({}, false, ImVec2(1920.0f, 1080.0f), 1.5f);
		HarnessEditor& editor = walk.Editor;
		walk.OpenForm();
		REQUIRE(editor.Click("StartLocomotion.Others"));
		REQUIRE(editor.FramesUntil([]() { return IsDrawn("StartLocomotion.Others.Search"); }));
		editor.Frames(3);
		const ImGuiWindow* dialog = ImGui::GetTopMostPopupModal();
		REQUIRE(dialog);
		CHECK(dialog->Pos.y >= 0.0f);
		CHECK(dialog->Pos.y + dialog->Size.y <= 1080.0f);
		CHECK(dialog->ScrollMax.y == 0.0f); // Nothing of it is out of sight
		CHECK(UI::ItemProbe::Find("StartLocomotion.Create")->Max.y < 1080.0f);
	}

	TEST_CASE("The form moves a clip to the use it is chosen for, ticks others and refuses a walk that steps back")
	{
		WalkEditor walk;
		HarnessEditor& editor = walk.Editor;
		walk.OpenForm();
		walk.Pick("walk", "StepBack");
		CHECK(ProbeText("StartLocomotion.walk") == "StepBack");
		CHECK(ProbeText("StartLocomotion.back") == "None");
		REQUIRE(editor.FramesUntil([]() { return IsDrawn("StartLocomotion.Problem"); }));
		CHECK(ProbeText("StartLocomotion.Problem") == "The feet of 'StepBack' step back, not forward: choose another clip"); // The run steps ahead: the model is right
		CHECK(ProbeText("StartLocomotion.walk.Motion").starts_with("! back"));
		CHECK_FALSE(UI::ItemProbe::Find("StartLocomotion.Create")->Enabled);
		walk.Pick("walk", "Walking");
		CHECK_FALSE(IsDrawn("StartLocomotion.Problem"));
		// A step that goes another way is marked, not refused.
		walk.Pick("back", "StepLeft");
		CHECK(ProbeText("StartLocomotion.back.Motion") == "! left");
		CHECK_FALSE(IsDrawn("StartLocomotion.Problem"));
		walk.Pick("back", "StepBack");
		CHECK(ProbeText("StartLocomotion.back.Motion") == "back");

		REQUIRE(editor.Click("StartLocomotion.Others"));
		REQUIRE(editor.FramesUntil([]() { return IsDrawn("StartLocomotion.Others.Search"); }));
		editor.Frames(2);
		REQUIRE(editor.ReplaceText("StartLocomotion.Others.Search", "wave"));
		REQUIRE(editor.FramesUntil([]() { return IsDrawn("StartLocomotion.Other.Wave") && !IsDrawn("StartLocomotion.Other.Dance"); }));
		editor.Frames(2);
		REQUIRE(editor.Click("StartLocomotion.Other.Wave"));
		editor.Frames(2);
		CHECK(ProbeText("StartLocomotion.Others").find("1 of ") != std::string::npos);
		CHECK(ProbeText("StartLocomotion.Others.Hint").find("SetTrigger(\"Wave\")") != std::string::npos);
		// Only the graph.
		REQUIRE(editor.Click("StartLocomotion.Play"));
		editor.Frames(2);
		CHECK(ProbeText("StartLocomotion.Play").ends_with(": Unchecked"));
		REQUIRE(editor.Click("StartLocomotion.Create"));
		editor.Frames(3);
		CHECK_FALSE(IsDrawn("StartLocomotion.Error"));
		CHECK(walk.GetAnimators().empty());
		CHECK(walk.FindToast("RobotExpressive has a walking graph"));
		// It is open in its panel.
		const AnimationGraphPanel* panel = editor.Layer->GetPanels().Get<AnimationGraphPanel>(EditorPanels::c_AnimationGraph);
		REQUIRE(panel);
		const Ref<AnimationController> made = AssetManager::LoadAssetSync<AnimationController>(panel->GetController());
		REQUIRE(made);
		REQUIRE(made->GetGraphData());
		CHECK(made->GetGraphData()->FindParameter("Wave") >= 0);
		CHECK(made->GetGraphProblem().empty());
	}

	TEST_CASE("A character that plays another graph keeps it unless the form is told otherwise, and Escape makes nothing")
	{
		WalkEditor walk;
		HarnessEditor& editor = walk.Editor;
		const AssetHandle own = editor.Context().GetAssetManager()->FindAssetByPath("Animations/Robot.stanimator");
		walk.AddRobot("Player", own);
		const size_t steps = walk.GetSteps();
		walk.OpenForm();
		CHECK(ProbeText("StartLocomotion.Play") == "Play it on Player in the scene, in place of the graph Robot: Unchecked");
		CHECK(ProbeText("StartLocomotion.Keeps") == "The character Player keeps its graph Robot; RobotExpressive is only made, for its size.");
		walk.Press(ImGuiKey_Escape);
		CHECK_FALSE(IsDrawn("StartLocomotion.Create"));
		CHECK(walk.GetSteps() == steps);

		// Only made, the graph still has the speeds the form showed: those of the character it is for.
		walk.OpenForm();
		const std::string shown = ProbeText("StartLocomotion.walk.Speed");
		CHECK(shown == "1.48 m/s");
		REQUIRE(editor.Click("StartLocomotion.Create"));
		editor.Frames(3);
		CHECK(walk.GetAnimators().front().GetComponent<AnimatorComponent>().Controller == own);
		const EditorNotification* toast = walk.FindToast("RobotExpressive has a walking graph");
		REQUIRE(toast);
		CHECK(toast->Message.find("Its feet fit the ground at 1.48 m/s walking and 2.5") != std::string::npos);
		editor.Run("edit.undo");

		walk.OpenForm();
		REQUIRE(editor.Click("StartLocomotion.Play"));
		editor.Frames(2);
		REQUIRE(editor.Click("StartLocomotion.Create"));
		editor.Frames(3);
		REQUIRE(walk.GetAnimators().size() == 1);
		CHECK(walk.GetAnimators().front().GetComponent<AnimatorComponent>().Controller != own);
		CHECK(walk.GetSteps() == steps + 1);
		editor.Run("edit.undo");
		CHECK(walk.GetAnimators().front().GetComponent<AnimatorComponent>().Controller == own);
	}

	TEST_CASE("The speed a row is given is the one its clip plays at, and a run at the walk's speed waits for another")
	{
		WalkEditor walk;
		HarnessEditor& editor = walk.Editor;
		const Entity robot = walk.AddRobot("Player");
		const size_t steps = walk.GetSteps();
		walk.OpenForm();
		CHECK(ProbeText("StartLocomotion.Play") == "Play it on Player in the scene: Checked");
		walk.SetSpeed("walk", "2.4");
		CHECK(ProbeText("StartLocomotion.walk.Speed") == "2.40 m/s");
		CHECK(ProbeText("StartLocomotion.walk.Motion") == "forward, 1.6x its pace");
		CHECK(walk.GetSteps() == steps); // Enter left the field, nothing else
		CHECK(ProbeText("StartLocomotion.Problem").find("The run goes at 2.5") != std::string::npos);
		CHECK_FALSE(UI::ItemProbe::Find("StartLocomotion.Create")->Enabled);
		walk.SetSpeed("run", "5");
		CHECK_FALSE(IsDrawn("StartLocomotion.Problem"));
		// Another clip brings its own.
		const std::string own = ProbeText("StartLocomotion.back.Speed");
		walk.SetSpeed("back", "0.1");
		CHECK(ProbeText("StartLocomotion.back.Speed") == "0.10 m/s");
		walk.Pick("back", "StepLeft");
		CHECK(ProbeText("StartLocomotion.back.Speed") != "0.10 m/s");
		walk.Pick("back", "StepBack");
		CHECK(ProbeText("StartLocomotion.back.Speed") == own);
		CHECK(ProbeText("StartLocomotion.left") == "None"); // Its clip was taken for another use

		REQUIRE(editor.Click("StartLocomotion.Create"));
		editor.Frames(3);
		CHECK_FALSE(IsDrawn("StartLocomotion.Error"));
		const EditorNotification* toast = walk.FindToast("RobotExpressive walks");
		REQUIRE(toast);
		CHECK(toast->Message.find("Its feet fit the ground at 2.40 m/s walking and 5.00 running: move it at these speeds.") != std::string::npos);
		const AssetHandle graph = robot.GetComponent<AnimatorComponent>().Controller;
		const nlohmann::json document = editor.Run("animgraph.info", { { "controller", UUIDToJson(graph) } })["document"];
		CHECK(document.dump().find("\"Y\":2.4") != std::string::npos);
		CHECK(document.dump().find("\"MatchGroundSpeed\":2.4") != std::string::npos);
	}

	TEST_CASE("Typing in a row's list and Enter take the first clip that fits, and nothing where none does")
	{
		WalkEditor walk;
		HarnessEditor& editor = walk.Editor;
		walk.OpenForm();
		const std::vector<LocomotionStart::ModelClip> clips = LocomotionStart::FindClips(*editor.Context().GetAssetManager(), walk.GetRobot());
		const auto step = std::find_if(clips.begin(), clips.end(), [](const LocomotionStart::ModelClip& clip) { return clip.Name.find("Step") != std::string::npos; });
		REQUIRE(step != clips.end());
		// Three clips have it in their names.
		REQUIRE(editor.Click("StartLocomotion.back"));
		editor.Frames(3);
		REQUIRE(editor.ReplaceText("StartLocomotion.back.Search", "step"));
		REQUIRE(editor.FramesUntil([]() { return IsDrawn("StartLocomotion.back.Item.StepLeft") && !IsDrawn("StartLocomotion.back.Item.Dance"); }));
		CHECK_FALSE(IsDrawn("StartLocomotion.back.Use"));
		walk.Press(ImGuiKey_Enter);
		CHECK(ProbeText("StartLocomotion.back") == step->Name);
		CHECK_FALSE(IsDrawn("StartLocomotion.back.Search"));
		CHECK(IsDrawn("StartLocomotion.Create"));
		CHECK(walk.GetAnimators().empty());

		REQUIRE(editor.Click("StartLocomotion.back"));
		editor.Frames(3);
		REQUIRE(editor.ReplaceText("StartLocomotion.back.Search", "moonwalk"));
		editor.Frames(2);
		walk.Press(ImGuiKey_Enter);
		CHECK(ProbeText("StartLocomotion.back") == step->Name);
		// Escape leaves the list, not the form.
		walk.Press(ImGuiKey_Escape);
		CHECK_FALSE(IsDrawn("StartLocomotion.back.Search"));
		CHECK(IsDrawn("StartLocomotion.Create"));
	}

	TEST_CASE("Enter creates, but not from the key that opened the form, nor from Cancel, a tick or a list the keyboard is on")
	{
		WalkEditor walk;
		const size_t steps = walk.GetSteps();
		const auto untouched = [&]() { return walk.GetSteps() == steps && walk.GetAnimators().empty(); };
		walk.ShowRobot();
		walk.FocusWithKeyboard("AssetInspector.MakeItWalk");
		walk.Press(ImGuiKey_Enter);
		walk.AwaitForm();
		CHECK(IsDrawn("StartLocomotion.Create"));
		CHECK(untouched());

		walk.FocusWithKeyboard("StartLocomotion.Play");
		walk.Press(ImGuiKey_Enter);
		CHECK(ProbeText("StartLocomotion.Play").ends_with(": Unchecked"));
		CHECK(untouched());
		walk.Press(ImGuiKey_Enter);
		CHECK(ProbeText("StartLocomotion.Play").ends_with(": Checked"));

		walk.FocusWithKeyboard("StartLocomotion.Cancel");
		walk.Press(ImGuiKey_Enter);
		CHECK_FALSE(IsDrawn("StartLocomotion.Create"));
		CHECK(untouched());

		// By the mouse the keyboard is on nothing.
		walk.OpenForm();
		walk.Press(ImGuiKey_Enter);
		CHECK_FALSE(IsDrawn("StartLocomotion.Create"));
		CHECK(walk.GetSteps() == steps + 1);
		CHECK(walk.GetAnimators().size() == 1);
	}

	TEST_CASE("What the command refuses is said in the form, without the model it added, and the next try works")
	{
		WalkEditor walk({ CreateRobotGait("AlsoLeft", { .Velocity = glm::vec2(2.4f, 0.0f), .Lift = 0.4f }) });
		HarnessEditor& editor = walk.Editor;
		const nlohmann::json other = editor.Run("entity.create", { { "name", "Other" } });
		editor.Context().Select(*UUIDFromJson(other["id"]));
		const std::vector<UUID> selection = editor.Context().GetSelection();
		const size_t steps = walk.GetSteps();
		walk.OpenForm();
		walk.Pick("right", "AlsoLeft");
		CHECK(ProbeText("StartLocomotion.right.Motion") == "! left");
		REQUIRE(editor.Click("StartLocomotion.Create"));
		editor.Frames(3);
		CHECK(ProbeText("StartLocomotion.Error").find("'StepLeft' and 'AlsoLeft' step the same way: use one of them") != std::string::npos);
		CHECK(walk.GetAnimators().empty());
		CHECK(walk.GetSteps() == steps);
		CHECK(editor.Context().GetSelection() == selection);

		walk.Pick("right", "StepRight");
		CHECK_FALSE(IsDrawn("StartLocomotion.Error"));
		REQUIRE(editor.Click("StartLocomotion.Create"));
		editor.Frames(3);
		CHECK_FALSE(IsDrawn("StartLocomotion.Create"));
		CHECK(walk.GetAnimators().size() == 1);
		CHECK(walk.GetSteps() == steps + 1);
	}

	TEST_CASE("What to look at afterwards stands on a page of its own, and all of it is one step")
	{
		WalkEditor walk;
		HarnessEditor& editor = walk.Editor;
		const size_t steps = walk.GetSteps();
		walk.OpenForm();
		walk.Pick("left", "Dance");
		CHECK(ProbeText("StartLocomotion.left.Motion") == "A foot never lifts");
		REQUIRE(editor.Click("StartLocomotion.Create"));
		editor.Frames(3);
		REQUIRE(IsDrawn("StartLocomotion.Note.0"));
		CHECK(ProbeText("StartLocomotion.Note.0").find("The steps of 'Dance' cannot be measured") != std::string::npos);
		CHECK_FALSE(IsDrawn("StartLocomotion.Create"));
		CHECK(walk.GetAnimators().size() == 1);
		walk.Press(ImGuiKey_Escape);
		CHECK_FALSE(IsDrawn("StartLocomotion.Note.0"));
		CHECK(walk.GetSteps() == steps + 1);
		editor.Run("edit.undo");
		CHECK(walk.GetAnimators().empty());
	}

	TEST_CASE("While a prefab is edited the form only makes the graph: no character joins the prefab")
	{
		WalkEditor walk;
		HarnessEditor& editor = walk.Editor;
		editor.Run("prefab.edit", { { "prefab", "Prefabs/Coin.stprefab" } });
		editor.Frames(3);
		REQUIRE(editor.Context().IsEditingPrefab());
		walk.OpenForm();
		const std::optional<UI::ItemProbe::Item> play = UI::ItemProbe::Find("StartLocomotion.Play");
		REQUIRE(play);
		CHECK_FALSE(play->Enabled);
		CHECK(play->Text.ends_with(": Unchecked"));
		REQUIRE(editor.Click("StartLocomotion.Create"));
		editor.Frames(3);
		CHECK_FALSE(IsDrawn("StartLocomotion.Create"));
		CHECK(walk.GetAnimators().empty());
		CHECK(editor.Context().GetAssetManager()->FindAssetByPath("Models/Robot/RobotExpressive.stanimator").IsValid());
		CHECK(walk.FindToast("RobotExpressive has a walking graph") != nullptr);
	}

	TEST_CASE("The form follows what changes in the scene while it is open")
	{
		WalkEditor walk;
		HarnessEditor& editor = walk.Editor;
		const Entity robot = walk.AddRobot("Player");
		walk.OpenForm();
		CHECK(ProbeText("StartLocomotion.Play") == "Play it on Player in the scene: Checked");
		CHECK(ProbeText("StartLocomotion.walk.Speed") == "1.48 m/s");
		// As an agent does.
		editor.Run("component.set", { { "entity", UUIDToJson(robot.GetUUID()) }, { "component", "Animator" }, { "values", { { "Controller", "Animations/Robot.stanimator" } } } });
		editor.Run("component.set", { { "entity", UUIDToJson(robot.GetUUID()) }, { "component", "Transform" }, { "values", { { "Scale", { 0.8, 0.8, 0.8 } } } } });
		editor.Frames(2);
		CHECK(ProbeText("StartLocomotion.Play") == "Play it on Player in the scene, in place of the graph Robot: Unchecked");
		CHECK(ProbeText("StartLocomotion.walk.Speed").starts_with("2.9"));
		walk.Press(ImGuiKey_Escape);

		// Of two characters the selected one.
		const Entity second = walk.AddRobot("Second");
		editor.Context().Select(second.GetUUID());
		walk.OpenForm();
		CHECK(ProbeText("StartLocomotion.Play") == "Play it on Second in the scene: Checked");
		walk.Press(ImGuiKey_Escape);
		editor.Context().Select(robot.GetUUID());
		walk.OpenForm();
		CHECK(ProbeText("StartLocomotion.Play") == "Play it on Player in the scene, in place of the graph Robot: Unchecked");
	}

	TEST_CASE("Make It Walk is offered where a character without a graph is found: under its Animator and in the model's menu, not while playing")
	{
		WalkEditor walk;
		HarnessEditor& editor = walk.Editor;
		const Entity robot = walk.AddRobot("Player");
		editor.Context().Select(robot.GetUUID());
		editor.Layer->GetPanels().Focus(EditorPanels::c_Inspector);
		REQUIRE(editor.FramesUntil([]() { return IsDrawn("Inspector.Animator.MakeItWalk"); }));
		editor.Frames(3);
		REQUIRE(editor.Click("Inspector.Animator.MakeItWalk"));
		walk.AwaitForm();
		CHECK(ProbeText("StartLocomotion.Play") == "Play it on Player in the scene: Checked");
		REQUIRE(editor.Click("StartLocomotion.Create"));
		editor.Frames(3);
		CHECK(robot.GetComponent<AnimatorComponent>().Controller.IsValid());
		// It has one now.
		editor.Layer->GetPanels().Focus(EditorPanels::c_Inspector);
		REQUIRE(editor.FramesUntil([]() { return IsDrawn("Inspector.Animator.Controller"); }));
		CHECK_FALSE(IsDrawn("Inspector.Animator.MakeItWalk"));

		// The model's menu, in its tab.
		walk.ShowRobot();
		REQUIRE(editor.Click("AssetInspector.MoreAnimation"));
		REQUIRE(editor.FramesUntil([]() { return IsDrawn("AssetInspector.Menu.MakeItWalk"); }));
		editor.Frames(2);
		REQUIRE(editor.Click("AssetInspector.Menu.MakeItWalk"));
		walk.AwaitForm();
		walk.Press(ImGuiKey_Escape);

		editor.Run("play.start", { { "build", false } });
		walk.ShowRobot();
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.MakeItWalk")->Enabled);
		editor.Run("play.stop");
	}

	TEST_CASE("An empty graph is filled from its model's clips by the button over its canvas")
	{
		WalkEditor walk;
		HarnessEditor& editor = walk.Editor;
		const nlohmann::json skeleton = UUIDToJson(LocomotionStart::FindSkeleton(*editor.Context().GetAssetManager(), walk.GetRobot()));
		const AssetHandle graph = *UUIDFromJson(editor.Run("animgraph.create", { { "path", "Animations/Fresh.stanimator" } })["controller"]);
		const nlohmann::json body = editor.Run("entity.create", { { "name", "Body" }, { "components", { { "Animator", { { "Skeleton", skeleton }, { "Controller", UUIDToJson(graph) } } } } } });
		editor.Context().Select(*UUIDFromJson(body["id"]));
		REQUIRE(editor.Context().SetInspectedAsset(graph));
		editor.Layer->GetPanels().Focus(EditorPanels::c_AnimationGraph);
		REQUIRE(editor.FramesUntil([]() { const auto button = UI::ItemProbe::Find("AnimationGraph.StartFromClips"); return button && button->Enabled; }));
		editor.Frames(3);
		REQUIRE(editor.Click("AnimationGraph.StartFromClips"));
		REQUIRE(editor.FramesUntil([]() { return IsDrawn("StartLocomotion.Create"); }));
		editor.Frames(3);
		CHECK(ProbeText("StartLocomotion.Play") == "Play it on Body in the scene: Checked");
		CHECK(IsDrawn("StartLocomotion.StatePerClip"));
		REQUIRE(editor.Click("StartLocomotion.Create"));
		editor.Frames(3);
		CHECK_FALSE(IsDrawn("StartLocomotion.Error"));
		const Ref<AnimationController> filled = AssetManager::LoadAssetSync<AnimationController>(graph);
		REQUIRE(filled);
		CHECK(filled->GetGraphData()->GetNodeCount() > 0);
		CHECK(filled->GetGraphProblem().empty());
	}
}
