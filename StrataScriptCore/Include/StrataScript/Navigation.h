#pragma once

#include "StrataScript/Entity.h"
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
		// The shut door (its entity with the NavDoor component) that keeps a Partial path from the goal: the path ends in front
		// of it, where characters can open it or wait. Null when the path needs no door, or the goal is not even behind one.
		Entity Door;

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
	// character; a path holds at most 256 corners (a longer one is cut there and is Partial). The mesh leaves out the doorway
	// of a "NavDoor" component while its Open property is off (the door's script sets it, at once and without a bake).
	class Navigation
	{
	public:
		static constexpr uint32_t c_AllAreas = 0xFFFFFFFFu;
		static constexpr uint32_t c_MaxPathPoints = 256;

		// The shortest path from `from` to `to` along the mesh. areaMask: bit i lets the path cross the mesh's area i.
		static NavPath FindPath(const glm::vec3& from, const glm::vec3& to, uint32_t areaMask = c_AllAreas)
		{
			NavPath path;
			// An engine that predates doors: the path without one.
			const StrataScriptHostAPI* withDoors = ST_SCRIPT_DETAIL_HOST_WITH(NavFindPathAndDoor);
			const StrataScriptHostAPI* host = withDoors ? withDoors : ST_SCRIPT_DETAIL_HOST_WITH(NavFindPath);
			if (!host)
				return path;
			float abiFrom[3];
			float abiTo[3];
			Detail::ToABIVector3(from, abiFrom);
			Detail::ToABIVector3(to, abiTo);
			float points[c_MaxPathPoints * 3];
			uint32_t count = 0;
			StrataScriptEntityID door = 0;
			path.Status = static_cast<NavPathStatus>(withDoors
				? withDoors->NavFindPathAndDoor(Detail::GetContext(), abiFrom, abiTo, areaMask, points, c_MaxPathPoints, &count, &door)
				: host->NavFindPath(Detail::GetContext(), abiFrom, abiTo, areaMask, points, c_MaxPathPoints, &count));
			path.Door = Entity(door);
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

	// Where a navigation agent is on its way (NavAgent::GetStatus).
	enum class NavAgentStatus : uint32_t
	{
		Idle = StrataScriptNavAgentStatus_Idle,       // No destination
		Pending = StrataScriptNavAgentStatus_Pending, // Planning, or waiting for the navigation mesh
		Moving = StrataScriptNavAgentStatus_Moving,
		Arrived = StrataScriptNavAgentStatus_Arrived, // Within its StoppingDistance of the destination (of touching a Target's body)
		NoPath = StrataScriptNavAgentStatus_NoPath,   // It cannot get there (it walked as near as it could), or it got stuck
		Stopped = StrataScriptNavAgentStatus_Stopped, // Stop: it holds, keeping the destination until Resume
		Waiting = StrataScriptNavAgentStatus_Waiting  // At a shut door that is the only way (GetDoor); it walks on by itself once a way opens
	};

	// The navigation agent of an entity while the scene plays: an active entity with an enabled "NavAgent" component, which
	// the engine steers along the scene's navigation mesh in its fixed steps, around walls and the other agents (moving its
	// Character Controller, its position, or nothing: the component's Movement). Give it a destination and read how it goes;
	// its speed, size and Target are properties of the component (Entity::GetProperty/SetProperty). Calls fail on other
	// entities (the engine logs why).
	class NavAgent
	{
	public:
		explicit NavAgent(Entity entity)
			: m_Entity(entity)
		{
		}

		Entity GetEntity() const { return m_Entity; }

		// Walks to a world point (on the mesh, or near it), planned within the next fixed step. Call it again when the goal
		// moves (a chased player: every few frames is fine). An agent with a Target follows it again once the target moves.
		bool SetDestination(const glm::vec3& destination) const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(NavAgentSetDestination);
			if (!host || m_Entity.GetID() == 0)
				return false;
			float value[3];
			Detail::ToABIVector3(destination, value);
			return host->NavAgentSetDestination(Detail::GetContext(), m_Entity.GetID(), value);
		}

		// Brakes and holds, keeping the destination.
		bool Stop() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(NavAgentStop);
			return host && m_Entity.GetID() != 0 && host->NavAgentStop(Detail::GetContext(), m_Entity.GetID());
		}

		bool Resume() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(NavAgentResume);
			return host && m_Entity.GetID() != 0 && host->NavAgentResume(Detail::GetContext(), m_Entity.GetID());
		}

		// Moves the agent and its entity at once to the point of the mesh nearest `position` (a respawn); false when no mesh is
		// near it.
		bool Warp(const glm::vec3& position) const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(NavAgentWarp);
			if (!host || m_Entity.GetID() == 0)
				return false;
			float value[3];
			Detail::ToABIVector3(position, value);
			return host->NavAgentWarp(Detail::GetContext(), m_Entity.GetID(), value);
		}

		// Idle for an entity that is no agent.
		NavAgentStatus GetStatus() const { return static_cast<NavAgentStatus>(ReadState().Status); }
		bool HasArrived() const { return GetStatus() == NavAgentStatus::Arrived; }
		// The shut door (its entity with the NavDoor component) in its way: it walks up to it and waits there. Null without one.
		// A character that can open doors does so here: the door's script opens it and sets its NavDoor's Open.
		Entity GetDoor() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(NavAgentGetDoor);
			return host && m_Entity.GetID() != 0 ? Entity(host->NavAgentGetDoor(Detail::GetContext(), m_Entity.GetID())) : Entity();
		}
		// Whether it was given a destination (or follows its Target).
		bool HasDestination() const { return (ReadState().Flags & StrataScriptNavAgentFlag_HasDestination) != 0; }
		// Meters along its path to the destination (0 without one, or once arrived); following a Target with a body (a Character
		// Controller, a solid box, sphere or capsule collider), to where the agent touches it.
		float GetRemainingDistance() const { return ReadState().RemainingDistance; }
		// The velocity the crowd steers it with (m/s, world space; a Character Controller agent's body can be held back from it).
		glm::vec3 GetVelocity() const { return Detail::FromABIVector3(ReadState().Velocity); }
		// Where its path leads at its speed, before avoidance and acceleration: what Manual agents move by themselves.
		glm::vec3 GetDesiredVelocity() const { return Detail::FromABIVector3(ReadState().DesiredVelocity); }

		// The corners of the path ahead, from the agent to the destination (or as far as it is planned).
		std::vector<glm::vec3> GetPath() const
		{
			std::vector<glm::vec3> path;
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(NavAgentGetPath);
			if (!host || m_Entity.GetID() == 0)
				return path;
			float points[Navigation::c_MaxPathPoints * 3];
			uint32_t count = 0;
			if (!host->NavAgentGetPath(Detail::GetContext(), m_Entity.GetID(), points, Navigation::c_MaxPathPoints, &count))
				return path;
			const uint32_t written = count < Navigation::c_MaxPathPoints ? count : Navigation::c_MaxPathPoints;
			path.reserve(written);
			for (uint32_t index = 0; index < written; index++)
				path.push_back(Detail::FromABIVector3(points + index * 3));
			return path;
		}
	private:
		StrataScriptNavAgentState ReadState() const
		{
			StrataScriptNavAgentState state = {};
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(NavAgentGetState);
			if (host && m_Entity.GetID() != 0 && !host->NavAgentGetState(Detail::GetContext(), m_Entity.GetID(), &state))
				state = {};
			return state;
		}

		Entity m_Entity;
	};

	inline NavAgent Entity::GetNavAgent() const
	{
		return NavAgent(*this);
	}

}
