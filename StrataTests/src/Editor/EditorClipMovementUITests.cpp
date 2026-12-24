#include <doctest/doctest.h>

#include "Animation/RobotGaitKeys.h"
#include "Editor/HarnessEditor.h"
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

	std::filesystem::path MakeProject()
	{
		std::string error;
		const std::filesystem::path project = CopySampleProject("ThirdPerson", &error);
		REQUIRE_MESSAGE(!project.empty(), error);
		MakeOlderThirdPerson(project);
		WriteRobotClips(project, { CreateRobotGait("StrafeLeft", { .Velocity = glm::vec2(2.5f, 0.0f), .Lift = 0.4f }), CreateMirroredClip("StrafeRight", "StrafeLeft"),
			CreateRobotGait("Unfinished", { .Velocity = glm::vec2(2.5f, 0.0f), .Lift = 0.4f, .Cut = 0.7f }) });
		return project;
	}

	void OpenCourse(HarnessEditor& editor)
	{
		editor.Run("scene.open", { { "scene", "Scenes/Course.stscene" } });
		REQUIRE(editor.FramesUntil([&]() { return !editor.Context().IsSceneLoading(); }));
		LoadAllAssets(*editor.Context().GetAssetManager());
	}

	// Shows a clip of the robot in the Asset tab, once it says what the clip's feet do.
	void Inspect(HarnessEditor& editor, const std::string& clip)
	{
		REQUIRE(editor.Context().SetInspectedAsset(*UUIDFromJson(nlohmann::json(FindClip(editor, clip)))));
		editor.Layer->GetPanels().Focus(EditorPanels::c_AssetInspector);
		editor.Frames(3);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.UseForMovement").has_value() && UI::ItemProbe::Find("AssetInspector.Clip.Steps").has_value(); }));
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
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.UseForMovement.Result").has_value(); }));
		CHECK(ProbeText("AssetInspector.UseForMovement.Result").find("StrafeLeft plays while the character moves left, at 2.00 times its own speed") != std::string::npos);
		CHECK(editor.Context().GetUndoStack().CanUndo());
		REQUIRE(editor.Click("AssetInspector.UseForMovement.ShowGraph"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.Show.AnimationGraphProperties").has_value(); }));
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
		// With what to do about it: lines only, as the test took the sample's player off the character.
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.Strafe.Update").has_value());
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
		const std::string popup = "AssetInspector.Note.unused.use";
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find(popup + ".Result").has_value(); }));
		// Both sides at once, and not the clip that does not repeat.
		CHECK(ProbeText(popup + ".Result").find("StrafeLeft plays while the character moves left") != std::string::npos);
		CHECK(ProbeText(popup + ".Result").find("StrafeRight plays while the character moves right") != std::string::npos);
		CHECK(ProbeText(popup + ".Result").find("Unfinished") == std::string::npos);
		// The note has only that one now, which nothing said is a step, and the popup stays.
		REQUIRE(editor.FramesUntil([&]() { return !UI::ItemProbe::Find(popup).has_value(); }));
		CHECK(UI::ItemProbe::Find(popup + ".Result").has_value());

		// The lines first, as for a script somebody changed.
		REQUIRE(UI::ItemProbe::Find(popup + ".Strafe.Update").has_value());
		REQUIRE(editor.Click(popup + ".Strafe.ShowLines"));
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find(popup + ".Strafe.Copy").has_value(); }));
		editor.Frames(3);
		CHECK(ProbeText(popup + ".Strafe.Where").find("at the end of OnUpdate in Scripts/ThirdPersonPlayer.cpp (the class ThirdPersonPlayer)") != std::string::npos);
		REQUIRE(editor.Click(popup + ".Strafe.Copy"));
		CHECK(std::string(ImGui::GetClipboardText()) == std::string(PlayerStrafe::c_Lines));
		REQUIRE(editor.Click(popup + ".Strafe.AddAim"));
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find(popup + ".Strafe.HasAim").has_value(); }));
		CHECK(ProbeText(popup + ".Strafe.HasAim").find("Mouse/Right, Gamepad/LeftTrigger+") != std::string::npos);
		REQUIRE(editor.Click(popup + ".Strafe.Close"));
		REQUIRE(editor.FramesUntil([&]() { return !UI::ItemProbe::Find(popup + ".Strafe.Copy").has_value(); }));

		// One click for the sample's own.
		const std::optional<std::string> before = FileSystem::ReadText(code);
		REQUIRE(editor.Click(popup + ".Strafe.Update"));
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find(popup + ".Strafe.Ready").has_value(); }));
		CHECK(ProbeText(popup + ".Strafe.Ready").find("while Aim is held") != std::string::npos);
		CHECK_FALSE(UI::ItemProbe::Find(popup + ".Strafe.ShowLines").has_value());
		CHECK(FileSystem::ReadText(code) != before);
		editor.Run("edit.undo");
		CHECK(FileSystem::ReadText(code) == before);
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find(popup + ".Strafe.Update").has_value(); }));
		// The graph is a click away.
		REQUIRE(editor.Click(popup + ".ShowGraph"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.Show.AnimationGraphProperties").has_value(); }));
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
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.UseForMovement.Result").has_value(); }));
		CHECK(ProbeText("AssetInspector.UseForMovement.Result").find("No character in the scene") != std::string::npos);
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.UseForMovement.ShowGraph").has_value());
		ClosePopup(editor);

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
			REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.UseForMovement.Controller.Second").has_value(); }));
			CHECK(UI::ItemProbe::Find("AssetInspector.UseForMovement.Controller.Robot").has_value());
			REQUIRE(editor.Click("AssetInspector.UseForMovement.Controller.Second"));
			editor.Frames(3);
		};
		choose();
		CHECK(ProbeText("AssetInspector.UseForMovement.Result").find("It is part of the state 'Moving' now") != std::string::npos);
		CHECK(getDocument("Animations/Robot.stanimator") == first);
		const nlohmann::json second = getDocument("Animations/Second.stanimator");
		CHECK(second["Graph"]["Nodes"].size() == 1);
		ClosePopup(editor);
		// The same clip again: a toast says why not, the popup goes.
		editor.Context().GetNotifications().Clear();
		choose();
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.UseForMovement.Result").has_value());
		REQUIRE(editor.Context().GetNotifications().GetActive().size() == 1);
		CHECK(editor.Context().GetNotifications().GetActive()[0].Message.find("already moves with 'StrafeLeft'") != std::string::npos);
		CHECK(getDocument("Animations/Second.stanimator") == second);
	}
}
