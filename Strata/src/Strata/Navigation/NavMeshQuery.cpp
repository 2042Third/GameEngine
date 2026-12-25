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
#include <type_traits>

namespace Strata
{

	namespace
	{

		constexpr int c_MaxPathPolygons = 1024;

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		static_assert(std::is_same_v<dtPolyRef, uint64_t>, "NavMeshDoor and NavDoorStop hold Detour's polygon references");

		// Polygons carry the flag 1 << area (NavMeshBuilder), so a mask of areas is a mask of flags. Shut doors are left out,
		// except for the search that asks which of them are in the way.
		dtQueryFilter MakeFilter(uint32_t areaMask, bool throughDoors = false)
		{
			dtQueryFilter filter;
			filter.setIncludeFlags(static_cast<unsigned short>(areaMask & 0xFFFFu & ~static_cast<uint32_t>(c_NavDoorShutFlag)));
			filter.setExcludeFlags(throughDoors ? 0 : c_NavDoorShutFlag);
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

		// The point of the polygons a search box touches nearest a position, in straight-line distance (Detour's
		// queryPolygons hands it each batch of polygons it finds).
		class NearestPointQuery final : public dtPolyQuery
		{
		public:
			NearestPointQuery(const dtNavMeshQuery& query, const glm::vec3& position)
				: m_Query(query), m_Position(position)
			{
			}

			void process(const dtMeshTile*, dtPoly**, dtPolyRef* references, int count) override
			{
				for (int index = 0; index < count; index++)
				{
					glm::vec3 closest(0.0f);
					if (dtStatusFailed(m_Query.closestPointOnPoly(references[index], &m_Position.x, &closest.x, nullptr)))
						continue;
					const glm::vec3 offset = closest - m_Position;
					const float distance = glm::dot(offset, offset);
					if (!m_Found || distance < m_Distance)
					{
						m_Found = true;
						m_Distance = distance;
						m_Point = closest;
					}
				}
			}

			bool IsFound() const { return m_Found; }
			float GetDistance() const { return std::sqrt(m_Distance); }
			const glm::vec3& GetPoint() const { return m_Point; }
		private:
			const dtNavMeshQuery& m_Query;
			glm::vec3 m_Position;
			glm::vec3 m_Point = glm::vec3(0.0f);
			float m_Distance = 0.0f;
			bool m_Found = false;
		};

	}

	NavMeshQuery::NavMeshQuery() = default;

	NavMeshQuery::~NavMeshQuery()
	{
		dtFreeNavMeshQuery(m_Query);
		dtFreeNavMesh(m_NavMesh);
	}

	Ref<NavMeshQuery> NavMeshQuery::Create(const NavMeshAsset& navMesh, std::string* outError)
	{
		ST_PROFILE_FUNCTION();
		const auto fail = [outError](std::string message) -> Ref<NavMeshQuery>
		{
			if (outError)
				*outError = std::move(message);
			return nullptr;
		};

		Ref<NavMeshQuery> result = CreateRef<NavMeshQuery>();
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
			dtTileRef reference = 0;
			if (dtStatusFailed(result->m_NavMesh->addTile(data, size, DT_TILE_FREE_DATA, 0, &reference)))
			{
				dtFree(data);
				return fail("Detour refused tile (" + std::to_string(tile->X) + ", " + std::to_string(tile->Z) + ")");
			}
			result->m_TileCount++;
			result->m_BoundsMin = glm::min(result->m_BoundsMin, tile->BoundsMin);
			result->m_BoundsMax = glm::max(result->m_BoundsMax, tile->BoundsMax);
			result->AddDoors(*tile, static_cast<const dtNavMesh*>(result->m_NavMesh)->getPolyRefBase(result->m_NavMesh->getTileByRef(reference)));
		}
		std::sort(result->m_Doors.begin(), result->m_Doors.end(), [](const NavMeshDoor& a, const NavMeshDoor& b) { return a.ID < b.ID; });
		for (uint32_t door = 0; door < result->m_Doors.size(); door++)
		{
			NavMeshDoor& entry = result->m_Doors[door];
			entry.Center /= static_cast<float>(entry.Polygons.size());
			for (const uint64_t polygon : entry.Polygons)
				result->m_PolygonDoors[polygon] = door;
		}
		if (dtStatusFailed(result->m_Query->init(result->m_NavMesh, static_cast<int>(c_MaxSearchNodes))))
			return fail("out of memory for the navigation queries");
		return result;
	}

