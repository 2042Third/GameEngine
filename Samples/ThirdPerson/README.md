# Third-Person Adventure: Sky Islands

A small platformer over floating islands: an animated robot runs, jumps and pushes a crate across a pit, bounces on jump
pads to the higher islands, collects twelve coins and races for the best time to the flag. It has a main menu with a
settings menu and scrolling credits, a pause menu, a loading screen, and an attract mode that plays the course by
itself when nobody touches the menu. An AI agent made it through the editor alone, the way
[`strata-make-a-game`](https://github.com/2042Third/GameEngine/blob/main/.claude/skills/strata-make-a-game/SKILL.md) describes.

![The start of the course](Screenshots/Course.png)

## What it shows

| Engine feature | Where |
| --- | --- |
| An animation graph made through the editor's commands: idle, walk, run and steps to both sides and back in one Blend2D by the direction the robot moves in, which its parameters Side and Forward read off its motion by themselves, kept in step by the Foot events of their clips and as fast as the ground under them (Match Ground Speed); jumps standing and running, the running one landing on the foot it comes down on (a synchronized transition); waves and thumbs up on the arm that makes them (a layer masked per gesture; a second press restarts one) while the legs walk or run; and foot IK that keeps the feet on the slope and the step (the robot's feet are IK controls: FootIK's knees name its legs); Footstep events at the foot contacts ([Animation](https://github.com/2042Third/GameEngine/blob/main/Docs/DeveloperGuide.md#animation)) | `Animations/Robot.stanimator`, `Animations/Robot.*.stclip`, `Scripts/Footsteps.cpp`, `Scenes/Course.stscene` (`Step`) |
| A character controller: camera-relative movement, running, facing where the camera looks while Aim is held (strafing), jumps with coyote time, pushing a dynamic crate, checkpoints and falling off the islands | `Scripts/ThirdPersonPlayer.cpp`, `Scripts/Pushable.cpp` |
| Input actions: the project's Gameplay map (Move, Look, Aim, Jump, Run, Wave, Dance, ThumbsUp, Respawn, Pause), which the scripts read instead of keys, so the controls change in the project's settings, not in code ([Input actions](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Scripting.md#input-actions-and-rebinding)) | `ThirdPerson.stproj`, `Scripts/ThirdPersonPlayer.cpp`, `Scripts/FollowCamera.cpp`, `Scripts/PauseMenu.cpp` |
| A third-person camera that orbits with the mouse or the right stick, zooms, shortens its arm with a raycast so that walls never hide the player, and lets it out smoothly; it follows the robot as drawn between physics steps (`GetDrawnPosition`) | `Scripts/FollowCamera.cpp` |
| Clips made for a model outside its own file: the steps to the left and back, and the right one, which is the left one mirrored ([Animate in Blender](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/AnimateInBlender.md)) | `Models/Robot/RobotExpressive.glb.stkeys` |
| Triggers: spinning coins (sphere triggers), jump pads and the goal (box triggers), each a prefab ([Prefabs](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Prefabs.md)) | `Prefabs/Coin.stprefab`, `Prefabs/JumpPad.stprefab`, `Scripts/Coin.cpp`, `Scripts/JumpPad.cpp`, `Scripts/Goal.cpp` |
| Static mesh colliders: the course is 35 Platformer Kit blocks with non-convex mesh colliders | `Prefabs/Course/` |
| Several scenes: a main menu, the course and the export's loading scene, switched with `Game::LoadScene` and `Game::ReloadScene`; state the script module keeps across scene loads (the attract mode) ([Scripting](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Scripting.md)) | `Scripts/MainMenu.cpp`, `Scripts/ThirdPerson.cpp`, `Scenes/` |
| Game UI: buttons and panels drawn with sliced images (Kenney UI Pack), sliders and toggles, a credits text scrolling inside a `UIMask`, a HUD, keyboard and gamepad navigation, a pause menu at time scale 0 ([Game UI](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/GameUI.md)) | `Scripts/MainMenu.cpp`, `Scripts/PauseMenu.cpp`, `Scripts/SettingsMenu.cpp`, `Scripts/CourseState.cpp`, `Assets/UI/` |
| Save files: the settings (`settings.json`) and the best time, read when the game starts | `Scripts/ThirdPerson.cpp`, `Scripts/CourseState.cpp` |
| Display options: fullscreen and vsync from the settings (`Game::SetWindowMode`, `Game::SetVSync`) and the master volume (`Audio::SetMasterVolume`) | `Scripts/ThirdPerson.cpp` |
| Graphics options: the settings' Graphics row (Low, Medium, High, Ultra, and Recommended, which goes back to what suits the player's graphics card: one toggle group) chooses the players' Graphics Quality preset (`Graphics::SetPreset`, `Graphics::Reset`, kept for the next run with `Graphics::Save`; [Graphics](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/Graphics.md)) | `Scripts/SettingsMenu.cpp`, the scenes' `GraphicsRow` |
| An object in a hand: the menu robot holds a flag through an `AttachToJoint` component | `Scenes/MainMenu.stscene` |
| Image-based lighting from an HDR sky, a sun with cascaded shadows made from the sky's own sun (`lighting.extractSun`, its disk painted out of the sky by the map's Remove Sun) and the real sun's 0.53 degree soft edges, post-processing (ambient occlusion of a 1 m radius, bloom, the Filmic tone curve at Exposure 0 with center-weighted metering, a 0.12 lens vignette, TAA; no motion blur) and screen-space reflections, which show on smooth surfaces only (the kit's materials are rough: roughness 0.9 to 1) | the scenes' `Sky`, `Sun` and `Post Process`, `Environment/kloofendal_48d_partly_cloudy_puresky_1k.hdr.meta` |
| Point lights that cast shadows: two lanterns under trees of the course, lighting their canopies from below | `Scenes/Course.stscene` (`Lantern A`, `Lantern B`), `Materials/LanternGlow.stmat` |
| Reflection probes baked in the editor (`lighting.bakeProbes`): four boxes along the course, so the robot's metal and the coins reflect the islands around them rather than the open sky | `Scenes/Course.stscene` (`Reflection Probes`), `Lighting/Course/` |
| Sound: footsteps and landings at the robot (3D), coins, jumps, jump pads, the goal and the menus' clicks | `Sounds/` |

