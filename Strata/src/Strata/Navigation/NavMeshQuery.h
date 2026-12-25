#pragma once

#include "Strata/Core/Base.h"
#include "Strata/Core/UUID.h"
#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Scene/SceneServices.h"

#include <glm/glm.hpp>

#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class dtNavMesh;
class dtNavMeshQuery;

namespace Strata
{

	class AssetManagerBase;
	class Scene;

	// A door of a navigation mesh (a NavDoor entity whose ground a bake marked): its polygons, and whether they are shut now.
	struct NavMeshDoor
	{
		UUID ID = UUID::Null();
		std::vector<uint64_t> Polygons;       // Detour's polygon references
		glm::vec3 Center = glm::vec3(0.0f);   // The middle of its ground
		float WaitDistance = 0.0f;            // As the running scene's component has it (SetDoor)
		bool Shut = false;
	};

	// Where a way that leads through a shut door ends for now: in front of the first one.
	struct NavDoorStop
	{
		UUID Door = UUID::Null();
		uint64_t Polygon = 0;                 // Detour's reference of the polygon Point is on
		glm::vec3 Point = glm::vec3(0.0f);    // On the mesh, the door's WaitDistance (at least c_MinDoorGap) from its ground, or as far as there is room
	};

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
		// Paths to a shut door end at least this far (m) from its ground, so that agents do not touch it and need not creep up to
		// what their avoidance takes for a wall.
		static constexpr float c_MinDoorGap = 0.2f;
		static constexpr glm::vec3 c_SearchHalfExtents = glm::vec3(2.0f, 4.0f, 2.0f);

		// FindClosestPoint searches at most this far whatever distance it is given, and never beyond the mesh's bounds; a box
		// over more than c_MaxSearchCells cells of the tile grid searches the mesh's tiles one by one.
		static constexpr float c_MaxSearchReach = 1.0e6f;
		static constexpr float c_MaxSearchCells = 64.0f;

		// At most INavigationQueries::c_MaxPathPoints corners: a longer path is cut there and reported Partial. When only a shut
		// door is in the way, the path ends in front of it and outDoor names it (else null).
		NavPathStatus FindPath(const glm::vec3& from, const glm::vec3& to, std::vector<glm::vec3>& outPoints, uint32_t areaMask, UUID* outDoor = nullptr) const;
		// The first shut door on the shortest way that opening doors would make, when there is no way without: nothing when the
		// goal can be reached, or not even through doors, and when the search meets its limit (c_MaxSearchNodes) before it knows.
		std::optional<NavDoorStop> FindDoorInTheWay(const glm::vec3& from, const glm::vec3& to, uint32_t areaMask = ~0u) const;
		// The point of the mesh nearest `position` in straight-line distance, if it is within maxDistance.
		std::optional<glm::vec3> FindClosestPoint(const glm::vec3& position, float maxDistance) const;
		std::optional<NavRaycastHit> Raycast(const glm::vec3& from, const glm::vec3& to) const;
		std::optional<glm::vec3> GetRandomPoint(const glm::vec3& center, float radius, uint32_t seed) const;
		bool IsReadyAround(const glm::vec3& position, float radius) const;

		// The mesh's doors in ascending ID order, all open until SetDoor shuts them (NavMeshQueryCache, from the scene's
		// components). A shut door's polygons are no part of the mesh for the queries and for the crowd made on it.
		const std::vector<NavMeshDoor>& GetDoors() const { return m_Doors; }
		const NavMeshDoor* FindDoor(UUID door) const;
		void SetDoor(size_t index, bool shut, float waitDistance);
		// Counts the doors shut and opened: ways found at another revision may be wrong now.
		uint64_t GetDoorRevision() const { return m_DoorRevision; }

		const NavMeshBuildSettings& GetSettings() const { return m_Settings; }
		uint32_t GetTileCount() const { return m_TileCount; }
		dtNavMesh* GetDetourNavMesh() const { return m_NavMesh; }
		// The query object the queries above use (the crowd's agents move their corridors with it). Main thread.
		dtNavMeshQuery* GetDetourQuery() const { return m_Query; }
	private:
		void AddDoors(const NavTileData& tile, uint64_t firstPolygon);
		// FindDoorInTheWay between points on the mesh, after a search without the shut doors that ended with `status` (a
		// dtStatus) short of the goal.
		std::optional<NavDoorStop> FindDoorInTheWay(uint64_t startPolygon, const glm::vec3& start, uint64_t goalPolygon, const glm::vec3& goal, uint32_t areaMask,
			uint32_t status) const;
		NavDoorStop MakeStop(const NavMeshDoor& door, uint64_t polygon, uint32_t areaMask) const;

		dtNavMesh* m_NavMesh = nullptr;
		dtNavMeshQuery* m_Query = nullptr;
		NavMeshBuildSettings m_Settings;
		glm::vec2 m_Origin = glm::vec2(0.0f);
		glm::vec3 m_BoundsMin = glm::vec3(std::numeric_limits<float>::max()); // Of the tiles added
		glm::vec3 m_BoundsMax = glm::vec3(std::numeric_limits<float>::lowest());
		float m_TileWorldSize = 0.0f;
		uint32_t m_TileCount = 0;
		std::vector<NavMeshDoor> m_Doors;
		std::unordered_map<uint64_t, uint32_t> m_PolygonDoors; // Polygon reference to index in m_Doors
		uint32_t m_ShutDoors = 0;
		uint64_t m_DoorRevision = 0;
	};

	// The navigation mesh of a scene's surface (FindNavMeshSurface) ready to be queried, kept from call to call: made of the
	// surface's NavMesh asset once it has loaded (requested through the scene's asset manager, never blocking: once per fixed
	// step of the scene and whenever an asset object changed, not per query), and again when the asset is replaced (a bake).
	// Every Update shuts and opens the mesh's doors as the scene's NavDoor components are, so a query sees what was just set.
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
		const NavMeshQuery* Resolve(Scene& scene);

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
