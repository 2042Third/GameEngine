#include "stpch.h"
#include "Strata/Navigation/NavMeshQuery.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/Log.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Scene/Scene.h"

#include <DetourAlloc.h>
#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>

namespace Strata
{

	namespace
	{

		constexpr int c_MaxPathPolygons = 1024;

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		// Polygons carry the flag 1 << area (NavMeshBuilder), so a mask of areas is a mask of flags.
		dtQueryFilter MakeFilter(uint32_t areaMask)
		{
			dtQueryFilter filter;
			filter.setIncludeFlags(static_cast<unsigned short>(areaMask & 0xFFFFu));
			filter.setExcludeFlags(0);
			return filter;
		}

		// Detour's random point functions take a plain function: the seeded generator of the query in progress (main thread).
		thread_local uint64_t t_RandomState = 0;

		float NextRandom()
		{
			// PCG32 (O'Neill, pcg-random.org; Apache 2.0 or MIT): the state advances by an LCG, the output is permuted.
			const uint64_t previous = t_RandomState;
			t_RandomState = previous * 6364136223846793005ull + 1442695040888963407ull;
			const uint32_t shifted = static_cast<uint32_t>(((previous >> 18u) ^ previous) >> 27u);
			const uint32_t rotation = static_cast<uint32_t>(previous >> 59u);
			const uint32_t value = (shifted >> rotation) | (shifted << ((32u - rotation) & 31u));
			// 24 bits, so that the float is exact and below 1.
			return static_cast<float>(value >> 8) * (1.0f / 16777216.0f);
		}

	}

	NavMeshQuery::NavMeshQuery() = default;

	NavMeshQuery::~NavMeshQuery()
	{
		dtFreeNavMeshQuery(m_Query);
		dtFreeNavMesh(m_NavMesh);
	}

	Scope<NavMeshQuery> NavMeshQuery::Create(const NavMeshAsset& navMesh, std::string* outError)
	{
		ST_PROFILE_FUNCTION();
		const auto fail = [outError](std::string message) -> Scope<NavMeshQuery>
		{
			if (outError)
				*outError = std::move(message);
			return nullptr;
		};

		Scope<NavMeshQuery> result = CreateScope<NavMeshQuery>();
		result->m_Settings = navMesh.Settings.Sanitized();
		result->m_Origin = navMesh.Origin;
		result->m_TileWorldSize = result->m_Settings.GetTileWorldSize();
		result->m_NavMesh = dtAllocNavMesh();
		result->m_Query = dtAllocNavMeshQuery();
		if (!result->m_NavMesh || !result->m_Query)
			return fail("out of memory for the navigation mesh");

		uint32_t maxPolygons = 1;
		for (const Ref<const NavTileData>& tile : navMesh.Tiles)
			maxPolygons = std::max(maxPolygons, tile->GetPolygonCount());
		dtNavMeshParams params {};
		params.orig[0] = navMesh.Origin.x;
		params.orig[1] = 0.0f;
		params.orig[2] = navMesh.Origin.y;
		params.tileWidth = result->m_TileWorldSize;
		params.tileHeight = result->m_TileWorldSize;
		params.maxTiles = std::max(1, static_cast<int>(navMesh.Tiles.size()));
		params.maxPolys = static_cast<int>(maxPolygons);
		if (dtStatusFailed(result->m_NavMesh->init(&params)))
			return fail("Detour could not make a navigation mesh of " + std::to_string(navMesh.Tiles.size()) + " tiles");

		for (const Ref<const NavTileData>& tile : navMesh.Tiles)
		{
			if (tile->DetourData.empty())
				continue;
			// Detour links neighbouring tiles by writing into the data, so each running mesh has its own copy, which it frees.
			const int size = static_cast<int>(tile->DetourData.size());
			unsigned char* data = static_cast<unsigned char*>(dtAlloc(tile->DetourData.size(), DT_ALLOC_PERM));
			if (!data)
				return fail("out of memory for the navigation mesh's tiles");
			std::memcpy(data, tile->DetourData.data(), tile->DetourData.size());
			if (dtStatusFailed(result->m_NavMesh->addTile(data, size, DT_TILE_FREE_DATA, 0, nullptr)))
			{
				dtFree(data);
				return fail("Detour refused tile (" + std::to_string(tile->X) + ", " + std::to_string(tile->Z) + ")");
			}
			result->m_TileCount++;
		}
		if (dtStatusFailed(result->m_Query->init(result->m_NavMesh, static_cast<int>(c_MaxSearchNodes))))
			return fail("out of memory for the navigation queries");
		return result;
	}