The robot's three facial expressions are morph targets, which the engine does not import yet (the importer says so
once): its face stays neutral. There is no music: no CC0 loop that fit was found.

## Controls

The project's input actions (Project Settings > Input Actions, the Gameplay map) bind these; the mouse and the scroll
wheel are read directly.

| Input | Gamepad | Action |
| --- | --- | --- |
| W A S D or the arrow keys | Left stick | Walk where the camera looks |
| Shift | Right bumper | Run |
| Right mouse button (hold) | Left trigger (hold) | Aim: face where the camera looks and step to the side and back |
| Space | A | Jump |
| Mouse | Right stick | Look around (the cursor is locked while you play) |
| Scroll wheel | | Zoom |
| 1 / 3 | X / Left bumper | Wave / thumbs up (also while walking or running) |
| 2 | Y | Dance (standing, until you move) |
| R | | Back to the last checkpoint |
| Esc | Start | Pause menu (Esc again resumes) |

Menus work with the mouse, the arrow keys and Enter, or the gamepad's d-pad and A. Push the crate off its ledge into the
pit and along it to the far wall: it is the step that gets you out.

![On an upper island, a jump pad and a coin](Screenshots/JumpPad.png)

## Open it

In the launcher, Open Sample > Third-Person Adventure makes a copy of it in a folder you choose (or
`project.openSample {"sample": "ThirdPerson"}`); press Play, which builds the scripts first. The game starts in the main
menu; after ten seconds without input it plays its demo (set `AttractDelaySeconds` on the menu's Game entity to 0 to turn
that off). To start in the course, open `Scenes/Course.stscene` and press Play.

To give the robot an animation of your own, right-click it in the Hierarchy and choose Animation > New Animation...: it opens
in your Blender, and every Ctrl+S there brings the clip here. Your own steps to the side take the place of the sample's
([the whole way](https://github.com/2042Third/GameEngine/blob/main/Docs/Manual/AnimateInBlender.md)). Never export from Blender
over `RobotExpressive.glb`, which Blender did not make.

## How it was made

The project began as `project.create` with the basic3d template. `asset.import` brought in the robot, 20 Platformer Kit
models, the HDR sky, the sounds and the font; `animation.createController` made the robot's first controller (its
footstep event times were read off the clips' foot keys); `animation.upgradeController` turned it into an animation
graph, which `clip.*` (foot sync tracks) and `animgraph.*` commands then reshaped into a synchronized walk and run,
gestures masked to the arm that makes them and feet kept on the ground by `FootIK` (every step: [A character's graph:
the Third-Person robot](https://github.com/2042Third/GameEngine/blob/main/Docs/DeveloperGuide.md#a-characters-graph-the-third-person-robot)),
and the `Step` of Island B was added to show the feet at two heights. Prefabs for the course's pieces (each model at
twice its size, static with a mesh collider) and for the coin and the jump pad were made with `entity.create` and
`prefab.create`, and the course was laid out on a 4 m grid with `prefab.instantiate {instances}`. The menus are
`ui.create` presets with their `EventTarget`s on the scenes' Game entities; `scene.saveAs` made the menu and the loading
scene, and `project.setStartScene` and `project.setExportSettings` made them the start and the export's loading scene.
`StrataTests/Editor/ThirdPersonCommands.json.in` is the regression (CTest `StrataEditor.ThirdPerson`): it plays the
menu and the course with simulated input and exports the game, whose headless runs play the attract mode.

## Credits

The robot by Tomás Laulhé (Quaternius), modified by Don McCurdy (CC0); the course, sounds and font by
[Kenney](https://kenney.nl) (CC0); the sky by Greg Zaal and Jarod Guest, [Poly Haven](https://polyhaven.com) (CC0). See
[CREDITS.md](CREDITS.md).
