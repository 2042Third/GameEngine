#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/RoomFit.h"
#include "TestHelpers.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>

#include <cmath>
#include <filesystem>
#include <string>
#include <string_view>

using namespace Strata;

namespace
{

	// A project whose edited scene the rooms are built in (the built-in cube's triangles are what the rays meet).
	struct RoomHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;

		explicit RoomHarness(const std::string& name)
		{
			const std::filesystem::path directory = Tests::CreateTemporaryDirectory(name) / "Game";
			Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		}

		nlohmann::json Run(std::string_view command, const nlohmann::json& parameters = nlohmann::json::object())
		{
			const EditorCommandResult result = Commands.Execute(Context, command, parameters);
			INFO(command, ": ", result.Error);
			REQUIRE(result.Success);
			REQUIRE_FALSE(result.IsPending());
			return result.Value;
		}

		EditorCommandResult Try(std::string_view command, const nlohmann::json& parameters)
		{
			return Commands.Execute(Context, command, parameters);
		}

		Scene& GetScene() { return *Context.GetEditScene(); }

		// A solid box between two corners, drawn with the built-in cube.
		void AddBox(const glm::vec3& low, const glm::vec3& high, const char* name = "Wall")
		{
			Entity box = GetScene().CreateEntity(name);
			TransformComponent& transform = box.GetComponent<TransformComponent>();
			transform.Translation = 0.5f * (low + high);
			transform.Scale = high - low;
			box.MarkModified<TransformComponent>();
			box.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		}

		// A wall across the X-Y plane at z (from z0 to z1), spanning x and y, with a rectangular opening (none when its size is 0).
		void AddWallZ(float x0, float x1, float y0, float y1, float z0, float z1, const glm::vec2& openingLow = {}, const glm::vec2& openingHigh = {})
		{
			if (openingHigh.x <= openingLow.x)
			{
				AddBox({ x0, y0, z0 }, { x1, y1, z1 });
				return;
			}
			AddBox({ x0, y0, z0 }, { openingLow.x, y1, z1 });
			AddBox({ openingHigh.x, y0, z0 }, { x1, y1, z1 });
			if (openingLow.y > y0)
				AddBox({ openingLow.x, y0, z0 }, { openingHigh.x, openingLow.y, z1 });
			if (openingHigh.y < y1)
				AddBox({ openingLow.x, openingHigh.y, z0 }, { openingHigh.x, y1, z1 });
		}

		// The same across the Z-Y plane at x; the opening's coordinates are (z, y).
		void AddWallX(float z0, float z1, float y0, float y1, float x0, float x1, const glm::vec2& openingLow = {}, const glm::vec2& openingHigh = {})
		{
			if (openingHigh.x <= openingLow.x)
			{
				AddBox({ x0, y0, z0 }, { x1, y1, z1 });
				return;
			}
			AddBox({ x0, y0, z0 }, { x1, y1, openingLow.x });
			AddBox({ x0, y0, openingHigh.x }, { x1, y1, z1 });
			if (openingLow.y > y0)
				AddBox({ x0, y0, openingLow.x }, { x1, openingLow.y, openingHigh.x });
			if (openingHigh.y < y1)
				AddBox({ x0, openingHigh.y, openingLow.x }, { x1, y1, openingHigh.x });
		}

		std::string AddProbe(const glm::vec3& position)
		{
			return Run("entity.create", { { "name", "Probe" }, { "components", {
				{ "Transform", { { "Translation", { position.x, position.y, position.z } } } },
				{ "ReflectionProbe", { { "BlendDistance", 1.0 }, { "BoxProjection", false } } } } } })["id"].get<std::string>();
		}

