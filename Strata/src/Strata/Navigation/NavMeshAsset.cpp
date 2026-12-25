#include "stpch.h"
#include "Strata/Navigation/NavMeshAsset.h"

#include "Strata/Core/BinaryStream.h"
#include "Strata/Core/Hash.h"

#include <DetourAlloc.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <utility>

namespace Strata
{

	namespace
	{

		// Detour's polygon references have 20 polygon bits (DT_POLYREF64).
		constexpr uint32_t c_MaxPolygonsPerTile = (1u << 20) - 1;
		constexpr uint32_t c_MaxVerticesPerTile = 0xFFFE;
		constexpr uint32_t c_MaxDetailVerticesPerTile = 1u << 24;
		constexpr uint32_t c_MaxDetailTrianglesPerTile = 1u << 24;

		bool Fail(std::string* outError, std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		}

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		float ClampOr(float value, float minimum, float maximum, float fallback)
		{
			return std::isfinite(value) ? std::clamp(value, minimum, maximum) : fallback;
		}

		// Detour trusts where a tile lies: a bake puts its x and z bounds on its grid cell (the cell's, without the border), its
		// heights within the world, and its vertices and detail vertices within its bounds. A file that places a tile elsewhere
		// (a flipped exponent puts it 1e22 m away) is refused here, before Detour builds the tile. The cell's bounds are
		// compared with a cell's slack plus the float rounding of far tiles; the vertices with a tile's slack.
		bool ValidateNavTilePlacement(const NavTileData& tile, const NavMeshBuildSettings& settings, const glm::vec2& origin, std::string* outError)
		{
			const float tileWorld = settings.GetTileWorldSize();
			const float minX = origin.x + static_cast<float>(tile.X) * tileWorld;
			const float minZ = origin.y + static_cast<float>(tile.Z) * tileWorld;
			const float slack = settings.Sanitized().CellSize + (std::abs(minX) + std::abs(minZ) + tileWorld) * 1.0e-6f;
			if (std::abs(tile.BoundsMin.x - minX) > slack || std::abs(tile.BoundsMin.z - minZ) > slack || std::abs(tile.BoundsMax.x - (minX + tileWorld)) > slack ||
				std::abs(tile.BoundsMax.z - (minZ + tileWorld)) > slack)
				return Fail(outError, fmt::format("tile ({}, {}) does not lie on its grid cell", tile.X, tile.Z));
			if (std::abs(tile.BoundsMin.y) > NavMeshAsset::c_MaxWorldExtent || std::abs(tile.BoundsMax.y) > NavMeshAsset::c_MaxWorldExtent)
				return Fail(outError, fmt::format("tile ({}, {}) has heights beyond the world's extent", tile.X, tile.Z));

			const glm::vec3 low = tile.BoundsMin - glm::vec3(tileWorld);
			const glm::vec3 high = tile.BoundsMax + glm::vec3(tileWorld);
			const auto inside = [&](const glm::vec3& point) { return glm::all(glm::greaterThanEqual(point, low)) && glm::all(glm::lessThanEqual(point, high)); };
			const NavMeshBuildSettings sanitized = settings.Sanitized();
			for (size_t index = 0; index + 2 < tile.Vertices.size(); index += 3)
			{
				// Polygon vertices are in cells from the tile's lower corner, as Detour reads them.
				const glm::vec3 point = tile.BoundsMin + glm::vec3(static_cast<float>(tile.Vertices[index]) * sanitized.CellSize,
					static_cast<float>(tile.Vertices[index + 1]) * sanitized.CellHeight, static_cast<float>(tile.Vertices[index + 2]) * sanitized.CellSize);
				if (!inside(point))
					return Fail(outError, fmt::format("tile ({}, {}) has a vertex outside its bounds", tile.X, tile.Z));
			}
			for (size_t index = 0; index + 2 < tile.DetailVertices.size(); index += 3)
			{
				if (!inside(glm::vec3(tile.DetailVertices[index], tile.DetailVertices[index + 1], tile.DetailVertices[index + 2])))
					return Fail(outError, fmt::format("tile ({}, {}) has a detail vertex outside its bounds", tile.X, tile.Z));
			}
			return true;
		}

