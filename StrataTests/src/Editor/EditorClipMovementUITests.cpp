#include <doctest/doctest.h>

#include "Animation/RobotGaitKeys.h"
#include "Editor/HarnessEditor.h"
#include "Editor/SampleImports.h"
#include "Scripting/ScriptTestUtils.h"
#include "TestHelpers.h"

#include "Editor/AnimationGraphNavigation.h"
#include "Editor/EditorNotifications.h"
#include "Editor/PlayerStrafe.h"
#include "Panels/AnimationGraphPanel.h"
#include "UI/ItemProbe.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/AnimationSystem.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneServices.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	std::string ProbeText(std::string_view key)
	{
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
		return item ? item->Text : std::string("<not drawn>");
	}

	std::string FindClip(HarnessEditor& editor, const std::string& name)
	{
		const nlohmann::json model = editor.Run("animation.info", { { "asset", "Models/Robot/RobotExpressive.glb" } });
		const auto clip = std::find_if(model["clips"].begin(), model["clips"].end(), [&name](const nlohmann::json& item) { return item["name"] == name; });
		REQUIRE(clip != model["clips"].end());
		return (*clip)["asset"].get<std::string>();
	}

	void ClosePopup(HarnessEditor& editor)
	{
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(3);
	}

	// `today`: the sample as it is; else one made with 0.10.0.
	std::filesystem::path MakeProject(bool today = false)
	{
		std::string error;
		const std::filesystem::path project = CopySampleProject("ThirdPerson", &error);
		REQUIRE_MESSAGE(!project.empty(), error);
		std::vector<ModelClip> clips = { CreateRobotGait("StrafeLeft", { .Velocity = glm::vec2(2.5f, 0.0f), .Lift = 0.4f }), CreateMirroredClip("StrafeRight", "StrafeLeft"),
			CreateRobotGait("Unfinished", { .Velocity = glm::vec2(2.5f, 0.0f), .Lift = 0.4f, .Cut = 0.7f }) };
		if (today)
		{
			clips.push_back(CreateRobotGait("Stride", { .Velocity = glm::vec2(0.0f, 3.9f), .Lift = 0.4f }));
			AddRobotClips(project, std::move(clips));
		}
		else
		{
			MakeOlderThirdPerson(project);
			WriteRobotClips(project, std::move(clips));
		}
		SampleImports::Give(project);
		return project;
	}

	void OpenCourse(HarnessEditor& editor)
	{
		editor.Run("scene.open", { { "scene", "Scenes/Course.stscene" } });
		REQUIRE(editor.FramesUntil([&]() { return !editor.Context().IsSceneLoading(); }));
		LoadAllAssets(*editor.Context().GetAssetManager());
		SampleImports::Keep(editor.Context().GetProject()->GetProjectDirectory());
	}

	// Shows a clip of the robot in the Asset tab, once it says what the clip's feet do.
	void Inspect(HarnessEditor& editor, const std::string& clip)
	{
		CAPTURE(clip);
		REQUIRE(editor.Context().SetInspectedAsset(*UUIDFromJson(nlohmann::json(FindClip(editor, clip)))));
		editor.Layer->GetPanels().Focus(EditorPanels::c_AssetInspector);
		editor.Frames(3);
		REQUIRE(editor.FramesUntil([&]()
		{
			if (UI::ItemProbe::Find("AssetInspector.UseForMovement") && UI::ItemProbe::Find("AssetInspector.Clip.Steps"))
				return true;
			// Panels that open beside it for the first time (the graph's) come to the front a few frames later.
			editor.Layer->GetPanels().Focus(EditorPanels::c_AssetInspector);
			return false;
		}));
	}

}

