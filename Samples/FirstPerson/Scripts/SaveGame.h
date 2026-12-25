#pragma once

#include "StrataScript/StrataScript.h"

#include <string>
#include <vector>

// The game's save, on the "Save Game" prefab: put one into every level. It keeps one save file, "Progress": the level the
// player is in, where they stand and look, where they respawn, and every entity with the tag SavedTag as it is (its place,
// whether it is active, whether it is gone; of a Door and a Lever also how they stand). It is written where a SavePoint
// says and when the player leaves through the pause menu; the main menu's Continue loads the level and puts it all back.
//
// What a script of your own must remember (health, keys, an objective) belongs into the save beside the doors: write it in
// Save, read it in Restore (SaveData: SetInt, SetFloat, SetString, SetVector and their Get functions).
class SaveGame : public Strata::Script
{
public:
	Strata::Entity Player;              // Whose place is kept (none: the entity named "Player")
	std::string SavedTag = "Saved";     // The tag of the entities whose state the save keeps
	bool SaveOnLeave = true;            // Save when the player leaves through the pause menu (Main Menu, Quit)
	int32_t Saves = 0;                  // Times the game was saved (the regression test reads these)
	bool Restored = false;              // This level began from the save

	void OnCreate() override;
	void OnReload() override;
	void OnUpdate(float deltaTime) override;

	// Writes the save and tells the player ("Game saved"). False, saying so, when it could not be written, and in the main
	// menu's demo, which never saves.
	bool Save();
	// What the pause menu calls before it leaves the level: Save, unless SaveOnLeave is off.
	void Leave();
	Strata::Entity GetPlayer() const;
	// The level began from the save a moment ago: a save point the player stands in need not save again.
	bool HasJustRestored() const { return Restored && m_Age < 1.0f; }

	// The level's entity named "Save Game"; null without one.
	static SaveGame* Find();
	// Whether there is a save that can be read (none yet, or a damaged one: false).
	static bool HasSave();
	// Loads the saved level, whose Save Game then restores it. False without a save or when the project has no such level.
	static bool Continue();
	// The next level starts as it was made (the main menu's Play); the save stays until the game saves again.
	static void BeginNewGame();
private:
	void Restore();
	void FindPlaced();
	std::vector<Strata::Entity> m_Placed; // The tagged entities the level began with: those that are gone by a save stay gone
	bool m_Started = false;
	float m_Age = 0.0f;                 // Seconds since the level began
};