		void WriteSettings(BinaryWriter& writer, const NavMeshBuildSettings& settings)
		{
			writer.Write(settings.AgentRadius);
			writer.Write(settings.AgentHeight);
			writer.Write(settings.MaxClimb);
			writer.Write(settings.MaxSlope);
			writer.Write(settings.CellSize);
			writer.Write(settings.CellHeight);
			writer.Write(settings.TileSize);
			writer.Write(settings.MinRegionArea);
			writer.Write(settings.DetailSampleDistance);
			writer.Write(settings.DetailMaxError);
			writer.Write(settings.IncludeLayers);
		}

		NavMeshBuildSettings ReadSettings(BinaryReader& reader)
		{
			NavMeshBuildSettings settings;
			settings.AgentRadius = reader.Read<float>();
			settings.AgentHeight = reader.Read<float>();
			settings.MaxClimb = reader.Read<float>();
			settings.MaxSlope = reader.Read<float>();
			settings.CellSize = reader.Read<float>();
			settings.CellHeight = reader.Read<float>();
			settings.TileSize = reader.Read<float>();
			settings.MinRegionArea = reader.Read<float>();
			settings.DetailSampleDistance = reader.Read<float>();
			settings.DetailMaxError = reader.Read<float>();
			settings.IncludeLayers = reader.Read<uint32_t>();
			return settings;
		}

		template<typename T>
		bool ReadValues(BinaryReader& reader, std::vector<T>& outValues, uint64_t count)
		{
			if (count > reader.GetRemaining() / sizeof(T))
				return false;
			outValues.resize(static_cast<size_t>(count));
			return reader.ReadBytes(outValues.data(), outValues.size() * sizeof(T));
		}

		template<typename T>
		void WriteValues(BinaryWriter& writer, const std::vector<T>& values)
		{
			writer.WriteBytes(values.data(), values.size() * sizeof(T));
		}

		// The bytes of a NavBakedDoor in the file: its ID, eight coordinates, two heights and what was under it.
		constexpr size_t c_BakedDoorBytes = sizeof(uint64_t) + 10 * sizeof(float) + sizeof(uint8_t);

		bool ReadDoors(BinaryReader& reader, std::vector<NavBakedDoor>& outDoors, std::string* outError)
		{
			const uint32_t count = reader.Read<uint32_t>();
			if (!reader.IsValid() || count > reader.GetRemaining() / c_BakedDoorBytes)
				return Fail(outError, "the doors are truncated");
			const auto isInWorld = [](float value) { return std::isfinite(value) && std::abs(value) <= 2.0f * NavMeshAsset::c_MaxWorldExtent; };
			outDoors.reserve(count);
			for (uint32_t index = 0; index < count; index++)
			{
				NavBakedDoor& door = outDoors.emplace_back();
				door.ID = UUID(reader.Read<uint64_t>());
				bool valid = true;
				for (glm::vec2& corner : door.Outline)
				{
					corner.x = reader.Read<float>();
					corner.y = reader.Read<float>();
					valid = valid && isInWorld(corner.x) && isInWorld(corner.y);
				}
				door.MinHeight = reader.Read<float>();
				door.MaxHeight = reader.Read<float>();
				const uint8_t ground = reader.Read<uint8_t>();
				door.Ground = static_cast<NavDoorGround>(ground);
				if (!valid || !isInWorld(door.MinHeight) || !isInWorld(door.MaxHeight) || door.MinHeight > door.MaxHeight || ground > static_cast<uint8_t>(NavDoorGround::None))
					return Fail(outError, fmt::format("door {} is out of range", index));
				// Ascending, so that no door is described twice.
				if (!door.ID.IsValid() || (index > 0 && !(outDoors[index - 1].ID < door.ID)))
					return Fail(outError, "the doors' ids are invalid");
			}
			return true;
		}

	}

	NavMeshBuildSettings NavMeshBuildSettings::Sanitized() const
	{
		const NavMeshBuildSettings defaults;
		NavMeshBuildSettings result;
		result.AgentRadius = ClampOr(AgentRadius, 0.05f, 5.0f, defaults.AgentRadius);
		result.AgentHeight = ClampOr(AgentHeight, 0.1f, 10.0f, defaults.AgentHeight);
		result.MaxClimb = ClampOr(MaxClimb, 0.0f, 5.0f, defaults.MaxClimb);
		result.MaxSlope = ClampOr(MaxSlope, 0.0f, 89.0f, defaults.MaxSlope);
		result.CellSize = ClampOr(CellSize, 0.02f, 1.0f, defaults.CellSize);
		result.CellHeight = ClampOr(CellHeight, 0.01f, 1.0f, defaults.CellHeight);
		result.TileSize = ClampOr(TileSize, 4.0f, 256.0f, defaults.TileSize);
		result.MinRegionArea = ClampOr(MinRegionArea, 0.0f, 100.0f, defaults.MinRegionArea);
		result.DetailSampleDistance = ClampOr(DetailSampleDistance, 0.0f, 16.0f, defaults.DetailSampleDistance);
		result.DetailMaxError = ClampOr(DetailMaxError, 0.0f, 16.0f, defaults.DetailMaxError);
		result.IncludeLayers = IncludeLayers;
		return result;
	}

