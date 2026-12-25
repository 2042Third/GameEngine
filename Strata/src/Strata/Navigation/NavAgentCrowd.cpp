#include "stpch.h"
#include "Strata/Navigation/NavAgentCrowd.h"

#include "Strata/Core/Log.h"
#include "Strata/Math/Math.h"
#include "Strata/Navigation/NavMeshQuery.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"

#include <DetourCommon.h>
#include <DetourCrowd.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>

namespace Strata
{

	namespace
	{

		constexpr uint32_t c_MinCapacity = 32;
		constexpr float c_MinCrowdRadius = 0.5f;
		constexpr float c_MinTurnSpeed = 0.05f; // m/s below which an agent keeps facing where it faced

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		float Sanitize(float value, float min, float max, float fallback)
		{
			return std::isfinite(value) ? std::clamp(value, min, max) : fallback;
		}

		glm::vec3 ToVector(const float* value)
		{
			return glm::vec3(value[0], value[1], value[2]);
		}

		// Detour's agent parameters for a component; non-finite fields fall back to the defaults.
		dtCrowdAgentParams MakeParams(const NavAgentComponent& agent)
		{
			const NavAgentComponent defaults;
			dtCrowdAgentParams params = {};
			params.radius = Sanitize(agent.Radius, 0.05f, 5.0f, defaults.Radius);
			params.height = Sanitize(agent.Height, 0.1f, 10.0f, defaults.Height);
			params.maxAcceleration = Sanitize(agent.Acceleration, 0.0f, 1000.0f, defaults.Acceleration);
			params.maxSpeed = Sanitize(agent.MaxSpeed, 0.0f, 100.0f, defaults.MaxSpeed);
			// As the Detour demo's agents: neighbours within 12 radii, the path's visibility optimized 30 radii ahead.
			params.collisionQueryRange = params.radius * 12.0f;
			params.pathOptimizationRange = params.radius * 30.0f;
			params.separationWeight = Sanitize(agent.SeparationWeight, 0.0f, 20.0f, defaults.SeparationWeight);
			params.updateFlags = DT_CROWD_ANTICIPATE_TURNS | DT_CROWD_OPTIMIZE_VIS | DT_CROWD_OPTIMIZE_TOPO;
			if (agent.Avoidance != NavAvoidance::None)
				params.updateFlags |= DT_CROWD_OBSTACLE_AVOIDANCE;
			if (params.separationWeight > 0.0f)
				params.updateFlags |= DT_CROWD_SEPARATION;
			switch (agent.Avoidance)
			{
				case NavAvoidance::Low: params.obstacleAvoidanceType = 0; break;
				case NavAvoidance::High: params.obstacleAvoidanceType = 2; break;
				default: params.obstacleAvoidanceType = 1; break;
			}
			params.queryFilterType = 0;
			params.userData = nullptr;
			return params;
		}

		// Whether two settings give the crowd the same parameters.
		bool SameCrowdSettings(const NavAgentComponent& a, const NavAgentComponent& b)
		{
			return a.Radius == b.Radius && a.Height == b.Height && a.MaxSpeed == b.MaxSpeed && a.Acceleration == b.Acceleration
				&& a.Avoidance == b.Avoidance && a.SeparationWeight == b.SeparationWeight;
		}

		// The yaw (radians about +Y) of a rotation's forward direction (-Z), and the rotation facing a horizontal direction.
		float GetYaw(const glm::quat& rotation)
		{
			const glm::vec3 forward = Math::GetForwardDirection(rotation);
			return std::atan2(-forward.x, -forward.z);
		}

		float WrapAngle(float radians)
		{
			radians = std::fmod(radians + glm::pi<float>(), glm::two_pi<float>());
			if (radians < 0.0f)
				radians += glm::two_pi<float>();
			return radians - glm::pi<float>();
		}

	}

	NavAgentCrowd::NavAgentCrowd() = default;

	NavAgentCrowd::~NavAgentCrowd()
	{
		DestroyCrowd();
	}

	void NavAgentCrowd::DestroyCrowd()
	{
		if (m_Crowd)
			dtFreeCrowd(m_Crowd);
		m_Crowd = nullptr;
		m_CrowdMesh.reset();
		m_CrowdGeneration = 0;
		for (auto& [handle, record] : m_Agents)
		{
			record.Index = -1;
			// The next mesh may have other doors, or none there.
			LeaveDoor(record);
			record.NeedsRequest = WantsPath(record);
			record.Planned = false;
		}
	}

