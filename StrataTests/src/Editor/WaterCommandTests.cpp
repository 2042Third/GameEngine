#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/HarnessEditor.h"
#include "Editor/PlanarReflectionFit.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/MaterialRipples.h>
#include <Strata/Renderer/PlanarReflectionOrder.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>
#include <string_view>

// lighting.addWater and the Create menu's Water: a lake with its material and its mirror in one step.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	struct WaterHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;

		explicit WaterHarness(const std::string& name)
		{
			const std::filesystem::path directory = CreateTemporaryDirectory(name) / "Game";
			Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
			Context.GetUndoStack().Clear();
		}

		EditorCommandResult Try(std::string_view command, const nlohmann::json& parameters)
		{
			return CompleteCommand(Context, Commands.Execute(Context, command, parameters));
		}

		nlohmann::json Run(std::string_view command, const nlohmann::json& parameters = nlohmann::json::object())
		{
			const EditorCommandResult result = Try(command, parameters);
			INFO(command, ": ", result.Error);
			REQUIRE(result.Success);
			return result.Value;
		}

		Scene& GetScene() { return *Context.GetEditScene(); }
		Entity Find(const nlohmann::json& id) { return GetScene().GetEntityByUUID(*UUIDFromJson(id)); }
		size_t GetSteps() { return Context.GetUndoStack().GetPosition(); }
		bool HasFile(const std::string& path) { return FileSystem::Exists(Context.GetAssetManager()->GetAssetDirectory() / FileSystem::FromUTF8(path)); }
	};

	PlanarReflectionOrder::Plane GetPlane(Entity reflection)
	{
		PlanarReflectionOrder::Plane plane;
		REQUIRE(PlanarReflectionOrder::MakePlane(reflection.GetScene()->GetWorldTransform(reflection), reflection.GetComponent<PlanarReflectionComponent>().Size, plane));
		return plane;
	}

}

TEST_SUITE("Editor.Water")
{
	TEST_CASE("lighting.addWater makes a rippling lake with its material and a mirror as large as it, in one step")
	{
		WaterHarness harness("Water");
		const size_t entities = harness.GetScene().GetEntityCount();
		const nlohmann::json added = harness.Run("lighting.addWater", { { "translation", { 40.0, 1.5, -3.0 } } });
		CHECK(harness.GetSteps() == 1);
		CHECK(harness.GetScene().GetEntityCount() == entities + 2);
		CHECK(added["created"] == true);
		CHECK(added["path"] == "Materials/Water.stmat");
		CHECK(harness.HasFile("Materials/Water.stmat"));

		const Entity lake = harness.Find(added["entity"]);
		REQUIRE(lake);
		CHECK(lake.GetName() == "Water");
		const MeshRendererComponent& surface = lake.GetComponent<MeshRendererComponent>();
		CHECK(surface.Mesh == BuiltinAssets::PlaneMesh);
		CHECK(UUIDToJson(surface.Material) == added["material"]);
		CHECK_FALSE(surface.CastShadows);
		const Ref<Material> material = AssetManager::LoadAssetSync<Material>(surface.Material);
		REQUIRE(material);
		CHECK(MaterialRipples::HasRipples(material->GetProperties()));

		const Entity reflection = harness.Find(added["reflection"]);
		REQUIRE(reflection);
		CHECK(reflection.GetParent() == lake);
		const PlanarReflectionOrder::Plane plane = GetPlane(reflection);
		CHECK(glm::length(plane.Center - glm::dvec3(40.0, 1.5, -3.0)) < 1.0e-4);
		CHECK(plane.Normal.y > 0.9999f);
		CHECK(glm::length(plane.HalfX) == doctest::Approx(10.0f));
		CHECK(glm::length(plane.HalfZ) == doctest::Approx(10.0f));
		// The mirror shows on the water: nothing to warn of.
		CHECK(PlanarReflectionFit::Describe(PlanarReflectionFit::JudgeSurface(harness.GetScene(), reflection)).empty());

		// Scaled, its mirror goes with it.
		harness.Run("component.set", { { "entity", added["entity"] }, { "component", "Transform" }, { "values", { { "Scale", { 300.0, 1.0, 80.0 } } } } });
		CHECK(glm::length(GetPlane(reflection).HalfX) == doctest::Approx(150.0f));
		harness.Run("edit.undo");

		// One undo takes the lake, its mirror and its material; redo brings the same ones back.
		harness.Run("edit.undo");
		CHECK(harness.GetSteps() == 0);
		CHECK(harness.GetScene().GetEntityCount() == entities);
		CHECK_FALSE(harness.HasFile("Materials/Water.stmat"));
		harness.Run("edit.redo");
		CHECK(harness.GetScene().GetEntityCount() == entities + 2);
		CHECK(harness.HasFile("Materials/Water.stmat"));
		REQUIRE(harness.Find(added["entity"]));
		CHECK(UUIDToJson(harness.Find(added["entity"]).GetComponent<MeshRendererComponent>().Material) == added["material"]);
		CHECK(harness.Context.GetAssetManager()->GetMetadata(surface.Material).has_value());
	}

	TEST_CASE("Lakes share the project's water until it is changed; a changed one stays its lake's alone")
	{
		WaterHarness harness("WaterShared");
		const nlohmann::json first = harness.Run("lighting.addWater");
		const nlohmann::json second = harness.Run("lighting.addWater", { { "size", { 5.0, 8.0 } }, { "name", "Pond" }, { "translation", { 0.0, 3.0, 0.0 } } });
		CHECK(second["created"] == false);
		CHECK(second["material"] == first["material"]);
		CHECK(harness.Find(second["entity"]).GetName() == "Pond");
		CHECK(harness.Find(second["entity"]).GetComponent<TransformComponent>().Scale == glm::vec3(5.0f, 1.0f, 8.0f));
		CHECK(harness.GetSteps() == 2);
		harness.Run("material.set", { { "material", first["material"] }, { "properties", { { "Ripples", 0.6 } } } });
		const nlohmann::json third = harness.Run("lighting.addWater", { { "translation", { 0.0, 6.0, 0.0 } } });
		CHECK(third["created"] == true);
		CHECK(third["path"] == "Materials/Water 2.stmat");
		CHECK(third["material"] != first["material"]);
		CHECK(harness.Find(third["entity"]).GetName() != "Water");
		// Undoing it leaves the first water where the first two use it.
		harness.Run("edit.undo");
		CHECK_FALSE(harness.HasFile("Materials/Water 2.stmat"));
		CHECK(harness.HasFile("Materials/Water.stmat"));
	}

	TEST_CASE("Under a parent the lake lies at its origin, and asks that make no lake change nothing")
	{
		WaterHarness harness("WaterRefused");
		const nlohmann::json valley = harness.Run("entity.create", { { "name", "Valley" }, { "components", { { "Transform", { { "Translation", { 5.0, 2.0, 1.0 } } } } } } })["id"];
		const nlohmann::json added = harness.Run("lighting.addWater", { { "parent", valley } });
		CHECK(UUIDToJson(harness.Find(added["entity"]).GetParent().GetUUID()) == valley);
		CHECK(glm::length(GetPlane(harness.Find(added["reflection"])).Center - glm::dvec3(5.0, 2.0, 1.0)) < 1.0e-4);
		harness.Run("edit.undo");
		const size_t steps = harness.GetSteps();
		const size_t entities = harness.GetScene().GetEntityCount();
		const auto refuse = [&](const nlohmann::json& parameters, std::string_view reason)
		{
			const EditorCommandResult result = harness.Try("lighting.addWater", parameters);
			CHECK_FALSE(result.Success);
			CHECK_MESSAGE(result.Error.find(reason) != std::string::npos, result.Error);
			CHECK(harness.GetSteps() == steps);
			CHECK(harness.GetScene().GetEntityCount() == entities);
			CHECK_FALSE(harness.HasFile("Materials/Water.stmat"));
		};
		refuse({ { "size", { 0.0, 5.0 } } }, "size");
		refuse({ { "size", { 5.0 } } }, "size");
		refuse({ { "size", { 5.0, 1.0e9 } } }, "size");
		refuse({ { "translation", { 1.0, 2.0 } } }, "translation");
		refuse({ { "parent", "12345" } }, "parent");
		harness.Run("play.start", { { "build", false } });
		refuse(nlohmann::json::object(), "Stop playing first");
		harness.Run("play.stop");

		EditorContext bare { EditorContextSpecification { false } };
		const EditorCommandResult result = CompleteCommand(bare, harness.Commands.Execute(bare, "lighting.addWater", nlohmann::json::object()));
		CHECK_FALSE(result.Success);
		CHECK_MESSAGE(result.Error.find("No project is open") == 0, result.Error);
	}
}

