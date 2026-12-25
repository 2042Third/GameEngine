// A place that saves the game when the player walks into it, on the "Save Point" prefab: a trigger box, which nobody sees and
// nothing bumps into (scale it to the place). The player respawns here from then on, unless SetsRespawn is off. The level
// needs a "Save Game" prefab, which writes the save.

#include "FirstPerson.h"
#include "FirstPersonPlayer.h"
#include "SaveGame.h"

using namespace Strata;

class SavePoint : public Script
{
public:
	bool SetsRespawn = true;         // Respawn (falling off the world, holding R) returns here from now on
	bool Once = false;               // Save only the first time
	int32_t TimesSaved = 0;          // To look at while the game runs (the regression test reads it)

	void OnTriggerEnter(const Collision& collision) override
	{
		SaveGame* game = SaveGame::Find();
		if (!game)
		{
			Log::Warn("FirstPerson: ", GetEntity().GetName(), " saves nothing: the level has no Save Game prefab (Prefabs/SaveGame)");
			return;
		}
		const Entity player = game->GetPlayer();
		if (collision.Other != player || (Once && TimesSaved > 0) || game->HasJustRestored() || FirstPerson::IsDemo())
			return;
		if (FirstPersonPlayer* script = player.GetScript<FirstPersonPlayer>(); script && SetsRespawn)
		{
			script->SpawnPosition = player.GetTransform().GetWorldPosition();
			script->SpawnYaw = script->Yaw;
		}
		if (game->Save())
			TimesSaved++;
	}
};

ST_SCRIPT_CLASS(SavePoint)
{
	ST_SCRIPT_FIELD(SetsRespawn);
	ST_SCRIPT_FIELD(Once);
	ST_SCRIPT_FIELD(TimesSaved);
}
