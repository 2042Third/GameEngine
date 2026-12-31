# Strata documentation

Documentation of how Strata works. Rules for changing it live in [AGENTS.md](../AGENTS.md); this folder explains the
design and links to the code that implements it.

- [DeveloperGuide.md](DeveloperGuide.md): the Strata Developer Guide, the details of how to work in every area that
  AGENTS.md has rules for: the repository layout and engine modules, the build requirements and options, packages and
  releases, the test runners, the perf lab and the feature test, the asset pipeline, scripting, audio, animation, the
  editor and its commands, rendering, automation and the editor's fonts. Read the section of the area you work on before
  changing it.
- [Architecture.md](Architecture.md): the targets and their dependencies, the engine modules, the frame loop and the
  scene runtime lifecycle, the threading model, the asset pipeline, streaming and residency (memory budgets, eviction,
  the load queue), the render scene, animation, scripting, the editor, export and the runtime.
- [Roadmap.md](Roadmap.md): what Strata is meant to be (its pillars), the waves of workstreams that get it there, and
  the status: what each landed wave delivered and the open items later waves own.

## Manual

Guides for people making games in the editor. A build turns them into the pages Help > Manual opens
([The Manual](DeveloperGuide.md#the-manual)):

- [Manual/README.md](Manual/README.md): the first page: a first hour, every guide, and the words the editor uses.
- [Manual/Scripting.md](Manual/Scripting.md): starting from the First Person kit, creating, building, debugging and
  hot-reloading scripts, the Problems panel, crash reports with file and line, opening scripts in an IDE (CMake presets
  for IntelliSense) and attaching a debugger.
- [Manual/Worlds.md](Manual/Worlds.md): worlds of streamed cells: layers, editing by cell, the cell map, saving,
  cooking, playing and exporting, streaming sources and the script API, and their limits.
- [Manual/Animation.md](Manual/Animation.md): a character's animation graph in the editor: parameters, clip setups and
  their events and sync tracks on the Clip Timeline, state machines, blends, layers and bone masks, foot and two-bone
  IK, the live preview, and driving the graph from scripts, following the Third-Person robot.
- [Manual/Navigation.md](Manual/Navigation.md): characters that find their way: baking the walkable surface (its
  settings, the overlay, the bake's warnings), paths in scripts, NavAgents (movement, avoidance, following a target,
  statuses) and a skeleton that chases round walls.
- [Manual/Materials.md](Manual/Materials.md): a texture library's maps in a material (slots by suffix, channels, the
  grayscale-shared warning, Specular), and how a material lays its textures on a surface: UV Projection (the mesh's
  coordinates, or boxes in meters in the entity's own axes or the world's), UV tiling and offset, which suits what, the
  Create menu's blockout grid and the default of new materials for blocks, and decals: materials laid over other surfaces
  (stains, signs, cracks).
- [Manual/Shaping.md](Manual/Shaping.md): resizing boxes from one side with the Resize tool (T), snapping faces to the
  grid or a surface, typed sizes, the Inspector's Dimensions and anchors, children, and the 3D cursor (Shift+right
  click, Shift+S).
- [Manual/Physics.md](Manual/Physics.md): bodies and colliders (static, dynamic and kinematic bodies, their fields),
  triggers, collision layers, the Character Controller (riding platforms, Push Strength), kinematic platforms, and
  physics joints (not a skeleton's joints): the seven kinds, Body A and Body B, connecting bodies with Connect and
  Connect as Chain at the pivot, seeing joints, the Inspector's live readings with Break and Repair, and the commands
  agents use.
- [Manual/Audio.md](Manual/Audio.md): sound: importing clips (formats, decompressed or streamed), the Audio Source and
  its 3D falloff, the listener, music, one-shots from scripts and the players' volume.
- [Manual/Importing.md](Manual/Importing.md): bringing glTF models in, units and axes (exporting from Blender), the size
  warning and its Scale buttons, exporting a model again while the editor runs (and when not to: adding animations to a
  character you did not make), and import settings.
- [Manual/AnimateInBlender.md](Manual/AnimateInBlender.md): a character's animations made in your own Blender: from a new clip to
  a robot that strafes, changing a clip, your own `.blend`, the script lines for aiming, and repairing a character somebody
  exported over.
- [Manual/Prefabs.md](Manual/Prefabs.md): making prefabs, placing instances, overrides (the prefab bar, the marks,
  Apply and Revert), how prefab changes reach instances, and unpacking.
- [Manual/GameView.md](Manual/GameView.md): playing and testing in the editor: the Scene and Game views, resolutions,
  game input and the mouse, pausing and stepping.
- [Manual/SceneView.md](Manual/SceneView.md): the Scene view: moving around and the navigation preferences, axis views
  and the numpad, the view menu, layouts of up to four views and what they cost.
- [Manual/GameUI.md](Manual/GameUI.md): menus and HUDs: canvases, anchors and scale modes, the look of images, texts and
  widgets, buttons and sliders in scripts, keyboard and gamepad navigation, testing UI with commands.
- [Manual/Lighting.md](Manual/Lighting.md): lights and their units (lux, candela, nits) with reference values, exposure,
  the sky, height fog, shadows, reflection probes and rooms, screen-space and planar reflections, water, global
  illumination and the path-traced view.
- [Manual/Camera.md](Manual/Camera.md): the camera's image on the Post Process component: exposure (metering,
  adaptation, the key), the tone curves, white balance and grading, bloom, the vignette and motion blur, what each costs,
  and recipes for a sunny day, an interior and a night.
