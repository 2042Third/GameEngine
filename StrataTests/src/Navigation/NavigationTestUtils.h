#pragma once

#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/AssetPackWriter.h"
#include "Strata/Asset/RuntimeAssetManager.h"
#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Navigation/NavMeshBuilder.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/StaticGeometry.h"
#include "TestHelpers.h"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <filesystem>
#include <numeric>
#include <string>
#include <vector>

namespace Strata::Tests
{

	// A static box of the given half extents, centered at `center` and turned by `rotation`.
	inline StaticGeometryShape MakeNavBox(const glm::vec3& center, const glm::vec3& halfExtents, const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
		uint32_t layer = 0)
	{
		StaticGeometryShape shape;
		shape.Type = StaticGeometryShape::Kind::Box;
		shape.World = glm::translate(glm::mat4(1.0f), center) * glm::mat4_cast(rotation);
		shape.Size = halfExtents;
		shape.Bounds = AABB(-halfExtents, halfExtents).Transformed(shape.World);
		shape.Layer = layer;
		return shape;
	}

	// A floor whose top is at height `top`, spanning [min, max] in X and Z.
	inline StaticGeometryShape MakeNavFloor(const glm::vec2& min, const glm::vec2& max, float top = 0.0f)
	{
		const glm::vec2 center = (min + max) * 0.5f;
		const glm::vec2 half = (max - min) * 0.5f;
		return MakeNavBox(glm::vec3(center.x, top - 0.25f, center.y), glm::vec3(half.x, 0.25f, half.y));
	}

	// Bakes and waits (tests only: games and the editor poll).
	inline NavMeshBakeResult BakeNavMeshNow(std::vector<StaticGeometryShape> shapes, const NavMeshBuildSettings& settings = {}, const AABB& bounds = AABB(),
		std::vector<Ref<const NavTileData>> previous = {}, std::vector<NavDoorShape> doors = {})
	{
		Ref<NavMeshBake> bake = NavMeshBake::Start(std::move(shapes), settings, bounds, std::move(previous), std::move(doors));
		bake->Wait();
		return bake->GetResult();
	}

	// The world position of a tile's polygon-mesh vertex.
	inline glm::vec3 GetNavTileVertex(const NavTileData& tile, uint32_t vertex, const NavMeshBuildSettings& settings)
	{
		const uint16_t* v = &tile.Vertices[size_t(vertex) * 3];
		return tile.BoundsMin + glm::vec3(v[0] * settings.CellSize, v[1] * settings.CellHeight, v[2] * settings.CellSize);
	}

	// The bounds of a tile's polygon vertices in world space.
	inline AABB GetNavTileVertexBounds(const NavTileData& tile, const NavMeshBuildSettings& settings)
	{
		AABB bounds;
		for (uint32_t vertex = 0; vertex < tile.GetVertexCount(); vertex++)
			bounds.Expand(GetNavTileVertex(tile, vertex, settings));
		return bounds;
	}

	// How many groups of polygons of one tile are connected through shared edges.
	inline uint32_t CountNavTileComponents(const NavTileData& tile)
	{
		const uint32_t count = tile.GetPolygonCount();
		std::vector<uint32_t> parent(count);
		std::iota(parent.begin(), parent.end(), 0u);
		const auto find = [&parent](uint32_t index)
		{
			while (parent[index] != index)
				index = parent[index] = parent[parent[index]];
			return index;
		};
		for (uint32_t polygon = 0; polygon < count; polygon++)
		{
			const uint16_t* data = &tile.Polygons[size_t(polygon) * 2 * c_NavMaxVertsPerPolygon];
			for (uint32_t edge = 0; edge < c_NavMaxVertsPerPolygon; edge++)
			{
				const uint16_t neighbour = data[c_NavMaxVertsPerPolygon + edge];
				if (data[edge] == c_NavNullIndex || (neighbour & 0x8000))
					continue;
				parent[find(polygon)] = find(neighbour);
			}
		}
		uint32_t components = 0;
		for (uint32_t polygon = 0; polygon < count; polygon++)
			components += find(polygon) == polygon ? 1 : 0;
		return components;
	}

	// The handle ScopedNavMeshPack gives its navigation mesh.
	inline constexpr AssetHandle c_TestNavMeshHandle = AssetHandle(0x4E0001);

