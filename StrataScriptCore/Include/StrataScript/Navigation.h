#pragma once

#include "StrataScript/Host.h"
#include "StrataScript/Value.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <vector>

namespace Strata
{

	// How a path search ended (Navigation::FindPath).
	enum class NavPathStatus : int32_t
	{
		Complete = StrataScriptNavPathStatus_Complete, // The path reaches the goal
		Partial = StrataScriptNavPathStatus_Partial,   // The goal cannot be reached: the path ends at the reachable point nearest to it
		NoPath = StrataScriptNavPathStatus_NoPath,     // The start or the goal is not on the navigation mesh
		NotReady = StrataScriptNavPathStatus_NotReady, // No navigation mesh yet: none baked, or it is still loading
		Invalid = StrataScriptNavPathStatus_Invalid    // Bad arguments, or an engine without navigation
	};

	// A path along the navigation mesh: its corners, both ends included (snapped to the mesh).
	struct NavPath
	{
		NavPathStatus Status = NavPathStatus::Invalid;
		std::vector<glm::vec3> Points;

		// Whether characters can follow it: complete, or partial (it ends as near the goal as the mesh allows).
		bool IsUsable() const { return (Status == NavPathStatus::Complete || Status == NavPathStatus::Partial) && !Points.empty(); }
	};

	// Where a walk along the navigation mesh met its edge (Navigation::Raycast).
	struct NavRaycastHit
	{
		glm::vec3 Position = glm::vec3(0.0f); // On the mesh
		glm::vec3 Normal = glm::vec3(0.0f);   // The edge's normal, horizontal (zero when the walk started off the mesh)
	};

	// Queries on the scene's navigation mesh: the mesh its NavMesh Surface baked (the editor's Bake button, or the
	// navigation.bake command). Points are in world space; a point is on the mesh when it is within 2 m of it across and 4 m
	// up or down. Until the mesh has loaded, nothing is walkable: paths answer NotReady, walks stop where they start and the
	// other queries answer nothing. Ask IsReadyAround before relying on them (a game streaming its level in waits for it). The queries are cheap enough to make every few frames per
	// character; a path holds at most 256 corners (a longer one is cut there and is Partial).
	class Navigation
	{
	public:
		static constexpr uint32_t c_AllAreas = 0xFFFFFFFFu;
		static constexpr uint32_t c_MaxPathPoints = 256;

		// The shortest path from `from` to `to` along the mesh. areaMask: bit i lets the path cross the mesh's area i.
		static NavPath FindPath(const glm::vec3& from, const glm::vec3& to, uint32_t areaMask = c_AllAreas)
		{
			NavPath path;
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(NavFindPath);
			if (!host)
				return path;
			float abiFrom[3];
			float abiTo[3];
			Detail::ToABIVector3(from, abiFrom);
			Detail::ToABIVector3(to, abiTo);
			float points[c_MaxPathPoints * 3];
			uint32_t count = 0;
			path.Status = static_cast<NavPathStatus>(host->NavFindPath(Detail::GetContext(), abiFrom, abiTo, areaMask, points, c_MaxPathPoints, &count));
			const uint32_t written = count < c_MaxPathPoints ? count : c_MaxPathPoints;
			path.Points.reserve(written);
			for (uint32_t index = 0; index < written; index++)
				path.Points.push_back(Detail::FromABIVector3(points + index * 3));
			return path;
		}

		// The point of the mesh nearest to `position`, if it is within maxDistance of it (straight-line distance; any distance
		// is cheap: the search never reaches beyond the mesh).
		static std::optional<glm::vec3> FindClosestPoint(const glm::vec3& position, float maxDistance = 2.0f)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(NavFindClosestPoint);
			if (!host)
				return std::nullopt;
			float abiPosition[3];
			Detail::ToABIVector3(position, abiPosition);
			float point[3];
			if (!host->NavFindClosestPoint(Detail::GetContext(), abiPosition, maxDistance, point))
				return std::nullopt;
			return Detail::FromABIVector3(point);
		}

		// Walks the mesh in a straight line from `from` toward `to`: where it met the mesh's edge, or nothing when it got there
		// (a clear line of movement, as a character walking straight would find it).
		static std::optional<NavRaycastHit> Raycast(const glm::vec3& from, const glm::vec3& to)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(NavRaycast);
			if (!host)
				return std::nullopt;
			float abiFrom[3];
			float abiTo[3];
			Detail::ToABIVector3(from, abiFrom);
			Detail::ToABIVector3(to, abiTo);
			float point[3];
			float normal[3];
			if (!host->NavRaycast(Detail::GetContext(), abiFrom, abiTo, point, normal))
				return std::nullopt;
			NavRaycastHit hit;
			hit.Position = Detail::FromABIVector3(point);
			hit.Normal = Detail::FromABIVector3(normal);
			return hit;
		}

		// A random point of the mesh reachable from `center`, within `radius` of it across; the same seed gives the same point.
		static std::optional<glm::vec3> GetRandomPoint(const glm::vec3& center, float radius, uint32_t seed)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(NavGetRandomPoint);
			if (!host)
				return std::nullopt;
			float abiCenter[3];
			Detail::ToABIVector3(center, abiCenter);
			float point[3];
			if (!host->NavGetRandomPoint(Detail::GetContext(), abiCenter, radius, seed, point))
				return std::nullopt;
			return Detail::FromABIVector3(point);
		}

		// Whether the mesh is loaded, with tiles within `radius` of `position`.
		static bool IsReadyAround(const glm::vec3& position, float radius = 10.0f)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(NavIsReadyAround);
			if (!host)
				return false;
			float abiPosition[3];
			Detail::ToABIVector3(position, abiPosition);
			return host->NavIsReadyAround(Detail::GetContext(), abiPosition, radius);
		}
	};

}
