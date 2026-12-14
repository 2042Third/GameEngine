#pragma once

#include "Strata/Core/Base.h"
#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Scene/SceneServices.h"

#include <glm/glm.hpp>

#include <optional>
#include <string>
#include <vector>

class dtNavMesh;
class dtNavMeshQuery;

namespace Strata
{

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
		static Scope<NavMeshQuery> Create(const NavMeshAsset& navMesh, std::string* outError);

		static constexpr uint32_t c_MaxSearchNodes = 2048;
		// The box around a point within which it snaps to the mesh: half extents (2 m across, 4 m up and down).
		static constexpr glm::vec3 c_SearchHalfExtents = glm::vec3(2.0f, 4.0f, 2.0f);

		NavPathStatus FindPath(const glm::vec3& from, const glm::vec3& to, std::vector<glm::vec3>& outPoints, uint32_t areaMask) const;
		std::optional<glm::vec3> FindClosestPoint(const glm::vec3& position, float maxDistance) const;
		std::optional<NavRaycastHit> Raycast(const glm::vec3& from, const glm::vec3& to) const;
		std::optional<glm::vec3> GetRandomPoint(const glm::vec3& center, float radius, uint32_t seed) const;
		bool IsReadyAround(const glm::vec3& position, float radius) const;

		const NavMeshBuildSettings& GetSettings() const { return m_Settings; }
		uint32_t GetTileCount() const { return m_TileCount; }
		dtNavMesh* GetDetourNavMesh() const { return m_NavMesh; }
	private:
		dtNavMesh* m_NavMesh = nullptr;
		dtNavMeshQuery* m_Query = nullptr;
		NavMeshBuildSettings m_Settings;
		glm::vec2 m_Origin = glm::vec2(0.0f);
		float m_TileWorldSize = 0.0f;
		uint32_t m_TileCount = 0;
	};

}
