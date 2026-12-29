#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/RoomFit.h"
#include "Editor/RoomHaze.h"
#include "Scene/SceneLoaderTestUtils.h"
#include "TestHelpers.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/MeshFactory.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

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

		// A command that may take frames, to its end.
		EditorCommandResult Finish(std::string_view command, const nlohmann::json& parameters = nlohmann::json::object())
		{
			EditorCommandResult result = Commands.Execute(Context, command, parameters);
			const auto start = std::chrono::steady_clock::now();
			while (result.IsPending())
			{
				REQUIRE(std::chrono::steady_clock::now() - start < std::chrono::seconds(60));
				if (std::optional<EditorCommandResult> next = result.Pending(Context))
					result = std::move(*next);
				else
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return result;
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

	// The fitted box's faces along each world axis (the probe is not rotated): its center plus and minus its extents, each a
	// margin (RoomFit::c_FaceMarginShare of the blend) inside the wall's far side `low` or `high`.
	void CheckFaces(RoomHarness& harness, const std::string& probe, const glm::vec3& low, const glm::vec3& high)
	{
		const Entity entity = harness.Find(probe);
		REQUIRE(entity);
		const glm::vec3 center = entity.GetComponent<TransformComponent>().Translation;
		const ReflectionProbeComponent& component = entity.GetComponent<ReflectionProbeComponent>();
		const float margin = RoomFit::c_FaceMarginShare * component.BlendDistance;
		for (int axis = 0; axis < 3; axis++)
		{
			CAPTURE(axis);
			CHECK(std::abs(center[axis] - component.Extents[axis] - (low[axis] + margin)) <= 0.005f);
			CHECK(std::abs(center[axis] + component.Extents[axis] - (high[axis] - margin)) <= 0.005f);
		}
	}

	// A room of planes (one-sided: the built-in plane faces +Y), 6 x 3 x 6 m inside around the origin: the walls have no far side.
	void AddPlane(RoomHarness& harness, const glm::vec3& position, const glm::vec3& rotation, const char* name)
	{
		Entity plane = harness.GetScene().CreateEntity(name);
		TransformComponent& transform = plane.GetComponent<TransformComponent>();
		transform.Translation = position;
		transform.Rotation = glm::radians(rotation);
		transform.Scale = glm::vec3(10.0f);
		plane.MarkModified<TransformComponent>();
		plane.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::PlaneMesh;
	}

}

TEST_SUITE("Editor.RoomFit")
{
	TEST_CASE("Fit to Room puts the ruin's faces at its walls', slab's and roof's far sides, through its window and doorway")
	{
		RoomHarness harness("RoomFitRuin");
		BuildRuin(harness);
		// At the window's height and in front of the doorway: the +X and +Z axes leave through the openings.
		const std::string probe = harness.AddProbe({ 0.5f, 1.7f, 0.3f });
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		const nlohmann::json fit = harness.Run("lighting.fitProbe", { { "entity", probe } });
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps + 1);
		CheckFaces(harness, probe, { -6.4f, 0.0f, -5.4f }, { 6.4f, 4.55f, 5.4f });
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

	TEST_CASE("Fit to Room puts Room 1's faces at its walls', floor slab's and ceiling's far sides past a cupboard")
	{
		RoomHarness harness("RoomFitRoom1");
		BuildRoom1(harness);
		// Off center, at the high window's height and within its width (the +X axis leaves through it), the cupboard in some of
		// the -X rays' way.
		const std::string probe = harness.AddProbe({ -2.0f, 3.0f, 0.4f });
		harness.Run("lighting.fitProbe", { { "entity", probe } });
		CheckFaces(harness, probe, { -6.3f, -0.3f, -6.3f }, { 6.3f, 4.3f, 6.3f });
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
		const ReflectionProbeComponent& component = entity.GetComponent<ReflectionProbeComponent>();
		const float margin = RoomFit::c_FaceMarginShare * component.BlendDistance;
		CHECK(std::abs(component.Extents.x * 2.0f - (6.3f - margin)) <= 0.005f);
		CHECK(std::abs(component.Extents.y * 2.0f - (2.3f - margin)) <= 0.005f);
		CHECK(std::abs(component.Extents.z * 2.0f - (6.3f - margin)) <= 0.005f);
		// The local translation keeps the parent's offset.
		CHECK(std::abs(entity.GetComponent<TransformComponent>().Translation.x + 1.0f) <= 0.05f);

		// Under a parent turned 90 degrees about Y and scaled 2 x: the world box is the same, the local values the parent's inverse.
		const std::string turnedParent = harness.Run("entity.create", { { "name", "Turned Group" }, { "components", {
			{ "Transform", { { "Translation", { 0.5, 0.0, -0.5 } }, { "Rotation", { 0.0, 90.0, 0.0 } }, { "Scale", { 2.0, 2.0, 2.0 } } } } } } })["id"]
			.get<std::string>();
		const std::string child = harness.Run("entity.create", { { "name", "Child Probe" }, { "parent", turnedParent }, { "components", {
			{ "Transform", { { "Translation", { 0.5, 1.0, -0.25 } } } }, { "ReflectionProbe", nlohmann::json::object() } } } })["id"].get<std::string>();
		harness.Run("lighting.fitProbe", { { "entity", child } });
		const Entity fitted = harness.Find(child);
		const glm::mat4 world = scene.GetWorldTransform(fitted);
		const glm::vec3 worldCenter(world[3]);
		CHECK(std::abs(worldCenter.x) <= 0.005f);
		CHECK(std::abs(worldCenter.y - 2.0f) <= 0.005f);
		CHECK(std::abs(worldCenter.z) <= 0.005f);
		const ReflectionProbeComponent& childProbe = fitted.GetComponent<ReflectionProbeComponent>();
		const float childMargin = RoomFit::c_FaceMarginShare * childProbe.BlendDistance;
		// World half sizes over the world scale (2): the box's X axis is the world's -Z, its Z axis the world's X.
		CHECK(std::abs(childProbe.Extents.x * 2.0f - (6.3f - childMargin)) <= 0.005f);
		CHECK(std::abs(childProbe.Extents.y * 2.0f - (2.3f - childMargin)) <= 0.005f);
		CHECK(std::abs(childProbe.Extents.z * 2.0f - (6.3f - childMargin)) <= 0.005f);
		CHECK(glm::length(glm::vec3(world[0])) == doctest::Approx(2.0f));
	}

	TEST_CASE("Fit to Room puts a face whose wall has no far side the blend beyond it, and two rooms overlap through their doorway")
	{
		// Planes only: every face lies the minimum blend beyond its plane.
		RoomHarness planes("RoomFitPlanes");
		AddPlane(planes, { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, "Floor");
		AddPlane(planes, { 0.0f, 3.0f, 0.0f }, { 180.0f, 0.0f, 0.0f }, "Ceiling");
		AddPlane(planes, { -3.0f, 1.5f, 0.0f }, { 0.0f, 0.0f, -90.0f }, "West");
		AddPlane(planes, { 3.0f, 1.5f, 0.0f }, { 0.0f, 0.0f, 90.0f }, "East");
		AddPlane(planes, { 0.0f, 1.5f, -3.0f }, { 90.0f, 0.0f, 0.0f }, "North");
		AddPlane(planes, { 0.0f, 1.5f, 3.0f }, { -90.0f, 0.0f, 0.0f }, "South");
		const std::string inPlanes = planes.AddProbe({ 0.5f, 1.2f, -0.5f });
		const nlohmann::json fit = planes.Run("lighting.fitProbe", { { "entity", inPlanes } });
		for (const nlohmann::json& face : fit["faces"])
		{
			CAPTURE(face.dump());
			CHECK(face["thickness"].get<float>() == 0.0f);
		}
		const ReflectionProbeComponent& planeProbe = planes.Find(inPlanes).GetComponent<ReflectionProbeComponent>();
		CHECK(planeProbe.BlendDistance == doctest::Approx(RoomFit::c_MinBlendDistance));
		const glm::vec3 planeCenter = planes.Find(inPlanes).GetComponent<TransformComponent>().Translation;
		CHECK(std::abs(planeCenter.x) <= 0.005f);
		CHECK(std::abs(planeCenter.y - 1.5f) <= 0.005f);
		CHECK(std::abs(planeCenter.z) <= 0.005f);
		CHECK(planeProbe.Extents.x == doctest::Approx(3.0f + RoomFit::c_MinBlendDistance).epsilon(1e-3));
		CHECK(planeProbe.Extents.y == doctest::Approx(1.5f + RoomFit::c_MinBlendDistance).epsilon(1e-3));

		// Box walls standing on a plane ground (no slab): the ground has no far side, so the bottom face lies the walls' blend
		// below it, and the blend comes from the walls alone.
		RoomHarness ground("RoomFitPlaneGround");
		AddPlane(ground, { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, "Ground");
		ground.AddBox({ -3.3f, 3.0f, -3.3f }, { 3.3f, 3.3f, 3.3f }, "Ceiling");
		ground.AddWallX(-3.3f, 3.3f, 0.0f, 3.0f, -3.3f, -3.0f);
		ground.AddWallX(-3.3f, 3.3f, 0.0f, 3.0f, 3.0f, 3.3f);
		ground.AddWallZ(-3.0f, 3.0f, 0.0f, 3.0f, -3.3f, -3.0f);
		ground.AddWallZ(-3.0f, 3.0f, 0.0f, 3.0f, 3.0f, 3.3f);
		const std::string onGround = ground.AddProbe({ 0.0f, 1.0f, 0.0f });
		const nlohmann::json groundFit = ground.Run("lighting.fitProbe", { { "entity", onGround } });
		CHECK(groundFit["faces"][3]["thickness"].get<float>() == 0.0f);
		const ReflectionProbeComponent& groundProbe = ground.Find(onGround).GetComponent<ReflectionProbeComponent>();
		CHECK(groundProbe.BlendDistance == doctest::Approx(0.8f * 0.15f).epsilon(0.02));
		const float bottom = ground.Find(onGround).GetComponent<TransformComponent>().Translation.y - groundProbe.Extents.y;
		CHECK(bottom == doctest::Approx(-groundProbe.BlendDistance).epsilon(0.02));

		// Two rooms side by side, a doorway in the 0.3 m wall between them (z from -6.3 to -6.0): each box reaches through the
		// wall to the other room's surface less its margin, so the doorway's jambs and threshold are inside both.
		RoomHarness pair("RoomFitPair");
		pair.AddBox({ -6.3f, -0.3f, -12.6f }, { 6.3f, 0.0f, 6.3f }, "Floor");
		pair.AddBox({ -6.3f, 4.0f, -12.6f }, { 6.3f, 4.3f, 6.3f }, "Ceiling");
		pair.AddWallX(-12.6f, 6.3f, 0.0f, 4.0f, 6.0f, 6.3f);
		pair.AddWallX(-12.6f, 6.3f, 0.0f, 4.0f, -6.3f, -6.0f);
		pair.AddWallZ(-6.0f, 6.0f, 0.0f, 4.0f, 6.0f, 6.3f);
		pair.AddWallZ(-6.0f, 6.0f, 0.0f, 4.0f, -12.6f, -12.3f);
		pair.AddWallZ(-6.0f, 6.0f, 0.0f, 4.0f, -6.3f, -6.0f, { -1.0f, 0.0f }, { 1.0f, 2.2f }); // Between them, the doorway
		const std::string first = pair.AddProbe({ 2.0f, 1.0f, 2.0f });
		const std::string second = pair.AddProbe({ 2.0f, 1.0f, -9.3f });
		pair.Run("lighting.fitProbe", { { "entity", first } });
		pair.Run("lighting.fitProbe", { { "entity", second } });
		const auto low = [&pair](const std::string& id)
		{
			const Entity entity = pair.Find(id);
			return entity.GetComponent<TransformComponent>().Translation.z - entity.GetComponent<ReflectionProbeComponent>().Extents.z;
		};
		const auto high = [&pair](const std::string& id)
		{
			const Entity entity = pair.Find(id);
			return entity.GetComponent<TransformComponent>().Translation.z + entity.GetComponent<ReflectionProbeComponent>().Extents.z;
		};
		// Room 1's box ends near the far room's side of the wall (z = -6.3), the far room's near Room 1's side (z = -6.0).
		CHECK(low(first) == doctest::Approx(-6.3f).epsilon(0.005));
		CHECK(high(second) == doctest::Approx(-6.0f).epsilon(0.005));
		CHECK(high(second) - low(first) > 0.25f);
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
		CHECK(open.Error.find("size the probe's box yourself") != std::string::npos);
		CHECK(harness.Find(outdoors).GetComponent<ReflectionProbeComponent>().Extents == glm::vec3(5.0f));

		// Under a roof pitched 45 degrees the rays up meet only slopes: the reason says so.
		RoomHarness pitched("RoomFitPitched");
		pitched.AddBox({ -50.0f, -1.0f, -50.0f }, { 50.0f, 0.0f, 50.0f }, "Ground");
		pitched.AddWallX(-4.0f, 4.0f, 0.0f, 3.0f, -4.3f, -4.0f);
		pitched.AddWallX(-4.0f, 4.0f, 0.0f, 3.0f, 4.0f, 4.3f);
		pitched.AddWallZ(-4.3f, 4.3f, 0.0f, 3.0f, -4.3f, -4.0f);
		pitched.AddWallZ(-4.3f, 4.3f, 0.0f, 3.0f, 4.0f, 4.3f);
		for (const float side : { -1.0f, 1.0f })
		{
			Entity roof = pitched.GetScene().CreateEntity("Roof");
			TransformComponent& transform = roof.GetComponent<TransformComponent>();
			transform.Translation = glm::vec3(side * 2.2f, 5.2f, 0.0f);
			transform.Rotation = glm::vec3(0.0f, 0.0f, glm::radians(-side * 45.0f));
			transform.Scale = glm::vec3(6.5f, 0.2f, 9.0f);
			roof.MarkModified<TransformComponent>();
			roof.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		}
		const std::string underRoof = pitched.AddProbe({ 0.0f, 1.5f, 0.0f });
		const EditorCommandResult sloped = pitched.Try("lighting.fitProbe", { { "entity", underRoof } });
		CHECK_FALSE(sloped.Success);
		CHECK(sloped.Error.find("slope 26 to 60 degrees") != std::string::npos);

		RoomHarness room("RoomFitInWall");
		BuildRoom1(room);
		const std::string inWall = room.AddProbe({ 6.15f, 1.0f, -3.0f });
		const size_t roomSteps = room.Context.GetUndoStack().GetPosition();
		const EditorCommandResult walled = room.Try("lighting.fitProbe", { { "entity", inWall } });
		CHECK_FALSE(walled.Success);
		CHECK(walled.Error.find("stands inside") != std::string::npos);
		CHECK(room.Context.GetUndoStack().GetPosition() == roomSteps);
		// Three centimeters from the east wall's inner surface: too close to tell the room from the wall.
		const std::string close = room.AddProbe({ 5.97f, 1.0f, -3.0f });
		const size_t closeSteps = room.Context.GetUndoStack().GetPosition();
		const EditorCommandResult tooClose = room.Try("lighting.fitProbe", { { "entity", close } });
		CHECK_FALSE(tooClose.Success);
		CHECK(tooClose.Error.find("stands 0.030 m from the surface toward its box's +X face") != std::string::npos);
		CHECK(room.Context.GetUndoStack().GetPosition() == closeSteps);
		const std::string plain = room.Run("entity.create", { { "name", "Plain" } })["id"].get<std::string>();
		const EditorCommandResult notAProbe = room.Try("lighting.fitProbe", { { "entity", plain } });
		CHECK_FALSE(notAProbe.Success);
		CHECK(notAProbe.ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps);
	}

	TEST_CASE("Fit to Room names a missing mesh, waits for one still loading and is refused while playing, changing nothing")
	{
		// Meshes that will never load (no such asset): the rays meet their bounds (RenderScene's placeholder boxes), which are
		// no surfaces to fit to, and fitting again cannot help.
		RoomHarness harness("RoomFitLoading");
		BuildRoom1(harness);
		Scene& scene = harness.GetScene();
		const AssetHandle unknown = UUID(0x5EEDF00Dull);
		for (const entt::entity handle : scene.GetRegistry().view<MeshRendererComponent>())
			scene.GetRegistry().patch<MeshRendererComponent>(handle, [unknown](MeshRendererComponent& renderer) { renderer.Mesh = unknown; });
		const std::string probe = harness.AddProbe({ -2.0f, 3.0f, 0.4f });
		const RoomFit::FitResult fit = RoomFit::FitProbe(scene, harness.Find(probe));
		CHECK(fit.MeshMissing);
		CHECK_FALSE(fit.Loading);
		CHECK_FALSE(fit.Box);
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		const EditorCommandResult missing = harness.Try("lighting.fitProbe", { { "entity", probe } });
		CHECK_FALSE(missing.Success);
		CHECK(missing.Error.find("The mesh of 'Wall' around the probe is missing or failed to load") != std::string::npos);
		CHECK(missing.Error.find("fix or replace it, then fit again") != std::string::npos);
		CHECK(harness.Find(probe).GetComponent<ReflectionProbeComponent>().Extents == glm::vec3(5.0f));
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps);

		{
			// The same room's meshes from a manager that holds their loads at its gate (read on an I/O thread): while the
			// walls' mesh is loading the fit waits for it, and once it has loaded the room fits. A mesh whose load failed is
			// missing too.
			Tests::ScopedJobSystem jobs(1, 1);
			const Ref<Tests::FakeAssetManager> manager = CreateRef<Tests::FakeAssetManager>();
			Tests::ScopedActiveManager active(manager);
			const AssetHandle held = manager->AddStored(0x5EED0001, AssetType::Mesh, MeshFactory::CreateCube()->Serialize(), "Meshes/Held.mesh");
			const AssetHandle broken = manager->AddStored(0x5EED0002, AssetType::Mesh, std::vector<uint8_t> { 1 }, "Meshes/Broken.mesh");
			REQUIRE(scene.GetAssetManager() == manager.get());
			const auto setMeshes = [&scene](AssetHandle mesh)
			{
				for (const entt::entity handle : scene.GetRegistry().view<MeshRendererComponent>())
					scene.GetRegistry().patch<MeshRendererComponent>(handle, [mesh](MeshRendererComponent& renderer) { renderer.Mesh = mesh; });
			};
			manager->CloseGate();
			setMeshes(held);
			const RoomFit::FitResult waiting = RoomFit::FitProbe(scene, harness.Find(probe));
			CHECK(manager->GetAssetState(held) == AssetState::Loading);
			CHECK(waiting.Loading);
			CHECK_FALSE(waiting.MeshMissing);
			CHECK_FALSE(waiting.Box);
			CHECK(waiting.Error.find("still loading") != std::string::npos);
			CHECK(waiting.Error.find("fit it again once it has loaded") != std::string::npos);
			manager->OpenGate();
			REQUIRE(manager->WaitForPendingLoads());
			manager->Update();
			REQUIRE(manager->GetAssetState(held) == AssetState::Ready);
			const RoomFit::FitResult loaded = RoomFit::FitProbe(scene, harness.Find(probe));
			CHECK_FALSE(loaded.Loading);
			CHECK(loaded.Box);

			setMeshes(broken);
			const RoomFit::FitResult failing = RoomFit::FitProbe(scene, harness.Find(probe));
			REQUIRE(manager->WaitForPendingLoads());
			manager->Update();
			REQUIRE(manager->GetAssetState(broken) == AssetState::Failed);
			const RoomFit::FitResult failed = RoomFit::FitProbe(scene, harness.Find(probe));
			CHECK(failed.MeshMissing);
			CHECK_FALSE(failed.Loading);
			CHECK(failed.Error.find("missing or failed to load") != std::string::npos);
			CHECK_FALSE(failing.Box);
		}

		// While playing both commands are refused before anything is fitted or made.
		RoomHarness playing("RoomFitPlaying");
		BuildRoom1(playing);
		const std::string edited = playing.AddProbe({ -2.0f, 3.0f, 0.4f });
		const size_t entities = playing.GetScene().GetRegistry().view<IDComponent>().size();
		const size_t playSteps = playing.Context.GetUndoStack().GetPosition();
		playing.Run("play.start");
		REQUIRE(playing.Context.IsPlaying());
		const EditorCommandResult fitPlaying = playing.Try("lighting.fitProbe", { { "entity", edited } });
		CHECK_FALSE(fitPlaying.Success);
		CHECK(fitPlaying.Error.find("Stop playing first") != std::string::npos);
		const EditorCommandResult addPlaying = playing.Try("lighting.addRoomProbe", { { "position", { -2.0, 3.0, 0.4 } }, { "bake", false } });
		CHECK_FALSE(addPlaying.Success);
		CHECK(addPlaying.Error.find("Stop playing first") != std::string::npos);
		// Also with the bake (the default), refused before its renderer is asked for.
		const EditorCommandResult addBakePlaying = playing.Try("lighting.addRoomProbe", { { "position", { -2.0, 3.0, 0.4 } } });
		CHECK_FALSE(addBakePlaying.Success);
		CHECK(addBakePlaying.Error.find("Stop playing first") != std::string::npos);
		playing.Run("play.stop");
		CHECK(playing.GetScene().GetRegistry().view<IDComponent>().size() == entities);
		CHECK(playing.Find(edited).GetComponent<ReflectionProbeComponent>().Extents == glm::vec3(5.0f));
		CHECK(playing.Context.GetUndoStack().GetPosition() == playSteps);
	}

	TEST_CASE("Fit to Room assumes a wall 0.2 m thick when the ray back from beyond it meets only other things")
	{
		// Panels 2 cm thick stand behind Room 1's 0.3 m east wall, 0.1 m apart. The ray back from a meter beyond the wall's inner
		// surface passes up to four other things: past four panels it still finds the wall's far side, past five it gives up and
		// assumes 0.2 m, which makes the thinnest wall and so the blend.
		for (const int panels : { 4, 5 })
		{
			CAPTURE(panels);
			RoomHarness harness(fmt::format("RoomFitPanels{}", panels));
			BuildRoom1(harness);
			for (int panel = 0; panel < panels; panel++)
			{
				const float x = 6.4f + 0.1f * static_cast<float>(panel);
				harness.AddBox({ x, 0.0f, -6.3f }, { x + 0.02f, 4.0f, 6.3f }, "Panel");
			}
			const std::string probe = harness.AddProbe({ -2.0f, 1.5f, -3.0f });
			const nlohmann::json fit = harness.Run("lighting.fitProbe", { { "entity", probe } });
			REQUIRE(fit["faces"].size() == 6);
			CHECK(fit["faces"][0]["face"] == "+X");
			const float thickness = fit["faces"][0]["thickness"].get<float>();
			const float expected = panels == 4 ? 0.3f : RoomFit::c_AssumedThickness;
			CHECK(thickness == doctest::Approx(expected).epsilon(0.01));
			CHECK(fit["blendDistance"].get<float>() == doctest::Approx(RoomFit::c_BlendShare * 0.5f * std::min(expected, 0.3f)).epsilon(0.01));
		}
	}

	TEST_CASE("Fit to Room counts a solid floor as a meter thick and a wall under 2 cm as 2 cm")
	{
		// Room 1 standing on a solid ground 3 m deep, without a floor slab: the ray back from a meter below the floor starts
		// inside the ground and meets the floor's own surface from behind, then the ray onward meets the ground's underside from
		// within, so the floor is a solid, counted as RoomFit::c_MaxThickness. Its east wall is a 1 cm panel, counted as
		// RoomFit::c_MinThickness, whose half thickness makes the blend (at least c_MinBlendDistance). Relative tolerances
		// (scale 0): Approx's default scale of 1 would make them absolute, half of the 2 cm itself.
		RoomHarness harness("RoomFitThickness");
		harness.AddBox({ -50.0f, -3.0f, -50.0f }, { 50.0f, 0.0f, 50.0f }, "Ground");
		harness.AddBox({ -6.3f, 4.0f, -6.3f }, { 6.3f, 4.3f, 6.3f }, "Ceiling");
		harness.AddBox({ 6.0f, 0.0f, -6.3f }, { 6.01f, 4.0f, 6.3f }, "Panel");
		harness.AddWallX(-6.3f, 6.3f, 0.0f, 4.0f, -6.3f, -6.0f);
		harness.AddWallZ(-6.0f, 6.0f, 0.0f, 4.0f, 6.0f, 6.3f);
		harness.AddWallZ(-6.0f, 6.0f, 0.0f, 4.0f, -6.3f, -6.0f);
		const std::string probe = harness.AddProbe({ -2.0f, 1.5f, -3.0f });
		const nlohmann::json fit = harness.Run("lighting.fitProbe", { { "entity", probe } });
		REQUIRE(fit["faces"].size() == 6);
		const auto thickness = [&fit](std::string_view face)
		{
			for (const nlohmann::json& entry : fit["faces"])
			{
				if (entry["face"] == face)
					return entry["thickness"].get<float>();
			}
			FAIL("no face ", face);
			return 0.0f;
		};
		CHECK(thickness("-Y") == doctest::Approx(RoomFit::c_MaxThickness).epsilon(0.01).scale(0.0));
		CHECK(thickness("+X") == doctest::Approx(RoomFit::c_MinThickness).epsilon(0.01).scale(0.0));
		CHECK(thickness("-X") == doctest::Approx(0.3f).epsilon(0.01).scale(0.0));
		const float blend = std::max(RoomFit::c_BlendShare * 0.5f * RoomFit::c_MinThickness, RoomFit::c_MinBlendDistance);
		CHECK(fit["blendDistance"].get<float>() == doctest::Approx(blend).epsilon(0.01).scale(0.0));
		// The panel's face lies where it counts its far side: 2 cm beyond its inner surface.
		CheckFaces(harness, probe, { -6.3f, -RoomFit::c_MaxThickness, -6.3f }, { 6.0f + RoomFit::c_MinThickness, 4.3f, 6.3f });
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
		CheckFaces(harness, probe, { -6.4f, 0.0f, -5.4f }, { 6.4f, 4.55f, 5.4f });
		// A closed room keeps the outdoor haze and fog out.
		CHECK(added["fit"]["room"] == true);
		CHECK(harness.Find(probe).GetComponent<ReflectionProbeComponent>().Room);
		// The next one gets a name of its own, as a copy does; a name that is asked for stays.
		const nlohmann::json second = harness.Run("lighting.addRoomProbe", { { "position", { 2.0, 1.15, 1.0 } }, { "bake", false } });
		CHECK(harness.Find(second["entity"].get<std::string>()).GetName() == "Room Probe (1)");
		harness.Run("edit.undo");
		const nlohmann::json named = harness.Run("lighting.addRoomProbe", { { "position", { 2.0, 1.15, 1.0 } }, { "name", "Room Probe" }, { "bake", false } });
		CHECK(harness.Find(named["entity"].get<std::string>()).GetName() == "Room Probe");
		harness.Run("edit.undo");
		harness.Run("edit.undo");
		CHECK_FALSE(harness.Find(probe));

		// Outside the ruin, beside it on the open ground: nothing is made.
		const size_t before = harness.Context.GetUndoStack().GetPosition();
		const size_t entities = harness.GetScene().GetRegistry().view<IDComponent>().size();
		const EditorCommandResult outside = harness.Try("lighting.addRoomProbe", { { "position", { 20.0, 1.0, 0.0 } }, { "bake", false } });
		CHECK_FALSE(outside.Success);
		CHECK(outside.Error.find("Not a closed room") != std::string::npos);
		CHECK(outside.Error.find("No Room Probe was made at (20.00, 1.00, 0.00)") != std::string::npos);
		CHECK(harness.Context.GetUndoStack().GetPosition() == before);
		CHECK(harness.GetScene().GetRegistry().view<IDComponent>().size() == entities);
		const EditorCommandResult badPosition = harness.Try("lighting.addRoomProbe", { { "position", { 1.0, "up" } }, { "bake", false } });
		CHECK(badPosition.ErrorKind == EditorCommandError::InvalidParameters);
		// Baking (the default) needs a GPU, checked before anything is made: here none runs.
		const EditorCommandResult noRenderer = harness.Try("lighting.addRoomProbe", { { "position", { -2.0, 1.15, -1.0 } } });
		CHECK_FALSE(noRenderer.Success);
		CHECK(noRenderer.Error.find("needs a GPU") != std::string::npos);
		CHECK(harness.Context.GetUndoStack().GetPosition() == before);
		CHECK(harness.GetScene().GetRegistry().view<IDComponent>().size() == entities);
	}
}

TEST_SUITE("Editor.RoomHaze")
{
	namespace
	{

		void AddWeather(RoomHarness& harness, bool haze, bool fog)
		{
			Scene& scene = harness.GetScene();
			for (const entt::entity entity : scene.GetRegistry().view<SkyLightComponent>())
				scene.GetRegistry().get<SkyLightComponent>(entity).Source = SkyLightSource::Procedural;
			if (haze)
			{
				Entity sky = scene.FindEntityByName("Sky") ? scene.FindEntityByName("Sky") : scene.CreateEntity("Sky");
				sky.AddOrReplaceComponent<SkyLightComponent>().Source = SkyLightSource::Atmosphere;
			}
			if (fog)
				scene.CreateEntity("Height Fog").AddComponent<HeightFogComponent>();
		}

		std::string AddBoxProbe(RoomHarness& harness, const std::string& name, const glm::vec3& position, const glm::vec3& extents)
		{
			return harness.Run("entity.create", { { "name", name }, { "components", {
				{ "Transform", { { "Translation", { position.x, position.y, position.z } } } },
				{ "ReflectionProbe", { { "Extents", { extents.x, extents.y, extents.z } } } } } } })["id"].get<std::string>();
		}

		// Editor updates (with a little sleep, for the judging's thread) until the condition holds or ten seconds passed.
		bool UpdateUntil(RoomHarness& harness, const std::function<bool()>& condition)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (!condition())
			{
				if (std::chrono::steady_clock::now() > deadline)
					return false;
				harness.Context.Update(Timestep(1.0f / 60.0f));
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return true;
		}

		// One update, which notices what changed, then until the editor's watch has looked at the whole scene.
		void Look(RoomHarness& harness)
		{
			harness.Context.Update(Timestep(1.0f / 60.0f));
			REQUIRE(UpdateUntil(harness, [&harness]() { return !harness.Context.GetRoomHaze().IsLooking(); }));
		}

		// The titles of the toasts about hazy rooms that show.
		std::vector<std::string> GetHazeToasts(RoomHarness& harness)
		{
			std::vector<std::string> titles;
			for (const EditorNotification& toast : harness.Context.GetNotifications().GetActive())
			{
				if (toast.Group == c_RoomHazeGroup && toast.ShowProblems)
					titles.push_back(toast.Title);
			}
			return titles;
		}

		void DismissToasts(RoomHarness& harness)
		{
			EditorNotifications& notifications = harness.Context.GetNotifications();
			while (!notifications.GetActive().empty())
				notifications.Dismiss(notifications.GetActive().front().Id);
		}

		// A closed box of six walls, 10 m wide outside, 0.4 m thick, with a probe that fits it.
		std::string AddClosedRoom(RoomHarness& harness, const std::string& name, const glm::vec3& center)
		{
			for (int side = 0; side < 6; side++)
			{
				glm::vec3 low(-5.0f);
				glm::vec3 high(5.0f);
				if (side % 2 == 0)
					low[side / 2] = 4.6f;
				else
					high[side / 2] = -4.6f;
				harness.AddBox(center + low, center + high);
			}
			return AddBoxProbe(harness, name, center, glm::vec3(5.0f));
		}

	}

	TEST_CASE("A closed room is told from the open: windows and doorways leave it closed, a missing roof or wall does not")
	{
		RoomHarness harness("RoomHazeEnclosure");
		BuildRuin(harness);
		// A courtyard beside it: four walls and a floor under the sky; a porch: a floor, a roof and two walls.
		harness.AddBox({ 20.0f, 0.0f, -5.0f }, { 30.0f, 4.0f, -4.6f });
		harness.AddBox({ 20.0f, 0.0f, 4.6f }, { 30.0f, 4.0f, 5.0f });
		harness.AddBox({ 20.0f, 0.0f, -5.0f }, { 20.4f, 4.0f, 5.0f });
		harness.AddBox({ 29.6f, 0.0f, -5.0f }, { 30.0f, 4.0f, 5.0f });
		harness.AddBox({ -30.0f, 3.0f, -5.0f }, { -20.0f, 3.4f, 5.0f });
		harness.AddBox({ -30.0f, 0.0f, -5.0f }, { -20.0f, 3.0f, -4.6f });
		harness.AddBox({ -30.0f, 0.0f, -5.0f }, { -29.6f, 3.0f, 5.0f });
		Scene& scene = harness.GetScene();
		const std::string fitted = AddBoxProbe(harness, "Fitted", { 0.0f, 2.275f, 0.0f }, { 6.4f, 2.275f, 5.4f });
		// Drawn by hand to the inner surfaces, and a little short of them.
		const std::string drawn = AddBoxProbe(harness, "Drawn", { 0.0f, 2.15f, 0.0f }, { 6.0f, 2.0f, 5.0f });
		const std::string shorter = AddBoxProbe(harness, "Short", { 0.0f, 2.15f, 0.0f }, { 5.95f, 1.95f, 4.95f });
		const std::string courtyard = AddBoxProbe(harness, "Courtyard", { 25.0f, 2.0f, 0.0f }, { 5.0f, 2.0f, 5.0f });
		const std::string porch = AddBoxProbe(harness, "Porch", { -25.0f, 1.6f, 0.0f }, { 5.0f, 1.7f, 5.0f });
		const std::string outdoors = AddBoxProbe(harness, "Outdoors", { 0.0f, 10.0f, 30.0f }, { 8.0f, 12.0f, 8.0f });
		scene.UpdateWorldTransforms();
		CHECK(RoomHaze::JudgeEnclosure(scene, harness.Find(fitted)) == RoomHaze::Enclosure::Closed);
		CHECK(RoomHaze::JudgeEnclosure(scene, harness.Find(drawn)) == RoomHaze::Enclosure::Closed);
		CHECK(RoomHaze::JudgeEnclosure(scene, harness.Find(shorter)) == RoomHaze::Enclosure::Closed);
		CHECK(RoomHaze::JudgeEnclosure(scene, harness.Find(courtyard)) == RoomHaze::Enclosure::Open);
		CHECK(RoomHaze::JudgeEnclosure(scene, harness.Find(porch)) == RoomHaze::Enclosure::Open);
		CHECK(RoomHaze::JudgeEnclosure(scene, harness.Find(outdoors)) == RoomHaze::Enclosure::Open);
		CHECK(RoomHaze::JudgeEnclosure(scene, Entity()) == RoomHaze::Enclosure::Open);

		// A box that is turned and scaled: 45 degrees around Y, its reach through the walls of a room as wide in every
		// direction a wall faces; the same box 3 m higher stands half over the roof.
		for (const bool raised : { false, true })
		{
			CAPTURE(raised);
			Entity turned = harness.Find(AddBoxProbe(harness, "Turned", { 0.0f, raised ? 5.15f : 2.15f, 0.0f }, { 2.5f, 2.0f, 1.0f }));
			TransformComponent& transform = turned.GetComponent<TransformComponent>();
			transform.Rotation = glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f));
			transform.Scale = glm::vec3(2.0f, 1.0f, 5.0f);
			turned.MarkModified<TransformComponent>();
			scene.UpdateWorldTransforms();
			CHECK(RoomHaze::JudgeEnclosure(scene, turned) == (raised ? RoomHaze::Enclosure::Open : RoomHaze::Enclosure::Closed));
		}

		// Few rays tell the open from a room, and a face is left as soon as it is told.
		const RoomHaze::Judgement closed = RoomHaze::JudgeEnclosure(*RoomHaze::GatherSurroundings(scene, harness.Find(drawn)));
		CHECK(closed.Result == RoomHaze::Enclosure::Closed);
		CHECK(closed.Rays >= 30);
		CHECK(closed.Rays <= 54);
		CHECK(RoomHaze::JudgeEnclosure(*RoomHaze::GatherSurroundings(scene, harness.Find(outdoors))).Rays <= 15);

		// Walls whose mesh is gone are drawn no more, and are no walls.
		for (const entt::entity handle : scene.GetRegistry().view<MeshRendererComponent>())
			scene.GetRegistry().patch<MeshRendererComponent>(handle, [](MeshRendererComponent& renderer) { renderer.Mesh = UUID(0x5EEDF00Dull); });
		CHECK(RoomHaze::JudgeEnclosure(scene, harness.Find(drawn)) == RoomHaze::Enclosure::Open);
	}

	TEST_CASE("Clear air is fog or haze that draws nothing")
	{
		RoomHarness harness("RoomHazeAir");
		AddWeather(harness, false, false);
		Scene& scene = harness.GetScene();
		CHECK(RoomHaze::FindOutdoorAir(scene).IsClear());
		HeightFogComponent& fog = scene.CreateEntity("Fog").AddComponent<HeightFogComponent>();
		CHECK(RoomHaze::FindOutdoorAir(scene) == RoomHaze::OutdoorAir { false, true });
		fog.Density = 0.0f;
		CHECK(RoomHaze::FindOutdoorAir(scene).IsClear());
		fog.Density = 0.02f;
		fog.MaxOpacity = 0.0f;
		CHECK(RoomHaze::FindOutdoorAir(scene).IsClear());
		AddWeather(harness, true, false);
		CHECK(RoomHaze::FindOutdoorAir(scene) == RoomHaze::OutdoorAir { true, false });
		SkyLightComponent& sky = scene.FindEntityByName("Sky").GetComponent<SkyLightComponent>();
		sky.AerialPerspectiveScale = 0.0f;
		CHECK(RoomHaze::FindOutdoorAir(scene).IsClear());
		sky.AerialPerspectiveScale = 1.0f;
		sky.AerialPerspective = false;
		CHECK(RoomHaze::FindOutdoorAir(scene).IsClear());
		sky.AerialPerspective = true;
		sky.Source = SkyLightSource::Procedural;
		CHECK(RoomHaze::FindOutdoorAir(scene).IsClear());
	}

	TEST_CASE("The hint names the closed rooms that haze or fog fills, and nothing in clear air or once kept out")
	{
		const RoomHaze::OutdoorAir haze { true, false };
		CHECK(RoomHaze::Describe(haze, { "Room Probe" }) == "Outdoor haze still fills Room Probe");
		CHECK(RoomHaze::Describe({ false, true }, { "Crypt", "Hall" }) == "Outdoor fog still fills 2 rooms: Crypt, Hall");
		CHECK(RoomHaze::Describe({ true, true }, { "A", "B", "C", "D", "E" }) == "Outdoor haze and fog still fill 5 rooms: A, B, C and 2 more");
		// Names that do not tell the rooms apart are left out.
		CHECK(RoomHaze::Describe(haze, { "Room Probe", "Room Probe", "Room Probe", "Room Probe" }) == "Outdoor haze still fills 4 rooms");
		CHECK(RoomHaze::Describe({ true, true }, { "Crypt", "Room Probe", "Room Probe" }) == "Outdoor haze and fog still fill 3 rooms");
		CHECK(RoomHaze::Describe(haze, {}).empty());
		CHECK(RoomHaze::Describe({}, { "Room Probe" }).empty());

		RoomHarness harness("RoomHazeWatch");
		BuildRuin(harness);
		const std::string room = AddBoxProbe(harness, "Room Probe", { 0.0f, 2.275f, 0.0f }, { 6.4f, 2.275f, 5.4f });
		AddBoxProbe(harness, "Outdoors", { 0.0f, 10.0f, 30.0f }, { 8.0f, 12.0f, 8.0f });
		AddWeather(harness, false, false);
		Look(harness);
		const RoomHazeWatch& watch = harness.Context.GetRoomHaze();
		CHECK(watch.GetProbes().empty());
		// The weather turns: the haze first, then fog as well.
		AddWeather(harness, true, false);
		Look(harness);
		REQUIRE(watch.GetProbes().size() == 1);
		CHECK(watch.Contains(*UUIDFromJson(room)));
		CHECK(watch.GetText() == "Outdoor haze still fills Room Probe");
		// A toast leads to it, once a scene.
		CHECK(GetHazeToasts(harness) == std::vector<std::string> { "Outdoor haze still fills Room Probe" });
		DismissToasts(harness);
		AddWeather(harness, true, true);
		Look(harness);
		CHECK(watch.GetText() == "Outdoor haze and fog still fill Room Probe");
		// Unchanged, the version stands still: what shows the rooms is not built again.
		const uint64_t version = watch.GetVersion();
		Look(harness);
		CHECK(watch.GetVersion() == version);
		// A new name shows at once, and a drag, an edit a frame, is looked at only once it rests.
		harness.Run("entity.rename", { { "entity", room }, { "name", "Crypt" } });
		harness.Context.Update(Timestep(1.0f / 60.0f));
		CHECK(watch.GetText() == "Outdoor haze and fog still fill Crypt");
		const uint64_t looks = watch.GetLookCount();
		for (int edit = 0; edit < 60; edit++)
		{
			harness.Run("entity.rename", { { "entity", room }, { "name", fmt::format("Crypt {}", edit) } });
			harness.Context.Update(Timestep(1.0f / 60.0f));
		}
		CHECK(watch.GetLookCount() == looks);
		CHECK(watch.GetProbes().size() == 1);
		Look(harness);
		CHECK(watch.GetLookCount() == looks + 1);
		CHECK(watch.GetProbes().size() == 1);
		// Opened by an edit, the room is none; undone, it is one again.
		harness.Run("entity.delete", { { "entities", { UUIDToJson(harness.GetScene().FindEntityByName("Roof").GetUUID()) } } });
		Look(harness);
		CHECK(watch.GetProbes().empty());
		harness.Run("edit.undo");
		Look(harness);
		CHECK(watch.GetProbes().size() == 1);
		CHECK(GetHazeToasts(harness).empty());
		// What the edit settles is gone at once.
		REQUIRE(harness.Finish("lighting.keepHazeOut").Success);
		harness.Context.Update(Timestep(1.0f / 60.0f));
		CHECK(watch.GetProbes().empty());
		CHECK(watch.GetText().empty());
		CHECK(watch.GetVersion() > version);
		Look(harness);
		CHECK(watch.GetProbes().empty());
	}

	TEST_CASE("In clear air too the watch knows the closed rooms whose bake lights them by their middle, and hints at no haze")
	{
		// A room 0.10 fitted and baked: Room off (0.11's field), box projection on, a capture and no light by place. Only the walls
		// around it tell it from a probe outdoors of the same fields, which needs nothing (the Inspector says what a room needs).
		RoomHarness harness("RoomHazeOldBakes");
		AddWeather(harness, false, false);
		const std::string crypt = AddClosedRoom(harness, "Crypt", glm::vec3(0.0f));
		const std::string meadow = AddBoxProbe(harness, "Meadow", { 0.0f, 10.0f, 60.0f }, glm::vec3(5.0f));
		const RoomHazeWatch& watch = harness.Context.GetRoomHaze();
		Look(harness);
		// Never baked: nothing to look at.
		CHECK(watch.GetLookCount() == 0);
		CHECK_FALSE(watch.IsClosedRoom(*UUIDFromJson(crypt)));

		const auto set = [&harness](const std::string& probe, const nlohmann::json& values)
			{ harness.Run("component.set", { { "entity", probe }, { "component", "ReflectionProbe" }, { "values", values } }); };
		const nlohmann::json texture = UUIDToJson(BuiltinAssets::BlockoutGridTexture);
		set(crypt, { { "Capture", texture } });
		set(meadow, { { "Capture", texture } });
		Look(harness);
		CHECK(watch.IsClosedRoom(*UUIDFromJson(crypt)));
		CHECK_FALSE(watch.IsClosedRoom(*UUIDFromJson(meadow)));
		CHECK(watch.GetProbes().empty());
		CHECK(watch.GetText().empty());
		CHECK(GetHazeToasts(harness).empty());
		// Under a hazy sky the haze hint names it as well; with Room on it is settled at once.
		AddWeather(harness, true, false);
		Look(harness);
		CHECK(watch.GetText() == "Outdoor haze still fills Crypt");
		CHECK(watch.IsClosedRoom(*UUIDFromJson(crypt)));
		set(crypt, { { "Room", true } });
		harness.Context.Update(Timestep(1.0f / 60.0f));
		CHECK_FALSE(watch.IsClosedRoom(*UUIDFromJson(crypt)));
	}

	TEST_CASE("Every scene with hazy rooms gets one toast that names its rooms, and none of another scene's")
	{
		RoomHarness harness("RoomHazeScenes");
		const RoomHazeWatch& watch = harness.Context.GetRoomHaze();
		const auto run = [&](std::string_view command, const nlohmann::json& parameters) { return Tests::RunCommandToCompletion(harness.Context, harness.Commands, command, parameters); };
		AddWeather(harness, true, false);
		AddClosedRoom(harness, "Crypt", glm::vec3(0.0f));
		run("scene.saveAs", { { "path", "Scenes/First.stscene" } });
		const AssetHandle first = harness.Context.GetSceneHandle();
		Look(harness);
		CHECK(GetHazeToasts(harness) == std::vector<std::string> { "Outdoor haze still fills Crypt" });

		// The next scene has two probes outdoors: what was known of the first is gone before anything is judged, and no toast.
		DismissToasts(harness);
		run("scene.new", { { "name", "Second" } });
		AddWeather(harness, true, false);
		AddBoxProbe(harness, "Meadow", { 0.0f, 10.0f, 30.0f }, glm::vec3(5.0f));
		AddBoxProbe(harness, "Field", { 0.0f, 10.0f, 60.0f }, glm::vec3(5.0f));
		harness.Context.Update(Timestep(1.0f / 60.0f));
		CHECK(watch.GetProbes().empty());
		CHECK(watch.GetText().empty());
		Look(harness);
		CHECK(watch.GetProbes().empty());
		CHECK(GetHazeToasts(harness).empty());
		// Its first closed room is told.
		AddClosedRoom(harness, "Vault", glm::vec3(100.0f, 0.0f, 0.0f));
		Look(harness);
		CHECK(GetHazeToasts(harness) == std::vector<std::string> { "Outdoor haze still fills Vault" });

		// So is another scene without a file, whose handle is as null as the last one's.
		DismissToasts(harness);
		run("scene.new", { { "name", "Third" }, { "force", true } });
		AddWeather(harness, true, false);
		AddClosedRoom(harness, "Cellar", glm::vec3(0.0f));
		Look(harness);
		CHECK(GetHazeToasts(harness) == std::vector<std::string> { "Outdoor haze still fills Cellar" });

		// The first scene again: its row, but no second toast.
		DismissToasts(harness);
		run("scene.open", { { "scene", UUIDToJson(first) }, { "force", true } });
		Look(harness);
		CHECK(watch.GetText() == "Outdoor haze still fills Crypt");
		CHECK(GetHazeToasts(harness).empty());
	}

	TEST_CASE("Rooms are judged one a frame, and a complete look shows them all at once")
	{
		RoomHarness harness("RoomHazeOneByOne");
		AddWeather(harness, true, false);
		AddClosedRoom(harness, "A", glm::vec3(0.0f));
		AddClosedRoom(harness, "B", glm::vec3(20.0f, 0.0f, 0.0f));
		AddClosedRoom(harness, "C", glm::vec3(40.0f, 0.0f, 0.0f));
		const RoomHazeWatch& watch = harness.Context.GetRoomHaze();
		harness.Context.Update(Timestep(1.0f / 60.0f));
		harness.Context.Update(Timestep(RoomHazeWatch::c_RestSeconds)); // The look begins, with the first room
		CHECK(watch.GetLookCount() == 1);
		CHECK(watch.IsLooking());
		int frames = 0;
		while (watch.IsLooking() && frames < 10)
		{
			CHECK(watch.GetProbes().empty());
			harness.Context.Update(Timestep(1.0f / 60.0f));
			frames++;
		}
		CHECK(frames == 3); // The other two, and the last one's answer (without a job system a job runs at once)
		CHECK(watch.GetProbes().size() == 3);
	}

	TEST_CASE("While a room's walls are loading the hint waits, lighting.keepHazeOut refuses to guess, and both know it afterwards")
	{
		RoomHarness harness("RoomHazeLoading");
		AddWeather(harness, true, false);
		const std::string probe = AddClosedRoom(harness, "Crypt", glm::vec3(0.0f));
		Scene& scene = harness.GetScene();
		const RoomHazeWatch& watch = harness.Context.GetRoomHaze();
		{
			// The walls' mesh comes from a manager that holds its load at its gate, read on an I/O thread.
			Tests::ScopedJobSystem jobs(1, 1);
			const Ref<Tests::FakeAssetManager> manager = CreateRef<Tests::FakeAssetManager>();
			Tests::ScopedActiveManager active(manager);
			const AssetHandle held = manager->AddStored(0x5EED0001, AssetType::Mesh, MeshFactory::CreateCube()->Serialize(), "Meshes/Held.mesh");
			const AssetHandle broken = manager->AddStored(0x5EED0002, AssetType::Mesh, std::vector<uint8_t> { 1 }, "Meshes/Broken.mesh");
			const auto setMeshes = [&scene](AssetHandle mesh)
			{
				for (const entt::entity handle : scene.GetRegistry().view<MeshRendererComponent>())
					scene.GetRegistry().patch<MeshRendererComponent>(handle, [mesh](MeshRendererComponent& renderer) { renderer.Mesh = mesh; });
			};
			manager->CloseGate();
			setMeshes(held);
			CHECK(RoomHaze::JudgeEnclosure(scene, harness.Find(probe)) == RoomHaze::Enclosure::Loading);
			CHECK(manager->GetAssetState(held) == AssetState::Loading);
			// Several looks go by, and none guesses from the walls' bounds.
			REQUIRE(UpdateUntil(harness, [&watch]() { return watch.GetLookCount() >= 3; }));
			CHECK(watch.IsLooking());
			CHECK(watch.GetProbes().empty());
			CHECK(GetHazeToasts(harness).empty());
			const size_t steps = harness.Context.GetUndoStack().GetPosition();
			const EditorCommandResult refused = harness.Finish("lighting.keepHazeOut");
			CHECK_FALSE(refused.Success);
			CHECK(refused.Error.find("still loading") != std::string::npos);
			CHECK_FALSE(harness.Find(probe).GetComponent<ReflectionProbeComponent>().Room);
			CHECK(harness.Context.GetUndoStack().GetPosition() == steps);
			// A probe that is named needs no judging.
			CHECK(harness.Run("lighting.keepHazeOut", { { "entities", { probe } } })["entities"].size() == 1);
			harness.Run("edit.undo");

			manager->OpenGate();
			REQUIRE(manager->WaitForPendingLoads());
			manager->Update();
			REQUIRE(manager->GetAssetState(held) == AssetState::Ready);
			REQUIRE(UpdateUntil(harness, [&watch]() { return !watch.GetProbes().empty(); }));
			CHECK(watch.GetText() == "Outdoor haze still fills Crypt");
			CHECK(GetHazeToasts(harness) == std::vector<std::string> { "Outdoor haze still fills Crypt" });

			// A mesh that failed to load is no wall, and nothing to wait for.
			setMeshes(broken);
			RoomHaze::JudgeEnclosure(scene, harness.Find(probe));
			REQUIRE(manager->WaitForPendingLoads());
			manager->Update();
			REQUIRE(manager->GetAssetState(broken) == AssetState::Failed);
			CHECK(RoomHaze::JudgeEnclosure(scene, harness.Find(probe)) == RoomHaze::Enclosure::Open);
			CHECK(harness.Finish("lighting.keepHazeOut").Value["entities"].empty());
			setMeshes(BuiltinAssets::CubeMesh);
		}
	}

	TEST_CASE("lighting.keepHazeOut turns Room on for every closed room in one undo step, or for the probes it is given")
	{
		RoomHarness harness("RoomHazeCommand");
		BuildRuin(harness);
		AddWeather(harness, true, false);
		const std::string first = AddBoxProbe(harness, "First", { 0.0f, 2.275f, 0.0f }, { 6.4f, 2.275f, 5.4f });
		const std::string second = AddBoxProbe(harness, "Second", { 0.0f, 2.15f, 0.0f }, { 6.0f, 2.0f, 5.0f });
		const std::string outdoors = AddBoxProbe(harness, "Outdoors", { 0.0f, 10.0f, 30.0f }, { 8.0f, 12.0f, 8.0f });
		const auto isRoom = [&](const std::string& id) { return harness.Find(id).GetComponent<ReflectionProbeComponent>().Room; };
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		const nlohmann::json kept = harness.Finish("lighting.keepHazeOut").Value;
		CHECK(kept["entities"].size() == 2);
		CHECK(kept["outdoorAir"] == nlohmann::json { { "haze", true }, { "fog", false } });
		CHECK(isRoom(first));
		CHECK(isRoom(second));
		CHECK_FALSE(isRoom(outdoors));
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps + 1);
		// Nothing left to change: no step.
		CHECK(harness.Finish("lighting.keepHazeOut").Value["entities"].empty());
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps + 1);
		harness.Run("edit.undo");
		CHECK_FALSE(isRoom(first));
		CHECK_FALSE(isRoom(second));
		// Given probes, whatever they stand in.
		CHECK(harness.Run("lighting.keepHazeOut", { { "entities", { second, outdoors } } })["entities"] == nlohmann::json::array({ second, outdoors }));
		CHECK_FALSE(isRoom(first));
		CHECK(isRoom(second));
		CHECK(isRoom(outdoors));
		harness.Run("edit.undo");
		// A probe named twice is one.
		CHECK(harness.Run("lighting.keepHazeOut", { { "entities", { second, second } } })["entities"] == nlohmann::json::array({ second }));
		harness.Run("edit.undo");

		const std::string wall = harness.Run("entity.create", { { "name", "No Probe" } })["id"].get<std::string>();
		const EditorCommandResult noProbe = harness.Try("lighting.keepHazeOut", { { "entities", { first, wall } } });
		CHECK(noProbe.ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(noProbe.Error.find("'No Probe' has no ReflectionProbe component") != std::string::npos);
		CHECK_FALSE(isRoom(first));
		harness.Run("play.start");
		const EditorCommandResult playing = harness.Try("lighting.keepHazeOut", nlohmann::json::object());
		CHECK_FALSE(playing.Success);
		CHECK(playing.Error.find("Stop playing first") != std::string::npos);
		harness.Run("play.stop");
	}

	TEST_CASE("lighting.keepHazeOut judges a probe a frame on another thread, and gives up when the scene changes meanwhile")
	{
		RoomHarness harness("RoomHazeFrames");
		AddWeather(harness, true, false);
		for (int index = 0; index < 3; index++)
			AddClosedRoom(harness, fmt::format("Crypt {}", index).c_str(), glm::vec3(30.0f * static_cast<float>(index), 0.0f, 0.0f));
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		// The command itself judges nothing: without a job system a job runs at once, so every poll after it judges one.
		EditorCommandResult result = harness.Try("lighting.keepHazeOut", nlohmann::json::object());
		REQUIRE(result.IsPending());
		int polls = 0;
		std::optional<EditorCommandResult> answer;
		while (!answer && polls < 10)
		{
			answer = result.Pending(harness.Context);
			polls++;
		}
		REQUIRE(answer);
		CHECK(polls == 4); // Three rooms, and the answer
		CHECK(answer->Success);
		CHECK(answer->Value["entities"].size() == 3);
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps + 1);
		harness.Run("edit.undo");

		result = harness.Try("lighting.keepHazeOut", nlohmann::json::object());
		REQUIRE(result.IsPending());
		CHECK_FALSE(result.Pending(harness.Context));
		harness.Run("entity.create", { { "name", "Edited" } });
		const size_t edited = harness.Context.GetUndoStack().GetPosition();
		answer = result.Pending(harness.Context);
		REQUIRE(answer);
		CHECK_FALSE(answer->Success);
		CHECK(answer->Error.find("changed while") != std::string::npos);
		CHECK(harness.Context.GetUndoStack().GetPosition() == edited);

		// With threads the judging is theirs: while the only one is held, a poll comes back at once, without an answer.
		{
			Tests::ScopedJobSystem jobs(1, 1);
			std::atomic<bool> open = false;
			std::atomic<bool> held = false;
			const JobHandle gate = JobSystem::Submit([&open, &held]()
			{
				held = true;
				while (!open)
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
			});
			REQUIRE(Tests::WaitUntil([&held]() { return held.load(); }, std::chrono::minutes(1)));
			const size_t before = harness.Context.GetUndoStack().GetPosition();
			result = harness.Try("lighting.keepHazeOut", nlohmann::json::object());
			bool pending = result.IsPending();
			for (int poll = 0; poll < 20 && pending; poll++)
				pending = !result.Pending(harness.Context);
			CHECK(pending); // Judged on this thread, the 20 polls would have answered
			CHECK(harness.Context.GetUndoStack().GetPosition() == before);
			open = true;
			gate.Wait();
			answer.reset();
			REQUIRE(Tests::WaitUntil([&]() { return (answer = result.Pending(harness.Context)).has_value(); }, std::chrono::minutes(1)));
			REQUIRE_MESSAGE(answer->Success, answer->Error);
			CHECK(answer->Value["entities"].size() == 3);
			harness.Run("edit.undo");
		}

		// A save meanwhile changes nothing it looks at; a scene that is being opened ends it.
		result = harness.Try("lighting.keepHazeOut", nlohmann::json::object());
		REQUIRE(result.IsPending());
		CHECK_FALSE(result.Pending(harness.Context));
		const EditorCommandResult saved = Tests::CompleteCommand(harness.Context, harness.Commands.Execute(harness.Context, "scene.saveAs", { { "path", "Scenes/Crypts.stscene" } }));
		REQUIRE_MESSAGE(saved.Success, saved.Error);
		answer.reset();
		REQUIRE(Tests::WaitUntil([&]() { return (answer = result.Pending(harness.Context)).has_value(); }, std::chrono::minutes(1)));
		CHECK_MESSAGE(answer->Success, answer->Error);
		harness.Run("edit.undo");
		result = harness.Try("lighting.keepHazeOut", nlohmann::json::object());
		REQUIRE(result.IsPending());
		EditorCommandResult opening = harness.Commands.Execute(harness.Context, "scene.open", { { "scene", saved.Value["scene"] }, { "force", true } });
		REQUIRE_MESSAGE(opening.Success, opening.Error);
		REQUIRE(opening.IsPending());
		answer = result.Pending(harness.Context);
		REQUIRE(answer);
		CHECK_FALSE(answer->Success);
		CHECK_MESSAGE(answer->Error.find("being opened") != std::string::npos, answer->Error);
		opening = Tests::CompleteCommand(harness.Context, std::move(opening));
		REQUIRE_MESSAGE(opening.Success, opening.Error);

		// Given up on (the client left) with a judgement on its way: the thread is let go before what it reads.
		{
			Tests::ScopedJobSystem jobs(1, 1);
			result = harness.Try("lighting.keepHazeOut", nlohmann::json::object());
			REQUIRE(result.IsPending());
			CHECK_FALSE(result.Pending(harness.Context));
			result = {};
		}
	}
}
