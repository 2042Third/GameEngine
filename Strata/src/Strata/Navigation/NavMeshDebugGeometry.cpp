#include "stpch.h"
#include "Strata/Navigation/NavMeshDebugGeometry.h"

namespace Strata
{

	float GetNavDebugLift(const NavMeshBuildSettings& settings)
	{
		return 0.05f + 0.5f * settings.CellHeight;
	}

	NavTileDebugGeometry BuildNavTileDebugGeometry(const NavTileData& tile, const NavMeshBuildSettings& settings)
	{
		NavTileDebugGeometry geometry;
		geometry.Bounds = AABB(tile.BoundsMin, tile.BoundsMax);
		geometry.Doors.reserve(tile.Doors.size());
		for (const UUID door : tile.Doors)
			geometry.Doors.push_back({ door, {} });
		const float lift = GetNavDebugLift(settings);
		// Lines a little higher than the triangles they outline, so that the fill never covers them.
		const float lineLift = lift + 0.02f;
		const uint32_t vertexCount = tile.GetVertexCount();
		const uint32_t polygonCount = tile.GetPolygonCount();
		const size_t detailVertexCount = tile.DetailVertices.size() / 3;
		const size_t detailTriangleCount = tile.DetailTriangles.size() / 4;
		auto polygonVertex = [&](uint16_t index)
		{
			const uint16_t* vertex = &tile.Vertices[static_cast<size_t>(index) * 3];
			return tile.BoundsMin + glm::vec3(static_cast<float>(vertex[0]) * settings.CellSize, static_cast<float>(vertex[1]) * settings.CellHeight + lineLift,
				static_cast<float>(vertex[2]) * settings.CellSize);
		};

		for (uint32_t polygon = 0; polygon < polygonCount; polygon++)
		{
			const size_t door = polygon < tile.PolygonDoors.size() ? tile.PolygonDoors[polygon] : 0;
			std::vector<glm::vec3>& triangles = door > 0 && door <= geometry.Doors.size() ? geometry.Doors[door - 1].Triangles : geometry.Triangles;
			// The height-detail triangles: indices relative to the polygon's first detail vertex.
			if (static_cast<size_t>(polygon) * 4 + 3 < tile.DetailMeshes.size())
			{
				const uint32_t* mesh = &tile.DetailMeshes[static_cast<size_t>(polygon) * 4];
				const size_t firstVertex = mesh[0];
				const size_t meshVertices = mesh[1];
				const size_t firstTriangle = mesh[2];
				const size_t meshTriangles = mesh[3];
				if (firstVertex + meshVertices <= detailVertexCount && firstTriangle + meshTriangles <= detailTriangleCount)
				{
					for (size_t triangle = firstTriangle; triangle < firstTriangle + meshTriangles; triangle++)
					{
						const uint8_t* corners = &tile.DetailTriangles[triangle * 4];
						if (corners[0] >= meshVertices || corners[1] >= meshVertices || corners[2] >= meshVertices)
							continue;
						for (int corner = 0; corner < 3; corner++)
						{
							const float* vertex = &tile.DetailVertices[(firstVertex + corners[corner]) * 3];
							triangles.emplace_back(vertex[0], vertex[1] + lift, vertex[2]);
						}
					}
				}
			}

			// The polygon's edges: its vertices, then per edge the neighbour (c_NavNullIndex: none, bit 15: the tile's border).
			const size_t polygonStart = static_cast<size_t>(polygon) * 2 * c_NavMaxVertsPerPolygon;
			if (polygonStart + 2 * c_NavMaxVertsPerPolygon > tile.Polygons.size())
				continue;
			const uint16_t* indices = &tile.Polygons[polygonStart];
			const uint16_t* neighbours = indices + c_NavMaxVertsPerPolygon;
			uint32_t corners = 0;
			while (corners < c_NavMaxVertsPerPolygon && indices[corners] != c_NavNullIndex)
				corners++;
			if (corners < 3)
				continue;
			bool valid = true;
			for (uint32_t corner = 0; corner < corners; corner++)
				valid = valid && indices[corner] < vertexCount;
			if (!valid)
				continue;
			for (uint32_t edge = 0; edge < corners; edge++)
			{
				const uint16_t neighbour = neighbours[edge];
				// Inner edges are shared by two polygons: drawn once, by the polygon of the lower index.
				const bool inner = neighbour != c_NavNullIndex && (neighbour & 0x8000u) == 0;
				if (inner && neighbour < polygon)
					continue;
				std::vector<glm::vec3>& lines = neighbour == c_NavNullIndex ? geometry.Borders : geometry.Edges;
				lines.push_back(polygonVertex(indices[edge]));
				lines.push_back(polygonVertex(indices[(edge + 1) % corners]));
			}
		}
		return geometry;
	}

}