	int32_t NavMeshBuildSettings::GetTileCells() const
	{
		const NavMeshBuildSettings settings = Sanitized();
		return std::clamp(static_cast<int32_t>(std::lround(settings.TileSize / settings.CellSize)), 8, 1024);
	}

	float NavMeshBuildSettings::GetTileWorldSize() const
	{
		return static_cast<float>(GetTileCells()) * Sanitized().CellSize;
	}

	uint64_t NavTileData::GetMemoryUsage() const
	{
		return sizeof(NavTileData) + Vertices.size() * sizeof(uint16_t) + Polygons.size() * sizeof(uint16_t) + PolygonFlags.size() * sizeof(uint16_t) +
			PolygonAreas.size() + DetailMeshes.size() * sizeof(uint32_t) + DetailVertices.size() * sizeof(float) + DetailTriangles.size() +
			Doors.size() * sizeof(UUID) + PolygonDoors.size() + DetourData.size();
	}

	bool ValidateNavTile(const NavTileData& tile, std::string* outError)
	{
		constexpr uint32_t nvp = c_NavMaxVertsPerPolygon;
		if (tile.X < -NavMeshAsset::c_MaxTileCoordinate || tile.X > NavMeshAsset::c_MaxTileCoordinate || tile.Z < -NavMeshAsset::c_MaxTileCoordinate ||
			tile.Z > NavMeshAsset::c_MaxTileCoordinate)
			return Fail(outError, fmt::format("tile ({}, {}) is beyond the grid's range", tile.X, tile.Z));
		if (!IsFinite(tile.BoundsMin) || !IsFinite(tile.BoundsMax) || glm::any(glm::greaterThan(tile.BoundsMin, tile.BoundsMax)))
			return Fail(outError, fmt::format("tile ({}, {}) has invalid bounds", tile.X, tile.Z));
		if (tile.Vertices.size() % 3 != 0 || tile.GetVertexCount() > c_MaxVerticesPerTile)
			return Fail(outError, fmt::format("tile ({}, {}) has an invalid vertex count", tile.X, tile.Z));
		const uint32_t polygonCount = tile.GetPolygonCount();
		const uint32_t vertexCount = tile.GetVertexCount();
		if (polygonCount == 0 || polygonCount > c_MaxPolygonsPerTile || tile.Polygons.size() != size_t(polygonCount) * 2 * nvp ||
			tile.PolygonFlags.size() != polygonCount || tile.DetailMeshes.size() != size_t(polygonCount) * 4)
			return Fail(outError, fmt::format("tile ({}, {}) has an invalid polygon count", tile.X, tile.Z));
		if (tile.DetailVertices.size() % 3 != 0 || tile.DetailVertices.size() / 3 > c_MaxDetailVerticesPerTile || tile.DetailTriangles.size() % 4 != 0 ||
			tile.DetailTriangles.size() / 4 > c_MaxDetailTrianglesPerTile)
			return Fail(outError, fmt::format("tile ({}, {}) has an invalid detail mesh size", tile.X, tile.Z));
		for (float value : tile.DetailVertices)
		{
			if (!std::isfinite(value))
				return Fail(outError, fmt::format("tile ({}, {}) has a non-finite detail vertex", tile.X, tile.Z));
		}

		if (tile.Doors.size() > c_NavMaxDoorsPerTile || tile.PolygonDoors.size() != (tile.Doors.empty() ? 0 : polygonCount))
			return Fail(outError, fmt::format("tile ({}, {}) has an invalid door count", tile.X, tile.Z));
		for (size_t index = 0; index < tile.Doors.size(); index++)
		{
			// Ascending, so that no door is listed twice.
			if (!tile.Doors[index].IsValid() || (index > 0 && !(tile.Doors[index - 1] < tile.Doors[index])))
				return Fail(outError, fmt::format("tile ({}, {}) has invalid door ids", tile.X, tile.Z));
		}

		const uint64_t detailVertexCount = tile.DetailVertices.size() / 3;
		const uint64_t detailTriangleCount = tile.DetailTriangles.size() / 4;
		for (uint32_t polygon = 0; polygon < polygonCount; polygon++)
		{
			const uint16_t* data = &tile.Polygons[size_t(polygon) * 2 * nvp];
			uint32_t corners = 0;
			for (uint32_t corner = 0; corner < nvp; corner++)
			{
				if (data[corner] == c_NavNullIndex)
					break;
				if (data[corner] >= vertexCount)
					return Fail(outError, fmt::format("polygon {} of tile ({}, {}) names vertex {} of {}", polygon, tile.X, tile.Z, data[corner], vertexCount));
				corners++;
			}
			if (corners < 3)
				return Fail(outError, fmt::format("polygon {} of tile ({}, {}) has {} corners", polygon, tile.X, tile.Z, corners));
			for (uint32_t corner = corners; corner < nvp; corner++)
			{
				if (data[corner] != c_NavNullIndex)
					return Fail(outError, fmt::format("polygon {} of tile ({}, {}) has a corner after its last", polygon, tile.X, tile.Z));
			}
			for (uint32_t edge = 0; edge < corners; edge++)
			{
				const uint16_t neighbour = data[nvp + edge];
				if (neighbour & 0x8000)
				{
					// A tile border (0xF) or a portal to the neighbouring tile in one of four directions.
					const uint16_t direction = neighbour & 0xF;
					if (direction != 0xF && direction > 3)
						return Fail(outError, fmt::format("polygon {} of tile ({}, {}) has an invalid portal", polygon, tile.X, tile.Z));
				}
				else if (neighbour >= polygonCount)
				{
					return Fail(outError, fmt::format("polygon {} of tile ({}, {}) names neighbour {} of {}", polygon, tile.X, tile.Z, neighbour, polygonCount));
				}
			}
			if (tile.PolygonAreas[polygon] >= DT_MAX_AREAS)
				return Fail(outError, fmt::format("polygon {} of tile ({}, {}) has area {}", polygon, tile.X, tile.Z, tile.PolygonAreas[polygon]));
			if (tile.PolygonFlags[polygon] & c_NavDoorShutFlag)
				return Fail(outError, fmt::format("polygon {} of tile ({}, {}) has a reserved flag", polygon, tile.X, tile.Z));
			if (!tile.PolygonDoors.empty() && tile.PolygonDoors[polygon] > tile.Doors.size())
				return Fail(outError, fmt::format("polygon {} of tile ({}, {}) names door {} of {}", polygon, tile.X, tile.Z, tile.PolygonDoors[polygon],
					tile.Doors.size()));

			const uint32_t* detail = &tile.DetailMeshes[size_t(polygon) * 4];
			const uint64_t firstVertex = detail[0];
			const uint64_t vertices = detail[1];
			const uint64_t firstTriangle = detail[2];
			const uint64_t triangles = detail[3];
			// A detail mesh's vertices start with the polygon's corners (Detour keeps the others, and the triangle count, in bytes),
			// and its triangles index its own vertices.
			if (firstVertex + vertices > detailVertexCount || firstTriangle + triangles > detailTriangleCount || vertices < corners || vertices - corners > 255 ||
				triangles > 255 || triangles == 0)
				return Fail(outError, fmt::format("polygon {} of tile ({}, {}) has a detail mesh outside its arrays", polygon, tile.X, tile.Z));
			// A triangle's fourth byte flags which of its three edges lie on the polygon's boundary (DT_DETAIL_EDGE_BOUNDARY, two
			// bits per edge). Detour's closest point off a polygon walks only boundary edges and dereferences what it found, so
			// a polygon whose triangles flag none of them would crash it.
			constexpr uint8_t c_BoundaryEdgeBits = DT_DETAIL_EDGE_BOUNDARY | (DT_DETAIL_EDGE_BOUNDARY << 2) | (DT_DETAIL_EDGE_BOUNDARY << 4);
			bool hasBoundary = false;
			for (uint64_t triangle = firstTriangle; triangle < firstTriangle + triangles; triangle++)
			{
				for (uint32_t corner = 0; corner < 3; corner++)
				{
					if (tile.DetailTriangles[size_t(triangle) * 4 + corner] >= vertices)
						return Fail(outError, fmt::format("polygon {} of tile ({}, {}) has a detail triangle out of range", polygon, tile.X, tile.Z));
				}
				const uint8_t edgeFlags = tile.DetailTriangles[size_t(triangle) * 4 + 3];
				if ((edgeFlags & ~c_BoundaryEdgeBits) != 0)
					return Fail(outError, fmt::format("polygon {} of tile ({}, {}) has invalid detail edge flags", polygon, tile.X, tile.Z));
				hasBoundary = hasBoundary || edgeFlags != 0;
			}
			if (!hasBoundary)
				return Fail(outError, fmt::format("polygon {} of tile ({}, {}) has a detail mesh without boundary edges", polygon, tile.X, tile.Z));
		}
		return true;
	}