TEST_SUITE("Editor.UI.Daily.Water")
{
	TEST_CASE("Shift+A, water, Enter: a lake just above the ground under the mouse, selected, in one undo step")
	{
		HarnessEditor editor({ ImVec2(1920.0f, 1080.0f), 1.0f }, WithFeatureProject("AddWaterUI"));
		editor.Frames(3);
		editor.Run("scene.new", { { "force", true } });
		editor.Run("entity.create", { { "name", "Ground" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } },
			{ "Transform", { { "Translation", { 0.0, -0.5, 0.0 } }, { "Scale", { 200.0, 1.0, 200.0 } } } } } } });
		editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		editor.Frames(2);
		editor.HoverSceneView();
		const auto press = [&editor](ImGuiKey key)
		{
			editor.Harness.SetKey(key, true);
			editor.Frames(1);
			editor.Harness.SetKey(key, false);
			editor.Frames(1);
		};
		const size_t steps = editor.Context().GetUndoStack().GetPosition();
		editor.Harness.SetKey(ImGuiMod_Shift, true);
		press(ImGuiKey_A);
		editor.Harness.SetKey(ImGuiMod_Shift, false);
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Create.Water"));
		editor.Harness.TypeText("water");
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Create.Water"));
		CHECK(UI::ItemProbe::Find("Create.Water")->Enabled);
		CHECK_FALSE(UI::ItemProbe::Find("Create.Cube"));
		press(ImGuiKey_Enter);
		REQUIRE(editor.FramesUntil([&]() { return editor.Layer->GetCommandRunner().GetPendingCount() == 0; }));
		editor.Frames(1);
		CHECK(editor.Context().GetUndoStack().GetPosition() == steps + 1);
		const Entity lake = editor.Context().GetPrimarySelection();
		REQUIRE(lake);
		CHECK(lake.GetName() == "Water");
		CHECK(lake.GetComponent<TransformComponent>().Translation.y == doctest::Approx(0.05f)); // Above the ground's top
		REQUIRE(lake.GetChildren().size() == 1);
		CHECK(lake.GetChildren().front().HasComponent<PlanarReflectionComponent>());

		// While the game plays the item is off, as Planar Reflection's is.
		editor.RunToCompletion("play.start", { { "build", false } });
		editor.Frames(2);
		REQUIRE(editor.Click("Hierarchy.Create"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Create.Water"));
		CHECK_FALSE(UI::ItemProbe::Find("Create.Water")->Enabled);
		press(ImGuiKey_Escape);
		editor.Run("play.stop");
	}
}
