# First Person Kit

A starting point for first-person games: a player who walks, runs, jumps and looks with the mouse or a gamepad, picks
up, carries and throws crates, and opens a door that a lever beside it unlocks; a concrete room lit by a hanging lamp and
a Room Probe; a main menu, a pause menu and a settings menu (graphics preset, volume, mouse and gamepad sensitivity,
inverted look, rebinding) that are prefabs to drop into your own scenes. An AI agent made it through the editor alone, the
way [`strata-make-a-game`](https://github.com/2042Third/GameEngine/blob/main/.claude/skills/strata-make-a-game/SKILL.md)
describes, so that a game does not have to begin by writing its controller and menus again.

![The room, lit by its lamp and the window](Screenshots/Room.png)

## What it shows

| Engine feature | Where |
| --- | --- |
| A first-person character controller: walking and running with acceleration, less control in the air, jumps with coyote time and a jump buffer, steps it climbs, a landing sound, falling off the world and respawning | `Scripts/FirstPersonPlayer.cpp`, `Prefabs/Player.stprefab` |
| Mouse look and gamepad look: the mouse in degrees per pixel, the right stick eased (squared) in degrees per second, both scaled by the settings' sensitivities, with inverted look; the gamepad's prompts once it is used ([Input actions](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Scripting.md#input-actions-and-rebinding)) | `Scripts/FirstPersonPlayer.cpp` |
| Interaction through a raycast from the eye (`Physics::Raycast`): a prompt under the crosshair that names the key or button of the Interact action, a crosshair that brightens over what can be used | `Scripts/FirstPersonPlayer.cpp`, the Player's `HUD` |
| Picking up, carrying and throwing with `Physics::Grab`: the body follows the hand and stays level, turning with the player, on a "Held" collision layer that does not collide with the player, drops when it is stuck, and is thrown with an impulse; a barrel too heavy to carry says so ([Physics](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Physics.md)) | `Scripts/FirstPersonPlayer.cpp`, the project's collision layers |
| Joints: a door on a hinge with limits and a spring that opens and closes it, locked by limits of zero; a lever on a hinge whose spring swings it, switching only once the handle itself got there ([Joints](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Physics.md)) | `Scripts/Door.cpp`, `Scripts/Lever.cpp`, `Prefabs/Door.stprefab`, `Prefabs/Lever.stprefab` |
| A Room Probe: the room's reflection probe fitted to its walls and baked (`lighting.addRoomProbe`), so the inside is lit by the room and not the open sky ([Lighting](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Lighting.md)) | `Scenes/Level.stscene` (`Room Probe`), `Lighting/Level/` |
| A point light that casts shadows inside a fixture that does not, and a sun through the window | `Scenes/Level.stscene` (`Lamp`, `Lamp Light`) |
| Menus as prefabs: main, pause and settings, each a canvas with its script; the pause and main menus find the settings menu by name, so any scene that has the prefabs has working menus ([Prefabs](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Prefabs.md), [Game UI](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/GameUI.md)) | `Prefabs/Menus/`, `Scripts/MainMenu.cpp`, `Scripts/PauseMenu.cpp`, `Scripts/SettingsMenu.cpp` |
| Settings: the Graphics preset (one toggle group; `Graphics::SetPreset`, kept with `Graphics::Save`; [Graphics options](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Scripting.md#graphics-options)), the master volume, the sensitivities and inverted look in a save file ([Saving the game](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Scripting.md#saving-the-game)) | `Scripts/SettingsMenu.cpp`, `Scripts/FirstPerson.cpp` |
| Rebinding: Jump, Run, Interact and Throw take the next key or mouse button (`Input::BeginBindingCapture`) while their gamepad bindings stay, saved for the next run (`Input::SaveBindings`); Reset controls restores the project's | `Scripts/SettingsMenu.cpp` |
| A pause menu at time scale 0 with the cursor released, Restart, Main Menu and Quit; two scenes switched with `Game::LoadScene` | `Scripts/PauseMenu.cpp`, `Scenes/` |
| Sound: landings, the door, the lever and the menus' clicks | `Sounds/` |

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
| R | Back | Respawn |
| Esc | Start | Pause menu (Esc again resumes) |

Menus work with the mouse, the arrow keys and Enter, or the gamepad's d-pad and A. The door is locked: pull the lever
beside it.

![Carrying a crate](Screenshots/Carry.png)

## Open it

In the launcher, Open Sample > First Person Kit makes a copy of it in a folder you choose (or
`project.openSample {"sample": "FirstPerson"}`); press Play, which builds the scripts first. The game starts in the main
menu; to start in the level, open `Scenes/Level.stscene` and press Play.

To start your own game from it, keep the scripts and drop `Prefabs/Player.stprefab` and the three menus of
`Prefabs/Menus/` into your scenes: the pause menu's `MainMenuScene` and the main menu's `FirstScene` name the scenes they
load, and a lever's `Door` names the door it unlocks.

![The settings menu](Screenshots/Settings.png)

## How it was made

The project began as `project.create` with the basic3d template. `project.setSettings` made the input actions and the
Player and Held collision layers; `asset.import` brought in the Poly Haven textures and models and the sounds;
`material.create` made the concrete, wood, steel and paint materials (world-space box mapping on the building). The
building is cubes with box colliders made with `entity.create`; the door and the lever are dynamic bodies connected to
the world with `physics.connect` (a Hinge each); the crates and barrels are model instances given a rigid body and a box
collider. The menus are `ui.create` presets styled with `component.set`, their `EventTarget`s on the canvases that hold
their scripts; `prefab.create` made the player, the door, the lever and the three menus prefabs; `lighting.addRoomProbe`
fitted and baked the room's probe. `StrataTests/Editor/FirstPersonCommands.json.in` is the regression (CTest
`StrataEditor.FirstPerson`): it plays the menus and the level with simulated input (walking, looking, jumping, picking
up and throwing, the lever and the door, respawning, pausing, the settings and rebinding) and exports the game.

## Credits

Textures and models from [Poly Haven](https://polyhaven.com) (CC0) by Rob Tuytel, Dario Barresi and Charlotte Baglioni,
James Ray Cock and Jurita Burger, Serhii Khromov and Kuutti Siitonen; sounds by [Kenney](https://kenney.nl) (CC0). See
[CREDITS.md](CREDITS.md).