	NavPathStatus NavMeshQuery::FindPath(const glm::vec3& from, const glm::vec3& to, std::vector<glm::vec3>& outPoints, uint32_t areaMask) const
	{
		ST_PROFILE_FUNCTION();
		outPoints.clear();
		if (!IsFinite(from) || !IsFinite(to))
			return NavPathStatus::Invalid;

		const dtQueryFilter filter = MakeFilter(areaMask);
		dtPolyRef startRef = 0;
		dtPolyRef endRef = 0;
		glm::vec3 start(0.0f);
		glm::vec3 end(0.0f);
		m_Query->findNearestPoly(&from.x, &c_SearchHalfExtents.x, &filter, &startRef, &start.x);
		m_Query->findNearestPoly(&to.x, &c_SearchHalfExtents.x, &filter, &endRef, &end.x);
		if (!startRef || !endRef)
			return NavPathStatus::NoPath;

		std::array<dtPolyRef, c_MaxPathPolygons> polygons {};
		int polygonCount = 0;
		const dtStatus status = m_Query->findPath(startRef, endRef, &start.x, &end.x, &filter, polygons.data(), &polygonCount, c_MaxPathPolygons);
		if (dtStatusFailed(status) || polygonCount == 0)
			return NavPathStatus::NoPath;

		// A partial search ends at the polygon nearest the goal: the path goes to the point of it nearest the goal.
		const bool partial = dtStatusDetail(status, DT_PARTIAL_RESULT) || polygons[static_cast<size_t>(polygonCount - 1)] != endRef;
		if (partial)
			m_Query->closestPointOnPoly(polygons[static_cast<size_t>(polygonCount - 1)], &end.x, &end.x, nullptr);

		std::array<glm::vec3, INavigationQueries::c_MaxPathPoints> corners {};
		int cornerCount = 0;
		if (dtStatusFailed(m_Query->findStraightPath(&start.x, &end.x, polygons.data(), polygonCount, &corners[0].x, nullptr, nullptr, &cornerCount,
			static_cast<int>(corners.size()))))
			return NavPathStatus::NoPath;
		outPoints.assign(corners.begin(), corners.begin() + cornerCount);
		return partial ? NavPathStatus::Partial : NavPathStatus::Complete;
	}

	std::optional<glm::vec3> NavMeshQuery::FindClosestPoint(const glm::vec3& position, float maxDistance) const
	{
		if (!IsFinite(position) || !std::isfinite(maxDistance) || maxDistance < 0.0f)
			return std::nullopt;
		const dtQueryFilter filter = MakeFilter(~0u);
		const glm::vec3 halfExtents(maxDistance);
		dtPolyRef reference = 0;
		glm::vec3 point(0.0f);
		if (dtStatusFailed(m_Query->findNearestPoly(&position.x, &halfExtents.x, &filter, &reference, &point.x)) || !reference)
			return std::nullopt;
		if (glm::distance(point, position) > maxDistance)
			return std::nullopt;
		return point;
	}

	std::optional<NavRaycastHit> NavMeshQuery::Raycast(const glm::vec3& from, const glm::vec3& to) const
	{
		if (!IsFinite(from) || !IsFinite(to))
			return std::nullopt;
		const dtQueryFilter filter = MakeFilter(~0u);
		dtPolyRef startRef = 0;
		glm::vec3 start(0.0f);
		m_Query->findNearestPoly(&from.x, &c_SearchHalfExtents.x, &filter, &startRef, &start.x);
		if (!startRef)
			return NavRaycastHit { from, glm::vec3(0.0f), 0.0f };

		float t = 0.0f;
		glm::vec3 normal(0.0f);
		std::array<dtPolyRef, c_MaxPathPolygons> visited {};
		int visitedCount = 0;
		if (dtStatusFailed(m_Query->raycast(startRef, &start.x, &to.x, &filter, &t, &normal.x, visited.data(), &visitedCount, c_MaxPathPolygons)))
			return NavRaycastHit { start, glm::vec3(0.0f), 0.0f };
		if (t == FLT_MAX)
			return std::nullopt;

		NavRaycastHit hit;
		hit.Fraction = std::clamp(t, 0.0f, 1.0f);
		hit.Position = start + (to - start) * hit.Fraction;
		hit.Normal = normal;
		// The ray walks in the horizontal plane: the hit's height is the surface's under it.
		if (visitedCount > 0)
		{
			float height = hit.Position.y;
			if (dtStatusSucceed(m_Query->getPolyHeight(visited[static_cast<size_t>(visitedCount - 1)], &hit.Position.x, &height)))
				hit.Position.y = height;
		}
		return hit;
	}

