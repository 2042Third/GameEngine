#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorNavMesh.h"
#include "Editor/StreamingView.h"
#include "TestHelpers.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/UUID.h>
#include <Strata/Navigation/NavMeshAsset.h>
#include <Strata/Navigation/NavigationComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/DebugDraw.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneServices.h>

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>

using namespace Strata;

namespace
{

	// A saved scene with a 20 m floor at y = 0 and a wall across it at x = 0 with a 2 m doorway at z = 0, made of static box
	// colliders, as navigation bakes them.
	struct NavigationProject
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		std::filesystem::path Directory;

		explicit NavigationProject(const std::filesystem::path& directory)
			: Directory(directory)
		{
			Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Ruin" } });
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return Tests::RunCommandToCompletion(Context, Commands, name, parameters);
		}

		EditorCommandResult Execute(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return Tests::CompleteCommand(Context, Commands.Execute(Context, name, parameters));
		}

		std::string Error(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			const EditorCommandResult result = Execute(name, parameters);
			CHECK_FALSE(result.Success);
			return result.Error;
		}

		Scene& GetScene() { return *Context.GetActiveScene(); }
		size_t GetHistorySize() { return Context.GetUndoStack().GetHistory().size(); }

		UUID AddBox(const std::string& name, const glm::vec3& center, const glm::vec3& halfExtents)
		{
			const nlohmann::json created = Run("entity.create", { { "name", name }, { "components", {
				{ "Transform", { { "Translation", { center.x, center.y, center.z } } } },
				{ "BoxCollider", { { "HalfExtents", { halfExtents.x, halfExtents.y, halfExtents.z } } } } } } });
			return *UUIDFromJson(created["id"]);
		}

		void AddRuin()
		{
			AddBox("Floor", glm::vec3(0.0f, -0.25f, 0.0f), glm::vec3(10.0f, 0.25f, 10.0f));
			AddBox("Wall North", glm::vec3(0.0f, 1.5f, 5.5f), glm::vec3(0.2f, 1.5f, 4.5f));
			AddBox("Wall South", glm::vec3(0.0f, 1.5f, -5.5f), glm::vec3(0.2f, 1.5f, 4.5f));
		}

		UUID AddSurface()
		{
			const nlohmann::json created = Run("entity.create", { { "name", "Navigation Surface" }, { "components", { { "NavMeshSurface", nlohmann::json::object() } } } });
			return *UUIDFromJson(created["id"]);
		}

		AssetHandle GetSurfaceNavMesh(UUID surface)
		{
			const Entity entity = GetScene().GetEntityByUUID(surface);
			REQUIRE(entity);
			return entity.GetComponent<NavMeshSurfaceComponent>().NavMesh;
		}
	};

	std::string IdOf(UUID id)
	{
		return UUIDToJson(id).get<std::string>();
	}

}