	void NavAgentCrowd::LeaveDoor(AgentRecord& record)
	{
		if (!record.Door.IsValid())
			return;
		record.Door = UUID::Null();
		record.Finished = false;
		record.Replans = 0;
		record.NeedsRequest = WantsPath(record);
	}

	void NavAgentCrowd::ResetWindow(AgentRecord& record, const glm::vec3& position)
	{
		record.WindowTime = 0.0f;
		record.WindowExpected = 0.0f;
		record.WindowSpeed = 0.0f;
		record.WindowStart = position;
	}

	void NavAgentCrowd::Clear()
	{
		DestroyCrowd();
		m_Agents.clear();
		m_Order.clear();
		m_Capacity = 0;
		m_MaxRadius = 0.0f;
	}

	bool NavAgentCrowd::IsAgent(Scene& scene, Entity entity)
	{
		if (!entity || entity.GetScene() != &scene || !entity.HasComponent<NavAgentComponent>())
			return false;
		return entity.GetComponent<NavAgentComponent>().Enabled && scene.IsActiveInHierarchy(entity);
	}

	NavAgentCrowd::MoveMode NavAgentCrowd::ResolveMode(Scene& scene, Entity entity, const NavAgentComponent& component)
	{
		switch (component.Movement)
		{
			case NavAgentMovement::CharacterController: return MoveMode::CharacterController;
			case NavAgentMovement::Transform: return MoveMode::Transform;
			case NavAgentMovement::Manual: return MoveMode::Manual;
			case NavAgentMovement::Auto: break;
		}
		ICharacterControl* characters = scene.GetService<ICharacterControl>();
		return characters && characters->HasCharacterController(entity) ? MoveMode::CharacterController : MoveMode::Transform;
	}

	NavAgentCrowd::AgentRecord* NavAgentCrowd::EnsureRecord(Scene& scene, Entity entity)
	{
		if (!IsAgent(scene, entity))
			return nullptr;
		const UUID id = entity.GetUUID();
		auto [it, inserted] = m_Agents.try_emplace(entity.GetHandle());
		AgentRecord& record = it->second;
		if (!inserted && record.ID == id)
			return &record;
		// New, or the handle of a destroyed agent reused by another entity: a record of its own.
		if (!inserted && record.Index >= 0 && m_Crowd)
			m_Crowd->removeAgent(record.Index);
		record = AgentRecord();
		record.ID = id;
		record.Settings = entity.GetComponent<NavAgentComponent>();
		record.Mode = ResolveMode(scene, entity, record.Settings);
		record.Position = glm::vec3(scene.GetWorldTransform(entity)[3]);
		return &record;
	}

	const NavAgentCrowd::AgentRecord* NavAgentCrowd::FindRecord(Scene& scene, Entity entity) const
	{
		if (!IsAgent(scene, entity))
			return nullptr;
		const auto it = m_Agents.find(entity.GetHandle());
		return it != m_Agents.end() && it->second.ID == entity.GetUUID() ? &it->second : nullptr;
	}

	bool NavAgentCrowd::EnsureCrowd(const Ref<const NavMeshQuery>& navMesh, uint64_t generation, uint32_t agents, float maxRadius)
	{
		if (m_Crowd && m_CrowdGeneration == generation && agents <= m_Capacity && maxRadius <= m_MaxRadius)
			return true;

		const bool sameMesh = m_Crowd && m_CrowdGeneration == generation;
		DestroyCrowd();
		uint32_t capacity = std::max(m_Capacity, c_MinCapacity);
		while (capacity < agents)
			capacity *= 2;
		const float radius = std::max({ maxRadius, m_MaxRadius, c_MinCrowdRadius });
		if (sameMesh)
			ST_CORE_INFO("Navigation: the crowd grows to {} agents of up to {} m radius", capacity, radius);

		m_Crowd = dtAllocCrowd();
		if (!m_Crowd || !m_Crowd->init(static_cast<int>(capacity), radius, navMesh->GetDetourNavMesh()))
		{
			ST_CORE_ERROR("Navigation: Detour could not make a crowd of {} agents; the scene's agents do not move", capacity);
			if (m_Crowd)
				dtFreeCrowd(m_Crowd);
			m_Crowd = nullptr;
			return false;
		}
		m_CrowdMesh = navMesh;
		m_CrowdGeneration = generation;
		m_DoorRevision = navMesh->GetDoorRevision();
		m_Capacity = capacity;
		// Shut doors are no part of the mesh for the agents either.
		m_Crowd->getEditableFilter(0)->setExcludeFlags(c_NavDoorShutFlag);
		m_MaxRadius = radius;

		// The avoidance profiles of NavAvoidance (Low, Medium, High), as the Detour demo's low, medium and high quality.
		dtObstacleAvoidanceParams params = *m_Crowd->getObstacleAvoidanceParams(0);
		params.velBias = 0.5f;
		params.adaptiveDivs = 5;
		params.adaptiveRings = 2;
		params.adaptiveDepth = 1;
		m_Crowd->setObstacleAvoidanceParams(0, &params);
		params.adaptiveDepth = 2;
		m_Crowd->setObstacleAvoidanceParams(1, &params);
		params.adaptiveDivs = 7;
		params.adaptiveRings = 3;
		params.adaptiveDepth = 3;
		m_Crowd->setObstacleAvoidanceParams(2, &params);
		return true;
	}