	std::optional<glm::vec3> NavMeshQuery::GetRandomPoint(const glm::vec3& center, float radius, uint32_t seed) const
	{
		if (!IsFinite(center) || !std::isfinite(radius) || radius < 0.0f)
			return std::nullopt;
		const dtQueryFilter filter = MakeFilter(~0u);
		dtPolyRef startRef = 0;
		glm::vec3 start(0.0f);
		m_Query->findNearestPoly(&center.x, &c_SearchHalfExtents.x, &filter, &startRef, &start.x);
		if (!startRef)
			return std::nullopt;
		// PCG's seeding: the stream's first step from the seed.
		t_RandomState = 0;
		NextRandom();
		t_RandomState += seed;
		NextRandom();
		// Detour picks among the polygons the circle touches, which reach beyond it: points outside are drawn again, and after
		// c_RandomPointAttempts misses the center itself is the answer.
		constexpr int c_RandomPointAttempts = 32;
		for (int attempt = 0; attempt < c_RandomPointAttempts; attempt++)
		{
			dtPolyRef reference = 0;
			glm::vec3 point(0.0f);
			if (dtStatusFailed(m_Query->findRandomPointAroundCircle(startRef, &start.x, radius, &filter, &NextRandom, &reference, &point.x)) || !reference)
				return std::nullopt;
			if (glm::distance(glm::vec2(point.x, point.z), glm::vec2(center.x, center.z)) <= radius)
				return point;
		}
		return start;
	}

	bool NavMeshQuery::IsReadyAround(const glm::vec3& position, float radius) const
	{
		if (!IsFinite(position) || !std::isfinite(radius) || radius < 0.0f || m_TileWorldSize <= 0.0f)
			return false;
		// Tile coordinates, clamped beyond the largest a mesh has (so that a far point or a huge radius converts safely).
		const auto toTile = [this](double coordinate, float origin)
		{
			constexpr double limit = static_cast<double>(NavMeshAsset::c_MaxTileCoordinate) + 1.0;
			return static_cast<int32_t>(std::clamp(std::floor((coordinate - origin) / m_TileWorldSize), -limit, limit));
		};
		const int32_t minX = toTile(static_cast<double>(position.x) - radius, m_Origin.x);
		const int32_t maxX = toTile(static_cast<double>(position.x) + radius, m_Origin.x);
		const int32_t minZ = toTile(static_cast<double>(position.z) - radius, m_Origin.y);
		const int32_t maxZ = toTile(static_cast<double>(position.z) + radius, m_Origin.y);
		// Many cells (a huge radius): the mesh's tiles are fewer, test them instead.
		if (static_cast<int64_t>(maxX) - minX + 1 > 64 || static_cast<int64_t>(maxZ) - minZ + 1 > 64)
		{
			const dtNavMesh* navMesh = m_NavMesh;
			for (int index = 0; index < navMesh->getMaxTiles(); index++)
			{
				const dtMeshTile* tile = navMesh->getTile(index);
				if (tile && tile->header && tile->header->x >= minX && tile->header->x <= maxX && tile->header->y >= minZ && tile->header->y <= maxZ)
					return true;
			}
			return false;
		}
		const dtNavMesh* navMesh = m_NavMesh;
		for (int32_t z = minZ; z <= maxZ; z++)
		{
			for (int32_t x = minX; x <= maxX; x++)
			{
				if (navMesh->getTileAt(x, z, 0))
					return true;
			}
		}
		return false;
	}

	const NavMeshQuery* NavMeshQueryCache::Update(Scene& scene)
	{
		uint32_t surfaces = 0;
		const Entity surface = FindNavMeshSurface(scene, &surfaces);
		if (surfaces > 1 && !m_WarnedSurfaces)
		{
			ST_CORE_WARN("Navigation: the scene '{}' has {} active NavMesh Surfaces; only the one of entity {} is used", scene.GetName(), surfaces,
				surface.GetUUID().ToString());
			m_WarnedSurfaces = true;
		}

		const AssetHandle handle = surface ? surface.GetComponent<NavMeshSurfaceComponent>().NavMesh : AssetHandle::Null();
		if (handle != m_Handle)
		{
			m_Handle = handle;
			m_Query.reset();
			m_Built.reset();
		}
		AssetManagerBase* manager = scene.GetAssetManager();
		if (!m_Handle.IsValid() || !manager)
		{
			m_Query.reset();
			m_Built.reset();
			return nullptr;
		}

		// Keeps the mesh made while its asset loads again (evicted and requested anew), and makes it again once replaced.
		const Ref<NavMeshAsset> asset = manager->GetAsset<NavMeshAsset>(m_Handle);
		if (!asset || asset == m_Built.lock())
			return m_Query.get();
		if (asset == m_Failed.lock())
			return nullptr;

		std::string error;
		Scope<NavMeshQuery> query = NavMeshQuery::Create(*asset, &error);
		if (!query)
		{
			ST_CORE_ERROR("Navigation: the navigation mesh {} of scene '{}' cannot be used: {}", m_Handle.ToString(), scene.GetName(), error);
			m_Failed = asset;
			m_Query.reset();
			m_Built.reset();
			return nullptr;
		}
		m_Query = std::move(query);
		m_Built = asset;
		return m_Query.get();
	}

	void NavMeshQueryCache::Reset()
	{
		m_Query.reset();
		m_Handle = AssetHandle::Null();
		m_Built.reset();
		m_Failed.reset();
		m_WarnedSurfaces = false;
	}

}
