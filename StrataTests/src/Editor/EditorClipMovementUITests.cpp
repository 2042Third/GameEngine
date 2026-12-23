#include <doctest/doctest.h>

#include "Animation/RobotGaitKeys.h"
#include "Editor/HarnessEditor.h"
#include "TestHelpers.h"

#include "Editor/AnimationGraphNavigation.h"
#include "Panels/AnimationGraphPanel.h"
#include "UI/ItemProbe.h"

#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneServices.h>

#include <algorithm>
#include <cmath>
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

}

TEST_SUITE("Editor.UI.AnimationGraph.Movement")
{
	TEST_CASE("Use for Movement puts a clip into the character's graph, whose panels tell its pace and that its script never lets it strafe")
	{
		std::string error;
		EditorOptions options;
		options.ProjectPath = CopySampleProject("ThirdPerson", &error);
		REQUIRE_MESSAGE(!options.ProjectPath.empty(), error);
		WriteRobotClips(options.ProjectPath, { CreateRobotGait("StrafeLeft", { .Velocity = glm::vec2(2.5f, 0.0f), .Lift = 0.4f }), CreateMirroredClip("StrafeRight", "StrafeLeft") });
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, options);
		editor.Run("scene.open", { { "scene", "Scenes/Course.stscene" } });
		REQUIRE(editor.FramesUntil([&]() { return !editor.Context().IsSceneLoading(); }));
		LoadAllAssets(*editor.Context().GetAssetManager());
		const AssetHandle graph = *UUIDFromJson(editor.Run("asset.info", { { "asset", "Animations/Robot.stanimator" } })["asset"]);

		// The one graph a character of the scene plays with this model takes the clip at a click.
		REQUIRE(editor.Context().SetInspectedAsset(*UUIDFromJson(nlohmann::json(FindClip(editor, "StrafeLeft")))));
		editor.Layer->GetPanels().Focus(EditorPanels::c_AssetInspector);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.UseForMovement").has_value(); }));
		REQUIRE(editor.Click("AssetInspector.UseForMovement"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.UseForMovement.Result").has_value(); }));
		CHECK(ProbeText("AssetInspector.UseForMovement.Result").find("StrafeLeft plays while the character moves left, at 2.00 times its own speed") != std::string::npos);
		CHECK(editor.Context().GetUndoStack().CanUndo());
		REQUIRE(editor.Click("AssetInspector.UseForMovement.ShowGraph"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.Show.AnimationGraphProperties").has_value(); }));
		CHECK(editor.Context().GetInspectedAsset() == graph);

		// The node that matches the ground tells how fast that makes it play.
		AnimationGraphPanel* panel = editor.Layer->GetPanels().Get<AnimationGraphPanel>(EditorPanels::c_AnimationGraph);
		REQUIRE(panel);
		const Ref<AnimationController> controller = AssetManager::LoadAssetSync<AnimationController>(graph);
		REQUIRE(controller);
		const std::optional<AnimationGraphNavigation::Target> walkClip = AnimationGraphNavigation::FindItem(*controller->GetGraphData(), "WalkClip");
		REQUIRE(walkClip);
		panel->GetState().Navigate(*walkClip);
		editor.Layer->GetPanels().Focus(AnimationGraphPanels::c_Properties);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.Properties.WalkClip.MatchedSpeed").has_value(); }));
		CHECK(ProbeText("AnimationGraph.Properties.WalkClip.MatchedSpeed") == "Plays at 2.03 times the clip's own speed on the scene's character (scale 0.40)");

		// What the parameters follow is told and changed in their table.
		editor.Layer->GetPanels().Focus(AnimationGraphPanels::c_Parameters);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.Parameters.Speed.Fill").has_value(); }));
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
		const glm::vec3 ahead(0.0f, 0.0f, -1.0f);
		const glm::vec3 right(1.0f, 0.0f, 0.0f);
		walk(2.5f, ahead, ahead);
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.AlwaysTurns").has_value());
		walk(2.5f, -ahead, -ahead);
		CHECK(UI::ItemProbe::Find("AnimationGraph.AlwaysTurns").has_value());
		// Once it moves aside without turning, the graph shows its steps and the hint goes.
		walk(1.5f, right, ahead);
		CHECK_FALSE(UI::ItemProbe::Find("AnimationGraph.AlwaysTurns").has_value());
		editor.Run("play.stop");
	}
}