	void NavAgentCrowd::RemoveFromCrowd(AgentRecord& record)
	{
		if (record.Index >= 0 && m_Crowd)
			m_Crowd->removeAgent(record.Index);
		record.Index = -1;
		record.Planned = false;
		record.NeedsRequest = WantsPath(record);
	}

	void NavAgentCrowd::PlaceAgent(AgentRecord& record, const glm::vec3& position)
	{
		if (!m_Crowd || !IsFinite(position))
			return;
		const dtCrowdAgentParams params = MakeParams(record.Settings);
		record.Index = m_Crowd->addAgent(&position.x, &params);
		record.Planned = false;
		// An agent that arrived or gave up stays at rest, its entity left to scripts: it walks again only when told to.
		record.NeedsRequest = WantsPath(record);
		ResetWindow(record, position);
	}

	void NavAgentCrowd::SyncAgents(Scene& scene)
	{
		entt::registry& registry = scene.GetRegistry();
		for (auto& [handle, record] : m_Agents)
			record.Seen = false;

		m_Order.clear();
		for (const auto [handle, agent, id] : registry.view<NavAgentComponent, IDComponent>().each())
		{
			if (agent.Enabled && scene.IsActiveInHierarchy(Entity(handle, &scene)))
				m_Order.emplace_back(id.ID, handle);
		}
		std::sort(m_Order.begin(), m_Order.end(), [](const auto& a, const auto& b) { return static_cast<uint64_t>(a.first) < static_cast<uint64_t>(b.first); });

		for (const auto& [id, handle] : m_Order)
		{
			const Entity entity(handle, &scene);
			AgentRecord* record = EnsureRecord(scene, entity);
			ST_CORE_ASSERT(record, "An enabled agent of an active entity has a record");
			record->Seen = true;
			const NavAgentComponent& component = registry.get<NavAgentComponent>(handle);
			if (!SameCrowdSettings(record->Settings, component) && record->Index >= 0 && m_Crowd)
			{
				const dtCrowdAgentParams params = MakeParams(component);
				m_Crowd->updateAgentParameters(record->Index, &params);
			}
			if (record->Settings.Target != component.Target)
				record->TargetKnown = false;
			record->Settings = component;
			record->Mode = ResolveMode(scene, entity, component);
		}

		// Agents destroyed, deactivated, disabled or removed since the last step leave the crowd.
		m_Removed.clear();
		for (auto& [handle, record] : m_Agents)
		{
			if (!record.Seen)
				m_Removed.push_back(handle);
		}
		for (const entt::entity handle : m_Removed)
		{
			auto it = m_Agents.find(handle);
			RemoveFromCrowd(it->second);
			m_Agents.erase(it);
		}
	}

	void NavAgentCrowd::ReadPositions(Scene& scene, const NavMeshQuery& navMesh)
	{
		dtNavMeshQuery* query = navMesh.GetDetourQuery();
		const dtQueryFilter* filter = m_Crowd->getFilter(0);
		for (const auto& [id, handle] : m_Order)
		{
			AgentRecord& record = m_Agents.at(handle);
			const glm::vec3 position(scene.GetWorldTransform(Entity(handle, &scene))[3]);
			if (!IsFinite(position))
				continue;
			record.Position = position;
			if (record.Index < 0)
			{
				PlaceAgent(record, position);
				continue;
			}
			dtCrowdAgent* agent = m_Crowd->getEditableAgent(record.Index);
			if (agent->state == DT_CROWDAGENT_STATE_INVALID || glm::distance(position, ToVector(agent->npos)) > c_TeleportDistance)
			{
				// Off the mesh when it was placed (it may have walked on since), or teleported: placed anew where it is.
				RemoveFromCrowd(record);
				LeaveDoor(record);
				PlaceAgent(record, position);
				continue;
			}
			if (agent->state != DT_CROWDAGENT_STATE_WALKING || position == ToVector(agent->npos))
				continue;
			// Where the entity really is (its Character Controller walked, a wall stopped it, a script moved it), along the mesh.
			if (agent->corridor.movePosition(&position.x, query, filter))
				dtVcopy(agent->npos, agent->corridor.getPos());
		}
	}

