#pragma once

#include "Editor/StreamingView.h"

#include <Strata/Core/Base.h>
#include <Strata/Core/UUID.h>
#include <Strata/Navigation/NavMeshDebugGeometry.h>
#include <Strata/Navigation/NavMeshQuery.h>
#include <Strata/Renderer/DebugDraw.h>
#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	class Scene;

	// What the last navigation.bake of a surface made (navigation.status, the Inspector's status line).
	struct NavMeshBakeReport
	{
		UUID Surface = UUID::Null();
		AssetHandle NavMesh = AssetHandle::Null();
		uint32_t Tiles = 0;
		uint32_t TilesBuilt = 0;  // Tiles Recast ran for
		uint32_t TilesReused = 0; // Tiles whose input had not changed
		uint32_t Polygons = 0;
		uint32_t Triangles = 0;   // Of the static geometry
		double Milliseconds = 0.0;
		std::vector<std::string> Warnings;
		std::chrono::steady_clock::time_point When;
	};

	// The editor's side of navigation (DeveloperGuide "Navigation"): the navigation mesh of the scene shown, ready for
	// navigation.findPath and navigation.closestPoint in edit mode as in play (NavMeshQueryCache: the surface's NavMesh
	// asset, made again when a bake replaces it), the Scene view's Navigation overlay, and what the last bake reported.
	// Owned by the EditorContext. Main thread.
	class EditorNavMesh
	{
	public:
		// The overlay draws the tiles whose square is within this distance of the camera (horizontally), nearest first, up to
		// c_MaxOverlayVertices vertices of triangles and lines.
		static constexpr float c_OverlayDistance = 150.0f;
		static constexpr size_t c_MaxOverlayVertices = 300000;

		// The scene's navigation mesh as of now (requesting its asset, never blocking): null while it has no surface or asset,
		// or the asset is loading.
		const NavMeshQuery* GetQuery(Scene& scene);

		// Appends the scene's navigation mesh to the debug shapes: its triangles filled (NavMeshFill), the edges between its
		// polygons (NavMeshEdge) and its borders (NavMeshBorder), depth-tested, and the ground of its doors as they are now
		// (NavDoorShut, NavDoorOpen). A tile's vertices are made once per asset
		// object (a bake makes them again), when the tile first comes within reach.
		void DrawOverlay(Scene& scene, const glm::vec3& camera, const ViewportDebugColors& colors, DebugDraw& debugDraw);
		// Whether a view draws the overlay: its Navigation setting asks for it, or it draws scene gizmos while the selection's
		// primary entity is a NavMesh Surface, a NavAgent or a NavDoor (as a selected collider's shape is drawn).
		static bool IsOverlayShown(bool navigationSetting, bool sceneGizmos, Entity primarySelection);
		// The tiles and triangles the last DrawOverlay drew, and the NavAgents' paths (while the scene plays: the way each
		// still has to go, as lines in NavAgentPath's color).
		uint32_t GetDrawnTileCount() const { return m_DrawnTiles; }
		uint32_t GetDrawnTriangleCount() const { return m_DrawnTriangles; }
		uint32_t GetDrawnPathCount() const { return m_DrawnPaths; }

		// The last bake's report, by the surface's entity (navigation.bake sets it).
		const NavMeshBakeReport* FindLastBake(UUID surface) const;
		void SetLastBake(NavMeshBakeReport report);
		// Whether a navigation.bake runs (one at a time): its surface while it does.
		bool IsBaking() const { return m_Baking.IsValid(); }
		UUID GetBakingSurface() const { return m_Baking; }
		void SetBaking(UUID surface) { m_Baking = surface; }

		// Forgets everything (the project closed or another one opened).
		void Reset();
	private:
		struct OverlayTile
		{
			glm::vec2 Min = glm::vec2(0.0f); // The tile's square, XZ
			glm::vec2 Max = glm::vec2(0.0f);
			std::optional<NavTileDebugGeometry> Geometry; // Made when first drawn
		};

		// How far above the walkable surface the agents' paths are drawn.
		static constexpr float c_PathLift = 0.05f;

		void DrawAgentPaths(Scene& scene, const glm::vec2& eye, const ViewportDebugColors& colors, DebugDraw& debugDraw);

		NavMeshQueryCache m_Query;
		std::weak_ptr<const NavMeshAsset> m_OverlayAsset;
		std::vector<OverlayTile> m_OverlayTiles;
		std::vector<std::pair<float, uint32_t>> m_InReach; // (distance, tile), reused from frame to frame
		uint32_t m_DrawnTiles = 0;
		uint32_t m_DrawnTriangles = 0;
		uint32_t m_DrawnPaths = 0;
		std::vector<glm::vec3> m_PathScratch; // Reused from frame to frame
		std::vector<NavMeshBakeReport> m_LastBakes;
		UUID m_Baking = UUID::Null();
	};

}
