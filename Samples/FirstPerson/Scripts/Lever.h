#pragma once

#include "StrataScript/StrataScript.h"

#include <string>

// A lever on a physics hinge, on the handle's body (a dynamic RigidBody whose child holds the HingeJoint). Use (the
// player's Interact) moves the hinge spring's target between OffAngle and OnAngle; the lever counts as on once the handle
// itself got within ThrowAngle of OnAngle, so what it switches follows the physics: a handle held back switches nothing.
// It unlocks its Door while on and locks it again (once shut) when it goes off.
class Lever : public Strata::Script
{
public:
	Strata::Entity Hinge;              // The HingeJoint's entity (none: the first child with one)
	Strata::Entity Door;               // An entity with a Door script, unlocked while the lever is on
	float OffAngle = -35.0f;           // Degrees about the hinge's axis
	float OnAngle = 35.0f;
	float ThrowAngle = 15.0f;          // How near OnAngle (or OffAngle) the handle must come to switch
	bool On = false;                   // Where the handle stands, as of the latest update
	bool Wanted = false;               // Where the player last put it
	Strata::AssetHandle UseSound;
	float Angle = 0.0f;                // Degrees, as of the latest update (the regression test reads it)
	int32_t Uses = 0;

	void OnCreate() override;
	void OnReload() override;
	void OnUpdate(float deltaTime) override;

	// What Interact would do, for the player's prompt.
	std::string GetPrompt() const;
	void Use();
	// How it stood when the game was saved (SaveGame puts its handle back itself).
	void Restore(bool on);
private:
	void FindHinge();
	// Locks or unlocks the door; announce logs the change (not the starting state).
	void Switch(bool on, bool announce);
	Strata::Entity m_HingeEntity;
};
