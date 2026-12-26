#include "stpch.h"
#include "Strata/Navigation/NavMeshBuilder.h"

#include "Strata/Core/Hash.h"
#include "Strata/Core/JobSystem.h"
#include "Strata/Core/Log.h"
#include "Strata/Navigation/NavMeshQuery.h"

#include <DetourNavMeshQuery.h>
#include <Recast.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace Strata
{

	namespace
	{

		// Rings of a sphere or a capsule's hemisphere pair, and segments around them.
		constexpr int c_RoundSegments = 8;
		constexpr int c_HemisphereRings = 3;
		// Recast's defaults for what the surface does not set (RecastDemo's): the longest polygon edge, how far a contour may
		// leave the voxels' border, and regions smaller than this many cells are merged into larger ones.
		constexpr float c_MaxEdgeLength = 12.0f;
		constexpr float c_MaxSimplificationError = 1.3f;
		constexpr int c_MergeRegionCells = 20 * 20;
		// The area and flags of walkable polygons (Detour's query filters include them).
		constexpr uint8_t c_WalkableArea = 0;
		constexpr uint16_t c_WalkableFlags = 1;
		static_assert(c_NavMaxDoorsPerTile < RC_WALKABLE_AREA, "A door's index in its tile plus 1 is its area while Recast builds the tile");
		// What the input hash of a tile begins with: raise it when a bake makes other tiles of the same input. (It was the format
		// version, whose version 2 left tiles without doors as they were.)
		constexpr uint32_t c_BakeVersion = 1;
		// The least a door's outline measures across, in cells: thinner ones could leave a gap between two cells' centers.
		constexpr float c_MinDoorCells = 2.0f;

		// Collects a tile's warnings and errors (never logging from the worker): the bake logs them once on the main thread.
		class TileContext final : public rcContext
		{
		public:
			TileContext(int32_t tileX, int32_t tileZ, std::vector<std::string>& warnings)
				: rcContext(true), m_TileX(tileX), m_TileZ(tileZ), m_Warnings(warnings)
			{
				enableTimer(false);
			}
		protected:
			void doLog(const rcLogCategory category, const char* message, const int length) override
			{
				if (category == RC_LOG_PROGRESS || !message || length <= 0)
					return;
				m_Warnings.push_back(fmt::format("tile ({}, {}): {}", m_TileX, m_TileZ, std::string_view(message, static_cast<size_t>(length))));
			}
		private:
			int32_t m_TileX;
			int32_t m_TileZ;
			std::vector<std::string>& m_Warnings;
		};

		struct RecastTileBuffers
		{
			rcHeightfield* Heightfield = nullptr;
			rcCompactHeightfield* Compact = nullptr;
			rcContourSet* Contours = nullptr;
			rcPolyMesh* PolyMesh = nullptr;
			rcPolyMeshDetail* Detail = nullptr;

			RecastTileBuffers() = default;
			RecastTileBuffers(const RecastTileBuffers&) = delete;
			RecastTileBuffers& operator=(const RecastTileBuffers&) = delete;
			~RecastTileBuffers()
			{
				rcFreeHeightField(Heightfield);
				rcFreeCompactHeightfield(Compact);
				rcFreeContourSet(Contours);
				rcFreePolyMesh(PolyMesh);
				rcFreePolyMeshDetail(Detail);
			}
		};

		class GeometryWriter
		{
		public:
			explicit GeometryWriter(NavGeometry& geometry)
				: m_Geometry(geometry)
			{
			}

			int AddVertex(const glm::vec3& position)
			{
				const int index = static_cast<int>(m_Geometry.Vertices.size() / 3);
				m_Geometry.Vertices.push_back(position.x);
				m_Geometry.Vertices.push_back(position.y);
				m_Geometry.Vertices.push_back(position.z);
				m_Geometry.Bounds.Expand(position);
				return index;
			}

			glm::vec3 GetVertex(int index) const
			{
				const float* vertex = &m_Geometry.Vertices[size_t(index) * 3];
				return glm::vec3(vertex[0], vertex[1], vertex[2]);
			}

			void AddTriangle(int a, int b, int c)
			{
				m_Geometry.Triangles.push_back(a);
				m_Geometry.Triangles.push_back(b);
				m_Geometry.Triangles.push_back(c);
			}

			// Adds the triangle facing away from the convex shape's inside point.
			void AddOutwardTriangle(int a, int b, int c, const glm::vec3& inside)
			{
				const glm::vec3 pa = GetVertex(a);
				const glm::vec3 normal = glm::cross(GetVertex(b) - pa, GetVertex(c) - pa);
				const glm::vec3 centroid = (pa + GetVertex(b) + GetVertex(c)) / 3.0f;
				if (glm::dot(normal, centroid - inside) < 0.0f)
					AddTriangle(a, c, b);
				else
					AddTriangle(a, b, c);
			}
		private:
			NavGeometry& m_Geometry;
		};

		void AddBox(GeometryWriter& writer, const StaticGeometryShape& shape)
		{
			std::array<int, 8> corners {};
			for (int index = 0; index < 8; index++)
			{
				const glm::vec3 local((index & 1) ? shape.Size.x : -shape.Size.x, (index & 2) ? shape.Size.y : -shape.Size.y, (index & 4) ? shape.Size.z : -shape.Size.z);
				corners[index] = writer.AddVertex(glm::vec3(shape.World * glm::vec4(local, 1.0f)));
			}
			const glm::vec3 center = glm::vec3(shape.World[3]);
			// Two triangles per face: the corners of each face by their bit patterns.
			constexpr int faces[6][4] = { { 0, 2, 6, 4 }, { 1, 3, 7, 5 }, { 0, 1, 5, 4 }, { 2, 3, 7, 6 }, { 0, 1, 3, 2 }, { 4, 5, 7, 6 } };
			for (const auto& face : faces)
			{
				writer.AddOutwardTriangle(corners[face[0]], corners[face[1]], corners[face[2]], center);
				writer.AddOutwardTriangle(corners[face[0]], corners[face[2]], corners[face[3]], center);
			}
		}

		// A sphere (halfHeight 0) or a capsule along local Y: rings of the two hemispheres, the cylinder between them.
		void AddRound(GeometryWriter& writer, const StaticGeometryShape& shape, float radius, float halfHeight)
		{
			const glm::vec3 center = glm::vec3(shape.World[3]);
			const auto place = [&](const glm::vec3& local) { return writer.AddVertex(glm::vec3(shape.World * glm::vec4(local, 1.0f))); };
			const int top = place({ 0.0f, halfHeight + radius, 0.0f });
			const int bottom = place({ 0.0f, -halfHeight - radius, 0.0f });
			std::vector<std::array<int, c_RoundSegments>> rings;
			// From the top pole down to the equator on the upper hemisphere, then from the equator down on the lower one (a
			// sphere's two equators are one).
			for (int ring = 1; ring <= 2 * c_HemisphereRings; ring++)
			{
				const bool upper = ring <= c_HemisphereRings;
				if (ring == c_HemisphereRings + 1 && halfHeight <= 0.0f)
					continue;
				const int step = upper ? ring : 2 * c_HemisphereRings + 1 - ring;
				const float polar = glm::half_pi<float>() * static_cast<float>(step) / static_cast<float>(c_HemisphereRings);
				const float ringRadius = radius * std::sin(polar);
				const float y = (upper ? 1.0f : -1.0f) * (halfHeight + radius * std::cos(polar));
				std::array<int, c_RoundSegments> vertices {};
				for (int segment = 0; segment < c_RoundSegments; segment++)
				{
					const float angle = glm::two_pi<float>() * static_cast<float>(segment) / static_cast<float>(c_RoundSegments);
					vertices[segment] = place({ ringRadius * std::cos(angle), y, ringRadius * std::sin(angle) });
				}
				rings.push_back(vertices);
			}
			for (int segment = 0; segment < c_RoundSegments; segment++)
			{
				const int next = (segment + 1) % c_RoundSegments;
				writer.AddOutwardTriangle(top, rings.front()[segment], rings.front()[next], center);
				writer.AddOutwardTriangle(bottom, rings.back()[segment], rings.back()[next], center);
				for (size_t ring = 0; ring + 1 < rings.size(); ring++)
				{
					writer.AddOutwardTriangle(rings[ring][segment], rings[ring + 1][segment], rings[ring + 1][next], center);
					writer.AddOutwardTriangle(rings[ring][segment], rings[ring + 1][next], rings[ring][next], center);
				}
			}
		}

		void AddMesh(GeometryWriter& writer, const StaticGeometryShape& shape)
		{
			if (!shape.Mesh)
				return;
			const MeshGeometry& mesh = *shape.Mesh;
			std::vector<int> vertices(mesh.Positions.size());
			for (size_t index = 0; index < mesh.Positions.size(); index++)
				vertices[index] = writer.AddVertex(glm::vec3(shape.World * glm::vec4(mesh.Positions[index], 1.0f)));
			const bool mirrored = glm::determinant(glm::mat3(shape.World)) < 0.0f;
			const size_t vertexCount = mesh.Positions.size();
			for (size_t index = 0; index + 2 < mesh.Indices.size(); index += 3)
			{
				const uint32_t a = mesh.Indices[index];
				const uint32_t b = mesh.Indices[index + 1];
				const uint32_t c = mesh.Indices[index + 2];
				if (a >= vertexCount || b >= vertexCount || c >= vertexCount)
					continue;
				if (mirrored)
					writer.AddTriangle(vertices[a], vertices[c], vertices[b]);
				else
					writer.AddTriangle(vertices[a], vertices[b], vertices[c]);
			}
		}

		bool IsFiniteBox(const AABB& box)
		{
			return box.IsValid() && std::isfinite(box.Min.x) && std::isfinite(box.Min.y) && std::isfinite(box.Min.z) && std::isfinite(box.Max.x) &&
				std::isfinite(box.Max.y) && std::isfinite(box.Max.z);
		}

		// Recast's grid for a tile: its square on the surface's grid, widened by the border neighbouring tiles agree on.
		struct TileConfig
		{
			rcConfig Config {};
			float BorderWorld = 0.0f;
		};

		TileConfig MakeTileConfig(const NavMeshBuildSettings& settings, const glm::vec2& origin, int32_t tileX, int32_t tileZ, float minY, float maxY)
		{
			TileConfig tile;
			rcConfig& config = tile.Config;
			config.cs = settings.CellSize;
			config.ch = settings.CellHeight;
			config.walkableSlopeAngle = settings.MaxSlope;
			config.walkableHeight = static_cast<int>(std::ceil(settings.AgentHeight / config.ch));
			config.walkableClimb = static_cast<int>(std::floor(settings.MaxClimb / config.ch));
			config.walkableRadius = static_cast<int>(std::ceil(settings.AgentRadius / config.cs));
			config.maxEdgeLen = static_cast<int>(c_MaxEdgeLength / config.cs);
			config.maxSimplificationError = c_MaxSimplificationError;
			config.minRegionArea = static_cast<int>(std::lround(settings.MinRegionArea / (config.cs * config.cs)));
			config.mergeRegionArea = c_MergeRegionCells;
			config.maxVertsPerPoly = static_cast<int>(c_NavMaxVertsPerPolygon);
			config.tileSize = settings.GetTileCells();
			config.borderSize = config.walkableRadius + 3;
			config.width = config.tileSize + config.borderSize * 2;
			config.height = config.tileSize + config.borderSize * 2;
			config.detailSampleDist = settings.DetailSampleDistance < 0.9f * config.cs ? 0.0f : settings.DetailSampleDistance;
			config.detailSampleMaxError = settings.DetailMaxError;
			const float tileWorld = static_cast<float>(config.tileSize) * config.cs;
			tile.BorderWorld = static_cast<float>(config.borderSize) * config.cs;
			config.bmin[0] = origin.x + static_cast<float>(tileX) * tileWorld - tile.BorderWorld;
			config.bmin[1] = minY;
			config.bmin[2] = origin.y + static_cast<float>(tileZ) * tileWorld - tile.BorderWorld;
			config.bmax[0] = origin.x + static_cast<float>(tileX + 1) * tileWorld + tile.BorderWorld;
			config.bmax[1] = maxY;
			config.bmax[2] = origin.y + static_cast<float>(tileZ + 1) * tileWorld + tile.BorderWorld;
			return tile;
		}

		// The height range a tile covers: its triangles', on whole cells (so that every tile's voxels share one vertical grid),
		// within the bounds when there are any; above the highest triangle by an agent's height, so that its head room is kept.
		void GetHeightRange(const NavGeometry& geometry, std::span<const uint32_t> triangles, const NavMeshBuildSettings& settings, const AABB& bounds, float& outMinY,
			float& outMaxY)
		{
			float low = std::numeric_limits<float>::max();
			float high = std::numeric_limits<float>::lowest();
			for (const uint32_t triangle : triangles)
			{
				for (int corner = 0; corner < 3; corner++)
				{
					const float y = geometry.Vertices[size_t(geometry.Triangles[size_t(triangle) * 3 + corner]) * 3 + 1];
					low = std::min(low, y);
					high = std::max(high, y);
				}
			}
			outMinY = std::floor(low / settings.CellHeight) * settings.CellHeight - settings.CellHeight;
			outMaxY = high + settings.AgentHeight + settings.CellHeight;
			if (IsFiniteBox(bounds))
			{
				outMinY = std::max(outMinY, bounds.Min.y);
				outMaxY = std::min(outMaxY, bounds.Max.y);
			}
		}

	}

	Ref<NavGeometry> TriangulateStaticGeometry(std::span<const StaticGeometryShape> shapes, uint32_t includeLayers)
	{
		Ref<NavGeometry> geometry = CreateRef<NavGeometry>();
		GeometryWriter writer(*geometry);
		for (const StaticGeometryShape& shape : shapes)
		{
			if (shape.Layer >= 32 || !(includeLayers & (1u << shape.Layer)))
				continue;
			switch (shape.Type)
			{
				case StaticGeometryShape::Kind::Box:     AddBox(writer, shape); break;
				case StaticGeometryShape::Kind::Sphere:  AddRound(writer, shape, shape.Size.x, 0.0f); break;
				case StaticGeometryShape::Kind::Capsule: AddRound(writer, shape, shape.Size.x, shape.Size.y); break;
				case StaticGeometryShape::Kind::Mesh:    AddMesh(writer, shape); break;
			}
		}
		return geometry;
	}

	std::optional<NavDoorFootprint> MakeNavDoorFootprint(const NavDoorShape& door, const NavMeshBuildSettings& buildSettings)
	{
		const NavMeshBuildSettings settings = buildSettings.Sanitized();
		const float low = -NavMeshAsset::c_MaxWorldExtent;
		const float high = NavMeshAsset::c_MaxWorldExtent;
		AABB box;
		std::array<glm::vec2, 8> points {};
		for (int index = 0; index < 8; index++)
		{
			const glm::vec3 local((index & 1) ? door.HalfExtents.x : -door.HalfExtents.x, (index & 2) ? door.HalfExtents.y : -door.HalfExtents.y,
				(index & 4) ? door.HalfExtents.z : -door.HalfExtents.z);
			const glm::vec3 corner(door.World * glm::vec4(local, 1.0f));
			// Also false for a corner that is not a number.
			if (!glm::all(glm::greaterThan(corner, glm::vec3(low))) || !glm::all(glm::lessThan(corner, glm::vec3(high))))
				return std::nullopt;
			points[static_cast<size_t>(index)] = glm::vec2(corner.x, corner.z);
			box.Expand(corner);
		}
		if (!(box.Max.y > box.Min.y))
			return std::nullopt;

		// The outline's directions: the box's horizontal axis with the longest reach (a door's width), and across it.
		glm::vec2 along(0.0f);
		for (int axis = 0; axis < 3; axis++)
		{
			const glm::vec2 reach = glm::vec2(door.World[axis].x, door.World[axis].z) * door.HalfExtents[axis];
			if (glm::dot(reach, reach) > glm::dot(along, along))
				along = reach;
		}
		if (glm::dot(along, along) <= 0.0f)
			return std::nullopt;
		along = glm::normalize(along);
		const glm::vec2 across(-along.y, along.x);
		glm::vec2 minimum(std::numeric_limits<float>::max());
		glm::vec2 maximum(std::numeric_limits<float>::lowest());
		for (const glm::vec2& point : points)
		{
			const glm::vec2 local(glm::dot(point, along), glm::dot(point, across));
			minimum = glm::min(minimum, local);
			maximum = glm::max(maximum, local);
		}
		const glm::vec2 center = (minimum + maximum) * 0.5f;
		const glm::vec2 half = glm::max((maximum - minimum) * 0.5f + settings.AgentRadius, glm::vec2(c_MinDoorCells * 0.5f * settings.CellSize));

		NavDoorFootprint footprint;
		footprint.ID = door.ID;
		for (const glm::vec2& corner : { glm::vec2(-1.0f, -1.0f), glm::vec2(1.0f, -1.0f), glm::vec2(1.0f, 1.0f), glm::vec2(-1.0f, 1.0f) })
		{
			const glm::vec2 local = center + corner * half;
			const glm::vec2 point = along * local.x + across * local.y;
			footprint.Outline.emplace_back(point.x, 0.0f, point.y);
			footprint.Bounds.Expand(glm::vec3(point.x, box.Min.y - settings.MaxClimb - settings.CellHeight, point.y));
			footprint.Bounds.Expand(glm::vec3(point.x, box.Max.y, point.y));
		}
		return footprint;
	}

	NavBakedDoor MakeNavBakedDoor(const NavDoorFootprint& footprint)
	{
		NavBakedDoor door;
		door.ID = footprint.ID;
		for (size_t corner = 0; corner < door.Outline.size(); corner++)
			door.Outline[corner] = glm::vec2(footprint.Outline[corner].x, footprint.Outline[corner].z);
		door.MinHeight = footprint.Bounds.Min.y;
		door.MaxHeight = footprint.Bounds.Max.y;
		return door;
	}

	uint64_t HashNavTileInput(const NavGeometry& geometry, std::span<const uint32_t> triangles, const NavMeshBuildSettings& settings, int32_t tileX, int32_t tileZ,
		const AABB& bounds, std::span<const NavDoorFootprint> doors)
	{
		const auto hashValue = [](uint64_t hash, const auto& value)
		{
			return Hash::FNV1a(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&value), sizeof(value)), hash);
		};
		uint64_t hash = Hash::FNVOffsetBasis;
		hash = hashValue(hash, c_BakeVersion);
		const NavMeshBuildSettings sanitized = settings.Sanitized();
		hash = hashValue(hash, sanitized.AgentRadius);
		hash = hashValue(hash, sanitized.AgentHeight);
		hash = hashValue(hash, sanitized.MaxClimb);
		hash = hashValue(hash, sanitized.MaxSlope);
		hash = hashValue(hash, sanitized.CellSize);
		hash = hashValue(hash, sanitized.CellHeight);
		hash = hashValue(hash, sanitized.TileSize);
		hash = hashValue(hash, sanitized.MinRegionArea);
		hash = hashValue(hash, sanitized.DetailSampleDistance);
		hash = hashValue(hash, sanitized.DetailMaxError);
		hash = hashValue(hash, sanitized.IncludeLayers);
		hash = hashValue(hash, tileX);
		hash = hashValue(hash, tileZ);
		const bool bounded = IsFiniteBox(bounds);
		hash = hashValue(hash, bounded);
		if (bounded)
		{
			hash = hashValue(hash, bounds.Min);
			hash = hashValue(hash, bounds.Max);
		}
		for (const uint32_t triangle : triangles)
		{
			for (int corner = 0; corner < 3; corner++)
			{
				const float* vertex = &geometry.Vertices[size_t(geometry.Triangles[size_t(triangle) * 3 + corner]) * 3];
				hash = Hash::FNV1a(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(vertex), 3 * sizeof(float)), hash);
			}
		}
		// Nothing for a tile without doors: its hash is what it was before there were doors.
		for (const NavDoorFootprint& door : doors)
		{
			hash = hashValue(hash, static_cast<uint64_t>(door.ID));
			for (const glm::vec3& corner : door.Outline)
				hash = hashValue(hash, corner);
			hash = hashValue(hash, door.Bounds.Min.y);
			hash = hashValue(hash, door.Bounds.Max.y);
		}
		return hash;
	}

	Ref<NavTileData> BuildNavTile(const NavGeometry& geometry, std::span<const uint32_t> triangles, const NavMeshBuildSettings& buildSettings, const glm::vec2& origin,
		int32_t tileX, int32_t tileZ, const AABB& bounds, std::vector<std::string>& outWarnings, std::span<const NavDoorFootprint> doors)
	{
		ST_PROFILE_FUNCTION();
		if (triangles.empty())
			return nullptr;
		const NavMeshBuildSettings settings = buildSettings.Sanitized();
		float minY = 0.0f;
		float maxY = 0.0f;
		GetHeightRange(geometry, triangles, settings, bounds, minY, maxY);
		if (!(maxY > minY))
			return nullptr;
		TileConfig tileConfig = MakeTileConfig(settings, origin, tileX, tileZ, minY, maxY);
		rcConfig& config = tileConfig.Config;
		const uint64_t inputHash = HashNavTileInput(geometry, triangles, settings, tileX, tileZ, bounds, doors);
		TileContext context(tileX, tileZ, outWarnings);
		RecastTileBuffers buffers;

		buffers.Heightfield = rcAllocHeightfield();
		if (!buffers.Heightfield || !rcCreateHeightfield(&context, *buffers.Heightfield, config.width, config.height, config.bmin, config.bmax, config.cs, config.ch))
		{
			outWarnings.push_back(fmt::format("tile ({}, {}): could not create its heightfield", tileX, tileZ));
			return nullptr;
		}

		// The tile's triangles, as Recast's indexed input.
		std::vector<int> tileTriangles;
		tileTriangles.reserve(triangles.size() * 3);
		for (const uint32_t triangle : triangles)
		{
			tileTriangles.push_back(geometry.Triangles[size_t(triangle) * 3]);
			tileTriangles.push_back(geometry.Triangles[size_t(triangle) * 3 + 1]);
			tileTriangles.push_back(geometry.Triangles[size_t(triangle) * 3 + 2]);
		}
		const int vertexCount = static_cast<int>(geometry.Vertices.size() / 3);
		const int triangleCount = static_cast<int>(triangles.size());
		std::vector<unsigned char> areas(triangles.size(), RC_NULL_AREA);
		rcMarkWalkableTriangles(&context, config.walkableSlopeAngle, geometry.Vertices.data(), vertexCount, tileTriangles.data(), triangleCount, areas.data());
		if (!rcRasterizeTriangles(&context, geometry.Vertices.data(), vertexCount, tileTriangles.data(), areas.data(), triangleCount, *buffers.Heightfield,
			config.walkableClimb))
		{
			outWarnings.push_back(fmt::format("tile ({}, {}): could not rasterize its triangles", tileX, tileZ));
			return nullptr;
		}

		rcFilterLowHangingWalkableObstacles(&context, config.walkableClimb, *buffers.Heightfield);
		rcFilterLedgeSpans(&context, config.walkableHeight, config.walkableClimb, *buffers.Heightfield);
		rcFilterWalkableLowHeightSpans(&context, config.walkableHeight, *buffers.Heightfield);

		buffers.Compact = rcAllocCompactHeightfield();
		if (!buffers.Compact || !rcBuildCompactHeightfield(&context, config.walkableHeight, config.walkableClimb, *buffers.Heightfield, *buffers.Compact))
		{
			outWarnings.push_back(fmt::format("tile ({}, {}): could not build its compact heightfield", tileX, tileZ));
			return nullptr;
		}
		rcFreeHeightField(buffers.Heightfield);
		buffers.Heightfield = nullptr;
		if (!rcErodeWalkableArea(&context, config.walkableRadius, *buffers.Compact))
		{
			outWarnings.push_back(fmt::format("tile ({}, {}): could not erode its walkable area", tileX, tileZ));
			return nullptr;
		}
		// Outside the surface's bounds nothing is walkable (marked after the erosion, so that the walkable surface reaches the
		// bounds where they cut open ground).
		if (IsFiniteBox(bounds))
		{
			const float low = config.bmin[1] - 1.0f;
			const float high = config.bmax[1] + 1.0f;
			const std::array<std::array<float, 4>, 4> outside = { {
				{ config.bmin[0] - 1.0f, config.bmin[2] - 1.0f, bounds.Min.x, config.bmax[2] + 1.0f },
				{ bounds.Max.x, config.bmin[2] - 1.0f, config.bmax[0] + 1.0f, config.bmax[2] + 1.0f },
				{ bounds.Min.x, config.bmin[2] - 1.0f, bounds.Max.x, bounds.Min.z },
				{ bounds.Min.x, bounds.Max.z, bounds.Max.x, config.bmax[2] + 1.0f },
			} };
			for (const std::array<float, 4>& slab : outside)
			{
				if (!(slab[2] > slab[0]) || !(slab[3] > slab[1]))
					continue;
				const float slabMin[3] = { slab[0], low, slab[1] };
				const float slabMax[3] = { slab[2], high, slab[3] };
				rcMarkBoxArea(&context, slabMin, slabMax, RC_NULL_AREA, *buffers.Compact);
			}
		}

		// The doors' ground becomes areas of its own (after the erosion too: what a wall already keeps agents off stays so), so
		// that Recast cuts polygons at its edges: polygons of a door hold nothing else.
		if (doors.size() > c_NavMaxDoorsPerTile)
			outWarnings.push_back(fmt::format("tile ({}, {}): {} doors are more than a tile holds, so agents take {} of them for open (use a smaller tile size)",
				tileX, tileZ, doors.size(), doors.size() - c_NavMaxDoorsPerTile));
		doors = doors.first(std::min<size_t>(doors.size(), c_NavMaxDoorsPerTile));
		for (size_t index = 0; index < doors.size(); index++)
		{
			const NavDoorFootprint& door = doors[index];
			if (door.Bounds.Max.y < config.bmin[1] || door.Bounds.Min.y > config.bmax[1])
				continue;
			rcMarkConvexPolyArea(&context, &door.Outline[0].x, static_cast<int>(door.Outline.size()), std::max(door.Bounds.Min.y, config.bmin[1]),
				std::min(door.Bounds.Max.y, config.bmax[1]), static_cast<unsigned char>(index + 1), *buffers.Compact);
		}

		if (!rcBuildDistanceField(&context, *buffers.Compact) ||
			!rcBuildRegions(&context, *buffers.Compact, config.borderSize, config.minRegionArea, config.mergeRegionArea))
		{
			outWarnings.push_back(fmt::format("tile ({}, {}): could not build its regions", tileX, tileZ));
			return nullptr;
		}
		buffers.Contours = rcAllocContourSet();
		if (!buffers.Contours || !rcBuildContours(&context, *buffers.Compact, config.maxSimplificationError, config.maxEdgeLen, *buffers.Contours))
		{
			outWarnings.push_back(fmt::format("tile ({}, {}): could not trace its contours", tileX, tileZ));
			return nullptr;
		}
		if (buffers.Contours->nconts == 0)
			return nullptr;
		buffers.PolyMesh = rcAllocPolyMesh();
		if (!buffers.PolyMesh || !rcBuildPolyMesh(&context, *buffers.Contours, config.maxVertsPerPoly, *buffers.PolyMesh))
		{
			outWarnings.push_back(fmt::format("tile ({}, {}): could not triangulate its contours", tileX, tileZ));
			return nullptr;
		}
		buffers.Detail = rcAllocPolyMeshDetail();
		if (!buffers.Detail || !rcBuildPolyMeshDetail(&context, *buffers.PolyMesh, *buffers.Compact, config.detailSampleDist, config.detailSampleMaxError, *buffers.Detail))
		{
			outWarnings.push_back(fmt::format("tile ({}, {}): could not build its detail mesh", tileX, tileZ));
			return nullptr;
		}

		const rcPolyMesh& polyMesh = *buffers.PolyMesh;
		const rcPolyMeshDetail& detail = *buffers.Detail;
		if (polyMesh.npolys <= 0)
			return nullptr;
		if (polyMesh.nverts >= 0xFFFF)
		{
			outWarnings.push_back(fmt::format("tile ({}, {}): {} vertices are more than a tile holds (use a smaller tile size)", tileX, tileZ, polyMesh.nverts));
			return nullptr;
		}

		Ref<NavTileData> tile = CreateRef<NavTileData>();
		tile->X = tileX;
		tile->Z = tileZ;
		tile->BoundsMin = glm::vec3(polyMesh.bmin[0], polyMesh.bmin[1], polyMesh.bmin[2]);
		tile->BoundsMax = glm::vec3(polyMesh.bmax[0], polyMesh.bmax[1], polyMesh.bmax[2]);
		tile->Vertices.assign(polyMesh.verts, polyMesh.verts + size_t(polyMesh.nverts) * 3);
		tile->Polygons.assign(polyMesh.polys, polyMesh.polys + size_t(polyMesh.npolys) * 2 * c_NavMaxVertsPerPolygon);
		tile->PolygonAreas.resize(static_cast<size_t>(polyMesh.npolys));
		tile->PolygonFlags.resize(static_cast<size_t>(polyMesh.npolys));
		std::array<uint32_t, 256> doorPolygons {}; // By area: a door's is its index plus 1
		for (int polygon = 0; polygon < polyMesh.npolys; polygon++)
		{
			const unsigned char area = polyMesh.areas[polygon];
			const bool walkable = area == RC_WALKABLE_AREA || (area > 0 && area <= doors.size());
			tile->PolygonAreas[polygon] = c_WalkableArea;
			tile->PolygonFlags[polygon] = walkable ? c_WalkableFlags : 0;
			doorPolygons[area]++;
		}
		// The doors that got polygons here, in the order they were marked in: ascending.
		std::array<uint8_t, RC_WALKABLE_AREA + 1> doorNumbers {};
		for (size_t index = 0; index < doors.size(); index++)
		{
			if (doorPolygons[index + 1] == 0)
				continue;
			tile->Doors.push_back(doors[index].ID);
			doorNumbers[index + 1] = static_cast<uint8_t>(tile->Doors.size());
		}
		if (!tile->Doors.empty())
		{
			tile->PolygonDoors.resize(static_cast<size_t>(polyMesh.npolys));
			for (int polygon = 0; polygon < polyMesh.npolys; polygon++)
				tile->PolygonDoors[polygon] = doorNumbers[polyMesh.areas[polygon]];
		}
		tile->DetailMeshes.assign(detail.meshes, detail.meshes + size_t(detail.nmeshes) * 4);
		tile->DetailVertices.assign(detail.verts, detail.verts + size_t(detail.nverts) * 3);
		tile->DetailTriangles.assign(detail.tris, detail.tris + size_t(detail.ntris) * 4);
		tile->InputHash = inputHash;

		std::string error;
		if (!ValidateNavTile(*tile, &error))
		{
			outWarnings.push_back(fmt::format("tile ({}, {}): Recast made an invalid tile: {}", tileX, tileZ, error));
			return nullptr;
		}
		if (!CreateNavTileDetourData(*tile, settings))
		{
			outWarnings.push_back(fmt::format("tile ({}, {}): Detour refused the tile", tileX, tileZ));
			return nullptr;
		}
		return tile;
	}

	namespace
	{

		// The rectangle of a door's ground, seen from above.
		struct DoorRectangle
		{
			glm::vec2 Center = glm::vec2(0.0f);
			glm::vec2 Along = glm::vec2(1.0f, 0.0f); // Unit axes: along the door's width, and through it
			glm::vec2 Across = glm::vec2(0.0f, 1.0f);
			glm::vec2 Half = glm::vec2(0.0f);        // Along them

			explicit DoorRectangle(const NavBakedDoor& door)
				: Center((door.Outline[0] + door.Outline[2]) * 0.5f)
			{
				Half = glm::vec2(glm::distance(door.Outline[0], door.Outline[1]), glm::distance(door.Outline[1], door.Outline[2])) * 0.5f;
				Along = (door.Outline[1] - door.Outline[0]) / (2.0f * Half.x);
				Across = (door.Outline[2] - door.Outline[1]) / (2.0f * Half.y);
			}

			glm::vec2 GetPoint(float along, float across) const { return Center + Along * along + Across * across; }
			bool Contains(const glm::vec2& point) const
			{
				return std::abs(glm::dot(point - Center, Along)) <= Half.x && std::abs(glm::dot(point - Center, Across)) <= Half.y;
			}
		};

		// Whether the ground goes on right past an end of the shut door and leads round that end to its other side.
		bool IsPassedBeside(const NavMeshQuery& query, const NavBakedDoor& door, float cellSize)
		{
			const DoorRectangle rectangle(door);
			dtQueryFilter filter;
			filter.setExcludeFlags(c_NavDoorShutFlag);
			const float height = (door.MinHeight + door.MaxHeight) * 0.5f;
			// The ground at a point, within `reach` of it across the ground.
			const auto findGround = [&](const glm::vec2& point, float reach) -> std::optional<glm::vec3>
			{
				const glm::vec3 center(point.x, height, point.y);
				const glm::vec3 halfExtents(reach, (door.MaxHeight - door.MinHeight) * 0.5f, reach);
				dtPolyRef polygon = 0;
				glm::vec3 nearest(0.0f);
				if (dtStatusFailed(query.GetDetourQuery()->findNearestPoly(&center.x, &halfExtents.x, &filter, &polygon, &nearest.x)) || !polygon ||
					glm::distance(glm::vec2(nearest.x, nearest.z), point) > reach)
					return std::nullopt;
				return nearest;
			};
			const float beyond = rectangle.Half.x + 1.5f * cellSize;
			if (!findGround(rectangle.GetPoint(beyond, 0.0f), cellSize) && !findGround(rectangle.GetPoint(-beyond, 0.0f), cellSize))
				return false;
			const float before = rectangle.Half.y + 2.0f * cellSize;
			const std::optional<glm::vec3> front = findGround(rectangle.GetPoint(0.0f, before), rectangle.Half.x + cellSize);
			const std::optional<glm::vec3> back = findGround(rectangle.GetPoint(0.0f, -before), rectangle.Half.x + cellSize);
			std::vector<glm::vec3> points;
			if (!front || !back || query.FindPath(*front, *back, points, ~0u) != NavPathStatus::Complete)
				return false;
			float length = 0.0f;
			for (size_t index = 1; index < points.size(); index++)
				length += glm::distance(points[index - 1], points[index]);
			// Round the door's end, not through another doorway somewhere.
			return length <= 4.0f * (rectangle.Half.x + rectangle.Half.y) + 2.0f;
		}

		// Whether there is walkable ground above or below the door's box.
		bool HasGroundAtOtherHeight(const NavMeshQuery& query, const NavBakedDoor& door)
		{
			const DoorRectangle rectangle(door);
			dtQueryFilter filter;
			const glm::vec3 center(rectangle.Center.x, 0.0f, rectangle.Center.y);
			const float reach = glm::length(rectangle.Half);
			const glm::vec3 halfExtents(reach, 2.0f * NavMeshAsset::c_MaxWorldExtent, reach);
			std::array<dtPolyRef, 128> polygons {};
			int count = 0;
			query.GetDetourQuery()->queryPolygons(&center.x, &halfExtents.x, &filter, polygons.data(), &count, static_cast<int>(polygons.size()));
			for (int index = 0; index < count; index++)
			{
				glm::vec3 closest(0.0f);
				if (dtStatusSucceed(query.GetDetourQuery()->closestPointOnPoly(polygons[static_cast<size_t>(index)], &center.x, &closest.x, nullptr)) &&
					rectangle.Contains(glm::vec2(closest.x, closest.z)) && (closest.y < door.MinHeight || closest.y > door.MaxHeight))
					return true;
			}
			return false;
		}

		// Whether one of the baked boxes (a wall, a collider that stands in for the door) holds the middle of the door.
		bool IsInStaticBox(const NavDoorShape& door, std::span<const StaticGeometryShape> shapes, uint32_t includeLayers)
		{
			return std::any_of(shapes.begin(), shapes.end(), [&](const StaticGeometryShape& shape)
			{
				if (shape.Type != StaticGeometryShape::Kind::Box || shape.Layer >= 32 || !(includeLayers & (1u << shape.Layer)))
					return false;
				const glm::vec3 local(glm::inverse(shape.World) * door.World[3]);
				return glm::all(glm::lessThanEqual(glm::abs(local), shape.Size));
			});
		}

		// What is under each door of a finished mesh, so that the editor can say what is wrong with one. `walledDoors`: those that
		// stand in a static box (IsInStaticBox), in ascending order.
		void FindDoorGround(NavMeshAsset& navMesh, std::span<const UUID> walledDoors)
		{
			if (navMesh.Doors.empty())
				return;
			const Ref<NavMeshQuery> query = NavMeshQuery::Create(navMesh, nullptr);
			if (!query)
				return;
			for (size_t door = 0; door < query->GetDoors().size(); door++)
				query->SetDoor(door, true, 0.0f);
			for (NavBakedDoor& door : navMesh.Doors)
			{
				if (query->FindDoor(door.ID))
					door.Ground = IsPassedBeside(*query, door, navMesh.Settings.CellSize) ? NavDoorGround::Beside : NavDoorGround::Marked;
				else if (door.Ground != NavDoorGround::TooMany)
				{
					door.Ground = std::binary_search(walledDoors.begin(), walledDoors.end(), door.ID) ? NavDoorGround::Blocked
						: HasGroundAtOtherHeight(*query, door) ? NavDoorGround::OtherHeight : NavDoorGround::None;
				}
			}
		}

	}

	struct NavMeshBake::State
	{
		std::vector<StaticGeometryShape> Shapes;
		NavMeshBuildSettings Settings;
		AABB Bounds;
		std::vector<Ref<const NavTileData>> Previous;
		std::vector<NavDoorShape> Doors;

		JobHandle Job;
		std::atomic<bool> Done = false;
		std::atomic<bool> Cancelled = false;
		NavMeshBakeResult Result; // Written by the job before Done; read by the owner after
		std::chrono::steady_clock::time_point StartTime;
	};

	Ref<NavMeshBake> NavMeshBake::Start(std::vector<StaticGeometryShape> shapes, const NavMeshBuildSettings& settings, const AABB& bounds,
		std::vector<Ref<const NavTileData>> previous, std::vector<NavDoorShape> doors)
	{
		Ref<NavMeshBake> bake = CreateRef<NavMeshBake>();
		bake->m_State = CreateRef<State>();
		bake->m_State->Shapes = std::move(shapes);
		bake->m_State->Settings = settings.Sanitized();
		bake->m_State->Bounds = bounds;
		bake->m_State->Previous = std::move(previous);
		bake->m_State->Doors = std::move(doors);
		bake->m_State->StartTime = std::chrono::steady_clock::now();
		Ref<State> state = bake->m_State;
		bake->m_State->Job = JobSystem::Submit([state]()
		{
			Run(*state);
			state->Done.store(true, std::memory_order_release);
		}, JobPriority::Background);
		return bake;
	}

	bool NavMeshBake::IsDone() const
	{
		return m_State->Done.load(std::memory_order_acquire);
	}

	void NavMeshBake::Wait() const
	{
		m_State->Job.Wait();
	}

	void NavMeshBake::Cancel()
	{
		m_State->Cancelled.store(true, std::memory_order_relaxed);
	}

	const NavMeshBakeResult& NavMeshBake::GetResult() const
	{
		static const NavMeshBakeResult s_Empty;
		return IsDone() ? m_State->Result : s_Empty;
	}

	void NavMeshBake::Run(State& state)
	{
		{
			ST_PROFILE_FUNCTION();
			NavMeshBakeResult& result = state.Result;
			const NavMeshBuildSettings& settings = state.Settings;
			const Ref<NavGeometry> geometry = TriangulateStaticGeometry(state.Shapes, settings.IncludeLayers);
			// In ID order whatever order they came in.
			std::sort(state.Doors.begin(), state.Doors.end(), [](const NavDoorShape& a, const NavDoorShape& b) { return a.ID < b.ID; });
			std::vector<NavDoorFootprint> doors;
			for (const NavDoorShape& shape : state.Doors)
			{
				if (std::optional<NavDoorFootprint> door = MakeNavDoorFootprint(shape, settings))
					doors.push_back(std::move(*door));
			}
			result.TriangleCount = geometry->GetTriangleCount();
			std::vector<UUID> walledDoors; // What FindDoorGround says of those without ground
			for (const NavDoorShape& shape : state.Doors)
			{
				if (IsInStaticBox(shape, state.Shapes, settings.IncludeLayers))
					walledDoors.push_back(shape.ID);
			}
			state.Shapes.clear();

			const auto finish = [&state, &result]()
			{
				// The file's bytes are made here, on the job, rather than on the main thread that saves them.
				if (result.NavMesh)
				{
					const std::vector<uint8_t> bytes = result.NavMesh->Serialize();
					result.Document.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
				}
				result.Milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - state.StartTime).count();
			};

			Ref<NavMeshAsset> navMesh = CreateRef<NavMeshAsset>();
			navMesh->Settings = settings;
			navMesh->Origin = glm::vec2(0.0f);
			for (const NavDoorFootprint& door : doors)
				navMesh->Doors.push_back(MakeNavBakedDoor(door));
			if (geometry->GetTriangleCount() == 0)
			{
				result.NavMesh = navMesh; // Nothing to walk on: an empty navigation mesh
				finish();
				return;
			}

			// The tiles the geometry (within the bounds) covers.
			AABB covered = geometry->Bounds;
			if (IsFiniteBox(state.Bounds))
			{
				covered.Min = glm::max(covered.Min, state.Bounds.Min);
				covered.Max = glm::min(covered.Max, state.Bounds.Max);
			}
			if (!IsFiniteBox(covered) || !IsFiniteBox(geometry->Bounds))
			{
				result.NavMesh = navMesh;
				finish();
				return;
			}
			const float tileWorld = settings.GetTileWorldSize();
			const double minTileX = std::floor((static_cast<double>(covered.Min.x) - navMesh->Origin.x) / tileWorld);
			const double minTileZ = std::floor((static_cast<double>(covered.Min.z) - navMesh->Origin.y) / tileWorld);
			const double maxTileX = std::floor((static_cast<double>(covered.Max.x) - navMesh->Origin.x) / tileWorld);
			const double maxTileZ = std::floor((static_cast<double>(covered.Max.z) - navMesh->Origin.y) / tileWorld);
			const double limit = NavMeshAsset::c_MaxTileCoordinate;
			if (minTileX < -limit || minTileZ < -limit || maxTileX > limit || maxTileZ > limit)
			{
				result.Error = "The static geometry reaches beyond the navigation grid's range (use larger tiles or bounds)";
				finish();
				return;
			}
			const int32_t firstX = static_cast<int32_t>(minTileX);
			const int32_t firstZ = static_cast<int32_t>(minTileZ);
			const uint32_t columns = static_cast<uint32_t>(maxTileX - minTileX) + 1;
			const uint32_t rows = static_cast<uint32_t>(maxTileZ - minTileZ) + 1;
			if (uint64_t(columns) * rows > NavMeshAsset::c_MaxTiles)
			{
				result.Error = fmt::format("The bake would make {} tiles, more than {} (use larger tiles or bounds)", uint64_t(columns) * rows, NavMeshAsset::c_MaxTiles);
				finish();
				return;
			}

			// Each tile's triangles: those whose bounds reach its square widened by the border (in triangle order).
			const TileConfig probe = MakeTileConfig(settings, navMesh->Origin, 0, 0, 0.0f, 1.0f);
			const float border = probe.BorderWorld;
			std::vector<std::vector<uint32_t>> tileTriangles(size_t(columns) * rows);
			for (uint32_t triangle = 0; triangle < geometry->GetTriangleCount(); triangle++)
			{
				glm::vec2 low(std::numeric_limits<float>::max());
				glm::vec2 high(std::numeric_limits<float>::lowest());
				for (int corner = 0; corner < 3; corner++)
				{
					const float* vertex = &geometry->Vertices[size_t(geometry->Triangles[size_t(triangle) * 3 + corner]) * 3];
					low = glm::min(low, glm::vec2(vertex[0], vertex[2]));
					high = glm::max(high, glm::vec2(vertex[0], vertex[2]));
				}
				const auto tileOf = [&](float value, float origin) { return std::floor((static_cast<double>(value) - origin) / tileWorld); };
				const int64_t fromX = std::max<int64_t>(static_cast<int64_t>(tileOf(low.x - border, navMesh->Origin.x)), firstX);
				const int64_t toX = std::min<int64_t>(static_cast<int64_t>(tileOf(high.x + border, navMesh->Origin.x)), int64_t(firstX) + columns - 1);
				const int64_t fromZ = std::max<int64_t>(static_cast<int64_t>(tileOf(low.y - border, navMesh->Origin.y)), firstZ);
				const int64_t toZ = std::min<int64_t>(static_cast<int64_t>(tileOf(high.y + border, navMesh->Origin.y)), int64_t(firstZ) + rows - 1);
				for (int64_t z = fromZ; z <= toZ; z++)
				{
					for (int64_t x = fromX; x <= toX; x++)
						tileTriangles[size_t(z - firstZ) * columns + size_t(x - firstX)].push_back(triangle);
				}
			}

			// The doors whose ground reaches each tile's square widened by the border, in ID order.
			std::vector<std::vector<NavDoorFootprint>> tileDoors(tileTriangles.size());
			for (const NavDoorFootprint& door : doors)
			{
				const auto tileOf = [&](float value, float origin) { return std::floor((static_cast<double>(value) - origin) / tileWorld); };
				const int64_t fromX = std::max<int64_t>(static_cast<int64_t>(tileOf(door.Bounds.Min.x - border, navMesh->Origin.x)), firstX);
				const int64_t toX = std::min<int64_t>(static_cast<int64_t>(tileOf(door.Bounds.Max.x + border, navMesh->Origin.x)), int64_t(firstX) + columns - 1);
				const int64_t fromZ = std::max<int64_t>(static_cast<int64_t>(tileOf(door.Bounds.Min.z - border, navMesh->Origin.y)), firstZ);
				const int64_t toZ = std::min<int64_t>(static_cast<int64_t>(tileOf(door.Bounds.Max.z + border, navMesh->Origin.y)), int64_t(firstZ) + rows - 1);
				for (int64_t z = fromZ; z <= toZ; z++)
				{
					for (int64_t x = fromX; x <= toX; x++)
						tileDoors[size_t(z - firstZ) * columns + size_t(x - firstX)].push_back(door);
				}
			}

			std::unordered_map<uint64_t, Ref<const NavTileData>> previous;
			for (const Ref<const NavTileData>& tile : state.Previous)
			{
				if (tile)
					previous[(uint64_t(uint32_t(tile->Z)) << 32) | uint32_t(tile->X)] = tile;
			}

			struct TileOutcome
			{
				Ref<const NavTileData> Tile;
				std::vector<std::string> Warnings;
				bool Built = false;
				bool Reused = false;
			};
			std::vector<TileOutcome> outcomes(tileTriangles.size());
			JobSystem::ParallelFor(static_cast<uint32_t>(tileTriangles.size()), 1, [&](uint32_t begin, uint32_t end)
			{
				for (uint32_t index = begin; index < end; index++)
				{
					if (state.Cancelled.load(std::memory_order_relaxed) || tileTriangles[index].empty())
						continue;
					const int32_t x = firstX + static_cast<int32_t>(index % columns);
					const int32_t z = firstZ + static_cast<int32_t>(index / columns);
					TileOutcome& outcome = outcomes[index];
					auto it = previous.find((uint64_t(uint32_t(z)) << 32) | uint32_t(x));
					if (it != previous.end() && it->second->InputHash == HashNavTileInput(*geometry, tileTriangles[index], settings, x, z, state.Bounds, tileDoors[index]))
					{
						outcome.Tile = it->second;
						outcome.Reused = true;
						continue;
					}
					outcome.Tile = BuildNavTile(*geometry, tileTriangles[index], settings, navMesh->Origin, x, z, state.Bounds, outcome.Warnings, tileDoors[index]);
					outcome.Built = true;
				}
			}, JobPriority::Background);

			if (state.Cancelled.load(std::memory_order_relaxed))
			{
				result.Error = "The bake was cancelled";
				finish();
				return;
			}
			for (TileOutcome& outcome : outcomes)
			{
				result.TilesBuilt += outcome.Built ? 1 : 0;
				result.TilesReused += outcome.Reused ? 1 : 0;
				for (std::string& warning : outcome.Warnings)
					result.Warnings.push_back(std::move(warning));
				if (outcome.Tile)
					navMesh->Tiles.push_back(std::move(outcome.Tile));
			}
			// Those beyond what a tile holds, by the tiles that left them out.
			for (size_t tile = 0; tile < tileDoors.size(); tile++)
			{
				for (size_t index = c_NavMaxDoorsPerTile; index < tileDoors[tile].size() && !tileTriangles[tile].empty(); index++)
				{
					const auto door = std::lower_bound(navMesh->Doors.begin(), navMesh->Doors.end(), tileDoors[tile][index].ID,
						[](const NavBakedDoor& entry, UUID id) { return entry.ID < id; });
					door->Ground = NavDoorGround::TooMany;
				}
			}
			FindDoorGround(*navMesh, walledDoors);
			result.NavMesh = navMesh;
			finish();
		}
	}

}
