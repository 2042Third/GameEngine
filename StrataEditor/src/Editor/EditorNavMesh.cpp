#include "Editor/EditorNavMesh.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Core/Profiling.h>
#include <Strata/Navigation/NavigationComponents.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneServices.h>

#include <algorithm>

namespace Strata
{

	const NavMeshQuery* EditorNavMesh::GetQuery(Scene& scene)
	{
		return m_Query.Update(scene);
	}

	bool EditorNavMesh::IsOverlayShown(bool navigationSetting, bool sceneGizmos, Entity primarySelection)
	{
		if (navigationSetting)
			return true;
		return sceneGizmos && primarySelection && (primarySelection.HasComponent<NavMeshSurfaceComponent>() || primarySelection.HasComponent<NavAgentComponent>()
			|| primarySelection.HasComponent<NavDoorComponent>());
	}

	void EditorNavMesh::DrawOverlay(Scene& scene, const glm::vec3& camera, const ViewportDebugColors& colors, DebugDraw& debugDraw)
	{
		ST_PROFILE_FUNCTION();
		m_DrawnTiles = 0;
		m_DrawnTriangles = 0;
		m_DrawnPaths = 0;
		const Entity surface = FindNavMeshSurface(scene);
		AssetManagerBase* manager = scene.GetAssetManager();
		const AssetHandle handle = surface ? surface.GetComponent<NavMeshSurfaceComponent>().NavMesh : AssetHandle::Null();
		const Ref<NavMeshAsset> asset = handle.IsValid() && manager ? manager->GetAsset<NavMeshAsset>(handle) : nullptr;
		if (!asset)
			return;
		if (asset != m_OverlayAsset.lock())
		{
			// Another asset, or a bake replaced it: the tiles' squares now, their vertices when they come within reach.
			m_OverlayAsset = asset;
			m_OverlayTiles.clear();
			m_OverlayTiles.reserve(asset->Tiles.size());
			for (const Ref<const NavTileData>& tile : asset->Tiles)
			{
				OverlayTile& overlay = m_OverlayTiles.emplace_back();
				overlay.Min = glm::vec2(tile->BoundsMin.x, tile->BoundsMin.z);
				overlay.Max = glm::vec2(tile->BoundsMax.x, tile->BoundsMax.z);
			}
		}

		const glm::vec2 eye(camera.x, camera.z);
		m_InReach.clear();
		for (uint32_t index = 0; index < m_OverlayTiles.size(); index++)
		{
			const OverlayTile& tile = m_OverlayTiles[index];
			const float distance = glm::length(glm::max(glm::max(tile.Min - eye, eye - tile.Max), glm::vec2(0.0f)));
			if (distance <= c_OverlayDistance)
				m_InReach.emplace_back(distance, index);
		}
		std::sort(m_InReach.begin(), m_InReach.end());

		const uint32_t fill = DebugDraw::PackColor(colors.NavMeshFill);
		const uint32_t edge = DebugDraw::PackColor(colors.NavMeshEdge);
		const uint32_t border = DebugDraw::PackColor(colors.NavMeshBorder);
		const uint32_t doorShut = DebugDraw::PackColor(colors.NavDoorShut);
		const uint32_t doorOpen = DebugDraw::PackColor(colors.NavDoorOpen);
		size_t vertices = 0;
		for (const auto& [distance, index] : m_InReach)
		{
			OverlayTile& tile = m_OverlayTiles[index];
			if (!tile.Geometry)
				tile.Geometry = BuildNavTileDebugGeometry(*asset->Tiles[index], asset->Settings);
			const NavTileDebugGeometry& geometry = *tile.Geometry;
			size_t tileVertices = geometry.Triangles.size() + geometry.Edges.size() + geometry.Borders.size();
			for (const NavTileDebugGeometry::Door& door : geometry.Doors)
				tileVertices += door.Triangles.size();
			if (vertices + tileVertices > c_MaxOverlayVertices)
				break;
			vertices += tileVertices;
			const auto fillTriangles = [&](const std::vector<glm::vec3>& triangles, uint32_t color)
			{
				for (size_t corner = 0; corner + 2 < triangles.size(); corner += 3)
					debugDraw.Triangle(triangles[corner], triangles[corner + 1], triangles[corner + 2], color);
				m_DrawnTriangles += static_cast<uint32_t>(triangles.size() / 3);
			};
			fillTriangles(geometry.Triangles, fill);
			for (const NavTileDebugGeometry::Door& door : geometry.Doors)
			{
				const NavDoorComponent* component = FindActiveNavDoor(scene, door.ID);
				fillTriangles(door.Triangles, component && !component->Open ? doorShut : doorOpen);
			}
			for (size_t end = 0; end + 1 < geometry.Edges.size(); end += 2)
				debugDraw.Line(geometry.Edges[end], geometry.Edges[end + 1], edge);
			for (size_t end = 0; end + 1 < geometry.Borders.size(); end += 2)
				debugDraw.Line(geometry.Borders[end], geometry.Borders[end + 1], border);
			m_DrawnTiles++;
		}
		DrawAgentPaths(scene, eye, colors, debugDraw);
	}

	void EditorNavMesh::DrawAgentPaths(Scene& scene, const glm::vec2& eye, const ViewportDebugColors& colors, DebugDraw& debugDraw)
	{
		m_DrawnPaths = 0;
		// Agents walk only while the scene plays (the Navigation system's service is there then).
		INavAgentControl* agents = scene.GetService<INavAgentControl>();
		if (!agents)
			return;
		const uint32_t color = DebugDraw::PackColor(colors.NavAgentPath);
		// Above the fill, which lies on the walkable surface.
		const glm::vec3 lift(0.0f, c_PathLift, 0.0f);
		for (const auto handle : scene.GetRegistry().view<NavAgentComponent>())
		{
			const Entity agent(handle, &scene);
			if (!agents->GetPath(agent, m_PathScratch) || m_PathScratch.size() < 2)
				continue;
			const glm::vec3& start = m_PathScratch.front();
			if (glm::length(glm::vec2(start.x, start.z) - eye) > c_OverlayDistance)
				continue;
			for (size_t corner = 0; corner + 1 < m_PathScratch.size(); corner++)
				debugDraw.Line(m_PathScratch[corner] + lift, m_PathScratch[corner + 1] + lift, color);
			m_DrawnPaths++;
		}
	}

	const NavMeshBakeReport* EditorNavMesh::FindLastBake(UUID surface) const
	{
		const auto it = std::find_if(m_LastBakes.begin(), m_LastBakes.end(), [surface](const NavMeshBakeReport& report) { return report.Surface == surface; });
		return it != m_LastBakes.end() ? &*it : nullptr;
	}

	void EditorNavMesh::SetLastBake(NavMeshBakeReport report)
	{
		const auto it = std::find_if(m_LastBakes.begin(), m_LastBakes.end(), [&report](const NavMeshBakeReport& last) { return last.Surface == report.Surface; });
		if (it != m_LastBakes.end())
			*it = std::move(report);
		else
			m_LastBakes.push_back(std::move(report));
	}

	void EditorNavMesh::Reset()
	{
		m_Query.Reset();
		m_OverlayAsset.reset();
		m_OverlayTiles.clear();
		m_InReach.clear();
		m_DrawnTiles = 0;
		m_DrawnTriangles = 0;
		m_DrawnPaths = 0;
		m_LastBakes.clear();
		m_Baking = UUID::Null();
	}

}