	void NavMeshQuery::AddDoors(const NavTileData& tile, uint64_t firstPolygon)
	{
		for (uint32_t polygon = 0; polygon < tile.PolygonDoors.size(); polygon++)
		{
			if (tile.PolygonDoors[polygon] == 0)
				continue;
			const UUID id = tile.Doors[static_cast<size_t>(tile.PolygonDoors[polygon]) - 1];
			auto it = std::find_if(m_Doors.begin(), m_Doors.end(), [id](const NavMeshDoor& door) { return door.ID == id; });
			if (it == m_Doors.end())
			{
				it = m_Doors.emplace(m_Doors.end());
				it->ID = id;
			}
			it->Polygons.push_back(firstPolygon | polygon);
			// The sum of its polygons' middles until Create divides it.
			const uint16_t* corners = &tile.Polygons[static_cast<size_t>(polygon) * 2 * c_NavMaxVertsPerPolygon];
			glm::vec3 middle(0.0f);
			uint32_t count = 0;
			for (; count < c_NavMaxVertsPerPolygon && corners[count] != c_NavNullIndex; count++)
			{
				const uint16_t* vertex = &tile.Vertices[static_cast<size_t>(corners[count]) * 3];
				middle += glm::vec3(vertex[0], vertex[1], vertex[2]) * glm::vec3(m_Settings.CellSize, m_Settings.CellHeight, m_Settings.CellSize);
			}
			it->Center += tile.BoundsMin + middle / static_cast<float>(count);
		}
	}

	const NavMeshDoor* NavMeshQuery::FindDoor(UUID door) const
	{
		const auto it = std::lower_bound(m_Doors.begin(), m_Doors.end(), door, [](const NavMeshDoor& entry, UUID id) { return entry.ID < id; });
		return it != m_Doors.end() && it->ID == door ? &*it : nullptr;
	}

	void NavMeshQuery::SetDoor(size_t index, bool shut, float waitDistance)
	{
		NavMeshDoor& door = m_Doors[index];
		door.WaitDistance = waitDistance;
		if (door.Shut == shut)
			return;
		door.Shut = shut;
		if (shut)
			m_ShutDoors++;
		else
			m_ShutDoors--;
		m_DoorRevision++;
		for (const uint64_t polygon : door.Polygons)
		{
			unsigned short flags = 0;
			m_NavMesh->getPolyFlags(polygon, &flags);
			m_NavMesh->setPolyFlags(polygon, static_cast<unsigned short>(shut ? flags | c_NavDoorShutFlag : flags & ~c_NavDoorShutFlag));
		}
	}

	NavDoorStop NavMeshQuery::MakeStop(const NavMeshDoor& door, uint64_t polygon, uint32_t areaMask) const
	{
		// The nearest point of the polygon before the door to the door's middle lies on the edge they share, straight in front of
		// it; from there away from the door, along the mesh, so that a wall or a drop ends the way.
		NavDoorStop stop { door.ID, polygon, door.Center };
		m_Query->closestPointOnPoly(polygon, &door.Center.x, &stop.Point.x, nullptr);
		const glm::vec2 away(stop.Point.x - door.Center.x, stop.Point.z - door.Center.z);
		const float length = glm::length(away);
		if (length < 1.0e-4f)
			return stop;
		const glm::vec2 offset = away * (std::max(door.WaitDistance, c_MinDoorGap) / length);
		const glm::vec3 wanted = stop.Point + glm::vec3(offset.x, 0.0f, offset.y);
		const dtQueryFilter filter = MakeFilter(areaMask);
		std::array<dtPolyRef, 32> visited {};
		int visitedCount = 0;
		glm::vec3 point(0.0f);
		if (dtStatusFailed(m_Query->moveAlongSurface(polygon, &stop.Point.x, &wanted.x, &filter, &point.x, visited.data(), &visitedCount, static_cast<int>(visited.size()))) ||
			visitedCount == 0)
			return stop;
		stop.Polygon = visited[static_cast<size_t>(visitedCount - 1)];
		// moveAlongSurface leaves the height to its caller.
		m_Query->closestPointOnPoly(stop.Polygon, &point.x, &stop.Point.x, nullptr);
		return stop;
	}