TEST_SUITE("Editor.Navigation")
{
	TEST_CASE("navigation.bake creates the asset next to the scene in one undo step; later bakes write it again and add none")
	{
		NavigationProject project(Tests::CreateTemporaryDirectory("NavigationBake") / "Ruin");
		project.AddRuin();
		// Without a surface there is nothing to bake.
		CHECK(project.Error("navigation.bake").find("no active NavMesh Surface") != std::string::npos);
		const UUID surface = project.AddSurface();
		// A scene never saved has no folder for its navigation mesh.
		REQUIRE_FALSE(project.Context.GetSceneHandle().IsValid());
		CHECK(project.Error("navigation.bake").find("Save the scene first") != std::string::npos);
		project.Run("scene.saveAs", { { "path", "Levels/Ruin.stscene" } });
		CHECK(project.Error("navigation.bake", { { "scope", "some" } }).find("scope") != std::string::npos);
		const nlohmann::json notSurface = project.Run("entity.create", { { "name", "Plain" } });
		CHECK(project.Error("navigation.bake", { { "entity", notSurface["id"] } }).find("has no NavMesh Surface") != std::string::npos);

		const size_t history = project.GetHistorySize();
		const nlohmann::json first = project.Run("navigation.bake");
		CHECK(first["created"] == true);
		CHECK(first["path"] == "Levels/Ruin.stnavmesh");
		CHECK(first["entity"] == IdOf(surface));
		CHECK(first["tiles"].get<uint32_t>() >= 1);
		CHECK(first["tilesBuilt"] == first["tiles"]);
		CHECK(first["polygons"].get<uint32_t>() > 0);
		const AssetHandle asset = *UUIDFromJson(first["asset"]);
		CHECK(project.GetSurfaceNavMesh(surface) == asset);
		CHECK(project.GetHistorySize() == history + 1);
		CHECK(project.Context.GetUndoStack().GetUndoName() == "Bake navigation of 'Ruin'");
		EditorAssetManager& assets = *project.Context.GetAssetManager();
		CHECK(assets.GetMetadata(asset)->Type == AssetType::NavMesh);
		CHECK(FileSystem::Exists(assets.GetAssetDirectory() / "Levels" / "Ruin.stnavmesh"));
		// The bake is published: the query cache has it at once.
		REQUIRE(project.Context.GetNavMesh().GetQuery(project.GetScene()) != nullptr);

		// A second bake writes the same asset again and adds no undo step; "stale" keeps every tile.
		const nlohmann::json second = project.Run("navigation.bake", { { "scope", "stale" } });
		CHECK(second["created"] == false);
		CHECK(second["asset"] == first["asset"]);
		CHECK(second["tilesReused"] == second["tiles"]);
		CHECK(second["tilesBuilt"] == 0);
		CHECK(project.GetHistorySize() == history + 1);
		CHECK(second["gatherMilliseconds"].get<double>() >= 0.0);
		// "all" (the default) builds every tile again.
		const nlohmann::json all = project.Run("navigation.bake", { { "scope", "all" } });
		CHECK(all["tilesBuilt"] == all["tiles"]);
		CHECK(all["tilesReused"] == 0);

		// Undo takes the asset away with its file; redo brings both back.
		project.Run("edit.undo");
		CHECK_FALSE(project.GetSurfaceNavMesh(surface).IsValid());
		CHECK_FALSE(FileSystem::Exists(assets.GetAssetDirectory() / "Levels" / "Ruin.stnavmesh"));
		project.Run("edit.redo");
		CHECK(project.GetSurfaceNavMesh(surface) == asset);
		CHECK(FileSystem::Exists(assets.GetAssetDirectory() / "Levels" / "Ruin.stnavmesh"));
	}

	TEST_CASE("navigation.status, findPath and closestPoint answer in edit mode and in play; bake and clear refuse while playing")
	{
		NavigationProject project(Tests::CreateTemporaryDirectory("NavigationQueries") / "Ruin");
		project.AddRuin();
		const UUID surface = project.AddSurface();
		project.Run("scene.saveAs", { { "path", "Ruin.stscene" } });

		// Before a bake: the surface names nothing, and queries say to bake.
		nlohmann::json status = project.Run("navigation.status");
		REQUIRE(status["surfaces"].size() == 1);
		CHECK(status["surfaces"][0]["asset"].is_null());
		CHECK(status["surfaces"][0]["state"] == "none");
		CHECK(status["surfaces"][0]["used"] == true);
		CHECK(project.Error("navigation.findPath", { { "from", { -5, 0, 0 } }, { "to", { 5, 0, 0 } } }).find("bake it") != std::string::npos);

		const nlohmann::json baked = project.Run("navigation.bake");
		status = project.Run("navigation.status");
		const nlohmann::json& entry = status["surfaces"][0];
		CHECK(entry["asset"] == baked["asset"]);
		CHECK(entry["path"] == "Ruin.stnavmesh");
		CHECK(entry["state"] == "ready");
		CHECK(entry["tiles"] == baked["tiles"]);
		CHECK(entry["polygons"] == baked["polygons"]);
		CHECK(entry["settingsChanged"] == false);
		CHECK(entry["bakedWith"]["agentRadius"].get<float>() == doctest::Approx(0.3f));
		REQUIRE(entry["lastBake"].is_object());
		CHECK(entry["lastBake"]["tilesBuilt"] == baked["tilesBuilt"]);
		CHECK(status["baking"] == false);
		project.Run("component.set", { { "entity", IdOf(surface) }, { "component", "NavMeshSurface" }, { "values", { { "AgentRadius", 0.5 } } } });
		CHECK(project.Run("navigation.status")["surfaces"][0]["settingsChanged"] == true);

		// From one side of the wall to the other: through the doorway, so the path turns there.
		const nlohmann::json path = project.Run("navigation.findPath", { { "from", { -5, 0, 5 } }, { "to", { 5, 0, 5 } } });
		CHECK(path["status"] == "complete");
		REQUIRE(path["points"].size() >= 3);
		CHECK(path["length"].get<float>() > 10.0f);
		bool throughDoor = false;
		for (const nlohmann::json& point : path["points"])
			throughDoor = throughDoor || (std::abs(point[0].get<float>()) < 0.6f && std::abs(point[2].get<float>()) < 1.0f);
		CHECK(throughDoor);
		CHECK(project.Run("navigation.findPath", { { "from", { -5, 0, 5 } }, { "to", { 50, 0, 5 } } })["status"] == "noPath");
		CHECK(project.Execute("navigation.findPath", { { "from", { 0, 0 } }, { "to", { 1, 0, 0 } } }).ErrorKind == EditorCommandError::InvalidParameters);

		const nlohmann::json closest = project.Run("navigation.closestPoint", { { "position", { -5, 1.5, -5 } } });
		CHECK(closest["found"] == true);
		CHECK(std::abs(closest["point"][1].get<float>()) < 0.3f);
		CHECK(project.Run("navigation.closestPoint", { { "position", { -5, 30, -5 } }, { "maxDistance", 1.0 } })["found"] == false);
		CHECK(project.Execute("navigation.closestPoint", { { "position", { 0, 0, 0 } }, { "maxDistance", 0.0 } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(project.Execute("navigation.closestPoint", { { "position", { 0, 0, 0 } }, { "maxDistance", 2000.0 } }).ErrorKind == EditorCommandError::InvalidParameters);

		// In play the running scene's mesh answers; bakes and clears wait for the edited scene.
		project.Run("play.start");
		CHECK(project.Run("navigation.findPath", { { "from", { -5, 0, 5 } }, { "to", { 5, 0, 5 } } })["status"] == "complete");
		CHECK(project.Error("navigation.bake").find("Stop playing") != std::string::npos);
		CHECK(project.Error("navigation.clear").find("Stop playing") != std::string::npos);
		project.Run("play.stop");

		// Clear: one undo step when the surface named an asset, none otherwise.
		const size_t history = project.GetHistorySize();
		const nlohmann::json cleared = project.Run("navigation.clear");
		CHECK(cleared["cleared"] == true);
		CHECK(cleared["previous"] == baked["asset"]);
		CHECK_FALSE(project.GetSurfaceNavMesh(surface).IsValid());
		CHECK(project.GetHistorySize() == history + 1);
		CHECK(project.Run("navigation.clear")["cleared"] == false);
		CHECK(project.GetHistorySize() == history + 1);
	}

	TEST_CASE("The Navigation overlay draws the walkable surface near the camera and nothing far away")
	{
		NavigationProject project(Tests::CreateTemporaryDirectory("NavigationOverlay") / "Ruin");
		project.AddRuin();
		project.AddSurface();
		project.Run("scene.saveAs", { { "path", "Ruin.stscene" } });
		EditorNavMesh& navMesh = project.Context.GetNavMesh();
		const ViewportDebugColors colors;
		DebugDraw debugDraw;
		// Nothing baked: nothing drawn.
		navMesh.DrawOverlay(project.GetScene(), glm::vec3(0.0f, 10.0f, 0.0f), colors, debugDraw);
		CHECK(debugDraw.IsEmpty());

		project.Run("navigation.bake");
		navMesh.DrawOverlay(project.GetScene(), glm::vec3(0.0f, 10.0f, 0.0f), colors, debugDraw);
		CHECK(navMesh.GetDrawnTileCount() >= 1);
		CHECK(navMesh.GetDrawnTriangleCount() > 0);
		CHECK(debugDraw.GetTriangleCount() == navMesh.GetDrawnTriangleCount());
		CHECK(debugDraw.GetLineCount() > 0);
		REQUIRE_FALSE(debugDraw.GetTriangles(DebugDrawDepth::Tested).empty());
		CHECK(debugDraw.GetTriangles(DebugDrawDepth::Tested)[0].Color == DebugDraw::PackColor(colors.NavMeshFill));
		CHECK(debugDraw.GetTriangles(DebugDrawDepth::OnTop).empty());

		debugDraw.Clear();
		navMesh.DrawOverlay(project.GetScene(), glm::vec3(1000.0f, 10.0f, 0.0f), colors, debugDraw);
		CHECK(navMesh.GetDrawnTileCount() == 0);
		CHECK(debugDraw.IsEmpty());

		// Off, it is still shown for a selected surface or agent while scene gizmos are on.
		const Entity surface = FindNavMeshSurface(project.GetScene());
		const Entity plain = project.GetScene().CreateEntity("Plain");
		CHECK(EditorNavMesh::IsOverlayShown(true, false, Entity()));
		CHECK_FALSE(EditorNavMesh::IsOverlayShown(false, true, Entity()));
		CHECK_FALSE(EditorNavMesh::IsOverlayShown(false, true, plain));
		CHECK(EditorNavMesh::IsOverlayShown(false, true, surface));
		CHECK_FALSE(EditorNavMesh::IsOverlayShown(false, false, surface));
		Entity agent = project.GetScene().CreateEntity("Agent");
		agent.AddComponent<NavAgentComponent>();
		CHECK(EditorNavMesh::IsOverlayShown(false, true, agent));

		// The viewport's setting turns it on.
		CHECK(project.Run("viewport.setSettings", { { "navigation", true } })["navigation"] == true);
		CHECK(project.Run("viewport.getSettings")["navigation"] == true);
	}

	TEST_CASE("A bake that the scene changes under fails without a step, keeps the surface as it was and lets the next bake run")
	{
		struct Interruption
		{
			const char* Name;
			const char* Message;
		};
		const Interruption interruptions[] = {
			{ "play", "Play started while the navigation mesh was baked" },
			{ "new scene", "Another scene was opened while the navigation mesh was baked" },
			{ "surface deleted", "was deleted while its navigation mesh was baked" },
			{ "second bake", nullptr },
		};
		for (const Interruption& interruption : interruptions)
		{
			for (const bool baked : { false, true })
			{
				const std::string name = interruption.Name;
				CAPTURE(name);
				CAPTURE(baked);
				NavigationProject project(Tests::CreateTemporaryDirectory("NavigationInterrupted") / "Ruin");
				project.AddRuin();
				const UUID surface = project.AddSurface();
				project.Run("scene.saveAs", { { "path", "Ruin.stscene" } });
				if (baked)
					project.Run("navigation.bake");
				const AssetHandle before = project.GetSurfaceNavMesh(surface);
				const size_t history = project.GetHistorySize();
				const Ref<Scene> edited = project.Context.GetEditScene();

				EditorCommandResult bake = project.Commands.Execute(project.Context, "navigation.bake", nlohmann::json::object());
				REQUIRE(bake.IsPending());
				CHECK(project.Context.GetNavMesh().IsBaking());
				size_t expectedHistory = history;
				if (name == "play")
					project.Run("play.start");
				else if (name == "new scene")
					project.Run("scene.new", { { "force", true } });
				else if (name == "surface deleted")
				{
					project.Run("entity.delete", { { "entities", { IdOf(surface) } } });
					expectedHistory++;
				}
				else
					CHECK(project.Error("navigation.bake").find("A navigation bake is running") != std::string::npos);

				bake = Tests::CompleteCommand(project.Context, std::move(bake));
				CHECK(project.Context.GetNavMesh().IsBaking() == false);
				if (interruption.Message)
				{
					CHECK_FALSE(bake.Success);
					CHECK(bake.Error.find(interruption.Message) != std::string::npos);
				}
				else
				{
					// The bake that ran on: a first bake's step.
					CHECK(bake.Success);
					expectedHistory += baked ? 0 : 1;
				}
				if (name == "new scene")
					continue;
				CHECK(project.GetHistorySize() == expectedHistory);
				if (name == "play")
					project.Run("play.stop");
				if (name == "surface deleted")
				{
					project.Run("edit.undo");
					REQUIRE(project.Context.GetEditScene() == edited);
				}
				if (interruption.Message)
					CHECK(project.GetSurfaceNavMesh(surface) == before);
				// The next bake runs.
				CHECK(project.Run("navigation.bake")["polygons"].get<uint32_t>() > 0);
			}
		}
	}

	TEST_CASE("A first bake interrupted after its file was written says where the file is and records no step")
	{
		NavigationProject project(Tests::CreateTemporaryDirectory("NavigationWritten") / "Ruin");
		project.AddRuin();
		const UUID surface = project.AddSurface();
		project.Run("scene.saveAs", { { "path", "Ruin.stscene" } });
		const size_t history = project.GetHistorySize();
		const std::filesystem::path file = project.Context.GetAssetManager()->GetAssetDirectory() / "Ruin.stnavmesh";

		// Polled without editor frames, the save's end is never delivered: the bake waits with its file written.
		EditorCommandResult bake = project.Commands.Execute(project.Context, "navigation.bake", nlohmann::json::object());
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(1);
		while (!FileSystem::Exists(file) && std::chrono::steady_clock::now() < deadline)
		{
			REQUIRE_FALSE(PollCommandResult(bake, project.Context));
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE(FileSystem::Exists(file));
		REQUIRE(bake.IsPending());
		project.Run("entity.delete", { { "entities", { IdOf(surface) } } });
		bake = Tests::CompleteCommand(project.Context, std::move(bake));
		CHECK_FALSE(bake.Success);
		CHECK(bake.Error.find("'Ruin.stnavmesh' was written") != std::string::npos);
		CHECK(project.GetHistorySize() == history + 1); // The delete's
		CHECK(FileSystem::Exists(file));
		CHECK_FALSE(project.Context.GetNavMesh().IsBaking());
	}

	TEST_CASE("navigation.bake refuses a surface naming another kind of asset, and warns of no floor and of an agent taller than a span holds")
	{
		NavigationProject project(Tests::CreateTemporaryDirectory("NavigationRefusals") / "Ruin");
		const UUID pillar = project.AddBox("Pillar", glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.1f, 1.0f, 0.1f));
		const UUID surface = project.AddSurface();
		project.Run("scene.saveAs", { { "path", "Ruin.stscene" } });

		// component.set refuses another kind of asset; a document written by hand (or an older tool) can still name one.
		CHECK(project.Error("component.set", { { "entity", IdOf(surface) }, { "component", "NavMeshSurface" },
			{ "values", { { "NavMesh", UUIDToJson(BuiltinAssets::DefaultMaterial) } } } }).find("is a Material, not a NavMesh") != std::string::npos);
		Entity entity = project.GetScene().GetEntityByUUID(surface);
		entity.GetComponent<NavMeshSurfaceComponent>().NavMesh = BuiltinAssets::DefaultMaterial;
		entity.MarkModified<NavMeshSurfaceComponent>();
		const size_t history = project.GetHistorySize();
		CHECK(project.Error("navigation.bake").find("which is not a navigation mesh of the project") != std::string::npos);
		CHECK(project.GetHistorySize() == history);
		CHECK(project.GetSurfaceNavMesh(surface) == BuiltinAssets::DefaultMaterial);
		entity.GetComponent<NavMeshSurfaceComponent>().NavMesh = AssetHandle::Null();
		entity.MarkModified<NavMeshSurfaceComponent>();

		// A 0.2 m pillar has no floor for the agent.
		const nlohmann::json bare = project.Run("navigation.bake");
		bool noFloor = false;
		for (const nlohmann::json& warning : bare["warnings"])
			noFloor = noFloor || warning.get<std::string>().find("No walkable surface was found") != std::string::npos;
		CHECK(noFloor);
		CHECK(bare["tiles"] == 0);
		project.Run("entity.delete", { { "entities", { IdOf(pillar) } } });

		// 4 m of 0.01 m cells: 400 cells, beyond Recast's 255.
		project.AddRuin();
		project.Run("component.set", { { "entity", IdOf(surface) }, { "component", "NavMeshSurface" },
			{ "values", { { "AgentHeight", 4.0 }, { "CellHeight", 0.01 } } } });
		const nlohmann::json tall = project.Run("navigation.bake");
		bool tooTall = false;
		for (const nlohmann::json& warning : tall["warnings"])
			tooTall = tooTall || warning.get<std::string>().find("Raise Cell Height to at least 0.016 m") != std::string::npos;
		CHECK(tooTall);
	}

	TEST_CASE("A Nav Door shut: findPath is partial and names it, status lists it, the overlay paints its doorway; opened, the path is complete")
	{
		NavigationProject project(Tests::CreateTemporaryDirectory("NavigationDoor") / "Ruin");
		project.AddRuin();
		project.AddSurface();
		const auto addDoor = [&project](const std::string& name, const nlohmann::json& position, const nlohmann::json& size)
		{
			const nlohmann::json created = project.Run("entity.create", { { "name", name }, { "components", { { "Transform", { { "Translation", position } } },
				{ "NavDoor", { { "Size", size } } } } } });
			return *UUIDFromJson(created["id"]);
		};
		const UUID door = addDoor("Oak Door", { 0.0, 1.05, 0.0 }, { 0.1, 2.1, 2.0 });
		project.Run("scene.saveAs", { { "path", "Ruin.stscene" } });
		const nlohmann::json query = { { "from", { -5, 0, 5 } }, { "to", { 5, 0, 5 } } };

		const nlohmann::json baked = project.Run("navigation.bake");
		CHECK(baked["doors"] == 1);
		CHECK(baked["warnings"].empty());
		const nlohmann::json shut = project.Run("navigation.findPath", query);
		CHECK(shut["status"] == "partial");
		REQUIRE(shut["door"].is_object());
		CHECK(shut["door"]["id"] == IdOf(door));
		CHECK(shut["door"]["name"] == "Oak Door");
		CHECK(shut["points"].back()[0].get<float>() < 0.0f);
		CHECK(std::abs(shut["points"].back()[2].get<float>()) < 0.3f);
		// Nothing leads off the floor, door or not.
		CHECK(project.Run("navigation.findPath", { { "from", { -5, 0, 5 } }, { "to", { 50, 0, 5 } } })["door"].is_null());

		nlohmann::json status = project.Run("navigation.status");
		REQUIRE(status["doors"].size() == 1);
		CHECK(status["doors"][0]["entity"] == IdOf(door));
		CHECK(status["doors"][0]["name"] == "Oak Door");
		CHECK(status["doors"][0]["active"] == true);
		CHECK(status["doors"][0]["open"] == false);
		CHECK(status["doors"][0]["waitDistance"] == 0.0);
		CHECK(status["doors"][0]["polygons"].get<uint32_t>() > 0);

		// The doorway in the color of its state, the rest in the surface's.
		const ViewportDebugColors colors;
		DebugDraw debugDraw;
		const auto countColor = [&](const glm::vec4& color)
		{
			debugDraw.Clear();
			project.Context.GetNavMesh().DrawOverlay(project.GetScene(), glm::vec3(0.0f, 10.0f, 0.0f), colors, debugDraw);
			CHECK(debugDraw.GetTriangleCount() == project.Context.GetNavMesh().GetDrawnTriangleCount());
			size_t count = 0;
			for (const auto& vertex : debugDraw.GetTriangles(DebugDrawDepth::Tested))
				count += vertex.Color == DebugDraw::PackColor(color) ? 1 : 0;
			return count;
		};
		CHECK(countColor(colors.NavDoorShut) > 0);
		CHECK(countColor(colors.NavDoorOpen) == 0);
		CHECK(countColor(colors.NavMeshFill) > 0);
		CHECK(EditorNavMesh::IsOverlayShown(false, true, project.GetScene().GetEntityByUUID(door)));

		// Open counts at once, without a bake, in the edited scene and in play.
		project.Run("component.set", { { "entity", IdOf(door) }, { "component", "NavDoor" }, { "values", { { "Open", true } } } });
		const nlohmann::json open = project.Run("navigation.findPath", query);
		CHECK(open["status"] == "complete");
		CHECK(open["door"].is_null());
		CHECK(countColor(colors.NavDoorShut) == 0);
		CHECK(countColor(colors.NavDoorOpen) > 0);
		project.Run("play.start");
		CHECK(project.Run("navigation.findPath", query)["status"] == "complete");
		project.Run("component.set", { { "entity", IdOf(door) }, { "component", "NavDoor" }, { "values", { { "Open", false } } } });
		CHECK(project.Run("navigation.findPath", query)["door"]["id"] == IdOf(door));
		CHECK(project.Run("navigation.status")["doors"][0]["open"] == false);
		project.Run("play.stop");
		CHECK(project.Run("navigation.findPath", query)["status"] == "complete");

		// Doors that stand on no walkable ground do nothing, and the bake says so by name.
		addDoor("Hatch", { 4.0, 8.0, 4.0 }, { 1.0, 1.0, 1.0 });
		const UUID stuck = addDoor("Cellar Door", { 0.0, 1.05, -6.0 }, { 0.1, 2.1, 1.0 });
		const nlohmann::json again = project.Run("navigation.bake", { { "scope", "stale" } });
		CHECK(again["doors"] == 1);
		REQUIRE(again["warnings"].size() == 2);
		CHECK(again["warnings"][0].get<std::string>().find("Something static stands in the doorway of the Nav Door 'Cellar Door'") == 0);
		CHECK(again["warnings"][1].get<std::string>().find("Agents take no notice of the Nav Door 'Hatch': the floor is not under its box") == 0);
		status = project.Run("navigation.status");
		for (const nlohmann::json& entry : status["doors"])
		{
			const bool works = entry["entity"] == IdOf(door);
			CHECK((entry["polygons"].get<uint32_t>() > 0) == works);
			CHECK(entry["state"] == (works ? "open" : entry["entity"] == IdOf(stuck) ? "blocked" : "otherHeight"));
			CHECK_FALSE(entry["message"].get<std::string>().empty());
		}

		// Past five, doors with one thing wrong are counted.
		for (int index = 0; index < 6; index++)
			addDoor("Skylight " + std::to_string(index), { 2.0 + index, 8.0, 4.0 }, { 0.5, 1.0, 0.1 });
		const nlohmann::json many = project.Run("navigation.bake", { { "scope", "stale" } });
		REQUIRE(many["warnings"].size() == 2);
		const std::string counted = many["warnings"][1].get<std::string>();
		CHECK(counted.find("Agents take no notice of the Nav Doors ") == 0);
		CHECK(counted.find(" and 2 more: the floor is not under their boxes") != std::string::npos);
	}

	TEST_CASE("A door made of a cube, whose collider is static, works as it stands: its box fits the cube and the cube is no wall")
	{
		NavigationProject project(Tests::CreateTemporaryDirectory("NavigationCubeDoor") / "Ruin");
		project.AddRuin();
		project.AddSurface();
		project.Run("scene.saveAs", { { "path", "Ruin.stscene" } });
		// As Create > Cube makes it: a mesh with a Box Collider and no Rigid Body, scaled into the doorway.
		const nlohmann::json cube = project.Run("entity.create", { { "name", "My Door" }, { "components", {
			{ "Transform", { { "Translation", { 0.0, 1.05, 0.0 } }, { "Scale", { 0.1, 2.1, 2.0 } } } },
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } }, { "BoxCollider", nlohmann::json::object() } } } })["id"];
		const size_t history = project.GetHistorySize();
		project.Run("component.add", { { "entity", cube }, { "component", "NavDoor" } });
		CHECK(project.GetHistorySize() == history + 1);
		const auto valuesOf = [&]() { return project.Run("component.get", { { "entity", cube }, { "component", "NavDoor" } })["values"]; };
		CHECK(valuesOf()["Size"] == nlohmann::json({ 1.0, 1.0, 1.0 }));
		CHECK(valuesOf()["Offset"] == nlohmann::json({ 0.0, 0.0, 0.0 }));
		const nlohmann::json baked = project.Run("navigation.bake");
		CHECK(baked["doors"] == 1);
		CHECK(baked["warnings"].empty());
		const nlohmann::json query = { { "from", { -5, 0, 5 } }, { "to", { 5, 0, 5 } } };
		CHECK(project.Run("navigation.findPath", query)["door"]["id"] == cube);
		project.Run("component.set", { { "entity", cube }, { "component", "NavDoor" }, { "values", { { "Open", true } } } });
		CHECK(project.Run("navigation.findPath", query)["status"] == "complete");

		// Values given are kept.
		const nlohmann::json other = project.Run("entity.create", { { "name", "Other" }, { "components", { { "BoxCollider", nlohmann::json::object() } } } })["id"];
		project.Run("component.add", { { "entity", other }, { "component", "NavDoor" }, { "values", { { "Size", { 3.0, 2.0, 0.5 } } } } });
		CHECK(project.Run("component.get", { { "entity", other }, { "component", "NavDoor" } })["values"]["Size"] == nlohmann::json({ 3.0, 2.0, 0.5 }));
	}

	TEST_CASE("A door hinged at its origin: with a box that spans half the doorway agents pass beside it, which status and bake say; navigation.fitDoor fits it")
	{
		NavigationProject project(Tests::CreateTemporaryDirectory("NavigationHingeDoor") / "Ruin");
		project.AddRuin();
		project.AddSurface();
		project.Run("scene.saveAs", { { "path", "Ruin.stscene" } });
		// Its origin on the floor at the doorway's edge, as Blender's doors have it; the panel is an entity below.
		const nlohmann::json door = project.Run("entity.create", { { "name", "Hinge Door" }, { "components", { { "Transform", { { "Translation", { 0.0, 0.0, -1.0 } } } },
			{ "NavDoor", { { "Size", { 0.1, 2.1, 1.0 } }, { "Offset", { 0.0, 1.05, 0.0 } } } } } } })["id"];
		project.Run("entity.create", { { "name", "Panel" }, { "parent", door }, { "components", { { "Transform", { { "Translation", { 0.0, 1.05, 1.0 } } } },
			{ "BoxCollider", { { "HalfExtents", { 0.05, 1.05, 1.0 } } } } } } });
		const auto stateOf = [&]() { return project.Run("navigation.status")["doors"][0]["state"].get<std::string>(); };
		const auto changedOf = [&]() { return project.Run("navigation.status")["surfaces"][0]["doorsChanged"].get<uint32_t>(); };
		CHECK(stateOf() == "notBaked");
		// Without its panel, whose collider is wider than this box and so would be a wall.
		const nlohmann::json panel = project.Run("entity.find", { { "name", "Panel" } })["entities"][0];
		project.Run("entity.setActive", { { "entity", panel }, { "active", false } });
		const nlohmann::json baked = project.Run("navigation.bake");
		CHECK(baked["doors"] == 1);
		REQUIRE(baked["warnings"].size() == 1);
		CHECK(baked["warnings"][0].get<std::string>().find("Agents pass beside the Nav Door 'Hinge Door' when shut: make its box as wide as the doorway") == 0);
		CHECK(stateOf() == "beside");
		CHECK(changedOf() == 0);
		project.Run("entity.setActive", { { "entity", panel }, { "active", true } });

		const size_t history = project.GetHistorySize();
		const nlohmann::json fitted = project.Run("navigation.fitDoor", { { "entity", door } });
		CHECK(fitted["size"][2].get<float>() == doctest::Approx(2.0f));
		CHECK(fitted["offset"][2].get<float>() == doctest::Approx(1.0f));
		CHECK(fitted["offset"][1].get<float>() == doctest::Approx(1.05f));
		CHECK(project.GetHistorySize() == history + 1);
		// Resized since the bake: a new one is due, until that is undone.
		CHECK(stateOf() == "changed");
		CHECK(changedOf() == 1);
		project.Run("edit.undo");
		CHECK(stateOf() == "beside");
		CHECK(changedOf() == 0);
		project.Run("edit.redo");
		CHECK(project.Run("navigation.bake")["warnings"].empty());
		CHECK(stateOf() == "shut");
		CHECK(project.Run("navigation.findPath", { { "from", { -5, 0, 5 } }, { "to", { 5, 0, 5 } } })["door"]["id"] == door);
		// Moved, likewise. Playing, a door that swings is not one that changed.
		project.Run("component.set", { { "entity", door }, { "component", "Transform" }, { "values", { { "Translation", { 1.0, 0.0, -1.0 } } } } });
		CHECK(stateOf() == "changed");
		project.Run("edit.undo");
		CHECK(stateOf() == "shut");
		project.Run("play.start");
		project.Run("component.set", { { "entity", door }, { "component", "Transform" }, { "values", { { "Translation", { 1.0, 0.0, -1.0 } } } } });
		CHECK(stateOf() == "shut");
		CHECK(changedOf() == 0);
		project.Run("play.stop");
		project.Run("entity.setActive", { { "entity", door }, { "active", false } });
		CHECK(stateOf() == "inactive");

		// Nothing to fit to, and no door.
		const nlohmann::json bare = project.Run("entity.create", { { "name", "Bare" }, { "components", { { "NavDoor", nlohmann::json::object() } } } })["id"];
		CHECK(project.Error("navigation.fitDoor", { { "entity", bare } }).find("no mesh and no collider") != std::string::npos);
		CHECK(project.Error("navigation.fitDoor", { { "entity", panel } }).find("has no Nav Door") != std::string::npos);
	}

	TEST_CASE("While the scene plays, the overlay draws each walking agent's way")
	{
		NavigationProject project(Tests::CreateTemporaryDirectory("NavigationAgentPaths") / "Ruin");
		project.AddRuin();
		project.AddSurface();
		project.Run("entity.create", { { "name", "Walker" }, { "components", {
			{ "Transform", { { "Translation", { -5.0, 0.0, 5.0 } } } },
			{ "NavAgent", { { "Movement", "Transform" } } } } } });
		project.Run("scene.saveAs", { { "path", "Ruin.stscene" } });
		project.Run("navigation.bake");
		EditorNavMesh& navMesh = project.Context.GetNavMesh();
		const ViewportDebugColors colors;
		DebugDraw debugDraw;
		navMesh.DrawOverlay(project.GetScene(), glm::vec3(0.0f, 10.0f, 0.0f), colors, debugDraw);
		CHECK(navMesh.GetDrawnPathCount() == 0);

		project.Run("play.start", { { "paused", true } });
		Scene& playing = *project.Context.GetActiveScene();
		INavAgentControl* agents = playing.GetService<INavAgentControl>();
		REQUIRE(agents);
		const Entity walker = playing.FindEntityByName("Walker");
		REQUIRE(walker);
		REQUIRE(agents->SetDestination(walker, { 5.0f, 0.0f, 5.0f }));
		project.Run("play.step", { { "steps", 2 } });
		debugDraw.Clear();
		navMesh.DrawOverlay(playing, glm::vec3(0.0f, 10.0f, 0.0f), colors, debugDraw);
		CHECK(navMesh.GetDrawnPathCount() == 1);
		const uint32_t pathColor = DebugDraw::PackColor(colors.NavAgentPath);
		size_t pathVertices = 0;
		for (const DebugLineVertex& vertex : debugDraw.GetLines(DebugDrawDepth::Tested))
			pathVertices += vertex.Color == pathColor ? 1 : 0;
		CHECK(pathVertices >= 4); // Through the doorway: at least two legs of two vertices
		project.Run("play.stop");
	}
}
