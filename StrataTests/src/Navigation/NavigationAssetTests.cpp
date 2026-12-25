#include <doctest/doctest.h>

#include "Navigation/NavigationTestUtils.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Hash.h"
#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Navigation/NavMeshQuery.h"
#include "TestHelpers.h"

#include <cstring>
#include <filesystem>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// A baked navigation mesh of two tiles: a floor across the boundary between tiles (0, 0) and (1, 0), and a pillar.
	Ref<NavMeshAsset> MakeNavMesh()
	{
		const NavMeshBakeResult result = BakeNavMeshNow({ MakeNavFloor({ 2.0f, 2.0f }, { 60.0f, 30.0f }), MakeNavBox({ 10.0f, 1.0f, 10.0f }, { 1.0f, 1.0f, 1.0f }) });
		REQUIRE(result.NavMesh);
		REQUIRE(result.NavMesh->Tiles.size() == 2);
		return result.NavMesh;
	}

	// Serializes a navigation mesh whose first tile `change` altered (with a valid checksum, so that only validation can catch it).
	std::vector<uint8_t> SerializeChanged(const NavMeshAsset& source, const std::function<void(NavTileData&)>& change)
	{
		NavMeshAsset copy;
		copy.Settings = source.Settings;
		copy.Origin = source.Origin;
		Ref<NavTileData> tile = CreateRef<NavTileData>(*source.Tiles[0]);
		change(*tile);
		copy.Tiles = { tile, source.Tiles[1] };
		return copy.Serialize();
	}

	// The same with a door in the doorway of the walled level: format version 2's part of a tile.
	std::vector<uint8_t> SerializeChangedDoors(const NavMeshAsset& source, const std::function<void(NavTileData&)>& change)
	{
		NavMeshAsset copy;
		copy.Settings = source.Settings;
		copy.Origin = source.Origin;
		copy.Tiles = source.Tiles;
		copy.Doors = source.Doors;
		for (Ref<const NavTileData>& tile : copy.Tiles)
		{
			if (tile->Doors.empty())
				continue;
			Ref<NavTileData> changed = CreateRef<NavTileData>(*tile);
			change(*changed);
			tile = changed;
			return copy.Serialize();
		}
		FAIL("no tile has a door");
		return {};
	}

	// The walled level's mesh with its list of doors changed.
	std::vector<uint8_t> SerializeChangedDoorList(const NavMeshAsset& source, const std::function<void(std::vector<NavBakedDoor>&)>& change)
	{
		NavMeshAsset copy;
		copy.Settings = source.Settings;
		copy.Origin = source.Origin;
		copy.Tiles = source.Tiles;
		copy.Doors = source.Doors;
		change(copy.Doors);
		return copy.Serialize();
	}

	// Rewrites the trailing checksum after a change to the bytes.
	void FixChecksum(std::vector<uint8_t>& bytes)
	{
		const uint32_t checksum = Hash::CRC32C(std::span<const uint8_t>(bytes.data(), bytes.size() - sizeof(uint32_t)));
		std::memcpy(bytes.data() + bytes.size() - sizeof(uint32_t), &checksum, sizeof(uint32_t));
	}

	std::string Reject(std::span<const uint8_t> bytes)
	{
		std::string error;
		const Ref<NavMeshAsset> loaded = NavMeshAsset::Deserialize(bytes, &error);
		CHECK_FALSE(loaded);
		return error;
	}

}