	std::optional<NavDoorStop> NavMeshQuery::FindDoorInTheWay(const glm::vec3& from, const glm::vec3& to, uint32_t areaMask) const
	{
		ST_PROFILE_FUNCTION();
		if (m_ShutDoors == 0 || !IsFinite(from) || !IsFinite(to))
			return std::nullopt;
		const dtQueryFilter filter = MakeFilter(areaMask);
		dtPolyRef startRef = 0;
		dtPolyRef endRef = 0;
		glm::vec3 start(0.0f);
		glm::vec3 end(0.0f);
		m_Query->findNearestPoly(&from.x, &c_SearchHalfExtents.x, &filter, &startRef, &start.x);
		m_Query->findNearestPoly(&to.x, &c_SearchHalfExtents.x, &filter, &endRef, &end.x);
		if (!startRef || !endRef)
			return std::nullopt;
		std::array<dtPolyRef, c_MaxPathPolygons> polygons {};
		int polygonCount = 0;
		const dtStatus status = m_Query->findPath(startRef, endRef, &start.x, &end.x, &filter, polygons.data(), &polygonCount, c_MaxPathPolygons);
		return FindDoorInTheWay(startRef, start, endRef, end, areaMask, status);
	}

	std::optional<NavDoorStop> NavMeshQuery::FindDoorInTheWay(uint64_t startPolygon, const glm::vec3& start, uint64_t goalPolygon, const glm::vec3& goal, uint32_t areaMask,
		uint32_t status) const
	{
		// Only a search that saw everything it can reach without meeting the goal proves that there is no way. One that met its
		// limit is tried from the goal's side, which is often a room.
		const auto isCutOff = [](dtStatus result) { return !dtStatusFailed(result) && dtStatusDetail(result, DT_PARTIAL_RESULT) && !dtStatusDetail(result, DT_OUT_OF_NODES); };
		if (m_ShutDoors == 0 || dtStatusFailed(status) || !dtStatusDetail(status, DT_PARTIAL_RESULT))
			return std::nullopt;
		std::array<dtPolyRef, c_MaxPathPolygons> polygons {};
		int polygonCount = 0;
		if (!isCutOff(status))
		{
			const dtQueryFilter shut = MakeFilter(areaMask);
			if (!isCutOff(m_Query->findPath(goalPolygon, startPolygon, &goal.x, &start.x, &shut, polygons.data(), &polygonCount, c_MaxPathPolygons)))
				return std::nullopt;
		}

		const dtQueryFilter open = MakeFilter(areaMask, true);
		const dtStatus through = m_Query->findPath(startPolygon, goalPolygon, &start.x, &goal.x, &open, polygons.data(), &polygonCount, c_MaxPathPolygons);
		if (dtStatusFailed(through) || dtStatusDetail(through, DT_PARTIAL_RESULT))
			return std::nullopt;
		for (int index = 1; index < polygonCount; index++)
		{
			const auto it = m_PolygonDoors.find(polygons[static_cast<size_t>(index)]);
			if (it != m_PolygonDoors.end() && m_Doors[it->second].Shut)
				return MakeStop(m_Doors[it->second], polygons[static_cast<size_t>(index - 1)], areaMask);
		}
		return std::nullopt;
	}

