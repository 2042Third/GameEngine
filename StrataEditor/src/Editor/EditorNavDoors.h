#pragma once

#include <Strata/Core/UUID.h>
#include <Strata/Navigation/NavMeshAsset.h>
#include <Strata/Scene/Entity.h>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	class EditorContext;
	class Scene;

	// What the navigation mesh makes of a Nav Door (navigation.status and the door's Inspector).
	enum class NavDoorState : uint8_t
	{
		Shut = 0,    // Agents go round it or wait
		Open,        // Agents walk through
		Inactive,    // Its entity is: its doorway is open
		NoSurface,   // The scene has no NavMesh Surface
		NotBaked,    // The surface has no navigation mesh yet
		Loading,     // Its asset is loading
		Failed,      // Its asset could not be loaded
		NoSize,      // The box is flat or not a number
		OutOfBounds, // Outside the surface's bounds
		New,         // Made since the bake
		Changed,     // Moved or resized since the bake
		Beside,      // Agents pass beside it: the box does not span the doorway
		Blocked,     // Something static stands in the doorway
		OtherHeight, // The ground is above or below the box
		NoGround,    // No walkable ground under the box
		TooMany      // Its tile holds no more doors
	};

	// "shut", "open", "inactive", "noSurface"...
	const char* NavDoorStateToString(NavDoorState state);

	struct NavDoorReport
	{
		NavDoorState State = NavDoorState::Shut;
		std::string Text;      // For the person: what agents do at the door or, when that is not what they want, what to do
		bool Problem = false;  // Something to put right
		bool NeedsBake = false; // The next bake puts it right
	};

	// What an active or inactive entity's NavDoor is to the navigation mesh of the scene shown, as both are now. Requests the
	// mesh, never blocking. While the scene plays, a door that swung is not a changed one.
	NavDoorReport DescribeNavDoor(const EditorContext& context, Scene& scene, Entity door);

	// The active doors a new bake of the surface would mark elsewhere than its navigation mesh has them, or that it does not have.
	uint32_t CountChangedNavDoors(Scene& scene, Entity surface, const NavMeshAsset& navMesh);

	struct BakedDoorName
	{
		UUID ID = UUID::Null();
		std::string Name;
	};
	// What is wrong with the doors a bake was given, one warning for each reason. Doors past what a tile holds are the bake's own
	// warning (NavMeshBakeResult::Warnings).
	std::vector<std::string> DescribeBakedDoors(const NavMeshAsset& navMesh, std::span<const BakedDoorName> doors);

	// Sets the box (Size and Offset) of a Nav Door to what its entity shows (its mesh, else its colliders; without either, those of
	// the entities below it) in the entity's space. False, with the reason, when there is nothing to fit to. The caller records the
	// undo step and signals the change.
	bool FitNavDoor(const Scene& scene, Entity door, std::string* outError = nullptr);

}