	bool CreateNavTileDetourData(NavTileData& tile, const NavMeshBuildSettings& buildSettings)
	{
		const NavMeshBuildSettings settings = buildSettings.Sanitized();
		dtNavMeshCreateParams params = {};
		params.verts = tile.Vertices.data();
		params.vertCount = static_cast<int>(tile.GetVertexCount());
		params.polys = tile.Polygons.data();
		params.polyAreas = tile.PolygonAreas.data();
		params.polyFlags = tile.PolygonFlags.data();
		params.polyCount = static_cast<int>(tile.GetPolygonCount());
		params.nvp = static_cast<int>(c_NavMaxVertsPerPolygon);
		params.detailMeshes = tile.DetailMeshes.data();
		params.detailVerts = tile.DetailVertices.data();
		params.detailVertsCount = static_cast<int>(tile.DetailVertices.size() / 3);
		params.detailTris = tile.DetailTriangles.data();
		params.detailTriCount = static_cast<int>(tile.DetailTriangles.size() / 4);
		params.walkableHeight = settings.AgentHeight;
		params.walkableRadius = settings.AgentRadius;
		params.walkableClimb = settings.MaxClimb;
		params.tileX = tile.X;
		params.tileY = tile.Z;
		params.tileLayer = 0;
		params.bmin[0] = tile.BoundsMin.x;
		params.bmin[1] = tile.BoundsMin.y;
		params.bmin[2] = tile.BoundsMin.z;
		params.bmax[0] = tile.BoundsMax.x;
		params.bmax[1] = tile.BoundsMax.y;
		params.bmax[2] = tile.BoundsMax.z;
		params.cs = settings.CellSize;
		params.ch = settings.CellHeight;
		params.buildBvTree = true;

		unsigned char* data = nullptr;
		int size = 0;
		if (!dtCreateNavMeshData(&params, &data, &size) || !data || size <= 0)
		{
			dtFree(data);
			tile.DetourData.clear();
			return false;
		}
		tile.DetourData.assign(data, data + size);
		dtFree(data);
		return true;
	}

