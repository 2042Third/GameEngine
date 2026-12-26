#include <doctest/doctest.h>

#include "Animation/SkinnedMeshTestUtils.h"
#include "Editor/BoxResize.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/PlanarReflectionFit.h"
#include "Editor/PlanarReflectionStatus.h"
#include "TestHelpers.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Math/Math.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/PlanarReflectionOrder.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/Texture.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace Strata;

namespace
{

	struct PlaneHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;

		explicit PlaneHarness(const std::string& name)
		{
			const std::filesystem::path directory = Tests::CreateTemporaryDirectory(name) / "Game";
			Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
			// The template's ground and light would be surfaces of their own.
			std::vector<UUID> ids;
			for (const auto [entity, id] : GetScene().GetRegistry().view<IDComponent>().each())
				ids.push_back(id.ID);
			for (const UUID id : ids)
			{
				if (Entity entity = GetScene().GetEntityByUUID(id))
					GetScene().DestroyEntity(entity);
			}
			Context.GetUndoStack().Clear();
		}

		EditorCommandResult Try(std::string_view command, const nlohmann::json& parameters)
		{
			EditorCommandResult result = Commands.Execute(Context, command, parameters);
			REQUIRE_FALSE(result.IsPending());
			return result;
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

		Entity Add(const char* name, AssetHandle mesh, const glm::vec3& translation, const glm::vec3& eulerDegrees = glm::vec3(0.0f), const glm::vec3& scale = glm::vec3(1.0f),
			Entity parent = {})
		{
			Entity entity = parent ? GetScene().CreateChildEntity(parent, name) : GetScene().CreateEntity(name);
			TransformComponent& transform = entity.GetComponent<TransformComponent>();
			transform.Translation = translation;
			transform.Rotation = Math::EulerDegreesToQuat(eulerDegrees);
			transform.Scale = scale;
			entity.MarkModified<TransformComponent>();
			if (mesh.IsValid())
				entity.AddComponent<MeshRendererComponent>().Mesh = mesh;
			return entity;
		}

		// A mesh of rectangles, each given by a corner and its two sides (their cross product is the way out).
		struct Quad
		{
			glm::vec3 Corner;
			glm::vec3 SideA;
			glm::vec3 SideB;
		};
		AssetHandle AddQuads(const std::vector<Quad>& quads)
		{
			std::vector<glm::vec3> positions;
			std::vector<uint32_t> indices;
			for (const Quad& quad : quads)
			{
				const uint32_t first = static_cast<uint32_t>(positions.size());
				positions.insert(positions.end(), { quad.Corner, quad.Corner + quad.SideA, quad.Corner + quad.SideA + quad.SideB, quad.Corner + quad.SideB });
				indices.insert(indices.end(), { first, first + 1, first + 2, first, first + 2, first + 3 });
			}
			std::vector<MeshVertexAttributes> attributes(positions.size());
			Submesh submesh;
			submesh.LODs.push_back({ 0, static_cast<uint32_t>(indices.size()), 0.0f });
			submesh.VertexCount = static_cast<uint32_t>(positions.size());
			for (const glm::vec3& position : positions)
				submesh.Bounds.Expand(position);
			const Ref<Mesh> mesh = Mesh::Create(std::move(positions), std::move(attributes), std::move(indices), { submesh });
			REQUIRE(mesh);
			return AssetManager::GetActive()->AddMemoryAsset(mesh, {});
		}

		AssetHandle AddMaterial(const MaterialProperties& properties) { return AssetManager::GetActive()->AddMemoryAsset(Material::Create(properties), {}); }
		AssetHandle AddMaterial(float roughness, float metallic = 0.0f)
		{
			MaterialProperties properties;
			properties.Roughness = roughness;
			properties.Metallic = metallic;
			return AddMaterial(properties);
		}
		static void Use(Entity entity, AssetHandle material)
		{
			entity.GetComponent<MeshRendererComponent>().Material = material;
			entity.MarkModified<MeshRendererComponent>();
		}
	};

	nlohmann::json Json(const glm::vec3& value)
	{
		return { value.x, value.y, value.z };
	}

	PlanarReflectionOrder::Plane GetPlane(Entity entity)
	{
		PlanarReflectionOrder::Plane plane;
		REQUIRE(PlanarReflectionOrder::MakePlane(entity.GetScene()->GetWorldTransform(entity), entity.GetComponent<PlanarReflectionComponent>().Size, plane));
		return plane;
	}

	// The largest distance from a corner of the entity's rectangle to the nearest of the points, and from a point to the nearest
	// corner: 0 where they are the same four.
	float GetCornerError(Entity entity, const std::array<glm::vec3, 4>& expected)
	{
		const PlanarReflectionOrder::Plane plane = GetPlane(entity);
		const glm::vec3 center(plane.Center);
		const std::array<glm::vec3, 4> corners = { center - plane.HalfX - plane.HalfZ, center + plane.HalfX - plane.HalfZ, center + plane.HalfX + plane.HalfZ,
			center - plane.HalfX + plane.HalfZ };
		float worst = 0.0f;
		for (const auto& [from, to] : { std::pair(&corners, &expected), std::pair(&expected, &corners) })
		{
			for (const glm::vec3& corner : *from)
			{
				float nearest = std::numeric_limits<float>::max();
				for (const glm::vec3& other : *to)
					nearest = std::min(nearest, glm::distance(corner, other));
				worst = std::max(worst, nearest);
			}
		}
		return worst;
	}

	// The corners of a face of the built-in cube as it stands in the world.
	std::array<glm::vec3, 4> GetCubeFace(Entity cube, int axis, float sign)
	{
		const glm::mat4 world = cube.GetScene()->GetWorldTransform(cube);
		std::array<glm::vec3, 4> corners;
		for (int corner = 0; corner < 4; corner++)
		{
			glm::vec3 local;
			local[axis] = 0.5f * sign;
			local[(axis + 1) % 3] = corner & 1 ? 0.5f : -0.5f;
			local[(axis + 2) % 3] = corner & 2 ? 0.5f : -0.5f;
			corners[static_cast<size_t>(corner)] = glm::vec3(world * glm::vec4(local, 1.0f));
		}
		return corners;
	}
	glm::vec3 GetMiddle(const std::array<glm::vec3, 4>& corners)
	{
		return 0.25f * (corners[0] + corners[1] + corners[2] + corners[3]);
	}

}

