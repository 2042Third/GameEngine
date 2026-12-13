#include <doctest/doctest.h>

#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/SceneCursor.h"
#include "Editor/UndoStack.h"
#include "TestHelpers.h"

#if defined(STRATA_TESTS_HAVE_CLI)
#include "CLI/McpToolsets.h"
#endif

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Math/Math.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	struct ArrayHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;

		explicit ArrayHarness(const std::string& name)
		{
			const std::filesystem::path directory = CreateTemporaryDirectory(name) / "Game";
			Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			EditorCommandResult result = Commands.Execute(Context, name, parameters);
			INFO(name, ": ", result.Error);
			REQUIRE(result.Success);
			REQUIRE_FALSE(result.IsPending());
			return result.Value;
		}

		EditorCommandResult TryRun(std::string_view name, const nlohmann::json& parameters)
		{
			return Commands.Execute(Context, name, parameters);
		}

		Scene& GetScene() { return *Context.GetActiveScene(); }

		Entity Find(const nlohmann::json& id)
		{
			const std::optional<UUID> uuid = UUIDFromJson(id);
			REQUIRE(uuid);
			Entity entity = GetScene().GetEntityByUUID(*uuid);
			REQUIRE(entity);
			return entity;
		}

		// A built-in cube placed, turned (degrees) and scaled, optionally under a parent.
		nlohmann::json CreateCube(const std::string& name, const glm::vec3& position, const glm::vec3& rotation = glm::vec3(0.0f),
			const glm::vec3& scale = glm::vec3(1.0f), const nlohmann::json& parent = nullptr)
		{
			nlohmann::json parameters = { { "name", name }, { "components", {
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } },
				{ "Transform", { { "Translation", { position.x, position.y, position.z } }, { "Rotation", { rotation.x, rotation.y, rotation.z } },
					{ "Scale", { scale.x, scale.y, scale.z } } } } } } };
			if (!parent.is_null())
				parameters["parent"] = parent;
			return Run("entity.create", parameters)["id"];
		}

		glm::vec3 GetPosition(const nlohmann::json& id) { return glm::vec3(GetScene().GetWorldTransform(Find(id))[3]); }
	};

}