	AssetMemoryUsage NavMeshAsset::GetMemoryUsage() const
	{
		AssetMemoryUsage usage;
		usage.Cpu = sizeof(NavMeshAsset) + Doors.size() * sizeof(NavBakedDoor);
		for (const Ref<const NavTileData>& tile : Tiles)
			usage.Cpu += tile ? tile->GetMemoryUsage() : 0;
		return usage;
	}

	uint32_t NavMeshAsset::GetPolygonCount() const
	{
		uint32_t count = 0;
		for (const Ref<const NavTileData>& tile : Tiles)
			count += tile ? tile->GetPolygonCount() : 0;
		return count;
	}

	uint32_t NavMeshAsset::CountDoorPolygons(UUID door) const
	{
		uint32_t count = 0;
		for (const Ref<const NavTileData>& tile : Tiles)
		{
			if (!tile)
				continue;
			const auto it = std::lower_bound(tile->Doors.begin(), tile->Doors.end(), door);
			if (it == tile->Doors.end() || *it != door)
				continue;
			const uint8_t index = static_cast<uint8_t>(it - tile->Doors.begin() + 1);
			count += static_cast<uint32_t>(std::count(tile->PolygonDoors.begin(), tile->PolygonDoors.end(), index));
		}
		return count;
	}

	const NavBakedDoor* NavMeshAsset::FindDoor(UUID door) const
	{
		const auto it = std::lower_bound(Doors.begin(), Doors.end(), door, [](const NavBakedDoor& entry, UUID id) { return entry.ID < id; });
		return it != Doors.end() && it->ID == door ? &*it : nullptr;
	}

