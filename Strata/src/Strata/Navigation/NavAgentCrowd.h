#pragma once

#include "Strata/Core/Base.h"
#include "Strata/Core/UUID.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Scene/SceneServices.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

class dtCrowd;

namespace Strata
{

	class NavMeshQuery;
	class Scene;

	// The agents of a running scene (entities with an active, enabled NavAgentComponent) steered by Detour's crowd on the
	// scene's navigation mesh: the NavigationSystem's half that moves things. Step runs once per fixed step, on the main
	// thread, with every agent in entity UUID order, so the same scene steers the same way in every run.
	//
	// Detour's crowd plans, steers and moves its own copy of each agent's position; the entity is where the agent really is:
	// each step starts by moving the crowd's copy to the entity's position (dtPathCorridor::movePosition), so an agent its
	// Character Controller walks (or a wall stopped, or a body pushed) never drifts from its body, and ends by moving the
	// entity (Transform agents), giving its Character Controller the steered velocity, or nothing (Manual).
	class NavAgentCrowd
	{
	public:
		NavAgentCrowd();
		~NavAgentCrowd();

		NavAgentCrowd(const NavAgentCrowd&) = delete;
		NavAgentCrowd& operator=(const NavAgentCrowd&) = delete;

		// One fixed step of `timestep` seconds on the scene's navigation mesh (null while there is none: agents wait);
		// `generation` names the mesh (NavMeshQueryCache::GetGeneration): another one makes the crowd anew. The crowd keeps the
		// mesh it was made on alive until then, so that nothing it reads (Warp, GetPath) is freed under it.
		void Step(Scene& scene, const Ref<const NavMeshQuery>& navMesh, uint64_t generation, float timestep);
		void Clear();

		bool HasAgent(Scene& scene, Entity entity) const;
		bool SetDestination(Scene& scene, Entity entity, const glm::vec3& destination);
		bool Stop(Scene& scene, Entity entity);
		bool Resume(Scene& scene, Entity entity);
		// On a mesh of another generation than the crowd's, the crowd is made anew first (at the next step).
		bool Warp(Scene& scene, const Ref<const NavMeshQuery>& navMesh, uint64_t generation, Entity entity, const glm::vec3& position);
		std::optional<NavAgentState> GetState(Scene& scene, Entity entity) const;
		bool GetPath(Scene& scene, Entity entity, std::vector<glm::vec3>& outCorners) const;

		uint32_t GetAgentCount() const { return static_cast<uint32_t>(m_Agents.size()); }
		uint32_t GetCapacity() const { return m_Capacity; }

		// Seconds an agent walking its Character Controller may make less than a tenth of the progress it steers for before it
		// plans anew; after c_MaxReplans plans in a row it gives up (NoPath).
		static constexpr float c_StuckWindow = 1.0f;
		static constexpr uint32_t c_MaxReplans = 3;
		// Agents that come to a shut door others already wait at do not reach their place in front of it: one that hardly moved
		// for c_StuckWindow within this many meters of it waits where it is.
		static constexpr float c_DoorQueueDistance = 4.0f;
		// An entity moved farther than this from where the crowd had it was teleported: the agent is placed anew.
		static constexpr float c_TeleportDistance = 2.0f;
	private:
		enum class MoveMode : uint8_t
		{
			CharacterController,
			Transform,
			Manual
		};

		struct AgentRecord
		{
			UUID ID = UUID::Null();
			int32_t Index = -1;                   // In the crowd (-1: not in it, no mesh or no room yet)
			MoveMode Mode = MoveMode::Transform;
			NavAgentComponent Settings;           // As last applied to the crowd
			bool Seen = false;                    // Scratch of the step's sync

			bool HasDestination = false;
			glm::vec3 Destination = glm::vec3(0.0f); // As given (from a Target: where the target was)
			bool FromTarget = false;              // The destination is the Target's position
			bool NeedsRequest = false;            // Plan the destination at the next chance
			bool Stopped = false;
			// Arrived, or gave up (NoPath): nothing is planned until a new destination, Resume or the Target moving, however the
			// agent is placed again (the crowd grows or is made anew, a teleport, Warp).
			bool Finished = false;
			NavAgentStatus Status = NavAgentStatus::Idle;
			glm::vec3 PlannedDestination = glm::vec3(0.0f); // Snapped to the mesh
			bool Planned = false;                 // PlannedDestination is the destination's point on the mesh
			// The shut door in the way: the crowd walks the agent to the place in front of it (NavMeshQuery::FindDoorInTheWay),
			// not to its destination. Null without one.
			UUID Door = UUID::Null();
			glm::vec3 TargetGoal = glm::vec3(0.0f); // Where the Target was when the agent last planned for it (or was given a destination)
			bool TargetKnown = false;
			// How far from the Target's position the agent touches it, as of this step: the Target's footprint toward the agent
			// plus the agent's own toward the Target (FindTargetReach). 0 for a Target without one: it is reached at its
			// position.
			float TargetReach = 0.0f;
			bool SpeedLimited = false;            // LimitApproachSpeeds slowed it in the crowd
			glm::vec3 Position = glm::vec3(0.0f); // The entity's world position as of the step's start
			// Braked with nowhere to go: the crowd leaves the entity to scripts. A new agent has never moved its entity.
			bool AtRest = true;