	float NavAgentCrowd::FindTargetReach(Scene& scene, Entity agent, Entity target, const glm::vec3& targetPosition, const AgentRecord& record) const
	{
		// Measured across the ground along the line between the two: a box reaches farther toward its corners than its sides.
		const float apart = glm::distance(glm::vec2(record.Position.x, record.Position.z), glm::vec2(targetPosition.x, targetPosition.z));
		if (!std::isfinite(apart))
			return 0.0f;
		IPhysicsQueries* physics = scene.GetService<IPhysicsQueries>();
		float targetReach = 0.0f;
		if (const std::optional<float> distance = physics ? physics->FindFootprintDistance(target, record.Position) : std::nullopt)
			targetReach = apart - *distance;
		else if (const NavAgentComponent* targetAgent = target.TryGetComponent<NavAgentComponent>(); targetAgent && targetAgent->Enabled)
			targetReach = MakeParams(*targetAgent).radius;
		targetReach = Sanitize(targetReach, 0.0f, 100.0f, 0.0f);
		if (targetReach <= 0.0f)
			return 0.0f;
		float agentReach = MakeParams(record.Settings).radius;
		if (const std::optional<float> distance = physics ? physics->FindFootprintDistance(agent, targetPosition) : std::nullopt)
			agentReach = std::max(agentReach, Sanitize(apart - *distance, 0.0f, 100.0f, 0.0f));
		return targetReach + agentReach;
	}

	void NavAgentCrowd::FollowTargets(Scene& scene)
	{
		for (const auto& [id, handle] : m_Order)
		{
			AgentRecord& record = m_Agents.at(handle);
			record.TargetReach = 0.0f;
			if (!record.Settings.Target.IsValid() || record.Stopped)
				continue;
			const Entity target = scene.GetEntityByUUID(record.Settings.Target);
			if (!target || !scene.IsActiveInHierarchy(target))
				continue;
			const glm::vec3 goal(scene.GetWorldTransform(target)[3]);
			if (!IsFinite(goal))
				continue;
			// A character (or any body) the agent follows keeps it at arm's length: it has arrived once it stands against it.
			record.TargetReach = FindTargetReach(scene, Entity(handle, &scene), target, goal, record);
			const float repath = Sanitize(record.Settings.RepathDistance, 0.01f, 100.0f, NavAgentComponent().RepathDistance);
			if (record.TargetKnown && glm::distance(goal, record.TargetGoal) <= repath)
				continue;
			record.TargetGoal = goal;
			record.TargetKnown = true;
			record.HasDestination = true;
			record.Destination = goal;
			record.FromTarget = true;
			record.NeedsRequest = true;
			record.Finished = false;
			record.Replans = 0;
		}
	}

	void NavAgentCrowd::FollowDoors(const NavMeshQuery& navMesh)
	{
		if (navMesh.GetDoorRevision() == m_DoorRevision)
			return;
		m_DoorRevision = navMesh.GetDoorRevision();
		for (const auto& [id, handle] : m_Order)
		{
			AgentRecord& record = m_Agents.at(handle);
			LeaveDoor(record);
			// Agents on their way too: a door that shut may be in it, and one that opened may make a shorter one.
			if (WantsPath(record))
				record.NeedsRequest = true;
		}
	}

	void NavAgentCrowd::RequestDestinations(const NavMeshQuery& navMesh)
	{
		const dtNavMeshQuery* query = navMesh.GetDetourQuery();
		const dtQueryFilter* filter = m_Crowd->getFilter(0);
		for (const auto& [id, handle] : m_Order)
		{
			AgentRecord& record = m_Agents.at(handle);
			if (!record.NeedsRequest || record.Stopped || record.Index < 0)
				continue;
			const dtCrowdAgent* agent = m_Crowd->getAgent(record.Index);
			if (agent->state == DT_CROWDAGENT_STATE_INVALID)
				continue;
			record.NeedsRequest = false;
			record.Door = UUID::Null();
			dtPolyRef reference = 0;
			glm::vec3 nearest(0.0f);
			query->findNearestPoly(&record.Destination.x, &NavMeshQuery::c_SearchHalfExtents.x, filter, &reference, &nearest.x);
			if (!reference)
			{
				m_Crowd->resetMoveTarget(record.Index);
				record.Status = NavAgentStatus::NoPath;
				record.Finished = true;
				record.Planned = false;
				continue;
			}
			record.PlannedDestination = nearest;
			record.Planned = true;
			// Behind a shut door with no other way: up to the door.
			if (const std::optional<NavDoorStop> stop = navMesh.FindDoorInTheWay(ToVector(agent->npos), nearest))
			{
				record.Door = stop->Door;
				reference = stop->Polygon;
				nearest = stop->Point;
			}
			m_Crowd->requestMoveTarget(record.Index, reference, &nearest.x);
			record.Status = NavAgentStatus::Pending;
			ResetWindow(record, record.Position);
		}
	}