- [Manual/AntiAliasing.md](Manual/AntiAliasing.md): FXAA and TAA, which suits which look, the players' choice, how many
  frames TAA keeps and when it trails, the Sharp and Original presets and every tunable of Custom, and TAA's limits.
- [Manual/Graphics.md](Manual/Graphics.md): graphics quality: the presets and what each costs, where quality is chosen
  (the project, the Scene view, pictures, a run), what a player starts with, ray tracing, players' options in a game's
  menu, and why there is no render scale.
- [Manual/Effects.md](Manual/Effects.md): fire, smoke, sparks and dust: placing presets with Shift+A, the Scene view's
  preview (Play All, the preview bar), editing an effect in the Asset tab, how particles look (Shape: Dot or Puff) and
  effects in scripts.
- [Manual/Settings.md](Manual/Settings.md): the Project Settings panel (the start and loading scenes, the game's title,
  version and icon, what exports keep, collision layers, input actions and the settings the engine and the game define)
  and the Preferences window (the external editor, the size of the interface), undo, saving and moving from 0.5.0.
- [Manual/Saving.md](Manual/Saving.md): saving and settings: `SaveData` and save files, where saves are kept in the
  editor and in exported games, and the players' controls, graphics options and other settings.
- [Manual/Exporting.md](Manual/Exporting.md): exporting a game: the Export Game dialog, what the folder holds, running
  it and its options (`--quality`, `--headless`), its log, saves kept apart from the editor's, and exporting again.
- [Manual/Keymap.md](Manual/Keymap.md): the Strata and Blender keymaps and choosing one, Blender's G, R and S with
  constraints and typed amounts, the pivot, grid snapping, the status bar's keys, and every action's keys in both presets.

## Releases

What each release of Strata delivers, for the people who download it, and what the archives hold:

- [Releases/0.11.0.md](Releases/0.11.0.md): Strata 0.11.0 (wave 11: frames that cost much less while the camera
  moves, no freeze at a game's first start and a preset recommended for the player's graphics card; mirrors, polished
  floors and water; ray-traced reflections as a choice and the Path Traced view; rooms lit place by place, without
  haze; animations made in the person's own Blender; doors for agents; the First Person Kit with saving, a HUD and
  music; the Manual in the editor; global illumination still experimental and off).
- [Releases/0.10.0.md](Releases/0.10.0.md): Strata 0.10.0 (wave 10: rooms lit by fitted Room Probes, soft lamp shadows;
  materials with separate maps and box projections, decals; particle effects with lit fire; physics joints; navigation
  meshes and agents; the First Person Kit; prefab edit mode; selecting, hiding and snapping as in Blender; seven new
  Manual pages; global illumination in world cells, still experimental and off).