	std::vector<uint8_t> NavMeshAsset::Serialize() const
	{
		BinaryWriter writer;
		writer.Write(c_Magic);
		writer.Write(c_FormatVersion);
		writer.Write(static_cast<uint32_t>(DT_NAVMESH_VERSION)); // For information: the tiles are made again on load
		WriteSettings(writer, Settings);
		writer.Write(Origin.x);
		writer.Write(Origin.y);
		uint32_t tileCount = 0;
		for (const Ref<const NavTileData>& tile : Tiles)
			tileCount += tile ? 1 : 0;
		writer.Write(tileCount);
		for (const Ref<const NavTileData>& tile : Tiles)
		{
			if (!tile)
				continue;
			writer.Write(tile->X);
			writer.Write(tile->Z);
			writer.Write(tile->BoundsMin);
			writer.Write(tile->BoundsMax);
			writer.Write(tile->InputHash);
			writer.Write(tile->GetVertexCount());
			writer.Write(tile->GetPolygonCount());
			writer.Write(static_cast<uint32_t>(tile->DetailVertices.size() / 3));
			writer.Write(static_cast<uint32_t>(tile->DetailTriangles.size() / 4));
			WriteValues(writer, tile->Vertices);
			WriteValues(writer, tile->Polygons);
			WriteValues(writer, tile->PolygonFlags);
			WriteValues(writer, tile->PolygonAreas);
			WriteValues(writer, tile->DetailMeshes);
			WriteValues(writer, tile->DetailVertices);
			WriteValues(writer, tile->DetailTriangles);
			writer.Write(static_cast<uint32_t>(tile->Doors.size()));
			for (const UUID door : tile->Doors)
				writer.Write(static_cast<uint64_t>(door));
			WriteValues(writer, tile->PolygonDoors);
		}
		writer.Write(static_cast<uint32_t>(Doors.size()));
		for (const NavBakedDoor& door : Doors)
		{
			writer.Write(static_cast<uint64_t>(door.ID));
			for (const glm::vec2& corner : door.Outline)
			{
				writer.Write(corner.x);
				writer.Write(corner.y);
			}
			writer.Write(door.MinHeight);
			writer.Write(door.MaxHeight);
			writer.Write(static_cast<uint8_t>(door.Ground));
		}
		const uint32_t checksum = Hash::CRC32C(writer.GetData());
		writer.Write(checksum);
		return writer.TakeData();
	}