	NavPathStatus NavMeshQuery::FindPath(const glm::vec3& from, const glm::vec3& to, std::vector<glm::vec3>& outPoints, uint32_t areaMask, UUID* outDoor) const
	{
		ST_PROFILE_FUNCTION();
		outPoints.clear();
		if (outDoor)
			*outDoor = UUID::Null();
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
		dtStatus status = m_Query->findPath(startRef, endRef, &start.x, &end.x, &filter, polygons.data(), &polygonCount, c_MaxPathPolygons);
		if (dtStatusFailed(status) || polygonCount == 0)
			return NavPathStatus::NoPath;

		// A partial search ends at the polygon nearest the goal: the path goes to the point of it nearest the goal. Unless a shut
		// door is what keeps it from the goal: then the path goes to the door, where the way will be, and not to the spot by the
		// wall nearest the goal.
		const bool partial = dtStatusDetail(status, DT_PARTIAL_RESULT) || polygons[static_cast<size_t>(polygonCount - 1)] != endRef;
		std::optional<NavDoorStop> stop;
		if (partial)
			stop = FindDoorInTheWay(startRef, start, endRef, end, areaMask, status);
		if (stop)
		{
			status = m_Query->findPath(startRef, stop->Polygon, &start.x, &stop->Point.x, &filter, polygons.data(), &polygonCount, c_MaxPathPolygons);
			if (dtStatusFailed(status) || polygonCount == 0)
				return NavPathStatus::NoPath;
			end = stop->Point;
			if (outDoor)
				*outDoor = stop->Door;
		}
		if (partial)
			m_Query->closestPointOnPoly(polygons[static_cast<size_t>(polygonCount - 1)], &end.x, &end.x, nullptr);

		std::array<glm::vec3, INavigationQueries::c_MaxPathPoints> corners {};
		int cornerCount = 0;
		const dtStatus straight = m_Query->findStraightPath(&start.x, &end.x, polygons.data(), polygonCount, &corners[0].x, nullptr, nullptr, &cornerCount,
			static_cast<int>(corners.size()));
		if (dtStatusFailed(straight))
			return NavPathStatus::NoPath;
		outPoints.assign(corners.begin(), corners.begin() + cornerCount);
		// More corners than fit: the path holds the first ones, so it ends short of the goal.
		const bool cut = dtStatusDetail(straight, DT_BUFFER_TOO_SMALL);
		return partial || cut ? NavPathStatus::Partial : NavPathStatus::Complete;
	}

