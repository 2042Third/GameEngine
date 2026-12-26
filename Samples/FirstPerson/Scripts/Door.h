#pragma once

#include "StrataScript/StrataScript.h"

#include <string>

// A door on a physics hinge, on the door's body (a dynamic RigidBody whose child holds the HingeJoint). The hinge's spring
// pulls it to its target: Use (the player's Interact) moves the target between shut (0) and OpenAngle, so the door swings
// and the player can still push it or block it. A locked door's limits hold it shut; Lock waits until it is shut.
// The Nav Door beside it tells navigation agents (enemies) whether they fit through: they go round a shut door or wait in
// front of it. One that may open doors calls Use on the door it waits at (NavAgent::GetDoor).
class Door : public Strata::Script
{
public:
	Strata::Entity Hinge;              // The HingeJoint's entity (none: the first child with one)
	float OpenAngle = 95.0f;           // Degrees about the hinge's axis (its sign is the way the door opens)
	bool Locked = false;
	bool LockPending = false;          // Locking once it is shut (a field: a hot reload keeps it)
	bool IsOpen = false;               // What the player asked for last
	std::string LockedPrompt = "Locked"; // What the player's prompt says while it is locked (say how to open it)
	Strata::AssetHandle OpenSound;
	Strata::AssetHandle LockedSound;
	float Angle = 0.0f;                // Degrees, as of the latest update (the regression test reads it)
	int32_t Uses = 0;

	void OnCreate() override;
	void OnReload() override;
	void OnUpdate(float deltaTime) override;

	// What Interact would do, for the player's prompt.
	std::string GetPrompt() const;
	// Locked, or locking once it is shut.
	bool IsLocked() const { return Locked || LockPending; }
	void Use();
	// Unlocks at once; locks once the door is shut (it closes first when it was open).
	void SetLocked(bool locked);
	// How it stood when the game was saved (SaveGame puts its body back itself).
	void Restore(bool open, bool locked);
private:
	void FindHinge();
	void ApplyLimits();
	void ReadNavigation();
	void UpdateNavigation();
	Strata::Entity m_HingeEntity;
	bool m_Passable = false; // What the Nav Door's Open says
};
