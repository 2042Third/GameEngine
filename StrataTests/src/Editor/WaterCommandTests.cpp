#include <doctest/doctest.h>

#include "Editor/BoxResize.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/HarnessEditor.h"
#include "Editor/PlanarReflectionFit.h"
#include "Editor/PlanarReflectionStatus.h"
#include "Panels/SceneHierarchyPanel.h"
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

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

	// That the reflection is as large as its lake, over its middle.
	void CheckMirrorsAll(Entity lake, Entity reflection)
	{
		const PlanarReflectionOrder::Plane plane = GetPlane(reflection);
		const glm::mat4& world = lake.GetScene()->GetWorldTransform(lake);
		CHECK(glm::length(plane.HalfX) == doctest::Approx(0.5f * glm::length(glm::vec3(world[0]))));
		CHECK(glm::length(plane.HalfZ) == doctest::Approx(0.5f * glm::length(glm::vec3(world[2]))));
		CHECK(glm::length(plane.Center - glm::dvec3(world[3])) < 1.0e-4);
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

	TEST_CASE("However a lake is resized, one side or both, its mirror stays as large as it, in one undo step")
	{
		WaterHarness harness("WaterResized");
		const nlohmann::json added = harness.Run("lighting.addWater", { { "translation", { 4.0, 1.0, -2.0 } } });
		const Entity lake = harness.Find(added["entity"]);
		const Entity reflection = harness.Find(added["reflection"]);
		Entity boat = harness.GetScene().CreateChildEntity(lake, "Boat"); // Any other child keeps its place
		boat.GetComponent<TransformComponent>().Translation = glm::vec3(0.25f, 0.0f, 0.1f);
		boat.MarkModified<TransformComponent>();
		const glm::vec3 boatAt(harness.GetScene().GetWorldTransform(boat)[3]);
		harness.Context.GetUndoStack().Clear();
		const nlohmann::json resizes[] = { { { "axis", "x" }, { "side", "max" }, { "size", 60.0 } }, { { "axis", "x" }, { "side", "both" }, { "size", 5.0 } },
			{ { "axis", "z" }, { "side", "min" }, { "size", 150.0 } } };
		size_t steps = 0;
		for (nlohmann::json resize : resizes)
		{
			CAPTURE(resize.dump());
			resize["entities"] = nlohmann::json::array({ added["entity"] });
			const nlohmann::json result = harness.Run("entity.resize", resize);
			CHECK(result["keptChildren"] == nlohmann::json::array({ UUIDToJson(boat.GetUUID()) }));
			CheckMirrorsAll(lake, reflection);
			CHECK(glm::length(glm::vec3(harness.GetScene().GetWorldTransform(boat)[3]) - boatAt) < 1.0e-3f);
			CHECK(harness.GetSteps() == ++steps);
		}
		CHECK(glm::length(GetPlane(reflection).HalfX) == doctest::Approx(2.5f));
		CHECK(glm::length(GetPlane(reflection).HalfZ) == doctest::Approx(75.0f));
		while (harness.GetSteps() > 0)
			harness.Run("edit.undo");
		CheckMirrorsAll(lake, reflection);
		CHECK(glm::length(GetPlane(reflection).HalfX) == doctest::Approx(10.0f));

		// A reflection that draws something itself, one turned against its parent's axes and one under an empty parent are no mirrors of a
		// surface: they keep their place as other children do.
		const auto isKept = [&](Entity parent, Entity child)
		{
			std::string error;
			const std::optional<BoxResize::Layout> layout = BoxResize::Layout::Measure(harness.GetScene(), std::vector<UUID> { parent.GetUUID() }, {}, &error);
			REQUIRE_MESSAGE(layout, error);
			const std::vector<UUID> kept = layout->GetKeptChildren();
			return std::find(kept.begin(), kept.end(), child.GetUUID()) != kept.end();
		};
		CHECK_FALSE(isKept(lake, reflection));
		Entity turning = reflection;
		turning.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(30.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		turning.MarkModified<TransformComponent>();
		CHECK(isKept(lake, reflection));
		turning.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		turning.MarkModified<TransformComponent>();
		CHECK_FALSE(isKept(lake, reflection));
		turning.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::PlaneMesh;
		CHECK(isKept(lake, reflection));
	}

	TEST_CASE("Under a parent a lake is as many meters large as asked, over the top of one that has a mesh")
	{
		WaterHarness harness("WaterParents");
		const nlohmann::json ground = harness.Run("entity.create", { { "name", "Ground" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::PlaneMesh) } } },
			{ "Transform", { { "Translation", { 0.0, 1.0, 0.0 } }, { "Scale", { 1000.0, 1.0, 500.0 } } } } } } })["id"];
		const nlohmann::json block = harness.Run("entity.create", { { "name", "Block" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } },
			{ "Transform", { { "Translation", { 30.0, 2.0, 5.0 } }, { "Scale", { 8.0, 4.0, 2.0 } } } } } } })["id"];
		const nlohmann::json empty = harness.Run("entity.create", { { "name", "Empty" }, { "components", { { "Transform", { { "Translation", { 5.0, 2.0, 1.0 } },
			{ "Scale", { 3.0, 3.0, 3.0 } } } } } } })["id"];
		struct Case
		{
			nlohmann::json Parent;
			glm::vec3 Middle;
		};
		const Case cases[] = { { ground, glm::vec3(0.0f, 1.05f, 0.0f) }, { block, glm::vec3(30.0f, 4.05f, 5.0f) }, { empty, glm::vec3(5.0f, 2.0f, 1.0f) } };
		for (const Case& parent : cases)
		{
			CAPTURE(parent.Middle.x);
			const nlohmann::json added = harness.Run("lighting.addWater", { { "parent", parent.Parent }, { "size", { 20.0, 12.0 } } });
			const Entity lake = harness.Find(added["entity"]);
			CHECK(UUIDToJson(lake.GetParent().GetUUID()) == parent.Parent);
			const glm::mat4 world = harness.GetScene().GetWorldTransform(lake);
			CHECK(glm::length(glm::vec3(world[3]) - parent.Middle) < 1.0e-3f);
			CHECK(glm::length(glm::vec3(world[0])) == doctest::Approx(20.0f));
			CHECK(glm::length(glm::vec3(world[2])) == doctest::Approx(12.0f));
			CheckMirrorsAll(lake, harness.Find(added["reflection"]));
			harness.Run("edit.undo");
		}
	}

	TEST_CASE("A lake that waits for a mesh changes nothing meanwhile, and is refused when its place is gone by then")
	{
		WaterHarness harness("WaterWaits");
		EditorContext& context = harness.Context;
		// An asset that loads anew each time stands in for a mesh that is not there yet: a mesh of the project has its size recorded.
		const AssetHandle slow = *UUIDFromJson(harness.Run("material.create", { { "path", "Materials/Slow.stmat" } })["asset"]);
		const auto addBlock = [&]()
		{
			const nlohmann::json id = harness.Run("entity.create", { { "name", "Block" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } })["id"];
			harness.Find(id).GetComponent<MeshRendererComponent>().Mesh = slow;
			harness.Find(id).MarkModified<MeshRendererComponent>();
			context.GetUndoStack().Clear();
			return id;
		};
		const auto start = [&](const nlohmann::json& parent)
		{
			context.GetAssetManager()->UnloadAsset(slow);
			const size_t count = harness.GetScene().GetEntityCount();
			EditorCommandResult pending = harness.Commands.Execute(context, "lighting.addWater", { { "parent", parent } });
			INFO(pending.Error);
			REQUIRE(pending.IsPending());
			CHECK(harness.GetScene().GetEntityCount() == count);
			CHECK(harness.GetSteps() == 0);
			CHECK_FALSE(harness.HasFile("Materials/Water.stmat"));
			return pending;
		};
		const auto refused = [&](EditorCommandResult pending, std::string_view reason)
		{
			const EditorCommandResult result = CompleteCommand(context, std::move(pending));
			CHECK_FALSE(result.Success);
			CHECK_MESSAGE(result.Error.find(reason) == 0, result.Error);
		};
		const auto unchanged = [&]()
		{
			CHECK(harness.GetScene().GetRegistry().view<PlanarReflectionComponent>().empty());
			CHECK(harness.GetSteps() == 0);
			CHECK_FALSE(harness.HasFile("Materials/Water.stmat"));
		};
		nlohmann::json block = addBlock();
		const EditorCommandResult added = CompleteCommand(context, start(block));
		REQUIRE_MESSAGE(added.Success, added.Error);
		CHECK(harness.GetSteps() == 1);
		harness.Run("edit.undo");
		context.GetUndoStack().Clear();

		// One whose mesh is missing is not waited for: the lake lies at its origin.
		const nlohmann::json broken = addBlock();
		harness.Find(broken).GetComponent<MeshRendererComponent>().Mesh = AssetHandle(UUID());
		harness.Find(broken).MarkModified<MeshRendererComponent>();
		const EditorCommandResult atOrigin = harness.Commands.Execute(context, "lighting.addWater", { { "parent", broken } });
		REQUIRE_MESSAGE(atOrigin.Success, atOrigin.Error);
		CHECK(harness.Find(atOrigin.Value["entity"]).GetComponent<TransformComponent>().Translation == glm::vec3(0.0f));
		harness.Run("edit.undo");
		context.GetUndoStack().Clear();

		EditorCommandResult adding = start(block);
		harness.GetScene().DestroyEntity(harness.Find(block));
		refused(std::move(adding), "The parent was deleted before");
		unchanged();

		block = addBlock();
		adding = start(block);
		harness.Run("play.start", { { "build", false } });
		refused(std::move(adding), "Play started before");
		harness.Run("play.stop");
		unchanged();

		// While a scene is being opened the edited one is read-only, before the command and as it waits.
		harness.Run("scene.saveAs", { { "path", "Scenes/Other.stscene" } });
		const nlohmann::json other = harness.Run("scene.info")["scene"];
		harness.Run("scene.new", { { "force", true } });
		block = addBlock();
		adding = start(block);
		EditorCommandResult opening = harness.Commands.Execute(context, "scene.open", { { "scene", other }, { "force", true } });
		REQUIRE(opening.IsPending());
		const EditorCommandResult loading = harness.Commands.Execute(context, "lighting.addWater", nlohmann::json::object());
		CHECK_FALSE(loading.Success);
		CHECK_MESSAGE(loading.Error.find("read-only") != std::string::npos, loading.Error);
		REQUIRE(CompleteCommand(context, std::move(opening)).Success);
		refused(std::move(adding), "The scene changed before");
		CHECK(harness.GetScene().GetRegistry().view<PlanarReflectionComponent>().empty());
		CHECK_FALSE(harness.HasFile("Materials/Water.stmat"));

		context.GetUndoStack().Clear();
		block = addBlock();
		adding = start(block);
		harness.Run("project.close", { { "force", true } });
		const EditorCommandResult closed = CompleteCommand(context, std::move(adding));
		CHECK_FALSE(closed.Success);
	}

	TEST_CASE("A lake never writes over a file, nor leaves a material behind when the scene is full")
	{
		WaterHarness harness("WaterFiles");
		EditorAssetManager* assets = harness.Context.GetAssetManager();
		REQUIRE(assets);
		// Files of a person's: one the registry does not list, and an asset that is no material of ours.
		const std::filesystem::path own = assets->GetAssetDirectory() / "Materials" / "Water.stmat";
		REQUIRE(FileSystem::CreateDirectories(own.parent_path()));
		const std::string bytes = "not listed, and not to be lost";
		REQUIRE(FileSystem::WriteText(own, bytes));
		const nlohmann::json second = harness.Run("material.create", { { "path", "Materials/Water 2.stmat" }, { "properties", { { "Roughness", 0.9 } } } });
		harness.Context.GetUndoStack().Clear();

		entt::registry& registry = harness.GetScene().GetRegistry();
		std::vector<entt::entity> filler(Scene::c_MaxEntities - registry.storage<entt::entity>().free_list() - 1); // Room for one of the two
		registry.create(filler.begin(), filler.end());
		const EditorCommandResult full = harness.Try("lighting.addWater", nlohmann::json::object());
		CHECK_FALSE(full.Success);
		CHECK_MESSAGE(full.Error.find("The scene is full") == 0, full.Error);
		CHECK(harness.GetSteps() == 0);
		CHECK_FALSE(harness.HasFile("Materials/Water 3.stmat"));
		registry.destroy(filler.begin(), filler.end());

		const nlohmann::json added = harness.Run("lighting.addWater");
		CHECK(added["created"] == true);
		CHECK(added["path"] == "Materials/Water 3.stmat");
		CHECK(added["material"] != second["asset"]);
		CHECK(FileSystem::ReadText(own) == bytes);
	}

	TEST_CASE("The undo step names the lake as the scene does, and nothing advises making water a mirror")
	{
		WaterHarness harness("WaterNames");
		harness.Run("lighting.addWater");
		const nlohmann::json second = harness.Run("lighting.addWater", { { "translation", { 0.0, 3.0, 0.0 } } }); // Shares the first one's material
		const std::string name = harness.Find(second["entity"]).GetName();
		CHECK(name != "Water");
		CHECK(harness.Context.GetUndoStack().GetHistory().back() == "Create '" + name + "'");

		// Seen from above water reflects a few hundredths, as water does.
		const Entity reflection = harness.Find(second["reflection"]);
		const PlanarReflectionFit::SurfaceReport report = PlanarReflectionFit::JudgeSurface(harness.GetScene(), reflection);
		CHECK(report.Rippling);
		CHECK(PlanarReflectionFit::GetReflectance(report, 1.0f) < 0.05f);
		CHECK(PlanarReflectionFit::DescribeFaint(report, 1.0f).empty());
		PlanarReflectionWatch watch;
		CHECK_FALSE(watch.Update(harness.Context, reflection, 100.0).OfferMirror);
		// The same material without ripples is a dark floor: there the advice is right.
		harness.Run("material.set", { { "material", second["material"] }, { "properties", { { "Ripples", 0.0 } } } });
		const PlanarReflectionFit::SurfaceReport still = PlanarReflectionFit::JudgeSurface(harness.GetScene(), reflection);
		CHECK_FALSE(still.Rippling);
		CHECK_FALSE(PlanarReflectionFit::DescribeFaint(still, 1.0f).empty());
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

		// Its material's last rows have a heading of their own.
		REQUIRE(editor.Context().SetInspectedAsset(lake.GetComponent<MeshRendererComponent>().Material));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Material.Section.Ripples").has_value(); }));
		CHECK(UI::ItemProbe::Find("AssetInspector.Material.Section.Ripples")->Text == "Ripples");
		REQUIRE(UI::ItemProbe::Find("AssetInspector.Material.RippleSize"));
		CHECK(UI::ItemProbe::Find("AssetInspector.Material.RippleSize")->Min.y > UI::ItemProbe::Find("AssetInspector.Material.Section.Ripples")->Min.y);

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

	TEST_CASE("The Hierarchy's Create Child > Water lays a lake of 20 meters on its parent's top, however large that is")
	{
		HarnessEditor editor({ ImVec2(1920.0f, 1080.0f), 1.0f }, WithFeatureProject("AddWaterChildUI"));
		editor.Frames(3);
		editor.Run("scene.new", { { "force", true } });
		const UUID ground = *UUIDFromJson(editor.Run("entity.create", { { "name", "Ground" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::PlaneMesh) } } },
			{ "Transform", { { "Scale", { 1000.0, 1.0, 1000.0 } } } } } } })["id"]);
		editor.Run("selection.set", { { "entities", { UUIDToJson(ground) } } });
		editor.Frames(3);
		SceneHierarchyPanel* hierarchy = editor.Layer->GetPanels().Get<SceneHierarchyPanel>(EditorPanels::c_Hierarchy);
		REQUIRE(hierarchy);
		const std::optional<SceneHierarchyPanel::RowRect> row = hierarchy->FindRowRect(ground);
		REQUIRE(row);
		editor.Harness.MoveMouse(ImVec2((row->Min.x + row->Max.x) * 0.5f, (row->Min.y + row->Max.y) * 0.5f));
		editor.Frames(2);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(2);
		REQUIRE(editor.Click("Hierarchy.CreateChild"));
		editor.Frames(3);
		editor.Harness.TypeText("water");
		editor.Frames(2);
		REQUIRE(editor.Click("Create.Water"));
		REQUIRE(editor.FramesUntil([&]() { return editor.Layer->GetCommandRunner().GetPendingCount() == 0 && editor.Context().GetPrimarySelection().GetUUID() != ground; }));
		const Entity lake = editor.Context().GetPrimarySelection();
		REQUIRE(lake);
		CHECK(lake.GetParent().GetUUID() == ground);
		const glm::mat4 world = lake.GetScene()->GetWorldTransform(lake);
		CHECK(glm::length(glm::vec3(world[0])) == doctest::Approx(20.0f));
		CHECK(glm::length(glm::vec3(world[2])) == doctest::Approx(20.0f));
		CHECK(world[3].y == doctest::Approx(0.05f));

		REQUIRE(lake.GetChildren().size() == 1);
		CheckMirrorsAll(lake, lake.GetChildren().front());
	}
}
