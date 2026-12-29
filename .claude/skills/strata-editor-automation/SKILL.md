---
name: strata-editor-automation
description: Drive the Strata editor from outside, as an AI agent, through StrataCLI or its MCP server - start or find an editor (headless), discover its commands, create projects, import assets, build scenes from entities, components and prefabs, play and inspect (with simulated keyboard and mouse input), undo, save, capture the viewport and export a playable game. Use whenever you need the editor to do something (build or change a game, check a scene, export) rather than change the engine's code.
---

# Driving the Strata editor (StrataCLI and MCP)

Every editor feature is a **command** (`entity.create`, `scene.saveAs`, `project.export`, ...). The editor serves
all of them over a local, token-authenticated JSON-RPC connection (`EditorAutomation`), and two clients reach it:

- **StrataCLI** (`StrataCLI[.exe]`, next to `StrataEditor` and `StrataRuntime`: in the Strata folder of a downloaded
  release, or in `build/<preset>/bin/<Config>/` of a source checkout): one command per call, JSON result on stdout.
- **MCP** (`StrataCLI mcp`): every command becomes a tool, `.` replaced by `_` (`entity.create` -> `entity_create`).

Both find the editor through its **session file** (`<user data>/Sessions/<pid>.json`, written by the editor,
holding the port and the secret token; `<user data>` is `%LOCALAPPDATA%\Strata` on Windows,
`~/.local/share/Strata` on Linux and `~/Library/Application Support/Strata` on macOS). You never handle ports or
tokens yourself.

## 1. Get an editor

```sh
StrataCLI status                      # is one running? lists known editor sessions (never the token)
StrataCLI launch --no-gpu             # start one without window and GPU, no project; waits until it answers
StrataCLI launch --headless --project <dir>   # existing project; no window, but rendering works (captures)
```

- With a project, `launch` returns once the project is ready (its assets scanned and its start scene open), printing
  the progress to stderr ("Scanning the project's assets: 12,345 / 30,000"); a large project takes as long as it takes
  while it progresses, and `launch` fails only when nothing progressed for `--stall-timeout` seconds (default 60).
  `--no-wait-scan` returns as soon as the editor answers: edits and asset queries then wait until the project is
  ready, `editor.status` answers at once (`assets.scanning`). `strata_launch_editor` (MCP) waits the same way and sends
  `notifications/progress` when the call has a `progressToken`.

- `--no-gpu`: no graphics device at all (any machine, CI). `--headless`: no window but rendering works.
  `StrataEditor --no-ray-tracing` (started by hand) draws as on a graphics card without ray tracing, `--no-clip-distances`
  as on one without clip distances (no planar reflections).
  Without either, the editor opens its window (a human can watch).
- Started by hand: `StrataEditor --no-gpu [--project <dir>]` (keep it running in the background). It serves
  automation by default; `--automation-port <n>` fixes the port (default: a free one), `--no-automation`
  turns it off. A headless editor runs until `editor.quit` (or a signal), or with `--idle-timeout <seconds>` until
  no client has been connected for that long; it paces itself at 60 frames/s. `launch` passes
  `--idle-timeout <s>` when given; editors started through MCP close after 10 minutes without a client.
