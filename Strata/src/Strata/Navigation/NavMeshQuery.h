#pragma once

#include "Strata/Core/Base.h"
#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Scene/SceneServices.h"

#include <glm/glm.hpp>

#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class dtNavMesh;
class dtNavMeshQuery;

namespace Strata
{

	class AssetManagerBase;
	class Scene;

	// A navigation mesh ready to be queried: Detour's mesh made of a NavMesh asset's tiles (its own copy of their Detour data:
	// Detour links tiles by writing into it) and a query object of 2,048 nodes. What INavigationQueries answers, for running
	// scenes (NavigationSystem) and for the editor's edited scene alike. Not thread-safe: one thread at a time.
	class NavMeshQuery
	{
	public:
		NavMeshQuery();
		~NavMeshQuery();

		NavMeshQuery(const NavMeshQuery&) = delete;
		NavMeshQuery& operator=(const NavMeshQuery&) = delete;

		// Null (with the reason) when Detour refuses the asset's tiles or runs out of memory.
		static Ref<NavMeshQuery> Create(const NavMeshAsset& navMesh, std::string* outError);

		static constexpr uint32_t c_MaxSearchNodes = 2048;
		// The box around a point within which it snaps to the mesh: half extents (2 m across, 4 m up and down).
		static constexpr glm::vec3 c_SearchHalfExtents = glm::vec3(2.0f, 4.0f, 2.0f);

		// FindClosestPoint searches at most this far whatever distance it is given, and never beyond the mesh's bounds; a box
		// over more than c_MaxSearchCells cells of the tile grid searches the mesh's tiles one by one.
		static constexpr float c_MaxSearchReach = 1.0e6f;
		static constexpr float c_MaxSearchCells = 64.0f;

		// At most INavigationQueries::c_MaxPathPoints corners: a longer path is cut there and reported Partial.
		NavPathStatus FindPath(const glm::vec3& from, const glm::vec3& to, std::vector<glm::vec3>& outPoints, uint32_t areaMask) const;
		// The point of the mesh nearest `position` in straight-line distance, if it is within maxDistance.
		std::optional<glm::vec3> FindClosestPoint(const glm::vec3& position, float maxDistance) const;
		std::optional<NavRaycastHit> Raycast(const glm::vec3& from, const glm::vec3& to) const;
		std::optional<glm::vec3> GetRandomPoint(const glm::vec3& center, float radius, uint32_t seed) const;
		bool IsReadyAround(const glm::vec3& position, float radius) const;

		const NavMeshBuildSettings& GetSettings() const { return m_Settings; }
		uint32_t GetTileCount() const { return m_TileCount; }
		dtNavMesh* GetDetourNavMesh() const { return m_NavMesh; }
		// The query object the queries above use (the crowd's agents move their corridors with it). Main thread.
		dtNavMeshQuery* GetDetourQuery() const { return m_Query; }
	private:
		dtNavMesh* m_NavMesh = nullptr;
		dtNavMeshQuery* m_Query = nullptr;
		NavMeshBuildSettings m_Settings;
		glm::vec2 m_Origin = glm::vec2(0.0f);
		glm::vec3 m_BoundsMin = glm::vec3(std::numeric_limits<float>::max()); // Of the tiles added
		glm::vec3 m_BoundsMax = glm::vec3(std::numeric_limits<float>::lowest());
		float m_TileWorldSize = 0.0f;
		uint32_t m_TileCount = 0;
	};

	// The navigation mesh of a scene's surface (FindNavMeshSurface) ready to be queried, kept from call to call: made of the
	// surface's NavMesh asset once it has loaded (requested through the scene's asset manager, never blocking: once per fixed
	// step of the scene and whenever an asset object changed, not per query), and again when the asset is replaced (a bake).
	// What running scenes (NavigationSystem) and the editor's edited scene query. Main thread.
	class NavMeshQueryCache
	{
	public:
		// The scene's navigation mesh as of now: null while there is no surface, no asset or it has not loaded, or Detour
		// refused it (logged once per asset object).
		const NavMeshQuery* Update(Scene& scene);
		// The surface's asset as of the last Update.
		AssetHandle GetHandle() const { return m_Handle; }
		// The asset object the mesh was made of (null without a mesh).
		Ref<const NavMeshAsset> GetAsset() const { return m_Built.lock(); }
		// The mesh as of the last Update, shared: what was made on it (a crowd) keeps it alive until it is made anew.
		Ref<const NavMeshQuery> GetShared() const { return m_Query; }
		// Counts the meshes made: what was made for an older mesh (a crowd, polygon references) is made anew.
		uint64_t GetGeneration() const { return m_Generation; }
		void Reset();
	private:
		Ref<NavMeshQuery> m_Query;
		AssetHandle m_Handle = AssetHandle::Null();
		// When the asset was last requested: the manager, its content version and the scene's fixed step.
		const AssetManagerBase* m_Manager = nullptr;
		uint64_t m_ContentVersion = 0;
		uint64_t m_Step = 0;
		bool m_Resolved = false;
		std::weak_ptr<const NavMeshAsset> m_Built;  // The asset object m_Query was made of: a replaced one is made again
		std::weak_ptr<const NavMeshAsset> m_Failed; // An asset object Detour refused, reported once
		bool m_WarnedSurfaces = false;
		uint64_t m_Generation = 0;
	};

}
