#include "SaveGame.h"

#include "Door.h"
#include "FirstPerson.h"
#include "FirstPersonPlayer.h"
#include "HUD.h"
#include "Lever.h"

#include <optional>
#include <string_view>

using namespace Strata;

namespace
{
	constexpr std::string_view c_SaveFile = "Progress";

	// The main menu's Continue, on its way to the level: kept in the script module while the scenes switch.
	bool s_Continue = false;

	// An entity's own key in the save: the entities a scene was made with keep their IDs in every run.
	std::string MakeKey(const char* what, Entity entity)
	{
		return std::string(what) + " " + std::to_string(entity.GetID());
	}
}

SaveGame* SaveGame::Find()
{
	const Entity entity = Scene::FindEntityByName("Save Game");
	return entity.IsValid() ? entity.GetScript<SaveGame>() : nullptr;
}

bool SaveGame::HasSave()
{
	SaveData save;
	return save.Read(c_SaveFile);
}

bool SaveGame::Continue()
{
	SaveData save;
	if (!save.Read(c_SaveFile))
		return false;
	const AssetHandle level(static_cast<uint64_t>(save.GetInt("Level", 0)));
	if (!Game::LoadScene(level))
		return false;
	s_Continue = true;
	return true;
}

void SaveGame::BeginNewGame()
{
	s_Continue = false;
}

Entity SaveGame::GetPlayer() const
{
	return Player.IsValid() ? Player : Scene::FindEntityByName("Player");
}

void SaveGame::OnCreate()
{
	FindPlaced();
}

void SaveGame::OnReload()
{
	// The reload forgot which entities the level began with. Those that are gone already count as never there: after such a
	// reload (only the editor does it) a later Continue brings them back.
	FindPlaced();
	m_Started = true;
}

void SaveGame::OnUpdate(float deltaTime)
{
	m_Age += deltaTime;
	if (m_Started)
		return;
	// In the first update rather than in OnCreate: every script of the level is ready then (the doors know their hinges).
	m_Started = true;
	const bool wanted = s_Continue;
	s_Continue = false;
	if (wanted)
		Restore();
}

void SaveGame::FindPlaced()
{
	m_Placed = Scene::FindEntitiesByTag(SavedTag);
}

bool SaveGame::Save()
{
	if (FirstPerson::IsDemo())
		return false;
	const AssetHandle level = Game::GetScene();
	if (!level)
	{
		Log::Warn("FirstPerson: nothing is saved in a scene that has no file yet (File > Save Scene)");
		return false;
	}

	SaveData save;
	save.SetInt("Level", static_cast<int64_t>(level.ID));
	const Entity player = GetPlayer();
	if (player.IsValid())
	{
		save.RecordEntity(player);
		// The first-person player turns itself every frame from these.
		if (const FirstPersonPlayer* script = player.GetScript<FirstPersonPlayer>())
		{
			save.SetFloat("Yaw", script->Yaw);
			save.SetFloat("Pitch", script->Pitch);
			save.SetVector("SpawnPosition", script->SpawnPosition);
			save.SetFloat("SpawnYaw", script->SpawnYaw);
		}
	}
	for (const Entity entity : Scene::FindEntitiesByTag(SavedTag))
	{
		save.RecordEntity(entity);
		if (const Door* door = entity.GetScript<Door>())
		{
			save.SetInt(MakeKey("DoorOpen", entity), door->IsOpen ? 1 : 0);
			save.SetInt(MakeKey("DoorLocked", entity), door->IsLocked() ? 1 : 0);
		}
		if (const Lever* lever = entity.GetScript<Lever>())
			save.SetInt(MakeKey("LeverOn", entity), lever->Wanted ? 1 : 0);
	}
	for (const Entity entity : m_Placed)
	{
		if (!entity.IsValid())
			save.SetInt(MakeKey("Gone", entity), 1);
	}

	HUD* hud = HUD::Find();
	if (!save.Write(c_SaveFile))
	{
		Log::Warn("FirstPerson: the game could not be saved");
		if (hud)
			hud->ShowMessage("The game could not be saved");
		return false;
	}
	Saves++;
	if (hud)
		hud->ShowMessage("Game saved");
	Log::Info("FirstPerson: game saved");
	return true;
}

void SaveGame::Leave()
{
	if (SaveOnLeave)
		Save();
}

void SaveGame::Restore()
{
	SaveData save;
	// The save of another level (a level loaded by a script while Continue was on its way) says nothing about this one.
	if (!save.Read(c_SaveFile) || AssetHandle(static_cast<uint64_t>(save.GetInt("Level", 0))) != Game::GetScene())
		return;
	Restored = true;
	const std::vector<Entity> saved = Scene::FindEntitiesByTag(SavedTag);
	// The levers before the doors: a lever locks and unlocks its door.
	for (const Entity entity : saved)
	{
		Lever* lever = entity.GetScript<Lever>();
		if (const std::optional<int64_t> on = save.GetInt(MakeKey("LeverOn", entity)); lever && on)
			lever->Restore(*on != 0);
	}
	for (const Entity entity : saved)
	{
		Door* door = entity.GetScript<Door>();
		if (const std::optional<int64_t> open = save.GetInt(MakeKey("DoorOpen", entity)); door && open)
			door->Restore(*open != 0, save.GetInt(MakeKey("DoorLocked", entity), 0) != 0);
	}
	// Everything where it was, the player too. What the level got since the save stays as it was made.
	save.RestoreEntities();
	for (const Entity entity : saved)
	{
		if (save.Has(MakeKey("Gone", entity)))
			entity.Destroy();
	}
	const Entity player = GetPlayer();
	if (FirstPersonPlayer* script = player.IsValid() ? player.GetScript<FirstPersonPlayer>() : nullptr)
	{
		script->Yaw = save.GetFloat("Yaw", script->Yaw);
		script->Pitch = save.GetFloat("Pitch", script->Pitch);
		script->SpawnPosition = save.GetVector("SpawnPosition", script->SpawnPosition);
		script->SpawnYaw = save.GetFloat("SpawnYaw", script->SpawnYaw);
	}
	Log::Info("FirstPerson: the saved game goes on");
}

ST_SCRIPT_CLASS(SaveGame)
{
	ST_SCRIPT_FIELD(Player);
	ST_SCRIPT_FIELD(SavedTag);
	ST_SCRIPT_FIELD(SaveOnLeave);
	ST_SCRIPT_FIELD(Saves);
	ST_SCRIPT_FIELD(Restored);
}