TEST_SUITE("Navigation.Asset")
{
	TEST_CASE("A navigation mesh survives its stored form, its Detour tiles made again")
	{
		const Ref<NavMeshAsset> navMesh = MakeNavMesh();
		const std::vector<uint8_t> bytes = navMesh->Serialize();
		std::string error;
		const Ref<NavMeshAsset> loaded = NavMeshAsset::Deserialize(bytes, &error);
		INFO(error);
		REQUIRE(loaded);
		CHECK(loaded->GetType() == AssetType::NavMesh);
		CHECK(loaded->Settings == navMesh->Settings);
		CHECK(loaded->Origin == navMesh->Origin);
		REQUIRE(loaded->Tiles.size() == navMesh->Tiles.size());
		for (size_t index = 0; index < navMesh->Tiles.size(); index++)
		{
			const NavTileData& a = *navMesh->Tiles[index];
			const NavTileData& b = *loaded->Tiles[index];
			CHECK(a.X == b.X);
			CHECK(a.Z == b.Z);
			CHECK(a.InputHash == b.InputHash);
			CHECK(a.Vertices == b.Vertices);
			CHECK(a.Polygons == b.Polygons);
			CHECK(a.PolygonFlags == b.PolygonFlags);
			CHECK(a.PolygonAreas == b.PolygonAreas);
			CHECK(a.DetailMeshes == b.DetailMeshes);
			CHECK(a.DetailVertices == b.DetailVertices);
			CHECK(a.DetailTriangles == b.DetailTriangles);
			CHECK(a.DetourData == b.DetourData);
		}
		CHECK(loaded->Serialize() == bytes);
		CHECK(loaded->GetPolygonCount() == navMesh->GetPolygonCount());
		CHECK(loaded->GetMemoryUsage().Cpu > bytes.size());

		// The registered loader reads it.
		const AssetLoadFunction* loader = AssetLoaderRegistry::Find(AssetType::NavMesh);
		REQUIRE(loader);
		AssetMetadata metadata;
		metadata.Type = AssetType::NavMesh;
		AssetLoadData data { std::span<const uint8_t>(bytes) };
		CHECK((*loader)(metadata, data, &error));
	}

	TEST_CASE("Doors survive the stored form; crafted ones are rejected with the reason")
	{
		const Ref<NavMeshAsset> navMesh = BakeNavDoorLevel();
		REQUIRE(navMesh->CountDoorPolygons(c_TestNavDoor) > 0);
		const std::vector<uint8_t> bytes = navMesh->Serialize();
		std::string error;
		const Ref<NavMeshAsset> loaded = NavMeshAsset::Deserialize(bytes, &error);
		INFO(error);
		REQUIRE(loaded);
		REQUIRE(loaded->Tiles.size() == navMesh->Tiles.size());
		for (size_t index = 0; index < navMesh->Tiles.size(); index++)
		{
			CHECK(loaded->Tiles[index]->Doors == navMesh->Tiles[index]->Doors);
			CHECK(loaded->Tiles[index]->PolygonDoors == navMesh->Tiles[index]->PolygonDoors);
		}
		CHECK(loaded->CountDoorPolygons(c_TestNavDoor) == navMesh->CountDoorPolygons(c_TestNavDoor));
		CHECK(loaded->CountDoorPolygons(UUID(1)) == 0);
		// Where the door stood: 1.2 m wide and 0.1 m thick, grown by the agent's radius.
		REQUIRE(loaded->Doors.size() == 1);
		CHECK(loaded->FindDoor(UUID(1)) == nullptr);
		const NavBakedDoor* door = loaded->FindDoor(c_TestNavDoor);
		REQUIRE(door);
		CHECK(door->Ground == NavDoorGround::Marked);
		CHECK(door->Outline == navMesh->Doors[0].Outline);
		CHECK(glm::distance(door->Outline[0], door->Outline[1]) == doctest::Approx(1.8f));
		CHECK(door->MinHeight < 0.0f);
		CHECK(door->MaxHeight == doctest::Approx(2.1f));
		CHECK(loaded->Serialize() == bytes);

		CHECK(Reject(SerializeChangedDoors(*navMesh, [](NavTileData& tile) { tile.PolygonDoors[0] = 2; })).find("names door 2 of 1") != std::string::npos);
		CHECK(Reject(SerializeChangedDoors(*navMesh, [](NavTileData& tile) { tile.Doors[0] = UUID::Null(); })).find("door ids") != std::string::npos);
		CHECK(Reject(SerializeChangedDoors(*navMesh, [](NavTileData& tile) { tile.Doors.push_back(tile.Doors[0]); })).find("door ids") != std::string::npos);
		CHECK(Reject(SerializeChangedDoors(*navMesh, [](NavTileData& tile)
		{
			for (uint32_t door = 0; door < c_NavMaxDoorsPerTile; door++)
				tile.Doors.push_back(UUID(uint64_t(c_TestNavDoor) + 1 + door));
		})).find("too many doors") != std::string::npos);
		// The flag a running mesh sets on a shut door's polygons would shut one no component opens.
		CHECK(Reject(SerializeChangedDoors(*navMesh, [](NavTileData& tile) { tile.PolygonFlags[0] |= c_NavDoorShutFlag; })).find("reserved flag") != std::string::npos);

		CHECK(Reject(SerializeChangedDoorList(*navMesh, [](std::vector<NavBakedDoor>& doors) { doors.clear(); })).find("does not describe") != std::string::npos);
		CHECK(Reject(SerializeChangedDoorList(*navMesh, [](std::vector<NavBakedDoor>& doors) { doors.push_back(doors[0]); })).find("doors' ids") != std::string::npos);
		CHECK(Reject(SerializeChangedDoorList(*navMesh, [](std::vector<NavBakedDoor>& doors)
		{
			doors.insert(doors.begin(), doors[0]);
			doors[0].ID = UUID::Null();
		})).find("doors' ids") != std::string::npos);
		for (const float value : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 1.0e22f })
		{
			CHECK(Reject(SerializeChangedDoorList(*navMesh, [value](std::vector<NavBakedDoor>& doors) { doors[0].Outline[2].y = value; })).find("door 0 is out of range") != std::string::npos);
			CHECK(Reject(SerializeChangedDoorList(*navMesh, [value](std::vector<NavBakedDoor>& doors) { doors[0].MaxHeight = value; })).find("door 0 is out of range") != std::string::npos);
		}
		CHECK(Reject(SerializeChangedDoorList(*navMesh, [](std::vector<NavBakedDoor>& doors) { doors[0].MinHeight = doors[0].MaxHeight + 1.0f; })).find("out of range") != std::string::npos);
		CHECK(Reject(SerializeChangedDoorList(*navMesh, [](std::vector<NavBakedDoor>& doors) { doors[0].Ground = static_cast<NavDoorGround>(200); })).find("out of range") != std::string::npos);
		// A count beyond what the file holds: before the one door's 49 bytes and the checksum.
		std::vector<uint8_t> counted = bytes;
		const uint32_t count = 0xFFFFFFF0u;
		std::memcpy(counted.data() + counted.size() - sizeof(uint32_t) - 49 - sizeof(count), &count, sizeof(count));
		FixChecksum(counted);
		CHECK(Reject(counted).find("doors are truncated") != std::string::npos);
	}

	TEST_CASE("Navigation meshes of format version 1, which knew no doors, still load")
	{
		// The feature project's navigation mesh as 0.10.0 baked it.
		const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(std::filesystem::path(STRATA_SOURCE_DIR) / "StrataTests/Editor/Fixtures/FeatureV1.stnavmesh");
		REQUIRE(bytes);
		uint32_t version = 0;
		std::memcpy(&version, bytes->data() + sizeof(uint32_t), sizeof(version));
		REQUIRE(version == 1);
		std::string error;
		const Ref<NavMeshAsset> loaded = NavMeshAsset::Deserialize(*bytes, &error);
		INFO(error);
		REQUIRE(loaded);
		REQUIRE_FALSE(loaded->Tiles.empty());
		CHECK(loaded->GetPolygonCount() > 0);
		for (const Ref<const NavTileData>& tile : loaded->Tiles)
		{
			CHECK(tile->Doors.empty());
			CHECK(tile->PolygonDoors.empty());
		}
		const Ref<NavMeshQuery> query = NavMeshQuery::Create(*loaded, &error);
		REQUIRE(query);
		std::vector<glm::vec3> points;
		CHECK(query->FindPath({ -7.0f, 0.0f, 7.0f }, { -4.0f, 0.0f, 4.0f }, points, ~0u) == NavPathStatus::Complete);
		// Saved again it is of the current version, with the same tiles.
		const std::vector<uint8_t> saved = loaded->Serialize();
		CHECK(loaded->Doors.empty());
		CHECK(saved.size() == bytes->size() + (loaded->Tiles.size() + 1) * sizeof(uint32_t));
		const Ref<NavMeshAsset> again = NavMeshAsset::Deserialize(saved, &error);
		REQUIRE(again);
		CHECK(again->Tiles[0]->DetourData == loaded->Tiles[0]->DetourData);
	}

	TEST_CASE("An empty navigation mesh round-trips")
	{
		NavMeshAsset empty;
		empty.Settings.AgentRadius = 0.5f;
		const std::vector<uint8_t> bytes = empty.Serialize();
		const Ref<NavMeshAsset> loaded = NavMeshAsset::Deserialize(bytes, nullptr);
		REQUIRE(loaded);
		CHECK(loaded->Tiles.empty());
		CHECK(loaded->Settings.AgentRadius == 0.5f);
	}

	TEST_CASE("Damaged and crafted navigation meshes are rejected with the reason")
	{
		const Ref<NavMeshAsset> navMesh = MakeNavMesh();
		std::vector<uint8_t> bytes = navMesh->Serialize();

		std::vector<uint8_t> flipped = bytes;
		flipped[flipped.size() / 2] ^= 0x40;
		CHECK(Reject(flipped).find("checksum") != std::string::npos);

		std::vector<uint8_t> magic = bytes;
		magic[0] = 'X';
		FixChecksum(magic);
		CHECK(Reject(magic).find("magic") != std::string::npos);

		std::vector<uint8_t> newer = bytes;
		const uint32_t version = NavMeshAsset::c_FormatVersion + 1;
		std::memcpy(newer.data() + 4, &version, sizeof(version));
		FixChecksum(newer);
		CHECK(Reject(newer).find("version") != std::string::npos);

		std::vector<uint8_t> trailing = bytes;
		trailing.insert(trailing.end() - 4, uint8_t(0));
		FixChecksum(trailing);
		CHECK(Reject(trailing).find("after the last tile") != std::string::npos);

		CHECK(Reject(std::span<const uint8_t>(bytes.data(), 6)).find("too short") != std::string::npos);

		// Indices out of range, counts beyond limits and settings out of range, each with a valid checksum.
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.Polygons[0] = static_cast<uint16_t>(tile.GetVertexCount()); })).find("names vertex") !=
			std::string::npos);
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.Polygons[c_NavMaxVertsPerPolygon] = 0x7FFF; })).find("neighbour") != std::string::npos);
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.Polygons[c_NavMaxVertsPerPolygon] = 0x8005; })).find("portal") != std::string::npos);
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.Polygons[1] = c_NavNullIndex; })).find("corners") != std::string::npos);
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.PolygonAreas[0] = 64; })).find("area") != std::string::npos);
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.DetailMeshes[0] = 0xFFFFFF; })).find("detail mesh") != std::string::npos);
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.DetailTriangles[0] = 255; })).find("detail triangle") != std::string::npos);
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.DetailVertices[1] = std::numeric_limits<float>::quiet_NaN(); })).find("non-finite") !=
			std::string::npos);
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.BoundsMax.x = tile.BoundsMin.x - 1.0f; })).find("bounds") != std::string::npos);
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.X = NavMeshAsset::c_MaxTileCoordinate + 1; })).find("range") != std::string::npos);
		// The first tile moved onto the second's cell, bounds and all (a tile off its cell is refused for that first).
		CHECK(Reject(SerializeChanged(*navMesh, [&navMesh](NavTileData& tile)
		{
			tile.X = navMesh->Tiles[1]->X;
			tile.BoundsMin.x = navMesh->Tiles[1]->BoundsMin.x;
			tile.BoundsMax.x = navMesh->Tiles[1]->BoundsMax.x;
		})).find("twice") != std::string::npos);
		// Where a tile lies and what its detail triangles flag reach Detour unchecked: a tile 1e22 m off its grid cell, a vertex
		// beyond its tile and a polygon whose detail triangles flag no boundary edge crashed queries before they were refused.
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.BoundsMin.x = -3.5e22f; })).find("grid cell") != std::string::npos);
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.BoundsMin.y = -2.0e6f; })).find("world's extent") != std::string::npos);
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.Vertices[0] = 0xF000; })).find("vertex outside") != std::string::npos);
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.DetailVertices[0] = 1.0e20f; })).find("detail vertex outside") != std::string::npos);
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile) { tile.DetailTriangles[3] |= 0x02; })).find("edge flags") != std::string::npos);
		CHECK(Reject(SerializeChanged(*navMesh, [](NavTileData& tile)
		{
			const uint32_t* detail = &tile.DetailMeshes[0];
			for (uint32_t triangle = detail[2]; triangle < detail[2] + detail[3]; triangle++)
				tile.DetailTriangles[size_t(triangle) * 4 + 3] = 0;
		})).find("without boundary edges") != std::string::npos);
		NavMeshAsset outOfRange;
		outOfRange.Settings.AgentRadius = 50.0f;
		CHECK(Reject(outOfRange.Serialize()).find("settings") != std::string::npos);

		// A vertex count beyond Detour's limit, written into the header of the first tile: after the file's header (magic,
		// versions, 11 settings, the origin, the tile count) and the tile's coordinates, bounds and hash.
		constexpr size_t vertexCountOffset = 3 * 4 + 11 * 4 + 2 * 4 + 4 + 2 * 4 + 6 * 4 + 8;
		std::vector<uint8_t> huge = bytes;
		const uint32_t vertexCount = 0x10000;
		std::memcpy(huge.data() + vertexCountOffset, &vertexCount, sizeof(vertexCount));
		FixChecksum(huge);
		CHECK(Reject(huge).find("limits") != std::string::npos);

		// A load given up stops between tiles.
		std::string error;
		CHECK_FALSE(NavMeshAsset::Deserialize(bytes, &error, []() { return true; }));
		CHECK(error.find("cancelled") != std::string::npos);
	}
}