	void NavAgentCrowd::LimitApproachSpeeds()
	{
		for (const auto& [id, handle] : m_Order)
		{
			AgentRecord& record = m_Agents.at(handle);
			if (record.Index < 0)
				continue;
			const dtCrowdAgent* agent = m_Crowd->getAgent(record.Index);
			if (agent->state == DT_CROWDAGENT_STATE_INVALID)
				continue;
			const bool approaching = HasTargetReach(record) && !record.Finished && !record.Stopped && agent->targetState == DT_CROWDAGENT_TARGET_VALID;
			// Agents that neither approach such a Target nor were slowed for one cost nothing here.
			if (!approaching && !record.SpeedLimited)
				continue;
			dtCrowdAgentParams params = MakeParams(record.Settings);
			if (approaching)
			{
				// Fast enough to brake to a stop (at the agent's acceleration) by the point where the footprints touch: it arrives
				// within its stopping distance of it, then brakes over the rest.
				params.maxSpeed = std::min(params.maxSpeed, std::sqrt(2.0f * params.maxAcceleration * GetRemainingDistance(record)));
			}
			record.SpeedLimited = approaching;
			if (agent->params.maxSpeed != params.maxSpeed)
				m_Crowd->updateAgentParameters(record.Index, &params);
		}
	}

