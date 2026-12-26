#pragma once

#include "Strata/Core/UUID.h"
#include "Strata/Math/AABB.h"
#include "Strata/Navigation/NavMeshAsset.h"

#include <glm/glm.hpp>

#include <vector>

namespace Strata
{

	// A baked tile as lines and triangles to draw (the editor's Navigation overlay): its height-detail triangles, the edges
	// between its polygons and where its walkable space ends, in world space and raised a little above the surface they
	// cover (GetNavDebugLift), so that a depth-tested drawing is not hidden by the ground it was baked from.
	struct NavTileDebugGeometry
	{
		AABB Bounds;                      // The tile's polygon mesh
		std::vector<glm::vec3> Triangles; // 3 per triangle, without the doors'
		// The ground of the tile's doors (NavTileData::Doors), drawn as they are shut or open.
		struct Door
		{
			UUID ID = UUID::Null();
			std::vector<glm::vec3> Triangles;
		};
		std::vector<Door> Doors;
		std::vector<glm::vec3> Edges;     // 2 per line: edges between polygons, and edges on the tile's border (to the next tile)
		std::vector<glm::vec3> Borders;   // 2 per line: edges no agent crosses (walls, drops, the end of the baked area)
	};

	// How far the debug geometry floats above the surface: half a voxel's height and 5 cm (Recast's surface follows voxel
	// tops, within DetailMaxError of the geometry).
	float GetNavDebugLift(const NavMeshBuildSettings& settings);

	// The tile's debug geometry. Indices out of range (a tile that was never validated) are skipped, never read.
	NavTileDebugGeometry BuildNavTileDebugGeometry(const NavTileData& tile, const NavMeshBuildSettings& settings);

}