TEST_SUITE("Editor.PlanarReflections")
{
	TEST_CASE("A planar reflection takes the place, the turn and the size of the face it is laid on, on turned, stretched and mirrored blocks")
	{
		PlaneHarness harness("PlanarFitFaces");
		Entity group = harness.Add("Group", UUID::Null(), { 3.0f, 0.0f, -8.0f }, { 0.0f, 25.0f, 0.0f }, { 2.0f, 1.0f, 0.5f });
		const Entity blocks[] = {
			harness.Add("Straight", BuiltinAssets::CubeMesh, { 0.0f, 1.0f, 0.0f }, {}, { 4.0f, 2.0f, 0.2f }),
			harness.Add("Turned", BuiltinAssets::CubeMesh, { 20.0f, 3.0f, 5.0f }, { 20.0f, -35.0f, 70.0f }, { 3.0f, 0.5f, 1.5f }),
			harness.Add("Mirrored", BuiltinAssets::CubeMesh, { -20.0f, 3.0f, 5.0f }, { 0.0f, 40.0f, 0.0f }, { -3.0f, 2.0f, 1.5f }),
			harness.Add("Far", BuiltinAssets::CubeMesh, { 9000.0f, 12.0f, -9000.0f }, { 0.0f, 15.0f, 0.0f }, { 6.0f, 1.0f, 3.0f }),
			// Turned under a group stretched unevenly and turned: its faces are skewed, and still flat.
			harness.Add("Sheared", BuiltinAssets::CubeMesh, { 0.5f, 1.0f, 0.5f }, { 0.0f, 30.0f, 0.0f }, { 1.0f, 2.0f, 1.0f }, group) };
		for (Entity block : blocks)
		{
			CAPTURE(block.GetName());
			for (int axis = 0; axis < 3; axis++)
			{
				for (const float sign : { -1.0f, 1.0f })
				{
					CAPTURE(axis);
					CAPTURE(sign);
					const std::array<glm::vec3, 4> face = GetCubeFace(block, axis, sign);
					const glm::vec3 middle = GetMiddle(face);
					const glm::vec3 inside = GetMiddle(GetCubeFace(block, axis, -sign));
					const size_t steps = harness.GetSteps();
					const nlohmann::json added = harness.Run("lighting.addPlanarReflection", { { "surface", UUIDToJson(block.GetUUID()) }, { "point", Json(middle) } });
					CHECK(harness.GetSteps() == steps + 1);
					Entity plane = harness.Find(added["entity"]);
					REQUIRE(plane);
					CHECK(plane.GetParent() == block);
					CHECK(added["fitted"] == true);
					CHECK(added["surface"] == UUIDToJson(block.GetUUID()));
					// The transforms of a scene are floats: a millimeter at 10 km.
					CHECK(GetCornerError(plane, face) < (block.GetName() == "Far" ? 3e-3f : 1e-4f));
					CHECK(plane.GetComponent<TransformComponent>().Scale == glm::vec3(1.0f));
					CHECK(plane.GetComponent<PlanarReflectionComponent>().BlendDistance == 0.0f);
					// It mirrors away from the block.
					CHECK(glm::dot(GetPlane(plane).Normal, middle - inside) > 0.0f);
					harness.Run("edit.undo");
					CHECK(harness.GetSteps() == steps);
					CHECK_FALSE(harness.Find(added["entity"]));
				}
			}
		}
	}

	TEST_CASE("Without a point the largest face is taken, of those that look the given way or toward the viewer")
	{
		PlaneHarness harness("PlanarFitChoice");
		Entity panel = harness.Add("Panel", BuiltinAssets::CubeMesh, { 0.0f, 1.0f, 0.0f }, {}, { 4.0f, 2.0f, 0.2f });
		const auto normalOf = [&](nlohmann::json parameters)
		{
			parameters["surface"] = UUIDToJson(panel.GetUUID());
			return harness.Run("lighting.addPlanarReflection", parameters)["normal"].get<std::vector<float>>();
		};
		CHECK(std::abs(normalOf({})[2]) == doctest::Approx(1.0f));
		CHECK(normalOf({ { "viewer", { 1, 1, 8 } } })[2] == doctest::Approx(1.0f));
		CHECK(normalOf({ { "viewer", { 1, 1, -8 } } })[2] == doctest::Approx(-1.0f));
		CHECK(normalOf({ { "direction", { 0, 5, 0 } } })[1] == doctest::Approx(1.0f));
		CHECK(normalOf({ { "direction", { -1, 0.2, 0 } } })[0] == doctest::Approx(-1.0f));
		// A one-sided panel seen from behind has one face all the same; a direction is meant.
		Entity glass = harness.Add("Glass", BuiltinAssets::PlaneMesh, { 0.0f, 5.0f, 0.0f });
		const nlohmann::json behind = harness.Run("lighting.addPlanarReflection", { { "surface", UUIDToJson(glass.GetUUID()) }, { "viewer", { 0, 0, 0 } } });
		CHECK(behind["normal"][1].get<float>() == doctest::Approx(1.0f));
		const size_t steps = harness.GetSteps();
		const EditorCommandResult down = harness.Try("lighting.addPlanarReflection", { { "surface", UUIDToJson(glass.GetUUID()) }, { "direction", { 0, -1, 0 } } });
		CHECK_FALSE(down.Success);
		CHECK(down.Error == "No face of 'Glass' looks that way");
		CHECK(harness.GetSteps() == steps);
	}

	TEST_CASE("A face is what lies in one plane and hangs together: other floors of the model stay out, joints and small steps do not split it")
	{
		PlaneHarness harness("PlanarFitMesh");
		const glm::vec3 x(1.0f, 0.0f, 0.0f);
		const glm::vec3 back(0.0f, 0.0f, -1.0f);
		// A room of three boards with joints of 5 mm, the middle one 4 mm lower; at the same height 6 m away another room, larger;
		// and a step 10 cm up beside the boards.
		const AssetHandle house = harness.AddQuads({
			{ { 0.0f, 0.0f, 0.0f }, 1.0f * x, 3.0f * back },
			{ { 1.005f, -0.004f, 0.0f }, 0.99f * x, 3.0f * back },
			{ { 2.0f, 0.0f, 0.0f }, 1.0f * x, 3.0f * back },
			{ { 9.0f, 0.0f, 0.0f }, 8.0f * x, 8.0f * back },
			{ { 3.0f, 0.1f, 0.0f }, 1.0f * x, 3.0f * back } });
		Entity rooms = harness.Add("House", house, { 0.0f, 0.0f, 0.0f });
		const nlohmann::json small = harness.Run("lighting.addPlanarReflection", { { "surface", UUIDToJson(rooms.GetUUID()) }, { "point", { 1.5, 0, -1 } } });
		CHECK(small["size"][0].get<float>() == doctest::Approx(3.0f));
		CHECK(small["size"][1].get<float>() == doctest::Approx(3.0f));
		CHECK(small["center"][0].get<float>() == doctest::Approx(1.5f));
		// Not one plane: it lies between the boards, and keeps the fade at its edges.
		const float height = small["center"][1].get<float>();
		CHECK(height < 0.0f);
		CHECK(height > -0.004f);
		CHECK(harness.Find(small["entity"]).GetComponent<PlanarReflectionComponent>().BlendDistance == PlanarReflectionComponent().BlendDistance);
		// Without a point, the larger room.
		const nlohmann::json large = harness.Run("lighting.addPlanarReflection", { { "surface", UUIDToJson(rooms.GetUUID()) } });
		CHECK(large["size"][0].get<float>() == doctest::Approx(8.0f));
		CHECK(large["center"][0].get<float>() == doctest::Approx(13.0f));

		// A mirror modeled at 30 degrees in its file is boxed along its own edges, a disc along the axes.
		const glm::vec3 along = glm::normalize(glm::vec3(std::sqrt(3.0f), 0.0f, -1.0f));
		const glm::vec3 across = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), along);
		Entity slanted = harness.Add("Slanted", harness.AddQuads({ { { 0.0f, 0.0f, 0.0f }, 4.0f * along, 1.0f * across } }), { 0.0f, 3.0f, 0.0f });
		const nlohmann::json tight = harness.Run("lighting.addPlanarReflection", { { "surface", UUIDToJson(slanted.GetUUID()) } });
		CHECK(tight["size"][0].get<float>() == doctest::Approx(4.0f));
		CHECK(tight["size"][1].get<float>() == doctest::Approx(1.0f));
		Entity table = harness.Add("Table", BuiltinAssets::CylinderMesh, { 0.0f, 8.0f, 0.0f });
		const nlohmann::json round = harness.Run("lighting.addPlanarReflection", { { "surface", UUIDToJson(table.GetUUID()) }, { "direction", { 0, 1, 0 } } });
		CHECK(round["size"][0].get<float>() == doctest::Approx(1.0f));
		CHECK(round["size"][1].get<float>() == doctest::Approx(1.0f));
		CHECK(glm::angle(harness.Find(round["entity"]).GetComponent<TransformComponent>().Rotation) == doctest::Approx(0.0f));
	}

	TEST_CASE("lighting.addPlanarReflection finds the surface at a point, and puts a default rectangle where there is none")
	{
		PlaneHarness harness("PlanarAddPoint");
		Entity floor = harness.Add("Floor", BuiltinAssets::CubeMesh, { 0.0f, -0.5f, 0.0f }, {}, { 12.0f, 1.0f, 6.0f });
		harness.Add("Wall", BuiltinAssets::CubeMesh, { 0.0f, 2.0f, -3.5f }, {}, { 12.0f, 4.0f, 1.0f });
		const nlohmann::json onFloor = harness.Run("lighting.addPlanarReflection", { { "point", { 2.0, 0.3, 1.0 } } });
		CHECK(onFloor["surface"] == UUIDToJson(floor.GetUUID()));
		CHECK(harness.Find(onFloor["entity"]).GetName() == "Planar Reflection");
		CHECK(onFloor["size"][0].get<float>() == doctest::Approx(12.0f));
		CHECK(onFloor["center"][1].get<float>() == doctest::Approx(0.0f));
		// The built-in material is rough: the command says so.
		CHECK(onFloor["problem"].get<std::string>().find("'Floor' is too rough to mirror") == 0);
		const nlohmann::json onWall = harness.Run("lighting.addPlanarReflection", { { "point", { 2.0, 2.0, -2.9 } }, { "direction", { 0, 0, 1 } }, { "name", "Glass" } });
		CHECK(harness.Find(onWall["surface"]).GetName() == "Wall");
		CHECK(harness.Find(onWall["entity"]).GetName() == "Glass");
		CHECK(onFloor["existing"] == false);
		// The floor has its mirror: a second would show nothing new, so the first is the answer and nothing changes.
		const size_t steps = harness.GetSteps();
		const nlohmann::json again = harness.Run("lighting.addPlanarReflection", { { "point", { -3.0, 0.2, 1.0 } } });
		CHECK(again["existing"] == true);
		CHECK(again["entity"] == onFloor["entity"]);
		CHECK(harness.GetSteps() == steps);
		// An inactive one, or one that covers a part of the face, is no reason not to make it; the name is counted up.
		harness.Find(onFloor["entity"]).SetActive(false);
		const nlohmann::json second = harness.Run("lighting.addPlanarReflection", { { "point", { 2.0, 0.3, 1.0 } } });
		CHECK(second["existing"] == false);
		CHECK(harness.Find(second["entity"]).GetName() == "Planar Reflection (1)");
		harness.Find(second["entity"]).GetComponent<PlanarReflectionComponent>().Size.x *= 0.6f;
		CHECK(harness.Run("lighting.addPlanarReflection", { { "point", { 2.0, 0.3, 1.0 } } })["existing"] == false);

		const nlohmann::json alone = harness.Run("lighting.addPlanarReflection", { { "point", { 0.0, 40.0, 0.0 } }, { "direction", { 0, 0, 2 } } });
		CHECK(alone["fitted"] == false);
		CHECK(alone["surface"].is_null());
		CHECK(alone["normal"][2].get<float>() == doctest::Approx(1.0f));
		CHECK(alone["problem"].get<std::string>().find("No surface lies here to show the reflection") == 0);
		const Entity plane = harness.Find(alone["entity"]);
		CHECK_FALSE(plane.GetParent());
		CHECK(plane.GetComponent<PlanarReflectionComponent>().Size == PlanarReflectionComponent().Size);
	}

	TEST_CASE("Fit to Surface lays a plane that was put down by hand on the floor under it, again after the floor grew, and does nothing twice")
	{
		PlaneHarness harness("PlanarRefit");
		Entity floor = harness.Add("Floor", BuiltinAssets::CubeMesh, { 0.0f, -0.5f, 0.0f }, { 0.0f, 20.0f, 0.0f }, { 12.0f, 1.0f, 6.0f });
		Entity group = harness.Add("Group", UUID::Null(), { 1.0f, 2.0f, 3.0f }, { 0.0f, -70.0f, 0.0f }, glm::vec3(2.0f));
		Entity mirror = harness.Add("Mirror", UUID::Null(), {}, {}, glm::vec3(1.0f), group);
		mirror.AddComponent<PlanarReflectionComponent>().MaxRoughness = 0.7f;
		harness.GetScene().SetWorldTransform(mirror, glm::translate(glm::mat4(1.0f), glm::vec3(0.5f, 0.4f, 0.5f)) * glm::mat4_cast(Math::EulerDegreesToQuat({ 12.0f, 0.0f, 5.0f })));
		harness.Context.GetUndoStack().Clear();
		const nlohmann::json id = { { "entity", UUIDToJson(mirror.GetUUID()) } };
		const nlohmann::json fitted = harness.Run("lighting.fitPlanarReflection", id);
		CHECK(fitted["surface"] == UUIDToJson(floor.GetUUID()));
		CHECK(harness.GetSteps() == 1);
		CHECK(mirror.GetParent() == group);
		CHECK(GetCornerError(mirror, GetCubeFace(floor, 1, 1.0f)) < 1e-4f);
		CHECK(mirror.GetComponent<PlanarReflectionComponent>().MaxRoughness == 0.7f); // Its look is the person's
		const TransformComponent once = mirror.GetComponent<TransformComponent>();
		harness.Run("lighting.fitPlanarReflection", id);
		CHECK(harness.GetSteps() == 1);
		CHECK(glm::distance(mirror.GetComponent<TransformComponent>().Translation, once.Translation) < 1e-5f);

		floor.GetComponent<TransformComponent>().Scale.x = 20.0f;
		floor.MarkModified<TransformComponent>();
		harness.Run("lighting.fitPlanarReflection", id);
		CHECK(GetCornerError(mirror, GetCubeFace(floor, 1, 1.0f)) < 1e-4f);

		// One that lost its size, and one given the surface by name from afar.
		mirror.GetComponent<PlanarReflectionComponent>().Size = glm::vec2(0.0f);
		mirror.MarkModified<PlanarReflectionComponent>();
		harness.Run("lighting.fitPlanarReflection", id);
		CHECK(GetCornerError(mirror, GetCubeFace(floor, 1, 1.0f)) < 1e-4f);
		Entity wall = harness.Add("Wall", BuiltinAssets::CubeMesh, { 0.0f, 2.0f, -30.0f }, {}, { 12.0f, 4.0f, 1.0f });
		harness.Run("lighting.fitPlanarReflection", { { "entity", UUIDToJson(mirror.GetUUID()) }, { "surface", UUIDToJson(wall.GetUUID()) } });
		CHECK(GetCornerError(mirror, GetCubeFace(wall, 1, 1.0f)) < 1e-4f); // The face that looks the plane's way
		// One that looks away from the only face of the surface it is given takes that face.
		Entity panel = harness.Add("Panel", BuiltinAssets::PlaneMesh, { 0.0f, 12.0f, 0.0f }, { 180.0f, 0.0f, 0.0f }, glm::vec3(2.0f));
		const nlohmann::json turned = harness.Run("lighting.fitPlanarReflection", { { "entity", UUIDToJson(mirror.GetUUID()) }, { "surface", UUIDToJson(panel.GetUUID()) } });
		CHECK(turned["normal"][1].get<float>() == doctest::Approx(-1.0f));

		// Nowhere near a surface: refused, nothing changed.
		harness.GetScene().SetWorldTransform(mirror, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 50.0f, 0.0f)));
		const size_t steps = harness.GetSteps();
		const EditorCommandResult alone = harness.Try("lighting.fitPlanarReflection", id);
		CHECK_FALSE(alone.Success);
		CHECK(alone.Error.find("No surface lies within 1 m of 'Mirror'") == 0);
		CHECK(harness.GetSteps() == steps);
	}

	TEST_CASE("The commands refuse what they cannot lay a mirror on, without a change")
	{
		PlaneHarness harness("PlanarRefusals");
		Entity lamp = harness.Add("Lamp", UUID::Null(), {});
		Entity lost = harness.Add("Lost", UUID(0x1234567), { 0.0f, 1.0f, 0.0f });
		Entity flat = harness.Add("Flat", BuiltinAssets::CubeMesh, { 0.0f, 3.0f, 0.0f }, {}, { 1.0f, 0.0f, 1.0f });
		Entity cube = harness.Add("Cube", BuiltinAssets::CubeMesh, { 0.0f, 6.0f, 0.0f });
		const auto refuse = [&](std::string_view command, const nlohmann::json& parameters, std::string_view reason)
		{
			CAPTURE(parameters.dump());
			const EditorCommandResult result = harness.Try(command, parameters);
			CHECK_FALSE(result.Success);
			CHECK_MESSAGE(result.Error.find(reason) != std::string::npos, result.Error);
		};
		const auto idOf = [](Entity entity) { return UUIDToJson(entity.GetUUID()); };
		refuse("lighting.addPlanarReflection", nlohmann::json::object(), "Pass 'surface'");
		refuse("lighting.addPlanarReflection", { { "surface", idOf(lamp) } }, "'Lamp' has no Mesh Renderer with a mesh");
		refuse("lighting.addPlanarReflection", { { "surface", idOf(lost) } }, "The mesh of 'Lost' is missing");
		refuse("lighting.addPlanarReflection", { { "surface", idOf(flat) } }, "'Flat' has a scale of zero");
		refuse("lighting.addPlanarReflection", { { "surface", idOf(cube) }, { "direction", { 0, 0, 0 } } }, "a direction needs a length");
		refuse("lighting.addPlanarReflection", { { "point", { 1, 2 } } }, "'point'");
		refuse("lighting.fitPlanarReflection", { { "entity", idOf(cube) } }, "has no PlanarReflection component");
		// A character's mesh moves with its bones: no flat face stays where it is. A mirror near one looks past it, too.
		const AssetHandle tube = AssetManager::GetActive()->AddMemoryAsset(Tests::CreateSkinnedTube(), {});
		Entity character = harness.Add("Character", tube, { 0.0f, 9.0f, 0.0f });
		refuse("lighting.addPlanarReflection", { { "surface", idOf(character) } }, "'Character' moves with its bones");
		CHECK_FALSE(PlanarReflectionFit::IsSurface(harness.GetScene(), character));
		CHECK_FALSE(PlanarReflectionFit::IsSurface(harness.GetScene(), lost));
		CHECK_FALSE(PlanarReflectionFit::IsSurface(harness.GetScene(), lamp));
		CHECK(PlanarReflectionFit::IsSurface(harness.GetScene(), cube));
		const AABB& bounds = AssetManager::GetAsset<Mesh>(tube)->GetBounds();
		const glm::vec3 side = character.GetComponent<TransformComponent>().Translation + glm::vec3(bounds.Max.x, bounds.GetCenter().y, bounds.GetCenter().z);
		CHECK_FALSE(PlanarReflectionFit::FindSurface(harness.GetScene(), side, glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f), glm::vec3(0.0f)));
		cube.AddComponent<PlanarReflectionComponent>();
		refuse("lighting.fitPlanarReflection", { { "entity", idOf(cube) }, { "surface", idOf(lamp) } }, "'Lamp' has no Mesh Renderer");
		CHECK(harness.GetSteps() == 0);
		harness.Run("play.start", { { "build", false } });
		refuse("lighting.addPlanarReflection", { { "surface", idOf(cube) } }, "Stop playing first");
		refuse("lighting.fitPlanarReflection", { { "entity", idOf(cube) } }, "Stop playing first");
		harness.Run("play.stop");
	}

	TEST_CASE("The surface under a plane is judged: rough, transparent, unlit, turned away, beside it, missing or right")
	{
		PlaneHarness harness("PlanarJudge");
		using Problem = PlanarReflectionFit::SurfaceProblem;
		Entity floor = harness.Add("Floor", BuiltinAssets::CubeMesh, { 0.0f, -0.5f, 0.0f }, {}, { 8.0f, 1.0f, 8.0f });
		Entity mirror = harness.Add("Mirror", UUID::Null(), {});
		mirror.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(6.0f);
		const auto judge = [&]() { return PlanarReflectionFit::JudgeSurface(harness.GetScene(), mirror); };
		const auto use = [&](const MaterialProperties& properties) { PlaneHarness::Use(floor, harness.AddMaterial(properties)); };

		PlanarReflectionFit::SurfaceReport report = judge();
		CHECK(report.Problem == Problem::TooRough);
		CHECK(report.SingleMaterial);
		CHECK(report.Surface == floor.GetUUID());
		CHECK(report.Name == "Floor");
		CHECK(PlanarReflectionFit::Describe(report).find("'Floor' is too rough to mirror (roughness 0.5)") == 0);

		MaterialProperties properties;
		properties.Roughness = 0.1f;
		use(properties);
		CHECK(judge().Problem == Problem::None);
		CHECK(PlanarReflectionFit::Describe(judge()).empty());
		// The built-in mirror, which the Inspector offers.
		PlaneHarness::Use(floor, BuiltinAssets::MirrorMaterial);
		CHECK(judge().Problem == Problem::None);
		// A map multiplies the factor: its mean counts, in the channel the material reads. Imported floors nearly all have one.
		const auto addMap = [](uint8_t red, uint8_t green)
		{
			TextureSpecification specification;
			specification.Format = TextureFormat::RGBA8;
			TextureMip level { 2, 2, {} };
			for (int texel = 0; texel < 4; texel++)
				level.Data.insert(level.Data.end(), { static_cast<uint8_t>(texel % 2 == 0 ? red : 0), green, 0, 255 });
			TextureMip smallest { 1, 1, { static_cast<uint8_t>(red / 2), green, 0, 255 } };
			const Ref<Texture> texture = Texture::Create(specification, { level, smallest });
			REQUIRE(texture);
			return AssetManager::GetActive()->AddMemoryAsset(texture, {});
		};
		properties.Roughness = 1.0f;
		properties.RoughnessMap = addMap(20, 204);
		use(properties);
		report = judge();
		CHECK(report.Problem == Problem::TooRough);
		CHECK(report.RoughnessMapped);
		CHECK(report.Roughness == doctest::Approx(0.8f));
		CHECK(PlanarReflectionFit::Describe(report).find("(roughness 0.8 on average, by its Roughness Map): lower the material's Roughness, which multiplies the map") != std::string::npos);
		properties.RoughnessChannel = MaterialChannel::R;
		use(properties);
		CHECK(judge().Problem == Problem::None);
		CHECK(judge().Roughness < 0.1f);
		properties.RoughnessChannel = MaterialChannel::G;
		properties.Roughness = 0.3f;
		use(properties);
		CHECK(judge().Problem == Problem::None);
		// A map that is not there leaves the factor, as the renderer does, and so does a material: the default one is drawn.
		properties.Roughness = 1.0f;
		properties.RoughnessMap = UUID(0x77);
		use(properties);
		CHECK(judge().Problem == Problem::TooRough);
		PlaneHarness::Use(floor, UUID(0x78));
		report = judge();
		CHECK(report.Problem == Problem::TooRough);
		CHECK(report.Roughness == doctest::Approx(0.5f));

		properties = {};
		properties.Roughness = 0.05f;
		properties.AlphaMode = MaterialAlphaMode::Blend;
		use(properties);
		CHECK(judge().Problem == Problem::Transparent);
		CHECK(PlanarReflectionFit::Describe(judge()).find("Clear water and glass do not show planes yet: use an opaque material") != std::string::npos);
		properties.AlphaMode = MaterialAlphaMode::Opaque;
		properties.Transmission = 0.8f;
		use(properties);
		CHECK(judge().Problem == Problem::Transparent);
		properties.Transmission = 0.0f;
		properties.Unlit = true;
		use(properties);
		CHECK(judge().Problem == Problem::Unlit);
		properties.Unlit = false;
		use(properties);
		CHECK(judge().Problem == Problem::None);

		TransformComponent& transform = mirror.GetComponent<TransformComponent>();
		transform.Rotation = Math::EulerDegreesToQuat({ 0.0f, 0.0f, 20.0f });
		mirror.MarkModified<TransformComponent>();
		report = judge();
		CHECK(report.Problem == Problem::Tilted);
		CHECK(report.TiltDegrees == doctest::Approx(20.0f).epsilon(0.01));
		transform.Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		// Whole up to three quarters of the Thickness (0.05 m), then fading, then nothing.
		for (const auto& [height, problem] : { std::pair(0.035f, Problem::None), std::pair(0.045f, Problem::Fading), std::pair(-0.045f, Problem::Fading), std::pair(0.06f, Problem::OffPlane) })
		{
			CAPTURE(height);
			transform.Translation.y = height;
			mirror.MarkModified<TransformComponent>();
			CHECK(judge().Problem == problem);
		}
		transform.Translation.y = 0.045f;
		mirror.MarkModified<TransformComponent>();
		CHECK(PlanarReflectionFit::Describe(judge()).find("'Floor' lies 0.045 m behind it, at the end of its Thickness, where the reflection fades out") == 0);
		transform.Translation.y = 0.4f;
		mirror.MarkModified<TransformComponent>();
		report = judge();
		CHECK(report.Problem == Problem::OffPlane);
		CHECK(report.Height == doctest::Approx(-0.4f));
		CHECK(PlanarReflectionFit::Describe(report).find("the nearest surface, 'Floor', is 0.40 m behind it") != std::string::npos);
		transform.Translation.y = 9.0f;
		mirror.MarkModified<TransformComponent>();
		CHECK(judge().Problem == Problem::Missing);

		// A dry floor around a pool: the pool shows it, so the plane is right.
		transform.Translation.y = 0.0f;
		mirror.MarkModified<TransformComponent>();
		properties.Roughness = 0.9f;
		use(properties);
		Entity pool = harness.Add("Pool", BuiltinAssets::PlaneMesh, { 1.5f, 0.001f, 1.5f });
		PlaneHarness::Use(pool, BuiltinAssets::MirrorMaterial);
		CHECK(judge().Problem == Problem::None);
		harness.GetScene().DestroyEntity(pool);
		CHECK(judge().Problem == Problem::TooRough);
	}

	TEST_CASE("Of a mesh with several materials one that takes the reflection is enough, and none is offered to replace them all")
	{
		PlaneHarness harness("PlanarParts");
		using Problem = PlanarReflectionFit::SurfaceProblem;
		// Two halves of a floor, each a submesh with a material of its own.
		std::vector<glm::vec3> positions;
		std::vector<uint32_t> indices;
		std::vector<Submesh> submeshes;
		for (const float left : { -4.0f, 0.0f })
		{
			Submesh part;
			part.BaseVertex = static_cast<uint32_t>(positions.size());
			part.VertexCount = 4;
			part.LODs.push_back({ static_cast<uint32_t>(indices.size()), 6, 0.0f });
			part.Material = harness.AddMaterial(left < 0.0f ? 0.9f : 0.1f);
			for (const glm::vec3& corner : { glm::vec3(left, 0.0f, 4.0f), glm::vec3(left + 4.0f, 0.0f, 4.0f), glm::vec3(left + 4.0f, 0.0f, -4.0f), glm::vec3(left, 0.0f, -4.0f) })
			{
				positions.push_back(corner);
				part.Bounds.Expand(corner);
			}
			indices.insert(indices.end(), { 0, 1, 2, 0, 2, 3 });
			submeshes.push_back(part);
		}
		std::vector<MeshVertexAttributes> attributes(positions.size());
		const Ref<Mesh> mesh = Mesh::Create(std::move(positions), std::move(attributes), std::move(indices), std::move(submeshes));
		REQUIRE(mesh);
		Entity floor = harness.Add("Parquet", AssetManager::GetActive()->AddMemoryAsset(mesh, {}), {});
		Entity mirror = harness.Add("Mirror", UUID::Null(), {});
		mirror.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(6.0f);
		PlanarReflectionFit::SurfaceReport report = PlanarReflectionFit::JudgeSurface(harness.GetScene(), mirror);
		CHECK(report.Problem == Problem::None);
		CHECK(report.Roughness == doctest::Approx(0.1f));
		CHECK_FALSE(report.SingleMaterial);
		// Over the rough half alone, that half is judged, not the smooth material beside it.
		mirror.GetComponent<TransformComponent>().Translation.x = -2.0f;
		mirror.MarkModified<TransformComponent>();
		mirror.GetComponent<PlanarReflectionComponent>().Size = glm::vec2(2.0f);
		report = PlanarReflectionFit::JudgeSurface(harness.GetScene(), mirror);
		CHECK(report.Problem == Problem::TooRough);
		CHECK(report.Roughness == doctest::Approx(0.9f));
		CHECK_FALSE(report.SingleMaterial);
		// The entity's own material takes the place of both.
		PlaneHarness::Use(floor, harness.AddMaterial(0.8f));
		CHECK(PlanarReflectionFit::JudgeSurface(harness.GetScene(), mirror).SingleMaterial);
	}

	TEST_CASE("A fitted mirror ends sharply where its surface ends, and keeps its fade or leaves the neighbor out where another surface goes on")
	{
		PlaneHarness harness("PlanarEdges");
		const PlanarReflectionComponent defaults;
		const auto add = [&](Entity surface)
		{
			return harness.Run("lighting.addPlanarReflection", { { "surface", UUIDToJson(surface.GetUUID()) }, { "direction", { 0, 1, 0 } } });
		};
		const auto componentOf = [&](const nlohmann::json& added) -> PlanarReflectionComponent& { return harness.Find(added["entity"]).GetComponent<PlanarReflectionComponent>(); };

		// Free standing: nothing goes on at its edges.
		Entity glass = harness.Add("Glass", BuiltinAssets::CubeMesh, { 0.0f, 20.0f, 0.0f }, {}, { 2.0f, 0.1f, 1.0f });
		PlaneHarness::Use(glass, BuiltinAssets::MirrorMaterial);
		const nlohmann::json framed = add(glass);
		CHECK(componentOf(framed).BlendDistance == 0.0f);
		CHECK(componentOf(framed).MaxRoughness == defaults.MaxRoughness);
		CHECK(framed["problem"].is_null());
		CHECK(framed["hint"].is_null());

		// Two tiles of one floor: the reflection of the first ends at the joint, softly, and the answer says so.
		Entity left = harness.Add("Left Tile", BuiltinAssets::CubeMesh, { -1.01f, -0.5f, 0.0f }, {}, { 2.0f, 1.0f, 2.0f });
		Entity right = harness.Add("Right Tile", BuiltinAssets::CubeMesh, { 1.01f, -0.5f, 0.0f }, {}, { 2.0f, 1.0f, 2.0f });
		const AssetHandle polished = harness.AddMaterial(0.1f);
		PlaneHarness::Use(left, polished);
		PlaneHarness::Use(right, polished);
		const nlohmann::json tile = add(left);
		CHECK(componentOf(tile).BlendDistance == defaults.BlendDistance);
		CHECK(componentOf(tile).MaxRoughness == defaults.MaxRoughness);
		REQUIRE(tile["hint"].is_string());
		CHECK(tile["hint"].get<std::string>().find("The surface goes on beyond it") == 0);
		// Two tiles as rough as the built-in material: they will be made smooth together, so the same holds.
		harness.Run("edit.undo");
		PlaneHarness::Use(left, UUID::Null());
		PlaneHarness::Use(right, UUID::Null());
		CHECK(componentOf(add(left)).BlendDistance == defaults.BlendDistance);
		harness.Run("edit.undo");
		// The neighbor is rough: the tile's own edge may end sharply.
		PlaneHarness::Use(left, polished);
		PlaneHarness::Use(right, harness.AddMaterial(0.9f));
		const nlohmann::json alone = add(left);
		CHECK(componentOf(alone).BlendDistance == 0.0f);
		CHECK(componentOf(alone).MaxRoughness == defaults.MaxRoughness);
		CHECK(alone["hint"].is_null());

		// A round mirror laid into a satin floor: the rectangle's corners lie on the floor, which would take the reflection at the
		// default Max Roughness.
		Entity floor = harness.Add("Satin Floor", BuiltinAssets::CubeMesh, { 0.0f, -0.5f, 20.0f }, {}, { 8.0f, 1.0f, 8.0f });
		PlaneHarness::Use(floor, harness.AddMaterial(0.35f));
		Entity disc = harness.Add("Disc", BuiltinAssets::CylinderMesh, { 0.0f, -0.49f, 20.0f }, {}, { 2.0f, 1.0f, 2.0f });
		PlaneHarness::Use(disc, harness.AddMaterial(0.05f, 1.0f));
		// Another like it runs on under the floor, beside the first's rectangle: nobody sees it, so it is no reason to take the floor in.
		Entity hidden = harness.Add("Hidden Disc", BuiltinAssets::CylinderMesh, { 1.6f, -0.51f, 20.0f }, {}, { 2.0f, 1.0f, 2.0f });
		PlaneHarness::Use(hidden, harness.AddMaterial(0.05f, 1.0f));
		const nlohmann::json round = add(disc);
		CHECK(componentOf(round).BlendDistance == defaults.BlendDistance);
		CHECK(componentOf(round).MaxRoughness < 0.35f);
		CHECK(componentOf(round).MaxRoughness * 0.7f >= 0.05f); // The disc is shown whole
		CHECK(round["hint"].is_null());
		// Fitted again it stays as it is: no step.
		const size_t steps = harness.GetSteps();
		harness.Run("lighting.fitPlanarReflection", { { "entity", round["entity"] } });
		CHECK(harness.GetSteps() == steps);
		// What the person set is theirs.
		componentOf(round).BlendDistance = 0.1f;
		componentOf(round).MaxRoughness = 0.6f;
		harness.Run("lighting.fitPlanarReflection", { { "entity", round["entity"] } });
		CHECK(componentOf(round).BlendDistance == 0.1f);
		CHECK(componentOf(round).MaxRoughness == 0.6f);
		// Lying on a rough floor instead, a fit's fade is taken back.
		PlaneHarness::Use(floor, harness.AddMaterial(0.9f));
		componentOf(round) = defaults;
		harness.Run("lighting.fitPlanarReflection", { { "entity", round["entity"] } });
		CHECK(componentOf(round).BlendDistance == 0.0f);
		CHECK(componentOf(round).MaxRoughness == defaults.MaxRoughness);
	}

	TEST_CASE("Where nothing lies at a plane's middle, a frame or a hole, the surface around it is found")
	{
		PlaneHarness harness("PlanarRing");
		const glm::vec3 x(1.0f, 0.0f, 0.0f);
		const glm::vec3 back(0.0f, 0.0f, -1.0f);
		// Four boards around a hole of 2 x 2 m.
		const AssetHandle ring = harness.AddQuads({ { { -3.0f, 0.0f, 3.0f }, 6.0f * x, 2.0f * back }, { { -3.0f, 0.0f, -1.0f }, 6.0f * x, 2.0f * back },
			{ { -3.0f, 0.0f, 1.0f }, 2.0f * x, 2.0f * back }, { { 1.0f, 0.0f, 1.0f }, 2.0f * x, 2.0f * back } });
		Entity rim = harness.Add("Rim", ring, {});
		const auto find = [&](const glm::vec3& halfX, const glm::vec3& halfZ)
			{ return PlanarReflectionFit::FindSurface(harness.GetScene(), glm::vec3(0.0f, 0.2f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), halfX, halfZ); };
		CHECK_FALSE(find(glm::vec3(0.0f), glm::vec3(0.0f)));
		const std::optional<PlanarReflectionFit::NearSurface> found = find(glm::vec3(3.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 3.0f));
		REQUIRE(found);
		CHECK(found->Surface == rim);
		CHECK(found->Height == doctest::Approx(-0.2f));
		CHECK(found->Point.y == doctest::Approx(0.0f));
		Entity mirror = harness.Add("Mirror", UUID::Null(), { 0.0f, 0.2f, 0.0f });
		mirror.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(6.0f);
		const nlohmann::json fitted = harness.Run("lighting.fitPlanarReflection", { { "entity", UUIDToJson(mirror.GetUUID()) } });
		CHECK(fitted["surface"] == UUIDToJson(rim.GetUUID()));
		CHECK(fitted["size"][0].get<float>() == doctest::Approx(6.0f));
		CHECK(fitted["size"][1].get<float>() == doctest::Approx(6.0f));
	}

	TEST_CASE("A face of many triangles has the same rectangle as its rim alone")
	{
		PlaneHarness harness("PlanarDense");
		// A turned rectangle of 5 x 2 m in 60 x 60 pieces, and in one.
		const glm::vec3 along = glm::normalize(glm::vec3(3.0f, 0.0f, 1.0f));
		const glm::vec3 across = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), along);
		constexpr int c_Pieces = 60;
		std::vector<PlaneHarness::Quad> quads;
		for (int row = 0; row < c_Pieces; row++)
		{
			for (int column = 0; column < c_Pieces; column++)
			{
				quads.push_back({ along * (5.0f * static_cast<float>(column) / c_Pieces) + across * (2.0f * static_cast<float>(row) / c_Pieces), along * (5.0f / c_Pieces),
					across * (2.0f / c_Pieces) });
			}
		}
		Entity dense = harness.Add("Dense", harness.AddQuads(quads), {});
		const nlohmann::json added = harness.Run("lighting.addPlanarReflection", { { "surface", UUIDToJson(dense.GetUUID()) } });
		CHECK(GetCornerError(harness.Find(added["entity"]), { glm::vec3(0.0f), 5.0f * along, 5.0f * along + 2.0f * across, 2.0f * across }) < 1e-4f);
		CHECK(harness.Find(added["entity"]).GetComponent<PlanarReflectionComponent>().BlendDistance == 0.0f);
	}

	TEST_CASE("The commands wait for what is loading, changing nothing, and refuse when what they were asked about is gone by then")
	{
		PlaneHarness harness("PlanarWaits");
		EditorContext& context = harness.Context;
		const AssetHandle paint = *UUIDFromJson(Tests::RunCommandToCompletion(context, harness.Commands, "material.create",
			{ { "path", "Materials/Floor.stmat" }, { "properties", { { "Roughness", 0.1 } } } })["asset"]);
		const auto addFloor = [&]()
		{
			Entity floor = harness.Add("Floor", BuiltinAssets::CubeMesh, { 0.0f, -0.5f, 0.0f }, {}, { 8.0f, 1.0f, 6.0f });
			PlaneHarness::Use(floor, paint);
			return floor;
		};
		Entity floor = addFloor();
		context.GetUndoStack().Clear();
		const auto start = [&](std::string_view command, const nlohmann::json& parameters)
		{
			context.GetAssetManager()->UnloadAsset(paint);
			const size_t count = harness.GetScene().GetEntityCount();
			EditorCommandResult pending = harness.Commands.Execute(context, command, parameters);
			INFO(pending.Error);
			REQUIRE(pending.IsPending());
			CHECK(harness.GetScene().GetEntityCount() == count);
			CHECK(harness.GetSteps() == 0);
			return pending;
		};
		const nlohmann::json onFloor = { { "surface", UUIDToJson(floor.GetUUID()) }, { "direction", { 0, 1, 0 } } };
		const auto refused = [&](EditorCommandResult pending, std::string_view reason)
		{
			const EditorCommandResult result = Tests::CompleteCommand(context, std::move(pending));
			CHECK_FALSE(result.Success);
			CHECK_MESSAGE(result.Error.find(reason) == 0, result.Error);
		};

		// The status names no problem meanwhile: it would flash at every selection.
		Entity plane = harness.Add("Mirror", UUID::Null(), { 0.0f, 0.02f, 0.0f });
		plane.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(4.0f);
		context.GetUndoStack().Clear();
		context.GetAssetManager()->UnloadAsset(paint);
		CHECK(PlanarReflectionFit::JudgeSurface(harness.GetScene(), plane).Problem == PlanarReflectionFit::SurfaceProblem::Loading);
		CHECK(PlanarReflectionFit::Describe(PlanarReflectionFit::JudgeSurface(harness.GetScene(), plane)).empty());

		const EditorCommandResult added = Tests::CompleteCommand(context, start("lighting.addPlanarReflection", onFloor));
		REQUIRE_MESSAGE(added.Success, added.Error);
		CHECK(harness.GetSteps() == 1);
		CHECK(GetCornerError(harness.Find(added.Value["entity"]), GetCubeFace(floor, 1, 1.0f)) < 1e-4f);
		CHECK(added.Value["problem"].is_null());
		harness.Run("edit.undo");
		context.GetUndoStack().Clear();

		EditorCommandResult fitting = start("lighting.fitPlanarReflection", { { "entity", UUIDToJson(plane.GetUUID()) } });
		harness.GetScene().DestroyEntity(plane);
		refused(std::move(fitting), "The planar reflection was deleted before");
		CHECK(harness.GetSteps() == 0);

		EditorCommandResult adding = start("lighting.addPlanarReflection", onFloor);
		harness.GetScene().DestroyEntity(floor);
		refused(std::move(adding), "The surface was deleted before");
		CHECK(harness.GetSteps() == 0);

		floor = addFloor();
		adding = start("lighting.addPlanarReflection", { { "surface", UUIDToJson(floor.GetUUID()) } });
		Tests::RunCommandToCompletion(context, harness.Commands, "play.start", { { "build", false } });
		refused(std::move(adding), "Play started before");
		harness.Run("play.stop");
		CHECK(harness.GetSteps() == 0);

		adding = start("lighting.addPlanarReflection", { { "surface", UUIDToJson(floor.GetUUID()) } });
		Tests::RunCommandToCompletion(context, harness.Commands, "scene.new", { { "force", true } });
		refused(std::move(adding), "The scene changed before");
		CHECK(harness.GetScene().GetRegistry().view<PlanarReflectionComponent>().empty());
	}

	TEST_CASE("What mirrors only faintly is told by the material and the angle it is seen under")
	{
		PlaneHarness harness("PlanarFaint");
		Entity floor = harness.Add("Paint", BuiltinAssets::CubeMesh, { 0.0f, -0.5f, 0.0f }, {}, { 8.0f, 1.0f, 8.0f });
		Entity mirror = harness.Add("Mirror", UUID::Null(), {});
		mirror.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(8.0f);
		const auto judge = [&](AssetHandle material)
		{
			PlaneHarness::Use(floor, material);
			return PlanarReflectionFit::JudgeSurface(harness.GetScene(), mirror);
		};
		// Roughness 0 makes no mirror of a plain material: head-on it reflects 4%.
		const PlanarReflectionFit::SurfaceReport paint = judge(harness.AddMaterial(0.0f));
		CHECK(PlanarReflectionFit::Describe(paint).empty());
		CHECK(PlanarReflectionFit::GetReflectance(paint, 1.0f) == doctest::Approx(0.04f));
		CHECK(PlanarReflectionFit::GetReflectance(paint, 0.0f) == doctest::Approx(1.0f));
		CHECK(PlanarReflectionFit::DescribeFaint(paint, 1.0f).find("'Paint' is not metallic, so from here it reflects only 4% of the light") == 0);
		CHECK(PlanarReflectionFit::DescribeFaint(paint, 0.2f).empty()); // Low over the floor it mirrors well
		CHECK(PlanarReflectionFit::DescribeFaint(judge(harness.AddMaterial(0.0f, 1.0f)), 1.0f).empty());
		CHECK(PlanarReflectionFit::DescribeFaint(judge(BuiltinAssets::MirrorMaterial), 1.0f).empty());
		CHECK(PlanarReflectionFit::DescribeFaint(judge(harness.AddMaterial(0.9f)), 1.0f).empty()); // Its problem is said instead
	}

	TEST_CASE("The Inspector judges a surface again when something it depends on changed, and after Play starts and stops")
	{
		PlaneHarness harness("PlanarWatch");
		Entity floor = harness.Add("Floor", BuiltinAssets::CubeMesh, { 0.0f, -0.5f, 0.0f }, {}, { 8.0f, 1.0f, 8.0f });
		Entity mirror = harness.Add("Mirror", UUID::Null(), {});
		mirror.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(4.0f);
		harness.Context.GetUndoStack().Clear();
		const UUID id = mirror.GetUUID();
		PlanarReflectionWatch watch;
		double now = 100.0;
		const auto update = [&](double seconds) -> const PlanarReflectionWatch::Status&
		{
			now += seconds;
			return watch.Update(harness.Context, harness.Context.GetActiveScene()->GetEntityByUUID(id), now);
		};
		CHECK(update(0.0).Surface.find("'Floor' is too rough to mirror") == 0);
		CHECK(watch.GetJudgedCount() == 1);
		CHECK(update(0.0).OfferMirror);
		// Nothing changed: nothing is looked at again, however long the entity stays selected.
		for (int second = 0; second < 20; second++)
			update(1.0);
		CHECK(watch.GetJudgedCount() == 1);
		// A change shows at the next refresh, not before.
		PlaneHarness::Use(floor, BuiltinAssets::MirrorMaterial);
		CHECK_FALSE(update(0.0).Surface.empty());
		CHECK_FALSE(update(PlanarReflectionWatch::c_RefreshSeconds * 0.4).Surface.empty());
		CHECK(update(5.0).Surface.empty());
		CHECK(watch.GetJudgedCount() == 2);
		// An edit shows after half of it.
		harness.Run("component.set", { { "entity", UUIDToJson(floor.GetUUID()) }, { "component", "MeshRenderer" }, { "values", { { "Material", nullptr } } } });
		update(5.0);
		harness.Run("component.set", { { "entity", UUIDToJson(floor.GetUUID()) }, { "component", "MeshRenderer" }, { "values", { { "Material", UUIDToJson(BuiltinAssets::MirrorMaterial) } } } });
		CHECK_FALSE(update(PlanarReflectionWatch::c_RefreshSeconds * 0.4).Surface.empty());
		const uint64_t judged = watch.GetJudgedCount();
		update(PlanarReflectionWatch::c_RefreshSeconds * 0.2);
		CHECK(watch.GetJudgedCount() <= judged + 1);
		CHECK(update(5.0).Surface.empty());
		// The plane's own values count too.
		harness.GetScene().GetEntityByUUID(id).GetComponent<PlanarReflectionComponent>().MaxRoughness = 0.0f;
		CHECK_FALSE(update(5.0).Surface.empty());
		harness.GetScene().GetEntityByUUID(id).GetComponent<PlanarReflectionComponent>().MaxRoughness = 0.5f;
		PlaneHarness::Use(floor, UUID::Null());
		CHECK_FALSE(update(5.0).Surface.empty());

		// The running copy has entities with the same ids: what was said of the edited scene's is looked at anew at once, both ways,
		// and nothing of a scene that is gone is kept (the report once held the running copy's entity).
		harness.Run("play.start", { { "build", false } });
		uint64_t before = watch.GetJudgedCount();
		CHECK(update(0.0).SurfaceReport.Surface == floor.GetUUID());
		CHECK(watch.GetJudgedCount() == before + 1);
		harness.Context.GetActiveScene()->DestroyEntity(harness.Context.GetActiveScene()->GetEntityByUUID(floor.GetUUID()));
		CHECK(update(60.0).SurfaceReport.Problem == PlanarReflectionFit::SurfaceProblem::Missing);
		harness.Run("play.stop");
		before = watch.GetJudgedCount();
		CHECK(update(0.0).SurfaceReport.Surface == floor.GetUUID());
		CHECK(watch.GetJudgedCount() == before + 1);
		CHECK(update(0.0).Surface.find("'Floor' is too rough to mirror") == 0);

		// Another entity starts anew, and an inactive one says only that.
		Entity other = harness.Add("Other", UUID::Null(), { 0.0f, 30.0f, 0.0f });
		other.AddComponent<PlanarReflectionComponent>();
		CHECK(watch.Update(harness.Context, other, now).Surface.find("No surface lies here") == 0);
		other.SetActive(false);
		const PlanarReflectionWatch::Status& inactive = watch.Update(harness.Context, other, now + 5.0);
		CHECK(inactive.State == "Not drawn: the entity is inactive");
		CHECK(inactive.Surface.empty());
		CHECK_FALSE(inactive.OfferMirror);
	}

	TEST_CASE("What the Inspector says of a plane: drawn with its cost, or why not")
	{
		using State = PlanarReflectionOrder::State;
		PlanarReflectionStatus::View view;
		view.Quality.PlanarReflections = PlanarReflectionsLevel::One;
		view.Report = PlanarReflectionReport {};
		const auto describe = [&](State state)
		{
			view.Report->State = state;
			return PlanarReflectionStatus::DescribeState(view, 60.0f);
		};
		view.Report->Size = { 1280, 720 };
		CHECK(describe(State::Drawn) == "Drawn at 1280 x 720");
		view.Report->Milliseconds = 0.84f;
		view.FrameMilliseconds = 6.41f;
		CHECK(describe(State::Drawn) == "Drawn at 1280 x 720: 0.8 ms of the frame's 6.4 on the GPU");
		CHECK(PlanarReflectionStatus::DescribeCost(view, 1.0f).empty());
		// Costly in the frame's share and in time; an idle card's low clocks are the frame's as well.
		view.Report->Milliseconds = 2.0f;
		CHECK(PlanarReflectionStatus::DescribeCost(view, 1.0f).find("It takes 31% of the frame's GPU time") == 0);
		CHECK(PlanarReflectionStatus::DescribeCost(view, 2.0f).find("Resolution 1") != std::string::npos);
		view.FrameMilliseconds = 30.0f;
		CHECK(PlanarReflectionStatus::DescribeCost(view, 1.0f).empty());
		view.Report->Milliseconds = 1.0f;
		view.FrameMilliseconds = 3.0f;
		CHECK(PlanarReflectionStatus::DescribeCost(view, 1.0f).empty());

		std::vector<std::string> texts;
		for (const State state : { State::Preparing, State::BehindMirror, State::OutsideView, State::TooSmall, State::TooFar, State::OverLimit, State::NoArea, State::Unsupported })
		{
			const std::string text = describe(state);
			CHECK_FALSE(text.empty());
			CHECK(std::find(texts.begin(), texts.end(), text) == texts.end());
			texts.push_back(text);
		}
		CHECK(describe(State::TooFar).find("(60 m)") != std::string::npos);
		CHECK(describe(State::OverLimit).find("draws one planar reflection, and another is in view") != std::string::npos);
		CHECK(describe(State::OverLimit).find("Graphics Quality's Planar reflections, with Custom") != std::string::npos);
		view.Quality.PlanarReflections = PlanarReflectionsLevel::TwoFull;
		CHECK(describe(State::OverLimit).find("draws 2 planar reflections, and others are in view") != std::string::npos);
		view.Quality.PlanarReflections = PlanarReflectionsLevel::Four; // As many as there are
		CHECK(describe(State::OverLimit).find("Graphics Quality") == std::string::npos);
		view.Quality.PlanarReflections = PlanarReflectionsLevel::Off;
		CHECK(describe(State::Drawn) == "Not drawn: planar reflections are off in this graphics quality");
		view.Quality.PlanarReflections = PlanarReflectionsLevel::Two;
		// One the view has not met yet, and a view that looks at none.
		const std::string preparing = describe(State::Preparing);
		view.Report.reset();
		CHECK(PlanarReflectionStatus::DescribeState(view, 60.0f) == preparing);
		view.Shows = false;
		CHECK(PlanarReflectionStatus::DescribeState(view, 60.0f) == "Not drawn in this debug view");
	}

	TEST_CASE("The Resize tool's box of a planar reflection is its rectangle")
	{
		PlaneHarness harness("PlanarResize");
		Entity mirror = harness.Add("Mirror", UUID::Null(), {});
		mirror.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(4.0f, 2.0f);
		const nlohmann::json id = UUIDToJson(mirror.GetUUID());
		harness.Run("entity.resize", { { "entities", { id } }, { "axis", "x" }, { "side", "max" }, { "size", 6.0 } });
		// The -X side stayed.
		const PlanarReflectionOrder::Plane plane = GetPlane(mirror);
		CHECK(glm::length(plane.HalfX) == doctest::Approx(3.0f));
		CHECK(glm::length(plane.HalfZ) == doctest::Approx(1.0f));
		CHECK(plane.Center.x == doctest::Approx(1.0));
		std::string error;
		const std::optional<BoxResize::Layout> layout = BoxResize::Layout::Measure(harness.GetScene(), std::vector<UUID> { mirror.GetUUID() }, {}, &error);
		REQUIRE_MESSAGE(layout, error);
		CHECK(layout->GetSize(0, 1) == 0.0f);
	}
}
