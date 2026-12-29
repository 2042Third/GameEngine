#include <doctest/doctest.h>

#include <Strata/Math/Math.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/RoomList.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>

using namespace Strata;

namespace
{

	Entity AddRoom(Scene& scene, const glm::vec3& position, const glm::vec3& extents)
	{
		Entity entity = scene.CreateEntity("Room");
		entity.GetComponent<TransformComponent>().Translation = position;
		entity.MarkModified<TransformComponent>();
		ReflectionProbeComponent& probe = entity.AddComponent<ReflectionProbeComponent>();
		probe.Extents = extents;
		probe.Room = true;
		return entity;
	}

	// Where a world point lies in a listed room: each part within [-1, 1] inside its box.
	glm::vec3 ToRoom(const RenderData::RoomData& room, const glm::vec3& world, const glm::vec3& camera)
	{
		const glm::vec4 relative(world - camera, 1.0f);
		return glm::vec3(glm::dot(room.Rows[0], relative), glm::dot(room.Rows[1], relative), glm::dot(room.Rows[2], relative));
	}

}

TEST_SUITE("Renderer.RoomList")
{
	TEST_CASE("Rooms are the active probes with Room on, with or without a capture, their boxes following their entities")
	{
		Scene scene;
		const glm::vec3 camera(100.0f, 2.0f, -50.0f);
		RoomList rooms;
		rooms.Gather(scene, camera, nullptr);
		CHECK_FALSE(rooms.HasRooms());
		CHECK(rooms.GetNearestDistance() == std::numeric_limits<float>::max());

		Entity room = AddRoom(scene, glm::vec3(103.0f, 2.0f, -50.0f), glm::vec3(1.0f, 2.0f, 3.0f));
		TransformComponent& transform = room.GetComponent<TransformComponent>();
		transform.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		transform.Scale = glm::vec3(2.0f, 1.0f, 1.0f);
		room.MarkModified<TransformComponent>();
		scene.UpdateWorldTransforms();
		rooms.Gather(scene, camera, nullptr);
		CHECK(rooms.HasRooms());
		REQUIRE(rooms.GetRooms().size() == 1);
		// Its near side is 0 m away: 3 m along X from the camera, as wide.
		CHECK(rooms.GetNearestDistance() == doctest::Approx(0.0f));
		// Turned a quarter around Y: its X extent (2 m with the scale) lies along the world's Z, its Z extent (3 m) along X.
		const auto check = [&](const glm::vec3& offset, const glm::vec3& expected)
		{
			const glm::vec3 local = glm::abs(ToRoom(rooms.GetRooms()[0], glm::vec3(103.0f, 2.0f, -50.0f) + offset, camera));
			for (int axis = 0; axis < 3; axis++)
				CHECK(local[axis] == doctest::Approx(expected[axis]).epsilon(1e-4));
		};
		check(glm::vec3(0.0f), glm::vec3(0.0f));
		check(glm::vec3(3.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		check(glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		check(glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.5f, 0.0f, 0.0f));

		// Room off, inactive or without a size: no room.
		room.GetComponent<ReflectionProbeComponent>().Room = false;
		rooms.Gather(scene, camera, nullptr);
		CHECK_FALSE(rooms.HasRooms());
		room.GetComponent<ReflectionProbeComponent>().Room = true;
		room.SetActive(false);
		scene.UpdateWorldTransforms();
		rooms.Gather(scene, camera, nullptr);
		CHECK_FALSE(rooms.HasRooms());
		room.SetActive(true);
		room.GetComponent<TransformComponent>().Scale = glm::vec3(1.0f, 0.0f, 1.0f);
		room.MarkModified<TransformComponent>();
		scene.UpdateWorldTransforms();
		rooms.Gather(scene, camera, nullptr);
		CHECK_FALSE(rooms.HasRooms());
	}

	TEST_CASE("A box of values that are no numbers takes the smallest size, and one at no place is none")
	{
		const float nan = std::numeric_limits<float>::quiet_NaN();
		ReflectionProbeComponent probe;
		probe.Extents = glm::vec3(nan, -1.0f, 2.0f);
		const std::optional<ReflectionProbeBox> box = ReflectionProbeBox::Create(probe, glm::mat4(1.0f));
		REQUIRE(box);
		CHECK(box->Extents == glm::vec3(ReflectionProbeComponent::c_MinExtent, ReflectionProbeComponent::c_MinExtent, 2.0f));
		glm::mat4 nowhere(1.0f);
		nowhere[3].y = nan;
		CHECK_FALSE(ReflectionProbeBox::Create(probe, nowhere));
	}

	TEST_CASE("A view lists the rooms it sees, nearest first and at most as many as fit; every ray needs all of them")
	{
		Scene scene;
		const glm::vec3 camera(0.0f);
		AddRoom(scene, glm::vec3(0.0f, 0.0f, 20.0f), glm::vec3(2.0f));
		scene.UpdateWorldTransforms();
		const glm::mat4 view = Math::PerspectiveReverseZ(glm::radians(60.0f), 1.0f, 0.1f, 10000.0f) * glm::lookAt(camera, glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		RoomList rooms;
		rooms.Gather(scene, camera, &view);
		CHECK(rooms.GetRooms().empty());
		CHECK(rooms.HasRooms()); // Out of view, not out of the scene
		CHECK(rooms.GetNearestDistance() == std::numeric_limits<float>::max());
		CHECK(rooms.GetScreenBounds().x > rooms.GetScreenBounds().z);
		rooms.Gather(scene, camera, nullptr);
		CHECK(rooms.GetRooms().size() == 1);
		// No ray enters a listed room before this distance: 18 m to its near side, and a little less for rounding.
		CHECK(rooms.GetNearestDistance() <= 18.0f);
		CHECK(rooms.GetNearestDistance() == doctest::Approx(18.0f).epsilon(0.002));

		// Made from far to near, 5 m apart: the nearest are kept, the room the camera stands in first.
		for (uint32_t index = RenderData::c_MaxRooms + 4; index > 0; index--)
			AddRoom(scene, glm::vec3(0.0f, 0.0f, -5.0f * static_cast<float>(index - 1)), glm::vec3(1.0f));
		scene.UpdateWorldTransforms();
		rooms.Gather(scene, camera, &view);
		CHECK(rooms.GetNearestDistance() == 0.0f);
		REQUIRE(rooms.GetRooms().size() == RenderData::c_MaxRooms);
		for (size_t index = 0; index < rooms.GetRooms().size(); index++)
		{
			CAPTURE(index);
			CHECK(glm::length(ToRoom(rooms.GetRooms()[index], glm::vec3(0.0f, 0.0f, -5.0f * static_cast<float>(index)), camera)) < 1e-3f);
		}
		// Without a view the one behind the camera, 18 m away, counts too: fifth nearest, after those 0, 4, 9 and 14 m away.
		rooms.Gather(scene, camera, nullptr);
		REQUIRE(rooms.GetRooms().size() == RenderData::c_MaxRooms);
		CHECK(glm::length(ToRoom(rooms.GetRooms()[4], glm::vec3(0.0f, 0.0f, 20.0f), camera)) < 1e-3f);
		CHECK(rooms.GetViewCount() == RenderData::c_MaxRooms);
	}

	TEST_CASE("A view with rays that go elsewhere lists the rooms outside it after its own, which keep their places, distance and bounds")
	{
		Scene scene;
		const glm::vec3 camera(0.0f);
		const glm::mat4 view = Math::PerspectiveReverseZ(glm::radians(60.0f), 1.0f, 0.1f, 10000.0f) * glm::lookAt(camera, glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		AddRoom(scene, glm::vec3(0.0f, 0.0f, 9.0f), glm::vec3(1.0f));   // Behind the camera, nearer than those in view
		AddRoom(scene, glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(1.0f));
		AddRoom(scene, glm::vec3(0.0f, 0.0f, -30.0f), glm::vec3(1.0f));
		AddRoom(scene, glm::vec3(0.0f, 0.0f, -20.0f), glm::vec3(1.0f));
		scene.UpdateWorldTransforms();
		RoomList alone;
		alone.Gather(scene, camera, &view);
		CHECK(alone.GetViewCount() == 2);
		REQUIRE(alone.GetRooms().size() == 2);
		RoomList rooms;
		rooms.Gather(scene, camera, &view, true);
		CHECK(rooms.GetViewCount() == 2);
		REQUIRE(rooms.GetRooms().size() == 4);
		const float places[] = { -20.0f, -30.0f, 5.0f, 9.0f };
		for (size_t index = 0; index < std::size(places); index++)
			CHECK(glm::length(ToRoom(rooms.GetRooms()[index], glm::vec3(0.0f, 0.0f, places[index]), camera)) < 1e-3f);
		CHECK(rooms.GetNearestDistance() == alone.GetNearestDistance());
		CHECK(rooms.GetScreenBounds() == alone.GetScreenBounds());

		// More than fit: none in view gives its place to one outside.
		for (uint32_t index = 0; index < RenderData::c_MaxRooms; index++)
			AddRoom(scene, glm::vec3(0.0f, 0.0f, 3.0f + 0.01f * static_cast<float>(index)), glm::vec3(1.0f));
		scene.UpdateWorldTransforms();
		rooms.Gather(scene, camera, &view, true);
		CHECK(rooms.GetViewCount() == 2);
		REQUIRE(rooms.GetRooms().size() == RenderData::c_MaxRooms);
		CHECK(glm::length(ToRoom(rooms.GetRooms()[1], glm::vec3(0.0f, 0.0f, -30.0f), camera)) < 1e-3f);
		CHECK(rooms.GetScreenBounds() == alone.GetScreenBounds());

		// Only outside: the view's own part is as empty as without them.
		Scene behind;
		AddRoom(behind, glm::vec3(0.0f, 0.0f, 9.0f), glm::vec3(1.0f));
		behind.UpdateWorldTransforms();
		rooms.Gather(behind, camera, &view, true);
		CHECK(rooms.HasRooms());
		CHECK(rooms.GetViewCount() == 0);
		CHECK(rooms.GetRooms().size() == 1);
		CHECK(rooms.GetNearestDistance() == std::numeric_limits<float>::max());
		CHECK(rooms.GetScreenBounds().x > rooms.GetScreenBounds().z);
	}

	TEST_CASE("The rooms' part of the image holds every ray that crosses one, and all of it when a room reaches the camera")
	{
		Scene scene;
		const glm::vec3 camera(500.0f, 2.0f, -300.0f);
		const glm::mat4 view = Math::PerspectiveReverseZ(glm::radians(60.0f), 1.0f, 0.1f, 10000.0f) * glm::lookAt(camera, camera + glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		// 10 to 14 m ahead, 2 m wide and high, 3 m to the right: its near face reaches furthest out, its far face furthest in.
		Entity room = AddRoom(scene, camera + glm::vec3(3.0f, 0.0f, -12.0f), glm::vec3(1.0f, 1.0f, 2.0f));
		scene.UpdateWorldTransforms();
		RoomList rooms;
		rooms.Gather(scene, camera, &view);
		const float edge = std::tan(glm::radians(30.0f)); // Half the image's width a meter ahead
		const auto check = [&rooms](const glm::vec4& expected)
		{
			for (int side = 0; side < 4; side++)
			{
				CAPTURE(side);
				CHECK(rooms.GetScreenBounds()[side] == doctest::Approx(expected[side]).epsilon(1e-4));
			}
		};
		check(glm::vec4(0.5f + 0.5f * 2.0f / 14.0f / edge, 0.5f - 0.5f / 10.0f / edge, 0.5f + 0.5f * 4.0f / 10.0f / edge, 0.5f + 0.5f / 10.0f / edge));
		// A second one widens it, to the left and up.
		AddRoom(scene, camera + glm::vec3(-3.0f, 2.0f, -12.0f), glm::vec3(1.0f, 1.0f, 2.0f));
		scene.UpdateWorldTransforms();
		rooms.Gather(scene, camera, &view);
		check(glm::vec4(0.5f - 0.5f * 4.0f / 10.0f / edge, 0.5f - 0.5f * 3.0f / 10.0f / edge, 0.5f + 0.5f * 4.0f / 10.0f / edge, 0.5f + 0.5f / 10.0f / edge));

		const auto isEverywhere = [&rooms]()
		{
			const glm::vec4& bounds = rooms.GetScreenBounds();
			return bounds.x < -1.0e6f && bounds.y < -1.0e6f && bounds.z > 1.0e6f && bounds.w > 1.0e6f;
		};
		CHECK_FALSE(isEverywhere());
		rooms.Gather(scene, camera, nullptr);
		CHECK(isEverywhere());
		// Beside the camera, half of it behind.
		room.GetComponent<TransformComponent>().Translation = camera + glm::vec3(1.5f, 0.0f, -1.0f);
		room.MarkModified<TransformComponent>();
		scene.UpdateWorldTransforms();
		rooms.Gather(scene, camera, &view);
		CHECK(isEverywhere());
	}
}
