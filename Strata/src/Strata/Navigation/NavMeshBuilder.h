#pragma once

#include "Strata/Core/Base.h"
#include "Strata/Math/AABB.h"
#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Scene/StaticGeometry.h"

#include <cstdint>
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
	// `previous` whose input hash (the settings and the triangles that reach the tile) matches are kept, not rebuilt.
	//
	// Start returns at once; the owner polls IsDone on the main thread (or waits, in tools and tests) and then reads the
	// result. Destroying the bake while it runs is safe: the jobs hold its state.
	class NavMeshBake
	{
	public:
		// `bounds`: bake only within it (a surface's UseBounds box); not valid: the geometry's bounds.
		static Ref<NavMeshBake> Start(std::vector<StaticGeometryShape> shapes, const NavMeshBuildSettings& settings, const AABB& bounds,
			std::vector<Ref<const NavTileData>> previous = {});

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

	// Builds one tile synchronously (what the bake's jobs run; for tests). `triangles` are indices into geometry's triangles
	// that reach the tile. Returns null when the tile has no walkable polygon; warnings and errors go to outWarnings.
	Ref<NavTileData> BuildNavTile(const NavGeometry& geometry, std::span<const uint32_t> triangles, const NavMeshBuildSettings& settings, const glm::vec2& origin,
		int32_t tileX, int32_t tileZ, const AABB& bounds, std::vector<std::string>& outWarnings);

	// The input hash of a tile: the settings, its coordinates and the triangles that reach it, in order.
	uint64_t HashNavTileInput(const NavGeometry& geometry, std::span<const uint32_t> triangles, const NavMeshBuildSettings& settings, int32_t tileX, int32_t tileZ,
		const AABB& bounds);

}
