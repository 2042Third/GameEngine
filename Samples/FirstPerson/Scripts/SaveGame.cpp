#include "SaveGame.h"

#include "Door.h"
#include "FirstPerson.h"
#include "FirstPersonPlayer.h"
#include "HUD.h"
#include "Lever.h"

#include <algorithm>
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

	AssetHandle GetLevel(const SaveData& save)
	{
		return AssetHandle(static_cast<uint64_t>(save.GetInt("Level", 0)));
	}

	// The first entity with the kit's player script, whatever it is called.
	Entity FindFirstPersonPlayer(const std::vector<Entity>& entities)
	{
		for (const Entity entity : entities)
		{
			if (entity.GetScript<FirstPersonPlayer>())
				return entity;
			if (const Entity found = FindFirstPersonPlayer(entity.GetChildren()); found.IsValid())
				return found;
		}
		return Entity();
	}
}

SaveGame* SaveGame::Find()
{
	const Entity entity = Scene::FindEntityByName("Save Game");
	return entity.IsValid() ? entity.GetScript<SaveGame>() : nullptr;
}

SaveGame::SaveState SaveGame::GetSaveState()
{
	SaveData save;
	if (save.Read(c_SaveFile))
		return SaveState::Ready;
	const std::vector<std::string> files = Game::ListSaveFiles();
	return std::find(files.begin(), files.end(), c_SaveFile) != files.end() ? SaveState::Damaged : SaveState::None;
}

bool SaveGame::Continue()
{
	SaveData save;
	if (!save.Read(c_SaveFile))
		return false;
	if (!Game::LoadScene(GetLevel(save)))
		return false;
	s_Continue = true;
	return true;
}

void SaveGame::BeginNewGame()
{
	s_Continue = false;
}

bool SaveGame::CanReturnToSave() const
{
	// A new game that was not saved yet has nothing to do with the older save, nor has a level the save does not name.
	SaveData save;
	return (BeganFromSave || TimesSaved > 0) && save.Read(c_SaveFile) && GetLevel(save) == Game::GetScene();
}

bool SaveGame::ReturnToSave()
{
	if (!CanReturnToSave() || !Game::ReloadScene())
		return false;
	s_Continue = true;
	return true;
}

Entity SaveGame::GetPlayer() const
{
	if (Player.IsValid())
		return Player;
	const Entity named = Scene::FindEntityByName("Player");
	return named.IsValid() ? named : FindFirstPersonPlayer(Scene::GetRootEntities());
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
	if (!GetPlayer().IsValid())
	{
		Log::Warn("FirstPerson: ", GetEntity().GetName(), " finds no player: save points do nothing, and a save leaves out where the player "
			"stands. Set its Player field, or name the player \"Player\"");
	}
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
	if (WriteSave())
		return true;
	if (HUD* hud = HUD::Find(); hud && !FirstPerson::IsDemo())
		hud->ShowMessage(m_Problem);
	return false;
}

bool SaveGame::WriteSave()
{
	if (FirstPerson::IsDemo())
		return false;
	const AssetHandle level = Game::GetScene();
	if (!level)
	{
		// Only in the editor: a scene that was never saved to a file is no level a save could name.
		Log::Warn("FirstPerson: nothing is saved in a scene that has no file yet (File > Save Scene)");
		m_Problem = "Not saved: save the scene first (File > Save Scene)";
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

	if (!save.Write(c_SaveFile))
	{
		Log::Warn("FirstPerson: the game could not be saved");
		m_Problem = "The game could not be saved";
		return false;
	}
	TimesSaved++;
	if (HUD* hud = HUD::Find())
		hud->ShowMessage("Game saved");
	Log::Info("FirstPerson: game saved");
	return true;
}

bool SaveGame::Leave(std::string& problem)
{
	if (!SaveOnLeave || FirstPerson::IsDemo() || WriteSave())
		return true;
	problem = m_Problem;
	return false;
}

void SaveGame::Restore()
{
	SaveData save;
	// The save of another level (a level loaded by a script while Continue was on its way) says nothing about this one.
	if (!save.Read(c_SaveFile) || GetLevel(save) != Game::GetScene())
		return;
	BeganFromSave = true;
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
		script->SetView(save.GetFloat("Yaw", script->Yaw), save.GetFloat("Pitch", script->Pitch));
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
	ST_SCRIPT_FIELD(TimesSaved);
	ST_SCRIPT_FIELD(BeganFromSave);
}