TEST_SUITE("Editor.Array")
{
	TEST_CASE("entity.array with a gap of 0 lays a turned plank's copies end to end along it, keeping them instances of its prefab, in one undo step")
	{
		ArrayHarness harness("ArrayPlank");
		const nlohmann::json source = harness.CreateCube("Plank", glm::vec3(1.0f, 0.5f, -2.0f), glm::vec3(10.0f, 30.0f, 0.0f), glm::vec3(2.0f, 0.2f, 0.5f));
		const nlohmann::json prefab = harness.Run("prefab.create", { { "entities", { source } }, { "path", "Prefabs/Plank.stprefab" } })["asset"];
		const nlohmann::json plank = harness.Run("prefab.instantiate", { { "prefab", prefab }, { "components", { { "Transform", {
			{ "Translation", { 1.0, 0.5, -2.0 } }, { "Rotation", { 10.0, 30.0, 0.0 } }, { "Scale", { 2.0, 0.2, 0.5 } } } } } } })["id"];
		Scene& scene = harness.GetScene();
		REQUIRE(harness.Find(plank).HasComponent<PrefabInstanceComponent>());
		const PrefabInstanceComponent link = harness.Find(plank).GetComponent<PrefabInstanceComponent>();
		const size_t entities = scene.GetEntityCount();
		const size_t steps = harness.Context.GetUndoStack().GetHistory().size();

		const nlohmann::json result = harness.Run("entity.array", { { "entities", { plank } }, { "count", 3 }, { "gap", 0.0 } });
		REQUIRE(result["entities"].size() == 3);
		CHECK(result["count"] == 3);
		CHECK(result["id"] == result["entities"][0]);
		CHECK(scene.GetEntityCount() == entities + 3);
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == steps + 1);

		const glm::mat4 world = scene.GetWorldTransform(harness.Find(plank));
		const glm::vec3 along = glm::normalize(glm::vec3(world[0]));
		const glm::quat rotation = harness.Find(plank).GetComponent<TransformComponent>().Rotation;
		for (size_t index = 0; index < 3; index++)
		{
			CAPTURE(index);
			const nlohmann::json& copy = result["entities"][index];
			// Its center 2 m further along the plank's own X than the one before: the ends touch.
			CHECK(Math::IsNearlyEqual(harness.GetPosition(copy), glm::vec3(world[3]) + along * (2.0f * static_cast<float>(index + 1)), 1e-4f));
			const TransformComponent& transform = harness.Find(copy).GetComponent<TransformComponent>();
			CHECK(Math::IsNearlyEqual(transform.Rotation, rotation, 1e-5f));
			CHECK(Math::IsNearlyEqual(transform.Scale, glm::vec3(2.0f, 0.2f, 0.5f), 1e-5f));
			REQUIRE(harness.Find(copy).HasComponent<PrefabInstanceComponent>());
			CHECK(harness.Find(copy).GetComponent<PrefabInstanceComponent>().Prefab == link.Prefab);
			CHECK(harness.Find(copy).GetComponent<PrefabInstanceComponent>().PrefabEntityID == link.PrefabEntityID);
		}

		REQUIRE(harness.Context.Undo());
		CHECK(scene.GetEntityCount() == entities);
		REQUIRE(harness.Context.Redo());
		CHECK(scene.GetEntityCount() == entities + 3);
	}

	TEST_CASE("entity.array turns the copies about the 3D cursor or the first origin, and moves by an offset in the world")
	{
		ArrayHarness harness("ArrayRing");
		const nlohmann::json column = harness.CreateCube("Column", glm::vec3(2.0f, 0.0f, 0.0f));
		harness.Context.GetSceneCursor().Position = glm::vec3(0.0f);
		const nlohmann::json ring = harness.Run("entity.array", { { "entities", { column } }, { "count", 3 }, { "rotation", { 0.0, 90.0, 0.0 } },
			{ "around", "cursor" } });
		REQUIRE(ring["entities"].size() == 3);
		const glm::vec3 expected[] = { glm::vec3(0.0f, 0.0f, -2.0f), glm::vec3(-2.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 2.0f) };
		for (size_t index = 0; index < 3; index++)
		{
			CAPTURE(index);
			CHECK(Math::IsNearlyEqual(harness.GetPosition(ring["entities"][index]), expected[index], 1e-5f));
			const glm::quat turn = Math::EulerDegreesToQuat(glm::vec3(0.0f, 90.0f * static_cast<float>(index + 1), 0.0f));
			const glm::quat rotation = harness.Find(ring["entities"][index]).GetComponent<TransformComponent>().Rotation;
			CHECK(std::abs(std::abs(glm::dot(rotation, turn)) - 1.0f) < 1e-5f);
		}

		// An offset with a turn about the first entity's origin: each copy turns in place and steps along the world's Z.
		const nlohmann::json row = harness.Run("entity.array", { { "entities", { column } }, { "count", 2 }, { "offset", { 0.0, 0.0, 1.5 } },
			{ "rotation", { 0.0, 15.0, 0.0 } } });
		CHECK(Math::IsNearlyEqual(harness.GetPosition(row["entities"][0]), glm::vec3(2.0f, 0.0f, 1.5f), 1e-5f));
		CHECK(Math::IsNearlyEqual(harness.GetPosition(row["entities"][1]), glm::vec3(2.0f, 0.0f, 3.0f), 1e-5f));
	}

	TEST_CASE("entity.array keeps a group's layout, puts each original's copies right after it and names them as duplicates")
	{
		ArrayHarness harness("ArrayGroup");
		const nlohmann::json shelf = harness.Run("entity.create", { { "name", "Shelf" } })["id"];
		const nlohmann::json left = harness.CreateCube("Post", glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), shelf);
		const nlohmann::json right = harness.CreateCube("Board", glm::vec3(3.0f, 0.0f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f), shelf);
		const nlohmann::json last = harness.CreateCube("Last", glm::vec3(6.0f, 0.0f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f), shelf);
		const nlohmann::json result = harness.Run("entity.array", { { "entities", { left, right } }, { "count", 2 }, { "offset", { 0.0, 2.0, 0.0 } } });
		REQUIRE(result["entities"].size() == 4);
		// Copy by copy, original by original.
		CHECK(Math::IsNearlyEqual(harness.GetPosition(result["entities"][0]), glm::vec3(0.0f, 2.0f, 0.0f), 1e-5f));
		CHECK(Math::IsNearlyEqual(harness.GetPosition(result["entities"][1]), glm::vec3(3.0f, 2.0f, 0.0f), 1e-5f));
		CHECK(Math::IsNearlyEqual(harness.GetPosition(result["entities"][2]), glm::vec3(0.0f, 4.0f, 0.0f), 1e-5f));
		CHECK(Math::IsNearlyEqual(harness.GetPosition(result["entities"][3]), glm::vec3(3.0f, 4.0f, 0.0f), 1e-5f));
		std::vector<std::string> names;
		for (const Entity child : harness.Find(shelf).GetChildren())
			names.push_back(child.GetName());
		CHECK(names == std::vector<std::string> { "Post", "Post (1)", "Post (2)", "Board", "Board (1)", "Board (2)", "Last" });
		CHECK(harness.Find(result["entities"][0]).GetParent() == harness.Find(shelf));
	}

	TEST_CASE("entity.array is an edit agents reach through the scene toolset")
	{
		EditorCommandRegistry commands;
		const EditorCommand* command = commands.Find("entity.array");
		REQUIRE(command);
		CHECK(command->Kind == EditorCommandKind::Edit);
		CHECK_FALSE(command->MayDefer);
		CHECK(command->Parameters["required"] == nlohmann::json::array({ "entities", "count" }));
#if defined(STRATA_TESTS_HAVE_CLI)
		CHECK(CLI::McpToolsets::GetGroupToolset("entity.array") == "scene");
		CHECK_FALSE(CLI::McpToolsets::IsCore("entity.array"));
#endif
	}

	TEST_CASE("entity.array refuses what it cannot lay out, changing nothing")
	{
		ArrayHarness harness("ArrayRefused");
		const nlohmann::json cube = harness.CreateCube("Cube", glm::vec3(0.0f));
		const nlohmann::json empty = harness.Run("entity.create", { { "name", "Empty" } })["id"];
		Scene& scene = harness.GetScene();
		const size_t entities = scene.GetEntityCount();
		const size_t steps = harness.Context.GetUndoStack().GetHistory().size();
		const auto refused = [&](const nlohmann::json& parameters, const std::string& reason)
		{
			const EditorCommandResult result = harness.TryRun("entity.array", parameters);
			CAPTURE(parameters.dump());
			CHECK_FALSE(result.Success);
			CHECK(result.Error.find(reason) != std::string::npos);
			CHECK(scene.GetEntityCount() == entities);
			CHECK(harness.Context.GetUndoStack().GetHistory().size() == steps);
		};
		refused({ { "entities", { cube } }, { "count", 2 } }, "Give an 'offset', a 'gap' or a 'rotation'");
		refused({ { "entities", { cube } }, { "count", 2 }, { "offset", { 1.0, 0.0, 0.0 } }, { "gap", 0.0 } }, "not both");
		refused({ { "entities", { cube } }, { "offset", { 1.0, 0.0, 0.0 } } }, "count");
		refused({ { "entities", { cube } }, { "count", 0 }, { "offset", { 1.0, 0.0, 0.0 } } }, "count");
		refused({ { "entities", { cube } }, { "count", 2 }, { "gap", -1.0 } }, "'gap' must leave the copies apart");
		refused({ { "entities", { cube } }, { "count", 2 }, { "offset", { 1.0, "x", 0.0 } } }, "'offset' must be three finite numbers");
		refused({ { "entities", { cube } }, { "count", 2 }, { "gap", 0.0 }, { "axis", "w" } }, "'axis'");
		refused({ { "entities", { cube } }, { "count", 2 }, { "rotation", { 0.0, 10.0, 0.0 } }, { "around", "pivot" } }, "'around'");
		refused({ { "entities", { empty } }, { "count", 2 }, { "gap", 0.0 } }, "Nothing to measure");
		// A step that goes nowhere would stack every copy on the original.
		refused({ { "entities", { cube } }, { "count", 2 }, { "offset", { 0.0, 0.0, 0.0 } } }, "that is not zero");
		refused({ { "entities", { cube } }, { "count", 2 }, { "rotation", { 0.0, 0.0, 0.0 } } }, "that is not zero");
		refused({ { "entities", { cube } }, { "count", 2 }, { "offset", { 0.0, 0.0, 0.0 } }, { "rotation", { 0.0, 360.0, 0.0 } } }, "that is not zero");
	}

	TEST_CASE("entity.array lays a gap along the entity's own Y, or along the world's Y through its turned bounds")
	{
		ArrayHarness harness("ArrayAxes");
		// A plank 2 by 0.5 by 1, turned 90 degrees about Z: its own X points up the world's Y, its own Y along the world's -X.
		const nlohmann::json plank = harness.CreateCube("Plank", glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, 90.0f), glm::vec3(2.0f, 0.5f, 1.0f));
		const nlohmann::json stacked = harness.Run("entity.array", { { "entities", { plank } }, { "count", 2 }, { "gap", 0.25 }, { "axis", "y" } });
		REQUIRE(stacked["entities"].size() == 2);
		// Along its own Y (the world's -X) by its own height plus the gap.
		CHECK(Math::IsNearlyEqual(harness.GetPosition(stacked["entities"][0]), glm::vec3(-0.75f, 0.0f, 0.0f), 1e-5f));
		CHECK(Math::IsNearlyEqual(harness.GetPosition(stacked["entities"][1]), glm::vec3(-1.5f, 0.0f, 0.0f), 1e-5f));
		REQUIRE(harness.Context.Undo());

		// Along the world's Y: its turned bounds are 2 tall there (its own X), so a step of 2.25 up.
		const nlohmann::json world = harness.Run("entity.array", { { "entities", { plank } }, { "count", 1 }, { "gap", 0.25 }, { "axis", "y" }, { "space", "world" } });
		REQUIRE(world["entities"].size() == 1);
		CHECK(Math::IsNearlyEqual(harness.GetPosition(world["entities"][0]), glm::vec3(0.0f, 2.25f, 0.0f), 1e-5f));
	}
}