	// A floor of [2, 30] in X and Z crossed at z = 16 by a wall with a 1.2 m door at x = 16, and an island at [40, 50] x [2, 10]
	// that nothing connects to it.
	inline std::vector<StaticGeometryShape> MakeNavWalledLevel(bool wall = true)
	{
		std::vector<StaticGeometryShape> shapes = { MakeNavFloor({ 2.0f, 2.0f }, { 30.0f, 30.0f }), MakeNavFloor({ 40.0f, 2.0f }, { 50.0f, 10.0f }) };
		if (wall)
		{
			shapes.push_back(MakeNavBox({ 8.7f, 1.5f, 16.0f }, { 6.7f, 1.5f, 0.25f }));
			shapes.push_back(MakeNavBox({ 23.3f, 1.5f, 16.0f }, { 6.7f, 1.5f, 0.25f }));
		}
		return shapes;
	}

	inline Ref<NavMeshAsset> BakeNavWalledLevel(bool wall = true)
	{
		const NavMeshBakeResult result = BakeNavMeshNow(MakeNavWalledLevel(wall));
		REQUIRE(result.NavMesh);
		REQUIRE_FALSE(result.NavMesh->Tiles.empty());
		return result.NavMesh;
	}

	// A door as a bake sees it: a box of the given half extents centered at `center` and turned by `rotation`.
	inline NavDoorShape MakeNavDoor(UUID id, const glm::vec3& center, const glm::vec3& halfExtents, const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f))
	{
		return { id, glm::translate(glm::mat4(1.0f), center) * glm::mat4_cast(rotation), halfExtents };
	}

	// The door of the walled level: 1.2 m wide, in its doorway at (16, 16).
	inline constexpr UUID c_TestNavDoor = UUID(0xD0011);

	inline Ref<NavMeshAsset> BakeNavDoorLevel()
	{
		const NavMeshBakeResult result = BakeNavMeshNow(MakeNavWalledLevel(), {}, AABB(), {}, { MakeNavDoor(c_TestNavDoor, { 16.0f, 1.05f, 16.0f }, { 0.6f, 1.05f, 0.05f }) });
		REQUIRE(result.NavMesh);
		return result.NavMesh;
	}

	// The scene's entity of that door, shut.
	inline Entity CreateNavDoor(Scene& scene, UUID id = c_TestNavDoor, const glm::vec3& position = { 16.0f, 1.05f, 16.0f })
	{
		Entity door = scene.CreateEntityWithUUID(id, "Door");
		door.GetTransform().Translation = position;
		door.MarkModified<TransformComponent>();
		door.AddComponent<NavDoorComponent>().Size = { 1.2f, 2.1f, 0.1f };
		return door;
	}

	// A runtime asset manager whose pack holds a navigation mesh (c_TestNavMeshHandle), active while it lives.
	struct ScopedNavMeshPack
	{
		Ref<RuntimeAssetManager> Manager;

		explicit ScopedNavMeshPack(const NavMeshAsset& navMesh)
		{
			const std::filesystem::path pack = CreateTemporaryDirectory("NavigationQueries") / "Game.stpak";
			AssetMetadata metadata;
			metadata.Handle = c_TestNavMeshHandle;
			metadata.Type = AssetType::NavMesh;
			metadata.Path = "Level.stnavmesh";
			metadata.Name = "Level";
			const std::vector<uint8_t> bytes = navMesh.Serialize();
			REQUIRE(AssetPackWriter::Write(pack, { metadata }, [&bytes](const AssetMetadata&, std::vector<uint8_t>& outData, std::string*)
			{
				outData = bytes;
				return true;
			}));
			Manager = RuntimeAssetManager::Create(pack);
			REQUIRE(Manager);
			AssetManager::SetActive(Manager);
		}

		~ScopedNavMeshPack()
		{
			AssetManager::SetActive(nullptr);
		}

		ScopedNavMeshPack(const ScopedNavMeshPack&) = delete;
		ScopedNavMeshPack& operator=(const ScopedNavMeshPack&) = delete;
	};

	inline Entity CreateNavSurface(Scene& scene, AssetHandle navMesh)
	{
		Entity surface = scene.CreateEntity("Surface");
		surface.AddComponent<NavMeshSurfaceComponent>().NavMesh = navMesh;
		return surface;
	}

}
