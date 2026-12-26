#pragma once

#include "Strata/Asset/Asset.h"
#include "Strata/Core/Base.h"
#include "Strata/Core/UUID.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	// How a navigation mesh is baked: the agent it is made for and the voxel grid Recast works on. The defaults are the
	// character controller's (radius 0.3 m, height 1.8 m, step 0.35 m, slope 45 degrees), so that a baked surface fits the
	// characters that walk it.
	struct NavMeshBuildSettings
	{
		float AgentRadius = 0.3f;          // m: walls are kept this far from the walkable surface's edge
		float AgentHeight = 1.8f;          // m: the lowest overhang an agent passes under
		float MaxClimb = 0.35f;            // m: the highest step an agent walks up
		float MaxSlope = 45.0f;            // Degrees from the horizontal
		float CellSize = 0.15f;            // m: voxel width
		float CellHeight = 0.1f;           // m: voxel height
		float TileSize = 30.0f;            // m: side of a tile (200 cells of the default 0.15 m)
		float MinRegionArea = 1.0f;        // m^2: islands smaller than this are dropped
		float DetailSampleDistance = 1.0f; // m: height samples of the detail mesh (0: none, the polygons' own heights)
		float DetailMaxError = 0.1f;       // m: how far the detail mesh may leave the voxels' surface
		uint32_t IncludeLayers = 0xFFFFFFFFu; // Collision layers whose static geometry counts (bit i: layer i)

		bool operator==(const NavMeshBuildSettings&) const = default;

		// The settings clamped to their ranges (non-finite values become the defaults), as bakes use them.
		NavMeshBuildSettings Sanitized() const;
		// The tile's side in voxels (TileSize / CellSize, rounded, at least 8 and at most 1024).
		int32_t GetTileCells() const;
		// The tile's side in metres as baked: GetTileCells() * CellSize.
		float GetTileWorldSize() const;
	};

	// The most vertices of one navigation polygon (Detour's DT_VERTS_PER_POLYGON).
	constexpr uint32_t c_NavMaxVertsPerPolygon = 6;
	// Recast's "no index" in polygon data (RC_MESH_NULL_IDX).
	constexpr uint16_t c_NavNullIndex = 0xFFFF;
	// The most doors (NavDoor components) one tile marks: Recast tells areas apart by 6 bits, of which 0 means nothing and 63
	// walkable.
	constexpr uint32_t c_NavMaxDoorsPerTile = 62;
	// The polygon flag a running navigation mesh sets on the polygons of a shut door, which its queries exclude. Never stored:
	// a file whose polygons carry it is refused. The other flags are 1 << area.
	constexpr uint16_t c_NavDoorShutFlag = 0x8000;

	// One baked tile: Recast's polygon mesh and height-detail mesh of the tile's square, as plain arrays a loader can check
	// (rcPolyMesh, rcPolyMeshDetail). Immutable once made, shared between the asset, the edited scene and play copies.
	struct NavTileData
	{
		int32_t X = 0; // Tile coordinates on the surface's grid
		int32_t Z = 0;
		glm::vec3 BoundsMin = glm::vec3(0.0f); // The polygon mesh's bounds (its vertices are cells from BoundsMin)
		glm::vec3 BoundsMax = glm::vec3(0.0f);
		uint64_t InputHash = 0; // Of the settings and the geometry the tile was baked from

		std::vector<uint16_t> Vertices;     // 3 per vertex: x, y, z in cells from BoundsMin (CellSize, CellHeight)
		std::vector<uint16_t> Polygons;     // 2 * c_NavMaxVertsPerPolygon per polygon: vertex indices, then neighbour data
		std::vector<uint16_t> PolygonFlags; // 1 per polygon
		std::vector<uint8_t> PolygonAreas;  // 1 per polygon
		std::vector<uint32_t> DetailMeshes; // 4 per polygon: first vertex, vertex count, first triangle, triangle count
		std::vector<float> DetailVertices;  // 3 per detail vertex (world space)
		std::vector<uint8_t> DetailTriangles; // 4 per detail triangle: three vertex indices and edge flags
		std::vector<UUID> Doors;              // The doors (NavDoor entities) that have polygons here, in ascending order; all in NavMeshAsset::Doors
		std::vector<uint8_t> PolygonDoors;    // 1 per polygon when there are doors (else none): 0, or the door's index in Doors plus 1

		// Detour's tile data made from the arrays above (dtCreateNavMeshData), which every running navigation mesh copies
		// (Detour writes links into its tile data, so no two meshes may share it). Not stored: made by the bake and the loader.
		std::vector<uint8_t> DetourData;

		uint32_t GetVertexCount() const { return static_cast<uint32_t>(Vertices.size() / 3); }
		uint32_t GetPolygonCount() const { return static_cast<uint32_t>(PolygonAreas.size()); }
		uint64_t GetMemoryUsage() const;
	};

	// What a bake found under a door's box.
	enum class NavDoorGround : uint8_t
	{
		Marked = 0,  // Walkable ground, which is the door's
		Beside,      // The same, but walkable ground goes on past the box's end: agents pass beside the shut door
		TooMany,     // None marked: a tile has more doors than it holds (c_NavMaxDoorsPerTile)
		OtherHeight, // None: the ground is above or below the box
		Blocked,     // None: a static box stands where the door does
		None         // None: the doorway is too narrow for the agent, or it is not in one
	};

	// A door a bake looked at, and where it stood then: what tells a door that was moved or resized since.
	struct NavBakedDoor
	{
		UUID ID = UUID::Null();                  // Of its entity
		std::array<glm::vec2, 4> Outline {};     // XZ: the rectangle of its ground, corners in order (NavDoorFootprint)
		float MinHeight = 0.0f;                  // The heights at which ground is the door's
		float MaxHeight = 0.0f;
		NavDoorGround Ground = NavDoorGround::None;
	};

	// Makes the tile's Detour data from its arrays (which must be valid, see ValidateNavTile). False when Detour refuses them.
	bool CreateNavTileDetourData(NavTileData& tile, const NavMeshBuildSettings& settings);
	// Checks every count and index of the tile's arrays: what a loader must do before Detour reads them.
	bool ValidateNavTile(const NavTileData& tile, std::string* outError);

	// A baked navigation mesh (".stnavmesh"): the settings it was baked with and its tiles on a square grid. Derived data: a
	// bake makes it from the scene's static geometry, and NavMeshSurface components name it.
	//
	// The stored form is binary, little-endian: the magic "STNM", the format version, the settings, the grid, the tiles' arrays
	// and a CRC-32C of everything before it. The loader rejects a wrong magic or version, any count beyond the file or Detour's
	// limits, indices out of range, non-finite values, tiles off their grid cell or with vertices outside their bounds,
	// duplicate tiles, doors out of order or that a tile names and the list does not, and a checksum mismatch, and asks to be
	// cancelled between tiles. Version 1 knew no doors: it still loads.
	class NavMeshAsset : public Asset
	{
	public:
		static AssetType GetStaticType() { return AssetType::NavMesh; }
		AssetType GetType() const override { return GetStaticType(); }
		AssetMemoryUsage GetMemoryUsage() const override;

		static constexpr uint32_t c_Magic = 0x4D4E5453; // "STNM"
		static constexpr uint32_t c_FormatVersion = 2;
		static constexpr uint32_t c_OldestFormatVersion = 1;
		static constexpr uint32_t c_MaxTiles = 1u << 20;
		// Tile coordinates stay within this many tiles of the origin (a 20 km world of 4 m tiles fits).
		static constexpr int32_t c_MaxTileCoordinate = 1 << 14;
		// How far from the world's origin a navigation mesh reaches (m): the grid's origin, the tiles' heights and the doors stay
		// within it, so that Recast's and Detour's arithmetic on what a damaged file or a scene holds stays finite.
		static constexpr float c_MaxWorldExtent = 1.0e6f;

		NavMeshBuildSettings Settings;
		glm::vec2 Origin = glm::vec2(0.0f); // World XZ of tile (0, 0)'s corner
		std::vector<Ref<const NavTileData>> Tiles; // Sorted by (Z, X)
		std::vector<NavBakedDoor> Doors;    // Every door the bake looked at, in ascending ID order

		uint32_t GetPolygonCount() const;
		// The polygons the door's entity marks: 0 for one the bake did not know, or whose box touched no walkable surface.
		uint32_t CountDoorPolygons(UUID door) const;
		// Null for a door the bake did not know.
		const NavBakedDoor* FindDoor(UUID door) const;

		std::vector<uint8_t> Serialize() const;
		static Ref<NavMeshAsset> Deserialize(std::span<const uint8_t> bytes, std::string* outError, const std::function<bool()>& isCancelled = {});
	};

}
