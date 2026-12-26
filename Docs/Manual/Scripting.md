# Writing scripts

Game logic in Strata is C++: script classes that the editor builds into a *script module* (a shared library) and runs
while the game plays. This guide is for people writing scripts in the editor. The SDK's headers,
`StrataScriptCore/Include/StrataScript/*.h` in the engine's folder, document every function; the
[strata-scripting skill](../../.claude/skills/strata-scripting/SKILL.md) has recipes (movement, character controllers,
gamepads, save files), and [Architecture.md](../Architecture.md) ("Scripting") explains how the engine runs them.

## Start from the First Person kit

A first-person game need not begin with its controller and menus. In the launcher, **Open Sample > First Person Kit**
copies a project that has them, written as scripts you can read and change:

- **The player** (`Prefabs/Player.stprefab`, `Scripts/FirstPersonPlayer.cpp`): walking, running, jumping, looking with
  the mouse or the right stick, and respawning where it was placed when it falls or holds R. Its fields (Inspector, Script section) tune
  it: `WalkSpeed`, `RunSpeed`, `JumpSpeed`, `LookDegreesPerPixel`, `InteractDistance`, `MaxCarryMass`, `ThrowSpeed`...
- **Interaction**: E (the gamepad's X) uses what the crosshair is on, and the hint under it names the control as the
  player bound it. Light bodies are carried in front of the camera and thrown with the left mouse button; a `Door` opens
  and closes on its hinge; a `Lever` unlocks the door its `Door` field names. A script of your own can join in the same
  way: give it a prompt and a use, and call them where `FirstPersonPlayer::Interact` calls the door's.
- **Menus** (`Prefabs/Menus/`): a main menu, a pause menu (Esc or Start) and a settings menu with the graphics preset,
  volume, mouse and gamepad sensitivity, inverted look and rebinding of Jump, Run, Interact and Throw (the gamepad's
  bindings stay as they are; Esc cancels a rebinding, and a key another action uses is refused). Drop them into your
  scenes; the pause and main menus open the scene's "Settings Menu", and their `MainMenuScene` and `FirstScene` fields
  name the scenes they load. Turn on **Game UI** in the viewport's toolbar to see them while you edit; the pause and
  settings panels start hidden: tick **Active** on one to restyle it, and untick it before saving. The main menu's
  `AttractDelaySeconds` starts a demo of `FirstScene` when nobody touches anything (the kit's level has a `DemoTour`;
  0 turns it off). The main menu writes the game's own title (**Project Settings > Game**), which scripts read with
  `Game::GetTitle()`.
- **The HUD** (`Prefabs/HUD.stprefab`): the crosshair, the hint and a line for messages. The player brings one along when
  the scene has none, and a script of yours shows a message with
  `if (HUD* hud = HUD::Find()) hud->ShowMessage("The gate opens");`.
- **Saving** (`Prefabs/SaveGame.stprefab`, `Prefabs/SavePoint.stprefab`): one Save Game per level keeps the player's
  place, the doors, the levers and everything tagged `Saved`, at the save points and when the player leaves through the
  pause menu, and the main menu's **Continue** goes on from there ([Saving](Saving.md#a-continue-button)). The pause
  menu's Restart goes back to the last save once there is one of this play.

The controls are the project's input actions (the Gameplay map) and the player's body and what it carries use the
collision layers Player and Held (**Project Settings > Collision Layers**): keep them when you build your own level.
The sample's `README.md` lists every file and what it shows, and under "What to take for your game" each prefab with the
fields to set and what it needs, also for a project you already have.

## Create a script

**Scripts > New Script...** asks for a class name and writes `Scripts/<Class>.cpp` in the project:

```cpp
#include "StrataScript/StrataScript.h"

using namespace Strata;

class DoorOpener : public Script
{
public:
	float Speed = 1.0f;

	// When the entity starts playing (its fields hold the scene's values by now).
	void OnCreate() override
	{
	}

	// Every frame; deltaTime is the frame's game time in seconds.
	void OnUpdate([[maybe_unused]] float deltaTime) override
	{
	}
};

ST_SCRIPT_CLASS(DoorOpener)
{
	ST_SCRIPT_FIELD(Speed);
}
```

The name must be a C++ class name that the project's scripts and the SDK do not use yet (the dialog says why when it
cannot). The file opens in your code editor (see [Your code editor](#your-code-editor)), and the scripts start building:
the status bar shows "Building", and a class can be attached once a build holds it. Every `.cpp` and `.h` file in
`Scripts/` (and its folders) belongs to the module; you can also add files there by hand. Tools and agents create scripts
with the command `script.create {"class", "fields", "template"}`.

The Content Browser shows your scripts too: click **Scripts** below the asset folders to see every source file with the
script classes it registers. Double-click a file to open it; **New Script...** and **Open in IDE** (the whole Scripts
folder) are above the list, and the search finds files by their path or by a class name. **New > Script...** writes one
from the assets as well; a folder, **Up** or Backspace bring the assets back.

Fields registered with `ST_SCRIPT_FIELD` (bool, int32_t, float, glm vectors and quaternions, std::string, Entity,
AssetHandle) show in the Inspector, are set per entity, and keep their values when the module is rebuilt while the game
plays.

## Attach it and play

Once the build that New Script started finished, select an entity, **Add Component > Script** in the Inspector, and pick
the class: the Inspector offers the classes of the built scripts, so a class you added by hand needs **Scripts > Build
Scripts** (Ctrl+B) first. Then press **Play** (Ctrl+P): when the scripts changed since they were last built (a file
edited, added or removed), or were never built, Play builds them first and starts the game once the build succeeded. The
status bar shows "Building to play"; click it to cancel.

A project whose scenes use no script yet is not asked to build: its status bar says "Scripts unused" until an entity has
a Script component.

## When the build fails

The status bar's pill turns to "Build failed"; click it, or open **View > Problems**: the Problems panel lists every
error and warning with its file (relative to the project) and line. **Double-click** one to open the file at that line
in your code editor; hover it to see the whole message and path. A play whose build failed shows the Problems panel by
itself, and every failed build says so in a toast at the bottom right, whose **Show Problems** opens the panel. The
Console has the whole build output; messages that name a file and line open it when clicked.

## Your code editor

Strata opens script files in the editor you choose under **Scripts > External Editor...** (the External Editor page of
**File > Preferences...**, see [Settings.md](Settings.md)): a command with placeholders. The page lists the editors it
finds on your machine (VS Code, the Visual Studio the engine builds with, CLion); click
one to use it. Commands look like

```text
code -g {file}:{line}:{column}
"C:/Program Files/Microsoft Visual Studio/18/Community/Common7/IDE/devenv.exe" /Edit {file}
clion --line {line} {file}
```

`{file}`, `{line}`, `{column}` and `{directory}` (the project's `Scripts` folder) are filled in; without `{file}` the file
is passed last. The program is a path, or a name found in the folders of `PATH` like a command prompt finds it; the page
shows which program the command starts, and **Apply** refuses one it cannot find. It is started directly, not through a shell, so
it cannot be a `.cmd` or `.bat` file: VS Code's `code` in `PATH` (a batch file on Windows) starts `Code.exe` beside it
instead. Without a command, files open in the application your system uses for them. The setting is yours (one of your
preferences, kept in your user data, not in the project); the environment variable `STRATA_EXTERNAL_EDITOR` overrides it.

### IntelliSense and building in the IDE

The editor writes `Scripts/CMakePresets.json` with the toolchain its builds use, the configuration and the Strata
folder, so IDEs resolve the SDK's headers:

- **Visual Studio**: File > Open > Folder... on the project's `Scripts` folder; it picks the "strata" configure preset.
- **VS Code** with the CMake Tools and C/C++ extensions: open the `Scripts` folder and select the "strata" preset.
- **clangd** and other tools that read `compile_commands.json`: the Ninja and Makefile generators write it into the build
  folder (`.strata/Scripts/Build`, and `.strata/Scripts/IDE` for the preset).

A build from the IDE writes the module where the editor loads it, so the editor hot reloads it like its own build. The
presets hold paths of your machine: the `.gitignore` the editor writes next to them keeps them out of version control,
and the editor rewrites them when the engine or its compiler changes (unless you removed the `strata.dev/editor` vendor
entry to keep your own).

## Input actions and rebinding

Read the player's controls through the project's input actions (**Project Settings > Input Actions**) rather than fixed
keys, so that players can choose other controls:

```cpp
if (Input::IsActionPressed("Jump"))                          // A Button: also IsActionDown, IsActionReleased
	controller.Jump(5.0f);
const glm::vec2 move = Input::GetActionValue("Gameplay/Move"); // A Vector2: WASD or a stick, length at most 1
const float steer = Input::GetActionAxis("Steer");            // An Axis: -1 to 1
Input::SetActionMapEnabled("Vehicle", true);                  // A disabled map's actions read as up (held ones release once)
```

Actions also see a control let go as the game stops reading the devices (its window goes to the background, or the
editor's Game view loses the focus), which `Input::IsKeyReleased` and the other device reads do not report: a charge
released on `IsActionReleased` fires, one on `IsKeyReleased` would wait for the next press.

Name an action `<Map>/<Action>`, or by its bare name when no other map has an action of that name: the map **UI** has
`Left`, so a game's own `Left` needs its map's name (`Gameplay/Left`). A misspelled or ambiguous name reads as up, and
the Console says which script asked. A rebinding menu shows `Input::GetActionBindings("Jump")` (texts such as
`Key/Space` or `Gamepad/A`), sets the player's choice with `Input::SetActionBindings("Jump", {"Key/J"})` (refused when the
action's kind cannot use it), offers `Input::ResetActionBindings()` to go back to the project's bindings, and calls
`Input::SaveBindings()` when it closes: the next session starts with them. To let the player press the new control,
call `Input::BeginBindingCapture()` (or `BeginBindingCapture(InputDevices::Gamepad)` for a gamepad's row) and then
`Input::PollBindingCapture()` every frame: it returns the binding of the first control pressed while the game's window
is in front (a pad touched in another program, or held as the player comes back, is not taken), which you pass to
`SetActionBindings`. While it listens no action reacts and a mouse click it captures presses no button of the game's UI,
so the control the player presses (even Escape, when the menu closes on an action) does not also close the menu; code
that reads the keys themselves (`Input::IsKeyPressed`) still sees it. `Input::CancelBindingCapture()` stops listening, for a timeout or a Cancel button. In the editor they are kept in the project's
`.strata/Saves` folder, beside the game's save files, and replace the project's bindings of those actions at every Play
until the game saves others.

## Saving the game

`SaveData` (`#include "StrataScript/SaveData.h"`) keeps a game's progress in one save file, so you need no format of
your own: values by key (ints, floats, strings and vectors) and records of entities (whether each is active, and where it
is).

```cpp
SaveData save;
save.SetInt("Level", level);
save.SetVector("Checkpoint", player.GetTransform().GetWorldPosition());
save.RecordEntities("Coin");                 // Every entity tagged Coin, and that these were all of them
save.Write("Slot 1");

SaveData loaded;
if (loaded.Read("Slot 1"))                   // False, changing nothing, when there is no save (yet) or the file is damaged
{
	level = static_cast<int32_t>(loaded.GetInt("Level", 1)); // The fallback when the key is missing
	loaded.RestoreEntities("Coin");          // Recorded coins as they were; coins collected before the save are removed
}
```

Save at quiet moments (a checkpoint, a menu): writing and reading touch the disk before they return. `RecordEntity` and
`RestoreEntities()` do the same for single entities (a door, a switch, a moved crate). Records find their entities by
id, which the entities placed in the scene keep in every run; entities spawned while playing get new ids each run, so
save what they stand for as values (how many, where). In the editor the saves are in the project's `.strata/Saves`
folder; an exported game keeps them in the player's data folder. If your scripts already declare a `SaveData` of their
own, rename it or write `::SaveData`: since 0.10.0 the SDK has one.

## When the player switches away

`Game::IsFocused()` is false while the player is in another program. The game goes on running then, without their input:
pause it, or turn its sound down, in the update where it turns false. A minimized game stands still, its sound with it;
a fullscreen one is minimized as the player presses Alt+Tab, and its first update once they are back still reads false,
so the same few lines pause it too.

```cpp
const bool focused = Game::IsFocused();
if (m_WasFocused && !focused)                // Only as they leave: a game started behind other windows runs
	Pause();
m_WasFocused = focused;
```

In the editor it is the editor's own window that counts, so you can click into the Inspector and tune a playing game. The
First Person kit's pause menu opens this way, and both of its menus silence the game with `Audio::SetMasterVolume(0)`
until the player is back (`FollowFocus` in `FirstPerson.cpp`).

## Graphics options

An options menu offers the project's Graphics Quality to players ([Graphics.md](Graphics.md)) through
`StrataScript/Graphics.h`:

```cpp
Graphics::SetPreset(QualityPreset::Low);                // Low, Medium, High, Ultra (Custom: the values below)
Graphics::Set("ShadowCascades", 3);                    // One setting by name; the preset becomes Custom
Graphics::Set("ShadowResolution", "2048");             // A choice by its name, never its position
const std::optional<QualityPreset> preset = Graphics::GetPreset();
for (const GraphicsOption& option : Graphics::Options()) // Name, Title, Description, Type, Min, Max, Choices, Source
	Log::Info(option.Title, ": ", option.Description);
Graphics::Reset();                                     // Back to the project's quality, or the recommended one
Graphics::Save();                                      // Kept for the next run
```

Changes apply from the next frame (a change of shadow resolution rebuilds the shadow maps once, so do it in a menu, not
during play). `Save` writes them to the engine's file beside the save files; the game reads it when it starts, and
`<Game> --quality` overrides it for one run (an option's `Source` then says `CommandLine`). `Source`
says `Recommended` for an exported game's preset that nobody chose
([What a player starts with](Graphics.md#what-a-player-starts-with)). Options a later engine adds
appear in `Options()` without new code: read and set them by name.

## Following moving things

Games, Play and Simulate draw what moves in fixed steps (bodies, characters, what your scripts move in `OnFixedUpdate`)
between its last two physics steps, so it moves smoothly on any display (Project Settings > Physics > Timing >
Interpolation). A camera or an effect that follows such a body reads where it is drawn, in `OnLateUpdate`:

```cpp
void OnLateUpdate(float deltaTime) override
{
	const glm::vec3 target = Target.GetTransform().GetDrawnPosition() + glm::vec3(0.0f, 1.5f, 0.0f);
	// ... place the camera from target
}
```

Following `GetWorldPosition()` instead makes the body judder against the camera at frame rates above the step rate.
`Time::GetStepAlpha()` says how far between the two steps' poses the frame draws. Teleports (`GetRigidBody().Teleport`,
a character controller's `Teleport`) are drawn where they land; after moving an entity far by setting its transform in
`OnFixedUpdate`, call `GetTransform().ResetInterpolation()` so that it is not drawn sliding there. Move what others ride
(a platform) in `OnFixedUpdate`, so that it and its riders are drawn together.

## Hot reload

Build while the game plays and the new code takes over: every script instance is recreated with its fields kept, and
`OnReload` runs instead of `OnCreate`. Members that are not fields start over. A build the IDE makes reloads the same
way.

## When a script crashes

A crash in a script (a null pointer, a division by zero, an exception that escapes) stops play mode and disables the
scripts until they are rebuilt or reloaded; the editor keeps running. A toast tells you at once (**Show Problems** leads
to the crash), and the Console and the Problems panel say where it happened:

```text
Script crash in DoorOpener::OnUpdate on entity 'Door' (...): Access violation writing address 0x0000000000000000 ...
The script crash in DoorOpener::OnUpdate happened at C:/Games/Castle/Scripts/DoorOpener.cpp(18) in DoorOpener::OnUpdate
```

On Windows the file and line come from the module's program database (the PDB next to it, which every configuration
writes); the Problems panel also lists the stack's frames with their files. In an optimized build the compiler copies
small functions into their callers ("inlining"): the report still names the line that crashed, and the next frame is the
call it was copied into (frames of copied functions are marked "(inlined)"). On Linux and macOS the report names the
function and the offset in the module (file and line are not read there). Fix the code and press Play: it builds first.

## Debugging with a debugger

Attach your debugger to the running editor (Visual Studio: Debug > Attach to Process..., `StrataEditor.exe`; VS Code:
"Attach" with the C++ debugger) and set breakpoints in your script files. The editor runs the module from a private copy
(so builds can replace the original while it runs), in a folder under your user data (`Strata/Runtime`); the copy still
names its PDB, which stays in `.strata/Scripts/Bin`, so breakpoints bind. If your debugger does not find the symbols, add
`.strata/Scripts/Bin` to its symbol search path. Pausing in the debugger pauses the whole editor.

## Where builds happen

Builds run in `.strata/Scripts/Build` of the project (the module goes to `.strata/Scripts/Bin`), in the configuration
the editor was built in. An editor built from source uses the CMake and compiler it was built with. A downloaded Strata
finds them on your machine at its first build: on Windows Visual Studio 2022 (17.10 or later) or 2026 with its C++ tools
and a CMake that knows that Visual Studio (one in `PATH`, in Program Files or the one Visual Studio ships), on Linux and
macOS the system's C++ compiler, Ninja or Make and CMake 3.25 or later; without them the build says what to install, and
`script.status` names the toolchain the next build uses. Scripts build against the SDK in the Strata folder. With Visual
Studio, a project in a deep folder would make MSBuild's file tracker fail (it cannot create files at paths over 259
characters): such projects build in a folder of your user data instead (`Strata/Builds/<hash of the project's folder>`),
and the build's first log line says so. Only when even that is too deep is the build refused, with a shorter folder to
move the project to.
