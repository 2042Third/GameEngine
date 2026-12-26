#include <doctest/doctest.h>

#include "Editor/BoxResize.h"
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
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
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

	// The largest distance from a corner of the entity's rectangle to the nearest of the points: 0 where they are the same four.
	float GetCornerError(Entity entity, const std::array<glm::vec3, 4>& corners)
	{
		const PlanarReflectionOrder::Plane plane = GetPlane(entity);
		float worst = 0.0f;
		for (const glm::vec2 side : { glm::vec2(-1.0f, -1.0f), glm::vec2(1.0f, -1.0f), glm::vec2(1.0f, 1.0f), glm::vec2(-1.0f, 1.0f) })
		{
			const glm::vec3 corner = glm::vec3(plane.Center) + plane.HalfX * side.x + plane.HalfZ * side.y;
			float nearest = std::numeric_limits<float>::max();
			for (const glm::vec3& expected : corners)
				nearest = std::min(nearest, glm::distance(corner, expected));
			worst = std::max(worst, nearest);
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
					CHECK(GetCornerError(plane, face) < 3e-3f);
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
		CHECK(harness.Find(harness.Run("lighting.addPlanarReflection", { { "point", { 2.0, 0.3, 1.0 } } })["entity"]).GetName() == "Planar Reflection (1)");

		const nlohmann::json alone = harness.Run("lighting.addPlanarReflection", { { "point", { 0.0, 40.0, 0.0 } }, { "direction", { 0, 0, 2 } } });
		CHECK(alone["fitted"] == false);
		CHECK(alone["surface"].is_null());
		CHECK(alone["normal"][2].get<float>() == doctest::Approx(1.0f));
		CHECK(alone["problem"].get<std::string>().find("No surface lies in it") == 0);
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

		// Nowhere near a surface: refused, nothing changed.
		harness.GetScene().SetWorldTransform(mirror, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 50.0f, 0.0f)));
		const size_t steps = harness.GetSteps();
		const EditorCommandResult far = harness.Try("lighting.fitPlanarReflection", id);
		CHECK_FALSE(far.Success);
		CHECK(far.Error.find("No surface lies within 1 m of 'Mirror'") == 0);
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
		const auto useMaterial = [](Entity entity, AssetHandle material)
		{
			entity.GetComponent<MeshRendererComponent>().Material = material;
			entity.MarkModified<MeshRendererComponent>();
		};
		const auto use = [&](const MaterialProperties& properties) { useMaterial(floor, harness.AddMaterial(properties)); };

		PlanarReflectionFit::SurfaceReport report = judge();
		CHECK(report.Problem == Problem::TooRough);
		CHECK(report.SingleMaterial);
		CHECK(report.Surface == floor);
		CHECK(PlanarReflectionFit::Describe(report).find("'Floor' is too rough to mirror (roughness 0.5)") == 0);

		MaterialProperties properties;
		properties.Roughness = 0.1f;
		use(properties);
		CHECK(judge().Problem == Problem::None);
		CHECK(PlanarReflectionFit::Describe(judge()).empty());
		// The built-in mirror, which the Inspector offers.
		useMaterial(floor, BuiltinAssets::MirrorMaterial);
		CHECK(judge().Problem == Problem::None);
		// Rough by its factor, but a map decides per texel.
		properties.Roughness = 1.0f;
		properties.RoughnessMap = UUID(0x77);
		use(properties);
		CHECK(judge().Problem == Problem::None);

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
		useMaterial(pool, BuiltinAssets::MirrorMaterial);
		CHECK(judge().Problem == Problem::None);
		harness.GetScene().DestroyEntity(pool);
		CHECK(judge().Problem == Problem::TooRough);
	}

	TEST_CASE("What the Inspector says of a plane: drawn with its cost, or why not")
	{
		using State = PlanarReflectionOrder::State;
		PlanarReflectionStatus::View view;
		view.Drawn = 1;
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
		view.Drawn = 2;
		CHECK(describe(State::OverLimit).find("draws 2 planar reflections, and others are in view") != std::string::npos);
		view.Quality.PlanarReflections = PlanarReflectionsLevel::Off;
		CHECK(describe(State::Drawn) == "Not drawn: planar reflections are off in this graphics quality");
		view.Quality.PlanarReflections = PlanarReflectionsLevel::Two;
		view.Report.reset();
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