- [Releases/0.9.0.md](Releases/0.9.0.md): Strata 0.9.0 (wave 9: animation graphs ported from Esoterica, with state
  machines, blends, clip setups, IK, the graph editor and debugger, and the Third-Person robot made as a graph; an editor
  for Blender's hands: gizmos that answer at every angle, a Blender keymap, up to four Scene views, shaping from one side;
  global illumination's history in probe space, still experimental and off).
- [Releases/0.8.0.md](Releases/0.8.0.md): Strata 0.8.0 (wave 8: global illumination of world-space radiance cascades,
  experimental; rect lights with soft shadows; many shadowed point and spot lights; stable sun shadows; motion drawn
  between physics steps; shaders in Slang; the High Desert Outpost showcase; capture tools for agents).
- [Releases/0.7.0.md](Releases/0.7.0.md): Strata 0.7.0 (wave 7: Graphics Quality presets and the players' graphics
  options, the sun's physical shadows, the Filmic tone curve and a camera's lens, energy-conserving materials, faster
  physics and editor).
- [Releases/0.6.0.md](Releases/0.6.0.md): Strata 0.6.0 (wave 6: temporal anti-aliasing, shadows of point and spot
  lights, reflection probes and screen-space reflections, height fog, a physical atmosphere, light units, clear coat and
  glass; Project Settings and Preferences, input actions with rebinding, collision layers for the whole project and the
  game's identity in exported games).
- [Releases/0.5.0.md](Releases/0.5.0.md): Strata 0.5.0 (wave 5: physics on box3d instead of Jolt, and three sample
  games beside Tetris: the Third-Person Adventure, the Open World and the Physics Playground).
- [Releases/0.4.0.md](Releases/0.4.0.md): Strata 0.4.0 (wave 4: worlds streamed in cells, GPU-driven rendering, game
  UI, background saves, the Game view, prefab overrides, exact play-testing, engine modules).
- [Releases/0.3.0.md](Releases/0.3.0.md): Strata 0.3.0, the first release (waves 1 to 3).
- [Releases/PackageReadme.md](Releases/PackageReadme.md): the `README.md` of the release archives (requirements, first
  start, making a game, connecting an AI agent). How releases are cut: DeveloperGuide.md, "Releases".

## Elsewhere in the repository

- [AGENTS.md](../AGENTS.md): the source of truth for rules, which agents load into every session: the golden rules,
  building, code style, architecture rules, a digest of the hard rules of every area (testing and the feature test, the
  asset pipeline, the script ABI, audio, animation, the editor, rendering, automation) and the pre-commit review
  checklist. Their details are in [DeveloperGuide.md](DeveloperGuide.md).
- [README.md](../README.md): features, building, and making a game with the editor.
- [.claude/skills/](../.claude/skills/): task playbooks, see [Skills](#skills).
- [Samples/](../Samples/): example games as editor projects, see [Samples](#samples).
- [StrataTests/FeatureTest/](../StrataTests/FeatureTest/): the feature test project, a scene with every component
  and scripts that use the whole SDK (DeveloperGuide.md, "Feature test").
- [ThirdPartyNotices.md](../ThirdPartyNotices.md): third-party components and their licenses.
- [GameEngineDoc.md](../GameEngineDoc.md): the original project brief.

## Skills

Task playbooks for people and AI agents, in `.claude/skills/<name>/SKILL.md`:

| Skill | Use it to |
| --- | --- |
| [strata-build-test](../.claude/skills/strata-build-test/SKILL.md) | Build, run the test suites, verify a change. |
| [strata-add-component](../.claude/skills/strata-add-component/SKILL.md) | Add or change an ECS component. |
| [strata-scripting](../.claude/skills/strata-scripting/SKILL.md) | Write, build, debug and ship game scripts. |
| [strata-editor-automation](../.claude/skills/strata-editor-automation/SKILL.md) | Drive the editor (CLI, MCP). |
| [strata-make-a-game](../.claude/skills/strata-make-a-game/SKILL.md) | Make a whole game through the editor. |

## Samples

Each sample is a project with its `README.md` (what it shows, controls, how it was made), `CREDITS.md` and
`Picture.png`, and a CTest that plays it through the editor (`StrataTests/Editor/SampleProject.cmake`,
[Samples](DeveloperGuide.md#samples)):

- [Samples/ThirdPerson](../Samples/ThirdPerson/): Sky Islands, a platformer course over floating islands for an animated
  robot (a character controller, an animation graph made through commands: blended locomotion with feet in step,
  jumps, gestures on an upper-body layer, foot IK, footstep events; a follow camera), with a main menu,
  settings kept in a save file, a pause menu, a loading scene and an attract mode.
- [Samples/OpenWorld](../Samples/OpenWorld/): a 768 m island streamed in cells, 20,000 props drawn on the GPU, foxes,
  camps and a day that turns into night; a tour, flying, walking and teleports.
- [Samples/PhysicsPlayground](../Samples/PhysicsPlayground/): seven physics stations and about 630 bodies (17 of them
  on joints) to fly through: stacks, dominoes, a ball pit, a goal, ghosts on their own collision layer, a ramp and
  joints (a self-closing door, a door a pressure plate lifts, a lever that opens a sliding gate, a chain lamp); shots,
  grabbing and a tool panel.
- [Samples/FirstPerson](../Samples/FirstPerson/): the First Person Kit, a start for first-person games: a player who
  walks, runs, jumps, looks with the mouse or a gamepad, carries and throws crates (`Physics::Grab`), a lever that unlocks
  a hinged door, a room lit by a Room Probe, and main, pause and settings menus (graphics preset, volume, sensitivities,
  rebinding) as prefabs.
- [Samples/Tetris](../Samples/Tetris/): a complete game an AI agent made through editor commands only (`Tetris.stproj`,
  `Assets/` with `.meta` files, C++ scripts in `Scripts/`). Open a copy of it from the launcher (Open Sample, or
  `project.openSample`) and press Play, which builds its scripts first; `StrataEditor --project Samples/Tetris` opens
  the sample itself, to change it. `Samples/Samples.json` lists the samples. The CTest `StrataEditor.Tetris`
  (`StrataTests/Editor/SampleProject.cmake`) plays a copy with simulated input, checks its HUD, exports it and runs the
  exported game headless.

## Keeping the documentation current

- A change that makes a statement here wrong updates it in the same commit (AGENTS.md, review checklist item 5).
  Statements name the files and types they describe, so they can be checked against the code.
- Rules and conventions belong in AGENTS.md, their details in DeveloperGuide.md (a rule AGENTS.md shortens is stated in
  full in the guide and changed in both, a rule AGENTS.md keeps whole is only there, and AGENTS.md stays under 40,000
  characters); they are linked from here, not copied.
- Markdown with lines of at most 120 columns. DeveloperGuide.md keeps the wrapping of the text it took over from
  AGENTS.md, so that `git blame -C` follows each of those lines into AGENTS.md's history.
