#pragma once

#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Navigation/NavMeshBuilder.h"
#include "Strata/Scene/StaticGeometry.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <numeric>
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
		std::vector<Ref<const NavTileData>> previous = {})
	{
		Ref<NavMeshBake> bake = NavMeshBake::Start(std::move(shapes), settings, bounds, std::move(previous));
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

}