TEST_SUITE("Navigation.Asset.Sweep")
{
	TEST_CASE("Truncated and flipped navigation meshes are rejected without a crash, and what is accepted can be queried")
	{
		// Two tiles, one of them with a door (what format version 2 added).
		const NavMeshBakeResult baked = BakeNavMeshNow({ MakeNavFloor({ 2.0f, 2.0f }, { 60.0f, 30.0f }), MakeNavBox({ 10.0f, 1.0f, 10.0f }, { 1.0f, 1.0f, 1.0f }) }, {}, AABB(), {},
			{ MakeNavDoor(c_TestNavDoor, { 20.0f, 1.0f, 15.0f }, { 1.0f, 1.0f, 0.1f }) });
		REQUIRE(baked.NavMesh);
		REQUIRE(baked.NavMesh->CountDoorPolygons(c_TestNavDoor) > 0);
		const std::vector<uint8_t> bytes = baked.NavMesh->Serialize();
		const std::vector<size_t> offsets = SelectSweepOffsets(bytes.size(), { { 0, 128 } }, 1024, 256);
		for (const size_t offset : offsets)
			CHECK_FALSE(NavMeshAsset::Deserialize(std::span<const uint8_t>(bytes.data(), offset), nullptr));
		// Every byte flipped by several masks (a two-tile mesh is small: a few seconds in Debug). Which bytes a bake writes
		// differs between compilers, so a sampled sweep that passed on one crashed on another: a float's exponent (a tile
		// 1e22 m away) and a detail triangle's edge flags (none on the boundary) each crashed Detour's queries.
		for (const uint8_t mask : { uint8_t(0xA5), uint8_t(0xFF), uint8_t(0x80), uint8_t(0x01) })
		{
			for (size_t offset = 0; offset < bytes.size(); offset++)
			{
				CAPTURE(mask);
				CAPTURE(offset);
				// A flipped byte with the checksum made valid again: validation alone must catch what matters, and never crash.
				std::vector<uint8_t> flipped = bytes;
				flipped[offset] ^= mask;
				if (offset + sizeof(uint32_t) < flipped.size())
					FixChecksum(flipped);
				// What the loader accepts goes to Detour: making the query and querying it must not crash either.
				const Ref<NavMeshAsset> accepted = NavMeshAsset::Deserialize(flipped, nullptr);
				if (!accepted)
					continue;
				const Ref<NavMeshQuery> query = NavMeshQuery::Create(*accepted, nullptr);
				if (!query)
					continue;
				for (size_t door = 0; door < query->GetDoors().size(); door++)
					query->SetDoor(door, true, 0.5f);
				std::vector<glm::vec3> points;
				query->FindPath({ 4.0f, 0.0f, 4.0f }, { 55.0f, 0.0f, 25.0f }, points, ~0u);
				query->FindClosestPoint({ 30.0f, 1.0f, 15.0f }, 5.0f);
				query->Raycast({ 4.0f, 0.0f, 4.0f }, { 55.0f, 0.0f, 25.0f });
				query->GetRandomPoint({ 30.0f, 0.0f, 15.0f }, 20.0f, static_cast<uint32_t>(offset));
			}
		}
	}
}