	void NavAgentCrowd::MoveEntities(Scene& scene, float timestep)
	{
		ICharacterControl* characters = scene.GetService<ICharacterControl>();
		for (const auto& [id, handle] : m_Order)
		{
			AgentRecord& record = m_Agents.at(handle);
			if (record.Index < 0 || record.Mode == MoveMode::Manual)
				continue;
			dtCrowdAgent* agent = m_Crowd->getEditableAgent(record.Index);
			if (agent->state != DT_CROWDAGENT_STATE_WALKING)
				continue;
			// An agent with nowhere to go (idle, stopped, arrived, without a path) hands its entity back once it has braked:
			// one last zero velocity stops a Character Controller, then the crowd moves it no more until it has a
			// destination again, so that scripts can walk it themselves (the next step reads where they put it).
			const bool going = record.Status == NavAgentStatus::Pending || record.Status == NavAgentStatus::Moving;
			if (going)
				record.AtRest = false;
			else if (record.AtRest)
				continue;
			else if (glm::length(ToVector(agent->vel)) < c_MinTurnSpeed)
			{
				record.AtRest = true;
				dtVset(agent->vel, 0.0f, 0.0f, 0.0f);
				dtVset(agent->nvel, 0.0f, 0.0f, 0.0f);
				dtVset(agent->dvel, 0.0f, 0.0f, 0.0f);
			}
			const Entity entity(handle, &scene);
			const glm::vec3 velocity = ToVector(agent->vel);
			if (record.Mode == MoveMode::CharacterController && characters)
				characters->MoveCharacter(entity, velocity);

			const glm::mat4 world = scene.GetWorldTransform(entity);
			glm::vec3 translation(0.0f);
			glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
			glm::vec3 scale(1.0f);
			if (!Math::DecomposeTransform(world, translation, rotation, scale))
				continue;
			glm::vec3 newTranslation = translation;
			glm::quat newRotation = rotation;
			if (record.Mode == MoveMode::Transform)
				newTranslation = ToVector(agent->npos);
			const float speed = glm::length(glm::vec2(velocity.x, velocity.z));
			if (record.Settings.AutoRotate && speed > c_MinTurnSpeed)
			{
				const float current = GetYaw(rotation);
				const float wanted = std::atan2(-velocity.x, -velocity.z);
				const float turn = glm::radians(Sanitize(record.Settings.TurnSpeed, 0.0f, 3600.0f, NavAgentComponent().TurnSpeed)) * timestep;
				const float difference = WrapAngle(wanted - current);
				const float yaw = std::abs(difference) <= turn ? wanted : current + std::copysign(turn, difference);
				newRotation = glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f));
			}
			if (newTranslation == translation && newRotation == rotation)
				continue;
			const glm::mat4 newWorld = Math::ComposeTransform(newTranslation, newRotation, scale);
			scene.SetWorldTransform(entity, newWorld);
		}
	}

	float NavAgentCrowd::GetRemainingDistance(const AgentRecord& record) const
	{
		if (record.Index < 0 || !m_Crowd)
		{
			const float straight = record.HasDestination ? glm::distance(record.Position, record.Destination) : 0.0f;
			return HasTargetReach(record) ? std::max(straight - record.TargetReach, 0.0f) : straight;
		}
		const dtCrowdAgent* agent = m_Crowd->getAgent(record.Index);
		glm::vec3 from = ToVector(agent->npos);
		float distance = 0.0f;
		for (int corner = 0; corner < agent->ncorners; corner++)
		{
			const glm::vec3 point = ToVector(&agent->cornerVerts[corner * 3]);
			distance += glm::distance(from, point);
			from = point;
		}
		const bool reachesEnd = agent->ncorners > 0 && (agent->cornerFlags[agent->ncorners - 1] & DT_STRAIGHTPATH_END);
		if (!reachesEnd)
			distance += glm::distance(from, ToVector(agent->corridor.getTarget()));
		// To where the agent touches a Target with a body, which it cannot pass.
		if (HasTargetReach(record))
			distance = std::max(distance - record.TargetReach, 0.0f);
		return distance;
	}

	void NavAgentCrowd::UpdateStatuses(float timestep)
	{
		for (const auto& [id, handle] : m_Order)
		{
			AgentRecord& record = m_Agents.at(handle);
			if (record.Stopped)
			{
				record.Status = NavAgentStatus::Stopped;
				continue;
			}
			if (!record.HasDestination)
			{
				record.Status = NavAgentStatus::Idle;
				continue;
			}
			// Arrived or gave up: as decided then, however it was placed since (off the mesh, by a script).
			if (record.Finished)
				continue;
			if (record.Index < 0 || record.NeedsRequest || m_Crowd->getAgent(record.Index)->state == DT_CROWDAGENT_STATE_INVALID)
			{
				if (record.Status != NavAgentStatus::NoPath || record.NeedsRequest)
					record.Status = NavAgentStatus::Pending;
				continue;
			}
			const dtCrowdAgent* agent = m_Crowd->getAgent(record.Index);
			switch (agent->targetState)
			{
				case DT_CROWDAGENT_TARGET_NONE:
					// Arrived, given up or stuck: as decided when the target was reset.
					continue;
				case DT_CROWDAGENT_TARGET_FAILED:
					record.Status = NavAgentStatus::NoPath;
					record.Finished = true;
					continue;
				case DT_CROWDAGENT_TARGET_VALID:
					break;
				default:
					// Planning (Detour also plans anew on its own when the path ahead became invalid: still moving then).
					if (record.Status != NavAgentStatus::Moving || !agent->targetReplan)
						record.Status = NavAgentStatus::Pending;
					continue;
			}

			// Following a Target with a body, the agent can come no nearer than both footprints: the distance left counts to
			// where they touch (GetRemainingDistance), and it arrives within its stopping distance of there.
			const float stopping = std::max(Sanitize(record.Settings.StoppingDistance, 0.0f, 100.0f, NavAgentComponent().StoppingDistance), 0.01f);
			const bool atEnd = agent->ncorners == 0 || (agent->cornerFlags[agent->ncorners - 1] & DT_STRAIGHTPATH_END);
			const float remaining = atEnd ? GetRemainingDistance(record) : stopping + 1.0f;
			// Detour keeps an agent its radius from the mesh's edges: a destination on an edge (a partial path's end, a goal by a
			// wall) is reached once the agent stands still within its radius of it. A Target's body is what keeps it away from
			// a Target with a footprint, which the distance left already counts.
			const float edgeMargin = HasTargetReach(record) ? 0.0f : agent->params.radius;
			const bool stalled = glm::length(glm::vec2(agent->vel[0], agent->vel[2])) < c_MinTurnSpeed && remaining <= stopping + edgeMargin + 0.01f;
			if (remaining <= stopping || stalled)
			{
				m_Crowd->resetMoveTarget(record.Index);
				// A partial path ends as near the destination as the mesh allows: it cannot get there. One to a shut door gets no
				// further before a door opens (FollowDoors).
				record.Status = record.Door.IsValid() ? NavAgentStatus::Waiting : agent->partial ? NavAgentStatus::NoPath : NavAgentStatus::Arrived;
				record.Finished = true;
				continue;
			}
			record.Status = NavAgentStatus::Moving;

			// A Character Controller agent that hardly moves while it steers on (a box in its way the mesh does not know) plans
			// anew, and gives up after c_MaxReplans plans. Any agent that the others waiting at a door keep from its place there
			// waits as well.
			const bool atDoor = record.Door.IsValid() && GetRemainingDistance(record) <= c_DoorQueueDistance;
			if (record.Mode != MoveMode::CharacterController && !atDoor)
				continue;
			record.WindowTime += timestep;
			record.WindowExpected += glm::length(ToVector(agent->nvel)) * timestep;
			record.WindowSpeed += agent->params.maxSpeed * timestep;
			if (record.WindowTime < c_StuckWindow)
				continue;
			const float progress = glm::distance(record.Position, record.WindowStart);
			const bool stuck = record.WindowExpected > 0.5f && progress < 0.1f * record.WindowExpected;
			const bool queued = atDoor && progress < 0.1f * record.WindowSpeed;
			ResetWindow(record, record.Position);
			if (queued)
			{
				m_Crowd->resetMoveTarget(record.Index);
				record.Status = NavAgentStatus::Waiting;
				record.Finished = true;
				continue;
			}
			if (!stuck)
			{
				record.Replans = 0;
				continue;
			}
			if (++record.Replans > c_MaxReplans)
			{
				m_Crowd->resetMoveTarget(record.Index);
				record.Status = NavAgentStatus::NoPath;
				record.Finished = true;
				continue;
			}
			record.NeedsRequest = true;
		}
	}

	void NavAgentCrowd::Step(Scene& scene, const Ref<const NavMeshQuery>& navMesh, uint64_t generation, float timestep)
	{
		SyncAgents(scene);
		if (!navMesh)
		{
			// No mesh (not baked, loading, replaced by one Detour refused): the agents wait where they are; those that arrived
			// or gave up keep saying so.
			DestroyCrowd();
			for (auto& [handle, record] : m_Agents)
			{
				if (record.Stopped)
					record.Status = NavAgentStatus::Stopped;
				else if (!record.HasDestination)
					record.Status = NavAgentStatus::Idle;
				else if (!record.Finished)
					record.Status = NavAgentStatus::Pending;
			}
			return;
		}
		if (m_Order.empty())
			return;

		float maxRadius = 0.0f;
		for (const auto& [handle, record] : m_Agents)
			maxRadius = std::max(maxRadius, MakeParams(record.Settings).radius);
		// Room for every agent the scene has, enabled or not, so that enabling or spawning a few does not make the crowd anew.
		const uint32_t agents = static_cast<uint32_t>(std::max<size_t>(m_Order.size(), scene.GetRegistry().storage<NavAgentComponent>().size()));
		if (!EnsureCrowd(navMesh, generation, agents, maxRadius))
			return;
		const NavMeshQuery& mesh = *navMesh;

		ReadPositions(scene, mesh);
		FollowDoors(mesh);
		FollowTargets(scene);
		RequestDestinations(mesh);
		LimitApproachSpeeds();
		if (timestep > 0.0f)
			m_Crowd->update(timestep, nullptr);
		MoveEntities(scene, timestep);
		UpdateStatuses(timestep);
	}

	bool NavAgentCrowd::HasAgent(Scene& scene, Entity entity) const
	{
		return IsAgent(scene, entity);
	}

	bool NavAgentCrowd::SetDestination(Scene& scene, Entity entity, const glm::vec3& destination)
	{
		AgentRecord* record = IsFinite(destination) ? EnsureRecord(scene, entity) : nullptr;
		if (!record)
			return false;
		record->HasDestination = true;
		record->Door = UUID::Null();
		record->Destination = destination;
		record->FromTarget = false;
		record->Finished = false;
		record->NeedsRequest = !record->Stopped;
		record->Planned = false;
		record->Replans = 0;
		if (!record->Stopped)
			record->Status = NavAgentStatus::Pending;
		// A Target takes over again once it moves from where it is now.
		if (record->Settings.Target.IsValid())
		{
			const Entity target = scene.GetEntityByUUID(record->Settings.Target);
			if (target)
			{
				record->TargetGoal = glm::vec3(scene.GetWorldTransform(target)[3]);
				record->TargetKnown = true;
			}
		}
		return true;
	}

	bool NavAgentCrowd::Stop(Scene& scene, Entity entity)
	{
		AgentRecord* record = EnsureRecord(scene, entity);
		if (!record)
			return false;
		record->Stopped = true;
		record->Door = UUID::Null();
		record->NeedsRequest = false;
		record->Status = NavAgentStatus::Stopped;
		if (record->Index >= 0 && m_Crowd)
			m_Crowd->resetMoveTarget(record->Index);
		return true;
	}

	bool NavAgentCrowd::Resume(Scene& scene, Entity entity)
	{
		AgentRecord* record = EnsureRecord(scene, entity);
		if (!record)
			return false;
		if (record->Stopped)
		{
			record->Stopped = false;
			record->Finished = false;
			record->NeedsRequest = record->HasDestination;
			record->Replans = 0;
			record->Status = record->HasDestination ? NavAgentStatus::Pending : NavAgentStatus::Idle;
		}
		return true;
	}

	bool NavAgentCrowd::Warp(Scene& scene, const Ref<const NavMeshQuery>& navMesh, uint64_t generation, Entity entity, const glm::vec3& position)
	{
		AgentRecord* record = IsFinite(position) && navMesh ? EnsureRecord(scene, entity) : nullptr;
		if (!record)
			return false;
		// The crowd was made on another mesh (the asset was replaced since the last step): its agents are placed on this one
		// at the next step, where this agent then is.
		if (m_Crowd && m_CrowdGeneration != generation)
			DestroyCrowd();
		dtQueryFilter filter;
		filter.setExcludeFlags(c_NavDoorShutFlag);
		dtPolyRef reference = 0;
		glm::vec3 nearest(0.0f);
		navMesh->GetDetourQuery()->findNearestPoly(&position.x, &NavMeshQuery::c_SearchHalfExtents.x, &filter, &reference, &nearest.x);
		if (!reference)
			return false;

		ICharacterControl* characters = scene.GetService<ICharacterControl>();
		if (record->Mode == MoveMode::CharacterController && characters && characters->HasCharacterController(entity))
		{
			if (!characters->TeleportCharacter(entity, nearest))
				return false;
		}
		else
		{
			glm::mat4 world = scene.GetWorldTransform(entity);
			world[3] = glm::vec4(nearest, 1.0f);
			if (!scene.SetWorldTransform(entity, world))
				return false;
		}
		scene.BreakInterpolation(entity);
		record->Position = nearest;
		LeaveDoor(*record);
		if (record->Index >= 0 && m_Crowd)
		{
			RemoveFromCrowd(*record);
			PlaceAgent(*record, nearest);
		}
		record->NeedsRequest = WantsPath(*record);
		return true;
	}

	std::optional<NavAgentState> NavAgentCrowd::GetState(Scene& scene, Entity entity) const
	{
		if (!IsAgent(scene, entity))
			return std::nullopt;
		NavAgentState state;
		const AgentRecord* record = FindRecord(scene, entity);
		if (!record)
			return state;
		state.Status = record->Status;
		state.HasDestination = record->HasDestination;
		state.Door = record->Door;
		state.Destination = record->Planned ? record->PlannedDestination : record->Destination;
		if (record->Index >= 0 && m_Crowd)
		{
			const dtCrowdAgent* agent = m_Crowd->getAgent(record->Index);
			state.Velocity = ToVector(agent->vel);
			state.DesiredVelocity = ToVector(agent->dvel);
			state.OffMesh = agent->state == DT_CROWDAGENT_STATE_INVALID;
		}
		if (record->HasDestination && record->Status != NavAgentStatus::Arrived && record->Status != NavAgentStatus::Waiting)
			state.RemainingDistance = GetRemainingDistance(*record);
		return state;
	}

	bool NavAgentCrowd::GetPath(Scene& scene, Entity entity, std::vector<glm::vec3>& outCorners) const
	{
		outCorners.clear();
		if (!IsAgent(scene, entity))
			return false;
		const AgentRecord* record = FindRecord(scene, entity);
		if (!record || record->Index < 0 || !m_Crowd)
			return true;
		const dtCrowdAgent* agent = m_Crowd->getAgent(record->Index);
		if (agent->state != DT_CROWDAGENT_STATE_WALKING || agent->targetState != DT_CROWDAGENT_TARGET_VALID || agent->corridor.getPathCount() == 0)
			return true;

		constexpr int c_MaxCorners = static_cast<int>(INavigationQueries::c_MaxPathPoints);
		float points[c_MaxCorners * 3];
		int count = 0;
		const dtStatus status = m_Crowd->getNavMeshQuery()->findStraightPath(agent->corridor.getPos(), agent->corridor.getTarget(), agent->corridor.getPath(),
			agent->corridor.getPathCount(), points, nullptr, nullptr, &count, c_MaxCorners);
		if (dtStatusFailed(status))
			return true;
		outCorners.reserve(static_cast<size_t>(count));
		for (int index = 0; index < count; index++)
			outCorners.push_back(ToVector(&points[index * 3]));
		return true;
	}

}