		Entity Find(const std::string& id) { return GetScene().GetEntityByUUID(*UUIDFromJson(id)); }
	};

	// The action audit's ruin: 12 x 10 x 4 m inside, 0.4 m walls (middles at x = +-6.2 and z = +-5.2), a 0.15 m floor slab on
	// the ground (middle 0.075), a 0.4 m roof (middle 4.35), a window in the east wall and a doorway in the south wall.
	void BuildRuin(RoomHarness& harness)
	{
		harness.AddBox({ -50.0f, -1.0f, -50.0f }, { 50.0f, 0.0f, 50.0f }, "Ground");
		harness.AddBox({ -6.4f, 0.0f, -5.4f }, { 6.4f, 0.15f, 5.4f }, "Floor");
		harness.AddBox({ -6.4f, 4.15f, -5.4f }, { 6.4f, 4.55f, 5.4f }, "Roof");
		harness.AddWallX(-5.4f, 5.4f, 0.15f, 4.15f, 6.0f, 6.4f, { -1.5f, 1.2f }, { 1.5f, 2.6f });   // East, the window
		harness.AddWallX(-5.4f, 5.4f, 0.15f, 4.15f, -6.4f, -6.0f);                                  // West
		harness.AddWallZ(-6.0f, 6.0f, 0.15f, 4.15f, 5.0f, 5.4f, { -1.2f, 0.15f }, { 1.2f, 2.75f }); // South, the doorway
		harness.AddWallZ(-6.0f, 6.0f, 0.15f, 4.15f, -5.4f, -5.0f);                                  // North
	}

	// Room 1 of the puzzle audit: 12 x 12 x 4 m inside, 0.3 m walls (middles at +-6.15), a 0.3 m floor slab (top at 0) and
	// ceiling (from 4), one high window in the east wall, a cupboard against the west wall.
	void BuildRoom1(RoomHarness& harness)
	{
		harness.AddBox({ -6.3f, -0.3f, -6.3f }, { 6.3f, 0.0f, 6.3f }, "Floor");
		harness.AddBox({ -6.3f, 4.0f, -6.3f }, { 6.3f, 4.3f, 6.3f }, "Ceiling");
		harness.AddWallX(-6.3f, 6.3f, 0.0f, 4.0f, 6.0f, 6.3f, { -1.0f, 2.5f }, { 1.0f, 3.5f });
		harness.AddWallX(-6.3f, 6.3f, 0.0f, 4.0f, -6.3f, -6.0f);
		harness.AddWallZ(-6.0f, 6.0f, 0.0f, 4.0f, 6.0f, 6.3f);
		harness.AddWallZ(-6.0f, 6.0f, 0.0f, 4.0f, -6.3f, -6.0f);
		harness.AddBox({ -6.0f, 0.0f, 1.0f }, { -5.4f, 2.0f, 2.2f }, "Cupboard");
	}

	// The fitted box's faces along each world axis (the probe is not rotated): its center plus and minus its extents.
	void CheckFaces(RoomHarness& harness, const std::string& probe, const glm::vec3& low, const glm::vec3& high)
	{
		const Entity entity = harness.Find(probe);
		REQUIRE(entity);
		const glm::vec3 center = entity.GetComponent<TransformComponent>().Translation;
		const glm::vec3 extents = entity.GetComponent<ReflectionProbeComponent>().Extents;
		for (int axis = 0; axis < 3; axis++)
		{
			CAPTURE(axis);
			CHECK(std::abs(center[axis] - extents[axis] - low[axis]) <= 0.05f);
			CHECK(std::abs(center[axis] + extents[axis] - high[axis]) <= 0.05f);
		}
	}

}