	Ref<NavMeshAsset> NavMeshAsset::Deserialize(std::span<const uint8_t> bytes, std::string* outError, const std::function<bool()>& isCancelled)
	{
		const auto fail = [outError](std::string message) -> Ref<NavMeshAsset>
		{
			if (outError)
				*outError = "Invalid navigation mesh: " + message;
			return nullptr;
		};

		if (bytes.size() < 3 * sizeof(uint32_t) + sizeof(uint32_t))
			return fail("the file is too short");
		BinaryReader reader(bytes.first(bytes.size() - sizeof(uint32_t)));
		if (reader.Read<uint32_t>() != c_Magic)
			return fail("not a navigation mesh (wrong magic)");
		const uint32_t version = reader.Read<uint32_t>();
		if (version < c_OldestFormatVersion || version > c_FormatVersion)
			return fail(fmt::format("format version {} is not supported (this engine reads versions {} to {})", version, c_OldestFormatVersion, c_FormatVersion));
		uint32_t storedChecksum = 0;
		std::memcpy(&storedChecksum, bytes.data() + bytes.size() - sizeof(uint32_t), sizeof(uint32_t));
		if (Hash::CRC32C(bytes.first(bytes.size() - sizeof(uint32_t))) != storedChecksum)
			return fail("the checksum does not match (the file is damaged)");

		reader.Read<uint32_t>(); // Detour's version the tiles were baked with: they are made again below
		Ref<NavMeshAsset> asset = CreateRef<NavMeshAsset>();
		asset->Settings = ReadSettings(reader);
		if (!reader.IsValid() || asset->Settings.Sanitized() != asset->Settings)
			return fail("the settings are out of range");
		asset->Origin.x = reader.Read<float>();
		asset->Origin.y = reader.Read<float>();
		if (!std::isfinite(asset->Origin.x) || !std::isfinite(asset->Origin.y) || std::abs(asset->Origin.x) > c_MaxWorldExtent ||
			std::abs(asset->Origin.y) > c_MaxWorldExtent)
			return fail("the grid's origin is not finite or beyond the world's extent");
		const uint32_t tileCount = reader.Read<uint32_t>();
		if (!reader.IsValid() || tileCount > c_MaxTiles)
			return fail("the tile count is out of range");

		std::set<std::pair<int32_t, int32_t>> coordinates;
		asset->Tiles.reserve(std::min<size_t>(tileCount, reader.GetRemaining() / 64));
		for (uint32_t index = 0; index < tileCount; index++)
		{
			if (isCancelled && isCancelled())
				return fail("the load was cancelled");
			Ref<NavTileData> tile = CreateRef<NavTileData>();
			tile->X = reader.Read<int32_t>();
			tile->Z = reader.Read<int32_t>();
			tile->BoundsMin = reader.Read<glm::vec3>();
			tile->BoundsMax = reader.Read<glm::vec3>();
			tile->InputHash = reader.Read<uint64_t>();
			const uint32_t vertexCount = reader.Read<uint32_t>();
			const uint32_t polygonCount = reader.Read<uint32_t>();
			const uint32_t detailVertexCount = reader.Read<uint32_t>();
			const uint32_t detailTriangleCount = reader.Read<uint32_t>();
			if (!reader.IsValid())
				return fail(fmt::format("tile {} is truncated", index));
			if (vertexCount > c_MaxVerticesPerTile || polygonCount > c_MaxPolygonsPerTile || detailVertexCount > c_MaxDetailVerticesPerTile ||
				detailTriangleCount > c_MaxDetailTrianglesPerTile)
				return fail(fmt::format("tile {} has counts beyond Detour's limits", index));
			const bool read = ReadValues(reader, tile->Vertices, uint64_t(vertexCount) * 3) &&
				ReadValues(reader, tile->Polygons, uint64_t(polygonCount) * 2 * c_NavMaxVertsPerPolygon) && ReadValues(reader, tile->PolygonFlags, polygonCount) &&
				ReadValues(reader, tile->PolygonAreas, polygonCount) && ReadValues(reader, tile->DetailMeshes, uint64_t(polygonCount) * 4) &&
				ReadValues(reader, tile->DetailVertices, uint64_t(detailVertexCount) * 3) && ReadValues(reader, tile->DetailTriangles, uint64_t(detailTriangleCount) * 4);
			if (!read)
				return fail(fmt::format("tile {} is truncated", index));
			if (version >= 2)
			{
				const uint32_t doorCount = reader.Read<uint32_t>();
				if (!reader.IsValid() || doorCount > c_NavMaxDoorsPerTile)
					return fail(fmt::format("tile {} is truncated or has too many doors", index));
				tile->Doors.reserve(doorCount);
				for (uint32_t door = 0; door < doorCount; door++)
					tile->Doors.push_back(UUID(reader.Read<uint64_t>()));
				if (!reader.IsValid() || (doorCount > 0 && !ReadValues(reader, tile->PolygonDoors, polygonCount)))
					return fail(fmt::format("tile {} is truncated", index));
			}
			std::string error;
			if (!ValidateNavTile(*tile, &error))
				return fail(error);
			if (!coordinates.emplace(tile->X, tile->Z).second)
				return fail(fmt::format("tile ({}, {}) appears twice", tile->X, tile->Z));
			if (!ValidateNavTilePlacement(*tile, asset->Settings, asset->Origin, &error))
				return fail(error);
			if (!CreateNavTileDetourData(*tile, asset->Settings))
				return fail(fmt::format("Detour refused tile ({}, {})", tile->X, tile->Z));
			asset->Tiles.push_back(std::move(tile));
		}
		if (version >= 2)
		{
			std::string error;
			if (!ReadDoors(reader, asset->Doors, &error))
				return fail(error);
			for (const Ref<const NavTileData>& tile : asset->Tiles)
			{
				for (const UUID door : tile->Doors)
				{
					if (!asset->FindDoor(door))
						return fail(fmt::format("tile ({}, {}) names a door the file does not describe", tile->X, tile->Z));
				}
			}
		}
		if (reader.GetRemaining() != 0)
			return fail("there are bytes after the last tile");
		std::sort(asset->Tiles.begin(), asset->Tiles.end(), [](const Ref<const NavTileData>& a, const Ref<const NavTileData>& b)
		{
			return std::make_pair(a->Z, a->X) < std::make_pair(b->Z, b->X);
		});
		return asset;
	}

}
