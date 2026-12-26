#pragma once

#include "Strata/Core/Base.h"
#include "Strata/Core/UUID.h"
#include "Strata/Math/AABB.h"
#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Scene/StaticGeometry.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	// The static geometry of a bake as one world-space triangle soup (Recast's input), with the triangles of each tile listed:
	// a tile's job reads only its own. Immutable once made, so that the tile jobs share it.
	struct NavGeometry
	{
		std::vector<float> Vertices; // 3 per vertex
		std::vector<int> Triangles;  // 3 per triangle, counter-clockwise seen from outside
		AABB Bounds;

		uint32_t GetTriangleCount() const { return static_cast<uint32_t>(Triangles.size() / 3); }
	};

	// Triangulates the shapes on the layers `includeLayers` accepts: boxes as 12 triangles, spheres and capsules as 8 segments
	// by 6 rings, meshes as their triangles (mirrored ones turned back to face outward).
	Ref<NavGeometry> TriangulateStaticGeometry(std::span<const StaticGeometryShape> shapes, uint32_t includeLayers);

	// A door as a bake sees it (GatherNavDoors makes them from the scene's NavDoor components): the polygons its box stands on
	// are the door's, so that a running game can shut and open them.
	struct NavDoorShape
	{
		UUID ID = UUID::Null();                  // Of its entity: what the running scene finds the door's state by
		glm::mat4 World = glm::mat4(1.0f);       // The box's center and axes, shut
		glm::vec3 HalfExtents = glm::vec3(0.0f); // Along those axes (before World's scale)
	};

	// What a bake made.
	struct NavMeshBakeResult
	{
		Ref<NavMeshAsset> NavMesh;         // Every tile that has walkable polygons; null when the bake failed or was cancelled
		std::string Document;              // NavMesh serialized (NavMeshAsset::Serialize, made on the bake's job): its file's bytes
		std::vector<std::string> Warnings; // Recast's warnings and errors, collected per tile (navigation.bake reports them)
		std::string Error;                 // Why there is no navigation mesh
		uint32_t TilesBuilt = 0;           // Tiles Recast ran for
		uint32_t TilesReused = 0;          // Tiles whose input hash matched a previous tile, kept as they were
		uint32_t TriangleCount = 0;        // Triangles of the static geometry
		double Milliseconds = 0.0;         // From the start to the last tile and the document
	};

	// Bakes a navigation mesh from static geometry: one background job triangulates the shapes and lists each tile's
	// triangles, then builds the tiles in parallel (JobPriority::Background), each with its own Recast context, as
	// RecastDemo's Sample_TileMesh::buildTileMesh does. A tile is the same bytes whatever the number of workers. Tiles of
	// `previous` whose input hash (the settings, and the triangles and doors that reach the tile) matches are kept, not rebuilt.
	//
	// Start returns at once; the owner polls IsDone on the main thread (or waits, in tools and tests) and then reads the
	// result. Destroying the bake while it runs is safe: the jobs hold its state.
	class NavMeshBake
	{
	public:
		// `bounds`: bake only within it (a surface's UseBounds box); not valid: the geometry's bounds.
		static Ref<NavMeshBake> Start(std::vector<StaticGeometryShape> shapes, const NavMeshBuildSettings& settings, const AABB& bounds,
			std::vector<Ref<const NavTileData>> previous = {}, std::vector<NavDoorShape> doors = {});

		bool IsDone() const;
		// Blocks until the bake is done (tools and tests).
		void Wait() const;
		// Asks the jobs to stop; the result is then an error.
		void Cancel();
		// The result once IsDone(); empty before.
		const NavMeshBakeResult& GetResult() const;
	private:
		struct State;
		static void Run(State& state);

		Ref<State> m_State;
	};

	// What a door marks: the rectangle around its box seen from above and its height range, grown by what the bake's agent
	// needs. An agent's center may not come nearer than its radius to a shut door, as to a wall, and a door that hangs a step
	// above the floor still stands on it.
	struct NavDoorFootprint
	{
		UUID ID = UUID::Null();
		std::vector<glm::vec3> Outline; // The rectangle's corners in order; Y is 0
		AABB Bounds;                    // Of the outline, from the lowest to the highest marked height
	};
	// Nothing for a door whose box is not finite or has no size.
	std::optional<NavDoorFootprint> MakeNavDoorFootprint(const NavDoorShape& door, const NavMeshBuildSettings& settings);

	// The footprint as a navigation mesh keeps it, without what is under it.
	NavBakedDoor MakeNavBakedDoor(const NavDoorFootprint& footprint);

	// Builds one tile synchronously (what the bake's jobs run; for tests). `triangles` are indices into geometry's triangles
	// that reach the tile, `doors` the doors that do, in ascending ID order (of doors that overlap, the last marks the shared
	// ground). Returns null when the tile has no walkable polygon; warnings and errors go to outWarnings.
	Ref<NavTileData> BuildNavTile(const NavGeometry& geometry, std::span<const uint32_t> triangles, const NavMeshBuildSettings& settings, const glm::vec2& origin,
		int32_t tileX, int32_t tileZ, const AABB& bounds, std::vector<std::string>& outWarnings, std::span<const NavDoorFootprint> doors = {});

	// The input hash of a tile: the settings, its coordinates and the triangles and doors that reach it, in order.
	uint64_t HashNavTileInput(const NavGeometry& geometry, std::span<const uint32_t> triangles, const NavMeshBuildSettings& settings, int32_t tileX, int32_t tileZ,
		const AABB& bounds, std::span<const NavDoorFootprint> doors = {});

}
