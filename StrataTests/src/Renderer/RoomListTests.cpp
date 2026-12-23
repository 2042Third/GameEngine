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
		CHECK_FALSE(RoomList::Gather(scene, camera, nullptr).SceneHasRooms);

		Entity room = AddRoom(scene, glm::vec3(103.0f, 2.0f, -50.0f), glm::vec3(1.0f, 2.0f, 3.0f));
		TransformComponent& transform = room.GetComponent<TransformComponent>();
		transform.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		transform.Scale = glm::vec3(2.0f, 1.0f, 1.0f);
		room.MarkModified<TransformComponent>();
		scene.UpdateWorldTransforms();
		RoomList::RoomsInView rooms = RoomList::Gather(scene, camera, nullptr);
		CHECK(rooms.SceneHasRooms);
		REQUIRE(rooms.Rooms.size() == 1);
		// Turned a quarter around Y: its X extent (2 m with the scale) lies along the world's Z, its Z extent (3 m) along X.
		const auto check = [&](const glm::vec3& offset, const glm::vec3& expected)
		{
			const glm::vec3 local = glm::abs(ToRoom(rooms.Rooms[0], glm::vec3(103.0f, 2.0f, -50.0f) + offset, camera));
			for (int axis = 0; axis < 3; axis++)
				CHECK(local[axis] == doctest::Approx(expected[axis]).epsilon(1e-4));
		};
		check(glm::vec3(0.0f), glm::vec3(0.0f));
		check(glm::vec3(3.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		check(glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		check(glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.5f, 0.0f, 0.0f));

		// Room off, inactive or without a size: no room.
		room.GetComponent<ReflectionProbeComponent>().Room = false;
		CHECK_FALSE(RoomList::Gather(scene, camera, nullptr).SceneHasRooms);
		room.GetComponent<ReflectionProbeComponent>().Room = true;
		room.SetActive(false);
		scene.UpdateWorldTransforms();
		CHECK_FALSE(RoomList::Gather(scene, camera, nullptr).SceneHasRooms);
		room.SetActive(true);
		room.GetComponent<TransformComponent>().Scale = glm::vec3(1.0f, 0.0f, 1.0f);
		room.MarkModified<TransformComponent>();
		scene.UpdateWorldTransforms();
		CHECK_FALSE(RoomList::Gather(scene, camera, nullptr).SceneHasRooms);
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
		const Frustum view(Math::PerspectiveReverseZ(glm::radians(60.0f), 1.0f, 0.1f, 10000.0f) * glm::lookAt(camera, glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f)));
		RoomList::RoomsInView rooms = RoomList::Gather(scene, camera, &view);
		CHECK(rooms.Rooms.empty());
		CHECK(rooms.SceneHasRooms); // Out of view, not out of the scene
		CHECK(RoomList::Gather(scene, camera, nullptr).Rooms.size() == 1);

		// Made from far to near, 5 m apart: the nearest are kept, the room the camera stands in first.
		for (uint32_t index = RenderData::c_MaxRooms + 4; index > 0; index--)
			AddRoom(scene, glm::vec3(0.0f, 0.0f, -5.0f * static_cast<float>(index - 1)), glm::vec3(1.0f));
		scene.UpdateWorldTransforms();
		rooms = RoomList::Gather(scene, camera, &view);
		REQUIRE(rooms.Rooms.size() == RenderData::c_MaxRooms);
		for (size_t index = 0; index < rooms.Rooms.size(); index++)
		{
			CAPTURE(index);
			CHECK(glm::length(ToRoom(rooms.Rooms[index], glm::vec3(0.0f, 0.0f, -5.0f * static_cast<float>(index)), camera)) < 1e-3f);
		}
		// Without a view the one behind the camera, 18 m away, counts too: fifth nearest, after those 0, 4, 9 and 14 m away.
		rooms = RoomList::Gather(scene, camera, nullptr);
		REQUIRE(rooms.Rooms.size() == RenderData::c_MaxRooms);
		CHECK(glm::length(ToRoom(rooms.Rooms[4], glm::vec3(0.0f, 0.0f, 20.0f), camera)) < 1e-3f);
	}
}