			// Stuck detection (Character Controller agents).
			float WindowTime = 0.0f;
			float WindowExpected = 0.0f;          // Meters the steered velocity asked for in the window
			float WindowSpeed = 0.0f;             // Meters its MaxSpeed would have covered in the window
			glm::vec3 WindowStart = glm::vec3(0.0f);
			uint32_t Replans = 0;
		};

		bool EnsureCrowd(const Ref<const NavMeshQuery>& navMesh, uint64_t generation, uint32_t agents, float maxRadius);
		void SyncAgents(Scene& scene);
		void PlaceAgent(AgentRecord& record, const glm::vec3& position);
		// Whether the agent plans its destination once it is placed (again).
		static bool WantsPath(const AgentRecord& record) { return record.HasDestination && !record.Stopped && !record.Finished; }
		// Forgets the shut door the agent walked to or waited at: it plans its way anew from where it is.
		static void LeaveDoor(AgentRecord& record);
		static void ResetWindow(AgentRecord& record, const glm::vec3& position);
		// Doors shut or opened since the last step: agents on their way or at a door plan anew.
		void FollowDoors(const NavMeshQuery& navMesh);
		void RemoveFromCrowd(AgentRecord& record);
		void ReadPositions(Scene& scene, const NavMeshQuery& navMesh);
		void FollowTargets(Scene& scene);
		// How far the agent of `record` stands from `target`'s position (`targetPosition`) when the two touch, across the ground
		// along the line between them: the target's footprint toward the agent (its solid collision,
		// IPhysicsQueries::FindFootprintDistance, else its NavAgent radius) plus the agent's own toward the target (the larger of
		// its collision's and its NavAgent radius). 0 when the target has no footprint.
		float FindTargetReach(Scene& scene, Entity agent, Entity target, const glm::vec3& targetPosition, const AgentRecord& record) const;
		// Following a Target with a footprint: the distance left counts to where the two touch (to the door, while one is shut
		// in the way).
		static bool HasTargetReach(const AgentRecord& record) { return record.FromTarget && record.TargetReach > 0.0f && !record.Door.IsValid(); }
		void RequestDestinations(const NavMeshQuery& navMesh);
		// Slows agents walking up to a Target with a footprint so that they can stop where they touch it: Detour slows down
		// for the destination (the Target's position) only within two of its radii, which is too late to brake before the
		// footprints meet. Each agent's crowd speed is its MaxSpeed, or less while it approaches such a Target.
		void LimitApproachSpeeds();
		void MoveEntities(Scene& scene, float timestep);
		void UpdateStatuses(float timestep);
		void DestroyCrowd();
		// Along the path to the destination; following a Target with a footprint, to where the agent touches it.
		float GetRemainingDistance(const AgentRecord& record) const;
		// The record of an entity that is an agent (made at once for one added since the last step), or null.
		AgentRecord* EnsureRecord(Scene& scene, Entity entity);
		const AgentRecord* FindRecord(Scene& scene, Entity entity) const;
		static bool IsAgent(Scene& scene, Entity entity);
		static MoveMode ResolveMode(Scene& scene, Entity entity, const NavAgentComponent& component);

		dtCrowd* m_Crowd = nullptr;
		Ref<const NavMeshQuery> m_CrowdMesh;      // The mesh m_Crowd was made on, alive while the crowd reads it
		uint64_t m_CrowdGeneration = 0;           // The mesh m_Crowd was made for
		uint64_t m_DoorRevision = 0;              // Of its doors, as the agents' ways were planned
		uint32_t m_Capacity = 0;
		float m_MaxRadius = 0.0f;

		std::unordered_map<entt::entity, AgentRecord> m_Agents;
		std::vector<std::pair<UUID, entt::entity>> m_Order; // The agents in UUID order (rebuilt by each step's sync)
		std::vector<entt::entity> m_Removed;                // Scratch of the sync
	};

}
