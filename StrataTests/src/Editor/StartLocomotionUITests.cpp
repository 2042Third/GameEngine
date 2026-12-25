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

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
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
		std::filesystem::path Project = MakeProject();
		HarnessEditor Editor { { ImVec2(1600.0f, 1000.0f), 1.0f }, MakeOptions(Project) };

		WalkEditor()
		{
			Editor.Run("scene.new", { { "force", true } });
			SampleImports::Keep(Project);
		}

		static std::filesystem::path MakeProject()
		{
			std::string error;
			const std::filesystem::path project = CopySampleProject("ThirdPerson", &error);
			REQUIRE_MESSAGE(!project.empty(), error);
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

		// The form, from the button in the model's tab, once it knows what the clips' feet do.
		void OpenForm()
		{
			REQUIRE(Editor.Context().SetInspectedAsset(GetRobot()));
			Editor.Layer->GetPanels().Focus(EditorPanels::c_AssetInspector);
			REQUIRE(Editor.FramesUntil([]() { return IsDrawn("AssetInspector.MakeItWalk"); }));
			Editor.Frames(3);
			REQUIRE(Editor.Click("AssetInspector.MakeItWalk"));
			REQUIRE(Editor.FramesUntil([]() { return ProbeText("StartLocomotion.back.Motion").find("m/s") != std::string::npos && ProbeText("StartLocomotion.run.Motion").find("m/s") != std::string::npos; }));
			Editor.Frames(2);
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
	TEST_CASE("Three clicks make a model with clips walk in the preview, and one undo takes it all back")
	{
		WalkEditor walk;
		HarnessEditor& editor = walk.Editor;
		const size_t steps = walk.GetSteps();
		walk.OpenForm(); // 1: Make It Walk (the model was picked in the Assets panel before)
		CHECK(ProbeText("StartLocomotion.idle") == "Idle");
		CHECK(ProbeText("StartLocomotion.walk") == "Walking");
		CHECK(ProbeText("StartLocomotion.run") == "Running");
		CHECK(ProbeText("StartLocomotion.left") == "StepLeft");
		CHECK(ProbeText("StartLocomotion.right") == "StepRight");
		CHECK(ProbeText("StartLocomotion.back") == "StepBack");
		CHECK(ProbeText("StartLocomotion.walk.Motion").starts_with("forward, 3.7"));
		CHECK(ProbeText("StartLocomotion.left.Motion").starts_with("left, "));
		CHECK(ProbeText("StartLocomotion.Others").find("left out") != std::string::npos);
		CHECK(ProbeText("StartLocomotion.Play") == "Add RobotExpressive to the scene and play it there: Checked");
		CHECK_FALSE(IsDrawn("StartLocomotion.Problem"));
		CHECK_FALSE(IsDrawn("StartLocomotion.StatePerClip"));

		REQUIRE(editor.Click("StartLocomotion.Create")); // 2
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
		const auto& toasts = editor.Context().GetNotifications().GetActive();
		CHECK(std::any_of(toasts.begin(), toasts.end(), [&](const EditorNotification& toast) { return toast.Graph == graph && toast.Title == "RobotExpressive walks"; }));

		// The model, its graph and the clip setups go together.
		editor.Run("edit.undo");
		CHECK(editor.Context().GetUndoStack().CanUndo() == (steps > 0));
		CHECK(walk.GetAnimators().empty());
		CHECK_FALSE(editor.Context().GetAssetManager()->IsHandleValid(graph));
		editor.Run("edit.redo");
		CHECK(walk.GetAnimators().size() == 1);
		CHECK(editor.Context().GetAssetManager()->IsHandleValid(graph));
	}

	TEST_CASE("The form moves a clip to the use it is chosen for, ticks others and refuses a walk that steps back")
	{
		WalkEditor walk;
		HarnessEditor& editor = walk.Editor;
		walk.OpenForm();
		const auto pick = [&](const std::string& use, const std::string& clip)
		{
			REQUIRE(editor.Click("StartLocomotion." + use));
			editor.Frames(3);
			REQUIRE(editor.ReplaceText("StartLocomotion." + use + ".Search", clip));
			REQUIRE(editor.FramesUntil([&]() { return IsDrawn("StartLocomotion." + use + ".Item." + clip); }));
			editor.Frames(2);
			REQUIRE(editor.Click("StartLocomotion." + use + ".Item." + clip));
			editor.Frames(3);
		};
		pick("walk", "StepBack");
		CHECK(ProbeText("StartLocomotion.walk") == "StepBack");
		CHECK(ProbeText("StartLocomotion.back") != "StepBack");
		REQUIRE(editor.FramesUntil([]() { return IsDrawn("StartLocomotion.Problem"); }));
		CHECK(ProbeText("StartLocomotion.Problem").find("The feet of 'StepBack' step back, not forward") != std::string::npos);
		CHECK_FALSE(UI::ItemProbe::Find("StartLocomotion.Create")->Enabled);
		pick("walk", "Walking");
		CHECK_FALSE(IsDrawn("StartLocomotion.Problem"));

		REQUIRE(editor.Click("StartLocomotion.Others"));
		REQUIRE(editor.FramesUntil([]() { return IsDrawn("StartLocomotion.Others.Search"); }));
		editor.Frames(2);
		REQUIRE(editor.ReplaceText("StartLocomotion.Others.Search", "wave"));
		REQUIRE(editor.FramesUntil([]() { return IsDrawn("StartLocomotion.Other.Wave") && !IsDrawn("StartLocomotion.Other.Dance"); }));
		editor.Frames(2);
		REQUIRE(editor.Click("StartLocomotion.Other.Wave"));
		editor.Frames(2);
		CHECK(ProbeText("StartLocomotion.Others").find("1 of ") != std::string::npos);
		// Only the graph.
		REQUIRE(editor.Click("StartLocomotion.Play"));
		editor.Frames(2);
		CHECK(ProbeText("StartLocomotion.Play").ends_with(": Unchecked"));
		REQUIRE(editor.Click("StartLocomotion.Create"));
		editor.Frames(3);
		CHECK_FALSE(IsDrawn("StartLocomotion.Error"));
		CHECK(walk.GetAnimators().empty());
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
		const nlohmann::json skeleton = UUIDToJson(LocomotionStart::FindSkeleton(*editor.Context().GetAssetManager(), walk.GetRobot()));
		const AssetHandle own = editor.Context().GetAssetManager()->FindAssetByPath("Animations/Robot.stanimator");
		editor.Run("entity.create", { { "name", "Player" }, { "components", { { "Animator", { { "Skeleton", skeleton }, { "Controller", UUIDToJson(own) } } } } } });
		const size_t steps = walk.GetSteps();
		walk.OpenForm();
		CHECK(ProbeText("StartLocomotion.Play") == "Play it on Player in the scene, in place of the graph Robot: Unchecked");
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(3);
		CHECK_FALSE(IsDrawn("StartLocomotion.Create"));
		CHECK(walk.GetSteps() == steps);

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