TEST_SUITE("Editor.UI.AnimationGraph.Movement")
{
	TEST_CASE("Use for Movement puts a clip into the character's graph, whose panels tell its pace and that its script never lets it strafe")
	{
		EditorOptions options;
		options.ProjectPath = MakeProject();
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, options);
		OpenCourse(editor);
		const AssetHandle graph = *UUIDFromJson(editor.Run("asset.info", { { "asset", "Animations/Robot.stanimator" } })["asset"]);

		// The one graph a character of the scene plays with this model takes the clip at a click.
		Inspect(editor, "StrafeLeft");
		// In metres, at the size of the scene's robot (2.5 of its units at a scale of 0.4).
		CHECK(ProbeText("AssetInspector.Clip.Steps").find("Steps left, covering 1.00 m a second at the size of '") != std::string::npos);
		REQUIRE(editor.Click("AssetInspector.UseForMovement"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Result").has_value(); }));
		// One side asked for its other: the mirror image comes along where nothing steps that way yet.
		CHECK(ProbeText("UseForMovement.Result") == "StrafeLeft plays while the character moves left and StrafeRight while it moves right.");
		CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.OtherSide").has_value());
		CHECK(ProbeText("UseForMovement.Details").find("StrafeLeft plays at 2.00 times its own speed") != std::string::npos);
		CHECK(ProbeText("UseForMovement.Details").find("They are part of the state 'Move' now") != std::string::npos);
		CHECK(ProbeText("UseForMovement.Undo") == "Undo takes it back.");
		CHECK(editor.Context().GetUndoStack().CanUndo());
		REQUIRE(editor.Click("UseForMovement.ShowGraph"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.Show.AnimationGraphProperties").has_value(); }));
		CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.Result").has_value());
		CHECK(editor.Context().GetInspectedAsset() == graph);
		// Where the clip is: its node selected in the state's graph.
		AnimationGraphPanel* shown = editor.Layer->GetPanels().Get<AnimationGraphPanel>(EditorPanels::c_AnimationGraph);
		REQUIRE(shown);
		CHECK_FALSE(shown->GetGraph().empty());
		REQUIRE(shown->GetState().GetSelection().size() == 1);
		CHECK(shown->GetState().GetSelection()[0].starts_with("StrafeLeft"));

		// The node that matches the ground tells how fast that makes it play.
		const Ref<AnimationController> controller = AssetManager::LoadAssetSync<AnimationController>(graph);
		REQUIRE(controller);
		const std::optional<AnimationGraphNavigation::Target> walkClip = AnimationGraphNavigation::FindItem(*controller->GetGraphData(), "WalkClip");
		REQUIRE(walkClip);
		shown->GetState().Navigate(*walkClip);
		editor.Layer->GetPanels().Focus(AnimationGraphPanels::c_Properties);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.Properties.WalkClip.MatchedSpeed").has_value(); }));
		CHECK(ProbeText("AnimationGraph.Properties.WalkClip.MatchedSpeed") == "Plays at 2.03 times the clip's own speed on the scene's character (scale 0.40)");

		// What the parameters follow is told and changed in their table.
		editor.Layer->GetPanels().Focus(AnimationGraphPanels::c_Parameters);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.Parameters.Speed.Fill").has_value(); }));
		editor.Frames(3); // Laid out
		// The panel is narrow where it docks: its table scrolls sideways, with the names staying.
		const std::optional<UI::ItemProbe::Item> name = UI::ItemProbe::Find("AnimationGraph.Parameters.Speed.Name");
		const ImGuiWindow* parameters = editor.FindPanelWindow(AnimationGraphPanels::c_Parameters);
		REQUIRE(name);
		REQUIRE(parameters);
		editor.Harness.MoveMouse(name->GetCenter());
		const auto shows = [&]()
		{
			const std::optional<UI::ItemProbe::Item> fill = UI::ItemProbe::Find("AnimationGraph.Parameters.Speed.Fill");
			return fill && fill->GetCenter().x > name->Max.x + 10.0f && fill->GetCenter().x < parameters->Pos.x + parameters->Size.x - 10.0f;
		};
		for (int step = 0; step < 100 && !shows(); step++)
		{
			ImGui::GetIO().AddMouseWheelEvent(-0.2f, 0.0f);
			editor.Frames(2);
		}
		REQUIRE(shows());
		REQUIRE(editor.Click("AnimationGraph.Parameters.Speed.Fill"));
		editor.Frames(2);
		REQUIRE(editor.Click("AnimationGraph.Parameters.Speed.Fill.Speed"));
		editor.Frames(2);
		const auto getFill = [&](const std::string& name)
		{
			const nlohmann::json document = editor.Run("animgraph.info", { { "controller", graph.ToString() } })["document"];
			for (const nlohmann::json& parameter : document["Parameters"])
			{
				if (parameter["Name"] == name)
					return parameter.value("Fill", std::string());
			}
			return std::string("<none>");
		};
		CHECK(getFill("Speed") == "Speed");
		CHECK(getFill("Side") == "SidewaysSpeed");
		editor.Run("edit.undo");
		CHECK(getFill("Speed").empty());

		// A game that turns the character to every way it walks.
		editor.Layer->GetPanels().Focus(EditorPanels::c_AnimationGraph);
		// The test moves the character itself.
		Entity edited = editor.Context().GetEditScene()->FindEntityByName("Player");
		REQUIRE(edited);
		editor.Run("component.remove", { { "entity", edited.GetUUID().ToString() }, { "component", "Script" } });
		editor.Run("play.start");
		Scene& running = *editor.Context().GetActiveScene();
		Entity player = running.FindEntityByName("Player");
		REQUIRE(player);
		ICharacterControl* characters = running.GetService<ICharacterControl>();
		REQUIRE(characters);
		const auto walk = [&](float seconds, const glm::vec3& way, const glm::vec3& facing)
		{
			for (float time = 0.0f; time < seconds; time += 1.0f / 60.0f)
			{
				player.GetTransform().Rotation = glm::angleAxis(std::atan2(-facing.x, -facing.z), glm::vec3(0.0f, 1.0f, 0.0f));
				player.MarkModified<TransformComponent>();
				characters->MoveCharacter(player, way * 2.0f);
				editor.Frames(1, 1.0f / 60.0f);
			}
		};
		const auto isHinted = []() { return UI::ItemProbe::Find("AnimationGraph.AlwaysTurns").has_value(); };
		const auto findToast = [&]()
		{
			const auto& toasts = editor.Context().GetNotifications().GetActive();
			const auto toast = std::find_if(toasts.begin(), toasts.end(), [&](const EditorNotification& item) { return item.Graph == graph; });
			return toast != toasts.end() ? toast->Id : 0;
		};
		REQUIRE(editor.FramesUntil([&]()
		{
			const AnimationSystem* system = running.GetSystem<AnimationSystem>();
			const auto animators = running.GetRegistry().view<AnimatorComponent>();
			return system && std::any_of(animators.begin(), animators.end(), [&](entt::entity handle) { return animators.get<AnimatorComponent>(handle).Controller == graph
				&& system->FindGraphInstance(Entity(handle, &running)) != nullptr; });
		}));
		const glm::vec3 ahead(0.0f, 0.0f, -1.0f);
		// Straight on tells nothing, however long.
		walk(5.0f, ahead, ahead);
		CHECK_FALSE(isHinted());
		CHECK(findToast() == 0);
		// The hint looks twice a second by the clock.
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		for (int way = 0; !isHinted() && std::chrono::steady_clock::now() < deadline; way++)
			walk(0.5f, way % 8 < 4 ? -ahead : ahead, way % 8 < 4 ? -ahead : ahead);
		CHECK(isHinted());
		// With what to do about it. The test took the sample's player off the character: it is known by its name.
		CHECK(UI::ItemProbe::Find("AnimationGraph.Strafe.Update").has_value());
		CHECK(UI::ItemProbe::Find("AnimationGraph.Strafe.ShowLines").has_value());
		const uint64_t toast = findToast();
		CHECK(toast != 0);
		// It stays after the game, whose mouse the person needs back first, and leads to the graph.
		editor.Run("play.stop");
		editor.Frames(3);
		CHECK(isHinted());
		CHECK(findToast() != 0);
		editor.Layer->GetPanels().Focus(EditorPanels::c_AssetInspector);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Toast.0.Graph").has_value(); }));
		REQUIRE(editor.Click("Toast.0.Graph"));
		REQUIRE(editor.FramesUntil(isHinted));
		CHECK(findToast() == 0);
		// Once the script is today's, what the game showed before is not said again beside it.
		editor.Frames(3);
		REQUIRE(editor.Click("AnimationGraph.Strafe.Update"));
		REQUIRE(editor.FramesUntil([&]() { return !isHinted(); }));
		CHECK(UI::ItemProbe::Find("AnimationGraph.Strafe.Ready").has_value());
		CHECK(UI::ItemProbe::Find("AnimationGraph.Strafe.Updated").has_value());
		editor.Run("edit.undo");
		CHECK(editor.FramesUntil(isHinted));
		// Another graph than the one that played: it tells nothing about that.
		editor.Run("animgraph.setNodeProperties", { { "controller", graph.ToString() }, { "node", "WalkClip" }, { "properties", { { "MatchGroundSpeed", 2.9 } } } });
		editor.Frames(3);
		CHECK_FALSE(isHinted());
	}

	TEST_CASE("The robot's tab uses its new clips, and says what a player that always turns needs: today's script, or lines and the action Aim")
	{
		EditorOptions options;
		options.ProjectPath = MakeProject();
		const std::filesystem::path code = options.ProjectPath / "Scripts" / "ThirdPersonPlayer.cpp";
		HarnessEditor editor({ ImVec2(1600.0f, 1200.0f), 1.0f }, options);
		OpenCourse(editor);
		const AssetHandle robot = editor.Context().GetAssetManager()->FindAssetByPath("Models/Robot/RobotExpressive.glb");
		REQUIRE(editor.Context().SetInspectedAsset(robot));
		editor.Layer->GetPanels().Focus(EditorPanels::c_AssetInspector);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Note.unused.use").has_value(); }));
		CHECK(ProbeText("AssetInspector.Note.unused").find("StrafeLeft") != std::string::npos);
		editor.Frames(3);
		REQUIRE(editor.Click("AssetInspector.Note.unused.use"));
		const std::string popup = "UseForMovement";
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find(popup + ".Result").has_value(); }));
		// Both sides at once, and not the clip that does not repeat.
		CHECK(ProbeText(popup + ".Result") == "StrafeLeft plays while the character moves left and StrafeRight while it moves right.");
		// The note's button is for the others now, and the dialog stays.
		REQUIRE(editor.FramesUntil([]() { return ProbeText("AssetInspector.Note.unused").find("StrafeLeft") == std::string::npos; }));
		CHECK(UI::ItemProbe::Find(popup + ".Result").has_value());
		CHECK(ProbeText(popup + ".Strafe.Why").find("always turns the robot to where it walks") != std::string::npos);

		// The lines first, as for a script somebody changed.
		REQUIRE(UI::ItemProbe::Find(popup + ".Strafe.Update").has_value());
		REQUIRE(editor.Click(popup + ".Strafe.ShowLines"));
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find(popup + ".Strafe.Copy").has_value(); }));
		editor.Frames(3);
		CHECK(ProbeText(popup + ".Strafe.Where").find("at the end of OnUpdate in Scripts/ThirdPersonPlayer.cpp (the class ThirdPersonPlayer)") != std::string::npos);
		REQUIRE(editor.Click(popup + ".Strafe.Copy"));
		CHECK(std::string(ImGui::GetClipboardText()) == std::string(PlayerStrafe::c_Lines));
		// The lines cannot hold the character back: how fast its new steps reach is told.
		CHECK(ProbeText(popup + ".Strafe.Reach").find("2.0 m a second with these clips") != std::string::npos);
		REQUIRE(editor.Click(popup + ".Strafe.AddAim"));
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find(popup + ".Strafe.HasAim").has_value(); }));
		CHECK(ProbeText(popup + ".Strafe.HasAim").find("the right mouse button or the left trigger") != std::string::npos);
		REQUIRE(editor.Click(popup + ".Strafe.Close"));
		REQUIRE(editor.FramesUntil([&]() { return !UI::ItemProbe::Find(popup + ".Strafe.Copy").has_value(); }));

		// One click for the sample's own.
		const std::optional<std::string> before = FileSystem::ReadText(code);
		REQUIRE(editor.Click(popup + ".Strafe.Update"));
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find(popup + ".Strafe.Ready").has_value(); }));
		CHECK(ProbeText(popup + ".Strafe.Ready") == "In the game, hold the right mouse button or the left trigger (Aim) and walk to the side or back.");
		CHECK(UI::ItemProbe::Find(popup + ".Strafe.Updated").has_value());
		CHECK(ProbeText(popup + ".Undo") == "Undo takes the script back first, then the clips.");
		CHECK_FALSE(UI::ItemProbe::Find(popup + ".Strafe.ShowLines").has_value());
		CHECK(FileSystem::ReadText(code) != before);
		editor.Run("edit.undo");
		CHECK(FileSystem::ReadText(code) == before);
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find(popup + ".Strafe.Update").has_value(); }));
		CHECK_FALSE(UI::ItemProbe::Find(popup + ".Strafe.Updated").has_value());
		// The graph is a click away.
		REQUIRE(editor.Click(popup + ".ShowGraph"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.Show.AnimationGraphProperties").has_value(); }));

		// Its steps are short for the player's speed, which is a field of the Player's script: a click selects that, not the robot under it.
		editor.Run("edit.undo"); // The action Aim
		editor.Run("edit.undo"); // The clips
		Inspect(editor, "StrafeLeft");
		REQUIRE(editor.Click("AssetInspector.UseForMovement"));
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find(popup + ".Result").has_value(); }));
		editor.Frames(3);
		CHECK(ProbeText(popup + ".Note.0").find("on 'Player', whose script moves it") != std::string::npos);
		REQUIRE(editor.Click(popup + ".SelectMover"));
		editor.Frames(3);
		CHECK_FALSE(UI::ItemProbe::Find(popup + ".Result").has_value());
		CHECK(editor.Context().GetSelection() == std::vector<UUID> { editor.Context().GetEditScene()->FindEntityByName("Player").GetUUID() });
	}

	TEST_CASE("Use for Movement tells why it cannot, asks which graph when several could take the clip, and refuses it twice")
	{
		EditorOptions options;
		options.ProjectPath = MakeProject();
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, options);
		// A scene without a character.
		editor.Run("scene.new", { { "force", true } });
		LoadAllAssets(*editor.Context().GetAssetManager());
		Inspect(editor, "StrafeLeft");
		CHECK(ProbeText("AssetInspector.Clip.Steps").find("Steps left, covering 2.50 of the model's units a second") != std::string::npos);
		REQUIRE(editor.Click("AssetInspector.UseForMovement"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Result").has_value(); }));
		CHECK(ProbeText("UseForMovement.Result").find("No character in the scene") != std::string::npos);
		CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.ShowGraph").has_value());
		// It leads on to the first graph of the clip's model.
		CHECK(ProbeText("UseForMovement.Result").find("Make It Walk makes the first one from this model's clips") != std::string::npos);
		REQUIRE(editor.Click("UseForMovement.MakeItWalk"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("StartLocomotion.Create").has_value(); }));
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.Result").has_value());
		CHECK(ProbeText("StartLocomotion.Play") == "Add RobotExpressive to the scene and play it there: Checked");
		ClosePopup(editor);
		CHECK_FALSE(UI::ItemProbe::Find("StartLocomotion.Create").has_value());

		// A clip that cannot move anything: the reason stands in the tab and the button takes no click.
		Inspect(editor, "Unfinished");
		CHECK(ProbeText("AssetInspector.Clip.Steps") == "No steps: The clip does not loop: a foot ends elsewhere than it starts");
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.UseForMovement")->Enabled);

		// Two characters of this model, each with a graph of its own.
		OpenCourse(editor);
		editor.Run("animgraph.create", { { "path", "Animations/Second.stanimator" } });
		const nlohmann::json model = editor.Run("animation.info", { { "asset", "Models/Robot/RobotExpressive.glb" } });
		editor.Run("entity.create", { { "name", "Second" }, { "components", { { "Animator", { { "Controller", "Animations/Second.stanimator" }, { "Skeleton", model["skeletons"][0]["asset"] } } } } } });
		const auto getDocument = [&](const char* controller) { return editor.Run("animgraph.info", { { "controller", controller } })["document"]; };
		const nlohmann::json first = getDocument("Animations/Robot.stanimator");
		Inspect(editor, "StrafeLeft");
		const auto choose = [&]()
		{
			REQUIRE(editor.Click("AssetInspector.UseForMovement"));
			REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Controller.Second").has_value(); }));
			CHECK(UI::ItemProbe::Find("UseForMovement.Controller.Robot").has_value());
			REQUIRE(editor.Click("UseForMovement.Controller.Second"));
			editor.Frames(3);
		};
		choose();
		CHECK(ProbeText("UseForMovement.Details").find("They are part of the state 'Moving' now") != std::string::npos);
		CHECK(getDocument("Animations/Robot.stanimator") == first);
		const nlohmann::json second = getDocument("Animations/Second.stanimator");
		CHECK(second["Graph"]["Nodes"].size() == 1);
		REQUIRE(editor.Click("UseForMovement.Close"));
		editor.Frames(3);
		CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.Result").has_value());
		// The same clip again: a toast says why not, the dialog goes.
		editor.Context().GetNotifications().Clear();
		choose();
		CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.Result").has_value());
		REQUIRE(editor.Context().GetNotifications().GetActive().size() == 1);
		CHECK(editor.Context().GetNotifications().GetActive()[0].Message.find("already moves with 'StrafeLeft'") != std::string::npos);
		CHECK(getDocument("Animations/Second.stanimator") == second);
	}

	TEST_CASE("Use... asks what a clip is for, puts it into the graph and gives the line that starts it")
	{
		EditorOptions options;
		options.ProjectPath = MakeProject(true);
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, options);
		OpenCourse(editor);
		const auto getDocument = [&]() { return editor.Run("animgraph.info", { { "controller", "Animations/Robot.stanimator" } })["document"]; };
		const nlohmann::json before = getDocument();
		const auto ask = [&](const std::string& clip)
		{
			Inspect(editor, clip);
			REQUIRE(editor.Click("AssetInspector.Use"));
			REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseClip.Confirm").has_value(); }));
			editor.Frames(3);
		};

		// A clip whose feet stay: not for moving, with the reason there. What it is done once is the first guess.
		ask("Punch");
		CHECK_FALSE(UI::ItemProbe::Find("UseClip.As.Moving")->Enabled);
		CHECK(ProbeText("UseClip.As.Once") == "Chosen");
		CHECK(ProbeText("UseClip.Parameter") == "Punch");
		CHECK_FALSE(UI::ItemProbe::Find("UseClip.Controller").has_value()); // One graph needs no question
		REQUIRE(editor.ReplaceText("UseClip.Parameter", "x"));
		editor.Harness.SetKey(ImGuiKey_Backspace, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Backspace, false);
		editor.Frames(2);
		CHECK(ProbeText("UseClip.Parameter").empty());
		CHECK_FALSE(UI::ItemProbe::Find("UseClip.Confirm")->Enabled);
		REQUIRE(editor.ReplaceText("UseClip.Parameter", "Hit"));
		editor.Frames(2);
		REQUIRE(editor.Click("UseClip.Confirm"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Result").has_value(); }));
		CHECK(ProbeText("UseForMovement.Result") == "Punch plays once when the trigger Hit is set, then the character goes back to Move.");
		const std::string lines = ProbeText("UseForMovement.Script");
		CHECK_MESSAGE(lines.find("in a script on \"Player\"") != std::string::npos, lines);
		CHECK_MESSAGE(lines.find("Strata::Scene::FindEntityByName(\"Robot\").GetAnimator().SetTrigger(\"Hit\");") != std::string::npos, lines);
		CHECK(ProbeText("UseClip.Target") == "On Robot, in the graph Robot.");
		CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.Note.0").has_value());
		REQUIRE(editor.Click("UseForMovement.Copy"));
		editor.Frames(2);
		CHECK(std::string(ImGui::GetClipboardText()) == lines);
		REQUIRE(editor.Click("UseForMovement.ShowGraph"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.Show.AnimationGraphProperties").has_value(); }));
		AnimationGraphPanel* shown = editor.Layer->GetPanels().Get<AnimationGraphPanel>(EditorPanels::c_AnimationGraph);
		REQUIRE(shown);
		REQUIRE(shown->GetState().GetSelection().size() == 1);
		CHECK(shown->GetState().GetSelection()[0].starts_with("Punch"));

		// A gesture, chosen from what it could be.
		ask("Yes");
		REQUIRE(editor.Click("UseClip.As.Gesture"));
		editor.Frames(2);
		REQUIRE(editor.Click("UseClip.Confirm"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Result").has_value(); }));
		CHECK(ProbeText("UseForMovement.Result") == "Yes plays on the upper body when the trigger Yes is set, over whatever else the character does.");
		REQUIRE(editor.Click("UseForMovement.Close"));
		editor.Frames(3);
		// Used twice: the dialog says why not, and something else may be chosen.
		ask("Yes");
		REQUIRE(editor.Click("UseClip.As.Gesture"));
		editor.Frames(2);
		editor.Context().GetNotifications().Clear();
		REQUIRE(editor.Click("UseClip.Confirm"));
		editor.Frames(3);
		CHECK(editor.Context().GetNotifications().GetActive().empty());
		CHECK_MESSAGE(ProbeText("UseClip.Problem").find("plays 'Yes' already: the trigger Yes starts it") != std::string::npos, ProbeText("UseClip.Problem"));
		CHECK(UI::ItemProbe::Find("UseClip.ShowGraph").has_value());
		CHECK(UI::ItemProbe::Find("UseClip.Confirm").has_value());
		REQUIRE(editor.Click("UseClip.As.Once"));
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("UseClip.Problem").has_value());
		REQUIRE(editor.Click("UseClip.Cancel"));
		editor.Frames(3);
		CHECK_FALSE(UI::ItemProbe::Find("UseClip.Confirm").has_value());

		// A clip that steps is most likely for moving, and goes the way Use for Movement goes.
		ask("Stride");
		CHECK(ProbeText("UseClip.As.Moving") == "Chosen");
		CHECK_FALSE(UI::ItemProbe::Find("UseClip.Parameter")->Enabled);
		REQUIRE(editor.Click("UseClip.Confirm"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Result").has_value(); }));
		CHECK(ProbeText("UseForMovement.Result").find("Stride plays while the character moves forward") != std::string::npos);
		CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.Script").has_value());
		REQUIRE(editor.Click("UseForMovement.Close"));
		editor.Frames(3);

		// The first guess goes by the name. What the clip already starts with in the graph gets no second meaning.
		ask("Wave");
		CHECK(ProbeText("UseClip.As.Gesture") == "Chosen");
		CHECK(ProbeText("UseClip.Parameter") == "Wave2");
		REQUIRE(editor.Click("UseClip.Cancel"));
		editor.Frames(3);
		// Sitting down is a state, plays once and stays; Enter in the name it came with is enough.
		ask("Sitting");
		CHECK(ProbeText("UseClip.As.Staying") == "Chosen");
		REQUIRE(editor.Click("UseClip.Parameter"));
		editor.Frames(2);
		editor.Harness.SetKey(ImGuiKey_Enter, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, false);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Result").has_value(); }));
		CHECK(ProbeText("UseForMovement.Result") == "Sitting plays once and the character stays in its last pose while the switch Sitting is on, then it goes back to Move.");
		CHECK_MESSAGE(ProbeText("UseForMovement.Script").find("SetBool(\"Sitting\", false);") != std::string::npos, ProbeText("UseForMovement.Script"));
		REQUIRE(editor.Click("UseForMovement.Close"));
		editor.Frames(3);
		for (int step = 0; step < 4; step++)
			editor.Run("edit.undo");
		CHECK(getDocument() == before);

		// Two characters of the model: the question says which one, and the clip goes where it was chosen.
		editor.Run("animgraph.create", { { "path", "Animations/Second.stanimator" } });
		const nlohmann::json model = editor.Run("animation.info", { { "asset", "Models/Robot/RobotExpressive.glb" } });
		editor.Run("entity.create", { { "name", "Twin" }, { "components", { { "Animator", { { "Controller", "Animations/Second.stanimator" }, { "Skeleton", model["skeletons"][0]["asset"] } } } } } });
		ask("Dance");
		CHECK(ProbeText("UseClip.As.Staying") == "Chosen");
		const std::string first = ProbeText("UseClip.Target");
		const std::string other = first.find("Robot.") != std::string::npos ? "Second" : "Robot";
		REQUIRE(editor.Click("UseClip.Controller"));
		editor.Frames(2);
		REQUIRE(editor.Click("UseClip.Controller." + other));
		editor.Frames(2);
		CHECK(ProbeText("UseClip.Target") != first);
		if (other == "Robot")
		{
			REQUIRE(editor.Click("UseClip.Controller"));
			editor.Frames(2);
			REQUIRE(editor.Click("UseClip.Controller.Second"));
			editor.Frames(2);
		}
		CHECK(ProbeText("UseClip.Target") == "On Twin, in the graph Second.");
		REQUIRE(editor.Click("UseClip.Confirm"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Result").has_value(); }));
		CHECK(getDocument() == before);
		CHECK(editor.Run("animgraph.info", { { "controller", "Animations/Second.stanimator" } })["document"]["Graph"]["Nodes"].size() == 1);
	}

	TEST_CASE("One side of today's sample replaced: the other keeps the sample's step until Use StrafeRight Too, and a step ahead asks nothing of the script")
	{
		EditorOptions options;
		options.ProjectPath = MakeProject(true);
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, options);
		OpenCourse(editor);
		Inspect(editor, "StrafeLeft");
		REQUIRE(editor.Click("AssetInspector.UseForMovement"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.OtherSide").has_value(); }));
		CHECK(ProbeText("UseForMovement.Result") == "StrafeLeft plays while the character moves left, in place of StepLeft.");
		CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.Note.0").has_value());
		// The sample's player strafes: nothing is asked but to hold the button.
		CHECK(ProbeText("UseForMovement.Strafe.Ready").find("hold the right mouse button") != std::string::npos);
		editor.Frames(3);
		REQUIRE(editor.Click("UseForMovement.OtherSide"));
		REQUIRE(editor.FramesUntil([]() { return !UI::ItemProbe::Find("UseForMovement.OtherSide").has_value(); }));
		CHECK(ProbeText("UseForMovement.Result") == "StrafeRight plays while the character moves right, in place of StepRight.");
		REQUIRE(editor.Click("UseForMovement.Close"));
		editor.Frames(3);

		// Ahead: any script moves a character so.
		Inspect(editor, "Stride");
		REQUIRE(editor.Click("AssetInspector.UseForMovement"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Result").has_value(); }));
		CHECK(ProbeText("UseForMovement.Result") == "Stride plays while the character moves forward, in place of Walking.");
		for (const char* probe : { ".Why", ".Ready", ".Update", ".ShowLines", ".AddAim" })
			CHECK_FALSE(UI::ItemProbe::Find(std::string("UseForMovement.Strafe") + probe).has_value());
		// And the game is a click away.
		editor.Frames(3);
		REQUIRE(editor.Click("UseForMovement.Play"));
		REQUIRE(editor.FramesUntil([&]() { return editor.Context().IsPlaying() || editor.Context().GetScriptBuilder().IsRunning(); }));
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.Result").has_value());
		editor.Context().CancelScriptBuild();
		editor.Context().Stop();
	}

	TEST_CASE("Lines somebody pasted into a changed script are noticed, and the action Aim they read is added at a click, its map with it")
	{
		for (const bool hasMap : { true, false })
		{
			CAPTURE(hasMap);
			EditorOptions options;
			options.ProjectPath = MakeProject();
			const std::filesystem::path code = options.ProjectPath / "Scripts" / "ThirdPersonPlayer.cpp";
			const std::string changed = *FileSystem::ReadText(code) + "// A change of my own\n";
			REQUIRE(FileSystem::WriteText(code, changed));
			if (!hasMap)
			{
				const std::filesystem::path project = options.ProjectPath / "ThirdPerson.stproj";
				std::optional<nlohmann::json> document = JsonUtils::Parse(*FileSystem::ReadText(project));
				REQUIRE(document);
				nlohmann::json& maps = document->at("Settings").at("Input.Actions").at("Value").at("Maps");
				REQUIRE(std::erase_if(maps.get_ref<nlohmann::json::array_t&>(), [](const nlohmann::json& map) { return map.at("Name") == "Gameplay"; }) == 1);
				REQUIRE(FileSystem::WriteText(project, JsonUtils::Dump(*document, 1, '\t')));
			}
			HarnessEditor editor({ ImVec2(1600.0f, 1200.0f), 1.0f }, options);
			OpenCourse(editor);
			Inspect(editor, "StrafeLeft");
			REQUIRE(editor.Click("AssetInspector.UseForMovement"));
			REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Strafe.ShowLines").has_value(); }));
			CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.Strafe.Update").has_value());
			editor.Frames(3);
			REQUIRE(editor.Click("UseForMovement.Strafe.ShowLines"));
			REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Strafe.Copy").has_value(); }));
			editor.Frames(3);
			REQUIRE(editor.Click("UseForMovement.Strafe.Close"));
			REQUIRE(editor.FramesUntil([]() { return !UI::ItemProbe::Find("UseForMovement.Strafe.Copy").has_value(); }));

			// In another program, which tells the editor nothing. The person comes back with the mouse.
			REQUIRE(FileSystem::WriteText(code, changed + "/*\n" + std::string(PlayerStrafe::c_Lines) + "*/\n"));
			const std::optional<UI::ItemProbe::Item> result = UI::ItemProbe::Find("UseForMovement.Result");
			REQUIRE(result);
			editor.Harness.MoveMouse(result->GetCenter());
			REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Strafe.AddAim").has_value(); }, std::chrono::seconds(30)));
			CHECK(ProbeText("UseForMovement.Strafe.Why").find("reads the input action Aim (Gameplay/Aim)") != std::string::npos);
			editor.Frames(3);
			REQUIRE(editor.Click("UseForMovement.Strafe.AddAim"));
			REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Strafe.Ready").has_value(); }));
			CHECK(ProbeText("UseForMovement.Strafe.Ready").find("hold the right mouse button or the left trigger (Aim)") != std::string::npos);
			CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.Strafe.Updated").has_value()); // Nobody updated anything
		}
	}

	TEST_CASE("The script updated while the game runs is built for it, and the graph's panel says when the game has it, or why not")
	{
		EditorOptions options;
		options.ProjectPath = MakeProject();
		ScriptBuildSettings build = ScriptBuildSettings::GetEngineDefaults();
		build.CMake = GetTestExecutablePath();
		options.ScriptBuild = build;
		const std::filesystem::path module = [&]()
		{
			const Ref<Project> project = Project::Load(options.ProjectPath / "ThirdPerson.stproj");
			REQUIRE(project);
			return project->GetScriptModulePath();
		}();
		// A module stands in for the project's built one: which classes it has plays no part here.
		REQUIRE(FileSystem::CreateDirectories(module.parent_path()));
		REQUIRE(FileSystem::Copy(GetTestScriptModule(STRATA_TEST_SCRIPTS_API), module));
		HarnessEditor editor({ ImVec2(1600.0f, 1200.0f), 1.0f }, options);
		OpenCourse(editor);
		editor.Run("play.start", { { "build", false } });
		Inspect(editor, "StrafeLeft");
		REQUIRE(editor.Click("AssetInspector.UseForMovement"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Strafe.Update").has_value(); }));
		CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.Play").has_value()); // It plays
		editor.Frames(3);

		// The build fails first: the game keeps its old script, and the person is told so.
		{
			ScopedEnvironmentVariable fakeCMake("STRATA_TEST_FAKE_CMAKE", "fail");
			REQUIRE(editor.Click("UseForMovement.Strafe.Update"));
			REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Strafe.Building").has_value(); }));
			REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Strafe.BuildFailed").has_value(); }, std::chrono::seconds(60)));
			CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.Strafe.Ready").has_value());
			CHECK(UI::ItemProbe::Find("UseForMovement.Strafe.Problems").has_value());
		}
		{
			ScopedEnvironmentVariable fakeCMake("STRATA_TEST_FAKE_CMAKE", "succeed");
			editor.Frames(3);
			REQUIRE(editor.Click("UseForMovement.Strafe.Build"));
			REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UseForMovement.Strafe.Ready").has_value(); }, std::chrono::seconds(60)));
			CHECK(ProbeText("UseForMovement.Strafe.Ready").find("The running game has it: hold the right mouse button") != std::string::npos);
		}
		CHECK(editor.Context().IsPlaying());
		editor.Run("play.stop");
	}
}
