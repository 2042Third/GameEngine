# First Person Kit

A starting point for first-person games: a player who walks, runs, jumps and looks with the mouse or a gamepad, picks
up, carries and throws crates, and opens a door that a lever beside it unlocks, in a walled yard; a concrete room lit by
a hanging lamp and a Room Probe, where the main menu waits; a HUD, saving with a Continue button, a main menu, a pause
menu and a settings menu (graphics preset, master, music and effects volume, mouse and gamepad sensitivity, inverted look, rebinding), all prefabs
to drop into your own scenes without writing a script ([What to take for your game](#what-to-take-for-your-game)). An AI
agent made it through the editor alone, the way
[`strata-make-a-game`](https://github.com/2042Third/GameEngine/blob/main/.claude/skills/strata-make-a-game/SKILL.md)
describes, so that a game does not have to begin by writing its controller and menus again.

![The room, lit by its lamp and the window](Screenshots/Room.png)

## What it shows

| Engine feature | Where |
| --- | --- |
| A first-person character controller: walking and running with acceleration, less control in the air, jumps with coyote time and a jump buffer, steps it climbs, a landing sound, falling off the world and respawning (or holding Respawn) where it was placed, facing as it was turned; what a hot reload must keep is in fields | `Scripts/FirstPersonPlayer.cpp`, `Prefabs/Player.stprefab` |
| Mouse look and gamepad look: the mouse in degrees per pixel, the right stick eased (squared) in degrees per second, both scaled by the settings' sensitivities, with inverted look; the gamepad's prompts once it is used ([Input actions](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Scripting.md#input-actions-and-rebinding)) | `Scripts/FirstPersonPlayer.cpp` |
| Interaction through a raycast from the eye (`Physics::Raycast`): a prompt under the crosshair that names the key or button of the Interact action as a player reads it ("Left Shift", "Pad RT"), for the keyboard or the gamepad, whichever was used last, and the thing by its name without a copy's number ("Crate 3" is a "Crate"); a crosshair that brightens over what can be used | `Scripts/FirstPersonPlayer.cpp`, `Scripts/HUD.cpp`, `Prefabs/HUD.stprefab` |
| Picking up, carrying and throwing with `Physics::Grab`: the body follows the hand and stays level, turning with the player, on a "Held" collision layer that does not collide with the player, drops when it is stuck, and is thrown with an impulse; a barrel too heavy to carry says so ([Physics](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Physics.md)) | `Scripts/FirstPersonPlayer.cpp`, the project's collision layers |
| Joints: a door on a hinge with limits and a spring that opens and closes it, locked by limits of zero (its `LockedPrompt` says how to open it); a lever on a hinge whose spring swings it, switching only once the handle itself got there ([Joints](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Physics.md)) | `Scripts/Door.cpp`, `Scripts/Lever.cpp`, `Prefabs/Door.stprefab`, `Prefabs/Lever.stprefab` |
| A Room Probe: the room's reflection probe fitted to its walls and baked (`lighting.addRoomProbe`), so the inside is lit by the room and not the open sky ([Lighting](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Lighting.md)) | `Scenes/Level.stscene` (`Room Probe`), `Lighting/Level/`; the main menu's copy of the room, `Lighting/MainMenu/` |
| A point light that casts shadows inside a fixture that does not, and a sun through the window | `Scenes/Level.stscene` (`Lamp`, `Lamp Light`) |
| Menus as prefabs: main, pause and settings, each a canvas with its script; the pause and main menus find the settings menu by name, so any scene that has the prefabs has working menus ([Prefabs](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Prefabs.md), [Game UI](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/GameUI.md)) | `Prefabs/Menus/`, `Scripts/MainMenu.cpp`, `Scripts/PauseMenu.cpp`, `Scripts/SettingsMenu.cpp` |
| Saving ([Saving and settings](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Saving.md)): the level, the player's place and view, where they respawn, the door, the lever and every entity tagged "Saved" (the crates and barrels: moved, or gone) in one save file, written at the save point in the room and when the player leaves through the pause menu; the main menu's Continue loads the level and puts it back, the pause menu's Restart goes back to it, and a new game asks first when there is a save | `Scripts/SaveGame.cpp`, `Scripts/SavePoint.cpp`, `Prefabs/SaveGame.stprefab`, `Prefabs/SavePoint.stprefab` |
| Settings: the Graphics preset (one toggle group, drawn as round radio buttons: Recommended, what the game chose for the player's graphics card (Default in the editor, which draws the project's quality), or Low to Ultra; `Graphics::SetPreset` and `Graphics::Reset`, kept with `Graphics::Save`; [Graphics options](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Scripting.md#graphics-options)), the reflections of mirrors, water and polished floors on or off (one option of the same row of options, `Graphics::Set("PlanarReflections", "Off")`; the preset stays chosen, another one keeps them off, and on again brings back what the player had, also after a restart, since the settings file keeps it. The kit's scenes have no such surface: lay a [Planar Reflection](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Lighting.md#planar-reflections) on one to see the switch work), the master, music and effects volumes and the sensitivities with their values beside the sliders, and inverted look, in a save file ([Saving the game](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Scripting.md#saving-the-game)) | `Scripts/SettingsMenu.cpp`, `Scripts/FirstPerson.cpp` |
| Rebinding: Jump, Run, Interact and Throw take the next key or mouse button (`Input::BeginBindingCapture`) while their gamepad bindings stay, saved for the next run (`Input::SaveBindings`); Esc, the gamepad's B or Start cancel, and a control another action uses is refused with its name; Reset controls restores the project's | `Scripts/SettingsMenu.cpp` |
| A pause menu at time scale 0 with the cursor released (Esc, Start or B back out one step; it also opens when the player switches to another program, `Game::IsFocused`, and both menus silence the game until they are back: `FollowFocus`), Restart, Main Menu and Quit; two scenes switched with `Game::LoadScene` | `Scripts/PauseMenu.cpp`, `Scripts/FirstPerson.cpp`, `Scenes/` |
| A demo: after ten seconds without input the main menu plays the level by itself (the player walks to the lever, pulls it, opens the door and walks in) and comes back; any input ends it. The main menu's `AttractDelaySeconds` sets the wait (0, the prefab's own value: never). Point `FirstScene` at a level of your own and the demo finds no Demo Tour there: it goes back to the menu, once; set the wait to 0 | `Scripts/MainMenu.cpp`, `Scripts/DemoTour.cpp` (the Level's `Demo Tour`) |
| Sound: landings, crates and barrels hitting the ground (`OnCollisionEnter` with the body's speed into the contact), the door, the lever and the menus' clicks | `Sounds/`, `Scripts/ImpactSound.cpp` |
| Music and the players' volumes: a looping Audio Source whose Group is Music, which the Music volume slider turns down alone; every other sound follows Effects ([Sound](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Audio.md#the-players-volume)) | `Prefabs/Music.stprefab`, `Sounds/Music/`, `Scripts/SettingsMenu.cpp` |

## Controls

The project's input actions (Project Settings > Input Actions, the Gameplay map) bind these.

| Input | Gamepad | Action |
| --- | --- | --- |
| W A S D or the arrow keys | Left stick | Walk |
| Shift | Left stick press | Run |
| Space | A | Jump |
| Mouse | Right stick | Look (the cursor is locked while you play) |
| E | X | Use: pick up or drop, open or close the door, pull the lever |
| Left mouse button | Right trigger | Throw what you carry |
| Hold R | Hold Back | Respawn |
| Esc | Start | Pause menu (Esc again resumes) |

Menus work with the mouse, the arrow keys and Enter, or the gamepad's d-pad and A. The door is locked: pull the lever
beside it.

![Carrying a crate](Screenshots/Carry.png)

## Open it

In the launcher, Open Sample > First Person Kit makes a copy of it: type your game's name, which the project, the
exported game and its saves folder get, and choose the folder it goes into (or `project.openSample {"sample":
"FirstPerson", "directory": "<new folder>", "name": "<Game>"}`). Project Settings > Game > Rename... changes the name
later. The main menu writes the game's own title: Project Settings > Game > Title, or the project's name while that is
empty (it replaces the prefab's "Your Game"; write any other text into `Title` and that stays). The exported game's
icon is Project Settings > Game > Icon.
Press Play, which builds the scripts first. The game starts in the main menu; to start in the level, open
`Scenes/Level.stscene` and press Play.

![The main menu, with a game to continue](Screenshots/MainMenu.png)

## What to take for your game

Everything below is a prefab to drop into a scene. Nothing needs code, only the fields named here, set in the Inspector.
The easiest start is a copy of the kit with levels of your own in it: make a scene (**File > New Scene**, which has a sun, a
sky and a ground), drop these in, and point the main menu at it. The new scene's Main Camera may stay: the Player's camera
takes over from it when the game plays (more on that below).

| Prefab | Put it in | Set | What it needs |
| --- | --- | --- | --- |
| `Prefabs/Player` | Every level | Nothing; `WalkSpeed` and the like to taste | The Gameplay input actions, the layers Player and Held |
| `Prefabs/HUD` | Every level where you want to restyle it; without one the Player brings its own (`HudPrefab`; clear it for no HUD) | Nothing | Nothing. Any script shows a message: `if (HUD* hud = HUD::Find()) hud->ShowMessage("...");` |
| `Prefabs/SaveGame` | Every level that can be saved | Nothing; `SaveOnLeave` off to save only at save points | The kit's player, or one of your own named "Player" (or set in its `Player` field) |
| `Prefabs/SavePoint` | Where walking in should save; scale it to the place (nothing shows in the game: select it in the Hierarchy to see its box) | `SetsRespawn` off to keep the old respawn place | A Save Game in the level |
| `Prefabs/Menus/PauseMenu` | Every level | `MainMenuScene`: your main menu's scene | A Settings Menu in the same scene; the Pause action |
| `Prefabs/Menus/SettingsMenu` | Every scene with a pause or main menu | Nothing | Its name, "Settings Menu": the other two find it by it |
| `Prefabs/Menus/MainMenu` | A scene of its own, your project's start scene (**Project Settings > Game**) | `FirstScene`: your first level | A Settings Menu in the same scene |
| `Prefabs/Music` | Every scene that should have music | `Clip`: your own music, on its Audio Source; keep its `Group` at Music, which the settings' Music volume turns. Each scene starts its own music from the beginning: give the menu's instance a clip of its own, or the same piece starts again as the level loads | Nothing |
| `Prefabs/Door`, `Prefabs/Lever` | Where you like | A lever's `Door`: the door it unlocks | Nothing |

**What a save keeps.** Give anything whose place matters the tag `Saved` (**Add Component > Tag**): a crate comes back
where it was left, and what was destroyed stays gone. Doors and levers have the tag already. An entity has one tag: when yours
carry another, put that one into the Save Game's `SavedTag` (on the doors and levers too). Only things placed in the
scene are kept, not what a script spawned. Values of your own (health, keys) are two lines in `Scripts/SaveGame.cpp`: one
in `Save`, one in `Restore`. `TimesSaved` and `BeganFromSave` in the Inspector are for looking at while the game runs.

**One save, one level.** There is one save, "Progress", of the level the player is in. A door to another level is a script
of yours that calls `Game::LoadScene`; the next save is then of that level, and a level the player comes back to starts as
it was made. **Restart** in the pause menu reads **Back to Last Save** once this play of the level is in the save, and goes
back to it: the progress stays. Before that it starts the level as it was made. When the game cannot be saved as the player
leaves, the pause menu says so and leaves only when they press again.

**Into a project you already have.** Close the editor, then copy from the kit into the same places of your project:
`Scripts/` (all of it: the scripts use each other, and one you place nowhere does nothing; keep your own
`Scripts/CMakeLists.txt`) and, of `Assets/`, the folders `Prefabs`, `Materials`, `Textures` and `Sounds` with their
`.meta` files, which hold what the prefabs refer to each other by. Copy the sections `Input.Actions` and
`Scene.CollisionLayers` from the `Settings` of `FirstPerson.stproj` into your `.stproj` (or make the same actions and
layers in Project Settings).

In the player's scenes the player's camera takes over from a camera above it in the hierarchy (a new scene's "Main
Camera"): while the game plays, that camera is no longer primary and its Audio Listener is off, so the game shows and
hears the player's eye with the player camera's settings (field of view, depth of field), and the Console says "the
player's camera takes over from Main Camera". The camera's entity and what it carries stay active. To keep the scene's
camera instead, untick **Take Over View** on the Player's First Person Player script in the Inspector. Turn the player
with the rotation gizmo to choose where it looks at the start. The project's "Held" collision layer must stay: without
it the player warns that what it carries collides with it.

`Prefabs/Door.stprefab` fits an opening 1.0 m wide and 2.1 m high, in walls up to 0.5 m thick with the door in their
middle: its panel is 0.96 m wide, and its hinge sits 3 cm inside the edge so that the panel turns to 95 degrees
without touching the jamb. Put it on the floor in the middle of the opening: its collider ends 2 cm above. A door that
stops early touches something: with the game playing, its Hinge Joint in the Inspector
names what holds it, below the Break button; a click on that selects it. The door's **Nav Door** tells enemies
([Navigation](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Navigation.md)) about the door: they go round it
while it is shut or wait 1 m in front of it, out of its swing, and `Scripts/Door.cpp` lets them through once it stands open.

To see the menus and the HUD while you edit, turn on **Game UI** in the Scene view's toolbar. The settings and pause menus'
panels start hidden: to restyle one, open its prefab (or select it in a scene), tick **Active** on `Settings Panel` (or
`Pause Panel`) in the Inspector, and untick it again before you save. The HUD prefab's texts and the main menu's `Notice`
and `Go Back` are there to style: the game shows them when they are needed. A title too long for its box is written
smaller.

## How it was made

The project began as `project.create` with the basic3d template. `project.setSettings` made the input actions and the
Player and Held collision layers; `asset.import` brought in the Poly Haven textures and models and the sounds;
`material.create` made the concrete, wood, steel and paint materials (world-space box mapping on the building). The
building is cubes with box colliders made with `entity.create`; the door and the lever are dynamic bodies connected to
the world with `physics.connect` (a Hinge each); the crates and barrels are model instances given a rigid body and a box
collider. The menus are `ui.create` presets styled with `component.set`, their `EventTarget`s on the canvases that hold
their scripts; `prefab.create` made the player, the HUD, the door, the lever, the save game, the save point, the
music and the three menus prefabs (later changes were made in prefab edit mode, `prefab.edit`, or on an instance and written back with
`prefab.apply`); `lighting.addRoomProbe` fitted and baked the room's probe. The main menu's room is the Level's, copied
with `entity.copy` and `entity.paste` and baked again (`lighting.bakeProbes`).
`StrataTests/Editor/FirstPersonCommands.json.in` is the regression (CTest `StrataEditor.FirstPerson`): it plays the
menus and the level with simulated input (walking, looking with the mouse and the gamepad, jumping, picking up and
throwing, a hot reload while carrying, the lever and the door both ways, respawning, pausing, the settings and
rebinding, the demo; saving at the save point and by leaving, continuing with the player, the crate, the door and the
lever as they were, Back to Last Save, the question before a new game, and what cannot be saved or continued; a guard
that waits on either side of the shut door) and exports the game, whose demo then plays the level from its pack.

## Credits

Textures and models from [Poly Haven](https://polyhaven.com) (CC0) by Rob Tuytel, Dario Barresi and Charlotte Baglioni,
James Ray Cock and Jurita Burger, Serhii Khromov and Kuutti Siitonen; sounds by [Kenney](https://kenney.nl) (CC0); the music is
generated by `Tools/GenerateMusic.py`. See
[CREDITS.md](CREDITS.md).