TEST_SUITE("Editor.RoomFit")
{
	TEST_CASE("Fit to Room puts the ruin's faces in its walls', slab's and roof's middles, through its window and doorway")
	{
		RoomHarness harness("RoomFitRuin");
		BuildRuin(harness);
		// At the window's height and in front of the doorway: the +X and +Z axes leave through the openings.
		const std::string probe = harness.AddProbe({ 0.5f, 1.7f, 0.3f });
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		const nlohmann::json fit = harness.Run("lighting.fitProbe", { { "entity", probe } });
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps + 1);
		CheckFaces(harness, probe, { -6.2f, 0.075f, -5.2f }, { 6.2f, 4.35f, 5.2f });
		const ReflectionProbeComponent& component = harness.Find(probe).GetComponent<ReflectionProbeComponent>();
		CHECK(component.BoxProjection);
		// The blend comes from the thinnest of the six: the 0.15 m slab, whose surface keeps the probe's full weight.
		CHECK(component.BlendDistance == doctest::Approx(0.8f * 0.075f).epsilon(0.05));
		const float floorInside = 0.15f - (harness.Find(probe).GetComponent<TransformComponent>().Translation.y - component.Extents.y);
		CHECK(floorInside >= component.BlendDistance);
		REQUIRE(fit["faces"].size() == 6);
		for (const nlohmann::json& face : fit["faces"])
		{
			CAPTURE(face.dump());
			CHECK(face["rays"].get<int>() >= 3);
		}
		CHECK(fit["faces"][3]["thickness"].get<float>() == doctest::Approx(0.15f).epsilon(0.05)); // The slab, under it the ground
		CHECK(fit["faces"][0]["thickness"].get<float>() == doctest::Approx(0.4f).epsilon(0.05));

		// One undo step returns the probe as it was.
		harness.Run("edit.undo");
		const Entity restored = harness.Find(probe);
		CHECK(restored.GetComponent<TransformComponent>().Translation == glm::vec3(0.5f, 1.7f, 0.3f));
		CHECK(restored.GetComponent<ReflectionProbeComponent>().Extents == glm::vec3(5.0f));
		CHECK(restored.GetComponent<ReflectionProbeComponent>().BlendDistance == 1.0f);
		CHECK_FALSE(restored.GetComponent<ReflectionProbeComponent>().BoxProjection);
	}

	TEST_CASE("Fit to Room puts Room 1's faces in its walls', floor slab's and ceiling's middles past a cupboard")
	{
		RoomHarness harness("RoomFitRoom1");
		BuildRoom1(harness);
		// Off center, at the high window's height (the +X axis leaves through it), the cupboard in some of the -X rays' way.
		const std::string probe = harness.AddProbe({ -2.0f, 3.0f, 1.6f });
		harness.Run("lighting.fitProbe", { { "entity", probe } });
		CheckFaces(harness, probe, { -6.15f, -0.15f, -6.15f }, { 6.15f, 4.15f, 6.15f });
		CHECK(harness.Find(probe).GetComponent<ReflectionProbeComponent>().BlendDistance == doctest::Approx(0.8f * 0.15f).epsilon(0.05));
	}

	TEST_CASE("Fit to Room follows the probe's rotation and scale and a parent's transform")
	{
		RoomHarness harness("RoomFitTurned");
		BuildRoom1(harness);
		const std::string parent = harness.Run("entity.create", { { "name", "Group" }, { "components", {
			{ "Transform", { { "Translation", { 1.0, 0.0, 0.0 } } } } } } })["id"].get<std::string>();
		// Turned 90 degrees about Y and scaled 2 x: its X axis is the world's -Z, its extents half the world's sizes.
		const std::string probe = harness.Run("entity.create", { { "name", "Probe" }, { "parent", parent }, { "components", {
			{ "Transform", { { "Translation", { -1.0, 2.0, 0.5 } }, { "Rotation", { 0.0, 90.0, 0.0 } }, { "Scale", { 2.0, 2.0, 2.0 } } } },
			{ "ReflectionProbe", nlohmann::json::object() } } } })["id"].get<std::string>();
		harness.Run("lighting.fitProbe", { { "entity", probe } });
		Scene& scene = harness.GetScene();
		const Entity entity = harness.Find(probe);
		const glm::vec3 center(scene.GetWorldTransform(entity)[3]);
		CHECK(std::abs(center.x) <= 0.05f);
		CHECK(std::abs(center.y - 2.0f) <= 0.05f);
		CHECK(std::abs(center.z) <= 0.05f);
		const glm::vec3 extents = entity.GetComponent<ReflectionProbeComponent>().Extents;
		CHECK(std::abs(extents.x * 2.0f - 6.15f) <= 0.05f);
		CHECK(std::abs(extents.y * 2.0f - 2.15f) <= 0.05f);
		CHECK(std::abs(extents.z * 2.0f - 6.15f) <= 0.05f);
		// The local translation keeps the parent's offset.
		CHECK(std::abs(entity.GetComponent<TransformComponent>().Translation.x + 1.0f) <= 0.05f);
	}

	TEST_CASE("Fit to Room refuses what is no closed room, a probe in a wall and other entities, changing nothing")
	{
		RoomHarness harness("RoomFitRefusals");
		harness.AddBox({ -50.0f, -1.0f, -50.0f }, { 50.0f, 0.0f, 50.0f }, "Ground");
		const std::string outdoors = harness.AddProbe({ 0.0f, 1.5f, 0.0f });
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		const EditorCommandResult open = harness.Try("lighting.fitProbe", { { "entity", outdoors } });
		CHECK_FALSE(open.Success);
		CHECK(open.Error.find("Not a closed room") != std::string::npos);
		CHECK(harness.Find(outdoors).GetComponent<ReflectionProbeComponent>().Extents == glm::vec3(5.0f));

		RoomHarness room("RoomFitInWall");
		BuildRoom1(room);
		const std::string inWall = room.AddProbe({ 6.15f, 1.0f, -3.0f });
		const size_t roomSteps = room.Context.GetUndoStack().GetPosition();
		const EditorCommandResult walled = room.Try("lighting.fitProbe", { { "entity", inWall } });
		CHECK_FALSE(walled.Success);
		CHECK(room.Context.GetUndoStack().GetPosition() == roomSteps);
		const std::string plain = room.Run("entity.create", { { "name", "Plain" } })["id"].get<std::string>();
		const EditorCommandResult notAProbe = room.Try("lighting.fitProbe", { { "entity", plain } });
		CHECK_FALSE(notAProbe.Success);
		CHECK(notAProbe.ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps);
	}

	TEST_CASE("lighting.addRoomProbe makes a fitted probe in one undo step, and nothing where Fit to Room fails")
	{
		RoomHarness harness("RoomFitAdd");
		BuildRuin(harness);
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		const nlohmann::json added = harness.Run("lighting.addRoomProbe", { { "position", { -2.0, 1.15, -1.0 } }, { "bake", false } });
		CHECK(added["bake"].is_null());
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps + 1);
		const std::string probe = added["entity"].get<std::string>();
		CHECK(harness.Find(probe).GetName() == "Room Probe");
		CHECK(added["fit"]["faces"].size() == 6);
		CheckFaces(harness, probe, { -6.2f, 0.075f, -5.2f }, { 6.2f, 4.35f, 5.2f });
		harness.Run("edit.undo");
		CHECK_FALSE(harness.Find(probe));

		// Outside the ruin, beside it on the open ground: nothing is made.
		const size_t before = harness.Context.GetUndoStack().GetPosition();
		const size_t entities = harness.GetScene().GetRegistry().view<IDComponent>().size();
		const EditorCommandResult outside = harness.Try("lighting.addRoomProbe", { { "position", { 20.0, 1.0, 0.0 } }, { "bake", false } });
		CHECK_FALSE(outside.Success);
		CHECK(outside.Error.find("Not a closed room") != std::string::npos);
		CHECK(harness.Context.GetUndoStack().GetPosition() == before);
		CHECK(harness.GetScene().GetRegistry().view<IDComponent>().size() == entities);
		const EditorCommandResult badPosition = harness.Try("lighting.addRoomProbe", { { "position", { 1.0, "up" } }, { "bake", false } });
		CHECK(badPosition.ErrorKind == EditorCommandError::InvalidParameters);
	}
}
