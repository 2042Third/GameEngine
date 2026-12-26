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
#include <limits>
#include <numeric>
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

		// Where a door is: the middle of its ground, by the area of its polygons, and the rectangle the bake marked.
		void PlaceDoor(NavMeshDoor& door, const NavMeshAsset& asset, const dtNavMesh& navMesh)
		{
			glm::vec3 sum(0.0f);
			float area = 0.0f;
			const auto forEachCorner = [&](uint64_t polygon, const auto& visit)
			{
				const dtMeshTile* tile = nullptr;
				const dtPoly* data = nullptr;
				navMesh.getTileAndPolyByRefUnsafe(polygon, &tile, &data);
				const auto corner = [&](uint32_t index)
				{
					const float* vertex = &tile->verts[static_cast<size_t>(data->verts[index]) * 3];
					return glm::vec3(vertex[0], vertex[1], vertex[2]);
				};
				for (uint32_t index = 0; index < data->vertCount; index++)
					visit(corner(0), corner(index), corner((index + 1) % data->vertCount));
			};
			for (const uint64_t polygon : door.Polygons)
			{
				forEachCorner(polygon, [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c)
				{
					// Never zero, so that a sliver has a middle too.
					const float triangle = std::abs((b.x - a.x) * (c.z - a.z) - (c.x - a.x) * (b.z - a.z)) + 1.0e-6f;
					sum += (a + b + c) * (triangle / 3.0f);
					area += triangle;
				});
			}
			door.Center = sum / area;
			for (const uint64_t polygon : door.Polygons)
			{
				forEachCorner(polygon, [&](const glm::vec3&, const glm::vec3& corner, const glm::vec3&)
				{
					door.Radius = std::max(door.Radius, glm::distance(glm::vec2(corner.x, corner.z), glm::vec2(door.Center.x, door.Center.z)));
				});
			}

			door.Middle = glm::vec2(door.Center.x, door.Center.z);
			const NavBakedDoor* baked = asset.FindDoor(door.ID);
			if (!baked)
				return;
			const glm::vec2 along = baked->Outline[1] - baked->Outline[0];
			const glm::vec2 across = baked->Outline[2] - baked->Outline[1];
			// A file's rectangle may be none.
			if (!(glm::length(along) > 1.0e-3f) || !(glm::length(across) > 1.0e-3f))
				return;
			door.Middle = (baked->Outline[0] + baked->Outline[2]) * 0.5f;
			door.HalfSize = glm::vec2(glm::length(along), glm::length(across)) * 0.5f;
			door.Along = glm::normalize(along);
			door.Across = glm::normalize(across);
		}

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
		for (NavMeshDoor& door : result->m_Doors)
			PlaceDoor(door, navMesh, *result->m_NavMesh);
		result->MakeRegions();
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
		}
	}

	void NavMeshQuery::MakeRegions()
	{
		if (m_Doors.empty())
			return;
		const dtNavMesh& navMesh = *m_NavMesh;
		uint32_t polygons = 0;
		m_TileFirstPolygons.resize(static_cast<size_t>(navMesh.getMaxTiles()));
		for (int index = 0; index < navMesh.getMaxTiles(); index++)
		{
			const dtMeshTile* tile = navMesh.getTile(index);
			m_TileFirstPolygons[static_cast<size_t>(index)] = polygons;
			polygons += tile && tile->header ? static_cast<uint32_t>(tile->header->polyCount) : 0;
		}
		// Each polygon's door first, then the ground around each polygon that has no region yet.
		std::vector<uint32_t> doors(polygons, c_NoRegion);
		const auto indexOf = [&](dtPolyRef polygon) { return m_TileFirstPolygons[navMesh.decodePolyIdTile(polygon)] + navMesh.decodePolyIdPoly(polygon); };
		for (uint32_t door = 0; door < m_Doors.size(); door++)
		{
			for (const uint64_t polygon : m_Doors[door].Polygons)
				doors[indexOf(polygon)] = door;
		}
		m_PolygonRegions.assign(polygons, c_NoRegion);
		std::vector<dtPolyRef> open;
		std::vector<std::pair<dtPolyRef, dtPolyRef>> besideDoors; // A polygon and one of a door's beside it
		for (int index = 0; index < navMesh.getMaxTiles(); index++)
		{
			const dtMeshTile* firstTile = navMesh.getTile(index);
			if (!firstTile || !firstTile->header)
				continue;
			const dtPolyRef firstPolygon = navMesh.getPolyRefBase(firstTile);
			for (int polygon = 0; polygon < firstTile->header->polyCount; polygon++)
			{
				const dtPolyRef seed = firstPolygon | static_cast<dtPolyRef>(polygon);
				if (firstTile->polys[polygon].flags == 0 || m_PolygonRegions[indexOf(seed)] != c_NoRegion)
					continue;
				const uint32_t region = static_cast<uint32_t>(m_RegionDoors.size());
				const uint32_t door = doors[indexOf(seed)];
				m_RegionDoors.push_back(door);
				m_PolygonRegions[indexOf(seed)] = region;
				open.push_back(seed);
				while (!open.empty())
				{
					const dtPolyRef current = open.back();
					open.pop_back();
					const dtMeshTile* tile = nullptr;
					const dtPoly* data = nullptr;
					navMesh.getTileAndPolyByRefUnsafe(current, &tile, &data);
					for (unsigned int link = data->firstLink; link != DT_NULL_LINK; link = tile->links[link].next)
					{
						const dtPolyRef neighbour = tile->links[link].ref;
						const dtMeshTile* neighbourTile = nullptr;
						const dtPoly* neighbourData = nullptr;
						if (!neighbour || dtStatusFailed(navMesh.getTileAndPolyByRef(neighbour, &neighbourTile, &neighbourData)) || neighbourData->flags == 0)
							continue;
						const uint32_t neighbourIndex = indexOf(neighbour);
						if (doors[neighbourIndex] != door)
						{
							if (doors[neighbourIndex] != c_NoRegion)
								besideDoors.emplace_back(current, neighbour);
							continue;
						}
						if (m_PolygonRegions[neighbourIndex] != c_NoRegion)
							continue;
						m_PolygonRegions[neighbourIndex] = region;
						open.push_back(neighbour);
					}
				}
			}
		}
		for (const auto& [polygon, doorPolygon] : besideDoors)
			m_Portals.push_back({ GetRegion(polygon), GetRegion(doorPolygon), polygon });
		// A polygon may share several edges with one door.
		const auto keyOf = [](const DoorPortal& portal) { return std::make_pair(portal.Polygon, portal.DoorRegion); };
		std::sort(m_Portals.begin(), m_Portals.end(), [&](const DoorPortal& a, const DoorPortal& b) { return keyOf(a) < keyOf(b); });
		m_Portals.erase(std::unique(m_Portals.begin(), m_Portals.end(), [&](const DoorPortal& a, const DoorPortal& b) { return keyOf(a) == keyOf(b); }), m_Portals.end());
		// Every door is open now.
		UpdateAreas();
		m_ReachableAreas = m_Areas;
	}

	uint32_t NavMeshQuery::GetRegion(uint64_t polygon) const
	{
		return m_PolygonRegions.empty() || !polygon || !m_NavMesh->isValidPolyRef(polygon) ? c_NoRegion
			: m_PolygonRegions[m_TileFirstPolygons[m_NavMesh->decodePolyIdTile(polygon)] + m_NavMesh->decodePolyIdPoly(polygon)];
	}

	void NavMeshQuery::UpdateAreas() const
	{
		if (m_AreasValid)
			return;
		m_AreasValid = true;
		m_DoorRoutes.clear();
		m_Areas.resize(m_RegionDoors.size());
		std::iota(m_Areas.begin(), m_Areas.end(), 0u);
		const auto find = [this](uint32_t region)
		{
			while (m_Areas[region] != region)
				region = m_Areas[region] = m_Areas[m_Areas[region]];
			return region;
		};
		const auto isShut = [this](uint32_t region) { return m_RegionDoors[region] != c_NoRegion && m_Doors[m_RegionDoors[region]].Shut; };
		for (const DoorPortal& portal : m_Portals)
		{
			if (isShut(portal.Region) || isShut(portal.DoorRegion))
				continue;
			const uint32_t a = find(portal.Region);
			const uint32_t b = find(portal.DoorRegion);
			m_Areas[std::max(a, b)] = std::min(a, b);
		}
		for (uint32_t region = 0; region < m_Areas.size(); region++)
			m_Areas[region] = find(region);
		m_AreaLinks.clear();
		for (const DoorPortal& portal : m_Portals)
		{
			const uint32_t a = m_Areas[portal.Region];
			const uint32_t b = m_Areas[portal.DoorRegion];
			if (a == b)
				continue;
			m_AreaLinks.emplace_back(a, b);
			m_AreaLinks.emplace_back(b, a);
		}
		std::sort(m_AreaLinks.begin(), m_AreaLinks.end());
		m_AreaLinks.erase(std::unique(m_AreaLinks.begin(), m_AreaLinks.end()), m_AreaLinks.end());
	}

	std::optional<std::pair<uint32_t, uint32_t>> NavMeshQuery::FindSeparateAreas(uint64_t startPolygon, uint64_t goalPolygon) const
	{
		if (m_ShutDoors == 0)
			return std::nullopt;
		const uint32_t start = GetRegion(startPolygon);
		const uint32_t goal = GetRegion(goalPolygon);
		if (start == c_NoRegion || goal == c_NoRegion || m_ReachableAreas[start] != m_ReachableAreas[goal])
			return std::nullopt;
		UpdateAreas();
		if (m_Areas[start] == m_Areas[goal])
			return std::nullopt;
		return std::make_pair(m_Areas[start], m_Areas[goal]);
	}

	const NavMeshQuery::DoorRoutes& NavMeshQuery::GetDoorRoutes(uint32_t startArea, uint32_t goalArea) const
	{
		const auto [it, inserted] = m_DoorRoutes.try_emplace((static_cast<uint64_t>(startArea) << 32) | goalArea);
		DoorRoutes& routes = it->second;
		if (!inserted)
			return routes;
		// What the goal reaches through doors, shut ones too, without crossing where the start already is.
		std::vector<bool> reached(m_RegionDoors.size(), false);
		std::vector<uint32_t> open { goalArea };
		reached[goalArea] = true;
		while (!open.empty())
		{
			const uint32_t area = open.back();
			open.pop_back();
			for (auto link = std::lower_bound(m_AreaLinks.begin(), m_AreaLinks.end(), std::make_pair(area, 0u)); link != m_AreaLinks.end() && link->first == area; ++link)
			{
				if (reached[link->second] || link->second == startArea)
					continue;
				reached[link->second] = true;
				open.push_back(link->second);
			}
		}
		for (uint32_t index = 0; index < m_Portals.size(); index++)
		{
			const DoorPortal& portal = m_Portals[index];
			if (m_Areas[portal.Region] != startArea || m_Areas[portal.DoorRegion] == startArea || !reached[m_Areas[portal.DoorRegion]])
				continue;
			routes.Portals.push_back(index);
			routes.ManyDoors = routes.ManyDoors || m_RegionDoors[portal.DoorRegion] != m_RegionDoors[m_Portals[routes.Portals.front()].DoorRegion];
		}
		return routes;
	}

	bool NavMeshQuery::IsBehindDoor(uint64_t startPolygon, uint64_t goalPolygon) const
	{
		return FindSeparateAreas(startPolygon, goalPolygon).has_value();
	}

	bool NavMeshQuery::NeedsDoorSearch(uint64_t startPolygon, uint64_t goalPolygon) const
	{
		const std::optional<std::pair<uint32_t, uint32_t>> areas = FindSeparateAreas(startPolygon, goalPolygon);
		return areas && GetDoorRoutes(areas->first, areas->second).ManyDoors;
	}

	const NavMeshDoor* NavMeshQuery::FindDoor(UUID door) const
	{
		const auto it = std::lower_bound(m_Doors.begin(), m_Doors.end(), door, [](const NavMeshDoor& entry, UUID id) { return entry.ID < id; });
		return it != m_Doors.end() && it->ID == door ? &*it : nullptr;
	}

	void NavMeshQuery::SetDoor(size_t index, bool shut, float waitDistance)
	{
		NavMeshDoor& door = m_Doors[index];
		const bool moved = door.WaitDistance != waitDistance;
		door.WaitDistance = waitDistance;
		if (door.Shut == shut)
		{
			// Agents that wait at it, or walk up to it, have another place to wait at.
			if (shut && moved)
				door.Revision = ++m_DoorRevision;
			return;
		}
		door.Shut = shut;
		if (shut)
			m_ShutDoors++;
		else
			m_ShutDoors--;
		door.Revision = ++m_DoorRevision;
		m_AreasValid = false;
		for (const uint64_t polygon : door.Polygons)
		{
			unsigned short flags = 0;
			m_NavMesh->getPolyFlags(polygon, &flags);
			m_NavMesh->setPolyFlags(polygon, static_cast<unsigned short>(shut ? flags | c_NavDoorShutFlag : flags & ~c_NavDoorShutFlag));
		}
	}

	NavDoorStop NavMeshQuery::MakeStop(const NavMeshDoor& door, uint64_t polygon, uint32_t areaMask) const
	{
		// From the point beside the door's ground nearest its middle, straight away from the side of the door it is on, along the
		// mesh, so that a wall or a drop ends the way.
		NavDoorStop stop { door.ID, polygon, door.Center };
		m_Query->closestPointOnPoly(polygon, &door.Center.x, &stop.Point.x, nullptr);
		const glm::vec2 offset = glm::vec2(stop.Point.x, stop.Point.z) - door.Middle;
		const glm::vec2 local(glm::dot(offset, door.Along), glm::dot(offset, door.Across));
		const bool beside = std::abs(local.x) - door.HalfSize.x > std::abs(local.y) - door.HalfSize.y;
		const float distance = std::max(door.WaitDistance, c_MinDoorGap);
		const glm::vec2 place = beside ? glm::vec2(std::copysign(door.HalfSize.x + distance, local.x), local.y)
			: glm::vec2(local.x, std::copysign(door.HalfSize.y + distance, local.y));
		const glm::vec2 target = door.Middle + door.Along * place.x + door.Across * place.y;
		const glm::vec3 wanted(target.x, stop.Point.y, target.y);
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

	std::optional<NavDoorStop> NavMeshQuery::FindDoorInTheWay(uint64_t startPolygon, const glm::vec3& start, uint64_t goalPolygon, const glm::vec3& goal, uint32_t areaMask) const
	{
		ST_PROFILE_FUNCTION();
		if (m_ShutDoors == 0)
			return std::nullopt;
		std::array<dtPolyRef, c_MaxPathPolygons> polygons {};
		int polygonCount = 0;
		// Whether a way leads to the goal past what the filter closes; `polygons` holds it then.
		const auto findWay = [&](const dtQueryFilter& filter)
		{
			const dtStatus status = m_Query->findPath(startPolygon, goalPolygon, &start.x, &goal.x, &filter, polygons.data(), &polygonCount, c_MaxPathPolygons);
			return dtStatusSucceed(status) && !dtStatusDetail(status, DT_PARTIAL_RESULT) && !dtStatusDetail(status, DT_BUFFER_TOO_SMALL);
		};
		if ((~areaMask & 0xFFFFu & ~static_cast<uint32_t>(c_NavDoorShutFlag)) != 0)
		{
			// A mask closes more than doors do, which the regions do not know: only a way that opening doors makes proves that one
			// is what is missing.
			if (findWay(MakeFilter(areaMask)) || !findWay(MakeFilter(areaMask, true)))
				return std::nullopt;
			for (int index = 1; index < polygonCount; index++)
			{
				const uint32_t door = m_RegionDoors[GetRegion(polygons[static_cast<size_t>(index)])];
				if (door != c_NoRegion && m_Doors[door].Shut)
					return MakeStop(m_Doors[door], polygons[static_cast<size_t>(index - 1)], areaMask);
			}
			return std::nullopt;
		}

		const std::optional<std::pair<uint32_t, uint32_t>> areas = FindSeparateAreas(startPolygon, goalPolygon);
		if (!areas)
			return std::nullopt;
		const DoorRoutes& routes = GetDoorRoutes(areas->first, areas->second);
		// Of several doors, the last one the way through all of them takes out of where the start can walk to (one before it is a
		// short cut).
		if (routes.ManyDoors && findWay(MakeFilter(areaMask, true)))
		{
			for (int index = polygonCount - 1; index > 0; index--)
			{
				const uint64_t before = polygons[static_cast<size_t>(index - 1)];
				const uint32_t door = m_RegionDoors[GetRegion(polygons[static_cast<size_t>(index)])];
				if (m_Areas[GetRegion(before)] == areas->first && door != c_NoRegion)
					return MakeStop(m_Doors[door], before, areaMask);
			}
		}

		const DoorPortal* nearest = nullptr;
		float shortest = std::numeric_limits<float>::max();
		for (const uint32_t index : routes.Portals)
		{
			const DoorPortal& portal = m_Portals[index];
			glm::vec3 point(0.0f);
			m_Query->closestPointOnPoly(portal.Polygon, &m_Doors[m_RegionDoors[portal.DoorRegion]].Center.x, &point.x, nullptr);
			const float length = glm::distance(start, point) + glm::distance(point, goal);
			if (length < shortest)
			{
				shortest = length;
				nearest = &portal;
			}
		}
		if (!nearest)
			return std::nullopt;
		return MakeStop(m_Doors[m_RegionDoors[nearest->DoorRegion]], nearest->Polygon, areaMask);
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

		// A shut door is what keeps the path from the goal: it goes to the door, where the way will be, and not to the spot by the
		// wall nearest the goal.
		const std::optional<NavDoorStop> stop = FindDoorInTheWay(startRef, start, endRef, end, areaMask);
		if (stop)
		{
			endRef = stop->Polygon;
			end = stop->Point;
			if (outDoor)
				*outDoor = stop->Door;
		}

		std::array<dtPolyRef, c_MaxPathPolygons> polygons {};
		int polygonCount = 0;
		const dtStatus status = m_Query->findPath(startRef, endRef, &start.x, &end.x, &filter, polygons.data(), &polygonCount, c_MaxPathPolygons);
		if (dtStatusFailed(status) || polygonCount == 0)
			return NavPathStatus::NoPath;

		// A partial search ends at the polygon nearest the goal: the path goes to the point of it nearest the goal.
		const bool partial = stop || dtStatusDetail(status, DT_PARTIAL_RESULT) || polygons[static_cast<size_t>(polygonCount - 1)] != endRef;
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
