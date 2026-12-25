#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/UUID.h"
#include "Strata/Math/AABB.h"
#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Scene/Entity.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace Strata
{

	struct NavDoorShape;
	struct StaticGeometryShape;

	// The Navigation module's surface (registered by RegisterNavigationComponents): what the scene's navigation mesh is baked
	// for and from, and the baked NavMesh asset. One per scene: the active one of the lowest UUID counts.
	struct NavMeshSurfaceComponent
	{
		AssetHandle NavMesh = UUID::Null(); // The baked NavMesh asset (".stnavmesh"); the editor's first bake sets it
		float AgentRadius = 0.3f;           // m: walls are kept this far from the walkable surface's edge
		float AgentHeight = 1.8f;           // m: the lowest overhang an agent passes under
		float MaxClimb = 0.35f;             // m: the highest step an agent walks up (a character controller's StepHeight)
		float MaxSlope = 45.0f;             // Degrees (a character controller's MaxSlopeDegrees)
		float CellSize = 0.15f;             // m: voxel width
		float CellHeight = 0.1f;            // m: voxel height
		float TileSize = 30.0f;             // m: side of a tile (200 cells of the default 0.15 m)
		float MinRegionArea = 1.0f;         // m^2: walkable islands smaller than this are dropped (tabletops)
		float DetailSampleDistance = 1.0f;  // m: height samples of the detail mesh (stairs, ramps); 0: none
		float DetailMaxError = 0.1f;        // m: how far the detail mesh may leave the surface
		uint32_t IncludeLayers = 0xFFFFFFFFu; // Collision layers whose static colliders count
		bool UseBounds = false;             // Bake only inside BoundsSize around the entity (else all static geometry)
		glm::vec3 BoundsSize = glm::vec3(50.0f, 20.0f, 50.0f); // m: the box's size, along the world's axes

		// The bake settings the component describes.
		NavMeshBuildSettings GetBuildSettings() const;
		// The box a bake is limited to, around the entity's world position (not valid when UseBounds is off).
		AABB GetBakeBounds(const glm::vec3& position) const;
	};

	// How a NavAgent moves its entity.
	enum class NavAgentMovement : uint8_t
	{
		Auto = 0,            // CharacterController when the entity has one, else Transform
		CharacterController, // Walks its Character Controller with the steered velocity: physics moves it (steps, slopes, gravity)
		Transform,           // Moves the entity's position along the navigation mesh itself
		Manual               // Moves nothing: scripts read the desired velocity (root motion, vehicles)
	};

	// How carefully a NavAgent steers around the agents near it (Detour's obstacle avoidance profiles, as the Detour demo's).
	enum class NavAvoidance : uint8_t
	{
		None = 0, // Walks into others (separation still keeps them apart)
		Low,
		Medium,
		High
	};

	// The Navigation module's agent: steers its entity along the surface's navigation mesh to a destination (scripts:
	// NavAgent::SetDestination) or after a Target entity, around the other agents.
	struct NavAgentComponent
	{
		bool Enabled = true;                               // A disabled agent is out of the crowd and moves nothing
		NavAgentMovement Movement = NavAgentMovement::Auto;
		float Radius = 0.3f;                               // m: how much room it keeps from other agents
		float Height = 1.8f;                               // m
		float MaxSpeed = 3.5f;                             // m/s
		float Acceleration = 8.0f;                         // m/s^2
		float StoppingDistance = 0.2f;                     // m: it has arrived this close to its destination
		bool AutoRotate = true;                            // Turns its entity about the world's up axis toward where it walks
		float TurnSpeed = 540.0f;                          // Degrees per second
		UUID Target = UUID::Null();                        // An entity it follows (none: it walks to the destination scripts give)
		float RepathDistance = 0.5f;                       // m the target moves before the agent plans anew
		NavAvoidance Avoidance = NavAvoidance::Medium;
		float SeparationWeight = 2.0f;                     // How hard it keeps apart from agents close to it; 0: not at all
	};

	// The Navigation module's door: the bake marks the polygons its box stands on, and while Open is false no path crosses them:
	// agents go round, or wait in front of it (NavAgentStatus::Waiting) and walk on once it opens. The game sets Open (a door's
	// script, from what its hinge does); Navigation never looks at the physics of the door. A door that is destroyed or
	// deactivated is open; one made since the bake is unknown to the mesh until the next.
	struct NavDoorComponent
	{
		bool Open = false;
		glm::vec3 Size = glm::vec3(1.0f, 2.1f, 0.1f); // m along the entity's axes: the shut door, across its whole doorway
		glm::vec3 Offset = glm::vec3(0.0f);           // m: the box's center from the entity's origin
		float WaitDistance = 0.0f;                    // m agents that wait keep from it (a door that swings toward them: its width)

		static constexpr float c_MinSize = 0.01f;
		static constexpr float c_MaxSize = 1000.0f;
		static constexpr float c_MaxWaitDistance = 100.0f;
		// WaitDistance as agents keep it (within its range; not finite: 0).
		float GetWaitDistance() const;
	};

	// The door as a running or edited scene has it now: null for one that is gone (destroyed, inactive, without its component),
	// whose doorway is open.
	const NavDoorComponent* FindActiveNavDoor(Scene& scene, UUID door);

	// A door's box as it stands now, or nothing without a NavDoor or for a box that is not finite.
	std::optional<NavDoorShape> GetNavDoorShape(Scene& scene, Entity door);
	AABB GetNavDoorBounds(const NavDoorShape& door);

	// Takes the doors themselves out of what a bake walls up: the shapes of a door's entity and of those below it that are no wider
	// and no taller than its box (a door's collider without a Rigid Body is static). What reaches past the box stays: a frame.
	void LeaveOutNavDoors(Scene& scene, std::span<const NavDoorShape> doors, std::vector<StaticGeometryShape>& shapes);

	// The scene's doors as a bake marks them: every active entity with a NavDoor whose box touches `bounds` (not valid:
	// everywhere), as it stands now, which should be shut.
	void GatherNavDoors(Scene& scene, const AABB& bounds, std::vector<NavDoorShape>& outDoors);

	// The scene's surface: the active entity of the lowest UUID with a NavMeshSurface (an invalid entity when there is none).
	// `outSurfaces`, when given, receives how many active surfaces the scene has.
	Entity FindNavMeshSurface(Scene& scene, uint32_t* outSurfaces = nullptr);

	void RegisterNavigationComponents();

}