	std::optional<glm::vec3> NavMeshQuery::FindClosestPoint(const glm::vec3& position, float maxDistance) const
	{
		ST_PROFILE_FUNCTION();
		if (!IsFinite(position) || !std::isfinite(maxDistance) || maxDistance < 0.0f || m_TileCount == 0)
			return std::nullopt;
		// Detour visits every cell of its tile grid that a search box covers, whether a tile is there or not: the box is
		// clipped to the mesh's bounds, so that a distance larger than the mesh (a script's "anywhere") costs what the mesh does.
		const glm::vec3 reach(std::min(maxDistance, c_MaxSearchReach));
		const glm::vec3 min = glm::max(position - reach, m_BoundsMin);
		const glm::vec3 max = glm::min(position + reach, m_BoundsMax);
		if (glm::any(glm::greaterThan(min, max)))
			return std::nullopt;

		const dtQueryFilter filter = MakeFilter(~0u);
		NearestPointQuery nearest(*m_Query, position);
		const auto search = [&](const glm::vec3& boxMin, const glm::vec3& boxMax)
		{
			const glm::vec3 center = (boxMin + boxMax) * 0.5f;
			const glm::vec3 halfExtents = (boxMax - boxMin) * 0.5f;
			m_Query->queryPolygons(&center.x, &halfExtents.x, &filter, &nearest);
		};
		if ((max.x - min.x) / m_TileWorldSize <= c_MaxSearchCells && (max.z - min.z) / m_TileWorldSize <= c_MaxSearchCells)
			search(min, max);
		else
		{
			// A box over many cells of the grid (tiles far apart): each tile of the mesh within it is searched instead.
			const dtNavMesh* navMesh = m_NavMesh;
			for (int index = 0; index < navMesh->getMaxTiles(); index++)
			{
				const dtMeshTile* tile = navMesh->getTile(index);
				if (!tile || !tile->header)
					continue;
				const glm::vec3 tileMin = glm::max(min, glm::vec3(tile->header->bmin[0], tile->header->bmin[1], tile->header->bmin[2]));
				const glm::vec3 tileMax = glm::min(max, glm::vec3(tile->header->bmax[0], tile->header->bmax[1], tile->header->bmax[2]));
				if (!glm::any(glm::greaterThan(tileMin, tileMax)))
					search(tileMin, tileMax);
			}
		}
		if (!nearest.IsFound() || nearest.GetDistance() > maxDistance)
			return std::nullopt;
		return nearest.GetPoint();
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
		const NavMeshQuery* query = Resolve(scene);
		if (!query)
			return nullptr;
		for (size_t index = 0; index < query->GetDoors().size(); index++)
		{
			const NavDoorComponent* door = FindActiveNavDoor(scene, query->GetDoors()[index].ID);
			m_Query->SetDoor(index, door && !door->Open, door ? door->GetWaitDistance() : 0.0f);
		}
		return query;
	}

	const NavMeshQuery* NavMeshQueryCache::Resolve(Scene& scene)
	{
		uint32_t surfaces = 0;
		const Entity surface = FindNavMeshSurface(scene, &surfaces);
		if (surfaces > 1 && !m_WarnedSurfaces)
		{
			ST_CORE_WARN("Navigation: the scene '{}' has {} active NavMesh Surfaces; only '{}' (entity {}, the lowest ID) is used", scene.GetName(),
				surfaces, surface.GetName(), surface.GetUUID().ToString());
			m_WarnedSurfaces = true;
		}

		const AssetHandle handle = surface ? surface.GetComponent<NavMeshSurfaceComponent>().NavMesh : AssetHandle::Null();
		if (handle != m_Handle)
		{
			m_Handle = handle;
			m_Query.reset();
			m_Built.reset();
			m_Resolved = false;
		}
		AssetManagerBase* manager = scene.GetAssetManager();
		if (!m_Handle.IsValid() || !manager)
		{
			m_Query.reset();
			m_Built.reset();
			m_Resolved = false;
			return nullptr;
		}

		// The asset is requested (residency) once per fixed step, and looked at again whenever an asset object changed (a load
		// finished, a bake replaced it): scripts that query every frame do not resolve it per query.
		const uint64_t contentVersion = manager->GetContentVersion();
		const uint64_t step = scene.GetFixedStepCount();
		if (m_Resolved && m_Manager == manager && m_ContentVersion == contentVersion && m_Step == step)
			return m_Query.get();
		m_Resolved = true;
		m_Manager = manager;
		m_ContentVersion = contentVersion;
		m_Step = step;

		// Keeps the mesh made while its asset loads again (evicted and requested anew), and makes it again once replaced.
		const Ref<NavMeshAsset> asset = manager->GetAsset<NavMeshAsset>(m_Handle);
		if (!asset || asset == m_Built.lock())
			return m_Query.get();
		if (asset == m_Failed.lock())
			return nullptr;

		std::string error;
		Ref<NavMeshQuery> query = NavMeshQuery::Create(*asset, &error);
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
		m_Generation++;
		return m_Query.get();
	}

	void NavMeshQueryCache::Reset()
	{
		m_Resolved = false;
		m_Manager = nullptr;
		m_Query.reset();
		m_Handle = AssetHandle::Null();
		m_Built.reset();
		m_Failed.reset();
		m_WarnedSurfaces = false;
	}

}
