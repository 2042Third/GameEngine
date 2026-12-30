# Exporting a game

Exporting turns the project into a game that players run without Strata: a folder with the game's executable, its assets
and its scripts. This guide is for people working in the editor; the Developer Guide's "Exporting games" section
explains how the engine does it.

## Before you export

- The export packs the saved files. A scene with changes is saved with it (**Save and Export**); one that was never saved needs
  a name first (**File > Save Scene**).
- **Stop** the game if it plays.
- Choose the **start scene**, the scene the game starts with, in **Project Settings > Game**
  ([Settings.md](Settings.md#project-settings)), and there the game's **Title**, **Version** and **Icon** if you like.
- Scripts that are not built, or that changed since, are built with it (**Build and Export**), as Play builds them. When the build fails nothing is
  exported, and **Problems** lists the errors.
- **Players may see less than the editor shows you**: while the project's Graphics Quality is High, the default, the game
  starts each player with what suits their graphics card, and most of them without global illumination. See
  [What a player starts with](Graphics.md#what-a-player-starts-with), also for how to look at it yourself.

## The Export Game dialog

**File > Export Game...** (or the toolbar's **Export** button) opens the dialog:

- **Directory**: the folder the game is written to, created if needed (**Browse...** picks one). It starts as
  `<project's name> Build` beside the project's folder, and must lie outside the project, on a local drive.
- **Fullscreen**: the game starts in fullscreen (on by default); off, it opens a **window** of the size beside it, in
  pixels (1280 x 720 by default). A player who starts a fullscreen game with `--windowed` gets that window too.
- **Loading scene**: a scene the game shows while its start scene loads, such as a title card with a progress bar; None
  shows nothing but the window.
- The game's identity (title, version, company, icon) as Project Settings set it, with a link there.
- **Include the program that plays it**: the game's executable, which players start (on by default). Without it only the game's data is
  written, for a folder that has the executable already.
- **Include the scripts' debug symbols**: a `.pdb` file on Windows, with which a debugger finds the line where a script crashed on a player's
  machine. Off by default: players do not need it, and it goes into the folder you give them.
- **Leave out unused assets**: packs only what the scenes use (also through prefabs and materials). Scripts that load
  assets by path, which no scene shows, need those assets listed in **Project Settings > Export**: otherwise the game
  will not find them. Off by default, so that nothing is missing; the line below it says how much it would save now, from
  the scenes as they were last saved.

**Export** starts it. The editor stays usable while it works: the dialog shows its progress and the step it is at, and
**Hide** keeps it running out of the way (File > Export Game... shows it again), **Cancel Export** stops it. A scene or
prefab saved during the export that names assets the export did not plan for fails it, naming the document: export
again. When it is done the dialog names the file that starts the game, says what to give to players (the whole folder)
and how large it is, and **Open Folder** opens the folder; a notification says the same when the dialog was hidden. What fails is said in the dialog, with the reason.

## What the folder holds

The files are named after the project (here `MyGame`; **File > Project Settings... > Game > Rename...** changes the name):

| File | What it is |
| --- | --- |
| `MyGame.exe` (`MyGame` on Linux and macOS) | The game's executable, Strata's runtime renamed (with **Include the program that plays it**). On Windows it carries the game's icon and its title, version, company and copyright (the file's Properties) |
| `MyGame.stgame` | The manifest: the start and loading scenes, the window, the game's identity and the project's settings (collision layers, input actions, graphics quality, timing...) |
| `MyGame.stpak` | Every asset the game uses, compressed, in the order the game first needs them |
| The script module (`.dll` on Windows, `.so` on Linux, `.dylib` on macOS) | Your scripts, as the editor built them; with **Include the scripts' debug symbols**, also its `.pdb` |
| `MyGame.png` | The game's icon, when it has one |
| `ThirdPartyNotices.md` | The notices of the open-source code in Strata, which a game must ship (with **Include the program that plays it**) |
| `MyGame.desktop` (Linux, with **Include the program that plays it**) | A desktop entry: copy it to `~/.local/share/applications` to list the game among the applications |

Give players the whole folder (zip it). Exporting into a folder that holds an earlier export replaces the game's files.

## Running it

Players double-click the executable. Strata's executables are not signed, so Windows' SmartScreen may ask first ("More
info", then "Run anyway"), and macOS needs the folder's quarantine mark removed once (`xattr -dr com.apple.quarantine
<folder>`). On Windows a folder unzipped from a downloaded archive is marked as downloaded: tick **Unblock** in the zip
file's Properties before unpacking it.

Options on the command line, for players and for testing (`MyGame --help` lists them all):

| Option | Does |
| --- | --- |
| `--windowed` | a window even when the game asks for fullscreen |
| `--resolution 1920x1080` | a window of exactly these pixels |
| `--quality low` (`medium`, `high`, `ultra`) | draws at that Graphics Quality preset for this run ([Graphics.md](Graphics.md)) |
| `--no-ray-tracing` | draws as on a graphics card without ray tracing, to compare or to rule it out (a game that asks for none starts so by itself: [Graphics.md](Graphics.md#ray-tracing)) |
| `--no-clip-distances` | draws as on a graphics card without clip distances (no planar reflections), likewise |
| `--headless` | runs without a window or graphics, 60 frames a second, as a server would; it plays no sound |
| `--frames 600`, `--seconds 10` | stops after that many frames, or seconds of game time |
| `--screenshot shot.png` | with `--frames` or `--seconds`: saves the last frame |
| `--save-directory <folder>` | keeps the save files in this folder instead of the player's data |
| `--game <file.stgame>` | plays another manifest than the one next to the executable |
| `--version` | prints the engine's version and build |

While another window is in front, the game keeps running but reads no keyboard, mouse or gamepad, and frees a mouse it
locked; a gamepad button still held as the player comes back presses nothing until it is let go. A script asks
with `Game::IsFocused()` whether the window is in front, and pauses the game
([When the player switches away](Scripting.md#when-the-player-switches-away)).

A run with `--headless`, `--frames` or `--seconds` prints its log into the terminal that started it; a player's run does
not. A game whose scripts crash keeps running without them (with `--headless` it exits with code 2), and the log says
where they crashed.

## The game's log

Every run writes its log to `Logs/Game.log` in the game's data folder, and keeps the run before it as `Game.1.log`
beside it. The data folder is named after the project:

| Platform | The game's data folder |
| --- | --- |
| Windows | `%LOCALAPPDATA%\MyGame` (`C:\Users\<you>\AppData\Local\MyGame`) |
| Linux | `~/.local/share/MyGame` (or `$XDG_DATA_HOME/MyGame`) |
| macOS | `~/Library/Application Support/MyGame` |

When a game fails to start, the message it shows names this file; ask players for it when they report a problem. Its
first line names the game's title and version.

`Pipelines.cache` in the same folder holds what the player's graphics driver compiled for the game, so that later starts
are quick. The first start on a machine, and the first one after the game or the graphics driver changed, loads for a few
seconds longer. The file can be deleted at any time.

## Saves are kept apart from the editor's

The exported game keeps its save files, the players' controls and their graphics options in `Saves` in the same data
folder. Playing in the editor uses the project's own `.strata/Saves` folder instead. So testing in the editor never
touches a player's saves, and the exported game on your own computer starts without the saves of your editor sessions.
The folder's name is the project's name, not the game's title: changing the title or the company keeps the players'
saves, renaming the project does not: the game then starts without the saves made under the old name. [Saving.md](Saving.md) explains what goes into these folders.

## Exporting again

An exported game keeps the runtime, the assets and the scripts it was exported with. Export again:

- after changing the game: scenes, assets, scripts, settings;
- after updating Strata, to give the game the new version's runtime with its fixes: open the project in the new editor,
  press Play once (it builds the scripts if they need it) and export;
- after moving the folder on Linux, whose desktop entry names the folder's paths.

The players' saves, controls and graphics options stay where they are, so a new version of the game finds them.
