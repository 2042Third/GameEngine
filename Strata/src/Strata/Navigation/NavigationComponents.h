#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/UUID.h"
#include "Strata/Math/AABB.h"
#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Scene/Entity.h"

#include <glm/glm.hpp>

#include <cstdint>

namespace Strata
{

	// The Navigation module's surface (registered by RegisterNavigationComponents): what the scene's navigation mesh is baked
	// for and from, and the baked NavMesh asset. One per scene: the active one of the lowest UUID counts.
	struct NavMeshSurfaceComponent
	{
		AssetHandle NavMesh = UUID::Null(); // The baked NavMesh asset (".stnavmesh"); the editor's first bake sets it
		float AgentRadius = 0.3f;           // m: walls are kept this far from the walkable surface's edge
		float AgentHeight = 1.8f;           // m: the lowest overhang an agent passes under
		float MaxClimb = 0.35f;             // m: the highest step an agent walks up (a character controller's StepHeight)
		float MaxSlope = 45.0f;             // Degrees (a character controller's MaxSlopeDegrees)
		float CellSize = 0.15f;             // m: voxel width
		float CellHeight = 0.1f;            // m: voxel height
		float TileSize = 30.0f;             // m: side of a tile (200 cells of the default 0.15 m)
		float MinRegionArea = 1.0f;         // m^2: walkable islands smaller than this are dropped (tabletops)
		float DetailSampleDistance = 1.0f;  // m: height samples of the detail mesh (stairs, ramps); 0: none
		float DetailMaxError = 0.1f;        // m: how far the detail mesh may leave the surface
		uint32_t IncludeLayers = 0xFFFFFFFFu; // Collision layers whose static colliders count
		bool UseBounds = false;             // Bake only inside BoundsSize around the entity (else all static geometry)
		glm::vec3 BoundsSize = glm::vec3(50.0f, 20.0f, 50.0f); // m: the box's size, along the world's axes

		// The bake settings the component describes.
		NavMeshBuildSettings GetBuildSettings() const;
		// The box a bake is limited to, around the entity's world position (not valid when UseBounds is off).
		AABB GetBakeBounds(const glm::vec3& position) const;
	};

	// The scene's surface: the active entity of the lowest UUID with a NavMeshSurface (an invalid entity when there is none).
	// `outSurfaces`, when given, receives how many active surfaces the scene has.
	Entity FindNavMeshSurface(Scene& scene, uint32_t* outSurfaces = nullptr);

	void RegisterNavigationComponents();

}