- Several editors: pick one with `--project <dir>` on every call; otherwise the newest is used.
- `STRATA_SESSION_DIR` moves the session directory; editor and clients must agree on it (tests use it). An editor
  started with it keeps its recent projects, preferences and log (`StrataEditor.log`) there too, never the user's. The
  directory is private (it holds tokens), which **needs NTFS permissions on Windows**: on an exFAT or FAT32 drive the CLI
  stops with exit 2 ("... keeps no file permissions ... needs NTFS permissions"), so put it on an NTFS drive. An editor
  `launch` (or MCP) starts with a window keeps its panel layout in `EditorLayout.ini` in the session directory (this one,
  or the user's default), never in the layout of the editor the user opens; `launch --layout <file.ini>` names another
  file (ignored with a note on stderr by `--headless` and `--no-gpu`, which have no panels).

## 2. Call commands

```sh
StrataCLI list                              # every command with its one-line description
StrataCLI list --json                       # ... with the JSON Schema of each command's parameters
StrataCLI call editor.status                # start here: project, scene, play state, selection, undo, errors to look
                                            # at (unread log errors, script build, script fault, failed imports), assets
StrataCLI call editor.status '{"sections": ["editor", "automation"]}'   # more: window, UI scale, frame rate,
                                            # clients; "all" for everything
StrataCLI call entity.create '{"name": "Player"}'
StrataCLI call entity.create @params.json   # params from a file (no shell quoting problems)
echo '{"frames": 60}' | StrataCLI call editor.wait -     # params from stdin
StrataCLI call viewport.capture --save-image shot.png    # image results are written to a file (needs rendering)
```

- On Windows, quoting JSON on the command line is fragile (PowerShell strips inner quotes): prefer `@file` or `-`.
- On Windows `StrataEditor` and exported games are windowed programs: PowerShell neither waits for them nor sets
  `$LASTEXITCODE` unless their output is piped (`StrataEditor --version | Write-Output`); bash, CTest and StrataCLI
  wait.
- Exit codes: `0` success (result on stdout); `1` the editor answered with an error (`{"code", "message",
  "data"}` on stderr); `2` no editor reachable or the connection was lost; `3` invalid command line; `4` no
  answer within `--timeout` (the editor is still there and the command may still finish: wait or call
  `editor.status`, do not start another editor); `5` `--save-image` could not write the image.
- `--timeout <ms>` (default 30000) bounds the wait for one call. Commands that take frames (`editor.wait`,
  captures, builds) answer only when they finish.
- The person at the editor sees you: the status bar reads "Agent connected · <your MCP client's name>" (StrataCLI calls
  name themselves "StrataCLI"), the viewport names your latest command ("Agent: entity.create · 3 s ago") and outlines
  what it changed for a moment, and the Activity panel (`editor.showPanel {"panel": "Activity"}`) lists every command
  you, the person and scripts ran, with Re-run and Undo to here.

### MCP

Register the server with your MCP client, e.g. `{"command": "<bin>/StrataCLI", "args": ["mcp"]}` (Claude Code:
`claude mcp add strata -- <bin>/StrataCLI mcp`; `<bin>` is the folder that holds StrataCLI, see above). Tools:

- `strata_status`, `strata_launch_editor` (`project`, `headless`, `noGpu`; without `project` it starts an empty
  editor, or reconnects to the empty one it started before), `strata_describe`, `strata_toolsets` and `strata_call`
  (`method`, `params`: any command, listed or not) are always there.
- While an editor is connected, the commands of the enabled **toolsets** are tools, with the first sentence of their
  description and their schema as `inputSchema`. `core` is enabled by default: `editor.status`, `editor.batch`, `log.read`, projects,
  `scene.open`/`save`/`info`/`hierarchy`, `entity.create`/`get`/`find`/`delete`, `component.add`/`set`,
  `prefab.instantiate`, `asset.list`/`info`/`import`, `material.create`, `script.build`/`status`, `play.start`/`stop`/
  `step`, `input.sequence` and `viewport.capture`. The others are in `scene`, `assets`, `play`, `scripts`, `animation`,
  `viewport`, `streaming`, `perf`, `editor`, `ui`, `world` and `settings` (the project's settings and the preferences).
- `strata_describe` lists the toolsets (`{}`), a toolset's commands (`{"toolset": "scene"}`) or one command's full
  description and schema (`{"command": "entity.rename"}`); read it before a command whose short description leaves you
  unsure. `strata_toolsets {"enable": ["scene"]}` lists a toolset's commands as tools too (`"all"` for every command;
  `disable` takes them away again); `StrataCLI mcp --toolsets core,scene` (or `all`) chooses them at start. The tool list
  changes (`notifications/tools/list_changed`) when toolsets change and when an editor connects or goes away.
- Results come as text plus `structuredContent`; `{"Image": {"MimeType", "Data"}}` results come as image content.
- Once connected, the server stays with that editor (also when it opens another project, or restarts with the same
  project) and never silently switches to another one.

## 3. Discover before you act

| Question | Call |
| --- | --- |
| What is open, is it playing, unsaved changes? | `editor.status` |
| Are the project's assets still being scanned? | `editor.status`'s `assets.scanning` (`{phase, done, total}`, null once done): until the scan and the start scene after it are done, edits and asset queries wait (they answer once the project is ready); `editor.status`, `editor.wait`, `log.read` answer at once |
| Is a scene still opening, how far is it? | `scene.loadStatus` (`open` with `progress` and whether it is the project's `startScene`, `lastOpen` with how it ended, `play` for a switch a running game asked for, `subScenes` of the running game, `world` for the cells a world streams in the editor and the game; `{"wait": true}` answers once nothing is opening); also `editor.status {"sections": ["sceneLoad", "world"]}` |
| What did the person, other agents or I just do? | `editor.activity {since, limit, source, command}` (every command run: source UI / Automation with the client's name / CommandScript / Internal, a one-line summary such as "Rename 'Crate' to 'Box'", parameters, result or error, undo step, entities touched); page with `since` = the returned `latest`, or the latest first with `{"newest": true}` and `before` = the returned `oldest` |
| Are there unsaved changes a crashed (or discarding) editor left? | `scene.recoveryStatus` (entries with `id`, `sceneName`, `applicable`; the edited scene's `journal`), then `scene.recover {scene: <id or scene>, action: "apply" \| "discard"}` |
| Which projects did the user (or an agent) open lately? | `editor.recentProjects` (name, project file path for `project.open`, `lastOpened`; editors run with `--commands` or `--frames` list what they opened without saving it); `editor.removeRecentProject {path}` takes one off |
| What can a new project or scene start from? | `project.templates` (`empty`, `basic3d`) |
| Is there a finished game to learn from? | `project.samples` (e.g. `Tetris`, each with its `picture`: a PNG path, or null); `project.openSample {sample, directory, name?}` opens a copy in a new directory, called `name` (default: the directory's name; the sample stays as shipped; `play.start` builds its scripts first) |
| Did something fail that I have not seen? | `editor.status` `errors`: `unread` (errors logged since your last `log.read`), `scriptBuild {failed, errors}`, `scriptFault`, `importFailures`; then `log.read`, `script.status` or `asset.info` |
| Does the person at the editor see the launcher or the editor? | `editor.status` (`editor.launcher`; `{"sections": ["editor"]}` adds `gpu` and `startupSeconds`) |
| Did the game ask for fullscreen or a resolution, lock the cursor, where do its saves go? | `editor.status {"sections": ["game"]}` (`windowRequests`, recorded but not applied in play mode; `cursor`; `saveDirectory`, the project's `.strata/Saves`) |
| Which commands and parameters exist? | `editor.commands` (or `list --json`): each with `kind`, `mayDefer` (answers frames later; `editor.batch` refuses it), `waitsForAssets` (waits for the asset scan) and `results` (`"content"` or `"session"`) |
| Which files can be imported, by which importer? | `asset.types`: each asset type with `nativeExtension` (the engine's own documents) and `importers: [{name, version, extensions}]` |
| Which components and properties (types, ranges, enum values)? | `component.list` |
| Which assets exist? | `asset.list` (`type`, `path` filters), `asset.info` (meshes, models, prefabs: `bounds`, their size as placed; a file of clips alone answers `animationsOnly`, their number, and cannot be placed) |
| What uses an asset (before deleting it)? | `asset.findReferences` (`asset.delete` refuses while anything does) |
| What does a material hold, which properties exist? | `material.get` (values, and each property's type, range, options) |
| What state do the scripts hold (a score, a timer)? | `script.get` (live field values while playing) |
| What is in the scene? | `scene.hierarchy`, `entity.find` (`name`, `tag`, `component`, `box: {min, max}`, `limit`), `entity.get` |
| Where is it, how big? | `entity.get {"entity", "world": true}`: `world` (position, rotation as `euler` degrees and `quaternion`, scale) and `bounds` (`min`, `max`, `size`, `center`; `pending` while a mesh loads) |
| What does the person have selected, what does the inspector show? | `selection.get` (`entities`, the last is the primary one; `inspectedAsset` while the inspector shows an asset); `selection.set {entities?, asset?}` changes them |
| Select what a box of a view holds, or what is like the selection | `selection.box {rect: {x, y, width, height}, view?, mode?: "replace" \| "add" \| "remove", through?}` (the view's pixels; without `through` what its image shows, which needs a drawn view; `through: true` everything in the box, also behind); `selection.similar {by: "prefab" \| "mesh" \| "material" \| "tag"}` adds what is like the selection |
| Hide entities for editing, lock them, isolate them in one view | `viewport.hide {entities, hidden?, unselected?}` and `viewport.reveal` (the Scene views only; the game and captures with `camera: "game"` still show them), `viewport.lock {entities, locked?}` (drawn, never picked in the view), `viewport.localView {view?, entities}` or `{view?, off: true}` (Blender's local view); `viewport.getHidden` lists all three. Rays without a view (`scene.raycast {origin, direction}`, `asset.place {ray}`) go through hidden entities (`asset.place {ray, view}` also through what that view's local view leaves out); with `all: true` `scene.raycast` lists every hit along the ray |
| What does the game play (sound)? | `audio.state` (play mode): `voices` (entity or null for one-shots, clip, group, playing, looping, position...), `oneShots` (`playing`, `played`, `dropped`), `listener`, `masterVolume`, `groupVolumes` |
| What happened (errors, script output)? | `log.read` (`{"newest": true, "limit": 20}` for the latest first, paging with `before` = the returned `oldest`; oldest first with `after` = the previous `latest`; `minLevel`; `logger`: `Strata` engine, `App` editor, `Script` scripts) |
| How much memory do assets use, what is loaded or streaming? | `asset.stats` (`assets: true` lists them; `sort`, `limit`; `importMemoryMB`: the imports' memory estimates against their budget); `asset.setBudget` changes the open project's budgets (MB of memory, staging and uploads per frame; ms of finalization and of upload steps per frame; `importMB`, the memory imports may take together: imports beyond it wait their turn) |
| Make a world | `world.create {"path": "Worlds/Island", "cellSize": 64}` (layers default to Terrain, Buildings, Props, Gameplay; opens it unless `open: false`) |
| Change a world's layers | `world.setLayers {"world": ..., "layers": ["Terrain", {"name": "Props", "cellSize": 32, "streamingDistance": 64}]}` (renames move folders; removing a layer with cells needs `deleteCells`) |
| Which cells of the open world are loaded, dirty, pinned? | `world.status {"cells": true}` (null `world` when the edited scene is no world); `world.edit {"editLayer": "Props", "visibleLayers": [...], "radiusScale": 2}`; `world.loadCells {"cells": [{"layer": "Ground", "x": 3, "z": -1}], "wait": true}` (pinned until `unpin`/`unpinAll`). People see the same in the Streaming panel's cell map, the Hierarchy's world strip (edit layer) and its search terms `l:Props`, `l:persistent`, `cell:3,-1` (show them a cell's entities with `editor.showPanel {"panel": "Hierarchy", "search": "cell:3,-1"}`); `viewport.setSettings {"cellBounds": true}` outlines the cells around the camera in captures and the viewport |
| Put entities into a world's cells | Edits re-cell by position by themselves; new entities go into `world.edit`'s `editLayer` cell (default "Persistent"); `world.moveEntities {"entities": [...], "layer": "Props"}` (or "Persistent"); `scene.save` writes only dirty cells (`documents`) |
| How big is a world, which cells changed since its index? | `world.info {"world": "Worlds/Island.stworld"}`: layers (cell size, streaming distance), cells, `index.staleCells`, `maxBodiesInRadius` |
| Measure a world's cells (bodies, bounds) and size its physics | `world.cook {"world": ...}` with the persistent scene open: reads changed cells only, writes the index, sets the capacity (`apply`, default true; one undo step); fails naming entity IDs cells share |
| Are physics bodies missing collision, how full is the physics world? | `physics.stats` while playing: bodies (`parked`: static bodies of inactive entities, colliding with nothing, that box3d drops a second later), capacity (`maxBodies`, the room; `growthLimit`, the most it grows to; `reservedMB`), `waitingForSlot` (bodies without collision: only a world at its growth limit has them; below it box3d grows while bodies are created), last frame's `addedLastFrame`/`removedLastFrame`, `growths` |
| Why is physics slow, do piles settle? | `physics.stats` while playing: `step` (`ms`, box3d's `libraryMs`, Strata's `strataMs` and its `parts`, box3d's `library` stages), `sleep` (`awake`, `sleeping`, `islands`), `contacts` (`recycled` and `recycledShare`: box3d's reuse of resting contacts; pass `detail: true` to read box3d's counters once, or `physics.setDetailedStats {"enabled": true}` to have every step read them), `settling` (`maxSpeed` m/s, `settling` bodies above the sleep threshold, `restingJitterMm`), `settings` (the tuning in effect, `effectiveContactHertz`: the stiffness box3d uses, `source`); `editor.status` has `play.running.physics` (`bodies`, `awake`, `stepMs`) |
| Join bodies with physics joints (a door, a chain, a lift) | `physics.connect {"entities": [door], "type": "Hinge", "pivot": [x, y, z]}` (one body: held to the world; several: each to `active`, default the last; `"pattern": "Chain"` links them by distance; `pivot` `MedianPoint` / `ActiveElement` / `Cursor` / a point; `properties` for the joint component, e.g. `{"UseLimits": true, "LowerAngle": -90}`). The joint is a child of the body it holds; its local Y is the hinge's axis or the slider's rail (`rotation` turns it, Euler degrees). One undo step; refuses what physics would not simulate (an entity without a body, one body twice, no dynamic body), changing nothing; `properties` never name the bodies; a chain takes the median for `Cursor` |
| Is a physics joint set up right, does it hold, did it break? | `physics.jointState {"entities": [joint]}`: `bodyA` (null: the world), `bodyB` (`implicitBodyB`: the body above), `problem` (why physics would not simulate it, with the fix; null when fine) and, while playing, `running` (`state` active / pending / broken / disabled, `value` and `speed` along its axis, `force` N and `torque` N·m); `physics.breakJoint` / `physics.repairJoint {"entity"}` while playing |
| Is motion drawn between physics steps? | `play.state`'s `running.interpolation` (`enabled`, `stepAlpha`, `entities`) and `physics.stats`' `interpolation` (by role: `blended`, `composed`, `exact`). Play and Simulate draw what fixed steps move between its last two poses (the project's `Scene.Timing` `Interpolation`), so a capture while the game runs on the clock shows drawn poses; paused and stepped frames (`play.step`, `input.sequence`, `atFixedStep` captures armed while paused) show the simulated ones exactly |
| Tune how bodies settle (also while playing) | `project.setSettings {"section": "Physics.Simulation", "value": {"ContactRecycleDistance": 0.05, "SleepThreshold": 0.12}}`: the distance in meters (0 to 1, 0 off; default 0.05) within which box3d reuses resting contacts, and the speed in m/s below which bodies fall asleep (default 0.08; higher sleeps piles sooner); the value is the whole section, so fields left out take their defaults (read `project.settings` first to keep the others); the running game takes it at its next fixed step |
| Where does the frame time go (scripts, physics, uploads, rendering, UI)? | `editor.perf {frames?}` (per stage `avgMs`/`p50Ms`/`p95Ms`/`maxMs`, the frame, FPS, job threads' busy %; `gpu`: the GPU's stages and `boundBy`; `renderStats`: what the viewport's frame drew; `gameRenderStats`: the Game view's) |

Commands added at run time (for example `script.*`, `viewport.*`, `camera.*` when those features are present)
appear in `editor.commands` and as tools automatically. The viewport commands need rendering: they fail in an
editor started with `--no-gpu` (use `--headless`):

- `viewport.capture {width?, height?, camera?: "editor" | "scene", position?, target?, fov?, overlays?, debugView?,
  quality?, waitForAssets?, path?}` returns `{"Image": {"MimeType": "image/png", "Data"}, width, height, camera, view, waitedFrames,
  temporalFrames, overlays, pendingAssets, texturesBelowWanted, stalePoses, pendingTextGlyphs, previewLighting, screenSpaceTexts,
  hiddenScreenSpaceTexts, ui: {canvases, hiddenCanvases, elements, drawCalls, pendingGlyphs}, debugView, renderStats,
  screenSpaceReflectionsPending, tracedReflectionsPending, notice?, path?, incomplete, complete}`. Every wait below is bounded and the capture still
  succeeds when one runs out: check `complete` (true when the picture lacks nothing), else `incomplete` lists the JSON
  pointers of the fields that say what it lacks (`"/pendingAssets"`, `"/preExposureSettled"`, `"/temporalFrames"`,
  `"/previewLighting"`, `"/notice"`, ...). `renderer: {...}` switches techniques for that one picture to show what they
  do (`SpecularAntiAliasing`, `SpecularEnergyCompensation`, `DitherOutput`, `HorizonFade`, `HorizonCut`, `SpatialReflectionResolve`,
  `SpatialReflectionSkips`, `AmbientOcclusionDepthLevels`, `GPUDriven`, `OcclusionCulling`, `VisibilityFeedback`, `BatchAcrossMaterials`, `TextureStreaming`, `FadeLevelsOfDetail`:
  booleans; `GlobalIlluminationBounceGain` 0 for one bounce; `FXAASubpixel` 0.25 or 0.75); the editor's views and the game
  never draw with them, and the result's `renderer` echoes them. Automatic exposure meters each capture alone, so a switch
  that changes how much light there is re-exposes the whole picture: take such off/on pairs with the Post Process's
  `AutoExposure` off (`renderStats.exposure` says what automatic exposure metered). Text is complete in the picture, and
  so are the view's meshes, materials and textures: the capture renders again for up to about five seconds of frames while they load, up to about
  two more while textures still lack the finer mip levels the view wants, and a few while animated characters that
  animate only while seen (`CullingMode: WhenVisible`) still show an older pose, also while paused, and while mesh renderers
  the scene just gained are still on their way to the GPU (a few frames for a million; `waitForAssets: false` takes it
  at once, `renderStats.deferredInstanceBytes` says what still waited; `pendingAssets` says what was still loading,
  `texturesBelowWanted` what was still blurrier than
  wanted, e.g. under a texture budget, `stalePoses` the animators drawn in an older pose). A scene with temporal
  anti-aliasing (`PostProcess` `AntiAliasingMethod: "TAA"`) renders 8 frames of the complete view, also with
  `waitForAssets: false`, so the picture is the converged one the viewport shows (`temporalFrames`: 8; under the default
  `TAAPreset` `"Sharp"` with its light sharpening of the displayed image, as the game shows it). `position` +
  `target` (and `fov`) look from your own camera: the
  person's view (`camera.get`) does not move, and the result's `camera` is `"custom"`. `camera: "scene"` without a size
  takes the Game view's resolution when it has one (`viewport.setSettings {"gameView": {"mode": "1280x720"}}`, or
  `"16:9"`, `"4:3"`, `"custom"` with `width` and `height`; `"free"` follows the panel).
- **Motion as it plays** (trails, smearing, crawling edges): `viewport.capture {"live": true, "camera": "scene"}` renders
  nothing of its own: it returns what the Game view (`"editor"`: the Scene view) presented, its temporal history as it
  is, unsettled. `atFixedStep: N` waits for the first frame the view renders once the game's `fixedSteps` reached N, and
  `frames: n` (up to 16, with `path`: numbered files `<name>-1.png`...) records that frame and the next ones; the result's
  `images: [{fixedSteps, temporalFrames, width, height, path}]`. Start the game with `play.start {"paused": true}`
  (`fixedSteps` 0), send the capture from a second client or in the background (it answers once its frames ran;
  `editor.status {"sections": ["automation"]}` counts it among the pending requests), then run `input.sequence` or
  `play.step` with enough steps: every run of the same steps shows the same game state. It fails when
  the view does not render (hidden, collapsed, minimized, headless), play stops, or step N already ran; it refuses the
  parameters of rendered captures (`width`, `overlays`, `position`, `debugView`, `waitForAssets`...).
- The editor shows two views as tabs: the Scene view (the editor camera, also on the running game while playing: what
  you select and move there changes the running copy) and the Game view (the game through its primary camera, as it
  ships). `editor.showPanel {"panel": "Game"}` shows the person the game; `{"panel": "Scene"}` the Scene view.
- **Debug views** show what streaming and level-of-detail selection do: `debugView: "streaming"` tints entities whose
  mesh, material or textures are still loading (yellow, Sulfur) or failed (red, Cinnabar) and draws a box where a mesh
  is not loaded yet; `"lod"` tints entities by the level of detail they are drawn at (green 0, blue 1, yellow 2, red 3+);
  `"mip"` tints entities drawn with textures by the mip levels their worst texture lacks against what the view needs
  (green: as needed, blue 1 level short, yellow 2, red 3+ or still loading; textures stream their mip levels to what
  the screen shows, so a picture taken right after the camera moved may be blurry where it is red); `"motion"` colors
  every pixel by how it moved since the view's previous frame (hue: direction, right red, up yellow-green, left cyan, down
  violet; strength: speed, full at 16 pixels a frame; still pixels darkened: useful while playing); `"shadows"` colors
  every surface by how many screen pixels one texel of the sun's shadow cascade there spans (green at most 1, yellow 2,
  red 4 and more; a checker shows the texels where they are coarse), draws the cascades' edges white and hatches their
  blend bands, veils what no cascade covers in gray and darkens the sky, and the result's `debugView.shadows` reports
  `{complete, shadowMapSize, surfaceShare, skyShare, uncoveredShare, medianPixelsPerTexel, p10PixelsPerTexel,
  p90PixelsPerTexel, aboveFourShare, cascades: [{index, near, far, texelSize, screenShare, medianPixelsPerTexel, ...}]}`
  (shares of the image; pixels per texel over covered receivers: about 1 or less means shadows as fine as the screen; the
  cascades are stable, the view's alone, so the first frame is final);
  `"culled"` draws over everything a box around each mesh renderer in view that culling left out: yellow (Sulfur) those
  too small on screen (`RendererQualitySettings::MinProjectedPixels`; each box's diagonal grown to 6 pixels so it
  shows), red (Cinnabar) those hidden behind what is drawn (occlusion culling, which only the GPU-driven path does: pass
  `renderer: {"OcclusionCulling": false}` to see the CPU path's boxes), counted by `renderStats.sizeCulledProxies` and
  `occludedProxies` (every proxy found hidden: while the camera moves also those drawn once more because the frame before
  saw them, boxed from the next frame); `"wireframe"` draws the edges of every triangle drawn (each level of detail as
  chosen, skins as posed) over the image where nothing is in front of them (devices without a non-solid fill mode draw no lines and log why);
  `"none"` is the plain image. Pass it to `viewport.capture` for one picture, or set it for the viewport with
  `viewport.setSettings {"debugView": ...}` (it then colors the person's viewport too, also the Game view). The result's
  `debugView` counts what it found among the entities in view: `{view, tintedEntities, pendingEntities, failedEntities,
  placeholderBoxes, entitiesPerLOD: [LOD0, LOD1, LOD2, LOD3+], lodErrorPixels: [the largest error in pixels drawn at each of
  those levels, for meshes whose levels have errors (imported models' generated levels; at most 1 pixel by default)],
  entitiesPerMipShortfall: [as needed, 1, 2, 3+]}`, so
  you need not read colors: e.g. capture with `"streaming"` until `pendingEntities` and `placeholderBoxes` are 0, or with
  `"mip"` until only the first entry of `entitiesPerMipShortfall` counts entities (every texture as sharp as the view
  needs).
- **Lighting views** show and measure the scene's light: `"lighting"` shades every lit surface white (the light alone,
  through the scene's exposure), `"ao"` the ambient occlusion that darkens indirect light (white: none), `"indirect"` only the
  sky's, probes' and reflected light, `"luminance"` the scene's luminance as EV100 bands (log2 of nits plus 3: an overcast
  day's ground about 12, a sunlit one about 15), `"albedo"` the base colors with values below 0.03 marked blue and above 0.85
  striped red (no real material lies outside), `"specular"` and `"diffuse"` one kind of light alone (no emission or fog;
  each exposed on its own, so they do not add up to the picture), `"clusters"` how many lights each pixel's light cluster
  lists, as bands (none, 1, 2-3, 4-7, ..., up to a full cluster, 256 lights by default; `value` is a share of a cluster's
  capacity). `viewport.capture` measures the frame it captured (the statistics come back
  with the image) and adds `debugView.lighting: {view, surfaceShare, surfaceEv100: {p05, p50, p95}, backgroundEv100, value:
  {median, p05}, belowRangeShare, aboveRangeShare, sunIlluminance, skyIlluminance, sunToSkyRatio}` (null where the view
  measures nothing):
  check `sunToSkyRatio` (lux from the sun over lux from the sky on flat ground: a clear day 6 to 10, hazy 3 to 5, overcast
  under 0.3) and `aboveRangeShare` (albedos too bright) instead of reading colors.
- **The path-traced reference** (`viewport.capture {"debugView": "pathTraced", "samples": 1024}`): the scene as a path tracer
  lights it, to judge the normal picture by. Take both with the same camera and size and compare them. 256 samples (the
  default) leave some grain, 4096 are usually clean (a room lit by small glowing surfaces needs more); the answer waits for
  them, a second or a few on a fast GPU, and is the same picture every time. Large pictures with many samples outlast the
  client's 30 seconds: raise `--timeout`; after 60 seconds of samples it returns what it has, `complete` false.
  `debugView.pathTracing` says `{samples, requestedSamples, maxBounces, waitingMeshes, waitingTextures, notShown}`:
  `notShown` names what this scene has that it leaves out ("clear coat, 4 decals"), so compare only what it does not
  name. Pause a running game first (every change starts it again). It fails on GPUs without ray tracing, and says why.
- **How far the normal picture lies from it** (`viewport.comparePathTraced {"samples": 1024}`, with the capture's `camera`,
  `position`, `target`, `fov`, `width`, `quality` and `path`): both pictures of one view compared in nits. `bias` (0.1: the
  picture is 10% too bright as a whole), `error.areas` (0.05 is close, above 0.3 light is plainly missing or too much),
  `stops` {median, p95, beyondRange: the share of areas off by more than the image can show}, `furthest` (the worst area's
  place and luminances) and the difference as an image, red too bright, blue too dark. Lights in view, such as the sun's
  disk, count with at most `bright.limitNits`. It takes both pictures again when the scene changes in between. Measure
  before and after a change of the lighting instead of judging by eye; `pathTraced.notShown` and `incomplete` say what not
  to hold against it.
- **Global illumination's views:** `"voxels"` shows the scene as the GI sees it (each surface the light its voxels hold,
  dark ones their albedo dimmed; two-sided voxels in the error color: walls thinner than two voxels, which get no bounce),
  `"gi"` the bounce light on white surfaces, `"open"` the share of the sky each surface sees (0 sealed, 1 open ground) and
  `"probes"` the light probes (dead ones, inside solids, red). `viewport.capture` waits for the voxels to settle and adds
  `debugView.globalIllumination: {ran, pending, settled, rays, rayBoost, voxelLevels: [{voxelSize, dimensions, valid}], probeSpacing,
  probeGrid, cascades, directions, liveProbes, deadProbes, memoryMiB, ...}`; `"gi"` and `"open"` also report
  `debugView.lighting` (EV100; `open`'s `value.median`); `globalIlluminationSettled` is in every capture's result.
- **Sun and sky presets:** `lighting.applySkyPreset {"preset": "Clear" | "Hazy" | "Overcast" | "GoldenHour", sky?, light?,
  sunElevation?, sunAzimuth?}` lights the scene with a real sky and sun in one undo step (creating "Sky" and "Sun" when
  missing, keeping the sun's azimuth unless given, turning a manual exposure automatic: `autoExposureTurnedOn`) and
  returns `groundIlluminance`; start a scene's lighting from one.
- **Texture memory** follows the screen: `asset.stats {"assets": true}` lists each streaming texture with `residentMip`
  (the finest mip level resident, 0 the full resolution), `wantedMip` (the finest its views need), `mipCount` and
  `residentBytes`, and its `mipStreaming` totals say what the streamer did (`levelsRaised`, `levelsDropped`,
  `levelsDroppedForBudget`: of those, what a texture budget took, `bytesStreamed`, `assetsBelowWanted`: textures still
  coarser than needed, 0 once the view is complete).
- **Editor views are not the game's view.** With the editor camera outside play mode, a scene without any light (no
  directional, point, spot or sky light) is lit by *preview lighting* (a sun and a procedural sky that the game will not
  have: the result says `"previewLighting": true`; in prefab edit mode the prefab gets the preview sun and sky it lacks
  by design, `"prefabEdit": true`, and the capture still counts as complete), and the game's screen-space UI (its HUD
  text and UI canvases) is hidden (`hiddenScreenSpaceTexts` and `ui.hiddenCanvases` count it; `gameUI` shows it, and a
  click then selects a UI element). To see what a player sees, capture with `{"camera": "scene"}` (or while playing).
  `viewport.getSettings` / `viewport.setSettings {previewLighting?, gameUI?, grid?, selectionOutline?, sceneGizmos?,
  allColliders?, joints?, stats?, gizmo?, space?, pivot?, snapTo?, snapBase?, alignToSurface?, debugView?, editPose?, quality?, ...}` change these view settings (no undo step;
  saved with the project's editor state). `quality` is the Scene view's Graphics Quality: "project" (the default) or a
  preset of this editor's ("low" to "ultra"; the person sets it with the Scene view's quality chip); the Game view and the
  scene's camera draw at the game's: the project's (the `Renderer.Quality` section: `project.setSettings {"section":
  "Renderer.Quality", "value": {"Preset": "Medium"}}`), with the players' options over it while playing, and a capture at
  its view's unless `viewport.capture {"quality": "ultra"}` asks for one.
  Collider shapes show for the selection only unless `allColliders` is on; far away lights and
  cameras show as small icons.
- **Opening a scene takes frames.** `scene.open` reads the scene and loads everything it uses in the background while the
  editor goes on showing the edited scene; it answers once the opened scene replaced it (`entities`, `seconds`, and the
  `frameTimes` of the frames meanwhile), so give large scenes a long `--timeout`. Meanwhile the edited scene is read-only:
  edits and `play.start` fail with "is being opened" (wait for the answer, or watch `scene.loadStatus`). A second
  `scene.open`, `scene.new` or `project.close` cancels it (the first `scene.open` then fails as cancelled, `-32006`).
  Opening a project opens its start scene the same way: `project.open` and `project.openSample` answer once it is the
  edited scene (`startSceneOpened`; `startSceneError` says why not, the project then stays open with an empty scene). An
  editor started with a window and `--project` shows itself at once and opens the start scene meanwhile: call
  `scene.loadStatus {"wait": true}` before editing it (headless editors and `--commands`/`--frames` runs start with it open).
- **Sub-scenes (play mode).** `scene.loadAdditive {scene}` loads a scene asset into the running game next to what it holds
  (as scripts' `Scene::LoadAdditive` do) and answers once its entities exist: `{subScene, roots, totalEntities, slices,
  seconds, ...}`; they appear over several frames, at most the scene's `maxEntitiesInstantiatedPerFrame` per frame
  (`scene.setSettings`). Deleting one of its entities before its children appeared leaves those out (`skippedEntities`).
  Its entities keep their IDs, so loading the same scene twice fails; `scene.unloadAdditive
  {subScene}` removes one (also a failed one): its entities leave the game at once (inactive) and are destroyed over the
  next frames (`unloadingEntities`; `scene.loadStatus` shows it `Unloading` with `destroyedEntities`, at most the scene's
  `maxEntitiesDestroyedPerFrame` a frame), and loading the same scene again meanwhile waits until they are gone.
  `play.stop` discards them all with the running copy.
- `camera.get`; `camera.set {position?, target?, yaw?, pitch?, distance?, fov?, near?, far?, flySpeed?}`;
  `camera.focus {entities?}` frames the given (or selected) entities. Every scene remembers its own editor camera; a
  scene opened for the first time is framed on what it renders, seen from the direction of its primary camera.
- The Scene view shows one to four views (Docs/Manual/SceneView.md): `viewport.getLayout`;
  `viewport.setLayout {layout?: "single" | "sideBySide" | "stacked" | "quad", maximized?, activeView?, split?}`. Each view
  has its own camera and view settings: `camera.get/set/focus`, `viewport.getSettings/setSettings`, `viewport.capture`,
  `scene.raycast {viewport}` and `asset.place {viewport}` take `view` (1 to 4, default the active view) and their answers
  name it (`sceneView` for captures). `camera.set {projection?: "orthographic", axis?: "top", locked?}` makes an axis view;
  `viewport.capture {"view": 2}` shows what the person's Top view shows, while a capture with its own `position` and
  `target` always renders in perspective. A layout that shows a view another layout showed gives it the new layout's role
  (Quad: 2 Top, 3 Front, 4 Right, locked) at view 1's target and distance. `editor.status {"sections": ["sceneLayout"]}`
  and `editor.perf`'s `viewRenderStats` report every view.
- A windowed editor without a project shows its launcher (recent projects, templates, samples, how to connect an
  agent) instead of the editor; opening or creating a project (`project.open`, `project.create`, `project.openSample`)
  shows the editor, and `project.close` returns to the launcher. Changes to the untitled scene are not visible to the
  person while the launcher shows: create or open a project first.
- A project opens at once even when its assets need importing (a fresh copy, a new engine version): the imports run in the
  background and their assets load once imported (a model's meshes and materials appear then). `editor.status` says how
  many are still importing (`assets.importing`), `asset.info` per asset (`importing`); wait for 0 (e.g. `editor.wait`
  between checks) before relying on sub-assets or exporting, which waits for them itself. Editors run with `--commands`
  or `--frames` import before the project opens.
- Game logic: write C++ scripts into the project's `Scripts/` folder (`script.create {"class", "fields"}` starts one) and
  use `script.build`, `script.status`, `script.list` (the source files with the classes each registers), `script.add`,
  `script.setField`, `script.reload` (see the `strata-scripting` skill, "The workflow in a game project"). Builds need
  CMake and a C++ compiler on the machine (`script.status` -> `toolchain`: the engine's in a source checkout, one found
  on the machine in a download, whose tools are null and `state` "not detected yet" until the first `script.build`); they
  work with `--no-gpu`. `script.open {"file", "line"}` shows a source line to the
  person in their code editor (`script.setExternalEditor` sets which: its program must be a path or a name in PATH, and
  the answer's `program` says which file it starts).
- The person's Blender (toolset `animation`): `blender.status` tells which one Strata uses, its version and the others on the
  machine (`problem` says why one cannot be used; the first call looks for them), and `blender.setProgram {"program"}`
  chooses one (`""`: the newest found). It is their preference: set it only when asked.

## 4. Conventions

- **IDs** are strings of 16 hexadecimal digits (`"00000000000000AB"`), for entities and assets alike.
- **Assets** are referenced by handle, by path relative to the project's `Assets/` directory
  (`"Materials/Red.stmat"`), or as built-ins: `Builtin/Cube`, `Sphere`, `Plane`, `Quad`, `Cylinder`, `Capsule`,
  `Cone`, `Torus`, `Wedge` (a ramp rising toward -Z), `Builtin/DefaultMaterial`.
- **Component values** use the scene file format: `{"Transform": {"Translation": [0, 1, 0], "Rotation": [0, 90, 0],
  "Scale": [1, 1, 1]}}`. Rotations accept Euler degrees `[pitch, yaw, roll]` or a quaternion `[x, y, z, w]` (read
  back as a quaternion). Property names are case-insensitive. `component.get` shows the accepted format of every value.
  Values outside a property's range (`component.list`, `material.get` describe the ranges) are refused with `-32602`
  naming the range (`Text.FontSize must be between 1 and 1024, not 0.5`); nothing is clamped or changed.
- **Undo**: every successful mutating command is one undo step (`edit.undo`, `edit.redo`, `edit.history`, whose steps say
  what they changed: "Create 'Wall'", "Set Intensity of 3 entities"). Copies, pastes and prefab instances are named
  uniquely among their siblings ("Crate (1)"): read the names back from the results' IDs rather than assuming them. Material
  edits are steps of the same history, but they save their file themselves, so they never mark the scene unsaved.
- **Unsaved changes are never discarded silently**: `scene.open`, `scene.new`, `project.open`, `project.create`,
  `project.close`, `project.openSample` and `editor.quit` fail (`-32005`, naming the scene) while the edited scene has
  unsaved changes (`editor.status` `scene.modified`), also while a copy of it plays. Save first (`scene.save`, or
  `scene.saveAs` for a scene never saved), or pass `"force": true` when discarding them is what you want; their results
  report `discardedChanges`. A person may be editing beside you: never force away work you did not make. The person sees
  a toast naming your client ("Claude Code discarded unsaved changes") with a Recover button.
- **Saves run in the background**: `scene.save` and `scene.saveAs` take a snapshot of the scene in the frame and write the
  file on a background thread, so even a million-entity scene never holds the editor. By default (`wait: true`) they answer
  once the file is written: `{scene, path, bytes, entities, seconds, frames, frameTimes, memory}`. With
  `{"wait": false}` they answer at once with `{scene, path, saveId, state}`; either way they answer later than other
  edits, so `editor.batch` refuses them (save after the batch). `editor.status`'s `saving` (in its compact answer) lists the saves in
  flight (`saveId`, `label`, `documents`, `state`, `progress`; empty when none writes). Edits made while a save writes
  are not in it and stay unsaved. Commands that replace the scene, close the project or quit (`scene.open`, `scene.new`,
  `scene.recover`, `project.*`, `editor.quit`) wait for saves in flight before they decide, also with `force` (a save is
  never lost), so `scene.save {"wait": false}` followed by `scene.open` needs no force. While a save writes a document,
  `asset.move`, `asset.moveFolder`, `asset.delete` and `asset.deleteFolder` of it (or of a folder holding it, or onto a
  Save As's new path) fail with "is being saved": try again once `saving` is empty. `project.export` may start during a
  save of the scene as it is; it fails if that save fails.
- **Recovery**: the editor journals the edited scene's unsaved changes in `.strata/Recovery` (written about 2 s after
  edits stop; `editor.status {"sections": ["recovery"]}` `recovery.journal` has `lastWrite` and `pending`), and even forced discards are kept
  there and listed at once (the newest 8 discards stay on offer, older ones move to `Recovery/Discarded`; what a crash
  left always stays). When a project opens with changes an editor left behind, `scene.recoveryStatus` lists them;
  `scene.recover {"scene": "<id>", "action": "apply"}` reopens the scene (in the background, like `scene.open`; it fails
  while another scene is being opened) with them as one undo step (the scene stays unsaved: save
  it; a world's changes wait for the cells they name to load and go back into them), `"discard"` drops them. Entries follow their scene by its handle, so moving or renaming a scene (`asset.move`)
  keeps its changes recoverable (`scenePath` is where the scene is now). Ask the person before recovering or discarding their changes, or show them the choice:
  `editor.showDialog {"dialog": "recovery"}`.
- **Play mode**: `play.start` runs a copy of the scene, after building the scripts when their sources changed or they
  are not built while scenes use them (it answers once the game plays, with `built`; a failed build fails it with the
  errors; `{"build": false}` plays what is loaded; while a scene is being opened it fails at once, so wait for
  `scene.open` first; `{"paused": true}` starts it paused before its first fixed step, for `play.step`, `input.sequence`
  and live captures from step 0). Changes made while playing apply to that copy, carry a
  `warning` in the result, and are discarded by `play.stop`; commands made for the running game (`scene.loadAdditive`,
  `scene.unloadAdditive`, `script.add`/`remove`/`setField` on live scripts) are discarded too, without the warning. While playing, undo and redo apply only edits of materials, effects, animation controllers, clip setups, models' clips and import settings (the game shows them at once); other steps wait for `play.stop`;
  `scene.save` saves the edited scene, never the running copy.
- **Errors** (JSON-RPC codes): `-32602` invalid parameters (the error's `data.parameters` is the command's schema:
  fix the request and retry), `-32005` the request was valid but cannot be done now (message says why, e.g.
  "Nothing to undo", unsaved changes), `-32601` unknown command, `-32006` cancelled (editor closing), `-32603`
  internal error. Unknown or missing parameters are always errors, never ignored.

## 5. Workflows

**New game from scratch**: start from the `basic3d` template. It saves a lit start scene `Scenes/Main.stscene` (set as
the start scene) with "Main Camera" (primary, with an audio listener, at (0, 2, 6) looking at the origin), "Sun" (a
directional light with shadows), "Sky" (a procedural sky light), "Height Fog" (a faint haze), "Ground" (a 1 km plane that
reaches the horizon, with the dark stone material
`Materials/Ground.stmat`, which the template adds to the project, and a static `BoxCollider` whose top is the plane at y = 0,
so dynamic bodies and character controllers stand on it) and "Post Process"; the result names it in `startScene`. Without
`template` the project is `empty` (no scene; build and save one yourself).

```text
project.create      {"directory": "<absolute dir>", "name": "Tetris", "template": "basic3d"}
material.create     {"path": "Materials/Red.stmat", "properties": {"BaseColor": [1, 0, 0, 1]}}
entity.create       {"name": "Block", "components": {"MeshRenderer": {"Mesh": "Builtin/Cube", "Material": "Materials/Red.stmat"},
                     "Transform": {"Translation": [0, 0.5, 0]}}}
scene.save          {}
```

`scene.new {"template": "basic3d"}` starts another scene the same way (save it with `scene.saveAs`). Move the camera or
sun with `component.set` (find their IDs with `entity.find {"name": "Main Camera"}`). The sky is a `SkyLight` with
`"Source": "Procedural"`: `ZenithColor`, `HorizonColor`, `GroundColor` (linear colors), `SunSize` (degrees) and
`SunIntensity`; its sun follows the scene's directional light. A sky of `"Source": "EnvironmentMap"` (an HDR image)
keeps its own sun: `lighting.extractSun {"sky"?, "light"?}` (it reads the map in the background, a few frames; one undo
step) turns the scene's directional light toward it, with its color and illuminance, and
`asset.setImportSettings {"settings": {"RemoveSun": true}}` on the map paints it out of the sky (the Inspector's Sky
section has Extract Sun for both, as one undo step). `lighting.bakeProbes` bakes reflection probes from the scene as it is
(`{"untilSettled": true}`: again until the pictures settle, at most 12 bakes, only the last written; a `warning` in the
result means twelve bakes did not settle them). For a probe with `Room` and `BoxProjection` on it also writes `RoomLight`
(which part of the room gets how much light); a room with a `Capture` and no `RoomLight` was baked before 0.11: set its
`Room` (0.10 left it off) and bake it again. Every room needs a reflection probe, else
the sky lights it as though it stood outdoors: `lighting.addRoomProbe {"position": [x, y, z]}` (a point in the room)
makes one fitted to the room's walls, floor and ceiling and bakes it until settled; `lighting.fitProbe {"entity"}`
fits an existing one. Both turn on the probe's `Room`: the sky's aerial perspective and the height fog stay outside its box,
so set it too on a probe of a closed room you sized by hand. Rooms of older scenes that look foggy have it off:
`lighting.keepHazeOut` turns it on for every closed room (or `{"entities": [...]}`; one undo step), then bake them again.
Water: `lighting.addWater {"translation": [x, y, z], "size"?: [20, 20], "parent"?, "name"?}` makes a lake with ripples and its reflection in one
undo step (y is the water's height: over the bed, below the banks; `size` in world meters under any parent, and without a `translation` it lies on a parent
mesh's top; `entity.resize` takes the reflection along). Its look is the returned `material`'s: `material.set` with `Ripples` (the wind: 0.1 a
pond, 0.2 a breeze, 0.5 windy), `RippleSize` (meters), `RippleDirection`, `BaseColor` (the depth). Ripples move in play only (`play.start`).
A mirror on a wall: `lighting.addMirror {"point": [x, y, z], "direction"?: [0, 0, 1], "size"?: [1, 1.6], "name"?}`: the point on the wall behind its middle, the
way it looks (out of the wall), its glass in meters; it answers `entity` and its `reflection`, one undo step.
A polished floor or a mirror that is there already shows a true reflection with a Planar Reflection on its face:
`lighting.addPlanarReflection {"surface": <id>, "direction"?: [0, 1, 0], "point"?, "viewer"?}` lays one on the mesh's flat face, as
large as the face (without `surface`: on what is at `point`). It is a child of the surface and moves with it;
`lighting.fitPlanarReflection {"entity"}` fits it again after the mesh's shape changed. A face that has one already answers with that one
and `existing` true. Read `problem` in the result: the surface's material has to be opaque and smooth (`Roughness` 0 to 0.3, its map
included), and `hint`: a wall mirror needs `Metallic` 1 (the built-in material "Mirror", asset `0000000000000013`, is a perfect one),
and the surface may go on beyond the rectangle. Few show at once, and each draws the scene again:
`editor.perf`'s `renderStats.planes` says of each whether it is drawn, why not, and its GPU time.
An emissive
panel (a box or plane with an emissive material) lights the room only through GI until it is made a light:
`lighting.makeAreaLight {"entity": <id>, "side"?: "auto" | "+X" | ... | "-Z", "twoSided"?, "castShadows"?, "offset"?}`
adds a child Rect Light on its face with its luminance and size and tags the panel `LightSurface` (one undo step;
`auto` takes a ceiling panel's lower face, pass `side` for wall panels; it fails on a panel that already has one).

**Assets**: `asset.import {"file": "<absolute path>", "directory": "Models"}` copies a file into the project and
imports it: models `.gltf`/`.glb` (also meshopt-compressed), textures `.png`/`.jpg`/`.tga`/`.bmp`/`.psd`/`.gif`/`.hdr`,
audio `.wav`/`.mp3`/`.flac`/`.ogg`, fonts `.ttf`/`.otf`, color lookups `.cube`. It runs in the background (copy on an I/O thread, import like
re-imports) and answers when the imports are done; take several with `"files": [...]` and whole folders (their tree,
`.meta` files and model files kept) with `"directories": [...]` rather than many calls (calls that overlap copy one after
the other). A `.gltf` that names separate `.bin` and image files
brings them along into a folder named after the model (`Models/Quad/Quad.gltf`, `Models/Quad/Quad.bin`, ...; files up
to two folders above it, such as `../Textures`, keep their layout), so it imports textured. A failed import **fails the
command** (the message names the file; the error's data has `items` with each `error`) and its copied files are removed
again, unless `"keepOnFailure": true`; the result lists `items` with their `assets`. `asset.info` reports import errors and warnings, the import
settings and what each accepts (`importSettingsProperties`: textures `Usage`, `Alpha` ("Alpha From": Brightness or
Darkness make a grayscale splat or crack a cutout for decals), `Compression`, `Quality`, `MaxSize`,
`Filter`, `Wrap`, `GenerateMips`, `FlipVertically`, `FlipGreen` (DirectX normal maps), `RemoveSun`, `FlipbookColumns` and
`FlipbookRows` (particle flipbooks: mips per frame); models `Scale` (baked into the model's meshes, skeleton and clips: the
root keeps scale 1 and placed instances follow a change), `GenerateLODs`, `LODCount`, `MaxTextureSize`,
`TextureCompression`, `TextureQuality`, `OptimizeMeshes`, `Import*`, `KeepPartNumbers`, `IncludeNodes` and `ExcludeNodes` (node names
separated by commas, `*` and `?` as wildcards: the parts imported or left out, with what is under them; `asset.modelNodes`
lists a model's nodes and previews lists); audio `LoadMode`; fonts and the engine's own files have none). `asset.setImportSettings {"asset", "settings":
{"MaxSize": 1024}}` changes them and `asset.reimport` imports again; both import in the background (the editor keeps
running, the asset keeps its previous version until the new one is loaded) and answer when the import is done, failing
when it failed (`"wait": false` answers at once; `asset.info` says `importing`). A change of settings is one undo step, also
when its import fails; `edit.undo` puts them back and imports in the background, and refuses when the settings were changed
since without a step of this history: that step then leaves the history, and `edit.undo` again takes back the one before.
When a model's import warns that the rest pose of its bones moved, `asset.reimport` of the unchanged file accepts that pose
and the warning goes: only do it when the bones were moved on purpose, else put the original file back. Unknown settings,
invalid values and numbers outside a setting's range (e.g. `MaxSize` above 16384) are rejected with what is accepted, never clamped.
Textures are block-compressed by default (`"Compression": "Auto"`; the format follows `"Usage"`: `Color`, `NormalMap`,
`Data` or `HDR`; color and multi-channel data are BC7); `"Quality": "Fast"` imports large color textures several times
faster (opaque color as BC1, half the bytes, a little less exact; normal maps and data are stored the same at either
quality); `"Compression": "Uncompressed"` keeps exact texels, e.g. for pixel art or textures a test compares texel for
texel. Models expose sub-assets (meshes, materials) and are instantiated whole with `prefab.instantiate`.

**Moving and deleting assets** never loses work: `asset.findReferences {"asset"}` lists what uses an asset
(`referencedBy`: scenes, prefabs, models and materials by `path`, and the open scene from memory with `openScene: true`
and the `entities` that use it, also when that scene is not saved). `asset.delete {"asset"}` **fails while anything uses
the asset**, naming the users in the message and in the error's data (`referencedBy`); change those references first,
or pass `"force": true` to delete anyway (the references become missing: meshes fall back to the default material).
Deleting moves the file, its `.meta` and its cached import to `<project>/.strata/Trash` (kept 30 days) and is one undo
step: `edit.undo` brings the asset back with the same handle, so its references work again. Folders:
`asset.createFolder {"path"}`, `asset.moveFolder {"path", "to"}` (everything in it moves, every handle and reference
stays valid) and `asset.deleteFolder {"path", "force"?}` (refused while assets outside it or the open scene use its
assets); `asset.move {"asset", "path"}` renames or moves one asset (a name that differs only in case renames it in
place; its own path changes nothing). Each is one undo step (`edit.undo`, `edit.history`); the open scene cannot be
deleted. Undo and redo check the files first: `edit.undo` of a delete fails (the step stays, nothing changes) while
another file is at the deleted path, and `edit.redo` of one fails (dropping the step) when the path holds other assets
now or the delete would be refused now; the error says why.

**Hierarchy and prefabs**: `entity.create {"parent": "<id>"}`;
`entity.setParent {"entities": ["<id>", ...], "parent": "<id>" | null, "index": 0}` moves entities (in the order given;
`index` is the final position of the first one, also to reorder top-level entities or siblings; without it entities that
change parent go last) in one undo step; `entity.duplicate {"entities": [...]}` puts each copy right after its original; `entity.array {"entities": [...], "count": 4,
"gap": 0}` (or `"offset": [x, y, z]`, `"rotation": [x, y, z]` per copy, `"around": "cursor"`) lays out copies in a row
(gap 0: touching, along the entities' own `axis`, `"y"` is up, or the world's with `"space": "world"`) or a ring, one
undo step (a zero offset without a turn is refused);
`entity.copy {"entities": [...]}` returns `data` that `entity.paste {"data", "parent"?, "index"?}` turns into new
entities (fresh IDs, references among them remapped, also in another scene);
Many edits in one call and one undo step: `editor.batch {"steps": [{"command": "entity.create", "parameters": {"name": "Wall"},
"bind": {"wall": "/id"}}, {"command": "component.add", "parameters": {"entity": {"$ref": "wall"}, "component": "BoxCollider"}}]}`
(steps as a command script writes them, at most 1,000; it answers `{steps: [{command, result | error}], bindings}`; a
failed step undoes the ones before it unless `"atomic": false`; commands that take frames, such as `scene.open`,
`scene.save`, `play.step` or `viewport.capture`, are refused: run them on their own).
`prefab.create {"entities": ["<id>"], "path": "Prefabs/Block.stprefab"}` (the entities become an instance of it; `"link":
false` leaves them alone; prefabs do not nest, so when the entities hold instances of other prefabs or models it fails
with `unlinked: [{entity, name, path, prefab, prefabPath, model}]`, the instances that would stop following theirs, and
an error in words you can relay: ask the person, then pass `"force": true`), then
`prefab.instantiate {"prefab": "Prefabs/Block.stprefab", "components": {"Transform": {"Translation": [2, 0, 0]}}}`
(returns `id`, the instance's root; many at once, in one undo step: `{"prefab", "instances": [{"components": {"Transform":
{"Translation": [0, 0, 0]}}}, {"parent": "<id>"}, ...]}` returns `instances: [{id, entities}]`, fastest when they give only
a Transform). Instances stay linked: change one instance (any of its entities) and
`prefab.apply {"entity": "<id>"}` writes it into the prefab (or only one override: `{"entity": "<the entity>", "component":
"PointLight", "property": "Intensity"}`), and every other instance takes the new values except what it overrides itself
(one undo step for the file and the scene). An instance's overrides are its own values: `prefab.status {"entity"}` lists
them (`overrides: [{entity, prefabEntity, component, property, kind}]`, kind `Property`, `AddedComponent`,
`RemovedComponent` or `RemovedEntity`; script fields as `Script` / `<Class>.<Field>`). Instances in other scenes follow
when their scene opens next (also after the prefab changed on disk; done by the time `scene.open` answers), again except
their overrides (an undo step per prefab whose change reaches an instance's values, "Update Instances of ..."; save the
scene; a change that reaches none, such as a model imported again by a newer editor, records nothing).
Instances of scenes saved before override lists keep their values when modified and are `outdated`; `prefab.apply`
refuses an outdated instance (it would write its older values over the newer ones) unless `"force": true`:
`prefab.revert` it and make its change again instead.
`prefab.status` also says whether an instance differs (`modified`, `outdated`, `changed`, `added`, `removed`),
`prefab.revert {"entity"}` gives it the prefab's values again (IDs kept; with `component` and `property`, one override),
`prefab.unpack {"entity"}` makes its entities plain ones, `prefab.select {"entity", "asset"?}` selects the root or shows
the prefab. **Prefab edit mode**: `prefab.edit {"prefab"}` (or `{"entity"}` of an instance) opens the prefab alone as the
edited scene and parks the scene as it is (history, selection, unsaved changes); edits, `edit.undo` and `scene.save` (which
writes the prefab) then work on the prefab; `prefab.endEdit {"save"?: true, "force"?}` returns, and the scene's instances
take the change except their overrides (one undo step, "Update Instances of ..."). `editor.status`'s `prefabEdit` says
whether a prefab is edited (`{prefab, path, name, modified, outerScene}`); `play.start`, `scene.saveAs`, `scene.setSettings`
and placing instances of any prefab or model into it (prefabs do not nest yet) are refused meanwhile, as is saving it
empty, and models cannot be edited. The root's transform and name stay each instance's own: change its children or other components. While playing, revert and unpack change the running copy (their answers carry a `warning`) and apply is
refused; while a scene is being opened, apply, revert, unpack and a linking `prefab.create` are refused like every edit. The root's transform and name always stay the instance's own. Imported models are instantiated the same way
but cannot be applied to (unpack them, or make a prefab of the instance with `"force": true`).

**Placing**: `entity.create` and `prefab.instantiate` put an entity where its `Transform` says (the origin, or the
prefab's own place, without one); the editor's own menus put new entities on the surface under the view's pivot (the
camera's target) and send that translation. To put a prefab, model or mesh where something lands, `asset.place {"asset":
"Prefabs/Rock.stprefab", "ray": {"origin": [x, 200, z], "direction": [0, -1, 0]}}` rests it on the first surface the ray
hits (one undo step; the drop into the Scene view runs the same command); `"viewport": {"x", "y"}` takes a pixel of the
Scene view through its camera, `"point"` with `"normal"` a known spot (e.g. a `scene.raycast` hit). A miss lands on the
grid plane y = 0 within 500 m, else in front of the camera (`placedOn` says which), or fails with `"requireSurface":
true`; `snap`, `rotation` (degrees) and `scale` apply over the asset's own. `scene.raycast {origin, direction}` or
`{viewport}` tells what is hit first (`entity`, `point`, `normal`). Both are in the MCP `scene` toolset (enable it with
`strata_toolsets`). `asset.place` waits while the asset loads, so `editor.batch` refuses it: place many with one call
each, or cast with `scene.raycast` and make them with `prefab.instantiate {instances}`. To rest entities on what is
below them, `entity.dropToGround {"entities": [...]}` moves each straight down until its bounds touch a surface (one undo
step; `unchanged` lists those with nothing below). To shape blocks from one side, `entity.resize {"entities": [...],
"axis": "x", "side": "max", "size": 6}` moves the +X face and keeps the -X one (`delta` instead of `size` changes it,
`side: "both"` keeps the center, `individually` gives each entity the size); `entity.moveTo {entities, position}` moves
origins to a point (`{entities, grid: 0.5}` each to its nearest point of a 0.5 m grid), and
`viewport.setCursor`/`viewport.getCursor` place and read the Scene view's 3D cursor. `viewport.addRuler {start, end}`
returns the length, runs and slope between two points (and draws a ruler in the Scene view for the person);
`viewport.getRulers` and `viewport.clearRulers {index?}` list and remove them (`viewport.setSettings {rulers: false}`
hides them in a view).

**Particle effects** (toolset `vfx`): `vfx.addPreset {"preset": "Fire", "translation": [x, y, z]}` adds an entity playing a
preset (Fire, Campfire, Smoke, Sparks, Dust, Empty; outdoors take Campfire, whose flames hold against sunlight and keep
their color at dusk (it brings no logs: place some at its foot); it reuses `Effects/<Preset>.stparticles` while that
still holds the preset, else makes a fresh copy `Effects/<Preset> 2.stparticles`, so changing one effect never changes another), `vfx.create {path, preset}` makes an effect asset (or
`{path, content}` a copy of `vfx.get`'s content), and `asset.place` puts an effect's origin on a surface. `vfx.get
{asset}` returns its content (emitters, modules with every field, parameters), its warnings and every module type's
schema; change it with `vfx.set {asset, emitter, module, properties}` (`"save": false` previews without writing),
`vfx.addEmitter`, `vfx.removeEmitter`, `vfx.addModule`, `vfx.removeModule` and `vfx.setParameter` (one undo step each).
In the edited scene `vfx.preview {action: "play" | "pause" | "stop" | "restart" | "seek", time, speed, all, entities,
bounds}` plays the selected (or pinned, or all) effects (a seek re-runs the same steps and spawns, and answers once it
reached the time), and `vfx.stats` tells what plays; capture the Scene view to look at them. The presets are textured:
the first one placed copies its **flipbooks** into `Effects/Flipbooks` with their handles and import settings (in the
same undo step), and Fire and Campfire light their surroundings through their flames' `Light` module (a warm, flickering
point light with shadows; remove the module with `vfx.removeModule` for an unlit fire), so a placed preset needs nothing
more. The Showcase's own `Campfire`/`LanternFlame` effects: `asset.import {"directories": [<a Showcase
copy>/Assets/Generated/VFX, <a Showcase copy>/Assets/Effects]}` brings them with their textures' `.meta` files. A
flipbook of your own by hand: copy the Showcase sample's `Assets/Generated/VFX/` images (a flame tongue and a smoke puff
over their lives, 8 x 8 frames, and the puff's normals) into the project, `asset.setImportSettings {asset, settings:
{"Usage": "Data" (or "NormalMap" for `Smoke_nor_gl`), "Wrap": "Clamp", "FlipbookColumns": 8, "FlipbookRows": 8}}`, then
add the `Flipbook` module (Columns and Rows 8, Mode OverLife) and set the Renderer's `Texture` (and `NormalMap`) to the
images' handles; flames draw `Vertical` with `Pivot` [0, -0.4]. `Tools/GenerateShowcaseProps.py`'s `campfire_content` is
a worked fire (Docs/Manual/Effects.md, "Textures and flipbooks", has its values).

**Edit**: `component.add` (adds if missing, then sets values), `component.set` (component must exist),
`component.remove`, `entity.setActive`: each takes `"entities": [...]` instead of `"entity"` to change all of them in one
undo step (as the inspector does for a multi-selection); `entity.rename`, `entity.delete`, `scene.setSettings` (gravity,
timestep, and `physicsCapacity {maxBodies, maxContactConstraints}`, the physics world's room when play starts (reserved
at once up to 131,072 bodies), for scenes that spawn many bodies while they play (the world grows beyond it, in place, at
a cost); 0 sizes it from the bodies the
scene starts with; set it in edit mode: it applies when play starts; 0.4.0's `maxBodyPairs` is ignored with a `warning`; `maxEntitiesInstantiatedPerFrame` and `maxEntitiesDestroyedPerFrame` bound how many entities sub-scenes create
and destroy per frame, 5000 each by default).
Collision layers are the project's, the same in every scene (the `settings` toolset): `project.setCollisionLayers
{"layerNames": {"1": "Player", "2": "Debris"}, "layerCollisions": [{"layers": ["Player", "Debris"], "collide": false}]}`
names layers and keeps pairs apart as one undo step that leaves the scene saved (`resetLayerCollisions: true` lets
everything collide again first; `scene.info` lists `physicsLayers`; `scene.setSettings` refuses these parameters since
0.6.0), and `RigidBody.Layer` and `CharacterController.Layer` take a layer's name as well as its index
(`component.set {"values": {"Layer": "Debris"}}`). Opening a 0.5.0 project makes its scenes' layers the project's once
(`project.open`'s `migrated`).

**Materials**: `material.set {"material": "Materials/Red.stmat", "properties": {"Roughness": 0.3}}` saves the material
file and is one undo step (`edit.undo` restores the file and what entities show); entities using it show the change in
the same frame. `"save": false` only previews the values in the loaded material (no file, no undo step) until a saving
`material.set` saves them too; `material.get` says `"saved": false` meanwhile. Built-in materials and those imported
with a model cannot be changed: make one with `material.create` and assign it. Roughness, metallic and occlusion each
take their own map (`RoughnessMap`, `MetallicMap`, `OcclusionMap`) and the channel it is read from (`RoughnessChannel`
G, `MetallicChannel` B, `OcclusionChannel` R by default: glTF's packing): a texture library's grayscale `_rough`,
`_metal` and `_ao` maps go one into each, a packed `_arm` map into all three; a roughness or metallic map given to a
material without one sets its factor to 1 unless the factor is given too, and clearing it (`null`) puts a factor of 1
back to its default (`MetallicRoughnessMap` sets both maps to glTF's packed map and leaves the factors). `material.set`,
`material.create` and `material.get` return `warnings`: `kind` `usage` for texture maps imported for another use than
their slot reads (a Color texture as `NormalMap`, color in `RoughnessMap`), `grayscaleShared` for one grayscale image in
several of the roughness, metallic and occlusion maps whose factors let it show (each then reads the same values: a
roughness map reads as metal). Run each warning's `fix` (`{command, parameters}`) and the warning is gone. The three
wait for the textures they name to load (to know which are grayscale), so `editor.batch` refuses them.

**Animation**: an imported model with skins or animations comes with a skeleton and clips as sub-assets; instantiated,
its root entity is the animator (`Animator` component: `Skeleton`, `Controller`, `Clip`, `Speed`, `Loop`, `PlayOnStart`,
`ApplyRootMotion`, `CullingMode`), its skinned meshes follow it (`Skin`), and joints that carry rigid parts follow their
joint (`AttachToJoint`). `animation.info {"asset": "Models/Hero.glb"}` lists the model's skeleton (joint names) and
clips (handles, names, durations, origin; `clip.rename {clip, name}` names one without touching the model, `clip.remove`
takes away one that `<model>.stkeys` beside the model added, or gives the model's own back; `origin` `Blender`, `Mirror` or `Draft`
means that file made the clip, which plays instead of the model's own; `clip.mirror {clip, name}` adds one with left and
right swapped, `clip.derive {"clip": <a walk>, "name": "StrafeLeft", "mirror": "StrafeRight"}` drafts a strafe from a walk without
Blender (`direction` `left`, `right` or `back`, `turn` for degrees between them; `stride` and `hipTurn` tune it, also later on the draft itself; left out, the stride suits the legs), `clip.play {clip}` plays one on the character in edit mode); `{"asset": <skeleton|clip|controller>}`
describes one; `{"entity": "<id>"}` an animator, and while playing its current state, normalized time, blending and
parameter values. The person poses clips in their own Blender: `blender.newClip {asset, name, use, from, mirror}` and
`blender.edit {asset, clip, frame}` open it (only when they are at the screen), and each save there reaches the project.
`blender.status {asset}` lists what waits for a word in `model.notes`, with the commands that settle it (`blender.sync`
with `clips` to take or `leave` to keep things as they are, `blender.restore`); `blender.link` names a `.blend` of theirs,
which stays where it is when the model moves. `clip.play {clip, show: true}` lets the person see a clip on the character.
`clip.analyze {clip}` tells when a clip's feet land, which way it steps and the ground it covers. **A character that came
with clips to stand and walk needs one command**: `animgraph.startLocomotion {"model": "Models/Hero.glb"}` makes its graph
(idle, walk, run and steps by direction and speed, guessed from the names or given as `"walk": "Walking_A"`; `"others":
["Wave"]` adds one-shot states with triggers) and gives it to the character in the scene that has none (`entity` names
another; scale the character first, the speeds are for its size). Give it the speeds the game moves the character at,
`"speeds": {"walk": 1.7, "run": 5}`: by themselves the clips fit the paces their feet cover, which are often much slower
(`forward` and `side` in the answer), and at another speed the feet slide or the run shows. Its parameters fill themselves: a
script only moves the character. Read `notes`, and show it walking with
`animation.preview {entity, live: true, parameters: {"Forward": 1.4}}`. To let a character
strafe, `animgraph.useClip {"controller": "Animations/Hero.stanimator", "clips": [<left>, <right>, <back>], "as":
"Moving"}` with the character in the open scene turns its blend by speed into one by direction (read `notes` in the
answer; `reached: false` means a new state that needs a transition). To the sides and back a new clip replaces the one there
(`beside: true` keeps both). Other clips go in with the same command: `"as": "Staying"` (a state while a Bool is on: a dance over and over, sitting down once), `"Once"` (a
state by a Trigger from any state, back when the clip ends: a hit) or `"Gesture"` (over the upper body, or what hangs from `joint`, while
the legs go on: a wave); `parameter` names the Bool or Trigger, and `script` in the answer has the lines that set it, for the end of `OnUpdate` in the script they name. When `clip.analyze`
finds no feet because the joints' names say nothing, name them with `clip.setBody {model, leftFoot, rightFoot}`. A strafe also needs a script that moves the character without turning it: `script.strafe
{controller?}` tells whether its script does and gives the lines to paste (they read the input action `Gameplay/Aim`), and
`script.updatePlayer` gives a copy of the Third-Person sample whose player nobody changed today's one. A controller is
made and changed without writing JSON files:

```text
animation.createController {"path": "Animations/Hero.stanimator",
  "parameters": [{"Name": "Speed", "Type": "Float", "Default": 0}, {"Name": "Jump", "Type": "Trigger"}],
  "states": [{"Name": "Idle", "Clip": "<clip handle>"},
             {"Name": "Run", "Clip": "<clip handle>", "Events": [{"Name": "Step", "Time": 0.3}]},
             {"Name": "Jump", "Clip": "<clip handle>", "Loop": false}],
  "transitions": [
    {"From": "Idle", "To": "Run", "Duration": 0.2,
     "Conditions": [{"Parameter": "Speed", "Mode": "Greater", "Threshold": 0.1}]},
    {"From": "Run", "To": "Idle", "Duration": 0.2,
     "Conditions": [{"Parameter": "Speed", "Mode": "Less", "Threshold": 0.1}]},
    {"AnyState": true, "To": "Jump", "Duration": 0.1, "Conditions": [{"Parameter": "Jump", "Mode": "Set"}]},
    {"From": "Jump", "To": "Idle", "ExitTime": 1, "Duration": 0.2}]}
component.set {"entity": "<root id>", "component": "Animator",
               "values": {"Controller": "Animations/Hero.stanimator"}}
animation.setController {"controller": "Animations/Hero.stanimator", "states": [...]}
                        (replaces the sections given; one undo step)
animation.preview {"entity": "<root id>", "state": "Run", "time": 0.25}
                  (edit mode: the viewport and captures show the pose, attached parts included;
                   answers once this pose shows)
animation.preview {"stop": true}
animation.debug {"entity": "<root id>"}       (play: the graph's latest update: parameters as it began, the triggers
                                               it consumed, active nodes with ids, weights, times and values, state
                                               machines, pose tasks with microseconds, events, root motion)
animation.setParameter {"entity": "<root id>", "parameter": "Speed", "value": 2}   (play: any parameter type)
animation.record {"entity": "<root id>", "action": "start", "updates": 120}
animation.record {"entity": "<root id>", "action": "stop"}
animation.debug {"entity": "<root id>", "update": -1}   (a recorded update: 0 the oldest, -1 the newest; after play too,
                                                          also of an animator the game spawned: record it while it plays)
animation.upgradeController {"controller": "Animations/Hero.stanimator"}
                  (into an animation graph of one state machine; states' events go to clip setups written next to
                   it, listed in "clipSetups"; one undo step; "notes" say what plays differently)
```

Modes: `Greater`/`Less` (floats, with `Threshold`), `True`/`False` (bools), `Set` (triggers, consumed when the
transition fires). `ExitTime` is the source state's normalized time (1: its end; below 1 on a looping state: that point
of every loop). Previews change nothing in the scene and need no undo; play mode poses the running copy instead.
Animators without a preview show the first frame of what they play on start while the scene is edited;
`viewport.setSettings {"editPose": "rest"}` stands them in their skeleton's rest pose instead (the camera chip and the
Animator's Inspector offer both; saved with the project's editor state, no undo step). The Asset tab edits controllers as tables (one undo step per edit)
and shows skeletons and clips.

**Animation graphs** (version 2 controllers, `.stanimator`): `animgraph.create {"path", "parameters"}` makes an empty
graph and answers its `controller` handle; every edit is one command and one undo step, and answers whether the graph
`compiles` now (and why not). `animgraph.info {"nodeTypes": true}` lists the node types with their pins and properties;
`{"controller", "graph": ""}` a graph's nodes and links (a state's or transition's graph by its id). `addNode` takes
`"connect": {"from": "<node>"}` (its output into the new node's first input of its type, or `"pin"`) or `{"to": "<node>",
"pin": "<input>"}` (the new node into an input; `"$Result"` for the graph's results): node and link in one step. Without
`"position": [x, y]` a node is placed clear of the others (right of what feeds it, left of what it feeds) and a state
right of its machine's states, so graphs built this way read left to right; `animgraph.show {"controller", "graph": "<id>"
| "machine": "<id>", "select": ["<id>"]}` opens a graph in the Animation Graph panel with items selected, for the person
or an `editor.screenshot`. A state machine of clips, built through commands only
(`StrataTests/Editor/AnimationGraphCommands.json.in` runs it):

```text
animgraph.create {"path": "Animations/Arm.stanimator", "parameters": [{"Name": "Speed", "Type": "Float", "Default": 1}]}
animgraph.addNode {"controller": "<handle>", "type": "StateMachine", "id": "Machine",
                   "connect": {"to": "$Result", "pin": "Pose"}}                    (entryState: "State")
animgraph.addState {"controller": "<handle>", "machine": "Machine", "name": "Wave", "id": "Wave"}
animgraph.setEntryState {"controller": "<handle>", "state": "Wave"}
animgraph.removeNodes {"controller": "<handle>", "nodes": ["State"]}
animgraph.addNode {"controller": "<handle>", "graph": "Wave", "type": "Clip", "id": "WaveClip", "properties": {"Clip": "<clip>"},
                   "connect": {"to": "$Result", "pin": "Pose"}}
animgraph.addTransition {"controller": "<handle>", "machine": "Machine", "from": "Wave", "to": "Swing",
                         "properties": {"Duration": 0.2}}                          (id: "WaveToSwing")
animgraph.addNode {"controller": "<handle>", "graph": "WaveToSwing", "type": "TimeCondition", "id": "Long",
                   "properties": {"Type": "ElapsedTime", "Operator": "GreaterThanEqual", "Comparand": 0.5}}
animgraph.connect {"controller": "<handle>", "from": "Long", "to": "$Result", "pin": "Condition"}
animgraph.setTransition {"controller": "<handle>", "transition": "WaveToSwing", "properties": {"Duration": 0.1}}
```

**A game character's graph** (what `Samples/ThirdPerson`'s `Robot.stanimator` is; its steps: Docs/DeveloperGuide.md, "A
character's graph: the Third-Person robot"). Clip setups first: locomotion clips get a `Foot` sync track (phases read
off the foot joints by posing the clip with `animation.preview {"entity", "clip", "time"}` at several times and looking
at `viewport.capture`s, or at an `AttachToJoint` marker on the foot read with `component.get`), clips with sounds an ID
track. Then the graph: a machine `Locomotion` whose `Move` state is a synchronized `Blend1D` by speed, an overlay layer
of gestures masked per state, `FootIK` last (`StrataTests/Editor/AnimationGraphCommands.json.in` runs this recipe on the
feature arm):

```text
clip.create {"path": "Animations/Hero.Walk.stclip", "source": "<walk clip>", "tracks": [
  {"Name": "Feet", "Type": "Foot", "Kind": "Duration", "Sync": true, "Events": [
    {"Start": 0.0, "Duration": 0.25, "Foot": "LeftFootDown"}, {"Start": 0.25, "Duration": 0.25, "Foot": "RightFootPassing"},
    {"Start": 0.5, "Duration": 0.25, "Foot": "RightFootDown"}, {"Start": 0.75, "Duration": 0.25, "Foot": "LeftFootPassing"}]},
  {"Name": "Footsteps", "Type": "ID", "Events": [{"Start": 0.02, "ID": "Footstep"}, {"Start": 0.52, "ID": "Footstep"}]}]}
                  (or leave out "tracks": both are measured from the clip and follow it when it is exported again;
                   by hand, the same for the run, whose phases have the same names; clip.setEvents replaces a setup's tracks,
                   clip.info shows the sync track it makes)
animgraph.create {"path": "Animations/Hero.stanimator", "parameters": [{"Name": "Speed", "Type": "Float", "Default": 0},
  {"Name": "Grounded", "Type": "Bool", "Default": true}, {"Name": "Jump", "Type": "Trigger"}, {"Name": "Wave", "Type": "Trigger"}],
  "boneMasks": [{"Name": "WaveArm", "Default": 0, "Weights": [{"Joint": "UpperArm.R", "Weight": 1}, {"Joint": "LowerArm.R", "Weight": 1}]}]}
                  (mask only the joints the gesture's clip animates: the others play their rest pose)
animgraph.addNode {"controller", "type": "StateMachine", "id": "Locomotion"}   (answers entryState: its first state, "State")
animgraph.setNodeProperties {"controller", "node": "State", "name": "Move"}
animgraph.addNode {"controller", "graph": "State", "type": "Blend1D", "id": "MoveBlend",
                   "dynamicInputs": [{"Value": 0}, {"Value": 3}, {"Value": 6.5}]}
animgraph.addNode {"controller", "graph": "State", "type": "Clip", "id": "WalkClip", "properties": {"Clip": "<Hero.Walk.stclip>"}}
                  (IdleClip and RunClip alike; the Clip's "Speed" matches a clip to the ground speed)
animgraph.connect {"controller", "from": "WalkClip", "to": "MoveBlend", "pin": "Source1"}   (Source0 idle, Source2 run)
animgraph.addNode {"controller", "graph": "State", "type": "FloatParameter", "id": "SpeedValue", "properties": {"Parameter": "Speed"},
                   "connect": {"to": "MoveBlend", "pin": "Parameter"}}
animgraph.connect {"controller", "from": "MoveBlend", "to": "$Result", "pin": "Pose"}
animgraph.addState / addTransition {"machine": "Locomotion", "anyState": true, "to": "Jump", "properties": {"Duration": 0.1}}
animgraph.addNode {"controller", "graph": "<transition id>", "type": "ParameterConditions", "id": "ToJumpConditions",
                   "properties": {"Conditions": [{"Parameter": "Jump", "Mode": "Set"}]}}   (-> "$Result", pin "Condition")
                  (a landing that keeps the feet' phase: setTransition "properties": {"TimeMatch": "MatchSyncEventIDAndPercentage"},
                   with a Foot track on the jump's clip setup)
animgraph.addNode {"controller", "type": "StateMachine", "id": "Gestures"}   (its entryState renamed "None", with
                  "properties": {"IsOffState": true}, playing a ReferencePose; "Wave" left by a StateCompletedCondition)
animgraph.addNode {"controller", "graph": "<Wave state>", "type": "BoneMask", "id": "WaveArmMask", "properties": {"Mask": "WaveArm"}}
                  (-> "$Result", pin "LayerBoneMask": the layer takes the mask of the state it plays)
animgraph.addTransition {"controller", "machine": "Gestures", "anyState": true, "to": "<Wave state>",
                         "properties": {"Duration": 0.2, "CanTransitionToSelf": true}}
                  (a ParameterConditions of Wave "Set": a press during the wave restarts it instead of waiting)
animgraph.addNode {"controller", "type": "Layer", "id": "GestureLayer", "properties": {"BlendMode": "Overlay"},
                   "connect": {"from": "Gestures"}, "position": [600, 200]}   (a position puts a node where you want it)
animgraph.addNode {"controller", "type": "LayerBlend", "id": "Layers", "dynamicInputs": 1}
animgraph.addNode {"controller", "type": "FootIK", "id": "FeetOnGround", "properties": {"LeftFoot": "<ankle>",
                   "RightFoot": "<ankle>", "Pelvis": "<hips>"}}  (feet that are IK controls: also "LeftKnee", "RightKnee")
                  links: Locomotion -> Layers.Base,
                  GestureLayer -> Layers.Layer0, Layers -> FeetOnGround.Input, a BoolParameter of Grounded ->
                  FeetOnGround.Enable, FeetOnGround -> "$Result" "Pose"
```

Each answer says whether the graph `compiles`; `animgraph.info {"controller", "graph": "<id>"}` shows a graph's
unlinked inputs. Then set the graph as the Animator's `Controller`, check edit-mode poses with `animation.preview
{"entity", "parameters": {"Speed": 3}, "live": true}` and captures, and in play mode drive it with input and read
`animation.info {"entity"}` (`/graph`, `/state`, `/parameters/<name>`: a trigger reads false once a transition used
it). When the result is not what you expect, `animation.record {"entity", "action": "start"}` before the action and
`animation.debug {"entity", "update": -1}` (and earlier indexes) after it show each update's parameters as it began,
the triggers it consumed, the states and transitions under way and the nodes that ran with their weights. In a command
script, a check that waits for a value earlier steps may already have reached (a jump height field
from an earlier jump) passes at once: reset the field (`script.setField`) before the action it checks.

An Animator whose `Controller` is the graph plays it; while playing, `animation.info {"entity"}` lists every parameter
(an ID as `#` and its hash) and `activeNodes`, the node paths its latest update ran (`Machine/Wave/WaveClip`).
`animation.preview {"entity", "parameters": {...}, "live": true}` runs the graph in edit mode with the values given
(an ID as a name or as `animation.info` reports it). In the editor the graph's Parameters panel runs the edited graph live
on the selected animator with its preview values.

**Play and inspect**: `play.start` -> `editor.wait {"frames": 120}` (about two seconds) -> `entity.get` /
`component.get` / `log.read` -> `play.stop`. `play.pause {"paused": true}` and `play.step {"steps": n}` advance
a paused scene by exactly n fixed steps, one per frame (unthrottled), and **answer once the steps ran** (`stepsRun`,
`fixedSteps`, `time`): read the state right after, no `editor.wait` needed. Resuming (`play.pause {"paused": false}`)
drops steps not run yet (a waiting `play.step` then fails with `stepsRun`); `"wait": false` answers at once with
`pendingSteps`. `frames` is an older name of `steps`. `play.simulate` runs physics only. After the game switched scenes
itself (`Game::LoadScene`), `play.state` (and `scene.info`, `editor.status`) name what runs as `running` (`scene`, `name`,
`path`, `entityCount`, `subScenes`, `world`: a streaming world's cell counts, its cells left out of `subScenes`,
`switching`); `scene.info`'s `name` stays the edited scene's.

**Frame cost**: every `editor.wait` result of a running editor has `frameTimes` (`count`, `medianMs`, `meanMs`, `p95Ms`,
`maxMs`): the CPU time of the frames that ran entirely during the wait, without the waits for the GPU and vsync (measure
with a window, not `--no-gpu`, to include rendering). A command script can gate it:
`{"command": "editor.wait", "parameters": {"frames": 120}, "expect": {"/frameTimes/medianMs": {"max": 5}}}`.
`editor.perf {"frames": 120}` then says where the time went (it stays live while a person pauses the Performance panel
to read its frames; `interval` is the time between frames, which shows a frame-rate cap), per stage of the main thread (self times in ms:
`Input`, `Assets.Update`, `Assets.Finalize` (GPU uploads of arriving assets), `Scene.Load` (swapping in a scene that
finished loading, creating sub-scenes' entities), `Scene.UI` (the game UI's input), `Scene.Scripts`, `Scene.Animation` (animators: poses, root motion,
attachments, events), `Scene.Physics`, `Scene.Audio`, `Scene.Transforms`, `Render.Extract`, `Render.Submit`, `Render.UI` (the game UI pass),
`Render.RayStructures` (the ray tracing structures a frame builds), `Render.RayScene` (the scene as rays meet it, in
frames that trace rays), `Editor.UI`,
`Editor.Commands` (the work of the commands that ran in the frame, yours included), and `Present` outside the frame
time: presenting, and the wait for the display's image at the back buffer's first use), with `stageSum` (at most the frame), `untimed` (the rest of each frame) and `jobs` (`workerBusyPercent`,
`ioBusyPercent`, `backgroundBusyPercent` (imports, exports), `running`, `queued`): `{"expect": {"/stages/Scene.Scripts/p95Ms": {"max": 2}}}` gates one stage.

**Render statistics and GPU time**: `editor.perf` also has `gpu` (`frames` with GPU times, `latencyFrames`: they arrive
2-3 frames late, `busy`, `stages` per GPU stage: `GPU.Uploads`, `GPU.RayStructures` (the ray tracing
structures a frame builds), `GPU.Setup`, `GPU.RayScene` (the scene as rays meet it, in frames that trace rays), `GPU.RayQueries` (rays traced for tests), `GPU.Aerial` (the atmosphere's aerial
perspective), `GPU.Cull`, `GPU.Shadows`, `GPU.Prepass`, `GPU.ScreenShadows` (the sun's shadow mask, its blur, contact
shadows when a Custom quality draws them), `GPU.AO`, `GPU.RadianceCascades` (global illumination's voxels), `GPU.Reflections` (reflection probes' conversions, screen-space
reflections), `GPU.PlanarReflections` (planar reflections: the scene drawn again for each mirror in view, and the
surfaces that show it), `GPU.Opaque` (with the sky), `GPU.Transparent`, `GPU.EffectsSimulate` (the particles'
simulation), `GPU.Effects` (particles: sorting, lighting), `GPU.EffectsDraw` (the particles' draw), `GPU.TAA` (motion vectors' history, temporal
anti-aliasing), `GPU.MotionBlur`, `GPU.DepthOfField`, `GPU.Post`, `GPU.Overlays`, `GPU.UI` (the game UI), `GPU.ImGui`)
and `boundBy`: `"gpu"`
(the GPU's median busy time takes at least 90% of the frame interval and exceeds the CPU's frame time: make the scene
cheaper to draw), `"cpu"` (the CPU's frame time does: look at `stages`), `"capped"` (vsync or a frame-rate cap sets the
pace: neither is the limit) or `"unknown"` (no GPU times: `--no-gpu`, or a driver without timestamps). Its `renderStats`
(`gameRenderStats` for the Game view's frame, null while it is hidden; and every `viewport.capture` result's, for the
captured frame) says what a frame drew: `quality` (the Graphics Quality it drew with, as `project.setSettings` takes
it), `shadowMapSize` (the sun's cascades' texels), `cascades` (each sun cascade's slice `near`/`far` in meters of view
distance and `texelSize` in meters; stable cascades, which depend on the view alone), `localShadowTileSizes` (the
first 64 shadowed point and spot lights' tiles by rank) and `localShadowTileSizeCounts` (how many have each size), with
`localShadowRequested`, `localShadowLights` and `localShadowFading` (shadowed lights in view, given a shadow, fading one
out),
`exposure` (automatic exposure's metered `ev100`, its key's `keyStops` and the sun's gray card `cardEv100`; null with
manual exposure), `motionBlur` (`samples`, `tileSize` on frames that blurred; editor views and captures never blur, only
the Game view while the game plays), `depthOfField` (`focusDistance`, `focalLength`, `fNumber`, `infinityBlurPixels` of
frames seen through a scene camera whose Camera has `DepthOfField` on: the Game view, a Scene view through the game's
camera and captures with `camera: "scene"`; the editor camera never defocuses),
`colorLookup` (the Post Process's color lookup was applied: false while its `.cube` asset loads), `lensFlare` (null
unless lens flares ran; `sunInFront`: the sun's disk was in front of the camera for the starburst),
`gpuDriven` (the frame took the GPU-driven path: its counts are the GPU's, of a frame 2-3 frames older in `editor.perf`
and of the captured frame in captures, once `gpuCounts` is true), `gpuCulled` (the GPU culled the scene's mesh renderers
and built their draws; false in a scene without mesh renderers, which has nothing to cull), `feedbackRequests` (its asset
requests came from the GPU's visibility feedback of a frame 2-3 frames older: the CPU walks the view itself on first
frames, camera cuts, frames after assets loaded and every frame of a scene without mesh renderers, `gpuCulled` false),
`drawCommands` (draw calls the CPU recorded: a few per pass however large the scene
on the GPU-driven path), `draws` (instanced draws of the view), `opaqueDraws`, `shadowDraws`, `instances` (an instance
whose level of detail is cross-fading is drawn twice for 16 frames, at both levels),
`shadowCasters`, `triangles`, `visibleProxies`, `culledProxies`, `sizeCulledProxies` (in view but below half a pixel),
`occludedProxies` (in the frustum but hidden behind what the view draws: the GPU-driven path leaves them out),
`occludedCasters` (shadow casters hidden from the light behind other casters, counted per cascade: left out of those cascades
alike), `occludedCasterTriangles` (theirs in the cascades drawn: they decide whether that culling goes on), `cachedCascades` (shadow cascades kept from the previous frame because nothing reaching them changed: a still view
draws no shadows), `instancesPerLod`, `lights` (the GPU-driven path counts every point and spot light in view), `droppedLights` (the CPU path's lights beyond its 4,096), `materials`, `pendingAssets`, `extractMs`, `sortMs`,
`proxyUpdates`, `instanceBytesUploaded`, `deferredInstanceBytes` (new mesh renderers still waiting for their upload to
the GPU: drawn in a frame or two), `rayTracing` (`available`, else `unavailable` says why the graphics card cannot trace rays;
`inUse`; the meshes' `structures`, how many are `compacted`, of `characters`, `waiting` or `failed`, their `triangles`, `memoryMB`, `heldMB` and `scratchMB`, and the latest frame's `builds`), `sceneMirrorMB` (GPU memory of the scenes' GPU copies: playing doubles the scene's) and `gpuMs` (the GPU's ms per stage of frame `gpuStatsFrame`). Gate it like the stages: `{"expect": {"/gpu/stages/GPU.Shadows/p50Ms": {"max": 2}}}`. On macOS a
stage that begins inside a render pass shows its time in the stage before it (`GPU.Transparent` in `GPU.Opaque`). The
person at the editor sees the same in the Performance panel (click the frame pill) and the streaming numbers of
`asset.stats` in the Streaming panel (click the assets pill); `editor.showPanel {"panel": "Streaming"}` (or
`"Performance"`, `"Console"`, `"Activity"`, ...) brings one to the front for them, also as the first command of a script
(it fails while no project is open: the editor then shows its launcher instead of panels); `{"panel": "ContentBrowser",
"scripts": true}` shows the browser's Scripts root, the script files you wrote with their classes; `{"panel":
"ProjectSettings"}` the project's settings, page by page. `editor.showDialog {"dialog": "export" | "newProject" |
"openSample" | "renameProject" | "recovery" | "newScript" | "preferences" | "externalEditor" | "shortcuts" | "about"}` opens a dialog of the window the same
way ("recovery" lets the person choose what to recover or discard, instead of you choosing for them; "newScript" and
"externalEditor" let them name a script class or pick the program that opens scripts; "preferences" takes a `section`).
`editor.screenshot {path?, overwrite?, panel?}` takes a picture of the whole editor window as the person sees it (UI,
dialogs, toasts), or of one panel (`"Inspector"`, `"Scene"`, ... as `editor.showPanel` names them), at the first frame
from the second after the command whose windows and tabs lie as in the frame before, so the commands before it show:
`{Image, width, height, panel, region, settled, path?}` (`settled` false: the layout still moved after 30 frames). What
is still loading shows as it is: after a start, `editor.wait` first. It needs a window (not `--headless`); start the
editor with `StrataCLI launch --window-size 1600x900 --ui-scale 1` (or `StrataEditor --window-size ... --ui-scale 1`;
at least 640x360, within the display and, on a Retina display, even, else the editor does not start) for pictures that
compare across machines, and bring a panel to the front with `editor.showPanel` first (a closed panel or one behind
another tab fails). Panels lie as the layout file has them: a launched editor's never are the user's, and pictures that
must compare get their own (`--layout`, or a private `STRATA_SESSION_DIR`).
`editor.uiInput {"events": [...], "frames"?}` gives the window input as the person would, to show an interaction in
progress before a screenshot: `{"mouse": [x, y]}` (the window's pixels, as the screenshot's image has them),
`{"button": "Left"}`, `{"key": "G"}` or `{"key": "Shift+D"}` (a press and a release; `"down": true` or `false` holds or
releases), `{"wheel": 1}`, `{"text": "2"}` (keys type no text: a typed amount is text) and `{"wait": frames}`, one event
per frame. The Scene view's keys work with the pointer over it: move it there first. With the Blender preset,
`[{"mouse": [800, 450]}, {"key": "G"}, {"key": "Z"}, {"text": "2"}]` then `editor.screenshot` shows a move with its
header strip; `{"key": "Enter"}` confirms it, `{"key": "Escape"}` cancels it. Nothing moves on the person's screen.
Positions run from 0 to the width - 1 and height - 1; a call takes at most 3,600 frames. What the interface does with
your input (a menu's command, a dialog's Discard) is journaled as yours, not the person's.

**Play it (simulated input)**: while the game runs (`play.start`), the `input.*` commands press keys and buttons the way a
player would; scripts see them through `Input::IsKeyDown/IsKeyPressed/IsKeyReleased` (also while the viewport has no focus).

```text
input.key         {"key": "Left"}                         # tap: down for 1 frame, answers after the game saw the release
input.key         {"key": "Space", "steps": 30}           # held for 30 fixed steps (half a second at 60 steps per second)
input.key         {"key": "W", "seconds": 0.5}            # game time, rounded up to whole fixed steps
input.key         {"key": "Right", "action": "press"}     # held across commands ... until
input.key         {"key": "Right", "action": "release"}
input.mouseMove   {"position": [640, 360]}                # pixels from the Game view's top-left corner
input.mouseButton {"button": "Left"}                      # Left, Right, Middle, Button3..7; same actions as keys
input.scroll      {"delta": [0, 1]}
input.gamepadButton {"button": "A"}                       # gamepad 0 unless "gamepad": 0..3; same actions as keys
input.gamepadAxis {"axis": "LeftY", "value": 1}           # stick up, held until replaced, "value": null or play.stop
input.gamepadAxis {"axis": "RightTrigger", "value": 1, "steps": 30} # 30 fixed steps, then back to rest
input.action      {"action": "Gameplay/Jump"}             # an input action, whatever its bindings; mode tap|press|release
input.action      {"action": "Move", "mode": "press", "value": [0, 1]} # a Vector2's value (an Axis' [x, 0]), until released
input.focus       {"focused": false}                      # the player switches to another program; true: comes back
input.state       {}                                      # what simulated input holds; input.releaseAll lets go of it
input.click       {"entity": "<button id>"}               # a UI element where the player sees it: clicked, events
input.type        {"text": "Player 1"}                    # typed text (Input::GetTypedText), UTF-8, at most 1,024 bytes
```

Keys are named like the SDK's `Key::` constants (`Left`, `Up`, `Space`, `Enter`, `Escape`, `A`, `D1`, `F5`, `LeftShift`;
case does not matter), gamepad buttons and axes like `GamepadButton::`/`GamepadAxis::` (`A`, `B`, `X`, `Y`, `LeftBumper`,
`Start`, `DPadUp`; `LeftX`, `LeftY` (+1 is up), `RightX`, `RightY`, `LeftTrigger`, `RightTrigger`); a gamepad the
commands used is connected for the game until play stops. Each command answers once the game has seen its input (`"seen": true`), so issue them one after another
and read the effect (`component.get`, `log.read`, `viewport.capture`). Notes:

- Input only reaches play mode (not edit or simulate); `play.stop` drops held keys.
- Durations are the game's fixed steps (its physics and `OnFixedUpdate` time base), not frames: a tap of 30 `steps` lasts
  30 steps whatever the frame rate (`frames` is an older name of `steps`). It is exact while the game is stepped
  (`play.step`, `input.sequence`); in a running game a frame may run several steps, so a release can land up to
  `maxFixedSteps - 1` steps late (`scene.info`'s `settings.fixedRate`, which also gives the step `seconds` count in: the
  project's `Scene.Timing` rate when it sets one). While the game is paused (`play.pause`), input waits for the next step `play.step`
  runs (or for `play.pause {"paused": false}`) and arrives with its press: `input.key {"key": "Space"}` then
  `play.step {"steps": 1}` makes the game see Space pressed in that step, and released in the following one. Commands
  answer at once while paused (`"seen": false`), because waiting would block you from stepping; pass `"wait": true` to wait
  anyway.
- **`input.sequence`** plays a whole script of input in game time, exactly, and samples what happened:
  `{"events": [{"step": 0, "key": "W", "action": "tap", "steps": 60}, {"step": 20, "key": "Space"}], "steps": 90,
  "observe": [{"entity": "<hero>", "world": true, "every": 10}, {"entity": "<hero>", "script": "Player", "field": "Score"}]}`.
  It pauses the game, runs one step per frame with each step's events (also `mouseButton`, `gamepadButton`, `gamepadAxis`,
  `mouseMove`, `scroll`, and `command` for any `input.*` command, such as `{"step": 30, "command": "input.click",
  "parameters": {"entity": "<button>"}}` to press a menu button in step 30), and answers `{stepsRun, seen, samples: [{step, values}]}`
  once done (the same answer at any frame rate), resuming the game if it ran and releasing its holds (`keepHeld` keeps
  them). A failing event (a `command` whose command refuses its parameters) ends it with the error, also releasing its
  holds and resuming the game. Prefer it to loops of `input.key` + `play.step`.
- Each command ends only its own hold: overlapping taps of a key keep it down until the last ends; `"action": "release"` ends
  every hold of the key and `input.releaseAll` every hold of every button. Holds outlive your connection; the editor's status bar
  lists them in a pill that releases them when a person clicks it.
- A tap of 1 step is one key press for games that act on `IsKeyPressed` or `KeyRepeat`; use `steps` (or press/release) to
  hold a key for repeats.
- Games that read input actions (`Input::IsActionPressed("Jump")`) see `input.key` through the actions' bindings; to
  drive an action whatever its bindings use `input.action` (`mode` instead of `action`, a `value` for an Axis or a Vector2;
  a new press of an action replaces the one before), or `{"step": 0, "action": "Jump", "steps": 10}` in an `input.sequence`.
  `input.state` lists every action as the game reads it (`actions: [{action, down, value}]`), the maps' enables, the
  players' saved bindings (`playerBindings`) and the actions it holds (`simulatedActions`).
- Menus: `input.click {"entity": ...}` moves the pointer to the center of a UI element's rect at the Game view's size and taps
  the button there (for `steps`, default 1, like `input.mouseButton`). It fails, changing nothing, when the element is hidden, on a canvas that does not receive input, or
  covered (the error names what a click would hit, `errorData.cover`); the answer says whether the button clicked or the
  toggle or slider changed (`clicked`) and lists the UI events (`click`, `valueChanged`, `focusChanged`). The UI's own
  keyboard and gamepad navigation answers `input.key` (arrows, `Enter`, `Escape`) and `input.gamepadButton` (`DPadUp`, `A`,
  `B`) like a player's.

**Build the game UI** (menus, HUDs, health bars): UI elements are entities with a `UIRect` under an entity with a
`UICanvas`; `ui.create` makes them ready to use in one undo step and lays them out at once:

```text
ui.create {"type": "canvas"}                                            # ScaleWithScreen, reference 1920x1080
ui.create {"type": "panel", "parent": "<canvas>", "anchor": "topLeft", "position": [24, 24], "size": [360, 120]}
ui.create {"type": "verticalLayout", "parent": "<panel>", "anchor": "stretch"}   # stacks its children
ui.create {"type": "text", "parent": "<layout>", "text": "Score: 0"}            # -> entity, canvas, created, parts, rect
ui.create {"type": "button", "parent": "<menu>", "text": "Play"}                # parts.label: its text
ui.create {"type": "toggle", "parent": "<menu>", "text": "Sound"}               # parts: background, checkmark, label
ui.create {"type": "slider", "parent": "<menu>"}                                # parts: background, fill, handle
ui.create {"type": "inputField", "parent": "<menu>", "text": "Your name"}       # parts: label, placeholder
ui.layout {"screen": [1280, 720]}                                        # rects in pixels at a screen, without rendering
ui.hitTest {"position": [960, 540]}                                      # what a click there would hit ("all": everything)
```

- Types: `canvas`, `panel`, `image`, `text`, `button`, `toggle`, `slider`, `inputField`, `horizontalLayout`,
  `verticalLayout`, `gridLayout`. Type into an input field while playing: `input.click` it (it takes the focus and the
  keyboard), `input.type` the text, `input.key {"key": "Enter"}` submits (`OnUISubmit`); `ui.layout` reports its `text`
  and whether it is `editing`. An element whose parent is outside every canvas gets a new top-level canvas first.
- `anchor` is one of `topLeft`, `topCenter`, `topRight`, `topStretch`, `middleLeft`, `middleCenter`, `middleRight`,
  `middleStretch`, `bottomLeft`, ..., `stretchLeft`, `stretchCenter`, `stretchRight`, `stretch`; it sets the pivot too.
  `position` is the pivot's offset in canvas units (+y down); along a stretched axis `size` is added to the parent's span
  (`[-40, 60]` on `bottomStretch`: a 60-high bar with 20 units of margin each side).
- Tune with `component.set` on `UIRect`, `UIImage` (`Color`, `CornerRadius`, `BorderWidth`, `Texture`), `UIText`
  (`Text`, `FontSize`, `Alignment`), `UICanvas` (`ScaleMode`, `ReferenceResolution`, `MatchWidthOrHeight`, `SortOrder`,
  `ReceivesInput`: false for HUDs that never block clicks), `UIButton`/`UIToggle`/`UISlider` (`EventTarget`: the entity
  whose scripts get `OnUIClick`/`OnUIValueChanged`), `UISelectable` (colors, `Navigation`). `component.add` of `UIMask`
  (`Padding`, `Softness`) keeps an element's children inside its rect: `ui.layout` then reports `visibleRect` for them,
  and `input.click` aims at what the mask leaves.
- Check proportions without rendering: `ui.layout` at two screens of the same aspect gives the same fractions under
  `ScaleWithScreen`. `ui.layout {"entity": ...}` lists one subtree (state, focused, text and value too).
- UI in the scene (a sign, a name tag): `component.set` on the canvas's `UICanvas` with `"RenderMode": "WorldSpace"` and
  `WorldUnitsPerUnit` (0.01: 100 canvas units are a meter); move it with its transform (it faces +Z). `ui.layout` marks
  it `worldSpace`, its elements' `rect` are canvas units and `screenRect` is where the primary camera shows them (null
  without one); `ui.hitTest` and `input.click` reach it through that camera.
- For the person: `viewport.setSettings {"canvasMode": true}` shows the selection's canvas in 2D at its reference aspect
  with handles (the "2D" chip); `{"gameUI": true}` draws the UI over the editor view, where a click selects an element.

**Look at it** (needs rendering, not `--no-gpu`): `camera.focus` or `camera.set`, then
`StrataCLI call viewport.capture '{"camera": "scene"}' --save-image shot.png` and open `shot.png`; with MCP the
capture arrives as an image. To look from elsewhere without moving the person's camera, pass `position` and `target`
(`{"position": [6, 4, 6], "target": [0, 0, 0]}`). The capture waits for what it shows to load; `pendingAssets` above
zero means something was still loading after that: wait and capture again. Editor-camera captures can be lit by preview lighting and leave out the HUD (see section 3): judge the
game's look and its HUD from `"camera": "scene"` captures.

**Export**: `project.export {"directory": "<absolute dir outside the project>"}` writes `<Game>.stpak`,
`<Game>.stgame` and the runtime renamed `<Game>[.exe]` (`"includeRuntime": false` skips it). It runs in the background
and answers when it finished (with `assetCount`, `packBytes`, `seconds`, `excludedAssets` and the editor's `frameTimes`
from the frame that started it); a large project takes a while, so give the call a long `--timeout`, and watch it with
`project.exportStatus` (progress 0 to 1 and the stage) from another call; `project.cancelExport` stops it. It packs the scripts as they are loaded: `"build": true`
builds them first when they need it, as `play.start` does. Mistakes
(a relative path, a directory inside the project, a file, unsaved changes) fail at once with what to do instead.
`"prune": true` ships only what the scenes use: assets the scripts load by path must then be named with
`project.setExportSettings {"alwaysInclude": ["Prefabs", "Sounds/Win.wav"]}` (folders or assets, saved in the project).
`project.setExportSettings {"loadingScene": "Scenes/Loading.stscene"}` names a scene the game plays while its start scene
loads (null: none; the game shows black until its start scene is in; never the start scene itself, which is refused, and
`project.setStartScene` of the loading scene clears that setting); exports keep it, also pruned ones.
**Project settings** (toolset `settings`): `project.settings` lists the project's own fields and every settings section
the engine's modules and the game register, with each section's `schema`, the `value` that applies and `isDefault`;
`project.setSettings {"section": "<Module>.<Name>", "value": {...}}` (or `"reset": true`) replaces one section's value,
which the section checks first (a bad field changes nothing and is named). `project.setGameInfo {"title", "version",
"company", "copyright", "icon"}` sets what exported games show of themselves (fields left out stay; `icon`: a texture of
the project made from a PNG, JPEG, TGA or BMP file of at least 256 x 256 pixels, not a texture inside a model).
`project.rename {"name"}` renames the project: its file, the exported executable and the folder players' saves go into,
which keep their old names otherwise; the script module keeps its name, and `saves` in the answer names a folder of
saves under the old name on this computer, which the renamed game no longer reads. These changes, like the start scene and the export settings, are undo steps that leave the scene saved, work while playing (they stay after `play.stop`), go into
exported games, and keep the assets they name from being deleted. The project file is written in the background:
`project.save` answers once it is written. When a write fails, `editor.status`' `project.fileState` is `"unwritten"`
(`project.info`'s `fileError` says why): fix the cause and run `project.save`, because closing or switching the project
refuses until then (`force: true` discards the settings, reported as `discardedSettings`).
**Input actions** (toolset `settings`) are the game's named controls, which scripts read by name and players can rebind:
`inputActions.setMap {"map": "Gameplay"}` adds a map (`rename`, `enabled` at start, `remove`);
`inputActions.setAction {"action": "Gameplay/Jump", "kind": "Button", "bindings": ["Key/Space", "Gamepad/A"]}` adds or
changes an action (`kind` Button, Axis or Vector2; `deadZone`; `bindings` replaces the list: `Key/<key>`,
`Mouse/<button>`, `Gamepad/<button>`, `Gamepad/<axis>` or `<axis>+`/`-`, `Gamepad/LeftStick`, `1D:<neg>,<pos>`,
`2D:<up>,<down>,<left>,<right>`; `rename`, `map` to move, `remove`). Name actions `<Map>/<Action>`; a bare name works when
no other map has it. The map `UI` (Submit, Cancel, Up, Down, Left, Right) is the game UI's navigation: rebind it, never
rename or remove it. `project.settings {"section": "Input.Actions"}` shows the whole set. Each change is an undo step.
Bindings a game's rebinding menu saved while playing (`Input::SaveBindings`, into `.strata/Saves/InputBindings.json`)
replace the project's at every play start, so `setAction`'s bindings do not reach play for those actions:
`inputActions.resetPlayerBindings {}` deletes that file (and, while playing, gives the game the project's bindings back).
**Graphics quality** (toolset `settings`) is the project's section `Renderer.Quality` (`project.setSettings`, above:
`{"Preset": "Low" | "Medium" | "High" | "Ultra"}`, or `"Custom"` with its fields). At "High", the default, an exported game
starts each player with what suits their graphics card (Low, Medium or High; global illumination only from 15 GiB of graphics memory); every other value is what all players start with. Graphics options a game's options menu
saved while playing (`Graphics::Save`, into `.strata/Saves/GraphicsOptions.json`) replace the project's at every play
start: `editor.status {"sections": ["game"]}` reports them as `game.graphics` (`effective` values, `sources` per field:
"project", "player" or "commandLine", `playerOptions`, `playerFile`, `playerFileProblem`), and
`graphics.resetPlayerOptions {}` deletes that file (and, while playing, drops the running game's choices).
**Preferences** (toolset `settings`) are the person's, for every project, not the project's: `preferences.get` lists them
like `project.settings` does (the external editor is `Editor.ExternalEditor`, `{"Command": "..."}`; the interface scale
`Editor.Interface`, `{"Scale": "125%"}`), and
`preferences.set {"section", "value" | "reset": true}` changes one; they are no undo steps. Change them only when asked:
they are someone's environment. A failed write shows as `preferences.get`'s `fileState` `"unwritten"`; `preferences.save`
writes again, and `editor.quit` refuses until then (`force: true` reports `discardedPreferences`).
Check the result headless: `<dir>/<Game> --headless --frames 120` (exit code 0). Games load scenes in the background
too: the first frames run before the start scene is in, so give short checks enough `--frames`, or use `--seconds 2`,
which counts game time from the start scene's start (fixed steps, whatever the frame rate: what screenshots should use).

**Repeat a session** (a regression script without writing one): note `journal.latest` of `editor.activity {"limit": 1}` (the newest
entry) before you start, work, then `editor.activity.export {"path": "Session.json", "since": <that latest>}`. It writes your successful
edits (and the person's, if they edited meanwhile) as a command script that rebuilds the result on a copy of the project
as it was when you noted the entry: `StrataEditor --no-gpu --no-automation --quit-after-commands --project <copy>
--commands Session.json`. Created entities and assets get new IDs in every run, so the script binds them where a result
gave them (`"bind": {"e12.id": "/id"}`) and refers to them later (`{"$ref": "e12.id"}`); queries of the scene and assets
you took IDs from (`entity.find`, `scene.hierarchy`, `entity.get`) are part of it. IDs you took from the selection or
`editor.status` stay as they are (the script does not repeat the person's selection): they work for what the project
already had. Play mode itself and edits of the running copy are not part of it (`skippedWhilePlaying`), but what you
changed while playing that outlasts play mode is (materials and other assets, `scene.save`). Changes the person made in
the inspector, with gizmos or in the material editor have no command, so no script holds them: `editsOutsideCommands`
(and a `warning`) counts them, and `unrepeatableEdits` counts what `scene.recover` applied (its recovery file is not in
a copy). Write your own scripts the same way: `"bind": {"crate":
"/id"}` on a step, `{"$ref": "crate"}` (or `{"$ref": "copy", "pointer": "/entities/0"}`) in any later parameter; a name
no earlier step binds fails the script before it starts. A query step that waits for the game takes `"until": {"steps": 600}` (with
`"seconds"`, default 300, as the wall-clock guard): it repeats once per frame until its `expect` holds, and in a paused game
each attempt runs one fixed step first, so the wait is exact on any machine; only its final attempt is journaled.

**Finish**: save (`scene.save`), then `editor.quit`. Like every command that would replace the scene, it refuses while
the scene has unsaved changes; `{"force": true}` discards them. The editor answers, closes and removes its session file.

## 6. Troubleshooting

| Symptom | Cause and fix |
| --- | --- |
| `No running Strata editor was found` (exit 2) | Start one (`StrataCLI launch --no-gpu`). The editor and the client must use the same `STRATA_SESSION_DIR` (and user). |
| Several editors, the wrong one answers | Pass `--project <dir>` to every call (MCP: `strata_launch_editor` with `project`). |
| `-32602 Unknown parameter 'x'` | Misspelled or unsupported parameter; read `data.parameters` or `editor.commands`. |
| A call times out (exit 4) | The command takes many frames (or the editor is busy): raise `--timeout`. The command still finishes in the editor; do not launch another one. |
| Changes vanished after `play.stop` | They were made while playing; make them in edit mode. |
| `scene.open`, `scene.new`, `project.*` or `editor.quit` fail with unsaved changes | `scene.save` / `scene.saveAs` first, or `{"force": true}` to discard them. |
| Headless editor exits at once with code 1 | Its automation could not start (session directory not private, port in use); read its output or its log: `StrataEditor.log` in `STRATA_SESSION_DIR` when that is set, else `<user data>/Logs/StrataEditor.log` (the run before keeps `StrataEditor.1.log`). |
| `launch` says the editor exited before its session became available (exit code 1) | It could not start (e.g. a `--window-size` the display cannot make); its log (`StrataEditor.log` in `STRATA_SESSION_DIR`, else in `<user data>/Logs`) says why. |
| The editor went away on its own | It was started with `--idle-timeout` (MCP: 10 minutes) and no client stayed connected; start it again. |
| `viewport.*` / `camera.*` fail or are missing | The editor runs with `--no-gpu` (restart it with `--headless`), or this build has no viewport commands (check `editor.commands`). |
| The capture is lit, but the game is dark | The capture says `"previewLighting": true`: the scene has no light of its own. Add a directional light and a sky light (or start from the `basic3d` template); check with `{"camera": "scene"}`. |
| The HUD is missing from a capture | Editor views hide screen-space text and UI canvases (`hiddenScreenSpaceTexts`, `ui.hiddenCanvases`); capture with `{"camera": "scene"}`, while playing, or turn on `viewport.setSettings {"gameUI": true}`. |
| Script or import errors | `log.read {"minLevel": "Warn"}`, `asset.info`. |

Session files of editors that exited are removed by the clients automatically; never edit or copy them (they
hold the token).
