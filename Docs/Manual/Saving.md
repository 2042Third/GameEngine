# Saving and settings

A game keeps three kinds of things for its players between runs: their progress (save files), their controls (the
bindings they chose) and their graphics options. This guide says where each is kept and how scripts keep them; the
[scripting skill](../../.claude/skills/strata-scripting/SKILL.md) ("The window and save files", "Input actions and
rebinding", "Graphics options") lists every call.

## Progress: SaveData

`SaveData` keeps a game's progress in one save file, so you need no file format of your own: values by key and records
of entities. [Writing scripts](Scripting.md#saving-the-game) shows it in a script; in short:

- `SetInt`, `SetFloat`, `SetString` and `SetVector` store values by key, and `GetInt("Level", 1)` reads one back with a
  fallback for a key the save does not have (an older save, for example).
- `RecordEntities("Coin")` records every entity with that tag (whether it is active and where it is), and
  `RestoreEntities("Coin")` puts them back as they were; coins picked up before the save are removed. `RecordEntity`
  does it for one entity, such as a door or a moved crate. Records only fit entities placed in the scene: spawned ones
  get new ids every run, so save what they stand for as values (how many, where).
- `Write("Slot 1")` writes the file, and `Read("Slot 1")` reads it, returning false and changing nothing when there is
  no such save or the file is damaged.

Writing and reading touch the disk before they return: save at quiet moments (a checkpoint, a menu, a level's end), not
every frame.

### A Continue button

The First Person kit has all of it ready as prefabs, for any game with one save ([Start from the First Person
kit](Scripting.md#start-from-the-first-person-kit)). To write it yourself, keep the level beside the progress:

```cpp
SaveData save;
save.SetInt("Level", static_cast<int64_t>(Game::GetScene().ID)); // The running scene
save.RecordEntities("Saved");
save.Write("Progress");
```

The main menu shows Continue while `Read("Progress")` succeeds, and pressing it loads
`Game::LoadScene(AssetHandle(static_cast<uint64_t>(save.GetInt("Level", 0))))`. The level then restores the records in its
first `OnUpdate`, when every script of the scene has started. `Game::GetScene()` is null for a scene that was never saved to
a file. When `Read` fails although `Game::ListSaveFiles()` lists the save, its file is damaged: say so instead of hiding
the button without a word. And check what `Write` returns before the game leaves a level, so that a full disk does not
cost the player their progress unnoticed.

## Save files

Each save is a file with a name the game chooses: "Slot 1", "Autosave", "Settings". Names are 1 to 64 ASCII letters (A to Z, without
accents), digits, spaces, `-`, `_` and `.` (not first or last), so a name never becomes a path. Scripts can also write and read their own
text or bytes as a save file (`Game::WriteSaveFile`, `Game::ReadSaveText`), list the saves for a Load menu
(`Game::ListSaveFiles`) and delete one (`Game::DeleteSaveFile`).

Every save is a file named `<name>.save`, kept in a folder of the game's own:

| Where the game runs | Its saves |
| --- | --- |
| Playing in the editor | the project's `.strata/Saves` folder |
| The exported game, on Windows | `%LOCALAPPDATA%\<Project>\Saves` |
| The exported game, on Linux | `~/.local/share/<Project>/Saves` |
| The exported game, on macOS | `~/Library/Application Support/<Project>/Saves` |
| A run with `--save-directory <folder>` | that folder |

`<Project>` is the project's name, not the game's title, so a new title keeps the players' saves. The editor's saves and
the exported game's never mix ([Exporting.md](Exporting.md#saves-are-kept-apart-from-the-editors)); to start the
editor's game afresh, delete the files in `.strata/Saves` while it is not playing.

## The players' controls

Players rebind the game's input actions in a settings menu ([Writing
scripts](Scripting.md#input-actions-and-rebinding)): `Input::SetActionBindings` sets their choice and
`Input::SaveBindings()` keeps it, in `InputBindings.json` in the saves' folder (it is not one of the saves
`ListSaveFiles` lists). The game reads it when it starts, and the editor at every Play, so the bindings the players
chose replace the project's for the actions they changed. Actions the project adds later keep the project's bindings.
`Input::ResetActionBindings()` goes back to the project's; in the editor `inputActions.resetPlayerBindings` forgets the
saved ones.

## The players' graphics options

A settings menu offers the project's Graphics Quality to the players ([Graphics.md](Graphics.md#players-options)):
`Graphics::SetPreset` or `Graphics::Set` change it from the next frame and `Graphics::Save()` keeps it, in
`GraphicsOptions.json` in the saves' folder. The game reads it when it starts, and `--quality` overrides it for one run.
In the editor, Play reads the saved choices and Stop forgets those not saved; `graphics.resetPlayerOptions` deletes the
file.

## Everything else a settings menu holds

The volume, the mouse sensitivity, an inverted look, subtitles: anything else the players choose is the game's to keep,
in a save of its own. The First Person kit keeps its settings this way, in a save named "Settings":

```cpp
SaveData save;
save.SetFloat("MasterVolume", volume);
save.SetFloat("MusicVolume", musicVolume);
save.SetFloat("MouseSensitivity", sensitivity);
save.Write("Settings");

SaveData loaded;
if (loaded.Read("Settings"))
{
	Audio::SetMasterVolume(loaded.GetFloat("MasterVolume", 0.8f));
	Audio::SetGroupVolume(AudioGroup::Music, loaded.GetFloat("MusicVolume", 0.8f));
}
```

Read such settings once when the game starts (the kit reads them the first time a script asks for them) and apply them
again after the player changes them: the engine keeps the volumes only for the run
([Audio.md](Audio.md#the-players-volume)).
