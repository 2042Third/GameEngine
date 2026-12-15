# Strata Developer Guide

This guide holds the details of how to work on Strata: how each area works, how it is tested and extended, and the
conventions its code follows. [AGENTS.md](../AGENTS.md) has the rules every change follows (Claude Code loads it into
every session) and, for each area, a digest of its hard rules that links the sections here. Read the section of the area
you work on before changing it. A rule AGENTS.md shortens (in a digest, or one of the building steps, code style
conventions, architecture rules and third-party rules it states in short) is stated in full here, and a change to it
changes both files; the rules AGENTS.md keeps whole (the golden rules, the review checklist and the rest of its building
steps, code style, architecture rules and third-party rules) are only there. Details go only here, so that AGENTS.md
stays under 40,000 characters (the test `Docs.AgentGuide` fails beyond). How the parts fit together is described in
[Architecture.md](Architecture.md).

## Contents

- [Repository layout](#repository-layout)
- [Building](#building)
  - [Precompiled headers](#precompiled-headers)
  - [Optional modules](#optional-modules)
  - [macOS and MoltenVK](#macos-and-moltenvk)
  - [Windows subsystem](#windows-subsystem)
  - [Packages](#packages)
  - [Releases](#releases)
- [Testing](#testing)
  - [Unit tests](#unit-tests)
  - [Shards, sweeps and locks](#shards-sweeps-and-locks)
  - [GPU tests](#gpu-tests)
  - [Perf tests](#perf-tests)
  - [Look-dev harness](#look-dev-harness)
  - [End-to-end tests](#end-to-end-tests)
  - [Test rules and helper processes](#test-rules-and-helper-processes)
  - [Feature test](#feature-test)
  - [Script modules and package tests](#script-modules-and-package-tests)
- [Code style](#code-style)
- [Architecture rules](#architecture-rules)
  - [Platform seams](#platform-seams)
- [Project settings](#project-settings)
- [Asset pipeline](#asset-pipeline)
  - [Asset files](#asset-files)
  - [Importers](#importers)
  - [Engine-native assets, sub-assets and built-in assets](#engine-native-assets-sub-assets-and-built-in-assets)
  - [Asset packs](#asset-packs)
  - [References and bounds](#references-and-bounds)
  - [Textures](#textures)
  - [Residency](#residency)
  - [Adding an asset type](#adding-an-asset-type)
  - [Mip streaming](#mip-streaming)
- [Scripting](#scripting)
  - [Gameplay API](#gameplay-api)
  - [ABI rules](#abi-rules)
  - [Adding a host function](#adding-a-host-function)
  - [Building and loading scripts](#building-and-loading-scripts)
  - [The editor's script engine](#the-editors-script-engine)
  - [Scripts of exported games](#scripts-of-exported-games)
  - [Hosting modules and hot reload](#hosting-modules-and-hot-reload)
  - [Crash locations and containment](#crash-locations-and-containment)
- [Audio](#audio)
- [Animation](#animation)
  - [Animation graphs](#animation-graphs)
  - [Clips, parameters and blends](#clips-parameters-and-blends)
  - [Value nodes, cached poses, events and root motion](#value-nodes-cached-poses-events-and-root-motion)
  - [State machines](#state-machines)
  - [Blends, layers and masks](#blends-layers-and-masks)
  - [Animation clip setups](#animation-clip-setups)
  - [Animation IK](#animation-ik)
  - [Graphs in the Animation system](#graphs-in-the-animation-system)
  - [A character's graph: the Third-Person robot](#a-characters-graph-the-third-person-robot)
- [Physics](#physics)
  - [Contact recycling](#contact-recycling)
  - [Physics instruments](#physics-instruments)
  - [Settling and the sweep](#settling-and-the-sweep)
  - [Leaving the simulation](#leaving-the-simulation)
  - [Interpolation](#interpolation)
- [World partition](#world-partition)
- [Game UI](#game-ui)
  - [The UI contract](#the-ui-contract)
  - [The UI pass](#the-ui-pass)
  - [UI input](#ui-input)
- [Editor](#editor)
  - [Editor UI rules](#editor-ui-rules)
  - [Changes go through commands](#changes-go-through-commands)
  - [Asset files are never lost](#asset-files-are-never-lost)
  - [Prefab instances](#prefab-instances)
  - [Command conventions](#command-conventions)
  - [No silent data loss](#no-silent-data-loss)
  - [Autosave and recovery](#autosave-and-recovery)
  - [Undo](#undo)
  - [Exporting games](#exporting-games)
  - [Play mode and scene switches](#play-mode-and-scene-switches)
  - [Opening scenes](#opening-scenes)
  - [Scripts through commands](#scripts-through-commands)
  - [Deferred commands and command scripts](#deferred-commands-and-command-scripts)
  - [Hierarchy, Content Browser and thumbnails](#hierarchy-content-browser-and-thumbnails)
  - [Inspectors](#inspectors)
  - [Shortcuts and editor status](#shortcuts-and-editor-status)
  - [Asset streaming commands](#asset-streaming-commands)
  - [Edits while playing and value ranges](#edits-while-playing-and-value-ranges)
  - [Viewport state](#viewport-state)
  - [Templates and recent projects](#templates-and-recent-projects)
  - [Launcher](#launcher)
  - [Placing content](#placing-content)
  - [Shaping](#shaping)
  - [Viewport panel](#viewport-panel)
  - [View commands](#view-commands)
  - [Materials](#materials)
  - [Animation commands](#animation-commands)
  - [Stepping a paused game](#stepping-a-paused-game)
  - [Simulated input](#simulated-input)
  - [Game UI commands](#game-ui-commands)
  - [Output paths](#output-paths)
- [Rendering](#rendering)
  - [Shaders](#shaders)
  - [Scene renderer and lighting](#scene-renderer-and-lighting)
  - [Quality settings](#quality-settings)
  - [Render scene](#render-scene)
  - [Batching](#batching)
  - [Skinned meshes](#skinned-meshes)
  - [Lights, shadows and HDR](#lights-shadows-and-hdr)
  - [Streaming and uploads](#streaming-and-uploads)
  - [Clear coat and glass](#clear-coat-and-glass)
  - [Material texture slots](#material-texture-slots)
  - [Overlays](#overlays)
  - [Text and fonts](#text-and-fonts)
  - [Readback, the game renderer and tests](#readback-the-game-renderer-and-tests)
- [Automation (editor RPC + MCP)](#automation-editor-rpc--mcp)
  - [Commands and requests](#commands-and-requests)
  - [Activity journal](#activity-journal)
  - [Errors](#errors)
  - [Lifecycle](#lifecycle)
  - [Security model](#security-model)
  - [Session files](#session-files)
  - [Clients and environment](#clients-and-environment)
  - [MCP toolsets](#mcp-toolsets)
  - [Other methods and tests](#other-methods-and-tests)
- [Working with third-party code](#working-with-third-party-code)
  - [Samples](#samples)

## Repository layout

The rows of the repository layout that AGENTS.md shortens, in full (`Docs/` also holds this guide), and the engine
modules:

| Path | Contents |
| --- | --- |
| `StrataEditor/` | The editor: `src/Editor/` the UI-independent core (`StrataEditorCore`), `src/UI/`, `src/Panels/` and `EditorLayer` the ImGui interface (`StrataEditorUI`: Bedrock theme, widget kit, panel registry), the executable (`EditorApplication.cpp`); `Resources/Fonts/` the embedded fonts, `Resources/Brand/` the strata mark (icons, generated by `Tools/GenerateBrandAssets.py`), `Tools/` the icon header generator. |
| `StrataRuntime/` | Runtime executable that plays exported games (`GameRuntime`, drawn by `GameRenderer`): it runs the `.stgame` manifest next to it, or `--game <file>`; `--version` prints the engine's version and the build's commit and exits 0 before any game is looked for; `--headless` runs without window and GPU at 60 frames per second (servers, CI); `--frames N` stops after N frames (a count that is not a positive whole number exits 3, so a mistyped check cannot run forever); `--seconds S` stops at the frame by which the game played S seconds of game time (`GameRuntime::GetPlayedSeconds`: the fixed steps of its scenes from its start on, not the loading scene's; refused like `--frames`; with both, the first reached ends the run), the length of a check whose outcome depends on how far the game got (a picture, a tour), which a count of frames is not: the frame rate differs by machine and configuration; both keep every fixed step (no time dilation, and a frame longer than the scene's most steps per update, `Scene::GetMaxFixedSteps`, plays only the time they simulate, `GameRuntimeOptions::KeepEveryFixedStep`, so the scene's clock and its scripts' frame time agree with the steps counted); `--screenshot out.png` with `--frames N` or `--seconds S` saves the last frame (and fails the run when it shows the missing-camera message, or a black frame because the start scene still loads: scenes load in the background, the manifest's optional `LoadingScene` plays meanwhile); `--asset-budget-mb <n>` sets the GPU texture budget of the game's assets; `--resolution <width>x<height>` renders in a window of exactly that many pixels whatever the display's scale (instead of the manifest's window, which scales with the display; implies `--windowed`); `--quality <low|medium|high|ultra>` draws the run at a Graphics Quality preset and saves nothing (Custom, unknown names and `--headless` exit 3; "Quality settings"); `--perf-log <csv>` writes a row per frame (frame time, frame profiler stages, job threads, asset streaming and mip streaming, the upload queue, the device's memory and its staging, the process's private memory and its peak, the GPU's stages and busy time of the same frame, then a world's streaming and physics columns (capacity, then the last step: `PhysicsStepMs`, `PhysicsLibraryMs`, awake and sleeping bodies, contacts, recycled contacts, the fastest body's speed; [Physics instruments](#physics-instruments)) and what the renderer
drew: draw calls, instances, triangles, visible and occluded proxies, instance uploads), also headless; `--save-directory <dir>` keeps the game's save files there instead of the player's data directory (tests); `--help` prints the options (`c_Arguments`), and an argument it does not understand or a bad value ends the run with the problem and the usage on stderr and exit code 3, as in the editor (`Core/CommandLineOptions`: `FindUnknownArgument`, `FormatUsage`, `c_UsageExitCode`). Patch packs the manifest lists (`PatchPacks`) are mounted over the game's pack. |
| `Samples/` | Games made through the editor by an AI agent, as projects (`.stproj`, `Assets/` with `.meta` files, `Scripts/`): `ThirdPerson`, `OpenWorld`, `PhysicsPlayground` and `Tetris` (played and exported by the CTests `StrataEditor.ThirdPerson`, `StrataEditor.OpenWorld`, `StrataEditor.PhysicsPlayground` and `StrataEditor.Tetris`), each with `README.md`, `CREDITS.md` and `Picture.png` ([Samples](#samples): how they are made, credited and kept within budgets). `Samples.json` lists them; the build copies them next to the executables (`StrataSamples`), where the launcher's Open Sample and `project.openSample` offer them as copies. Open one in place only to change the sample: `StrataEditor --project Samples/<Game>`. |
| `Tools/` | Standard-library Python tools: generators whose outputs are committed (`GenerateBrandAssets.py` draws the strata mark into `StrataEditor/Resources/Brand/`: PNGs, raw RGBA for the window icon, the `.ico` of the executables; `GenerateIslandTerrain.py` makes the Open World sample's island: its terrain tiles and palette, and the command script that scatters its vegetation; `GenerateBlueNoise.py` writes the sun shadows' 64x64 blue-noise tile, `Strata/src/Strata/Renderer/BlueNoise.h`, and `--check` verifies the committed one; `FitFilmic.py` fits the Filmic tone curve into `FilmicConstants.slang` and `FilmicConstants.h` (`--rewrite` writes both from the committed constants), `GenerateWhiteBalance.py` writes the white balance's locus, `Renderer/WhiteBalanceLocus.inl`, and `GenerateAreaTable.py` the morphological anti-aliasing's area table, `Renderer/MorphologicalAreaTable.inl`: see [Post-processing](#post-processing); `ConvertLTCTable.py` writes the rect lights' tables of linearly transformed cosines, `Renderer/LTCTable.inl`, value for value from the fit published with Heitz, Dupuy, Hill and Neubelt's "Real-Time Polygonal-Light Shading with Linearly Transformed Cosines" (2016; [ltc_code](https://github.com/selfshadow/ltc_code)'s `fit/results/ltc.js`, a pinned file it checks by hash), and its `selftest` verifies the committed file: CTest `StrataTools.LTCTable`), `PerfStability.py` (runs the perf tests repeatedly and reports how stable every metric is, see [Testing](#testing)), `PerfLock.py` (runs a command under a lock in the user's temporary directory, so that the measurements of agents run by one user never overlap; the command gets its standard streams, on Windows also a windowed program such as the editor, which Windows would otherwise start without any; `--selftest`: CTest `StrataTools.PerfLock`), `PhysicsSweep.py` (the physics tuning sweep over the settle scenes and the Physics Playground, see [Settling and the sweep](#settling-and-the-sweep)), `CompatLint.py` (compiles changed files with GCC 14 and LLVM 16, the compilers closest to CI's, without precompiled headers, before a push: AGENTS.md, "CI before main") and `CIStatus.py` (the state of a commit's CI runs and the failure annotations its jobs left, readable without a job log) and `LookDev.py` (pictures of fixed shots through headless editors and their comparison between builds, see [Look-dev harness](#look-dev-harness)). |
| `Docs/` | Documentation of how the engine works, linked to the code: `README.md` (index), `Architecture.md` (targets and dependencies, modules, frame loop, threading, asset pipeline, streaming and residency, render scene, animation, scripting, editor, export and runtime), `Roadmap.md` (the pillars, the waves of workstreams and what each landed wave delivered; update its Status when a wave lands), `Manual/` (guides for people making games in the editor: `Scripting.md`), `Releases/` (the notes of each release, `<version>.md`, and the README of the release archives, `PackageReadme.md`). |
| `.claude/skills/` | Task-specific skills for agents (build/test, adding components, script API, editor automation, making a game end to end: `strata-make-a-game`). |

Engine modules (`Strata/src/Strata/`): `Core` (application, logging, jobs, platform services),
`Events`, `Input`, `Math`, `Reflection`, `Scene` (ECS, components, serialization, prefabs),
`Asset` (asset database, importers, cooking, streaming, packs), `Renderer`, `Physics`, `Audio`,
`Animation` (skeletons, clips, animation controllers, animators), `Scripting`, `Project` (projects, game manifests),
`Runtime` (running exported games), `Network` (sockets, JSON-RPC, editor automation sessions), `ImGui`, `Engine` (the
composition root that registers every module).

## Building

The commands, configurations and CI rules are in AGENTS.md, [Building](../AGENTS.md#building). The requirements, the
CMake options and CI's jobs:

Requirements: CMake 3.25+, a C++20 compiler (MSVC 19.40+, GCC 13+, Clang 17+/Apple Clang 15+),
a Vulkan 1.2+ driver whose device has dynamic rendering, synchronization2, timeline semaphores, descriptor indexing,
anisotropic filtering and cube map arrays (`imageCubeArray`, which every scene shader's reflection probes need; every
desktop Vulkan 1.2 GPU has them, MoltenVK included): device selection rejects a device without one and logs which it
lacks. The Vulkan SDK is **not** required to build (the headers are vendored; the shader compiler, Slang, is
downloaded once at the first configure into a per-user cache, or taken from `STRATA_SLANG_ROOT`: [Shaders](#shaders)),
but installing it enables the Khronos validation layers used by Debug builds.
Linux also needs: `libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libwayland-dev
libxkbcommon-dev libgtk-3-dev` (window system + native file dialogs).

macOS runs Vulkan on Metal through MoltenVK: the LunarG Vulkan SDK, or Homebrew's `molten-vk` and `vulkan-loader` (with
`vulkan-validationlayers` for the validation layer). Homebrew's layer manifest names its library without a directory,
which the macOS loader does not look for in Homebrew's `lib`: Debug builds then warn that the layer could not be loaded
and run without it (as on every platform when the loader lists a layer it cannot load, whatever error it reports). To
validate, point `VK_ADD_LAYER_PATH` at a directory holding a copy of
`$(brew --prefix)/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json` whose `library_path` is the library's
full path, `$(brew --prefix)/lib/libVkLayer_khronos_validation.dylib` (the build-test skill has the commands).

Useful CMake options: `-DSTRATA_BUILD_EDITOR=OFF`, `-DSTRATA_BUILD_RUNTIME=OFF`,
`-DSTRATA_BUILD_CLI=OFF`, `-DSTRATA_BUILD_TESTS=OFF`, `-DSTRATA_ENABLE_TRACY=ON`,
`-DSTRATA_WARNINGS_AS_ERRORS=OFF` (local experiments only — CI always builds with warnings as errors),
`-DSTRATA_PRECOMPILED_HEADERS=OFF` (builds without precompiled headers, below), `-DSTRATA_COMPILER_CACHE=ON` (below),
`-DSTRATA_WITH_PHYSICS=OFF`, `-DSTRATA_WITH_AUDIO=OFF`, `-DSTRATA_WITH_ANIMATION=OFF` (games without a module:
[Optional modules](#optional-modules)).

**Instruction sets.** Every engine object is compiled for the instruction sets of the `STRATA_USE_*` options
(`SSE4_1`, `SSE4_2`, `AVX`, `AVX2`, `LZCNT`, `TZCNT`, `F16C`, `FMADD` on, `AVX512` off), `STRATA_CROSS_PLATFORM_DETERMINISTIC`
(off: on leaves out fused multiply-adds) and `STRATA_CROSS_COMPILE_ARM` (`strata_engine_cpu_options` in
`CMake/StrataCompilerOptions.cmake`): x86-64 GCC and Clang get `-mavx2 -mbmi -mpopcnt -mlzcnt -mf16c -mfma
-mfpmath=sse`, MSVC `/arch:AVX2` with the Visual Studio generators (nothing with `cl` under Ninja), ARM64 nothing. These
are the defaults the engine had before 0.5.0, when its former physics library chose them; that library's option names
(`USE_AVX2`...) no longer apply. box3d is compiled with its own flags (Strata/vendor/CMakeLists.txt).

**Sources** are collected with `file(GLOB_RECURSE ... CONFIGURE_DEPENDS)`: re-run the configure step (`cmake --preset
<preset>`) after adding or removing source files, because the Visual Studio generator re-globs during the build but
compiles that build with the stale project, so new files would only appear in the next build.

**Compiler cache.** `-DSTRATA_COMPILER_CACHE=ON` compiles every C and C++ source, the vendor libraries' too, through
`ccache` or `sccache` (found on `PATH`, or named by `STRATA_COMPILER_CACHE_PROGRAM`), as CI does. It turns precompiled
headers off by default (the caches do not cache MSVC's precompiled header builds; `-DSTRATA_PRECOMPILED_HEADERS=ON` still
wins) and puts MSVC's debug information into the objects (`/Z7`), which the caches need. The Visual Studio generators
ignore compiler launchers, so the configure refuses them: on Windows, configure the `windows-ninja` preset (Ninja
Multi-Config with `cl`) from a developer environment (the Developer PowerShell, or `vcvars64.bat`), which brings `cl`,
the Windows SDK and Ninja.

**CI** (`.github/workflows/ci.yml`) runs on pushes to `main`, on pull requests and on pushes to branches named
`ci/<name>`: Windows (`windows-ninja` with sccache, MSVC), Linux (GCC 14 with ccache) and macOS (`macos-15`, Apple
Clang 17, with ccache; GitHub retired `macos-14` and its Apple Clang 15 in November 2026) build and test Release, and
Windows also Debug (`ctest -LE "gpu|perf" -j 4`, the only Debug build CI makes). Each job keeps its compiler cache in
the GitHub Actions cache (keyed per job and commit, restored from the newest of its branch or main, saved even when
tests fail; at most 250 MB for ccache and 1 GB for sccache per job).
Each ref keeps one entry per job: after the save, the job deletes its ref's older entries, so that main's set and the
active branches' stay below GitHub's 10 GB, beyond which GitHub evicts the least recently used (main's first). A
Dist build of every target on Windows uses the Visual Studio generator people build with, without a cache, and runs the
`package` tests, so that the Visual Studio generator's script builds stay tested. Every job that runs
`ctest -LE "gpu|perf"` (all but the Dist build) runs `StrataShaders.TargetHLSL` (every shader also compiles to HLSL) and
`StrataTools.LookDevOffline`, also without the editor; the Linux job validates the embedded shaders with `spirv-val`, and
the macOS job converts them to Metal and compiles them ([Shaders](#shaders), "The checks"). A failed shader step does
not skip the job's tests (they run whenever the build succeeded), and the macOS log names the converter's version, since
Homebrew's `molten-vk` is not pinned. Older compilers and other standard
libraries reject code that the local ones accept (Apple Clang 15's libc++ has no floating-point `std::from_chars`;
`size_t` and `uint64_t` are different types on macOS; GCC 14 warns where newer GCCs do not), so a branch that lands many
changes (a wave's integration) is pushed as `ci/<name>` and waits for green CI before it moves `main`
(`Tools/CompatLint.py` catches much of it before the push; it stands in for Apple Clang 15, the oldest the engine
supports, which CI no longer builds with). Compilers also miscompile: Apple Clang 17 (clang-1700.0.13.5, `-O2` and up,
arm64) takes a value chosen by `std::abs(x) > 0 ? x : 0` for one that is never negative and drops a later `std::abs`
of it, which made every gamepad axis held to its negative side read 0 in `InputActions` (CI run 42634304897). To pick
the largest of several values, compare them with each other, not with a running value that starts at 0.

### Precompiled headers

Every layer library builds its own precompiled header from `Strata/src/stpch.h` (vendor definitions differ between
layers, so one library cannot reuse another's), `StrataEditorCore` and `StrataEditorUI` from `StrataEditor/src/EditorPch.h`
(the UI adds `<imgui.h>`, which the core does not link), and `StrataTests` from `StrataTests/src/TestsPch.h` (its own
definitions rule out reusing the editor's; `TestMain.cpp`, which defines `DOCTEST_CONFIG_IMPLEMENT`, compiles without
it). CMake force-includes them (`strata_precompile_headers`, `CMake/StrataCompilerOptions.cmake`); in Debug they cut the
compile time of the editor's and the tests' objects by about 40%.

- They hold only the standard library, vendor headers (EnTT, nlohmann::json, glm, spdlog, doctest, Dear ImGui) and the
  Core basics (`Base.h`, `Log.h`, `Assert.h`, `Profiling.h`, `PlatformDetection.h`): never an engine, editor or test
  header that changes often, because every object of the target rebuilds when its precompiled header changes.
  `Architecture.PrecompiledHeaders` fails on any other include.
- Sources and headers still include what they use (a header self-contained: `Strata/Core/Assert.h` for `ST_CORE_ASSERT`,
  though the precompiled header holds it). The lint (`Tools/CompatLint.py`) compiles without precompiled headers,
  and so does a build configured with `-DSTRATA_PRECOMPILED_HEADERS=OFF`: a missing include that the precompiled header
  hides fails there.
- Headers stay light, because every file that includes a header parses what it includes (all of it without precompiled
  headers: the lint, and CI's builds with a compiler cache). An engine header that only declares JSON parameters and
  returns includes `<nlohmann/json_fwd.hpp>`; the files that read or build the values include `<nlohmann/json.hpp>`.
  Headers that need the complete type (JSON members, default arguments, inline code) are listed with the reason in
  `StrataTests/src/Architecture/HeaderWeightTests.cpp`, and `Architecture.HeaderWeight` fails on any other engine
  header including the complete one. A header that only declares JSON names no `std::span` of it, as a member or a
  return: Apple Clang 15's libc++ instantiates the span's iterator functions, which need the complete type, in every
  file that includes the header (`RendererQuality::OptionModel` broke CI's macOS build so). It holds a pointer, or
  returns a reference to the container, instead; `Architecture.HeaderWeight` checks the engine's and the editor's
  headers.
- A header that uses a type only by reference, pointer or owning pointer declares it instead of including its header, and
  holds values of it through `Scope<>` with the destructor in the `.cpp`: an edit of the declared header then rebuilds
  only its own users. `EditorContext.h`, included by about a hundred editor and test objects, does so for the command
  journal, the external editor, game exports, thumbnails and scene recovery (an edit of `SceneRecovery.h` rebuilds 8
  objects instead of 100), and `Architecture.HeaderWeight` keeps those includes out.

### Optional modules

`-DSTRATA_WITH_PHYSICS=OFF`, `-DSTRATA_WITH_AUDIO=OFF` and `-DSTRATA_WITH_ANIMATION=OFF` build the engine without a module,
for games that do not need it: its layer's library (the layer's `"Option"` in `Layers.json`) and its vendor library (box3d,
miniaudio) are not built, and nothing links them. The editor is a tool with every module: leaving one out needs
`-DSTRATA_BUILD_EDITOR=OFF`, or the configure fails saying so. Scripting is always built.

- **Code** reads the build's modules from `ST_WITH_PHYSICS`, `ST_WITH_AUDIO` and `ST_WITH_ANIMATION` (1 or 0), definitions
  every target that links the engine gets from `Strata_Core`: never from a header, so that no file reads one as 0 for want
  of an include. `#if ST_WITH_<MODULE>` appears only in the composition root (`Engine/BuiltinModules.cpp`, the module
  table), the asset pipeline (`AssetImporters.cpp`: the audio importer and animation controllers; `GltfImporter.cpp`:
  without animation, skins and animations are not imported and the import says so; `AssetDependencies.cpp`: controller
  clips), the runtime program's engine modules (`StrataRuntime`) and tests. Other modules reach an optional one only
  through scene and engine services, which are absent without it: they need no guard.
- **What a game without a module does:** scenes keep its components as unknown components and save them back unchanged;
  the other modules' soft constraints ignore its system; scripts calling into its services are told that "the scene
  plays without physics (the engine has no physics module)" (and so on) and get their calls' failure values.
- **Tests** of a module live in `StrataTests/src/<Module>/`, which a build without it leaves out with the files listed in
  `StrataTests/CMakeLists.txt` (`STRATA_TESTS_OF_<MODULE>`: files that test little else) and the feature test (its scene
  holds every component). Test cases elsewhere that need a module are guarded with `#if ST_WITH_<MODULE>`, those that need
  every system or component (their order, their count) with `ST_TESTS_HAVE_EVERY_MODULE` (a definition of `StrataTests`,
  never a header's, for the same reason); code outside `src/Editor` that calls the editor tests' helpers (TestMain's helper
  modes) with `ST_TESTS_HAVE_EDITOR`, since builds without the editor leave that folder out. In a full build, `ModuleRegistrationOptions::Exclude` registers the engine
  without some of its modules (the `--strata-test-helper=register-without` mode).
- **The window backend** is optional too: `-DSTRATA_WITH_GLFW=OFF` builds the engine without GLFW, with
  `Platform/NoWindow` in place of `Platform/GLFW` (`Window::Create` returns null, so its programs run headless only). It is
  a backend, not a module: no layer has an `Option` for it, code reads `ST_WITH_GLFW`, the tests of real windows are
  `STRATA_TESTS_OF_GLFW` (GLFW does not count toward `ST_TESTS_HAVE_EVERY_MODULE`: the feature test needs no window), and
  the editor needs it ([Platform seams](#platform-seams)).
- **CI** builds and tests a game configuration without audio, physics and the window backend ("Linux (no Audio, no Physics, no
  GLFW)": `ctest -LE "gpu|perf|package"`).

### macOS and MoltenVK

On macOS the renderer runs as everywhere else, through NVRHI and Vulkan; MoltenVK translates Vulkan to Metal. Measured
on an Apple M2 Max with MoltenVK 1.4.2 (Homebrew), where every test of the `gpu` label passes:

- **Missing features**, which renderer code must gate on the device's features, never on the OS: `drawIndirectCount`,
  `samplerFilterMinmax`, geometry shaders, mesh shaders, pipeline statistics queries, 64-bit buffer atomics and a
  dedicated transfer queue (uploads run on the graphics queue). GPU-driven rendering (wave 4) must work without the first
  two: indirect draws without a count from the GPU (culled draws get no instances), depth pyramids reduced without
  min/max samplers.
- **Tight limits**: 31 storage buffers per shader stage and 32 KiB of compute shared memory, and 16 samplers per stage.
  The scene set uses 13 storage buffers (the reflection probes' and the lights' shapes among them), 9 samplers and the
  scene-color copy, the rect lights' table, the local shadow atlas's depth ranges, the area shadow masks and the rect lights'
  back faces as more sampled images (SRV 19, 56, 58, 59, 60), the GPU culling's layout 23
  storage buffers (the local shadow views' among them): a new binding counts against these.
- **Bindless tables**: the descriptor set support query rejects any set beyond `maxPerSetDescriptors` (1,212), also
  update-after-bind sets within the update-after-bind limits (a million sampled images), and MoltenVK samples every slot
  of far larger tables. The table takes its size from those limits, at most `GraphicsDevice::c_MaxBindlessTextures`
  (32,768: `GraphicsDeviceInfo::MaxBindlessTextures`); on MoltenVK alone the validation layer's report of the rejected
  query is traced instead of counted, while other drivers' queries decide the size (`ChooseBindlessTableSize`,
  `ClassifyVulkanMessage`).
- **Warnings that do not apply**: MoltenVK reports the R32_UINT entity-ID target of every prepass pipeline as "Blending
  is enabled", although no pipeline blends it; `ClassifyVulkanMessage` traces the message.
- **Debug builds**: Apple's C++ library destroys a `std::vector<uint8_t>` byte by byte without optimization (about 3 ms
  per MB), so frees of large CPU copies take frames the time budgets then spread; tests that count frames or loads lift
  the time budgets when their counts must not follow the machine's speed.
- **Perf**: `Budgets.json` holds the Windows reference machine's measurements; on a Mac `-L perf` informs, it is not the
  gate (Docs/Roadmap.md, the open items, lists what waits for the reference machine).

### Windows subsystem

**Windows subsystem:** `StrataEditor` and `StrataRuntime` (and so every exported game) are GUI-subsystem programs on
Windows, so that no console window opens with them; `StrataCLI` and `StrataTests` are console programs. Their `main`
(`Engine/EntryPoint.h`) first asks the program what kind of run its command line is (`GetProgramRun`, next to
`CreateApplication` in `Engine/ApplicationLaunch.h`: `ProgramRun` in `Core/Platform.h`) and calls `Platform::ConnectStandardStreams` with it: pipes and
files their callers pass are kept, so tests and tools read their output and exit codes as before. A *Console* run
(output is the point: `--version`, `--help`, usage errors, headless and scripted runs: the editor's `--headless`,
`--no-gpu`, `--frames`, `--commands`, `--quit-after-commands` and `--window-size` (pictures for tools: `StrataCLI launch`
discards the output, so a dialog would wait for a person while the CLI waits for the session), the runtime's
`--headless`, `--frames`, `--seconds` and option mistakes) prints into the terminal that started it; an *Interactive*
run (a person's window) leaves that terminal alone, so its Ctrl+C or closing it does not end the program and the log
does not run into the shell's prompt. Then `Platform::InstallInterruptHandler` turns Ctrl+C, Ctrl+Break and the
console closing (Windows) or SIGINT and SIGTERM (POSIX) into an orderly quit through the main loop (`Platform::IsInterruptRequested`; exit code
`Application::c_InterruptedExitCode`, 130, unless the run had failed); a second request ends the process at once. An
exception that leaves a frame (engine code does not throw: third-party code, a driver's failure inside NVRHI) is caught by
the main loop, logged as critical ("Unhandled exception in the main loop") and ends the run in order with
`Application::c_UnhandledExceptionExitCode`, 1, unless the run had failed before (`Core.Application` checks it through a
helper process that ends as `Engine/EntryPoint.h` does). Fatal
startup failures go through `Application::ReportFatalError` (no window, no graphics device, no game to run, a game that cannot
start): logged, and for an Interactive run whose stderr nobody reads (`Platform::ShouldShowErrorDialogs`: started from
the desktop, from a terminal it left alone, or with its output sent to the null device) also shown in a native dialog
(`Platform::ShowErrorDialog`: MessageBoxW, osascript, zenity or kdialog) with the advice and the log file's path; tests
read its text from the file `STRATA_ERROR_DIALOG_FILE` names instead. PowerShell does not wait for windowed programs it
starts directly: pipe their output (`StrataEditor --commands script.json --quit-after-commands | Out-Host`) or use
`Start-Process -Wait` when the exit code matters (cmd.exe and bash wait). `EndToEnd.StandardStreams` (pipes, a terminal,
Ctrl+C, the dialogs' text) and `StrataEditor.Install` check this and the executables' PE subsystem.

### Packages

**Packages:** `cmake --install build/<preset> --config Dist --prefix <dir>` installs Strata the way a release archive
holds it (`CMake/StrataPackaging.cmake`): the executables side by side, `StrataInstall.json` (which makes the editor
build scripts with the installation's SDK and a toolchain it finds on the machine, see Scripting, "Building and loading
scripts"), `README.md` (from `Docs/Releases/PackageReadme.md`), `ThirdPartyNotices.md`, `Samples/` (the sample games: about 14 MB of a
compressed archive in wave 5, bounded by `Samples.Content`, see Samples), the script SDK in
`StrataScriptCore/` (with glm's headers in `ThirdParty/glm`), `Docs/Manual/` and the skills for making games in
`Skills/`. `cpack --config build/<preset>/CPackConfig.cmake -C Dist` packs it into
`build/<preset>/Packages/Strata-<version>-<windows-x64|linux-x64|macos-arm64>.<zip|tar.gz>` (Linux executables
stripped of their symbol tables, as Windows packages hold no PDBs; the release workflow annotates every package with its
size and largest files). A file that releases must
ship gets an install rule there and an entry in the layout `StrataEditor.Install` checks (Testing).

### Releases

**Releases** (`.github/workflows/release.yml`) are cut at the end of every wave (0.5.0 for wave 5, 0.6.0 for wave 6;
fixes get patch versions):

1. Bump `project(Strata VERSION)` in `CMakeLists.txt`; the About dialog, the launcher, `editor.status`, the runtime's log
   and `--version` report it (`StrataEditor --version` and `StrataRuntime --version`, which an exported game answers too,
   print `Strata Editor <version> (<commit>)` and `Strata Runtime <version> (<commit>)` and exit 0; the release workflow
   and `StrataEditor.Install` check both).
2. Write `Docs/Releases/<version>.md` for the people who download it (what Strata can do, requirements, known issues,
   reporting problems), link it from `Docs/README.md`, and bring `Docs/Releases/PackageReadme.md` up to date.
3. Run `ctest --preset <platform>-dist -LE "gpu|perf"` locally: CI tests Release, the release workflow tests the Dist
   build it ships, where asserts are compiled out and `ST_DIST` code paths differ (a test whose expectations differ in
   Dist, such as asserts compiled out or host calls not counted, says so with `#if defined(ST_DIST)`: CI tests Release,
   and only the release steps run the tests in Dist). Then push a tag `v<version>-rc1` for a dry run: the workflow
   builds Dist on CI's runners, runs the tests CI runs (`-LE "gpu|perf"`, with `StrataEditor.Install`) in Dist, packs
   the archives, unpacks each and runs its executables, and uploads them with SHA256 checksums as workflow artifacts
   without publishing. Download and try them.
4. Push the tag `v<version>`: the same, then `gh release create` publishes the archives, their checksums and
   `SHA256SUMS.txt` as "Strata <version>" with the notes. The workflow fails when the tag's version is not the project's
   or the notes are missing. Run by hand (workflow_dispatch) with a tag it does the same; without one it is a dry run of
   the branch.

## Testing

```sh
ctest --preset windows-debug -j 8       # all tests (Windows, Debug), eight at a time
ctest --preset linux-debug -LE gpu      # skip tests that need a GPU
ctest --preset windows-debug -L core -j 8   # the unit test shards only
ctest --preset windows-release -L perf  # perf tests against their budgets (Release and Dist only)
ctest --preset windows-release -L tools # the tools' tests (Python 3: the look-dev harness)
build/windows/bin/Debug/StrataTests.exe --test-suite=Core*   # run a subset directly (doctest filters)
```

### Unit tests

- Unit tests live in `StrataTests/src/<Module>/*Tests.cpp` and use [doctest](https://github.com/doctest/doctest).
  Name suites after the module (`TEST_SUITE("Scene.Serialization")`). `TestMain.cpp` registers the engine's modules
  with the asset pipeline (`Engine::RegisterBuiltinModules`) before the suites and the helper modes run; a test that
  needs its own component registers it in a child process (`--strata-test-helper=custom-component`,
  `Engine/ModuleRegistrationHelpers.cpp`). The editor's UI is tested headless with `ImGuiHarness` (suites `Editor.UI`,
  `Editor.UI.Hierarchy`, `Editor.UI.Inspector`, `Editor.UI.AssetInspector`, `Editor.UI.ContentBrowser`,
  `Editor.UI.Placement`, `Editor.UI.Scripts`, `Editor.UI.Activity`, `Editor.UI.Notifications`, `Editor.UI.Dialogs`,
  `Editor.UI.Names`, `Editor.UI.Text`, `Editor.Theme`, `Editor.UI.Source`; see Editor, "Editor UI rules"). Commands that
  defer (`scene.open`, `project.open` and `project.openSample` of a project with a start scene, `asset.import`, a
  `play.start` that builds) are run to completion with `Tests::RunCommandToCompletion` (`Editor/CommandTestUtils.h`),
  and a UI test that brings a tab forward (the Asset tab, the Inspector) waits until it shows before it clicks in it:
  ImGui draws a tab hidden in its first frame, where clicks are lost.

### Shards, sweeps and locks

- **Shards.** CTest runs the suites that have no CTest of their own (`GPU*`, `EndToEnd*`, `Package*`, `Perf.*`,
  `PerfGPU.*`, `FeatureTest`, `Editor.FeatureTest`, `Platform.DockIcon`) in shards, one CTest `StrataTests.Core.<Shard>` each (label `core`;
  `ctest -R StrataTests.Core` selects them all): Core, Asset, Scene, SceneTiming, AnimationGraph, Systems, Settling,
  LoaderFaults, Renderer, Network, Samples, EditorUI, EditorUIGeneral, EditorUISettings, EditorUIAssets, EditorUIPanels,
  EditorViews, EditorDaily, EditorGizmo, EditorKeymap, EditorShaping, EditorData, EditorMigration, EditorWorlds,
  EditorAnimation, EditorCommands and Editor (the editor's suites split by their Debug time, each about a minute at most;
  `Editor.UI`, `Editor.UI.ProjectSettings` and `Editor.ProjectMigration`, single suites, a little more). EditorGizmo
  holds `Editor.UI.Gizmo` (the transform gizmo driven through real input), EditorKeymap `Editor.Keymap` and
  `Editor.UI.Keymap` (the keymap and the keys and drags it binds, pressed in a Scene view) and EditorShaping
  `Editor.Shaping` and `Editor.UI.Shaping` (resizing from one side and the 3D cursor), which EditorUI and Editor leave
  out. Settling holds `Physics.Settling`, whose settle scenes alone take most of a minute in Debug. LoaderFaults holds
  `Scripting.LoaderFaults`, the tests that load modules crashing in their static initialization in the test process: on
  Linux the crash leaves the dynamic loader's lock held by the main thread, so any other thread that needs it later (a
  job thread's first `thread_local` with a destructor) would block for good; put such tests there (or in a child
  process), never beside tests that run jobs. (Library files cut short never reach the loader: on Linux
  `DynamicLibrary::Load` refuses a file whose loadable segments end past its end before `dlopen` would fault reading
  them.) `StrataTests/CoreShards.json` lists them with their doctest filters (`Suites`, `Exclude`; `*` and `?`,
  case-insensitive) and the suites of the own CTests (`OwnTests`); `StrataTests/CMakeLists.txt` makes the CTests from
  it. `Testing.Shards` fails, naming them, on suites that run in no shard or in two (it reads the binary's
  `--list-test-suites`), and on test cases outside any `TEST_SUITE`, which no shard's filter matches: **a new suite
  prefix gets a shard, and every test case a suite**. Filters for suites a build lacks are only reported (`World*` and
  `GameUI*` are there for wave 4's layers). Keep a shard under about a minute in Debug; split one that grows past it.
  Run everything side by side with `ctest ... -j 8`.
- **Sweeps.** Tests that try every byte offset or many random corruptions (packs, fonts, the scene caches) live in suites
  ending in `.Sweep` (`Asset.Pack.Sweep`, `Renderer.Font.Sweep`, `Scene.Transforms.Sweep`). In their shard they test a
  deterministic sample: `Tests::SelectSweepOffsets(size, mustInclude)` keeps every offset of the ranges given (headers and
  tables), the bytes within 8 of every multiple of the format's block size and 512 offsets of a fixed seed, and
  `Tests::SelectSweepIterations(sample, full)` a prefix of a random sequence. `StrataTests.Fuzz` (label `fuzz`, Release
  and Dist: every Release `ctest -LE perf`, CI's included) runs them with `STRATA_TEST_SWEEP=full`
  (`Tests::IsFullSweep`): every offset and every iteration, so the sample makes Debug faster and leaves nothing unchecked.
- **Locks.** Tests of the `package` label hold the `toolchain` resource lock (concurrent builds through one toolchain fail
  at random: MSBuild and mspdbsrv's C1090 and LNK errors); perf tests are `RUN_SERIAL`. Nothing else is shared between
  CTests: test processes make their files in temporary directories of their own, editors and games the CTests start use
  free ports and private session directories or build-tree directories that fixtures order, and the log files in the
  user's data directory are opened shared and read by no test.

### GPU tests

- Suites whose names start with `GPU` need a Vulkan device and are registered separately under the CTest label `gpu`.
  They share one device per process through `Tests::GPUContext` (never create devices in tests) and end with
  `CHECK(gpu.GetNewErrorCount() == 0)`, so validation errors fail the test. Run them under the Khronos validation layer
  locally by pointing `VK_ADD_LAYER_PATH` at its build (on macOS with Homebrew, at the manifest copy
  [Building](#building) describes). Rendering features are tested on pixels read back with `Renderer::ReadTexture`.
  Renderers cull and draw on the GPU by default (the GPU-driven path, [GPU-driven path](#gpu-driven-path)), whose counts
  arrive frames later: tests count what a frame drew with `Tests::GetDrawnCounts` (it waits for them), and tests of the
  CPU path's own batches, draw lists or options (`GetOpaqueBatches`, `BatchAcrossMaterials`) set
  `SceneRendererSpecification::GPUDriven` to `Off`.
  `GPU.Startup` needs a desktop rather than the device, like the label's other windowed tests: it starts the editor in a
  window with a Vulkan loader that finds no driver and reads what its error dialog says.
  `Platform.DockIcon` needs the window server too, and no device (no `GPUContext`): it has a CTest of its own on the Mac
  only, `StrataTests.DockIcon`, with the same label (CI, which skips `gpu`, never runs it), and reads the Dock icon back
  by drawing it.
- Exact-pixel tests render with `Tests::ExactSpecification()` (no texture streaming, no dither) and `AddNeutralPostProcess`
  ([Readback, the game renderer and tests](#readback-the-game-renderer-and-tests)); tests of whole-asset residency call
  `AssetManagerBase::SetPartialLoads(false)` ([Mip streaming](#mip-streaming)); tests of text with many distinct glyphs render
  until no glyph is pending ([Text and fonts](#text-and-fonts)).
- Global illumination's scenes (`Renderer/GIScenes.h`: the yard, its grass cards, the look-dev room and their strafes) and
  its voxel reference (`ReferenceVoxels`, `TriangleBoxOverlap`: the voxelizer's test on the CPU);
  `GPU.SceneRenderer.IndirectFlicker` measures today's indirect light on them with the flicker meter below.
- Flicker in motion has one meter (`Renderer/FlickerMetrics.h`, suite `Renderer.FlickerMetrics`): a sequence's frames
  are read back with their prepass depth and normals (`ReadFlickerFrame` the HDR target of a renderer with `HDROutput`,
  `ReadDisplayFlickerFrame` the 8-bit output decoded from sRGB, as the person sees it after FXAA or TAA), and
  `MeasureFlicker` reprojects every pixel of the newest of three frames by depth into the two before it. Where all four
  texels of both earlier frames show the same surface (depth within 1% plus 1 cm, normals within 0.98), its second
  difference `d = (c - 2b + a) / max(mean, 1e-3)` is measured: a steady drift (the view's real change) scores zero, a value
  that alternates its amplitude. `Mean` and `P99` are of `|d|` per pixel, `Blocks` and `BlocksP99` of `|mean d|` per 32x32
  block that has more than half of its pixels measured, all fractions (reports multiply by 100). `FlickerSequence` keeps
  three frames and averages the triples from `firstFrame` on. A test measures one surface by setting `ViewDepth` to 0
  elsewhere (`MaskFlickerFrame`). Blocks catch regions that pump; a screen-locked pattern sliding under moving content
  averages out within a block, so the per-pixel `Mean` is what shows a crawl.

### Perf tests

- **Perf tests** (the perf lab, `StrataTests/src/Perf/PerfUtils.h`): suites named `Perf.*` (CPU) and `PerfGPU.*`
  run as the CTests `StrataTests.Perf` and `StrataTests.PerfGPU` (label `perf`; PerfGPU also `gpu`) in Release and
  Dist only, one at a time: `ctest --preset windows-release -L perf`; `PerfGPU.Samples` measures the sample games that
  the sample tests export, so it runs in `StrataTests.PerfGPU.Samples`, after them. No other CTest runs them; the lab's
  own logic is tested by the suite `PerfLab` in the shard `StrataTests.Core.Core`. A perf test measures metrics in a
  measurement function
  (`Perf::Measure(name, warmup, iterations, function)` times each call and returns the median, 95th percentile, minimum
  and maximum in milliseconds; `Platform::GetProcessMemory` reports private bytes and the working set with their peaks)
  and checks them with `Perf::CheckBudgetConfirmed("<Suite>.<Metric>", measure)`, or with
  `Perf::CheckBudgetsConfirmed({keys}, measure)` for metrics one measurement produces together (`measure` returns
  `Perf::MetricValues`). **Failures are confirmed:** a metric over its budget is measured again, by running `measure`
  afresh (its own warm-up, its counters relative to its own start), up to `Perf::c_ConfirmationAttempts` (3) attempts
  in all, and fails only when every attempt is over budget; a metric within its budget once is decided, because noise
  only adds to a measurement (the machine's other work, memory the driver keeps). Every attempt is printed, and the
  check records each metric in `build/<preset>/PerfResults/<config>.json`: one entry per metric with its value (the
  passing attempt's, else the smallest), unit, budget (`"Provisional": true` instead for a provisional metric), target
  and the values of all its attempts, and nothing else run-specific, so two runs compare with a diff (CTest clears the
  file first); acceptance limits of workstreams are
  budgets too (the budget is the limit when it lies below 1.5 times the measurement). **Statistics:** check
  medians of enough samples (a measurement the machine slowed down that much is what confirmation is for), maxima only
  for metrics that are maxima by nature (peak memory, the worst frame of a sweep), and give the reason for each metric's
  statistic in a comment. Budgets live in `StrataTests/Perf/Budgets.json`, whose `_comment` describes the format; a
  metric without an entry fails its test before anything is measured, and **limits live there, never in a test's code**.
  An entry holds the value `Measured` on the reference machine (i7-13700K, RTX 5090, Windows 11, Release, a quiet
  machine), a `Budget` of at most 1.5 times that (the parser enforces it) and optionally a `Target`: a roadmap goal
  below the budget that the metric does not reach on every run, printed with every check (the budget is the gate; the
  parser rejects a target the budget already enforces). A metric the reference machine has not measured yet (while it
  is away, Docs/Roadmap.md lists them) gets a provisional entry, `{ "Unit": ..., "Provisional": true }` with an optional
  `Target`: its checks measure it once, print and record it, and never fail, until the reference machine measures it
  and the entry gets its `Measured` and `Budget`; numbers of other machines never go into an entry. **Budgets only go
  down:** a change that makes a metric cheaper
  lowers its entry in the same commit, a metric over budget is a regression to fix rather than a budget to raise, and
  commits that add or lower budgets state the measured values. Lower must be better (time per item, not items per
  second). **A budget goes up** for a change of the machine, shown on it: the metric's suite measured alone (under
  `Tools/PerfLock.py`) on the current build, then interleaved with the Release build of the commit that set the budget
  (`git log -S"<metric>" -- StrataTests/Perf/Budgets.json`), three pairs. That build as far over its own budget (the
  median ratio within 1.10) is a machine change: `Tools/PerfStability.py --propose-budgets <file> --rebaseline
  <metric>="<the commit, both medians>"` re-baselines it (`Measured` the new median, `Budget` 1.5 times it) and the
  roadmap's open items list it. That build within its budget is a regression between the two commits: fixed, or the
  budget stays, the test keeps failing and the roadmap's open items name it as a blocker of the next release. The only
  other way is the owner's: a cost the owner accepted by name is re-baselined once the same way, with the ruling as its
  reason and its old `Measured` kept as its `Target` (`Perf.Physics.Create10kBodies`, slower since wave 5 moved to box3d
  at the owner's request: "I don't think physics object creation performance is a big deal", 2026-10-27).
  Metrics of the physics library alone (`*.LibraryOnly`, `Perf.Physics.Grow65k.GrowthMs`: box3d called directly, as
  `Physics.Box3D` does, for the work of `Create10kBodies`, `Create100kStaticBodies`, the `Grow65kMaxFrame` frame and the
  25,000 removals of `Perf.World.CellUnloadMaxFrame`) split those metrics into box3d's share and Strata's; the roadmap's
  open items keep the split. Each times what its metric's frame makes box3d do, in the same state: `CellUnload.LibraryOnly`
  disables the bodies in a fresh world that stepped once, as the request's frame finds its world (box3d's first disable in
  a world costs about twice a later one, while its set of disabled bodies grows; its message gives both).
  `Perf.Physics.Sleeping70k.StepRatio` is the median step of 1,000 falling boxes beside 70,000 sleeping ones over that of the 1,000 alone (its message gives both steps' parts), and `Perf.Physics.BallPit2k.SettleCpuMs`
  and `Boxes10k.SettleCpuMs` the summed wall time of a settle scene's steps over its first 10 seconds
  (`Tests::MeasureSettling`, box3d's counters read every step): they reward sleeping sooner as well as cheaper steps.
  `--propose-budgets` (with `--results <runs>`) applies the rules to kept runs (at least three valid ones: the canary
  within 1.10 of its reference, the machine at most 30% busy) and writes the proposed `Budgets.json`: provisional entries
  get `Measured` (the median) and `Budget` (1.5 times it, or their `Target` when every run met it), cheaper ones (below
  0.9 of `Measured`) are lowered, dearer ones within budget get their new `Measured`, counts their value; unstable ones
  (a spread above 25%) and those over budget stay as they are. `--baseline <files>` compares two builds' results per
  metric (medians and their ratio; `--max-ratio` flags rises above it, within `--slack` ms below `--slack-below` ms).
  **Between builds** the CPU medians of frames under a millisecond move by several percent with where the code lands
  alone: step 0's tip built twice, its engine code 48 bytes apart (a function of `__nop()`s before `main` in
  `TestMain.cpp`), measured `PerfGPU.Renderer`'s CPU metrics at 0.93 to 1.07 of each other (geometric mean 1.000). A
  CPU ratio above an A/B's rule is a regression when it holds against such a moved build of the same sources too and
  the metrics that share the changed path rise with it; GPU times move by a fraction of that. **Stability:**
  `Tools/PerfStability.py --runs 5` runs `-L perf` five times and reports per metric the
  minimum, median and maximum, the pass rate and how often it needed confirmation, and per run how busy the machine
  was, the attempts of every confirmed metric and the canary `Perf.Harness.Sort200k` against its reference. **Load or
  regression:** a check's attempts follow each other within about a minute, so other work that lasts longer (a build)
  can fail one metric as well as many, and a failure in a run on a busy machine says nothing about the code: run the
  failing suite again on a quiet machine, where a regression stays over its budget in every attempt. The canary is a
  single-threaded workload: it shows a throttled or oversubscribed machine, and load on many cores usually leaves it
  unchanged. On the reference machine's hybrid processor the scheduler's placement of a process's main thread lasts and
  shows in its measurements: an efficiency core makes an editor frame 1.3 to 1.9 times as long, the other hardware
  thread of a core the graphics driver's busy thread runs on about 1.12 times. Applications and the test runner opt out
  of Windows' execution-speed throttling (`Platform::DisableExecutionSpeedThrottling`), which otherwise moves processes
  whose windows are in the background or covered to the efficiency cores. `--wait-quiet <percent>` starts each run
  only once the machine is that quiet (machines shared with other work; the perf tests alone keep the reference machine
  about 20% busy), and
  `--results <files>` reports on kept results files. Run it on the reference machine before merging changes to budgets
  or perf tests. GPU perf suites get the shared device
  without validation layers (the CTest sets `STRATA_TEST_GPU_VALIDATION=0`; `PerfGPU.Harness` fails without it)
  and submit through `GPUContext::ExecuteAndWait`, which recycles the command buffer like the engine does every frame
  (a plain `executeCommandList` + `waitForIdle` makes every later `open()` create a command pool). Complexity claims
  belong in ordinary unit tests with deterministic counters, which run everywhere. CI's hosted runners skip the label
  `perf` because budgets hold for the reference machine only: run `-L perf` there before merging a change that can
  affect performance. Scale tests build their scenes with `Perf/SceneGenerators.h` (flat roots, a nested tree with ten
  children per entity, entities running the API test module's trivial script, grids of cubes and of point lights)
  under `Perf::ScopedApplicationJobSystem` (the job system as applications start it): `Perf.Scene` (transform updates and
  idle frames up to a million entities; copying a million-entity scene for play; instantiating a 10- and a 1,000-entity
  prefab, and 1,000 instances of a 10-entity prefab in one `InstantiateMany` call), `Perf.Runtime` (a headless
  `GameRuntime` switching to a scene of 100,000 entities and away from it again: the longest frame, a maximum by nature),
  `Perf.Scripting` (100,000 and 300,000 trivial scripts, frames that spawn and
  destroy entities, scripts destroying 10,000 of 100,000 sibling roots in one frame), `Perf.Physics` (box stacks of
  `CreateBoxStacks`: the first frames of 30,000 boxes with time dilation, 70,000 boxes that all get a body, the busy
  frames of 70,000 and 10,000 boxes and of 30,000 boxes whose floor contacts are tracked, each with `ActiveFrame`,
  `LastStepTime`, Strata's part of a step (`StrataStepTime`) and that part against box3d's own step (`StrataToLibraryStep`,
  a `ratio`); creating 10,000 bodies in one frame and 100,000 static bodies in one update; the longest frame while 65,536
  bodies are created in a world reserved for them (`Grow65kMaxFrame`); the memory a world at the largest capacities and
  at the most bodies reserves; a fixed step of 1,000 character controllers walking over steps), `Perf.TextureCook` (a cold
  import of the stress project, the stored sizes of its largest
  2048x2048 texture, its 4096x4096 texture and all of them, its pack's size, the BC7 encoder's time per block on one
  thread), `Perf.Animation` (`Perf/AnimationPerfTests.cpp`: a frame of 1,000 animators of 60 joints, each cross-fading
  two clips, and a frame of 10,000 `WhenVisible` animators no renderer sees, both with the job system as applications
  start it), `PerfGPU.Renderer` (`SceneRenderer::Render` alone on 100,000 and 300,000 cubes and on 10,000 cubes with
  unique materials, with the opaque draw calls those take, and on 1,000 skinned characters of about 5,000 vertices posed
  anew every frame, in `Perf/AnimationPerfTests.cpp`; an idle frame, the asset manager's update and the renderer's, of
  3,000 streamed textures in view) and, in `src/Editor/`, `Perf.Editor` (entity commands among 100,000
  roots, and what the activity journal adds to a command among 100,000
  roots; the hierarchy's rows of 100,000 roots, idle and rebuilt; the Hierarchy panel's share of an editor frame with
  100,000 roots, open against closed; what 100,000 selected entities add to a frame; the longest editor frame while a
  4096x4096 texture re-imports uncompressed and then block-compressed again; `asset.findReferences` among 10,000
  assets; the frames while the recovery journal of edits of a 100,000-entity scene is written and the I/O threads' time
  per write, and the capture of a
  recovery snapshot; the longest frame while `scene.open` opens a scene of 10,000 up-to-date prefab instances, whose
  swap checks each against its prefab), `PerfGPU.Editor`, which runs the real
  `StrataEditor` maximized on generated 100,000- and 1,000,000-entity scenes and checks the median CPU frame time its
  `editor.wait` steps report, and maxima by nature: the longest frame while `scene.open` loads the 100,000 and the
  1,000,000 entities, while it opens the 100,000 again over the million and while it opens 100,000 cubes over those, whose
  render proxies their load builds before the swap (`frameTimes.maxMs` of its result), the frame
  that starts playing the million (`editor.perf`'s frame maximum) and the editor's working set once they are open
  (`editor.status`' `memory.workingSetMB`) (when the editor fails, the test describes the scene files on disk with
  `Tests::DescribeJsonFile`, which tells a damaged file from a failed read or parse), exports the stress project (the
  median and the longest frame meanwhile, and
  the export's time) and times the editor's frames on the shared device while that texture re-imports, uploads and is
  drawn (and, with 10,000 cubes drawn too, whose draws are extracted in parallel, while it is compressed), while
  `asset.import` brings in a 4096x4096 texture from outside the project (the copy on an I/O job, the import in the
  background, the upload; the longest frame) and while the
  thumbnails of a stress project's textures, materials, model and mesh are made, and the editor frames of `PerfGPU.Renderer` (cube grids of 100,000, also in the streaming view and with all of them selected,
  and of 300,000, a narrow view of 50,000, 10,000 point lights, 10,000 unique materials); `PerfGPU.Pack` compares pack
  versions 2 and 1 of the stress project (the size with its textures uncompressed, opening, streaming all of the world's
  bytes as it ships, whole textures without mip streaming; the acceptance limits, 0.8 of version 1's size and 110% of
  its time, are the budgets of `ratio` metrics, so they are checked like any budget). Time calls that take nanoseconds
  in batches (the clock's resolution is about 0.1 microseconds). World-scale gates build on `Perf/WorldFixture.h`, the
  scale audit's generators made deterministic (fixed handles and entity IDs, the same bytes on every run and thread
  count; add to its API, never change it, as other streams' gates use it): `WriteWorldProject` writes realistic worlds
  (a camera at walking height near the centre, a sun, a procedural sky, a ground plane, and cubes 4 units apart in
  districts of 2,500, each with one of the project's materials and every 10th a static body; `c_World250k` and
  `c_World1M` are the audit's 250,104 and 1,000,404 entities) compact, as tools write them, an entity at a time on the
  job system, and `BuildWorldScene` builds the same world in a scene in memory (a test checks that saving it compact
  gives the file's bytes); `WriteManyAssetsProject` writes tens of thousands of materials in folders of 1,000 with a
  scene that uses each once (optionally without `.meta` files); `WriteTextureFolder` and `WriteSmallTextureFolder` write
  folders of noisy PNGs to import; `WriteWorldGame` (in builds with the editor, `src/Editor/WorldGameExport.cpp`)
  exports a world project through `GameExport` without a GPU. `StrataTests --strata-test-helper=write-world-project
  <new directory> <name>:<cubes>[:colliders]...`, `write-many-assets-project <new directory> <materials>` and
  `write-texture-folder <new directory> <count> <size>` write them for manual runs and screenshots (`PerfLab.WorldFixture`
  tests the fixtures).
  A process's peak memory includes everything it did before, so a test that measures peak memory
  runs the measured work in a helper process (`--strata-test-helper=<mode>`, see `TestMain.cpp`): `PerfGPU.Streaming`
  runs its camera sweeps over the stress project (`src/Perf/StressProject.h`, also usable by other suites;
  `StrataTests --strata-test-helper=write-stress-project <new directory>` writes it to open in the editor, and
  `--strata-test-helper=write-stress-game <new directory>` imports it and writes its pack and the manifests the test runs,
  `Stress.stgame` and `StressTopDown.stgame`, to run the exported game by hand) that way:
  one that evicts within a small texture budget and one at 1920x1080 with every texture resident, both with whole
  textures (`StreamingSweepSettings::TextureStreaming` false), and mip streaming's, one sweep per attempt
  each. Every evicting sweep must stream correctly (no failed load or device error, every camera stop
  settles, the textures stay within the residency budget give or take the largest); its budgets are maxima of the
  sweep: peak private memory (the graphics driver keeps commit charge of freed device memory for a while, which counts
  in private bytes on Windows, so identical sweeps peak up to about 150 MB apart), resident texture memory, the longest
  frame finalization (a regression may show in one frame, which a percentile would hide) and the most frames a stop
  takes to settle. Every all-resident sweep must bring every texture in, evict none and fail no load; its budgets are its
  peak private memory (650 MB, texture cooking's limit) and its longest frame finalization. Mip streaming's sweep flies 3
  units above the textured ground of the stress project's `Flight` scene (`WriteStressFlightScene`: its terrain tiled
  with a texture, whose finest level the ground under the camera needs) over six districts at 1920x1080 for 600 frames,
  with mip streaming and a 96 MB texture budget, with mip streaming within 8 MB (a budget its needs exceed), and with
  whole textures within 96 MB (the baseline), one of each per attempt: all must stream correctly, streaming must raise and
  drop levels; within 96 MB it must reach level 0 of the ground's texture, hold less than whole textures and match the
  baseline's last frame by 40 dB PSNR or more over the frame and over its bottom third (checks, not budgets); within 8 MB
  it must drop levels for the budget (`LevelsDroppedForBudget`) and stay within it. Its budgets (`PerfGPU.Streaming.Mips.*`,
  maxima by nature, of both streaming runs) are the peak private memory (550 MB, mip streaming's limit), the most bytes
  and upload-step milliseconds of a frame (24 MB, 2 ms) and the longest frame (CPU time of the manager's update and the
  rendering, the first frame left out) to the baseline's (a `ratio`: budgets are not negative, and the runs' longest
  frames are about as long). It then runs the exported
  stress game in `StrataRuntime` (`STRATA_TEST_RUNTIME_PATH`, else next to the test executable) with `--perf-log` and
  `--resolution 1920x1080` (1920x1080 pixels whatever the display's scale; every run checks its swapchain), one run per
  attempt: every log has a row per frame, and the budget judges the slowest frame's `Assets.Finalize` stage; then the game
  with its own budgets from the world's overview camera (which shows about two thirds of the textures; the world's load
  brings in all of them, at their mip tails, which fit its budgets), whose last `PeakPrivateMB` is
  `RuntimePeakPrivateMemory`; then the whole world in view, `RuntimePeakPrivateMemoryAllInView` (budget 550 MB, mip
  streaming's limit): the game started in the stress project's `TopDown` scene
  (`WriteStressTopDownScene`: the world with its camera looking down on all of it), 300 frames with its own budgets,
  every texture at the level its view needs at the end (`MipsBelowWanted` 0), none evicted or loading.
  `Perf.Jobs` (`Perf/JobsPerfTests.cpp`, empty jobs under the application's job system) measures the job system's own
  costs, each a median in microseconds: `SubmitWait` (one `Submit` and `Wait` from the main thread, in batches of 1,000),
  `SubmitMany` (per job of 100,000 submitted, then `WaitAll`), `ParallelForOverhead` (per `ParallelFor` over workers x 64
  items in batches of one) and `WakeLatency` (from `Submit` to the job's first instruction after 50 ms without work, the
  workers parked; the test watches for the start instead of waiting, which would run the job itself): the numbers a
  JobSystem v2 is decided on.
  `Perf.FrameProfiler` measures the frame profiler's cost per frame and `Perf.EditorPanels` (in `src/Editor/`) the
  Streaming panel with 10,000 assets (with the job threads, which build its table), the Content Browser with 10,001 assets
  in a folder (and, in `PerfGPU.Editor`, with the thumbnails of the tiles in view shown) and the Performance panel with a
  full ring of frames, each drawn in the UI harness: the 95th percentile frame, and for the Streaming panel the frames that
  refresh its table, so a periodic hitch cannot hide in an average. Script dispatch prefetches instances ahead because
  the hardware prefetchers follow heap blocks only when they recognize the pattern by the reading instruction's address:
  a perf difference between builds of identical sources points at such a layout effect; compare the builds' profiles
  before blaming noise.
- Perf tests measure Medium, 0.6.0's costs, unless their metric names a preset (`...High4K`):
  `SceneRendererSpecification`'s default is Medium, the projects the editor's perf tests write store `Renderer.Quality`
  Medium, and the exported games they start run with `--quality medium` ("Quality settings").

### Look-dev harness

- `Tools/LookDev.py` (standard library only: `python -I Tools/LookDev.py ...`) shows what a change does to images: it
  captures fixed shots with a build's editor and compares two sets of them. Every image change is shown with it
  (before and after, the GPU stage times beside them), and the owner's before/after sheet of a wave is its comparison.
  - `capture --build <bin dir>` copies the three 3D samples (never opening them in place) and makes two projects in a
    work directory: `Basic3D`, a new project of the `basic3d` template, and `LookDev`, built by the command script
    `Tools/LookDev/LookDevScene.json` from the `empty` template (a room with a window and a shadowed lamp, a white-furnace
    row of spheres over roughness and metalness in `Scenes/Furnace.stscene`, a dark floor of roughness 0.02, 0.1 and 0.3
    under screen-space reflections in `Scenes/Mirror.stscene` (`lookdev.mirror`), poles, a fence and a 5 cm plate as thin
    casters, an alpha-masked leaf card whose texture the tool draws, the physical sky; every look property at its
    component's default, so each build shows what new content gets). A headless editor per project
    (`StrataCLI launch`, a private `STRATA_SESSION_DIR` of the work directory) captures every shot of
    `Tools/LookDev/Shots.json` (the scenes' cameras, the editor's opening views, the audits' close-ups) at each size
    (`--sizes`, default 3840x2160 and 1920x1080), anti-aliasing mode (`--aa`: TAA, FXAA and none, set on the scenes'
    Post Process components without saving) and repeat (`--repeat`, default 5), at the project's Graphics Quality or
    `--quality <preset>` (refused with a build whose `viewport.capture` has no `quality`), and with `--debug-view <view>`
    the stills show that debug view, any of `viewport.capture`'s (each repeat's stats keep the result's `debugView`, with
    the shadows and lighting views' statistics). `--live` adds the live shots:
    windowed editors play the scene and read back what the Game view presented (`viewport.capture {live}`), to judge
    motion. `--work <dir>` keeps the copies and their imported assets for the next run (`--fresh-work` makes them
    again); `run.json` reports the time each project took to make and open apart from the captures.
  - The `Showcase` project ([The showcase](#the-showcase)) holds the `showcase.*` shots: the six shots and the rock macro
    at their times of day (their `Setup` is `GenerateShowcaseTerrain.py setup --format lookdev`), debug views, shot 3
    without the yard's probe, shot 6 at one manual exposure with and without `Fire` (`.held`, `.nofire`: automatic
    exposure would meter the fire's own light and hide what it adds), the measurement views of the hut's darkness, and
    twelve live shots of shots 2, 3, 4 and 6 in TAA, FXAA and off (`showcase.live.*`: the tour started at the shot,
    exposure adapting at once, four frames 600 steps in). `GenerateShowcaseTerrain.py checkshots --capture <output>`
    checks a capture: shot 2's highlight on the letterboard within 40 px of the computed mirror point, shot 3's streak
    within 30 px, the yard's probe changing the shell beside the streak by 8 codes, the fire making the fuel tank's end
    that faces it 2 codes brighter; with `--live`, the highlights' shimmer: the second differences of 32 px block means of the
    encoded luma over the four frames, mean at most 1% and 99th percentile at most 3% (a steady dolly cancels out).
  - Outputs (`--output`, default `<temp>/StrataLookDev/<date>-<label>`, never inside the tracked tree: build trees and
    `.worktrees` are allowed): `shots/<shot>-<W>x<H>-<aa>.png` (the first repeat), `crops/` (each shot's regions of
    interest enlarged 4 times), `stats/` (every repeat's `renderStats` with `gpuMs` and the repeats' differing pixels from
    the first, 0 on a deterministic driver), `stages.csv` (per picture the median GPU busy time and stage times, triangles,
    draws, shadow draws, cached cascades and, where the build reports them, the quality preset and shadow map size),
    `index.html` and `run.json` (the build's version line, the editor's GPU, every shot's outcome). Exit code 1 when a
    shot failed.
  - `compare <before> <after> --output <dir> [--signed-gain <gain>]`: per picture the two sets share, the differing
    pixels, the largest and the mean channel difference, a difference image (eight times the difference) and a signed
    one in `signed/` (the mean of the three channels' after minus before times the gain, default 32, 0 writes none: red
    where the after picture is brighter, blue where it is darker), the crops side by side, and per picture the ratio of
    the GPU times; `compare.json` and `index.html`, which shows the two images side by side. `compare.json`'s `summary`
    and one printed line per anti-aliasing mode give the pictures, how many differ, the median of differing pixels over
    all of them, the median largest difference over the differing ones, the largest difference and the largest mean. A
    region of one sign that follows geometry, a light's footprint, a shadow's edge or a material is a change of the
    image, not rounding: look at the signed images of every differing picture. It reports differences without failing;
    exit code 1 only when one side has a picture the other lacks.
  - A shot's `Setup` runs editor commands on its scene before the captures; a step's `entityName` names the entity, and
    `repoFile` (a path in the repository) gives `asset.import` the file to copy in (`tp.lut` imports the feature project's
    `Warm.cube`).
  - A shot with `DebugView` captures that debug view of `viewport.capture` (the lighting views' statistics land in its
    `stats/`); builds without it refuse the shot.
  - The look-dev project's `Scenes/Yard.stscene` and `Scenes/Grass.stscene` mirror the GI scenes of the tests
    (`StrataTests/src/Renderer/GIScenes.cpp`: a yard with a hut, a fence, boulders and lanterns, the grass cards in front of
    the fence; change both), and `Scenes/SunRoom.stscene` and `Scenes/SealedRoom.stscene` the sun room of the
    `GlobalIlluminationRoom` cases (`BuildSunRoom`: the room's shell on its ground, the sun at (-40, 30), no sky; the sealed
    one fills the window; change both), shot as `lookdev.sunroom*` and `lookdev.sealedroom.view.gi` (the sun at three places,
    the red floor, the patch behind the camera). The script's macro step `lookdev.grassCards {count, seed, min, max, material}` stands for the
    `entity.create` steps of that many cards (the tool draws their texture, as `GIScenes.cpp` does). `ratio <capture>
    --numerator <stage> --denominator <stage>` gives per picture the ratio of two GPU stages in the same frames (medians over
    the repeats, `ratio.csv`): costs read beside other agents' work are ratios.
  - A shot's `Metrics` (`[{"Name", "Kind", "Rect"}]`, normalized rectangles) are computed on its first repeat's PNG as
    stored (8-bit, sRGB-encoded) into its `stats/` (`metrics`) and `metrics.csv` (shot, size, aa, name, kind, values), and
    `compare` reports both sides' values and their differences (`compare.json`'s `metrics`, the page). `Noise`: with `Y`
    the encoded Rec. 709 luma in [0, 1] and `M` its mean over the 9x9 window, over the pixels whose window lies inside the
    rectangle, `noise` is 100 times the RMS of `Y - M`, and `pattern3` and `pattern4` are 100 times the RMS over the k x k
    phases `(x mod k, y mod k)` of the image of the residual's mean on each phase (content averages out over phases, a
    pattern locked to the screen does not: `pattern4` measures a 4x4 march's screen door). `Bands`: every fourth column,
    the largest change of a channel between adjacent rows in codes (`maxStep`) and how many exceed 3 (`stepsOver3`). The
    same noise in C++ for GPU tests is `Tests::MeasureNoise` (`Renderer/ReflectionMetrics.h`): change both.
  - `Scenes/Specular.stscene` is the specular lab of the reflections' audit: a rough metal sheet (roughness 0.18) beside a
    white box, a polished panel, a smooth and a rough metal tank, a roughness ladder and four IOR spheres, a wet plane (a
    dark dielectric of roughness 0.06), six thin posts, four crates, three colored walls, two lanterns and a box-projected
    probe (baked, then inactive: shots activate it), under the Clear preset's sun at 30 degrees. Its shots
    (`lookdev.sheet`, `.sheet.angle`, `.wet`, `.wet.sunward`, `.tank`) measure the reflections' noise and pattern, and
    `lookdev.patch` (golden hour, `Probe Patch` at the yard probe's place without box projection) shows what the probe fills
    in. That probe is saved inactive and unbaked and only that shot bakes it: a bake moves its probe's previous capture to the
    trash, which would leave the saved scene's yard probe naming a trashed capture for every later shot (projects in a
    `--work` directory are reused: `--fresh-work` after changing `LookDevScene.json`);
    `lookdev.overcast` (the Overcast preset's 10-degree sun on the ladder and the IOR spheres), `lookdev.lantern.wet` and
    `.lantern.sheet` (at dusk, the sun 3 degrees below the horizon: the lanterns' glints on the wet plane and the sheet) and
    their `.sized` forms (both lanterns' `SourceRadius` 0.06, the bulbs' radius, set by a `Setup` step so the scene still
    builds with older editors) judge highlights; `Tests::SpecularLab` builds the same lab (its lanterns inactive until a test
    turns them on) for the strafe tests (`GPU.SceneRenderer.SSR`): change both. A highlight slides over its surface as the
    camera moves, so the flicker meter (which follows world points) counts its passing; "Sized highlights shimmer no more
    than points..." bounds shimmer itself, the pumping of the glint's summed light from frame to frame (`GetLightPumping`).
    `lookdev.polished` (the polished panel head on, the yard probe active) shows the probe's resolution: its `center` crop's
    gradient energy (the mean squared luminance step between neighbors, in codes) is 4.55 at High (256) against 2.62 with
    a Custom quality that differs from High only in `ReflectionProbeResolution` 128 (1.74 times; 4K, no AA).
  - Shots and look-dev content are appended, never changed, so that captures of every build keep comparing. GPU times
    are kept only from runs alone on the machine, under `python Tools/PerfLock.py --label lookdev-<label> --limit 90 -- ...`
    (a full run takes longer than the lock's default limit); the pictures are read and cropped on every core after the
    editors quit.
  - `StrataTools.LookDev` (labels `gpu` and `tools`) runs `selftest` with the build's editor: the look-dev project from its
    command script, one shot at 320x180 with FXAA twice, every output checked (sizes, crops, stats with no pending asset,
    no difference between the repeats, the page, `compare` of the set with itself), and the offline checks: the PNG
    reader and writer round trip, the signed difference, the per-mode summary and the metrics on two synthetic images (a
    4x4 ordered pattern, a ramp with one step). `selftest` without `--build` runs only
    the offline checks, which `StrataTools.LookDevOffline` (label `tools`, no GPU, no editor) runs on every CI job that
    runs `ctest -LE "gpu|perf"` (all but the Dist build). Both need Python
    3.10 or later found at configure time; without it the tests fail saying so.
  - Baselines: Strata 0.6.0's set (bc6ee123's Release build, every shot, both sizes, all modes, 5 repeats) lies in
    `.worktrees/wave7-plan/lookdev/0.6.0/` on the reference machine, outside the repository, with wave 7's step 0 beside it.
    Strata 0.7.0's set (76f28a21's Release build, every shot, both sizes, all modes, 5 repeats, live) lies in
    `.worktrees/wave8-plan/lookdev/0.7.0/`, its Medium stills in `0.7.0-medium/`; `.worktrees/wave8-base` keeps that build
    for interleaved A/Bs ("Perf tests").

### End-to-end tests

- Suites whose names start with `EndToEnd` start the built `StrataEditor`, `StrataCLI` and `StrataRuntime` (paths in
  `STRATA_TEST_EDITOR_PATH`/`STRATA_TEST_CLI_PATH`/`STRATA_TEST_RUNTIME_PATH`, else next to the test executable) and run
  as the CTest `StrataEditor.Automation`, not in a Core shard. They need no GPU (`--no-gpu`), use private session
  directories, free ports and timeouts, and terminate the processes they started when they fail.

### Test rules and helper processes

- Tests depend on no program outside the build, with two exceptions: the package tests (label `package`) need CMake and
  the compiler, and the `StrataTools.*` tests (label `tools`) Python 3 to run the repository's tools.
- Tests hold on any machine CI runs them on, the slowest included (its macOS runners have 3 hardware threads): waits go
  by the clock (`Tests::WaitUntil`) or by a condition, never by a count of frames or updates; tests size their own job
  pools (`Tests::ScopedJobSystem`) instead of relying on the application's defaults, which follow the hardware; a thread
  that races another paces itself from its previous step, not by a fixed schedule it would catch up with in bursts; and
  file times are not assumed to survive a copy (a copied file gets the current time on POSIX).
- Tests follow the transform contract (see [Architecture rules](../AGENTS.md#architecture-rules)): a direct write to a
  `TransformComponent` after the scene was updated is followed by `MarkModified<TransformComponent>()` (or
  `Scene::MarkTransformChanged` when the test is about listeners not being signaled), otherwise Debug runs assert.
  `StrataTests/src/Scene/SceneTestUtils.h` has `CheckSceneCaches` (both validators) for scene tests.
- Use `Strata::Tests::CreateTemporaryDirectory()` for files; never write into the source tree, and never open the
  samples in place (`Tests::CopySampleProject("Tetris")` copies one). The test process sets `STRATA_RUNTIME_DIR` to a
  private temporary directory, `STRATA_RECENT_PROJECTS` to a file in it and `STRATA_SCRIPT_BUILDS_DIR` (the per-user build
  directory of projects too deep for MSBuild) to a folder in it (`TestMain.cpp`), so runtime files such as script module
  copies never go to the user's runtime directory, editors the tests start never touch the user's recent projects and
  script builds never land in the user's data; helper processes inherit them. Exported games the CTests run keep their
  save files in the build tree (`StrataRuntime --save-directory`).
- `StrataTests.exe --strata-test-helper=<mode>` turns the test binary into a child process for
  process tests (see `TestMain.cpp`), so tests never depend on external programs: e.g. `record-arguments <file>` stands in
  for the external code editor (it writes its arguments to the file), `broad-phase-churn` adds and removes bodies again and
  again, which must not grow box3d's trees without end, `run-with-environment NAME=VALUE... -- <program>` runs a program with an
  environment of its own (a test never changes its process's environment for one child, e.g. a Vulkan loader without
  drivers for `GPU.Startup`, or `STRATA_ERROR_DIALOG_FILE` for the runtime's dialogs) and gives it its own streams, a
  windowed program's too (`ProcessOutputMode::Inherit` passes a pipe, a file or the null device explicitly on Windows,
  which starts a windowed program without standard handles otherwise), and, on Windows,
  `console-output [--interrupt-when <text>] <program>` runs a program as a terminal does, pressing Ctrl+C once
  the console shows the text (`Tests::RunInConsole`). With
  `STRATA_TEST_FAKE_CMAKE=succeed` it also stands in for CMake in script
  builds (`ScriptBuildSettings::CMake`), building nothing and printing the step it ran (`-- Fake CMake: -S` or
  `--build`); with `fail` it fails the build with an MSVC error and a warning in its output (diagnostics, the Problems
  panel), with `fail-configure` the configure step with a CMake error.

### Feature test

The feature test keeps [golden rule 6](../AGENTS.md#golden-rules): every component, script API and engine feature is
exercised by it.

- **Feature test** (golden rule 6): `StrataTests/FeatureTest/` is a real project (`FeatureTest.stproj`, `Assets/`
  with committed `.meta` files). Its scene `Scenes/Feature.stscene` contains every registered component, its project
  file sets every registered project settings section to a value other than the default (the collision layers the
  scene and scripts use come from there: `FeatureProject` provides the project's settings as `IProjectSettings`, as a
  program that runs a project does, and the scene stores none; its `Renderer.Quality` is a Custom value with every cost
  knob off its default and the players' rows of the effects the scene uses at Scene, so those effects run, which
  `GPU.FeatureTest` renders the feature scene with), it gives the game an identity (title,
  version, company,
  copyright and `Textures/Checker.png` as its icon, which `StrataEditor.FeatureTest` and `StrataRuntime.FeatureTest` find in
  the export, its log and `FeatureTest.png`), the project has assets of every type (the tiny binary ones come from `Tools/GenerateAssets.py`, whose outputs are committed), and
  its script module `Scripts/` (target `StrataTestScriptsFeatureTest`) exercises the whole script SDK. Feature scripts
  derive from `FeatureTest::FeatureScript`: `Expect(condition, "description")` counts checks and keeps the first
  failure, `Completed` marks the end of a scenario, and `Journal()` records events in the scene's "Journal" entity.
  The runners:
  - `StrataTests.FeatureTest` (label `feature`, no GPU) plays the scripted scenario (`PlayFeatureScene`: 200 frames,
    simulated input, a hot reload of the module halfway, audio on the null device; after every frame the scene's caches
    must match a full recomputation, `Scene::ValidateWorldTransforms`/`ValidateHierarchy`) three times: headless (suite
    `FeatureTest`, `src/FeatureTest/`), through editor commands in-process, and in the exported game in `GameRuntime`
    (suite `Editor.FeatureTest`);
  - `GPU.FeatureTest` (in `StrataTests.GPU`) renders the scene for 4 frames without playing it (no scripts) and checks
    entities in the ID buffer, text and stats (its post-processing is TAA under Custom with every technique on, values
    outside Sharp's tuning bounds: the history grows, and screen-space reflections at intensity 0.8 up to roughness 0.6;
    the inactive "Alternate Grading" holds the clamp and rejection off; the Ground's `Feature.stmat` has a clear coat and
    the Glass Pane's `FeatureGlass.stmat` is glass, picked through its own entity ids and making the scene-color copy);
  - `StrataEditor.FeatureTest` and `StrataRuntime.FeatureTest` (label `feature`): the real executables open a copy of
    the project, load the feature scripts (`script.load`), lay out and hit-test the menu (`ui.layout`, `ui.hitTest`),
    step the physics, click the Play Button and type into the Name Field while playing (`input.click`, `input.type`, and
    `input.click` again as an event of `input.sequence`;
    `expect` conditions on the rects, the ball, the clicks, the field's text and `script.status`), extract the sun of
    `Sky.hdr` (a 900-nit texel its generator writes, which its `.meta`'s `RemoveSun` paints out of the cooked map) into
    the Sun with `lighting.extractSun` and undo it, export it with the module and run it headless; they must exit cleanly and print what the scripts log
    (`StrataTests/Editor/RunAndExpect.cmake`). The editor's run ends when its script is done (`--quit-after-commands`)
    and is bounded by the clock (`TIMEOUT_SECONDS`, which stops the program and fails the run:
    `StrataEditor.RunAndExpectTimeout`), never by a count of frames: a headless editor draws 60 frames a second however
    long an export takes. A new editor command a game relies on gets a step there.
    `StrataRuntime.FeatureTestQuality` (labels `feature` and `gpu`) runs the exported game in a window with
    `--quality low`: its scripts must read the preset as the command line's and say so.
    `StrataEditor.FeatureCaptures` (labels `feature` and `gpu`) takes the editor's pictures by command in a window of a fixed
    size (`--window-size 1280x720`, its own layout file and its own copy of the project,
    `Editor/FeatureCaptureCommands.json.in`): `editor.screenshot` of the window and of the Inspector, and `viewport.capture`
    through the scene's camera, which must be `complete`; `StrataTests --strata-test-helper=check-image` checks the pictures.
    A new capture command, switch or debug view gets a step there.
- **The feature test enforces coverage.** It fails when:
  - a registered component is missing from the feature scene, or a property has its default value on every entity
    with the component (new properties need a non-default value there, which also proves that they serialize);
  - a script field type is not overridden in the scene: every C++ type the SDK accepts for fields
    (`Detail::c_IsFieldType` in `StrataScript/Script.h`) needs a feature script field of that type, registered with
    `ST_SCRIPT_FIELD` and overridden in `Feature.stscene` (and every engine property type fields map to is overridden);
  - a `ScriptCallback` was never called during the run (feature scripts journal their callbacks, `LifecycleFeatures`
    the first call of each, and the runners look for an entry of every callback in the journal);
  - a host function of `StrataScriptHostAPI` was never called during the run. `GetScriptHostCallCounts()`
    (`Scripting/ScriptHostAPI.h`) counts calls per table entry (Dist builds do not count); the table is built from
    `ST_SCRIPT_HOST_FUNCTIONS` in `ScriptHostAPI.cpp`, and a `static_assert` fails the build when that list and the
    struct disagree;
  - a public SDK class, function or macro (`StrataScript/*.h` outside `Detail`) is not used by the feature scripts.
    `SDKCoverageTests.cpp` reads the headers and the scripts with `src/FeatureTest/SDKReader.h`: a function counts only
    when a script calls it on its class — static functions as `Class::Name`, member functions on a receiver whose type
    the reader knows (a variable, field or parameter declared with the type, `auto` from such an expression, a call
    returning it, `this`), inherited ones unqualified inside a script class, virtual ones by an `override`. Overloads
    count together; calls on receivers of unknown type do not count, and the failure lists them;
  - a feature script fails a check or does not complete, a script class never runs, or the run logs a warning or error
    other than the messages the scripts log on purpose (`c_ExpectedLogMessages` in `FeatureTestUtils.cpp`);
  - an asset type has no asset in the project, an asset imports with warnings, or importing rewrites a `.meta` file;
  - a registered animation graph node type is in no version 2 controller (`.stanimator`) of the project, a type never
    runs there (is never among the instance's active nodes in 30 updates: values and conditions count once something
    reads them, so a value type needs a reader that runs, a condition a transition of a state that plays), or a
    controller does not run in `Tests::GraphTestHarness` on the project's skeleton (Animation, "Animation graphs");
  - a registered project settings section is not set in `FeatureTest.stproj`, or set to its default.
- **Extending the feature test:** a new component gets an entity (or joins one) in `Feature.stscene` with a non-default
  value for every property; edit the JSON, or open a copy of the project in the editor, edit and save, and copy the
  scene back. A new script API is called from a feature script (extend the matching `Scripts/*Features.cpp`, or add a
  class with an entity in the scene and journal its `OnCreate`) that `Expect`s its effect; a new host function is also
  listed in `ST_SCRIPT_HOST_FUNCTIONS`. A new asset type gets a small asset with its `.meta` in `Assets/`. A new animation
  graph node type goes into a version 2 controller of `Assets/Animations/` where it runs (`ArmGraph.stanimator`;
  `ArmChecks.stanimator` holds values only a transition of its entry state reads, and the event conditions of those
  transitions). A new project
  settings section gets a value in `FeatureTest.stproj` (set it in a copy opened in the editor and copy the file back).
  Messages scripts log on purpose go into `c_ExpectedLogMessages`.

### Script modules and package tests

- Script modules the tests load are CMake targets in `StrataTests/CMakeLists.txt` (sources in `StrataTests/Scripts/`),
  built with the tests. The CTest `StrataScriptCore.Package` (label `package`) builds `StrataTests/PackageProject` through
  the StrataScriptCore package the way a game project does (and checks that the package's glm definitions match the
  engine's glm target), `StrataScriptCore.PackageDist` the same in the Dist configuration; they need CMake and the
  compiler at test time, like the other `package` tests: `StrataTests.Package` (doctest suites named `Package*`, e.g.
  `Package.ScriptBuild`: script.build, hot reload while playing, compiler diagnostics, export) and
  `StrataEditor.Scripts` (`Editor/ScriptsEndToEnd.cmake`: the real editor creates a project, builds and attaches a
  script, plays and exports, and the game runs headless) and the sample tests, `StrataEditor.Tetris` and the others
  (`Editor/SampleProject.cmake`, one runner for every sample: the real editor builds a copy of the sample without its
  `.strata`, runs `Editor/<Sample>Commands.json.in` (`input.*` commands, `expect` and `until` on its fields and HUD,
  exports in full and pruned), its output must hold the test's `EDITOR_EXPECT` lines, both exports must hold the game,
  manifest, pack and script module, and each game `GAME_RUNS` names (both by default; the three larger samples run only the
  pruned one in Debug, whose full game runs the same scripts) runs headless (`--save-directory` in the work directory, a perf log when
  asked) printing the `GAME_EXPECT` lines; any warning, error or critical line that no `ALLOWED_MESSAGES` expression
  matches (`EDITOR_ALLOWED_MESSAGES` too for the editor's output alone) fails the run, and the test's declaration says
  why each is expected; `PERF_LOG` and `PERF_CHECK` run the games
  with a perf log and check it with `check-perf-log`). A change to a sample's scene or scripts must keep its command
  script passing. Their exports are fixtures of `gpu` tests on the Mac: `StrataRuntime.<Sample>Windowed` runs the exported
  game in a window and checks its screenshot (`check-image`) and perf log, `StrataEditor.OpenWorldRender` checks the
  GPU-driven path's `renderStats` in a capture at the island's start, and `StrataTests.PerfGPU.Samples` (suite
  `PerfGPU.Samples`, Release and Dist) starts the exported Open World (`STRATA_OPEN_WORLD_GAME`) once per attempt,
  windowed at 1920 x 1080 with the display's vsync, and measures its tour from the first frame with a cell loaded for
  8 s: the frames' `WorkMs` (median and 95th percentile; the frame interval is the display's and only reported) and `GPUBusyMs`.
  It also starts the exported showcase (`STRATA_SHOWCASE_GAME`) at High and Ultra, windowed at 2560 x 1440 (a 4K window
  does not fit a 4K display with its caption, and the runtime has no exclusive fullscreen), and measures 70 s of the tour
  from the first frame drawn with nothing loading: `GPUBusyMs` (median and 95th percentile) and, at High, `WorkMs`
  (`PerfGPU.Samples.ShowcaseHigh1440.*`, `.ShowcaseUltra1440.*`, provisional).
  `StrataEditor.Install` (`Editor/InstallEndToEnd.cmake`) installs the build into
  a fresh prefix, checks the layout (exactly the top-level entries a release holds), and makes a game with the installed
  editor alone: `project.create` from `basic3d`, `script.build` (whose cache must name the installation as
  `STRATA_ENGINE_DIR`, never the source tree), play and export; the exported game runs headless. The `Package*` suites
  build in the system temp directory, where MSBuild does not track files (MSB8029) and may relink unchanged modules: do
  not rely on a build leaving the module unchanged there (use the fake CMake instead).

## Code style

AGENTS.md, [Code style](../AGENTS.md#code-style-hazel-conventions), states the code style, the precompiled headers' rule
in short ([Precompiled headers](#precompiled-headers) has it in full), the profiling rule in short (Frame stages, below)
and three conventions whose details are these:

- **Logging:** console lines are `[time] [level] logger: message` (the level, as the log file and `StrataCLI` write it, so
  that output captured without colors still tells a warning from information: the sample tests fail on unexpected ones).
  The console and the log file are written by a thread of their own (`Core/BackgroundLogSink`): a log call
  waits for them only for warnings and errors (flushed before the call returns) and while 65,536 messages are queued (a
  burst the writer cannot keep up with); what is queued is written at exit and by `Log::Shutdown`.
- **Private files:** Windows security descriptors and their checks live in `Platform/Windows/WindowsFileSecurity`.
- **Frame stages:** `ST_PROFILE_STAGE("Stage.Name")` scopes feed the always-on `FrameProfiler`
  ([Frame profiler](Architecture.md#frame-profiler); `editor.perf` and `--perf-log` report it). A stage records its self
  time, so put it around a unit of the frame's work, not around calls that take nanoseconds
  (`Scene::UpdateWorldTransforms` times only updates that recompute something). Hot paths are profiled with
  `ST_PROFILE_FUNCTION()` and `ST_PROFILE_SCOPE("Name")` (Tracy). Scene systems name their stage in
  `SceneSystemDescriptor::ProfileStage`, in whose scope the scene runs their callbacks.

## Architecture rules

AGENTS.md, [Architecture rules](../AGENTS.md#architecture-rules), states every architecture rule, seven of them in
short. Their full wording:

- **Threading:** the main thread owns the scene, input, scripts and rendering submission. Background work goes through
  `JobSystem` (`Submit` for CPU work, `SubmitIO` for blocking I/O, `JobPriority::Background` for long work no frame
  waits for, such as an import's texture compression, an export's pack compression or the parallel read of a scene
  asset's document (jobs that fill the workers take the processors at the frame's priority, and the frame's submissions
  then wait scheduling quanta for the graphics driver's threads): it runs on background threads
  below the normal thread priority, which leave four hardware threads to the main thread, the driver and the frame's
  helpers but keep at least half of them (`JobSystem::GetDefaultBackgroundThreadCount`), so it never takes the
  processors from the frame, whose own work runs on the normal-priority workers). Pieces of background work in progress
  that a thread hands out and waits for (the read's chunks) go through `SubmitBackgroundPart`, ahead of background work
  that has not started, as `ParallelFor`'s background helpers do: queued behind the imports a scan started, they would
  run one by one on the waiting thread while the imports compress. A thread that waits for a job runs
  that job itself if it has not started, and never other jobs. What a job captures is released on the thread that runs
  it (`Submit` keeps no copy of the function: libc++ copies a small one when it moves it), so a job may hold the last
  reference to what it destroys off the frame (`Scene::ReleaseInBackground`). Results return to the main thread through
  `Application::SubmitToMainThread` or polled queues — never callbacks that touch engine state from worker threads.
- **NVRHI pitfalls:** never take the address of a handle (`&m_Pipeline`): `RefCountPtr::operator&`
  releases the reference and returns the raw pointer's address, so assigning through it leaves a
  dangling object. NVRHI places automatic barriers only when the binding sets change; consecutive
  dispatches through the *same* binding set that read each other's UAV writes need an explicit
  `setBufferState`/`setTextureState(..., UnorderedAccess)` plus `commitBarriers()`. NVRHI keeps what a
  command list references alive until the GPU finished it, but its Vulkan backend does not reference
  the textures of clears (`clearTextureFloat`/`UInt`, `clearDepthStencilTexture`) and resolves: a
  target that a frame in flight only cleared is destroyed with its last handle (a validation error,
  and freed memory in use can lose the device). Drop render targets, and what references them, through
  `Renderer::ReleaseDeferred` (`DeferredReleaseQueue`: held until the GPU finished the work submitted
  before, never waiting, then destroyed within a frame's budget, `c_FrameDestroyBudget`, since a texture costs the
  driver about 0.1 ms), as `SceneRenderer` does when it is resized. A texture that keeps what compute passes write into
  its levels or slices in the frame it was made (environment maps) first leaves its undefined layout whole
  (`setTextureState(texture, AllSubresources, UnorderedAccess)` and `commitBarriers()`): otherwise each level leaves it
  in a barrier of its own that waits for nothing, recorded between the writes of the others, and on NVIDIA such a
  barrier could land after levels already written and lose them (`SceneRenderer::CreateEnvironmentMaps`). Command lists are immediate unless created with
  `setEnableImmediateExecution(false)`, and NVRHI's validation layer refuses to open a second immediate list while one is
  open (recording into the unopened list does nothing, and timing it with a `GPUPassTimer` crashes): a list that may open
  while another is, as the upload batch's transfer list and the geometry pool's growth under a batch do, is not
  immediate (on Vulkan the flag changes nothing else). A volatile constant buffer has a fixed number of versions, each in
  use until the GPU finishes the command list that wrote it, and NVRHI reports an error for a write that finds none
  free. A program's frame loop bounds how far the CPU runs ahead (`GraphicsDevice::BeginFrame`); callers that render back
  to back (tests, tools, a renderer drawing several views in a frame) do not, so the owner of a volatile buffer paces its
  own writes: `SceneRenderer::ReserveFrameConstantVersions` keeps an event query per submitted frame and waits for its
  oldest frames only when the next frame's writes (at most `c_MaxFrameConstantWrites`) would find no version free. NVRHI's
  Vulkan `waitEventQuery` leaves the queue's completion value, which the versions are checked against, stale: poll the
  query after waiting.
- **Assets:** referenced by `AssetHandle` (UUID), never by path at runtime. Loading is asynchronous; code must handle
  "not loaded yet" every frame instead of blocking (see [Asset pipeline](#asset-pipeline)). New code that works for a
  scene (scene systems, loading into it, rendering it) reaches the asset manager through `Scene::GetAssetManager()`
  (typed: `GetAsset<T>`, `PeekLoadedAsset<T>`), never through `AssetManager`'s static functions (`GetActive`,
  `GetAsset<T>`, `PeekLoadedAsset<T>`, `LoadAssetSync<T>`, `GetAssetState`, `GetAssetType`, `IsHandleValid`,
  `HasActive`), which all use the process's active manager (per-scene managers replace it later).
- **Layers:** every file under `Strata/src` belongs to one layer of `StrataTests/Architecture/Layers.json`, and an
  include that crosses layers must be allowed there (a layer includes only itself and the lower layers it lists).
  `Architecture.Layering` (in the shard `StrataTests.Core.Core`) fails on any other include, on files in no layer (new folders and
  files get a pattern) and on stale lines of `LayeringAllowlist.txt`, the known exceptions, each with the workstream
  that removes it. Never add a line or widen `MayInclude` to make a sideways or upward include pass: invert the
  dependency (an interface in the lower layer, like `InputWindow`; a registry the higher module fills; a scene service,
  `Scene/SceneServices.h`, through which the systems of a playing scene use each other, or an engine service,
  `Core/EngineServices.h`, for what outlives scenes) instead. A
  proven downward dependency may widen `MayInclude`, with the reason in the layer's `Notes`. Removing an exception
  lowers `MaxAllowlistEntries`. Third-party and system headers that belong to one platform folder have owners, whatever
  the including file's layer (the table's `ExternalOwners`): an include whose path, resolved from `Strata/src` as a
  layer's `MayNotIncludeExternal` prefixes are matched, starts with one of an entry's `Prefixes` (ignoring ASCII case:
  Windows finds `<windows.h>` as `<Windows.h>`) from a file that none of the entry's `Paths` matches is a violation.
  Owners are checked before the including layer's prefixes (an owned header in its folder still meets those), allowlist
  lines cover their violations like any other, and no prefix may equal or start another. They keep `GLFW/` in
  `Platform/GLFW`, `vulkan/` and `nvrhi/vulkan` in `Platform/Vulkan` and the OS headers in `Platform/Windows` and
  `Platform/Posix` ([Platform seams](#platform-seams)). The table is also the build (`CMake/StrataLayers.cmake`): every layer is a static
  library, `Strata_<Layer>`, that links `PUBLIC` exactly the built layers of its `MayInclude`, so a library cannot link
  what its layer may not include, and `Architecture.Libraries` checks that every source compiles into its layer's
  library and that each library links exactly those layers (as its target says at the end of the configure: a link
  added anywhere else fails it). A new layer is a table entry only (it becomes a library at the next configure), a vendor
  or system library a layer needs is a `strata_layer_link(<Layer> PUBLIC|PRIVATE ...)` row in `Strata/CMakeLists.txt`
  (never a layer's library: the configure refuses it), and a layer games
  never contain is marked `"Tooling": true` (excluded from all; programs link it through `Strata::<Layer>` or
  `StrataTooling`). Games link no tooling: the configure fails when `StrataRuntime`'s link closure reaches a tooling
  layer or library, and `StrataRuntime.NoTooling` reads its linker map. Details: Docs/Architecture.md, "Targets and
  dependencies" and "Layers".
- **Module registration:** modules extend the engine through registries (components, asset loaders and importers,
  built-in asset objects, scene systems, settings sections: a module reads its project settings only on the main thread,
  through the engine service `IProjectSettings`, [Project settings](#project-settings)), never through lower layers
  calling functions of higher ones. A component lives in
  the module that owns it: declared in `<Module>/<Module>Components.h` and registered by `<Module>Components.cpp`, which its
  `Register<Module>Module` calls (with a `Category` for Add Component). `Scene/Components.h` holds only the scene's own
  components (ID, Name, Transform, Relationship, Tag, Inactive, PrefabInstance, Camera) and the types of components
  another module registers because a sibling layer reads them (`MeshRendererComponent`, `SkinComponent`); never add a
  component there otherwise. Generic Scene code reaches a component's extra data only through its `ComponentInfo` hooks
  (`ExtraReferences`), and other modules' components through scene services. Each module
  has one registration function in its own folder (`Register<Module>Module` in `<Module>/<Module>Registration.cpp`);
  only `Engine::RegisterBuiltinModules` (`Engine/BuiltinModules.cpp`, the composition root) calls them, once per
  process, before anything reads a registry (the entry point, `Engine/EntryPoint.h`, before it makes the application;
  `StrataTests`' `main`). A new module adds its function there, in dependency order. Tooling stays out of the
  composition root, which shipped games link too: the asset pipeline's `RegisterAssetPipeline` is handed in by the
  programs that import assets (`ModuleRegistrationOptions::AssetPipeline`: the editor's `ApplicationLaunch::Registration`,
  `StrataTests`' `main`), so the importers are not linked into StrataRuntime. Components can only be registered while the composition root runs (the
  registry freezes at its end): games and tests pass theirs in `ModuleRegistrationOptions::Extra`. Scene systems
  declare their update order instead of relying on registration order: hard constraints
  (`SceneSystemDescriptor::After`/`Before`, refused when they name an unregistered system) toward systems of the same
  module or of a module it cannot work without, soft ones (`AfterIfPresent`/`BeforeIfPresent`: ignored while the named
  system is absent, applied once it registers, cycles refused, never blocking `Unregister`) toward other modules'
  systems, so that a build without that module still runs (`Scene/SceneSystem.h` states the policy; the composition root
  logs the update order and the soft constraints that named absent systems). They are made with `MakeSceneSystemDescriptor<T>` so that `Scene::GetSystem<T>` finds them and frames call only the
  per-frame callbacks `T` overrides (`SceneSystemDescriptor::CallsUpdate` and the others; declare overrides public).
  Scenes keep the components of modules a build lacks: they load with one warning per component name into
  `UnknownComponentsComponent` and are saved back unchanged (also through play mode, prefab snapshots, duplication and
  undo). Data a module keeps in a scene's registry context that a copy should keep (the render scene) is copied by a
  `Scene::SceneContextCopier` the module registers there too (`Scene::RegisterContextCopier`, refused outside the
  composition root); `Scene::Copy` runs the copiers once a full copy is complete, never for `SerializedOnly` snapshots.
  Details: Docs/Architecture.md, "Composition root and registries" and "Scene runtime lifecycle".
- **Engine modules:** a service a program runs for its whole life (a device, audio, a UI, the project) is an
  `EngineModule` (`Core/EngineModule.h`) in its own module's folder (`<Module>/<Module>Module.{h,cpp}`, with
  `static constexpr std::string_view c_Name`, a specification struct and a `Factory`), listed by the programs that run
  it (`ApplicationSpecification::Modules`). `Application` never names or calls module code: it only runs the hooks
  (Docs/Architecture.md, "Application and frame loop"). A module declares what it starts after (`GetDependencies`;
  `Required = false` only orders), cleans up its own failed `OnInit` and describes the failure for a person
  (`GetStartFailure`), reports what it waits for in `EngineFrame::WaitSeconds` (a wait inside other code's work, such as
  the display's image at the back buffer's first use, is timed as a stage outside the work time instead: `Present`), and
  is reached by other code through
  `Application::GetModules().Find<T>()`, which is null when the program does not run it.
- **Scene caches and the transform contract:** per-frame scene cost follows what changed. `Scene` mirrors the hierarchy
  as EnTT handle links (`HierarchyComponent`, `Scene/SceneHierarchy.h`), recomputes cached world transforms
  (`WorldTransformComponent`) only below entities whose transform changed, keeps `ActiveInHierarchy` exact as activity
  and parents change, and indexes names and tags for `FindEntityByName`/`FindEntitiesByTag` (while it interpolates, it
  also keeps drawn transforms of what the fixed steps moved: [Interpolation](#interpolation)). So **code that writes
  `TransformComponent` fields directly must signal the change**: `Entity::MarkModified<TransformComponent>()` or
  `registry.patch` (`ComponentAccess`, `Scene::SetWorldTransform`, the script API and `TransformEdit` do), or
  `Scene::MarkTransformChanged` where listeners must not hear an `on_update` (physics writing simulated poses back).
  Writes to `NameComponent::Name` and `TagComponent::Tag` must signal the same way, and so must writes to
  `MeshRendererComponent` fields (the renderer's proxies, `RenderScene`, and physics' mesh colliders follow the
  component's `on_update`) and to `PointLightComponent` and `SpotLightComponent` fields (the render scene's light records,
  `RenderLights`). Entities created since the last `UpdateWorldTransforms` (or the last frame rendered) are
  read anyway, so values written right after `AddComponent` need no signal. Hierarchy changes go through `Scene`
  (`SetParent`, `SetSiblingIndex`, `PlaceEntities`, `DestroyEntities`...); never edit `RelationshipComponent` or
  `HierarchyComponent` directly. Debug builds assert after `OnUpdateRuntime` and `OnUpdateEditor` that the caches
  match a full recomputation (`Scene::ValidateWorldTransforms`, `ValidateHierarchy`); a "has inconsistent caches"
  assertion names the entity whose write was not signaled. They also compare the render proxies with the scene after
  `RenderScene::Sync` ("The render proxies of scene ... differ"). Both checks cost as much as rebuilding what they
  check, so they run after every update or sync for scenes of up to 512 entities and render scenes of up to 1,024
  proxies, and every few for larger ones (`Core/AmortizedCheck`, bounded per update on average; the update that checks
  pays for everything), so a large scene stays playable in Debug. There an unsignaled write is caught at the next check,
  a few frames later, unless a signaled write to the entity or an ancestor repaired the cache before it, and the
  assertion may come several updates after the write. Tests check at once with `Tests::CheckSceneCaches`. Read sibling
  positions with `Scene::GetSiblingIndex` (cached), never by searching the child list, and remove many entities with one
  `DestroyEntities` call. A registry holds at most `Scene::c_MaxEntities` (1,048,575) live entities; creating more
  fails with an error.

### Platform seams

The engine names its window system, graphics API and operating system only in `Strata/src/Platform/<backend or OS>/`,
behind interfaces the rest of the engine uses, so a port (to a console) replaces those folders rather than the engine.

- **The window** (`Core/Window.h`). The backend is chosen at link time, as `GraphicsDevice::Create` and the
  `Platform::*` functions are: `Platform/GLFW`, or `Platform/NoWindow` in a build without GLFW. `Window::Create` returns
  null, with the reason logged, when no window can be opened (no display, no backend), and `Application` then ends the
  start through `ReportFatalError` with exit code 1, starting no module. `ApplicationSpecification::WindowFactory` makes
  the window instead of `Window::Create` (an embedder's window, the tests' stand-in). A backend's `ProcessEvents`
  delivers events into `Input::Process*` and then through the event callback, and reports every gamepad. The key, mouse
  and gamepad codes (`KeyCodes.h`, `MouseCodes.h`, `GamepadCodes.h`) are the script ABI's (`StrataScript/Input.h`) and are
  never renumbered: they were taken from GLFW's, so the GLFW backend passes its codes through and another backend
  translates its own.
- **Presentation** (`Platform/Vulkan/VulkanPresentation.h`, in the App layer beside `VulkanLoader`): what a window system
  gives the Vulkan device, the instance extensions its surfaces need, whether a queue family can present and a surface
  for the window. A window returns it from `Window::GetVulkanPresentation` (null by default), and
  `GraphicsDeviceSpecification::PresentationWindow` names the window whose presentation decides the instance and the
  queue family; the device never includes a window system's header. A device made for a window that cannot present
  renders offscreen (it logs so at info level) and says so through `GraphicsDevice::CanPresent`: `GraphicsModule` then
  creates no swapchain, and the ImGui module refuses to start.
- **The rule** is the layer table's `ExternalOwners` ([Architecture rules](#architecture-rules), Layers): `GLFW/` only in
  `Platform/GLFW`, `vulkan/` and `nvrhi/vulkan` only in `Platform/Vulkan`, `Windows.h`, `winsock2.h` and the other Windows
  headers the engine uses only in `Platform/Windows`, `unistd.h`, `sys/`, `pthread.h`, `mach/` and the other POSIX and
  Mach headers only in `Platform/Posix`, `fcntl.h` in both. `objc/` (the Dock icon's runtime, in `Platform/GLFW`) and
  `TargetConditionals.h` (`Core/PlatformDetection.h` tells Apple's platforms apart with it) have no owner: owning them
  would describe where they happen to be, not a seam. The renderer's library does not link GLFW, so the compiler refuses a
  GLFW include there too.
- **A build without a window backend** (`-DSTRATA_WITH_GLFW=OFF`, [Optional modules](#optional-modules)): no GLFW is built
  or linked, `Platform/NoWindow` defines `Window::Create` (null, and an error naming the option), and the editor refuses
  to configure. CI's "Linux (no Audio, no Physics, no GLFW)" row builds the engine, the runtime and the tests so, and
  `StrataRuntime.NoTooling` checks that the runtime's linker map names no GLFW object or library and names `NoWindow`
  (`CheckNoTooling.cmake`'s `EXTRA_*` arguments). It proves that no engine layer, runtime or test needs GLFW; it does not
  prove that anything compiles for a console, presents through anything but Vulkan, or behaves like a console's files,
  threads or suspend.
- **Tests** run windows without a display through `Tests::StubWindow` (`StrataTests/src/StubWindow.h`): it delivers
  queued events as a backend does, reports gamepads, records what is asked of it (every setter counts every call) and
  cannot present. `Core.WindowBackend` runs the frame loop on it; `GPU.Window` runs the Graphics module on it in a child
  (`--strata-test-helper=stub-window-graphics`, as an application's Graphics module initializes the process-wide
  renderer). The `open-window` helper mode opens a real window or says "No window".

What else a console port needs behind the same seams, as an inventory: no abstraction for threads, paths or processes
until an SDK says what they need (without one they would be guesses).

| Seam | Interface | Implementation | In a game | Note |
| --- | --- | --- | --- | --- |
| Window, input, gamepads | `Core/Window.h`, `Input::Process*` | `Platform/GLFW` | Yes | Complete |
| Graphics, present | `Renderer/GraphicsDevice.h`, `VulkanPresentation` | `Platform/Vulkan` | Yes | No Vulkan header in `Strata/Renderer`; other APIs and shader targets are the Slang work |
| OS services | `Core/Platform.h` | `Platform/Windows`, `Platform/Posix` | Partly | Many are desktop only: private directories, `ConnectStandardStreams`, `ShowErrorDialog`, `FindProgram`, `OpenWithDefaultApplication` |
| File reads | `Core/FileReader.h` | `Platform/Windows`, `Platform/Posix` | Yes (asset packs) | Clean |
| Script modules | `DynamicLibrary`, `CrashGuard`, `FileLock`, `Symbolizer` | `Platform/Windows`, `Platform/Posix` | Yes | The biggest gap: `ScriptModule` holds a `DynamicLibrary` and no static-link path exists; crash containment relies on SEH and signals |
| Hot reload | `FileChangeNotifier`, `FileWatcher` | `Platform/Windows`, `Platform/Posix` | `ScriptEngine` holds one | Whether exported games need it is unchecked |
| Processes | `Core/Process.h` | `Platform/Windows`, `Platform/Posix` | No game layer includes it | Tooling only, though it lives in Core |
| Sockets | `Network/Socket.h` | `Platform/*/*Socket.cpp` | No (tooling) | |
| Threads | `std::thread` (`JobSystem`, `BackgroundLogSink`, `FileWatcher`, `ScriptWatchdog`), `Platform::SetCurrentThreadName`/`Priority` | Standard library | Yes | Pinning would belong in `JobSystem` |
| File paths | `std::filesystem` through `FileSystem` | Standard library | Yes | Data goes through `AssetPack`, saves through `IGameSaves`, the writable root through `Platform::GetUserDataDirectory` |
| Process start | `Engine/EntryPoint.h`'s `main` | One file | Yes | |
| Audio | `miniaudio.h` (only in `Audio/`) | miniaudio's backends | Yes | |
| The OS list | `PlatformDetection.h`'s `#error`, `CMake/StrataLayers.cmake`'s filter (its `else` is Linux), `LibrariesTests.cpp`'s `IsLeftOutOfBuild`, Core's paths in `Layers.json` | | | Four places name the operating systems |

## Project settings

Project settings (kept with the project, carried into the games it exports) and the user's preferences (the editor's)
are *sections* that the module owning them registers in a `SettingsRegistry` (`Strata/Core/SettingsRegistry.h`): a new
setting is one registration, and no other code learns of it.

- **Sections.** A section has an id `<Module>.<Name>` (`Scene.CollisionLayers`: two PascalCase identifiers,
  `SettingsRegistry::IsValidSectionId`), a title, a category and a description written for agents, a scope (`Project`
  or `User`) and a version, stored with its value. A *simple* section lists `Fields` (Bool, Int, Float, String, Enum or
  Asset, each with a title, a description, its range, length, options or asset type, and a default): its value is an
  object of them, which the section validates, describes (`GetValueSchema`, a JSON Schema) and defaults from them. A
  *complex* section has no fields and gives `Schema`, `MakeDefault` and `Read`, and `References` when its value names
  assets.
- **One validation.** `SettingsSection::Validate` is the only check of a value: loading a project, the runtime's
  manifest, commands and pages all call it, and it never asserts (values come from files and agents). It refuses a value
  over 512 KiB (compact JSON) and a version newer than the section's, upgrades an older one (`Read` does; in a simple
  section, fields added since take their defaults and members of fields removed since are dropped), then checks the
  fields, naming the first bad one in the order of `Fields` (members that name no field are refused), or calls `Read`.
- **Registering.** Modules register their sections in their registration function (`Register<Module>Module`), games and
  the editor theirs through `ModuleRegistrationOptions::Extra`, into `SettingsRegistry::GetProcessRegistry()`, which
  `Engine::RegisterBuiltinModules` freezes with the component registry. `Register` refuses, with the reason logged, an
  invalid or taken id, a section without title, category or description, a simple section that also gives `Read`,
  `MakeDefault`, `Schema` or `References`, a complex section without them, and a default its own validation refuses.
- **The registry parameter.** Code that validates takes the registry it validates with (`ProjectSettingsValues::Validate`,
  `Set`, `GetReferences`; the editor's `EditorContextSpecification::Settings`, null for the process's, which its commands,
  the project referencer and the export use). Unit tests register their sections in a local registry
  (`StrataTests/src/Core/SettingsTestUtils.h`: `Test.Simple`, a field of every type; `Test.Complex`, version 2 with an
  upgrade and references); only what must go through the process registry registers in a child process: a test case
  about a section a game registers starts with `if (!IsSettingsSectionProcess()) return RunInSettingsSectionProcess();`,
  which runs that case again in `--strata-test-helper=settings-section`, whose `Extra` registers `Game.Tuning`
  (`MakeGameTestSection`: an enum, an int and a texture).
- **Reading.** Modules pull their settings: on the main thread, a consumer reads its section through the engine service
  `IProjectSettings` (`Strata/Core/ProjectSettings.h`; `EngineServices::Get` is null while no program provides one, and
  `FindSection` null while the project does not set the section: the default applies) and keeps what it made of the
  value until `GetVersion()` changes. Versions are unique across the process, so a provider replaced by another is
  noticed as well. Worker threads never read the service. `ProjectSettingsValues` is the implementation every provider
  uses: it keeps every stored section, also those no registered section claims (a build without the module) and those
  whose value its section refuses (both written back unchanged), and provides only validated ones.
- **References.** A simple section's Asset fields name their handle, a complex section's `References` what its value
  names; `ProjectSettingsValues::GetReferences` lists every validated section's, each valid handle once. The editor
  counts the project as a referencer (`AssetReferences::Find`: its start scene, its loading scene, the game's icon and
  what its sections name, `type: "Project"` in `asset.findReferences`), so deletes refuse those assets, and the export adds what the
  sections name to a pruned pack's roots beside the start scene, the loading scene and `Export.AlwaysInclude` (built-in
  assets need none; a handle that names no asset of the project fails the export).
- **The project file.** `.stproj` version 3 stores the sections a project sets as
  `"Settings": { "<Id>": { "Version": n, "Value": ... } }` (`Project::GetSettings`); a section is stored once set, and
  resetting it removes it. Its `"Project"` object also holds the game's identity, `"Game"` (`ProjectGameInfo`,
  `Project/GameInfo.h`: title, version, company, copyright, icon; written once it differs from the defaults), which
  `ProjectGameInfo::Validate` checks when the file is read and written. The version went up with them because 0.5.0 rewrites the whole file from what it knows when it
  saves: it refuses a version-3 file instead of dropping its sections. Versions 1 and 2 still load (without settings) and
  are saved as version 3. `Project::Load` validates the sections with the registry it is given (null: the process's): one
  its section refuses keeps its stored value, its default applies, it is logged as a warning and listed by
  `GetSettingsProblems`; a stored form of the wrong shape refuses the file. What this version does not know is written
  back as it was read: sections no registered module claims and members of `"Project"` a later version added. A project
  file holds at most 1 MiB (`Project::c_MaxFileBytes`): `Load` refuses a larger one without reading it whole, and `Save`
  refuses to write one.
- **Writing the project file.** The editor never writes the project file on the main thread: a change of the project's
  settings queues a write (`EditorContext::SaveProjectFile`), whose snapshot is a copy of the project's small in-memory
  values, and `Editor/SettingsFileWriter` serializes and writes it atomically on an I/O job and publishes the outcome in
  `EditorContext::Update`. Writes coalesce: one runs at a time and only the newest waiting one runs next. A failed write
  keeps the change in memory, logs an error and posts a notification; until a later write succeeds the file has
  *unwritten settings* (`HasUnwrittenProjectSettings`; `project.info` and `editor.status` report the project's
  `fileState`: written, writing or unwritten, with `fileError`), and the next change or `project.save` (which answers once
  the file is written, or fails with the reason) tries again. The commands that release the project refuse meanwhile
  ([No silent data loss](#no-silent-data-loss)). `EditorContext::ReleaseProject` is the only path that may write on the
  main thread: it finishes a write in flight, running one that has not started itself, and is reached by commands only
  once nothing was in flight, otherwise only when the editor goes away.
- **Commands.** `project.settings` (Query) describes the project's own fields and every registered project section (id,
  title, category, description, version, `schema`, the `value` that applies, `isDefault`, the `problem` of a stored value
  its section refuses) and lists the stored sections no module claims (`unclaimed`); `section` narrows it to one.
  `project.setSettings {section, value | reset: true}` replaces one section's value, checked first on copies (the
  section's validation, the settings' bound and the project file's 1 MiB, `Project::MakeFileText`), so a refused value
  changes nothing; preferences are refused. `project.setGameInfo {title, version, company, copyright, icon}` sets the
  game's identity (fields left out keep their values; `project.info` and `project.settings` report it as `game`): text of
  at most 128 characters without control characters, a version of one to four numbers up to 65535, and an icon that
  `GameIcon::FindSource` accepts from the asset's metadata alone (a texture of the project, not a sub-asset, whose source
  is PNG, JPEG, TGA or BMP), else `InvalidParameters` naming the field. `project.open` and `project.openSample` report `settingsProblems`. While a
  project is open the editor provides its sections as `IProjectSettings` (a provider the context owns for its life,
  forwarding to the open project's values).
- **Changes are undo steps.** Every command that changes the project's settings (`project.setStartScene`,
  `project.setExportSettings`, `project.setGameInfo`, `project.setSettings`, `project.setCollisionLayers`) records one
  `ProjectSettingsAction` (`Editor/ProjectSettingsAction.h`,
  made with `ChangeProjectSettings` or `ChangeProjectSection`, which first refuse, on a copy, a change the project file
  could not be written with, such as one over its 1 MiB; a section's step keeps its stored entries,
  `ProjectSettingsValues::GetStoredEntry`, and puts them back with `RestoreStoredEntry`, also a value its section
  refuses): it sets the values and queues a write when it runs and when it is undone, changes no scene
  (`ChangesScene() == false`, so the scene stays saved) and goes with the rest of the history when a scene opens. Such
  commands are allowed while playing: the change is the project's, not the running copy's, so it stays after `play.stop`
  and reports neither a `warning` nor `RunningCopy`; its step is undone once play stops (Undo and Redo refuse while
  playing).
- **Exported games.** The export copies the project's sections into the game's manifest (`.stgame` version 5,
  `"Settings"` in the project file's form), refusing to export while a section a registered module claims is invalid;
  sections no module of the build claims go as they are stored. `GameManifest` keeps them unvalidated (bounded at 1 MiB),
  because the runtime reads the manifest in `CreateApplication`, before the modules register. `GameRuntime::Create`
  validates them with the process's registry (`GameRuntimeOptions::Settings` for tests): a section its module refuses stops
  the game, naming the section (`Application::ReportFatalError`: the export wrote a valid one, so the install is damaged,
  and a game must not run with settings it cannot read); sections no registered module claims are ignored. While the
  runtime lives it provides them as `IProjectSettings`. A version-4 manifest has no settings and gets no provider.

### Settings pages

The editor draws the settings in two windows, both a `SettingsBrowser` (`UI/SettingsPages`: the pages listed on the left, grouped by
category in registration order, with a search field over titles, categories and field titles; the selected page on the
right): the **Project Settings** panel (`Panels/ProjectSettingsPanel`, id `ProjectSettings`, not open by default, docked
beside the Scene view; File > Project Settings..., `editor.showPanel`), a panel so that it can stay open while the game
plays, and the **Preferences** dialog ([Preferences](#preferences)).

- **Pages.** The Project Settings window starts with the project's own fields: **Game** (the start scene,
  `project.setStartScene`, and the loading scene, `project.setExportSettings`, picked with the asset picker; the title,
  version, company and copyright, each running `project.setGameInfo` when its edit ends, and the icon, picked with the
  asset picker and shown as its thumbnail; the Export dialog sums them up with a link to the page) and
  **Export** (`Export.AlwaysInclude`, `project.setExportSettings`). A simple section gets a *generic page*: its fields in
  a property table drawn with `DrawPropertyWidget` (an Asset field with the asset picker of its type), each finished edit
  running the section's command (`project.setSettings` for a project section, `preferences.set` for a user one) with the
  whole value, and Reset to Defaults (`reset: true`). A complex section needs a *custom page* (`UI::SettingsPage`), which
  the editor UI registers in the `EditorSettingsPageRegistry` (`EditorLayer::GetSettingsPages`) under the section's id;
  `Editor.UI.ProjectSettings` fails for a complex section of the process's registry without one, so a section and its
  page land together: the External Editor's (`ExternalEditorPage`, `UI/ScriptDialogs`) and Collision Layers
  (`CollisionLayersPage`, [Collision layers](#collision-layers)). A simple section may register a custom page too, which
  then replaces the generic one (`EditorSettingsPageRegistry::CreatePage` prefers a registered page): **Graphics Quality**
  (`UI/GraphicsQualityPage`, the section `Renderer.Quality`) shows the presets as five chips and one table, a row per
  quality row that follows the preset ([Quality settings](#quality-settings): the row traits) and a column per preset,
  the chosen column on `AccentMuted`, Custom's column editable (under a named preset it shows where a switch to Custom
  starts, `RendererQuality::MakeCustomStart`: an earlier Custom tuning, else the preset's values, which its cells'
  tooltip names, and an edit there switches to Custom and sets the field in one `project.setSettings`), the rows'
  memory at 1920 x 1080 and 3840 x 2160 (`RowTraits::MemoryBytes`, summed per column) and a line of the Scene view's
  GPU times of the rows' stages (formatted again at most twice a second); the rows that do not follow the preset under
  "Players' choices". Choosing a named preset keeps the rows' stored values, so Custom's tuning comes back with Custom.
  The page and its probes (`ProjectSettings.Renderer.Quality.` `Preset.<Preset>`, `Header.<Preset>`, `Row.<Field>`,
  `Cell.<Field>.<Preset>`, `Custom.<Field>`, `CustomTooltip`, `Choice.<Field>`, `Memory1080.<Preset>`,
  `Memory2160.<Preset>`, `GPU`, `Problem`, `Reset`) read the option model, so a row another change adds appears without
  UI work. The generic page and it share the field-to-widget conversions of `UI/SettingsFieldProperty`.
  `EditorShell::ShowProjectSettings(page)` brings the panel forward at a page (the Inspector's link to the collision
  layers, the Scene view's quality chip).
- **Rules.** Pages change nothing themselves: every edit runs a command with `CommandOrigin { CommandSource::UI }`
  (project steps are undoable, preferences are not). They draw from copies of the values, read again only when the
  values' version changes (`ProjectSettingsValues::GetVersion`, `EditorPreferences::GetVersion`), never parsing per
  frame; colors come from the theme and sizes from the font. Probe keys: `<Window>.Page.<Id>` for the list,
  `<Window>.<Id>.<Field>` for a generic page's fields and `<Window>.Title`, `<Window>` being `ProjectSettings` or
  `Preferences`; the Game page's `ProjectSettings.Game.StartScene`, `.LoadingScene`, `.Title`, `.Version`, `.Company`,
  `.Copyright`, `.Icon` and `.IconPreview`, the Export dialog's `Export.Identity` and `Export.EditIdentity`, the Export page's
  `ProjectSettings.Export.Path`, `.Add`, `.AlwaysInclude.<n>` and `.Remove.<n>`.
- **Adding a section.** Register it in the module's registration function ([Project settings](#project-settings)); a
  simple one is drawn without more, a complex one registers its page in `EditorLayer`'s constructor beside the External
  Editor's.

### Collision layers

Collision layers are the project's: one table, the project section `Scene.CollisionLayers` (`Scene/ProjectCollisionLayers`,
registered by `RegisterSceneModule`, so a build or game without physics keeps the names), whose value is
`PhysicsLayerSettings`' stored form, `{"Names": {"<index>": name}, "NoCollisions": [[a, b]]}` (`ToJson`/`FromJson`; names
unique ignoring case, at most 64 characters; the section's `Read` refuses what `FromJson` reports and anything but those
two members). A layer's name means the same in every scene and prefab.

- **The working copy.** Each scene works on a copy, `Scene::GetPhysicsLayers()`: physics (ANDed with the process default
  `PhysicsSettings::LayerCollisionMasks`, which only tests set), scripts, `component.set`'s layer names, the Inspector's
  layer choice and `scene.info`'s `physicsLayers` read it, and scripts' `Physics::SetLayersCollide` changes it for as long
  as the scene runs (the next scene starts from the project's). It is not saved and not part of scene undo or recovery;
  `Scene::Copy` keeps it.
- **Hand-over, on the main thread.** Scenes are built on the loader's worker, which never reads `IProjectSettings`: it
  makes the document's stored layers the copy, which is all a program without a provider gets (tools, tests, a version-4
  manifest: 0.5.0's behaviour). `Scene::ApplyProjectLayers()` then replaces the copy with the project's table
  (`ProjectCollisionLayers::Find`: parsed again only when the provider's version changes, with a table version that
  changes only when the table does, so an edit of another section never replaces a script's change). It runs when the
  scene asset hands its scene over (`SceneAsset::TakePreparedScene` and `CreateScene`: every `SceneLoader` load takes the
  table before its preparation, where physics creates bodies), in `SceneLoadRequest::TakeScene` when the table changed
  meanwhile, in `EditorContext::ResetScene` and when play mode switches scenes, when a project opens or closes (the
  blank scene the editor keeps when the project has no start scene, or it cannot be opened), and after every change of
  the project's settings, its undo and redo (`ProjectSettingsAction`: the edited scene and the running copy, whose
  script changes the new table replaces). Sub-scenes and world cells are the host's entities and collide by its copy.
- **Stored tables.** 0.5.0 wrote a table into every scene; no writer writes one now, and `SceneSerializer` still reads it
  (`Scene::GetStoredPhysicsLayers`; `ReadStoredPhysicsLayers` reports invalid entries as warnings). A stored table equal to
  the default counts as none. When the project's table replaces another stored one, `Scene::DoStoredLayersDiffer` says so
  and the editor warns once per scene and session (saving the scene drops its table); exported games apply the project's
  without a word.
- **Editing.** `project.setCollisionLayers {layerNames, resetLayerCollisions, layerCollisions}` (layers by index or name,
  applied in that order; the default table is no section) records one project step; `scene.setSettings` refuses those
  parameters with `InvalidParameters` naming it, and `project.setSettings` sets the whole value. The Collision Layers page
  (`UI/CollisionLayersPage`) names layers in place and edits a compact matrix of the layers shown (layer 0, the named ones,
  those with a pair kept apart), one command per edit, refused with the reason while the project is not ready
  (`DescribeAssetScanWait`); probe keys under `ProjectSettings.Scene.CollisionLayers.` (`Summary`, `Name.<i>`,
  `Clear.<i>`, `Add`, `Label.<i>`, `Cell.<a>.<b>`, `Error`). The Inspector's scene settings show
  "Collision layers: <n> named" with a link to the page (`Inspector.Layers`, `Inspector.Layers.Open`). A property that is
  a layer carries `PropertyFlags::PhysicsLayer` (a choice among the named layers), one that is a mask of layers
  `PhysicsLayerMask` (Everything, Nothing and a check box per named layer, and per unnamed layer the mask treats unlike
  most unnamed ones; the preview names up to two layers, else counts them; Foot IK's `LayerMask`); property descriptions
  say which (`"PhysicsLayer"`, `"PhysicsLayerMask"`: true).
- **Migration.** A project file of version 1 or 2 (`Project::GetFileVersion`) is migrated once when it opens, by every
  path: an I/O job (`Editor/ProjectMigration`) walks the asset directory and reads each scene's settings with
  `SceneDocumentReader`, stopping at the first entity when they came first; the start scene, Edit commands and those
  marked `WaitsForAssets` (the export) wait for it (`EditorContext::IsWaitingForAssets`, also in a project without a
  start scene), so no edit is made on the table it replaces. On the main
  thread the names come from the start scene, then the others by path (another name for an index, or a name another
  layer has, is a conflict and the first stays); a pair any scene keeps apart is kept apart (matrices that differ are a
  conflict). The section is set without an undo step when a scene stored a table, and the project file is written as
  version 3 in every case, so the version records the migration: a version-3 file never migrates (new projects, a
  section reset later). Conflicts (the names, and the pairs on which matrices differ) are logged as one warning, and
  `project.open` reports `migrated: {collisionLayers: {scenes, conflicts, unreadable}}` (null when nothing migrated).
  Scene files are not touched.

### Physics simulation

How the physics simulation settles bodies is the project's section `Physics.Simulation` (`Physics/PhysicsSimulationSettings`,
registered by `RegisterPhysicsModule`; a build without physics keeps a stored one unclaimed and writes it back as it was),
a simple section of five fields, `ContactRecycleDistance` (meters, 0 to 1; 0 turns contact recycling off),
`SleepThreshold` (m/s, 0 to 1), `ContactHertz` (1 to 240), `ContactDampingRatio` (0 to 100) and `ContactPushSpeed` (m/s,
0.01 to 100), whose defaults are `PhysicsSettings`' (`c_Default...`: box3d's own but the sleep threshold, 0.08 m/s; the sweep
chose them, [Contact recycling](#contact-recycling)).

- **Precedence.** A world uses the project's section when the program provides `IProjectSettings` (the editor with a
  project, a game from its manifest) and the project stores it; otherwise the process defaults
  (`PhysicsSystem::SetDefaultSettings`). `physics.stats`' `settings` reports the values in effect and their `source`
  (`project` or `defaults`).
- **Where it applies, on the main thread only** (`IProjectSettings`' contract): `PhysicsSystem::MakeWorldSettings` reads it
  when a world is created, also for a world a load prepares (`PrepareLoadedScene`); before every fixed step
  `PhysicsSystem::SyncSimulationSettings` reads it again when the provider's version changed (an adopted world reads it
  once more, so a world prepared before a change gets it) and hands what differs to `PhysicsWorld::SetSimulationTuning`:
  the recycle distance and contact tuning at once (`b3World_SetContactRecycleDistance`, `b3World_SetContactTuning`), the
  sleep threshold to every dynamic and kinematic body with a box3d body, in the simulation or not (one walk per change,
  never per step), and to the presence bodies; new bodies take it in `MakeBodySetup` and `CreatePresenceBody`. So
  `project.setSettings` changes a running game from its next fixed step: box3d's collide pass reads the world's recycle
  distance every step, for every contact, so a new distance applies to the contacts made before it as well (only a
  body's own recycling switch, `b3Body_EnableContactRecycling`, holds for the contacts made after it). Out-of-range values
  are clamped (distance 0-1 m, threshold 0-1 m/s, hertz 1-240, damping 0-100, push speed 0.01-100 m/s) and non-finite
  ones replaced by the defaults.
- **Stiffness has a ceiling.** box3d softens contacts for large steps: it uses at most an eighth of its substep rate,
  `min(ContactHertz, 0.125 * substeps / step)` (static contacts twice that), so at Strata's 4 solver substeps of a 1/60 s
  fixed step with one collision step the ceiling is 30 Hz, the default: any higher `ContactHertz` acts as 30. A shorter
  fixed step or more collision steps raise it (1/120 s: 60 Hz). Lower values take effect; `physics.stats`' `settings`
  report both the value asked for (`contactHertz`) and the one box3d uses (`effectiveContactHertz`).
- **Characters and kinematic bodies never recycle.** A character controller's presence body is made with
  `enableContactRecycling` off, as box3d advises for characters: it is teleported every step, and a recycled contact would
  keep the manifold of where it stood under what it carries or pushes. So are kinematic bodies (`MakeBodySetup`): the sweep
  found riders of a turning platform creeping off it ([Contact recycling](#contact-recycling)).
  `PhysicsWorld::IsContactRecyclingEnabled` answers for a body or a presence body.
- **Tests.** `Physics.Settings` (the section and the defaults its descriptions state, precedence, creation, a prepared
  world, a change at the next step, what box3d does with a changed stiffness, damping and push speed while the world runs,
  the stiffness's ceiling, clamping), `Physics.Recycling` (distance 0 recycles nothing, the default most of a settling
  stack's awake contacts; presence and kinematic bodies, the crate push), `Runtime.Game` (an exported game's manifest
  section), `Editor.Commands` (`project.setSettings` while playing and its undo after play) and the feature project, which
  stores the section with non-default values in every field.

### Fixed rate

How often a scene's simulation steps is the project's when it says so: the section `Scene.Timing`
(`Scene/ProjectSceneTiming`, registered by `RegisterSceneModule`, not by physics: the step drives scripts' `OnFixedUpdate`,
character controllers and root motion as well, so a build without physics keeps it), a simple section of one Enum field,
`FixedRate`: `Scene` (the default), `30`, `60`, `120` or `240` steps per second, stored as the option's name. Its
description, which the settings page shows as the tooltip and `project.settings` returns, warns that 30 makes contacts soft
(box3d's stiffness ceiling, [Physics simulation](#physics-simulation), is 15 Hz at 30 steps/s); nothing logs it, since a
project's deliberate choice is not an incident.

- **Precedence.** `Scene` keeps each scene's own `SceneSettings::FixedTimestep` and `MaxFixedStepsPerFrame`. A rate
  overrides both in every scene of the project and of its exported game (the manifest carries the section): the step is
  `1 / rate`, and the most steps one update runs is the steps of 2/15 s at it, `ProjectSceneTiming::GetMaxSteps`
  (`ceil(rate * 2 / 15)`, at most 64), the time the default cap of 8 covers at 60:

  | `FixedRate` | Step | Most steps per update |
  | --- | --- | --- |
  | 30 | 1/30 s | 4 |
  | 60 | 1/60 s | 8 |
  | 120 | 1/120 s | 16 |
  | 240 | 1/240 s | 32 |

  So a frame of up to 133 ms drops no time at any rate, where 240 steps/s with a scene's 8 would drop time on every frame
  longer than 33 ms. A program without `IProjectSettings` (tools, tests, a version-4 manifest) runs each scene's own step.
  The scene's own values stay stored (`scene.setSettings` and the Inspector still change them) and apply again when the
  project's rate is `Scene`. At 60, a default scene runs bit for bit as it does at `Scene` (`Scene.Timing` checks it).
- **Hand-over, on the main thread**, exactly where the collision layers are taken ([Collision layers](#collision-layers)):
  `Scene::ApplyProjectTiming()` (`ProjectSceneTiming::Find`: parsed again only when the provider's version changes, with
  a value version that changes only when the rate does) runs in `SceneAsset::TakePreparedScene` and `CreateScene`,
  `SceneLoadRequest::TakeScene`, when the editor adopts a scene (`EditorContext::AdoptProjectLayers`: `scene.new` and
  the recovery's new scene take the rate only there), when a project opens or closes, and after every change of the project's settings, its undo and redo
  (`EditorContext::ApplyProjectLayers`: the edited scene and the running one, which steps at a new rate from its next
  update; the accumulator holds seconds, so the remainder carries over). `Scene::Copy` keeps the rate; it is never saved.
- **Interpolation.** The section's second field, the Bool `Interpolation` (default on), lets running scenes draw what
  their fixed steps move between its last two poses ([Interpolation](#interpolation)); `ApplyProjectTiming` takes it with
  the rate (the value's version changes when either field does), turning it off empties the scene's interpolated set, and
  `Scene::Copy` carries it, so a play copy keeps the project's choice. Values stored without it read as on.
- **Readers.** Code reads the step through `Scene::GetFixedTimestep()` and the cap through `Scene::GetMaxFixedSteps()`,
  never from `SceneSettings`: the fixed loop, `GameRuntime`'s `LimitToFixedSteps` (`KeepEveryFixedStep`), scripts'
  `Time::GetFixedDeltaTime`, physics' effective contact stiffness, audio's motion and the input commands' durations in
  seconds all do. `Scene::GetProjectFixedRate()` says whether the project sets it.
- **What tools report.** `scene.info` and `scene.setSettings` return `settings.fixedRate`: `{stepsPerSecond,
  fixedTimestep, maxFixedSteps, source}` (`project` or `scene`), beside the stored `fixedTimestep` and
  `maxFixedStepsPerFrame`; `scene.setSettings` stores a changed step or cap under a project rate and warns that the rate
  overrides it. `input.*` durations in `seconds` count in the active scene's step, also before play starts (the edited
  scene's, the step play will run). The Inspector's Physics section shows "<n> steps/s (project)", draws the Fixed
  Timestep and Max Steps per Frame rows inactive with the reason (probes `Inspector.Scene.FixedTimestep.Inactive`,
  `Inspector.Scene.MaxFixedStepsPerFrame.Inactive`) and links the Timing page under the collision layers'
  (`Inspector.FixedRate`, `Inspector.FixedRate.Open`). The settings window draws the section with its generic page.
- **Not a cure for jitter.** With `Interpolation` off a higher rate halves the step-to-step motion a character moving
  above the step rate shows, but does not remove it: that is drawing fixed poses between steps, which drawing
  interpolated poses solves ([Interpolation](#interpolation)). With it on (the default) a higher rate halves the half step
  of latency interpolation adds.
- **Tests.** `Scene.Timing` (precedence, reset, no provider, copies and a change while running, 60 against a default
  scene, the section's validation, every hand-over), `Runtime.Game` (240 steps/s keeps every step of long frames),
  `Editor.Commands` (`project.setSettings`, `scene.info`, the warning, the contact stiffness at 30, undo), `Editor.Input`,
  `Editor.UI.Inspector` and the feature project, which sets 60 over its scene's 0.02 s.

### Input actions

A game's input actions are one set, the project section `Input.Actions` (`Input/InputActionSet`): an asset would load
asynchronously, and the game UI navigates from its first frame. The Input layer holds the model, the grammar and the
evaluation (`Input/InputActions`); it includes only Core. `RegisterInputModule` (`Input/InputRegistration.cpp`) registers the
section; the composition root runs it first, and Input is a module every engine has (it cannot be excluded).

- **Model.** `InputActionSet { Maps }`, `InputActionMap { Name, Enabled, Actions }` (`Enabled`: when the game starts),
  `InputAction { Name, Kind, Bindings, DeadZone }`; `Kind` is `Button`, `Axis` (one value, -1 to 1) or `Vector2` (+Y up).
  Names are 1 to 64 ASCII letters, digits, spaces, `_`, `-` and `.`, without a leading or trailing space; map names are
  unique in the set and action names in their map, ignoring case. At most 32 maps, 256 actions (the UI map's six
  included) and 8 bindings per action; a set at every limit is about 220 KB compact, inside the section's 512 KiB.
  `InputActionSet::FromJson` is the section's `Read` (then `ToJson`): it refuses a bad name, kind, dead zone (0 to 0.9),
  binding or unknown member with the reason and adds the reserved UI map where it is missing.
- **Names.** An action is named `<Map>/<Action>`, or by its bare name when no other map has an action of that name
  (`FindAction`; ignoring case). An ambiguous bare name is refused naming every match ("'Left' is ambiguous:
  Gameplay/Left, UI/Left"), so a game's `Left` never mixes with the UI map's.
- **Bindings** (`InputBinding::Parse`/`ToString`, one grammar for the project file, commands, scripts and the players'
  file, at most 96 bytes): `Key/<key>`, `Mouse/<button>`, `Gamepad/<button>` (InputNames' names; gamepad bindings read
  every gamepad), `Gamepad/<axis>` (whole), `Gamepad/<axis>+` or `-` (half; triggers only `+`), `Gamepad/LeftStick` and
  `RightStick`, and the composites `1D:<negative>,<positive>` and `2D:<up>,<down>,<left>,<right>` of button-like controls
  (keys, mouse and gamepad buttons, half axes). Button takes button-like controls; Axis those, whole axes and 1D
  composites; Vector2 sticks and 2D composites (`FitsKind`). No modifiers or chords; mouse motion and scroll stay on the
  raw API.
- **Evaluation.** `InputActions` (static, main thread, like `Input`) evaluates the set once per input frame:
  `InputActions::Update()` runs in Application's Input stage after `ProcessEvents`, and evaluates only when
  `Input::GetFrameIndex()` advanced, so Pressed and Released last one input frame and survive suspended (paused) frames,
  as keys' do. It reads bindings through the gameplay queries, so the game UI's keyboard and pointer capture hide them. A
  Button is down while any binding is (half axes from 0.5 until below 0.35, per gamepad; a press and release within a
  frame reports both); an Axis takes the binding of the largest magnitude (buttons 1, half axes their value), a Vector2
  the largest length (2D composites normalized: a diagonal has length 1); both apply the action's dead zone (default
  0.15, by length, rescaled as the script SDK's `GetGamepadStick`) and are down from 0.5 until below 0.35. Enabling or
  disabling a map applies from the next input frame on; an action held when its map is disabled reports Released in that
  frame, as a key let go would (a script waiting for the release to end a charge is never left waiting), and its map's
  actions read as up after it. Each `Update` first compares `IProjectSettings::GetVersion()` and reads the set again when it
  changed, keeping the state of actions that keep their qualified name, so an edit reaches a running game in its next
  frame without pressing held actions again; without a provider or a section the default set (the UI map) applies, so
  every program evaluates the UI map. The compiled form is flat arrays; `Perf.Input.Actions256` measures 256 actions of
  4 bindings. Queries by name hash the name; code that reads the same actions every update keeps their indices
  (`FindIndex`, valid until `GetVersion` changes; `GetStateAt`) and skips updates while `GetStateVersion` is unchanged and
  nothing is held, as `UIActionState` does: every scene updates its UI, also without a canvas
  (`Perf.Scene.IdlePlayFrame1M`).
- **In-process loops.** Code that starts input frames itself (the feature test's `PlayFeatureScene`, tests that drive
  actions) calls `InputActions::Update()` where Application does, after `Input::BeginFrame` and its simulated input, and
  provides `IProjectSettings` when it runs a project. `Input::Reset` resets the actions too (`InputActions::Reset`).
- **Sessions.** `InputActions::ResetSession` drops what a game session leaves (map enables back to the set's, the players'
  bindings, simulated actions, a capture): `EditorContext` calls it when play starts and stops and loads the players'
  bindings at play start; `GameRuntime` loads them when it opens and resets the session when it ends.
- **Players' bindings.** `SetBindings` replaces an action's list for the players (validated by its kind; an empty list
  unbinds it), `ResetBindings` restores the project's (an empty name: every action). `SaveBindings` writes them, when the
  game decides (a rebinding menu closing), to `<IGameSaves directory>/InputBindings.json`
  (`{"Strata": {"Format": "InputBindings", "Version": 1}, "Actions": {"Gameplay/Jump": ["Key/Space"]}}`, keys always
  map-qualified; `InputPlayerBindings`), atomically, outside `SaveFiles`' `*.save` names, so `Game::ListSaveFiles` never
  lists it (the players' graphics options are kept beside it the same way, `GraphicsOptions.json`: [Quality
  settings](#quality-settings)). `LoadBindings` reads at most 64 KiB and forgives per entry: unknown actions and bindings their kind cannot use
  are dropped with one warning, and a file that is no bindings file is ignored with a warning (the project's bindings
  apply). `ReadSavedBindings` reads the file as `LoadBindings` would apply it, without applying or warning, and
  `DeleteSavedBindings` removes it.
- **The UI map.** Every set has the map `UI` with the Buttons `Submit`, `Cancel`, `Up`, `Down`, `Left` and `Right`, which
  the game UI navigates with (`UIActionState`, [UI input](#ui-input)); their defaults
  (`InputActionSet::GetDefaultUIActions`) are Enter, keypad Enter, Space and A; Escape and B; the arrows, the d-pad and the
  left stick's halves. `Read` adds a missing UI map or action with its defaults and refuses another kind; their bindings
  can change, their names, kinds and map cannot. The map may hold a game's own actions too. Text fields keep their
  hard-coded Enter, keypad Enter and Escape (text editing, not navigation).
- **Editing.** `inputActions.setMap {map, rename?, remove?, enabled?}` adds an unknown map or changes, renames or removes
  one; `inputActions.setAction {action, map?, rename?, remove?, kind?, deadZone?, bindings?}` adds an unknown action (to the
  map its qualified name or `map` names) or changes, renames, moves (`map`) or removes one, `bindings` replacing the whole
  list. Both are Edit commands of the `settings` toolset, check parameters first (names, binding texts and kinds, with the
  parameter named) and the whole set through the section's `Read`, and record one project step (`ChangeProjectSection`; the
  default set is no section); the UI map refuses renames and removal, its six actions renames, moves, removal and other
  kinds. While playing, the running game reads the change in its next frame; a map's `Enabled` applies from the next
  session. The Input Actions page (`UI/InputActionsPage`) lists the maps (the UI map marked as the game UI's navigation;
  the selected one's name, enable at start and removal) and the selected map's actions (name, kind, dead zone, bindings
  as chips with remove buttons, "+" to add one from lists of controls, composites part by part; the UI map's actions
  "Used by game UI navigation"), one command per edit, refused with the reason while the project is not ready; probe keys
  under `ProjectSettings.Input.Actions.` (`Summary`, `PlayerBindings`, `ResetPlayerBindings`, `Map.<i>`, `AddMap`,
  `MapName`, `MapEnabled`, `RemoveMap`, `AddAction`,
  `Action.<a>.Name|Reserved|Remove|Kind|DeadZone|Binding.<b>|RemoveBinding.<b>|AddBinding|CaptureBinding|PlayerBindings`,
  `AddBinding.Shape`, `AddBinding.Part.<p>`, `AddBinding.Capture.<p>`, `AddBinding.Add`, `Capture`, `Capture.Cancel`,
  `Error`).
- **Binding by pressing.** A row's capture button binds the next key, mouse button or gamepad control pressed at once (a
  Button's or an Axis'; a Vector2 takes sticks and 2D composites), and the binding popup's capture button fills in a part
  the same way; the listening line counts down its 10 s and has a Cancel button. The page runs it through
  `UI/BindingCapture` (`InputActions::BeginCapture` for an owner), which `EditorLayer` calls at the start of its UI each
  frame, before any shortcut: it ends a capture that timed out or whose owner did not ask after it during the last frame
  (another map shown, the popup closed, the window gone), and while one runs, and after it until every key is up, it
  takes every keyboard and gamepad key from ImGui (`SetKeyOwner` with `LockUntilRelease`, which ImGui keeps for a key
  pressed in the next frame before its navigation reads it), so the captured key runs no shortcut, no navigation and no
  widget (Ctrl captured, then Z, is no undo). The capture hears the mouse too: a press on its Cancel button cancels, and a
  mouse press it captured clicks nothing (`BeginFrame` collects the binding and locks the mouse buttons until released
  before any window sees the press: the viewport would pick with it). It reads the devices, so it works while play is
  paused.
- **Players' bindings in the editor.** Play mode loads the players' file from the project's `.strata/Saves` at every
  start, so a session that saved bindings would silently override later edits of those actions.
  `EditorContext::GetPlayerBindings` reports the bindings that replace the project's (while playing the running game's,
  saved or not; otherwise the file's, read again when play starts or stops, the project or its actions change, or the
  bindings are reset); the page marks those actions ("In play", with the players' bindings) and offers "Reset Player
  Bindings": `inputActions.resetPlayerBindings` (Session, `settings` toolset) deletes the file through
  `InputActions::DeleteSavedBindings` and, while playing, restores the project's bindings in the running game, returning
  the actions reset. The players' graphics options work the same way ([Quality settings](#quality-settings)):
  `EditorContext::GetPlayerGraphicsOptions` (and `GetPlayerGraphicsProblem`, a refused or partly dropped file) reports
  what replaces the project's Graphics Quality in play, read again when play starts or stops, the project changes, the
  running game's options change (`GameGraphicsService::GetVersion`) or they are reset; the Graphics Quality page shows a
  banner and "Player" pills for them with "Reset Player Options": `graphics.resetPlayerOptions` (Session, `settings`
  toolset) deletes `GraphicsOptions.json` and, while playing, drops the running game's choices, returning the options
  reset. `editor.status`' `game.graphics` reports the preset and value in effect, each field's source (`project`,
  `player`, `commandLine`), the players' options, the file and its problem.
- **Simulated actions** (`SimulateAction`, `ReleaseAllSimulated`, `ClearSimulated`): held down from the next input frame,
  whatever the bindings, with a value (Button: 1); for tools that play the game.
- **Capture** (`BeginCapture(InputCaptureDevices)`, `TakeCapturedBinding`, `CancelCapture`): listens for the next control
  that goes down on the devices given (keys, mouse buttons, gamepad buttons, an axis beyond 0.5 from rest as its half),
  comparing the raw state (`Input::IsRawKeyDown` and friends: whether or not input is enabled) at every `Update` call, also
  while input frames are suspended, so it works while play is paused. While it listens every action reads as up, and the
  control it took stays up for actions until an input frame went by with it released, so the captured press triggers
  no action, also when it was pressed and released while play was paused (Input keeps those transitions for the game's next
  input frame). Meanwhile `GetCapturedControl` names it for code that reads the devices: the game's UI presses no widget
  with a left button captured (a rebinding menu's button under the pointer would start the capture again), while
  `Input::IsKeyPressed` and the other device reads report it as any press. There is one capture, which a later `BeginCapture` replaces, so code sharing it (the editor's page, a
  game's rebinding menu) keeps the number its own got (`GetCaptureId`) and takes or cancels only while it is still that:
  `UI/BindingCapture` ends its capture without a binding when a game's replaced it. `GetCapturedBinding` reads the binding
  without taking it (the script host copies it into a buffer only once it fits).
- **Scripts** read and rebind actions by name (`StrataScript/Input.h`; host functions `InputIsActionDown` to
  `InputSaveBindings`, appended to ABI version 1): `Input::IsActionDown`, `IsActionPressed`, `IsActionReleased`,
  `GetActionValue` (a Button's x is 1 while down, an Axis' x its value) and `GetActionAxis`, `SetActionMapEnabled` and
  `IsActionMapEnabled` (nullopt for an unknown map: an answer, not misuse), `GetActionBindings`, `SetActionBindings`,
  `ResetActionBindings` (without a name: every action) and `SaveBindings`, which the game calls when its rebinding menu
  closes. Bindings cross the ABI as text, each followed by `'\n'` (the last one's optional on the way in; empty text
  unbinds); the host refuses the whole list, changing nothing, when one is no binding or one the action's kind cannot use.
  Unknown and ambiguous names, refused lists, unreadable text and a missing save directory are misuse: reported through
  `ScriptSystem::ReportProblem`, which logs each message once per script and entity, with failure values. A rebinding
  menu's "press a control" is the capture (host functions `InputBeginBindingCapture`, `InputPollBindingCapture`,
  `InputCancelBindingCapture`, appended after them, with the ABI's `StrataScriptInputDevices` bits): `Input::BeginBindingCapture(InputDevices)`,
  `PollBindingCapture` (the binding once, nullopt while it listens) and `CancelBindingCapture`. The scripts' capture is
  `ScriptSystem::GetBindingCapture` (its `InputActions::GetCaptureId`): they poll and cancel only it, never one the editor
  started meanwhile, and play stopping cancels it while it listens, since every action reads as up meanwhile. Devices
  that are no combination of the three bits are misuse. Tests: `Scripting.InputActions` (the API module's
  `InputActionScripts.cpp`); the feature scripts' `InputFeatures` rebinds, saves and resets around the simulated press,
  and captures the mouse button pressed.

### Preferences

The person's preferences are the registry's *user* sections (`SettingsScope::User`): the editor's own (the external
editor, `Editor.ExternalEditor`, the interface, `Editor.Interface`, the frame rate, `Editor.FrameRate`, and the Scene view's
navigation, `Editor.Navigation`), registered by `EditorPreferences::RegisterSections` in the editor's `Extra`
registration (and the tests'), and any a module registers. They hold for every project and never reach a game.

- **The store.** `Editor/EditorPreferences` keeps them in `<user data>/Strata/Preferences.json`
  (`EditorPreferences::GetDefaultFile`, found with `Platform::FindUserDataDirectory`, so never in a shared temporary
  folder): `{ "Strata": { "Format": "Preferences", "Version": 1 }, "Settings": { "<Id>": { "Version": n, "Value": ... } } }`,
  the project file's envelope. It is read once, when the editor starts, through `Platform::ReadTrustedFile` (at most
  64 KiB, `c_MaxFileBytes`: the preferences name a program the editor runs, so a file others could have written is not
  read) and written through `Platform::WritePrivateFile` by its own `SettingsFileWriter`, in the background like the
  project file. A file that cannot be read (too large, not trusted, not JSON) is ignored with a warning and replaced by
  the next change. A later editor's file (a later format) is ignored too but left as it is, so that editor keeps its
  preferences: `GetReadOnlyReason` (`preferences.get`'s `readOnly`) says why, and `preferences.set`, `preferences.save`
  and `script.setExternalEditor` refuse. A stored value its section refuses keeps its stored value (its default
  applies, the warning and `preferences.get`'s `problem` say why) and sections no registered section claims are written
  back as they were read. `Set` validates through the section (`SettingsSection::Validate`) and refuses a change the file could not
  hold. A failed write keeps the change in memory and is reported (an error in the log, a notification,
  `preferences.get`'s `fileState` and `fileError`); `preferences.save` writes again, and `editor.quit` refuses meanwhile
  unless forced ([No silent data loss](#no-silent-data-loss)). `EditorContextSpecification::PreferencesFile` names the
  file; empty, as in tests, keeps the preferences in memory.
- **The import.** 0.5.0 kept the external editor as the top-level `"ExternalEditor"` of
  `<user data>/Strata/EditorSettings.json` (`EditorContextSpecification::EditorSettingsFile`), which every editor version
  on the machine shares. While `Preferences.json` does not exist, the store imports that value once (read only, checked
  by the section) and writes `Preferences.json` at once, so later starts read only it: a 0.5.0 editor on the same
  machine keeps its own setting, and what it writes later changes nothing here. Nothing to import writes nothing.
- **Commands.** `preferences.get` (Query, session results) describes every user section like `project.settings` does,
  with `unclaimed`, `file`, `fileState`, `fileError` and `readOnly`; `preferences.set {section, value | reset: true}` (Session)
  validates the whole value first and changes nothing when it is refused; `preferences.save` (Session, deferred) writes
  the file and answers once it is written. Preference changes are not undo steps: they are the person's environment,
  not the project's content (`project.setSettings` refuses a user section, `preferences.set` a project section).
- **The window.** File > Preferences... (also from the launcher, where docked panels are not drawn) opens
  `UI/PreferencesDialog`, a modal dialog drawn by `EditorLayer` (`EditorShell::ShowPreferencesDialog`, `editor.showDialog
  {dialog: "preferences", section?}`) with the same list and pages as the Project Settings panel
  ([Settings pages](#settings-pages)); its edits run `preferences.set` and apply at once.
- **The external editor.** `ExternalEditorLauncher` reads and writes its command through the store (the section's value
  `{ "Command": ... }`); `STRATA_EXTERNAL_EDITOR` still wins. The section checks the template's form only; whether its
  program is there depends on the machine and the PATH the editor started with, so `script.setExternalEditor` (and the
  External Editor page) check that when the person sets one.
- **The frame rate.** `Editor.FrameRate` (`Editor/EditorFrameRate`, a simple section on the generic page, version 1)
  holds `IdleAfterSeconds` (0-3600, default 0.5; 0 never idles), `IdleFrameRate` (60, 30, 20, 15, 10 or 5; default 30),
  `UnfocusedIdleFrameRate` (60, 30, 15, 10 or 5; default 10) and `ActiveFrameRate` (Unlimited or 240, 165, 144, 120, 90 or 60;
  default Unlimited): 0.7.0's behavior by default. `EditorFrameRate::GetPolicy` reads it into a `Policy` whenever the
  preferences' version changes, never per frame. No rate under 5 is offered: `FramePacer` sleeps without waking on input.
  Not called an idle timeout anywhere: `--idle-timeout` closes a headless editor without clients.
- **The interface scale.** `Editor.Interface` (`Editor/EditorInterface`, a simple section on the generic page) holds
  `Scale`, a percentage of the automatic UI scale: `Automatic` (100%), `75%`, `90%`, `110%`, `125%`, `150%`, `175%` or
  `200%`. Whenever the preferences' version changes (and on the first frame) `EditorLayer` gives the factor to the host
  (`EditorHost::SetUIScaleFactor`), which gives it to `ImGuiLayer::SetContentScaleFactor`: the UI scale is the content
  scale times the factor (clamped to `c_MinScale`..`c_MaxScale`), so the choice holds on every display, and
  `--ui-scale`'s override (`SetContentScaleOverride`) wins over it for its session. The factor sizes the editor, not the
  game: the game's content scale in play mode is the UI scale without it (`EditorHost::GetDisplayUIScale`,
  `ImGuiLayer::GetDisplayUIScale`), so the person's choice does not resize a canvas of constant physical size.
- **Navigation.** `Editor.Navigation` (`Editor/EditorNavigation`, a simple section on the generic page) holds Blender's
  options with Blender's defaults: `ZoomToMousePosition` (false; the wheel dollies toward the point under the cursor,
  `EditorCamera::DollyToward`), `OrbitAroundSelection` (false; an orbit drag turns around the center of the selection's
  bounds as they were when it started, `OrbitAround`) and `AutoPerspective` (true; the axis keys and the view menu turn a
  perspective view orthographic). `ViewportPanel` reads `EditorNavigation::GetOptions` whenever the preferences' version
  changes and passes them as `EditorCameraInput::ZoomPoint` and `OrbitPivot`. Commands do not follow them (`camera.set`
  does the same for everyone), nor do the layouts' axis views, which are orthographic as Blender's quad view is.

## Asset pipeline

### Asset files

- A project's assets are the files under its asset directory (`Assets/`). Each file has a sidecar
  `<file>.meta` (JSON: handle + import settings) that is committed with it; moving or renaming must go
  through `EditorAssetManager::MoveAsset` or `MoveFolder` (or move the `.meta` along) so the handle survives, and the
  editor deletes through `MoveToTrash`/`RestoreFromTrash`. Code that lists folders or asks what uses an asset reads the
  manager's indexes (`GetFolders`, `GetAssetsInFolder`, `GetReferencers`), rebuilt views only when `GetChangeVersion`
  changed; never walk the disk or parse documents per frame.
- Scene, prefab and model documents stream (Architecture.md, "Scene documents"): code that writes one goes through
  `SceneDocumentWriter` (`Write` for scenes, `WritePrototype` for prototypes, `WriteJson` to lay out a document edited as
  JSON), and code that reads one goes through `SceneDocumentReader` with an `EntitySink`: `SceneBuilder` into a scene
  (`SceneSerializer::DeserializeText`), `EntityPrototypeBuilder` into a prototype, or a sink of its own that keeps what
  it needs of each entity. Never parse a whole document into a DOM (a million entities' DOM takes gigabytes and blocks
  cancellation); `SceneSerializer::Serialize`/`Deserialize` and snapshots are for small documents (undo, the clipboard,
  commands). A sink that can take entities prepared in parallel implements `ReadPrepared`; the reader's results must not
  depend on the path, which `Scene.Documents` checks for every sink. Exports put the documents into packs cooked
  (`CookedScene`, Architecture.md "Scene documents"): a component whose extra data is not JSON-only gives it a binary
  form (`ComponentInfoBuilder::ExtraBinary`, read back as its JSON form reads), every change of the cooked format extends
  the corruption tests of `CookedSceneTests.cpp` (truncation at every byte, bit flips of the header and table, huge counts
  with the checksums rewritten), and a `PropertyType` added gets its binary form in `Reflection/PropertyBinary` (a
  `static_assert` fails the build until it has one).

### Importers

- glTF models: `BaseColorFactorsAreSRGB` (off by default, inactive without Import Materials) decodes base color factors an
  exporter wrote as sRGB bytes (Kenney's kits) to the linear values glTF expects; the alpha stays. Importer version 11.
- Importers (`Asset/AssetImporter.h`, built-ins in `Asset/AssetImporters.cpp`) turn source files into
  the stored form, cached per handle in `<project>/.strata/Cache` (derived data, never committed). A
  cached import is redone when the source content, the import settings, the importer's `GetVersion()`
  or another file the import read change — **bump the version whenever an importer's output format
  changes.** Importers read files other than their source only through `ReadImportDependency`, which
  confines reads to the asset directory and records the file as a dependency. An importer with settings describes every
  one in `GetSettingsProperties` (one `ImportSettingsBuilder` entry each: type, default, range or choices, tooltip;
  choices show in words, "NormalMap" as "Normal Map", and `PowerOfTwoLimit` makes a size limit a choice of "No limit" or
  a power of two), matching the keys of `GetDefaultSettings`; the asset inspector draws them and
  `asset.setImportSettings` validates against them (`NormalizeImportSettings`), so a new setting is one entry there. A
  setting that other settings can leave without effect says so in `GetInactiveReason` (the inspector then shows it
  disabled, with the reason).
  Editors re-import in the background (`EditorAssetManager::SetImportSettingsInBackground`, `ReimportAssetInBackground`,
  `IsImportPending`); the blocking forms are for tools and tests. The editor also opens projects with their imports in the
  background (`Scan(ScanImports::InBackground)`, `EditorContextSpecification::ImportInBackground`; tests and scripted runs
  scan blocking, so every asset is imported when the project is open): a load of an asset whose first import is still
  running waits for it instead of failing (`AssetManagerBase::IsAwaitingImport`, `ResumeLoadsAwaitingImport`; frames apply
  finished imports, and a wait before the first frame, `EditorContext::WaitForSceneLoad`, applies them itself:
  `EditorAssetManager::WaitForImportProgress`).
  **Nothing in the editor waits for a background import** (only `WaitForImports` and `BuildAssetPack`, for tools and
  tests): imports are cancelled instead. Closing the project, opening another and quitting cancel them all
  (`EditorAssetManager::Close`); moving, deleting or re-importing an asset, new settings and file changes cancel only that
  asset's import (replaced at once where it is still wanted). A cancelled import stores nothing, and its job uses only
  what it shares with the manager (`BackgroundWork`), so nothing waits for it to stop. Importers check
  `ImportContext::IsCancelled` between pieces of work that take milliseconds (a new importer with long loops must too;
  the texture cooker checks per block) and read project files through `ReadImportSource`/`ReadImportDependency` (under the
  manager's file lock, nothing once cancelled). Docs/Architecture.md, "Cancelling imports". `asset.import` never imports
  in a frame either (`EditorAssetManager::ImportExternal`: copies on an I/O job, imports in the background, rolls back
  failed items, logs a failure once; `CancelExternalImport` ends one that is still copying, a copy not started never
  running and what a started one wrote, with the .meta files its preparation wrote, taken back before the import
  finishes, while the file watcher still leaves those files alone; callers wait for `ExternalImport::GetCopyJob` before
  they change or remove the sources); an importer whose files name others (a glTF's buffers and images) lists them in
  `FindExternalFiles` (with `ReadsExternalFiles`), so the copy brings them along, and messages that can quote file bytes
  are made valid UTF-8 (`StringUtils::MakeValidUTF8`).
  **Registering and applying touch no file on the main thread.** A scan prepares every file on jobs
  (`EditorAssetManager::BeginScan`: `.meta` files read once and written by the job when missing or given a new handle,
  cached imports checked against the records store, documents' references found, unused cache files removed), and
  `Update` only inserts what was prepared, in slices of about a millisecond (`AssetRegistrationOptions`). Import outcomes
  carry what applying them needs (`ImportOutcome::StoredSize`, `SubAssetStoredSizes`), and cache files that become unused
  are removed by an I/O job (`RemoveCacheFilesLater`). New code on these paths keeps it so: the main thread reads no
  `.meta`, stats no cache file and writes no record (records go through `ImportRecordStore`, whose writer is an I/O job);
  tests check with `FileSystem::GetThreadOperationCount`.
  **Imports take memory by their estimates.** Background imports start only while their estimates fit the import memory
  budget (Docs/Architecture.md, "Import memory admission"). An importer whose imports take much more (or much less) than
  four times their source's size overrides `AssetImporter::EstimateImportMemory`, which sees the source's first
  `c_AssetPrefixHeadBytes`, its size and its settings (`ImportEstimateSource`), and reads more of the source or of the
  files it names through `ReadEstimateBytes` (files inside the asset directory only) where the head does not tell: decode
  only headers, never the source, and read the files a source names (a model's images) by their headers too. An estimate changes no
  import output, so it bumps no `GetVersion()`. Editor code imports through the background forms, which wait for room
  without holding a thread; the blocking forms wait on theirs (tools and tests).

### Engine-native assets, sub-assets and built-in assets

- Engine-native assets (`.stscene`, `.stprefab`, `.stmat`, `.stanimator`, `.stworld`) are JSON documents with a
  `{ "Strata": { "Format": ..., "Version": ... } }` header, stored as-is. Their loaders validate fully;
  JSON entry points are named `FromJson`, byte entry points `Deserialize`.
- Importers may produce sub-assets (e.g. meshes of a model); their handles are derived from the parent
  handle and a stable key (`DeriveSubAssetHandle`), so they are stable across re-imports and machines.
- Built-in assets (primitive meshes, default material) have fixed handles 1–255 (`BuiltinAssets`) and
  exist in every asset manager.

### Asset packs

- Shipped games read asset packs (`.stpak`, `AssetPack`, version 2: entries 4 KiB-aligned, cut into 256 KiB
  zstd-compressed blocks with CRC-32C checksums (stored as they are when compression saves less than an eighth, and then
  read straight into place), read by byte range through one shared `FileReader`, with dependency and
  mesh bounds tables; version 1 packs still load) through `RuntimeAssetManager`, which mounts the game's pack and then
  the manifest's `PatchPacks` (later entries replace earlier ones by handle). The editor plans them
  (`EditorAssetManager::PlanAssetPack`: ordered by first use from the start scene; with pruning only what the scenes and
  `Export.AlwaysInclude` use) and writes them with `AssetPackWriter` (tooling: games link only zstd's decompressor).
  Pack readers validate everything before trusting it: extend the corruption tests (`StrataTests/src/Asset/AssetPackTests.cpp`)
  with every format change.

### References and bounds

- **References and bounds:** `AssetManagerBase::GetDependencies` and `GetBounds` answer from what the asset pipeline
  recorded (import records, version 2; engine-native assets have records of their own) and from packs' tables, the same
  in the editor and in games. `AssetDependencies::Scan` reads documents (asset properties of every registered component,
  script fields of asset type, material texture maps); importers add what their stored form does not show
  (`ImportResult::References`, e.g. a glTF mesh's materials) and mesh bounds (`Bounds`). A new asset property is found
  automatically; a new document type or a stored form with references needs `AssetDependencies::Scan` or the importer to
  record them (the project's settings name theirs through their sections: [Project settings](#project-settings)) (each valid handle once, never the asset itself: `AssetManagerBase::NormalizeReferences`, which code that
  compares scanned references with recorded ones uses too). Reads of requested assets other than scenes, prefabs and
  models prefetch their direct dependencies (only into the budgets' headroom beside what is on its way and a window of
  loads in flight, never evicting, not chaining: a finalizer must not request what an asset that arrives only prefetched
  references, `AssetFinalizeContext::Prefetched`, and its dependencies are prefetched once something requests it);
  loading screens pin what using an asset needs with `RequestLoadWithDependencies` (`AssetGroupRequest`: progress by
  bytes, cancel; its closure stops at other scenes, `AssetClosureScope::Load`: a level that names the next one does not
  load it), or a group they chose with `RequestLoadGroup` (scene loads take a pool's share of the closure only when all
  of it fits in the budget's room, estimated by what first loads read, a texture's mip tail while loads read prefixes
  (`AssetManagerBase::EstimateFirstLoadBytes`), and leave it to what the scene draws otherwise, `SceneLoader`).

### Textures

- **Textures** cook to GPU block-compressed formats by default ([Docs/Architecture.md](Architecture.md), "Texture
  cooking"): `TextureImporter::ChooseFormat` picks BC7 (color, sRGB, and linear data of several channels; at
  `"Quality": "Fast"` opaque color is BC1), BC5 (normal maps), BC4 (one-channel data, marked `Grayscale`: sampled as
  `(r, r, r, 1)`; opaque data whose color channels are equal everywhere, a library's roughness map saved as RGB, is stored
  as one channel too) or RGBA16F (HDR) unless the settings say `"Compression": "Uncompressed"`. BC7 is encoded by Strata's
  own encoder (`Asset/BC7Encoder`, written from the format's definition in `Renderer/BC7Format.h`, which the decoder
  shares; its tests compare every block it stores with the decoder), BC1, BC3, BC4 and BC5 by the vendored stb_dxt.
  Mips are filtered with a Mitchell filter; the cooked `STTX` version 2 stores the levels smallest first
  so the mip tail is one range after the header. Never compute texture sizes from bytes per pixel: use `GetMipByteSize`
  (whole 4x4 blocks) and `GetTextureFormatInfo`; read cooked data through `ParseCookedTexture`, which validates it. A
  change to the cooked output bumps the importers' versions (`TextureImporter` and `GltfImporter`). Devices without BC
  support get the blocks decoded at load time (`Texture::IsBlockCompressionSupported`, `BlockCompression`).
- **An HDR sky's sun** (`Asset/HDRSun.h`, AssetPipeline layer: pure functions over the decoded floats, in the mapping
  `DirectionToEquirect` samples): `Find` takes the brightest texel, the sky around it (the median luminance 3 to 6
  degrees away; the whole map's for maps too coarse to have such texels), refuses a peak under 8 times that sky, and
  takes the texels connected to the peak (wrapping at the seam and over the poles) at least 4 times as bright as the sky,
  within 1.5 degrees of their center: their illuminance per channel (radiance times solid angle), light-weighted
  direction, color and angular size, and whether the peak is flat (a quarter of them within 1% of it: clipped in the
  file, so the light is a lower bound). A threshold this low takes the disk's partly covered edge texels and its glow,
  which a removal would otherwise leave as a bright ring. `Remove` fills those texels from the ones around them (at most
  as bright as the threshold), each weighted by the inverse square of its distance. `TextureImportSettings::RemoveSun`
  (HDR only; inactive otherwise) runs both on stb's floats before the resize and the half-float clamp and warns when
  there is no sun; off, the cooked bytes are those of 0.5.0 (`TextureImporter` stays at version 5). Adding a key to an
  importer's defaults changes every asset's merged settings, so each of its assets imports once more in a project opened
  by the new build (the records hash the merged settings). `lighting.extractSun` (Editor, "Commands by group") turns the
  sun into a directional light.

### Residency

- **Residency** ([Docs/Architecture.md](Architecture.md), "Streaming and residency"): memory is bounded by budgets
  per pool (`AssetResidencyBudgets`: GPU textures 50% and GPU buffers 15% of the device's memory budget, CPU unlimited;
  128 MiB of loads in flight, 16 MiB and 4 ms of finalization per frame with 2 ms of upload steps, 32 MiB of upload
  staging), and the least
  recently requested assets of a pool over budget are evicted. Hold `AssetHandle`s across frames, not `Ref`s, and
  request what you use every frame you use it (`GetAsset`): a held `Ref` keeps an asset from being evicted (it would
  free nothing), so it defeats the budget. Pin what gameplay must keep whether or not it is used
  (`AssetManagerBase::Pin`, `AssetPin`; scripts: `Assets::RequestLoad` until `Assets::Release`). Code that keeps an
  asset's data alive in other objects reports it (`Asset::IsDataShared`). A cache that keeps data derived from an asset
  while the asset is evicted (the render scene's mesh layouts) checks, on the asset's content changes, whether the
  source's revision is still the one its data came from (`AssetManagerBase::GetSourceRevisions`): evictions keep it,
  `ReloadAsset` (a reimport) changes it and announces that even when nothing is loaded. Never block on a load; scene
  owners trim what only the previous scene used after a switch (`AssetManagerBase::ScheduleTrim`, sparing what the new
  scene's load brought in, `SceneLoadRequest::GetAssets`).

### Adding an asset type

- Adding an asset type: an `Asset` subclass with a cooked/serialized form, a loader registered by the
  registration function of the module that owns the type (e.g. `RegisterRendererModule`; it takes the stored bytes over
  with `AssetLoadData::TakeBytes` when the asset keeps them, instead of copying them), an importer if it comes from
  external files (`RegisterAssetPipeline`), `GetMemoryUsage` reporting what it holds in each pool once finalized (and
  `GetFinalizedMemoryUsage` when finalizing moves data between pools), and tests for round trips and corrupt data
  (every loader must reject truncated or garbage bytes without crashing). A loader whose decoding takes long (documents of
  many entities) asks `AssetLoadData::IsCancelled` every few milliseconds of work and gives up, returning no asset, once
  it is true: the load was cancelled or replaced, or the manager is closing (scene loads pass it to
  `SceneReadOptions::IsCancelled`, so a cancelled `SceneLoadRequest` or a closing editor ends the read at once). GPU uploads in `FinalizeOnMainThread` go in
  steps of at most `c_AssetUploadStepBytes` within the context's budget (`AssetFinalizeContext`,
  `AssetFinalizeResult::Pending`) and report their bytes; never upload an unbounded amount in one call. They record into
  `AssetFinalizeContext::Upload` (the renderer's assets downcast it with `RendererUploadContext::From`): the asset layer
  knows no graphics API (`Architecture.Layering` refuses NVRHI and Vulkan headers there). An asset that can be partly
  resident registers a prefix function (`AssetLoaderRegistry::RegisterPrefix`: its loader then gets partial data,
  `AssetLoadData::IsPartial`), reads the rest by range (`AssetManagerBase::RequestRange`, polled), reports memory it gains
  or drops without being replaced (`AssetManagerBase::UpdateMemoryUsage`) and its levels (`Asset::GetDetailLevels`); the
  work a module does for every manager each frame is an `AssetManagerExtension` (registry filled by the module's
  registration function).
- A type whose documents or stored form reference other assets records those references
  ([References and bounds](#references-and-bounds)): pruned exports, the delete checks and dependency prefetches know
  an asset's references only from those records. An importer that makes sub-assets derives their handles with
  `DeriveSubAssetHandle` ([Engine-native assets, sub-assets and built-in
  assets](#engine-native-assets-sub-assets-and-built-in-assets)).

### Mip streaming

- **Mip streaming** ([Docs/Architecture.md](Architecture.md), "Streaming and residency", Mip streaming): a texture's
  first load holds its header and the levels up to 32x32 (its resident tail), and each manager's `TextureStreamer` raises
  and drops its levels to what the views drew it at (`SceneRenderer` reports after every frame the loaded texture maps it
  resolved, `GetVisibleTextures`, so reports look nothing up: texel density where each surface is nearest the camera,
  from the meshes' `Submesh::UVDensity` and the instances' scales, not the size of their bounds, worked out only for
  draws of textured materials; `RequestLevel` for other uses in a frame, `TextureStreamer::Hold` to keep a texture whole
  across frames nothing draws it in; a texture only requested, `GetAsset`, keeps what its first load holds, and thumbnails
  do not even load it: they read its cooked mip tail by byte range, `ThumbnailCache`). Under a
  texture budget the most needed textures come first: the less needed give up their finest levels
  (`LevelsDroppedForBudget`), and what does not fit gets the finest level that does. A texture's GPU texture and
  bindless slot change when its levels do: resolve the slot every frame (`Texture::GetBindlessSlot`), never cache it;
  material data names a texture by its texture table index instead (`Texture::GetTableIndex`, stable for the texture's
  life; its entry follows the slot, with the minimum level of detail of levels fading in). Levels nothing needs drop
  after 30 s (`TextureStreamer::SetIdleDropSeconds`) or under budget pressure, and raised levels fade in over
  `TextureTable::c_FadeInSeconds`; material textures are sampled only through `SampleMaterialTexture`
  (`Include/MaterialTextures.slang`), which applies the fade.
  Renderers and tests that compare exact pixels set `SceneRendererSpecification::TextureStreaming = false` (every level,
  pending until resident); tests of whole-asset residency turn the manager's partial loads off
  (`AssetManagerBase::SetPartialLoads(false)`). Tests that watch levels drop shorten the idle drop time and wait by the
  clock; tests that compare a streamed texture's pixels wait until `TextureTable::GetFadeCount()` is 0.

## Scripting

Game logic is C++ script classes compiled into a **script module**: a shared library built against
`StrataScriptCore` only (it never links the engine). The engine loads it through `ScriptEngine`; playing scenes run
their Script components through the built-in "Scripting" scene system (`ScriptSystem`, not created in simulate mode).
Writing scripts is described in `.claude/skills/strata-scripting/SKILL.md`.

| Where | What |
| --- | --- |
| `StrataScriptCore/Include/StrataScript/ScriptABI.h` | The versioned C ABI: host API table, module/class/field descriptors, values. |
| `StrataScriptCore/Include/StrataScript/*.h` | Header-only C++ SDK (`StrataScript.h` includes all): `Script`, `Entity`, `Scene`, `Assets`, `Input` (keyboard, mouse, gamepads, the cursor mode), `Time`, `Log`, `RigidBody` and `Physics` (bodies, queries and collision layers; `Collision` for the contact callbacks of `Script`), `CharacterController` (walking, jumping, ground state), `AudioSource` and `Audio`, `Animator` (states, parameters, joints; `OnAnimationEvent` of `Script`), `Game` (quit, scene loads and their progress, the window's mode, resolution and vsync, save files), `SubScene` (additive scenes), `ST_SCRIPT_CLASS`/`ST_SCRIPT_FIELD`. |
| `StrataScriptCore/Source/ScriptModuleEntry.cpp` | The module entry points, compiled into every module by `strata_add_script_module()`. |
| `StrataScriptCore/CMake/` | `strata_add_script_module()` and the package game projects use (`StrataScriptCoreConfig.cmake`). |
| `Strata/src/Strata/Scripting/` | `ScriptEngine` (module, hot reload, faults, watchdog), `ScriptModule` (loading, validation, guarded calls), `ScriptSystem` (instances and lifecycle), `ScriptHostAPI` (the host table), `ScriptValue` (value conversion). |
| `StrataTests/Scripts/`, `StrataTests/src/Scripting/` | Test modules (API, reload V1/V2, faults, invalid modules) and the `Scripting.*` suites. |
| `StrataTests/FeatureTest/Scripts/`, `StrataTests/src/FeatureTest/` | The feature test's script module (the whole SDK in a real scene) and its runners (see [Testing](#testing)). |

### Gameplay API

Gameplay API (host functions appended to ABI version 1 and wrapped by the SDK; the skill has an overview with recipes):

- Physics: `RigidBody` (velocities, forces, impulses, `Teleport`) and `Physics` (raycasts, overlaps) go through the scene
  services the scene's `PhysicsSystem` offers (`IBodyMotionQuery`, `IBodyControl`, `IPhysicsQueries`), also in `OnCreate`:
  scenes start every system before the scripts (`SceneSystem::OnRuntimeStarted`). `Physics::SetLayersCollide`,
  `GetLayersCollide` and `GetLayerIndex` read and change the playing scene's copy of the project's collision layers
  (`Scene::GetPhysicsLayers`, [Collision layers](#collision-layers); physics applies a change before its next step, and it
  lasts for that scene). Contacts reach scripts as
  `OnCollisionEnter/Exit` and `OnTriggerEnter/Exit` (class descriptor callbacks taking a `StrataScriptCollision`):
  `ScriptSystem` listens to the scene's `ICollisionEventSource` while it runs and calls the scripts of both entities,
  skipping removed, disabled and not yet started instances; contacts begin only for active entities, and each instance
  that got an Enter gets its Exit, also after its entity was deactivated.
- Character controllers: `CharacterController` (`Move`, `Jump`, `Teleport`, the ground state) goes through the scene's
  `ICharacterControl` (the `PhysicsSystem`, see Docs/Architecture.md, "Engine modules", Physics). A controller is an entity
  with an enabled `CharacterControllerComponent` and no `RigidBodyComponent`; its contacts reach the scripts like a body's.
- Audio: `AudioSource` and `Audio` go through the scene's `IAudioPlayback` (the `AudioSystem`); without it (simulate mode)
  the calls fail. The master volume belongs to the engine (the engine service `IAudioOutput`), so it works in any scene.
- Animation: `Animator` (`Entity::GetAnimator`: play and cross-fade states, play clips, parameters, speed, the current
  state, joint transforms; host functions `AnimatorPlay` to `AnimatorGetJointTransform`, appended to ABI version 1 after
  scene streaming's; the graph parameters `SetVector`, `SetID`, `SetTarget`, `SetJointTarget` and `ClearTarget`, host
  functions `AnimatorSetVector` to `AnimatorSetJointTarget`, appended after `ResetInterpolation`) goes through the
  scene's `IAnimatorControl` (the `AnimationSystem`); without it (simulate mode) the calls fail. Events of controller
  states reach the scripts of the animator's entity as `OnAnimationEvent(name)` (a class descriptor callback taking a
  `StrataScriptString`): `ScriptSystem` listens to the scene's `IAnimationEventSource` while it runs, and calls only
  scripts of active entities. Commands a script gives before the controller has loaded apply once it has
  (`GetCurrentState` reports the waiting state).
- Game flow: `Game::Quit`, `LoadScene` and `ReloadScene` set `Scene::RequestQuit`/`RequestSceneLoad`, which the scene's owner
  honors after the frame (see [Editor](#editor)); while the next scene loads, `Game::GetSceneLoadProgress` reads the
  progress the owner sets (`Scene::GetSceneLoadProgress`, negative without a switch).
- Scene streaming (host functions `LoadSceneAdditive`, `UnloadSubScene`, `IsSubSceneLoaded`, `GetSceneLoadProgress`,
  `GetAssetLoadProgress` and `InstantiateMany`, appended to ABI version 1 in that order): `Scene::LoadAdditive` loads a
  scene asset into the playing scene (`Scene::LoadSubScene`) and returns a `SubScene` (`IsLoaded`, `Unload`: the
  sub-scene leaves the game at once and its entities are destroyed over the next frames, `Scene::UnloadSubScene`);
  `Assets::GetLoadProgress` requests what using an asset needs (its dependency closure without other scenes it names)
  and returns the share of its bytes in
  (`ScriptSystem::GetAssetLoadProgress`: pinned like `RequestLoad` until `Assets::Release`; at 1 a prefab's instance draws
  complete in its first frame); `Scene::InstantiateMany` makes one instance of a prefab or model per transform in one call
  (`EntityTemplate::InstantiateMany`, 16 floats per transform across the ABI).
- Input: gamepads (`Input::IsGamepadConnected`, `IsGamepadButtonDown/Pressed/Released`, `GetGamepadAxis` and
  `GetGamepadStick` with dead zones) and the cursor (`Input::SetCursorMode`: Normal, Hidden, Locked for mouse look, which
  `Input::SetGameCursorMode` applies while the game has the input; play mode stopping gives it back). `Input::GetTypedText`
  (host function `GetTypedText`) reads the frame's typed text. The project's input actions: `Input::IsActionDown` to
  `SaveBindings` and the binding capture, `BeginBindingCapture` to `CancelBindingCapture` (host functions
  `InputIsActionDown` to `InputCancelBindingCapture`, [Input actions](#input-actions)). Gameplay and the game UI read every
  control a player could want to change through input actions, not fixed keys or gamepad buttons, so players can rebind
  it (the Third-Person sample's `Gameplay` map and the skills' examples show how; the other samples still read devices);
  device reads stay for what no player rebinds (mouse look, text entry, a debug key). Only `InputActions` touches the
  players' bindings file (`SaveBindings`, `LoadBindings`, `DeleteSavedBindings`): scripts' save files cannot name it and
  editor code goes through those functions.
- Game UI (host functions `UIGetText` to `UIIsActionDown`, then `GetUnscaledDeltaTime`, `GetRealTime` and
  `GetTypedText`, appended to ABI version 1 after `PhysicsGetLayerIndex`): `UIElement` (`Entity::GetUI`: text, image,
  color, interactability, a slider's or toggle's value, the focus) and `UI` (the focus, `IsPointerOverUI`, the UI
  actions) go through the scene's `IUIControl` (the GameUI module's `GameUISystem`); without it the calls fail. Values
  set this way raise no events. The widgets' events reach the scripts as `OnUIClick(widget)`, `OnUIValueChanged(widget,
  value)`, `OnUIFocusChanged(widget, focused)` and `OnUISubmit(widget)` (an input field's Enter; class descriptor
  callbacks after `OnAnimationEvent`, `OnUISubmit` last, each read only when the descriptor's `StructSize` covers it,
  taking the widget's id): `ScriptSystem` listens to the scene's `IUIEvents` while it runs and calls the scripts of the
  widget's entity, then those of its event target when that names another entity, skipping removed, disabled and not yet
  started instances. The UI system updates before the scripts, so the events of a frame arrive before its `OnUpdate`.
  `Time::GetUnscaledDeltaTime` and `GetRealTime` (`Scene::GetUnscaledDeltaTime`, `GetUnscaledTime`) go on at time scale
  0. The SDK's class `UI` and helpers named like engine classes are checked only inside script modules: no engine,
  editor or test translation unit includes the SDK's C++ headers (`Architecture.ScriptSDK`).
- The game's shell belongs to the program running it, through engine services (`Core/EngineServices.h`, provided while it
  runs the game with `EngineServices::ScopedProvider`): `Game::SetWindowMode`, `SetResolution`, `SetVSync` and
  `GetWindowSize` go to `IGameWindow` (StrataRuntime's `GameWindowService` applies them after the frame; the editor's
  `EditorGameWindow` only records them for `editor.status` and the Game view's notice), save files (`Game::WriteSaveFile`,
  `ReadSaveFile`/`ReadSaveText`, `DeleteSaveFile`, `ListSaveFiles`) to `IGameSaves` (`<user data>/<Game>/Saves` in a
  shipped game, `<project>/.strata/Saves` in the editor). Save names are checked in the engine before any path is formed
  (`SaveFiles::ValidateName`: no separators, no "..", no device names) and writes are atomic. Code that runs a game
  in-process (tests, tools) provides both and `IGameGraphics` (a `GameGraphicsService`), or the calls fail and are
  reported, and provides `IProjectSettings` when it runs a project and calls `InputActions::Update()` after its frame's
  input ([Input actions](#input-actions)).
- Graphics options (`StrataScript/Graphics.h`; host functions `GraphicsGetOptionCount` to `GraphicsSaveOptions`): a
  game's options menu reads and sets the players' graphics options through `IGameGraphics` ([Quality
  settings](#quality-settings), "Players' options"): the options are `Renderer.Quality`'s fields of type Bool, Int, Float
  and Enum, by name ignoring case, in field order ("Preset" first). `Graphics::Options` and `FindOption` describe them
  (title, description, range, choices, the source of the value in effect), `Get<T>` reads the value in effect (a
  Choice as its name), `Set` sets the player's choice (Bool, Int, Float or Int for a Float, a choice by its name: a
  number is never a choice, since choices are reordered between versions), `GetPreset`, `SetPreset` and
  `GetPresetName` wrap "Preset" (`QualityPreset`, the order of its choices, which `Scripting.Graphics` checks),
  `Reset` removes a choice (empty: every one) and `Save` writes them to the players' file for the next run (explicitly:
  the game decides when a choice is final). Options are numbered only to enumerate; reads and writes go by name, so rows
  a later engine adds reach scripts without new functions. Only `GameGraphicsService` touches `GraphicsOptions.json`.
- Host function order: the character controller, gamepad, cursor, window, save file and collision layer functions
  (`CharacterMove` to `PhysicsGetLayerIndex`) are appended to ABI version 1 after the Animator functions, then wave 4's
  world streaming functions (`WorldRequestCellsAround` to `WorldIsLayerEnabled`), then wave 6's input action functions
  (`InputIsActionDown` to `InputSaveBindings`, then the capture's `InputBeginBindingCapture` to
  `InputCancelBindingCapture`), then wave 7's graphics options (`GraphicsGetOptionCount` to `GraphicsSaveOptions`), then
  wave 8's interpolation functions (`GetStepAlpha` to `ResetInterpolation`), then wave 9's graph parameters
  (`AnimatorSetVector` to `AnimatorSetJointTarget`).
- Drawn poses: `Time::GetStepAlpha`, `TransformComponent::GetDrawnPosition`, `GetDrawnRotation` (between the last two
  fixed poses while the scene interpolates, else the world pose; read them in `OnLateUpdate` to follow a moving body)
  and `ResetInterpolation` (after moving an entity far by setting its transform in `OnFixedUpdate`)
  ([Interpolation](#interpolation)).
- World streaming: `World::RequestCellsAround` (a `WorldCellRequest`, released with `Release`), `IsLoadedAround`,
  `SetLayerEnabled` and `IsLayerEnabled` (`StrataScript/World.h`) go through the scene service `IWorldStreaming` the
  World system offers in every running scene; in a scene that streams no world (`IWorldStreaming::IsStreaming` false)
  every call fails and is reported once. Requests are temporary sources at priority 100 that last until released or play
  stops; an unknown layer is an answer for `IsLayerEnabled` (nullopt) and misuse for `SetLayerEnabled` (reported).
- Assets: `Assets::RequestLoad` pins the asset for the playing scene (`ScriptSystem::RequestAsset`; never evicted to meet
  memory budgets, see [Asset pipeline](#asset-pipeline), "Residency") until `Assets::Release` (host function
  `ReleaseAsset`, appended to ABI version 1) or the end of play; requests do not add up.
- `Random`, `Timer` and `KeyRepeat` (`StrataScript/Gameplay.h`) run entirely in the module. The engine has classes named
  `Random` and `Timer` too, so SDK helpers are tested inside a script module, never in an engine translation unit (that
  would violate the one-definition rule).

### ABI rules

ABI rules:

- Only plain C data crosses the boundary: strings as (pointer, size) UTF-8, entities and assets as 64-bit UUIDs, math
  as float arrays (quaternions x, y, z, w), booleans as `bool`. No STL types, no engine types, no exceptions: the SDK
  catches every exception in the module and reports it through `ReportException` (the instance is disabled).
- The module description (`StrataScriptModuleAPI`) is the only extensible struct a module writes into engine memory:
  the engine announces its size in `StructSize`, the module writes at most that much and reports its own size
  (`Detail::WriteModuleAPI`), so modules of a newer SDK with appended members load into older engines safely. The
  opposite direction, an extensible struct in module memory the engine fills, is `StrataScriptGraphicsOptionInfo`
  (`GraphicsDescribeOption`): the module gives its capacity in `StructSize`, the engine writes at most that much (and at
  most its own struct) and sets `StructSize` to the bytes it filled, refusing a capacity below the first version's 80
  bytes; the module reads a member only when `ST_SCRIPT_HAS_MEMBER` covers it. The frozen structs
  (`StrataScriptRaycastHit`, `StrataScriptCharacterState`) stay frozen: they carry no size.
- Every call into module code goes through `ScriptModule` (`CrashGuard`), including loading and unloading the library.
  Module memory (descriptors, strings) is read only inside guarded calls; copy it into locals of the guarded lambda,
  then move the complete result out, so a fault can never leave engine objects half-written.
- Host functions (`ScriptHostAPI.cpp`) wrap their body in `HostCall` (no exception may unwind into the module), start
  with `ResolveContext` (rejects null/stale contexts, other threads, calls outside script callbacks and calls from a
  crashed module), report misuse with `ScriptSystem::ReportProblem` and return a failure value instead of asserting.
- Script code must never run while engine state it could invalidate is in use: entity destruction requested by scripts
  goes through `ScriptSystem::DestroyEntity`, removed instances are flagged and destroyed at the next sync point, and
  `Scene` defers destruction while systems run (`SceneSystem::OnEntityDestroying` lets systems react first).

### Adding a host function

Adding a host function (or a module callback):

1. Append it at the **end** of `StrataScriptHostAPI` (callbacks: `StrataScriptClassDesc`) with a comment. Never insert,
   reorder or remove members; that is an incompatible change.
2. Implement it in `ScriptHostAPI.cpp` as `Host<Name>` and append `X(<Name>)` to `ST_SCRIPT_HOST_FUNCTIONS` there,
   which assigns it in `CreateHostAPI()` with a call counter (a `static_assert` fails the build until the list matches
   the struct). Callbacks: `ScriptModule` reads them only when the descriptor's `StructSize` covers them, see
   `ST_SCRIPT_HAS_MEMBER`.
3. Wrap it in the SDK. Functions appended after an ABI version's initial set are optional for modules: check
   `ST_SCRIPT_HAS_MEMBER(StrataScriptHostAPI, host, Name) && host->Name` and degrade gracefully (the SDK's
   `ST_SCRIPT_DETAIL_HOST_WITH(Name)`, in `StrataScript/Host.h`, returns the table only then).
4. Exercise it in the API test module (`StrataTests/Scripts/API`), test it in `StrataTests/src/Scripting/`, and call it
   from the feature scripts (`StrataTests/FeatureTest/Scripts`): the feature test fails while a host function or a
   public SDK function is never used there.
5. Appending keeps `ST_SCRIPT_ABI_VERSION`. Any incompatible change (signature, meaning, struct layout of
   `StrataScriptValue`/`StrataScriptTransform`/`StrataScriptString`, removals) bumps it; the engine then refuses older
   modules with a clear error. On a bump, move the SDK's baseline check in `Detail::LoadModule` to the new version's
   last host function.

### Building and loading scripts

Building and loading scripts:

- Inside this repository: `strata_add_script_module(<Target> SOURCE_DIR <dir>)` (or `SOURCES`). Game projects build
  their `Scripts/` folder through the package:
  ```cmake
  cmake_minimum_required(VERSION 3.25)
  project(MyGameScripts CXX)
  find_package(StrataScriptCore CONFIG REQUIRED PATHS "<engine>/StrataScriptCore/CMake" NO_DEFAULT_PATH)
  strata_add_script_module(MyGameScripts SOURCE_DIR Scripts)
  ```
  Use the engine's compiler and configuration (the package defines Dist with the Release flags, like the engine;
  multi-config generators get it added to `CMAKE_CONFIGURATION_TYPES`). The module is `<Name>.dll`/`.so`/`.dylib`
  (`ScriptEngine::GetModuleFileName`).
- **Project scripts.** A project's scripts live in its script directory (`ProjectScriptSettings::SourceDirectory`,
  "Scripts"), whose `CMakeLists.txt` builds every `.cpp`/`.h` below it into the module `ModuleName` (stored in the
  `.stproj`, version 2: `"Scripts": {"SourceDirectory", "ModuleName"}`; version 1 files derive the name from the project
  name, `Project::MakeScriptModuleName`). Folders whose names start with '.' and build trees (folders holding a
  `CMakeCache.txt`) below it are neither compiled (`strata_add_script_module` leaves them out of its glob) nor watched
  (`ListScriptSources` and `StampScriptSources` skip them), so the module and the editor agree on its files.
  `project.create` writes that `CMakeLists.txt`, an example script and `CMakePresets.json` for IDEs
  (`Editor/ScriptProject.cpp`; `script.init` adds them to older projects; the presets carry the toolchain below and
  `STRATA_ENGINE_DIR`, are rewritten when Strata wrote them and the toolchain changed, and a `.gitignore` beside them
  keeps them out of version control: `UpdateScriptCMakePresets`); project text only goes into comments, and projects
  reject names and directories with control characters on load and save. `script.create` writes a new class
  (`MakeScriptSource`: only the validated class and field names go into the code, `ValidateNewScriptClass` refuses names
  the project's scripts or the SDK declare). The editor builds the scripts with
  `script.build` (`ScriptBuilder`, `Editor/ScriptBuild.cpp`): CMake configures `<project>/.strata/Scripts/Build` with the
  toolchain the engine was configured with (generator, platform, toolset, compiler, configuration and this checkout as
  `STRATA_ENGINE_DIR`, baked into `Editor/ScriptBuildConfig.h` at configure time; CMake is the engine's, else `cmake` on
  PATH) and builds the module into `<project>/.strata/Scripts/Bin`, in child processes polled once per frame (never
  blocking). An installed editor (`StrataInstall.json` beside its executables, `FindEngineInstallation`,
  `ScriptBuildSettings::Detect`) builds against the installation's SDK, and its first build finds a toolchain on the
  machine instead (`ScriptBuildSettings::FindToolchain`, `ResolveScriptToolchain` in `Editor/ScriptToolchain`, on an I/O
  job: phase `FindingToolchain`; later builds keep it while its files exist), as does an editor whose baked tools are
  gone (the compiler counts only for generators that are given one: a Visual Studio update replaces the versioned
  directory of `cl.exe`): Visual Studio 2022 17.10+ or 2026 with the C++ tools (vswhere, `CMAKE_GENERATOR_INSTANCE`) and
  a CMake 3.25+ that knows its generator on Windows (read from `cmake -E capabilities`, `ParseCMakeCapabilities`, never
  inferred from the version: Visual Studio 2026's own CMake 4.1.2-msvc8 knows it, CMake's 4.1 releases do not), the
  system compiler, Ninja or Make and CMake 3.25+ on Linux and macOS (modules only
  cross the C ABI, so another compiler of the platform builds them as well). Without one the build fails with what to
  install (its first diagnostic, which the Problems panel and the notification show; `script.status` -> `toolchain` says
  what the next build uses). The configure step only runs when the build tree is new, the toolchain changed (the tree is
  then removed and made again) or files were added to, removed from or renamed in the script directory (configured again
  where it is: the tree's stamp, `StrataScriptBuild.json`, holds the sorted list of the files it was configured with,
  taken from the `StampScriptSources` listing `EditorContext` passes to `ScriptBuilder::Start`; a listing cut short
  configures every build). A Visual Studio build compiles the projects as they were configured, even when the module's
  `CONFIGURE_DEPENDS` globs find new files during it, so a class New Script added would otherwise be missing from the
  module after one build. Generators that can (Ninja, Makefiles) write `compile_commands.json`. With a Visual Studio
  generator a project whose build tree would be too deep builds in the per-user build directory instead
  (`ResolveScriptBuildLocation`: `<user data>/Strata/Builds/<hash of the project directory>`, created private;
  `STRATA_SCRIPT_BUILDS_DIR` overrides the root, tests set it), and the build's log says why: MSBuild's file tracker
  cannot create its logs at paths over 259 characters, which lie up to 104 characters below the build tree (more for
  module names over about 40 characters), and fails with errors that do not name the cause
  (`CheckScriptBuildPathLength`). Only a project too deep for both is refused before anything runs, naming a shorter
  folder by its real path.
  Output is streamed to the log; errors are parsed into file/line/message diagnostics (MSVC, GCC, Clang, the GNU, Apple
  and MSVC linkers, CMake; failures with only summary lines report the end of the log). One build runs at a time: a
  second request fails until the running one finished. Cancelling a build (also by closing the project or the editor)
  ends every process it started (`ProcessSpecification::TerminateTree`: a job object on Windows, a process group on
  POSIX).

### The editor's script engine

- **The editor's script engine:** `EditorContext` owns a `ScriptEngine` per open project (active while it is open and
  set active again when play starts), loads the project's built module when the project opens (warning, once the scan of
  the project's scene and prefab files on an I/O thread found one that attaches a script, when the scripts are not built:
  `DoScenesUseScripts`; a new project's unused example is no reason to warn), keeps hot reload on for modules rebuilt
  outside the editor, and calls `Update()` once per frame before the scene. A successful `script.build` loads the module,
  or reloads it when it changed (hot reload while playing; the file watcher is paused during editor builds so the module
  reloads once). **Play builds first:** `play.start` (and the toolbar's Play, through the runner) builds the scripts when
  the sources of the script directory changed since the module was built (compared with what the editor's last successful
  build compiled while the module is still the file it left, so builds that leave the module unchanged settle it and
  removed files count; for a module built elsewhere, a source newer than it), or the module is not loaded while scenes use
  scripts (`GetPlayBuildReason`; never for a module loaded with `script.load`), waits for a build that runs, and plays
  once the build succeeded; a failed build fails `play.start` with its first diagnostics and asks the UI for the Problems
  panel (`RequestProblemsPanel`), a cancelled one fails it as `Cancelled`; `play.start {build: false}` plays what is
  loaded. While a scene is being opened `play.start` fails at once, before it builds anything. A crash while playing
  stops play mode and
  logs the class, callback and entity, and where it happened once symbolization (a job) finished (see Scripting,
  "Contained"); `play.start` then fails until the module is rebuilt (a successful build loads a crashed module again even
  when it did not change) or reloaded. `script.load {path}` runs another module file (tests use in-tree modules this
  way).

### Scripts of exported games

- **Exported games:** `project.export` writes the module the editor runs next to the game (the loaded module's file,
  verified against the digest taken when it was loaded, `EditorContext::ReadRunningScriptModule`; plus its PDB except
  in Dist builds or with `includeScriptSymbols: false`) and names it in the `.stgame` manifest (version 2,
  `"ScriptModule"`; version 1 manifests load without scripts). It refuses while a script build runs, when the module
  file changed since it was loaded (`script.reload` or `script.build` first), and when scenes or prefabs attach scripts
  but no module is loaded. `GameRuntime` loads the module (no hot reload) and makes its engine active before the start
  scene plays. A script crash disables the scripts for the session (`GameRuntime::GetScriptFault`): a headless
  `StrataRuntime` exits with code 2, a windowed one keeps running and logs it.

### Hosting modules and hot reload

- The host: `ScriptEngine::LoadModule(path)`, `ScriptEngine::SetActive(engine)` before scenes start playing,
  `SetHotReloadEnabled(true)` (before loading) and `Update()` once per frame (outside scene updates) for hot reload. With
  hot reload the module runs from a private copy in a directory only the user can modify
  (`Platform::GetUserRuntimeDirectory`; one directory per process, removed with its last copy; the process holds a
  `FileLock` in it while it runs, so other sessions remove only directories whose owner is gone), so the build can
  overwrite the original at any time; without it (shipped games) the module loads in place. A file that is already
  loaded (a reload, another engine) is always loaded from a copy, because loading it again would share the running
  module's state. A failed (re)load keeps the running module. Poll `IsFaulted()`/`GetFault()` to stop play mode after a
  crash; reloading clears the fault.
- Shared libraries a module links against: on Windows they are found next to the module file, also when it runs from a
  copy (the original's directory is searched, never the current directory or PATH). On Linux and macOS the loader
  resolves them through the module's RUNPATH: CMake's default (absolute) build RPATH works, but `$ORIGIN` /
  `@loader_path` name the directory of the file actually loaded, which is the private copy's directory under hot reload.
- Hot reload during play snapshots every instance's fields, deletes the instances (no `OnDestroy`), loads the new
  module, recreates the instances, restores fields that still exist with the same name and type and calls `OnReload`
  (not `OnCreate`). Classes that disappeared lose their instances; new classes start normally.

### Crash locations and containment

- **Crash locations:** `CrashGuard` records the faulting instruction and, on Windows x64, its callers' return addresses
  (unwound from the exception's context, `CrashInfo::Stack`; no walk after a stack overflow). `ScriptModule` names each
  frame's module at once (`Symbolizer::Describe`) and resolves the module's own frames on a job (`Symbolizer::Resolve`:
  DbgHelp reads the PDB beside the module as it was built, also for hot-reload copies, serialized, with the calls the
  compiler inlined at each address as frames of their own before it, `ScriptCodeLocation::Inlined`; on Linux the ELF
  symbol table and on macOS dladdr give the function, never file or line). `ScriptFault::Location` is the first frame of
  the module with a source that is not C runtime or SDK entry code (in optimized builds too the line that ran, not the
  call of the function it was inlined into), `Stack` the frames; `Symbolized` says the job
  finished (`ScriptModule::GetFault` merges its result). `script.status`, the Console (a click opens the line), the
  Problems panel and the play-stop log show them. Script modules write a PDB in every configuration
  (`strata_add_script_module`), and GCC and Clang compile them with `-g` in every configuration too: the editor builds
  scripts in its own configuration (a released editor in Release; Dist takes Release's flags), and a debugger binds a
  breakpoint in a script only where the module has debug information (DWARF in the ELF module; on macOS the module's
  debug map names the objects that hold it). `Scripting.Module` reads the built test module for it without a debugger
  (`Tests::FindModuleDebugInformation`: a CodeView record and its PDB, `.debug_info`, a `__DWARF` segment or `N_OSO`
  stabs).
- Contained: access violations, division by zero, stack overflow, C++ exceptions escaping module code and, on Windows,
  `abort()` (also from a failed `assert()` and from `std::terminate`: modules turn it into
  `ST_SCRIPT_ABORT_EXCEPTION_CODE` through a SIGABRT handler `ScriptModuleEntry.cpp` installs in their static C
  runtime before the module's own static initializers run; an abort in one of those fails the load). On Linux and
  macOS `abort()` is reported on stderr and ends the process: the C library also aborts on heap corruption while it
  holds allocator locks, and jumping out would leave them locked (the next allocation would hang).
- Limitations: native code cannot be preempted (an infinite loop blocks the main thread; `SetWatchdogTimeout` reports
  long calls); a crash inside a module's static initializers or destructors fails the load or abandons the library (the
  Windows loader contains it itself; elsewhere it is reported), but may make the process crash when it exits, and
  outside Windows may leave the platform loader in an undefined state (the engine logs that a restart is recommended
  and loads that file only from copies until then, so the loader never hands out the broken library again); after
  `std::terminate` the C++ runtime keeps the abandoned exception; stray writes into engine memory are not detected;
  memory of instances abandoned after a crash is leaked. Not contained (the process
  ends): Windows fail-fast terminations (`__fastfail`: `/GS` buffer overrun checks, C runtime invalid-parameter
  failures, heap corruption the system detects), `abort()` in Windows modules with a dynamically linked C runtime
  (`/MD`) or without the SDK's entry points (`NO_SDK_ENTRY`), and calls that end the process (`exit`,
  `TerminateProcess`).

## Audio

`Strata/src/Strata/Audio/` holds `AudioEngine` (the miniaudio mixer, output device and listener), `AudioClip` (sound data,
decoded or streamed; `AudioClipAsset` is its asset), `AudioSource` (a voice with volume, pitch, looping and 3D settings)
and `AudioSystem`, the built-in "Audio" scene system.

- **Initialization:** the Audio engine module (`Audio/AudioModule`, which the editor and the runtime list) initializes
  the `AudioEngine` and shuts it down after the layers and the job system, so editor play mode and exported games
  produce sound without further setup. Headless runs (`--headless`, the editor's `--no-gpu`) pass
  `AudioModuleSpecification::NullDevice`, and machines without an output device fall back to it: they mix without a
  device, which the module advances by the frame time (`AudioEngine::AdvanceNullDevice`), so sounds still progress and
  end. Tests initialize the null device themselves and pull the mix with `AudioEngine::ReadFrames` to
  measure levels (`StrataTests/src/Audio/AudioTestUtils.h`).
- **Scenes:** `AudioSystem` runs in Play mode only (not in Simulate mode) and updates in `OnLateUpdate`, after scripts,
  animation and physics (soft constraints: whichever the engine has). Every active entity with an `AudioSourceComponent`
  owns an `AudioSource`, released when the component, the entity or its activity goes away. Clips load asynchronously
  and start once ready (`PlayOnStart` or `Play`). Component values are compared with the applied ones every frame, so
  plain field writes apply without a signal. Spatial sources follow their world transform; their velocity (Doppler) is
  their rigid body's, or else derived from their moves. The listener is the first active `AudioListenerComponent` in
  hierarchy order, else the primary camera. Pausing the scene (`Scene::SetPaused`, which calls
  `SceneSystem::OnPausedChanged`) pauses its sound; stopping it releases every voice.
- **Gameplay API:** `AudioSystem::Play`, `Pause`, `Stop`, `IsPlaying`, `Seek` and `GetPlaybackPosition` per entity,
  `PlayOneShot`/`PlayOneShotAt` by clip handle and the engine-wide master volume. Game code goes through the system rather
  than `AudioEngine` directly, so that its sounds pause and stop with the scene. Scripts reach the same API through the SDK's
  `AudioSource` (`Entity::GetAudioSource`) and `Audio` (`StrataScript/Audio.h`).
- **Observing sound:** `AudioSystem::GetVoices` lists every source and one-shot (entity, clip, volume, pitch, playing,
  paused, waiting, looping, spatial, position, seconds), and `AudioSystemStats` counts the one-shots played and dropped
  (beyond `c_MaxOneShots`, the oldest is cut off; a clip that waited longer than `c_MaxOneShotClipWait`; a clip that cannot
  play): each drop logs a warning naming the clip and the reason, at most once per clip per second. The editor's
  `audio.state` (play mode only, `Editor/Commands/AudioCommands.cpp`) reports them with the listener and the master volume,
  so tools hear a game without a sound card.

## Animation

`Strata/src/Strata/Animation/` holds the assets `Skeleton`, `AnimationClip`, `AnimationClipSetup` (`.stclip`) and
`AnimationController` (`.stanimator`), `AnimatorInstance` (one animator's playback of a version 1 controller, no scene),
the animation graph (`Graph/`, `IK/`: version 2 controllers) and `AnimationSystem`, the built-in "Animation" scene
system (Play only, after Scripting and before Physics). How it all works: Docs/Architecture.md, "Animation"; how people
build a character's graph in the editor: [Manual/Animation.md](Manual/Animation.md).

A controller is one of two kinds. **Version 1** is a table of states (a clip each), parameters and transitions, played by
`AnimatorInstance`; it stays for the controllers games already have, and `animation.upgradeController` turns one into a
graph. **Version 2** is an animation graph, Strata's port of Esoterica's: everything a character needs (blends, layers,
masks, state machines, synchronized feet, events from clip setups, IK) is a graph, and new characters use one. The
subsections below go from the inside out: the document and the runtime contract ([Animation
graphs](#animation-graphs)), then the node families ([Clips, parameters and blends](#clips-parameters-and-blends),
[Value nodes, cached poses, events and root motion](#value-nodes-cached-poses-events-and-root-motion), [State
machines](#state-machines), [Blends, layers and masks](#blends-layers-and-masks)), the clips' events and sync tracks
([Animation clip setups](#animation-clip-setups)), IK after physics ([Animation IK](#animation-ik)), how the scene system
runs graphs, scripts drive them and the editor previews them ([Graphs in the Animation
system](#graphs-in-the-animation-system)),
and a whole character built through commands ([A character's graph: the Third-Person
robot](#a-characters-graph-the-third-person-robot)). The commands and the graph editor are in the Editor section's
[Animation commands](#animation-commands). The rules every part keeps:

- **Poses are not entities.** An `AnimatorComponent` (skeleton, controller or clip, speed, loop, play on start, root
  motion, culling mode) owns a pose in the system; meshes follow it through a `SkinComponent` naming the animator, other
  entities through an `AttachToJointComponent`. Never create entities per joint or write joint transforms into the
  scene: a character's joints must add no transform changes. The glTF importer follows this (joints with content only).
- **Through scene services:** the renderer reads poses through `ISkinningPoses` and reports what it drew; scripts and
  other modules use `IAnimatorControl` and `IAnimationEventSource` (`Scene/SceneServices.h`). Only the Engine and
  AssetPipeline layers include Animation.
- **Evaluation is parallel and deterministic:** jobs write only their animator's record (they read the registry and the
  asset sets, never write them; what needs the main thread, such as new asset sets or requests, is queued for it);
  everything that changes the scene (root motion, attachments, events) happens on the main thread afterwards, animator by
  animator. Keep it that way: a test compares runs with different thread counts bit for bit.
- **Root motion** moves entities only in `AnimationSystem::ApplyRootMotion` (signaled through the transform contract); on
  an entity with a character controller the controller walks the move instead (`ICharacterControl::AddCharacterMotion`,
  colliding as it walks) and only the turn is written.
- **Culling:** `WhenVisible` animators skip their pose while no renderer reports them (`ISkinningPoses::ReportVisible`:
  a mesh they skin in view, or its shadow on what the view shows); time, transitions, events and root motion go on. They
  publish their reach with the pose (`SkeletonPose::Reach`, where their clips take the joints), which bounds their meshes
  too, so a frozen pose never hides an animator from the view that would pose it. An animator that skins no mesh but
  places attachments poses every update. Code that needs a pose of a skipped animator (a joint transform) gets its latest
  pose. A renderer learns when it drew a pose older than its animator's time (`ReportVisible` returns it,
  `SceneRendererStats::StalePoses`), and the system poses such an animator for the next frame, also while the scene is
  paused (`SceneSystem::OnPausedUpdate`, which paused frames call instead of the updates): `viewport.capture` renders
  again until it shows the pose of the moment.

### Animation graphs

An animation controller of version 2 (`.stanimator`, the same `AssetType::AnimationController`) holds an animation graph,
Strata's port of Esoterica's (commit c99a946; MIT, `ThirdPartyNotices.md`): nodes compute values and poses, pose nodes
record **pose tasks** that run afterwards, and **sync tracks** keep blended animations in phase. Version 1 controllers keep
`AnimatorInstance` (their documents and `Perf.Animation.Evaluate1000` do not change); `AnimationSystem` runs graphs beside
them ([Graphs in the Animation system](#graphs-in-the-animation-system)). The parts, in
`Strata/src/Strata/Animation/` and its `Graph/` folder:

- **Sync tracks** (`SyncTrack`, `SyncTrackTime`, `SyncTrackTimeRange`): events that tile one loop (markers become events
  that last until the next marker, the last wrapping to the first), times as an event index plus the fraction through
  it, start-event offsets, update ranges and blends of two tracks with the least common multiple of their event counts
  (at most `SyncTrack::c_MaxEvents`; past it the dominant track stays as it is). Tracks never allocate. Ported from
  `AnimationSyncTrack.*` closely, with six fixes, each tested: times before the start count backwards (floor, not the
  integer part), the closest-event search includes event 0, the not-found index is the start event's (0), the time 1
  is the end of the last event only on tracks whose first event starts at 0 and names that event with the track's start
  offset, and `UpdateEventTime` reads and returns times with the same offset (Esoterica read the start with the offset and returned the end without it, and the other way round).
- **The document** (`AnimationGraphData`, plain data as `AnimationControllerData` is): the "AnimationController" object of a
  version 2 document. `FromJson` reads it, `Validate` checks data built in code by the same rules, `ToJson` writes the
  canonical form (every property, so `FromJson(ToJson(data)) == data`); `AnimationGraphDefinition::Compile` adds what a graph
  needs to run. None of them asserts: they return the first problem as an `AnimationGraphProblem`, its path the ids from
  the root graph to the node, state, transition or result (`Locomotion/Walk/Clip: the input 'Speed' is not connected`).
- **The node registry** (`AnimationNodeRegistry`): every node type's `AnimationNodeDescriptor` (name, category,
  description, output type, typed input pins, dynamic input pins, property descriptors with defaults, ranges, enum
  options, roles and `InactiveReason`, state machine parts, instance size and alignment, the instantiate and optional
  prepare functions) and, built from it, the JSON Schema of its node object and of its properties. Node families register
  in the process registry from a function of their own, called by one line of `RegisterAnimationGraphNodes`; games add
  theirs through `ModuleRegistrationOptions::Extra`; `RegisterBuiltinModules` freezes it, so loaders read it on any thread.
  Documents, commands, the graph editor and validation all read it: a node family needs no command or UI code.
- **The runtime contract** (Esoterica's shapes): `GraphNode`, `PoseNode` (duration, current and previous time as fractions,
  a sync track, `Update(context, syncRange)` returning a `PoseNodeResult`: its task, root motion and sampled event range)
  and `ValueNode` (`GetValue<T>`, cached by update id); initialization is reference counted, and nodes initialize and shut
  down their inputs. `GraphContext` carries the update id, time step, skeleton, its binding, the world transform and its
  inverse, parameters, the instance's nodes, branch state, the layer (`GraphLayerContext`: weight, root motion weight,
  additive flag and a `BoneMaskTaskList`, the fixed list of bone mask operations a mask pin carries), the task list, the
  sampled event buffer (events typed: id, foot phase or transition rule, `AnimationEventTypes.h`) and the probe buffer.
  Pose tasks are trivially copyable structs (`c_Name`, `c_Stage`, a static `Execute`) recorded into the instance's
  `PoseTaskList` (capacity fixed by the definition, no heap per task) with up to four dependencies; they run in
  registration order, pre-physics then post-physics, and see the stage's `PoseTaskStageContext` (skeleton, time step,
  world transform and inverse, probe results). The pre-physics stage borrows a worker's `PoseBufferPool`, free again when
  it returns: results the waiting tasks read move into the instance's own pool (`MovePendingResults`), so one worker serves
  any number of animators that wait for physics. Nodes that need the world after physics (foot IK) request **probes**
  (`GraphContext::RequestProbe`, at most `MaxProbesPerUpdate` per node type) in their update, never casting rays or
  reading the scene themselves, and finish in post-physics tasks; the animation system casts
  them after physics and writes the results (`AnimationGraphInstance::GetProbeResults`) before the post-physics stage,
  which `ExecutePostPhysicsTasks` runs at the world transform physics left. `AnimationGraphDefinition` lays the nodes the
  root reaches out in dependency order in one aligned block (inputs before readers, the root last), bounds the tasks,
  probes and pose buffers, records where each node sits (`AnimationNodeOwner`: its state machine and the state or
  transition whose graph holds it, so a condition finds the state it leaves) and lists the assets the nodes name once each
  (`GetResources`; an asset property's reference is its index). `AnimationGraphBinding` is a definition on one skeleton:
  bone masks as feathered weights per joint and the joints Joint properties name, with the names the skeleton lacks as
  problems; it is made once per pair. `AnimationGraphInstance` takes the definition, skeleton, loaded resources and
  binding, makes the nodes (their instantiation sees the skeleton, binding and `GetResource<T>`), holds the parameters,
  updates and executes. Nothing allocates while it runs.
- **Controllers** keep a version 2 document's data whether it compiles or not (`GetGraphData`); `GetGraph` is the compiled
  definition, null with `GetGraphProblem` saying why while a graph being edited does not compile. Only data that does not
  validate is refused at load.
- **Tests:** `Tests::GraphTestHarness` (`StrataTests/src/Animation/GraphTestHarness.h`) runs a definition on a skeleton
  without a scene: each update is the graph's update and both task stages, with the world transforms and probe results
  a test sets (`SetWorldTransform`, `SetPostPhysicsWorldTransform`, `SetProbeResult`) and the resources it passes. Node families test themselves with it, with
  test-only node types in a registry of their own (`Tests::GetTestNodeRegistry`, `TestGraphNodes.h`). Their suites are
  `Animation.Graph.*` (shard `AnimationGraph`). The feature test runs every version 2 controller of the feature project in
  the harness and fails when a registered node type is in none of them.

The version 2 document (other members are refused; members marked optional may be left out, and properties left out
keep their defaults):

```
{ "Strata": { "Format": "AnimationController", "Version": 2 },
  "AnimationController": {
    "Parameters": [ { "Name", "Type": "Float" | "Bool" | "Trigger" | "ID" | "Vector" | "Target",
      "Default" (Float: number, Bool: bool, ID: string, Vector: [x, y, z]; none for Trigger and Target), "Group" } ],
    "BoneMasks": [ { "Name", "Default": weight of joints not listed, "Weights": [ { "Joint", "Weight": 0..1 or -1 (feather) } ] } ],
    "Graph": <graph> } }
<graph> = { "Nodes": [ <node> ], "Links": [ { "From": node id, "To": node id or "$Result", "Pin": input or result name } ],
  "Comments": [ { "Id", "Text", "Position": [x, y], "Size": [w, h] } ], "ResultPosition": [x, y] }
<node> = { "Id", "Type", "Name" (optional), "Position": [x, y] (optional),
  "Properties": { name: value, list name: [ { field: value } ] } (optional),
  "DynamicInputs": count, or [ { name: value } ] per input (types with dynamic inputs; default their minimum),
  "StateMachine": { "EntryState": state id,                             (state machine types only, and required there)
    "States": [ { "Id", "Name", "Position", "Properties", "Graph": <graph> } ],
    "Transitions": [ { "Id", "From": state id or "AnyState": true, "To": state id, "Properties", "Graph": <graph> } ] } }
```

- Ids (nodes, states, transitions, comments) are unique in the whole document: 1 to 64 letters, digits, `_` and `-`.
  Names are 1 to 256 printable characters; state names are unique in their machine (what `Play` names).
- Every node has one output, of its type's output type. A link goes from a node to an input pin of a node of the same
  graph, or to one of the graph's results (`To: "$Result"`): the root graph's result is `Pose`, a state's graph has its
  machine type's `StateResults`, a transition's graph its `TransitionResults`. Types must match; an input takes one link;
  a pose output feeds one input (pose nodes keep time); value outputs feed any number; links form no cycle. Dynamic pins
  are named by the prefix and the index (`Source0`, `Source1`...).
- Property values have their property's type and range; enum values are option names; asset values are handles (or
  null). Properties of role Parameter name a parameter of an accepted type, BoneMask a bone mask of the document; Joint
  names a joint (checked when an instance binds a skeleton); empty references are valid only where the property allows
  them.
- **Per-input properties:** a type whose dynamic pins have properties (`AnimationDynamicPins::Properties`, a layer's
  weight) writes `DynamicInputs` as an array, an object of those properties per input (left out: defaults); a count gives
  every input the defaults, and types without them always write a count. Dynamic pins are required unless the type says
  otherwise (`AnimationDynamicPins::Required`).
- **Lists:** a list property (`AnimationNodeDescriptor::Lists`, `StateLists`, `TransitionLists`: a state's timed events)
  sits in `Properties` as an array of objects of its fields, at most its `MaxItems`; fields follow the property rules.
- **Layers:** `Layer` is a value type of its own (`LayerNode`): a layer output feeds one input, as a pose output does, and
  only inputs of type Layer.
- Limits: 256 parameters, 64 bone masks of 4,096 weights, 4,096 nodes and 1,024 graphs per document, 256 states and 1,024
  transitions per machine, 8,192 links and 1,024 comments per graph, state machines 16 deep.
- Compiling adds: the root's `Pose` result, every required input of the nodes the root reaches and every required
  result of their states' and transitions' graphs is connected, and every node type's `Prepare` accepts its node. Nodes
  the root does not reach are not compiled (a graph being edited may hold incomplete ones).

### Clips, parameters and blends

The graph's core nodes and the blender, ported from Esoterica's `AnimationClip` node, `Sample` and `Blend` tasks,
parameter nodes and `AnimationBlender` (files named in `ThirdPartyNotices.md`):

- **Clip** (`Graph/ClipNode.h`) plays the asset its `Clip` property names when that asset is an **`AnimationClipSource`**
  (`AnimationClipSource.h`): the keyframes (`GetAnimationClip`), a sync track, `IsLooping` and `SamplesRootMotion` (a
  clip setup's options) and `SampleEvents(query, buffer)`. Its contract is in playing time (mirrored in reverse): a
  stretch runs from where the playhead was to where it is; immediate events are sampled from where it was (included) to
  where it is (excluded), and at where it is too when the query's `IncludeTrailingEdge` is set; duration events unless
  they start at or after where it is (without the flag) or end at or before where it was, with how far through they are
  where it is; every event with its index in the source, `SampledEvent::SourceEvent`, by which a duration event sampled
  on both sides of a loop boundary is kept once. The node asks with **`AnimationClipEventQuery::ForStretch`**, which sets
  the flag only for a stretch that moved and reached the clip's end (its start in reverse), so a clip held at its end
  repeats no event there. The node finds the source with `dynamic_cast` on its resource when its instance is made and
  loops and samples root motion only where both its properties and the source allow; an imported `AnimationClip` is its
  own source (no events, the default one-event track, both options on). The `Clip` property filters on `AnimationClip`,
  and a clip document's asset type reaches it through **`AnimationNodeRegistry::AcceptAssetType(AssetType::AnimationClip,
  <its type>)`** (`RegisterClipNode` accepts `AnimationClipSetup`): schemas then name both types, and editors (the
  property widgets' `AcceptedAssetTypes`, `AnimationGraphValidation`), commands (`animgraph.*` refuse a new reference of
  a type the property does not take) and `AnimationGraphResources::Resolve` accept an asset by `AcceptsAssetType`, never
  by comparing with the filter (`AnimationGraphResource::Type` is the filter; load resources by handle). The playhead runs in seconds with **the arithmetic of `AnimatorInstance`'s states**
  (`AnimationPlayhead::AdvanceLooping`, `RootMotionMath`, shared by both): a graph playing one clip poses, moves and turns
  bit for bit as a version 1 state playing it (`Animation.Graph.Clip` compares them), so never change one player's time,
  sampling or root motion without the other. Properties: `Loop`, `SampleRootMotion`, `Speed` (negative plays backwards;
  the duration is the clip's over `|Speed|`), `StartSyncEventOffset`, the list `GraphEvents` (Generic graph events every
  update); optional Bool inputs `PlayInReverse` (mirrors the playhead, so the pose stays) and `ResetTime`, read in
  unsynchronized updates only. A `TriggerParameter` linked straight to `ResetTime` is consumed when it restarts the clip
  (one `SetTrigger`, one restart); a Bool holds the clip at its start while true; a trigger reached through other value
  nodes is not consumed, so link triggers directly. A synchronized update goes to the end of its parent's range on the
  node's track. A clip of one pose goes 0 to 1 in its first update. Without a source (none named, missing, not a source)
  it registers nothing and says why (`GraphNode::DescribeProblem`, collected by `AnimationGraphInstance::GetProblems` when
  the instance is made and listed by `animation.info` as `problems`).
- **`ClipReferenceNode`** (`Graph/ClipReferenceNode.h`, Esoterica's `AnimationClipReferenceNode`) is the base of nodes
  that play one clip at a time (the Clip node, clip selectors): `HasClip`, `GetSource`, `GetClip`,
  `DisableRootMotionSampling`, `IsLooping` and `GetAverageLinearVelocity(context)` (the root's mean speed in the plane,
  `RootMotionMath::ComputeAverageLinearVelocity`, measured once per node on the context's skeleton). Nodes that need the
  clip behind an input (velocity blends, states that turn root motion off) find it with `dynamic_cast` to this class.
- **Root motion:** `AnimationGraphInstance::SetRootMotion(setup)` gives the graph the skeleton's `RootMotionSetup` while
  the animator applies root motion (null, the default, keeps the motion in the pose). Then a Clip with `SampleRootMotion`
  reports the root's travel as `PoseNodeResult::RootMotionDelta` (a move in the plane in the frame the root faced at the
  update's start and a turn about +Y: the version 1 `RootMotionDelta`) and its `Sample` task holds the root where the clip
  started (`RootMotionMath::HoldLocal`, in parent space; exact where the root's ancestors scale uniformly).
- **Parameter nodes** (`Graph/ParameterNodes.h`): `FloatParameter`, `BoolParameter`, `TriggerParameter` (a Bool that
  stays set until the node acting on it calls `Consume`: a transition that fires, a Clip's `ResetTime`; nodes acting
  on a trigger input consume one linked to them directly), `VectorParameter`, `IDParameter` and `TargetParameter` output
  `GraphContext::Parameters[index]` of the parameter their `Parameter` property names (of their type only).
- **`AnimationBlender`** (`AnimationBlender.h`) blends poses of per-joint parent-space transforms with non-uniform scale:
  rotations by `AnimationMath::Slerp`, translations and scales linearly. `Blend` (weight 1 is the target, also masked),
  `OverlayBlend` (joints the mask leaves at 0 stay bit for bit), `AdditiveBlend` and `ApplyAdditiveToReferencePose`
  (additives add translation and scale differences and turn each joint in its own frame: `base * additive`; the zero pose
  adds nothing) and `ModelSpaceBlend` (masked joints keep the layer's orientation in the model; joints masked out keep the
  base's local transform under the result's parent, roots included, so masked joints below a gap in the mask still face
  where the layer's do: Esoterica left a masked-out root at the layer's and turned joints below a gap against the base's
  parent). Weights go through `SanitizeWeight` (not finite
  or below 0: 0; within 1e-6 of 1: 1). `BlendRootMotionDeltas` blends, adds or ignores deltas.
- **Bone mask weights** (`BoneMaskWeights`, `BoneMaskTask.h`): a `BoneMaskTaskList` evaluated per joint on the graph's
  binding (Esoterica's mask generation without the per-task weight arrays), or weights given per joint; the empty list is
  every joint fully, and a list naming masks the binding lacks is invalid.
- **Blend tasks** (`Graph/BlendTasks.h`): `BlendTask`, `OverlayBlendTask`, `AdditiveBlendTask` and `ModelSpaceBlendTask`
  read the source (dependency 0) and target (1), a weight (made with `Make`, sanitized) and an optional mask list by
  pointer (the 96-byte task payload has no room for a copy). **The list must outlive the instance's post-physics stage:**
  keep it in a member of the node (the instance's node block) or in the definition's shared data, never in a local or a
  per-update scratch, and do not change it between registering the task and the end of the update's last stage (blend
  tasks may run after physics). A dependency without a pose stands for the rest pose (the zero pose beside an additive);
  mixing an additive pose with a full one gives the rest pose; a mask the binding lacks fails the task (and the update,
  to the rest pose). Tasks reach the binding through `PoseTaskExecution::GetBinding`.
- **ZeroPose** (`Graph/ZeroPoseNode.h`): the zero pose (state Zero), an additive that adds nothing. A graph whose final
  pose is additive shows it on the rest pose, and one with no pose (Unset) shows the rest pose (`PoseTaskList::Execute`).
- **Tests:** `Animation.Graph.Clip`, `.Parameters` and `.Blend`, with the test node types of `CoreGraphTestNodes.h`
  (`Tests::GetCoreTestNodeRegistry`: hand-made poses, a blend driver, a sync driver and a value sink); the feature
  project's `ArmGraph.stanimator` plays its clip through them.

### Value nodes, cached poses, events and root motion

The graph runtime's value nodes, cached poses, event semantics and root motion through blends, ported from
Esoterica's value nodes, `CachedPose` tasks, `SampledEventsBuffer` and blend nodes (files named in
`ThirdPartyNotices.md`):

- **Value nodes** (category `Values/...`; one file per family, each with a `Register<Family>Nodes` line in
  `RegisterAnimationGraphNodes`). They compute once per update (`WasUpdated`), read only the inputs their result needs,
  register no tasks and never allocate after instantiation. Outputs are always finite.
  - `Graph/ConstValueNodes.h`: `ConstBool`, `ConstFloat`, `ConstID` (an `EventID` string, hashed; empty is
    `c_NoAnimationID`) and `ConstVector` output their `Value`.
  - `Graph/BoolNodes.h`: `And` and `Or` take 2 to 16 dynamic `Input<N>` pins and stop at the first input that decides;
    `Not` (unconnected: true).
  - `Graph/FloatNodes.h`: `FloatCompare` (`Input` against `Comparand`, or the `Value` property unconnected;
    `GreaterOrEqual`, `LessOrEqual`, `NearEqual` within `Epsilon`, `Greater`, `Less`), `FloatRangeCompare` (`Min`..`Max`,
    `Inclusive`), `FloatMath` (`A` op `B` or `ValueB`; unary operators never read `B`; division and modulo by a divisor
    within 1e-6 of 0 give 0; `ReturnAbsolute`, `ReturnNegated`; the static `Compute`), `FloatRemap` (clamped, either way
    round; an input range of no length is a step at its start; the static `Remap`), `FloatClamp` (`Min` and `Max` in either
    order), `FloatEase` (eases from where it is to its input over `EaseTime` seconds along `Easing`, starting over when
    the input changes and snapping within 0.01; `EaseTime` 0 follows at once; `UseStartValue` starts from `StartValue`
    instead of the first input) and `FloatSwitch` (the `True` or `False` input, or the `TrueValue` and `FalseValue`
    properties, chosen by the Bool `Switch`; only the chosen input is read).
  - `Graph/IDNodes.h`: `IDCompare` tests whether `Input` `Matches` (or `DoesNotMatch`) one of its `IDs` list; an empty
    list matches no id (`c_NoAnimationID`).
  - `Graph/Easing.h`: Esoterica's curves (`Linear`, then `In`, `Out`, `InOut` of Quad, Cubic, Quart, Quint, Sine, Expo,
    Circ); `Easing::Evaluate(operation, t)` clamps `t` to [0, 1] (NaN is 0).
  - `Graph/VectorNodes.h` (Esoterica's `Animation_RuntimeGraphNode_Vectors.*`): `VectorInfo` outputs a component of its
    `Vector` input, its length or its angle in degrees to the character's forward (`Info`: `X`, `Y`, `Z`, `Length`,
    `AngleHorizontal`, `AngleVertical`; a value that is not finite, such as a length that overflows, is 0). The vector is
    taken in character space, where the forward is +Z and up +Y, the axes root motion turns about (Esoterica's are -Y
    forward, Z up): `AngleHorizontal` is the turn about +Y from +Z to the vector's horizontal part, positive toward +X,
    in (-180, 180] (Esoterica's `CalculateYawAngleBetweenVectors`); `AngleVertical` the elevation above the horizontal
    plane, positive up, in [-90, 90] (`CalculatePitchAngleBetweenUnitVectors`). A vector near zero (every component
    within Esoterica's epsilon, 1e-6) has angles 0, and so has the heading of one pointing straight up or down; Esoterica
    logs a warning there, Strata's graphs have no per-update log. `VectorCreate` makes a vector of its optional `Vector`
    input (zero when unconnected) with the components its optional `X`, `Y` and `Z` Float inputs give replaced;
    `VectorNegate` negates its `Vector`. Each computes once per update. A heading for `AngleHorizontal` comes from a
    Vector parameter a script sets in the character's space (a move direction relative to the entity), so a Blend1D or a
    transition can read where the player steers.
  - Cut for now: `FloatSpring`, `FloatCurve`, `FloatAngleMath` and the cached value nodes.
- **Cached poses** (`Graph/CachedPose.h`): the instance owns a `CachedPoseStore` sized when it is made, never pooled
  memory a worker lends, so a pose written in one update is there in the next on any thread. A node type declares how
  many it holds (`AnimationNodeDescriptor::MaxCachedPoses`, at most `c_MaxCachedPosesPerNode`, pose nodes only); the
  definition sums them (`GetCachedPoseCapacity`; a graph whose nodes hold more than `CachedPoseStore::c_MaxCachedPoses`
  fails to compile). Nodes `Create` their poses when they initialize (`GraphContext::CachedPoses`; `c_NoCachedPose` when
  the store is full, counted by `GetRefusedCount`) and `Destroy` them when they shut down. `CachedPoseWriteTask` passes
  its dependency on and copies it into the cache; `CachedPoseReadTask` gives the cached pose (no pose, the rest pose,
  while nothing was written). Tasks reach the store through `PoseTaskExecution::GetCachedPose`. A node whose update is
  skipped (`WhenVisible`) writes nothing: what it read last stays.
- **Events** (`SampledEvents.h`): every sample carries its weight, whether it came from the active branch and whether it
  is ignored. A node that blends two results calls `SampledEventBuffer::BlendEventRanges(source, target, weight)` (the
  ranges must be neighbors, source first: update source then target; weights scale by `1 - weight` and `weight` and
  nested blends multiply), a branch being left updates with `GraphContext::Branch` Inactive and marks its range with
  `MarkInactiveBranch`, and events that must not count are `MarkIgnoredAndClearWeights`. Queries (`ContainsGraphEvent`,
  `ContainsSpecificGraphEvent`, `ContainsAnimationEvent`, whole buffer or range, optionally active branch only) skip
  ignored events. `SampledEventTracker` (fixed capacity, reserved once) turns each update's samples into new,
  continuing and ended events: samples of one event (`SampledEvent::IsSameEvent`: node, source event, id and kind) keep
  the most relevant (`IsLessRelevant`: not ignored, active branch, heavier); immediate events are new every update they
  are sampled; past its capacity events are dropped and counted.
- **Root motion through the graph** (`Graph/PoseNodeResults.h`): nodes that blend results return
  `PoseNodeResults::Blend(context, source, target, weight, mode, task)`, which sanitizes the weight, blends the deltas by
  `RootMotionBlendMode` (`Blend`, `Additive`, `IgnoreSource`, `IgnoreTarget`; `AnimationBlender::BlendRootMotionDeltas`)
  and the event ranges, so a blend's delta is its inputs' deltas combined as the blender combines poses. The graph's
  delta at the root (`AnimationGraphInstance::Update`'s result) is what the animator applies:
  `PoseNodeResults::ToRootMotionDelta` makes the version 1 `RootMotionDelta` (the move in the plane and the yaw) for
  `AnimationSystem::ApplyRootMotion`.
- **In the Animation system:** an animator playing a graph runs `AnimationGraphInstance::Update` and its tasks in its
  job, feeds the root's `PoseNodeResult::Events` range to its own `SampledEventTracker` and converts the root's delta with
  `ToRootMotionDelta` ([Graphs in the Animation system](#graphs-in-the-animation-system)).
- **Tests:** `Animation.Graph.Values`, `.CachedPose`, `.Events` and `.Exactness` (a clip driven by every value node type
  through a cached pose poses bit for bit as a version 1 state; value nodes, caches, events and root motion give the
  same bits on 1 and 7 worker threads), with the test node types of `RuntimeGraphTestNodes.h`
  (`Tests::GetRuntimeTestNodeRegistry`: a value recorder, a freeze through a cached pose, a node holding four cached
  poses, a result blend, and clip sources with events); the feature project's `ArmValues.stanimator` uses every value
  node type.

### State machines

Esoterica's state machines, ported from its `StateMachine`, `State`, `Transition`, state condition and event
condition nodes and the tools compiler's transition order (files named in `ThirdPartyNotices.md`):

- **`StateMachine`** (`Graph/StateMachineNode.h`): states and transitions are the node's document parts, not nodes; the
  machine owns a `StateMachineState` per state and a `StateMachineTransition` per transition (made with the instance, so
  nothing allocates while it runs). It starts in its entry state, or the first state whose `EntryCondition` result holds.
  After each update of the active branch it tests the active state's transitions in order: its own, then those from any
  state, skipping states with a transition of their own to the same target and the state itself unless
  `CanTransitionToSelf`; `GlobalTransitionsFirst` tests every transition from any state first, as version 1 does. A
  transition without a connected `Condition` never fires. When one fires, the `TriggerParameter` nodes of its graph that
  read true in the update (not those a short-circuited `Or` left unread: Dodge stays set when Attack fired the
  transition) and the triggers its `ParameterConditions` test with `Set` are consumed. An instant transition (duration
  0) ends in the update it fires in.
- **States** play their graph's `Pose` result and emit graph events from their lists: `EntryEvents` in the first update
  and while blending in on the active branch, `ExecuteEvents` while playing alone, `ExitEvents` while blending out, and
  `TimedElapsedEvents` and `TimedRemainingEvents` by the state's time (or the seconds since it started,
  `UseElapsedTimeForTimedEvents`). Starting to leave a state marks what it emitted in the update inactive. In a layer the
  `LayerWeight`, `LayerRootMotionWeight` and `LayerBoneMask` results multiply into what the layer gives (its connected
  `Weight` and `BoneMask`; the masks combine) (an `IsOffState` sets its weights to 0); each side of a transition starts
  from what the layer gives, and transitions blend the weights, keep the mask of the state on the far side of an off
  state, and open or close a mask towards every joint when one side has none. A cached pose keeps the weights and mask
  its states had. A state counts its loops (its normalized time, `GetNormalizedTime`:
  what exit times compare).
- **Transitions** blend from their source to their target over `Duration` (the `DurationOverride` result's value when
  linked, at most `c_MaxTransitionDuration`; `ClampDuration`: no longer than what is left of the source), shaping the
  weight with `Easing` (`Graph/Easing.h`, Esoterica's curves, shared with `FloatEase`) and combining root motion as
  `RootMotionBlend` says.
  `TimeMatch` starts the target: at its start, `Synchronized` (both move through the blended sync track, so the feet keep
  their phase; whole `TimeOffset` events shift the target), at the source's sync event index, percentage or both, at the
  first or closest sync event with the source's event's id (or the `TargetSyncID` result) with or without its percentage,
  at the source's time in seconds, or `TimeOffset` seconds in; the event modes add `TimeOffset` (or `TimeOffsetOverride`)
  sync events (negative ones count backwards: Esoterica's `Abs(ModF)` moved them forwards). A source that is an off state
  has no time to keep the target in step with: synchronized transitions from it run unsynchronized. A matched target starts
  where it was matched (no time passes for it in that update); `OffsetTimeInSeconds` does so also at offset 0, which is
  how version 1 starts a state (at its start, moving from the next update). A clamped synchronized transition counts the
  sync time an update covers in seconds of the blend (Esoterica divided the fraction by seconds). A `StartBoneMask`
  result blends its joints in over the first `BoneMaskBlendInTime` of the transition, then the mask opens to every joint
  (an overlay blend: `Blend` at weight 1 is the target whatever its mask says, so Esoterica's masks opened at once).
- **Interruptions:** a transition fires during another; its source is the transition under way, so the blends chain and
  the pose stays continuous. Chains are bounded (`c_MaxTransitionChain`): one more freezes the whole chain into a cached
  pose (`CachedPoseStore`, `c_MaxCachedPoses` per machine) and the new transition blends from it, so no source's share
  drops out at once; without a free cached pose it ends the oldest source transition early (its target becomes the next
  one's source). `MaxTasksPerUpdate` is a blend per transition of the chain plus three. Leaving a state at once (duration
  0) and a cut restart take back what the update recorded before (`PoseTaskList::Rollback`, `GraphProbeBuffer::Rollback`
  to the machine's markers, Esoterica's task rollback) along with what it did to a layer's weights and mask.
- **Reversals:** a transition to a state that fades out in the chain (Walk back to Idle while Idle fades to Walk, or a
  state further back in a chain of interruptions) fires at once, where Esoterica refuses it until the fade ends. The
  machine takes the state out of the chain (`DetachPlayingState`: the transition that blends to it, or from it when it
  is the oldest source, ends and the chain closes around it) and blends to it from its share of the pose
  (`StartToPlayingTarget`: the blend weight starts at that share, the state keeps its time and its elapsed time restarts;
  no time match or start bone mask applies, and the update that fires it shows the chain's pose). Each state has one
  playhead: version 1 fades in a second copy of the state from its start, so after a reversal its normalized time (and
  exit times read from it) differs from version 1's.
- **Restarts:** a transition to the state it leaves (from the state, or from any state with `CanTransitionToSelf`) and
  the active state forced with a fade restart the state and fade it in over a cached pose of what played (Esoterica's
  cached-pose forced transition: the old pose freezes, writing it into the cached pose in the update that starts the fade,
  and reads it back after); a duration of 0, or no free cached pose, cuts. Cached poses a machine destroys stay readable
  until the next update (`CachedPoseStore::ReleaseDestroyed`), so the update that freezes a chain holding an older cached
  pose reads it once more.
- **Forcing a state** (for `IAnimatorControl::Play` and `CrossFade` on graphs): `StateMachineNode::RequestState(index,
  fadeSeconds)`, or `AnimationGraphStates::Request(instance, name, fade, &problem)`, which finds the machine with the
  state: a name two machines share is refused (`AmbiguousState`) unless qualified as `<machine node id>/<name>`, and a
  machine that does not run refuses (`NotRunning`) once the instance has updated. The machine blends to it after its next
  update (when it starts: it starts there), whatever its transitions say; a state fading out blends back as a reversal
  does (a fade of 0 restarts it). A machine that stops (its state left) drops its request. Requests are made on the main
  thread between updates. `AnimationGraphStates::GetCurrent` names the state and its normalized time, or the pending
  request (time 0, in transition when it fades).
- **Conditions** (`Graph/StateConditionNodes.h`, `Graph/EventConditionNodes.h`) read the state their transition leaves
  (in a transition from any state: the active state) or the state holding them (`StateConditionSource`):
  `StateCompletedCondition` (from `1 - duration / state duration` on; without a duration, at the state's end or loop),
  `TimeCondition` (fraction through the state or its sync event, or seconds, against `Comparand` or the `Value` input) and
  `ParameterConditions` (a version 1 transition's tests and exit time as one node) are refused outside state machines.
  The event conditions search the update's sampled events (or only the source state's, `LimitSearchToSourceState`; skip
  the branch being left with `IgnoreInactiveEvents`): `IDEventCondition`, `StateEventCondition` (graph events by id and
  kind), `TransitionEventCondition` (transition markers in clips: the most restrictive marker against `Rule`, so markers
  allow, conditionally allow or block transitions) and `FootEventCondition` (foot phases).
- **Version 1 controllers upgrade** (`AnimationControllerUpgrade.h`, command `animation.upgradeController`): one
  `StateMachine` (`GlobalTransitionsFirst`), a `Clip` (or `ReferencePose`) per state, a `ParameterConditions` per
  transition starting its target as version 1 does (`OffsetTimeInSeconds` 0). A state with events by time gets a clip
  setup of its clip (`PlanClipSetups`: one immediate ID track, `Events`, an event per version 1 event), which its `Clip`
  node plays (`Upgrade(data, setupHandles)`; the document is JSON text). The command writes the setups next to the
  controller (`<controller>.<state>.stclip`, leaving out events past their clip's end, which version 1 never reached)
  and records them with the controller's new document (`AssetEdit::WriteControllerDocument`) as one undo step; undo
  takes the setups to the trash. The notes name what plays differently (cross-fades of a state into itself, which fade
  in over a frozen pose; cross-fades longer than 10 s). An upgraded controller follows `AnimatorInstance`'s states,
  fades, triggers and exit times update for update (states entered afresh keep its normalized times; see reversals) and
  emits its events (`AnimationControllerUpgradeTests.cpp`, on the harness with setups bound as `AnimationGraphResources`
  binds them).
- **Tests:** `Animation.Graph.StateMachine` (synchronized feet, every time match and override, clamped durations,
  interruptions, reversals, chain bounds and cached-pose freezes, rollbacks, triggers read, global transitions, markers,
  state events, conditions, layers and off states, root motion and bone mask starts, forced states and ambiguous names,
  the converter against `AnimatorInstance` with its events), `Animation.Graph.Layers` (a real `StateMachine` as a
  layer's input: `AnimationGraphStateMachineLayerTests.cpp`) and `Editor.Animation` (the Third-Person robot's version
  1 controller, kept as a fixture, upgrades with its footsteps in clip setups); the feature project's
  `ArmStates.stanimator` uses every node type, and its "States Rig" is forced by script.

### Blends, layers and masks

The blend, layer, bone mask, time scale and selector nodes (ported from Esoterica's runtime nodes, with a triangulation
of Strata's own) build on the blend tasks above; each family registers from its own file in `RegisterAnimationGraphNodes`.

- **`Blend1D`** (`Graph/Blend1DNode.h`): a `Parameter` and 2 to 16 `Source` pins, each with a `Value`. At load
  (`Prepare`) the values are sorted (ties by input order) into ranges (`BlendParameterization`); the node blends the two
  sources bracketing the parameter (clamped; not finite counts as the smallest; a weight within 1e-6 of 0 or 1 plays one
  source alone). It is synchronized: its sync track is the blend of the two sources' tracks (`SyncTrack::Blend`, the
  least common multiple of their events), its duration `CalculateDurationSynchronized`, and both sources update through
  the same range of that track, so a walk of 2 markers and a run of 4 keep their feet in step. Only the chosen sources
  update (as Esoterica's); a source that comes back is put in phase again by the range. Unsynchronized it moves through
  its track by the time step over its duration (`PoseNodeHelpers::AdvancePercentage`: it loops when `AllowLooping` is
  set, else stops at 1). A source without a pose stands as the rest pose, or as the zero pose inside an additive layer
  (`PoseNodeHelpers::RegisterDefaultPose`); events are weighted by the shares, root motion is blended.
- **`VelocityBlend`** (`Graph/Blend1DNode.h`): a `Blend1D` whose 2 to 16 sources must each play one clip (a Clip node or a
  clip selector: the descriptor's `IsClipReference`, which `MakeAnimationNodeDescriptor` sets for `ClipReferenceNode`
  classes and `PoseNodeHelpers::IsClipReference` checks in `Prepare`). Each source sits at its clip's average root speed
  (`GetAverageLinearVelocity`), measured each time the node starts (after its sources started, so a clip selector has
  chosen), so its `Parameter` is the speed to move at.
- **`Blend2D`** (`Graph/Blend2DNode.h`, `Graph/BlendSpace2D.h`): `X`, `Y` and 2 to 32 `Source` pins with per-pin `X` and
  `Y`. `Prepare` triangulates the points once (`BlendSpace2D::Triangulate`: Bowyer-Watson in double precision with the
  hull's dents filled, so the triangles cover the convex hull; Esoterica's delabella is not used) and refuses no points,
  more than 32, coordinates that are not finite and points at one place (within 1e-5 of the extent). Points within 1e-4
  of the extent of one line make no triangles and blend along the line. `CalculateWeights` gives the barycentric weights
  of the triangle holding the point (one source within 1e-4 of a vertex) or, outside, those of its projection onto the
  nearest hull edge; `BlendSpaceWeights` chains them as two blends (`Weight01`, `Weight12`; the shares sum to 1). The
  three sources are synchronized through the blend of their tracks. A source without a pose stands as the rest (or zero)
  pose as in `Blend1D`, so the pose and the events keep the same shares (Esoterica's gives the other source the pose's
  share but not the events').
- **`Layer` and `LayerBlend`** (`Graph/LayerNodes.h`): a `Layer` node (output type Layer) is one layer: `Input`, the
  optional `Weight`, `RootMotionWeight` (unconnected: 1) and `BoneMask` (unconnected: every joint), `BlendMode` (Overlay,
  Additive, ModelSpace), `IsSynchronized` (the input updates through the base's range) and `IgnoreEvents`. `LayerBlend`
  updates its `Base`, then each `Layer` in order in a `GraphLayerContext` of its own (the mask list a blend task points at
  lives in the node). A layer of weight above 1e-4 that registered a pose is laid over the result; joints its mask leaves
  at 0 keep what is below bit for bit. `Prepare` refuses a ModelSpace layer without a `BoneMask` (only a state machine
  layer whose states give no mask falls back to Overlay, as Esoterica's does). A layer that ends at weight 0, or posed
  nothing, drops what it registered: its tasks and refusals (`PoseTaskList::GetMarker` and `Rollback`, Esoterica's task
  marker) and its probes (`GraphProbeBuffer::GetMarker` and `Rollback`, so no ray is cast for a task that will not run);
  the events of a layer that posed something are marked ignored.
  Events are weighted by the layer's weight; root motion is the base's unless `OnlySampleBaseRootMotion` is off (then each
  layer's blends in by its weight times its root motion weight, added for Additive layers). A layer blend inside a layer
  gives the outer layer its context back.
- **State machine layers:** a `Layer` whose `Input` is a state machine (its descriptor's `IsStateMachine`) updates every
  update, also at weight 0 (its transitions run). The layer sets `GraphContext::Layer` (`LayerWeight`,
  `RootMotionLayerWeight`, `LayerMaskTaskList`) from its inputs first, as for any layer; the states then multiply their
  weights into it and combine their masks with it, and transitions blend the settings of the states they leave and enter
  (the state machine's work, Esoterica's `StateNode` and `TransitionNode`; the tests' `TestBlends.LayerMachine` does the
  same). A connected `Weight` therefore scales what every state gives (Esoterica ignores these inputs on state machine
  layers). Upper-body actions over locomotion are such layers: a state of weight 0 leaves the body to the base.
- **Bone mask nodes** (`Graph/BoneMaskNodes.h`, output BoneMask; the value is a `const BoneMaskTaskList*` to a list in
  the node): `BoneMask` (a mask of the document, feathered by the binding), `FixedWeightBoneMask`, `BoneMaskBlend`
  (Source to Target by Weight; a blend too long for one list keeps the side of the larger weight), `BoneMaskSelector`
  (the `Option` whose `ID` is the ID parameter's value, else `Default`, else every joint) and `BoneMaskSwitch` (True or
  False by a Bool). The selector and the switch choose when they start; with `SwitchDynamically` they follow their input,
  blending over `BlendTime`.
- **Time scale nodes** (`Graph/SpeedScaleNodes.h`): `SpeedScale` (a rate), `DurationScale` (the seconds the input should
  last) and `VelocityBasedSpeedScale` (the rate that moves a clip's root at a speed: `Prepare` refuses an input that does
  not play one clip, a Clip node or a clip selector). Unsynchronized, the input updates with the time step times the rate
  (0 holds it); the node's duration is the input's over the rate. The value pin is optional (a `Default*` property).
- **Selectors** (`Graph/SelectorNodes.h`): `Selector` plays the first `Option` whose `Condition` (ConditionN for OptionN;
  `Prepare` requires exactly one per option) is true when it starts; `ParameterizedSelector` plays the option its
  `Parameter` picks (the floor of its absolute value counted through the options by their `Weight`: `PickOption`),
  leaving out clip options without a clip when `IgnoreInvalidOptions` is set. Both choose only when they start and never
  start the other options. `ClipSelector` and `ParameterizedClipSelector` (Esoterica's clip selectors) choose the same
  ways among options that each play one clip (`Prepare` checks) and are `ClipReferenceNode`s themselves, answering for
  the chosen clip, so a velocity-scaled random walk variant is a `VelocityBasedSpeedScale` over a
  `ParameterizedClipSelector`; a chosen option without a clip is let go and the node plays nothing.
- **Not ported:** Esoterica's `ScaleNode` (a masked bone scale), `IDBasedSelector` and `IDBasedAnimationClipSelector`
  (an option per ID value; a `Selector` with ID comparisons does the same once value nodes compare IDs).
- **Tests:** `Animation.Graph.Blend1D`, `.Blend2D`, `.Layers`, `.BoneMasks`, `.SpeedScale` and `.Selectors`, with the
  node types of `BlendGraphTestNodes.h` (`Tests::GetBlendTestNodeRegistry`: timed hand-made poses with sync markers,
  events, root motion and probes, a state machine for layers and a mask sink; `TestSyncClipSource` is a clip with sync
  markers); the feature project's `ArmBlends.stanimator` runs every node type of the family, and its run sets `Hold` and
  `Stance` so the mask switch and selector blend.
- **Directional locomotion** (the Blend2D proof, `DirectionalLocomotionTests.cpp` in `Animation.Graph.Blend2D`): five
  synthetic clips on the test arm (idle at the origin, forward, back and two strafes at the edges, each of its own
  length, the shoulder carrying root motion) in clip setups whose Foot sync tracks put the left foot down for the first
  half of a cycle and the right for the second, under a Blend2D over `Strafe` and `Forward`. The stick turns a full
  circle at full and half deflection in uneven time steps, and every update checks that the sources with a share are at
  the same foot and as far through it, that root motion is the blend of the clips' travel (where the stick points, at
  the blended speed) and that the Foot events' weights are the shares; at rest the character stands still, and at a
  source's point one clip plays alone. Synthetic clips give exact expectations: a character's own directional clips need
  the same Foot tracks in their setups, and nothing else, to blend in step.

### Animation clip setups

Imported clips (glTF sub-assets) carry no events. A **clip setup** (`.stclip`, `AssetType::AnimationClipSetup`,
`Animation/AnimationClipSetup.h`) is Esoterica's clip descriptor without its resource compiler: it names an imported
`AnimationClip` (its one reference, recorded by `AssetDependencies`), holds typed **event tracks** and says whether
graphs may loop the clip and sample its root motion. Graphs play a setup in place of the bare clip; version 1
controllers and an Animator's own `Clip` play clips without setups, so their events never come from one.

- **Tracks** have a unique name, a type (`ID`: a named moment or span, such as a footstep sound; `Foot`: a foot phase,
  `FootPhase`; `Transition`: a window with a `TransitionRule` and an optional marker id) and a kind (`Immediate` events
  have no length, `Duration` events last longer than 0 seconds; Foot and Transition tracks hold durations, as
  Esoterica's do). Times are seconds of the source clip; events are kept sorted by start. At most one track is the **sync
  track**: one sync event per event, from its start to the next one's (the last wraps to the first), named by the
  event's id (foot events by their phase's name, `LeftFootDown`...). Its events may not start within
  `c_SyncStartTolerance` of each other; without a sync track the clip has the default track of one event.
- **The document** (`AnimationClipSetup.h` has the form): `DataFromJson` refuses unknown members and members a track's
  type or kind does not use, every limit (64 tracks, 1,024 events per track, 64 sync events, times up to an hour) and
  every rule above, with the track and event in the message; `DataToJson` writes the canonical form. Its loader never
  asserts (`Animation.ClipSetup.Sweep` loads truncated and flipped documents).
- **The clip source** (the seam of `Animation/AnimationClipSource.h`, which a Clip node finds with `dynamic_cast` on its
  resource): a setup is one once it is **bound** to its loaded clip. The loader makes it unbound (no clip to play, the
  default sync track, no events: a Clip node given it plays nothing), so whoever makes graph instances loads a setup's
  clip (`GetClip`) with it, waits until both are in and hands instances `GetBound(clip)`: the setup bound to that clip
  object (`Bind`, made once and shared; made again when a re-import replaces the clip). `AnimationGraphResources::Resolve`
  does this for the Animation system, previews and tools; nothing else binds setups. The bound form holds events as
  fractions of the clip (those starting past its end are left out and counted, those ending past it end at it), each
  sampled with its index in the setup (`SourceEvent`, by which the Clip node keeps an event sampled on both sides of a
  loop boundary once), and the sync track (`SyncTrack::FromMarkers`). A Clip node
  loops a setup and samples its root motion when both its own `Loop` and `SampleRootMotion` and the setup's `Loop` and
  `RootMotion` allow it.
- **Event sampling** (`SampleEvents(AnimationClipEventQuery)`, Esoterica's `GetEventsForRange`): the Clip node asks for
  one stretch per update, or two across a loop boundary (to the end, then from the start), each made by
  `AnimationClipEventQuery::ForStretch`, and keeps the wrapping and its duplicates to itself. In playing time (mirrored
  in reverse) a stretch runs from where the playhead was to where it is: immediate events are sampled from where it was
  (included) to where it is (excluded), plus at the trailing edge (the clip's end, its start in reverse) when the query
  says the stretch reaches it (`IncludeTrailingEdge`); duration events in every stretch that overlaps
  them and while the playhead stands inside them, `PercentageThrough` saying how far through them it is now (1 in the
  stretch that leaves them). Two of Esoterica's edges are fixed and tested: a clip held at its end (the node asks for
  `[1, 1]`) no longer repeats its last frame's events, and a stretch starting exactly at a duration event's end no
  longer samples it again. Events carry the type, foot phase, rule and length in seconds. Sampling never allocates.
- **Edits** go through the `clip.*` commands ([Animation commands](#animation-commands)) and `Editor/ClipSetupEdit`
  (one `AssetDocumentAction` per edit, merged by key for timeline drags, `PreviewData` for the live state of a drag).
  Commands read the setup from its file (`GetData`), never from the loaded asset a drag may be previewing. Tests:
  `Animation.ClipSetup` (document,
  binding, sampling asked as the Clip node asks: each of 100,000 updates of up to a loop, of random sizes and
  directions, samples each passed event once, in order), `Editor.Clip` (commands) and the feature project's
  `Animations/Swing.stclip`, which must use every event type and kind, a sync track and a non-default option
  (`FeatureTest`, `ClipSetupFeatureTests.cpp`).
- **A node property naming a clip** takes setups through the registry (`AcceptAssetType(AssetType::AnimationClip,
  AssetType::AnimationClipSetup)`, in `RegisterClipNode`; see [Clips, parameters and
  blends](#clips-parameters-and-blends)): the Clip node's `Clip` takes an `AnimationClip` or an `AnimationClipSetup`,
  its schema names both, and the definition records the resource
  with the filter, `AnimationClip` (the loaded asset says which it is). Tests: `Animation.Graph.ClipSetup` (a scene
  playing setups: events to listeners, waiting for the clip, re-imports, missing clips, the options),
  `Animation.Graph.IK` (FootIK locks feet by a setup's Foot events) and the feature project's "Clip Rig", whose script
  hears `Swing.stclip`'s events (`ClipEventFeatures`).
- **The Clip Timeline** (`Panels/ClipTimelinePanel`, closed by default, docked with the Console) edits the clip setup
  the Asset tab inspected last: a double click on a `.stclip` in the Content Browser, the Asset tab's Edit Events, or a
  clip's Set Up Events (`clip.create` beside the clip's file) opens it. It draws `UI::Timeline` (`UI/Timeline.h`, a
  port of Esoterica's `TimelineEditor`: playback controls, a ruler that scrubs, a lane per track with a sync flag button,
  Ctrl and the wheel to zoom, Shift and the wheel to pan, Space, the arrows and Delete while focused). Times snap to,
  and the arrows and the readout count, the clip's own frames (`AnimationClip::EstimateFrameRate`, from its shortest key
  step; 30 a second when the keys do not tell). The widget changes no data: it reports drags, adds, deletes and flag
  clicks, and the panel runs a `clip.*` command for each, one undo step. A drag (on the timeline or in the Start and
  Duration fields) shows the dragged event through `ClipSetupEdit::PreviewData` and keeps its index while it lasts (the
  shown copy is not sorted again); on release the panel restores the saved setup first and then runs `clip.moveEvent`
  with the index the event had; Escape restores the setup. When something else replaces the loaded setup during a drag
  (an agent's command, an undo, a reload) the drag ends without writing or restoring anything. While the scene is edited
  the playhead poses the selected animator with the setup's clip (`AnimationPreview`, the panel's own request: it ends
  only that one); the toolbar says why nothing is posed (no animator selected, a skeleton without the clip's joints, a
  failed preview). Tests: `Editor.UI.ClipTimeline` (real input on the panel, checking the loaded setup, the file and
  the undo history).

### Animation IK

Inverse kinematics after physics, ported from Esoterica's two-bone solver and its IK nodes (`IK/TwoBoneIK.*`,
`Tasks/Animation_Task_{TwoBoneIK,FootIK}.*`, `Nodes/*_{TwoBoneIK,FootIK}.*`); grounding feet with probes is Strata's
own (Esoterica's foot IK node takes targets and leaves the ground to games).

- **The solver** (`Animation/IK/TwoBoneIK.h`): `TwoBoneIK::Solve` works on character-space transforms of a chain's root,
  middle joint and effector, as Esoterica's does: the middle joint turns until the root-to-effector distance is the
  target's (law of cosines, clamped: targets out of reach stretch the chain fully towards them, targets too close fold
  it), the root turns the effector onto the line to the target, and a pole (a point) turns the chain about that line so
  the middle joint is on the pole's side. It turns joints only (bones keep their lengths) and never makes NaN: a bone
  without length refuses the solve and leaves the chain as it was; a straight chain bends about the rest pose's hinge
  (`ComputeRestHinge`), else towards `BendDirection`, else about any axis across it, and a nearly straight one (sine of
  the middle angle below 0.1) bent against the rest hinge, as slightly hyperextended mocap knees are, bends the rest
  pose's way. The effector's rotation is the target's (the animation's when the target's is not finite), the animation's
  or the chain's (`IKEffectorRotation`). `SolvePose` does it in a local pose (joint frames from
  `ComputeFrame`, which follows scales), applying a weight by moving the target from the effector or by blending the
  three rotations (`IKBlendMode`); it is exact while the root's parents and the root scale uniformly. `IKWeight` turns
  an IK node on and off over a time each way.
- **Detached effectors** (rigs whose hands or feet are IK controls: Blender's leg IK exported to glTF hangs the feet
  from the root, not from the shins): `TwoBoneIK::FindChain(skeleton, effector)` takes the effector's parent and
  grandparent as the middle joint and root; `FindDetachedChain(skeleton, effector, middle)` makes a chain of a named
  middle joint (the knee), its parent (the hip) and an effector that is no child of the leg
  (`TwoBoneIKChain::DetachedEffector`). It refuses joints that do not exist, a middle joint without a parent and an
  effector that is the middle joint or one of its parents (turning the chain would move it); an effector that is the
  middle joint's child makes the ordinary chain (a knee named for a foot that hangs from it). `SolvePose` takes the lower
  bone as the middle joint's distance to the control in the pose being solved, turns the root and middle joint, and
  writes the control's translation and rotation where the chain's tip ends, in the control's parent's space; it refuses
  (returns false, the pose unchanged) when that parent's frame has a scale of 0.
- **TwoBoneIK** (node type, category IK): Input pose, optional Target (a transform in `TargetSpace`, Character or World,
  or a joint with an offset in its or the character's space), optional Pole and optional Enable; without a Target input
  the `TargetJoint` property and `TargetOffset` (in that joint's space) are the target. An unset target, a joint the
  skeleton lacks or an effector with fewer than two parents passes the input through (`IsValidSetup`). `EffectorRotation`
  is `Animated` by default (the animation's rotation in character space): a target made from a position alone (a Vector,
  a joint and an offset) would otherwise snap the hand or foot to that target's rotation as the IK turns on; `Target`
  copies the target's rotation (a weapon's grip), `Chain` turns it with the chain. Esoterica's `chainRotationWeight` (a
  twist towards the reference pose's bend plane) is not ported: the Pole input and the rest hinge say the bend plane,
  and an arm without a Pole bends in its animated plane (Esoterica's weight 0).
- **FootIK** (node type): LeftFoot and RightFoot (ankles; their parents and grandparents are knees and hips), Pelvis
  (optional), `LayerMask`. Each update it requests two probes (`GraphContext::RequestProbe`): straight down in the
  character's space from the hip's height above where the foot was in the last update (the rest pose at first), reaching
  `MaxStepDown` below the character (the ray's length is that reach times the animator's scale: probes are cast in the
  world). After physics its task reads the hits in character space (the hit's plane at the
  foot, since the character moved after the probe was aimed), lowers the pelvis by the lower foot's ground (at most
  `MaxPelvisDrop`, at `PelvisSpeed`), moves each foot by its ground's height, turns it to the ground's normal (at most
  `MaxFootAngle`; `AlignToGround` off keeps the animation's turn) and solves the legs, straight legs bending towards
  `KneeDirection`. With `LockFeet` (the default), while the input's Foot events (a clip setup's Foot track, played by a
  Clip node) say a foot is down (as Esoterica's phase groups: the left foot during `LeftFootDown` and
  `RightFootPassing`, the right one during `RightFootDown` and `LeftFootPassing`, with weights summing to at least 0.5)
  it stays where it went down in the world, until the event ends or it drifts `MaxLockDistance` from where the
  animation puts it (then it waits for the event to end); a foot let go returns over `UnlockTime`, and one that locks
  while returning locks where it is. Lock feet only where the character moves as its clips do (root motion): a
  character a script moves at its own speed drags locked feet until they let go. The weight (Enable, `BlendInTime`,
  `BlendOutTime`) scales every offset, turn and lock's pull; at 0 nothing is requested and locks are dropped.
- **FootIK on IK-control feet:** the optional `LeftKnee` and `RightKnee` properties name the knees of a rig whose feet
  are controls (the Third-Person robot's `Foot.L` and `Foot.R` hang from `Bone`, not from the shins): with a knee named,
  that leg is a detached chain (`FindDetachedChain(skeleton, foot, knee)`; the knee's parent is the hip) and the foot
  goes where the solved leg ends; without one, the foot's parent is the knee, as before. Controls outside the pelvis
  (hanging from the root) do not move with it, so when the pelvis drops they move down with it before the legs are
  solved (`FootIKLeg::FollowsPelvis`; once, when both feet name the same control): each still ends its leg with its
  length, and the lower foot reaches its ground through the drop. Controls below the pelvis move with it already and
  are left alone. The reach a culled animator publishes (`ExtendReach`) counts such a leg from its hip to the knee, the
  knee to the control (rest pose) and what hangs below the control.
- **State between updates:** the foot IK task keeps its feet, pelvis offset and locks in its node (`FootIKRuntime`,
  reached through the task's pointer); only this animator's update and stages touch it, so evaluation stays parallel and
  deterministic (`Animation.Graph.IK` compares runs with 1 and 7 threads bit for bit).
- **Stages:** FootIK's task runs after physics (`PoseTaskStage::PostPhysics`): probe hits are read at the world
  transform the frame draws the animator at. TwoBoneIK's runs after physics only when its target or pole is a transform
  in World space (`TwoBoneIKTask`); targets in the character's space and joint targets need no world, so it runs in the
  first stage (`TwoBoneIKCharacterTask`, stage Any) and the animator's pose and attachments do not wait for the
  post-physics stage (a hand on a weapon). The animation system casts the probes and runs the stage ([Graphs in the
  Animation system](#graphs-in-the-animation-system)); tests inject results with `GraphTestHarness::SetProbeResult`.
  Suites: `Animation.Graph.IK.Solver` (the solver), `Animation.Graph.IK` (the nodes on the harness) and
  `Animation.Graph.System` (FootIK through the system's probes on box3d colliders); the feature project's
  `ArmIK.stanimator` uses both nodes, and `ArmGrip.stanimator` grounds the arm's `Grip` control (a joint under the
  shoulder where the wrist rests) through FootIK's knees, checked by the feature test.

### Graphs in the Animation system

`AnimationSystem` runs animators whose controller is a graph that compiles beside version 1 animators, with every node
family above (Esoterica's `EntitySystem_Animation.cpp`, `Component_AnimationGraph.cpp` and
`ResourceLoader_AnimationGraph.cpp` read for the stages). A graph that does not compile plays the animator's clip and is
reported once.

- **Assets through the set:** the asset set of a graph controller loads the graph's resources by handle
  (`AnimationGraphDefinition::GetResources`) through **`AnimationGraphResources::Resolve`**
  (`AnimationGraphResources.h`, which previews and tools use too): a clip setup is loaded with its clip and handed to
  instances bound to it, and bound again when a re-import replaces the clip. A resource of a type the controller's
  registry does not accept for the property (`AnimationNodeRegistry::AcceptsAssetType`), one that fails to load, or a
  clip setup whose clip does not load, is missing: its node plays nothing and the set reports it once, naming the setup
  and its clip. The set makes the `AnimationGraphBinding` once for the skeleton and computes the reach: the union of the
  clips' reaches (`AnimationReach::Compute` per clip source), with and without root motion. Nodes that move joints
  beyond their clips grow it (`AnimationNodeDescriptor::ExtendReach`, the largest distance over the graph's nodes, times
  the clips' largest scale when above 1): TwoBoneIK by the chain below its root joint (`Skeleton::GetChainLengthBelow`,
  measured in the rest pose), FootIK by its legs' chains plus `MaxPelvisDrop`, an overlay Layer by nothing. A graph with
  a node whose distance has no bound (additive and model-space Layers) or a clip without a reach has none (no culling
  bound, as version 1 has for such a clip), so a `WhenVisible` animator is never culled while part of it shows.
  Animators wait while a resource loads, except those already playing an older version of the graph (a hot reload, a
  re-import): they play on with their instance (`AnimationSystem::KeepsPlayingGraph`), which holds what it uses, until
  the new one can be made. Each change gives the set a new `GraphVersion`.
- **Instances on the main thread:** an animator's `GraphPlayback` (`AnimationSystem.h`) holds its
  `AnimationGraphInstance`, its event tracker and its local pose; it is made (again) in the synchronization step when the
  set's version changes. A hot reload keeps the values of the parameters the new graph has with the same name and type
  (values given while the old instance plays on go to it and carry over; `GetParameters` answers as the new graph will
  have them); values given while the controller loads (`IAnimatorControl::SetFloat`... before it is known to be a graph)
  are kept and applied once it is. The new instance continues the old one: its root starts at the old root's sync time
  (`AnimationGraphInstance::SetStartTime`, `GetRootTime`), its state machines resume the states the old ones held as far
  through them (`AnimationGraphStates::GetHeldStates` and `Resume`), and its tracker takes over the events the old one
  was receiving (`SampledEventTracker::TakeOver`; the old instance is kept for two updates, since the events' names view
  its assets), so a reload neither restarts the graph nor reports again the events it goes on sampling the same way
  (`SampledEvent::IsSameEvent`: a graph event of the same node, id and type; a clip event of the same clip object, so
  those of a re-imported clip start again). The root motion setup is shared by the set and held by the playback (a
  `Ref`), so tasks waiting for physics keep a valid pointer. What animators rarely have (pending graph values and state,
  a debugging record, a clip played directly) lives in `AnimatorRecord::Extras`, made when needed and dropped when
  empty: the record every animator steps through stays small (`Perf.Animation.CulledAnimators10k`).
- **World transforms:** graphs see the entity's position, rotation and uniform scale (`AnimationTransform::Scale`,
  Esoterica's uniform-scale `Transform`): poses are in the entity's model space, which its scale scales, so a world-space
  hit comes into a scaled character (the Third-Person robot's 0.4) through the scale. A non-uniform scale is taken as the
  mean of its factors, with one warning per instance. Root motion deltas keep a scale of 1.
- **Two stages:** the update's jobs run `Update` (at the entity's world transform, read on the main thread before the
  jobs) and the pre-physics tasks; a graph whose tasks wait for physics publishes nothing yet (the pose before shows
  meanwhile). `OnLateUpdate` (after the fixed steps) runs those graphs' post-physics stage at the transform the frame
  draws the entity at (`Scene::GetDrawnTransform`: interpolated when the scene interpolates, so joints placed at hits
  land on them where the skinned mesh is drawn, not up to a fixed step away). Their probes, requested in the world of
  the update's transform, are carried along with the entity to that transform and cast on the main thread in one batch
  (`IPhysicsQueries::Raycast`, no triggers; rays that are no ray miss uncast), ignoring the nearest entity at or above
  the animator with a character controller (`ICharacterControl::HasCharacterController`: a mesh under a character's
  entity does not stand on its own capsule), else the animator's body. A probe's `MaxDistance` is the world's (a node
  scales its character-space reach by `WorldTransform.Scale`). Then the post-physics tasks run in jobs, and the poses
  are published and the attachments placed before anything is drawn: a frame never draws an unposed mesh. Attachments of
  such a graph are placed once, by `OnLateUpdate` (`AttachmentPass::PostPhysics`, which walks only the attachments the
  update's pass left for it: `m_LateAttachments`), never in the update with the pose before; bodies they carry are where
  the pose put them for the next frame's physics (a frame behind, as for any pose). Graphs without post-physics tasks
  publish in the update, as version 1 animators do. The Scripting system's `OnLateUpdate` runs before Animation's: a
  script that reads `GetJointTransform` in its late update (a camera following a hand, aiming) sees the previous frame's
  pose of a graph that finishes after physics, and this frame's of one that does not.
- **Culling:** an unseen `WhenVisible` graph still updates (events, root motion and parameters go on exactly as in a
  visible run) but runs no task and casts no probe; a paused frame poses a reported graph at its time by running the
  tasks its latest update recorded and did not run (both stages, probes cast where it is drawn). It is not updated
  again: an update, even of zero seconds, consumes triggers and may take transitions, which wait for the game to go on.
- **Events and root motion:** the tracker's new events from the active branch that are not ignored reach the listeners
  (`IAnimationEventSource`, scripts' `OnAnimationEvent`: a clip setup's ID events by their id, its Foot events by their
  phase's name; nameless ones, transition windows without an id, are left out) once, when they start, with no state
  name and time 0 (unlike version 1, whose state events carry their state and time; a duration event is reported at its
  start only; an event sampled twice in
  the update it starts in, on both sides of a loop seam or in a state left and entered again, is new once, with its
  most relevant sample). The tracker follows `c_GraphEventCapacity` (64) distinct events at once (more are dropped and
  counted), so a graph animator holds a few kilobytes of event lists, not the instance buffer's 256 per list; the
  root's delta goes
  through `ApplyRootMotion` while the component applies root motion (else the pose keeps it).
- **Control:** `SetFloat`, `SetBool`, `SetTrigger` and `ResetTrigger` set graph parameters by name and type (Bool does
  not set a Trigger here; a Float must be finite), and so do the setters of the types only graphs have (version 1
  controllers refuse them): `SetVector` (finite), `SetID` (by name: `MakeAnimationID`, empty for none), `SetTarget` (a
  position and a rotation, normalized, in the space of the node that reads it: TwoBoneIK's `TargetSpace`, World for
  gameplay targets such as a door handle or an aim point), `SetJointTarget` (a joint of the skeleton, refused once the
  skeleton is in when it lacks it, with an offset in the joint's space) and `ClearTarget` (unset: TwoBoneIK turns off).
  Scripts reach them through the SDK's `Animator` (host functions `AnimatorSetVector` to `AnimatorSetJointTarget`).
  `Play` and `CrossFade` force a state of the graph's state machines through `AnimationGraphStates::Request` (a name, or
  `<machine node id>/<name>` when machines share it; a fade that is finite and not negative): the machine takes it in
  its next update, which plays the target at its start as the machine's own transitions do, so a fade lasts its seconds
  from the update after the call (version 1's fades count the update they are asked before). Asked while the animator's
  instance is of an older version of the graph (a re-imported clip or edited clip setup that loaded, a hot reload, not
  yet made again), a state the new graph has is played by the instance that plays on, at once, if it has it too (a jump
  pressed during the load happens), and the new instance takes it over where it is; otherwise, and while the controller
  loads, the state waits for the new instance (its name is checked then: a state the graph lacks is reported once, as a
  warning). An instance made again starts each machine that ran in the state the old one was in, as far through it, or
  in the state it was asked for (with its fade), from that state's start, so a reload never sends a character back to
  its entry state. A request made before the graph's first update applies only to machines that start in that update;
  others drop it. `PlayClip` refuses graph animators. The state queries answer for the outermost machine that runs, the
  first in the order the result's inputs reach them depth first (a `LayerBlend`'s Base before its layers, whatever order
  the document lists the machines in), until the next update, with the request; `animation.info` reports them for graphs
  with one. `GetParameters` lists the Float, Bool and Trigger parameters; `FindGraphInstance` gives the instance (tools,
  `animation.info`). The setters are per-frame calls that allocate nothing (`SetControllerParameter` takes its state
  machine fallback as a template). Graphs play forwards: a negative component speed holds them. `PlayOnStart`, `Loop`
  and `Clip` are version 1's.
- **Preview:** `AnimationPreview` plays a graph from its start to the asked time in steps of `c_GraphStep` (at most
  `c_MaxGraphSteps`; probes miss) with `Request::Parameters` (each name once, of the parameter's type; Bool also sets a
  Trigger); `SetParameters` replaces them. That is for poses at a time (captures, agents): every change plays from the
  start again. A live request (`Request::Live`, `animation.preview {live: true}`; what the graph editor's Parameters panel
  uses) keeps one instance running after the pose at its time: `Update(deltaTime)` advances it by the frame's time (the
  editor passes its frame time; at most `c_MaxLiveStep` per update), `SetParameters` gives the running graph the values
  that changed (those no longer given go back to their defaults; a trigger the graph consumed fires again when given
  true again) without starting it over, so transitions, blends and eases answer a change as in play, `SetPaused` holds it
  and `Step` advances it by a time. `GetLiveValues` gives the values the running graph was given, its triggers as it left
  them. `AnimationPreviewStats::GraphUpdates` counts the graph updates previews ran. A state asked of a graph, or values
  asked of an animator without a graph that compiles, is the request's fault.
- **The graph editor's preview** (`UI/AnimationGraphPreview.h`, `AnimationGraphPreviewLink`, drawn and driven by the
  Parameters panel): while the scene is edited, the selected animator whose controller is the edited graph runs it live
  with the panel's preview values (`AnimationGraphEditorState::GetPreviewValues`, compared by `GetPreviewVersion` and the
  document version; a Target value is a character-space point). Changed values reach the running graph without starting
  it over; an edit of the graph starts it over (the controller is replaced); a fired trigger shows "Set" until the graph
  consumed it. Pause, Step (1/60 s) and Restart sit beside the Preview toggle, with a note saying why nothing runs (no
  such animator selected, the game playing, another preview posing the animator: an `animation.preview` request or the
  Clip Timeline's is left alone until Restart). Closing the panel ends its request (`EditorPanel::OnClosed`); behind
  another tab the graph goes on. Test: `Editor.UI.AnimationGraphPreview`.
- **Stats and tests:** `AnimationSystemStats::Graphs`, `PostPhysics` and `Probes`. Tests: `Animation.Graph.System`
  (poses and root motion equal a version 1 animator's, events once, culled graphs keep events and motion, reloads and
  loading keep values, probes after physics, probes and IK in drawn space on an interpolated, scaled character's mesh,
  paused frames that update nothing, `Play` and `CrossFade` on graphs, upgraded controllers beside version 1 ones,
  FootIK on box3d steps, slopes and drops at scales 1 and 0.5 and on a body moved under a foot, hot reloads that play on
  while the new graph's clips load and continue where they were, states played meanwhile by the instance playing on, with
  the debugger and a recording following across the swap), `Animation.StateMachine`'s thread test (graph animators
  give the same poses, motion and events with 1 and 7 threads), `Animation.Graph.Preview`, `Animation.Sweep` (damaged
  version 2 documents are refused, or load, save again and run), `Editor.Animation`; `Perf.Animation.Graph1000`
  (provisional, target three times `Evaluate1000`'s measurement) and `Perf.Animation.FootIK100` (provisional: 100 legs
  standing on box3d steps, 200 probes a frame); the feature scene's "Graph Rig", "Values Rig", "Clip
  Rig" (`ClipEventFeatures` hears `Swing.stclip`'s events) and "States Rig" (`AnimationStateFeatures` forces its states).

### A character's graph: the Third-Person robot

`Samples/ThirdPerson/Assets/Animations/Robot.stanimator` is the reference for a game character's graph: a version 2
graph made in the editor through commands, as agents make one (people do the same in the graph editor:
[Manual/Animation.md](Manual/Animation.md)). Copy its shape for a new character and change the clips, speeds and joints.
The command sequence that made it was not kept; the same recipe on the feature arm (clip setup with a Foot sync track,
Move blend, jump, masked gesture layer with a restarting any-state transition, FootIK with knees) is a command script
that runs in CI (`StrataTests/Editor/AnimationGraphCommands.json.in`, test `StrataEditor.AnimationGraphCommands`).

- **How it was made.** `animation.upgradeController {controller}` turned the version 1 controller (states Idle, Walk,
  Run, Jump, Wave and Dance; Walk and Run with `Footstep` events) into one state machine and wrote the footsteps into
  `Robot.Walk.stclip` and `Robot.Run.stclip`. `clip.setEvents` then gave both setups a sync track `Feet` (Type Foot,
  Kind Duration, `Sync`: `LeftFootDown`, `RightFootPassing`, `RightFootDown`, `LeftFootPassing`, their times read off
  the keys of the clips' foot joints: where each foot reaches the ground and where it passes the other) beside the
  `Footsteps` ID track (immediate `Footstep` events at the contacts); `clip.create` made `Robot.WalkJump.stclip` (the
  running jump, no loop) with a `Feet` track of its own (`LeftFootPassing` in the air, `LeftFootDown` at the landing).
  `animgraph.setParameters` (`Dance` from a Trigger to a Bool, `ThumbsUp` added), `animgraph.setBoneMask`, then
  `addNode`, `connect`, `addState`, `addTransition`, `setTransition`, `setNodeProperties` and `removeNodes` reshaped
  the graph, `animgraph.info {controller, graph}` and the answers'
  `compiles` checked each step, and `animation.info {entity}` while playing checked the result. Every step is one undo
  step. A later pass replaced the shared `UpperBody` mask with a mask per gesture (`setBoneMask`, `BoneMask` nodes into
  the states' `LayerBoneMask`) and the gestures' transitions between states with any-state ones (`removeNodes`,
  `addTransition {anyState}`, `setTransition`).
- **Parameters:** `Speed` (Float, the ground speed in m/s), `Grounded` (Bool, default true), `Jump`, `Wave` and
  `ThumbsUp` (Triggers), `Dance` (Bool). Bone masks `WaveArm` (`Head`, `Shoulder.R`, the right arm and fingers) and
  `ThumbsUpArm` (`Head`, the right arm and fingers, `LowerArm.L`), weight 0 by default: a gesture takes only the joints
  its clip moves, since a joint the clip does not animate plays its rest pose and would pull the walking arm and torso
  out of the cycle.
- **Root graph:** a `LayerBlend` (`OnlySampleBaseRootMotion`) whose Base is the `Locomotion` machine and whose one layer
  (`Layer`, Overlay, no mask of its own: each gesture state gives its `LayerBoneMask`) is the `Gestures` machine, under
  a `FootIK` whose Enable is a `BoolParameter` of `Grounded`.
- **Locomotion** (the machine `IAnimatorControl` and `animation.info` report: the Base comes before the layer). State
  `Move` plays a `Blend1D` of three Clip nodes, Idle (0), Walking (3) and Running (6.5), over a `FloatEase` of `Speed`
  (`EaseTime` 0.25 s, `InOutSine`), so walking and running blend by speed and their feet stay in step: the Blend1D moves
  both clips through the blend of their `Feet` tracks. The Walking and Running Clips play at `Speed` 2 and 2.4 (the
  robot's clips are slow for the controller's 3 and 6.5 m/s), and Running's `StartSyncEventOffset` is 1 so that its
  cycle starts on the same foot as Walking's. `Jump` and `WalkJump` are entered from any state when the `Jump` trigger
  is set, with `Speed` below or above 0.1 (`ParameterConditions`), `OffsetTimeInSeconds` 0.12 and 0.1 s in (past the
  crouch: the controller leaves the ground as the trigger is set), and left for `Move` once `Grounded` holds after
  `ExitTime` 0.4. `WalkJump` lands into `Move` with `TimeMatch` `MatchSyncEventIDAndPercentage`: the walk or run cycle
  starts at the sync event of the name the jump is in (`LeftFootPassing` in the air, `LeftFootDown` on landing) and as
  far through it, so the feet go on where the jump left them. `Dance` is entered while the `Dance` Bool holds and
  `Speed` is below 0.1, and left when it clears.
- **Foot sliding** is measured, not judged by eye: the ground speed a clip shows is the speed of a planted foot in the
  clip (the foot joint's world position over the frames where it stays lowest, from the model's keys), times the
  model's scale (the robot: entity 0.4 times its armature's 100) and the Clip's `Speed`. At `Speed` 2 the walk's planted
  feet move at about 2.8 (left) and 3.2 m/s (right) against the controller's 3; at 2.4 the run's at about 5.8 and 7.0
  m/s against 6.5 (its contacts are short). The left and right feet differ in the clips themselves, so no one `Speed`
  removes all sliding; `LockFeet` would, for a character moved by root motion.
- **Gestures** (the masked layer): an off state `None` (`IsOffState`, a `ReferencePose`) and `Wave` and `ThumbsUp`
  (Clips without loop, each with its mask), entered from any state on their triggers (`AnyToWave`, `AnyToThumbsUp`:
  `CanTransitionToSelf`, 0.2 s, masks blended in over 0.33 s) and left for `None` by a `StateCompletedCondition` over
  0.3 s. A gesture interrupts the other, and a second press during a gesture restarts it: the trigger is used up at
  once, so no press waits to fire after the gesture ends. The layer's weight is the states' (0 in `None`), so the legs
  walk, run and jump below a wave.
- **FootIK** (`Pelvis` `Body`, feet `Foot.L` and `Foot.R` with knees `LowerLeg.L` and `LowerLeg.R`: the robot's feet
  are IK controls, [Animation IK](#animation-ik)): `MaxStepDown` 1, `MaxPelvisDrop` 0.6, `PelvisSpeed` 2, `BlendInTime`
  0.15 and `BlendOutTime` 0.1 s, so it lets go in the air and takes hold on landing. `LockFeet` is off: the script moves
  the controller at its own speed, not by root motion, and locked feet would be dragged.
- **Scripts** (`Samples/ThirdPerson/Scripts`): `ThirdPersonPlayer` sets `Speed` and `Grounded` every update, sets `Jump`
  when it jumps, `Wave` and `ThumbsUp` on the input actions `Gameplay/Wave` and `Gameplay/ThumbsUp` while grounded (also
  while walking or running; the field `Gestures` counts them) and holds `Dance` from the `Gameplay/Dance` action while
  standing until a move or a jump clears it; its field `AnimatorState` is the index of `GetCurrentState()` in
  `ThirdPerson::c_AnimatorStates` (`Move`, `Jump`, `WalkJump`, `Dance`). `Footsteps` plays a step on each `Footstep`
  event, once within `MinInterval` (0.12 s): while walking and running blend, both clips emit their steps in step.
  `MenuRobot` dances with the `Dance` Bool and waves with the `Wave` trigger.
- **Tests:** `StrataEditor.ThirdPerson` plays `StrataTests/Editor/ThirdPersonCommands.json.in` and reads the graph
  through `animation.info` (`/graph`, `/state`, `/parameters/<name>`): walking in `Move` at a `Speed` of at least 2.9, a
  wave while walking (`Wave` consumed, still `Move`), a thumbs up and a running jump into `WalkJump` (both triggers
  consumed), the standing jump into `Jump`, a dance that a move ends, and standing on the 22 cm `Step` of Island B
  (`Course.stscene`) with `Grounded` true and its feet at two heights (markers `AttachToJoint` on `Foot.L` and `Foot.R`:
  the left on the floor about 0.5 below the right, in the robot's space), and a second wave while one plays (the trigger
  consumed at once, not kept for later). A check that waits for a value earlier steps may already have reached passes
  before what it waits for happens: `MaxJumpHeight` keeps the last jump's height until the next jump starts, so the old
  jump check sets it to 0 before pressing Space, as every such check must reset what it reads. When a check fails, find
  why in the update that should have done it ([Animation debugging](#animation-debugging)): `animation.record` around
  the action, then `animation.debug {entity, update}` shows the parameters as each update began (`consumedTriggers`
  says which update used a trigger), the state machines' states and transitions under way, and the nodes that ran with
  their weights; the graph editor's debug mode shows the same on the canvases. `Editor.Animation`
  upgrades the sample's version 1 controller, kept as `StrataTests/Editor/Fixtures/ThirdPersonRobotV1.stanimator`, and
  checks its footsteps in clip setups.

### Animation debugging

What a graph did in an update, ported from Esoterica's graph recorder and debug views (`Animation_RuntimeGraph_Recording.*`,
`DebugView_Animation.cpp`, the graph editor's debugger in `ResourceEditor_AnimationGraph.cpp`):

- **Snapshots** (`Animation/Graph/AnimationGraphDebug.h`): an `AnimationGraphSnapshot` is one update of one animator in
  plain copies: the update's index and delta time, the parameters as the update began, every node's activity, weight
  (the share of the pose it gives the result: 1 at the root, passed on to inputs by each node's rule; a blend's by its
  selection or weights, a layer's by its weight, a state machine's to its states by the transition chain), times and
  duration (pose nodes) or value (value nodes, read again after the update without running anything new), each state
  machine's active state and transitions under way (progress, weight, duration), the root motion, the pose tasks with
  their stages and microseconds, and the sampled events with their status (entered, continued, exited:
  `SampledEventTracker`). `Prepare` sizes it for a definition once; `Capture` then allocates nothing.
- **Triggers as the update saw them:** a debugged instance (`AnimationGraphInstance::SetDebugging`) copies its parameters
  at the start of each update (`GetUpdateParameters`), and `ReadNodeValue` reads nodes that cache nothing (parameter and
  condition nodes) against that copy. So on the update a trigger fires a transition, the snapshot shows it set, its node's
  value true, and `ConsumedTriggers` marks it (set as the update began, reset by it); without this a consumed trigger
  would read false exactly when it mattered. An instance nobody debugs keeps no copy (`CaptureGraphSnapshot` of it shows
  the current values and no consumption).
- **The service is `AnimationSystem`'s:** `SetGraphDebugging(entity, true)` asks for an animator's snapshot at the end of
  each of its updates (`FindGraphSnapshot`; a graph whose tasks run after physics completes its snapshot in the late
  update; null while the animator is inactive or plays no graph), and times its pose tasks (`PoseTaskList::SetTimed`).
  For an animator no one asks about the update tests one null pointer, and its untimed task list one flag per task;
  `Perf.Animation.Graph1000` debugs nothing, so it measures that path (provisional until the reference machine
  measures it).
  `CaptureGraphSnapshot` copies the latest state of any animator once. A snapshot is prepared on the main thread
  (`PrepareGraph`), captured by the animator's job, read on the main thread.
- **Recordings:** `StartGraphRecording(entity, capacity)` keeps the last `capacity` snapshots (at most
  `AnimationGraphRecording::c_MaxCapacity`, and at most `c_MaxBytes` of slots: a snapshot costs about 120 bytes per node
  and 32 per pose task plus 6 KiB of event records, so a 300-node graph keeps about 1,300 updates) in a ring whose slots
  are prepared when it starts, oldest first through `Get`; it is shared (`Ref`), so it outlives play mode, and ends with the animator or when
  its controller stops being a graph (a graph of another definition starts it again). Updates are added only inside the
  system's jobs, each recording by its own animator's (`CopyFrom` reuses the slot's storage and leaves the definition's
  reference count alone); everything else, reading included, happens on the main thread between updates.
  `SetGraphParameterValue` sets a parameter of any type by name (what the debugger's live values use; non-finite vectors
  and targets are refused).
- **The editor's debugger** (`Editor/AnimationDebugger`, one per `EditorContext`): the animator the graph editor shows is
  debugged while a panel names it every frame (`SetTarget`; let go a frame after none does), and recordings are kept per
  animator until the project closes, with the animator's name and controller, so that a recording of an animator the
  game spawned stays readable after it is gone (by its id in `animation.debug` and `animation.record` stop; chosen in the
  Graph Debugger panel's recordings list). At most `c_MaxRecordings`, within `c_MaxBytes`: a new recording drops stopped
  ones, oldest first, and is refused while recordings under way leave no room. The panel's live parameters show the
  game's current values (a paused game included); drags are sent once, when they end. Debug mode covers the running game
  and recordings, not the graph editor's edit-mode preview (`animation.preview`). Tests: `Animation.Graph.Debug`
  (snapshots against the instance across a scripted run, consumed triggers, Blend2D and layer weights, the ring and its
  memory bound, the setters), `Editor.Animation.Debug` (the commands, spawned animators, the budget) and
  `Editor.UI.AnimationGraph.Debugger` (the canvas's debug mode and the panel with real input).

## Physics

`Strata/src/Strata/Physics/` holds the "Physics" scene system (`PhysicsSystem`), its world on box3d (`PhysicsWorld`), the
character controllers and box3d's tasks on the job system. How bodies map to components, the step and the write-back:
Docs/Architecture.md, "Physics"; capacities and growth: "World partition" below; the project's tuning (recycle distance,
sleep threshold): [Physics simulation](#physics-simulation); the project's step rate, which physics shares with scripts and
animation, and the rule that code reads the step through `Scene::GetFixedTimestep` and `GetMaxFixedSteps`: [Fixed
rate](#fixed-rate).

### Contact recycling

box3d recycles a touching contact instead of computing it again while neither body moved fast, both turned less than 10
degrees since the contact's points were computed, and their relative motion stays within the world's recycle distance
(`b3World_SetContactRecycleDistance`, 10 linear slops: 5 cm; non-touching contacts within at most 2 cm). A recycled contact
keeps its points' anchors and normal and moves their separations along ("same as sub-stepping"), skips the narrow phase,
and changes no touching state (no begin or end event while it is recycled); restitution still comes from the velocities
sampled every step, so it bounces. What it keeps stale is its geometry: a body can seem supported a little past an edge,
bump where tiles meet, or keep its old contact when teleported within the distance. The angle (cos^2 of 5 degrees) is a
box3d constant. Character controllers' presence bodies and kinematic bodies never recycle ([Physics
simulation](#physics-simulation)): a contact recycles only while both bodies allow it, and a recycled contact keeps its
points in the bodies' frames while a turning platform carries its riders, who then creep (0.70 m in 4 s on a platform at
2 m/s and 30 degrees/s, against 17 mm without recycling).

**The sweep** (`Tools/PhysicsSweep.py`, [Settling and the sweep](#settling-and-the-sweep); 2026-10-28, Release, the
reference machine with its temporary memory, so the times are about twice the reference's; CPU measures three interleaved
repeats, medians; the pits nine layouts each; the Physics Playground through the editor):

| distance | `Boxes70k` box3d / collide / recycled | pits 99% asleep, medians of nine layouts: 500 / 2,000 balls | tower of 20: drift | Playground pit asleep | worst extra bump at seams | ledge travel, worst extra |
| --- | --- | --- | --- | --- | --- | --- |
| 0 (off) | 18.4 / 3.29 ms / 0% | 10.8 / 26.7 s | toppled (28 m) | 12.8 s | 0 | 0 |
| 0.35 cm | 15.7 / 2.64 ms / 49% | 12.3 / 30.7 s | 9.4 mm | 10.5 s | 0.3 mm | 0 |
| 0.7 cm | 14.6 / 2.10 ms / 73% | 11.7 / 24.6 s | 5.1 mm | 10.5 s | 0 | 0 |
| 1 cm | 17.6 / 2.19 ms / 76% | | 6.0 mm | | 0.1 mm | 1.0 cm |
| 2.5 cm | 14.2 / 1.89 ms / 84% | 10.8 / 22.6 s | 9.2 mm | 12.3 s | 0.4 mm | 0.6 cm |
| 3.5 cm | 13.8 / 1.94 ms / 85% | 14.3 / 21.2 s | 9.2 mm | 15.8 s | 5.4 mm | 1.6 cm |
| **5 cm** (box3d's, kept) | 15.3 / 1.87 ms / 85% | 11.4 / 14.7 s | 9.2 mm | 15.5 s | 5.0 mm | 1.7 cm |
| 7.5 cm | 15.9 / 1.94 ms / 85% | 11.5 / 17.2 s | 9.2 mm | 11.8 s | 11.7 mm | 3.1 cm |
| 10 cm | 16.0 / 1.89 ms / 85% | | 9.2 mm | | 25.1 mm | 3.1 cm |
| 70 cm | | 12.3 / 18.8 s | | 10.0 s | 54.9 mm | 11.3 cm |

The pits and the Playground at Strata's sleep threshold, 0.08 m/s. **A pile's time to sleep is chaotic**: a ball starting a
bit elsewhere, or contacts tuned a few bits differently, change it by seconds, so the sweep plays each pit in nine layouts
(the helper's `--layout`: the same lattice with the balls' fixed offsets shifted among them) and compares medians; one run
of each, as the Playground's column is, ranks nothing. At the defaults the 500-ball pit slept after 7.2 to 22.5 s over the
nine layouts (median 11.4) and the 2,000-ball pit after 8.3 to 34.2 s (14.7); at 0, 0.35, 0.7, 2.5 and 7.5 cm one layout of
the 2,000-ball pit was not asleep within 40 s. The 500-ball pit's medians lie within 10.8 to 14.3 s at every distance, so
the distance does not change how soon it sleeps; the 2,000-ball pit slept soonest at 5 cm (every other distance's layouts
slept later than 5 cm's in 40 to 56 of the 81 pairs: a tendency, not significant over nine layouts). The sleep threshold
does matter: at 5 cm, 0.08 m/s put both pits to sleep sooner than box3d's 0.05 in every one of the nine layouts (500 balls:
median 11.4 s against 15.1; 2,000: 14.7 against 21.0, two of nine not asleep within 40 s at 0.05).

The platform column of the sweep (the riders' creep with recycling allowed on the platform: 17 mm at 0, 131 at 0.35 cm,
696 at 5 cm, 869 at 7.5 cm) is why kinematic bodies do not recycle: with that, it is 17 mm at every distance. Every distance
keeps the domino run (all 64 down in about 10.9 s), the Playground's stations (tower drift 8 to 11 mm, 8 ghosts on the pit
floor, 500 balls in the pit, 64 dominoes) and the crate a character pushes (3.0 m in 2 s; 2.76 m at 70 cm). The bumps at the
seams of 1 m tiles are mostly the tiles' inner edges, with or without recycling (boxes sliding at 2 m/s rise 44 mm at
distance 0, balls rolling at 8 m/s 130 mm): recycling adds a few millimeters to those. On a triangle mesh it removes one (a
box sliding at 2 m/s rose 47 mm at distances up to 2.5 cm, none from 3.5 cm on).

**The rule and the defaults.** The spec's rule (ghost gate against distance 0: seams at most 2 mm and ledges at most 1 cm
more, the crate within 5%, every domino down, the tower within 10 mm or 1.2 times distance 0's; cost gate: `Boxes70k`'s
box3d step within 3% of the best; then the shortest time to sleep) passes only 2.5 cm through both gates, and its
acceptance requires the chosen distance to put the 2,000-ball pit to sleep no later than box3d's 5 cm. Over nine layouts
2.5 cm's median is 22.6 s against 5 cm's 14.7 s (one layout not asleep within 40 s), so 2.5 cm fails the acceptance, no
other distance passes the gates, and distance 0, the gate's reference, topples the tower: Strata keeps box3d's 5 cm
(`c_DefaultContactRecycleDistance`) and states the cost, up to 5 mm more over tile seams that bump 12 to 44 mm anyway at 1
to 2 m/s, and up to 1.7 cm further past a ledge, against a 47 mm bump on triangle meshes that 5 cm removes. (The first
sweep ranked the distances by one run of the 2,000-ball pit each; that ranking was the pit's chaos, and these medians
replace it.) Bumps at the seams of a tiled floor call for one collider or a triangle mesh, not a shorter distance, which
removes at most the 5 mm recycling adds; lower the distance where bodies must leave ledges promptly, and raise it only
after looking at seams and edges. The sleep threshold goes from box3d's 0.05 to 0.08 m/s (`c_DefaultSleepThreshold`):
both pits sleep a quarter to a third sooner (above), every probe and station came out the same, and 0.12 m/s, faster still,
stops slow rolling and sliding visibly early. The contact tuning became fields of the section because each changes how long
piles settle by more than a tenth (hertz 20: the tower leans 88 mm and the pit sleeps at 29 s; damping 5: the pit does not
sleep in 30 s, 20: 28 s; push speed 1 m/s: 25.9 s; single runs of the pit, so these show the knob matters, not by how
much); box3d's values stay the defaults. Two collision steps per fixed step double the cost and keep the pit awake.

**The owner's "0.7"**, read every way, asked whether it puts more bodies to sleep and makes piles steadier: the distance
does not put bodies to sleep sooner in any reading, the sleep threshold does (above). 0.7 cm (1.4 slops) recycles 73% of the
busy boxes' contacts and passes the ghost gate; its pits sleep after 11.7 and 24.6 s (medians, 5 cm: 11.4 and 14.7) and the
Playground's after 10.5 s (one run; 5 cm: 15.5), all within the pits' chaotic spread; its tower stands (5.1 mm). 0.7 of
box3d's 5 cm (3.5 cm): 14.3 and 21.2 s, with 5 cm's bumps. 0.7 m recycles contacts over 70 cm of relative motion: boxes
sliding at 0.5 m/s over tiles bump 59 mm (4 at distance 0), a box leaves a ledge 11 cm further before it drops and the
pushed crate goes 11% shorter than without recycling, while its pits sleep after 12.3 and 18.8 s and the Playground's after
10.0 s, no sooner than 5 cm's beyond the spread. 0.7 of the slop (0.35 cm): 12.3 and 30.7 s, otherwise like 0.7 cm. 70% of
contacts recycled is reached at 0.7 cm by the busy boxes and at every distance from 0.35 cm by the pits over a whole run
(94-96%). The recycle angle, box3d's constant (cos^2 of 5 degrees; "0.7" as its stored form would be about 66 degrees): not
measured, as there is no evidence the angle limits recycling. The spec's trigger for a throwaway build is a recycled share
flat across distances while bodies turn, and it is not: in the 2,000-ball pit's busy phase (steps 5 to 44, balls falling
and rolling) the share rises with the distance from 26% at 0.35 cm to 44% at 5 cm and 49% at 10 cm, and over the dominoes'
whole run from 84% to 92% and 93%. Over a whole run the pits' share is flat only because it is saturated: 94-96% of the
awake contacts recycled leaves any angle at most the other 5%.

### Physics instruments

What a step did is kept as the world steps, so that what is read every frame takes constant time: `PhysicsStats` holds it
with the counts `PhysicsWorld::GetStats` walks the records for (`physics.stats` and tests only, never every frame), and the
scene service `IPhysicsDiagnostics` (`Scene/SceneServices.h`, `PhysicsStepInfo`) gives the part that needs no walk to code
that may not include the Physics module: the runtime's perf log, `editor.status` and the Streaming panel.

- **Bodies.** The moving bodies in the simulation (dynamic and kinematic bodies of entities in it, and the character
  controllers' presence bodies) are counted where bodies enter and leave the simulation (`UpdateMovingCount`, the
  presence bodies in `ApplyCharacterChanges`); with box3d's awake count they give the sleeping ones. `GetStats` asserts in
  Debug builds that the count equals its walk.
- **box3d's stages** (`PhysicsLibraryProfile`, `b3World_GetProfile` after each box3d step, summed over the fixed step) come
  in box3d's two levels: the stages pairs, collide, solve and sensors add up to the library step; constraints, transforms,
  refit, continuous (box3d's bullets) and sleep islands are parts of solve and never added to it; splitting islands runs
  beside the solve. Strata's parts: `ApplyTime` and `CheckedPairTime` are parts of `SyncTime` (with the characters,
  `CharacterTime`), `EventTime` a part of `ContactTime`, and `InstrumentTime` what reading box3d's profile and counters
  costs; `TotalStepMs` and `TotalLibraryMs` add up since the world was created, for tools to difference two reads.
- **box3d's counters** (`PhysicsLibraryCounters`: islands, contacts touching or not, the awake ones, the recycled ones)
  come from `b3World_GetCounters`, which counts box3d's memory with them and so walks every island and shared hull: it
  costs 0.09 to 0.10 ms at 70,000 boxes with 70,000 islands and with 7,000 (`Perf.Physics`, "Reading box3d's counters"),
  more than the rule's 0.5% of that scene's library step on the reference machine (43 us of 8.6 ms), so the world reads
  them after every box3d step only while detailed statistics are on
  (`IPhysicsDiagnostics::SetDetailedStats`: the perf lab, the settle helper, a game run with `--perf-log`,
  `physics.setDetailedStats` and the Streaming panel's "Count contacts"), and they read 0
  otherwise; `PhysicsStats::DetailedStats` and `PhysicsStepInfo::DetailedStats` say whether the last step read them (not
  yet right after they were turned on: the perf log's first row of a scene leaves their columns empty), and
  `IPhysicsDiagnostics::IsDetailedStats` whether they are asked for. `physics.stats {detail: true}` reads them once for
  its answer and turns nothing on. box3d resets its
  recycled count only in a collide pass, which runs only while some contact is awake: a box3d step after which no contact
  is awake counts 0 recycled, not the last pass's stale count. The awake contacts are counted after the step, so in a
  step where an island fell asleep the recycled ones can exceed them (their share is shown at most 100%).
- **Contact storage.** `b3World_GetMaxCapacity` is the most contacts box3d held at a step's start (a peak, not its
  storage); `ContactRoomGrowths` counts the box3d steps whose new contacts took the peak past the contact room box3d
  reserved (at least 16 contacts) or its next doubling: box3d's contact storage grew while playing. box3d makes a step's
  contacts in its pair update but adds them to the peak at the start of its next step, so the world reads the peak after
  every box3d step and credits a growth to the step before (`LastContactGrowthStepMs`, that step's library time); a
  growth in the world's last step is never counted. Piles of balls grow it once, as they form: the automatic room is 2
  contacts a body (`c_ContactsPerBody`, at least 2,048), while the 500-ball pit holds about 2,350 contacts (4.7 a body) and
  the 2,000-ball pit 12,200 to 12,700 (6.1 a body), and the Physics Playground's first play 3,152 in a room of 2,048 (the
  editor's next play reserves what it held: `PhysicsCapacityDemand`). The other settle scenes stay within their room
  (stacked boxes hold one contact a body). `c_ContactsPerBody` stays 2: a growth doubles box3d's arrays once, as play
  starts, where a larger room would reserve the memory in every world.
- **Settling** of the dynamic bodies a step wrote back: the fastest one's speed, those faster than the sleep threshold
  (`SettlingBodyCount`) and the RMS of the others' displacement in the step (`RestingJitter`, mm). The speed is a
  displacement over the fixed step, computed by `WritePose` before it overwrites the record's pose, and the sums are
  integers that combine exactly in any order, so they do not depend on the number of threads. box3d's sleep test uses its
  own sleep velocity (linear speed plus the angular arc over the body's extent), so a body counted settling may still fall
  asleep.
- **Surfaces.** `physics.stats` (`step`, `sleep`, `contacts`, `settling`; Editor, "Asset streaming commands"),
  `editor.status`' `play.running.physics` (`bodies`, `awake`, `stepMs`; also in `play.state` and `scene.info`), the
  runtime's perf-log columns `PhysicsStepMs`, `PhysicsLibraryMs`, `PhysicsAwakeBodies`, `PhysicsSleepingBodies`,
  `PhysicsContacts`, `PhysicsRecycledContacts` and `PhysicsMaxBodySpeed` (the log turns detailed statistics on for the
  scene it logs, so the contact columns fill from its next step on), and the Streaming panel's Physics row "Step 1.42 ms
  (box3d 0.91) - awake 1,204 of 9,876 - recycled 63%" (the share only while detailed statistics are on: its "Count
  contacts" check box runs `physics.setDetailedStats`).
- **Contacts nobody tracks cost nothing.** While no pair of entities is tracked (no listener, or nothing its entities
  touch), a step looks up no awake body's pair list (`PhysicsStats::PairLookupCount` 0) and resolves no end event; while
  nobody wants any contact (no listener of every entity and no watched entity), it resolves no begin event. A pair that
  becomes wanted while it touches is seeded from box3d's contacts after the next step, as before. While pairs are tracked,
  a step looks up only the awake bodies whose record counts pairs (`BodyRecord::PairCount`, kept equal to the entity's
  `EntityPairs` list wherever a list changes, `UpdatePairCount`; a record made for an entity that lists pairs already
  starts from its list; `GetStats` checks every count in Debug builds), and a body leaving the simulation looks for
  contacts to end only when it counts some: `Boxes30kTracked` looks up at most the 3,000 bottom boxes touching the floor,
  not every awake box.
- **Their cost** is timed inside the step (`InstrumentTime`; the perf lab's falling boxes print it with the decomposition):
  about 1 us a step at 70,000 boxes (0.01% of Strata's part) and 0.5 us at 10,000; the settling sums add a length and a
  few integer operations per written body inside the parallel write-back.
- **Where a step's time goes** (the perf lab's busy phase in Release, ms, the medians of three attempts), measured on
  2026-10-28 on the reference machine with its temporary memory and other builds running, so the times are about twice
  the reference's; the shares are what they show:

  | Scene | Strata's step | sync | checked pairs | events | write-back | pair upkeep | box3d's step | pairs | collide | solve |
  | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
  | `Boxes10k` | 1.17 | 0.19 | 0.07 | 0.07 | 0.76 | 0.00 | 1.60 | 0.15 | 0.24 | 1.08 |
  | `Boxes30kTracked` | 5.66 | 0.96 | 0.64 | 0.27 | 3.04 | 0.79 | 4.91 | 0.31 | 0.79 | 3.08 |
  | `Boxes70k` | 12.99 | 2.98 | 1.26 | 0.90 | 7.92 | 0.00 | 16.80 | 0.66 | 2.02 | 12.48 |

  The write-back is about three fifths of Strata's part, and box3d's solve three quarters of its own (at 70,000 boxes its
  constraints 8.2 ms, transforms 3.0, refit 0.8). Once the stacks stand box3d recycles 96.7% of the awake contacts at its
  5 cm.
- **The write-back after wave 7's step 4.** Timed in its parts at 70,000 boxes, the write-back above spent 2.8 ms on the
  main thread listing the moved bodies (a cache miss per body on its record), 0.8-1.0 ms fetching their components, 2.4-2.7
  ms writing the poses in parallel and about 1 ms telling the scene and handling outcomes. The main thread now only lists
  the bodies; reading records and components joined the parallel writes, and bodies below static parents are written in
  parallel too (`WriteBackDynamicBodies`). An interleaved A/B of five pairs (the settle helper's busy-phase medians, same
  machine and load) measured the write-back 7.03 -> 3.82 ms and Strata's step 11.06 -> 7.73 ms at 70,000 boxes, 2.60 -> 1.37
  and 5.15 -> 3.72 ms at 30,000 with the floor tracked, and 0.49 -> 0.29 and 0.70 -> 0.53 ms at 10,000. The
  synchronization before the step likewise reads the awake bodies' records in its parallel chunks, not on the main thread
  (`SyncEntitiesToBodies`): its part at 70,000 boxes went from 3.32 to 2.17 ms (five pairs).

### Settling and the sweep

The settle scenes (`StrataTests/src/Physics/PhysicsScenes.h`) are the engine's ways of bodies coming to rest: a pit of balls
of the Physics Playground's four materials (`BallPit2k`, `BallPit500`), a tower of its crates (`Tower20`), a pyramid
(`Pyramid15`), its domino run on a serpentine (`Dominoes64`), the ghost-collision probes (`SeamProbe`: boxes sliding and
balls rolling at 0.25 to 8 m/s over 1 m tiles and over a triangle mesh, and leaving a ledge), a character pushing a crate
and carrying one on its head (`CratePush`), boxes on a moving and turning kinematic platform (`KinematicPlatform`), a crowd of
1,000 walking characters (`Characters1000`) and the perf lab's falling box stacks (`Boxes10k`, `Boxes30kTracked`,
`Boxes70k`). `Tests::MeasureSettling` plays one with box3d's counters on and sums it up: when 99% and all of its moving bodies
first slept, the steps' and the library's milliseconds (and `SettleCpuMs`, the steps' wall time over the first 10 s), the busy
phase's medians as the perf lab takes them, the recycled share, the fastest body at 5 s, the resting jitter between 5 and 10 s
and the scene's probes, and box3d's contact room, peak and growths. The test binary's helper `--strata-test-helper=physics-settle
<scene> <seconds> <result.json> [--workers n] [--collision-steps n] [--recycle-distance m] [--sleep-threshold m/s]
[--contact-hertz hz] [--contact-damping ratio] [--contact-push-speed m/s] [--layout n]` runs one in a process of its own with
those settings (box3d's workers capped with `PhysicsTaskSystem::SetWorkerLimit`; `--layout`, 0 to 8, arranges the ball
pits otherwise: `CreateBallPit` shifts the balls' fixed offsets among them) and writes that summary, with the settings
used, as JSON.

`Tools/PhysicsSweep.py` (outside the repository's output: give it a directory) runs the helper per point under
`Tools/PerfLock.py`, one fresh process each: `distances` (the recycle distances on every settle scene, CPU measures three
times interleaved, the deterministic probe scenes once, also at 70 cm), `knobs --distance m` (sleep threshold, contact
tuning and collision steps one at a time), `workers` (box3d's worker count), `pits` (the two ball pits in nine layouts
per distance and sleep threshold, several runs at a time without the lock: their measure is simulated seconds),
`playground` (the Physics Playground through a headless editor and StrataCLI on a copy, as its regression plays it: per
distance 20 s of steps with `physics.stats` every 15, the script's stations, then the dominoes) and `report` (the tables,
the pits' medians and ranges over their layouts, and the rule of [Contact recycling](#contact-recycling) applied to what
it finds). An interrupted sweep continues: points already written are skipped. Rerun it when box3d is bumped or the
contact code changes, and keep `Physics.Settling` (the defaults' bounds, StrataTests/src/Physics/PhysicsSettlingTests.cpp,
each checked to fail with an absurd setting) in line with what it finds. Compare piles' times to sleep only over layouts:
one run is one trajectory of a chaotic system, and a platform whose math differs in the last bits plays another. So the
ball pit's bound in `Physics.Settling` is the slowest time seen over its layouts and over contact tuning a few bits off the
defaults (27.0 s) times 1.25, while the tower, the pyramid, the dominoes, the seams and the platform, which those
perturbations moved by less than 0.1 mm or one step, keep bounds of 1.25 times their measure.

box3d splits a step for the job system's workers and the stepping thread (`PhysicsTaskSystem::GetWorkerCount`). The
`workers` sweep of 2026-10-28 (4 to 24 workers, five repeats interleaved, on the reference machine with its temporary
memory and other builds running) kept that rule: box3d's step fell up to 12-16 workers and stayed level beyond (70,000
boxes: 27.6 ms at 4, 18.4 at 12, 18.2 at 16, 17.6 at 24; 30,000 tracked: 9.1, 5.8, 5.7, 6.2), and no count beat today's
by the 3% a change needs. A new rule is stated in the job system's workers (so tests see the same count on every
machine), never above today's, and keeps 5 workers for 4 job workers (`Physics.Box3D`'s golden-hash case checks it).

### Leaving the simulation

A body leaves the simulation when its entity becomes inactive (a cell unloading makes its top-level entities inactive in
one frame) or gets a transform it cannot have, and a moving one also when its entity is about to be destroyed; it
collides with nothing from that update on (no contact, query, sensor visit or sweep finds it). box3d disables it, which
takes its shapes out of box3d's trees; a static body without contacts that is not a trigger is parked instead
(`ParkStaticBody` in `PhysicsWorld.cpp`): its shapes keep their place and get a filter whose mask is empty
(`PhysicsFilters::MakeParkedShapeFilter`; their category stays, as box3d's trees sort by it), and box3d checks shape
filters before every pair, query, sensor visit and sweep. box3d disables the parked bodies 60 steps later, at most 1,024
a step and the time counted in `ChangeTime`, unless they came back first (their filter returns and their proxies are
made again, finding their pairs as enabling does) or went (destroyed with their entity: a cell's entities go within that
second, so its static bodies are never disabled first). A body with contacts cannot be parked: box3d keeps a contact
whatever the filters say, so only disabling ends it; triggers neither, whose visits box3d keeps. Code that sets shape
filters skips parked bodies (`SetLayerCollisionMasks`: they take the matrix when they come back or are disabled).
`PhysicsStats::ParkedBodyCount` and `physics.stats`' `bodies.parked` count them; `Physics.Lifecycle` checks what finds
and collides with them. In the request frame of `Perf.World.CellUnloadMaxFrame` this leaves Strata's own work, about 2
ms, instead of box3d's first disable of the cell's 25,000 static bodies (6.6 ms alone).

### Interpolation

Fixed steps run at the scene's step rate (60 per second unless the project's `Scene.Timing` says otherwise), whatever the
frame rate. Above the step rate most frames run no step: what the steps move would be drawn standing still and then
jumping a whole step, against a camera a script places every frame, which reads as judder (29.4 px peak to peak on a 4K
screen for the Third-Person robot at 702 fps in the wave 8 audit). A running scene that interpolates
(`Scene::SetInterpolation`, `Scene/SceneInterpolation.cpp`) draws what its steps moved between its pose before the latest
stepping frame's steps and its pose after them, a constant step behind the scene's clock, so motion is smooth at any frame
rate. The simulation is untouched: `TransformComponent`, `WorldTransformComponent`, the accumulator, the step count and
physics are those of a scene that does not interpolate (`Physics.Interpolation` and `Scene.Timing.Sweep` compare twins bit
for bit). The technique is the published one of fixed steps with state interpolation; extrapolation, which overshoots at
every stop and collision, and stepping physics by the frame's delta, which loses repeatability and every step-counting
tool, were rejected.

- **The set.** While the scene interpolates, an `UpdateWorldTransforms` before the fixed loop settles `OnUpdate`'s writes,
  and after a frame's steps a capture pass of `UpdateWorldTransforms` records every matrix it overwrites: so the set holds
  exactly what the steps changed (bodies, characters, what `OnFixedUpdate` moves) and what hangs below it (children,
  lights, cameras, attachments). Each entry has a role: **Blend** (its own transform changed in the steps: drawn between
  its two world poses, the translation linearly, the rotation by a normalized lerp along the shorter arc), **Compose**
  (moved only with an ancestor: its parent's drawn matrix times its current local transform, so an attachment that
  `PlaceAttachments` writes every frame stays on its joint, and a camera under a body sees what rides with it still) and
  **Exact** (drawn where it is). Roots blend and descendants compose because blending a descendant's world poses would
  lag its per-frame local writes (10.8 cm at 6.5 m/s). The set is kept parents first, in parallel arrays by slot, with a
  slot map by entity index that compares the whole handle. An entity that stopped moving is not recomputed by the next
  stepping frame, so it leaves the set then, logged as a transform change, and costs nothing afterwards.
- **The alpha.** `GetStepAlpha() = 1 - (1 - accumulator / step) / steps`, with `steps` those of the stepping frame that
  built the set: the drawn time `T + a - h` (T the latest step's end, a the accumulator, h the step) lies that far between
  the poses at `T - n h` and `T`. Frames without a step keep the set, so the alpha grows with the accumulator; hitches, time
  dilation and dropped backlogs only move the drawn time forward; at time scale 0 it freezes, and slow motion is drawn
  smoothly. It is final after the frame's steps (`OnLateUpdate`); paused, stepped and not interpolating it is 1.
- **Drawn matrices are computed when something draws.** `UpdateDrawnTransforms` (which `RenderScene::Sync` calls) brings
  the world transforms and then the drawn matrices up to date, Blend and Exact entries on the job system above 1,024
  entries, Compose entries after them in slot order, and returns at once while nothing changed (the same alpha, no write
  to an entry since): a run that draws nothing never blends, and a frozen alpha costs nothing. `GetDrawnTransform` is
  exact at any time (the cache when it is current, else computed from the set as the next update will: scripts reading it
  in `OnLateUpdate` get exactly what will be drawn).
- **Per-frame writes** to an entry, outside the capture: a translation of a Blend entry (more than 1e-5 of its distance
  from the origin, at least 1 m) draws it where it was put until the next step (a script's per-frame move, an edit while
  playing, a teleport outside the steps); a turn or a scale keeps the translation blending and draws the written rotation
  and scale on every frame (the player turning to walk, root motion's turn: blending the turn from the captured rotation
  would draw it lagging and catching up at every step); a write to an ancestor of a Blend entry, and a reparent of a
  Compose entry, draw it exactly; a write to a Compose entry changes only its local transform.
- **Exact when in doubt.** A teleport, a sheared world matrix, a failed decomposition, an entity created during the steps
  without an interpolated parent, and a step longer than box3d's maximum speed times the time it simulated
  (`Scene::c_MaxInterpolatedSpeed`, 400 m/s; `Physics.Settings` checks it against `b3DefaultWorldDef()`: a change of
  either changes both) draw exact poses: a wrong exact pose costs at most a step of judder, a wrong blend draws a streak.
  An entity created during the steps under an interpolated parent composes with it. A Blend's two poses share their
  scale's signs: a root's pose keeps its authored ones (Scale (1, 1, -1)) where a decomposed matrix folds a mirror into X,
  so the pose before the steps is rewritten with the root's signs (the same matrix; blending across would squash it
  through zero scale), and a mirror that flipped during the steps draws exact.
- **Breaks.** `Scene::BreakInterpolation` draws an entity and what blends below it where they are until the next step
  moves them: during the steps it applies to the poses they leave, outside them at once (logged as transform changes).
  `PhysicsWorld::Teleport` and `TeleportCharacter` call it; scripts call `ResetInterpolation`.
- **Clears.** Pausing (gizmos, picking and captures agree with what is drawn), stepped frames (`play.step`,
  `input.sequence`, `viewport.capture {atFixedStep}` armed while paused all draw exact poses), a change of the fixed
  timestep, the project turning `Interpolation` off, `SetInterpolation(false)`, start and stop empty the set, every
  entity of it logged as a transform change. Resuming needs nothing: the next stepping frame starts from the paused poses.
  A live capture armed while the game runs on the clock shows the first frame drawn after its step.
- **The switch.** A bare `Scene` does not interpolate. `GameRuntimeOptions::Interpolation` and
  `EditorContextSpecification::Interpolation` turn it on where time dilation is on: `StrataRuntime` outside `--frames`
  and `--seconds` runs when it renders, and the editor's Play and Simulate outside scripted runs (automation sessions
  interpolate). The project's `Scene.Timing` field `Interpolation` (default on; the section stays version 1) turns it
  off for a game; `Scene::ApplyProjectTiming` takes it and `Scene::Copy` carries it. Tests, tools and command files draw
  what they simulate. `play.state`'s `running.interpolation` and `physics.stats`' `interpolation` report it.
- **Who reads drawn transforms.** Mesh proxies (both draw paths: the GPU-driven path uploads every proxy change of the
  frame, and motion vectors follow the drawn instances, so a body now moves a frame's worth in every frame), skinned
  palettes (posed against the animator's drawn transform, or an interpolated skin would be posed back to its simulated
  place), point and spot light records and so their shadow views (moving casters are redrawn at the frame rate, never
  more often than a step frame redrew them), the scene camera and its lens' focus, and world-space text. Still simulated,
  up to a step off what is drawn while a game runs on the clock: the sky and the sun's direction, fog and post-process
  volumes, reflection probes, world-space game UI, editor gizmos and picking rays, audio (which smooths step motion
  already), world streaming (which must follow the game) and attachments placed outside their animator's hierarchy.
- **Rule for renderer code.** Place what is drawn with `Scene::FindDrawnTransform` after `UpdateDrawnTransforms` (worker
  threads may call it while nothing changes the scene), or with `GetDrawnTransform` (code that runs before the frame's
  render scene sync, as `SceneCamera::FromEntity` does), falling back to the world matrix; never read the set itself.
  Readers of `GetWorldTransformChanges` see the entities whose drawn transform jumped back to their world transform too.
- **Rule for game code.** Follow a moving body with `GetDrawnPosition`/`GetDrawnRotation` in `OnLateUpdate` (the
  Third-Person `FollowCamera` does); a camera that follows the world position sees the body judder against it. Teleport
  with `Teleport`, a controller's `Teleport` or, after setting a transform far away in `OnFixedUpdate`,
  `ResetInterpolation`. Move what others ride (a platform) in `OnFixedUpdate` or as a kinematic body, so carrier and rider
  are drawn on the same clock: a carrier moved every frame in `OnUpdate` is drawn where it is, its rider a step behind.
- **Latency.** Drawn time is a constant step behind the scene's clock instead of between none and one step: half a step
  more on average (about 8 ms at 60 steps per second; `FixedRate` 120 halves it), the same at worst. Cameras placed every
  frame are not in the set, so looking around is unaffected.
- **Memory and cost.** About 330 bytes per interpolated entity (the set, its rebuild scratch and the drawn matrix): 33 MB
  at 100,000 awake bodies. A scene that does not interpolate walks today's loop (the walk is instantiated per hook: no
  branch per entity). Interpolating, a stepping frame pays the capture and a frame without a step pays one blend per
  moving entity and the proxy and light placement a step frame paid before (`Perf.Scene.InterpolatedStepFrame100k`,
  `Perf.Scene.InterpolatedFrame100k`, `PerfGPU.Renderer.InterpolatedFrame32k`, all `Provisional`). On the development
  machine (wave 8, temporary memory): 100,000 moving roots cost 0.29 ms a frame without a step (the blend on the job
  system) and 5.5 ms a step frame against 2.6 ms without interpolation (the capture rebuilds about 170 bytes per moving
  entity a step, so it is bound by memory: its ratio, 2.1, is above the 1.5 target); 32,768 moving cubes render a frame
  without a step at 0.94 times a step frame's CPU time. In the editor, about 2,000 balls rolling in the Physics
  Playground's pit ran at 356 fps with interpolation and 501 without: the GPU redraws the moving casters' shadow views
  on every frame (`GPU.Shadows` 0.94 ms against 0.13, `GPU.Cull` 0.13 ms on frames without a step) and `Render.Extract`
  places them (0.25 ms against 0.04). With it off, `Perf.Scene` and `Perf.Physics` measured against 0.7.0 showed no
  difference beyond the runs' spread. Debug builds check the set with the caches (`ValidateInterpolation`), and the
  feature runs after every frame.

## World partition

`Strata/src/Strata/World/` holds the World asset (`.stworld`: layers, cells, the cooked index), the grid math, the
components `World` and `StreamingSource`, the streaming core `WorldStreamer` and the "World" scene system (Play and
Simulate); the editor's world is `StrataEditor/src/Editor/EditorWorld.h`, the cook `Editor/WorldCook.h`. How it all
works: Docs/Architecture.md, "World partition"; for people: Docs/Manual/Worlds.md.

- **Never copy a whole world.** The edited scene is the persistent scene plus the cells the editor has loaded around its
  camera (and the pinned, selected and dirty ones); `EditorContext::StartRuntime` copies exactly that and
  `EditorWorld::PrepareRuntimeCopy` adopts the copied cells, so play never holds more than the edit radius. Code that
  needs another cell loads it (`world.loadCells`, `EditorWorld::PinCell`) instead of reading the world's files.
- **Membership.** A loaded cell is a sub-scene whose top-level entities carry its `SubSceneComponent` (runtime only:
  never serialized, never registered). It changes only through `Scene::SetSubSceneOf` (`AdoptSubScene` for a new cell)
  and, in the editor, `EditorWorld` (`Recell`, `MoveEntities`), so undo steps record it (`EntityState::Cell`) and
  `SceneEdit::CheckCells` can refuse a step whose cell is not loaded. Only `EditorWorld` writes cell documents, through
  one `DocumentSaver` request per save from a `SerializedOnly` snapshot (`EditorWorld::BeginSave`, items with the UUIDs of
  each document's top-level entities as `SceneWriteOptions::Roots`), then the World document with the cells' index
  entries in a second request once their stamps exist (`FinishSave`), and the scene is marked saved only once that
  document is written (a world that does not list a new cell leaves its entities out); cells and the persistent scene
  are read with the streamed reader (`Editor/WorldCellIO`, `SceneSerializer::DeserializeText`); a cell's scene handle is
  derived from the world's (`DeriveSubAssetHandle(world, "Cell/<layer>/<x>/<z>")`), so steps name cells before their
  files exist.
- **Precision.** Scenes and physics are float32: worlds stay within `WorldData::c_SupportedExtent` (20 km) of the
  origin, where positions resolve to about 2 mm; `world.cook` warns about cells beyond it and `World.Coordinates` tests
  streaming, physics and rays there.
- **Prepared starts and budgets.** A scene that will run (games' start and switches, play-mode switches) loads with
  `SceneLoadOptions::PrepareSystems`: the systems' `SceneSystemDescriptor::PrepareLoadedScene` hooks run while it is
  `Preparing` (World loads the `LoadBeforeStart` cells around its sources, Physics builds their bodies in slices), so
  the swap frame creates nothing. Loading work (sub-scene slices, preparation, the streamer) draws from the frame's
  `SceneWorkBudget` (`SceneWorkBudget::ForFrame`, made once per frame by `GameRuntime::Update` and
  `EditorContext::Update`); unloads are sliced (`SubSceneState::Unloading`, `SceneSettings::MaxEntitiesDestroyedPerFrame`).
- **Physics never drops collision.** box3d grows its storage while bodies are created, so every body gets one at once
  up to `PhysicsSettings::GrowthLimit`; the world counts a round that outgrew its room as a growth (also when streamed
  cells reserve room before they arrive, `IPhysicsCapacity::Reserve` with the cooked counts) and the scene's next world
  reserves it. Only a world at its growth limit leaves bodies waiting, in a FIFO (`BuildFailure::WaitingForSlot`) that no
  step polls, and the editor shows it (`physics.stats`, the Streaming panel's Physics section, a status pill). A scene's
  `PhysicsCapacity` is the room its world starts with (`MaxBodies`, `MaxContactConstraints`); 0.4.0's `MaxBodyPairs`
  (its physics library's pair buffer) is read and ignored without a warning and no longer written, and
  `scene.setSettings` accepts `physicsCapacity.maxBodyPairs` for older command scripts (its schema lists it as deprecated),
  ignoring it with a `warning`.
- **Tests.** `World.*` (asset, streamer, system, coordinates), `Scripting.World`, `Editor.World`, `Editor.WorldCook` and
  `Editor.UI.World` run in the Core shards on worlds scaled down for Debug (`World/WorldTestUtils.h` generates and packs
  them, `Editor/WorldProjectUtils.h` writes them into projects); `StrataRuntime.World` (label `feature`) drives a
  generated 6 x 6 world of 2,500-entity cells headless through `StrataTests/Scripts/World` and fails on any cell without
  collision or any perf-log row with a body waiting; `GPU.World` picks entities 20 km out through the entity-ID buffer
  and checks that a streaming world's render proxies prepared per frame (`SceneRendererStats::ProxyUpdates`, less the
  proxies of cells that left rendering that frame) stay within the scene's entity budget, and that a cell of 25,000
  renderers uploads its proxies within `SceneRendererSpecification::NewInstanceBytesPerFrame` (what waits drains) and
  deactivates them in one frame within the default budget; the full-size cases are `Perf.World.*`,
  `PerfGPU.World.CellDriveMaxFrame` (the drive with a GPU-driven renderer drawing), `Perf.World.DrivePeakPrivate` and
  `DriveFrameP95` (a 100 x 100-cell world of 25 million entities, generated as it is packed and packed cooked, played
  headless by the `world-drive` helper along its diagonal, `World/WorldDriveProcess.h`), `Perf.Physics.*` and the real
  editor's `PerfGPU.Editor.EditFrameWorldIdle` and `PlayStartWorldMaxFrame`
  (a 32 x 32-cell world of 2.56 million entities, the 25 cells around the camera loaded).
- **Idle cost.** A scene without a `WorldComponent` costs the World system one storage-size check per update, an editor
  without a world nothing, and a still world an update of O(sources); UI that shows cells (the cell map, the cell bounds)
  works them out again only when `WorldStreamingStats::StateVersion` changed.

## Game UI

The game's own UI lives in the GameUI module (`Strata/src/Strata/GameUI/`): canvases, rects, images, texts, widgets and
layout groups (`GameUIComponents.h`), the per-scene layout and quads (`GameUIScene`), registered by `RegisterGameUIModule`.
How it works: Architecture.md, "Game UI". Only the composition root includes the module.

- New UI components live in `GameUI/GameUIComponents.h`, registered in `RegisterGameUIComponents` with category "UI" and
  `Requires("UIRect")`, never in `Scene/Components.h`.
- Coordinates are canvas units, +Y down, (0, 0) at the top left; colors are display (sRGB) colors. A root canvas maps units
  to pixels with its scale; commands and hit tests report pixels.
- Text is measured and laid out with `ShapeText` on the font's `FontFace`; nothing in layout rasterizes glyphs.

### The UI contract

- Code that writes UI component fields directly signals the change (`Entity::MarkModified<T>()`, `registry.patch`), as
  `ComponentAccess`, `SetPropertyWithUndo`, the script host and the UI system do; values written right after
  `AddComponent` need no signal. `GameUIScene` follows the signals, the scene's hierarchy moves and its activity changes,
  and recomputes only what changed.
- Debug builds assert after every `GameUIScene::EnsureLayout` that the cached layout equals a full recomputation; the
  message names the entity whose write was not signaled. Tests check it with `Tests::CheckSceneCaches` (or
  `GameUIScene::Validate`) and count the work with `GameUIScene::TakeStats` (`GameUI.Dirty`).
- `GameUIScene` holds asset handles, never Refs or GPU objects: scenes are released on background threads.

### The UI pass

- The renderer never includes GameUI: `RegisterGameUIModule` registers the pass with `SceneOverlayRegistry`
  (`Renderer/SceneOverlay.h`), and every `SceneRenderer` makes one pass per registered factory. Its hooks are single
  calls: the passes' `Prepare` after the text renderer's, the overlay condition, `DrawWorld` after the world-space text
  (depth-tested, into the output with the scene depth), `Draw` after the screen-space text, and
  `SceneRendererStats::Overlays` (`SceneOverlayStats`), whose `PendingAssets` count in the frame's.
- Screen-space canvases follow `SceneRenderOptions::DrawScreenSpaceText` (the game's screen-space UI): editor views hide
  them unless the viewport's Game UI setting is on, captures follow the viewport, thumbnails hide them; hidden canvases
  are counted, not laid out. `SceneRenderOptions::OverlayScene` draws another scene's UI: `GameRenderer` shows a scene
  without a camera that has screen-space UI (`SceneRenderer::HasOverlayContent`) as its UI over black, and so does the
  editor's Game view (`ResolveGameView` gives it an `OverlayOnly` view, which `ViewportRenderer` renders as an empty scene
  with the active scene's UI over it); only a scene with neither shows the missing-camera message.
- World-space canvases (`UICanvasComponent::RenderMode`) belong to the scene: every view draws them, also with the HUD
  hidden, but only when the overlay scene is the rendered one (`SceneOverlayFrame::HasCamera`: another scene's camera
  would misplace them). Their transforms (`GameUIScene::GetCanvasWorldMatrix`, times the frame's view-projection) are
  computed every frame and uploaded when they change; their layouts never depend on the screen.
- The pass requests each distinct UI texture and font once per frame through `Scene::GetAssetManager()` at High priority
  (a texture draws white while it loads, a text uses the default font), keeps a table of their bindless slots and a
  table of glyph placements per font (from the renderer's `FontAtlasCache`, the frame's raster budget lent to it), and
  reports each drawn texture to the texture streamer (`VisibleTextureUse`, at the pixels a texture coordinate unit
  spans), so UI images stream to the level they are drawn at. It uploads only the quad ranges (and the canvases' mask
  clip rects) that changed since its renderer's last frame; an idle frame uploads nothing. A canvas with up to
  `RenderData::c_MaxBoundAtlases` (4) fonts is one draw.
- Masks (`UIMask`) clip in the pass, never by splitting draws: a quad names its canvas's clip rect (`UIQuad::Clip`, 1 +
  the slot of the nearest mask above its element), and code that tests where an element is shown or hit uses
  `GameUIScene::GetVisibleBox` (what the masks leave of its box), as hit tests, `input.click` and the editor's picking
  do.
- `UIQuad`, `UIClipRect`, the draw parameters and the table formats live in `GameUI/GameUIRenderData.h` and
  `shaders/GameUI/UIQuad.slang`: change both together. Images blend in display values (sRGB textures sample linear values
  and are converted back), corners and borders come from the rect's signed distance, glyphs share `Include/SDFText.slang`
  with the text renderer.

### UI input

- The "UI" scene system (`GameUISystem`, Play mode, before "Scripting", stage `Scene.UI`) is the only code that reads the
  pointer for the UI: it hit tests against the layout of the game's input screen (`GameUIScene::GetInputScreen`: the
  pixels `IGameWindow` renders, so Retina input points become pixels). In the editor that is the Game view's rendered
  resolution, which it gives `Input::SetViewport` in every play frame it shows: `Input::GetViewportSize` and
  `EditorGameWindow::GetState` report it, input positions arrive in its pixels, and the UI pass lays the canvases out for
  the same image, so what is hit is what is drawn at the chosen resolution, whatever the panel's size (`Editor.UI`: a
  1280 x 720 Game view in a smaller panel). Code that runs a game in-process provides `IGameWindow` with the rendered
  size, or hit tests use the input viewport.
- Gameplay reads mouse buttons and scrolling through `Input` as before; while the UI owns a gesture (a press that started
  over a raycast target, until every button is released) or the pointer rests over the UI, `Input::SetPointerCapture`
  hides them from `IsMouseButtonDown/Pressed/Released` and `GetScrollDelta`. A press that started elsewhere stays the
  game's. UI code reads the unfiltered pointer with `Input::GetPointerState`; nothing else sets capture.
- Widgets change `UIToggle::IsOn` and `UISlider::Value` with `registry.patch` (the running scene, no undo) and raise
  `IUIEvents` events (`Click`, `ValueChanged`, `FocusChanged`) at the end of the system's update, before the scripts'
  `OnUpdate`. A button clicks on a release over the button the press started on, or on Submit while focused; disabled
  selectables (`Interactable` off, or inactive) never hover, press, focus or raise events, but still block what is under
  them.
- Keyboard and gamepad navigation reads the UI map of the game's input actions ([Input actions](#input-actions)):
  `UI/Submit`, `UI/Cancel` and the four directions, by their qualified names (a game's own `Left` never interferes),
  bound by default to keys, the d-pad and the left stick and rebindable like any action. `UIActionState`
  (`Input/UIActions.h`) adds the repeat, after `c_RepeatDelay` then every `c_RepeatInterval` on unscaled time, and
  updates also while no canvas exists, so a press is never reported after its update. `Automatic` navigation picks the selectable ahead with the lowest `along + 2 x |across|` between
  centers (screen pixels; ties keep draw order); `Explicit` uses the neighbours; `None` is never navigated to or from.
  The first Submit or direction without a focus focuses the topmost input canvas's `FirstSelected`, else its top-left
  selectable. A focused slider steps along its direction by `KeyboardStep` (0: a tenth of the range).
- Tints fade over the scene's unscaled time (`Scene::GetUnscaledDeltaTime`), so menus work at time scale 0; only
  selectables that show a state of the system's (hovered, pressed, focused) or still fade keep a record in
  `GameUIScene::SetSelectableState`, and an idle frame costs a pointer comparison.
- Input fields own the keyboard while they are edited: only the UI system sets `Input::SetKeyboardCapture` (and clears it
  when the field loses the focus, when play stops and in `Input::Reset`); UI code reads keys with `Input::GetKeyState` and
  text with `GetUncapturedTypedText`, gameplay keeps the filtered queries. A field's text element draws the field's text
  (`GameUIScene::GetShownText`), so a field's text change reshapes that element alone.
- Typed text: `Input::GetTypedText()` returns the UTF-8 typed during the input frame (the window's character events through
  `Input::ProcessText`, while input is enabled, then simulated text from `Input::SimulateText`), at most
  `Input::c_MaxTypedTextBytes`, whole characters, the first typed kept.
- World-space canvases are hit through the pointer's ray from the scene's primary camera at the input screen's aspect
  (`GameUIPointer`), after every screen-space canvas, the nearest crossing first; code that asks where such an element
  is on the screen projects it (`ProjectCanvasPoint`: `input.click`, `ui.layout`'s `screenRect`) and code that reads the
  pointer on it intersects the ray (`GameUISystem::GetPointerOn`), never dividing pixels by the canvas's scale.
  Automatic navigation never leaves a world-space canvas, and the first move focuses a screen-space canvas's selectable
  before one in the scene. The editor picks them with its view's camera (`UIRectEdit::PickElement`), also with the
  Game UI setting off, where no mesh is in front of them (`SceneRaycast`: a click there is the mesh's); the 2D canvas
  mode shows screen-space canvases only.
- Tests drive the UI with simulated input (`Input::SimulateMouseMove`/`SimulateMouseButton`/`SimulateKey`) and an input
  frame (`Input::BeginFrame`) before each `OnUpdateRuntime` (`GameUIInputTests.cpp`); `GameUIHitTester` alone checks hit
  tests against a layout.

## Editor

- `StrataEditorCore` (`StrataEditor/src/Editor/`) is the editor without UI: `EditorContext` (project, asset
  manager, edited scene, play mode, selection, undo history) and `EditorCommandRegistry`. `StrataEditorUI`
  (`StrataEditor/src/UI/`, `Panels/`, `EditorLayer`) is the ImGui interface on top of it; it reaches the application only
  through `EditorHost` (implemented in `EditorApplication.cpp`), and the `StrataEditor` executable runs it. The panels
  only draw state and call commands; the tests link both libraries.

### Editor UI rules

- **Editor UI rules** (the 'Bedrock' look; `Editor.UI.Source` scans the UI code for the first three, with an empty
  allowlist):
  - Colors come only from the theme's tokens (`UI/Theme.h`: the `ThemePalette` and, preferably, what they mean in
    `ThemeColors`): no colors spelled in numbers outside `UI/Theme.cpp`, however they are written (`ImVec4`, `ImColor` or
    `glm::vec4` built or declared from numbers, `IM_COL32`, packed hex colors, braced numbers passed to color
    functions). `UI::ApplyTheme` styles every `ImGuiCol_`; an ImGui upgrade with new colors fails the build until they
    get a token. Rows of lists with a selection draw through `UI::PushSelectionColors`, so hovering stays neutral and a
    selected row keeps the accent under the mouse.
  - Sizes are relative to the font (multiples of `ImGui::GetFontSize()` or `GetFrameHeight()`, or the style's sizes),
    never fixed pixels above 16, so the UI follows the UI scale (the window's content scale less what window coordinates
    in points apply already, `ImGuiLayer::ToUIScale`, times the person's `Editor.Interface` scale, or `--ui-scale`). The default layout gives the side panels at least
    16 (Hierarchy) and 24 (Inspector: a row's label and three numbers whole) text heights, each at most 30% of the width
    (`EditorLayer::c_LayoutVersion` 6 replaces older saved layouts), and a new selection brings the Inspector back from
    an Asset tab that shows no asset, without taking the keyboard focus. The scan
    judges every value passed to size-taking calls by the product it is part of, and follows names that hold sizes
    (`const float width = 200.0f` used later is found too). `UI::ApplyTheme` sets every size ImGui scales to an even
    base (hairlines stay one pixel), so 150% and 200% give exact multiples.
  - Panels are `EditorPanel`s registered with `EditorPanelRegistry` (`UI/EditorPanelRegistry.h`, built-ins in
    `EditorLayer::RegisterBuiltinPanels`): the registry begins their windows (icon and title, `###<id>`), toggles them in
    the View menu and keeps their open state in imgui.ini (`StrataPanels`); panels never call `ImGui::Begin`. The launcher
    (`Panels/WelcomePanel`) is the one panel with `EditorPanelPlacement::Launcher`: drawn instead of the dock space while
    no project is open. Panels ask the editor window for its dialogs (New Project, Open Sample, Open Project, About
    Strata, New Script, Recover Unsaved Changes), its panels and inspection (`ShowPanel`, `ShowActivity`,
    `ShowAsset`) and the unsaved-changes question through `EditorPanelContext::Shell` (`UI/EditorShell.h`).
  - Text uses the editor's fonts (`UI/EditorFonts.h`, embedded from `StrataEditor/Resources/Fonts`): Inter for the UI
    with the Lucide icons merged in, Inter SemiBold for headers, JetBrains Mono for logs, IDs and numbers, at the type
    scale's sizes (`UI::PushFont(EditorFont, TextSize)`: 12, 14, 17, 24). Icons are text (`UI/Icons.h`, generated from the
    font by `StrataEditor/Tools/GenerateIconHeader.py`). ImGui's built-in font is never added. Chinese, Japanese and
    Korean text comes from the system's fonts (`Platform::FindFallbackFontFiles`), read on an I/O thread at startup and
    merged behind the editor's own glyphs between frames (`EditorFonts::BeginLoadingFallback`, `UpdateFallback`).
    Characters beyond ASCII in the sources are their `\x` escapes or plain UTF-8, never UTF-8 encoded twice (a middle dot
    pasted through a Latin-1 tool shows as "A circumflex, dot"): `Editor.UI.Source` scans every editor source for it.
  - Controls come from the widget kit (`UI/Widgets.h`: toolbar, icon and action buttons, links, chips, status pills,
    section headers, headings, cards and entry cards, text fields, copyable code, the brand mark, modal dialogs); every
    kit widget records its rectangle in `UI::ItemProbe` under its id. A field whose text becomes an edit when it ends (a
    name: one undo step) is a `UI::CommitTextField`, drawn under an id of the item it edits (`PushID`): a field that
    starts showing another item is another field, so what was typed for the first is dropped, never given to the second,
    and a field left for another still commits. A name chosen from a list (a skeleton's joints) is a `UI::NameCombo`:
    search field, clipped list, the typed name when the list lacks it; Enter picks the name typed (case ignored), else
    the only match, else the text as typed.
  - UI tests draw the real `EditorLayer` without a window or GPU through `StrataTests/src/Editor/ImGuiHarness.h` (a fake
    `EditorHost`, ImGui's texture requests honored without a renderer, injected input and typed text, a clipboard of its
    own, `ClickItem` by probe key) and `HarnessEditor.h` (an editor on that harness, `ReplaceText` for kit text fields,
    and a temporary directory as `EditorOptions::DefaultProjectLocation`, so the project dialogs never read the user's
    projects folder).
  - Idle throttling follows the person's `Editor.FrameRate` policy (`EditorLayer::UpdateFrameRate`): a windowed editor
    runs at most at `ActiveFrameRate` (0: unlimited) while anything happens (input in the last `IdleAfterSeconds`, a
    running unpaused scene or pending steps, loading assets, pending commands, an automation request in the last second
    or `IdleAfterSeconds` if longer, a script build, a panel's `IsAnimating`, a live graph preview that plays:
    `AnimationPreview::IsAnimating`) and otherwise at `IdleFrameRate` (`UnfocusedIdleFrameRate` without the focus),
    through `EditorHost::SetMaxFrameRate`; `IdleAfterSeconds` 0 never idles (a branch of its own, not throttling turned
    off, which would keep the last idle cap). Frames that run work someone waits for by frames (pending steps, commands,
    automation requests: `EditorLayer::RunsUncapped`) are never capped, so the active cap never overwrites
    `UpdateSteppingFrameRate`'s lift. `editor.status`'s `editor.frameRate` reports the policy (`idleAfterSeconds`,
    `idleFrameRate`, `unfocusedIdleFrameRate`, `activeFrameRate`) beside `cap`, `idle` and `throttling`, and
    `editor.perf`'s `interval` the time from one frame's start to the next, which is how a cap is verified. Headless
    editors, `--frames` runs and command scripts are never throttled; a panel that animates without input reports it
    through `EditorPanel::IsAnimating`. `EditorPanel::OnHidden` runs whenever a panel is not drawn (closed, collapsed,
    behind another tab), `OnClosed` (after it) only while the panel is closed: work a panel keeps going for the person
    (the graph editor's live preview) ends there, not when a tab hides it. The frame time the status bar, the viewport's
    stats and `editor.status` (`editor.frameRate.frameMilliseconds`, with the measured rate) show is what frames cost
    (`Application::GetLastFrameWorkTime`: CPU time without the waits for the GPU, the display and the frame rate cap;
    `EditorPanelContext::Frame` for panels), so an idle editor does not read as a slow one.
  - Toasts tell the person what happened without their looking for it: `EditorContext::GetNotifications()`
    (`Editor/EditorNotifications`, core) holds at most four, merged when they repeat and expiring by level (errors last
    longest, hovering keeps one); `UI/Notifications` draws them at the bottom right above the status bar, never taking the
    keyboard focus and doing nothing while there are none. They come from commands the person runs (`RunEditorCommand`
    and the runner for `CommandSource::UI`: failures, and warnings such as edits of the running game,
    `NotifyCommandOutcome`), script builds (start and end) and crashes, finished exports, imports that failed while nobody
    waited for them (one toast counting them: `EditorAssetManager::TakeImportFailures`, `EditorNotification::Group`),
    files dropped on the editor that no importer reads, unsaved changes a scene replacement discarded (who did it: an
    agent by its name, a command script, or the person's own Don't Save; `EditorContext::NotifyDiscardedChanges`), assets
    an agent or a command script moved to the trash (`asset.delete`, `asset.deleteFolder`: who did it and that Undo
    restores them, `NotifyAssetsTrashed`) and recovery data left on offer; their actions are Show in
    Activity (the command's journal entry), Show Asset, Show Problems (failed script builds and script crashes), Show in
    Console and Recover. A command whose failure a notification of its own announced (a build it waited for) sets
    `EditorCommandResult::Announced`, so the person gets one toast per failure. Post one for news the person would otherwise miss; commands of tools and scripts get their errors
    as answers and post none.
  - Status pills say what is wrong and lead to it: errors (unread since the Console was last focused, not counting the
    frame its window appears in), a failed automation start (`--no-automation` is shown as off), scripts that scenes use
    but are not built (click to build), failed or crashed (click to see the Problems panel), assets that failed to load or
    pools close to or over their budget (the assets pill,
    `N ready · M streaming · <pool> X/Y MB` for the pool closest to its budget, `GetMostPressuredPool`, after
    `K importing` while imports run (`editor.status` has the count as `assets.importing`), in Sulfur from
    85% of it and Cinnabar beyond it or on failures; click to open the Streaming panel), bodies of the running game
    without collision (`N bodies without collision`, Cinnabar, only while its physics world is at its growth limit with
    bodies waiting; click to open the Streaming panel's Physics section, scrolled into view). The frame pill (`ms · FPS · J
    jobs`, jobs running or queued averaged over 60 frames) opens the Performance panel. Where the pills' full texts do
    not fit side by side (a window about 1,000 points wide with every stream's pill) they all show compact ones, until the
    full ones fit with a margin again (`EditorLayer::StatusPillText`: who is connected without the port, the class count
    without the module, how many controls are held, no memory or jobs; the tooltips keep the details): a new pill passes
    its texts through it. Panels collect what the status bar shows about them in `OnUpdate`, which runs while they are
    closed. Widgets drawn every frame write tooltips that take work (formatted statistics) only while they show
    (`UI::IsTooltipDue`). `editor.showPanel {panel, scripts?, search?}` (registered by
    `EditorLayer`, like `editor.showDialog {dialog: "export" | "newProject" | "openSample" | "recovery" | "newScript" |
    "preferences" | "externalEditor" | "shortcuts" | "about", section?}`, the commands of the window itself) opens a docked panel and
    brings it to the front, so agents can show the person what they look at (`scripts`: the Content Browser's Scripts
    root or its asset folders; `search`: the Hierarchy's search text, as if typed, e.g. a world's `l:Props`;
    `UI::SearchField`'s `reload` makes a field being typed in show it); it fails while the launcher shows. A panel asked for (`EditorPanelRegistry::Focus`)
    stays open through a layout reset and the saved open states read at the first frame, and is asked for again until its
    tab shows; panels asked for together in other dock nodes each select their own tab (one window takes the keyboard
    focus, and a node brings forward the focused window's tab). While a modal dialog waits for the person it opens behind
    it (focusing it would close the dialog).
    `editor.screenshot {path?, overwrite?, panel?}`, the window's third command, takes a picture of the window as the person
    sees it, UI and all, or of one docked panel's window (named as `editor.showPanel` names them), as a PNG (`{Image, width,
    height, panel, region: {x, y, width, height}, settled, path?}`; `path` through `CommandUtils::ResolveOutputPath`). It is
    an `EditorHost` service: `StrataEditorCore` never reaches the UI. The command's poll waits `c_ScreenshotSettleFrames` (2)
    so the commands before it took effect, then arms the capture. At the end of each later frame's UI
    (`EditorLayer::ReadBackScreenshots`) it compares where ImGui put the windows and the tabs of the tab bars shown, and how
    far each tab bar is scrolled, with the frame before (`HashWindowLayout`; a dock node owns its tab bar apart from
    `BeginTabBar`'s, `ImGuiContext::TabBars`, so it walks both): ImGui lays out what appeared, resized or docked over a frame or more, and an editor
    that just started (a script's first command) shows its tabs' titles cut in its first frames. The first frame that lays
    out as the one before is read back (`settled` true), or the one `c_ScreenshotMaxSettleFrames` (30) frames in (`settled`
    false). What is still loading (the scene's assets, thumbnails) shows as the person sees it: scripts wait (`editor.wait`)
    before pictures right after the start. Then the panel's rectangle as this frame drew it (`GetShownWindowRect`, times
    `DisplayFramebufferScale`; a panel brought to the front gets `c_ScreenshotShowFrames` to show) goes to
    `EditorHost::RequestWindowReadback`, which `GraphicsModule::RequestBackBufferReadback` answers: a `TextureReadback` of
    the back buffer submitted at the end of that frame, after the UI is drawn, polled at the start of later frames, so no
    frame stalls (`--screenshot`'s `RequestScreenshot` blocks its last frame). The picture is encoded and saved on job
    threads (`CommandUtils::SubmitEncodePNG`, `SubmitSavePNG`, which `viewport.capture` uses too). It fails without side
    effects for an unknown panel, a closed one, one another tab covers, a panel while the launcher shows, an existing file
    without `overwrite` and a run without a window; the window's size is the person's, or `--window-size`'s, and the UI's
    scale the display's, or `--ui-scale`'s: pictures that compare across machines need both (`StrataCLI launch` takes both).
    Glyphs a font lacks show as its fallback glyph: draw color swatches as rectangles (the monospaced font has no
    icons), and check panels with `ImGuiHarness::CountFallbackGlyphs`.

### Changes go through commands

- **Every change to the scene or project goes through a command** (`EditorCommandRegistry::Execute`) or,
  for continuous UI edits, through `SceneEditTransaction` / `SetPropertyWithUndo`. That keeps the UI,
  automation (AI agents) and tests identical, and makes every edit undoable. Panels never write, move or remove files
  themselves (`Editor.UI.Source` scans `Panels/`): the project's files change through `asset.*` commands.

### Asset files are never lost

- **Asset files are never lost** (`Editor/AssetFileAction`, `Editor/AssetReferences`): `asset.delete` and
  `asset.deleteFolder` fail while scenes, prefabs, models, materials or the open scene (from memory, unsaved uses
  included) use what they delete, listing them in the error's data (`referencedBy`, `EditorCommandResult::ErrorData`),
  unless `force`; deleting moves the files with their `.meta` and cached imports to `<project>/.strata/Trash`
  (`EditorAssetManager::MoveToTrash`, kept 30 days) and is one undo step that restores the handle (the edited scene's: replacing
  the scene clears the history, so the toast of an agent's delete says so).
  `asset.findReferences`, `asset.move`, `asset.createFolder` and `asset.moveFolder` (handles kept) complete the set; each
  mutating one is one undo step that never marks the scene unsaved. Steps check the files before they act, since files
  change outside the history: an undo that cannot be done now fails and keeps the step applied (`EditorAction::Undo`
  returns false with the reason, which `edit.undo` reports), a redo that no longer fits (the path holds other assets, or
  the delete would be refused now) fails and leaves the history with the steps after it.

### Prefab instances

- **Prefab instances stay linked** (`Scene/PrefabInstances`, `Editor/PrefabSync`, `Editor/EditorPrefabCommands.cpp`):
  `prefab.instantiate` and `prefab.create` (unless `link: false`) link entities to their prefab (`PrefabInstanceComponent`);
  `prefab.instantiate {instances: [{parent?, components?}]}` makes many in one undo step (checked before anything is made;
  instances that give only a Transform go through `EntityTemplate::InstantiateMany` per parent, the others one by one with
  their components applied after; one version and content hash for all, `MarkSynced(root, version, hash)`);
  `prefab.status`, `prefab.apply` (the instance into the prefab, unmodified instances follow; one step for the file and the
  scene; not for models, not while playing), `prefab.revert` (UUIDs kept), `prefab.unpack` and `prefab.select` work on
  the instance an entity belongs to. An instance root's transform and name are the instance's own and never count as a
  change. When a prefab's file changes, `PrefabSync` gives unmodified instances of the edited scene its new values (one
  undo step); code that writes a prefab for the editor sets its baseline (`PrefabSync::SetBaseline`) so the change is not
  propagated twice. Instance roots record the version of their part they last took and a hash of their values then
  (`PrefabInstanceComponent::PrefabVersion`, `SyncedHash`): code that gives an instance its prefab's values calls
  `PrefabInstances::MarkSynced` (`Replace` does), so a prefab changed while a scene was closed updates the scene's
  unmodified instances when it opens (`PrefabSync::CatchUp`), and modified ones are outdated (`prefab.status`;
  `prefab.apply` refuses them unless `force`). Several actions that form one step go into an `EditorActionGroup`.
  Instance roots keep their override list (`PrefabInstanceComponent::Overrides`, `Scene/PrefabOverrides`): edits that go
  through `CommitEdit` keep it; code that records a scene step otherwise and changes instances calls
  `EditorContext::UpdatePrefabOverrides` for its transaction (or sets the list itself, as `prefab.apply` does), and code
  whose edit already left the lists current (`PrefabOverrides::Propagate`) commits with `OverrideUpkeep::Current`. The
  upkeep tracks every touched instance root, so continuous edits keep merging into one step, and re-serializes only the
  entities an edit changed unless the edit made, destroyed, moved or relinked entities of the instance (then the whole
  list); `EditorContext::GetOverrideUpkeepStats` counts both for tests (`Perf.Editor.DragInPrefabInstance5kMedian`,
  `DragPrefabInstanceRoot5kMedian`, `Drag100PrefabInstancesMedian`). An edit of an instance's root alone that names no
  entity (moving a placed model) does not even walk the instance for its prefab ids.

### Command conventions

- Commands are named `<group>.<action>`, take a JSON object and return a JSON value or an error. Each
  has a one-line description, a JSON Schema of its parameters (`CommandUtils::ObjectSchema` etc.) and a kind
  (`EditorCommandKind`: Edit, the default, for commands that change the scene, its assets or the project; Query for those
  that change nothing; Session for the editor's own state: open project, play mode, view, selection, input). Mark every
  new command that is not an edit, or replays (editor.activity.export) will repeat it, and every query whose results
  follow the editor's session rather than the project's content (the selection, the journal, what is loaded or running:
  `EditorCommandResults::Session`), or replays will bind IDs a copy of the project does not give;
  automation exposes them as tools, so descriptions must tell an agent what the command does. Use
  `CommandArguments` to read parameters (no exceptions), reject invalid input without side effects
  (roll back the transaction) and record exactly one undo step per successful mutating command.
  Failures carry an `EditorCommandError` kind: a request the command cannot accept (unknown, missing or
  mistyped parameter, a reference to nothing) is `InvalidParameters` (`CommandArguments::Fail`,
  `EditorCommandResult::InvalidParameters`); a valid request that cannot be carried out in the current
  state is `Failed` (`EditorCommandResult::Fail`). Automation reports them with different error codes.
- **Commands wait for the asset scan.** A project opened in the background (the editor's interactive and automation
  runs: `EditorContextSpecification::ImportInBackground`) is open at once while its assets are scanned
  (`EditorAssetManager::BeginScan`), and its start scene opens after the scan (and after the migration of a project saved
  by 0.5.0, [Collision layers](#collision-layers)). Until all are done
  (`EditorContext::IsWaitingForAssets`), `EditorCommandRegistry::Execute` defers every Edit command and every command
  marked `EditorCommand::WaitsForAssets` before its handler runs: a new command that answers from the whole asset
  registry (asset, material, prefab and animation queries, the export, recovery) sets the flag, and joins
  `CommandJournalTests.cpp`'s `c_AssetScanCommands` (checked like the kind lists, so a move keeps it). This deferral is the
  registry's, so it needs no `MayDefer` (and `editor.batch`, an Edit command, is deferred whole). Session queries
  (`editor.status`, `editor.wait`, `editor.perf`, `log.read`, `scene.loadStatus`) answer at once; `editor.status`'s
  `assets.scanning` reports `{phase, done, total}` (null when no scan runs). UI code that runs a command at once
  (`RunEditorCommand`) refuses it meanwhile with `EditorCommandRegistry::DescribeAssetScanWait`'s reason; the assets pill
  and the Content Browser show the scan (`FormatAssetScan`).

### No silent data loss

- **No silent data loss:** every command that replaces the edited scene (`scene.open`, `scene.new`, `project.open`,
  `project.create`, `project.close`, `project.openSample`, `editor.quit`) starts with the shared guard
  `CommandUtils::CheckUnsavedChanges`: while the edited scene has unsaved changes (also while a copy of it plays) it fails
  (`Failed`, naming the scene and how to proceed) and changes nothing, unless `force: true`; results report
  `discardedChanges`. A new command that replaces the scene uses the same guard, with the `DiscardScope` it has: one that
  releases the project (`DiscardScope::Project`: the project commands above and `editor.quit`) also fails while the
  project file has unwritten settings (its last write failed: [Project settings](#project-settings)), naming the file,
  its error and `project.save`, and reports `discardedSettings`; one that keeps the project open (`DiscardScope::Scene`)
  loses no settings and is not refused for them. Quitting (`DiscardScope::Editor`: `editor.quit`) also fails while the
  preferences file has unwritten preferences ([Preferences](#preferences)), naming `preferences.save`, and reports
  `discardedPreferences`. The UI asks before releasing the project with `EditorShell::RequestReleaseProject`: after the
  question about the scene, a question about the unwritten settings offers Retry (`project.save`, then the action), Don't
  Save and Cancel (changes of the scene made while it waits are asked about before the action runs); before quitting
  with `EditorShell::RequestQuit`, which then asks the same about unwritten preferences (Retry runs `preferences.save`). The UI keeps asking (the unsaved-changes
  dialog, `EditorShell::RequestDiscardChanges`) and passes `force` once the person has answered, for the changes they were
  asked about only: the question's Don't Save asks again when the scene changed while it waited, a dialog that runs the
  command later asks again when the scene changed since (`UndoStack::GetVersion`), a modal dialog asks over itself
  (`EditorShell::DrawDiscardQuestion` between its `BeginModal` and `EndModal`), and a recorded `force` is never repeated
  for the person (the Activity panel's Re-run asks, through `RequestReleaseProject` for a command that releases the
  project and `RequestQuit` for `editor.quit`).
- **Saves are never lost and never hold a frame:** settings files (the project file, the preferences) go through
  `Editor/SettingsFileWriter` (a snapshot taken in the frame, the writing on a background job;
  [Project settings](#project-settings)), and the edited scene and every engine-native document a command or a
  panel writes as a whole go through `Editor/DocumentSaver` (`EditorContext::BeginSaveScene`, `BeginSaveSceneAs`; world
  cells too), which serializes, scans and writes on a background job and publishes on the main thread; never serialize a
  document on the main thread for a save (the blocking `SaveScene`/`SaveSceneAs` are for tools, tests and a template's
  start scene). `scene.save` and `scene.saveAs` take `wait` (default true: they answer once the file is published; false:
  at once, with `saveId`), and `editor.status` lists `saving`. The commands that replace the edited scene, close the
  project or quit wrap their handlers in `CommandUtils::AfterSaves`, so they defer while saves are in flight and then
  decide as above (`force` never discards a save in flight; `EditorContext::HasSavesInFlight` counts the project file's
  writes too); a new command of that kind does the same and, like
  `scene.save` and `scene.saveAs`, is registered with `MayDefer` (`editor.batch` refuses it). UI code saves
  through the command runner (the result comes in a later frame), `RequestDiscardChanges` waits for saves in a saving
  dialog, and `EditorContext::ReleaseProject` finishes every save before the project goes.

### Autosave and recovery

- **Autosave and recovery** (`Editor/SceneRecovery`, Docs/Architecture.md "Autosave and recovery"): the edited scene's
  unsaved changes are journaled in `<project>/.strata/Recovery` by following the undo stack (`UndoStackObserver`): the
  entity states of the steps since the last save, written 2 s after edits stop (at least every 10 s; the text worked out
  on a background worker, the file written on an I/O job), removed
  by a save. Replacing a modified scene in any way (`EditorContext::ResetScene`) writes them first, marked discarded, offers
  them at once (the directory is scanned again) and tells the person who discarded them; scans keep the newest
  `SceneRecovery::c_MaxOfferedDiscards` discards on offer and move older ones to `Recovery/Discarded` (never what a crash
  left). Opening a project offers what a crashed or discarding editor left (the Recover Unsaved Changes dialog, which
  opens by itself only for what an editor left behind, `RecoveryDialog::HasOffer(context, true)`, while earlier discards
  get one toast with Recover,
  `scene.recoveryStatus`, `scene.recover {scene, action: "apply" | "discard", force}`: one undo step back to the saved
  scene; a world's changes apply once the cells they name are loaded, and go back into them). Entries find their scene by its handle, so a moved or renamed scene keeps its changes recoverable (they are
  read and judged once the project's assets are registered: a background scan starts the recovery scan when it ends,
  and until then the recovery counts as scanning, `SceneRecovery::ExpectScan`: the offer as the project opens and
  `scene.recoveryStatus` wait for it), and the
  journal follows the edited scene when it moves (`EditorContext::FollowSceneMoves`); the merges of a drag replace the
  states its step left waiting for the next write (`UndoStackObserver::OnApplied`'s `merged`). An undo action that
  changes the scene describes its effect as entity states (`GetSceneChange`,
  `GetEntityStates`, shared and immutable; an `EditorActionGroup` passes on those of its one member that changes the
  scene); one that cannot (kind Other) makes the journal snapshot the whole scene, which
  it does only up to `SceneRecovery::c_MaxSnapshotEntities`. Never write recovery files from anywhere else.

### Undo

- Undo works on entity snapshots: a `SceneEditTransaction` captures the entities an edit touches
  (`Track`, `TrackSubtree` before changing or deleting them, `TrackCreated` after creating them) and
  `EditorContext::CommitEdit` records the difference. Scene edits while playing are not recorded (they change the running
  copy); steps of the project's settings and of assets are recorded in play too and undone after it, as Undo and Redo
  refuse while playing. Continuous edits merge
  into one step (`EditorAction::MergeWith`); a merged step that ends where it started (`IsNoOp`) is dropped. Capturing
  reads cached sibling positions and applying a step removes and places entities in batches (`Scene::DestroyEntities`,
  `Scene::PlaceEntities`), so edits of many entities in long sibling lists stay linear. Commands that act on several
  entities take `entities` (besides `entity` where one was taken before) and record one step: `entity.setParent {entities,
  parent, index}` (index: the final position of the first; reorders siblings and top-level entities too),
  `entity.duplicate {entities}`, `entity.copy {entities}` and `entity.paste {data, parent, index}` (fresh IDs, references
  among the pasted entities remapped, no prefab links added), `entity.setActive {entities}`, `component.add {entities}`
  (where the component is missing), `component.remove {entities}` (every listed entity must have the component, or
  nothing is removed) and `component.set {entities}`. Copies, pastes and prefab instances get names unique among their
  siblings ("Crate (1)", `SceneEdit::MakeNameUnique`, through `Scene::HasChildNamed`: the siblings or the name index,
  whichever are fewer), and the steps of commands
  say what they changed ("Create 'Wall'", "Delete 3 entities", "Set Mesh of 'Ground'": `SceneEdit::QuoteName`,
  `DescribeEntities`), which `edit.history` and the Activity panel show. The inspector edits a
  multi-selection through `PropertyEdit` (`GetSharedProperty`, multi-entity `SetPropertyWithUndo`, `RotationAnglesEdit`
  for rotations edited as Euler angles, `GetDefaultComponentValues` for Reset).
- Saves run in the background, so the history moves on while one writes: a save breaks the merge (`BreakMerge`, so a drag
  that goes on starts a step of its own) and takes `UndoStack::GetSavePoint()` (the serial of the latest applied step and
  the history's generation) with its snapshot; once the file is written, `MarkSaved(SavePoint)` marks that point, wherever
  edits, undos and redos have moved the history since (edits made meanwhile stay unsaved; undoing them reaches the saved
  state). A point the history no longer holds (undone past and edited, trimmed, dropped by a failed redo) leaves the
  scene modified; a point of a history cleared since (another scene) marks nothing.
- **Batches** (`editor.batch {steps, atomic?}`, `Commands/BatchCommands.cpp`): the steps, parsed as a command script
  (`EditorCommandScript::FromJson`: `bind`, `{"$ref"}`, `expect`; an outer script leaves a batch's own references to it),
  run in the frame the batch arrives through `EditorCommandRegistry::Execute` (`EditorCommandScript::RunStepNow`), so
  the journal records them as the batch's children; commands with `MayDefer`, unknown ones and nested batches are refused
  before anything runs (at most 1,000 steps). Their undo steps become one: `UndoStack::BeginGroup`/`EndGroup` collect what
  is recorded into an `EditorActionGroup` (applied as it comes, counted once recorded; undo and redo refused meanwhile),
  and an atomic batch whose step fails reverts them with `CancelGroup` and fails naming the step's index. Replays
  (`BuildReplayScript`) repeat a batch's steps, with the values its references stood for, never the batch.

### Exporting games

- `project.export` writes a playable game outside the project in the background (`GameExport`; the command answers when
  it finished, so command scripts that export need frames: `--quit-after-commands`): the asset pack (`<Game>.stpak`,
  ordered by first use; `prune` leaves out what neither the scenes nor `Export.AlwaysInclude` use and lists it in
  `excludedAssets`), the script module, the manifest (`<Game>.stgame`, start scene, script module, window settings, the
  game's identity and the project's settings sections: [Project settings](#project-settings)), the game's icon
  and the runtime executable renamed after the game. It checks what it can before it starts (a usable directory outside
  the project, among others) and fails at once otherwise; the editor stays editable meanwhile, and a document saved
  during the export that references what its plan did not hold fails it, naming the document (export again).
  `project.exportStatus` reports its progress and stage, `project.cancelExport` stops it, `project.setExportSettings
  {alwaysInclude, loadingScene}` names the assets and folders scripts load by path and the scene the game plays while its
  start scene loads (saved in the project file; not the start scene, which the game would start twice: refused, and
  `project.setStartScene` of the loading scene clears it), and closing the project cancels a running export. The UI is the Export
  dialog (`UI/ExportDialog`: File > Export Game..., the toolbar's Export button), which also picks the loading scene and
  shows and cancels exports that commands and agents started (one that started while it was showing is followed even when
  it ended before the dialog's next frame: a small export can). CTest exports a small game
  (`StrataEditor --no-gpu`) and runs it headless; `StrataEditor.Tetris` also exports Tetris pruned and runs it.
- **The game's identity** (`ProjectGameInfo`, set with `project.setGameInfo`: [Project settings](#project-settings))
  travels in the version-5 manifest (`Title`, the project's name when it has none, `Version`, `Company`, `Copyright`,
  `Icon`). The manifest's `Name` stays the project's name: it keys the game's log and save directories, so a new title or
  company never moves players' saves. With an icon, the export makes `<Game>.png` next to the manifest, whether or not the
  pack holds the texture: `Editor/GameIcon` reads the texture's source file (at most 16 MiB; `GameIcon::FindSource`
  refuses sub-assets and formats other than PNG, JPEG, TGA and BMP), decodes it with `ImageReader` (at most 4,096 pixels a
  side), centers it on transparent pixels to make it square and resizes it with stb_image_resize2 in linear light with
  premultiplied alpha to 16, 20, 24, 28, 32, 40, 48, 56, 64 and 256 pixels (the brand icon's sizes; the 256-pixel image
  is the PNG). A source under 256 pixels is enlarged with a warning (`project.export`'s `warnings`, the Export dialog's
  outcome, the log); one that does not decode fails the export before the pack is written. The runtime presents the game
  from its manifest before anything starts (`Runtime/GamePresentation`): the window's title and fatal-error dialogs show
  the title, the log's first line names title and version, the window icon is the manifest's icon file
  (`WindowSpecification::IconPath`: X11 and Windows show it; on macOS, whose windows have no icons of their own, it
  becomes the Dock's icon while the game runs, below; Wayland windows take the desktop entry's), and the
  window's application id is the executable's name (`WindowSpecification::AppId`: X11's `WM_CLASS`, Wayland's app id).
  `StrataRuntime.Identity` runs a SmokeGame exported with an identity and checks its log and icon.
- **The desktop entry on Linux** (`Editor/DesktopEntry`): Linux desktops list applications by desktop entries, so a Linux
  host's export with the runtime writes `<Game>.desktop` next to the game: `Type=Application`, `Name` (the title), `Exec`
  and `Icon` (the export's absolute paths), `StartupWMClass` (the executable's name, the class the runtime gives its
  windows), `Terminal=false` and `Categories=Game;`. Values are escaped as the specification's strings (`\s` for spaces
  at either end, `\n`, `\t`, `\r`, `\\`) and `Exec`'s program is quoted (`"`, `` ` ``, `$` and `\` escaped, `%` doubled),
  so any path reads back; an entry that cannot be written (a path that is not UTF-8) is left out with a warning in the
  export's result. Installing it (`~/.local/share/applications`) is the person's, and moving the folder means editing
  it (the release README says so). The text is platform-independent: `Editor.Export.DesktopEntry` reads it back on every
  platform, and `Editor.Export` checks that only Linux hosts write it.
- **The Dock icon on macOS** (`Platform/GLFW/GLFWApplicationIcon`): exports are bare executables (their ad-hoc signature
  must not change, and an application bundle is a later wave's), so they have no icon of their own. `GLFWWindow::SetIcon`
  gives the largest of its images (at most 1,024 pixels) to `SetApplicationIcon`, which makes it `NSApplication`'s icon
  image for as long as the program runs; the editor's Dock icon is the 256-pixel strata mark that way. It lives in the App
  layer, which links AppKit and the Objective-C runtime on Apple, so programs without a window (StrataCLI) load neither.
  It includes only `<objc/runtime.h>` and `<objc/message.h>`, no framework header and no Objective-C++ (CompatLint's GCC
  compiles it), and casts `objc_msgSend` to the exact signature of each call: arm64 passes arguments by that signature.
  Finder's icon and version need the bundle.
- **Windows executables' resources** (`Editor/PEResources`): exported games copy the prebuilt runtime, so the game's
  version information and icon are written into the copy by engine code, without the Win32 API, which builds and is tested
  on every platform. On Windows the export reads the runtime, stamps it in memory (`PEResources::StampGame`: the title,
  version, company and copyright of the manifest, the project's name, `<Game>.exe` and the icon's images) before it
  writes the pack, and writes the game's executable once at the end; a runtime it cannot stamp fails the export with the
  reason before anything is written. The subsystem, the manifest and the code stay, so a game without an icon keeps the
  strata mark (`StrataRuntime.Icon`); `StrataRuntime.GameIcon` (`--strata-test-helper=check-icon <exe> <png>`: every
  image against `GameIcon`'s conversion of the PNG) and `StrataRuntime.VersionInfo` (`check-version`, through
  `GetFileVersionInfoW`) check the SmokeGame exported with an identity, and `StrataRuntime.Smoke` runs a stamped game.
  `PEResources::Read` checks everything it reads of a PE32+ image (AMD64 or ARM64): the MZ header and
  `e_lfanew`, the PE signature, the COFF header, the optional header and its data directory count, the section table
  within `SizeOfHeaders`, each section's data within the file and the resource tree (three levels, each directory reached
  once, entry counts, names and data within the resource section); any violation is an error naming the field, nothing
  asserts. `PEResources::Write` rebuilds the resource section in place from a list of resources (directories, data
  entries, names, then the data on 8-byte boundaries, entries in the loader's order: names, then numbers); the section
  after it moves by the growth with its file offset, RVA and data directory entry, and `SizeOfImage`,
  `SizeOfInitializedData`, the resource directory's size and the checksum follow. The supported layout is the linker's:
  only the base relocations (`.reloc`) may follow `.rsrc`, they may name only RVAs before it (so moving `.reloc` changes
  none of them), and no other data directory may lie in or after it. Anything else fails with the
  reason instead of writing a damaged executable: another section after `.rsrc`, data after the last section (overlay), a
  certificate table (a signed runtime: sign the game after exporting it). `PEResources::StampGame` replaces `RT_VERSION`
  1 with the game's `VS_VERSIONINFO` (`FILEVERSION` and `PRODUCTVERSION` from `Version`, missing parts 0; a US English
  Unicode string table with `CompanyName` and `LegalCopyright` when set, `FileDescription` and `ProductName` (the title),
  `FileVersion`, `ProductVersion`, `InternalName` (the project's name) and `OriginalFilename`, converted from UTF-8 to
  UTF-16; the translation 0x409, 1200) and, with an icon, the group `GLFW_ICON` (Explorer's icon and, through GLFW, the
  window's) and the `RT_ICON` images only it names, by one image per size (32-bit bitmaps with an AND mask, the 256-pixel
  one a PNG) under the lowest ids no kept image has. Every other resource, `CMake/Strata.manifest`'s `RT_MANIFEST` above
  all, and every other byte stay; stamping a stamped image again gives the same bytes. `Editor.Export.ExecutableResources`
  tests it on images of `Tests::BuildTestPEImage` (`StrataTests/src/Editor/TestPEImage.h`: `.text`, `.rsrc` and `.reloc`
  as the linker lays them out, its own resource tree layout) and, on Windows, stamps the built runtime, reads it back with
  `GetFileVersionInfoW` and the resource functions and runs it; its `.Sweep` truncates and flips the headers and the tree.

### Play mode and scene switches

- Play mode runs on the wall clock with time dilation (`Scene::SetTimeDilation`, `EditorContextSpecification::TimeDilation`;
  exported games too, `GameRuntimeOptions::TimeDilation`): when fixed steps cannot keep up with real time the game slows
  down instead of running ever more catch-up steps per frame. Scripted runs (`--frames`, `--commands`) and tests keep every
  due step, so they stay deterministic.
- A running game asks its owner to quit or to switch scenes through `Scene::RequestQuit`/`RequestSceneLoad` (scripts: the
  SDK's `Game`), honored after each update: the editor stops play mode, or loads the scene while the running one goes on
  and replaces it once the scene and everything it uses are in (`SceneLoader`; a paused game stays paused, with its pending
  steps; `play.stop` still returns to the edited scene; the switch is logged, "Play mode switched to 'Level2'
  (Scenes/Level2.stscene)", and recorded in the activity journal as the event `play.sceneSwitched {from, to}`, an entry
  of kind Session that no replay repeats, and `play.state`, `scene.info` and `editor.status` name what runs as `running`
  (`CommandUtils::DescribeRunningScene`: a streaming world's cells are summed up under `world`, not listed in
  `subScenes`, which keeps the compact `editor.status` small whatever the world)); `GameRuntime` ends the game (`GetQuitRequest`; StrataRuntime exits
  with the code) or loads the scene from the pack the same way. A null handle restarts the running scene. Asking again for
  the scene that is loading keeps its load (scripts may ask in every update); a request for another scene replaces it.
  Scene loads never stop a frame: never load scenes with `LoadAssetSync` in the editor or games; go through `SceneLoader`
  (Docs/Architecture.md, "Scene runtime lifecycle"), and let go of a scene a switch replaces with
  `Scene::ReleaseInBackground` (stopped on the main thread, destroyed by a background job). Owners that render the scenes
  they load build their render proxies over frames before the swap (`SceneLoadOptions::Prepare` with
  `RenderScene::PrepareLoadedScene`, state `Preparing`: the editor with a GPU, `GameRuntimeOptions::PrepareRenderScenes`
  for StrataRuntime with a window), so the frame that shows a scene builds none. The GPU copy is made a frame before the
  swap too (the call that makes it returns false): work added to the swap frame of a scene's first show belongs in
  the preparation instead, where it is spread over frames.

### Opening scenes

- **Opening scenes** (`scene.open`, `EditorContext::BeginOpenScene`) loads in the background and answers once the scene
  replaced the edited one; meanwhile the edited scene is read-only (`CommitEdit` rolls edits back; mutating scene commands,
  undo, settings, script and property edits fail through `EditorContext::CheckSceneEditable`, which code editing the scene
  outside `Finish`/`CommitEdit` checks first; play mode is refused; the Hierarchy and the Inspector draw their contents
  disabled under a banner, `DrawSceneLoadBanner`, and the gizmo hides) and the viewport shows the load's progress
  (`ViewportPanel::DrawSceneLoadOverlay`).
  `scene.loadStatus` and `editor.status` (`sceneLoad`) report it (`scene.loadStatus` also the cells a world streams, in the
  editor and the running game, `world`, and the running game's sub-scenes,
  which `scene.loadAdditive {scene}` and `scene.unloadAdditive {subScene}` load and unload in play mode, see Scripting;
  `scene.loadStatus {wait: true}` answers once no scene is being opened); `EditorContext::OpenScene` waits for it (tools,
  tests). Opening a project (`project.open`, `project.openSample`, `EditorContext::BeginOpenProject`) opens the project at
  once and its start scene the same way (`EditorSceneLoadStatus::StartScene`): the commands answer once it is open
  (`startSceneOpened`, `startSceneError`), and a window started with `--project` shows the editor while it loads
  (`EditorOptions::OpenStartSceneInBackground`; scripted runs, headless editors and tests open it before the first frame,
  `EditorContext::OpenProject`). UI code opens scenes and projects through the runner (`RunEditorCommandDeferred`,
  `StartEditorCommand`).

### Scripts through commands

- **Scripts through commands** (see Scripting, "Project scripts"): `script.status` (loaded module, classes with fields
  and callbacks, faults with their location and stack, the running and last build with diagnostics and its build
  directory, whether scenes use scripts, why Play would build first, the external editor), `script.build {wait}`
  (deferred; fails with the first compiler errors), `script.reload`, `script.load {path}`, `script.init {example}`,
  `script.create {class, path?, template?: behaviour | empty, fields?, open?}` (a new class in the script directory),
  `script.list` (the script directory's code and CMake files with the classes each registers: `Editor/ScriptSources`,
  `ListScriptSources`, without hidden folders and build trees), `script.open {file?, line?, column?}` (the external
  editor at a line: code, CMake and text files of the project or the engine only; without file the script directory),
  `script.setExternalEditor {command}` (`Editor/ExternalEditor`:
  a template such as `code -g {file}:{line}:{column}`, split into a program and arguments and started without a shell;
  the program is a path or a name found in PATH, `Platform::FindProgram`, and one that is not there is refused; batch
  files are refused, except VS Code's launcher in PATH, which starts `Code.exe` beside it; the user's setting, kept in
  their preferences as the `Editor.ExternalEditor` section ([Preferences](#preferences)); `STRATA_EXTERNAL_EDITOR`
  overrides it; projects
  cannot name one, as a shared project must not choose what runs; without one, the default application), `script.add
  {entity, class, fields}`, `script.remove {entity, class}`, `script.setField {entity, class, field, value}` (null
  resets to the default) and `script.get {entity, class?}` (the field values: the live instances' while playing, which
  is how tools read game state kept in fields; the stored overrides over the class defaults otherwise). Adding scripts
  and setting fields need a loaded module, which validates class and field names and types; removing works without
  one. Script edits are undoable (`ScriptEdit`, shared with the inspector's Script drawer) and reach the live
  instances while playing. The UI builds with Scripts > Build Scripts (Ctrl+B) or the toolbar, and has Scripts > New
  Script... (`UI/ScriptDialogs`, also `EditorShell::ShowNewScriptDialog` for panels; it starts a build, as the Inspector
  offers the loaded module's classes), Open Scripts Folder, External Editor... (the Preferences dialog's External Editor
  page, `ExternalEditorPage`: the program a command starts, and the editors found on the machine,
  `ExternalEditor::FindChoices`) and Show Problems. `UI/ScriptBrowser` is the view of the
  script sources a panel draws (the Content Browser's Scripts root, below the asset folders, with New Script... also in the
  browser's New menu): the files with their classes, listed on an I/O thread when it
  is drawn and every second while it is, never while it is not (`ScriptSourceList`, whose version changes only with the
  files); its search takes every word in a path or a class name, a double click opens a file in the external editor, and
  `DrawActions` offers New Script... and Open in IDE (`CalcActionsWidth` to place them). The **Problems panel**
  (`Panels/ProblemsPanel`, docked with the Console) lists the last build's diagnostics and the crash with its stack
  frames (without the SDK's internal `Strata::Detail` thunks, which `script.status` keeps); a double click opens one
  (`EditorContext::OpenScriptSource`); the status bar's "Build failed · 2 errors" (its errors counted as Problems counts
  them, `CountScriptBuildErrors`; the error the failed build logs, `ScriptBuildResult::LoggedError`, is left out of the
  unread-errors pill, `EditorContext::IsAnnouncedLogEntry`) and "Scripts crashed" pills open it, the
  "Building to play" pill cancels the build (`EditorContext::CancelScriptBuild`), and a project whose scenes use no
  script shows "Scripts unused" instead of asking for a build. The Console opens the
  source of messages that name one (`FindSourceReference`). People's guide: Docs/Manual/Scripting.md.

### Deferred commands and command scripts

- Commands never block a frame. One that has to wait (frames, a build, an import, a GPU readback) returns
  `EditorCommandResult::Defer(poll)`; `EditorCommandRunner` polls it once per frame, starting with the
  next frame, and reports through a completion callback. Command scripts, automation and UI actions that
  can take frames (e.g. Build Scripts) run commands through the runner; UI actions that finish at once
  call the registry through `RunEditorCommand`, which rejects pending results. A command whose handler may defer is
  registered with `EditorCommand::MayDefer` (`registry.Register(MayDefer({ ... }))`): `editor.batch` refuses those before
  it runs anything, and Debug builds assert in `EditorCommandRegistry::Execute` when an unmarked command defers
  (`CommandJournalTests.cpp`'s `c_DeferringCommands` lists them, checked like the kind lists).
  Poll functions own their data (copy parameters, never capture them by reference) and allocate nothing per frame (frame
  times go into a `CommandUtils::FrameTimeRecorder`, reserved when the command starts: an allocation in a frame can wait
  milliseconds for the heap while a scene is freed in the background). `asset.place` is the model of an Edit command that
  waits for an asset: it resolves its request when called, then each frame requests the asset and checks, in order,
  that the project is open (else `Cancelled`), the active scene is the one it was called on, the scene is editable and
  the asset did not fail; it waits by the clock (`steady_clock`, never frames) for the template (30 s, then it fails)
  and for its size (5 s, then it places by the bounds known so far, `bounds.pending`), never through `LoadAssetSync`. `editor.wait
  {frames}` returns after that many frames, e.g. to let a playing scene run, with `frameTimes` (count, median, mean, 95th
  percentile and maximum in milliseconds) of the frames that ran entirely while it waited: the CPU time of each frame
  (`Application::GetLastFrameWorkTime`, recorded by `EditorLayer` through `EditorContext::RecordFrameTime`), without the
  waits for the GPU and the display, so command scripts can `expect` frame budgets. `editor.perf {frames?}` says where
  those frames went: the frame profiler's statistics (mean, nearest-rank p50 and p95, maximum) of the latest frames (120 by
  default, at most 600) for the frame, every stage (`stages/<name>`, self times, `inFrameTime` false for Present), the
  stages added up (`stageSum`, at most the frame), the rest of each frame (`untimed`), the time from each frame's start to
  the next (`interval`: what a frame-rate cap, vsync or idle throttling sets; the Performance panel's pause freezes only
  the panel) and the job threads (busy percent,
  running and queued jobs); `stages` lists the main thread's stages only. `gpu` is the GPU's side of the same frames
  (frames with GPU times, the latency, busy time, per GPU stage, and `boundBy`: `FrameBound` by the 90% rules), and
  `renderStats` the viewport panel's view 1's latest frame (`CommandUtils::DescribeRenderStats` of its
  `SceneRendererStats` and `SceneRendererGPUStats`; null while the panel renders none), `viewRenderStats` every shown view's
  that rendered (`[{view, renderStats}]`), `gameRenderStats` the Game view's alike (null while it is
  hidden or closed): every view a feature adds describes its frame through `DescribeRenderStats`. `viewport.capture`
  returns the captured frame's `renderStats`, waiting up to 8 frames for its GPU times once the GPU finished it.
- `StrataEditor --commands script.json` runs a JSON array of `{"command", "parameters", "expect", "bind"}` at startup
  (`EditorCommandScript`); a pending command holds the script until it completes. `expect` (optional) maps JSON
  pointers into the command's result to conditions, e.g. `{"/values/Translation/1": {"min": 1.6, "max": 1.7}}` or
  `{"/state": {"equals": "Play"}}`; a result that does not meet them fails the step. `bind` (optional) names values of the
  result by JSON pointer (`{"crate": "/id"}`), which later parameters use as `{"$ref": "crate"}` (optionally with a
  `"pointer"` into the bound value): scripts then work with the fresh IDs every run gives created entities and assets. A
  reference to a name no earlier step binds fails the script before it starts; a step whose references have no value
  (their step failed) fails without running. `until` (optional, with an `expect`) waits for a condition: `{"steps": n,
  "seconds": s}` (at least one; seconds default to 300) repeats the step, which must be a query (`EditorCommandKind::Query`,
  checked before the first step runs), once per frame until its result meets `expect`, and fails with the last result and
  the attempts made after `n` of the game's fixed steps or `s` seconds. In a paused game each attempt that misses runs one
  fixed step first (as `play.step` does), so a paused wait is exact whatever the frame rate: physics checks pause and wait
  this way, since unpaused editor play drops steps when a frame falls behind. Only the final attempt is journaled (its
  result with `attempts`), `bind` reads it, and `editor.batch` refuses `until`. If a command or an expectation fails, or the
  script has not finished by the
  last of `--frames N` frames or by `editor.quit`, the process exit code becomes 1. `editor.activity.export {path, since}`
  writes what a session did after a journal entry as such a script (`CommandJournal::BuildReplayScript`: the edits, also
  those made while playing that outlast play mode (assets, `scene.save`) but not edits of the running copy
  (`EditorCommandResult::RunningCopy`), with
  the IDs results gave bound and referenced, and the queries those IDs came from), to repeat it on a copy of the project as
  it was then, e.g. as a regression script; continuous UI edits (inspector, gizmos, material editor) record undo steps
  without a command, so the export counts them (`editsOutsideCommands`) instead (the UI's undo and redo run their
  commands).
  `--frames N` stops after N frames (without saving the panel layout), `--screenshot out.png` captures
  the last frame (viewport included; with `--quit-after-commands`, the frame the script ended on; a screenshot that
  cannot be saved fails the run), `--no-gpu` runs headless without a graphics device (export, asset processing),
  and `--quit-after-commands` closes the editor once the command script finished (for scripts of unknown length, e.g.
  with `script.build`, whose duration no frame budget can bound). `--help` and `--version` print and exit 0 before
  anything starts (no log file, window or session); an argument the editor does not know, or an option without its value,
  exits 3 with the usage, and so does a value an option does not take (`--frames abc`, `--frames 0`: `CheckValues`; the
  table of arguments is `c_Arguments` in `EditorApplication.cpp`: add new ones there; the runtime's is in
  `RuntimeApplication.cpp`, and both check and print theirs through `Core/CommandLineOptions`). `--window-size
  <width>x<height>` opens a window of exactly that many pixels, whatever the display's scale, instead of a maximized one
  (screenshots of a fixed size; it needs a window, so `--headless` and `--no-gpu` refuse it, and `StrataCLI launch
  --window-size` passes it on). It takes no window smaller than 640x360 (`c_MinWindowWidth`, `c_MinWindowHeight`: the
  size the panels are laid out for; Windows widens a window narrower than its title bar anyway), and a window the system
  made another size ends the start with exit code 1 and both sizes (`HasRequestedPixels`): Windows shrinks one larger
  than the display, and a display whose screen coordinates are more than a pixel makes only the sizes its scale steps
  through (a Retina display's 2: even ones; `MatchWindowPixels` tells the two apart, and the message then names the
  nearest size the scale makes), logged and never in a dialog (a run with `--window-size` is a Console run):
  `StrataCLI launch` then fails at once, naming the editor's exit code (`LaunchEditor`). `--layout <file.ini>` keeps the
  panel layout in that file instead of the user's; `StrataCLI launch --layout` passes it on, and a windowed launch
  without it passes `EditorLayout.ini` in the launch's session directory (`STRATA_SESSION_DIR`, else the user's default
  one; `ResolveLayoutFile`), so an editor the CLI or its MCP server starts never changes the layout of the editor the
  user opens. Only the start is checked: the
  window stays resizable, so a person, a snap or a window manager can change its size later (`editor.screenshot`'s
  `width` and `height` say what a picture got). `--ui-scale <factor>` draws the
  UI at a fixed scale instead of the display's and the person's preference (e.g. 1 to check it at 100% on a 150%
  display; `StrataCLI launch --ui-scale` passes it on); with `--window-size` it gives pictures of the editor that compare
  across machines. `--layout <file>` keeps
  the panel layout in that file instead of the user's (`<user data>/Strata/EditorLayout.ini`), and `--imgui-demo` offers
  ImGui's demo window (Help menu) for UI work.
  Without `--frames`, a headless editor runs until `editor.quit` (which, like the other commands that replace the scene,
  refuses to discard unsaved scene changes unless `force` is true), Ctrl+C in its terminal or a termination signal (both
  close it in order, exit code 130: see "Windows subsystem" under Building); headless editors run at most 60 frames
  per second.
  The editor serves automation by default (`EditorAutomation`, see [Automation](#automation-editor-rpc--mcp));
  `--no-automation` turns it off and `--automation-port <port>` picks the port (default 0: a free one).
  A headless editor without `--frames` whose automation cannot start exits with code 1. CTest runs of
  command scripts pass `--no-automation`.
  CTest runs `StrataTests/Editor/SmokeCommands.json.in` (configured into the build tree; it creates a project in the
  build tree, builds a scene and captures the viewport into `build/<preset>/StrataTests/SmokeCaptures/`), checks that a
  windowed editor without a project opens into the launcher (`Editor/LauncherCommands.json`) and that failing and
  unfinished scripts fail the process. `StrataEditor.Replay` (`Editor/ReplaySession.cmake`) runs a session with bindings
  on a new project, exports it with `editor.activity.export`, runs the export on a copy made before the session and
  compares the scenes and assets (`StrataTests --strata-test-helper=compare-documents`: assets by their paths, other IDs
  numbered by appearance).

### Hierarchy, Content Browser and thumbnails

- The hierarchy panel draws the rows of `Editor/HierarchyView` (the visible entities as a flat list; a filter with
  `c:`/`t:` terms shows matches with their ancestors), which are rebuilt only when the hierarchy, the expansion or the
  filter changed: never walk the scene per frame in UI code, and draw long lists through `ImGuiListClipper` (only the
  rows in view). The rows sit in one `ImGui::BeginMultiSelect` scope whose requests set `EditorContext::SetSelection`
  (rows identify themselves by their entity's handle, never by row index, which changes as rows appear; while filtering,
  Ctrl+A, ranges and boxes take the matches only); drops map to `entity.setParent {entities, parent, index}` through
  `HierarchyView::GetDropTarget`; F2 or a double click renames in place.
- The Content Browser (`Panels/ContentBrowserPanel`) draws `Editor/AssetBrowserView`'s rows (folder tree, grid or list,
  clipped), rebuilt only when `EditorAssetManager::GetChangeVersion` changed: never list the asset directory per frame.
  Its drops, renames, folders and deletes run `asset.*` commands; inspecting an asset elsewhere reveals it there.
- **Thumbnails** (`Editor/ThumbnailCache`, `EditorContext::GetThumbnails`, null without a GPU): ask for an asset's
  thumbnail every frame it is on screen (`Request`) and draw the type's icon until it is ready. Textures come from their
  mip tail by byte range (never a load), materials, meshes, models and prefabs are rendered one at a time offscreen and
  read back without stalling, once the textures they draw streamed in the levels the render needs (a bounded wait,
  `MaxMipWaitFrames`) and their skinned meshes stand in their skeleton's rest pose (the scene's own `AnimationPreview`); PNG files in `<project>/.strata/Thumbnails`, keyed by the content stamps of the asset and
  its dependencies (`EditorAssetManager::GetContentStamp`), carry them across sessions. Bump `ThumbnailCache::c_Version`
  when thumbnails would look different. The Asset tab shows a preview rendered at the pixels it covers
  (`RequestPreview`; the thumbnail stands in until it is ready), a model's summary and an audio clip's waveform with Play and Stop on a
  preview voice that belongs to no scene (`Editor/AudioPreview`).

### Inspectors

- **Sections:** a registration groups its properties with `PropertyBuilderBase::Section(name)`, which puts every property
  registered after it into that section until the next call (`PropertyInfo::Section`; `component.list` and the component
  schema snapshot report `Section`). Registration order never changes, so a section need not be contiguous: a property
  appended at the end of a registration joins its group with a `.Section` call of its own (Saturation and Contrast join
  Post Process' "Tone and color"). `InspectorPanel::DrawProperties` draws the properties without a section first, then each
  section in the order of its first property under a `UI::PropertyGroupHeading` (between property tables, which share one
  label width), only when a property of it is drawn; the grouping is made once per component type
  (`GetPropertyGroups`). Probes `Inspector.<Component>.Section.<Section>`. Directional Light has Light and Shadows, Post
  Process Tone and color, Exposure, Bloom, Ambient occlusion, Anti-aliasing, Reflections and Lens; every property of both
  has a description with its unit (`Renderer.Components` checks it). The sun's section ends with what its shadow maps are
  (`Inspector.DirectionalLight.ShadowQuality`: "Shadow maps: 5 x 8192 (Graphics Quality: High)" from the Scene view's
  latest frame, `SceneRendererStats::ShadowMapSize`, named after the quality that frame was drawn with: the view's own
  preset for the editor camera when it has one, through the scene's camera the game's (`ViewportRenderStamp::FromScene`;
  "through the scene's camera (Low, the player's; ...)" when a player chose it); the project's quality at 1080 rows
  before a frame; "No shadow maps: Cast Shadows is off" when no inspected light casts shadows) and a link to Graphics
  Quality.
- The inspectors show the selected entities or one asset (`EditorContext::SetInspectedAsset`, `selection.set {asset}`;
  the entities stay selected). Selecting an entity, deleting the asset or closing the project returns to the entities;
  `GetInspectionVersion` changes with every switch and every asset inspected (again), and the editor brings the
  matching tab (Inspector or Asset) forward without taking the keyboard focus. The Inspector edits every selected entity
  at once (shared components only; values that differ show as mixed; one undo step per edit), offers per component
  Reset, Copy Values and Paste Values (the values component.set can set; not for components without such properties)
  and Remove (not for components the engine adds). For an entity of a prefab instance it draws the prefab bar instead of
  the link's fields (`InspectorPanel::DrawPrefabBar`: the prefab, Select, Open, an Overrides menu with Apply All, Revert
  All and each override) and marks overrides: the property's label in SemiBold with an accent bar
  (`UI::PropertyLabelOptions::Overridden`; right-click: Apply to Prefab, Revert; script fields too, as
  `Script`/`<Class>.<Field>`, probes `Inspector.Script.<Class>.<Field>`) and the component's header, whose menu gets
  Apply to Prefab and Revert to Prefab (models: Revert only). The Inspector draws from copies of the instance's list and
  runs the prefab commands its menus choose once the selection is drawn (`SchedulePrefabCommand`): a revert remakes the
  instance's entities. The Overrides menu's rows (each override's entity and label) are found in one walk of the
  instance per list, history version and hierarchy version (`GetOverrideRowsBuildCount`), not per frame. Properties that
  have no effect in their component's state (another property turns them off) draw disabled with the reason as their
  label's tooltip; with several entities selected, only when that holds on every one (`GetSharedInactiveReason`). A
  component property that can be inactive gets a `PropertyInfo::InactiveReason`, set with
  `ComponentRegistry::SetInactiveReason<T>(property, reason)` while registration is open, next to the component's
  registration in its module (the built-in rows in `Scene/ComponentRegistration.cpp`, `Renderer/RendererComponents.cpp`,
  `Animation/AnimationComponents.cpp` and `GameUI/GameUIComponents.cpp`: the canvas's scale settings by scale and render
  mode, an image's slices, fill, texture part and border, a text's outline color, a selectable's transition states and
  explicit navigation, a layout's grid; each following the code that reads the property); `component.get` and
  `entity.get` list them as `inactive`. The TAA's tunables say which preset sets them and to what ("The Sharp preset
  sets it (0.0625): choose Custom to tune it"), and the screen-space reflections' intensity and maximum roughness that
  the reflections are off (whether they need TAA is the renderer's `Reflections` quality, which a component cannot know:
  "Reflections"). A property whose edit means more than setting it, or whose value is better chosen than typed, draws
  its value through `UI::PropertyDrawers` (by component type and property name; `InspectorPanel::DrawProperties` calls
  it in place of the generic widget, after the same label, override mark and menu; a drawer that returns false leaves
  the row to the generic widget): `TAAPreset`'s drawer runs one `component.set` per choice, Sharp and Original setting
  the preset alone and Custom also where it starts from (`GetTemporalAntiAliasingCustomStart`: the preset in effect
  while the tunables hold a table, else the tuning), unless the selected entities would start from different values;
  `AttachToJoint`'s `Joint` is a `UI::NameCombo` of the joints of its animator's skeleton (one `component.set` per
  choice), typed while there is none (no animator, not loaded, entities attached to different animators or naming
  different joints). It shows the scene's settings (gravity, the fixed step, the physics world's capacities, how many
  collision layers the project names with a link to their page, the project's Graphics Quality preset with a link to its
  page (`Inspector.GraphicsQuality`), bodies and controllers choosing their layer among layer 0 and the named ones; how
  many entities sub-scenes create per frame) and sky (with an "Extract Sun" button for environment-map skies, an "Add
  Height Fog" button while the scene has no height fog, and "Bake Reflection Probes" while it has probes; a probe's own
  section has Bake, both running `lighting.bakeProbes` through the runner) with nothing selected, in sections that start
  closed with a summary on their headers (`UI::SectionHeader`'s summary: live widgets cost frame time while they are
  drawn); the Asset tab edits materials (`UI/MaterialEditor`: a drag previews, its release is one undo step) and import
  settings (Apply runs `asset.setImportSettings` through the runner; why the last import failed, and its warnings, show
  above them) and previews textures as their content looks, with the stored format and GPU size: draw textures in UI
  code through `UI::TextureImage`, which shows sRGB, grayscale and two-channel normal map layouts as materials read them
  (`ImGuiTextureDisplay`). Property widgets come from `UI/PropertyWidgets.h` (`DrawPropertyWidget` with
  `PropertyWidgetOptions` for mixed values, axis resets and probe keys).
- **Numbers are never cut.** A number field drops decimals to fit (`FitNumber`: three down to none), never integer
  digits; vector fields stack one row per axis when side by side would not show five digits (`FitsFiveDigits`; colors
  stay on one row); the label column of a property table fits its longest label this frame or the last (window storage,
  instance 0 of the table; clamped to 4 font sizes, half the width and, while that still leaves 7 font sizes for labels,
  what leaves three five-digit axis fields beside it; a table's first frame starts within these limits, so nothing moves a
  frame later), keeps the width a person dragged it to, and a label it still cuts shows whole in its tooltip.
  `Editor.UI.Daily.Numbers` checks 1280, 1920 and 2560 wide windows.
- **Typing a number:** a click without movement (a release under the drag threshold) types into the field, as Ctrl+click
  did; a drag still drags. The text is evaluated by `Editor/NumericExpression` (+ - * /, parentheses, unary minus, a
  leading +, * or / relative to the value, in the C locale's form) on Enter or a click elsewhere; Escape, garbage, a
  division by zero or an overflow leave the value. Units are the field's kind only (`NumericExpression::Units`: lengths m,
  cm and mm, rotations deg, counts and colours none). A field showing mixed values takes absolute numbers only (a
  relative one would differ per entity). Integers round and clamp to their range. Tab ends the field and types into the
  next axis (`TypeNextAxis`); a double click selects the whole text. What is typed belongs to its target
  (`UI::TypingTargetScope`: the Inspector's selection version and scene, the Asset tab's asset): when the target changes
  before it is confirmed, it is dropped. One undo step per typed value.
- **The field menu:** a right click on a generic row's label or value (a drawer's value too) opens `FieldMenu`
  (`InspectorPanel::DrawFieldMenu`): Copy (the value as `{"Strata": {"Format": "PropertyValue"}, "Type", "AssetType",
  "Value"}`, `EditorActions::CopyPropertyValue`), Paste (only a value of the same type, and of the same asset type for
  assets, read back through `PropertyValueFromJson`) and Reset to Default (the registration's default), each through
  `SetPropertyWithUndo` for every selected entity in one undo step, then Apply to Prefab and Revert while the property
  is an override (`DrawPropertyOverrideItems`). Probes `Inspector.<Component>.<Property>.Copy`, `.Paste`, `.Reset`.
  Over a field (label or value) the keymap actions `inspector.copyValue` (Ctrl+C), `inspector.pasteValue` (Ctrl+V) and
  `inspector.resetValue` (Backspace) do the same (`KeymapInput::Route::Hovered`: they win over the focused panel's
  shortcuts, so Ctrl+V over a field never pastes entities into the view); never while a field types or drags.
- **Model size:** `asset.import` and `asset.info` report `warnings` (and `asset.info` `suggestedScale`) for a model whose
  longest side exceeds 50 m or is under 1 cm (`Editor/ModelSize`, measured by `AssetBounds`, which answers pending while
  an import of the asset is queued or not applied, so a new Scale's size is never the old import's); `asset.import`
  measures the first 16 models it made (each measure loads a model) and lists them in `warnedModels`. No Scale is
  suggested beyond the importer's range (`GltfImporter::c_MinImportScale`, `c_MaxImportScale`). The model's Asset tab shows
  its size at its top, with the warning's short `Summary` (the agents' `Message` as its tooltip) and a "Set Scale to
  0.01" button (`asset.setImportSettings` through the runner; its error under it), worked out again only when the asset
  manager's change or content version moves (`AssetInspectorPanel::GetModelSize`). Files dropped on the Content Browser
  report the warnings (`ContentBrowserPanel::ReportImportWarnings`: logged, a toast, the first such model inspected).
  The line at the top shows only with such a warning; the size itself is under Scale in the import settings, at the
  draft's Scale and with its sides named (`DrawImportedSize`: "W 2.69 m, H 2.47 m, D 2.58 m", "after Apply" while the
  draft's Scale or parts differ from the saved ones). A glTF model's Parts: the file's nodes that draw something or hold
  such nodes, read by `asset.modelNodes` on an I/O job (`GltfImporter::ReadNodeDocument`: a .glb's JSON chunk only, under
  the asset manager's file lock through `MakeProjectFileReader`; then `GltfImporter::ReadNodes`) again when the asset's
  content stamp moves, selected by the draft's `IncludeNodes` and `ExcludeNodes` (`GltfImporter::SelectNodes`, which the
  importer uses too) when they change, drawn through `ImGuiListClipper`. A box edits the draft's Exclude Nodes by exact
  name; names Exclude Nodes reads as patterns, and names other nodes share in either case, get none (the list would leave
  out others). The summary counts the parts that draw, and patterns that match nothing or lists that leave every part
  out show under it before Apply.
  A material's Asset tab shows its lit preview (`ThumbnailCache`) above
  its values; Reimport is hidden for importers that store their source directly (`StoresSourceDirectly`: native
  documents). The manual's page is `Docs/Manual/Importing.md`.
- **Entity menus are shared:** `SceneHierarchyPanel::DrawEntityMenuItems` draws the Hierarchy's row menu and the Scene
  view's context menu (`Panels/ViewportMenuTools`: a right click without movement, `viewport.contextMenu`; a right
  press another tool took opens nothing), and `DrawCreateMenu` the Create menus (the view's Shift+A, `viewport.addMenu`,
  rests the new entity on the 3D cursor while it shows, else on the surface under the mouse). The selection items
  (Deselect All, Select Children, Hierarchy and Parent, Group through `entity.group`, Parent to Active and Clear Parent
  through `entity.setParent`) are `EditorActions` functions, also in the Edit menu (`DrawSelectionMenuItems`), with the
  keymap actions `selection.deselectAll` (Esc; Blender Alt+A), `selection.parentToActive` (Blender Ctrl+P) and
  `selection.clearParent` (Blender Alt+P); Group from an entity menu starts renaming the group. The Scene view's fly
  drag locks the cursor only once the right button moved past the drag threshold, so a right click leaves the cursor
  where its menu opens. An animation graph with nothing but its Result draws "Right-click or Shift+A to add a node"
  (`graph.addNode` opens the node menu), its banner (and the Asset tab's, `IsAwaitingRootPose`) reads "Connect a pose to
  Result", and "Start from the model's clips" pastes a state machine with a state playing each clip of the model whose
  skeleton the graph is shown on, linked to Result (`AnimationGraphPanel::MakeClipStateMachine`, one `animgraph.paste`:
  one undo step; paste keeps a pasted node's links into the graph's results, replacing the result's link).

### Shortcuts and editor status

- **The keymap:** every shortcut, camera drag, selection click and held modifier is an action of the editor's keymap
  (`Editor/EditorKeymap.h`, `EditorContext::GetKeymap`): an id (`<area>.<action>`, the ids in
  `Editor/EditorKeymapActions.h`), a display name, a scope (`KeymapScope`: where it is read) and its chords. A chord
  (`KeyChord`) is a key, modifiers alone (`Ctrl`: held while something else happens), a mouse button's press, click or
  drag, or the wheel, with the modifiers held (`KeyModifier` flags). It reads and prints in one form (`KeyChord::Parse`,
  `ToString`: "Ctrl+Shift+Z", "Any+Alt+LeftDrag", "RightClick", "RightPress", "Ctrl", "Any+Wheel") and shows in menus and
  tooltips as a person reads it (`ToDisplayString`: "Alt+Left drag", "Right click", "Mouse wheel", "Left arrow",
  "Numpad ."). **A chord takes exactly its modifiers** (as in Blender: Shift+W is not W, Ctrl+Delete not Delete), unless
  it is marked `Any` (`WithAnyModifiers`): then it takes at least its own. When several chords of overlapping scopes take
  one input, the most specific wins (`EditorKeymap::Takes`: each named modifier counts, an exact chord beats an `Any`
  one), so Blender's middle drag orbits while Shift+middle pans and Ctrl+middle zooms. A press is the start of its
  button's drag; a click is a release that never passed ImGui's drag threshold, another input: a right click (a menu)
  and a right drag (fly) never conflict. A preset is a whole keymap; an action's chords are the same in every preset or
  chosen per preset (`Bind` with a preset; `Unbind` leaves an action without chords there on purpose). "Strata" (the
  default) has the chords below; "Blender" differs where Blender's hands expect it: Play on F5 (Blender's Ctrl+P
  parents), Redo shown as Ctrl+Shift+Z, Shift+click toggling the selection (no extend chord), X or Delete deleting, A
  selecting all, the middle button navigating (a middle drag orbits, also Alt+left drag as Blender's "Emulate 3 Button
  Mouse", Shift+middle pans, Ctrl+middle zooms; the right drag still flies), Shift+Tab toggling snapping
  (`viewport.toggleSnap`) and Shift+Space opening the tool menu (`viewport.toolMenu`), and no chords for the gizmo picks
  (Q, W, E, R) and Ctrl+D, whose keys move, turn and scale at once and duplicate and grab there. An action a preset leaves
  without chords is listed as unbound on purpose by `Editor.Keymap`; every other action is bound in both. Each area registers
  its actions in `Editor/EditorKeymapActions.cpp` (`Register<Area>Actions`, `BindPreset` for per-preset chords);
  `FindConflicts` reports two chords that would take one input with the same specificity in scopes read together (a
  scope with itself, Global with every scope, Selection with the Viewport and the Hierarchy; ViewportFly and
  ViewportOperation, read only while flying or while a tool operation runs, overlap only themselves), and no built-in
  preset has one (`Editor.Keymap`, which also pins every action's chords in both presets). `GetVersion` changes with
  every binding or preset change. UI code reads actions only through `UI/KeymapInput` (`IsPressed` with a `Route`:
  Direct, Focused or Global as ImGui routes shortcuts, and a `Device`; `IsDown` for keys and held modifiers,
  `AreModifiersHeld`, `IsDragging`, `GetWheel`) and shows their chords from it (`GetShortcutText` for menu items,
  `WithShortcut` for tooltips: cached per text and keymap version, valid for the frame), never a key or modifier by name:
  `Editor.UI.Source` refuses `Shortcut`, `IsKeyPressed` and `IsKeyDown` with a named key outside `UI/KeymapInput.cpp`,
  except Escape, Enter and KeypadEnter, which cancel and confirm everywhere, and `io.KeyCtrl`, `KeyShift`, `KeyAlt` and
  `KeySuper` reads outside it and an allowlist of files whose modifiers are list conventions (range and toggle selection
  in lists, graph canvases and timelines; `c_ModifierReadsAllowed`, each with its reason). A new shortcut is a new action
  with a line in its area's function.
- **Choosing the preset:** the person's preset is the `Editor.Keymap` preference (`Editor/EditorKeymapSettings.h`:
  `Preset`, Strata until set; `IsChosen`), which `EditorLayer::OnUpdate` applies to the keymap when the preferences change
  (`EditorKeymapSettings::ApplyPreset`), so a choice holds from the next frame on. The launcher asks once, in its sidebar,
  "Which editor are your hands used to?" (Blender chooses Blender's keys, Unity and Godot Strata's, which are close to
  theirs) until the preference is stored. Help > Keyboard Shortcuts (`UI/KeymapWindow`, also `editor.showDialog
  {dialog: "shortcuts"}`) and the Keymap page of the Preferences (`KeymapSettingsPage`: the preset, the active preset's
  conflicts and its map) list the active preset's actions through one cached table (`KeymapTable`, rebuilt on the
  keymap's version and the search), and their preset choice runs `preferences.set`. `editor.shortcuts {preset?, search?}`
  lists the same rows for agents (`EditorKeymapSettings::ListBindings`: id, name, scope, area, the chords as shown and as
  `Parse` reads them) with the presets, the active one (the preference's, which the next frame applies; the query
  changes nothing) and its conflicts; `markdown: true` adds the preset as the Markdown
  table (`EditorKeymapSettings::FormatMarkdownTable`) that [Manual/Keymap.md](Manual/Keymap.md) holds between its
  `keymap-table` markers, which `Docs.Manual.Keymap` compares with the keymap (a change of a chord, a name or an action
  updates the manual's tables; the failing test prints the keymap's table). The Scene view's
  Shift+Tab, Shift+Space and period are read by `Panels/ViewportToolKeys`, a view tool, only while the mouse is over the
  view.
- **Modal transform:** Blender's G, R and S (`viewport.modalMove`, `modalRotate`, `modalScale`; bound only in the Blender
  preset) start `Editor/ModalTransform` (no ImGui: tested with matrices and screen points) through
  `Panels/ViewportModalTool`, the first view tool (before the gizmo, so its keys and mouse come first while it runs, and
  another operation's keys keep G, R and S from starting one). It moves, turns or scales the selection from where the mouse
  is: X, Y or Z constrains it to the world axis, the same key again to the primary entity's own axis, a third time frees
  it (`transform.axisX`...; with any modifiers, so Ctrl snaps meanwhile), Shift+X, Y or Z to the plane without the axis
  (`transform.plane*`); the header names the world's Y "Y (up)" and Z "Z (front)" (Strata is Y-up with +Z to the front,
  Blender Z-up with -Y to the front: the keys name Strata's axes, as the Inspector and the gizmo's colors do, and the
  header warns before Enter). Typed digits, a decimal point and a minus (the characters ImGui queued) give the amount
  instead of the mouse (metres, degrees or a factor, read in the classic locale: "5." and ".5" are numbers; without a
  constraint a typed move goes along X; a typed scale is 1 before a digit, so a lone minus mirrors, and 0 scales by
  0.0001; Backspace: `transform.erase`);
  Ctrl inverts snapping to the tool settings' steps, Shift makes the mouse ten times slower from where it is
  (`transform.precise`). Rotation follows the mouse's signed angle around the projected pivot (whole turns add up; about
  a constraint axis that points away from the camera, in the direction the screen shows); scaling, the ratio of the
  mouse's distances from the pivot (negative past it), along the constraint's axes: a world axis scales along the world
  (`TransformDelta::ScaleAlongFrame`: each own axis by how much it lies along the scaled one, so S X on a wall turned a
  quarter stretches it along world X), a local one or none along each entity's own axes. An update whose change is the one
  applied last writes nothing (`TransformDelta::IsSameChange`; `TransformDrag::CanApply` still checks the selection), and
  the header is rebuilt only when `ModalTransform::GetVersion` or the snap step changes. The change goes through
  `TransformDrag::Apply` (`TransformDelta`: offset, rotation around the pivot, the gizmo's, scale), so a run is one undo step
  and Esc or a right press (`viewport.cancelOperation`) puts everything back exactly; Enter or a left press
  (`viewport.confirmOperation`) keeps it, and the press picks nothing. While it runs the tool owns the view's mouse and
  keys (`EditorKeymap::Takes` gives a running operation's chords their keys before more specific chords of other scopes,
  so Ctrl+Z constrains to Z, and `EditorLayer::HandleShortcuts` skips the global shortcuts while
  `IsViewOperationRunning`), focuses the view's window (X deletes in a focused Hierarchy), wraps the mouse around the
  image's edges during a move where the platform can place the cursor (`ImGuiBackendFlags_HasSetMousePos`, which
  `ImGuiPlatform` sets from `Window::CanSetCursorPosition`, false on Wayland, and honours in its `NewFrame` through
  `Window::SetCursorPosition`; `ImGui::TeleportMousePos` asks for it), telling the positions from before the system moved
  the cursor (nearer where it was than where it was sent) from those after, so neither counts as a jump, holds the
  mouse's last position while the window has none (the
  pointer left it: ImGui's -FLT_MAX is no movement), draws the constraint's line in its axis color and a header strip
  across the image ("Move X: 2.5 m", probe `Viewport.ModalHeader`). Shift+D (`viewport.duplicateMove`) runs
  `entity.duplicate` (`EditorActions::DuplicateSelection`) and, only when that made copies, moves them (Esc leaves them
  where they were made); Alt+G, Alt+R and Alt+S clear the
  selection's position, rotation and scale with one `component.set` each.
- **Shortcuts:** `EditorLayer` handles the global ones (Ctrl+Z, Ctrl+Y and Ctrl+Shift+Z, Ctrl+S, Ctrl+Shift+S, Ctrl+O,
  Ctrl+P, Ctrl+B; `Route::Global`). Ctrl+O is File > Open Scene...: a file dialog in the project's asset directory filtered
  to `.stscene`, then `scene.open` through the runner once the question about unsaved changes is answered
  (`EditorLayer::OpenSceneFile`). Shortcuts that act on the selection (Delete, Ctrl+D, Ctrl+C, Ctrl+X, Ctrl+V, Ctrl+A, F2,
  End) are `Route::Focused` shortcuts of the Hierarchy and the Viewport (`UI/EditorActions.h`,
  `HandleSelectionShortcuts`): a key pressed in another panel never edits the scene; with the Blender preset the Scene
  view reads them only while hovered (its X deletes, as G, R and S start, where the pointer is). Ctrl+D duplicates in
  both presets (Blender's Shift+D duplicates and moves). The Edit menu runs the same actions.
  The Scene view (hovered or focused) reads Q, W, E, R (the gizmo), F and Numpad . , Home (framing, also in its 2D canvas
  mode) and F8 and Numpad 0 (the game camera). Blender's numpad views are the same in every preset
  (`Editor/SceneViewActions.h`, registered by `RegisterSceneViewActions`, a line of `RegisterEditorKeymapActions`):
  Numpad 1, 3 and 7 look from the front, right and top (Ctrl: the opposite side), Numpad 5 toggles perspective and
  orthographic, Numpad 4, 6, 8 and 2 orbit in steps of 15 degrees (with the keyboard's repeat) and Numpad 9 shows the
  other side; they are read only while the mouse is over the Scene view or over no window (a key over another panel is
  that panel's even while the Scene view kept the focus), and a view key leaves the game camera. With any modifiers held,
  Alt+left drag orbits, a middle drag pans, a right drag flies (W, A, S, D, E, Q move meanwhile, Shift faster: `viewport.flyFast`), Alt+right drag zooms (Unity's; `EditorCameraInput::Zoom`,
  `EditorCamera::c_ZoomStepsPerPixel`) and the wheel dollies. A left click picks (`viewport.select`), Shift+click adds
  (`viewport.selectExtend`) and Ctrl+click toggles (`viewport.selectToggle`), at the release, so a drag never picks; Ctrl
  held inverts snapping for the gizmo, the canvas mode and placement (`viewport.snapInvert`); Escape or a right press
  cancels a gizmo drag (`viewport.cancelOperation`). The Game view leaves on Shift+F1 with any modifiers (a player
  holding a game key on Ctrl can still leave); timelines play on Space and step on the arrows; the Content Browser goes
  up on Backspace and deletes and renames on Delete and F2; the animation graph's canvases delete, copy and paste on
  Delete, Ctrl+C and Ctrl+V; the Performance panel pauses on Space.
- **Status bar hints:** as Blender's status bar does, the right of the status bar lists the keys of where the mouse is
  (`Editor/KeymapHints`, drawn by `EditorLayer::DrawKeyHints`, probe `Status.KeyHints`): `EditorLayer::FindKeymapHintArea`
  picks the operation a tool of any of the Scene view's views runs (the modal transform's keys, a gizmo drag's or a
  resize drag's) wherever the mouse is, else the panel whose window is under the mouse (Scene view, flying or not, or
  a view under the mouse whose rotation is locked, whose orbit and fly drags pan: `ViewportPanel::GetHoveredSlot`; Game
  view, Hierarchy, Content Browser, timeline, animation graph, Performance), and `KeymapHints::Build` writes each chosen
  action's first chord in the active preset with a short label ("G/R/S Move/Rotate/Scale", "Alt+Left drag Orbit"),
  leaving out what the preset leaves unbound, so the line follows the preset. The line is cached per keymap version and
  area; as many entries as fit after the pills show.
- `editor.status` summarizes the editor. Its default answer is compact (agents call it often; about 700 bytes on the
  feature project, at most 1.5 KiB): `engineVersion`, `project {open, name, path}`, `scene`, `play {state, paused,
  pendingSteps, running}`, `selection {count, primary}`, `undo {undo, redo}`, `errors` (`unread`: errors and criticals
  logged after the latest message a `log.read` from level Error or below returned, `EditorContext::MarkLogRead`;
  `scriptBuild {failed, errors}`; `scriptFault`, the current fault in one line; `importFailures`, the open project's
  imports that failed with nobody waiting for them), `assets {ready, loading, importing, scanning, failed}` (`scanning`:
  the background scan's `{phase, done, total}`, `CommandUtils::DescribeAssetScan`), `saving` (the saves in flight,
  `CommandUtils::DescribeSaves`) and `editor {launcher}`. `sections: [...]` adds `engine` (`engineCommit`, `platform`), `project`, `selection` and `undo` in
  full, `sceneLoad`, `memory` and the sections of other editor parts, which add them through
  `EditorContext::SetStatusProvider(section, full, compact)`: `automation`, `assets` (the totals of `asset.stats`),
  `game` (the window requests of the running game, `null` without any, its cursor mode and its save directory),
  `recovery`, `world` (the open world's name, loaded, loading and dirty cells; `null` without one), `sceneLayout` (the
  Scene view's layout of views, as `viewport.getLayout` answers it) and `editor`: the
  window, UI scale and frame rate, whether the launcher shows (`launcher`), the GPU (`gpu`)
  and the startup time (`startupSeconds`: from the process's creation to its first frame on screen,
  `Platform::GetProcessUptime`, also logged as "Started in ... s"). A provider's compact form (none: the section is only
  reported when asked for) holds the few values an agent checks every time; `["all"]` returns every section. Tests and
  command scripts that read beyond the compact form ask for the sections they read.

### Asset streaming commands

- **Asset streaming commands** (`Editor/EditorStreamingCommands.cpp`): `asset.stats {assets?, limit?, sort?: "bytes" |
  "lastUsed"}` reports the active asset manager's `GetStats` (resident bytes and budget per pool, the load queue, bytes
  in flight, uploads, finalization time and the staging budget, evictions and the assets eviction looked at,
  cancellations, staging releases, dependency prefetches started and dropped, and `mipStreaming`: partial loads, range
  reads, mip levels raised and dropped, bytes read for them, textures below their wanted level) and, with `assets: true`,
  the assets that are resident, loading, failed or pinned (`GetResidencyInfo`; textures streaming their mips add
  `residentMip`, `wantedMip`, `mipCount` and `residentBytes`), plus `importMemoryMB {admitted, budget, queued}` for the
  open project's imports; `asset.setBudget {gpuTexturesMB?, gpuBuffersMB?, cpuMB?, inFlightMB?, uploadMBPerFrame?,
  finalizeMsPerFrame?, uploadMsPerFrame?, stagingMB?, importMB?, reset?}` changes the budgets of the open project's
  manager (`importMB`: the import memory budget, answered as `importBytes`) until the project closes (it fails without a project; values greater than 0; MB are 2^20 bytes; no undo, as
  nothing in the project changes).
  Opening a scene, and a scene switch the game asks for in play mode, schedule the release of what only the previous
  scene used (`EditorContext::OpenScene`, `SwitchRuntimeScene`). The Streaming panel (`Panels/StreamingPanel`) shows the
  same numbers, read once per frame after the frame's commands, and the assets as a sortable, filtered table, failed
  assets first, sub-assets named by their file and key: the main thread copies `GetResidencySamples` (and the metadata
  when `GetMetadataVersion` changed) four times a second and a job names, sorts and filters the rows; a row click reveals
  the asset in the Content Browser; its Mip column shows a streaming texture's resident and wanted level ("4 / 2", coarser
  than wanted in the warning color). Where the table is narrow it drops Pins, CPU MB, Last used and then Mip before the
  asset's name gets less than 14 text heights, and the overview stacks above the table where beside it the table would be
  too narrow even then. Its Type column is as wide as the longest type it names (`StreamingPanel::GetTypeLabel`: the
  animation clip, controller and clip setup go by "Animation", "Controller" and "Clip"; the row's tooltip names the type
  in full), so keep new types' labels about as short, or the laptop layouts change.
- **`world.cook`** (`Editor/EditorWorldCommands.cpp`, deferred: it reads cells off the frame) measures a world's cells into
  its index (entities, bodies, bounds, closure bytes, `MaxBodiesInRadius`), re-reading only cells whose files changed; it
  waits for saves in flight (`AfterSaves`, and again before it writes) and starts again when the World document was
  written during the cook (`WorldCook::IsSourceCurrent`; exports do the same), so it never undoes a save's new cells; it
  fails, writing nothing, on entity IDs cells share and when the project closes before it ends; `apply` (default true)
  also sets the persistent scene's capacity when it is open in edit mode as the cook starts and as it ends (else a
  warning; an explicit `apply: true` fails, writing nothing). **`world.info`** describes a world, its layers and how
  many cells its index misses.
- **`world.create`** makes `<path>.stworld` and its persistent scene `<path>.stscene` (basic3d content and the
  `WorldComponent`; default layers Terrain, Buildings, Props, Gameplay of `cellSize` with four cells of streaming
  distance), opened (unsaved-changes guard, a new history, after the saves in flight: `CommandUtils::AfterSaves`) or as
  one undo step that removes the files. `world.cook`, `world.create`, `world.loadCells` and `world.setLayers` defer
  (`MayDefer`), and
  `world.info`, which reads the World asset by path, waits for a background asset scan (`WaitsForAssets`).
- **`lighting.bakeProbes`** (`Editor/EditorLightingCommands.cpp`, deferred: it renders, reads back, encodes, writes and
  imports over frames) bakes reflection probes' captures into texture assets and sets them, in one undo step (Rendering,
  "Reflections"); refused while playing, as `prefab.apply` is, because it renders and writes from the edited scene; needs
  a GPU.
- **`lighting.extractSun`** (`Editor/EditorLightingCommands.cpp`, deferred: the sky's map is read on an I/O job and
  searched on a background thread, `HDRSun`) writes the sun of the sky's environment map into the scene's directional light (`light`,
  else the brightest active one, the renderer's, else a new "Sun"), in one undo step (none when the light already is that
  sun): only its rotation, so that its -Z axis points away from the sun as the sky shows it (the map's direction turned
  back by the sky's `Rotation`, through the inverse of a parent's linear part and turned around by a negative Z scale),
  `Color` (largest channel 1) and `Intensity` (the sun's illuminance times the sky's `Intensity`): `Color` times
  `Intensity` is the light the map's disk gave. The sky is read again when the result is applied. Refused while playing,
  for procedural and atmosphere skies, for maps without a sun, maps that are no texture file of the project and lights
  scaled to nothing along Z (the renderer skips them, and so does the default choice); a clipped sun answers with a
  `warning`. The
  Inspector's Extract Sun runs it, then `asset.setImportSettings` with `RemoveSun` once it succeeded: two steps.
- **`world.setLayers`** replaces a world's layer list (matched by id or name; a rename moves the layer's cell folder,
  handles kept); removing or re-gridding a layer with cells needs `deleteCells` (cells to the trash, never loaded ones).
  One undo step, after the saves in flight (`AfterSaves`, `MayDefer`): `MoveFolder` and `MoveToTrash` refuse documents a
  background save writes or has reserved.
- **`world.status`**, **`world.edit`** and **`world.loadCells`** (`Editor/EditorWorldCommands.cpp`) drive the world the editor
  edits (`Editor/EditorWorld.h`): its cells by state and dirty documents; the session's edit layer, visible layers and
  radius scale; cells loaded by key or region and kept (pinned) until let go. **`world.moveEntities`** moves top-level
  entities into a layer's cell at their positions (made when missing) or into the persistent scene, one undo step.
- **`physics.stats`** (`Editor/EditorWorldCommands.cpp`, a query whose results follow the session) reports the running
  game's physics (`PhysicsSystem::GetStats` and `IPhysicsCapacity`): bodies by type, awake ones, character controllers and
  the body slots in use; capacities and the megabytes they reserve; bodies waiting for a slot (a world at its growth limit)
  or for other reasons; the bodies built and destroyed and the milliseconds spent on them in the last frame; the slices
  the bodies of a scene switched to were built in while it loaded (`preparedSlices`, 0 for bodies built as the scene
  started: a play copy); growths; demand; dropped contact steps; the last step's time, the steps run and held; and what
  the last step did ([Physics instruments](#physics-instruments)): `step` (its milliseconds, box3d's and Strata's, Strata's
  parts, box3d's stages, box3d's workers, the totals since the running scene's world was created), `sleep` (awake,
  sleeping and moving bodies, islands), `contacts` (box3d's total, awake and recycled ones and the recycled share, null
  unless detailed statistics are on or `detail: true` reads them once; tracked pairs, capacity, peak, room growths) and
  `settling` (fastest speed, bodies still settling, resting jitter), and `settings` (the tuning in effect, with the contact
  stiffness box3d uses, `effectiveContactHertz`). `{running: false}` while editing. **`physics.setDetailedStats
  {enabled}`** (a Session command) turns box3d's counters on or off for every step of the running scene
  (`IPhysicsDiagnostics::SetDetailedStats`); it fails while editing. While a game runs, the Streaming panel's Physics
  section (after the World section, before Memory) shows the same capacity, read once per frame through
  `IPhysicsCapacity` (constant time), the last step, and a "Count contacts" check box that runs `physics.setDetailedStats`
  for the share of recycled contacts; it leads the status bar's pill of bodies without collision.

### Edits while playing and value ranges

- Mutating commands of the scene report a `warning` in their result while the scene is playing (and set
  `EditorCommandResult::RunningCopy`, which replays read): such changes apply
  to the running copy and are discarded by `play.stop`. Changes of the project's settings are the project's and stay, so
  they report neither ([Project settings](#project-settings)). Commands whose only target is the running game set
  `RunningCopy` without the warning, which would only repeat what they are for: `scene.loadAdditive`,
  `scene.unloadAdditive` and, while playing, `script.add`, `script.remove` and `script.setField` (live scripts). Unknown or missing parameters are errors, and so are values out of
  a property's range (`PropertyInfo::IsInRange`, checked by `CommandUtils::ApplyComponents` for `component.set`,
  `component.add`, `entity.create` and `prefab.instantiate`, and by `material.set`/`material.create`; scene settings name
  their ranges too): `InvalidParameters` naming the range, nothing changed. The inspector's widgets keep clamping as they
  drag (`PropertyInfo::SetValue`).

### Viewport state

- **Viewport state** lives in the core: `EditorContext::GetViewport()` (`EditorViewport`) holds the editor camera
  (`EditorCamera`: a target that is also the orbit pivot, distance, yaw/pitch in degrees, FOV, clip planes, fly speed),
  the `ViewportSettings` (grid, selection outline, light/camera/collider shapes and whether colliders show for every
  entity, stats, preview lighting, game UI, debug view, quality), the `ViewportToolSettings` of the tools every view
  shares (`Editor/ViewportToolSettings`: gizmo mode and space, snapping and its steps, the edit pose, the Game view's
  size, and the theme's colors, not saved), the Scene view's views (below) and the Game view's and captures'
  `ViewportRenderer`s, created on first use and only with a GPU. Both settings and the editor camera of every
  scene asset the project showed (`"Cameras": {"<scene handle>": ...}`) are saved per project in
  `<project>/.strata/EditorViewport.json` when it closes and restored when it opens, the settings as one flat
  `"Settings"` object of which each struct reads and
  writes its own keys (`ViewportToolSettings::ReadJson`/`WriteJson`); `viewport.getSettings` and `setSettings` hand
  the tools' parameters and their schema to it (`DescribeForCommand`, `ApplyCommandParameters`, `AddCommandSchema`);
  files from before per-scene cameras hold one `"Camera"`, given to the first scene that opens. `EditorContext::OpenScene`
  restores the scene's camera, or frames a scene shown for the first time (`SceneView::FrameScene` of view 1: along the
  scene's primary camera, `EditorCamera::FitBounds` on what renders, `SceneBounds`), again once meshes that were still
  loading arrive unless the camera moved. `ResolveViewportView` picks the camera: the scene's primary camera while
  playing (the editor camera with a notice when there is none), the editor camera when editing or simulating. Views of
  the editor camera outside play mode are *editor views* (`ViewportView::EditorView`): with `PreviewLighting` (on by
  default) a scene without any light (directional, point, spot or sky) gets a preview sun and procedural sky, and the
  game's screen-space text is hidden unless `ShowGameUI` is on (`GetViewportRenderOptions`). Without a project the
  context keeps an asset manager with only the built-in assets active, so built-in meshes render.
- **Four views** (`Editor/SceneView`): the Scene view shows one, two or four `SceneView`s by its layout (`SceneLayout`:
  Single, Side by Side, Stacked, Quad as Blender's, `EditorViewport::SetLayout`, `ComputeViewRects` with the split, a
  view maximized alone by `ToggleMaximized`). Each view has its own editor camera and cameras per scene, its own
  `ViewportSettings` (slots 2 to 4 start at Medium quality), renderer, size and pick; the tools' settings are shared.
  `GetCamera()` and `GetSettings()` are the *active* view's (`SetActiveView`: a view the layout shows), which code that
  knows one view means (the Inspector, streaming around the camera, thumbnails); what belongs to a view is reached
  through `GetView(slot)` (the canvas mode is slot 1's). A view a layout shows that another layout prepared, or none
  (`SceneView::GetPreparedLayout`), takes that layout's role (Side by Side: 2 Top; Stacked: 2 Front; Quad: 2 Top, 3
  Front, 4 Right, locked) at view 1's target, distance and clip planes (`EditorViewport::PrepareView`, no walk of the
  scene); a layout shown again keeps its views' cameras (Quad, Single, Quad), and so does a maximized view's return.
  Quad returns, when left, to the layout it was entered from (`GetLayoutBeforeQuad`). The state file keeps slot 1 where
  files before the views had it (`"Camera"`, `"Cameras"`, the flat `"Settings"`, so older editors still read it) and
  adds `"Views"` (slots 2 to 4, `SceneView::ToJson`), `"Layout"`, `"ActiveView"`, `"Split"` and `"Maximized"` (the
  layout a maximized view returns to), each view's `"PreparedFor"` naming the layout it was prepared for; a file without
  them opens one view with the others' defaults, and any invalid part fails the load, changing nothing. Opening a scene
  gives every view its camera of it, and a prepared view without one centers on view 1
  (`EditorViewport::CenterOnFirstView`), again when view 1 is framed again once its meshes arrived, unless the view
  moved meanwhile. What views cost: `PerfGPU.Editor.QuadView*` (`EditorViewsPerfTests.cpp`) times the frames of an
  in-process 1920 x 1080 editor on the showcase at Medium in Single, in Quad and in Quad beside the docked Game view
  while playing, checking by the renderers' `GetRenderCount` that every view shown (and only those) rendered every
  measured frame; the frame times are provisional, the ratio `QuadToSingle` has a budget. Every view's renderer reports
  its texture needs to the one `TextureStreamer`, which keeps the finest level any of them asked for
  (`GPU.Editor.Views`: a texture seen up close only in view 4 and far away in view 1 reaches level 0).
- **Hidden views let their GPU memory go:** every view's renderer belongs to its `SceneView`, which the panel marks
  shown in every frame it draws it (`MarkShown`). Once a view has not been shown for `c_HiddenViewReleaseSeconds` (5 s:
  behind the Game tab, collapsed, closed), `EditorContext::Update` (`EditorViewport::ReleaseHiddenViews`,
  `SceneView::ReleaseIfHiddenSince`) frees its targets, sun cascades, probes and GI
  (`ViewportRenderer::ReleaseTargets`); the delay keeps a quick tab switch from losing the temporal history and the GI's
  warm-up, and the next frame that shows the view makes them again. The views a maximized view hides count as shown for
  as long as it lasts (the active view's last shown time), so a return to the layout finds them warm. A renderer never
  shown (tests render through it directly) is left alone, and tests set the clock (`EditorViewport::SetClock`).
  `GPU.Editor.Views` records what a 1600 x 900 view behind the Game tab releases at High with GI against the quality
  chip's estimate (`GetQualityMemoryBytes`), and that the quad's views let go after a Quad to Single switch, keep
  rendering in Play mode and let go behind the Game tab while it plays.
- **Projections and axis views** (`EditorCamera`): the editor camera projects in perspective or orthographically
  (`CameraProjection`). An orthographic view is `2 * distance * tan(fov / 2)` high (`GetOrthographicHeight`: what the
  perspective view shows at the target), so switching keeps the framing and the wheel zooms it. Its eye does not follow
  the zoom (`GetEyeDistance`): it sits `GetOrthographicDepth` behind the target (set by `Focus` and `FitBounds` from the
  framed bounds, so nothing framed lies behind the near plane) and at least `c_MinOrthographicEyeDepth` (50 m, what
  stands above a zoomed-in target stays in front of the near plane), capped at the middle of the clip range so the
  target never leaves it; the eye stays near the content, as the sun's cascades split by depth from it. Numpad 9 turns
  an axis view to its opposite axis and a free one half way round (`ShowOppositeSide`, its pitch kept). Axis views
  (`SceneViewAxis`, `SetAxisView`) look along a world axis as Blender's numpad views do: Front along -Z from +Z, Right
  along -X from +X, Top down from +Y with -Z up the screen; only Top and Bottom reach a pitch of 90 degrees (free views
  stay within `c_MaxPitch`, and `FromJson` refuses more). With Auto Perspective an axis view turns a perspective view
  orthographic (`IsAxisMadeOrthographic`), and orbiting or flying away (`Orbit`, `OrbitAround`, `OrbitStep`, `Look`)
  returns it to perspective; a projection the person chose (`SetProjection`, `ToggleProjection`) stays. `SetOrientation`
  and `LookAt` leave an axis view keeping the projection. A view can lock its rotation (`IsRotationLocked`: its orbit
  and fly drags pan, which the panel decides). The camera's JSON adds `Projection`, `Axis`, `AxisMadeOrthographic`,
  `OrthographicDepth` and `Locked`; documents without them load as perspective free views.

### Templates and recent projects

- **Templates and recent projects:** `project.create {template}` and `scene.new {template}` start from
  `Editor/ProjectTemplates` (`project.templates` lists them): `empty` (the commands' default, what they always did) or
  `basic3d` (a saved, lit start scene `Scenes/Main.stscene`: Main Camera with an audio listener, Sun shining from the
  preview sun's direction, procedural Sky, Ground, Post Process with TAA; the editor UI and the skills use it). Its Ground has a
  dark stone material of the project, `Materials/Ground.stmat` (made by `EditorContext::NewScene` when the project has
  none, the built-in default material without a project), so white boxes stand out against it, and a static box collider
  whose top is the plane (y = 0), so what falls on it stays there (`Editor.Templates` drops a crate on it). Every opened
  or created project goes to the front of `RecentProjects` (`Editor/RecentProjects`, at most 12, missing projects left out,
  `editor.recentProjects`), a JSON file in the user data directory shared by the user's editors
  (`RecentProjects::GetDefaultFile`; `STRATA_RECENT_PROJECTS` overrides it, and a private `STRATA_SESSION_DIR` keeps
  its own); `editor.removeRecentProject {path}` takes one off. Scripted runs (`--frames`, `--commands`) only read it,
  and keep their own changes in memory over every read, as a list does whose save failed; `EditorContextSpecification`
  keeps it in memory by default (tests). Changes look on disk only at the project being added: the launcher reads the
  file and checks the projects on an I/O thread (`RecentProjects::ReadFile`, `CheckProjects`), takes deleted projects
  off the list (`Forget`) and hides those out of reach (a disconnected drive or share). `project.samples` lists the
  samples next to the executable (`Editor/ProjectSamples`, `EditorContextSpecification::SamplesDirectory` in tests) and
  `project.openSample {sample, directory}` copies one (without `.strata`) into a new or empty directory and opens the
  copy; `project.close` closes the project. An index entry's optional `Picture` (a PNG inside the sample's directory: no
  absolute path, no `..`) is `ProjectSample::Picture` and `project.samples`' `picture`; a picture that is not one leaves the
  sample offered without it, the log saying why. The launcher's sample cards show it (read on an I/O job like the recent
  projects' pictures, the icon in its place until then: `UI::CardPicture`), and the copy starts with it as its
  `.strata/Thumbnail.png`, so its recent-project card shows it before its first save.

### Launcher

- **Launcher** (`Panels/WelcomePanel`): while no project is open the editor shows it instead of the dock space (under a
  File and Help menu bar), until a project opens or the user picks Continue without a project; closing the project
  shows it again. It offers New Project (`UI/ProjectDialogs`: template cards, name, location; the location used last is
  remembered in imgui.ini, first `<home>/StrataProjects`, which keeps script build paths short), Open Project, Open
  Sample, the recent projects as cards with each project's picture (`Editor/ProjectThumbnail`: written after every scene
  save to `<project>/.strata/Thumbnail.png`, 480x270, from the scene's camera, rendered at a game window's 1440x810 so its
  text keeps its share, once its textures have the levels the view wants, and averaged down) and a search over their names and paths
  (context menu: show in folder, copy path, remove from list), template and sample cards, "Connect an AI agent" (the exact `claude mcp add strata -- "<bin>/StrataCLI" mcp` line with a copy button, and
  the automation state, also why it failed to start) and a footer with version, commit, GPU and startup time. Its
  sections share one grid in a content column centered in the main area, so they end at one right edge. Its actions
  report failures on it; dropping a `.stproj` on the window opens that project. File > Open Recent lists the recent
  projects in the editor too, and File > Show Launcher returns to the launcher from Continue without a project. Help >
  About Strata (`UI/AboutDialog`) shows the build, GPU, driver, Vulkan version, startup time and the compiled-in
  `ThirdPartyNotices.md`.

### Placing content

- **Create menus** (the Hierarchy's and the Entity menu, `SceneHierarchyPanel::DrawCreateMenu`): the built-in meshes come
  with static colliders sized from their bounds (Cube and Plane a `BoxCollider`, the plane's a thin box whose top is the
  plane; Sphere and Capsule their own colliders; Cylinder, Cone and Torus a convex `MeshCollider` of the mesh), no
  `RigidBody`; the "Mesh only" submenu (probes `Create.MeshOnly.<Mesh>`) makes them without.
- **Placing content** (`Editor/SceneRaycast`, `Editor/EditorPlacement`): new top-level entities from the create menus
  appear under the view's pivot, resting on the surface there (`EditorPlacement::FindPivotSurface`, `RestOn` with the
  mesh's bounds), with the translation sent through `entity.create`; Add to Scene and drops on the Hierarchy's empty
  space put a prefab or model under the pivot by the bounds of what it draws (`EditorActions::InstantiatePrefab`,
  `GetPlacementBounds`), and `entity.dropToGround {entities}` (End) moves entities down onto what is below them, one
  undo step. Rays hit the mesh renderers through the render scene's spatial index and the loaded meshes' triangles,
  reaching meshes through `Scene::GetAssetManager()`: code that needs what is under a point uses `SceneRaycast::Cast`,
  never a loop over the scene's entities.
- **Placing along a ray** (`EditorPlacement::Place`): one function decides where an asset lands, for `asset.place` and
  the Scene view's drop alike. A request is a ray (`MakeRayRequest`, which both build from the same floats, so the drop
  lands exactly where its ghost stood) or a point with a normal (`At`), with `MaxDistance`, `Snap`, `Rotation` and
  `Scale`. The ray's first surface wins (`Surface`); on a miss, where it meets the grid plane y = 0 within
  `c_GridFallbackDistance` (500 m, `Grid`), else on the ray at the fallback distance (`InFront`: the editor camera's
  distance to its target, 10 m through a scene's camera, at least 0.5 m), unless `RequireSurface`. Snapping rounds the
  two axes across the normal's dominant one to the step and, on ground facing up, finds the height at the snapped point
  with a ray from `c_SnapLift` above. The asset rests by its `AssetBounds` measurement turned and scaled as placed
  (`RestOn`); in front of the camera its box straddles the point. `MakeViewRay` casts through a view's camera
  camera-relative, so it stays exact far from the origin. A rotated template rests by its axis-aligned box, so it may
  float by the box's slack (`entity.dropToGround` settles it).
- **The drop and its ghost** (`Editor/PlacementPreview`, owned by `EditorViewport`): while an asset is dragged over the
  Scene view's image, the panel feeds the preview the pointer's ray through the view's own camera (Game camera
  included) and the snap (the toolbar's Snap, inverted by Ctrl), and the Scene view's renderer, only there, draws its
  ghost as `DebugDraw` lines over the finished image (`ViewportRenderer::Render`'s `placement`; captures never get it):
  for a prefab, model or mesh on a surface its box tested, the box's hidden edges faint on top and a ring where it
  touches; for a guess (`Grid`, `InFront`) only a box on top in the quieter color (`ViewportToolSettings::Placement`, from
  the theme); a marker while its size loads; for a material, the target mesh's box and a tint first in `EntityTints`.
  A label at the pointer says what a drop would do, or why it cannot ("Cannot place a Texture here", "Drop a material
  onto a mesh"): unsupported drops log nothing. Hovering writes nothing (no entity, undo step, selection or version) and
  casts only when its key changed: the pointer's ray, the render scene's updates, the asset manager's content version.
  The release runs `asset.place` with `MakeDropParameters` through the command runner (`EditorActions::PlaceAsset`,
  selecting the root once placed; it waits while the asset loads instead of blocking the frame), a material
  `component.set` on its target. Escape cancels any drag of the editor's payloads (`UI::CancelDragDropOnEscape`, before
  the panels). `AssetBounds` keeps pending results and measures again only once the asset or something it waits for
  was published (or after a second), so a drag over a streaming scene does not instantiate its template every frame. It
  answers a pending result before working out the content stamp, which allocates, so `asset.place`'s poll allocates
  nothing.

### Shaping

Resizing from one side, the Inspector's Dimensions and the 3D cursor (the person's view: `Docs/Manual/Shaping.md`;
suites `Editor.Shaping` and `Editor.UI.Shaping`, shard EditorShaping).

- **The core** (`Editor/BoxResize`): `BoxResize::GetLocalBounds` is what an entity draws in its own space, its mesh's
  bounds through `Scene::GetAssetManager()` (recorded bounds while it loads; still unknown: pending) else its box, sphere
  and capsule colliders. `Layout::Measure` reads a selection once: one entity (space local) or each entity
  (`Individually`) gets a box of its own in its local space, several one box in the frame they share (all turned alike)
  or the world's; `Compute` writes `World' = World * T(p) * S(axis, f) * T(-p)` with `p` on the face that stays. For an
  own box that is closed form on the local transform (only the axis's scale and the translation change, exact under any
  parents); in a group box members whose own axis lies along the box's (`IsAligned`: orthogonal columns, one within
  `c_AlignedCosine`) scale along it and the others only move (their center stretched), so nothing shears. Children kept in
  place (`Children::Keep`, the default) get `inverse(newParentWorld) * oldWorld` fitted to a transform without shear
  (`Fit`: the rotation kept exactly when the result has no off-diagonal part, which holds for children aligned with or
  turned about the resized axis; else the nearest TRS, the position exact); `Follow` leaves their local transforms (and
  drops listed entities below another listed one). Sizes stay from `c_MinSize` (1 mm) to `c_MaxSize` (1000 km); a size
  within `c_SameSizeTolerance` of the box's is the box's, so back at the start every transform is written exactly as it
  was. `Measure` says through `outPending` when a mesh still loading was why it failed (callers measure again later), and
  `GetFaceCenter`/`GetCorners` take a `BoxChange` to give the box as a resize would leave it, without measuring again.
  `GetDraggedSize` turns a face's distance along its outward axis into a size: onto a surface point, onto the grid's
  absolute positions along the world axis the face looks along, or in whole steps for faces off the world's axes.
- **Drags** (`BoxResizeDrag`): the Resize tool's `TransformDrag`: the layout measured at `Begin` (bounds read once), every
  `Update` a `SceneEditTransaction` with the drag's merge key (one undo step; none when it ends at the start), `Cancel`
  back to the start, refused while a scene opens or after the active scene changed. An `Update` to the size the box has
  writes nothing, so a drag held still changes no version and nothing measured from the scene is measured again.
- **`entity.resize`** (`Commands/ResizeCommands.cpp`, Edit, MCP `scene`): `{entities, axis, side: min|max|both, size |
  delta, space: local|world, children: keep|follow, individually}`; measures and computes before it writes, so invalid
  input (a `size` outside 1 mm to 1000 km among it) and entities with nothing to measure fail without a change; a
  `delta` whose result falls outside that range fails too. Result: `{space, boxes: [{entities, before, after}],
  resized, moved, keptChildren}`. The feature commands script resizes and moves a beam through it.
- **The Resize tool** (`Panels/ViewportResizeTool`, after the gizmo in `CreateViewportTools`) is the transform tool
  setting `GizmoOperation::Resize` (saved with the tool settings; the toolbar's Resize button, the tool menu,
  `viewport.setSettings {"gizmo": "Resize"}`), on in every view while it is chosen; the gizmo draws nothing then and
  `TransformDrag` refuses it. `viewport.resizeTool` (T) chooses it, and pressed again gives back the operation it replaced
  (`ViewportToolSettings::ResizeReturn`, not saved); any other operation chosen turns it off. Its
  keys, and the cursor tool's, wait while `viewport.fly`'s button is held (Shift and the fly keys move the camera). Its
  layout is cached by the scene, the selection version, the undo stack's version, the asset manager's content version
  and the transforms version (while playing, a moved transform is measured at most every 0.1 s), measured again every
  `c_RemeasureSeconds` while a mesh it needs is pending; `GetMeasureCount` counts the measures. During a drag nothing
  is measured: the handles and edges are the drag's layout with a `BoxChange`. Handles lie on the faces' axes,
  `c_HandleOffset` font sizes outside the faces on the screen (the point of the axis under that screen point, at most a
  quarter of the face's distance from the camera), with a stem to the face, sized from the font (`c_FrontRadius`,
  `c_BackRadius`); faces whose normal is within `c_DisabledDegrees` (10) of the view ray are faded and inert, faces turned
  away by more than about 15 degrees past square to the view (`c_SideOnCosine`) are drawn first and smaller, and not at
  all under a front handle (`Covered`). A left press on a handle (read as ImGuizmo reads its handles' presses; not Alt's
  orbit) claims the mouse and begins a `BoxResizeDrag`; each frame the face goes to the point of its axis line nearest
  the mouse's ray, less where the press took the axis (unchanged while the ray runs along the axis or the point is
  behind the camera, at most `c_MaxSize`), snapped by `viewport.snapSurface` (Shift: `SceneRaycast::Cast` leaving out the
  resized entities and the children kept in place) or the toolbar's Snap inverted by `viewport.snapInvert`. A release
  that never moved past the drag threshold, with nothing typed, makes it modal (`IsModal`): the face follows the mouse
  with no button held until `viewport.confirmOperation` (Enter, keypad Enter, a left press) or
  `viewport.cancelOperation`. Characters typed meanwhile (`io.InputQueueCharacters`: digits, `.`,
  `,`, `+`, `-`; parsed with a classic-locale stream, as Apple Clang's libc++ has no floating-point `from_chars`) give the
  size (a sign: a change), `transform.erase` erases, `viewport.confirmOperation` or a drag's release ends it. The
  read-out is `GetReadout` ("| grid" or "| surface" after it while the face snaps); without a drag the image's bottom
  left shows `c_Hint`, or why nothing can be resized.
- **Dimensions** (`UI/TransformDimensions`): two rows the Inspector draws under the Transform's properties, in a
  property table of their own (`InspectorPanel::GetDimensions`): the sizes of `Layout::Measure` with `Individually`
  (mixed where they differ by more than 1e-5 relative), and per axis an anchor chip (the face that stays, cycling
  center, min, max; its text "-X", "X", "+X" and Lucide's alignment icons along the axis). An edit runs `entity.resize
  {individually: true}` when it finishes, as the UI's command; the cache is keyed like the tool's, with the same pending
  retry and play throttle.
- **The 3D cursor** (`Editor/SceneCursor`; `EditorContext::GetSceneCursor` is `EditorViewport::GetCursor`, the edited
  scene's): a position, a rotation and whether it is shown, with `ToJson`/`FromJson`. Each scene keeps its own:
  `EditorViewport::StoreSceneCamera` keeps a shown one (a hidden one is the default and is dropped),
  `RestoreSceneCursor` (in `ResetScene`) takes the opened scene's or the default, `PruneSceneCameras` forgets those of
  deleted scenes, `ResetState` all, and `EditorViewport.json` saves them as `"Cursors"` (`{"<scene>": cursor}`; a file
  without them loads, a bad one fails the load). It can be the pivot (`TransformPivot::Cursor`), and the Create menus
  (Shift+A, the view's menu, the Hierarchy's) rest what they add on it while it shows (its up axis the surface's
  normal). `viewport.setCursor {position, rotation}` or `{at: selection | active | origin}` (Session) and
  `viewport.getCursor` (Query, session results) are its commands; `entity.moveTo {entities, position, keepOffsets}`
  (Edit) moves entities' origins to a point, one undo step: it adds the offset, taken into the parent's space, to the
  local translation (rotations and scales stay exact) and fails without a change when an entity's parent is singular.
  `Panels/ViewportCursorTool` places it on `viewport.placeCursor` (Shift and a right click whose release finds the
  view's camera as the press left it: the press's position, the surface hit, else the ground plane y = 0, else the
  cursor's depth in the view, else `c_FallbackDistance`; a right drag, or a flight with the keys, still flies), opens
  its menu on `viewport.cursorMenu` (Shift+S, showing a hidden cursor through `viewport.setCursor`: probes
  `Viewport.CursorMenu.*`) and draws it as a ring of `AxisX` and `Text` arcs with a crosshair over a `Chrome` outline,
  sized from the font.

### Viewport panel

- **Scene and Game views:** the Scene view (`Panels/ViewportPanel`, panel id `Viewport`, titled "Scene"; `editor.showPanel`
  takes `Scene` too) is the editor camera's view, also while the game plays (it then edits the running copy); the Game
  view (`Panels/GameViewPanel`, id `Game`, a tab beside it) is the primary camera as the game shows it, with its HUD and
  without overlays, picking or gizmos, rendered by `EditorViewport::GetGameRenderer` (its targets freed while it is
  hidden). Its resolution menu (`ViewportToolSettings::GameView`: free, 16:9, 16:10, 4:3, 21:9, 1920 x 1080, 1280 x 720,
  custom, the game's request; `viewport.setSettings {gameView: {mode, width, height}}`) letterboxes aspect ratios in the
  panel and renders fixed sizes at their pixels, scaled to fit; `viewport.capture {camera: "scene"}` takes that size.
  Play from the UI brings the Game view's tab forward (and the keyboard: the game gets its input), Stop the Scene view's
  back. Without a primary camera the Game view says so as an exported game does. Both share
  `Panels/ViewportToolbar` (the toolbar strip, the play state's border, text boxes, the stats overlay).
- **Scene view** (`Panels/ViewportPanel`): renders into a texture of the panel's pixel size and takes input only
  while hovered or focused: Alt + left drag orbits, middle drag pans, the wheel dollies, right drag flies (WASD, Q/E
  down/up, Shift faster, wheel = speed), F frames the selection, Home everything, W/E/R/Q pick the gizmo (as do the main
  toolbar's tool buttons, `UI/TransformToolbar`, next to the gizmo space, the pivot (its button cycles, its chevron
  opens the choices) and the snap toggle; the toolbar, Shift+Tab and the tool and pivot menus change them through
  `viewport.setSettings` with the UI origin (`DrawTransformToolbar` returns the parameters),
  `ViewportToolSettings::Snap`; holding Ctrl inverts snapping; the snap popup holds the steps and Blender's Snap To,
  `SnapTo`: `Increment` moves by multiples of the step, `Grid` puts the moved position on multiples of it along the axes it
  moves along, `TransformEdit::SnapOffsetToGrid`, which `TransformDrag::SetGridStep` and `ModalTransformSteps::Grid`
  apply, rotation and scale always snapping in increments; while a snapped drag runs, the gizmo writes its step under its
  amount, "Snap: Grid 0.5 m", probe `Viewport.GizmoSnap`, and the modal transform's header strip after its own). A toolbar strip above the image holds the chips, so none ever covers the image (the game's HUD, its
  canvases): the camera settings, the overlay toggles (grid, outline, gizmos, stats), the editor-view settings (preview
  lighting, game UI) and the debug view (named after the view, "Lit" without one, and lit while one colors the image; a
  click offers every view of `ViewportDebugView`) from its left, the agent chip at its right (a strip narrower than the chips
  with their labels draws the last ones as icons, labels in their tooltips, and one too narrow even for the icons puts the
  chips that pass its width on rows under the first, the toolbar growing by those rows: `UI::ChipStrip`, so every chip
  stays in reach); clicking a chip does not focus the panel; "Game camera" (F8, `ViewportSettings::PilotGameCamera`)
  looks through the scene's primary camera with the editor's overlays, leaving the editor camera where it was. The
  view's name ("Perspective", "Top · Orthographic", "Game camera"; a lock while its rotation is locked) is a text box in
  the image's top left corner (`Panels/SceneViewMenu`, probe `Viewport.Label.1`) whose click opens the view menu:
  perspective or orthographic, the six axis views, Lock rotation, Frame Selection, Frame All and Game camera, each with
  its key, so a keyboard without a numpad reaches the axes; a click on it never picks, and the stats overlay goes under
  it. The toolbar's bottom border takes the play state's color while the scene runs. A debug view shows a legend at the
  image's bottom left (`UI::Legend`: its colors with the number of entities in view per color, counts aligned in a column, and
  the placeholder boxes). The
  selection outline is the theme's accent and the debug views use its meanings (`ViewportToolSettings::SelectionColor` and
  `DebugColors`, set by the UI, not saved).
  Clicks pick without blocking (`SceneView::RequestPick` reads one pixel of the entity-ID buffer; Ctrl toggles,
  Shift adds, empty space clears), as in Blender on the release of a press that did not move past ImGui's drag
  threshold, at the press (`ViewportPanel::UpdateClickPick`): a press on a handle (known once the gizmo saw it in the
  press's frame: `ViewportGizmoTool::Draw` says whether a handle of the view's own gizmo is, from
  `ImGuizmo::IsOverNow()` around its `Manipulate`, as `IsOver()` is the last frame's) or a drag never
  changes the selection, and a press beside the handles, inside the gizmo's circle too, picks what is behind them. The
  image is no ImGui item, because ImGuizmo starts a drag only while no item is hovered or active and an item there would
  keep a handle from answering in the first frame the mouse is on it: picks and camera drags take presses at the
  window's level, only while no other item of the view's own window (a chip being pressed) is hovered or active. Items
  of other panels never block the view: a field still being edited in the Inspector ends its edit when the view is
  clicked, and that first click picks, orbits or flies, as the wheel dollies while the field stays active (ImGuizmo
  itself starts no drag in that frame, so a press on a handle then only ends the edit). The window's background never
  moves it (`BgClickFlags`), and assets are dropped on the image's rectangle (`BeginDragDropTargetCustom`). Gizmo drags
  go through `TransformDrag` (`Editor/TransformEdit.h`): selected entities without a selected ancestor
  (`TransformEdit::GetMovedEntities`) follow the gizmo, which sits at the pivot (`ViewportToolSettings::Pivot`, Blender's
  Transform Pivot Point: `Median` of their origins, the default, `BoundingBoxCenter`, `ActiveElement` (the primary
  entity's origin), `IndividualOrigins` or `Cursor` (the 3D cursor's position, read as it is: the cache does not keep
  it); the toolbar's dropdown, Blender's period key `viewport.pivotMenu`,
  `viewport.setSettings {"pivot"}`) with the primary entity's axes: a turn is T(pivot)·R·T(-pivot) for each of them (each
  around its own origin for `IndividualOrigins`), a scale multiplies their scales along their own axes and moves their
  origins away from the pivot along the gizmo's axes (not for `IndividualOrigins`). The idle pivot is cached
  (`PivotCache`: the selection version, the scene's transforms version, the setting), a drag reads it once at its start,
  and `TransformDrag::Begin` takes a point instead (a 3D cursor). Local transforms are recomputed under their parent
  (`TransformEdit::WorldToLocal`), writes emit the
  transform's update signal so physics follows, and a drag is one undo step (while playing: the running scene, no undo);
  Esc or a right click during a drag cancels it, as in Blender (`TransformDrag::Cancel`: the entities go back exactly,
  the drag's step, back at its start, is dropped; when its merging ended during the drag, because another step was
  recorded or the scene saved, the restore is a step of its own; the right click starts no fly mode). The gizmo is
  Strata's copy of ImGuizmo (`Strata/vendor/ImGuizmo/STRATA_CHANGES.md`, suite `Editor.UI.Gizmo`), drawn by the view's
  `Panels/ViewportGizmoTool` under an ImGuizmo ID of the view's own (its slot, `ImGuizmo::PushID`), so that a drag
  belongs to the view it started in; `EditorLayer` calls `ImGuizmo::BeginFrame` once a frame, before the panels.
  ImGuizmo hit-tests handles against the whole window and clips only their drawing to the view's rectangle, so a view
  whose gizmo must not take the mouse (a camera drag runs, or the mouse is over another view) draws it disabled
  (`ViewportToolContext::GizmoEnabled`). Its axes are
  `ViewportGizmoTool::c_GizmoPixels` (75) UI units long in views of every size (`GetGizmoClipSize`) and its pick distances
  grow with the UI scale (`Style::PickDistanceScale`); rings are picked where they are drawn and turn by the angle the
  mouse sweeps around the gizmo's center, as Blender's do, so rings seen edge-on still turn; each ring shows (and
  answers on) the arc in front of a plane through the center facing the camera, set back by a tenth of its radius as
  Blender clips its dials, so a ring within about 6 degrees of facing the camera shows whole; the view ring lies outside
  the axis rings (1.2 times their largest radius, in UI units in views of every height) and the ring nearest the mouse
  wins. The handle under the mouse is drawn in the theme's accent, opaque, its lines `c_GizmoHoveredLineScale` (1.5)
  times as thick (`Style::HoveredLineThicknessScale`). A gizmo behind the camera is neither drawn nor picked (ImGuizmo
  tells it by clip-space w: reversed-Z depth is positive on both sides).
- **Sub-views:** the Scene panel lays out the views its layout shows (`ViewportPanel::LayOutSubViews` over
  `EditorViewport::ComputeViewRects`, whole pixels, a gap of a seventh of the font size between them), each a `SubView`
  of its own: image rectangle (probes `Viewport.Image`, `Viewport.Image.2` to `.4`), pending click, camera drag, tools,
  pick, placement ghost, agent flash, legend and stats, everything it draws clipped to its rectangle. Splitters
  (`Viewport.Splitter.Column`, `.Row`) move `EditorViewport::SetSplit`, every view keeping at least
  `ViewportPanel::c_MinSubViewInFontSizes` (8) text heights beside its half of the gap. A press in a view makes it the
  active one (the toolbar's chips, framing and commands then act on it; an outline in the accent marks it while several
  show). The keys go to the view under the mouse, else to the active one while the panel has the focus
  (`FindKeyTarget`); a view with a camera drag or a tool operation keeps them, and its drag stays with it outside its
  rectangle. The layout chip (`Viewport.Layout`, items `Viewport.Layout.<layout>`), Ctrl+Alt+Q
  (`viewport.toggleQuadView`, Quad and back to the layout it came from) and Ctrl+Space (`viewport.maximizeView`, the
  view under the mouse alone and back) run `viewport.setLayout` with the UI origin, as View > Scene Layout does (the
  chip's items, `ViewportPanel::DrawLayoutMenuItems`, probes `Menu.View.Layout.<layout>` and
  `Menu.View.Layout.Maximize`). In a view whose rotation is locked, orbit and fly pan, and the keys that turn a view
  (`HandleKeys`' `turned` camera) turn the first shown view that is not locked, as Blender's quad view does; zoom and
  pan steps (`viewport.zoomStepIn`, `viewport.panStepLeft`... numpad + and -, Ctrl + numpad 2, 4, 6, 8) move the view
  under the mouse. A click that activates another view and a splitter's release run `viewport.setLayout` (`activeView`,
  `split`) with the UI origin, so the activity journal shows them as it shows what agents do; the layout chip shows a
  maximized layout (`Quad · maximized`) and its menu's `Viewport.Layout.Maximize` maximizes or restores. Each view's
  label (`Viewport.Label.<slot>`, its color the accent for the active view of several) opens its menu (`SceneViewMenu`),
  whose "This view shows" toggles change that view's `ViewportSettings` without activating it. The canvas mode shows
  view 1 alone and keeps the layout; in Play mode every shown view keeps rendering, each at its quality. A view's
  `ViewportToolContext::GizmoEnabled` is off while another view is hovered or has an operation or a camera drag running,
  so a handle of one view that reaches over a neighbour's edge is never grabbed from the neighbour. With the mouse over
  no view the gizmos stay enabled (a disabled ImGuizmo draws grey, so they look as in one view) except in the frame of a
  left press, the only frame ImGuizmo starts a drag in: a press on the toolbar or a splitter grabs no handle that
  reaches under it. A hidden view resets only tools that drew since their last reset (`SubView::ToolsDrawn`): a tool
  that never drew knows no view.
- **Viewport tools:** what works on the scene in a Scene view through the mouse and keys is a `ViewportTool`
  (`Panels/ViewportTool.h`), the transform gizmo (`Panels/ViewportGizmoTool`) the first. Each view makes its own list from
  the registration list of `Panels/ViewportTools.cpp` (`CreateViewportTools`, a line per tool; the order: modal
  operations, the gizmo, the 3D cursor, resize handles (drawn over the cursor), menus), so a tool's state is its view's.
  Every frame the view calls each tool's `HandleInput` before its shortcuts, camera navigation and picking, in that
  order: a tool claims the mouse or the keys it takes (`ViewportToolInput`), and claimed input is no shortcut of the
  view (its gizmo, framing and selection keys; the editor's global ones, such as undo, save and play, stay), camera
  drag, pick or gizmo press, and claimed for the tools after it (`ViewportToolContext::MouseClaimed`, `KeysClaimed`).
  After the image is drawn the view calls each tool's `Draw` through its final camera; one returning true has a handle
  under the mouse, so a press there is no pick. While a tool `IsActive` (an operation runs) the view draws at full rate
  and starts no shortcut, camera drag or pick, and every other tool sees the mouse and keys claimed and the gizmo
  disabled for the whole operation (`Editor.UI.Gizmo`); `Reset` ends what a tool holds when the view is hidden.
  `ViewportToolContext` carries the editor, the view's slot (1 to 4), the image's rectangle (draw clipped to it), the
  camera (`GetRay` for a point of the screen), whether the view is hovered, whether it takes the keys (`TakesKeys`: the
  view under the mouse, else the active one while the panel has the keyboard focus; one view at a time, so a key never
  acts in two), `GizmoEnabled` and the draw list. Tools change the scene only through commands, a `TransformDrag` or a
  `BoxResizeDrag` ([Shaping](#shaping)).
- **Game input:** `Input` is enabled only while the Game view is focused in play mode (`GameViewPanel::UpdateGameInput`);
  in every play frame it shows, focused or not, the view sets the game's screen (`Input::SetViewport(origin, size,
  renderResolution)`: `Input::GetViewportSize` is then the rendered resolution, which mouse positions, the game's window
  size and UI hit tests use); Shift+F1 leaves it and frees a cursor the game locked; while
  the game holds a locked cursor the editor's UI ignores the mouse, and the view says so for a few seconds after each time
  the game took it (`c_MouseHint`).

### View commands

- **Rays and placing** (`Commands/PlacementCommands.cpp`): `scene.raycast {origin, direction | viewport {x, y, width?,
  height?}, maxDistance?, ignore?}` (Query) answers what the ray, or a pixel of the Scene view's image through its camera
  (`ResolveSceneView`: the editor camera, the scene's primary camera with Game camera; 1280 x 720 while the view has no
  size), hits among the mesh renderers: `{hit, entity, name, point, normal, distance, onTriangle, ray}` or `{hit: false,
  ray}`, the ray what `asset.place {ray}` takes. `asset.place {asset, ray | viewport | point (+ normal), parent?,
  rotation?, scale?, snap?, maxDistance?, fallbackDistance?, requireSurface?}` places a prefab, model or mesh (an entity
  with a Mesh Renderer named after it) by `EditorPlacement::Place`, in one undo step named "Place 'Crate'"; a template's
  roots move rigidly with the first. It answers `{id, entities, placedOn, hitEntity, point, normal, translation, bounds,
  snapped}`.
- **World queries:** `entity.get {world: true}` adds the entity's world transform decomposed (`world: {position, rotation:
  {euler, quaternion}, scale}`) and `bounds: {min, max, size, center, pending}` of it with its descendants
  (`SceneBounds::GetEntityBounds`, skinned meshes in their pose; `pending` when a placeholder box stood in for a loading
  mesh); `entity.find {box: {min, max}, limit}` keeps the entities whose own bounds (`SceneBounds::GetOwnBounds`: what
  they render, else their physical shape, else their origin) intersect the box, in hierarchy order; `asset.info` adds the
  bounds of meshes, models and prefabs around their origin (`Editor/AssetBounds`: a template instantiated into a scene of
  its own with rest poses, cached per content stamp), deferring (at most 300 frames, then `boundsPending`) while what they
  draw loads; `bounds: false` answers at once.
- **View commands** change no scene data and record no undo: `camera.get`, `camera.set {position, target, yaw, pitch,
  distance, fov, near, far, flySpeed, projection, axis, locked}` (position + target looks from one at the other; `axis`
  looks along a world axis and conflicts with yaw, pitch and position + target, turning the view orthographic unless
  `projection` is given; `camera.get` adds `projection`, `orthographicHeight`, `axis` and `locked`) and `camera.focus
  {entities?}` (frames them, or the whole scene). `viewport.getLayout` and `viewport.setLayout {layout?, maximized?, activeView?,
  split?}` (Session) read and change the Scene view's layout of views; `setLayout` checks everything before it changes
  anything (a view to maximize or activate must show) and answers like `getLayout`. `camera.get`, `camera.set`,
  `camera.focus`, `viewport.getSettings`, `viewport.setSettings`, `viewport.capture`, `scene.raycast` and `asset.place`
  take `view` (1 to 4, default the active view: `ReadViewParameter` in `Editor/Commands/ViewLayoutCommands`) and their
  answers name the view they used (`view`; `sceneView` for captures, whose `view` describes the camera; `null` where no
  view was used: a ray, a point, the scene's camera); a `view` without a pixel or with camera `"scene"` is refused.
  `viewport.setSettings` matches enum values without regard to case against its schema (`MatchEnumCase`).
  `viewport.capture {width?, height?, camera?: "editor" | "scene", position?, target?,
  fov?, overlays?, debugView?: "none" | "streaming" | "lod" | "mip" | "motion" | "shadows" | "lighting" | "ao" | "indirect" |
  "luminance" | "albedo" | "voxels" | "gi" | "open" | "probes" (global illumination's voxels, its bounce light on white
  surfaces, the share of the sky surfaces see and its probes, with `debugView.globalIllumination` and a wait for the
  voxels to settle: [Global illumination](#global-illumination)) | "specular" | "diffuse" | "clusters" | "culled" |
  "wireframe" (boxes of what culling left out, the edges of what was drawn: "Rendering"), quality?: "project" | "low" | "medium" |
  "high" | "ultra", waitForAssets?, path?, overwrite?}` renders on the
  next frame (again on the following frames, up to `c_MaxCaptureTextFrames`, while glyphs of the scene's text are still
  being rasterized, so text is never half drawn, up to `c_MaxCaptureExposureFrames` until its pre-exposure settled (the
  first frame starts it again from 1 with `ResetExposureAdaptation`, the later ones only jump the adaptation:
  `PreExposureSettled`, "Light units and exposure"; the sun's stable cascades need no frame of their own: "Sun shadows"),
  for a scene drawn with temporal anti-aliasing until its history holds
  `c_TemporalSettleFrames` frames of the complete view, up to `c_MaxCaptureTemporalFrames`, and with `waitForAssets`
  (default true) up to `c_MaxCaptureAssetFrames` while assets of the view are loading, so the first capture after
  opening or playing a scene shows its materials, and up
  to `c_MaxCaptureMipFrames` while textures it draws are coarser than its view wants them, as a texture counts as loaded
  with its mip tail, and up to `c_MaxCapturePoseFrames` while animators it draws show a pose older than their time; the
  capture renderer draws every shadow view of every shadowed point and spot light and converts every loaded reflection
  probe capture in its first frame, without `SpreadLightingUpdates`, so `c_MaxCaptureLightingFrames`,
  `localShadowViewsPending` and `reflectionProbesPending` stay unused there unless a capture still loads, which counts in
  `pendingAssets` too and is waited for only with `waitForAssets`), reads
  the image back without stalling, encodes it on a job thread and returns `{"Image": {"MimeType": "image/png", "Data":
  <base64>}, "width", "height", "camera", "view": {"position", "forward", "fov"}, "waitedFrames", "temporalFrames", "overlays",
  "pendingAssets", "texturesBelowWanted", "stalePoses", "pendingTextGlyphs", "localShadowViewsPending",
  "reflectionProbesPending", "preExposureSettled",
  "previewLighting",
  "screenSpaceTexts", "hiddenScreenSpaceTexts", "ui": {"canvases",
  "hiddenCanvases", "elements", "drawCalls", "pendingGlyphs"}, "debugView":
  {"view", "tintedEntities", "pendingEntities", "failedEntities", "placeholderBoxes", "entitiesPerLOD",
  "entitiesPerMipShortfall", "shadows"?, "lighting"?, "lightingPending"?}, "renderStats", "screenSpaceReflectionsPending",
  "notice"?, "path"?, "incomplete", "complete"}` (every wait is bounded in frames and the command succeeds when a bound runs
  out, so `incomplete` lists, as JSON pointers into the result, the fields that say what the picture lacks:
  `ListIncompleteCapture`'s `/pendingAssets`, `/texturesBelowWanted`, `/stalePoses`, `/pendingTextGlyphs`,
  `/ui/pendingGlyphs`, `/localShadowViewsPending`, `/reflectionProbesPending`, `/renderStats/deferredInstanceBytes`,
  `/preExposureSettled`, `/globalIlluminationSettled`, `/previewLighting` (lit by the editor's preview, not the scene),
  `/temporalFrames` (under TAA, fewer than 8), `/screenSpaceReflectionsPending`, `/debugView/shadows/complete`,
  `/debugView/lightingPending` and `/notice` (another camera than the one asked for), and `complete` is true when it is
  empty; the mip view counts entities
  with textures by the mip levels their worst texture lacks: none, 1, 2, 3 or more or still loading; the motion view colors
  pixels by their motion since the capture renderer's previous frame, so it renders a second frame, and a still scene shows
  none; the shadows view colors every receiver by screen pixels per shadow texel and adds `shadows: {complete, shadowMapSize,
  surfaceShare, skyShare, uncoveredShare, medianPixelsPerTexel, p10PixelsPerTexel, p90PixelsPerTexel, aboveFourShare,
  cascades: [{index, near, far, texelSize, screenShare, medianPixelsPerTexel, p10PixelsPerTexel, p90PixelsPerTexel,
  aboveFourShare}], note?}`: shares of the image's pixels, ratios over the covered receivers (the metric: "Sun shadows"),
  read back from the captured frame, which the capture waits for as for its GPU times, `complete` false when they did not
  come within `c_MaxCaptureGPUStatsPolls`; the lighting views ("Lighting" under Rendering) add `lighting: {view,
  surfaceShare, surfaceEv100: {p05, p50, p95}, backgroundEv100, value: {median, p05}, belowRangeShare, aboveRangeShare,
  sunIlluminance, skyIlluminance, sunToSkyRatio}`, null where the view measures nothing (NaN), measured on the captured
  frame itself: the capture renderer keeps its targets, whose readbacks bring the statistics back with the image, until
  they arrived (`lighting` null and `lightingPending` true if they did not within the same polls); it defaults to the
  viewport's size, camera, overlays and debug view and fails without a GPU. `position`, `target` and `fov` render through a camera of the capture's own (a copy
  of the editor camera with those changes; `camera.get` is unchanged, the result's camera is `"custom"`), so agents look
  around without moving the person's view. **Renderer switches** (`viewport.capture {renderer: {...}}`,
  `CaptureRendererSwitches` in `ViewportRenderer.h`) turn techniques on or off for one picture, to show what they do:
  `SceneRendererSpecification`'s `FadeLevelsOfDetail`, `GPUDriven` (false: the CPU path), `BatchAcrossMaterials`,
  `TextureStreaming`, `SpecularAntiAliasing`, `VisibilityFeedback`, `OcclusionCulling`, `DitherOutput`, and the capture-only
  fields `SpecularEnergyCompensation`, `HorizonFade`, `SpatialReflectionResolve` (false: the forward pass reads each pixel's
  traced reflection, copied over the resolved target), `GlobalIlluminationBounceGain` (`GlobalIlluminationSettings::
  BounceGain`, 0 is one bounce) and `FXAASubpixel` (0.25 or 0.75: `PostProcess/FXAAWideSubpixel.frag`, a variant, so the
  default's shader is unchanged). A capture with any renders through a renderer of its own
  (`EditorViewport::GetSwitchedCaptureRenderer`: the capture renderer's specification with the switches over it, kept for
  the next capture with the same switches, its targets released after each picture; the capture holds it until it
  finished), so no view, other capture or game frame changes (`GPU.Editor.Viewport` checks the Scene view's frames and a
  capture without switches against those before, to the bit; the switches' waits are a capture's like any other's: a
  texture made resident whole without `TextureStreaming` stays resident as a capture's levels do). The result's `renderer`
  echoes the switches set; live captures refuse them. A capture's exposure is metered from its own frames, so under
  automatic exposure a switch that changes how much light there is (energy compensation, the bounces) re-exposes the whole
  picture: pairs that show what a technique does are taken with a fixed exposure (`PostProcess` `AutoExposure` off), and
  `renderStats.exposure` says what automatic exposure metered. **Live captures** (`viewport.capture {live: true, camera,
  atFixedStep?, frames?, path?}`) render nothing: they read back what the Scene view (`"editor"`) or the Game view (`"scene"`) presented, its
  temporal history as it is, to see motion as it plays (trails, smearing, crawling). Every command poll runs before the
  views render in its frame, so a poll reads back the frame the view rendered in the previous one before it renders
  again; `ViewportRenderer::GetRenderStamp` pairs each render with the play session and the fixed steps it showed.
  `atFixedStep` waits for the first frame rendered once `fixedSteps` reached it, `frames` (up to 16, numbered files
  `<name>-1.png`... beside `path`, which more than one frame needs) records the next ones; a live capture fails when the
  view does not render or stops (a poll without a new frame, except the first poll of a command given after the view
  rendered), when play stops or starts, or when the step already ran, and refuses the parameters of rendered captures.
  Armed after `play.start {paused: true}` and before `input.sequence` or `play.step`, every run of the same steps shows
  the same game state, whatever the mode (only the jitter phase differs). `viewport.getSettings` and
  `viewport.setSettings {grid, selectionOutline, sceneGizmos, allColliders, stats, previewLighting, gameUI, gizmo, space,
  pivot, snap, snapTo, translateSnap, rotateSnap, scaleSnap, debugView, quality}` read and change the view settings (validated as a
  whole: an invalid value changes nothing; the debug view and the quality are saved with them); `allColliders` draws the
  collider shapes of every entity instead of only the selection's; `quality` ("project", the default, or "low" to
  "ultra") is what the Scene view draws with (`ViewportSettings::Quality`; the Game view and the scene's camera draw at
  the project's, "Quality settings").

### Materials

- Materials: `material.create {path, properties}`, `material.set {material, properties, save}` and `material.get {material}`
  (its values, whether they are saved, and every material property described like `component.list` describes component
  properties); an unknown property name fails with the list of known ones, and texture maps take a texture by path or handle
  like component asset properties (a reference to nothing or to another type of asset is refused). Edits of asset documents go through
  `Editor/AssetEdit` (also the asset inspector's): a saved edit writes the file and publishes the new document as the
  loaded asset at once (`AssetManagerBase::ReplaceLoadedAsset`), recording an `AssetDocumentAction` (the document's bytes
  before and after; merged by key for drags); `save: false` only previews the values in the loaded material. Such steps
  do not change the scene (`EditorAction::ChangesScene`), so they never mark it unsaved. `UVProjection` takes `Mesh`,
  `BoxObject` or `BoxWorld` (the Inspector: Mesh, Box (Object), Box (World)); the box projections make `UVTiling` tiles
  per meter ([Box-projected texture coordinates](#box-projected-texture-coordinates)).

### Animation commands

How the engine side works is in [Animation](#animation). Every animation edit is a command of the MCP toolset
`animation` and one undo step: `animation.*` for animators, version 1 controllers, upgrades and previews, `animgraph.*`
for graphs, `clip.*` for clip setups; the graph editor and the Clip Timeline run the same commands. A character's whole
graph made through them, step by step: [A character's graph: the Third-Person
robot](#a-characters-graph-the-third-person-robot). The usual order for a new character: import its model, make a clip
setup per clip that needs events or a sync track (`clip.create`, Foot tracks with `Sync` on locomotion clips),
`animgraph.create` with the parameters and bone masks, then nodes, states and transitions, checking `compiles` in each
answer; set the graph as the Animator's `Controller`, look at it with `animation.preview {live: true}`, and play.

- **Animation commands** (`Editor/EditorAnimationCommands.cpp`): `animation.createController {path, parameters, states,
  transitions, defaultState}` and `animation.setController {controller, ...}` (the sections given replace the
  controller's; one undo step through `AssetEdit::SetControllerData`, an `AssetDocumentAction`), `animation.info {asset
  | entity}` (a model's skeleton and clips, a skeleton's joints, a clip's channels, a controller's graph; an animator's
  assets and, while playing, its state and parameters; a graph's every parameter, the nodes its latest update ran, its
  event count and its problems; for a graph with a state machine its state too), `animation.upgradeController
  {controller}` (a version 1 controller becomes a version 2 graph, `AnimationControllerUpgrade`, and its states' events
  clip setups next to it: one undo step, the answer's `clipSetups` naming them and `notes` saying what plays
  differently; graphs are
  refused) and `animation.preview {entity, state?, clip?, time?, parameters?, live?, stop?}` (`parameters`: a graph's
  values by name, an ID as its name or as `animation.info` reports it, `#` and 16 hex digits of its hash, a Vector as three
  numbers; `live`: the graph keeps playing at the editor's frame rate):
  poses of the edited scene's animators through the `EditorContext`'s `AnimationPreview` (the edited scene's
  `ISkinningPoses` while it does not play, made with every edited scene: animators no request poses show their skeleton's
  rest pose, so skinned characters stand as in play before their first animation, or with `viewport.setSettings
  {editPose: "clipStart"}` (the Scene view's camera chip) the first frame of what they play on start; attachments are drawn
  at their joints through render transforms), which change
  no scene data and are dropped with the scene; the command answers once its own request's pose shows, and the viewport
  names the previews in a chip whose click stops them (`ViewportPanel::DrawPreviewChip`), so a pose is never taken for
  scene data. The Asset tab
  draws skeletons, clips and controllers (`UI/AnimationAssetViews`: controllers as editable tables, one undo step per
  edit, whose fields never get narrower than their content needs: a narrow tab scrolls the table sideways); the
  Inspector shows a playing animator's state (a cross-fade as the state it comes from and the state it goes to,
  `AnimationSystem::GetBlendSource`) and, under a heading of their own, its parameters.
- **Animation debugger commands** (`Editor/EditorAnimationDebugCommands.cpp`; [Animation
  debugging](#animation-debugging)): `animation.setParameter {entity, parameter, value}` (Session, play only: a graph's
  parameter of any type, the type from the graph, an ID as its name or as `#` and 16 hex digits of its hash (the form
  `animation.debug` and `animation.info` report ids in), a Target as `{position}` or null; a version 1 controller's through
  `IAnimatorControl`; numbers that are not finite are refused), `animation.record {entity, action: start | stop,
  updates?}` (Session: start needs play and a graph, up to 3600 updates and 64 MiB, answering `capacity`, `bytes` and
  `allRecordingsBytes`; refused while eight recordings under way leave no room; stop also answers for a recording play
  mode ended, also of an animator that is gone) and `animation.debug {entity, update?}` (Query: without `update` the
  running animator's latest update with `currentUpdate`, with it a recorded one, negative counting from the newest, also
  of an animator the game spawned and that is gone; the parameters as the update began with `consumedTriggers`, the nodes
  that ran with their `id`, weights, times, sync times and values, state machines, pose tasks with microseconds, events
  with their status, `rootMotion`, `worldTransform`, and `recording {index, count, active}`).
- **Animation graph commands** (`Editor/EditorAnimationGraphCommands.cpp`, MCP toolset `animation`) edit version 2
  controllers: `animgraph.create {path, parameters?, boneMasks?}`, `animgraph.info {controller?, graph?, nodeTypes?,
  nodeType?}` (the document, whether it compiles and why not, one graph's nodes with their pins and links and its
  results, the registry's node types, or with `nodeType` one of them, with their pins, properties and categories) and
  one command per edit of `Editor/AnimationGraphEdit`: `addNode`, `removeNodes`, `setNodeProperties`, `connect`,
  `disconnect`, `moveNodes`, `addState`, `addTransition`, `setTransition`, `setEntryState`, `setParameters`,
  `setBoneMask`, `renameBoneMask`, `addComment`, `setComment` and `paste`. `addNode {connect: {from, pin?} | {to, pin}}`
  links the node it makes in the same edit (one undo step): from an output into the new node's input (`pin`, else its
  first input of the type; a dynamic one is added), or from the new node's output into an input or result. Agents build
  graphs without positions, so an item added without `position` goes where it overlaps nothing, a gap around it
  (`AnimationGraphEdit::EstimateNodeSize` and `EstimateStateSize` size items as the canvases draw them, a little
  generously): a node right of the node feeding it (`connect.from`), left of what it feeds (`connect.to`), left of the
  results in a graph without nodes, else below the graph's nodes; a state right of the machine's states, in the row of
  the rightmost. The first link into a graph's results moves them right of the node linked when they lie under a node
  or not right of it (the flow reads left to right). `animgraph.show {controller, graph | machine, select}` (registered
  by `EditorLayer`, a Session command) opens the Animation Graph panel at a flow graph or a state machine's states with
  items selected (the Graph Properties panel shows the first) and the view centered on the first: what agents use to
  show the person a part of a graph, and before `editor.screenshot`. Names of parameters and bone masks are references:
  a property of a node, dynamic input, list item, state or transition whose descriptor gives it the role `Parameter` or
  `BoneMask` names one (`AnimationGraphEdit::FindReferences` lists them). `setParameters {renamed: {old: new}}` and
  `renameBoneMask` rewrite every property naming the old name in the same edit (each property once, so names may swap),
  and removing a parameter or mask that properties name is refused unless `clearUses` asks to clear them, which is
  refused in turn, changing nothing, when one of them must name something (`AllowEmpty` off); the answer counts the
  properties changed (`changedUses`). An edit works on the document's JSON form and is kept only when
  `AnimationGraphData::FromJson` accepts the result, so the commands refuse what the document refuses, with its reason,
  and change nothing; the type names of their schemas come from the node registry. Each edit writes the document through
  `AssetEdit::SetControllerGraph` (one `AssetDocumentAction`; an edit that changes nothing records nothing) and answers
  whether the graph compiles now. Graphs are named by their owner: none for the root graph, else the id of the state or
  transition that owns one (ids are unique in the whole document); results are linked as `to: "$Result"`. The rules
  follow Esoterica's graphs (`NodeGraph_FlowGraph.cpp`, `NodeGraph_StateMachineGraph.cpp`): no link from a node to
  itself, equal types, no cycles; a link into an input replaces the input's link and a pose or layer output moves to the
  new input; no transition from a state to itself and one per pair of states (or per target from any state). Removing a
  state takes its transitions and graph, and a machine whose entry state goes enters its first remaining state. `paste`
  gives every id it defines a new one and keeps only the links among the pasted nodes (`AnimationGraphEdit::Copy` makes
  the fragment).
- **The graph editor** (`Panels/AnimationGraphPanel`, the panel `AnimationGraph` (`AnimationGraphPanels::c_Graph`),
  closed until opened and then docked beside the views; a double click on a graph controller in the Content Browser and
  the Asset tab's Edit Graph open it, and the Content Browser's New > Animation Graph makes one with `animgraph.create`)
  shows the graph controller the Asset tab inspects on `UI/AnimationGraphCanvas`, a port of Esoterica's
  `NodeGraph_View`: a grid drawn with `ImDrawList` that pans (right or middle drag) and zooms around the mouse (the
  wheel, 0.2 to 2), nodes laid out from their registry descriptors (title; typed input pins on the left, the output on
  the right; the graph's results as a node of their own), bezier links in their type's color. A left click selects (Ctrl
  or Shift toggles), a drag on empty canvas selects by a box, a drag of a node moves the selection, a drag from a pin
  draws a link that turns green over a pin `AnimationGraphEdit::CheckLink` allows and red elsewhere (let go on empty
  canvas, it opens the node types that have a pin of its type, `AnimationGraphEdit::FindCompatibleInput` for a dragged
  output, as Esoterica's `NodeGraph_View` does: the type picked is added at the drop point, its pin there, and linked in
  the same `addNode {connect}`), Alt and a click breaks the link into a pin or under the mouse, F frames the graph (as
  the Frame all button at the breadcrumb bar's right end does, also in the state machine view: a graph or machine shown
  the first time is fitted the same way, `AnimationGraphCanvas::FitBox`, centered and zoomed out to at most
  `c_FitMinZoom`, never in past 1), Delete removes the selection and a right click opens the node types by category
  (categories are paths, a menu per level, with a search field, Paste and Add comment, around the selection when there
  is one) or, on a node, its menu (inputs of dynamic pins, Delete), kept by the node's id so that a layout rebuilt while
  it is open cannot point it at another node, and closed when the node goes. A node without inputs (a parameter's value)
  shows the parameter it reads in its row, shortened to the node's width (`FindNodeDetail`). Comments (Esoterica's
  comment nodes) are translucent boxes behind the nodes, their text's first line as a title: the title bar selects and
  drags them, a drag of a comment moves the nodes wholly inside it in the same `moveNodes`, a box selects them only when
  it holds them whole, and they copy and delete with the nodes; the Properties panel edits their text and size
  (`setComment`). The canvas never changes the document: it asks for edits, at most one per frame, which the panel runs
  as the person's animgraph commands; a drag moves the nodes on the canvas only and asks for one `moveNodes` when it
  ends, so it is one undo step. Its layout is cached per document version (the panel counts a new loaded controller as
  one), graph and font size, and a frame draws only the nodes and links in view; the mouse is tested against the links
  whose curve's box it is near only. `AnimationGraphPanel::SetGraph` shows a state's or transition's graph;
  `AnimationGraphCanvas::GetSelection`, the screen positions of nodes and pins and the drawn counts are the seams for
  the views around it and for tests (`Editor.UI.AnimationGraph` drives it with real input; the edits' rules are tested
  in `Editor.AnimationGraphEdit` with the test node registry, the commands in `Editor.AnimationGraph`). Ctrl+C copies
  the selection to the clipboard as a fragment (`AnimationGraphEdit::Copy`), Ctrl+V and the canvas menu's Paste paste
  one at the mouse with `paste`, selecting what it made.
- **Where the graph editor looks** is `UI/AnimationGraphEditor`'s `AnimationGraphEditorState`, one per editor
  (`EditorLayer` makes it and gives it to every graph panel and the Scene view): the controller, the location (a flow
  graph by its owner's id, or a state machine by its node's id: `Editor/AnimationGraphNavigation`), the selection of the
  shown graph, the preview values and the bone mask shown. `AnimationGraphView` draws the breadcrumbs (Esoterica's
  navigation bar: the root graph, then machines, states and transitions by name, each a link back) over the flow canvas
  or, for a machine, `UI/AnimationStateMachineCanvas` (the state machine half of `NodeGraph_View`): states as boxes (the
  entry state with a strip of the accent), an "Any state" box above them, transitions as arrows between box borders,
  offset so that both directions show. A drag moves states (one `moveNodes`), Alt and a drag from a state or a drag from
  the "Any state" box adds a transition `AnimationGraphEdit::CheckTransition` allows (green while it would, red
  otherwise), a double click opens a state's or transition's graph (and on the flow canvas a state machine node's
  states), and the menus add states, set the entry state, add a transition from any state and delete. A location that
  goes away (undo, another client) shows the root graph.
- **The graph editor's other panels** (closed until opened from the Graph panel's toolbar; docked around the graph as in
  Esoterica: parameters and bone masks with the Hierarchy, properties with the Inspector, validation and the debugger
  with the Console, so that no node holds more tabs than it shows) share that state and edit only through the animgraph
  commands, a drag of a value being one edit when it ends: `AnimationGraphParameters` (`setParameters`: add by type,
  rename (with `renamed`), retype, default, group, delete, which lists the properties naming the parameter first and
  clears them with `clearUses` when the person confirms; the preview values are the editor's, kept by name and type
  across edits, never written: the graph editor's preview ([Graphs in the Animation
  system](#graphs-in-the-animation-system)) reads them with `GetPreviewValues` and `GetPreviewVersion`),
  `AnimationGraphProperties` (the selected node's, state's or transition's properties from the registry's descriptors,
  greyed with their `InactiveReason`; parameters and bone masks as choices of the document's; joints (the role `Joint`)
  as a searchable `UI::NameCombo` of the skeleton the Bone Masks panel shows, or the selected animator's, which still
  takes a typed name the skeleton lacks (warning-colored), and as text fields without a skeleton; lists; dynamic inputs;
  a transition's ends; the entry state; names and texts through `UI::CommitTextField`), `AnimationGraphValidation`
  (`Editor/AnimationGraphValidation`: unlinked required results and inputs and the compile problem as errors, nodes that
  feed nothing, states no transition enters and parameters no node reads as warnings, at most `c_MaxIssues`; a click
  shows the item in its graph) and `AnimationBoneMasks` (Esoterica's bone mask editor from `ResourceEditor_Skeleton`;
  masks are added, renamed with `renameBoneMask` and deleted, asking first as parameters do: the joints of the chosen
  skeleton, or the selected animator's, as a tree with a weight or Feather per joint, colored by the weight they end
  with after `AnimationGraphBinding::FeatherWeights`; the Scene view colors the selected animator's posed joints the
  same while the panel shows a mask, its skeleton's rest pose while nothing poses it (edit mode without a preview), and
  a line under the mask says which in one short line, its details in a tooltip, or to select an animator; with no
  skeleton chosen the Skeleton field names the selected animator's, which the joints come from, dimmed
  (`PropertyWidgetOptions::NoneLabel`, whose tooltip says it stands in); compact Weight, Feather (an icon) and reset
  columns and an indent of at most a tenth leave the names room in a panel docked beside the Hierarchy). Views cache
  what they build per document version (breadcrumbs, issues, joint rows, weights) and draw long
  lists through `ImGuiListClipper`; `Perf.EditorPanels.AnimationGraph500NodesP95` measures a 500-node graph drawn from
  the cached layout (at zoom 1 on its middle: `AnimationGraphCanvas::SetView`), and `AnimationGraph500NodesHoveredP95`
  the same with the mouse moving over it. Views hold the skeleton they built rows for weakly (never by its address,
  which a new skeleton may take).
- **Debug mode** (Esoterica's graph debugger): while the game plays, the animator selected (or the last one selected) that
  plays the shown controller is debugged (`AnimationDebugger::SetTarget`, every frame from the graph panels) and
  `AnimationGraphEditorState::GetDebugView` holds the update shown: the live one, a recorded one under review
  (`SetReviewIndex`), or after play the newest recorded. The flow canvas lights the nodes that ran (others dimmed), labels
  links with their weight or value and draws a time bar under pose nodes; the state machine canvas lights the active state
  (its weight above, its time through the loop below), outlines states blending out and shows transitions under way with
  their progress. Probes `AnimationGraph.Debug.Node.<id>`, `.State.<id>` and `.Transition.<id>` say what they show. The
  Debugger panel (`AnimationGraphPanels::c_Debugger`, with the Console; `UI/AnimationGraphDebuggerView`) records and stops
  through `animation.record`, steps and scrubs the recording, chooses among the recordings of animators that played the
  graph (gone ones the game spawned included), shows the update's root motion, edits the live parameters through
  `animation.setParameter` (the game's current values, also while paused; drags are sent when they end; recorded ones are
  shown, not set, as the update began, consumed triggers marked), and lists the pose tasks with their times (the widest
  of its three columns; stage and time at their values' widths, a node's path shortened at its start so that its id
  stays whole, the path in a tooltip), the update's events and a log of the events that entered and exited.

- **Clip commands** (`Editor/Commands/ClipCommands.cpp`, toolset `animation`): `clip.create {path, source, loop?,
  rootMotion?, tracks?}` makes a `.stclip` of an imported clip; `clip.setEvents {clip, tracks}` replaces every track;
  `clip.setOptions {clip, source?, loop?, rootMotion?}`; `clip.addEvent {clip, track, start, duration?, id?, foot?,
  rule?, trackType?}` (a track that does not exist is made: its type from `trackType`, immediate without a duration);
  `clip.moveEvent {clip, track, event, start?, duration?, toTrack?}` (events by index in their track, by start time;
  another track of the same type and kind); `clip.removeEvent {clip, track, event}`; `clip.setSyncTrack {clip, track |
  null, fillGaps?}` (`fillGaps` stretches a duration track's events to tile the clip, Esoterica's
  `FillGapsForDurationItems`) and `clip.info {clip}` (the content, the source clip's name and duration, the sync track
  it makes in fractions, `droppedEvents`). Tracks and events take the document's form; every edit is checked against
  the source clip's duration (events may not end after it) and is one undo step through `ClipSetupEdit::SetData`; edits
  answer as `clip.info` does, `addEvent` and `moveEvent` with the event's track and new index.

### Stepping a paused game

- Paused and stepped frames draw the simulated poses exactly: pausing and stepping empty the scene's interpolated set
  ([Interpolation](#interpolation)), so what `play.step` leaves is what the viewport and its captures show.
- `play.step {steps, wait}` runs fixed steps of a paused game, one per frame, and answers once its last step ran (a
  deferred command: `{state, paused, stepsRun, frameIndex, time, fixedSteps}`), so clients read the state right after it
  without waiting frames. It counts in the game's own time base, `Scene::GetFixedStepCount` (fixed steps since the scene
  started, stepped or due on the clock; `EditorContext::GetFixedStepCount` adds the scenes a game switch replaced). A
  second `play.step` while one waits adds its steps after them and answers when its own last step ran. Resuming drops the
  steps that did not run (`Scene::SetPaused(false)`, also `OnRuntimeStop`): it hands the game to real time, and a count
  asked for while paused must not leak into a later pause; a waiting `play.step` then fails with `stepsRun`
  (`EditorContext::GetFixedStepCountAtResume`; it notices the resume by `GetResumeCount`, also when the game was paused
  again in the same frame), as it does when play mode stops (a quit or a crash too). A scene switch the
  game asks for carries pending steps over. While steps are pending the editor lifts its frame-rate cap (headless editors'
  60 frames per second, the idle rates and the active cap: `EditorLayer::UpdateSteppingFrameRate`), so 600 steps take the frames'
  work rather than ten seconds; each frame still runs exactly one step. `wait: false` answers at once with
  `pendingSteps`; `frames` is an accepted older name of `steps`. `play.start {paused: true}` pauses the game before its
  first step (`fixedSteps` 0, also after the scripts' build), so tools drive it from step 0.

### Simulated input

- `input.sequence` pauses and steps, so it draws exact poses; `input.key {seconds}` and other inputs on the clock run
  while the game interpolates ([Interpolation](#interpolation)), which changes what is drawn, never what is simulated.
- **Simulated input** (`Editor/EditorInputCommands.cpp`) lets tools play a running game (play mode only) as a person
  would: `input.key {key, action: tap|press|release, steps | seconds, wait}`, `input.mouseButton {button, action, steps |
  seconds, wait}`, `input.mouseMove {position, wait}` (pixels from the Game view's top-left corner), `input.scroll {delta,
  wait}`, `input.gamepadButton {gamepad, button, action, steps | seconds, wait}`, `input.gamepadAxis {gamepad, axis, value,
  steps | seconds, wait}` (a value holds until replaced, `null` or for its duration; clamped to the axis' range),
  `input.releaseAll {wait}` and `input.state` (also every hold with the fixed steps it covers). Keys, buttons and gamepad
  controls are named like the `Key::`/`Mouse::`/`GamepadButton::`/`GamepadAxis::` constants (`InputNames`, ignoring
  case); a gamepad simulated input used counts as connected until play stops. The commands feed the engine's virtual
  device (`Input::SimulateKey` and friends): its events apply at the next input frame, are merged with device input (one
  source pressing a key the other holds is no transition) and reach the game even while the viewport has no focus. Holds
  belong to commands (`SimulatedInput`, owned by `EditorContext`): a tap ends only its own hold, overlapping holds of a
  button keep it down until the last ends, a release ends every hold of its button, and `input.releaseAll` ends all of
  them and drops presses still queued (`Input::ReleaseAllSimulated`, `InputActions::ReleaseAllSimulated`).
- **`input.action {action, mode: tap|press|release, steps | seconds, value, wait}`** holds an input action directly,
  whatever its bindings (`SimulatedInput::HoldAction`, `InputActions::SimulateAction`): named as scripts name it
  (qualified or unambiguous, reported as the qualified name), down from the next input frame with its value (a Button's
  1, an Axis' `[x, 0]`, default `[1, 0]`; a Vector2's `[x, y]`, required, of length at most 1, as its bindings give; a
  value that does not fit the kind is refused). An action has one value, so like a gamepad axis a new hold replaces the
  one before (ending it, interrupted when it was a tap) without letting the action go; it reads as up while its map is
  disabled or a capture listens. Simulated keys reach actions through their bindings without it. `input.state` lists the
  held actions (`simulatedActions`, also in every answer's `held`), every action as the game reads it (`actions: [{action,
  map, kind, down, value}]`, in the set's order, also in Edit mode), the maps' enables (`maps`), the players' bindings
  that replace the project's (`playerBindings`, `EditorContext::GetPlayerBindings`) and whether a binding capture
  listens (`capture`).
- **Durations count fixed steps**, the game's own time base (`EditorContext::GetInputStepCount`: its fixed steps, plus
  each frame a running game updates at time scale 0 without a step, so that a pause menu's buttons can be clicked; a
  paused game's taps still wait for its next step), never frames: a tap of
  N `steps` (or `seconds` of game time, rounded up to whole steps of the scene's step, `Scene::GetFixedTimestep`: the
  project's [fixed rate](#fixed-rate) when it sets one, and before play starts the edited scene's; `frames` is an accepted
  older name of `steps`) goes down in the next input frame and is let go after the frame whose update ran its N-th step
  (`SimulatedHold::FirstStep`/`LastStep`, `SimulatedInput::Update(fixedSteps)`). It covers exactly N steps when frames
  run at most one step each (always while stepping and in `input.sequence`); in a running game a release lands at the
  end of the frame in which its last step ran, which with several steps per frame may cover up to
  `Scene::GetMaxFixedSteps() - 1` more. `EditorContext` suspends input frames (`Input::SetSuspended`) while the game is
  paused without a pending step, so input given while paused arrives in the next step `play.step` runs or after resuming,
  with its transitions. A command answers once the game has seen its input (a tap: its release; `seen: true`) or, with
  `wait: false` (the default while paused, where waiting would block a client that has to step the game), at once. Holds
  outlive the client that made them (no attempt is made to tie them to connections): the status bar lists them in a pill
  that releases them when clicked (`input.releaseAll`), and starting or stopping play drops them (`Input::ClearSimulated`).
- **`input.sequence {events, steps, observe, keepHeld, wait}`** (`Editor/InputSequence`, owned and driven by
  `EditorContext` after the game's update every frame) plays a script of input timed in fixed steps: it pauses the game
  (resumed at the end if it ran) and runs exactly one step per frame, giving each step its events (`key`, `mouseButton`,
  `gamepadButton` with `action` and a tap's `steps`; `gamepadAxis`; `mouseMove`; `scroll`; `action`: an input action with
  `mode`, a tap's `steps` and `value`, as `input.action` takes them, where `action` names the input action because no
  button names the event; `command`: any `input.*` command, run with `wait: false`), so the game ends in the same state whatever the frame rate (`Editor.Input` compares
  frames of 1, 16.7 and 50 ms bit for bit; CTests `StrataEditor.InputSequence` and `InputSequenceWindowed` walk a character
  exactly 1.5 m with a 30-step W through the real editor, headless and in a window). `observe` samples
  component properties, script fields or world transforms every few steps and at the end. Its holds are its own, released
  at its end unless `keepHeld`; a play stop or a resume fails it with `stepsRun`, and `play.step` and another sequence are
  refused while it runs. A `command` event's parameters are checked against its command's schema up front
  (`EditorCommandRegistry::CheckParameters`, with `wait: false` added only where the command declares `wait`); what only
  the command can check (a key's name, `input.click`'s hit test) fails the sequence at its step, which releases its holds
  and resumes a game that ran before it, like every failure of a sequence.
- **UI input** (`RegisterUIInputCommands`, same file): `input.click {entity, button, steps | seconds, wait}` lays the canvases out
  for the UI's input screen, hit tests the center of the element's rect like the UI system does and fails, changing
  nothing, unless the hit is the element or one of its descendants (the error and `errorData.cover` name what covers
  it); then it moves the simulated pointer there (input coordinates: pixels divided by the input-to-pixel factor) and taps
  the button for its fixed steps like `input.mouseButton` (`frames` the older name), listening to `IUIEvents` until the
  game has seen the release (`clicked`: the selectable it pressed raised a click or a value change). As a `command` event
  of `input.sequence` (with `wait: false`) the click lands in the event's step: `Editor.UICommands` flips a toggle that
  way and the feature run presses the Play Button in a sequence. `input.type {text, wait}` queues typed text
  (`Input::SimulateText`, 1 to 1,024 bytes).

### Game UI commands

- `ui.create`, `ui.layout` and `ui.hitTest` (`Editor/EditorUICommands.cpp`) build and inspect the game UI. `ui.create`
  makes a preset (`Editor/GameUIPresets`: the hierarchy of a canvas, panel, image, text, button, toggle, slider or layout
  group, with a look of its own and no texture assets) in one `SceneEditTransaction`, under a new top-level canvas when
  its parent is outside every canvas, and places it with an anchor preset (`Editor/UIRectEdit`, shared with the
  Inspector: the 16 presets, keeping a rect in place while its anchors change, margins along stretched axes).
- Their screen is the game's (`UIRectEdit::GetGameScreen`): while playing the UI's input screen, in edit mode the
  viewport's image size, headless 1920x1080; `screen` overrides it. Rects are reported in screen pixels (canvas units
  times the canvas's scale), after `GameUIScene::EnsureLayout` for that screen (code that reads boxes after changes lays
  out first).
- People make the same presets from the Hierarchy's create menu (its UI submenu runs `ui.create`; the world-space text
  preset is "3D Text"). The Inspector draws a component's extras above its generic rows through `UI/ComponentDrawers` (a
  drawer per component type; the properties it names in its `ComponentDrawResult` are left out of the generic rows): the
  `UIRect` drawer shows a notice outside a canvas or for a canvas, the anchor-preset grid (with its Pivot and Position
  toggles; `UIRectEdit::ApplyPresetWithUndo`, one undo step that keeps the rect in place), the rect in pixels at the
  game's screen and, while every selected rect stretches along an axis, rows per axis in place of Position and Size: the
  margins along a stretched axis (`SetMarginWithUndo`, a drag merging into one step), the position and width (height)
  along the other (`SetPropertyComponentsWithUndo` of that axis). In a prefab instance those rows show the overrides of
  Position and Size as the generic rows do (`ComponentDrawOverrides`: the label marked, Apply to Prefab and Revert on a
  right-click; a margin row, set through both, offers each one overridden). With Game UI shown, a click in the viewport (edit
  mode) selects the topmost UI element that draws something there (`UIRectEdit::PickElement`) before the scene's
  ID-buffer pick.
- The 2D canvas mode (`ViewportSettings::CanvasMode`, the viewport's "2D" chip, `viewport.setSettings {canvasMode}`,
  saved per project) is `Panels/CanvasModeView`, called from `ViewportPanel` in one place: the image is letterboxed
  in the area under the Scene view's toolbar to the shown canvas's reference aspect (`CanvasEdit::FindShownCanvas`, `GetCanvasAspect`) and
  rendered through the scene's camera with the game UI and no editor overlays; the view draws outlines, the selection's
  handles and pivot, and turns presses into `CanvasEdit::CanvasRectDrag`s (one merge key per drag, snapping with the
  viewport's Snap, Ctrl inverting it). The gizmo and camera controls are off meanwhile; the selection's shortcuts
  (Delete, Ctrl+D, F2...) work. The wheel zooms about the pointer, a middle drag pans, F frames the selected element and
  Home shows the whole canvas (`CanvasEdit::CanvasFraming`: zoom 0.1-32 times the fit, a quarter of the panel always
  showing canvas). Zooming never lays the canvas out again: the game's screen stays the fit (view 1's
  `SceneView::GetSize`, which `ui.layout`, the Inspector's pixels and captures read), the viewport renders only the
  visible part, through the camera cropped to it (`CanvasEdit::CropCamera`: the same picture magnified, its
  `VerticalFOV` widened to the symmetric frustum that holds the crop, which shadow cascades, LOD and mip streaming
  assume), and the screen-space UI is drawn magnified through `SceneRenderOptions::ScreenView` (`SceneScreenView`: the
  screen's size, zoom and offset in the image, honored by `TextRenderer` and the overlay passes).

### Output paths

- Files commands write for clients go through `CommandUtils::ResolveOutputPath`: relative paths are relative to the
  project directory (an error without a project), network/device paths and reserved device names are refused, and an
  existing file is replaced only with `overwrite: true`.

## Rendering

### Shaders

The engine's shaders are HLSL-syntax Slang in `Strata/shaders`, compiled at build time by a pinned slangc to SPIR-V 1.5
and embedded; Vulkan runs them, and MoltenVK on the Mac. Plain HLSL keeps the route to other platforms' shader compilers
open (the owner's reason for the language). Until wave 8 they were GLSL compiled by glslang; the conversion was
mechanical, so a lighting bug in code nobody changed may be a conversion slip (item 7).

1. **Language.** A stage file is `<registered name>.slang` (`Scene/Forward.frag.slang` for `Scene/Forward.frag`), an
   include `Include/<Name>.slang` guarded by `STRATA_<NAME>_SLANG`, and every stage file includes `Include/Common.slang`
   first. The registered name keeps its stage suffix (`.vert`, `.frag`, `.comp`), from which `ShaderLibrary` takes the
   stage; every entry point is `main`.
2. **Rules in full** (the HLSL forms that differ from GLSL silently, and what the converted tree follows):
   - `mul(M, v)` for a matrix times a vector, `mul(A, B)` for a matrix product. `mul(v, w)` of two vectors is their dot
     product and `M * N` multiplies componentwise: both compile without a word, so `mul` only with a matrix.
   - Comparisons of vectors give bool vectors: wrap them in `all()` or `any()` where one bool is meant.
   - `floatNxN(...)` takes rows and `M[row][col]` indexes them; a GLSL column is a `transpose`d row.
   - `select(condition, ifTrue, ifFalse)` is GLSL's `mix(ifFalse, ifTrue, condition)`: the order is reversed.
   - `Interlocked*` return the previous value through an out parameter.
   - Compute shaders sample with `SampleLevel` or `Load`: `Sample` asks for compute derivatives (a capability the device
     need not have).
   - Every storage image states its format with `[vk::image_format("...")]` (the build turns unstated ones into Unknown,
     which `Renderer.ShaderModules` rejects).
   - Bindless reads index with `NonUniformResourceIndex`.
   - Vertex and instance ids are `SV_VulkanVertexID` and `SV_VulkanInstanceID`: the draw list is indexed by the instance
     index including the base instance, which `SV_InstanceID` excludes.
   - `precise` where fused or reordered math would break an agreement (`Include/LODSelection.slang`: the CPU and GPU choose
     the same level of detail; `GI/FieldReduce.comp`: a dispatch repeats the one before to the bit). It covers the
     expressions assigned to the variable that carries it, not the body of a function it calls, a `dot` or a `sqrt`: declare
     it where each value is computed, write a `dot` out, and check the SPIR-V for `NoContraction` on every product, sum and
     quotient that must hold (`slangc -target spirv-asm`).
   - `static const` for constants. No generics, modules, interfaces or extensions; `__target_switch` and `spirv_asm`
     only in `Include/Common.slang`, each with an HLSL form.
   - New shaders take their stage inputs as entry-point parameters (`SV_Position`, `SV_DispatchThreadID`...). The
     converted files' `st_*` globals (`Include/Common.slang`'s last section, which each converted entry point fills
     before calling its `st_Main`) belong to the conversion until they are moved into parameters.
   - Fragment shaders take their derivatives before the first `discard` or `clip` ([Lights, shadows and HDR](#lights-shadows-and-hdr)).
3. **Bindings.** HLSL registers: `register(tN)` sampled textures and read-only buffers, `sN` samplers, `bN` constant
   buffers, `uN` storage images and read-write buffers, `spaceS` descriptor set S (the binding set's position in the
   pipeline state; set 1 is the bindless table, or Tonemap's second set). The build shifts the classes to NVRHI's Vulkan
   ranges: t + 0, s + 128, b + 256, u + 384. Push constants are `[[vk::push_constant]] ConstantBuffer<T>`, their slot
   only in C++'s `BindingLayoutItem::PushConstants`: give them a slot no constant buffer of the pipeline's other layouts
   uses. Constant buffers keep std140's layout and structured buffers std430's, as the C++ structs do.
4. **The build** (`CMake/StrataShaders.cmake`). Every entry of `strata_add_shaders` in `Strata/CMakeLists.txt` takes two
   commands: slangc writes `EmbeddedShaders/<name>.raw.spv` (validated by SPIRV-Tools, `SLANG_RUN_SPIRV_VALIDATION=1`),
   then `StrataShaderTool` (`CMake/StrataShaderTool`, a host tool of the standard library only) checks the module,
   decorates the position `Invariant` for the entries of an `INVARIANT_POSITION` source (`Scene/Mesh.vert` and its
   variants: the depth prepass's EQUAL test needs the forward pass's positions bit-identical, and Slang cannot say
   `invariant`) and writes `<name>.spv` and the `<name>.h` the registry includes. `ShaderEntries.txt` lists every entry
   (name, source, stage, defines) for CI and the tests. slangc's flags, each with its reason in the CMake file:
   `-target spirv -profile spirv_1_5` (Vulkan 1.2's highest), `-matrix-layout-column-major` (glm's bytes),
   `-fvk-{t,s,b,u}-shift` (NVRHI's ranges), `-default-image-format-unknown` (no guessed storage formats),
   `-warnings-disable 39001,41012` (binding overlaps of declarations no entry point uses together, and profile upgrades
   that are not what a module declares: `Renderer.ShaderModules` checks both properly) and `-warnings-as-errors all` with
   `STRATA_WARNINGS_AS_ERRORS`; `-fp-mode precise` for the entries a `PRECISE_MATH` list names (global illumination's
   passes, whose history must repeat to the bit: every floating-point operation is decorated `NoContraction`, so no
   driver fuses any of them, where `precise` covers only what it is written on; the configure fails on a name no entry
   registers). Not passed: `-fvk-invert-y`, `-fvk-use-dx-position-w` (NVRHI flips the viewport),
   `-fvk-use-dx-layout`, `-fvk-use-scalar-layout` (other buffer offsets), `-g` (configuration-dependent outputs),
   `-O`, `-source-embed-style` (the header must follow the patch), `-depfile`, `-emit-spirv-via-glsl`. Shader bytes are
   the same in Debug, Release and Dist. Every entry depends on its own file and every include: editing an include
   recompiles all shaders, editing `Forward.frag.slang` its twelve entries.
5. **The pin** (`CMake/StrataSlang.cmake`). Slang 2026.20's release archives for Windows x64, Linux x64 and macOS (arm64
   and x64), each with its SHA-256. The first configure downloads the host's archive (25-64 MB) under a file lock into a
   per-user cache, `%LOCALAPPDATA%\Strata\Toolchains`, `~/Library/Caches/Strata/Toolchains` or
   `$XDG_CACHE_HOME/strata/toolchains` (else `~/.cache/strata/toolchains`), in a folder `slang-<version>-<host>`, checks
   the digest, extracts only slangc, the libraries it loads and the licenses, and runs `slangc -v`; later configures and
   other build trees use the folder without the network (`-- Slang 2026.20: <path> (cached)`). A bump leaves the old
   folder for the user to delete. Offline, or on a host without a pin, `STRATA_SLANG_ROOT` (a cache variable, default
   the environment variable) names an extracted release of the pinned version. Every failure stops the configure naming
   the archive, its digest and the way out. **Bumping** is a commit of its own: the new version and its four digests,
   each archive downloaded and hashed (not taken from an API alone), the extracted file lists checked, then the Debug and
   Release GPU suites under the validation layer, a look-dev compare against the previous build (median largest
   difference 1 without anti-aliasing, the signed images inspected), `StrataShaders.TargetHLSL` and CI's two shader steps
   green.
6. **The checks.** `Architecture.Shaders` (derivatives before discards; Slang sources only; HLSL syntax: no Slang-only
   language, target switches only in `Include/Common.slang`, no GLSL left). `Renderer.ShaderModules` over the embedded
   modules: SPIR-V 1.5 with entry point `main` of the name's stage; only capabilities every accepted device enables (the
   allow-list grows only by a feature device selection requires; `StorageImageExtendedFormats` only per named entry with a
   fallback for devices without `shaderStorageImageExtendedFormats`, and a hint names the known traps: `f32tof16`'s 16-bit
   types, `Sample` in compute, storage images without a format, `SV_InstanceID`); the four `Scene/Mesh*.vert` entries
   keep their position invariant; no module binds two used variables to one slot; the six forward pixel shaders without
   `ST_FORWARD_FIELD` use none of global illumination's slots and each of their six twins reads the field (Rendering,
   "The join"); each scene vertex shader reads exactly
   the locations and types of its input layout (`Renderer/SceneVertexLayouts.h`, from which `GetScenePipeline` takes a
   pipeline's layout by its vertex shader: the validation layer only warns about an attribute no shader reads, and the
   GPU suites count errors). A new scene vertex shader gets a line there. `Renderer.ShaderTool` tests the tool.
   `GPU.Renderer` creates every module under the validation layer. `StrataShaders.TargetHLSL` compiles every entry to
   HLSL on every CI job but the Dist build (which runs only the package tests), `StrataSlang.Fetch` checks the pin,
   `StrataTools.LookDevOffline` the look-dev compare. CI's
   Linux job validates the final modules with `spirv-val` (Vulkan 1.2; slangc validated them before the patch), and the
   macOS job converts every module to Metal with MoltenVK's converter and compiles it (a lower bound of what MoltenVK does
   at run time): `c_KnownFailures` of `.github/scripts/convert_shaders_to_metal.sh` lists the entries the offline
   conversion refuses whatever compiled them (the bindless table's runtime array, which MoltenVK places in an argument
   buffer at run time): an entry leaves it once it converts, and only a new entry that reads the bindless table (the
   forward pass's `*Field.frag`, `*FieldNear.frag` and `*AreaLights.frag` variants and the prepass's `*LightSurfaces.frag`) joins it, with that reason. Their lines read `known failure:`, not errors, so that CI's annotations (the
   first few error lines of a failed job's logs) name the job's real failures.
7. **A conversion slip.** The classes the conversion met: vector comparisons used as one bool, a multiplication across two
   lines, `texture()` in compute, a matrix column written alone, GLSL's `umulExtended` and the dispatch's size (the hand
   fixes), and the one that compiled and passed every GPU test: a `mul` of two vectors, which collapsed the local shadows'
   filter to a dot product and showed only in a look-dev picture. When an image changes where no code did: capture the
   suspect build (`Tools/LookDev.py capture`), compare it with 0.7.0's set (`.worktrees/wave8-plan/lookdev/0.7.0/`, see
   [Look-dev harness](#look-dev-harness)) with `compare --signed-gain 32`, and look at the signed images: a region of one
   sign that follows geometry, a light's footprint, a shadow's edge or a material points at a converted line.
8. **Other targets.** `slangc -target hlsl` succeeds for every entry (`StrataShaders.TargetHLSL`); a D3D-style target
   would still need `SV_VulkanInstanceID` and `SV_VulkanVertexID` replaced (with the base instance passed another way),
   registers for the push constant blocks (their C++ slots), NVRHI's `registerSpace` for set 1, HLSL's constant buffer
   packing, which differs from std140, and the Forward variants' 3,600-byte `ReflectionProbeBuffer` element within DXC's
   2,048. Metal runs through MoltenVK's conversion only.

### Scene renderer and lighting

- `SceneRenderer` draws a `Scene` from a `SceneCamera` into its output texture or a given framebuffer: light clustering,
  the atmosphere's aerial perspective volume (atmosphere skies only: "Fog and atmosphere"), directional shadow cascades
  and point and spot lights' shadow views ("Local light shadows"), depth/normal/entity-ID prepass (with motion vectors
  when asked or for TAA: "Motion vectors and TAA"), the sun's screen-space shadow mask (the cascades' filter at every
  opaque pixel of the prepass, contact shadows and an edge-aware blur; the forward pass's opaque surfaces read it) and
  the reduction of the prepass depth the cascades' fit reads back ("Sun shadows"), ground-truth ambient occlusion and
  its denoiser, the reflection probes' conversions and the screen-space reflections ("Reflections": the Checkerboard
  trace, or for the Spatial modes the full-resolution trace and its resolve, which read the previous frame's color
  copy), forward PBR (opaque surfaces with an EQUAL depth test and forced early depth testing), sky, a copy of the image
  so far (for glass, and with a full-resolution one beside it for the Spatial reflections of the next frame),
  transparent surfaces: glass first, then the blended ones back to front ("Clear coat and glass"), every surface hazed
  by aerial perspective and then fogged by the scene's height fog ("Fog and atmosphere"), the temporal anti-aliasing
  resolve when the scene chooses it, then post-processing from the scene's `PostProcessComponent` ("Post-processing":
  depth of field, motion blur, exposure, bloom, lens flares, tone mapping with grading, chromatic aberration, film grain
  and the dither of the display image, then, without TAA, FXAA or the morphological anti-aliasing). A target framebuffer
  must match the viewport size and have a non-sRGB UNORM color format; `Render` returns false (and logs once) instead of
  rescaling. The output texture is created by the first frame that needs it (no target, or overlays or text to compose),
  so renderers that draw into targets without overlays (games without text) never hold one.
- `SceneRenderer.cpp` holds the frame (`RenderFrame`) and what its passes share; features live in files of their own:
  `SceneRendererPost.cpp` the post-processing from the HDR image to the display (depth of field and motion blur;
  `RenderPostHDR`: exposure, bloom and lens flares; `RenderPostDisplay`: tone mapping, then FXAA or the morphological
  anti-aliasing; their resources, targets and passes), `SceneRendererAmbientOcclusion.cpp`
  the ambient occlusion (GTAO and its denoiser, their resources and targets), `SceneRendererLightingView.cpp` the lighting
  debug views, `SceneRendererGlass.cpp`, `SceneRendererScreenShadows.cpp` the sun's screen-space shadow mask (its
  evaluation, contact shadows and blur), `SceneRendererShadowView.cpp` the shadows debug view,
  `SceneRendererGeometryViews.cpp` the wireframe and culled debug views,
  `SceneRendererScreenReflections.cpp`, `SceneRendererReflectionProbes.cpp`, `SceneRendererAtmosphere.cpp`,
  `SceneRendererLocalShadows.cpp`, `SceneRendererExtraction.cpp` and `SceneRendererGPUDriven.cpp`. Their members stay
  declared in `SceneRenderer.h`, grouped under a comment naming their file. A feature's new pass goes into its file
  and is called from `RenderFrame`, which times it in its GPU stage.
- Image-based lighting comes from the first active `SkyLightComponent`: an equirectangular HDR map (`EnvironmentMap`) or,
  with `Source = Procedural`, `IBL/ProceduralSky.comp` (zenith, horizon and ground colors as linear radiance, and the
  sun's disk where the directional light the scene is lit by comes from, 45 degrees up without one). Either source only
  writes mip 0 of the environment cube; the mips, irradiance and prefiltered maps are computed by the same chain
  (`SceneRenderer::FilterEnvironment`). A procedural cube is computed again only when its parameters
  (`RenderData::ProceduralSkyParameters`, compared exactly) change, into the same textures, and
  `SceneRendererStats::EnvironmentUpdates` counts it; `Rotation` applies to maps only. The environment cube is 512 per face
  and the irradiance cube 32; the prefiltered cube's size per face is the quality's `EnvironmentResolution` (256 at Low
  and Medium, 512 at High and Ultra: mirror-like reflections of the sky stay sharp at 4K), six levels (roughness 0, 0.2
  ... 1) at both sizes, so `EnvironmentParams.z` stays 5. Level 0 copies the cube; the others take
  `RendererQuality::GetPrefilterSamples` samples per texel: 512 at 256 (0.6.0's), and at 512 128 for levels 1 and 2 (their
  narrow lobes read finer source levels through the filtered importance sampling), so no level, which the atmosphere
  computes one per frame, costs more than 0.6.0's largest. Maps of environment map textures are shared between renderers
  by texture and size (`FindSharedEnvironment`): renderers of different resolutions compute their own.
- `SceneRenderOptions` also shapes editor views: `PreviewEnvironment` lights a scene without any active light
  (`SceneRenderer::NeedsPreviewLighting`: no directional, point, spot or sky light, so a night scene lit by a torch
  stays dark) with a preview sun (`SceneRenderer::GetPreviewSunDirection`) and the default procedural sky
  (`SceneRendererStats::PreviewLighting`); `DrawScreenSpaceText = false` leaves the HUD out (`ScreenSpaceTexts`,
  `HiddenScreenSpaceTexts`). The defaults render a scene exactly as a game shows it.
- Lights, the sky and emission have physical units on one scale, and exposure maps them to the display ("Light units
  and exposure"). Tests that compare exact colors turn automatic exposure off (`AddNeutralPostProcess` in
  `SceneRendererTestUtils.h`).

### Quality settings

The costly knobs of a renderer are one struct, `RendererQualitySettings` (`Renderer/RendererQuality.h`), the
specification's `Quality`: what a person, project or player chooses for a machine, never a scene's look (that stays on
lights, Post Process and the sky), and never a resolution below the output's.

| Knob | Low | Medium (0.6.0) | High | Ultra |
| --- | --- | --- | --- | --- |
| `ShadowResolution` (each sun cascade) | 1024 | 2048 | AutoFine: 4096, 8192 from 1440 rows | 8192 |
| `ShadowCascades` (the fifth near the camera) | 3 | 4 | 5 | 5 |
| `LocalShadowAtlasSize` (point and spot lights) | 2048 | 4096 | 4096 | 8192 |
| `LocalShadowMaxTile` | 512 | 1024 | 1024 | 2048 |
| `MaxShadowedLocalLights` | 4 | 16 | 64 | 256 |
| `LocalShadowViewsPerFrame` (point and spot views drawn again per frame) | 12 | 12 | 24 | 48 |
| `LODErrorPixels` / `MinProjectedPixels` | 2 / 1 | 1 / 0.5 | 1 / 0.5 | 0.5 / 0.25 |
| `ShadowFilterQuality` (taps of the sun's wide penumbrae) | 8 | 16 | 24 | 32 |
| `ContactShadows` (steps of the sun's contact shadows; 0 off) | 0 | 0 | 0 | 0 |
| `AmbientOcclusionQuality` (slices x steps per side) | Low 1 x 4 | Medium 2 x 6 | High 3 x 8 | Ultra 4 x 12 |
| `EnvironmentResolution` (prefiltered sky per face) | 256 | 256 | 512 | 512 |
| `Reflections` (screen-space reflections a scene asks for) | Off | Checkerboard (TAA only) | Spatial | SpatialHigh |
| `MotionBlurQuality` (samples, for scenes with motion blur) | Off | 8 | 12 | 16 |
| `ReflectionProbeResolution` (reflection probes' cubes per face) | 128 | 128 | 256 | 256 |
| `GlobalIllumination` (experimental: the layout for scenes whose Post Process asks for it; "Global illumination") | Off | Off | High | High |
| `AntiAliasing`, `MotionBlur`, `DepthOfField`, `FilmGrain`, `ChromaticAberration` (players' rows, under every preset: they only turn off what a scene uses) | Scene | Scene | Scene | Scene |
| Cascades' memory per view (D32) | 12 MiB | 64 MiB | 320 MiB, 1.25 GiB from 1440 rows | 1.25 GiB |
| Atlas memory per view | 16 MiB | 64 MiB | 64 MiB | 256 MiB |
| Prefiltered sky per set of maps (RGBA16F, six levels; the atmosphere keeps two sets) | 4 MiB | 4 MiB | 16 MiB | 16 MiB |
| Screen-space reflections' targets per view (scenes that ask for them; "Reflections") | none | 20 MiB, 79 MiB at 2160 rows | 58 MiB, 232 MiB at 2160 rows | 58 MiB, 232 MiB at 2160 rows |
| Motion blur's targets per view (scenes with motion blur) | none | 24 MiB, 97 MiB at 2160 rows | 24 MiB, 97 MiB at 2160 rows | 24 MiB, 97 MiB at 2160 rows |
| Reflection probes per view (16 slots, scenes with probes) | 17 MiB | 17 MiB | 68 MiB | 68 MiB |
| Global illumination per view (scenes that ask for it; Low's layout 31.9 MiB) | none | none | 213.1 MiB | 279.9 MiB |

- **Medium is Strata 0.6.0's costs** and `SceneRendererSpecification`'s default, so tests and tools keep their meaning;
  High, the default of the `Renderer.Quality` section, is Medium below 1440 output rows but for rows that cost at every
  size (`ShadowResolution`, 4096 against 2048, and `ShadowCascades`, five against four: the stable cascades' detail;
  `ShadowFilterQuality`, `AmbientOcclusionQuality`, `EnvironmentResolution`, `Reflections`, and `MotionBlurQuality`,
  `ReflectionProbeResolution`, `GlobalIllumination`, `MaxShadowedLocalLights` and `LocalShadowViewsPerFrame` for scenes
  that use them; `Renderer.Quality` checks it).
  Custom is the section's fields (High's values by default). `RendererQuality::Clamp` keeps every knob in its range.
- **Auto by rows:** `RendererQuality::ResolveShadowMapSize` resolves Auto and AutoFine for the renderer's viewport rows
  (its output: the Scene and Game views' panel pixels, the window's back buffer, a capture's image), limited to
  `RendererQuality::c_MaxShadowMapSize` (8192), by the device and by `SceneRendererSpecification::MaxShadowMapSize`
  (tests set it low). A resize across 1440 rows releases the cascades, which the next frame makes again
  (`SceneRenderer::GetShadowMapSize`).
- **`SceneRenderer::SetQuality`** changes the knobs while the renderer lives and makes again only what a changed knob
  sizes, through `Renderer::ReleaseDeferred`: the cascades (their `ShadowCascades` layers, framebuffers, occlusion
  pyramids, culling set and cascade cache) when their resolved size or count changed, the local shadows' atlas (tiles,
  views and their cache) when its size changed; a new tile cap draws every light's views again; the level-of-detail and
  size knobs apply from the next frame on both paths, through what already compares them (the cascade cache's key
  holds the LOD criteria, the local shadows' `LocalShadowContent` holds `LODErrorPixels`: a new error draws every
  light's views again in their tiles, as a caster's change does). A knob that changes what a cached shadow view shows
  goes into one of them. A new `EnvironmentResolution` keeps the environment lighting: only its prefiltered cube depends
  on the size, so the next frame with a sky takes over a shared set of the new size or makes a new prefiltered cube and
  filters it from the radiance cube in hand (`ResizePrefilteredMap`), never from the environment map again, whose levels
  dropped to its tail once the environment was computed. The atmosphere's maps and its spare and refreshing sets are
  released instead (`ReleaseAtmosphereEnvironment`): its next frame computes its environment at once at the new size. A
  new `Reflections` mode releases the screen-space reflections' resources (`ReleaseScreenReflections`); the next frame
  that traces makes the new mode's; a new `GlobalIllumination` releases the GI (`ReleaseGlobalIllumination`), whose next
  frame that wants it starts the clipmap over. Rows that turn the motion blur off (`MotionBlurQuality` Off, the players'
  `MotionBlur` Off) release its targets and sets (`ReleaseMotionBlurTargets`), and the players' `DepthOfField` Off the
  depth of field's (`ReleaseDepthOfFieldTargets`, with the motion blur's gather of its output), so the memory the rows'
  estimates no longer count is free at once; the next frame that blurs or focuses makes them again. It returns whether
  the cascades, the atlas, the environment or the reflections changed, and then restarts the temporal history. Callers
  apply the quality right after `SetViewportSize` in a frame, so Auto resolves for its rows; equal knobs cost one comparison. An allocation that fails halves the cascades (down to 1024) or the atlas (down to 2048),
  reports it once, and is tried at the requested size again by the next resize or change of that knob.
- **Single images release their cascades:** a zero viewport (a capture renderer between pictures, the editor's hidden
  Game view) releases them with the render targets; thumbnails keep one 1024-texel layer. A minimized window keeps
  them, as it keeps its render targets: the application skips its frames, so no zero viewport reaches its renderers.
- **Who follows what:** games follow their graphics options (`IGameGraphics`, below: the project's section, the
  players' choices over it and `StrataRuntime --quality <low|medium|high|ultra>` over both), else the project's section
  (`RendererQuality::GetProjectQuality`, the section read through `IProjectSettings` and cached by its version; Medium
  without a provider, which only tests and tools lack), unless `GameRenderer::SetQualityOverride` sets one (tests and
  tools). `GameRenderer` logs "Graphics quality: <preset> (<source>)" when the preset or its source changes (the
  project's, the player's, --quality, or the override's label). In the editor the Game view draws at the game's quality
  (`EditorContext::GetGameQuality`: the project's, with the players' options while playing), the project's picture at
  the project's, the Scene view at `ViewportSettings::Quality` (`viewport.setSettings {quality}` or the view's quality chip,
  `Viewport.Quality`, whose popup also opens Graphics Quality: the project's by default, or a preset of the person's for
  that view) for the editor camera and at the game's for the scene's camera ("Game
  camera", the canvas mode: `GetSceneViewQuality`; the chip then names the game's preset and shows the view's own
  muted; its tooltip names the GPU memory the quality's rows hold in the active view at its size,
  `GetQualityMemoryBytes`: the rows' `MemoryBytes` summed), captures at the quality of the view they show unless `viewport.capture {quality}` asks for one. Thumbnails
  and the probe bake draw with `SceneRendererSpecification::ForThumbnails()` and `ForBake()`, 0.6.0's values, whatever
  anyone chose: a bake never depends on a person's settings. Thumbnails draw through the CPU path (`GPUDriven` Off,
  the same pixels): a thumbnail's few objects gain nothing from the GPU's culling, whose fixed costs per frame and per
  new scene doubled their longest frame (`PerfGPU.Editor.ThumbnailsMaxFrame`).
- **Stats:** `SceneRendererStats::Quality`, `ShadowMapSize` (after the limits and a fallback) and
  `LocalShadowTileSizes`; `renderStats.quality` (the section's fields and values, which `project.setSettings` takes),
  `renderStats.shadowMapSize` and `renderStats.localShadowTileSizes` in `editor.perf` and every capture.
- **Adding a knob (a row):** a member of the struct with Medium's value as its default (0.6.0's cost: Medium never
  changes what a test or perf scene costs), a row `c_<Knob>Row` of its four presets on one line in
  `RendererQuality.cpp`, a line in `GetPreset`, `FromSectionValue` and `ToSectionValue`, a field of the section (its
  default High's value) whose title and description say what it changes and costs to agents, people and players alike
  (games' options menus show them through `Graphics::Options`: no "Custom only", engine versions or the editor's layout,
  which `Renderer.Quality` checks), `Clamp`'s line, its use in the renderer (both draw paths, and every cache that must
  notice it), a check of its column in `Renderer.Quality`'s first case, a Custom value in `FeatureTest.stproj` (a cost
  knob's off its default; a players' row that turns off an effect the feature scene uses stays at Scene, so the effect
  runs: the feature test checks the section's value as a whole against its default), a line in the traits table
  (below), and its cost in the table above. `HasSameKnobs` and `renderStats.quality` need no line. Each landing that
  adds rows raises `RendererQuality::c_SectionVersion` by one (an integrator renumbers when two streams chose the same);
  values stored at an older version read the new fields' defaults.
- **Row traits:** what graphics options (the Graphics Quality page, the players' options) know of each field but
  `Preset` is a line of `c_RowTraits` in `RendererQuality.cpp`, in field order beside the knob's preset row
  (`RendererQuality::GetRowTraits`; `Renderer.Quality` fails for a field without one): `FollowsPreset` (true: the row
  is the preset's under a named preset and the section's field only under Custom; false: a players' comfort row the
  presets leave alone, which `FromSectionValue` reads under every preset in its last block and the page lists under
  "Players' choices"), `GPUStage` (the GPU stage whose time the row changes, which the page shows) and `MemoryBytes`
  (the bytes the row's resources take in one renderer for some settings at an output size, Auto resolved by its rows;
  null when the row allocates nothing of its own or another row counts it: `ShadowCascades` is counted with
  `ShadowResolution`, the players' `MotionBlur` with `MotionBlurQuality`, whose targets the page counts as a scene with
  motion blur would make them). The players' rows `AntiAliasing`, `MotionBlur`, `DepthOfField`, `FilmGrain` and
  `ChromaticAberration` do not follow the preset. The option logic works over a `RendererQuality::OptionModel` (a
  simple quality section, its rows' traits and its four presets' values, `GetPresetValues`: `ToSectionValue(GetPreset(p))`), the engine's
  `GetOptionModel(section)` or a test's own: `FindRow` (ignoring case), `Normalize` (every field present and, under a
  named preset, the rows that follow it set to the preset's values: what is in effect, spelled out; idempotent) and
  `MakeCustomStart` (the Custom value a switch to Custom starts from: the stored rows that follow the preset are kept
  when they are someone's tuning, equal neither to the fields' defaults nor to a preset's values, and become the values
  in effect otherwise; rows that do not follow the preset keep theirs).
- **Players' options:** a game's options menu changes quality through the engine service `IGameGraphics`
  (`Core/EngineServices.h`; scripts: `StrataScript/Graphics.h`), whose options are `Renderer.Quality`'s fields by name
  (ignoring case). Three layers make the value in effect every renderer of the game follows: the project's value (pulled
  by `IProjectSettings::GetVersion`), the player's choices over it (`SetOption`: a choice of `Preset` keeps only the
  preset and the rows that do not follow it, Custom starting from the look in effect with `MakeCustomStart`; a row that
  follows the preset, set while the player's own preset is not Custom, switches the player to Custom from the look in
  effect first, also under the project's Custom, so the player's tuning holds every row and keeps its meaning when the
  project's preset changes; every change is validated by the section and a refused one changes nothing), and over both a
  command line's preset (`--quality`, for the session, never saved; a choice made under it is kept as the player's and
  reported with source `CommandLine`). `GetSource` says where each field's value comes from (`Project`, `Player`,
  `CommandLine`; a row that follows the preset is the player's when their preset decides it or their own value of it is
  in effect, never for a member a named preset of the project's overrules); `GetVersion` changes with
  the value in effect, a source or the player's choices, unique across providers. `ResetOptions` removes a choice (`""`:
  every one; `Preset`: the preset and the rows that follow it, so the project's quality applies; a row that follows the
  preset under the player's Custom takes the project's value). `GameGraphicsService` (`Runtime/`) implements it:
  `GameRuntime` owns one (`GetGraphics`, over the manifest's settings, its save directory and
  `GameRuntimeOptions::Quality`, provided from before the first script call until it ends) and `EditorContext` another
  (over the open project and `.strata/Saves`; play loads the players' file at its start and forgets the choices when it
  stops, `ResetSession`). In-process game loops provide one too: without it scripts' graphics calls fail and are
  reported.
- **The players' file** (`GraphicsOptionsFile`, only `GameGraphicsService` reads, writes and deletes it):
  `<IGameSaves directory>/GraphicsOptions.json`, `{"Options": {"Preset": "Low"}, "Section": {"Id": "Renderer.Quality",
  "Version": n}, "Strata": {"Format": "GraphicsOptions", "Version": 1}}`, tab-indented, written atomically by
  `SaveOptions` (even with no choice, so a reset followed by a save persists), outside `SaveFiles`' `*.save` names.
  `LoadPlayerOptions` reads at most 64 KiB; a file that is no options file (not JSON, another format or section, a
  newer format or section version, no `Options` object, two members naming one field) is ignored with one warning and
  the project's quality applies; members are matched ignoring case, upgraded through the section's `Validate` from the
  stored section version, and those the section no longer has or refuses are dropped with one warning. A load never
  rewrites the file.

### Render scene

- **Drawn transforms:** `RenderScene::Sync` brings its scene's drawn matrices up to date (`Scene::UpdateDrawnTransforms`)
  and places proxies and light records at them (`GetDrawnTransform`: the poses' render transform, then
  `Scene::FindDrawnTransform`, then the world matrix), walking the interpolated set again whenever its version changed
  ([Interpolation](#interpolation)).
- **Render scene** (Docs/Architecture.md, "Render scene"): what a frame draws comes from the scene's `RenderScene`, one
  per scene (in its registry's context, shared by every renderer of it): render proxies of the mesh renderers, updated
  only where components were signaled or transforms changed, in a `SpatialIndex` (loose grid) that the view frustum, the
  prefetch sphere and the shadow cascades query. Only meshes and materials of proxies in view are requested (High above
  5% of the viewport height, Normal below), those within `SceneRendererSpecification::PrefetchDistance` at Low; each
  asset is looked up once per frame (`AssetResolveCache`), and the cache's references end with the frame (no mesh,
  material or texture it resolved, and not the asset manager, is held once `Render` returns), so what leaves the view
  becomes evictable, also for a renderer that stops rendering. A frame that uses the same material slots the same ways
  as the one before (still frames, and views that move over the same materials) takes their flags over when the materials
  and textures are the loaded objects that frame found (`SceneRenderer::ReuseResolvedMaterials`;
  `SceneRendererStats::ReusedMaterials`), looking them up again in one call (`AssetResolveCache::Replay`,
  `AssetManagerBase::TouchLoadedAssets`). Loaded materials are never changed in place: an edit publishes a new object
  (`ReplaceLoadedAsset`). Caches keep assets across frames: `SceneRenderer`'s environment cache holds the sky
  light's environment map until the environment changes (the maps computed from a map are shared by every renderer
  lighting with it, so a renderer that starts later, such as a capture renderer, takes them over after the map dropped
  to its mip tail; until one has computed them it holds the map whole in the streamer, `TextureStreamer::Hold`, also
  through frames it does not draw), and `TextRenderer`'s glyph atlases hold their fonts (an atlas lives as long as its
  font is loaded). A third, the probe cache ("Reflections"), holds what reflection probes' captures became: a renderer
  holds a capture whole in the streamer until it converted it into a slot of its cube array, then the slot keeps it and
  the texture drops to its tail. Mesh layouts (bounds, submeshes) follow the asset manager's content changes in
  `RenderScene::Sync`, whoever renders the scene; an evicted mesh keeps its layout until a reimport changes its source revision
  (`AssetManagerBase::GetSourceRevisions`). Until a mesh's layout is known, the bounds the asset pipeline recorded for
  it place it (`AssetManagerBase::GetBounds`: import records, a pack's bounds table; read through
  `RenderScene::ResolveUnloadedBounds`, and a change of them is a content change), so imported and packed meshes are
  culled before they load. A mesh whose bounds are unknown (not loaded and no bounds recorded:
  `RenderScene::GetMeshesWithoutBounds`) is requested as if in view while any of its entities is active, since its
  proxies' placeholder bounds say nothing about where it is. Never resolve assets per entity in renderer code: go
  through the proxies and the cache.
- **The render scene's GPU copy** (`RenderSceneGPU`, `Renderer::GetRenderSceneGPUs`): the instances, palettes and a
  culling record per proxy (`RenderData::GPUProxy`), shared by the scene's renderers and updated from the render
  scene's change logs (`GetInstanceChanges`, `GetPaletteChanges`, `GetProxyChanges`) through staging
  (`GPUUploadQueue::RecordSceneUpload`), never `writeBuffer`. Renderers draw only resident proxies
  (`RenderSceneGPU::IsResident`): new proxies upload within `SceneRendererSpecification::NewInstanceBytesPerFrame` per
  device frame and wait undrawn meanwhile (`SceneRendererStats::DeferredInstanceBytes`, `DeferredProxies`: code that
  renders a single picture renders again until none waits, as captures and thumbnails do); changes of resident ones upload
  at once. A reader of the proxy log that takes `GetProxyVersion` reads every change after it. Mirrors go with their
  render scenes (at the next `Renderer::BeginFrame`) or after 300 frames unused; the next mirror made takes over the
  buffers of a released small one (at most `RenderSceneGPUCache::c_RecycleBytes`) and their buffer version, so binding
  sets made for them stay valid: compare buffer versions, never mirrors or scene ids, to know when to make them again.
- The copy knows only what the logs say: code that changes instances or proxies records each change
  (`RenderScene::RecordInstanceChanges`, `RecordProxyChange`; palettes log as they are recomputed), or the GPU path draws
  stale data that the CPU path does not. Data a feature adds per instance goes into a buffer of its own, parallel to the
  instances (as the LOD cross-fades' `RenderData::LODFadeState` per instance), so `RenderData::InstanceData`, which every
  pass reads per instance, stays 64 bytes.
- The mirror also keeps the mesh table and the material data and flags by slot (both paths read materials from it;
  `MaterialGPU::Build` is the one place material data is made). They follow the asset manager's content changes and the
  scene's slots, never a frame's requests: what is loaded is drawn. A change that alters what a material's GPU data
  depends on must reach them as a content change (loaded materials are never changed in place) or through
  `RenderScene::GetSlotsVersion`; the data names textures by texture table index, so textures streaming levels change
  nothing of it. The mirror never requests or stamps an asset.

### Batching

- Batching is material-free: instances of a mesh, submesh and level of detail with the same pipeline state share one
  draw whatever their materials (shaders read `u_Materials[instance.MaterialIndex]`); transparent surfaces are drawn
  one by one, back to front. Draws are gathered in parallel chunks merged in chunk order (results do not depend on
  the threads) and sorted with `RadixSort` (`Core/RadixSort.h`). `RenderData::InstanceData` (64 bytes: a 3x4 world
  matrix, the material slot, the entity ID, flags) persists in a buffer indexed through the frame's draw list
  (`u_DrawList[st_InstanceIndex]`, from `SV_VulkanInstanceID`); only changed instances, materials and draw list ranges
  are uploaded, so a still frame uploads nothing (`SceneRendererStats::InstanceBytesUploaded`, `ProxyUpdates`). Shaders
  derive the normal matrix from the 3x4 rows (`TransformNormal` in `Include/Scene.slang`).
- A draw list entry is `RenderData::MakeDrawEntry`: the instance in the low 27 bits (`ST_DRAW_ENTRY_INSTANCE_MASK`; render
  scenes hold at most `c_MaxRenderInstances`, `RenderScene::SetInstanceLimit`), a level-of-detail cross-fade code above.
  While a view instance's level changes, both levels are drawn for `c_LODFadeFrames` frames with complementary 4x4
  dither masks (`LODSelection::UpdateLODFade` on the CPU path, its copy in `Include/LODSelection.slang` in `Cull.comp`,
  each renderer keeping a state per instance); the depth prepass and the forward pass discard by the same test
  (`IsLODFadeDrawn`), so `EQUAL` holds even where the levels cover the same pixels at the same depth. A new opaque scene
  pass does the same; shadow and transparent draws never fade. `GPU.SceneRenderer.LODFade` compares fading frames with
  the composite of both levels' images, on both paths.
- Every mesh's GPU geometry lives in the renderer's geometry pool (`Renderer/GeometryPool`, `Renderer::GetGeometryPool`):
  the Static vertex arena (positions 12 B and attributes 36 B per vertex, in two buffers), the Skinned one (the same plus
  the 16-byte skin stream) and the index arena (32-bit indices, relative to a submesh's base vertex). Offsets come from
  `Core/RangeAllocator` (first-fit size classes, coalescing frees, bounded deterministic compaction plans). A mesh keeps
  a stable `GeometryHandle`; `Mesh::GetGeometry` (main thread) says where its geometry is now. Read mesh geometry only
  through the pool, and every frame: compaction moves it (`GeometryPool::BeginFrame`, within `c_MaxDefragBytesPerFrame`
  when an arena's scattered free space exceeds a quarter of it), and growth recreates the buffers (by a GPU copy; at
  once when an allocation does not fit and the open upload batch has not written into them, else at the next frame).
  Freed ranges return once the GPU finished the work submitted before they were freed; geometry whose upload is in
  progress never moves. Uploads into the pool run on the graphics queue. A mesh counts its ranges (rounded to
  `c_VertexGranularity` and `c_IndexGranularity`) as `GpuBuffers`; the pool's free space is the renderer's
  (`GeometryPoolStats`, `asset.stats`' and `renderStats`' `geometryPool`).
- The pool also keeps GPU culling's tables (`RenderData::GeometryEntry`, `GeometrySubmesh`, `GeometryLOD` in
  `Renderer/GPUSceneData.h`): per handle its offsets and submeshes, per submesh its levels, each level a draw record.
  A mesh sets its layout when it allocates (`GeometryPool::SetLayout`); frees and compaction rewrite the entries, and
  `RecordTableUploads` writes the changed records before work that reads them.
- Draws are bucketed by pipeline state: consecutive batches of one `PipelineKey` (pass, double-sided, mirrored, skinned,
  box-projected; shadows also alpha-masked and cascade) and vertex arena share one `setGraphicsState` binding the pool's buffers, and their
  `DrawIndexedIndirectArguments` (written by the CPU into a per-renderer buffer, uploaded where they changed) are drawn
  by one `drawIndexedIndirect` per bucket where the device has `multiDrawIndirect` and `drawIndirectFirstInstance`, else
  by a direct draw per batch without state changes (`SceneRendererSpecification::IndirectMode`, `PerDraw` to force it).
  No indirect call issues more draws than the device's `maxDrawIndirectCount` (`GraphicsDeviceInfo::MaxDrawIndirectCount`,
  65,535 at Vulkan's minimum, or a lower `MaxDrawsPerIndirectCall`, which tests set): larger buckets take several calls.
  `SceneRendererStats::DrawCommands` counts the draw calls recorded: submission follows buckets, not distinct meshes.

### GPU-driven path

- Renderers cull and build their opaque and shadow draws on the GPU where the device has `drawIndirectFirstInstance`
  (`SceneRendererSpecification::GPUDriven`, Docs/Architecture.md, "Render scene"): `Scene/Cull.comp` (the view, and
  `ST_CULL_SHADOW` for the cascades) and `CullBuild.comp` over the render scene's GPU copy (with its mesh and material
  tables) and the geometry pool's tables; the passes draw each bucket indirectly (`IndirectMode`: Auto uses
  `drawIndexedIndirectCount` where the device has `drawIndirectCount` and no bucket's slots exceed the draws one call may
  issue, else `NoCount`, split into calls of at most that many; `PerDraw` draws slot by slot).
  The CPU path is the reference and the fallback (`GPUDriven` Off, devices without `drawIndirectFirstInstance`, and
  renderers whose path cannot be set up: `ReleaseCullResources` keeps none of it, so nothing sized with the viewport or
  the shadow map follows; `GPU.SceneRenderer.GPUDrivenFallback` takes shaders away with `ShaderLibrary::SetUnavailable`).
- The rules that decide what is drawn exist twice: on the CPU (`SceneRendererExtraction.cpp`: frustum, screen size
  `MinProjectedPixels`, cascades and sub-texel casters, materials, levels of detail through `LODSelection`) and in
  `Cull.comp` (`Include/LODSelection.slang`, `Include/Culling.slang`). Change both together; `GPU.SceneRenderer.GPUDriven`
  and `IndirectFallback` compare the paths' pixels (within 1/255), entity IDs and counts scene by scene. Shading must not
  depend on the order of draws or of a draw's instances: screen-space derivatives only as the derivative rule allows
  ("Lighting": of the primitive's own interpolants and textures, in control flow uniform over a quad, before any
  `discard`; a quad belongs to one primitive, so both paths get the same ones), never of what other draws wrote, and
  opaque results never on draw order.
- The GPU's counts (instances, draws, triangles, levels, shadow casters, visible and size-culled proxies, overflow) come
  back 2-3 frames late (`SceneRendererGPUStats`, `HasCounters`, `CountersRender`; `ResolveGPUStats(true)` waits);
  `AddGPUCounts` adds them to a frame's `SceneRendererStats` for display (`renderStats`, the viewport's statistics).
  `SceneRendererStats` of a GPU-driven frame (`GPUDriven`) counts only what the CPU drew (transparent surfaces), and
  `GetOpaqueBatches`, `GetShadowBatches` and the shadow draw list are empty.
- A render scene that never had a proxy (empty entities and lights only: an editor's scene of nested entities) has nothing
  to cull, so its GPU-driven frames record none of the culling's passes, no occlusion phase and no feedback
  (`SceneRendererStats::GPUCulled` and `renderStats.gpuCulled` are false; `RunGPUCulling` clears only what the frame still
  reads: the counters the lights' culling writes, which keep coming every frame, and the casters' depths the cascades' fit
  reads). Their requests come from the CPU's marks (`feedbackRequests` is false in every such frame). Work added to the
  culling that matters without proxies (a new counter, a buffer another pass reads) is cleared or run in that branch too;
  `GPU.SceneRenderer.GPUDriven` renders such a scene, counts its lights and draws its first mesh renderer.
- Requests on the GPU path follow the GPU's visibility feedback, 2-3 frames late (`SceneRendererSpecification::
  VisibilityFeedback`, `SceneRendererStats::FeedbackRequests`, `renderStats.feedbackRequests`; Docs/Architecture.md,
  "Render scene"). Feedback marks exactly what the CPU's walk of the view marks (`GPU.SceneRenderer.Feedback` compares the
  two): a change to the CPU's marks (`CullView`, `FindShadowCasters`) or to how texture streaming measures surfaces
  (`TextureStreamingPolicy`) changes `Cull.comp` and `Include/TextureStreaming.slang` with it. Tests that check a frame's
  requests in the frame its scene changed either wait for the feedback to see the change or set `VisibilityFeedback`
  off; the CPU still walks transparent users (`RenderScene::CollectMaterialUsers`) and skinned proxies itself.
- The view is occlusion culled in two phases (`SceneRendererSpecification::OcclusionCulling`; Docs/Architecture.md,
  "Render scene"): what the previous frame saw first, the rest against a depth pyramid of that, both in the same frame.
  A mesh can therefore take two draws (one per phase) in the frame its new instances appear, and something hidden is
  left out only from the frame after the one that found it hidden; tests that count draws or instances render a frame
  more first, or turn occlusion culling off. Anything new that reads the view's depth runs after the second phase's
  prepass. The culling must stay conservative (drawn needlessly, never hidden wrongly): the pyramids' levels are their
  textures' mips (`GetPyramidLevelSize`, rounded down), a level's last row and column also cover what lies past them, and
  `Include/Culling.slang`'s `GetPyramidFootprint` clamps to them; a change to how a pyramid is built or read keeps
  `GPU.SceneRenderer.Occlusion` passing: its texel-by-texel case checks what the build writes (odd sizes, last rows and
  columns, with the minimum sampler and with four loads: `SceneRendererSpecification::MinimumSamplerPyramids`), its
  case of a box reaching the view's last row and column checks the footprint's clamp at a coarse level, and its window
  sweep a box in plain view.
- The shadow cascades are occlusion culled alike, each against a pyramid of its own first-phase shadow map, with the same
  switch, while it pays (`SceneRendererStats::ShadowOcclusionCulled` says whether a frame did). Tests that count shadow
  casters or shadow draws expect at most the CPU path's counts once `SceneRendererGPUStats::OccludedCasters` is not 0 (each
  caster in each cascade is drawn, found hidden, or both in the frame visibility changes). A caster a cascade did not draw
  the frame before (new in its square, or visible again) is drawn in the second phase, so its record can draw in both:
  up to `SceneRendererGPUStats::SecondPhaseShadowDraws` more draws than the CPU path's, for the same casters. Tests of
  the culling itself render until `ShadowOcclusionCulled` (it pauses after a frame that hid nothing). A pass that writes a cascade's depth
  runs before its pyramid is built (`RunShadowOcclusionPhase`).
- Shadow cascades are kept while nothing that reaches them changed (`SceneRendererSpecification::CacheShadowCascades`;
  Docs/Architecture.md, "Cascades kept from frame to frame"). Anything new that changes what casters are drawn with (their
  geometry, materials, textures or the shadow pass's inputs) changes a version `PrepareShadowCache` compares, or a still
  camera keeps showing the old shadows; a change of a caster itself goes through the render scene's proxy log, as every
  proxy change does. Tests that count shadow draws expect at most the CPU path's counts once
  `SceneRendererStats::CachedCascadeMask` is not 0, and tests of the cascades' culling turn caching off. The occlusion test must stay conservative: a new shadow bias toward the light, or anything
  else that lets a hidden caster change the map, breaks it.
- Point and spot lights' shadow views ("Local light shadows") are culled by `ST_CULL_SHADOW` after the cascades. Which views a
  frame draws is the CPU's decision on both paths (`FindLocalShadowCasters`, uploaded as `RenderData::CullLocalShadowView` to
  `u_LocalShadowViews`); what each draws (the light's range, the view's frustum, sub-texel casters, levels of detail for a
  viewport of the tile's height) exists twice like the cascades' tests, camera-relative on both. Their buckets come last
  (`c_CullLocalShadowBucketsPerView` per place in a batch of `c_CullMaxLocalShadowViews`): a frame that draws more views culls
  them a batch at a time between the batches' draws (`RunLocalShadowCulling`: `CullBuild.comp`'s reset mode clears the
  local buckets, and the feedback is packed after the last batch's counting). Their draw slots are bounded by the records
  of the meshes within each light's range (the CPU's sphere query per drawn light); `SceneRendererGPUStats::
  LocalShadowInstances` and `LocalShadowDraws` count what they drew (`Tests::DrawnCounts`), with no occlusion phases.
- Buckets the frame cannot have get no storage: the CPU lists the present ones (mirrored proxies, double-sided,
  alpha-masked and box-projected materials, the arenas of its meshes, posed proxies; `RenderSceneStats::MirroredProxies`, `PosedProxies`)
  and gives each a dense index; a bucket's draw slots are its arena's LOD records among the meshes the CPU's marks found
  (storage for those of every loaded mesh). Buffers grow
  with the scene (`EnsureCullBuffers`); `SceneRendererGPUStats::Overflow` counts instances there was no room for (0
  unless a buffer could not grow).

### Camera-relative space

- Scene shaders work in camera-relative world space: world space with the camera at the origin (Docs/Architecture.md,
  "Render scene"). `FrameConstants::View`, `ViewProjection` and their inverses are rotation-only
  (`SceneRenderer::GetRelativeView`); `CameraPosition` stays the camera's world position for the few shaders that need
  it (the grid). Vertex shaders place points with `TransformPositionRelative` (the instance's translation minus the camera
  first), and everything else positioned is uploaded relative to the camera, the subtraction done in double on the CPU:
  light positions (`LightData::PositionRange`), the clusters' light bounds, debug lines, world-space text, world-space
  canvases (overlay passes get the relative `SceneOverlayFrame::ViewProjection` and `CameraPosition`), the cascades'
  boxes (placed and texel-snapped in absolute light space in double, `CascadeBox::Relative*`), box-world materials' place
  in their tiles (`MaterialGPU::GetBoxWorldOffset`, [Box-projected texture coordinates](#box-projected-texture-coordinates)).
  A new shader or upload of
  positions follows the same rule; `InstanceData` stays world space and 64 bytes. The GPU's culling tests relative bounds
  against relative planes; the CPU's (`SpatialIndex`) and the screen-size and LOD measures stay in world space, the same
  on both paths. `GPU.SceneRenderer.CameraRelative` renders a scene 20 and 100 km from the origin against the origin's,
  and `GPU.GameUI` a world-space canvas 100 km out.

### Motion vectors and TAA

- What the fixed steps move is drawn between its poses on every frame while the scene interpolates, so its instances
  move a frame's worth each frame (better reprojection and motion blur above the step rate) instead of standing still
  and jumping ([Interpolation](#interpolation)); the motion history follows the drawn instances with no change.
- A frame with `SceneRenderOptions::MotionVectors` (or `ShowMotionVectors`, the motion debug view, or TAA, or the motion blur:
  "Post-processing") writes each opaque and
  alpha-masked surface's motion since the renderer's previous frame into an RG16F velocity target
  (`SceneRenderer::GetVelocityTexture`): its unjittered position in this frame's UV space minus its position in the
  previous one's (`FrameConstants::UnjitteredViewProjection`, `PreviousViewProjection`, built in double relative to the
  current camera, so a still camera gives the same matrix twice and exactly zero motion); 0 where nothing is drawn, where
  `Include/Motion.slang` (`GetCameraMotion`) derives the camera's motion from the depth (the sky as a direction).
- Previous transforms and poses come from the renderer's **motion history**, its own copy of the render scene's instance
  and palette buffers as its latest frame drew them (`GetPreviousInstanceBuffer`, `GetPreviousPaletteBuffer`, scene-set
  SRV 20 and 21; without one the shared buffers are bound there): the shared GPU copy cannot hold "previous", since its
  renderers render at different times. It costs 64 bytes per instance slot and 48 per joint matrix of the scene (64 MiB for
  a million instances), per renderer that asks, plus the 4-byte-per-pixel target; made by the first frame that asks,
  released with the render targets. At the end of each such frame `Scene/MotionCopy.comp` (timed in `GPU.TAA`) copies
  what `RenderSceneGPU` wrote since the renderer's previous frame (`GetInstanceWrites`, `GetPaletteWrites`: a log by
  process-unique write version, bounded by the buffer's elements, which also covers deferred uploads); a renderer
  further behind, a new history or another render scene copies the whole buffers, and a history that grows keeps its
  contents. A still scene copies nothing. The history holds the renderer's previous frame only when that frame asked too
  and drew the same render scene or the one it is a clone of (`SceneRendererStats::MotionHistory`); a frame without one
  has no motion.
- `Mesh.vert`'s `ST_VELOCITY` variants read the history: an instance's previous record only when its `EntityID` is the
  current one (a slot another entity held, or a new instance, moves with the camera only), its previous palette only when
  `SkinPalette` is the same range, and what did not change takes this frame's values (no rounding difference can move
  it). A frame with motion draws the prepass **and** the forward pass with the velocity module (`PipelineKey::Velocity`),
  so the EQUAL test meets the prepass's depths to the bit; the transparent and shadow passes keep their modules. Never give
  only one of the two passes a vertex module.
- Tests check motion against the CPU's reprojection of the depth buffer (`GPU.SceneRenderer.MotionVectors`: within 0.01 px
  plus 0.1% of the motion, 0.05 px 20 km out), that asking for motion leaves the image bit-identical on both paths, and
  `GPU.SceneRenderer.GPUDriven` compares the paths' velocity targets bit for bit.
- **Temporal anti-aliasing** (`PostProcessComponent::AntiAliasingMethod` `TAA`, with `AntiAliasing` on; the Basic 3D
  template and the 3D samples use it with the default preset, Sharp; FXAA stays the default method): each frame offsets
  its samples by a sub-pixel jitter, eight phases of a Halton (2, 3) sequence counted from the history's latest reset
  (`SceneRenderer::GetTemporalJitter`, `SceneRendererStats::Jitter`), **only in the frame's copy of the camera**
  (`FrameConstants::Projection`, `ViewProjection`, their inverses, `JitterParams`). Culling, levels of detail, the
  cascades and the shadow cache key, the motion vectors' matrices and the overlays keep the camera's own; jittering
  `SceneCamera::Projection` would redraw every cascade every frame. A frame with TAA makes motion vectors.
- `PostProcess/TAA.comp` (in `GPU.TAA`, after the motion history's copy) blends the jittered HDR image into the
  renderer's own history, a ping-pong pair of RGBA16F textures that exposure, bloom and tone mapping read through binding
  sets made per texture (nothing is copied; FXAA is skipped): `GetTemporalHistoryTexture`, `GetResolvedHDRTexture`. The
  history is fetched along the motion of the nearest surface of the pixel's 3x3 neighborhood (the camera's motion of the
  sky's direction where nothing was drawn) through a Catmull-Rom filter (a still pixel reads its own texel), clamped to
  the neighborhood's colors in YCoCg, and both colors are weighted by their exposed luminance (1 / (1 + L), the previous
  frame's exposure). The current frame weighs the most of 1 / `TemporalFrames`, 1/8 and 1/32 per pixel of motion up to
  1/2 (the Original preset's table, `c_TAAOriginalSettings`; the resolve takes the scene's settings from
  `GetTemporalAntiAliasingSettings`): the eight frames after a reset are averaged evenly, then the history is exponential
  and a still pixel stays within 13% of its eight samples' spread around their mean. Transparent surfaces are resolved
  with the rest. The history's alpha holds each pixel's signed view distance along the camera's forward axis (computed
  from the jittered depth, within +/-`RenderData::c_TemporalSkyDistance`, which the sky stores); readers of the resolved
  image use its RGB. A renderer with TAA holds, besides the motion history, two history textures (8 bytes per pixel each) and the
  velocity target (4 bytes per pixel), made by its first TAA frame and released with the render targets.
- The history (`SceneRendererStats::TemporalFrames`, 1 on a reset frame; `HistoryResets`) starts again on the renderer's
  first frame, after a camera cut, with a render scene that is neither the previous one nor a clone of it (entering Play
  keeps it), after a resize, after a device frame (`Renderer::GetFrameNumber`, advanced by `Renderer::BeginFrame`) in
  which the renderer did not render (hidden views), and after `SceneRenderer::ResetHistory` (`GameRenderer` calls it
  where it calls `ResetExposureAdaptation`). It is counted in frames, never in time: slow frames never reset it. Tests
  may render many frames back to back without device frames: the renderer waits for its own oldest frames before its
  frame constants' versions run out (`SceneRenderer::ReserveFrameConstantVersions`; Architecture rules, NVRHI pitfalls).
- With TAA, the Checkerboard screen-space reflections turn their per-pixel noise by the golden ratio's fraction of a turn
  per frame of the history (`TemporalParams.z`, counted from the reset so captures are deterministic), and the history
  averages it; without TAA the turn is 0 and the images are unchanged. The shadow filters turn nothing: the sun's a fixed
  blue-noise tile, whose grain the shadow mask's blur takes in the frame ("Sun shadows"), the local lights' a fixed
  interleaved gradient noise per pixel ("Local light shadows"; `GPU.SceneRenderer.TAA` checks it holds still).
  Ambient occlusion never turns either: it resolves its pattern within the frame ("Ambient occlusion").
- Renderers of single images settle or turn TAA off: `viewport.capture` and the project's picture render their still view
  again until the history holds `c_TemporalSettleFrames` (8) complete frames (a frame still incomplete for another reason
  starts it again while its own bounded wait lasts, so a view that stays incomplete still settles once that wait ended),
  bounded by `c_MaxCaptureTemporalFrames` and `ProjectThumbnail::c_MaxTemporalFrames` (16); the thumbnails' renderer sets
  `SceneRendererSpecification::TemporalAntiAliasing` off and draws TAA scenes with FXAA. The two share the viewport's
  capture renderer at sizes of their own, and a renderer whose size changes starts its history again: rendering in the
  same frames, neither would ever hold more than a frame or two of it. So a capture renders only while the project's
  picture does not (`ProjectThumbnail::IsRendering`: from the save that asks for it until its frame is read back, which
  its own limits bound): a `viewport.capture` right after a `scene.save` waits those frames, and one a save interrupts
  starts over after the picture, which settled the pre-exposure for its own view and released the targets: its first
  frame starts the pre-exposure again, and its waits have their whole budgets (`GPU.Editor.Viewport`).
- Tests (`GPU.SceneRenderer.TAA`): culling, levels of detail and the cached cascades match a renderer without the
  jitter; a still edge between colors of equal luminance is the mean of its eight jittered frames at eight frames (0.5%)
  and stays within 15% of their spread; a moving box leaves no trail beyond two pixels once it stops; every reset
  outputs the frame's own image; slow frames keep the history; both paths resolve the same image over sixteen moving
  frames; the local lights' shadow noise holds still and the history adds no grain. Overlays, the outline, captures and
  thumbnails have theirs (`GPU.SceneRenderer.Overlays`, `GPU.GameUI`, `GPU.Editor.Viewport`, `GPU.Editor.Thumbnails`).
- **The TAA's look** (`PostProcessComponent::TAAPreset`): `Sharp` (0), `Original` (1) or `Custom` (2), and ten tunables
  read only under Custom (`TAAHistoryFrames`, `TAAMotionResponse`, `TAAMaxMotionWeight`, `TAAResampleWeight`,
  `TAAHistoryClamp` {`MinMax` "Range", `Variance` "Tight (variance)"}, `TAAClipWidth`, `TAATransparentWeight`,
  `TAADisocclusionRejection`, `TAADisocclusionThreshold`, `TAASharpening`); the enums' names and values are file and
  script API. `Renderer/RendererComponents.h` holds `TemporalAntiAliasingSettings`, the tables `c_TAAOriginalSettings`
  (the first TAA: 1/8, 1/32 per pixel up to 1/2, the range clamp, nothing else) and `c_TAASharpSettings` (the tunables'
  defaults), and the ranges. `GetTemporalAntiAliasingSettings` is what the renderer resolves with: a preset's table, or
  Custom's tunables clamped to their ranges and normalized (0 in `ClipWidth` under MinMax and in the threshold without
  rejection), so equal looks give equal push constants. The preset and the tunables are independent stored fields (no
  setter writes another; keys load in any order). Both presets keep the least weight at 1/8, so captures settle after
  `c_TemporalSettleFrames` either way; settings changes never reset the history. **Sharp is the default**: a
  `PostProcess` without `TAAPreset` (every scene saved before the presets) loads as Sharp. Its values were chosen from
  step-synchronized captures of the samples (`viewport.capture {live}`, FXAA | Original | Sharp in motion and still):
  within their bounds, a Resample Weight of 0.375 or 0.5 or a Motion Response of 0.09375 or 0.125 kept slow pans
  crisper but brought the stair-steps of edges back at 0.5 px a frame, so Sharp keeps 0.25 and 0.0625; Sharpening stays
  at 0.5, the most the 2% overshoot bound allows (Docs/Manual/AntiAliasing.md describes the look and every tunable).
- The resolve's terms, each in a uniform branch on its push constant (`RenderData::TemporalParameters`, 64 bytes):
  **variance clipping** clips the history toward the mean of the 3x3's colors in the luminance weights' compressed space
  (YCoCg of `c / (1 + L e)`), into `ClipWidth` standard deviations within the taps' range, along the line to the mean,
  fetching the taps again after the history's filter (the moments gathered in the range clamp's loop, kept across the
  filter, made the resolve slower on Apple GPUs) and taking the reactive mask's coverage from the same fetches;
  the **resampling term** raises the current frame's weight to `ResampleWeight * 4 * max(f (1 - f))` of the Catmull-Rom
  fetch's fractional position (slow pans; nothing for a still pixel or integer motion); the **reactive mask** raises it
  to `min(1, 2 * max(1 - a)) * TransparentWeight` over the 3x3 of the HDR alpha; **disocclusion rejection** takes the
  current frame where the farthest distance the history stored in the 2x2 around the previous position (one
  `textureGather` of its alpha) is nearer than the nearest surface of the 3x3's distance from the previous camera
  (`PreviousForward`, `PreviousDepthOffset` from the motion camera, subtracted in double) by more than
  `DisocclusionThreshold * max(|expected|, scale)` (the near distance, or an orthographic view's height).
- **HDR alpha convention:** every writer of the HDR target before the TAA writes alpha 1 (the clear, opaque surfaces, the
  sky); blended transparent surfaces multiply it by 1 - a (`SrcBlendAlpha Zero`, `DestBlendAlpha InvSrcAlpha`), so after
  the transparent pass it is their transmittance; glass, drawn without blending with its own depth and velocity, writes
  1. A new writer keeps this or the reactive mask goes wrong (the HDR-alpha case of `GPU.SceneRenderer.TAA`
  fails). Only the TAA reads it. The history's alpha holds the signed view distance (above); screen-space reflections
  fetch only the history's color ("Reflections").
- **Sharpening** lives in the tone mapping (`Tonemap.frag`, `TonemapParameters::Sharpening`, written only on frames the
  TAA resolved): four `Load` neighbors, in compressed luminance the center moves from their mean by
  `Sharpening * (1 - R)^8` (R the five taps' range), bounded to the range widened by that amount times R and below
  `(1 + ymax) / 2`, luminance only. It never enters the history, exposure, bloom or `GetResolvedHDRTexture`; captures and
  the project picture show it. The exponent comes from the CPU prototype `Tests::TAA::SharpenLuminance`
  (`Renderer.TAASharpening`): a resolved black-to-white edge of any orientation overshoots its five taps by at most 2%
  of its range at Sharp's 0.5 and 4% at 1, texture detail gains about 9%.
- Tests of the look (`GPU.SceneRenderer.TAA`, `GPUSceneTAAQualityTests.cpp`, helpers in `TAATestUtils.h`;
  `AddTemporalPostProcess(scene, preset)`): Original equals Custom with Original's values bit for bit; each technique
  against Original (Custom differing in it alone): the trail behind a cube crossing glints (luminances from the CPU model
  `PredictTrail`), S2's noise case under variance clipping, slow pans against the resampling model, integer motion bit
  for bit, the HDR alpha on both paths, a moving and a still transparent quad, a box uncovering a wall and the sky,
  no rejection at 0.02 for turning, dollying, still, orthographic and far cameras and across pre-exposure steps, and
  sharpening's detail, history, halos, flicker and its absence with FXAA. Sharp itself, with fixed bounds its values
  must meet: S2's still edge at eight frames within 5% of its spread from the eight phases' mean on average and 25%
  everywhere, then within 30%, flickering on screen at most 1.5 times Original; at most half of Original's trail; the
  resets; the noise case; both paths with a moving transparent quad; the moving quad's reactive mask under variance
  clipping (its coverage from the clip's fetches). `Renderer.Components` checks the settings functions. Cost on the Mac
  (100,000 cubes at 1920x1080): `GPU.TAA` 0.31 ms under Original and 0.48 ms under Sharp, whose sharpening adds 0.02 ms
  to `GPU.Post`; `PerfGPU.Renderer.Render100kCubesTAA` measures Sharp, `Render100kCubesTAAOriginal` Original (both
  provisional).

### Skinned meshes

- A skin is posed against its animator's drawn transform (`EvaluatePose`: `Scene::FindDrawnTransform`, else the world
  matrix), as its proxy is placed at its own, and the palettes' skip compares the drawn version, so an interpolated
  character is skinned where it is drawn ([Interpolation](#interpolation)).
- **Skinned meshes** (Docs/Architecture.md, "Render scene"): a mesh renderer with a `SkinComponent` is posed by the
  animator it names through the scene service `ISkinningPoses` (`Scene/SceneServices.h`; the renderer never includes the
  Animation module). `RenderScene::Sync` computes posed proxies' palettes (per skin joint, 3x4) and posed bounds only when
  a pose, the mesh's skin binding or a placement changed; renderers upload only the changed joints, and posed instances
  (`c_InstanceSkinned`, `InstanceData::SkinPalette`) draw with the `ST_SKINNED` variants of `Mesh.vert` and
  `ShadowMesh.vert`, which every pass of a skinned mesh uses (the prepass and the forward pass must agree to the bit).
  Unskinned meshes keep their pipelines, data and uploads: anything that adds skinning work must cost unskinned scenes
  nothing (`RenderScene::HasSkinProxies`). Physics' mesh colliders use the bind pose; the entity-ID buffer (picking,
  outlines) shows the pose. Every skin influence must name a joint of the skin, also one without weight (the shaders read
  all four palette entries). A poses provider that may not change the scene (the editor's pose preview) draws
  attachments at their joints through render transforms (`ISkinningPoses::GetRenderTransforms`), never by writing
  transforms.
- **Every pass handles every kind of instance:** skinned ones as above, mirrored ones (`c_InstanceMirrored`) with
  clockwise pipelines and flipped tangents ([Lights, shadows and HDR](#lights-shadows-and-hdr)), and draw list entries'
  level-of-detail fade codes: an opaque pass masks the instance out where `IsLODFadeDrawn` says so
  ([Batching](#batching)). Shaders derive normals with `TransformNormal`.

### Lights, shadows and HDR

- Point, spot and rect lights are records of the render scene (`RenderLights`, kept from their components' signals and the
  world transform changes, mirrored by `RenderSceneGPU`). The GPU-driven path culls every record on the GPU
  (`Scene/LightCull.comp`, then `LightCompact.comp` packs the lights in view in record order) without a cap; the CPU path
  frustum culls the records, ranks them by relevance (projected size of their range) and caps them at `MaxLights`.
  `Scene/LightClusters.comp` then lists the lights reaching each cluster of a 16x9x24 froxel grid (exponential depth
  slices), a full cluster keeping its most relevant ones (on the GPU-driven path ranked in the shader:
  `GetLightRelevance`, `Include/Clusters.slang`), and `Forward.frag` loops only over its pixel's cluster. The GPU's light
  counts come back with its other counts (`SceneRendererGPUStats::Lights`, `CulledLights`; `Tests::GetLightCounts`).
  The directional light's shadows are cascades; point and spot lights' are views in an atlas ("Local light shadows").
  A record (`RenderData::LightRecord`, 128 bytes; every reader sizes by `sizeof`, and `Include/Lights.slang` mirrors it)
  holds `Source`, whose x is the light's `SourceRadius` (highlights only, "Lighting"): both paths copy it into
  `LightData::SpotAngles.w` (the CPU path in `CollectLights`, the GPU-driven one in `LightCompact.comp`), which stays 64
  bytes. A rect light (`RectLightComponent`, type `c_LightRect`, "Area lights") is a record like the others: its face's
  center and Range, its luminance times its color, its normal as the direction, its bounds the sphere of radius Range plus
  the face's half diagonal (so it is culled, ranked, clustered and capped with them), `Source.y` its two sides and the
  record's last two vectors, `AxisX` and `AxisY`, its face's axes with its half sizes. Its face rides beside the light
  buffer in a parallel one (`RenderData::LightShape`, 48 bytes a light, zero for point and spot lights; scene set SRV 57,
  `u_LightShapes`): `CollectLights` fills it with the lights it uploads, `LightCompact.comp` writes it (its u7) at the
  light's place. The GPU counts the rect lights it packed (`CullCounters::VisibleAreaLights`, counter 27;
  `SceneRendererStats::AreaLights`, `editor.perf`'s `areaLights`; whether the frame drew with the forms that shade them:
  `AreaLightShading`, `areaLightShading`, "Area lights").
- The cascades are one D32 array (`SceneRenderer::GetShadowMap`) of a layer per cascade the quality draws
  (`RendererQualitySettings::ShadowCascades`; thumbnails draw one), made by the first frame with a shadowed sun and kept
  across resizes; a zero viewport (a capture renderer between pictures, the editor's hidden Game view) releases it,
  with the cascades' depth pyramids and cache, as it releases the render targets (a minimized window, whose frames are
  skipped, keeps both).
- Shadows: cascade depth ranges are fitted to the casters toward the light (casters beyond
  `c_MaxShadowCasterDistance` are pancaked onto the near plane), on the GPU on both paths (`Scene/CascadeFit.comp` writes
  `u_Cascades`, which the shadow and forward shaders read: never put cascade projections back into `FrameConstants`; the
  CPU path hands it the nearest casters it found, the GPU-driven path's culling finds them the same frame); the filter,
  its depth ranges and its biases: "Sun shadows". A caster is
  drawn into a cascade only while its light-space extent (the larger of x and y) covers at least `c_MinCasterTexels`
  (1) of the cascade's texels (`SceneRendererStats::SubTexelCasters` counts those left out, per cascade): smaller ones
  only flicker in and out of texels. `FindShadowCasters` queries the cascades as one job each and tests the candidates
  in parallel chunks merged in chunk order, so its casters do not depend on the threads.
- Cascade blending (`DirectionalLightComponent::CascadeBlend`, 0 to 0.5, 0.1 by default and for scenes saved before
  it): each cascade's band is the last `CascadeBlend` of its slice's depth range, before its split (the first slice's
  range counted from the camera). `Include/Shadows.slang` (`CascadeBlendWeight`) mixes a band's pixels with the next
  cascade where that one holds them (a position the normal offset moved off its square may not: "Sun shadows"), and the last cascade's with no shadow, so no
  seam shows between cascades and shadows fade out by the shadow distance instead of stopping. `FindShadowCasters` starts each next slice at the previous band before fitting
  its sphere, so the next square covers the band; the CPU's caster test, the GPU's `CullConstants::CascadeBoxes`, the
  fit and the cascade cache's keys all read those boxes. Its cost: a second filter evaluation in the bands' pixels, and
  slightly larger squares (lower texel density, more casters) for every cascade after the first. 0 switches cascades at once, as 0.5.0
  did (`GPU.SceneRenderer.Shadows`: the seam, the bands' coverage at 0.5, the fade).
- HDR targets are RGBA16F: shaders writing them clamp with `SanitizeHDR` (Inf and NaN would turn
  black after tone mapping). Instances with a mirroring transform (negative determinant) use
  pipelines with clockwise front faces and flip their tangent handedness (`c_InstanceMirrored`). The ambient occlusion
  targets are R16F where the device stores the extended storage image formats
  (`GraphicsDeviceInfo::SupportsExtendedStorageFormats`, the `*Half.comp` variants of `GTAO` and `AODenoise`), else R32F.
- Fragment shaders take every derivative (`fwidth`, `ddx`/`ddy`, `Sample`/`SampleBias`/`SampleCmp` without an explicit
  level, helpers such as `SDFCoverage`) before their first `discard` or `clip`: a discard that differs per pixel ends its invocation, which leaves the
  derivatives of the rest of its 2x2 quad undefined (Mesa drops the lane; MoltenVK keeps it, so the Mac shows nothing).
  Multiply coverage into the result and discard once at the end, as `GameUI/UIQuad.frag` does, or sample every texture
  before the discards, as `Scene/Forward.frag` and `Scene/DepthPrepass.frag` do. `Architecture.Shaders` checks every
  fragment shader's source.

### Sun shadows

- **The filter** (`Include/Shadows.slang`, `SampleCascadeShadow`) is percentage-closer soft shadows at the physical width:
  a blocker at separation `s` under a disk of angular radius `a` (half the light's `ShadowSoftness`; the sun is 0.53
  degrees across, the component's default) lights a straight edge from none to full over `2 s tan(a)`, which filtering
  with a disk of radius `s tan(a)` reproduces (`ShadowParams.x` is `tan(a)`; its 10-90% width is `1.374 s tan(a)`, 2.5 cm
  at 4 m). Per pixel, in its cascade: the normal offset and receiver plane bias as before; the **search region** (the
  half-width of the penumbra of a blocker at the search distance, at most 31 texels, at least the tent's 1.5, plus a
  texel; `ShadowSearchDistance`: 5 m plus 0.3 of the receiver's view distance, the same in every cascade and in both
  cascades of a blend band, so the penumbra is the same width in world units wherever it is drawn, up to the 31 texels,
  which bind only for lights wider than the sun in the finest cascades; until 0.8.0 each cascade searched 5 m plus 0.2
  of its sphere's radius, which the receiver's distance reproduces without the step at a split) read as at most 5 x 5
  cells of the cascade's **depth ranges**; a region whose nearest
  depth is no nearer than the lowest reference any tap compares with is **lit**, one whose farthest is nearer than the
  highest is in **umbra**, both exactly (the ranges are rounded outward and every tap reads inside the region), and a
  caster of any thinness raises the nearest depth, so the search never misses one. Otherwise the cells nearer than the
  receiver plane over them give the blockers' mean separation (weighted by their overlap with the search square, so the
  estimate is continuous as the receiver moves; no blocking cell: no penumbra), the **tent** (four bilinear comparisons
  at +-0.5 texels: a trapezoid of +-1.5 texels, the same at every pixel) filters every edge, and where the penumbra's
  radius exceeds a texel a **Vogel disk** of `RendererQualitySettings::ShadowFilterQuality` taps (8, 16, 24, 32;
  `ShadowBias.z`), turned per pixel by the renderer's fixed 64x64 blue-noise tile (`Renderer::GetBlueNoiseTexture`,
  `RenderData::c_BlueNoise`, made by `Tools/GenerateBlueNoise.py`: void and cluster, every byte 16 times), takes over
  between 1 and 2 texels of radius. Nothing reads `TemporalParams.z` or a frame counter: a still view is the same image
  in every frame with and without TAA (`GPU.SceneRenderer.ShadowFilter`). Lit ground under a sun below about 70 degrees
  spans its own cells' ranges, so it takes the tent (4 taps) rather than leaving early; umbrae and ground facing the sun
  leave after the range reads.
- **The depth ranges** (`SceneRenderer::GetShadowRanges`): an R32_UINT array of a layer per cascade and three levels of
  cells of 4, 8 and 16 texels, each `(ceil(nearest * 65535) << 16) | floor(farthest * 65535)` (reversed-Z: nearest is the
  largest), rounded outward. `Scene/ShadowRanges.comp` builds level 0 from the shadow map and its `Downsample` variant
  the others, in `GPU.Shadows` right after the layers are drawn: every layer on the CPU path, the drawn ones on the
  GPU-driven path (`LayerMask`), so a kept layer keeps its ranges: they belong to the cascade cache, made and released
  with the shadow map (`CreateShadowRanges` in `EnsureShadowMap`, `ReleaseShadowMap`; a failure fails the map). Scene
  slots: SRV 32 the ranges, 33 the blue-noise tile (the shadow pass's sets bind a dummy at 32). The filter changes how
  shadows are read, not how casters are drawn: no cache key changed.
- **Biases** stay as they were: the rasterizer's slope bias, the light's 1-texel depth bias and 1.5-texel normal offset
  (texel-relative, so they follow the resolution) and the receiver plane bias; `GPU.SceneRenderer.Shadows` checks for
  acne at 1024, 2048 and 4096 texels with and without the light's biases, and `ShadowFilter` that contacts recede at
  most 2.5 texels.
- **The screen-space mask** (`SceneRendererScreenShadows.cpp`, GPU stage `GPU.ScreenShadows` right after `GPU.Prepass`):
  opaque surfaces take the sun's shadow from a mask the frame draws after the depth prepass (after the GPU-driven path's
  second occlusion phase), on both paths alike. `Effects/ScreenShadows.frag` evaluates the filter at every pixel of the
  prepass, from its D32 depth (the camera-relative position through the frame's jittered `InverseViewProjection`: the
  point the forward pass shades) and its geometric normal (RG16F octahedral, view space), into target A (RG8: red the
  square root of the visibility, so the 8 bits are spent near the umbra where a step would show; green the pixel's blur
  radius over `c_ScreenShadowMaxBlurPixels`, 8): no radius where the filter left early (lit, umbra), 0.35 of the
  penumbra's half-width in pixels where the disk did (enough for the blue noise's grain, the penumbra widens by about 6%),
  and where the tent left an edge partly lit on a receiver the light grazes (`|n.L|` under 0.5: a texel's step across the
  light slides along its plane by `1 / |n.L|`, at least twice, while the tent smooths a step over a texel and a half of
  the light's image) and a stretched texel covers more than 1.5 screen pixels (`ReceiverTexelPixels`), that footprint, at
  most 4 pixels (`c_StairMaxBlurPixels`: the blur's taps cost), which takes the texels' stair steps (saw teeth under the Open World's pine tiers).
  `Effects/ScreenShadowsBlur.frag` then blurs A into B horizontally and B into A vertically, a Gaussian whose taps are
  weighted by their distance from the pixel's plane (1% of its view distance: exact for a plane at any
  angle, nothing from another surface, so no light crosses a silhouette) and by their normals' agreement; it averages
  visibility, not its encoding, and pixels without a radius keep their value exactly. `Forward.frag`'s opaque variants
  read A at SRV 28 (white without a mask: visibility 1). The targets (33 MB at 3840x2160) are made by the first frame with
  a shadowed sun and released with the render targets; a frame whose targets cannot be made renders without the sun's
  shadows (`ShadowParams.w` 0, also for transparent surfaces), reported. `SceneRendererStats::ScreenShadows`,
  `SceneRenderer::GetScreenShadowTexture`.
- **Contact shadows** ground what lies below the cascades' texels (a 5 cm plate on the floor, a foot) when a Custom quality
  asks: a pass of their own
  between the evaluation (which then writes B) and the blur, `Effects/ContactShadows.frag` (B into A; apart from the
  evaluation so neither carries the other's registers), marches from each pixel the sun still reaches toward the sun over
  the prepass's depth, `RendererQualitySettings::ContactShadows` steps (0 in every preset since 0.8.0: whether a step
  lands in the thin shell is close to chance and the noise is locked to the screen, so they shimmer in motion; Custom 0 or
  4-32; at 0 no march)
  over the light's `DirectionalLightComponent::ContactShadowLength` (meters, 0-2, default 0.3; 0 turns them off for the
  light), shortened so the march spans at most 5% of the image's height on screen. It starts one pixel's footprint off
  the surface, only where both the prepass's normal and the pixel's **own face** face the sun (`FaceNormal`: the plane
  through the positions the depth buffer holds at the pixel and, on each axis, the neighbor nearer in depth; the
  prepass's normal is the interpolated vertex normal, which leans off the faces of coarse smooth-shaded meshes, and a
  ray from a face turned from the sun under a normal turned toward it enters its own object; asked once a step hits), so
  convex objects never darken themselves. A step occludes when it lies between 2 mm and `0.02 m + 0.005 d` (its view
  distance `d`) behind the face the depth buffer holds under it (that face's own plane again: exact for planes at any
  angle, so a ray rising off a floor at a grazing sun never reads the floor as an occluder); steps more than two pixels'
  footprint in front of that surface along the view end without the plane (which gives up contact shadows from surfaces
  seen nearly edge-on). Steps are interpolated in clip space and judged one at a time (reading four steps' depths together
  cost 10-20% more in registers than the overlap saved), the start's own neighborhood without a read.
  They are offset by the fixed blue-noise tile (shifted apart from the disk's turn), not by the frame; the dither this
  leaves where a hit depends on whether a step lands within the thickness (a contact shadow's far edge, rays passing
  behind an object seen from the camera) is taken by the mask's blur, whose radius becomes half the step's length on
  screen (1-4 pixels) where a march hit, passed behind a surface by more than the thickness or passed near an occluder (a
  surface standing off the start's own plane toward the sun by more than the thickness: the pixels beside a contact
  shadow's edge whose own marches missed, which would stay fully lit between blurred neighbors); hits fade over the
  march's last 40%, from half the shadow distance to all of it, and within 5% of the screen's edges. The limit every screen-space method has: contact shadows come from every opaque surface of the depth
  prepass, also from mesh renderers whose `CastShadows` is off, and from nothing off screen or hidden; transparent
  surfaces neither cast nor receive them. `GPU.SceneRenderer.ContactShadows`; the GPU-driven comparison draws them.
- **Stable cascades** (`Strata/Renderer/ShadowCascades.h`: `ShadowCascades::GetLayout` and `GetSquare`;
  `SceneRenderer::LayOutShadowCascades` and `FindShadowCasters`), the industry's standard cascaded shadow maps: the
  cascades depend on the frame's view alone, so a turned or moved camera's first frame shows its final shadows, equal to
  the pixel to a fresh renderer's at that view (`GPU.SceneRenderer.ShadowCascades`). Nothing is read back: Strata 0.7.0 fitted
  the cascades to the receivers a readback of the prepass depth saw, and wave 8's holds made them sharpen over a second
  after a turn; both went in 0.8.0, and with them the cause of the Physics Playground's ball-shot jumps (a ball near the
  camera re-cut the slices). Rules, in order:
  - **Splits by distance:** the quality's `RendererQualitySettings::ShadowCascades` slices (3 at Low, 4 at Medium, 5 at
    High and Ultra) from the near clip to the light's `ShadowDistance` `D` (`ShadowCascades::GetSplit`). The last four (all
    of fewer, `c_SharedCascades`) share `[c_SplitStart, D]` (1.5 m, at most `D / 2`; never from the near clip, whose lens
    would move every split; 1.5 m ends the first of them where 0.7.0's fit to a person's view did, so thin casters a few
    meters away keep its finest texels) with the light's `CascadeDistribution` as the logarithmic share (0.9 by default: at
    80 m 5.76, 13.93 and 32.68 m; Low's three at 80 m 7.5 and 24.51 m), the first of them at most `c_MaxFirstSplit` (7.5
    m: at 200 m 7.5, 25.66 and 68.01 m, where the share alone would end the first cascade at 9.7 m and coarsen the nearest
    shadows enough that curved surfaces a step from the camera under a grazing sun showed its texels as stripes). Capping
    it by its sphere's radius as well (7 m) was measured and left out: at 70 degrees and 200 m it ended it at 4.9 m and drew
    4.9-7.5 m with the next cascade's 3.4 times coarser texels, which changed the penumbrae there (the showcase's shot 5:
    the edges of the sun patches on its far wall moved by a pixel or two). **The fifth cascade** (High, Ultra) comes
    before them, from the near clip to `c_SplitStart`, nearer where its sphere would exceed `c_MaxNearRadius` (2 m;
    `GetRadiusLimit`, the lens's alone, so a turn never moves it: at 8192 texels 0.45 mm to 1.5 m at 60 degrees, 0.49 mm
    to 1.4 m at 70), so what lies within arm's reach gets texels near 0.7.0's fitted ones while the four keep theirs: wide
    views center the next cascade's sphere at its far end, so it keeps the four's first sphere and texels (the grass
    blades 4-6 m away keep theirs), and the ones after it are the four's. Each slice from the second on starts at the band
    before the previous split (`CascadeBlend`; the second's band, the last tenth of [1.5 m, its split], is a little
    narrower than the four's first's).
  - **Spheres:** each cascade covers the smallest sphere around its slice of the view, centered on the view axis where the
    slice's near and far corners are equally far, or at its far end where they cannot be (wide views: 1.178 times the split
    at 60 degrees and 16:9, 4-8% under the corners' centroid sphere of 0.6.0), radius rounded up to 1/16 m. Its size depends
    on the slice and the lens alone, never on where the camera looks, so a turn changes no cascade's size or texels.
  - **Texel snapping:** the square covers the sphere by `c_FilterReachTexels` (33, the filter's reach) and the texel the
    snapping moves it, on each side (`WorldPerTexel = 2 r / (size - 68)`), centered on a corner of the whole texels of
    absolute light space, in double (`GetSquare`): it moves texel by texel with the camera, so a shadow stays where it lies
    while the camera moves (a slow strafe measures 0.014% of blocks on the flicker meter, as the unshadowed scene's edges
    allow; squares on the spheres' centers crawl at 0.20%). Its depth range is the sphere's toward the casters
    (`FarZ`, `SphereNearZ`; `GatherShadowDraws`).
  - **Containment:** shaders select cascades with `SelectShadowCascade(viewDepth, position)` (`Include/Shadows.slang`; the
    only selection: never by depth alone): from the first cascade whose split lies beyond the depth, the first that holds
    the position 33 texels inside its square (the last one to its edge, as 0.6.0) and in its depth range. Every point of a
    slice is held by its own cascade; the test keeps positions the normal offset moved off a square from reading outside
    it. A band blends into the next cascade only where that one holds the pixel. The debug view selects alike.
  - **Resolution** is bought with the maps' size, per quality level (`ShadowResolution`), and at High and Ultra with the
    fifth cascade: High `AutoFine` (4096 below 1440 rows, 8192 from them), Ultra 8192, Medium 0.6.0's 2048 (its costs),
    Low 1024. At 2160 rows, 60 degrees and 8192 texels (80 m) a texel spans 0.54 screen pixels at each split, 0.83 at 1 m
    (four cascades: 3.1), 2.3 at the second cascade's near end (1.35 m) and about 1.4 at the near end of the later ones
    (0.6.0's 2048: 2.2 at every split). The shadows debug view over the look-dev shots at 3840x2160 and High measured a
    median of 0.77 times 0.7.0's fitted pixels per texel (finer), and nowhere coarser than four cascades; coarser than
    0.7.0 where its fit had crowded a few receivers: the Physics Playground's and Third-Person's high editor views (0.57
    and 0.31 to 0.96, still under a pixel), the showcase's shot 5 past a door post 0.3 m away (0.88 to 1.48, p90 1.24 to
    2.09; four cascades: 2.28 and 9.93) and its macro shot of what lies within 0.5 m at 30 degrees (1.24 to 8.35; four
    cascades: 15.3; no shadow edge shows in it). The cost is memory: five 8192 layers take 1.25 GiB, with about 106 MiB
    of depth ranges beside; in time the 100,000-cube 4K perf case redraws every cascade in 2.81 ms at High (four
    cascades: 2.49; 0.7.0's fit at 4096: 2.68; the near cascade's clear, depth ranges and casters cost the 0.32 ms) and
    0.36 ms at Medium (1.80: the fit spread all four cascades over the grid; the spheres hold only its near part in the
    first ones).
  - **Caching:** the cascade cache's keys hold the camera, the light and the boxes (`PrepareShadowCache`), so a moving camera
    draws its layers again (their squares moved, and the casters' levels of detail follow the camera) and a still one keeps
    them (TAA's jitter is in the projection, which the keys do not hold). Squares moving texel by texel keep the visibility
    feedback: on feedback frames every cascade gets the slots of every caster the feedback saw, and the last cascade holds
    every caster of every receiver.
  Stats: `SceneRendererStats::Cascades` (each slice's near, far and texel size); `editor.perf`'s and every
  `viewport.capture` result's `renderStats.cascades`. Tests: `Renderer.ShadowCascades` (the layout alone),
  `GPU.SceneRenderer.ShadowCascades` (turns and changes against fresh renderers, the strafe, the ball, both paths; the
  turns and both paths with four and five cascades). The look-dev's `tp.live.turn90` shots (TAA, `.fxaa`, `.off`) turn
  the Third-Person camera a quarter turn in 34 steps and capture the four frames right after it, `.later` and
  `.later.off` a second on (the attract mode's camera drifts: compare two builds frame for frame).
  The CPU path's draw key (`Renderer/SceneDrawKey.h`, shared by the cascades' and the point and spot lights' lists) gives
  the cascade three bits: a cascade beyond them would draw into another's layer.
- **Costs** (look-dev A/B against cc9524a1, three interleaved pairs, medians, the samples' scene cameras with TAA; RTX
  5090, after the wave's perf pass): at 3840x2160 0.7.0's High, which drew contact shadows, `GPU.ScreenShadows` is
  0.35-0.52 ms (mask, contact shadows, blur and 0.7.0's fit's reduction, which went with the stable cascades) while `GPU.Opaque` loses the filter; at 1920x1080
  Medium it is 0.06-0.10 ms. Timed apart (temporary timers) at 4K in 0.7.0's High in the Third-Person view: the evaluation 0.20 ms (the disk's taps, then the range cells'
  loop; pixels in a blend band sample two cascades), contact shadows 0.20, the two blur passes 0.10 (the blurred pixels'
  taps: writing only changed pixels saved nothing), the reduction 0.02. Measured and not kept: gathering the range cells
  four at a time (5-16% slower in registers), the reduction beside the mask's passes (graphics and compute work on one
  queue do not overlap). The comparisons take level 0 by LOD (`SampleCmpLevelZero`): sampling the
  array with zero gradients made the evaluation cost 2.2-2.4 times as much. `PerfGPU.Renderer.ScreenShadows4K*` and
  `ShadowRedraw4K*` (provisional) measure it on 100,000 shadowed cubes.
- **Transparent surfaces** are not in the prepass: `Forward.frag`'s transparent and glass variants call
  `SampleDirectionalShadow`, the same filter per pixel, without the blur (and without contact shadows). A change to how
  the sun's shadow reaches surfaces changes both.
- **The shadows debug view** (`SceneRenderOptions::ShowShadowView`; the editor's `debugView: "shadows"`) measures how fine
  the sun's cascades are where the receivers are. Its metric is screen pixels per shadow texel: for each pixel the scene
  drew, its camera-relative position is reconstructed from the depth through `InverseViewProjection`, it and its view
  distance `d` select its cascade as the shading does (`SelectShadowCascade`), and the ratio is the cascade's texel size (`CascadeData::Parameters.x`)
  over a screen pixel's world size facing the camera at that distance, `2 d / (Projection[1][1] * rows)` (`2 /
  (Projection[1][1] * rows)` for orthographic views): independent of the surface's orientation, so it compares with the
  shadows audit's numbers. About 1 or less is as fine as the screen; 2.2 at every split was 0.6.0's 2048-texel cascades at
  2160 rows. `Include/ShadowView.slang` computes it once for both users: `Overlay/ShadowView.frag` colors receivers
  (green at most 1, yellow 2, red 4 and more, linear in stops; a checker of the texels where they span more than about
  1.4 pixels; darkened by the sun's shadow, 0.4 + 0.6 times the visibility of the frame's mask at SRV 23 (white without
  one), so the view shows where the shadows fall on the texels; white cascade edges; hatched blend bands; a gray veil
  where no cascade covers a surface, the sky darkened),
  and `Debug/ShadowViewStats.comp` counts every pixel as sky, uncovered surface or a cascade's bin of an eighth of a stop
  over [1/16, 16) pixels per texel (`RenderData::ShadowViewCounts`, 1,040 bytes, shared-memory counts flushed with one
  atomic add per non-empty entry and group). Both run in `GPU.Overlays` with the overlays' frame constants, and only in
  frames that show the view: its pipelines and buffers are made by the first such frame, its binding sets (which name the
  depth) are released with the targets, its counts' buffer and the ring of `c_GPURecordCount` readbacks stay with the
  renderer, so a capture's counts survive the release of its targets.
- **The wireframe and culled debug views** (`SceneRenderOptions::ShowWireframe`, `ShowCulled`; the editor's `debugView:
  "wireframe"`, `"culled"`; `SceneRendererGeometryViews.cpp`) show what the frame drew and what it left out, drawn into the
  output texture in `GPU.Overlays` with the overlays' frame constants, after the tints and under the other overlays. The
  wireframe replays the frame's own draws with `Pass::Wireframe` scene pipelines (non-solid fill, the batch's culling and
  winding, so mirrored instances keep theirs, depth tested against the frame's depth with `SetJitteredDepthBias`, blended in
  `WireframeColor`): the GPU-driven path's view buckets with the arguments its culling wrote (`DrawGPUView`), or the CPU's
  opaque batches, then the transparent batches both paths draw on the CPU; the mesh vertex shaders (skinned ones for skinned
  instances) and `Scene/Wireframe.frag`, which tests the level-of-detail fade's mask as the prepass does and reads no
  texture. The replay leaves `DrawCommands` as the frame counted them. It needs the device's non-solid fill mode
  (`GraphicsDeviceInfo::SupportsWireframe`): without it the frame reports why and draws no lines. The culled view boxes the
  mesh renderers in the frustum that culling left out, over everything (no depth test): by their size (`CulledColors[0]`,
  boxes grown to `RenderData::c_CulledViewMinPixels` across their diagonal, a cube's edges about 3.5 pixels) and, on the
  GPU-driven path, by occlusion (`[1]`: hidden now and not drawn by the first phase; `renderStats.occludedProxies` counts
  every proxy the second phase found hidden, so while the camera moves it includes the ones the first phase drew once
  more because the previous frame saw them, boxed from the next frame). Each path records them where it decides, so the
  boxes are its decisions, not a second guess: the CPU's extraction into `m_CulledProxies` (uploaded at the overlay),
  `Scene/Cull.comp`'s counting passes into `u_CulledViewList` with `u_CulledViewArguments` as the draw's indirect arguments (`CullConstants::CulledView`; the cull
  layout binds both every frame, one entry long while the view is off, and the branch is uniform). An entry is the proxy's
  index and the reason above `c_CulledReasonShift`; `Overlay/CulledView.vert` draws a box per entry from the scene copy's
  proxy records, one draw per reason so crossing lines of two colors do not depend on the GPU's recording order. Frames
  without the views record nothing of them; their resources are made by the first frame that shows one, apart from the
  GPU path's two one-entry buffers the cull layout binds.
- `SceneRenderer::GetShadowViewStats()` (`ShadowViewStats`, `Strata/Renderer/ShadowView.h`) is the newest frame whose counts
  came back (2-3 frames late, never waited for: `Render` resolves them at its start, `ResolveShadowViewStats` for tools
  that wait without rendering, as `viewport.capture` does beside `ResolveGPUStats`): per cascade its layout (the frame's
  `SceneRendererStats::Cascades`: slice from its near end, blend band included, to its split, and texel size), its bins,
  pixels, median, 10th and 90th percentiles (the first bin where the cumulative count reaches the fraction, at its
  geometric center) and pixels at 4 or more; the same over every covered pixel. `ShadowView::Summarize` is the one
  summary the GPU tests compare a CPU histogram with (`GPU.SceneRenderer.ShadowView`).

### Local light shadows

- Rect lights (`RectLightComponent::CastShadows`, records of `c_LightRect`) are six-view lights here, as point lights: the
  cube's faces around the face's center. Every range test of their views (the far plane, the CPU's caster query and test,
  the GPU culling's `CullLocalShadowView::Light.w`, the change tracking's grid, reach and followed bounds) takes the light's
  bounds, its range from the face plus the face's half diagonal (`GetShadowSphere`: receivers and casters lie that far from
  the center), never `PositionRange.w`; the near plane keeps the range's rule. So a light's size is part of its views' key
  (changing Width or Height redraws them; Intensity, Color and Units redraw nothing). A face whose four corner rays (the guard
  band's) all lie behind a one-sided light's plane is not needed (`LocalShadowView::Needed`): no receiver the light lights
  selects it, so it is never drawn and its tile is only cleared, to the far plane (`m_LocalShadowClears`,
  `ClearUnneededLocalShadowTiles`, on either path before the views; `ClearedTile` names it); a ceiling panel draws five
  views. The face keeps its tile (the spec's D6.2 gave it none), so a one-sided panel holds six tiles of the atlas's budget
  for five drawn: a turn that makes the face needed again draws it first into the tile it holds, and until then it reads
  unshadowed from its cleared tile while the light stays complete (its fade is not restarted). The clears are placed with
  the tiles, before the atlas exists: `ResetLocalShadows` drops them with the views, so a frame whose atlas cannot be made
  (or that falls back to a smaller one) clears no tile (`SceneRendererSpecification::MaxLocalShadowAtlasSize` makes tests
  refuse an atlas). The guard band holds the area filter's reach,
  `RenderData::c_AreaShadowReach` (an eighth of the tile) plus the normal bias's, so a rect light's tile has about a quarter
  fewer texels per degree than a point light's of the same size. Without it the taps clamp to their own face: a blocker just
  beyond a seam leaves the receivers before it fully lit (S4 of `GPU.SceneRenderer.AreaShadows`: a 0.18 step at the seam,
  0.006 with the band). At most `RenderData::c_MaxAreaShadowMasks` (4) rect lights
  hold a shadow at once (each takes a layer of the area shadow masks while it does, fading out included; `RankLocalShadowLights`):
  one holding a shadow keeps it while it ranks among the first four rect lights in view, else it fades out; a new one takes a
  place only when one is free. So no light ever switches filter, and a fifth waits. `SceneRendererStats::AreaShadowTiles`
  (`editor.perf`'s `areaShadowTiles`, the Scene view's statistics) counts the tiles they hold: six each, a face not needed
  keeping its cleared tile. Their filter, depth ranges, back faces and masks: "Area lights".
- Point and spot lights cast shadows with `CastShadows` (off by default, so scenes saved before it render as they did), with
  `ShadowBias` and `ShadowNormalBias` (texels of the light's tiles) and `ShadowFilterRadius` (texels, at most 8). A renderer
  gives tiles of one D32 atlas (`RendererQualitySettings::LocalShadowAtlasSize`: 4096 texels, 64 MiB; made with the first
  shadowed light it draws, released with its render targets, `GetLocalShadowAtlas`) to the shadowed lights in view that
  matter most, as many as `Quality.MaxShadowedLocalLights` allows (4, 16, 64, 256 by preset; the setting's ceiling
  `RenderData::c_MaxShadowedLocalLights`, 4096) and the atlas holds at 128-texel tiles in seven eighths of its area (about 37,
  149 and 597 point lights in a 2048, 4096 and 8192 atlas, six times as many spot lights): a spot light one perspective view
  (at most 80 degrees each way from its axis), a point light six, a cube's faces, which the shader picks by the major axis
  toward the pixel. The light and view buffers grow with the frame's lights and views (`EnsureBufferCapacity`), and the
  GPU's culling takes a batch's first view in 16 bits of its mode (`GetLocalShadowCullMode`), so one frame may draw
  thousands of views (a capture of 200 point lights draws 1200).
- **Importance** (`SceneRenderer::GetLocalShadowImportance`): the projected size of the light's range `r / (d - r)`,
  saturating at 10 where the camera nears it and rising to 20 at its center (the lights around the camera first, the
  nearer the more), times the square root of its luminous intensity (the record's color times intensity, as luminance).
  Lights holding a shadow rank as if they mattered a quarter more (`c_LocalShadowKeepRatio`), so a light near the cut
  does not trade places every frame; the order their tiles are fitted in is the previous frame's, a light moving up only
  past one it matters a quarter more than. A light that loses its rank while in view keeps its tiles and fades its
  shadow out, then gives the tiles back; one that leaves the view loses it at once (it lights nothing the view shows).
- **Tiles** are 128 to `RendererQualitySettings::LocalShadowMaxTile` texels (1024 at Medium, at most the atlas) from a
  quadtree (`ShadowAtlasAllocator`, a bit per free node per level), each light's sized by its range on screen with
  hysteresis; while they do not fit seven eighths of the atlas, the least important lights' tiles step down first, in
  rounds (`FitTileSizes` with an area budget). A light whose tiles change size keeps sampling its old tiles until its
  views are drawn into the new ones (`LocalShadowView::DrawnKey.Tile` holds them, `CommitLocalShadows` frees them), so a
  resize never blanks a shadow; the eighth kept free is its room. Changes run shrinks first (largest first), then new
  lights (at their size, else a smaller one), then grows; at most two lights are between sizes at a time
  (`c_MaxLocalShadowTransitions`) where lighting updates are spread, and a light the atlas has no room for keeps its size
  (or waits, if new) instead of the atlas being laid out again. `SceneRendererStats::LocalShadowRequested`,
  `LocalShadowLights`, `LocalShadowFading`, `LocalShadowTileSizes` (the first 64 by rank) and `LocalShadowSizeCounts` (how
  many have each size) say what a frame chose; the Scene view's statistics and `editor.perf`'s `renderStats`
  (`localShadowRequested`, `localShadowLights`, `localShadowFading`, `localShadowTileSizes`, `localShadowTileSizeCounts`)
  show them.
- Views are cached like the cascades: a view is drawn again only when its key changes (the light's position, direction,
  range and cone, its tile, its guard band), when what casters are drawn with changes (`LocalShadowContent`: the scene's
  GPU copy's tables and deferred proxies, the geometry pool's content, the texture table's entries while materials are
  alpha-masked, read through `TextureTable::GetEntryVersion` so renderers of one scene decide alike), or when a proxy
  whose bounds before or after its change reach the view changes. A grid of the lights' reach (cells twice the median
  range, sorted again only in a frame with changes whose lights' reach or cell size differ from the grid's; lights or
  bounds spanning more than 64 cells are tested without it) finds the lights a change can reach. Most changes pass a
  light without testing its views: a drawn view keeps a box no change that reaches it misses
  (`LocalShadowView::DrawnBox`: its range's box cut by the planes that face along an axis, so a cube face keeps the half
  before it), a light the box of its views no change has reached yet (`LocalShadowReach`), and the boxes are compared
  without a branch per side (`BoxesTouch`: which side fails first is as good as random there). A caster that keeps
  moving on the ground thus costs one comparison per lamp around it once the views it reaches wait to be drawn: the
  boxes of the views that look up lie above it. A change to a view's test changes its box with it
  (`GetLocalShadowChangeBox`). The bounds of every proxy within a light's range are recorded when its views are drawn,
  so even a caster's first move redraws only the views it reaches. At most 4,096 proxies are followed per light the
  quality shadows (`MaxShadowedLocalLights`, counted as at least 16: 65,536 at Low and Medium, 1,048,576 at Ultra);
  beyond, the following starts over, and until every view is drawn again within one following, a change of any proxy not
  followed (even one far from every light) draws every view again. The camera is not part of a view's key: the matrices
  that draw and sample a tile are made relative to the frame's camera in double from what the tile was drawn with, so a
  light that moved keeps its old shadow until its views are drawn again.
- `SpreadLightingUpdates` (on by default) draws at most `Quality.LocalShadowViewsPerFrame` views per frame (12, 12, 24,
  48 by preset): views without content first (a light casts nothing until all its views hold content; in the lights'
  order, a light's views together), a quarter of the budget to the views with content that waited longest
  (`SceneRenderer::c_LocalShadowAgedShare`), so none starves while nearer lights change every frame (at a budget of one
  view a frame, that view takes the place only when it waited longer than the view without content the budget would take
  otherwise), and the rest by frames waited times importance. A light that gains a shadow fades it in once all its views
  hold content, one that loses it fades it out as fast, by the time since the renderer's previous frame
  (`SceneRenderOptions::AdaptationSeconds`, which tests set): over `SceneRenderer::c_LocalShadowFadeSeconds` (0.2 s) and
  at least `c_LocalShadowFadeFrames` (8) frames, so a fade lasts as long at 240 Hz as at 60 and a shadow changes by at
  most an eighth a frame where frames are slow (`SceneRendererStats::LocalShadowFadingIn` counts the lights still fading
  in). Off (renderers of single images: the editor's capture renderer, which also draws the project's picture at the
  quality of the view it shows, and the thumbnails' renderer with a 2048 atlas, 16 MiB), every view that is not up to
  date is drawn in the frame, every light takes its size at once and nothing fades; captures and the project's picture
  still count views left pending as incomplete. `CacheLocalShadows` off draws every view of every shadowed light every
  frame (the perf tests' worst case), and nothing fades. `SceneRendererStats::LocalShadowViewsDrawn` and
  `LocalShadowViewsPending` say what a frame drew and left waiting, `LocalShadowFindMs` what deciding it took of the
  main thread (within `ExtractMs`).
- Which views a frame draws is the CPU's decision on both paths (`FindLocalShadowCasters`: `RankLocalShadowLights`,
  `PlaceLocalShadowTiles`, `TrackLocalShadowChanges`, `ScheduleLocalShadowViews`, then one job per drawn light: a sphere
  query of its range, then the exact tests per view on the CPU path); what each view draws is decided twice
  ("GPU-driven path"). The views draw in `GPU.Shadows` with `Scene/LocalShadowMesh(Skinned).vert` (perspective, no
  pancaking) from `RenderData::LocalShadowData` (scene set SRV 13, a slot per light: six camera-relative matrices, the
  tiles, the biases and the light's strength); a redrawn tile is first cleared by a quad at depth 0, since a clear would
  also clear the cached tiles. The forward passes sample the atlas (SRV 8; the shadow passes bind a dummy) through the
  cascades' comparison sampler, 16 taps kept inside the tile (`c_LocalShadowPoissonDisk`, turned per pixel by
  `LocalShadowSampleRotation`'s interleaved gradient noise, fixed as the sun's filter's is: nothing that needs TAA), for
  lights whose `LightData::SpotAngles.z` names their slot plus one: the CPU path writes it with the frame's lights through
  a table by light record, `Scene/LightCompact.comp` from the renderer's slot table per light record (light-culling SRV 21).
  The depth bias moves the lookup toward the light and the normal bias off the surface, both in texels at the surface's
  depth. A light behind a surface without a clear coat (N.L <= 0, where `EvaluateLightWeighted` adds nothing, glass too)
  is skipped before its shadow's taps.
- Cost: the views drawn (none in a still scene), their casters' culling (a sphere query per drawn light on the CPU, or the
  GPU's tests per view), and 16 comparison taps per pixel for each shadowed light in front of it. The main thread's
  share (`FindLocalShadowCasters`, `LocalShadowFindMs`) grows with the lights and with the proxies that changed in the
  frame: `PerfGPU.Renderer.LocalShadows256LightsUltraMoving1kFind` measures it under Ultra's 256 lights with 1,000
  casters moving every frame (wave 8's target: 0.5 ms), beside the 256 lights' whole frame with every view drawn and
  with all of them cached (`LocalShadows256LightsUltra*`).

### Lighting

- **Energy compensation** (`PBR.slang`'s `GetSpecularEnergy`): GGX's single-scattering lobe reflects only its directional
  albedo `E = x + y` of the light (the BRDF table's scale and bias of F0 summed: the lobe's albedo for F0 = 1); the rest
  scatters again between the microfacets. The specular light is multiplied by `1 + F0 (1 / E - 1)`, exact for F0 = 1 (the
  lobe then reflects everything) and less for colored metals, whose further bounces absorb `1 - F0` each. The factor
  (`SurfaceData::SpecularEnergy`, `ClearcoatData::SpecularEnergy` for the coat's lobe of F0 0.04) is computed once per pixel
  from the table fetch the surface setup of `ShadeLitSurface` makes, and multiplies direct light's specular term
  (`EvaluateLightWeighted`, `EvaluateClearcoat`), image light's split sum (`IndirectInputs::SpecularColor`), the coat's
  reflectance, and what glass reflects in `TransmitLight` (what passes through is what it does not reflect); the forward pass
  reads it through `GetFrameSpecularEnergy`, as `GetHorizonFade` through `GetFrameHorizonFade`, which return 1 where a
  capture turned them off (`SceneRendererSpecification::SpecularEnergyCompensation`, `HorizonFade`: the bits of
  `FrameConstants::CaptureSwitches`, 0 in every other frame, a uniform branch). Image light's
  diffuse keeps `1 - SpecularColor` (diffuse gets what specular leaves); direct light's keeps `1 - F`, as the compensation
  adds under 0.5% to a dielectric's reflection. A white metal in a white furnace reflects the whole sky at every roughness
  (0.31 of it at roughness 1 before; `GPU.SceneRenderer.Lighting`'s furnace cases): check every shading change with them,
  and with the look-dev furnace (`lookdev.furnace`, Tonemapper None, so the PNG's decoded values at the sphere centers are
  linear).
- **Rect lights keep their energy as the other lights do** ("Area lights"): diffuse gets what the specular lobe's
  Fresnel-weighted albedo leaves (as image light's), the highlight takes the BRDF table's reflectance and
  `GetSpecularEnergy`, a coat covers both with its directional reflectance. `GPU.SceneRenderer.AreaLights` checks a floor
  against the analytic form factor (within 0.08% measured) and a white furnace under a light filling the sky (diffuse and
  coated surfaces within 1.3%; metals short by the fit's own error, "Area lights").
- **Specular anti-aliasing** (`PBR.slang`'s `WidenRoughness`, `SceneRendererSpecification::SpecularAntiAliasing`, on by
  default, `MaterialParams.z`): a highlight narrower than a pixel lands on some pixels and misses their neighbors, so
  normal-mapped and curved surfaces sparkle at 4K and as they move. The shading normal's change across the pixel is a spread
  of normals within its footprint, so the lobe is widened by its variance: `alpha^2 += min(2 x 0.25 (|dN/dx|^2 +
  |dN/dy|^2), 0.18)` (`c_SpecularAAVariance`, `c_SpecularAAMaxKernel`, the cap keeping silhouettes and seams from turning
  matte). GGX stays normalized, so the highlight keeps its light and spreads it over the pixels it covers. `main()` widens
  the base's roughness and the coat's (with its own normal) before shading; the glass variant's transmission blur takes the
  widened one; the prepass writes the same widened roughness into the surface target (`ST_PREPASS_SURFACE`), so
  screen-space reflections trace the lobe the forward pass shades. **The derivative rule:** derivatives are taken only of
  values computed from the primitive's own interpolants and its material's textures, in control flow uniform over a quad
  (branches on the material's flags only), before any `discard`: a quad belongs to one primitive, which both draw paths
  draw with the same vertex module, so they stay pixel-equal (`GPU.SceneRenderer.GPUDriven`'s "Lit materials"). A flat
  surface without a normal map has zero derivatives and keeps its roughness exactly. `GPU.SceneRenderer.Materials` checks
  that a bumpy sphere's highlight variance halves and its light stays within 15%.
- **F0 from the IOR** (`MaterialGPU::GetDielectricF0`): a dielectric's reflectance at normal incidence is `((n - 1) / (n +
  1))^2` with `n = clamp(IOR, 1, 3)` (water 1.33: 0.02006, 2: 0.111, 1: 0), written on the CPU into
  `MaterialData::Absorption.w` (the layout stays 144 bytes; both paths read the same buffer). 1.5 and values that are not
  finite give the literal 0.04: the formula's 0.040000003 would move every default material by a rounding, so materials at
  the default shade bit for bit as before. `ShadeLitSurface` forms `f0 = lerp(Absorption.w, albedo, metallic)` once
  (`SurfaceData::F0`, which `EvaluateLightWeighted` reads; the split sum's `IndirectInputs::SpecularColor` follows), and
  `TransmitLight` alike; the clear coat keeps `c_ClearcoatF0` (a coat is 1.5 by definition). The glTF importer already
  reads `KHR_materials_ior` into `IOR`, so imported values count without a re-import. "The furnace keeps a dielectric's
  light at every IOR..." checks a white dielectric at 1, 1.33, 1.5, 2 and 3 (1.000 at center and rim) and a black one's
  reflectance against the split sum read back (within 0.05%).
- **Highlights of sized sources** (`PBR.slang`): a source of angular radius theta spans the half maximum of a GGX lobe of
  `alpha_s = tan(theta) / 1.287` (`2 sqrt(sqrt(2) - 1)`: the reflected angle per alpha where GGX falls to half its peak), and
  the lobes of the surface and the source combine about as variances add, so the distribution takes `sqrt(alpha^2 +
  sourceAlpha2)` with `sourceAlpha2 = max(alpha_s^2 - c_MinRoughness^4, 0)` (the smallest roughness's own spread is
  subtracted, so a mirror shows the source at its size). Only D widens (`GetLobeAlpha`): the visibility keeps the surface's
  alpha, as masking belongs to the microsurface, and D stays normalized, so a larger source lowers the peak without adding
  light. The term is a constant per light, no derivative (the derivative rule holds). With 0 the shading is the point
  light's bit for bit. The sun: `RenderData::GetSunLobeAlpha2(DirectionalLightComponent::ShadowSoftness)` (shown as
  **Angular Diameter**, 0 to 10 degrees, active with and without shadows), written by `CollectLights` into
  `FrameConstants::ReflectionParams.w` (after `RenderFrame` assigns the vector whole, so a frame never shades with the
  previous frame's disk) and passed by the sun's `LightSurface` call to `EvaluateLightWeighted` and `EvaluateClearcoat`.
  0.53 degrees adds 8.81e-6 (a mirror's lobe 1.77 times as wide, roughness 0.06 30% wider, 0.18 0.4%), Overcast's 10
  degrees 0.0046 (a soft glow instead of a pin dot). A source's size changes its highlights only, never diffuse light,
  shadows or culling. `GPU.SceneRenderer.Lighting`'s "A sized sun..." measures a white mirror sphere orthographically (projected
  area maps to reflected solid angle as `d omega = 4 dA / R^2`): the half-peak cone is 4.97 degrees at 10 (5 expected) and
  0.265 at 0.53 (0.143 for a point), and the light at 5 and 10 degrees agrees within 1%.
  Point and spot lights: `SourceRadius` (meters, 0 to `PointLightComponent::c_MaxSourceRadius` 2, default 0: a point) rides
  in the record's `Source.x` and `LightData::SpotAngles.w` on both light paths ("Render scene"), and the light loop computes
  `GetSourceLobeAlpha2(radius, distanceSquared)` once per light after its attenuation test: a sphere spans `sin(theta) =
  radius / distance`, so `alpha_s^2 = sin^2 / ((1 - sin^2) 1.287^2)`, with `sin^2` at most 0.5 (a surface touching the bulb)
  and the same `c_MinRoughness^4` subtracted. A radius of 0 returns 0 before any arithmetic (one compare per light).
  Nothing else reads the radius: range, culling, the local shadow views' keys and the diffuse term are unchanged, so a
  changed radius re-records the light (an upload) and redraws no shadow view. Authoring rule: the bulb's or flame's real
  radius (a lantern 0.03 to 0.06 m, a fire pit's flames 0.2 to 0.3 m), never more: a larger value widens and dims the
  highlight. "A point light's source radius..." checks a mirror plane's half-peak area against the bulb's mirror image,
  the light kept on a distant bulb, a matte surface and the shadow atlas unchanged.
- **The horizon fade** (`GetHorizonFade`): a normal map can turn the reflected vector into the surface, where image light
  would show the surface's own underside. Image light (probes, sky, screen-space reflections, through the specular
  occlusion) is multiplied by `clamp(1 + R . Ng / 0.25, 0, 1)^2` with Ng the geometric normal (facing the viewer), reaching
  0 about 15 degrees below the surface; the coat takes its own. Direct light has its own `NoL`. Smooth surfaces without a
  normal map reflect above their surface and are unchanged.
- **The indirect light's seam** (`Include/IndirectLight.slang`): the forward pass fills `IndirectInputs` once per pixel
  (`GetIndirectInputs` in `Scene/Forward.frag.slang`: the split sum's reflectance, the reflected direction, the geometric
  normal, the occlusions, the probes, the screen-space reflection, the sky's share and its two cube reads), and the base's
  indirect light is `ComposeIndirect(GatherIndirectDiffuse, GatherIndirectSpecular)`, keeping 0.7.0's four forms
  (`ST_INDIRECT_PROBES`, `SCREEN`, `SKY`, `AMBIENT`) bit for bit; the clear coat follows. Streams add fields at the end of
  the struct and change their own gather (wave 8's plan: the specular gather is `reflections`', the diffuse gather
  `radiance-cascades`').
- **History** (the rule, in full): lighting on the screen keeps no history from frame to frame. Screen-space effects
  (ambient occlusion, reflections, the sun's mask, the area lights' shadows) resolve their noise within the frame, so a
  single image is final and a cut changes nothing; only the temporal anti-aliasing blends frames, and it keeps its own
  history per renderer. The one exception is global illumination's field (wave 9; "Global illumination", History): its
  probes live in the world, and each blends what its turning rays saw into what it holds. That history is world data, not
  the screen's: it never reads a previous image, it follows the renderer's frame count and the scene's changes (never the
  clock), the same frames give the same field to the bit, a frame without GI keeps the old expression bit for bit, and
  still images wait for it to settle (`GlobalIlluminationSettled`). A new effect that needs frames to converge keeps its
  history in world or probe space the same way, or resolves within the frame.
- **Lighting debug views** (`SceneRenderOptions::LightingView`, `SceneLightingView`; `R/SceneRendererLightingView.cpp`) show
  and measure the scene's light, so a lighting change is checked against numbers rather than by eye. The forward pass reads
  the view from `MaterialParams.y` (a uniform branch, nothing when 0): **Lighting** shades every lit surface with albedo 1 and
  no emission (unlit ones as they are), **Indirect** keeps only the image light (sky, probes, screen-space reflections) and
  drops emission, **AmbientOcclusion** returns the occlusion that darkens indirect light (material times screen, before
  multi-bounce), **Albedo** writes the base color; the last two are *value views*: written without the pre-exposure (a
  sunlit scene's 2^-19 would make an albedo of 0.03 subnormal in half floats), without fog and what glass transmits.
  **Luminance** keeps the lit image. **Specular** and **Diffuse** keep one kind of light: the lights' highlights and image
  light's reflections (the coat's included), or the lights' and image light's diffuse light (global illumination's field
  included), without emission, fog, aerial perspective or what glass transmits (`IsLightKindView`); frames without them shade
  with the old expressions to the bit, as branches on the uniform view select whole expressions, never weights multiplied
  in (a multiply would let the compiler fuse differently). **Clusters** is a value view: the lights the pixel's light
  cluster lists (what its shading walks, lit surfaces or not), written as a share of the cluster's capacity
  (`ClusterGrid.w`, the overlay's `ClusterCapacity`), drawn by the overlay as bands of the luminance view's colors (none, 1,
  2-3, 4-7, ...; the counts stop at the capacity, so the legend lists the bands up to a full cluster's:
  `GetClusterLegendBands`, `GetClusterLegendName`), so its statistics' `value` reads shares of the capacity. Lighting, Indirect,
  Specular and Diffuse go through exposure and tone mapping as the image does; for the
  value views and Luminance, `Overlay/LightingView.frag` replaces the finished image, first among the overlays (the motion
  view is skipped with one), from the frame's own HDR target (never the temporal history, which would blend values of
  earlier frames): occlusion as gray, albedo with luminances below `c_AlbedoLow` (0.03) mixed 0.7 toward the low mark and
  above `c_AlbedoHigh` (0.85) toward the high mark in diagonal stripes, luminance as EV100 bands (`log2(nits) + 3`, one EV
  wide from `LightingViewColors::LuminanceFirstEV100`, 12 colors), in `SceneRenderOptions::LightingColors` (the editor
  sets them from theme tokens).
- **Statistics** (`GetLightingViewStats`, `LightingViewStats`): every frame of a view `Effects/LightingViewStats.comp`
  counts the HDR target into group-shared histograms added to a buffer (`LightingViewStatsData`: EV100 in quarter-EV bins
  from -8 to 24 for surfaces and the background apart, the value views' values in 64 bins, the albedo's pixels outside the
  range), copied into a ring of three `BufferReadback`s with the frame's render count, view and sun illuminance, and polled
  by `ResolveGPUStats` (frames later, never waited for but with `wait`): percentiles walk the cumulative histogram
  (linear within a bin), `SunIlluminance` is the directional light at the ground (its color is after the atmosphere)
  times the cosine to the zenith, `SkyIlluminance` pi times the irradiance map at +Y times the sky's intensity (or the
  constant ambient), and `SunToSkyRatio` their ratio on flat ground, before shadows. Statistics older than the view's
  choice are never returned; `SceneRendererStats::LightingViewPending` says none arrived yet. `HDROutput` frames shade with
  the view but measure and replace nothing.
- **History and exposure:** a change of the view resets the temporal history; while a value view shows, automatic
  exposure holds the pre-exposure it had (`ChoosePreExposure`'s `hold`: settled, readbacks not looked at), entering and
  leaving one starts a new epoch of the exposure's readbacks (none metered around the switch is followed), and leaving one
  jumps the adaptation, so the lit image returns at once.
- **Cost:** nothing without a view (no pipeline, buffer or pass; `HasOverlays` asks for the output texture only with one);
  with one, a 16x16-group pass over the image and a fullscreen draw in `GPU.Overlays`. The pipelines stay once made (the
  capture renderer releases its targets after every picture), the statistics buffer and readbacks (about 4 KB) go with the
  targets on `SetViewportSize(0, 0)`.

### Area lights

- **Rect lights** (`RectLightComponent`, Lighting): a Width x Height rectangle in the entity's X-Y plane, shining along
  -Z (both ways when `TwoSided`), its size times the entity's world scale. `Intensity` is the face's luminance in nits, or
  with `Units` Lumens its power (`AreaLights::GetLuminance`: `L = P / (pi A)`, halved for two faces, A the face's area in
  the world). `Range` windows the light from the face: `(1 - (d^2 / R^2)^2)^2` with d the distance to the face's nearest
  point (`AreaLights::GetRangeWindow`), never its falloff, which the form factor holds. The record
  (`RenderLights::MakeAreaRecord` from `AreaLights::MakeRecord`) keeps the transform's X axis, makes the normal
  perpendicular to X and Y on the transformed -Z's side and AxisY `cross(AxisX, normal)`, so a mirroring parent lights the
  front as its unmirrored twin does; a degenerate transform, a face under `AreaLights::c_MinSize` (1 mm) or no intensity
  or range is not drawn. Editor: the create preset "Rect Light", the ceiling lamp's icon, a gizmo of the face's outline,
  a stroke along the normal (both ways when two-sided) and the reach sphere where ranges show (an icon far away). A scene
  lit only by rect lights needs no preview light (`SceneRenderer::NeedsPreviewLighting`).
- **The CPU reference is the contract.** `Renderer/AreaLights.h/.cpp` (stage 0 of the `area-lights` stream,
  `Renderer.AreaLights`) is the shading in float, operation for operation as `Include/AreaLights.slang` runs it, and
  `GPU.SceneRenderer.AreaLights` renders planes under rect lights for every roughness of the fit's tests, views from the
  normal to 87 degrees off it, metals, dielectrics, coats, glass, blended surfaces, two sides and lights across the
  receiver's horizon, and compares every pixel with `AreaLights::Shade`: within 1.21e-3 relative and 1.21e-3 of the peak
  (measured; the half-float target rounds to 4.9e-4, the rest is the GPU's divisions and its sampler's weights in the
  BRDF table), allowing where the light changes faster than the rasterizer's placement of a pixel (1/256 of a pixel).
  A change to the shading changes both, and the test.
- **Shading** (`ShadeAreaLight`, entered from the forward pass's cluster loop for lights of type `ST_LIGHT_RECT` and
  above, the same for every pixel of a light: point and spot lights never enter it). Only the forward shaders' forms with
  `ST_AREA_LIGHTS` (`Scene/ForwardAreaLights.frag` and the transparent and glass ones, each also with global illumination's
  field: `Scene/Forward*AreaLightsField.frag`, `PipelineKey::Field` beside `AreaLights`; separate binaries rather than a
  specialization constant, so that the others stay the shaders of before, instruction for instruction) hold it, and a
  renderer draws with them in frames whose scene has a rect light anywhere, lit or not (`RenderLights::GetTypeCount`:
  every `RectLightComponent` with a world transform, unlit and inactive ones too; `PipelineKey::AreaLights`, both paths
  alike; `SceneRendererStats::AreaLightShading`, `editor.perf`'s `areaLightShading`). The forms cost more even where no
  rect light reaches, since the driver compiles the rest of the shader differently: an unlit rect light added to the
  showcase costs its opaque pass 2.7% at Medium (shots 2 and 3, interleaved A/B; the frame 0.1-1.1%; the branch compiled
  into every frame measured 3.1-6.6% on shot 2 and the look-dev room and overview). That they shade those surfaces
  differently is not shown: the pictures with and without such a light differ only where two sessions of one build differ
  without any rect light (shot 3 without AA by two specks, 2,048 pixels, by up to 117 codes; TAA's shots 2 and 3; FXAA's
  pictures equal). So neither a light's intensity nor its activity switches the forms (a sign flickering to nothing
  would switch that cost with it): only the first rect light added or the
  last removed does, and that frame compiles the area forms of the forward pipelines it draws, on the main thread
  (6.3-7.1 ms for the one opaque pipeline of `GPU.SceneRenderer.AreaLights`' scene, first in its process, then 0.6-0.8 ms
  for the next renderer's; the release notes' Known issues). Scenes without rect lights: the A/B against main is within
  its noise (-0.8% to +0.2%) and the look-dev pictures of the Showcase and LookDev projects equal main's but for those
  whose own repeats differ.
  Diffuse is the face's exact form factor: the face clipped at the receiver's horizon (each stretch of its outline under
  the horizon closed by an edge along it), then the vector form factor of what is left along the normal (the sum of the
  edges' `IntegrateEdgeVec`, each edge's term `cross(d_i, e_i) / (|d_i| |d_i+1|)` with the exact edge `e_i` from the axes,
  so small or far lights keep float precision; `AreaLights::FormFactorClipped`). The clipless form the course proposes,
  the table's horizon term for a sphere of the same vector form factor, is exact only while that sphere's cap is above the
  horizon: it was 2.4% off for faces above the horizon and up to 0.21 of the vector form factor's length for faces the
  horizon cuts, and it lit faces wholly under the horizon a little. The highlight is the share of the GGX lobe the face's
  part above the receiver's horizon covers under the fit's inverse transform (layer 0 at the widened perceptual roughness
  and `sqrt(1 - NoV)`): the face is cut at the receiver's horizon with the same clip (the corners' heights from before the
  transform, which is linear), then transformed, and the table's horizon term cuts it at the transformed horizon
  (`AreaLights::ClipToHorizon`). The fitted lobe reaches under the receiver's horizon on the viewer's side (its transform
  lifts those directions over the transformed horizon), where GGX has nothing: without the cut each light drew a second,
  faint image of its face there (a ring on the far side of a chrome ball, up to 0.134 of the lobe for a face just under
  the horizon at grazing views, 0.0055 on the ball), and faces the horizon cuts got the lobe's part under it (their errors'
  median at roughness 0.25 0.039, now 0.0053). With the cut a face under the horizon gives exactly 0, one sinking under it
  fades out continuously, and faces wholly above are shaded as before, bit for bit (`Renderer.AreaLights`' horizon cases,
  `GPU.SceneRenderer.AreaLights`' "under a surface's horizon"). The covered share is then times `F0 dfg.x + dfg.y` from
  `u_BRDFLut` (the engine's own integral, so rect, punctual and image light agree on energy) and `GetSpecularEnergy`. The
  clear coat adds a third evaluation at its roughness and normal and covers the base by `Strength (0.04 coatDFG.x +
  coatDFG.y) SpecularEnergy`. Glass weights diffuse by `1 - Transmission`; probe captures (`MaterialParams.w`) evaluate no
  lobe. Behind a one-sided face, on its plane, under the receiver's horizon and beyond Range: exactly 0. Camera-relative: the CPU path subtracts the
  center in double, `LightCompact.comp` in float, as for points; the axes are directions.
- **The table** (`Renderer/LTCTable.inl`, written by `Tools/ConvertLTCTable.py` from selfshadow/ltc_code at 31e5e96b,
  `fit/results/ltc.js`, value for value; BSD 2-clause with a third condition, citing Heitz, Dupuy, Hill and Neubelt,
  "Real-Time Polygonal-Light Shading with Linearly Transformed Cosines", ACM TOG 35(4), 2016, and for the clipless form the
  2016 course "Real-Time Area Lighting: a Journey from Research to Production" (Hill, Heitz): `ThirdPartyNotices.md`):
  two layers of 64 x 64 RGBA32F texels in one `Texture2DArray` (`Renderer::GetAreaLightTable`, 128 KiB per device,
  written in `Renderer::Init`'s command list, so it holds its values before any frame), scene set SRV 56. Shaders read it
  with `Load` and bilinear weights of their own (`SampleAreaLightTable`, four loads a lookup): linear filtering of 32-bit
  floats is an optional device feature, and a sampler's 8-bit weights would be too coarse. `Include/AreaLights.slang`
  declares the table, the shapes and the shading only under `ST_AREA_LIGHT_SHADING` (the forward pass); the clipped form
  factor, the nearest point and the window take plain values, for passes without the scene set.
- **The fit's error** (the reference's, documented, not a defect of the port): the fitted lobe keeps part of itself under
  the horizon at grazing views, which the cut at the horizon takes away (so a face that also covers the horizon's far side
  gets that much less than GGX gives: 0.935 of GGX's 0.973 for a wall panel the plane cuts at roughness 0.1 seen 87
  degrees off the normal), and puts more than GGX near the mirror direction there. Fitted lobe times magnitude against
  GGX's quadrature, median and 95th percentile of the relative error: roughness 0.25: 0.022 and 0.52; 0.5: 0.072 and 0.81;
  0.75: 0.053 and 0.68; views within 53.6 degrees of the normal stay under 3% median (`Renderer.AreaLights`). In the
  renderer: a rough-ish metal floor's highlight (roughness 0.3) holds 0.934 of GGX's light over the face; a white metal
  under a light filling the sky reflects 0.912 (roughness 0.3) and 0.918 (0.6) seen 78 degrees off its normal, 0.98 and
  0.94 at 60 degrees, and all of it at roughness 0.05 and 1 and seen along the normal. The polished floor's mirror image
  has its half-peak edges within 0.17 pixels of the face's mirror image at 1920 x 1080.
- **Shadows** (`Include/AreaShadows.slang`, `SampleAreaLightShadow`; the views: "Local light shadows"): percentage-closer
  soft shadows from the light's six views at its face's center, filtered with the light's own size. In the cube face that sees
  the receiver (the normal and depth biases as point lights'), the atlas's **depth ranges** (`u_LocalShadowRanges`, scene SRV
  57: R32_UINT cells of 4 << level texels, nearest and farthest packed as the sun's, levels up to an eighth of the largest tile,
  6 at Medium and High's 1024, 7 at Ultra's 2048; built by `Scene/LocalShadowRanges.comp` and its `Downsample` form over the
  frame's drawn and cleared rect light tiles, in `GPU.Shadows` right after either path drew the views; made with the atlas by
  the first frame that shadows a rect light, released with it, 5.6 MB at a 4096 atlas, `LocalShadowAtlasBytes` counts them)
  classify it: every cell lit (its nearest no nearer than the receiver's plane over it, a texel more for the footprints that
  straddle two) or too far for its own blockers' penumbra (the kernel for the cell's nearest depth) to reach the receiver:
  lit; every cell's farthest beyond the plane: umbra; both without a comparison. The search starts over the reach (the kernel
  for blockers at the near plane, clamped), at the level that holds it in 5 x 5 cells, and is read again at finer levels while
  the nearest blocker that reaches the receiver lets one hold the smaller region (at most three times), so the blockers'
  depth at a contact is the contact's: their mean (cells weighted by their overlap with their own reach around the receiver,
  continuous as it moves) gives the **kernel**: the light's two half axes projected into the view through the receiver's ray,
  times `(z_r - z_b) / (z_r z_b)`, each column clamped to the reach. It is exact for the image's linearization: a rectangle
  light's shadow is filtered by a parallelogram, long along a strip light, foreshortened in the faces that see it edge-on.
  Each tap stands for a point of the face (its lattice coordinates) and looks three times along the **path** from that point
  to the receiver (`GetAreaShadowPathReference`: the tap's offset in the kernel's own units, through the columns' inverse,
  over the lattice's reach is the path's spread (z_r - z) / (z_r z) there, and NDC depth is affine in 1 / z; the path is made
  deeper by the receiver's biases scaled to its depth, so a face the path crosses at the kernel's depth lies nearer), each
  look also against the **receiver's plane** (affine in the image), kept from half the receiver's depth to its own: what lies
  beyond the receiver along a ray shadows nothing, which keeps curved receivers where the light grazes them and the background
  from shadowing a receiver. At the tap, an occluder nearer than the path blocks it; an occluder beside every path, such as a
  wall rising beside a floor point, is farther than the path there and blocks nothing (with the plane alone the Cornell box
  showed a band along every wall and the back wall's foot, 0.40 of the light). At two thirds of its offset
  (`c_AreaShadowMiddleTap`), an occluder nearer than the path blocks it where the surface the first look saw is nearer than
  the path there too: the path entered a solid whose face continues between the looks (the near face of a wall under its
  top), not passed behind an occluder's silhouette. At a third (`c_AreaShadowNearTap`), an occluder nearer than the plane
  blocks it where it also lies within the face's reach (nearer than the path from the face's farthest point through the look:
  between some point of the face and the receiver) and deeper than the path at the kernel's depth: solid blockers just above
  the receiver (a sphere's or a post's foot), not a wall rising beside it (the Cornell box's back wall beside the red wall
  read 0.19 dark with the plane alone) nor the blocker the kernel was made from counted again as solid down to the receiver. The first two
  looks compare from one gather of the atlas (`CompareAreaShadowTwice`, the linear clamp sampler s8), as do the near look's
  two tests. One depth per texel cannot tell a solid's hidden lower part from the space under an overhang, so every rect
  light view is drawn a second time with the winding reversed and no depth bias (`Pass::LocalShadowBack`, both paths, from the
  same draws or culled buckets) into the **back faces' atlas** (`EnsureLocalShadowBackAtlas`: a D32 atlas of the atlas's size,
  the same tiles; scene SRV 60 and the masks' t60; made with the ranges, released with the atlas; a new one is cleared to the
  far plane, which reads as no back face, and the views holding content are drawn again). Where the light's center does not
  see the receiver (the tent found a blocker) each tap then looks **inside solids** (`GetAreaShadowInside`): ten points of its
  path from half its offset toward the receiver, each at 1 / sqrt(2) of the one before
  (`c_AreaShadowInsideLooks`, `c_AreaShadowInsideFirst`, `c_AreaShadowInsideRatio`), blocked where the point lies, texel by
  texel of a gather, behind a front face the view sees and before the back face behind it (by the receiver's biases: a
  receiver the view sees from behind is its own back face); an open surface (no back face) counts as nothing where nothing
  closed lies behind it in the same texels. The back atlas holds the nearest back face of any mesh, not the one of the
  surface the front atlas saw: behind a single-sided plane facing the light with a closed box beyond it the space between
  them counts as the box's inside, so under the plane's edge, where the center does not see the receiver, its penumbra reads
  darker than without the looks; a double-sided mesh's back pass culls nothing and writes its fronts, so its inside is never
  found (neither is measured: no test or shot has such content). That closed the light beside the Cornell box's tall box,
  where only its lower part blocks the paths and they cross its corner in 3% to 8% of their offset. Under a texel of kernel the
  sun's four-tap tent filters; from one to two texels a lattice of `c_AreaShadowTapsPerFilterTap` (2) times
  `ShadowFilterQuality` taps (a golden-ratio rank-1 lattice over the face, shifted per pixel by the blue-noise tile's far
  shifts (17, 43) and (43, 17)) takes over; nothing turns with the frame. Taps and cells whose rays leave the center behind a
  one-sided light's plane are left out (no path from the face meets what they see: the lamp's housing, the ceiling), and so,
  always, are taps standing for points of the face behind the receiver's own plane (`IsAreaShadowTapAboveHorizon`): the
  shading takes none of their light, and their paths lie behind the plane. A receiver whose plane has the light's center
  behind it (the side of a post that sees a strip light's far part) is not seen by the views, and what they show nearer than
  its plane lies behind it (its own solid): the classification and the comparisons with the plane read that as a blocker (a
  false umbra with blotches of light: a reviewer's `lookdev.rect.strip`). Such a receiver skips both
  (`EvaluateAreaShadowBeyondCenter`): each tap of the face's part in front of the plane marches its path from the whole
  reach (the columns scaled together, so the offsets stay on the paths) toward the receiver, `c_AreaShadowBeyondLooks` (11)
  looks each `c_AreaShadowBeyondRatio` (1 / sqrt(2)) of the one before, blocked where the view shows a surface nearer than the
  path's point but beyond the plane (`CompareAreaShadowTwice` at the two references). S13 of `GPU.SceneRenderer.AreaShadows`:
  a slab's side 0.3 m in front of a strip's center reads the reference exactly with nothing in front of it, and with a bar
  in front within the reach 0.12 off on average, 0.29 at worst; a blocker the receiver's own solid hides from the center is
  not found. The light's strength (its fade) mixes the result toward lit. **Opaque surfaces** read **masks**
  (`Effects/AreaScreenShadows.frag`,
  `RenderAreaShadowMasks`, in `GPU.ScreenShadows` after the sun's): per shadowed rect light in view (at most four:
  `SceneRendererStats::AreaShadowMasks`) the filter at every prepass pixel within the light's bounds on screen (the pass's
  scissor, grown by the blur's reach), with a blur radius of 0.35 of the penumbra's half-width in pixels as the sun's, then
  `Effects/ScreenShadowsBlur.frag`'s two passes in their `ST_AREA_SHADOW_BLUR` form (`Effects/AreaShadowsBlur.frag`: radii up
  to 16 pixels, the sun's 8) into the light's layer of an R8 array (scene SRV 59; a 1 x 1 dummy without masks). The light
  buffer's `SpotAngles.w` is a rect light's layer plus one (the CPU path writes it with the slot, the GPU-driven path packs it
  in the top byte of the slot table, t21, which `Scene/LightCompact.comp` unpacks). The masks and two RG8 scratch targets
  (66 MB at 3840 x 2160) are made by the first frame with one and released with the render targets. The ranges and back faces
  are made by the first frame in which a rect light holds tiles, before its shadow has faded in and before it has a mask: the
  views drawn then need them too (a renderer's first frame has no time to fade by, and views drawn before the ranges existed
  kept ranges never built: `GPU.SceneRenderer.AreaShadows`, "drawn before its shadow fades in"); new ranges are built for the
  views holding content as well. A frame whose masks, ranges or back faces cannot be made draws its rect lights unshadowed
  (reported). Transparent surfaces filter per pixel, without the blur.
  The last masked light's evaluation (`GetAreaShadowEvaluation`) marks every pixel that compared depths.
  Measured (`GPU.SceneRenderer.AreaShadows` and `.AreaLightCornell`, both paths alike to the code): the Cornell box's floor
  seen from under its ceiling within 0.073 of the reference at the grid's points outside the penumbrae and 0.129 inside them
  (the spec's 0.03 and 0.1); over the whole floor that view sees, 1.33% of the pixels more than 0.1 off and 0.03% more than
  0.3, 0.45 at worst (without the looks inside solids 0.110 and 0.129, 1.77% and 0.23%, 0.64 at worst: a lighter band on the
  floor beside the tall box's foot, between the box and the red wall). What is left: the outer edge of the sphere's penumbra
  reads darker (the near look counts space under its overhang as solid), and light still passes the tall box's corner at
  its foot, where the paths cross the box in less than the looks' spacing (up to 0.45 of it: 9 of the map's 30,142 pixels
  more than 0.3 off). The red wall's penumbrae (the tall box's shadow, seen from the front) read up to 0.185 darker than the
  reference at their outer edge and up to 0.078 lighter inside, which L4's steps, taken where the reference is flat, do not
  see. A light whose tile halves (512 to 256 texels, S10's dolly) draws its penumbra 8.9% narrower (0.503 m against 0.552 m,
  the reference 0.578 m; the spec's 5% is not met); the frames that still sample its old tiles keep the old width. Most of
  the change is the biases, which are SampleLocalShadow's, in texels of the tile: the same dolly measured 3.8% with no
  depth or normal bias, 4.7% with the depth bias alone, 6.7% with the normal bias alone and 10.4% with both doubled.
  A side whose plane has the light's center in front of it but that a blocker hides from the center reads umbra (S14: the
  slab's side under the bar reads 0 where the reference is 0.65 to 0.89): a cell blocks only where it is nearer than the
  receiver's plane over the whole cell, which a steep receiver's plane across a coarse cell never allows, so no blocker
  is found and the tent alone reads the bar. Counting cells nearer than the plane anywhere over them read that side within
  0.074 on average (0.30 at worst) but counts a sloped receiver's own surface, and was not measured on the other cases.
  Looks at more points cost more: six
  from a quarter of the offset measured 1 ms less in `PerfGPU.Renderer.AreaShadows4` but left the strafe's flicker above the
  sun's. No step between
  neighbours beyond 0.016 where the reference is flat; a wall's
  penumbra under a 1 x 0.5 m light within 0.063 of the reference and 8.4% wider (the spec's 0.12 and 25%; with the path's
  crossing at the kernel's depth and the plane at a third of it alone 0.167 and 38% narrow); a 6 cm post's shadow 5 mm behind
  it 2.0 cm wide (the reference's 1.2 cm: the spec's two shadow texels are not met, the blockers' depth comes from cells
  holding the post's lower part), 1 m on within 0.031 of the reference (that shadow is 15% deep, where its 10-90% width, the
  spec's measure, turns on a few hundredths: 0.132 m against 0.090 m); the Cornell box's back wall in the 0.3 m band under
  its ceiling light's plane as the reference (0.21 off without leaving out the taps behind the plane), its back wall beside the
  red wall within 0.016 where the reference sees the whole light; a blocker
  0.3 m under a 2 m light gets 16% of the reference's width: the **reach clamp**, the known limit of very wide penumbrae (a
  blocker within about a third of the receiver's distance of a large light); in the Cornell box 45% of the fully lit pixels
  still reach the taps (the spec's 30% is not met: by walls and corners geometry nearer than the receiver lies within its own
  reach); a strafe across the Cornell box's penumbrae without anti-aliasing measures 0.060% of blocks and 0.83% at their
  99th percentile on the
  flicker meter, the sun's widest soft shadows in the same room 0.062% and 0.84% (with the row's taps alone rect lights
  measured 0.092% and 1.46%, hence the factor 2); the masks' grain in a still penumbra (RMS from the 9 x 9 mean) 0.0024
  against the sun's 0.026. **Cost**: `PerfGPU.Renderer.AreaShadows4` (a room seen whole at 3840 x 2160 and High, four rect
  lights casting shadows over it, their views cached) measured 8.65 ms on the GPU, 7.3 ms of it the masks
  (`GPU.ScreenShadows`: about 1.7 ms per masked light, against the 0.2 ms review correction 1 estimated; cutting it, by
  classifying more lit pixels out or running the looks inside solids only near a blocker, is left for later), of which the
  looks inside solids take 1.9 ms; the entry first measured 2.18 ms in frames whose
  ranges had never been built (the classification read an unfilled texture). The machine ran on its temporary memory,
  so it and `PerfGPU.Renderer.AreaLights8` (1.27 ms) are `Provisional` until the reference machine measures them.
- **Light surfaces** (`LightSurfaceComponent`, Lighting, a tag): the emissive mesh that shows an area light's face, which
  `lighting.makeAreaLight` tags when it makes the panel a light (a child Rect Light on its emitting face, `auto` judging the
  face on the mesh's bounds times the panel's world scale; a second call finds the light: "already a light"). The light lights
  the room and its highlight is the panel's reflection, so the passes that would count the panel's emission again leave it
  out: `RenderProxyFlags::LightSurface` (bit 7) on the proxy and `c_InstanceLightSurface` (`ST_INSTANCE_LIGHT_SURFACE`, bit 2)
  on its instances (a tag change is a proxy change: the shadow caches redraw the views it reaches). Each pass below does it in
  a form of its shader that only frames with a rect light run (`PipelineKey::AreaLights`, `m_AreaLightsFrame`), so a scene
  without rect lights runs the shaders it always ran, byte for byte, and renders the same pictures. The prepass
  (`ST_PREPASS_LIGHT_SURFACES`) writes `c_SurfaceLightMarker` (-1) as the surface target's metallic factor, and both SSR
  tracers (`ST_SSR_LIGHT_SURFACES`) trace nothing from such a pixel and keep a hit on one, or beside one within the drawn
  texels its color's fetches blend (the bilinear footprint, and the spatial tracer's blurred level's at its corners: else a
  bright outline rings the panel's image), with its confidence but no light (the probes' and sky's specular is replaced by
  nothing there, the area light's highlight stands for the reflection); reflection probe captures draw its emission as 0,
  lit or unlit (`ST_AREA_LIGHTS`); area lights' views leave it out on both paths (`FindLocalShadowCasters`; on the GPU,
  `CullShadowAreaViews.comp` through `CullLocalShadowView::Parameters.w`, run instead of `CullShadow.comp` when a frame has a
  rect light's view), point, spot and sun shadows keep it.
  It never hides the mesh or leaves it out of the prepass, picking or the GI's occupancy. Until area lights reach the GI the
  voxelizer keeps its emission: a GI scene counts the panel's light twice (Known issue). Measured: SSR on and off read the
  panel's mirror image alike on both tracers (`GPU.SceneRenderer.AreaLights`); a capture's mean radiance with the tagged panel
  equals the light's alone (the untagged panel raised it by 355%); a two-sided light inside its double-sided panel lights the
  floor fully once tagged (`.AreaShadows`). A light inside a closed single-sided mesh is not shadowed by it untagged either:
  from inside, its faces are back faces, which shadow views cull.
- **Cost**: setup and the one-sided test, the diffuse integral (four edges), the specular transform and integral (four
  more) and three table lookups (twelve loads: the diffuse horizon term, the lobe's transform and its horizon term) per
  light and pixel; a coat's lobe adds an integral and two lookups (eight loads) on coated materials; probe captures skip
  the lobes. Not measured per light yet (the stream's perf cases come with its stage 3). Memory: the table; every light
  record grew by 32 bytes (`AxisX`, `AxisY`: 128 bytes), and the faces' buffer holds 48 bytes per light uploaded on the
  CPU path and per light record on the GPU-driven one, for every light, rect or not.

### Ambient occlusion

- **Passes** (`R/SceneRendererAmbientOcclusion.cpp`, stage `GPU.AO`, when the Post Process's `AmbientOcclusion` is on):
  `Effects/GTAO.comp` integrates the cosine-weighted visibility over the quality row's slices and steps per side
  (`RendererQualitySettings::AmbientOcclusionQuality`, `RendererQuality::GetAmbientOcclusionSamples`: Low 1 x 4, Medium 2 x 6
  as 0.6.0, High 3 x 8, Ultra 4 x 12; `SceneRendererStats::AmbientOcclusionSamples` reports slices x steps x 2;
  `SetQuality` changes only the push constants) into the raw target, then `Effects/AODenoise.comp` writes the target the
  forward pass reads (scene SRV 11). Both targets are of the viewport's size, R16F where stored (else R32F): 2 x 16.6 MiB
  at 3840x2160, made with the render targets.
- **No history:** GTAO's slice rotation and step offset come from a fixed 4x4 pattern (the 4x4 ordered-dither order
  `IsLODFadeDrawn` uses, two orders of it), never from the frame, so every 4x4 block of pixels holds the 16 rotations once.
  `AODenoise` (16x16 groups over a 24x24 group-shared tile of occlusion, linear depth and normal) resolves the pattern with
  a 5x5 bilateral average whose tent weights (0.5, 1, 1, 1, 0.5) weigh each phase exactly once (depth `exp(-50 dz / z)`,
  normal `max(n.n, 0)^8`), then blurs the result over 5x5 within depth edges (0.6.0's blur). Both run separably (a row of 5,
  then a column of 5, each tap weighed against the pixel it is gathered for): the 5x5 kernels' weights on a surface facing
  the camera, within neighbors' depth differences elsewhere, at 28 taps per pixel instead of 64, so `GPU.AO` at Medium
  costs what 0.6.0's did (1.01 to 1.02 of it on the Physics Playground at 3840x2160). Images are the same with TAA,
  FXAA or none, and two frames of a still view are identical (`GPU.SceneRenderer.AmbientOcclusion`).
- **Radius:** `PostProcessComponent::AmbientOcclusionRadius` (default 1 m) is kept on screen between
  `c_AOMinRadiusFraction` (0.3%, at least 1.5 pixels) and `c_AOMaxRadiusFraction` (12%) of the viewport's height, and the
  world radius follows the clamp: distant creases keep a line, near surfaces cost and look the same at every resolution.
  At a 60-degree field of view the cap keeps the whole metre from about 7 m on; nearer, the radius shrinks with the view.
- **Thin occluders:** a sample below a slice's horizon relaxes it toward itself by `ThinOccluderDecay` (`1 - 0.9^(6 /
  steps)`: the same relaxation per metre at every quality), so poles, fences and plates do not draw dark halos on the walls
  behind them, while occluders wide on screen keep their samples high.
- **Multi-bounce** (`PostProcessComponent::AmbientOcclusionMultiBounce`, default on, `AOParams.y`; also for materials'
  occlusion maps, with or without screen AO): the forward pass multiplies diffuse image light by
  `AOMultiBounce(visibility, albedo (1 - metallic))` (`Include/AmbientOcclusionFit.slang`, `R/AmbientOcclusionFit.h`), the
  light the occluders of the surface's albedo reflect into it; specular occlusion keeps the visibility. The model,
  `x / (1 - rho (1 - x) h(x, rho))` with a fitted bilinear `h`, and its coefficients come from `Tools/FitAOMultiBounce.py`
  (2D radiosity in grooves and trenches, fitted to the reference's conditional means for visibilities from 0.25; its
  docstring says why not the polynomial first planned); `Renderer.AmbientOcclusion` checks the fit against reference
  samples the script writes (`StrataTests/src/Renderer/AmbientOcclusionFitReference.h`). Change the fit only by running
  the script with `--write`.

### Global illumination

Global illumination is world-space radiance cascades over a voxel clipmap of the geometry pool: probes in the world trace
rays through a voxel copy of the scene around the camera, lit by the sun, the sky and glowing surfaces every frame, whatever
the screen shows. No light comes from the screen (no depth-buffer tracing, no previous frame's image). The field keeps a
**history in probe space** (wave 9, History below): every frame the rays turn (a cycle of 32 rotations), and each
probe of the field blends what it saw into what it holds, so the blotches one set of directions leaves average away; the
same frames give the same field, bit for bit, and the history depends on the world and the renderer's frame count, never on
the screen or the clock. The camera inputs are continuous: the voxel levels' blends and the field's fade by distance, the probes' moves
(each level's search reads its own voxels, and the moves blend by the levels' weights: below) and the gather's visibility
point moved toward the viewer. The last made a fence crawl while Chebyshev's bound weighed the probes (its cubed tail turned
the view's turn into whole steps of a thin post's probe weights; 0.247% of blocks against Gate W's 0.10%); the voxels' guard
does not (0.0230% settled, 0.0216% at 3840 x 2160), and without the move toward the viewer the posts' light varied faster
across the screen and crawled more. Built in stages from
`Docs/Plans/Wave8/specs/radiance-cascades-world.md` (its review corrections win over its body); the sources are the
radiance-cascades lab (Daniel Quevedo, MIT: the triangle-box test, the winding steps and the column fill, the emission's
coverage), Akenine-Moller's triangle-box test and, as ideas, Split RC, EggyStudio and creikey's voxel cascades.
**Experimental** (stages 1-4): the voxels, the light with every bounce (High; Low bounces once), the debug views and
the join to shading are built; one probe field around the camera, and the misses `Docs/Plans/Wave8/ReleaseNotes.md`'s
Known issues list with their numbers (Gate W of the spec is not fully met). The probes' visibility and resolution, nested
probe-field levels and local lights follow.

- **The scene's ask and the row:** `PostProcessComponent::GlobalIllumination` (off) and `GlobalIlluminationIntensity` (1,
  0-4; inactive reason "Global Illumination is off"), section "Global illumination"; the quality row
  `Renderer.Quality.GlobalIllumination` (Off, Low, High, Ultra; Off at Low and Medium, High at High and Ultra: Ultra is no
  preset's until it beats High in every look-dev shot; traits line `GPU.RadianceCascades`, the layout's `GetMemoryBytes`). GI runs where a scene asks at a row other than Off, or a GI view
  shows (at the row's layout; at Off the views show High's). Without that, nothing is made (no memory, no stage, the dummy
  SRVs), the forward passes draw with shaders that hold nothing of the field (the join, below) and the image is Strata
  0.7.0's bit for bit; `ForThumbnails()` and `ForBake()` take Medium's row, so no GI there.
  High's and Ultra's costs are measured on the reference machine only (Windows, NVIDIA): Low is the level for integrated and
  Apple GPUs until measured there, and CI's Mac runs no GPU test.

- **Layout** (`R/GlobalIlluminationLayout.h`, `Renderer.GlobalIlluminationLayout`): per quality level the voxel levels
  (High four of 128 x 64 x 128 voxels from 10 cm, Low three of 64 x 32 x 64 from 20 cm, each level twice the voxel size of
  the one before) and the probe cascades (High four from 0.5 m, 16 to 1,024 directions; Low three from 1 m; Ultra High's and
  the near probes, below). Memory per view that runs GI (`GetMemory`, the same at every output size, the frame's work and
  region lists included): 213.1 MiB at High, 279.9 MiB at Ultra (the near probes 66.8 MiB),
  31.9 MiB at Low (the voxels' sub-voxel cells, below, 37.3 and 7.3 MiB of it: 175.8 and 24.7 MiB without them; the
  voxelizer's scratch, a batch of `c_GIBatchVoxels` voxels, 6.8 MiB with the cells; the probes' depth moments 35.2 and 4.4 of them, their spherical harmonics 6.3 and 0.8, the dynamic layer
  of moving objects 3.1 and 1.5, the field's history 30.2 and 3.3: cascade 0's state and its running means in single
  precision, and at High its frame's faces for re-injection, 344 and 296 bytes a probe, and the mover regions);
  `SceneRenderer::GetGlobalIlluminationMemoryBytes` adds the
  scene's material table (4 KiB for 256 materials, doubling as it grows). A frame that wants none releases everything
  (`ReleaseGlobalIllumination`), and so do the render targets' release and a `SetQuality` that changes the row.
- **The clipmap** (`R/VoxelClipmap.h`, CPU, main thread, `Renderer.VoxelClipmap`): per level a window centered on the
  camera (at High the finest level's on a point `c_GIFinestLevelDrop`, 0.8 m, below it, `VoxelLevelLayout::Drop`, with its
  weights: floors and what rests on them lie below the eye, and with the camera at half the height of the owner's 5.5 m
  Cornell box the floor's contacts fell to level 1's 0.2 m voxels, which closed the floor under the sphere's overhang; Low's
  finest level, at full weight only 1.6 m up and down, stays centered, keeping a ceiling 1.5 m above the eye), snapped to steps
  of `c_GIScrollVoxels` (4) voxels, stored toroidally (world voxel `w` at texel `w mod
  dimensions`: a scroll rewrites only the slabs that entered), with a queue of regions and the box of valid voxels. Regions
  and voxel coordinates are relative to an **anchor** (a multiple of 1,024 voxels, kept until the camera leaves its cell by
  1 km on an axis): the same scene voxelizes to the same bits whatever the camera. A scroll queues its slabs (the level is
  valid where the window kept its voxels); a move of a window or more queues the whole window under the cut's budget;
  the renderer's first frame or another render scene (not a clone) starts over. Camera cuts and `ResetHistory` leave the
  voxels alone. The scene's changes come from the render scene's proxy log and the GPU copy's tables: a changed proxy
  queues the bounds its voxels were made with and its new ones; meshes and materials loaded, changed or dropped requeue
  their users; proxies not resident or without their mesh wait (`GIWaitingProxies`) and are queued as they arrive. Each
  frame takes regions in order (changes, slabs, whole windows; level 0 first) while their triangles fit
  `SceneRendererSpecification::GlobalIllumination` (`VoxelizeTrianglesPerFrame` 500,000, `VoxelizeTrianglesOnCut`
  4,000,000 on a rebuild's or a jump's frame; 0: no limit, the renderers of single images), at least one region a frame,
  and lists the GPU's work: regions, work items (instance, mesh slot, submesh, level of detail, flags) and groups of 64
  triangles, in batches of one level that fit the scratch (regions of at most `c_GIMaxRegionVoxels`, 32, voxels a side and
  batches of at most `c_GIBatchVoxels`, two such regions: a quarter of the 64^3 they were, the same cost in the 4K GI
  cases). A frame is pending (`GlobalIlluminationPending`) only while a
  valid box of levels 0-2 misses its window shrunk by two scroll steps (a rebuild or a jump under way), never for a slab,
  a change or a waiting proxy; it is settled (`GlobalIlluminationSettled`) once nothing is left to voxelize and the bounces
  have settled (`GISettleFrames`; Multi-bounce, below).
- **What enters:** indexed, active proxies of the Static arena (meshes of the Skinned arena are left out: characters
  neither occlude nor bounce light; they receive it), opaque and alpha-masked submeshes (transparent and transmissive
  ones are left out); `CastShadows` does not matter. A proxy placed anew is moving: its triangles leave the voxels (its
  old voxels fade out) and the dynamic layer holds it until it has rested (Moving objects, below). Open meshes take
  the coarsest level of detail whose error stays within half a voxel; closed meshes keep full
  detail. Materials reach the voxels as the CPU's means (`RenderData::GIMaterial`: the diffuse albedo
  `BaseColor * (1 - Metallic)` times the base color map's mean, the emission times the emissive map's mean,
  `Texture::GetLinearMean` of the map's smallest level), so no compute pass reads bindless textures and streaming never
  changes a voxel; a material's UV projection does not change its means ([Box-projected texture
  coordinates](#box-projected-texture-coordinates)). Submeshes past the 256th are left out (`GIUnvoxelizedSubmeshes`, logged once), and a closed mesh
  missing any part (past the 256th, past its instances, or cut off by a frame's limits) is voxelized open.
- **Voxelization** (`GPU.RadianceCascades`, `Include/Voxelize.slang`; per batch: the scratch cleared,
  `GI/VoxelTriangles`, `VoxelTiles` dispatched indirectly, `VoxelFill`, `VoxelFinalize`, with explicit UAV barriers
  between them): one thread per triangle transforms its corners through the instance's world rows relative to the anchor
  (`precise`, as `GlobalIllumination::GetVoxelCoordinate` on the CPU; coordinates within `c_GISnapVoxels`, 1/256 voxel,
  of a boundary snap onto it, so faces meant to meet, such as a box's bottom on a floor's top, meet exactly) and writes
  the voxels Akenine-Moller's test says it overlaps (touching counts) into the scratch with buffer atomics only: the key
  by `InterlockedMax` (opaque over alpha-masked, then the larger color code), the unit normal times 256 by
  `InterlockedAdd` (none for double-sided materials, and none into a voxel wholly behind the triangle's plane: a face on
  a voxel boundary faces only the voxel in front of it, and a resting box's bottom, touching the floor's voxels around
  its foot from behind, cannot cancel their floor and side), the emission by `InterlockedMax` and its coverage by
  `InterlockedAdd`. The scratch is independent of the order threads run in, and of how the windows are cut into regions
  (a triangle's size and coverage follow its whole bounds). A triangle whose whole bounds hold more than 64 voxels (each
  axis tested first: a 130 m triangle's product passes 2^31) lists the 8^3 tiles of its region it overlaps for
  `VoxelTiles` (64 threads a tile; a 220 m road triangle would keep one thread busy for milliseconds); when the list
  (32,768 tiles) is full it walks its tiles itself and counts `GITileOverflow`. Glowing voxels add their small
  triangles' share of the face (area over the voxels touched in one layer), so a glowing surface's voxels in a layer sum
  to its area wherever it lies on the grid; the voxel's emission is the brightest triangle's times that share, at
  most 1. A light surface's emission ("Area lights") is voxelized as any emission until area lights reach the injection
  (the `area-lights` stream's stage 4): a GI scene counts such a panel's light twice, once per pixel from its light and once
  through the field.
- **Closed meshes and the fill** (`MeshUtils::IsClosed`, `Mesh::IsClosed`): positions welded by exact equality, every
  directed edge of the full-detail levels meets exactly one opposite edge. A closed mesh whose every submesh is opaque as
  drawn adds winding steps along +y columns (+1 entering, -1 leaving, at the first voxel whose center is above the
  crossing; crossings below a region add at its first layer, so closed meshes below a region join its batch as fill-only
  items), and `VoxelFill` marks every voxel whose sum is not 0 and that no triangle marked as interior (occupancy 1, no
  albedo, no normal): probes inside walls die, sealed rooms stay dark. A closed mesh with a glass or cut-out part is
  voxelized open.
- **Sub-voxel cells** (W10-GI-3; every quality level's layout keeps them, `GlobalIlluminationLayout::Cells`, part of the
  level's cost; `GlobalIlluminationSettings::SubVoxelCells` off drops them, for the tests' comparisons: each level then binds
  an uncounted one-texel placeholder, the zero uint texel a level without cells binds, `ReadGlobalIlluminationVoxels` refuses
  them and the marches read the trilinear occupancy alone): each voxel holds 4 x 4 x 4
  cells (`c_GICellsPerAxis`, 2.5 cm at High's level 0), one bit each (`<renderer>.GI.Cells<l>`, RGBA16_UINT holding two
  words, `PackCellTexel`: RG32_UINT needs the extended storage formats; cell x + 4 y + 16 z, the low word first). A
  triangle marks the cells it reaches by the voxels' own rule at the cells' scale
  (`GetTriangleCells`, `IsVoxelSolidFor`: it reaches into the cell, or lies on one of its faces with the cell behind it;
  coordinates snapped to the cells' grid as to the voxels'). Closed meshes fill at the cells' scale too: the winding
  steps go along 16 lines a voxel column (the cells' centers, offset by `c_CellLineOffset`), each crossing counted once by
  the voxel that holds it, at the first cell whose center is above it, as a signed 4-bit count (eight a word, added with
  `InterlockedAdd`: OR-ed bits lost one of two coplanar crossings, a wall's bottom on a slab's, and left the wall hollow);
  the steps below a region add to its first layer, the column's line's sum and each sub-column's difference from it
  (`AddCellStepsBelow`: the columns along a triangle's edges and where it crosses the region's bottom). `VoxelFill` keeps
  the 16 sums up each column, takes the voxel's own sum again at a voxel no triangle touched, and marks every cell whose sum
  is not 0: a 5 cm slab marks the two cells between its faces, a plane the one layer it passes through, a wall's inside is
  solid to its faces (`Thin walls and a plane keep their shape in the voxels' cells`), and the sealed room's shell is
  watertight at every level and offset with its walls solid between their faces (`GlobalIlluminationRoom`: a six-neighbor
  flood through the open cells from its middle reaches every cell inside and none outside). Alpha-masked surfaces mark
  none (their voxels let most light through). Movers add the cells of the ellipsoid their box holds (`GetMoverCells`: a cell
  is solid where its point nearest the box's center along each of the box's axes lies inside it, so a box thinner than a
  cell keeps a layer every ray across it meets and a round object's cells end within half a cell of its surface; testing
  the cells' centers, a slab thinner than a cell kept only the middle of its layer, where a cell's center lay off its
  middle plane; `Moving objects' cells follow them and leave nothing behind` checks the shape cell by cell and that every
  line across a 1 cm slab meets a cell; none for alpha-masked boxes; the ellipsoid, not the box: a box is a mesh's bounds, and
  with the cell march its corners took the light of the probes around a round object, the audit ruin's moving sphere
  keeping 0.34 of the traced light for its bound of 0.62), the backup restores them, and a fading voxel keeps both forms'
  cells until its fade ends. What they cost the voxelizer: Perf `The global illumination's sub-voxel cells' cost`.
- **The cell march** (W10-GI-4; where the voxels keep their cells: the `...Cells` variants of `CascadeMarch` and
  `FieldReduce`, `ST_GI_CELL_MARCH`, which bind the levels' cells at SRV 67-70; a variant, not a branch, as every
  register the march's loop holds costs every cascade's rays: the same code behind a uniform branch made the march 2.4 ms
  slower at 3840 x 2160): `MarchRayFrom` stops a ray at the first solid cell it enters (`FindSolidCell`: a 3D DDA through
  the cells of the level sampled last, over each step a sample with occupancy, or the one before, opened; it keeps the voxel
  it loaded last from step to step), from its first sample to its interval's end: a last pass at `end` searches the
  stretch after the last sample, which neither the ray nor the parent's ray continuing it from `end` crossed (without it the
  sealed room at Low read 0.0022 of the open room's light at its floor's junctions against the bound's 0.0018). The trilinear
  occupancy sampled every `c_GIStepVoxels` voxels let rays through walls thinner than its tent at grazing angles and
  through coarse voxels a thin wall half fills: the paired rooms' room B read up to 0.0047 of room A's light against its
  bound of 0.0017, the sealed room at Low 0.0040. A ray that starts in solid cells leaves them first (a probe in a wall's
  surface cells, a bent ray's start: as the trilinear march leaves its own sample to the probe's validity). A solid cell
  ends the ray, in its lead-in too (`TakeSolidCell`), taking the light read half a cell of the searched level before the
  cell, no earlier than the ray's first sample, as a run's first sample, by the transmittance it reached the cell with:
  a lead-in is a stretch no other ray covers with light (the guard of a bent ray, of an orphan's and of the top cascade's),
  and rays closed there without light took 5-17% off rooms lit from inside (the glowing closed box's floor 0.88 of its
  emission, bound 0.9). The light at a cell is read from the finest level that holds the point (minimum level 0), whatever
  level the march samples: the cells say where the surface is, and a coarser voxel there holds both sides of a thin wall in
  one radiance (read from the march's level, room B of the paired rooms took up to 1.5 times its bound through level 1's
  voxels on the shared wall). The trilinear absorption stays: cells alone (a march absorbing nothing between them) let
  the paired rooms' walls read 12 nits. `FieldReduce`'s straight ray, whose light the merge replaces where the probe has
  parents, marches without the cells (`MarchRay`'s `cells`): its depth moments gain nothing from a cell-sharp hit (no GI
  case moved), and the cells cost it 0.44 ms at 3840 x 2160. With the cell march the sealed room reads 0 inside at High and
  Ultra on the grid, at most 0.00028 of the open room's light (the nineteen points' mean, Low at a half spacing's offset with
  every bounce) and 0.0036 at its brightest point; the paired rooms' room B at most 0.00019 of room A's at High and Ultra.
  Its cost, against the march without the cells (`GPU.RadianceCascades` at 3840 x 2160, medians of three interleaved
  rounds): the sun room 4.89 to 6.17 ms and the yard 4.83 to 6.15 ms at High, 7.80 to 10.66 and 7.66 to 10.06 ms at Ultra;
  memory 47.0 MiB at High, 10.5 MiB at Low (above). The parents' counts are pipelines (`ST_GI_MERGE_ALL_PARENTS`, the
  merge above), not branches of one: with the cells, one pipeline holding both counts cost 11.7 ms in the sun room.
- **Finalize** writes each level's textures (`<renderer>.GI.Material<l>` RGBA8: linear albedo and occupancy 1, 0.15 for
  alpha-masked voxels; `Emission<l>` R32_UINT: RGB9E5 nits; `Normal<l>` RGBA8_SNORM: the summed normal, w 1; w -1 where
  the sum is shorter than `c_GITwoSidedSum` times the triangles that added (they face against each other: the scratch
  counts them, since a face's triangles touch a voxel once or twice), a **two-sided** voxel holding both faces of a wall
  thinner than it: it will get no light rather than let one side's into the other; also two-sided where triangles face both
  ways along an axis, each within `c_GIOpposedFacing` (0.75) of it, the fewer side at least `c_GIOpposedShare` (a quarter)
  of the more, whatever else adds (a wall's inside and outside in one coarse voxel, with the sunlit ground at its foot,
  summed to a normal facing the room; the scratch counts each axis's triangles facing each way, `c_GIScratchWords` words a
  voxel; summing the normals' components instead made a tessellated sphere's pole and rough ground two-sided, dark, at
  every level); a face's normal goes only to voxels it covers part of or lies on (`FacesVoxel`), never
  to one it touches along an edge (a wall's top edge under a ceiling on the grid turned the ceiling's sunlit top toward the
  room); w 0 where every face touching the
  voxel has it behind (the layer inside a box's faces on the grid); w 0.5 for double-sided materials, whose triangles
  add no normal). The scene layout binds levels 0-2's material at SRV 38-40, the field at 35 and the
  probes' validity at 37 (the black 3D texture without them), and the forward pass's GI constants
  (`RenderData::GIFieldConstants`: the field's origin, size and fade, levels 0-2's windows and valid boxes; zero without
  GI) at b3, a buffer of their own written every frame, not `FrameConstants` fields (Roadmap, open items). Declaring
  fields in `FrameConstants`, though no shader read them, recompiled every shader that includes
  `Include/Scene.slang`, and two passes then make look-dev's repeats of an unchanged view differ: GTAO
  (`Effects/GTAO.comp`; ThirdPerson: a few pixels by one code, and the `ao` view flips the same pixels between two
  values from one capture to the next) and the screen-space reflections (`Effects/ScreenSpaceReflections*.comp`,
  `ReflectionResolve.comp`; the Specular scene: up to 700 pixels, and an exposure 3e-5 EV apart that TAA spreads over
  0.4 M pixels). The C++ struct, the buffer's size and a 256-byte stride, and every other pass, each tried alone, do
  not; main's compile of those two passes repeats exactly. GTAO's inputs are not the cause: with main's constants,
  consecutive captures of every ThirdPerson shot give the same bits of the rasterized depth, the interpolated normals and
  the AO the forward pass reads (temporary `ao` views that showed those bits); synchronization validation
  (`VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true` with the layer forced on the Release editor) finds no hazard on the AO,
  normal or constant resources; and GTAO's SPIR-V reads the constants by access chains only, so declaring the fields
  changes only the struct's type. What differs arises in the recompiled pipelines themselves; not found within stage 2's
  time box (next: run the recompiled GTAO twice over one frame in a test and compare its raw target bit for bit), so
  frame constants a new pass needs check the `ao` view's repeats first.
- **Moving objects** (the dynamic layer: `GI/VoxelMovers.comp`, `VoxelClipmap::EmitMovers`; R5 of the research, the idea
  of a coverage per voxel from the lab's `voxelize_boxes.comp`): a proxy whose placement changed (the transform it is
  drawn with: `RenderScene`'s, which takes `Scene::FindDrawnTransform`) is **moving** until it has kept its place for
  `c_GIMoverRestSeconds` (0.25 s) of the renderer's clock (`StepSeconds`: the wall clock between its frames, at most 0.25 s
  a frame, or `SceneRenderOptions::AdaptationSeconds`), never for a number of frames: the hold of 30 frames this replaces
  left movers out of the voxels altogether, so a moved object's shade and bounce arrived half a second after it stopped at
  60 frames a second, and later at lower rates. Its triangles are voxelized twice only: its old bounds are queued when it
  starts (they leave) and its new ones when it rests (they enter), and it stays in the layer until every level took those
  regions (a budget may spread them over frames), so it is never in neither. Meanwhile each of its submeshes is an
  **oriented box**: the submesh's bounds under the proxy's world transform (`RenderData::VoxelMover`, camera-relative, with
  the material's mean albedo and emission). Boxes, because a box needs no triangle and no winding: a mover costs the same
  whatever its mesh, static proxies' triangles are dispatched for it only in those two regions, at its start and its rest
  (every voxelized proxy's triangles there, as before, in the frames that take those regions), never for its motion,
  and crates, doors and platforms are exact;
  round and hollow meshes are too large (What it cannot do). Each frame the clipmap lists the boxes (at most
  `c_GIMaxMoverBoxes`, 64) and the **bricks** of 8 x 8 x 8 voxels they reach in every level (`RenderData::VoxelMoverBrick`,
  at multiples of 8 voxels of the world, so a mover's bricks stay while windows scroll; at most
  `GlobalIlluminationLayout::MoverBricks`: 512 at High, 256 at Low; a 1 m box reaches about 50 of High's). A proxy past
  either limit is left out whole (`GIMoversLeftOut`: in no voxel until it rests, as every mover was before). The pass runs
  a group of 512 threads a brick, twice a frame: before the voxelizer it **puts back** what the bricks written the frame
  before held (a backup of 12 bytes a voxel, 20 with the cells, so the voxelizer and a scroll see the static voxels alone, and a mover that
  rested leaves a fresh renderer's textures and field, to the byte); after it, it stores what this frame's bricks hold and
  **writes the boxes into the level's own textures**, where they give more occupancy than the voxel has. So every march,
  the sun's walk, the probes' moves and the forward gather read max(static, dynamic) with the reads they had: no second
  texture, no new binding in any shader, the forward shaders and their plain twins untouched, and **no pass, no write and
  no bit of difference while nothing moves** (`GIMoverDispatches` 0). Injection lights the layer's voxels like any others,
  so a mover bounces light and glows in the frame it moves.
  What a box writes (`GetMoverOccupancy`): per axis of the box its share of the voxel's surroundings under a tent two
  voxels wide, multiplied (a voxel's occupancy starts and ends without a kink as a face passes: the box's plain share of
  the voxel alone bent a probe's light once per voxel crossed, second differences of 3.8% of the light beside the test's
  box, 0.53% with the tent); times `1 / c_GIOccupancyGain`, so what a march's sample absorbs is the coverage itself
  (stored as the coverage, a voxel was opaque two fifths of the way in: 5.4%); the box taken a quarter of a voxel smaller
  (`ST_GI_MOVER_INSET`: whole, the soft edge and the marches' absorption, which saturates, read the ground beside a 0.5 m
  box 12.0% dark for the 9.8% of its sky the box hides, and half a voxel smaller 7.2%; a quarter reads 10.1%, and the
  bounce of its sunlit face 1.01 of its static voxels'); voxels more than a voxel inside rise to occupancy 1 over the next
  one (the solid cores the gather's guard reads); a box thinner than two and a half voxels counts as that thick. The voxels
  a face passes through carry its surface (the faces' outward normals by nearness; one layer, so injection's walk toward
  the sun starts beyond what the box itself absorbs), deeper ones are interior, and a box thinner than a voxel is
  two-sided (dark), as thin static walls are. A static voxel that holds a lit surface of its own below the box's occupancy
  (the layer in front of a floor's face) turns into the box's gradually.
  **Where one form takes the other's place, the voxels fade** (`VoxelClipmap::FollowFades`, the shader's `BlendFade`). A
  proxy's triangles' voxels and its box are two forms of it: whole voxels against a box with soft edges, and a probe the
  object covers finds its way out of the one elsewhere than out of the other (20.7% of a point's light 0.3 m from the
  test's box where it stops). The frame a proxy started and the frame its triangles came back each stepped the light
  around it by that difference (26.5% and 26.1% in the test). In both frames the clipmap now starts a fade for the voxels
  the proxy's bounds touch and one beyond (the box's soft edge), per level and brick, where the level was valid
  (`VoxelFrame::MoverFades`). The pass, in a third mode run before anything is put back (the layer of the frame before is
  still in the textures), takes what those bricks show into a slot of the backup, and for `c_GIMoverFadeSeconds` (0.25 s
  of the movers' clock) writes a blend of that and what the voxels hold, today's share easing in. The occupancy is blended
  in the marches' measure (`GetFadeMeasure`: what a sample absorbs, then the solid core; blended as stored, a voxel that
  left stayed opaque while the one that came already was); the surface is blended where both are lit and face alike, and
  otherwise turns from the one kind into the other at a share each voxel has of its own (`GetFadeTurn`: at one share for
  all, an object's whole footprint turned in one frame). A brick that fades again starts over from what it shows, so a
  proxy that moves on while its rest fades steps nothing. Fading bricks stay in the frame's list, without a box's bit,
  until their time is over: `GIMoverBricks` returns to 0 a quarter of a second after the last box left the layer, and
  `GIMoverDispatches` the frame after (that frame still puts back what the last bricks held). The
  slots are the backup's: the frame's bricks keep the first ones, by their order, and fades hold the last. Movers come
  first (fades whose slots their bricks need end at once), a fade never takes a slot the bricks of the frame before still
  hold, and an event that does not fit whole does not fade (it steps, as all did). A fade spreads the forms' difference
  over its time in small steps, not evenly: What it cannot do, below.
  **A new input of what a mover is to the GI** (another shape than a box, an albedo per voxel, a flag) goes into
  `VoxelMover`, which `EmitMovers` hashes (`VoxelFrame::MoversChanged` keeps `GlobalIlluminationSettled` false while the
  layer changes); keeps the bricks a superset of the voxels the shader writes (`EmitMovers` mirrors the shader's reach);
  writes only what the backup puts back (the level's material, emission, normal and cells); and stays continuous in the mover's
  place: `GlobalIlluminationRoom`'s moving props measure it (the flicker measure, and the box's own share of the sky as
  the reference). The layer shapes its values to the marches' rules (the gain, the lead-in's threshold, the guard's core):
  a change to how voxels are read changes the still scenes' bits.
  Cost: nothing while nothing moves. Eight boxes of 0.5 m sliding up to 3 cm a frame in the sun room at 3840 x 2160 at
  High (61 bricks): `GPU.RadianceCascades` read 4.22, 4.21 and 4.24 ms against 4.20, 4.23 and 4.20 ms with them at rest
  in three runs under PerfLock (+0.02, -0.01 and +0.04 ms: less than the blocks' own spread of 0.3 ms lets one tell;
  `PerfGPU.Renderer`'s "Global illumination's moving objects' cost at 3840x2160": one renderer, interleaved blocks,
  medians; at most 0.2 ms was the goal). The blocks hold the steady move: a fade's bricks cost their share of the same
  pass for a quarter of a second, and the frame it starts one more dispatch a level; neither is measured apart. Skinned characters are not in the layer (5c of the spec): they receive the
  field and neither occlude nor bounce.
- **The light** (`GPU.RadianceCascades` after the voxels, every frame; `Include/GIProbes.slang`): `GI/VoxelInject` lights
  every surface voxel of every level (albedo times the sun's illuminance on its normal times a walk toward the sun through
  the voxels the ray crosses, read unfiltered, from its own level up: its own level until the walk has risen
  `c_GISunOwnLevelVoxels` (2) of its voxels off the start along the normal, whatever that level's weight (a coarser voxel
  still holds the surface there: walks from where their level's weight was below one half went dark, a ring on sunlit
  floors at each level's edge that moved with the camera), then switching level where the next one's weight passes one
  half; plus its emission; radiance times `c_GIRadianceScale`, alpha 1; two-sided voxels a dark surface). A voxel of
  the lit layer starts the walk on its face; a solid one `c_GIShadowOffsetVoxels` along its normal from its center, plus `c_GIShadowTiltVoxels` (1.5) times how far
  the normal leans off the axes (`|n.x| + |n.y| + |n.z| - 1`: a slope's voxels stand out of it as a staircase that a walk
  toward a sun low over it crossed, and half its light was lost 20 degrees over it), and no
  solid voxel is ever skipped (a floor runs on under its walls: skipping the floor's own voxels let the sun into a sealed
  room). Solid voxels stop the light, the lit layer passes it, alpha-masked ones attenuate it. A trilinear march with the
  occupancy's gain thickened every edge by a fraction of a voxel: the sun room's patch had 48% of its power; the walk gives
  it within 1% (`GlobalIlluminationRoom`'s "The sunlit patch's voxels hold its power"). `GI/VoxelDownsample` gives each
  coarser level the mean of the finer level's light where that one holds the scene, blended by the finer level's weight
  (coarse voxels close small openings), taking only the finer surfaces that face the coarse voxel's own way (none into a
  two-sided one: the mean carried a thin wall's sunlit outside into the room wherever the finer level fades out). Faces on the grid mark a lit layer in front of them at `c_GITouchOccupancy` (0.05:
  openings on the grid keep their size); a voxel is solid only where a face reaches into it or covers part of one of its
  faces from behind (`IsVoxelSolidFor`, inset `c_GISolidInsetVoxels`): a box's edge that only touches a voxel from outside
  leaves it in the lit layer (marking those solid closed every opening on the grid by a voxel at its edges). The probe
  cascades (D10-D12 of the spec) then run top down: `ProbeValidity` (dead probes inside solids; a probe that a surface
  covers moves off it along the surface's normal, cascade 0's by up to `c_GIFieldProbeMove` (half a spacing: a wall on its
  plane beyond level 0 lies in level 1's voxels, twice as thick), the others' by up to `c_GIProbeMoveVoxels` voxels of their
  cascade's minimum level (the same from every camera: voxels of the finest level holding it doubled the move as the camera went
  away, and the probe's light stepped), stored in its
  validity texel's gba: probe planes on a room's faces otherwise died, and their children took one surviving parent's view
  from metres away, three times the patch's light on one side of the sun room and a fifth on the other; a cascade-0 probe
  still more than half inside a solid after that move is **relocated** (D18.7): it searches its cell for open space,
  `c_GIRelocationRings` (4) rings of the 26 directions `c_GIRelocationStep` (0.1) spacings apart per axis from 0.2 to half a
  spacing, for the lowest occupancy plus `c_GIRelocationRingCost` (0.05) a ring, so a probe inside an object over a contact or
  inside a box beside a narrow gap serves the gather from the open side; deeper than half a spacing it stays dead.
  Cascade 0's move and relocation run per voxel level on that level's voxels alone (world data), and the levels' moves
  blend by `GetLevelWeightWithin`: the levels' blend moved inward by the search's reach (half a spacing), since windows
  snap down and ahead of the camera a level holds no more than the blend's margin. Searched in the occupancy blended by
  the camera's distance, the hard choices (relocate or not, which candidate) flipped as a probe crossed a blend into
  level 1's fatter surfaces, and probes about 5.5 m from a walking camera jumped up to 0.35 m in a frame; now a 2 cm step
  moves one at most 0.021 m and changes its validity at most 0.12 (`Renderer`'s "Relocated probes move continuously
  ..."). So level 0's relocation reaches 5.35 m from the camera at High (2.95 m down and 1.35 m up), and level 1's 0.2 m voxels
  close gaps under objects beyond: no probe enters the yard's car's 0.15 m gap there, whose ground takes its opening's light
  instead: the gather, below),
  `ProbeWeights` (the
  eight parents' trilinear weights times their validity; in field cascade 0 only also times the transmittance from the moved
  probe to each moved parent, `ProbeCascadeLayout::ParentTransmittance`: without it the white furnace's sphere off the grid kept
  0.80 of its light at its center and a strafe's settled view moved 10%, with it 0.94 and 3%; in every cascade it made the
  Cornell box twice as bright), `CascadeMarch`
  (cascades from the top down to 1, a thread per texel, fixed directions, each texel the mean of
  `ProbeCascadeLayout::SubRays` squared rays spread over it: 2 x 2 for the cascades between 0 and the top, whose texels are as
  wide as a room's sunlit patch seen across the room, which one ray caught whole or missed; light front to back with
  transmittance through `Include/GIMarch.slang`, from voxel level 0 for cascades 0 and 1 and level 1 above
  (`ProbeCascadeLayout::MinimumLevel`: the top cascade's rays crossed a sealed 16 m hall's 0.2 m walls in level 2's 0.4 m
  voxels and let up to 0.056 of the open hall's light in); the merge, the bilinear fix (Sannikov's, in 3D with eight parents;
  `Include/GIMerge.slang`): a child's ray of every cascade but the top runs bent from its interval's start to where a parent's
  ray of its direction starts (the parent probe as moved plus the direction times the child's interval end), and that parent's
  ray continues it, so the parallax between a child's line and its parents' lines is gone by construction and the intervals
  chain without a lead-in or an overlap; one parent a ray and frame, chosen in proportion to the weights at the stratum of
  the history's turn (`u_GI.Merge.y`, the turn modulo `c_GIHistoryTurns`, in the radical inverse's order: turn by turn in
  order a still view's running means swung with the cycle and the sun room's settled blocks stepped 2.3% a frame, the
  Cornell box's 5.7%; now 0.17% and 0.47%), from an offset keyed by the probe's place in the world (its index in the
  toroidal storage at its cascade's spacing: keyed by its slot around the camera, a wall's light changed with where the
  camera stood), so the field's history averages the eight; every parent by its weight while the frame's history may hold
  fewer than `c_GIMergeShortFrames` (8) frames (`u_GI.HistoryLimits.x`: after a cut or a light's jump) and, in cascade 0,
  within `c_GIHistoryMoverReach` of a mover: a short history cannot average one parent's choice, and the frame after a
  sun's jump showed one parent's ray alone (the counts are literals in a branch the group takes together: read from a
  variable in one loop they cost 2.4 ms every frame, and since the cell march they are variants of the passes,
  `ST_GI_MERGE_ALL_PARENTS`, as one pipeline holding both counts kept the eight parents' registers every frame: 11.7 against
  6.9 ms for the marches, 6.8 against 6.2 ms for the reduce, in the sun room at 3840 x 2160 with the cells. The renderer
  picks the marches' variant by the frame's `HistoryLimits.x`; the reduce dispatches its one-parent variant over every probe
  but those near a mover, then, where movers are, its other variant over those, each probe taken by one of them); a probe
  whose parents all weigh nothing marches its own interval
  (they read black before); each of cascades 1-2's sub-rays continues with the parent texel of its own direction (the
  parents' tiles have `SubRays` times the child's directions a side); every start away from the probe (a bent ray's, the
  top cascade's) has a guard, a step of its level that absorbs only solid voxels and gathers no light, so a start in a
  wall's soft shell no longer reads the wall's outer face into a sealed room. Against the straight merge before it (lead-ins,
  overlaps and the transmittance between probes in every cascade) it takes the Cornell grid's mean abs log2 error from
  0.434 to 0.235, its points under a quarter of the reference from 36 to 1, the blotches (QuadraticResidual) from 7.05% to
  4.1% in the Cornell box and 3.7% to 2.3% in the sun room, the audit rooms with GI on from 0.35 and 0.23 of the
  triangle tracer's light to 0.51 and 0.57 (their walls from 3.5 m) and the ruin's characters from 0.35 and 0.27 to 0.75
  and 0.54; `GPU.RadianceCascades` at 3840 x 2160 goes from 4.47 to 4.85 ms in the sun room and stays 4.82 ms in the yard
  (Ultra 7.28 to 7.83 and 7.64 to 7.72 ms; medians of three interleaved rounds). Walls thinner than a voxel of the level a
  cascade's march reads still pass light: the sealed room at High takes at most 0.0006 of the open room's light at a point
  with the guard (up to 0.06 without it), but Low's 0.2 m voxels hold its walls faintly (up to 0.004 at a point against the bound's
  0.0017), the paired rooms' shared wall lets up to 0.0047 of room A's light into room B at High (marched from level 0 in
  every cascade, none: level 1's 0.2 m voxels straddle it), and the 0.2 m-wall room from 8 m reads 9% off; the voxels'
  sub-voxel cells close that path (the cell march, above: the sealed room and the paired rooms within their bound at High,
  Low and Ultra), but the 0.2 m-wall room's inside still reads 2.48 times the tracer's light (median, from 8 m: each voxel
  keeps one radiance, and the trilinear runs at level 1 read the wall's sunlit outside; two radiances for two-sided voxels,
  research P3 B, are not built) and its open side 9% off; a run of occupied samples reads the light at its first sample
  and again at every sample up to `c_GIRefreshOccupancy` full, the layer in front of the surface it entered, never
  deeper, so a thin wall's far face sends nothing through its near one; the miss rule: an unabsorbed ray continues into
  the parents' merged rays, only the top cascade, leaving the clipmap, reads the sky; the orphan rule (High and Ultra:
  `GlobalIlluminationLayout::OrphanWeight`, `u_GI.Merge.x`): a probe of cascades 1-2 whose parents weigh less than
  `c_GIOrphanWeight` (0.01) in all (dead, in a solid, behind a wall: a nook) marches its own ray from its interval's
  start on to the clipmap's end and the sky instead, blended in as the weight falls (`GIMarch.slang`'s
  `GetOrphanShare`; Low has none:
  its coarse voxels hold thin walls so faintly that such rays went through them and lit the sealed room's floor; at 0.1 the
  Cornell box's settled blocks stepped 0.54% a frame, at 0.01 0.25%). The merge's dark had also darkened the floor and the
  tall box around a resting 0.7 m box in the Cornell box to about four times a path-traced reference's shade; with the rule
  1.56 times (`TraceCornellReference` with a prop: "A box that stops in a closed room..."). The Cornell box's nook behind
  its tall box read a fourteenth of the reference and 3138 pixels of the room's gi view were black at High; with the rule
  none are, and the nook reads 0.29-0.43 of the reference from the look-dev's camera
  (`GPU.SceneRenderer.GlobalIlluminationStitching`); it costs about 0.3 ms in the yard at 3840 x 2160 (4.43 to 4.70 ms)
  and nothing measurable in the sun room (4.41 to 4.40 ms). Cascade 0's rays into the field keep the miss rule: there the
  rule changed nothing at High and cost 0.7 ms at 3840 x 2160, its groups waiting for their slowest ray), and
  `FieldReduce` (a group per cascade-0 probe, a thread per direction: cascade 0 marches cascade 1's 64 directions, each
  each the merge's bent ray into a parent of cascade 1 continued by its ray of the same direction, into the field's ambient cube:
  six RGBA16F faces per cascade-0 probe, irradiance over pi and the sky share, normalized by the directions' cosine sum, which
  re-injection reads; and the same rays projected on the real spherical harmonics of bands 0-2, each band times the cosine
  lobe's factor over pi (1, 2/3, 1/4), less what a uniform radiance leaves in a coefficient through the 64 directions'
  quadrature, nine RGBA16F texels a probe (`FieldIrradiance`; band 0's holds the coefficient times its basis function, the
  mean of the rays' light, which stays under the voxels' clamp: the coefficient, 3.545 times the mean, left the format's
  range in a bright closed room; the other bands' are clamped to the range), which drawn surfaces read; cascade 0 has no
  atlas). Drawn
  surfaces read the harmonics (`ReadProbeIrradiance`, never below zero), which turn smoothly with the normal: the faces
  blend the axes' hemispheres for a normal between them, which take directions behind its plane, and beside a white sphere
  under a uniform sky the probes a few centimeters off it read its rim 7% dark (the harmonics 3.5%). The harmonics' weight
  over the cosine mu to the normal, 1/4 + mu/2 + 5/32 (3 mu^2 - 1), is negative from 104 to 145 degrees off the normal
  (-0.04 at 122), so a probe that sees a strong light behind the surface's plane reads dark: the probes in front of a wall
  the sun shines on, at the patch and around it. Under a sun 6 degrees up, the harmonics alone read the sun room's north
  wall at 0.48 to 0.67 of its probes' faces on the patch and 0.74 above it, dark to black blotches, and the back wall of
  the showcase's hut, which the sun's patches on it alone light, black around them. So the read is the larger of the
  harmonics' and the faces' (`ReadProbeIrradiance`; the faces are bound to the scene passes at SRV 55): the faces' weights
  are negative nowhere. Along an axis a face holds the light of its own hemisphere and nothing from behind it: that wall
  reads 0.999 to 1.085 of its faces ("The north wall keeps its light around the sun's patch on it"). Between the axes the
  faces' blend takes some light from behind the plane, so a wall there glows around a sun patch on it, as it did when
  surfaces read the faces alone: on a panel turned 30 degrees the patch reads 2.2 to 2.7 times the panel's shadowed part
  (the harmonics alone 0.79 to 1.17), under sunlight hundreds of times as bright, and the shadow 0.75 m from the patch 3%
  more than the harmonics' ("A wall between the axes keeps its light at the sun's patch on it"). Not kept: the faces as
  the floor only near the axes (all of them within 13 degrees, none beyond 30), which left the hut's wall, turned 45
  degrees, black around its patches; as the floor between the axes, the harmonics with bands 1 and 2 scaled by 0.866 and
  0.8, the least scaling whose weight is negative nowhere, which adds a fifteenth of the light behind the plane (that
  panel's patch read 2.1 to 2.3 times its shadowed part, no better than the faces, for nine more reads a probe); the
  faces instead of the harmonics along the axes, which read the furnace's center 0.894 with the sphere off the probes'
  grid (0.902). Re-injection and the probes view keep the faces
  (`ST_GI_FIELD_AMBIENT_CUBE`): their weights are never negative, so the bounces' series rises to its limit and stays there
  (re-injected through the harmonics, the series fell into a rounding cycle: still frames differed, settling missed its
  frame). A 16-direction cascade 0 reduced apart gated four of cascade 1's directions with one ray and put an
  emissive wall's light at its directions' centres' cosines, 1.34-1.42 times the form factor. The same pass keeps each probe's
  **depth moments** (DDGI's, Majercik et al. 2019 and 2021, ideas only): each ray's distance to its first hit over its march
  (the absorbed shares' mean; what passes counts at the march's end, two spacings; the probe's own sample is its validity, not
  a hit), its mean and mean square filtered over the neighbouring rays by the cosine to `c_GIFieldDepthSharpness` (8), stored
  as the mean and the variance in a 10 x 10 octahedral tile per probe, two halves an R32_UINT texel (RG16F is an extended
  storage format) (a texel per ray inside a one-texel border that repeats the interior across the octahedron's edges), SRV 54.
  **What follows the march is `precise`** (the solid angles, the merge of the parents, the basis: `ProbeSHBasisPrecise`, the
  faces' and the harmonics' sums): at one bounce a still camera's field must repeat to the bit, and left free, one driver
  (NVIDIA 621.1, RTX 5090) ran these sums in two ways from dispatch to dispatch on one pipeline, a unit in the last place
  apart: one byte of the faces (one probe's face) and 182 of the harmonics (176 probes, mostly bands 1 and 2, where what a
  uniform radiance leaves is rounding alone). It showed only in a process that had drawn the room suite's earlier cases while
  the machine was busy: 8 of 16 runs of the suite beside a build and a CTest run, in 3 to 7 of 11 readings each, against 0 of
  16 with the sums `precise`, the two taking turns (the suite's two cases that hold it, as committed: 6 of 24 runs failed,
  against 0 of 24); a process that drew the case alone never showed it (166 runs each). Why the driver has two ways is not
  known. The march and the octahedral mapping, shared with `CascadeMarch`, stayed free then. **Every GI pass now
  compiles with `-fp-mode precise`** (`PRECISE_MATH` in `Strata/CMakeLists.txt`: the voxel passes, validity, weights,
  the march and the reduce, with their near variants): with Ultra's near probes (wave 9, G2) the same suite failed again
  in a process that had drawn its earlier cases, the still camera's harmonics 1 to 8 half-float steps apart from the
  third frame on (9 of 12 frames in the merged build's Release run) and in Debug at times the strafing camera's, depth
  moments included; with every operation `NoContraction` (CascadeMarch: 318 decorations against 60; `Renderer.ShaderModules`
  checks every add, subtract, multiply and divide of the fifteen GI compute entries) the suite passed
  in every run since, Release and Debug. It costs nothing measurable: over the look-dev's nine sun room shots at 3840 x
  2160, `GPU.RadianceCascades`' median read 4.59 ms with the free math against 4.55 and 4.28 ms precise at High, 7.87
  against 7.06 ms at Ultra, `GPU.Opaque` 1.14 and 2.04 ms in each (single frames, so within their runs' spread).
- **Multi-bounce** (re-injection; `GlobalIlluminationSettings::BounceGain`, 1, within [0, 1]; the tests' one-bounce
  cases set 0; High only, `GlobalIlluminationLayout::Bounces`: Low bounces once, because its field brightens the series to
  about 1.8 times High's, What it cannot do below): `VoxelInject`
  adds to each lit surface voxel its albedo, clamped below `c_GIMaxBounceAlbedo` (0.9) so the series converges in any
  room, times the field the frame before left at the voxel (`SampleIrradianceField` half a voxel off it along the normal
  its light is taken along, with the gather's visibility), times the gain. The first bounce arrives in the frame the
  light changes, each further one a frame later, through world data: re-injection reads the frame's own field
  (`FrameField`), never the history (History, below), which would slow every bounce by its length. When injection
  runs, the field's texture and cascade 0's validity still hold the frame before's; the pass reads them through
  `Include/GIField.slang` with that frame's field constants (b3, `PreviousFieldBuffer`), relative to its camera, and
  this frame's voxel levels moved there (`GlobalIlluminationConstants::Bounce.yzw`: this camera minus that one, in
  double), so a scroll or a move takes each point's light from the same place. A cut (a rebuild, another render scene, a
  window's jump: `VoxelFrame::Cut`), a pending frame, and a frame after one that ran no GI or did not record its field
  (`FieldRender`) start again from one bounce (`Bounce.x` 0). `SettleGlobalIllumination` (once the frame's sun and sky
  are known) keeps `GlobalIlluminationSettled` false until `GISettleFrames` frames after the last change of the light's
  inputs: voxel work, the sun, the sky (`AmbientColor`, `EnvironmentParams`, the cube), the field's place, or a restart,
  and then until the field's history has taken in the settled light (`c_GIHistorySettleFrames`, History below).
  `GISettleFrames` is `GlobalIllumination::GetSettleFrames` of the brightest albedo channel voxelized since the clipmap
  started over (`VoxelClipmap::GetBounceAlbedo`, clamped as re-injection clamps it) times the gain: in a closed room the
  light k frames after a change is the series' first k terms, so the next frame adds r^k (1 - r) of it; the first k
  where that falls below `c_GISettleChange` (0.25%), plus `c_GISettleMarginFrames` (2). That gives 12 in the sun room
  (plaster 0.58), 17 in the Cornell box (white 0.73) and 38 at the clamp (`c_GIMaxSettleFrames`, 86, adds the history's 48); the image's settling
  frame K (the first from which every 32 px block of the gi view changes by less than 0.25% for four frames) measured 11
  in the sun room (flag at 13), 15 in the Cornell box (18), 3 in the yard (17, its plaster 0.70: outdoors little light
  comes back) and 27 in a closed box glowing at the clamp (39), before the history. Captures wait at most
  `c_GIMaxSettleFrames + 16` frames for it (`ProjectThumbnail::c_MaxGIFrames`, 102), the project picture too: at most about
  a second of GPU time for a 3840 x 2160 capture at High (9-10 ms a frame), 1.5 s at Ultra. Still frames
  are no longer identical to the bit (the history's rays turn every frame); the same frames are, in every run. Cost at 3840 x 2160 at High in the sun
  room, inside one binary (`PerfGPU.Renderer`'s "Global illumination's bounces' cost at 3840x2160": the gain 0 against
  1, ten interleaved blocks a run, the median of each side, five runs under `PerfLock`, 2026-12-04):
  `GPU.RadianceCascades` 4.32-4.46 ms with one bounce, 4.36-4.52 ms with every bounce, so the injection's gather costs
  0.04-0.06 ms (a fifth run read 1.0 ms, its every-bounce blocks and the next case's all about 1 ms slower: the GPU's
  clock changed within the run). An earlier A/B between main's binary and this one's put
  main's stage at 5.6 ms in the sun room against 4.0 ms; that gap between binaries was not explained, and the in-process
  figures replace it. Where the stage's time goes (batch 2: a timer per pass, added for the measurement and removed
  again; medians of 60 settled frames, three processes, the sun room and the yard, three renderers each, validation off,
  under `PerfLock`): the voxels' lighting (`VoxelInject`, every voxel of every level) 0.53 ms, its downsample 0.08 ms,
  validity and weights 0.01 ms, the march of cascades 3 to 1 2.6 ms and cascade 0's rays summed into the field
  (`FieldReduce`) 1.35 ms: 4.3-4.7 ms in all. Two cuts of the reduce followed, both of work the group repeated: **a loop
  that a few threads of a compute group run is paid by the whole group**, whose other threads wait for it. The nine
  threads that sum the harmonics' coefficients evaluated the whole basis for each of the 64 rays (each ray's thread now
  stores its basis once, `s_Basis`: 0.13-0.20 ms of a frame's GPU time), and the depth tile's 36 border texels were
  filtered like its 64 interior ones, a second pass over every ray (now copied from the interior, `s_Depths`: 0.09-0.10
  ms); together 0.29-0.31 ms in the sun room and 0.23-0.24 ms in the yard, the 66 cases of the
  `GPU.SceneRenderer.GlobalIllumination*` suites reporting the numbers they reported before. That leaves the stage at
  about 4.2 ms (the perf cases `PerfGPU.Renderer.GlobalIllumination4K*`: medians of 4.24 ms in the sun room and 4.28 ms
  in the yard, `GPU.Opaque` 1.10 and 0.86 ms; the reduce about 1.1 ms by the frame's time, not measured per pass again)
  and all of batch 2 at about 0.1 ms of a frame's GPU time over the build before it, in the opaque pass's gather:
  `GPU.Opaque` 1.10 against 1.00 ms in the sun room and 0.86 against 0.74 ms in the yard in three interleaved runs of
  each, the stage (4.24 against 4.16 ms, 4.28 against 4.31) and the frame's time (8.88 against 8.93 ms, 8.31 against
  8.32) within their runs' spread. Its steps, measured one by one, summed to 0.12-0.15 and 0.04 ms (the window's shift
  0.12-0.15 and 0.02 ms, the thin gaps' light 0.06-0.08 and 0-0.03 ms, the harmonics 0.23-0.25 ms in both, less the
  cuts), and the read's floor at the cubes (three more reads a probe) and the thin gaps' light on top of the probes'
  came after them and cost 0.02-0.03 ms more (`GPU.Opaque` read 1.07 and 0.84 ms before the two, in other runs). Compare
  builds by the frame's GPU time (the cases' `GPU ... ms busy`) and by like readings of a stage over several runs, never
  by one reading. `GPU.Opaque` has two readings with GI on, 0.3-0.4 ms apart, that change from capture to capture (the
  sun room: 1.10-1.12 ms in 21 of 30 look-dev captures and 1.38-1.49 ms in 9; before batch 2, 1.00-1.01 ms in 17 and
  1.35-1.39 ms in 13), and the stage's reading often moves the other way: with the frame's time within 0.03 ms, one
  binary's runs read the yard's `GPU.Opaque` at 1.07 and 0.75 ms and the stage at 4.16 and 4.41 ms. 1-2 ms is the goal.
  What is left is the marches themselves (2.6 ms, and most of the reduce's 1.1), and no cheap cut of them was found
  (untried: groups of rays that end alike, since a ray that ends early waits for its group's longest; skipping empty
  space by the coarser levels). **Two modes:** some runs read the stage at about 6.5 ms instead (the reduce 3.6 ms for
  1.2, `GPU.Opaque`'s median the same, the frame's GPU time 2 ms longer): one binary read 6.65, 4.32 and 5.92 ms in
  three runs, and single look-dev shots read 5.5-7.4 ms among others of 4.0-4.8. Every slow reading was taken on one day
  before 15:00; from 17:00 on none of 54 blocks of 60 frames of the same code read slow, nor did 16 runs of the code
  before it (4.1-4.5 ms), whose look-dev shots had, with nothing voxelized, queued or pending in any block, nor any of
  the 61 later runs of five sessions (4.73 ms at most). The review's captures added a stretch in between: one of three
  look-dev sessions of the code before batch 2 read the sun room's stage at 5.3-5.7 ms in all ten captures (3.8-4.7 ms
  in every other session of either build), while another agent built and ran GPU tests on the machine. A settled frame's
  work depends on the layout alone, so the slow mode is not work this code chooses to do; a time slice of another
  program's GPU work falling into the frame's longest stage fits what was seen (other agents worked on the machine that
  day) but was neither reproduced nor ruled out. The machine's readings do have states of their own: without GI,
  `PerfGPU.Renderer`'s 100,000 cubes' frame read 1.57, 1.77 or 2.31 ms by session, in every build measured, the one
  before batch 2 included (at 2.31 ms its prepass and opaque pass 0.26 ms longer each, dropping back within the
  session). A lead, not a cause: this driver ran the reduce's sums in two ways from dispatch to dispatch (above), and
  two compiled forms of the pass would fit the two times as well; nothing ties them together yet. Rounding the sums as
  written cost nothing six interleaved pairs of runs could measure (the frame's GPU time 8.76 against 8.78 ms in the sun
  room and 8.23 against 8.20 ms in the yard), and neither binary read slow; the yard's stage alone read 3.83 to 4.53 ms
  in the one and 4.08 to 4.51 in the other, the frame's time following by 0.17 ms at most. Compare builds only by
  interleaved runs, and judge the stage by the medians of several. Without GI nothing of it runs, and the forward
  shaders hold none of it (the join).
- **History** (wave 9, G1; `GI/FieldReduce.comp`, `SceneRendererGlobalIllumination.cpp`'s `SetFieldHistory` and
  `SettleGlobalIllumination`; the rule: Lighting, History). One set of ray directions leaves the field's error in fixed
  places: clouds on walls a probe spacing wide, which no filter of one frame removes. So every frame turns every cascade's
  rays by the frame's rotation (`GlobalIllumination::GetFrameRotation` of the history's frame count, never the clock: an
  R3 sequence of rotations that repeats every `c_GIHistoryTurns` (32) frames, its turn 0 the identity;
  `RotateFrameDirection`, the sky's lookup too). The probes stay where they are: moving the coarser cascades' lattices
  too (an experiment of the first round, removed) took light off surfaces their probes came near in some frames (the
  white furnace's sphere 0.958 of today's at its center, a glowing closed box 8-14% low), and Low's 1 m probes leaked
  into the sealed room. Cascade 0's probes blend:
  - **two running means in a row.** The first (`FieldMean`, `FieldIrradianceMean`, RGBA32F) takes the frame's faces and
    harmonics with the weight 1 / n, n the frames the probe accumulated, at most the frame's longest
    (`GlobalIlluminationConstants::HistoryLimits.x`, `c_GIHistoryFrames`: 256); the second, what is drawn (`Field`,
    `FieldIrradiance`, RGBA16F), follows the first with twice that weight (at most a third). Two means leave about as much
    of each frame's error as one, but a frame moves the drawn field by about the square of its weight, so a still or
    strafing view does not shimmer as the rays turn. A still view's means average the cycle of turns over and over, so
    what is drawn comes to rest: the means are single precision (in half precision a step under half a unit in the last
    place of the value never arrived, and a mean of 256 frames stood a few percent off), and the drawn field moves by at
    least a unit in its last place toward the mean while it differs (`BlendDrawn`). The depth moments blend once.
    Re-injection reads the frame's faces alone (`FrameField`, kept only by layouts that bounce: `HistoryLimits.y`).
  - **Whole cycles once the light stands still** (wave 10, GI-4b). With one parent a ray chosen by the turn, a still view's
    per-frame faces repeat every `c_GIHistoryTurns` frames, and a cycle's frames differ from each other by a fixed sampling
    pattern (up to 12% of a face in the sun room). A running mean swings with the part of a cycle it holds, and it keeps the
    bounces' climb (merged with every parent) for hundreds of frames: the sun room's view still drifted 2.4% 64 frames
    after it said it was settled (bound 0.7%). So once the light's inputs have stood still for the climb and
    `c_GIHistoryCycleDelayFrames` (5) more (`GlobalIllumination::GetHistoryCycleFrame`, `HistoryLimits.w`), cascade 0's
    probes average whole cycles: the first means restart at each cycle's first frame; during the first cycle what is drawn
    eases toward its mean so far, and at every cycle's end it takes the cycle's mean whole and holds it, bit for bit, while
    the next cycle collects. The probe's stage is the fraction of its state's frame count (whole frames). Inside a cycle
    the change test does not shorten the history (a frame lies off a part of a cycle by the pattern, not a change); any
    change of the light's inputs ends the cycles instead, and a probe leaving them goes on from what is drawn (its last
    whole cycle). A probe the field brings in, or one that started again, joins at a cycle's start once it holds a cycle.
    The delay: the first frames after the switch from every parent to one still carry its step through the bounces (with
    none, the sun room drifted 0.48% largest, 0.22% mean). Measured 64 frames after "settled": the sun room 0.085%
    (largest) and 0.0095% (mean), the yard 0, the Cornell box 0.058% and 0.0021%, the glowing box 0.071% and 0.012%. The
    near probes keep the running means. Rejected: easing what is drawn toward the last cycle's mean (an eighth or a quarter
    a frame) instead of holding it (the sun room 0.114%, Cornell 0.106%, and a second set of textures: 11 MB at High).
  - **Where the light changed the history is short** (`UpdateHistory`, per face, in the face's own noise, learned from
    consecutive frames): two frames running further than `c_GIHistoryChange.x` noises on one side (a light switched, a
    door opened), or a running mean of the distances further than `c_GIHistoryDrift.x` (a light that keeps moving), cut
    n down to the frame alone. The drift's mean takes only frames within `c_GIHistoryDriftClamp` noises (a further one
    counts as 0): the Cornell box's probes beside the panel catch it with one ray in some turns, eight turns of the cycle
    running, and those frames are the light the history must average, not a drift. One frame alone never cuts n.
  - **Movers** (`GIHistoryRegion`, t61, at most `c_GIMaxHistoryRegions`): around the bounds of a mover that moved since
    the frame before, here and where it was, n is at most as long as the probe's own noise needs, (r /
    `c_GIHistoryMoverNoise`)^2 for a face's frame-to-frame spread r over its light, at least `c_GIHistoryMoverFrames`
    (3; wave 10, GI-1, measured 8 and did not keep it: the Cornell box's sliding box went from 4.25% to 3.61% in second
    differences, but under an open sky they tripled, 0.53% to 1.54% beside a moving prop and 0.50% to 1.45% for a prop
    that stops, and the moving red box's bounce rose from 1.07 to 1.19 times the resting one's, near its bound of 1.25),
    rising to the frame's longest from 2 to 6 spacings away (`c_GIHistoryMoverReach`). A mover
    keeps its region for `c_GIHistoryMoverRestFrames` (8) frames after it stopped (a running mean forgets as 1 / n: a
    history that grew while the shade came would keep a share of the approach for as long again), and so does a mover
    handed over to the static layer at the end of its rest, while any fade runs and 8 frames after (the static voxels'
    light about it is not the movers' layer's: a third more or less on the floor beside the Cornell box's prop). The
    regions are listed in order of need, where movers are, where they were, then the hand-overs, with room for
    `c_GIMaxMoverBoxes` of each (192): only hand-overs past that are left out (`GIHistoryRegions`,
    `GIHistoryRegionsLeftOut`; with room for two kinds and the hand-overs first, 64 moving cubes' own boxes were the
    ones left out: "Movers' history regions keep the boxes where movers are"). A probe that relocated
    (`c_GIHistoryMove`) starts its mean again, and what is drawn still eases there over `c_GIHistoryOutputFrames`
    frames.
  - **Light that changes** (`SettleGlobalIllumination`, `GlobalIllumination::GetLightChange`, in jumps: the sun's turn
    over `c_GIHistorySunJumpRadians`, its color's and the ambient light's change over `c_GIHistoryLightJump` of their
    largest component, the environment's intensity over `c_GIHistoryLightJump` of itself and its rotation over
    `c_GIHistorySunJumpRadians`; infinite where the sun appeared or went or the cube changed). A frame whose light changed
    by more than a jump (`LightJumped`), and the first frame of a history (a cut, another render scene, a pending frame, a
    frame after one without the field), hold that frame alone, and while the bounces build up after it (`GISettleFrames`)
    the history is at most a frame more each frame, up to `c_GIHistoryJumpFrames` (4): every probe follows the new light
    at once, the rays turning from its first frame, nothing is wiped, and the history then grows a frame at a time. While
    the light jumps frame after frame (a sun dragged in the editor, a fast scripted day) the rays hold their turn
    (`GITurn`): each such frame holds itself alone, so with the rays turning too every frame drew another turn's blotches,
    a crawl over the whole field (the sun room's blocks stepped by up to 78.6% a frame with the sun turning a degree a
    frame, 33.8% with the turn held: "A sun dragged frame after frame holds the rays' turn"); the turns go on once the
    light stops jumping. Light
    that changes by less keeps at most `c_GIHistoryJumpFrames` jumps of its change (the longest is 4 / change frames): a
    sun on its course trails by about two jumps whatever its speed.
  - **Settled:** `GlobalIlluminationSettled` waits for the bounces (`GISettleFrames`) and then `c_GIHistorySettleFrames`
    (48) frames of history with the light's inputs unchanged; from then on no 32 px block of a still gi view changes by
    more than `c_GISettleChange` (0.25%) a frame in the sun room, the yard and a glowing closed box (0.07-0.11%), 0.27% in
    the Cornell box (its probes beside the panel), and 64 frames later every block is within 0.45% of what it showed
    (2.33% in the Cornell box, whose orphan rays catch the panel in some turns only; 1.26% before them). One bounce
    settles with its voxels, as before the history.
  Measured (High, 1920 x 1080, look-dev's gi shots, `blotch.py`'s residual of a quadratic fit over flat regions; main's
  binary against this one's, the same day): the Cornell box 5.90% to 5.57%, the sun room 4.70% to 3.86%, with the sun
  high 4.92% to 4.69%, with no sun 4.08% to 3.50%, its red floor 4.04% to 3.47%, its lit picture 5.01% to 4.17%; at Low
  (the row set to Low in the project) 8.77% to 7.29%, 28.8% to 24.3%, 46.6% to 24.7%, 17.1% to 9.7% with no sun and
  30.3% to 19.2% (its 1 m probes leave whole cells; in the sun-high shot its floor and side walls read brighter than
  with the fixed rays, which left the floor black). `GPU.SceneRenderer.GlobalIlluminationBounce`'s "The field's history
  takes the blotches away" measures the regions' residual over 8 frames at 960 x 540: the sun room 3.72-3.74% (4.56%
  with every frame's rays unturned, the field before the history), the Cornell box 7.12-7.15% (7.84%; 7.04-7.08% with the
  orphan rule); what stays is not
  the rays' (the probes' places, the gather's weights, the walls' colors bleeding). Motion (`captures/gi/g1/motion-*`,
  960 x 540 gi views of the tests' rooms, 32 px blocks): a light switched on is within 1% of its settled image in the
  blocks' mean 23 frames later (main's field 7), an emissive panel 36 (5); a 3 m strafe's last frame is a fresh
  renderer's settled there within 0.52% for a block and 0.11% for their mean; a mover's rest ends within 2.23% and 0.39%
  of a fresh renderer's (the hand-over's light arrives over 20 frames where main's took 4-8); a sun at 0.05 degrees a
  frame steps no block by more than 14% a frame where main's fixed rays stepped them by up to 89%, and trails: 16-26%
  for a block and 3.7-7.4% in their mean from a renderer settled at its sun, every 30 frames (main's 0.2-0.6% and
  0.1-0.3%; two settled renderers of one sun differ by up to 2% and 0.3%). "A slowly turning sun's bounce follows it
  without popping" reads 7.4% and 1.75% at its end, its largest step 2.7%. Amortized marches (two points measured,
  neither kept): one sub-ray instead of 2 x 2 in cascades 1 and 2 cut `GPU.RadianceCascades` from 4.34 to 3.71 ms
  (median, the Cornell box) and from 4.98 to 3.18 ms (the sun room) but left the Cornell box's still blocks stepping
  17.5% a frame (the sub-rays' aliasing turns with the rays); half of cascade 0's probes a frame (by parity, where the
  history goes on) kept convergence and blotch (3.75% and 7.14%) and read 4.73 and 5.72 ms, nothing saved within these
  runs' spread of a millisecond or more; both together read 2.48 and 4.39 ms, with the sub-rays' steps. Cost (main's
  Release binary against this one's, three interleaved rounds under `PerfLock`, medians): at 1920 x 1080 (look-dev's gi
  shots, High, no AA) `GPU.RadianceCascades` 0.12-0.69 ms more (the Cornell box 3.98 to 4.47 ms, the sun room 4.23 to
  4.35, the yard 4.10 to 4.79), `GPU.Opaque` 0.01 ms more (0.31 to 0.33 ms in the sun room) and the frame's GPU time
  0.13-0.71 ms more (the sun room 4.82 to 4.95 ms, the yard 4.86 to 5.57); at 3840 x 2160 (`PerfGPU.Renderer`'s "Global
  illumination's cost at 3840x2160") the stage 4.13 to 4.64 ms in the sun room and 4.12 to 4.65 ms in the yard,
  `GPU.Opaque` 1.10 to 1.13 ms in the sun room (the yard read 1.09 against 0.88 ms, one of `GPU.Opaque`'s two readings,
  above), the frame 8.69 to 9.23 ms and 8.21 to 8.68 ms; the moving objects' case 4.16 to 4.72 ms moving and 4.13 to
  4.72 ms at rest. The history costs about half a millisecond of the stage at either size. One block of 60 frames of the
  moving objects' case read 5.6-6.8 ms in every run of either binary (the fifth or the sixth, resting or moving: main's
  6.25, 6.26 and 6.35 ms): a block holds the same work as its neighbours (the warm-up takes the rest and the fades), so
  it is the slow reading of "Two modes" (above), not the boxes' work. Memory: 30.2 MiB more at High than without the
  history, 3.3 MiB at Low (Layout, above).
- **Near probes** (wave 9, G2; Ultra only: `NearProbeLayout`, `GlobalIlluminationLayout::NearProbes`; the passes' `Near`
  variants, `ProbeValidityNear`, `ProbeWeightsNear`, `CascadeMarchNear` and `FieldReduceNear` (`ST_GI_NEAR_PASS`,
  `Include/GIProbes.slang`'s `GetParentCoordinate`, `GetParentPosition`; push constants `GINearProbePassParameters`); the
  gather's grid template `Include/GIFieldGrid.slang`, `GetNearWeight`; the forward shaders' near twins): a second hierarchy
  of cascades at half the field's spacings and intervals but the top cascade's, nested in the field over 13 x 7 x 13 m:
  52 x 28 x 52 probes of 0.25 m over [0, 0.25] m, 26 x 14 x 26 of 0.5 m over [0.25, 1] m and 13 x 7 x 13 of 1 m over [1, 8]
  m, each with the directions and sub-rays of the field's cascade of its index. All share one minimum corner, snapped to
  whole meters (the last one's spacing) so every near probe keeps its world place, around voxel level 0's window's center
  (`NearProbeLayout::Center`, `c_GIFinestLevelDrop` below the camera); each merges the next one's rays (`ProbeWeights` and
  `CascadeMarch` over the next near grid), the last the top cascade's from where its grid lies among the top cascade's
  probes (`GlobalIlluminationConstants::NearParent`, exact in double). The finest runs `FieldReduce` again into a field,
  depth tiles, harmonics and a history of its own (`NearTexel`, `NearHistory`: toroidal and going on as the field's; no
  frame's faces, so re-injection reads cascade 0's field alone). The gather (`SampleIrradianceField`) reads the near probes
  within `FullExtent` of their center (4.8 m across, 1.6 m up and down: from 2.4 m below the camera to 0.8 m above it),
  cascade 0's beyond, and blends the two over `Fade` (0.8 m); its biases are in voxels of level 0
  (`c_GINearGatherNormalBiasVoxels` 1.375, `c_GINearGatherViewBiasVoxels` 1.5: the field's meters but a little more along the
  normal, past the probes 0.125 m off both faces of a concave corner, which read the voxels' layers there). Their reach
  ends where level 0's full weight does (5.6 m across, 2.4 m up and down from its center): reaching 6.2 m across and 3.2 m
  up and down from the camera, they saw level 1's 0.2 m voxels, coarser than their spacing, which close the gaps their
  biases look through, and left a pink band across the Third-Person sample's floor and a dark rim along the Cornell box's
  ceiling. Beyond their reach the image is High's bit for bit (`GPU.SceneRenderer.GlobalIlluminationNear`). High pays
  nothing for them: the near passes are variants, the forward passes draw with the near twins (`ST_FORWARD_FIELD_NEAR`,
  `PipelineKey::NearProbes`) only in frames whose near probes ran (`SceneRendererStats::GINearProbesShaded`), the field's
  instance of the template is the gather's text before the near probes, and the field's passes and forward twins compile to
  the same SPIR-V as before them but for ids (High's look-dev shots are the same to the bit), because the field's history
  needs re-injection's light to the bit in every pipeline: with the gather reading its grid from a struct, two High
  renderers' harmonics came 1 to 14 half-float steps apart in a few probes. Why a hierarchy and not the finest grid alone:
  continued by cascade 1, 0.25 m probes took 3% off the sun room's blotches; with every parent twice as fine as well, 22%
  (the whole field at 0.25 m: 23%, for 5.5 ms more). Measured (`GPU.SceneRenderer.GlobalIlluminationNear`, Ultra against
  High, the sun room from a camera that has its walls, ceiling and window wall in reach): the regions' residual 1.83%
  against 2.53%, the lines into the corners against the one-bounce reference 0.187 against 0.395 in mean |log2|, the
  concave corners' darkest point 0.627 of the point 0.1 m out against 0.522; the white furnace's sphere 0.973 at its
  center and 0.971 at its rim (High 0.977 and 0.970), off the grid 0.936 and 0.944 (High 0.895 and 0.975; with GI-2's
  bent merge Ultra 0.991 and 0.989, off the grid 0.963 and 0.975): that rim is a defect, held to 6% (more of the near
  probes lie within two voxels of the sphere's side, where they lose the rays that skim it). LookDev
  (`blotch.py`, 1920 x 1080, no AA, High against Ultra; captures/gi/g2 of the wave's plan): the sun room 3.86% to 3.68%
  (its window wall, 5.5 m off, and its ceiling lie in the fade), its high sun 4.69% to 4.50%, the red floor 3.47% to 3.27%,
  the low sun 3.50% to 3.54%; the Cornell box 5.57% to 5.96% (the floor under the sphere loses its black notches: a deeper,
  smooth contact shadow the measure counts). Cost at 3840 x 2160 (`PerfGPU.Renderer.GlobalIllumination4KSunRoomUltra`):
  `GPU.RadianceCascades` 7.04 ms against High's 4.40, `GPU.Opaque` 2.09-2.37 against 1.14 (medians of five runs under
  `PerfLock`, 2026-12-04, with the orphan rule; the yard 7.50 against 4.70 and 1.25 against 0.88; where the fade covers a
  surface, as it does the sun room's window wall and ceiling from its camera, both gathers run); memory 66.8 MiB more. What Ultra does
  worse than High: the furnace's rim off the grid (above: more near probes lie within two voxels of the sphere's side, where
  they lose the skimming rays); the near probes and cascade 0's field differ by 10-30% where the field leaks (floors by
  walls: the near probes follow the reference), so a surface's light changes over the fade as the camera walks up to it.
- **The join** (`Scene/Forward.frag.slang`'s `ShadeLitSurface`, `Include/IndirectLight.slang`'s `GatherIndirectField`):
  where the scene asked and the frame's field is used (ran, not pending), `FrameConstants::ReflectionParams.y` is 1 and `.z`
  the intensity (clamped to [0, 4], non-finite 1). Every variant (opaque, alpha-blended, glass: no screen data is read)
  samples the field, and the diffuse indirect light becomes today's (box probes, the sky or the constant ambient) times
  `1 - FieldWeight` plus the field's times `FieldWeight`: its irradiance over pi on the diffuse albedo, leaving what the
  specular gather takes (but in the constant ambient's form, which has no specular), under the diffuse occlusion without the
  multi-bounce fit (the field's bounce is real; today's share keeps the fit), scattered by glass's diffuse weight. It already
  holds the sky's intensity. Specular is untouched. With `ReflectionParams.y` 0 the code is the old expression, so a frame
  without GI, or pending, is 0.7.0's to the bit; with a field weight of 0 the joined form is too (`x * 1`, `+ 0`).
  `viewport.capture` and the project picture (`ProjectThumbnail`, `c_MaxGIFrames`) wait for `GlobalIlluminationSettled`.
  The gather is not compiled into every forward shader: each of the six pixel shaders of `Forward.frag.slang` and their six
  rect light forms (`ST_AREA_LIGHTS`) has a twin with `ST_FORWARD_FIELD` (`Scene/Forward*Field.frag`), and a frame draws with the twins (`PipelineKey::Field`, from
  `m_FieldFrame`) only when it joins the field or shows the `gi` or `open` view (`SceneRendererStats`'
  `GlobalIlluminationShaded`); their pipelines are made when first used. Every other frame, a pending one too, draws with
  shaders that hold nothing of the field. Compiled in behind the branch on `ReflectionParams.y`, the gather cost a frame
  without GI 6-11% of `GPU.Opaque` at 3840 x 2160 (0.017-0.021 ms, the review's interleaved runs against the build before
  batch 2). Without it, three interleaved pairs against that build read `GPU.Opaque` at 0.94-1.01 of its time without
  anti-aliasing and 0.98-1.02 with TAA at High's row (eight and six shots, medians 0.99 and 0.98, differences from -0.010
  to +0.007 ms), 0.96-1.00 and 0.96-1.01 at Medium's (-0.008 to +0.003 ms). A new forward variant gets its twin and the
  twin's near form (Near probes, above), and a shader that must read the field is a twin: `Renderer.ShaderModules` fails
  when a plain one binds one of the field's slots, or a form other than the near ones the near probes'.
- - **The field in the forward pass** (`Include/GIField.slang`, the `gi` and `open` views and the join; at Ultra the
  near probes' grid the same way where they reach: Near probes, above): the eight cascade-0 probes around the point
  moved `c_GIGatherNormalBias` spacings along its geometric normal, each by its trilinear weight (from
  its grid position), validity, whether it lies in front of the surface's plane (from where it moved) and whether it sees the
  point, then normalized. Seeing is the guard: the transmittance through levels 0-2 along the segment from the probe to the
  point (moved a further `c_GIGatherViewBias` spacings toward the viewer, DDGI's view bias, then out of any solid it lies in:
  within a voxel of a perpendicular wall, floor or object it lies in that surface's voxels, where the grazing distances hid
  it from every probe and drew a black line along every concave corner; `c_GIGatherPushSteps` (2) steps down the occupancy's
  gradient, each of up to a voxel by how far the occupancy lies into `c_GIGatherPushOccupancy` (0.1-0.3); drawn surfaces only:
  re-injection reads the field at voxels inside walls, which moved out would take the light of the wall's far side),
  `c_GIGatherGuardSteps` (16) samples at fixed fractions counting only voxels' solid cores (`c_GIGatherGuardCore`, occupancy
  0.6-0.72, so a surface's own soft layer never hides a probe), which a wall a voxel thick always meets; continuous, so the
  light has no steps at cell borders (where no probe resolves a contact the voxels' edges still show: "What it cannot do",
  below); skipped where the point lies before every ray of the probe around it hit anything (its **depth moments**,
  below: open space skips it, a third of the gather's cost); a probe that no level holds together with the point is not
  visible. Chebyshev's bound on the depth moments (DDGI's test) weighed the
  probes before: its 64 directions, filtered over 25 degrees, put a contact's surfaces in front of points the probes see
  plainly, and the floor under the Cornell box's sphere and beside its tall box went black (the guard alone keeps every
  step at probe-cell borders within 9% there). Where the live probes in front see less than `c_GIGatherMinVisible` (a
  quarter) of the weight they would give, the light fades with what they see instead of renormalizing a vanishing weight
  (which stepped at the cells' borders); dead probes take no part (a probe dead inside an object over a contact says nothing
  about the floor beside it); none visible: no field light, never the sky, but a drawn point whose probes see less than
  `c_GIGatherMinVisible` of it (a gap its finest voxels close, thinner than about one and a half voxels) takes, for the
  share of it they do not see, the light where the way to the camera leaves the closed voxels into open space (up to
  `c_GIGatherExitSteps` (24) steps of half a voxel toward the viewer, to where the occupancy at the sample and at the
  sample a voxel along the normal falls below `c_GIGatherExitOccupancy` (0.2): the gap's opening as the camera sees it,
  the probes around it gathered for the point's own normal and plane), times `1 - d / sqrt(d^2 + g^2)` for the distance d
  travelled and a gap g of `c_GIGatherGapVoxels` (0.75) voxels: what the ground under a gap that tall sees of its opening
  from that far in. **The gap's light is added, and d is interpolated:** the probes' own light is already faded by what
  they see and stays whole (blended toward the gap's light it was faded twice, and a point its probes see in part, a
  fold of the ground or a contact, was darker with the gap's light than without it), and d ends where the occupancy
  crosses the threshold between two samples (counted in whole steps the light fell in bands, 1.5 times from one pixel to
  the next; 1.12 now, its own slope). The camera sees the point, so the way is open in the scene: a sealed room's points
  never take light from beyond its walls (the sealed cases hold). Under the yard's car (0.15 m off the ground) seen from
  6 m, beyond level 0's reach, the ground 0-0.2, 0.2-0.5 and 0.5-1 m under its edge keeps 0.91, 0.067 and 0.015 of the
  open ground's light (without the gap's light 0.91, 0 and 0; 0.41, 0.060 and 0.0047 from 4 m, where level 0's probes
  relocate into the gap and the gap's light adds nothing; about 0.22, 0.04 and 0.01 by the opening's view factor). At Low
  the probes beside the car light the first 0.5 m as they light the open ground (0.97-0.99, with the gap's light or
  without), and the ground 0.5-1 m in keeps 0.016 from 4 m and 0.048 from 6 m (black without). What it leaves (the
  release notes' known issues): the probes' own light ends in a hard line 0.25 m under the car's edge; where a
  point's voxel level ends the voxel doubles, and with it the steps and the gap g, so a gap that crosses a level's edge
  shows it; and d is continuous only where the occupancy toward the camera falls through the threshold once. Where a
  sample lies at the threshold and the voxels close again further on, the search jumps: just open, it ends there (at
  the first sample with no depth at all, the opening's light whole); just closed, it marches on to an opening far away,
  or finds none and keeps what the probes give (and the floor below). That is a crisp edge inside one voxel level, which
  interpolating d does not remove (one fold of ThirdPerson's ground steps by 14-16 of 255 in the GI view since the gap's
  light came; whether this jump is what draws that edge is not established). A search that weighs every opening on the
  way would be continuous: another design. **Never black** (wave 10, GI-1; `Include/GIField.slang`'s `ApplyNeverBlack`,
  called by the forward join): a drawn point's field light takes at least `c_GIGatherNeverBlack` (0.05) of the light of
  cascade 0's eight probes about the point `c_GIGatherFloorReach` (2 m) from it toward the viewer (no further than the
  camera), as they would light the point: each by its trilinear weight there, its facing from the surface, its validity
  and the guard's transmittance from it to that point (a probe beyond a wall gives nothing: the sealed cases hold), read
  along the shading normal from its ambient cube, normalized by no less than `c_GIGatherFloorWeight` (0.25), so it fades
  out, continuously, where those probes are dead too (more than about two meters into a gap at High).
  The camera sees the point, so that way is open. It floors the whole light, not the share the probes do
  not see: that share switches where the guard's depth test flips, and a floor under it alone stepped the ground under
  the yard's car 5.5 times between two rows of pixels, where the probes in the gap saw it dark (0.014 of the open
  ground) beside where they did not; normalized by the weights' sum alone, the last live probe's light stood whole until
  its weight reached zero (the same step). Three choices, each measured: it applies **after the screen-space occlusion**
  (the floor stands for the light bounces leave in a gap, occlusion and all; applied before, the occlusion took it away
  again: the darkest hundredth of the ground under the yard's car from the look-dev's camera kept 0.58 of itself without
  the occlusion, 1.03 after; the material's occlusion still darkens it, and `IndirectInputs::FieldOcclusion` carries
  only that one into `GatherIndirectField`); **by luminance** (the point keeps its color and takes the floor's for the
  part the floor adds, `light + floor (1 - L(light) / L(floor))`, continuous where the two luminances meet, so a corner
  lit by a saturated bounce keeps its hue); **once, on cascade 0** (Ultra's near twins floor the blend of the near
  probes and cascade 0 with cascade 0's probes: a twentieth needs no finer ones). It is **exactly skipped** where it
  cannot raise anything: the floor is a weighted mean of no more than its probes' light, each at most its probe's bound,
  so where the point's luminance is at least the share of the brightest of the eight bounds nothing more is read. The
  bound is `u_GIFieldBound` (R32F, cascade 0's grid, stored at the probe's toroidal texel like its cubes):
  `FieldReduce.comp` writes the largest luminance of the probe's six faces as it writes them, times 1.001 plus 1e-7 (the
  faces round to halves; `GetFieldBound`). That leaves eight reads of one texel in a pixel the floor does not touch.
  Cost at 3840 x 2160 (`PerfGPU.Renderer.GlobalIllumination4K*`, five interleaved runs, 2026-12-11): `GPU.Opaque` 1.23
  ms in the sun room, 0.98 in the yard, 2.25 and 1.37 at Ultra (0.9.0: 1.13, 0.875, 2.31 and 1.25; the first form, which
  read every probe's validity and cube in every pixel, 1.64, 1.24, 2.94 and 1.75); 4 bytes a probe of memory. Why: 0.9.0
  left points black where the way out's probes were dead too or the search found none (the ground under the car: 10,622
  pixels of the look-dev yard's 1920 x 1080 gi view under 10 of 255; the floor at the Cornell sphere's contact: 131
  pixels under a fiftieth of the room's median), and the triangle tracer shows bounces carry light deep into a gap:
  0.30, 0.093 and 0.053 of the open ground's light 0.02-0.2, 0.2-0.5 and 0.5-1 m under the car, where the gap's light
  gave 0.91, 0.067 and 0.015 from 6 m. The share is a guess, not a measure: about the tracer's 0.5-1 m under the car
  (0.08 read 1.4 times it from 4 m). The reach is in meters: four spacings reached 4 m at Low and darkened its creases
  against the light farther from them. An unguarded floor (the probes about the point, unweighted by what they see) lit
  the sealed rooms through their walls. `GlobalIlluminationSettings::GapLight` (true) turns the gap's light off and
  `NeverBlack` (true) the floor (`FieldTexel.w`): the tests compare with them. Only drawn surfaces: re-injection's
  points inside walls would take a wall's far side. A point no level holds, beyond a valid box a scroll left short,
  takes today's light; within 2 m of the field's edge it fades to today's light. `SceneLightingView::GlobalIllumination`
  (`gi`) shades white and returns the diffuse indirect light (the field inside, today's beyond, under the diffuse
  occlusion), `OpenShare` (`open`) the share of the sky a surface sees, as gray; `Probes` (`probes`, `GI/ProbeView.frag`
  in `GPU.Overlays`) draws cascade 0's probes over the image, live ones lit by their ambient cube, dead ones dark red.
  `SceneRendererGPUStats` adds `GIDeadProbes`, `GILiveProbes`, `GISurfaceVoxels`; `ReadGlobalIlluminationValidity`,
  `ReadGlobalIlluminationField`, `ReadGlobalIlluminationFieldIrradiance` and `ReadGlobalIlluminationFieldDepth` read the
  probes (blocking). `GPU.SceneRenderer.GlobalIlluminationStitching` checks the depth moments against a probe's
  known distances and the Cornell box's gi view, its bounds about 0.9 of the converged measurements (measured 2026-12-04,
  wave 9's merge, each in its case's comment): across every probe plane on its walls, ceiling and floor the light steps
  at most 10% beyond its slope at High (8.9% on the red wall; the old on/off gather: 25%) and 85% at Low (77% on the red
  wall, 34% on the floor: its 1 m probes' cells in the coarse voxels' solids); the floor around the sphere's foot has no
  point darker than 0.66 of its brightest neighbour a voxel away (0.734), around the tall box's foot 0.32 (0.356; 0.10
  before relocation): half is a goal not met there; the floor the sphere overhangs (its last 0.3 m) keeps 0.49 (0.492;
  the view factor expects about 0.83: a defect to fix, its bound never lowered; 0.083 while the floor, 2.75 m below the
  camera, lay beyond level 0's weights). Low is exempt there: its floor is black beside lit floor in all three areas.
  Along the far corners (the back wall with the side walls and the ceiling, the ceiling with the side walls) no point
  within 0.2 m of the junction is darker than 0.52 of the point a voxel farther from it at High and Ultra (0.586, the red
  wall by the back wall; the back wall lies beyond Ultra's near probes, so its corners are High's), 0.045 at Low (0.052,
  the red wall by the ceiling), and the crease (the light averaged along a junction at each centimetre from it, against
  0.1 m farther) keeps 0.77 at its deepest (0.862: the walls by the ceiling fall evenly over the 0.2 m; the side walls by
  the back wall are darkest 1 cm from it, 0.907 and 0.920 by the red wall, a crease a few centimetres wide). "No surface
  of the Cornell box is black in its gi view" counts the pixels darker than a fiftieth of the room's median away from
  the floor's contacts with the sphere and the box: none at High and Ultra since the orphan rule (3138 and 3608 of
  512898 before it, all in the nook between the tall box, the red wall and the back wall), Low 21254 along every wall;
  since the never-black floor none at contacts either at High and Ultra (131 and 137 before; High without the floor
  keeps 131, bounded above 100 so the case sees the floor go), Low 6776 and 5 at contacts, bounded at 0, 0 at contacts,
  7530 and 6 at contacts; "The Cornell box's gaps against the path-traced reference" reads, with the floor and without
  it, the floor around the sphere's contact (0.4-0.75 m from it, the notches' place: 53 points, a tenth percentile of
  0.43 of `TraceCornellReference` and none under a quarter; 0.35 and 2 without the floor), the tall box's left face from
  a camera by the red wall (20 points, 0.39 and none) and the floor at its foot (12 points, 0.76 and none; its median
  1.82, too bright), bounded at none under a quarter and about 0.9 of the tenth percentiles (gate line 1); "The Cornell
  box's nook keeps its light as the camera walks up to it" reads the nook's back wall from 7.35, 5.75 and 4.25 m against
  `TraceCornellReference` (at least 0.25 of it, at most twice from one camera to the next). "A thin gap takes field
  light beyond the finest voxels" checks the yard's car from 4 and 6 m at High and Low (above: from 4 m at High the
  three bands keep at least 0.37, 0.053 and 0.048 of the open ground's light, from 6 m the band under its edge 0.8 and
  every band half of what it keeps from 4 m; no band is brighter than the open ground, High's two inner bands keep at
  most 1.25 times the triangle tracer's light there (0.093 and 0.053 of the open ground's, traced by the case; three
  times the opening's view factor before the tracer showed bounces carry five times that deep in) and from both
  distances at least half of it (0.059 and 0.053 from 4 m, 0.067 and 0.056 from 6 m), and Low's innermost
  0.051-0.1 (0.057 and 0.061): the gap's light not darkened by the way in reads 0.91 and fails). "The light of a thin
  gap falls off without bands" checks that through a 4 degree lens no two neighboring pixels of the gap's light differ
  by more than 1.25 times (1.06; 1.12 before the never-black floor, 1.50 in whole steps), and "The light of a thin gap
  darkens no point" that no pixel of the car from 4 and 6 m or of the Cornell box is darker with the gap's light and the
  floor than with neither (blended: 42 pixels from 6 m, the darkest at 0.18 of itself, and one in the box). "The ground
  under the yard's car is never black under the screen's ambient occlusion" renders the yard with its Post Process's
  occlusion on, from 4 and 6 m and from the look-dev's camera: no pixel of the ground 0.02-1 m under the car darker than
  a fiftieth of the open ground's median with the floor (5,790, 2,030 and 2,501 without it), and the darkest hundredth
  of them keeps at least 0.9 of itself without the occlusion (1.03-1.05; 0.58 from the look-dev's camera with the floor
  applied before the occlusion). "A point under the yard's car keeps its light as the camera walks up to the car" reads
  the ground 0.25 and 0.75 m under it from 0.1 m up at 0.5-6 m against the triangle tracer: 0.49-0.74 and 0.95-1.05 of
  it, the largest over the smallest bounded at 1.7 and 1.25 (1.51 and 1.10). `Renderer`'s "Dead probes" checks
  relocation: in a 2 m block the probes 0.05 m inside a face move out, live, those deeper stay dead and are the ones
  counted.

- **Sampling** (`Include/GlobalIllumination.slang`): a point reads the finest level whose valid box holds it with
  `c_GILevelGuardVoxels` to spare, blended into the next over `c_GILevelBlendVoxels` by its distance from the camera (not
  from the snapped window), so no sample switches level in a step as windows scroll.
- **The voxels view** (`SceneLightingView::Voxels`, debug view `voxels`, `GI/VoxelView.frag` in `GPU.Overlays`): from the
  camera, a march through the levels (steps of 0.75 voxel of the level read) to the first sample of occupancy 0.5; the
  surface is read where the run of occupied samples began, blended over the levels as the occupancy is, showing its
  radiance (`rgb / a`, levels' Radiance at t8-11) through the frame's pre-exposure and the curve `x / (1 + x)`, no darker
  than its albedo times 0.03 (where no light arrives); two-sided voxels in the theme's error color, nothing hit in the background color. The legend
  names the two-sided color and the note the levels ("levels 4, 10-80 cm, valid 4 of 4"); `viewport.capture` adds
  `debugView.globalIllumination: {ran, pending, settled, voxelizedTriangles, queuedRegions, waitingProxies,
  movingProxies, memoryMiB, voxelLevels: [{voxelSize, dimensions, valid}], probeSpacing, probeGrid, cascades,
  directions, liveProbes, deadProbes}` (the probes' fields once a layout has cascades, the counts once the GPU's counters
  arrived) for the four GI views, `gi` and `open` also the `lighting` statistics (EV100, and `open`'s value median), and
  waits up to `c_MaxCaptureGIFrames` (`c_GIMaxSettleFrames` + 16) frames for it to settle (the capture renderer voxelizes
  without a budget, so only scenes past a frame's work items or triangle groups, or bouncing light, wait; `waitedFrames`
  counts them); every capture's result has
  `globalIlluminationSettled`, `editor.perf`'s `renderStats` `globalIllumination: {ran, pending, settled}`.
- **Statistics** (`SceneRendererStats`): `GlobalIllumination`, `GlobalIlluminationPending`, `GlobalIlluminationSettled`,
  `GlobalIlluminationShaded` (the frame drew with the forward shaders that read the field),
  `GIVoxelizedTriangles`, `GIQueuedRegions`, `GIWaitingProxies`, `GIMovingProxies` (moving, or resting for less than
  `c_GIMoverRestSeconds`), `GIMoverBricks` (bricks the dynamic layer writes its boxes and fades into),
  `GIMoverFades` (those of them that fade), `GIMoversLeftOut` (movers past the layer's boxes or bricks, or not
  resident), `GIMoverDispatches` (the layer's dispatches the frame recorded: 0 when none of its passes ran; the frame
  after its last bricks still puts them back), `GIUnvoxelizedSubmeshes`, `GIHistoryFrames` (the frames the field's history
  holds since it last started again: History); a frame whose voxelization
  could not be recorded is degraded, pending and not settled;
  `SceneRendererGPUStats`' `GITiles` and
  `GITileOverflow` (frames late). Tests and tools read a level's textures with `ReadGlobalIlluminationVoxels` (blocking).
- **Tests:** `Renderer.GlobalIlluminationLayout`, `Renderer.VoxelClipmap` (a render scene with residency and assets a test
  gives), `Renderer.Mesh` ("Closed meshes are found"), `GPU.SceneRenderer.GlobalIllumination` (voxels against the CPU's
  reference of the same test, `Tests::ReferenceVoxels` in `GIScenes`; scrolls, moves, jumps, budgets and two seeded random
  walks, one at 2,000 triangles a frame that moves the camera while regions are queued, against a renderer made for the
  camera alone, bit for bit; 20 km out; nothing made without GI) and `GPU.SceneRenderer.GPUDriven`'s "The
  GI's voxels" (both paths give the same voxels); `GPU.SceneRenderer.GlobalIlluminationJoin` (not asked, or the row Off:
  nothing made and the same image; a pending frame is today's light to the bit; only a frame that reads the field draws
  with the field's forward shaders, whose plain twins bind none of its slots (`Renderer.ShaderModules`); the owner's red
  floor tints the lit
  image's walls by at least 0.7 of the one-bounce reference's change of R/G, and not at all without GI; the intensity scales
  the field; the field's share takes no multi-bounce; the row follows `SetQuality`; both paths give the same lit image;
  inside the field the diffuse light is the gi view's times the albedo within 1%; a blended quad and a glass pane take the
  field in the open room and stay dark in the sealed one; across the fade, from 5 to 12 m out over open ground, neighboring
  pixels differ by at most 2% for cameras every 0.5 m across a 4 m snap step on x and on y; beyond the field's reach every
  pixel of the yard is the same to the bit); `GPU.Editor.Viewport`'s "A capture with GI waits for it" and
  `GPU.Editor.Thumbnails`' "A project picture waits for GI to settle" (scenes past the voxelizer's per-frame work items,
  `Tests::AddVoxelizerBacklog`, with nothing else to wait for: the picture's frame has the field settled and joined);
  `Renderer.GlobalIlluminationLayout`'s "The field reaches only where level 2 holds while a scroll is voxelized";
  `PerfGPU.Renderer`'s "Global illumination's cost at 3840x2160" (sun room and yard, provisional);
  `GPU.SceneRenderer.GlobalIllumination`'s "The fence and grass strafes on the gi view" (Gate W's flicker bounds: fence
  blocks 0.10%, their 99th percentile 0.88%, grass 0.19%, without and with TAA) and `GlobalIlluminationRoom`'s "A strafe's gi
  view is the same in every run, and a settled renderer's at its camera within bounds" (6.5% for a block, 0.4% for their
  mean: 3.8% and 0.09%) and "A still camera's field is the same in every run" (the faces, the harmonics and the depth
  moments of twelve frames of two renderers, to the byte); the field's history: `Renderer.GlobalIlluminationLayout`'s
  "The frame's rotation of the field's directions" (a cycle of `c_GIHistoryTurns`), "The light jumps where it changes at
  once" (`GetLightChange` in jumps, the environment's intensity against itself) and "The field's toroidal texels follow
  its world probes", and `GlobalIlluminationBounce`'s "The field's history takes the blotches away" (the walls' residual
  after a quadratic fit, over 8 frames, under bounds the unturned field fails), "A slowly turning sun's bounce follows
  it without popping" (0.05 and 0.2 degrees a frame: within 11% and 20% of a renderer settled at the end's sun for a
  block, 2.7% and 3.6% for their mean, no step over 4% and 6.3%) and "An emissive panel switched off and on" (dark when
  off, within 4.5% and 0.8% of a settled renderer 60 frames after it came on);
  `GPU.SceneRenderer.GlobalIlluminationBounce` (the owner's Cornell box, `Tests::BuildCornellBox`, which look-dev's
  `Cornell` scene and `lookdev.cornell` mirror: what the bounces add to the ceiling is at least half of the floor's light
  integrated from the panel, the floor and the sphere take the colored walls' tints; a glowing closed box converges to
  Le / (1 - rho) within 4% of the series its one-bounce field's own error predicts (0.7%; that error is 5-9% low at
  High); the
  same box at 65,000 nits and an albedo of 0.95 keeps every texel of its harmonics finite and its largest band 0 within
  0.9-1.25 times the light of the wall ahead (1.16; stored as the coefficient it read 65,504, the format's largest value,
  2.8 times that light as the texel is read now and 22% under it as the coefficient); the sun
  room's points take at least their one-bounce light, the ceiling over the patch 10% more, and what the bounces add stays
  within the series' bound; settling after a cut, also at the albedo clamp, at least `c_GISettleMarginFrames` after the
  image, the history's `c_GIHistorySettleFrames` after the bounces, no frame after it changing a block by more than
  `c_GISettleChange` (0.4% in the Cornell box: 0.27%), and within 0.7% for a block and 0.14% for their mean of the image
  64 frames later (0.45% and 0.09% measured; the Cornell box 1.9% and 0.36%: 1.26% and 0.24%); a
  2 m move in one frame, whose next frame matches a renderer settled there; the same frames give the same image; a panel in the dark
  sealed room; strafes through the yard and the sun room flicker at most half again as much as with one bounce; Low's gain
  1 gives one bounce's light), `GlobalIlluminationRoom`'s "A sealed room stays dark" with the gain 1 at High and Low,
  `Renderer.GlobalIlluminationLayout`'s "High bounces on, Low once" and "Bounces settle by the scene's brightest albedo",
  `Renderer.VoxelClipmap`'s "The brightest albedo voxelized bounds the bounces", and `PerfGPU.Renderer`'s "Global
  illumination's bounces' cost at 3840x2160" (the gain 0 against 1 in one process). Moving objects:
  `GlobalIlluminationRoom`'s five cases of a box sliding a fifth of a voxel a frame over open ground and one in a closed
  room (it takes the share
  of the points' sky the box itself hides within 15%, in every frame at least half of what it takes at rest, and their
  light's largest second difference stays under 2% once the voxels it left have faded: 1.1% with the history, and under 4% from rest
  through that fade: 2.9%, for 15.8% without the fade; a red box in the sun adds 0.75-1.25 of what it adds at rest to
  their red; the frame it starts changes nothing, the frames of its move step a point's light by at most 12% (10.1% in
  one frame of the fade, at most 5.3% in the others, which is what the move itself steps by), the frame it stops is
  within 25% of a resting prop's light at every point (20.7%: its light is there, not yet the resting prop's),
  no later frame steps by more than 6% (4.3%), the handover to its static voxels included, c_GIMoverRestSeconds
  later by the renderer's clock, where without the fade one frame stepped 26.1%, and through the handover a point's
  light leaves the range between the two forms' by at most 4.5% of it (3.3%); a resting prop makes no brick and no
  dispatch, and one that moved, rested and faded leaves a fresh renderer's voxel textures to the byte and, once the field's
  history has forgotten the move (`c_HistoryFadeFrames`, 64 frames more), its points' light within 1% (0.38%); one
  that moves, pauses until it has rested and moves on while its voxels still fade, all while the camera walks and the
  levels' windows scroll under its bricks, leaves the voxel textures of a prop that stood still, to the byte, at High
  and at Low, its points' light within 1% of the still prop's; in the Cornell box with every bounce a 0.7 m box that
  stops takes at least 55% of the light a resting box takes from twelve points around it in that frame (87.9%; 69.1%
  without the history), while it waits no frame steps a point by more than 3% (2.3%), through the handover no frame
  steps a point by more than 32% (8.5%; 27.6% without the history) nor does a point leave the range between the two
  forms' by more than 18% of its light (14.9%), faded it is a fresh renderer's within 0.67% (0.45%: the turns' weights
  in histories of other lengths), and while it moves steadily the points' largest second difference stays under 6.4%
  (4.3%; 3.6% with movers' histories of at least 8 frames, not kept; 19.1% without the history, before its leading face: a
  bound on a known fault, What it cannot do)),
  `GlobalIllumination`'s "A moved object leaves no trace", `Renderer.VoxelClipmap`'s "A moving proxy is listed for the
  dynamic layer, and nothing is while nothing moves", "A proxy that rested stays in the dynamic layer until its regions
  are taken", "Movers past the
  dynamic layer's bricks or boxes are left out", "Where a proxy starts to move or rests, the bricks around it fade by the
  clock" and "Movers come before fades in the dynamic layer's slots", and `PerfGPU.Renderer`'s "Global illumination's
  moving objects' cost at 3840x2160".
- **Measures and references** (wave 10, GI-0; `research/gi-wave10.md` of the wave's plan, sections 5 and 6): what the GI
  steps are scored by, each a GPU test whose bounds hold 0.9.0's values (a step that improves one tightens its bound).
  - **The Cornell grid** (`GlobalIlluminationStitching`'s "The Cornell box's whole room against the path-traced reference"):
    the gi view at 2,008 points 0.25 m apart on the back wall, floor, ceiling and colored walls (1,179 visible from the
    look-dev camera) against `TraceCornellReference` (6,000 paths): mean |log2| 0.434, 60.9% within 1.25 times and 77.4%
    within 1.5, 36 points under a quarter, the back band (z under -1.5) at p10 0.31 and median 0.79, the faces' medians
    0.85 (back), 1.18 (floor), 1.08 (ceiling), 0.94 (red) and 1.02 (green).
  - **The triangle tracer** (`StrataTests/src/Renderer/TriangleTracer.h`): a CPU path tracer over a scene's mesh triangles
    (a median-split hierarchy; materials' base color times one minus metallic and their emission, no texture maps; the
    brightest sun with shadow rays, a constant or procedural sky without the sun's disk; it refuses what it cannot model:
    texture maps, transmission, atmospheres, environment maps, active point, spot and rect lights, skinned meshes and
    meshes that cast no shadow, each named; `Renderer.TriangleTracer`). `Trace` returns E/pi from what a point's hemisphere sees
    (the gi view's indirect light; direct sun excluded), with one bounce or every bounce, from cosine paths;
    `ParallelFor` runs points on all cores. Checked (`GlobalIlluminationReference`'s "The triangle tracer agrees..."):
    against `TraceCornellReference` (the same box as meshes: mean ratio 1.003, root mean square 0.07, the noise of both)
    and against `SunRoomReference` at 512 x 512 directions with one bounce (walls and ceiling within 6%); its sky against
    the field's on open ground: 1.00.
  - **Gaps and wall feet** (`GlobalIlluminationReference`'s "The yard's gaps and the sun room's window wall..."): the yard's
    ground in the car's 15 cm gap reads 1.06-1.26 of the reference 0.1 m in and 0.04-0.06 at 0.25 m in, 0.91-0.95 at its
    edge, the lamp post 0.66-0.88, the sun room's window wall's foot 0.74-1.03.
  - **Thin walls** (`BuildThinWallRoom`, 0.2 m walls; "The thin-wall room's walls from 8 m on both sides..."): the sunlit
    west wall's outside reads 0.76 (median), the north wall's inside through the doorway 2.25 (the outside's light leaks
    through the one voxel of level 1).
  - **The audit rooms** (`BuildRuin`, `BuildPuzzleRoom`: the action audit's ruin and the puzzle audit's Room 1, each with
    the box Fit to Room fits, baked three times as `lighting.bakeProbes` does; `StrataTests/src/Editor/GPUAuditRoomTests.cpp`,
    "The audit rooms with their fitted probes against the triangle tracer"): the field, GI on and GI off (the diffuse view
    over the albedo, sunlit points left out) against the tracer's every-bounce reference from 3.5 and 11.5 m. The walls'
    medians from 3.5 m: the ruin 0.35 with GI on and 2.02 with GI off, Room 1 0.23 and 4.21; from 11.5 m the far wall lies
    beyond High's field and GI on is the probe's light (2.10 and 4.59). The probe baked without GI is one and two stops too
    bright: gate line 9 cannot hold by GI work alone. The floor in the field (the gi view) from 3.5 m reads 0.33 in the
    ruin and 0.24 in Room 1, as their walls do (bounded at 0.29 and 0.21); with GI on 0.34 and 0.24 (bounded at 0.30
    and 0.21; GI-0's and GI-1's logs both read 0.34 for the ruin, the 0.32 of GI-0's report was no logged value). The case also prints the reference's light
    where the ruin's skeleton and the knight stand (GI-1's measures).
  - **The ruin's characters** (`GPUAuditRoomTests.cpp`, "The ruin's characters' places against the triangle tracer, at
    rest and moving, and their specular with GI on and off"; wave 10, GI-1): a gray sphere (0.4 m, roughness 0.35) where
    the knight stood in the action audit's shot 11 and one where Skeleton (2) stands, each from a camera in the ruin,
    their sides out of the sun against the tracer: GI on 0.35 and 0.27 (the field 0.36 and 0.28, GI off 0.88 and 1.75);
    moving (oscillating a centimetre a frame, so in the dynamic layer as an oriented box, as a walking character is; the
    audit's characters are skinned, which it does not measure) 0.32 and 0.27; their specular is the same with GI on and
    off (30.3 and 19.1 nits). The plan's half of the reference is not met by the gather: the merge reads the ruin's sky
    through its openings at about a fifth of the tracer's (GI-2's step), and the never-black floor leaves it as it was.
    The sample's own ruin (KnightsRuin, in the editor, from inside its doorway, GI on): its floor reads a median of 30
    of 255 in the gi view with the scene's screen-space occlusion, 30 without it and 27 with the walls' material instead
    of the wood (no pixel under 10): neither the occlusion nor the floor's maps darken it; the field's light there is
    the merge's.
  - **The thin gap against the tracer** ("A thin gap takes field light beyond the finest voxels", above): the tracer's
    light 0.02-0.2, 0.2-0.5 and 0.5-1 m under the yard's car, 0.30, 0.093 and 0.053 of the open ground's, bounds High's
    inner bands from both sides.
- **What it cannot do** (so far): the history (above) takes 5-18% off the clouds by `blotch.py`'s measure: what is left
  is the probes' own interpolation, 0.5 m apart, and the walls' color bleeding. The white furnace's sphere reads 0.979
  at its center (0.979 before the history), 0.947 off the probes' grid (0.892 before the bent merge, GI-2), a glowing
  closed box 5-9% low with one bounce; the tests hold what is measured, 3% is the goal. The Cornell box's probes beside
  the panel catch it with one ray in some turns: its settled blocks step up to 0.27% a frame (0.25% elsewhere). Light
  that changes keeps a history of a few jumps of its change: a slow sun's bounce trails it by about two jumps (half a
  degree), and a mover handed over to the static layer takes about 20 frames to show the static voxels' light. Neither
  amortization measured (half of cascade 0's probes a frame, one sub-ray in the middle cascades) was kept: History,
  above.
  The field resolves no more than its probes, 0.5 m apart at High and 1 m at Low (Ultra's near probes 0.25 m within about
  5 m of the camera: Near probes, above). In the Cornell box at High a row of small hard-edged dark notches (the voxels'
  edges; black until the never-black floor) remains where the sphere meets the floor, with soft lighter streaks at its
  left, and the floor in the gap between the tall box's back-left corner and the red wall falls to 0.22 of its
  neighbour's light within a voxel (the stitching case reports it); since the finest voxels' window moved down, a soft
  dark patch also lies on the floor along that box's left face (0.6 m by 0.2 m of it under half of what the lit picture
  read before, the darkest 0.26; the cause is not established: the release notes' Known issues), and the floor 0.3 to
  0.6 m from the sphere's contact is darker than it was. The nook between the tall box, the red wall and the back wall,
  pure black up to about 2 m from the look-dev's camera (7 m in front of the back wall) until the orphan rule (The
  light, above), reads 0.29-0.43 of a path-traced reference (`TraceCornellReference`) from there and about 0.5-0.6 from
  4-6 m. What stays is the merge's parallax: against the reference, cascade 0's probes in the room's back read 2.5-4
  times too dark and those in front 1.2-2.7 times too bright (their faces, 2026-12-04), which no history changes (it
  averages the rays' turns, not the parents' places). The yard's ground under its car (15 cm clear: under two voxels)
  keeps the never-black floor's light (about the triangle tracer's 0.5-1 m in), applied after the screen-space occlusion
  the look-dev yard runs (its Post Process's default; applied before it, the strip stayed nearly black: 8,688 pixels
  under 10 of 255 at 1920 x 1080, 10,622 in 0.9.0). The look-dev's 1280 x 720 gi view now has 649 such pixels (3,620
  with the floor before the occlusion): the strip reads about a twentieth of the open ground, which the view's curve
  draws at 9-12 of 255. The lit frame draws it at under 10 of 255 in 3,206 pixels (3,638), as it should: the tracer
  gives the ground 0.5-1 m under the car a twentieth of the open ground's indirect light, beside ground the sun lights
  directly. The notches are floor the camera sees through a gap of 6-15 cm under the sphere (0.3-0.5 m from its
  contact), thinner than a voxel: the sphere's voxels (every voxel a face reaches into is solid) rest on the floor's
  there, so no probe sees those points, and the view ray from them grazes the sphere's voxels for more than 0.6 m
  (measured: retesting each probe against where the view ray leaves the closed voxels, darkening by the clearance above
  the surface, and stopping the visibility point before the next solid left them black or drew new contours). The box's
  gap lies in the panel's full shadow (no direct light at any of its probes, computed from the scene), but the probes in
  front of it read the panel through the cascades' merge, whose parents beside the box see past it: 17 times their
  neighbours in the shadow, blended in linearly. Interpolating the probes' light in log space smoothed that (0.43-0.45)
  but darkened the floor by 6% at High and halved Low's, and put new dark spots elsewhere. Neither denser probes (a 0.25
  m cascade 0, measured: no better there, and steps and corners worse with 10 cm voxels) nor a per-pixel march through
  the voxels (measured: 0.16-0.24 at the rim, junction speckles, 1.6-2.2 ms more at 3840 x 2160) met the goal; at Low
  whole cells of probes beside the box and the sphere lie in the coarse voxels' solids, so the floor
  and walls there still step and go black, and its ceiling's junctions with the walls darken within a voxel. Low bounces once:
  with every bounce its Cornell box is about 1.8 times as bright as High's (ceiling 165-235 nits per albedo against 89-142).
  Denser probes near surfaces are the next step. Walls thinner than two voxels go two-sided
  (dark from both sides), thin props blur into
  blobs of whole voxels, characters are not in the voxels (they receive the field; they neither occlude nor bounce light),
  moving objects are in them as their submeshes' bounds (oriented boxes with soft edges: a ball or a hollow shape shades
  and bounces as its bounds do while it moves. A quarter of a second after a mover stops, its triangles' voxels take
  the box's place, and the light beside it changes by what the two forms differ by: up to 26% of a point's light 0.3 m
  from the test's box, whose static voxels are whole ones, and more for a mesh that is no box; with every bounce in a
  closed room more still: the look-dev's Cornell box (a blue 0.7 m box that slid and stopped, 2026-11-18) shows in the
  frame it stops 59% of the resting box's shade and tint on the tall box behind it, 72% on the sphere and 25% on the
  floor to its left, by the regions' mean color, and the test's twelve points around it 69.1% of the light the resting
  box takes from them, a point up to 50.7% of its light off. So "its light is in place the frame it stops" holds in
  part: the object's light is there, the resting object's is not yet. The cause is the box's soft, fractional edge
  against the whole voxels its triangles make, which reach up to a voxel further at every level: with the box written
  as whole voxels (every voxel it overlaps full; an experiment of 2026-11-18, not kept, because whole voxels pop as a
  mover crosses them: the lab's 15%) the last frame of its wait was the resting box's within 2.3% of every point's red,
  where the soft box's is up to 73% off. The fade spreads the difference over
  another quarter of a second, but not evenly, and not all the way between its two ends. Under the open sky the
  test's frames step by up to 4.3% then, and by up to 10.1% in one frame of the fade after a start (the others 5.3%,
  the move's own), with second differences of 2.9% from rest through the start's fade and 3.1% through the stop (the
  flicker measure's 2% holds for the steady move alone: 0.53%), and a point's light leaves the range between the two
  forms' by up to 3.3% of it. In the Cornell box the light beside the box first moves away from where it ends (the
  blue on the tall box rises 11% before it falls to 27% under where it began; a point leaves the range between the
  two forms' by up to 14.8% of its light), and one frame two thirds into the fade steps the floor 0.3 m beside the
  box's back by 27.6%: there the fade does not divide what the two forms differ by (117 against 86.5 nits per albedo).
  And the steady move is smooth beside the box's way only: where its leading face passes a row of cascade 0's probes
  (0.5 m apart at High) the floor before it pops. In the Cornell box the floor 0.2 to 0.45 m before the face darkens as
  the face nears the probes (116.6 to 99.7 nits per albedo over six frames at 2.5 cm a frame), rises for the four frames
  the face takes through the probes' voxel, falls when it leaves it (100.4, 101.7, 104.0, 110.5, then 97.1) and steps on
  (102.2, 108.7, 106.1, 103.2): second differences of 19.1% of the light there, 8.7% beside its corner, 3.4% on the tall
  box behind and under 1.6% at the other points, for the flicker measure's 2% (0.53% beside the way under the open sky,
  where no measured point lies before a face that moves along its normal). The look-dev's frames
  (`lookdev/gi-movers/2026-11-18-frames`, 3840 x 2160) show it too: the mean of a 180 x 110 pixel patch of floor before
  the face rises from 161.5 to 170.0 of 255 over four frames and falls to 160.0 in the next, the same with FXAA and TAA,
  while the tall box's and the sphere's regions change by a code a frame at most. Found 2026-11-18 by the closed room's
  case. The cause is the probes' move, not the voxels (the occupancy a box writes rises evenly as a face advances):
  `GI/ProbeValidity.comp` reads the layer as it reads still surfaces, and its rules are choices. A probe the box's soft
  edge covers is pushed off it along the surface's normal by the share covered, and only the voxels a face passes
  through carry a normal: the probe (on a voxel's center at High) is pushed ahead of the face, out of the soft edge its
  rays along the face are absorbed in, exactly while the face crosses the probe's own voxel (the four rising frames, by
  the code and the frames' timing); then the normal is gone, the push with it, and the relocation's search places the
  probe (the fall), among candidates 5 cm apart whose order changes every few frames as the face moves on. It
  happens once per row of probes, not per voxel: with the case's move begun 0.5 m earlier (a run of the second fix
  round) the same floor point changes smoothly while the face crosses the voxels between two rows (127.7 to 117.5 nits
  per albedo over eighteen frames), and a floor point 0.37 m before the row 0.5 m back shows that row's sequence twenty
  frames earlier (142.1, 146.5, 146.7, then 133.9). Two experiments of the second fix round, neither kept, measured
  in the closed room's case: with cascade 0's probes left
  where the grid puts them (every still scene's probes on walls then die) the largest second difference there is 3.08%
  and no frame falls: the light dips from 117.8 to 98.4 as the face nears the probes and returns to 116.0 as the box
  covers them (smooth: what a row of probes 0.5 m apart resolves of a face that passes it); with the way out of the
  box written into all its voxels (a normal inside it too, so the push holds) 9.7%: the fall is gone, kinks where the
  push starts and ends remain, and by the code the search still follows once the push no longer clears the box. So
  nothing the layer writes removes it: the probes must take their places from the static voxels alone, and the
  layer only cover them (lower their validity). That is another design: the placement pass run on the voxels with the
  layer put back, a pass for the layer's cover, and an answer for the two hand-overs, where the static voxels change
  in one frame under a fade (a probe the resting object had moved off its surface would step in the frame the object
  starts). It is the movers' next step, with the fractions below. Measured in wave 10 (GI-1) and not kept: placement on
  the static voxels alone, the layer only lowering validity, brought the closed room's second difference to 1.83% (3.61%
  with a history's floor of 8 frames alone, also not kept, 4.25% in 0.9.0), but the hand-overs broke as foreseen: the static layer
  loses a starting prop in one frame, so a prop that starts stepped its points by 10.8% (bound 1%), a moving prop shaded
  the ground beside it 1.38 times as much as at rest (bound 1.15) and the hand-over left the forms' range by 7.7-9%
  (bound 4.5%). Its patch lies with the wave's plan (`captures/gi-1/p4a-static-placement.patch`). One lead was ruled out
  before: scaling the light of the floor's layer under the box's edge by its own share of the occupancy left the 19.1%
  as it was.
  What is left of the hand-over are single events a blend of voxels cannot divide: a probe the object covers changes
  its way out (the relocation takes the lowest of some occupancies; not that of cascade 0 alone: with those probes left
  in place, the experiment above, a frame of the Cornell box's hand-over still stepped a point by 30.7%), the sun's walk
  lets go of voxels under `c_GITouchOccupancy` at once, and a voxel is lit or not. Holding the leaving form until the
  arriving one stands (a larger of the two instead of
  their mean; tried 2026-11-18) moved the Cornell box's step three frames earlier without making it smaller (27.2%) and
  made the open ground's worse (steps of 7.4% for 4.3%, second differences of 8.1% for 3.1%). A fast object leaves its
  old place fading for that quarter second, and one that is set down
  elsewhere fades in there where its old place's voxels reach. A box that grows into its voxels' shape before it
  rests would move the same difference into the wait, not remove it: the two forms agree only if static voxels hold
  fractions too, which changes every still scene's bits (the next step, if the owner funds it); movers past 64 boxes
  or the layer's bricks
  are in no voxel until they rest), textured albedo and emission
  count by their maps' means (models colored from one shared palette map, as the ThirdPerson sample's Kenney models are,
  take the palette's mean everywhere: one mauve for grass, wood and rock), double-sided materials' voxels have no facing
  (the voxels view shades them flat), glowing values above 65,408 nits clamp, and an editor top view far above a scene
  shows its coarse levels only. A white sphere under a uniform sky reads 2.1% dark at its center and 3.5% at its rim (one
  bounce; the white furnace case, `GlobalIlluminationJoin`, asserts 3% and 4%; 3% at the rim is the goal; the ambient cubes
  read 6.8% there). Neither the form nor the bounces decide what is left (every bounce: 2.1% and 3.0%): a probe within two
  voxels of the
  sphere loses the rays that skim it to the voxels' layer about the surface, which absorbs them at a grazing angle and
  sends nothing back (a probe 8 cm off the sphere holds 0.81 of the sky along the normal, with one bounce and with every
  bounce; marched without the lead-in, or without the origin's sample, the sphere read within 1% of the same). So the loss
  depends on where a surface lies among the probes: the same sphere at (0.13, 0.07, 0.21) reads 9.8% dark at its center and
  2.9% at its rim (the same case holds the center within 10.5%, the rim within 4%). Pushing cascade 0's probes a voxel
  off the surfaces around where they land (clearance: on each axis the occupancy a voxel behind against a voxel ahead;
  measured, batch 2) read that sphere 3.5-3.8% dark at its center and took the largest step at a probe plane from 6.1% to
  1.7% on the Cornell box's ceiling and from 5.3% to 3.7% on its floor, but its side walls by the ceiling fell to 0.38 and
  0.48 of the light 0.1 m from the corner (0.53 and 0.64; the corners' case asserts half), its sealed twin let in ten
  times as much (0.026 nits for 0.003 with every bounce, of 656 in the open room) and the sun room's image settled at
  frame 13, with the flag, instead of two frames before it; with two voxels of clearance a Low probe 0.5 m above a floor
  also found it 1.08 m below (0.57). Not kept: the walls' loss by the ceiling is not understood. Measured instead (batch
  1): correction 7b's 8 x 8 octahedral tile read the
  rim 4.3% dark but its bilinear reads creased the Cornell box's sphere; the harmonics for re-injection made the bounces
  cycle (above); a stricter facing of the probes (from 0.05 instead of -0.05) moved the rim by half a percent only. Its
  light ends at the field's edge around the camera (High: full within 7.5 m horizontally and 5.5 m up and
  down, Low within 7 m and 2.8 m, faded to today's light over the next 2 m), which can show outdoors as the edge of a
  bubble. The reach stays where voxel level 2 holds every point while a scroll's slab waits to be voxelized and the camera
  moves on up to a step (`ComputeLayout`; Low's level 2 holds 4.8 m up and down), since a point no level holds takes
  today's light at once. A surface that sees none of its eight probes gets none of their light (dark, never the sky; at
  most the thin gaps' light, a few percent of the light at the gap's opening), and one they see little of gets little:
  gaps, recesses and ledges under about two voxels and wall bases beside bright patches go nearly black, outdoors too,
  where they are darker than without GI (the yard's pool box, ThirdPerson's ledges and fence rails, and its ground
  folds, about half as bright since the finest voxels' window moved down). The sun room's window wall
  shows why at its foot: the row of probes 0.15 m above the floor sees the sunlit patch only at grazing angles, which their
  64 directions (about 25 degrees apart) do not resolve, so at one bounce every face of those beside the window reads 0.0-0.1
  (those under it, which see the sill's light, 30), and the wall's foot, between them and probes under the floor, goes black
  (0.15 against the reference's 33-158 nits per albedo from the west corner to the window); beside the window at 1.5 m the
  wall reads up to 1.8 times the reference near its edges, falling to 1.0 a metre away, which shows as darker bands either
  side of a glow.
  Before the cell march (above) the marches absorbed by the trilinear occupancy alone; the cell variants measured then
  (W10-GI-3, not kept, all at High and Low in the GI suites): absorbing each segment of a march at its first solid cell (a DDA through the cells, the
  voxel's occupancy times the gain there) opened Low's sun-room window that the occupancy's blur nearly closes at a half
  spacing's offset (the open room 69-71 nits for 12), but let light into the sealed room (up to 0.005 of the open room's
  at High, 0.03 at Low, against 0.0017) and read 10-25% dark in closed rooms (the glowing closed box's floor 0.88 for
  0.94, the emissive wall's floor 0.71 for 0.84 at 0.5 m, the Cornell box's median 0.76 for its pass). The leak is not the
  cells (the flood above finds them watertight) but rays that start inside solid geometry, in the open cells a wall's
  voxels keep between its faces: rays whose first point is solid all around (trilinear occupancy 0.99) given no light
  and no transmittance took the sealed room at High to 0 and Low's offsets but the first to under 0.0002. The darkness is
  the cascades' own: near a surface, rays that the blur absorbed within their interval now reach their parents, which
  lose the rays that skim the surfaces. Reading the hit's light per voxel (each voxel faced by its own normal, only the
  voxels the ray's last open point sees through the cells, none two-sided) changed neither. Gating the occupancy's
  absorption by the cells (a sample absorbs only where a solid cell lies within a step and a voxel ahead) kept the
  Cornell box and the car's ground but still let light into the sealed rooms and darkened the emissive cases. Those
  measures predate the cell-scale fill, which makes a closed mesh's cells solid between its faces (no open cells for a ray
  to start in); with it, the cell march above keeps the closed rooms' light (the glowing closed box, the emissive wall and
  the Cornell box pass) and the sealed rooms dark.

### Light units and exposure

- **Balanced light by default:** the `basic3d` template lights its scene with the Clear sky preset (`R/SkyPresets.h`): the
  physical atmosphere with the component's default air and a 120,000 lux sun above it, 40 degrees up at the azimuth 20
  (`ProjectTemplates::GetBasic3DSunDirection`), shadows of a 0.53 degree sun: flat ground in the sun gets at least five
  times the light of flat ground in shade (`GPU.Editor.Lighting`; 0.6.0's template gave 2.4). New procedural skies have
  0.6.0's colors times 0.25 (zenith 0.045, 0.08, 0.155; horizon 0.165, 0.185, 0.21; ground 0.055, 0.05, 0.045 nits), a
  ratio of about 8.4 with the default 3 lux sun 45 degrees up, as the atmosphere's (`GPU.ProceduralSky`); stored skies keep
  their colors. The editor's preview sky for scenes without light uses the new defaults.
- **Sun and sky presets** (`SkyPreset`, `GetSkyPresetValues`, `GetSkyPresetSunDirection`; the values are command API):
  | Preset | Sky | Sun |
  | --- | --- | --- |
  | Clear | Atmosphere: density 1, haze 1, ground albedo 0.3 | 40 degrees, 120,000 lux, 0.53 degrees soft |
  | Hazy | Atmosphere: density 1.2, haze 4, ground albedo 0.3 | 35 degrees, 120,000 lux, 0.53 |
  | Overcast | Procedural: zenith (2600, 2650, 2750), horizon (2200, 2250, 2300), ground (400, 380, 360) nits, no disk | 60 degrees, 1,500 lux, 10 (the softest) |
  | GoldenHour | Atmosphere: density 1, haze 1.5, ground albedo 0.3 | 6 degrees, 120,000 lux, 0.53 |

  `lighting.applySkyPreset {preset, sky?, light?, sunElevation?, sunAzimuth?}` writes them in one undo step (the running
  copy while playing): the sky light's source and settings, the directional light's rotation (keeping its azimuth, measured
  on the direction toward the sun, unless `sunAzimuth` is given; 20 for a new light; a light already within
  `c_PresetDirectionTolerance` of the preset's direction keeps its rotation, so a preset applied again records nothing),
  intensity, color and softness. The active Post Process's exposure must not clip a real sun: a manual one turns automatic
  with no compensation (`autoExposureTurnedOn`), and `AutoExposureMaxEV` below 15 rises to 16. It creates "Sky" and "Sun"
  when the scene has none and returns `groundIlluminance` (the atmosphere's transmittance applied,
  `Atmosphere::ComputeSunTransmittance`). The Inspector's Sky section has a button per preset.
- The shading computes photometric quantities without a factor between them, so every intensity has a unit (the
  descriptions and the Inspector's tooltips name it; `Renderer.LightUnits` checks them):
  - `DirectionalLightComponent::Intensity` is illuminance in lux on a surface facing the light, times `Color`
    (`Forward.frag` shades `Color * Intensity * NoL * BRDF`).
  - `PointLightComponent::Intensity` and `SpotLightComponent::Intensity` are luminous intensity in candela, times
    `Color`, with an inverse-square falloff windowed to zero at `Range` (`Include/PBR.slang`). A point light emitting P
    lumens has P / 4pi cd. A spot light's candela is along its axis and is not spread over its cone: narrowing the cone
    does not brighten it (P lumens in a cone of half angle t would be P / (2pi (1 - cos t)) cd).
  - Luminance in nits (cd/m^2): the sky, which is an environment map's values (or the procedural `ZenithColor`,
    `HorizonColor`, `GroundColor`, and the sun's disk, `SunIntensity` times the directional light's color) times
    `SkyLightComponent::Intensity`; `AmbientColor` times `Intensity`, the luminance of a uniform sky lighting the scene
    while there is no environment; and emission, `EmissiveColor * EmissiveIntensity` times the emissive map. A uniform
    sky of L nits gives pi L lux on the ground, and a white matte surface under E lux shows E / pi nits.
  - The glTF importer reads `KHR_lights_punctual` (candela, lux) and the emissive strength 1:1. Nothing is rescaled:
    0.5.0's scenes keep their values and render as before. The defaults (a 3 lux sun, 10 cd point and 20 cd spot
    lights, a procedural sky of under 1 nit) are a dim scene that exposure 0 shows at about middle gray; a scene may use
    real values instead, with the exposure to match.
- Exposure: the tonemapper sees `L * M`, L the scene's luminance in nits and M the multiplier of the exposure buffer
  (`SceneRenderer::UpdateExposure`; the HDR target holds `L * P`, see the pre-exposure below, and the tone mapping applies
  `M / P`). Manual exposure: `M = 2^Exposure` (registered within [-16, 16]). Automatic
  exposure: `M = 2^Exposure * 0.18 / 2^a * 2^k`, where `a` is the log2 average luminance metered by `Exposure.comp`'s
  histogram (`Include/Exposure.slang`: [-12, 16] in 254 bins of 0.11 EV, the pixels outside the
  `AutoExposureLowPercentile`-`HighPercentile` window left out, weighed by `AutoExposureMetering`), adapted and clamped to
  [`AutoExposureMinEV`, `AutoExposureMaxEV`], and `k` the exposure key ("Post-processing"): the average lands on middle
  gray, and `Exposure` compensates. Where the tone curve shows that middle gray on the display depends on the curve:
  Filmic (the default since 0.7.0) shows 0.18 as 0.18 (sRGB 118) and needs no compensation; ACES shows it at 0.106 (sRGB
  91, about 0.8 EV darker), Khronos Neutral at 0.14 (sRGB 105) and AgX at 0.215 (sRGB 128).
- A camera: a reflected-light meter calibrated with K = 12.5 reads EV100 = log2(L * 100 / 12.5) = log2(L) + 3 for an
  average luminance L, and the manual exposure that puts L at middle gray is log2(0.18 / L) = 0.53 - EV100. So
  `Exposure` is about 0.5 - EV100 (a "sunny 16" scene, EV100 15, is about -14.5), and `AutoExposureMinEV` and `MaxEV`
  are EV100 - 3.
- Reference values (an average albedo of 0.18 gives the manual exposures):

  | Light | Value | Exposure |
  | --- | --- | --- |
  | Direct sun, mid-morning to noon | 32,000 to 100,000 lux | -13 to -15 |
  | Clear blue sky, away from the sun | 3,000 to 8,000 nits (10,000 to 25,000 lux on the ground) | -12 |
  | Overcast day | 1,000 to 10,000 lux (a sky of 300 to 3,000 nits) | -8 to -12 |
  | Office lighting | 300 to 500 lux | -7 |
  | Full moon | 0.1 to 0.3 lux | +3.5 to +5 |
  | Household lamp of 800 lumens | 64 cd | |
  | Candle | 1 cd | |
  | Computer monitor, lit sign | 100 to 300 nits, about 1,000 nits | |
- Pre-exposure: the HDR targets are RGBA16F (at most 65,504; `SanitizeHDR` clamps at 65,000; below 2^-14 values lose
  bits), where a 100,000 lux sun on a white surface (about 32,000 nits), its highlights and a real sun's disk (about
  1.3 billion nits) do not fit. So every writer of the HDR target multiplies its luminance by the frame's pre-exposure P,
  a power of two (`FrameConstants::TemporalParams.y`): the forward passes (opaque and transparent, fog included), the
  sky and the clear color; the luminance histogram and bloom's threshold divide it out, the tone mapping applies `M / P`
  and the temporal history is rescaled by `P / P_previous`. Multiplying by a power of two is exact unless a value
  overflows or becomes subnormal, so P changes no image otherwise (`GPU.SceneRenderer.PostProcess`; `.Lighting`: a closed
  scene with a glossy sphere lit by 65,536 lux at exposure -16 and by 1 lux at exposure 0 render bit-identically).
  - Choice (`SceneRenderer::ChoosePreExposure`, `SceneRendererStats::PreExposure`): forced by
    `SceneRenderOptions::PreExposure` (tests, bakes, renderers whose images are compared with each other's: they set it
    on both sides); with manual exposure the power of two nearest `2^Exposure` (1 at 0); with automatic exposure the
    power of two nearest a quarter of the renderer's own metered multiplier (`c_PreExposureHeadroomStops` 2, for the
    sun's disk in view), which a ring of `BufferReadback`s copies after the exposure pass (in `GPU.Post`) and the next
    frames poll without a stall; P changes only when it is off by more than one stop, within 2^-24 to 2^24.
  - A renderer starts at P = 1, and again after `ResetExposureAdaptation` (`JumpExposureAdaptation` only jumps the
    adaptation and keeps P). `PreExposureSettled` is true when P is forced or manual, or once a readback of the
    renderer's metering of a frame drawn with the current P arrived and kept it: until then the frame's brightest and
    darkest values may have clamped or lost bits, so `viewport.capture` and the project's picture (`ProjectThumbnail`,
    `c_MaxExposureFrames`) wait for it, bounded by 8 frames, and their incomplete frames start TAA's history again.
  - A real sunlit scene meters around EV 15, so `AutoExposureMaxEV` defaults to 16, the top of its range (12 until 0.5.0:
    files that store 12, as 0.5.0 saved the default, keep it; `component.add` and the Basic 3D template give 16, which
    changes a scene without a `Post Process` only where its metered average exceeds 2^12 nits). P is then about 2^-19,
    two stops below the metered multiplier (about 2^-17.5).

### Post-processing

The passes from the TAA resolve to the display image live in `Renderer/SceneRendererPost.cpp`: depth of field
(`GPU.DepthOfField`) and motion blur (`GPU.MotionBlur`), then `RenderPostHDR` (the exposure, the bloom and the lens
flares) and `RenderPostDisplay` (the tone mapping, then FXAA or the morphological anti-aliasing), recorded in the
`GPU.Post` stage. Their GPU data is in `Renderer/PostProcessData.h`, the CPU twins of their shaders' math (for tests) in
`Renderer/PostProcessMath.h`. People's guides: `Docs/Manual/Camera.md` (the camera's image) and
`Docs/Manual/AntiAliasing.md`.

- **A new effect** runs in `SceneRendererPost.cpp` between the TAA resolve and the tone mapping (its passes go into the
  GPU stage they belong to: `GPU.Post` for a pass of the exposure, bloom and tone mapping's chain, as the lens flare's
  between the bloom's downsamples and upsamples; a stage of its own for an effect of its own, as `GPU.MotionBlur` and
  `GPU.DepthOfField`, registered as "GPU timing" says), reads the frame's post source (the HDR
  image, the TAA's history or the motion blur's output: `PostSource`, one binding set per source) rather than a texture
  of its choosing, is turned off by `Tests::AddNeutralPostProcess` (so exact-pixel tests keep their meaning) and keeps the
  default image bit-identical when its property is at its neutral value. Exact-pixel tests also render with
  `Tests::ExactSpecification()` (no dither). Generated constants (`FilmicConstants`, `WhiteBalanceLocus.inl`) change
  only through their generators (`Tools/FitFilmic.py`, `Tools/GenerateWhiteBalance.py`), never by hand.
- **Parameters:** post passes take theirs by push constants or by buffers of their own, never by new `FrameConstants`
  fields (reading them is fine). The tone mapping reads `RenderData::TonemapConstants`, a volatile constant buffer
  (`m_TonemapConstantBuffer`, `b0`, std140) written once per frame right before its draw: its parameters outgrew
  the 128 bytes NVRHI allows push constants, and it grows only by appending vec4-aligned blocks, whose offsets its
  `static_assert`s check. Its versions need no reservation of their own: every frame that tone-maps writes
  `FrameConstants` first, and `ReserveFrameConstantVersions` starts a frame only while the frames in flight leave room for
  `c_MaxFrameConstantWrites` more of those, so at most `c_FrameConstantVersions - c_MaxFrameConstantWrites + 1` frames
  hold a version of it, within its `c_FrameConstantVersions`. FXAA takes `RenderData::FXAAParameters` by push constants;
  the overlays' copy into a target has a layout of its own (`m_CopyBindingLayout`).
- **Output and dither:** the last pass that writes the 8-bit (or 10-bit) display image dithers it, so gradients (skies,
  fog, dark falloffs, the vignette) show no bands. `Include/Dither.slang`'s `DitherToCodes` turns an encoded value v, in
  codes of the target (`levels` = 2^bits - 1, v clamped to [0, levels]), into `q = floor(v + n + 0.5)` with triangular
  noise `n = u0 + u1 - 1` of one code where that cannot leave [0, levels] (its noise power does not depend on v, so there
  is no noise modulation), and into `q = floor(v + u0)` within half a code of black or white: the mean of q is exactly v
  everywhere, and black and white stay exact. The noise is a static hash of the pixel (`MixBits`, `PixelRandom`, two
  streams per channel, so channels and neighbors are uncorrelated), the same every frame: invisible as a pattern at one
  code, nothing for TAA to accumulate, and still frames, captures and the two draw paths' comparisons stay
  deterministic. The shader quantizes itself: `q / levels` lies within half an ulp of code q, which UNORM targets store as
  q on every device that rounds to nearest (the GPU suites' twin test checks it).
  - Which pass: without FXAA the tone mapping dithers into the output; with FXAA it writes the `R10G10B10A2_UNORM`
    intermediate (`SceneRenderer::c_LDRFormat`, `GetLDRTexture`: the 4 bytes a pixel RGBA8 took, and a mandatory
    color-attachment format) undithered, and FXAA (or the morphological blend) dithers its output, so the noise is added
    once and the intermediate bakes no bands in. FXAA's thresholds (`c_EdgeThresholdMin`, about 8 codes) never take the
    dither's noise for edges. The film grain goes into the same last pass, before its dither, for the same reason
    (below). The overlays and the copy into a target (`Copy.frag`) are exact display colors over the dithered image.
  - Levels per target format (`GetDitherLevels`): 255 for the 8-bit UNORM formats (RGBA8, BGRA8, the swapchain's), 1023
    for `R10G10B10A2_UNORM`, none for the other formats `ValidateTarget` accepts (16-bit UNORM, the packed 5-6-5,
    5-5-5-1 and 4-4-4-4 formats). With overlays the tone mapping writes the RGBA8 output texture and the copy carries it.
  - `SceneRendererSpecification::DitherOutput` (on) turns it off; `SceneRendererStats::Dithered` says whether the frame's
    last pass dithered. Tests that compare exact codes, or that compare with values computed on the CPU within less than
    2/255, render with `Tests::ExactSpecification()` (no texture streaming, no dither); comparisons of two renderers of one
    specification need nothing, the noise being static. `PostProcessMath::DitherToCodes`, `PixelRandom` and
    `TriangularNoise` are the shader's twins in the same integer arithmetic (`Renderer.PostProcessMath`,
    `GPU.SceneRenderer.Camera`).
  - Thumbnails changed with the dither (`ThumbnailCache::c_Version` 5).
  - Cost: `GPU.Post` of `PerfGPU.Renderer.Post4K`'s frame (3840x2160, TAA, the tone mapping dithers) took 0.2446 ms with
    the dither and 0.2235 ms without it (medians of three interleaved runs each under `PerfLock.py`, RTX 5090 on the
    slower memory of 2026-10-27): 0.021 ms, twice the spec's 0.01 ms target. Six `PixelRandom` values a pixel (two hashes
    each) are what it costs; the noise stays as it is until a cheaper hash of the same statistics replaces it, with its
    CPU twin and `Renderer.PostProcessMath`'s statistics.
- **Tone curves** (`TonemapOperator`): Filmic (`Include/Filmic.slang`, `PostProcessMath::ApplyFilmic`) is the default of
  new Post Process components, of scenes without one and of the Basic 3D template; ACES, AgX, Khronos Neutral and
  Reinhard are unchanged, so scenes that stored them look as before. Filmic works on an inset color, per channel in the
  highlights after AgX's principle (a per-channel curve on a gamut drawn in toward white takes bright saturated colors
  to white instead of skewing their hue; the outset gives back the saturation the inset took), and on the color as a
  whole below middle gray: there it scales the inset color by the curve of its largest channel over that channel, and
  the two blend by a smoothstep over 0 to 4 stops of that channel (`c_FilmicChannelStart`, `c_FilmicChannelEnd`; the
  largest channel is on the curve either way, gray exactly). A per-channel toe raises the channels' ratios to its slope
  (about 1.5) and the outset's negative lobes push the weak channel to 0: dark skies, shaded foliage and blue flowers
  turned into deep primaries (a sky color at 1.7 to 1.9 times its chroma from -1 to -4 stops, its red clipped; ACES at
  the samples' old +1 EV 1.25 to 1.5). The curve, for t = log2(x / 0.18): below middle gray `y = 0.18 * 2^(Ct t + (C0 -
  Ct) tau (exp(t / tau) - 1))`, above it `y = 0.18 + 0.82 (1 - (1 - t / Tw)^q)` up to white at Tw stops, `q = C0 0.18
  ln2 Tw / 0.82` so the log-log slope is C0 at middle gray. `Toe` sets the toe's slope `Ct = C0 (0.85 + 0.5 Toe)`,
  `Shoulder` the white point `Tw = 6.5 + 3 (Shoulder - 0.5)` stops (5 to 8); both reach the shader through
  `TonemapConstants`' Filmic block (`PostProcessMath::MakeFilmicCurve`). The inset and outset matrices, C0 and tau are
  fitted by `Tools/FitFilmic.py` against targets stated in its header (middle gray, contrast, white, toe, hue in ICtCp
  within 10 and 6 degrees, the path to white, saturation at middle gray, a monotonic shape, and the shadows' saturation:
  at most 1.30 times the scene's chroma below middle gray) and written to `Include/FilmicConstants.slang` and
  `Renderer/FilmicConstants.h`: never edit them by hand (`FitFilmic.py --check` checks the committed ones);
  `Renderer.PostProcessMath` checks the targets again on the C++ reference and `GPU.SceneRenderer.Camera` the shader
  against it. As fitted (C0 1.398): the sky color keeps 1.15 of its chroma from -6 stops to middle gray, skin 1.05,
  foliage 0.98 (ACES at +1 EV: 1.5, 1.4, 1.26), hue within 8 degrees on the saturated colors and 5 on skin, foliage and
  sky; a dark sky (0.02, 0.06, 0.15) shows at sRGB (11, 60, 99), where the per-channel toe showed (0, 39, 95).
  Thumbnails changed with the default curve (`ThumbnailCache::c_Version` 6) and its shadows (8).
- **Color** (`PostProcessMath::MakeColorGrading`, `TonemapConstants`' color block): on scene-linear light after the bloom
  and before `Contrast` and the curve, `c1 = M c` with `M = diag(ColorSlope) * W`, `c2 = max(c1 + ColorOffset * 0.18, 0)`,
  `c3 = 0.18 (c2 / 0.18)^ColorPower`; `Saturation` stays after the curve. The white balance `W`
  (`PostProcessMath::GetWhiteBalanceMatrix`, double precision, cached by the renderer per temperature and tint) shows the
  light it names as white: the white locus at `WhiteBalanceTemperature`, moved along the locus's normal by `0.02 *
  WhiteBalanceTint` in CIE 1960 (u, v) (positive assumes a greener light: the image turns magenta), scaled to sRGB's D65 in
  the cone space of CIE 159:2004's CAT02 (von Kries). The locus (`Renderer/WhiteBalanceLocus.inl`, written by
  `Tools/GenerateWhiteBalance.py`: never edit it by hand) is the CIE daylight locus from 5000 K (shifted by 5e-5 so that
  6500 K is D65 exactly), Planck's law against the CIE 1931 observer to 4000 K, blended between, every 5 mireds. 6500 K and
  tint 0 return the identity without arithmetic, and a grading that changes nothing leaves `ColorFlags` 0, so the shader
  skips it (a uniform branch): the defaults render bit-identically to no grading.
- **Exposure** (`UpdateExposure`, `Histogram.comp`, `Exposure.comp`, `RenderData::ExposureParameters`, 64 bytes):
  - Adaptation: toward a brighter target at `AutoExposureLightSpeed` (3 per second: light adaptation, eyes leaving a
    tunnel), toward a darker one at `AutoExposureSpeed` (1.5: dark adaptation), each `1 - exp(-dt * speed)` of the way per
    frame (1 on a reset or at speed 0). `dt` is the wall clock between the renderer's frames, at most 0.25 s, or
    `SceneRenderOptions::AdaptationSeconds` (tests and tools that step time).
  - Metering: `Average` weighs every pixel 1 (0.6.0's histogram); `CenterWeighted` (the default) weighs a pixel
    `round(16 (0.25 + 0.75 exp(-r^2 / (2 * 0.25^2))))` (4 to 16), r its distance from the image's center in image heights:
    the middle third decides, the edges count a quarter. The window's percentiles are properties (high - low at least
    0.02).
  - The key (`AutoExposureKey`, 0.12): `k = clamp(key * (a - log2(L_ref)), -2, 0)` stops (`c_ExposureKeyMinStops`,
    `c_ExposureKeyMaxStops`), `L_ref = Luminance(sun) * 0.18 / pi` the luminance of a gray card facing the frame's
    directional light as `Forward.frag` lights it (the atmosphere's transmittance and the editor's preview sun
    included); none without a directional light. A sunlit exterior meters near the card (k near 0); an interior five
    stops below it shows 0.6 stops darker; a night lit by the moon is not darkened by it (`Exposure` does that). It is
    scene-relative, so it works in dim units and in real ones; interiors darken only as far as their light is darker
    (sky light reaches into closed rooms until it is occluded).
  - The key never brightens. The card measures the directional light alone, so a scene metering above it is lit by more
    than the sun: an overcast sky (a 1,500 lux sun under 7,700 lux of sky meters 2.6 stops above its card), the sky and
    the lamps of a dusk whose sun fades out (the card falls toward nothing while the scene keeps its light), a night's
    own lights. Brightening those would show an overcast day lighter than a sunny one and dusk lighter than the
    afternoon, and jump when the light reached 0 (no card, no key); with the range ending at 0 the key stays 0 through
    all of it. A scene that is bright in the sun (snow) takes a positive `Exposure`, as a photographer compensates.
  - The exposure buffer holds the metered log2 luminance, the multiplier and the key's stops (`c_ExposureKeyStops`); the
    readback copies all three: `SceneRendererStats::ExposureLog2Luminance`, `ExposureKeyStops` (frames late, unset with
    manual exposure, and unset after a reset or a stretch of manual exposure until a readback of the new stretch
    arrives: `StartPreExposureEpoch`) and `ExposureKeyReferenceLog2` (the frame's card), reported by
    `renderStats.exposure` (`ev100`, `keyStops`, `cardEv100`).
  - `AddNeutralPostProcess` meters as 0.6.0 did (`Average`, key 0, one speed both ways), so tests that turn automatic
    exposure on keep their meaning.
  - Measured on the look-dev shots (run `camera-and-tone/7-final`, 3840x2160 TAA, before the key stopped brightening):
    `lookdev.room` meters at EV100 14.040 against its card's 15.191 and shows a key of -0.1381, the formula's
    `0.12 * (14.040 - 15.191)` to the fourth digit; `lookdev.overview` meters at 15.588 (+0.048 then, 0 now). The room's
    and the exterior's displayed means (display-linear luminance over every fourth pixel) are 0.149 and 0.164; 0.6.0's
    by the same measure 0.110 and 0.096. In 0.6.0's sky light the room meters only 1.15 stops below the card: the key
    darkens it by 0.14 stops, as far as its light is darker.
- **Bloom** (`RenderBloomDownsamples`, `RenderBloomUpsamples`, `DispatchBloom`, `Bloom.comp`): the half-resolution chain
  is allocated with every level down to 4 pixels, at most `RenderData::c_MaxBloomLevels` (8), so a change of
  `BloomRadius` never reallocates. A frame uses `span = log2(BloomRadius * height)` levels
  (`SceneRenderer::GetBloomSpan`: within [1, the levels allocated], snapped to a whole number within 1e-4): `ceil(span)`
  levels, the deepest added with the weight of its share (`BloomParameters::UpsampleWeight`), and the tone mapping
  normalizes the sum by `1 / span`. The deepest level's texel spans `BloomRadius * height` pixels, so the halo covers
  the same share of the image at every resolution. The default, 64 / 1080, gives 1080 rows 0.6.0's six levels bit for
  bit and 2160 rows seven (one more, finer octave: a seventh of the energy). Small views get a small halo: tests of 64
  pixels that check a glow a few pixels out set `BloomRadius` 0.25 (0.6.0's four levels there).
  `SceneRendererStats::BloomLevels` reports the levels used.
- **Vignette:** a lens's natural fall-off on scene-linear light after the bloom and before the grading and the curve:
  `color *= mix(1, cos^4(theta), Vignette)`, `tan(theta) = |ndc * VignetteTangents|`, the tangents of the camera's half
  field of view per axis (`SceneRenderer::GetVignetteTangents`: `1 / P[0][0]`, `1 / P[1][1]` of its unjittered
  projection; orthographic views as a 60 degree view of their aspect). 1 is a lens's full fall-off; the default 0.12
  darkens a 60 degree 16:9 view's corners by 9.9%, the side edges' centers much less. Stored values keep their number under
  this model (a stored 0.2 darkens those corners 16.5%, where 0.6.0's ring after the curve darkened them 20%). Thumbnails
  changed with both (`ThumbnailCache::c_Version` 7).
- **Motion blur** (`RenderMotionBlur`, `PostProcess/MotionBlurTiles.comp`, `MotionBlurNeighbors.comp`, `MotionBlur.comp`,
  `Include/MotionBlur.slang`; stage `GPU.MotionBlur` between `GPU.TAA` and `GPU.Post`):
  - When: `SceneRenderOptions::MotionBlur` (on; the editor turns it on only in the live views' scene camera while the
    game plays, never in its editor camera or captures; thumbnails turn it off), not `HDROutput`, the Post Process's
    `MotionBlur` (off by default) with a shutter above 0, after the quality's overrides (`ApplyQualityOverrides`: the
    `MotionBlurQuality` row Off or the players' `MotionBlur` row Off turn it off). Frames that want it ask for motion
    vectors, so the motion history goes on; the passes run when the frame has a motion history and no camera cut (a
    cut's motion spans the cut). Frames that do not blur show the image as without it.
  - The blur of a pixel (`GetBlurVelocity`, the same in the three passes): its motion (the camera's where nothing was
    drawn) in pixels times `MotionBlurShutterAngle / 360`, clamped to `MotionBlurMaxLength` of the height (direction
    kept), dropped below `height / 1080` pixels and faded in up to twice that: a sample-and-hold display already smears
    eye-tracked motion, so a blur of a pixel or two would only soften texture in slow pans.
  - Passes: the tile maxima (tiles of `max(8, ceil(MaxLength / 2))` pixels; RGBA16F targets made for 8-pixel tiles, so
    the length never reallocates: xy the tile's largest blur, z the diagonal of the box holding all of its blurs), which
    also writes every pixel's blur radius and view distance as two half floats (`m_MotionBlurPixels`, R32_UINT: the
    gather's samples read one texel instead of velocity and depth and their math), each tile's 3x3 neighborhood's
    maximum (diagonal neighbors only when their blur runs toward the center tile; z bounds how far any blur of the
    neighborhood lies from it), and the gather (8, 12 or 16 samples, the quality's `MotionBlurQuality`): where the
    neighborhood's blur is under half a pixel the pixel keeps its color exactly; otherwise samples stratified over the
    neighborhood's span with one static per-pixel offset (`PixelRandom(pixel, 6)`: no ghost copies, nothing temporal),
    weighed by depth so a moving foreground spreads over the background, a farther sample counts where the center's own
    blur reaches it, one surface blurs together, and a still foreground over a moving background stays sharp. A
    neighborhood whose blurs all lie within `GetUniformTolerance` (half a pixel, or 5% of the longest) of its largest moves
    as one surface (a turning camera moves near and far points alike): its samples read only colors and take the weights
    of one surface, which the depth-aware path gives them too. The output
    (`m_MotionBlurTexture`, RGBA16F, 66 MB at 3840x2160, with the pixel target 100 MB in all, made by the first frame
    that blurs, released with the targets)
    holds 1 in alpha where it blurred and becomes the post source of the exposure, the bloom and the tone mapping
    (`PostSource` sets per source: HDR, the TAA's history, the motion blur), whose TAA sharpening is masked off there
    (`TonemapConstants::ColorFlags`' `RenderData::c_TonemapBlurMask`, `ST_BLUR_MASK` in `Tonemap.frag`): sharpening a
    blur would cut its streaks into steps.
  - The gather's static offsets quantize an edge crossing the span to steps of 1/N of its contrast: fine streak noise
    where things move, nothing that averages away. `PostProcessMath::GetMotionBlurProfile` is its CPU model (the profile
    and spread of an ideal edge), which the GPU tests and the look-dev criteria compare with.
  - Limits: blended transparent surfaces write no velocity and blur with what lies behind them; overlays, text and the
    game UI are drawn after the post and never blur. Stats: `MotionBlurred`, `MotionBlurSamples`, `MotionBlurTileSize`
    (`renderStats.motionBlur`).
  - Judging it: the look-dev harness's live shots `tp.live.slow`, `.turn` and `.fast` turn the Third-Person camera at 6,
    30 and 120 degrees per second (Look values 0.0375, 0.1875 and 0.75 of its 160 degrees per second), each without
    blur and with shutters of 180 (`.mb180`) and 90 degrees (`.mb90`) under TAA, the gameplay turn also under FXAA and
    without anti-aliasing (`tp.live.turn.fxaa`, `.off`, each with `.mb180`), and the slow and fast ones without
    anti-aliasing (`tp.live.slow.off`, `tp.live.fast.off`, each with `.mb180`); capture them with `--live-only --sizes
    3840x2160 --shots "tp.live.*"`. They adapt the exposure at once (both speeds 0: adaptation follows the wall clock,
    which differs between runs). Only shots without anti-aliasing compare pixel for pixel across runs: TAA's jitter
    follows the frames the editor drew between steps. The slow and fast shots capture from step 120, the gameplay turn
    from step 30 (15 degrees into the turn: the robot, the signpost and the right fence in view). The camera orbits the
    player, so image motion depends on depth: what lies near the pivot (the robot, the signpost, the near fence) moves
    about 5 pixels a frame in the gameplay turn, under the threshold, and stays exact, while the far course moves 16. In
    the slow pan no pixel of the center crop differs from its blur-off twin by more than a code (0.26% differ: near
    ground, whose parallax moves it past the threshold), and 6 pixels of the rest of the frame by more than 3. Measured
    against `GetMotionBlurProfile` fed each edge's motion between consecutive blur-off frames (rows aligned on the edge,
    in linear light): an edge of the far course in the gameplay turn (8 pixels of blur) has a 10-90% width of 7.0 pixels
    against the model's 7.1, a fence post in the fast turn (17.5 pixels) 12.9 against 12.1, both profiles monotonic, the
    post's streak noise (0.044 RMS of its rows about their mean, beyond its own texture's) within 1.5 times the model's
    largest spread (0.034), as the GPU test judges it; the robot keeps 1.00 (gameplay turn) and 0.99 (fast turn) of its
    texture detail. A near object over a slower background (the signpost over the grass in the fast turn) blurs about
    half as wide as one surface would: the depth weights leave the slower background mostly unsmeared. The template and
    the samples keep `MotionBlur` off until the owner's before/after sheet of these shots clears it (the owner rejects
    smear: when in doubt, off).
  - Perf (provisional, measured by the reference machine's campaign): `PerfGPU.Renderer.MotionBlur4K` (`GPU.MotionBlur`
    at High, 3840x2160, the camera turning 16 pixels a frame: about 0.18 ms on an RTX 5090, 0.24 ms where every
    neighborhood takes the depth-aware path) and `MotionBlur4KStill` (still: about 0.11 ms), beside `Post4K` (`GPU.Post`
    with every post effect at its default and a grading).
- **Depth of field** (`RenderDepthOfField`, `PostProcess/DepthOfField*.comp`, `Include/DepthOfField.slang`; stage
  `GPU.DepthOfField`, registered after `GPU.MotionBlur` and timed before it, between `GPU.TAA` and `GPU.MotionBlur`):
  - The lens lives on `CameraComponent` (`DepthOfField`, off; `FocusDistance` 10 m; `FocusEntity`, whose distance along
    the camera's view, at least the near plane, replaces it; `Aperture`, the f-number, 2.8; `SensorHeight` 24 mm), with
    the focal length from the field of view (`0.5 * SensorHeight / tan(fov / 2)`). It stays out of `SceneCamera`, whose
    value is the cascades' cache key: programs pass `SceneRenderOptions::Lens` (`CameraLens::FromEntity`, none for
    orthographic cameras or without `DepthOfField`): `GameRenderer` for the primary camera, `ViewportRenderer` for views
    through the scene's camera (captures included: a lens is not a moment, unlike the motion blur); the editor camera
    never has one. The players' row `DepthOfField` (Scene, Off) turns it off; so do orthographic views and `HDROutput`.
  - The circle of confusion (`CameraLens::GetCircleOfConfusion`): `f^2 / (N (zf - f)) * (z - zf) / z` on the sensor (the
    focus held at least 1.1 focal lengths away), in pixels `/ SensorHeight * height`, negative in front of the focus; the
    passes work with radii, clamped to `c_DepthOfFieldMaxDiameter` (2%) of the height across.
  - Passes: a half-resolution image (`m_DepthOfFieldHalf`: 2x2 means, and the signed radius of the nearest pixel when one
    is in the near field, else of the farthest), the near field's tile maxima (tiles of `max(8, ceil(max radius))`
    half-resolution pixels) and their 3x3 neighborhoods', the gather (48 samples on a golden-angle disk turned by a
    static per-pixel angle, `PixelRandom(texel, 7)`) and the full-resolution composite (`m_DepthOfFieldTexture`, alpha 1
    where it changed the image, the post source of what follows; the motion blur keeps that mark where it copies the
    color, `MotionBlurParameters::SourceMask`, and the tone mapping does not sharpen there).
  - The gather's two fields: a texel's own (a blurred texel takes the samples within its circle whose own circle covers
    it, so a sharp foreground never bleeds into a blurred background; a near texel keeps what lies behind it, which
    shows where the near field's coverage is partial) and the near field, premultiplied by its coverage (the samples of
    the near field, at least as near as the texel, whose circle covers it, each weighed by the share of its light that
    falls there: the disk's area over its circle's, at most 16), so a blurred foreground spreads half over the edge of
    what lies behind it and fully over its own inside. The composite keeps a pixel whose circle is under a pixel across
    exactly, fades its own field in over the next pixel of diameter and puts the near field over everything. No median
    filters the fields: the static rotation of 48 samples and the bilinear upsampling leave no isolated outliers.
  - Under TAA the color is the resolved image, without jitter, while the depth is the frame's, jittered by up to half a
    pixel: a pixel at an in-focus silhouette over a far background would find the subject in some frames' depth and the
    background in others, and switch between the resolved edge and the blurred background every frame. So the composite
    fades the blur in with the distance (the larger of x and y) from the nearest in-focus depth within two pixels
    (`c_FocusReach`, read through a group-shared tile): none within one pixel (an edge pixel finds the subject in its
    neighborhood in every jitter phase), half at two, all from three. What still follows the jitter is a pixel two or
    three away switching between two images of the background, half as far. Prepare's half-resolution classification
    reads the same depth: a block at the silhouette changes between in focus and blurred with the jitter, which moves a
    sample's weight in its neighbors' gathers (one of 48, a few codes at most). A black card in focus over a white wall
    at f/1, 3 degrees off the pixel grid: 37 codes between consecutive frames, as without the lens (TAA's own edge
    motion), where the composite before took 187.
  - Off costs nothing: no lens, no pass and no target. On, the targets are the full-resolution output (66 MB at
    3840x2160), three half-resolution ones (17 MB each) and two tile targets, made by the first frame with a lens and
    released with the render targets. Stats: `DepthOfField`, `DepthOfFieldLens`, `DepthOfFieldInfinityCoC`
    (`renderStats.depthOfField`).
  - Tests: `GPU.SceneRenderer.DepthOfField` (the focus plane exact, an edge's blur a disk of its circle's diameter, a
    near card's blur over the wall in focus, an in-focus silhouette under TAA no less steady than without the lens, both
    paths, off, the sharpening mask), `Renderer.CameraLens`; perf
    (provisional) `PerfGPU.Renderer.DepthOfField4K`, the worst case: every pixel far behind the focus at the largest
    circle (about 0.20 ms on an RTX 5090). The look-dev shot `tp.dof` focuses the Third-Person camera on the robot at f/2.
- **Film grain and chromatic aberration** (`PostProcessComponent::FilmGrain`, `ChromaticAberration`, 0 to 1, off by
  default; the aberration in `Tonemap.frag`, the grain in `Include/Grain.slang`; `TonemapConstants` 144-159):
  - The aberration is read first: red at `0.5 + (uv - 0.5) * (1 + k)`, blue at `(1 - k)`, green unmoved, bilinear, with
    `k = ChromaticAberration * c_ChromaticAberrationScale` (`0.5 / 1920`), so 1 draws red and blue half a pixel apart from
    green at a 3840x2160 image's corners and nothing at its center (the same share of the image at every resolution).
  - The grain comes after the curve and the saturation, in the encoded domain, in the pass that writes the display
    image, before its dither (`AddFilmGrain`): the tone mapping, or FXAA or the morphological blend when one follows it
    (`FXAAParameters`, `MorphologicalParameters`: `FilmGrain`, `GrainFrame`; the tone mapping's `FilmGrain` is 0 then).
    Added before them, their edge thresholds (FXAA's 0.0312, the morphological 0.05) would take the grain's differences
    between neighbors for edges and blend most of the image: at 1 it kept 0.82 of its spread under FXAA and 0.84 under
    the morphological anti-aliasing, and neighbors correlated by 0.09 and 0.11. `encoded += FilmGrain *
    c_FilmGrainAmplitude (0.04) * sqrt(4 Y (1 - Y)) * g`, `Y` the encoded luminance (film's grain shows most in the
    mid-tones), `g` near-Gaussian (four `PixelRandom` streams from 8, salted with `TonemapConstants::GrainFrame`, the
    renderer's render count: new every frame), the same on every channel. It is zero-mean: 1 spreads a mid-gray by about
    10 codes and moves its mean by under 0.1 code, under every anti-aliasing method. Renderers of single images set
    `SceneRenderOptions::GrainSeed` (the capture renderer and thumbnails: 0), so a picture taken again is the same; live
    views and games leave it unset.
  - Tests: `GPU.SceneRenderer.GrainAndAberration` (the grain's spread and independence of neighbors the same under FXAA
    and the morphological anti-aliasing as without, the players' rows of both).
- **Color lookup** (`PostProcessComponent::ColorLookup`, a `ColorLookup` asset, and `ColorLookupIntensity`, 0 to 1,
  default 1; `Renderer/ColorLookup.h`): a grade made in another tool, after the curve and the saturation, in the encoded
  domain, before the grain and the dither: `encoded = mix(encoded, lookup(encoded * (N - 1) / N + 0.5 / N), intensity)`,
  trilinear (the linear clamping sampler), N its points each way.
  - The asset (`AssetType::ColorLookup`, appended) is a lattice over [0, 1] on every axis, red fastest; its cooked form is
    `STLU` version 1 (a 16-byte header: magic, version, size, zero; then size^3 RGBA16F points), validated whole by
    `ColorLookup::Deserialize` (sizes 2 to 65, exact length, finite points). On the GPU it is a 3D RGBA16F texture uploaded
    in one step of the upload queue (`GPUTextureRegion::Depth`: the slices of a 3D level; 65^3 is 2.2 MB, under
    `c_AssetUploadStepBytes`), its memory moving from the CPU pool to the GPU textures'. `ColorLookup::Sample` is the
    trilinear lookup the shader does and the importer resamples with.
  - Import (`Asset/ColorLookupImporter`, AssetPipeline layer, version 1): `.cube` files (`ParseCubeFile`: `TITLE`,
    `LUT_3D_SIZE`, `DOMAIN_MIN`/`DOMAIN_MAX` or `LUT_3D_INPUT_RANGE`, `#` comments, CRLF and a byte order mark; numbers
    read without the C locale; `LUT_1D_SIZE`, a missing or repeated size, bad numbers, keywords among the values, too few
    or too many values and an empty domain fail with the line, quoting the file through `MakeValidUTF8`; unknown keywords
    are ignored with a warning; cancellation checked every 4096 lines and per resampled slice). Setting `Size`: "17",
    "33" (default) or "65", or "File" for the file's own; `ResampleCubeTable` maps each point's input into the file's
    domain (clamping outside it), so the cooked lattice always spans [0, 1] and holds no domain; a table of its own size
    over [0, 1] is copied, and sizes of (n - 1) k + 1 refine one of n points exactly.
  - Rendering: `RenderFrame` resolves it through the frame's `AssetResolveCache` (`ResolveColorLookup`, high priority,
    before the frame's pending assets are counted) only when its intensity is above 0; while it loads nothing applies. The
    tone mapping's pipeline has a second layout (`m_ColorLookupLayout`, set 1: the texture and the sampler), whose set is
    the lookup's (`GetColorLookupSet`, made when the lookup's texture changes and kept while frames use it) or a 1x1x1
    dummy (written once), so the five tone-mapping sets of the post sources stay as they are. `TonemapConstants`'
    `ColorLookupIntensity` (offset 156) is 0 without a lookup: the uniform branch skips the fetch. Stats: `ColorLookup`
    (`renderStats.colorLookup`).
  - Tests: `Renderer.ColorLookup` (the cooked form, its corruption, the lookup), `Asset.ColorLookupImporter`,
    `GPU.SceneRenderer.ColorLookup` (a 9^3 grade within one code of the CPU's lookup at intensities 1 and 0.5, the identity
    within one code of none, nothing while it is not loaded). The feature project's `Lighting/Feature/Warm.cube` (17^3,
    written by its `GenerateAssets.py`) is on the active Post Process at 0.5.
- **Lens flares** (`PostProcessComponent::LensFlare`, 0 to 1, off by default; `RenderLensFlare`, `PostProcess/LensFlare.comp`,
  `RenderData::LensFlareParameters`; in `GPU.Post`):
  - One compute pass at a quarter of the resolution (`m_LensFlareTexture`, RGBA16F, made by the first frame that flares
    and released with the render targets) reads the bloom chain's level 1 (exposed) between the chain's downsamples and
    upsamples (`RenderBloomDownsamples`, `RenderBloomUpsamples`): the upsamples add the deeper levels' glow, whose tent
    filters leave diamond-shaped contours the flare's threshold would cut out. It reads through a cubic B-spline (four
    bilinear taps), for soft, round ghosts. With bloom off the chain writes only levels 0 and 1 for it (the tone mapping
    adds no bloom, and `SceneRendererStats::BloomLevels` stays 0); the flare runs only when the frame wrote level 1.
  - Ghosts: four images of the bright part at `0.5 + (0.5 - uv) k`, k in {-1.6, -0.7, 0.45, 1.2} (gathered from
    `0.5 + (0.5 - uv) / k`, nothing from outside the image), each with a fixed tint, fading toward the corners. The
    bright part is the exposed light above 4, its excess compressed toward 16 (`excess / (1 + excess / 16)`): the sun's
    thousands leave ghosts as faint as a lamp's. A halo gathers from the point 0.45 image heights toward the center,
    weighted by that point's nearness to the center.
  - Starburst: `RenderFrame` projects the directional light's disk (`-DirectionalLightDirection`, the unjittered camera;
    only in front of a perspective camera); the flare pass counts the sky (reversed-Z 0) with 16 depth taps on two rings
    around it (`c_LensFlareSunTapRadius`, 0.01 image heights) and writes that share into its target's alpha (every
    texel alike). The tone mapping draws the six rays at full resolution (near the disk they are thinner than the flare's
    texels, which would alias them away): `|cos 3 phi|^40`, fading over 0.08 heights, of `c_LensFlareRayGain` (16) times a
    white card's luminance in the light (`2^keyReferenceLog2 / 0.18`, the exposure applied), scaled by the share.
  - The tone mapping adds the flare after the bloom, tent-filtered up (four bilinear taps half a texel apart), at
    `LensFlare * c_LensFlareScale` (0.02; `TonemapConstants`' last block at 160: `LensFlare`, `Starburst`, `Sun`, 176
    bytes): it reads it through its second set beside the color lookup (`GetTonemapInputSet`, slots t3, t4 and s2, a 1x1
    dummy without a flare).
  - Stats: `LensFlare`, `LensFlareSun` (`renderStats.lensFlare`). Tests: `GPU.SceneRenderer.LensFlare` (off changes
    nothing and makes no target; ghosts land where the mirror puts them, faint, and a source at the mirrored place flares as
    the mirror image within 2 codes; the starburst along a ray and not between rays, and none behind a wall). The feature
    scene's Environment has 0.5.
- **Morphological anti-aliasing** (`AntiAliasingMode::Morphological`, appended: file and script name "Morphological"; the
  plan's "SMAA", named for what it is: designed here, it shares no pattern, corner or search table with the published
  SMAA). Three fullscreen passes in `GPU.Post` after the tone mapping, which writes the 10-bit intermediate as for FXAA:
  - Edges (`MorphologicalEdges.frag`, RG8 `m_MorphologicalEdges`: each pixel's left and top edge): a display-encoded
    luma difference of `c_MorphologicalThreshold` (0.05) or more, kept where it is at least half the largest of the
    pixel's other neighbors' (local contrast adaptation), or-ed with depth jumps (more than
    `c_MorphologicalDepthThreshold` of the depth and twice the neighboring steps: the depth is linear in screen space on
    planes, so slopes are no edges).
  - Blend weights (`MorphologicalWeights.frag`, RGBA8 `m_MorphologicalWeights`, rg for the top edge, ba for the left): the
    edge's run is searched both ways (at most 32 pixels each), the crossing edges at its ends say how the staircase turns
    (across the edge, on the pixel's side, both, none), and the area table gives the shares: the reconstructed line runs
    from each end's half step (+0.5, -0.5, or 0 when both or none) to the run's middle (Z and L shapes), and a run between
    two steps the same way (a U: a dot or a dash of texture) blends nothing, which keeps fine texture (blending them, the
    tiled floor below kept 0.81 of its detail). The table (`Renderer/MorphologicalAreaTable.inl`, 132 x 132 RG8, uploaded
    by the first frame that uses it) is written only by `Tools/GenerateAreaTable.py`, which integrates the line exactly.
  - Blend (`MorphologicalBlend.frag`, into the output with the dither): each pixel mixes in linear light with the
    neighbors across its edges by those shares (scaled to one where they sum above it); a pixel without weights keeps the
    intermediate's value exactly, as FXAA leaves flat areas.
  - The reconstruction crosses each run at its middle, where the true line crosses within half a pixel of it: the error
    grows with the slope (a 1:7 edge's pixels within 0.08 of their coverage on average, 1:3 within 0.15, without
    anti-aliasing 0.25 and 0.28). Targets: 50 MB at 3840x2160, made by the first frame that uses it; other methods make
    none. Stats: `MorphologicalAntiAliasing`. Tests: `GPU.SceneRenderer.Morphological`; perf (provisional)
    `PerfGPU.Renderer.Morphological4K` (`GPU.Post` with it: about 0.31 ms, Post4K's TAA frame 0.24 ms). On
    PhysicsPlayground's tiled floor at 3840x2160 (look-dev `--aa morph`; clarity's detail measure, region 1750,1150
    360x360) it keeps 0.88 of the texture detail of the image without anti-aliasing (FXAA 0.86, TAA Sharp 0.93):
    short of the spec's 0.95, as every spatial method that smooths the steps of a texture's fine pattern is.
- **The players' rows** (`RendererQualitySettings::AntiAliasing`, `MotionBlur`, `DepthOfField`, `FilmGrain` and
  `ChromaticAberration`, the same under every preset): Scene, or Off, FXAA, TAA or Morphological for the method; Scene or
  Off for the others (players may turn off, never on, what a scene uses). `ApplyQualityOverrides` applies all but the depth
  of field to the copy of the Post Process every pass reads, once per frame, on both paths (screen-space reflections
  follow the effective method); `RenderFrame` reads the depth of field's beside the lens.
- **FXAA's subpixel blend** is 0.25 (`FXAA.frag`'s `c_Subpixel`; 0.75 until 0.7.0, which cost 19-22% of the texture
  detail of an image without anti-aliasing; on PhysicsPlayground's tiled floor at 3840x2160, 0.375 keeps 0.85 of it and 0.25
  0.87, the rest being the edges FXAA is there to smooth). Lower values would leave single-pixel aliasing alone.


### Fog and atmosphere

- The first active `HeightFogComponent` fogs the scene (`SceneRenderer::FindHeightFog`;
  `SceneRendererStats::HeightFog`). Its extinction is `Density` at `BaseHeight` and
  `Density * exp(-HeightFalloff * h)` at `h` meters above it (rising below it); `Include/Fog.slang` integrates it
  analytically along each view ray from `StartDistance` on, per pixel, in `Scene/Forward.frag` (opaque and transparent
  surfaces alike, before `SanitizeHDR`) and `Scene/Skybox.frag` (the sky, at an infinite distance: rays that stay level
  or fall never leave the fog and get `MaxOpacity`). No pass, no target: without the component a uniform branch skips
  it, and a disabled one or one of density 0 renders bit-identically to none (`GPU.SceneRenderer.Fog`). Perspective rays
  start at the camera, orthographic ones on its plane; the camera's height above the base is subtracted in double on the
  CPU (`FrameConstants::FogDensity`), and the integral is written so no term overflows (the density at the ray's lowest
  point times the mean of an exponential that stays in (0, 1]).
- The fog scatters `Color` (an albedo) of the light that reaches it: the sky's with `ColorFromSky` (the procedural sky's
  `HorizonColor`, so fog that hides the distance meets the sky at the horizon without a seam; an environment map's
  irradiance from above, taken for every direction; the ambient color without an environment), else `Color` is its own
  radiance; and the directional light's through a Henyey-Greenstein phase function whose asymmetry is `SunScattering`
  times 0.9 (`HeightFogComponent::c_MaxSunAsymmetry`), so looking toward the sun shows a glow. It is not a volume: no
  shadows or light shafts in it, and local lights do not light it. The clear color of a scene without a sky background
  is not fogged, nor are world-space text and canvases, which the overlay pass draws after tone mapping. Under the
  atmosphere `ColorFromSky` takes its sky at the horizon toward each ray's azimuth, read from its sky-view table
  (`FogLight.w` 2), so the fog is brighter toward the sun as the sky is.
- The atmosphere (`SkyLightSource::Atmosphere`, `SceneRendererAtmosphere.cpp`): Earth's, a planet whose ground is the
  world's y = 0 plane, its constants in `Renderer/Atmosphere.h`, mirrored by `Include/Atmosphere.slang` (kilometers;
  Rayleigh, Mie and ozone coefficients; `AtmosphereDensity` scales the air and the aerosols, `AtmosphereHaze` the aerosols
  again, `GroundAlbedo` the ground's reflection into the sky). The directional light is the sun above the atmosphere:
  its color times intensity is the illuminance there; without one, a sun of 1 lux at `GetDefaultSunDirection`.
  - Tables (RGBA16F, `IBL/Atmosphere*.comp` in `GPU.Setup`): transmittance (256x64, by height and direction, 40 midpoint
    steps to the top) and multiple scattering (32x32, by height and the sun's height: the second scattering order with an
    even phase over 64 directions, the ground's reflection included, summed with all higher orders as a geometric
    series), computed when the settings or the light's color change, never with its intensity
    (`AtmosphereTableUpdates`); the sky-view table (192x108, around the vertical and by elevation, rows crowding toward
    the horizon; per lux of sun), when the sun's direction or the camera's 250 m height band (`c_AtmosphereHeightBand`,
    viewed from the band's middle) changes (`AtmosphereSkyViewUpdates`). Scene shaders sample it at SRV 27 (a black
    texture without the atmosphere).
  - **The storage scale** (`Atmosphere::c_StorageScale`, `ST_ATMOSPHERE_STORAGE_SCALE`, 16384 = 2^14): the tables of light
    per lux (multiple scattering, sky view, aerial perspective's in-scattering, and the environment cube made from the
    sky view) store it times the scale, and `EnvironmentParams.x` divides by it, so every reader's product is the same:
    **readers of these tables multiply by `EnvironmentParams.x`**, and only `GetMultipleScattering` (inside the tables'
    passes) divides itself. After sunset the sky per lux falls below the smallest normal half float (2^-14), where the
    fixed step of 2^-24 turned a smooth twilight into bands of 8 to 17 codes; at -10 degrees 99% of the sky view's channels
    above the horizon were subnormal, at a scale of 1024 still 26%, at 16384 none. A power of two is exact in half and full
    floats, so every value that was normal before gives the same picture bit for bit (daytime pictures do not change). The
    tables clamp at 65,000 (4 per lux): the brightest daytime texel, golden hour's aureole under haze 4, stores 15,072
    ("No daytime table reaches the storage clamp"). The transmittance is not light and is not scaled (3% of its texels are
    subnormal, along paths deep in the planet's shadow; the night sky shows no bands without scaling it).
  - Background: `Scene/SkyboxAtmosphere.frag` (`ST_ATMOSPHERE`) draws the sky-view table times `EnvironmentParams.x`
    (the sky's `Intensity` times the sun's illuminance over the storage scale) and the sun's disk analytically: the light's illuminance at the
    ground over the disk's solid angle (about 1.3 billion nits for a real sun, which the pre-exposure keeps in range),
    its edge smoothed over a pixel; `BackgroundBlur` is inactive.
  - Light: the CPU evaluates the transmittance from the ground toward the sun with the same quadrature in double
    (`Atmosphere::ComputeSunTransmittance`, once per change; the disk's share above the horizon fades it out at sunset)
    and multiplies it into `FrameConstants::DirectionalLightColor`, so the lighting, its shadows, the fog's sun glow and
    the sky agree without a readback (`SceneRendererStats::SunTransmittance`; `GPU.Atmosphere` checks the table against
    `ComputeTransmittance` within 1%).
  - Environment: the cube's level 0 is the sky-view table without the disk (`IBL/AtmosphereCube.comp`), then
    `FilterEnvironment`, per lux of sun (`EnvironmentParams.x` scales it, so the light's intensity changes nothing
    here). The first one is computed at once, and so is the next one after a sun was turned on or off
    (`AtmosphereState::HadSun`: the sky's light changes whole; the maps in hand become the spare, so nothing is allocated)
    and after the sky came back to the atmosphere from another source, which released the atmosphere's state. It is
    double-buffered: once the sun moved more than
    `c_AtmosphereRefreshAngle` (0.5 degrees) from where the current one was computed, or the settings changed, the other
    set of maps is computed in `c_AtmosphereRefreshSteps` (14) steps, the six faces, the cube's levels, the irradiance and
    the six prefiltered levels, one per frame with `SpreadLightingUpdates` (all at once without it: captures and
    thumbnails), and takes over when complete (`EnvironmentRefreshSteps`, `EnvironmentRefreshPending`,
    `EnvironmentUpdates`); a change meanwhile waits for the next refresh, which follows at once, so settings that change
    every frame still update the environment every 14 frames. An intensity change recomputes nothing, also from and to 0.
    The scene's binding sets follow each of the three maps (cube, irradiance, prefiltered). Memory: the tables about
    0.3 MiB, each set of maps about 21 MiB (33 MiB with a 512 prefiltered sky), so a renderer with the atmosphere holds
    two (42 MiB, 66 MiB at High and Ultra); nothing exists without the atmosphere. `GPU.Atmosphere` switches the sky's
    source and the sun back and forth and compares the reflections with a fresh renderer's.
  - **Aerial perspective** (`SkyLightComponent::AerialPerspective`, on by default, and `AerialPerspectiveScale`, 0 to 64):
    the air between the camera and a surface dims it and adds the light it scatters toward the camera, as the sky-view
    table integrates over the whole sky. Each frame with it (the atmosphere, a scale above 0, a perspective camera:
    `SetAerialPerspective`, `SceneRendererStats::AerialPerspective`) `IBL/AtmosphereAerial.comp` fills a volume of 32 x 32
    columns across the screen and 32 depth slices (`RenderData::c_AerialSize`, `c_AerialSlices`; RGBA16F 32 x 32 x 64: the
    in-scattered light per lux of sun of the sun's color in slices 0-31, the transmittance in 32-63, 512 KiB, made with the
    atmosphere's resources). The columns are the view rays through the unjittered camera's corners interpolated across the
    screen; slice k's center lies at `D ((k + 0.5) / 32)^2` meters (D the camera's far plane, at most
    `c_AerialMaxDistance`, 32 km), crowding near the camera, and each slice integrates its stretch in two midpoint steps of
    `AccumulateAtmosphereSegment` (`Include/AtmospherePass.slang`), the integrand the sky-view table's loop calls too, with
    distances multiplied by the scale (small worlds show the haze of large ones: the Open World uses 6). `Scene/Forward.frag`
    applies it per pixel (`Include/AerialPerspective.slang`, SRV 29, two trilinear fetches) to opaque, masked, transparent
    and glass surfaces alike, before the height fog (fog lies nearer the camera; under the atmosphere its sky light, the
    sky-view table at the horizon, already holds the air's haze, so the two meet there); the sky is not hazed again, and
    the value debug views skip it. `FogParams.z` holds D and `.w` the scale (0 without: the uniform branch costs nothing
    else, and a black 3D texture is bound): `SetHeightFog` writes only `.x` and `.y`, and `SetAerialPerspective` runs after
    it. The pass is recorded after the light clusters in `GPU.Aerial` (1,024 threads of 64 segments). Probe bakes apply it
    too: it is light the probe sees.

### Reflections

- **Highlights** are the lights' reflections: a light's size (the sun's Angular Diameter, a point or spot light's
  `SourceRadius`) widens only its highlight's lobe, never its diffuse light, shadows, range or culling ("Lighting",
  Highlights of sized sources). How strongly a dielectric reflects head-on (its F0) comes from its IOR, 1.5 staying exactly
  0.04 ("Lighting", F0 from the IOR).
- **Reflection probes** (`ReflectionProbeComponent`, `SceneRendererReflectionProbes.cpp`): a `Capture` (an equirectangular
  HDR texture asset, luminance in nits, as the sky's map is) of the scene seen from the entity's position lights the
  surfaces inside its influence box (`Extents`, half sizes along the entity's axes, times its scale): their specular
  reflections from its prefiltered cube (box-projected with `BoxProjection`: the reflected ray meets the box's faces and
  the lookup goes from the box's center, where the capture was taken, to that point, so walls near the faces reflect
  where they are) and their diffuse light from its irradiance (9 RGB spherical-harmonic coefficients), both times
  `Intensity`. Inside the box the probe fades out over `BlendDistance` before the faces; the sky (or the constant
  ambient) fills in what probes leave. Probes are not captured at run time: their captures are baked in the editor.
- Each frame the renderer gathers the active probes with a capture (a registry view, so worlds' cells' probes count as
  their entities do), tests their boxes' bounding spheres against the view and keeps the strongest
  `SceneRendererSpecification::MaxReflectionProbes` (16 at most, `RenderData::c_MaxReflectionProbes`): the higher
  `Priority`, then the smaller box (the more specific place), then the entity. `Scene/Forward.frag` walks that list
  (`Include/ReflectionProbes.slang`: at most 16 box tests per pixel, opaque and transparent surfaces alike) and blends the
  first two whose boxes hold the pixel: the stronger takes its weight, the weaker its weight of the rest.
- **The probe cache**: a renderer's cube array (RGBA16F, `RendererQualitySettings::ReflectionProbeResolution` texels
  across: 128 at Low and Medium, 256 at High and Ultra; six levels for roughness 0 to 1 as the sky's prefiltered map, a cube
  per slot of `MaxReflectionProbes`: about 1 MiB a slot at 128 and 4 MiB at 256, 17 and 68 MiB at 16 with the scratch cube
  of the whole chain, `RenderData::GetReflectionProbeMipChain`; made with the first probe in view, released with the
  viewport, `SetViewportSize(0, 0)`, or once the scene has no probe, kept across resizes, made again at a new resolution) holds each capture in a slot, given to another capture only when the frame does not use it,
  least recently used first. A capture is requested through the frame's `AssetResolveCache` (High) and held whole in the texture
  streamer (`TextureStreamer::Hold`: nothing draws it, so nothing else raises its levels) until it is converted, then
  released, so it drops to its tail while the slot keeps lighting; a reload of the texture converts it again. A hold
  lasts until the frame after the last one in which a view waited for its capture (`Renderer::GetFrameNumber`), never
  ending with one view: the streamer raises levels between frames, and a renderer drawing several views per frame (a
  probe bake's six) would otherwise end in its last view the holds its first ones placed. A
  conversion (`GPU.Reflections`, between `GPU.AO` and `GPU.Opaque`): `IBL/EquirectToCube.comp` into a scratch cube of
  the row's size with its levels (the capture's level 0 for 256 faces of a 1024x512 capture, level 1 for 128: no re-bake),
  `IBL/Prefilter.comp` into the slot's six levels (`RendererQuality::GetProbePrefilterSamples`: 256 samples, 128 for levels
  1 and 2 at 256, so a conversion at 256 filters 2.1 times the samples of one at 128, not 4), `IBL/ProbeIrradiance.comp`
  (one work group over the cube's 32-texel level: 2 at 128, 3 at 256) into the slot's coefficients in the probe buffer.
  With `SpreadLightingUpdates` (`c_ReflectionProbeConversionsPerFrame`, 2) at most two captures convert per frame and a
  probe waiting for its capture lights nothing meanwhile; without it (captures, thumbnails, the bake) every loaded one
  converts in the frame. After `SetQuality` changed the resolution (nothing is released then, and the change alone returns
  false), the next gather with a probe in view makes the new size's cubes beside the shown ones (both in memory meanwhile),
  with the same slots: the shown cubes keep shading the probes they hold while those captures convert into the new cubes,
  spread as always (a capture that dropped to its tail streams in whole first), and the new cubes take over in the frame that
  converts the last of them, so the boxes in view never fall to the sky; every probe in view counts as pending until then,
  and the others wait for the takeover. A probe out of view at the change converts when it comes into view, as on its first
  appearance. Two conversions take at most 0.46 ms of `GPU.Reflections` at 128 and 0.38 ms at 256
  on the reference machine's temporary memory (`PerfGPU.Renderer.ProbeConversion128MaxStageGPU`, `...256MaxStageGPU`,
  target 2 ms; the stage holds only the conversions, and an unmeasured pass of each first changes neither reading). The
  conversions leave most of the GPU idle, so their time follows each texel's chain of prefilter samples, not their
  total: 1,280 at 128 (256 on each of levels 1 to 5) and 1,024 at 256 (128 on levels 1 and 2). With 256 on every level, 256
  measured 0.50 ms, 10% above 128 for four times the samples. So conversions are spread by count, not split by work.
  `SceneRendererStats::ReflectionProbes` (shaded with), `ReflectionProbeConversions` and `ReflectionProbesPending`
  (kept in view, waiting for their capture to load or convert: captures and the project's picture wait for them; a
  capture that is not on its way, an unknown or failed handle or another type of asset, takes no slot and is not waited for).
- **The bake** (`lighting.bakeProbes`, `Editor/EditorLightingCommands.cpp` and `Editor/ProbeBake.h`): a renderer of its own
  for the bake (`SceneRendererSpecification::ForBake()`: no entity IDs, TAA, texture streaming or `SpreadLightingUpdates`, so
  it waits for every level and draws every shadow view and probe conversion at once) renders each probe's six 90-degree
  views (256 texels, `ProbeBake::GetFaceCamera`) of the edited scene with `SceneRenderOptions::HDROutput` (the frame ends
  with its HDR target: no exposure, bloom, tone mapping or overlays) and `ProbeCapture` (the atmosphere's background
  without the sun's disk: about 1e9 nits for a 100,000 lux sun, clamped to 65,000 at conversion, it lit surfaces again
  from the probe, unshadowed and box-projected to the wrong place, while the directional light already lights them; the
  procedural sky's disk is part of its environment cube, as for every surface's image light, and HDR skies have
  `RemoveSun`; and the lights' diffuse light without their specular, `MaterialParams.w` 1 weighting `LightSurface`'s
  specular by 0: a highlight depends on where it is seen from, and a polished tank's sun streak baked from the probe's
  center showed on wet ground as a bright blurred patch where screen-space reflections missed, about 370 px from the tank's
  reflection at 1920x1080 without box projection and 70 px with it, which `lookdev.patch`'s `patch` crop shows; surfaces
  keep the image light's specular), and a forced power-of-two pre-exposure from the
  scene's brightest directional light (`ProbeBake::ChoosePreExposure`), one probe per frame, again on the next frames
  while what they show loads (by the clock, at most two minutes from the bake's start: `c_MaxBakeWait`; a fresh session's
  imports take that long whatever the frame rate); reads them back (`TextureReadback`, polled), puts them together into a
  1024x512 equirectangular image divided by the pre-exposure (`ProbeBake::AssembleEquirect`) and encodes it
  (`ImageWriter::EncodeHDR`) on jobs, writes it to `.strata/Bake/<bake>/<probe id>.hdr` on an I/O job, and imports the
  files as `Assets/Lighting/<scene>/<probe id>.hdr` through `EditorAssetManager::ImportExternal` (" (n)" when a name is
  taken; names are the entities' IDs since names are unique only among siblings). Once imported, one undo step
  (`EditorActionGroup`): an `AssetCreateAction` per file, the probes' `Capture` in a `SceneEditTransaction`, and an
  `AssetTrashAction` for each earlier capture that a bake made for that probe (its ID's name in that folder) and nothing
  else uses (the open scene counts as it is in memory, `AssetReferences::IgnoreSavedOpenScene`: its saved file naming the
  earlier capture until the next save keeps nothing, also on redo); any other texture a `Capture` named stays untouched.
  The staging folder goes with the command, also on failure, on an I/O job after the job writing it and the import's
  copy reading it (`ProbeBake::RemoveStaging`: a bake cancelled while it writes or copies would otherwise remove the folder
  beside them on the other I/O thread); a bake that ends while its import copies (cancelled by the runner, `CancelAll`)
  cancels the import, so nothing reaches the project (one that ends once the copy is done leaves its captures there,
  unused); a scene change or Play before the import leaves nothing behind,
  after it the imported files go to the trash.
  A probe bakes what is drawn where it stands when the command runs (`Scene::GetWorldTransform`, never the cached
  matrix: a command of the same frame may have moved it or a parent, as a script that moves a probe and bakes it does),
  the probes' current captures included, its own too: every further bake adds a bounce, and bakes repeated in an
  unchanged scene settle.
- **Light surfaces** ("Area lights"): both tracers trace nothing from a pixel whose surface target's metallic factor is
  `c_SurfaceLightMarker` (-1, written by the prepass for `LightSurfaceComponent` meshes) and keep a hit on one with its
  confidence but no light; reflection probe captures draw such a mesh's emission as 0: the area light it shows stands for its
  reflection and its light, counted once.
- **Screen-space reflections** (`PostProcessComponent::ScreenSpaceReflections`, `SceneRendererScreenReflections.cpp`)
  trace in the mode of the `Reflections` quality row (`ReflectionsQuality`, "Quality settings"): none at Low (Off),
  Checkerboard at Medium (Strata 0.6.0's, with TAA only), Spatial at High and SpatialHigh at Ultra (with or without TAA).
  The scene asks for them and the row scales or turns off what it asks, so the setting has no inactive reason for TAA.
  **Checkerboard** fetches the previous frame's resolved image, the TAA's history, and leaves its noise to the TAA. From
  the history's second frame on (`SceneRendererStats::ScreenSpaceReflections`), the prepass's surface variant (`ST_PREPASS_SURFACE`, `Scene/DepthPrepassSurface.frag`,
  pipelines with `PipelineKey::Surface`, after the velocity target) also writes the surface target: RGBA16F at full
  resolution, the normal-mapped view-space normal (octahedral; `GetShadingNormal` of `Include/MaterialTextures.slang`, as
  the forward pass shades it), the roughness and the metallic factor, the maps sampled before any discard; unlit surfaces
  write roughness 1. `Effects/ScreenSpaceReflections.comp` (in `GPU.Reflections`, after the probes' conversions) then
  traces at half resolution, each texel from one pixel of its 2x2 block (another each frame): the view reflected about
  that normal, cut where it leaves the screen, passes the far plane or (toward the camera) nears the near plane, is
  marched in screen space, where UV and depth change linearly along it, in 24 steps closer together near its start
  (offset by interleaved gradient noise that turns each frame, `TemporalParams.z`), then refined by six bisections. It
  hits the first surface it passes behind by less than its step's change of depth plus the larger of 5 cm and 2% of the
  distance (the surface's own depth changes between the step's pixels: without that margin rays miss faces they cross,
  `GPU.SceneRenderer.SSR`'s "whole" case), and
  fetches the history (bilinear) where that surface was, along the velocity at the hit pixel, scaled to the frame's
  pre-exposure: alpha the confidence, `ScreenSpaceReflectionsIntensity` times fades over the last quarter below
  `ScreenSpaceReflectionsMaxRoughness`, hits on surfaces the ray meets from behind (the depth buffer holds front faces)
  and, only for a ray whose end is where it leaves the screen (`ScreenRay::LeavesScreen`, not the far or the near plane),
  a fade over the last tenth of the screen's smaller side the ray has left to its exit (`GetHitConfidence`: what it would
  have met beyond the edge is unknown; a ray going up the screen that hits a wall beside its left edge keeps its whole
  confidence, where Strata 0.7.0 faded every hit within 10% of every side and showed the sky in wedges at the sides of wet
  ground); rgb the reflected luminance, pre-exposed and multiplied by the confidence. Rays that a normal
  map turns into their surface, rays that leave the screen or meet only the sky, and hits whose surface was outside the
  previous frame get none. `Scene/Forward.frag` samples the result bilinearly (scene-set SRV 18, when
  `FrameConstants::ReflectionParams.x` is 1) and mixes it over the probes' and the sky's specular radiance before the
  split-sum BRDF, as `radiance * (1 - a) + rgb`: premultiplied, a texel that found nothing adds no black to the pixels
  beside a reflection (`GPU.SceneRenderer.SSR`'s edge case); without a sky the constant ambient still lights the diffuse
  part. What a ray found is visible light, so the specular occlusion (the screen's ambient occlusion with Lagarde's
  formula and the horizon fade) darkens only the fallback it replaces, `(fallback * occlusion * (1 - a) + rgb *
  materialOcclusion) * reflectance` (`GatherIndirectSpecular`); the material's own occlusion map stays on what the ray
  found (`IndirectInputs::ScreenReflectionOcclusion`, Lagarde's formula on it alone: exactly 1 without a map), since no
  screen-space ray sees crevices below a pixel. Pixels without a screen reflection keep the expression bit for bit
  (`GPU.SceneRenderer.SSR`: "Ambient occlusion leaves a mirror's reflection alone"; Strata 0.7.0 darkened the
  reflections beside objects on wet ground). Transparent surfaces get none (deferred). Memory: the surface target's 8 and the result's 2 bytes per pixel (about 20 MiB at 1920x1080), made by
  the first frame that traces, released with the targets. Pixels that find nothing render bit for bit as without
  reflections (`GPU.SceneRenderer.SSR`: a rough floor and a cube above the view; its other cases are the mirror floor
  against the CPU's prediction on both paths, a moving cube's reflection that keeps up only when fetched along the hit's
  motion, and that Checkerboard traces nothing without TAA). `PerfGPU.Renderer.SSR` and `...GPU` (provisional) measure
  `Render100kCubesTAA`'s scene with them traced from every surface (maximum roughness 1), and report the stage's median.
  **Spatial and SpatialHigh** need no history. From the renderer's second frame of a view on (the first, a camera cut, a
  reset or another render scene set `SceneRendererStats::ScreenSpaceReflectionsPending`, and captures and the project's
  picture render one more frame for it, keeping the history: `c_MaxCaptureReflectionFrames`,
  `ProjectThumbnail::c_MaxReflectionFrames`), the prepass writes the same surface target and
  `Effects/ScreenSpaceReflectionsSpatial.comp` traces every pixel at full resolution: the same reflected ray
  (`Include/ScreenReflections.slang`, shared with Checkerboard's trace), marched against the full-resolution depth over its
  whole length in 32 steps closer together near its start (SpatialHigh 48, `RendererQuality::GetScreenReflectionSteps`),
  its steps offset by ambient occlusion's fixed 4x4 order, never by the frame. (A hierarchical march over a nearest-depth
  pyramid ran out of iterations on rays grazing a floor, whose nearer pixels below the ray fill every coarse cell: at
  3840x2160 a polished floor reflected a wall as broken stripes, which `GPU.SceneRenderer.SSR`'s wall case and the
  look-dev shot `lookdev.mirror` show.) A step is a candidate where its segment crossed a surface: in front of the depth at
  the step's pixel at the previous point and behind it at this one (refined by 6 bisections, SpatialHigh 8), or in front
  of the previous pixel's surface and behind that surface's plane (its geometric normal's) at this point (bisected along
  the plane), which finds the crossing between two samples on one surface (a reflected wall's top edge, a post narrower
  than a step) while a ray running in front of a receding floor crosses nothing. A candidate is a hit only if it is
  valid: on a surface, behind it by no more than the thickness tolerance (the larger of 5 cm and 2% of its distance, plus
  the last interval's change of the ray's distance) and on one continuous surface (the ends' depths as close), or, for a
  plane crossing, at the ray's depth where the depth buffer shows it; where the interval ends on a surface's last pixel
  and the sky, at that surface's edge if the ray had passed its depth. During the bisection a point over the sky counts
  as behind while the low end is on a surface the ray is not passing behind (comparing it with that end's depth lost a
  wall's top edge, whose depth shrinks toward the top seen from below it). A bisection that closed in on an occluder inside
  the segment (a post between two points on the wall behind it) bisects what lies beyond the occluder once more; while the
  low end is behind an occluder, a surface nearer than the ray already was there counts as in front and the low end's own
  depth is not compared (it hides the surface the ray met). A false candidate does not end the march: up to
  `MaxCandidates` of them (Spatial 2, SpatialHigh 3; the push constants' `SpatialReflectionParameters::MaxCandidates`),
  after which the ray finds nothing and the probes or the sky fill in, which bounds the cost in clutter. After its steps
  the march takes one more point, half a pixel before the ray's end: the offset steps stop up to a step short of it, and
  toward the far plane that step spans everything beyond some tens of meters (on `lookdev.sheet` rays toward the far
  yellow wall found nothing for some offsets, and those whose last step passed behind a post showed the sky where 0.7.0
  drew a ghost of the post: `GPU.SceneRenderer.SSR`'s sheet case). Strata 0.7.0 took any point behind a
  surface by less than its step's change of distance plus the tolerance for a hit, so a ray that passed far behind a thin
  post read the post (ghost columns beside its reflection), and the reflected top edge of a wall stepped into the sky
  (`GPU.SceneRenderer.SSR`: thin posts in front of a grazing mirror, the wall's edge within 2 px). A hit on a surface the
  ray meets from behind keeps no confidence in these modes either (`GetHitConfidence`'s facing term), so an object in
  front of a mirror is reflected as a crescent, the side the camera also sees, with the probes or the sky where its back
  belongs. Wave 8 tried keeping validated back-facing hits at half confidence ("option F"): a ray toward an object's back
  passes behind its front by more than the tolerance and validates nothing, so no silhouette filled, and only front-lit
  rims appeared at silhouettes and box edges (`lookdev.sheet.angle` and `lookdev.wet` at 4K High, no AA and FXAA);
  `GPU.SceneRenderer.SSR`'s ball case holds the crescent. Checkerboard's march is
  unchanged (Medium's 0.6.0 costs; TAA averages its noise). What a ray sees is the previous frame's color before its transparent surfaces: in these modes every frame copies
  its HDR image after the sky into the scene-color copy glass reads (half resolution, blurred levels) and, beside it, into
  a full-resolution copy (`Effects/SceneColorCopy.comp` with a destination of the source's size, in `GPU.Transparent`),
  and the next frame fetches where the hit surface was along its motion vector (these modes draw motion vectors), scaled
  to its own pre-exposure: the full-resolution copy up to roughness 0.05, the blurred levels at roughness x (levels - 1)
  from 0.15, blended between. That is last frame's light moved to where it is now, not an accumulation: each frame's
  reflections are complete in themselves, and a still view gives the same image frame after frame once the reflections
  of reflections settled (a bounce a frame). `Effects/ReflectionResolve.comp` then resolves each pixel from its 5x5
  neighborhood as a ratio estimator under the separable kernel (0.5, 1, 1, 1, 0.5): a neighbor's result weighs the
  kernel's weight times the center's GGX lobe toward the neighbor's mirror direction over the density the neighbor's ray
  stands for (its own lobe's peak, 1 / (pi alpha^2)), at most the center's own weight, times a plane weight (the
  neighbor's distance from the center's tangent plane, by the prepass's geometric normals at SRV 26, over the center's
  depth: `exp(-50 d / z)`) and the geometric normals' agreement (`pow(dot, 8)`). Those weights are uniform over a plane
  at any angle, and over five pixels the kernel gives each of the march's four offsets of an axis the same weight, so the
  offsets' pattern cancels exactly (a 3x3 window kept a third of it: the screen door of a rough metal sheet, with depth
  weights that fell off along a grazing sheet). Rough surfaces borrow their neighbors' rays; a mirror's neighbors weigh
  less the more their mirror directions differ (at 3840x2160 still 0.97: about two pixels of softening). The kernel was
  chosen over a 3x3 order of the march with a 3x3 window by noise (`lookdev.sheet`'s crops at 4K, High and Ultra, every
  anti-aliasing mode: 0.31-0.37% and 0.95-1.01% against 0.38-0.43% and 1.15-1.24%), at 0.43 ms on
  `PerfGPU.Renderer.SSRSpatial4KStageGPU`, within its 1.2 ms target (so its separable form was not built). With the
  validated crossings the stage measures 0.59 ms there at Spatial and 0.70 ms at SpatialHigh (`GPU.Opaque` 0.64 ms), and
  on `lookdev.sheet` and `tp.scene` at 4K about 2.1 and 2.3 times the base build's `GPU.Reflections` as a share of
  `GPU.Opaque` (R1's A/B; the plan proposed 1.3 times). It writes the full-resolution target the
  forward pass reads at SRV 18 (the same premultiplied lookup). Memory at 3840x2160: the surface target 63 MiB (as
  Checkerboard's), the trace and the resolve 63 MiB each (RGBA16F), the full-resolution copy 32 MiB (B10G11R11; 63 MiB in
  the RGBA16F fallback), beside the scene-color copy (11 MiB): about 150 MiB more than Checkerboard,
  made by the first frame that asks, released with the targets and when the row's mode changes. `GPU.SceneRenderer.SSR`
  runs the mirror floor's edge, rough-floor, off-screen and moving-cube cases in both modes (Spatial with FXAA), checks
  that Spatial traces without TAA where the CPU predicts, alike on both paths, with the same image in every later frame,
  that a changed mode releases one mode's targets for the other's (Off makes none), that the specular lab's rough sheet
  shows no screen door (`Pattern3` and `Pattern4` at most 0.2%), that its rays reach the far wall, also past a post's image
  (at `lookdev.sheet`'s view and the editor's far plane), and, in a strafe past the sheet and over the wet plane,
  what the reflections add to the flicker meter's `Blocks` and `Mean` ("GPU tests").
  `PerfGPU.Renderer.SSRSpatial4K` (+ `GPU`, `StageGPU`: `GPU.Reflections`, target 1.2 ms; provisional) measures Spatial
  on the 100,000-cube grid at 3840x2160 with FXAA, and `SSRSpatialHigh4K` (target 1.8 ms) SpatialHigh there: clutter is
  where rejected candidates cost.
- Bindings: scene-set SRV 9 is the cube array (a one-slot black cube array, `Renderer::GetBlackCubeArrayTexture`, without
  probes in view; the device's `imageCubeArray` is required, "Building") and SRV 10 the probe buffer
  (`RenderData::ReflectionProbeBuffer`, 3.6 KB made with the renderer: the slots' coefficients, written on the GPU, then
  the frame's list with camera-relative centers, written by the CPU only when it has probes or the previous upload had
  some). A scene without probes in view makes nothing and renders bit-identically to one without the component
  (`GPU.SceneRenderer.ReflectionProbes`). SRV 18 is the screen-space reflections' result (`Renderer::GetBlackTexture` until
  a frame traced them).

### Streaming and uploads

- Everything streams: meshes, materials and textures that are still loading are skipped or drawn with
  fallbacks and counted in `SceneRendererStats::PendingAssets`; never block a frame on an asset. Asset uploads are
  budgeted per frame and go in steps (Docs/Architecture.md, "Streaming and residency") through one queue
  (`Renderer::GetUploadQueue()`, `GPUUploadQueue`: steps sized by `PlanStep` to the bytes and time left in the frame, its
  counters and completion tickets); texture steps and mesh ranges go through the staging buffers of
  `Renderer::GetStagingPool()` (`StagingPool`, all of it within the staging budget; texture levels are copied from them by
  `GraphicsDevice::RecordBufferToTextureCopies`, whose command lists do not keep the textures alive: the queue keeps them
  until its batch completed), reusable once the GPU has run the copies: the queue fences the
  managers' uploads when it submits a batch (`GPUUploadQueue::SubmitBatch`; every command list with copies from staging
  released before must have been executed by then) and `Renderer::BeginFrame` fences what else was released, so staging
  other code releases is reused only with device frames (without them, such staging stays in flight). Code that renders
  into the back buffer calls `Renderer::PrepareBackBuffer()` first (the application and the runtime do): the GPU waits
  for the display's image only from there on, so the frame's uploads never queue behind the display.

### Clear coat and glass

- **Clear coat** (`MaterialProperties::Clearcoat`, `ClearcoatRoughness`, the coat's strength, roughness and normal maps;
  `Include/PBR.slang`'s `EvaluateClearcoat`): a dielectric layer of index 1.5 over the base with its own GGX lobe. Per
  light the coat reflects `D * V * F` with its own normal and roughness and the base keeps `1 - F` (F the coat's Fresnel
  at the half vector times its strength); the image-based light gets a second prefiltered lookup along the coat's
  reflection (the probes' and the sky's, `SampleSpecularLight`, or the constant ambient as a uniform sky), the split-sum
  reflectance from the BRDF table, and the base's image-based light and emission keep `1 - reflectance`. Screen-space
  reflections replace only the base's specular light (the surface target holds the base's normal and roughness). Every
  forward variant shades it behind a branch on `c_MaterialClearcoat`, the same for a whole draw; surfaces without a coat
  compute what they did before up to the shader compiler's rounding (measured on the Mac: images identical or one
  half-float step apart at single values; a TAA history carries such a step on, to at most 2% at a few texels).
- **Glass** (`Transmission` above 0, with `IOR`, `Thickness` in the mesh's units and the volume's attenuation): the
  material's flags add `c_CullMaterialTransmissive` to `c_CullMaterialTransparent`, so both paths leave it to the
  CPU-sorted transparent pass, which draws the transmissive batches first (`m_GlassBatchCount`, back to front) with
  `Pass::Glass`: no blending (HDR alpha 1), depth written (the blended surfaces behind it stay hidden, overlays and the
  TAA see it), entity ids when the renderer has them and the velocity in a frame with motion vectors, as further
  attachments of `m_GlassFramebuffer` and `m_GlassMotionFramebuffer` (`Scene/ForwardGlass*.frag`, the four variants of
  `Forward.frag` with `ST_FORWARD_GLASS` and their four twins that read global illumination's field). It is picked and
  outlined like an opaque surface. Its alpha mode's blending
  does not apply (Mask still cuts).
- **The scene-color copy** (`SceneRendererGlass.cpp`, `Effects/SceneColorCopy.comp`, in `GPU.Transparent`): when the
  frame draws glass, the HDR image after the sky is box-filtered into a texture of half the viewport's size with 6
  levels (B10G11R11, or RGBA16F without `SupportsExtendedStorageFormats`, as half-resolution AO falls back;
  `SceneRendererSpecification::ExtendedStorageFormats` false forces the fallback for tests), made by the first such
  frame and released with the targets (about 2.7 MB at 1920x1080). `SceneRendererStats::SceneColorCopies` is 1 in frames
  that made it. Glass reads it at SRV 19 where the ray refracted by its normal and `IOR` leaves its volume after
  `Thickness` (in the mesh's units along its normal: times `|M^T n|` for the world matrix M and the world normal n, so
  a cube scaled into a thin wall with `Thickness` 1 is as thick as the wall; 0 is a thin wall, read behind the pixel
  itself), projected with the frame's jittered matrices, at the level `roughness * (levels - 1)`; Beer's law absorbs
  `MaterialData::Absorption`
  along the thickness, the base color tints it, and the surface's reflectance (split sum) and coat take their share. The
  transmitted light is not fogged again: the copy holds what lies behind with the fog in front of it.
- **glTF** (`GltfImporter` version 10, so every model imports once more): `KHR_materials_clearcoat` (factors; the coat's
  strength and roughness maps import as `TextureUsage::Data`, its normal map as `NormalMap`), `KHR_materials_transmission`
  (factor, map as `Data`), `KHR_materials_volume` (thickness factor, attenuation color and distance; glTF's infinite
  distance is 0) and `KHR_materials_ior` (1 to 3). What the model cannot hold is reported as not imported: a coat normal
  map's scale other than 1, a thickness texture, an index of refraction outside [1, 3] (glTF's 0 among them).
- **Limits:** the copy holds no transparent surface, so glass behind glass and blended surfaces behind glass are not
  seen through it; glass gets no ambient occlusion (GTAO runs on the prepass's depth, which glass is not in: its depth
  would hide what lies behind from the forward pass and from the copy) and casts no shadow (transparent materials cast
  none); a transmissive material without lighting (`Unlit`) is not glass.
- **Tests:** `GPU.SceneRenderer.Materials` (the coat's second highlight from its own normal map, its energy: every pixel
  at most 96.5% of the uncoated surface plus the coat alone; the background displaced where the CPU predicts the exit
  point's projection, unmoved at IOR 1; glass's depth, ids and velocity equal to an opaque cube's, blended surfaces
  behind it hidden, HDR alpha 1; the variants without entity ids, which games, thumbnails and probe bakes draw with,
  writing the same depth, color and velocity; the copy only for glass and both formats alike), the glass in
  `GPU.SceneRenderer.GPUDriven`'s transparent scene, `GPU.Editor.Viewport`'s click on glass with and without TAA, and
  `PerfGPU.Renderer.Transmission` (provisional: 100,000 cubes through a pane over the whole view).

### Material texture slots

- Material maps hold texture table indices (`Renderer/TextureTable.h`: 0-2 white, black and flat normal); the table's
  entries (`u_TextureTable`, read first by `SampleMaterialTexture` in `Include/Scene.slang`) pack the bindless slot, the
  sampler index and a grayscale bit (`TextureTable::PackEntry`, `RenderData::c_TextureSlotGrayscale`, from
  `TextureSpecification::Grayscale`). Every pass that samples materials binds the table (`t16` of the scene
  layout) after `TextureTable::RecordUploads` ran in its frame. Normal maps are read as X
  and Y with Z reconstructed (`Forward.frag`), so BC5 and RGBA8 normal maps shade alike; a shader that reads a normal map
  must do the same. The flat normal (`Renderer::GetFlatNormalTexture`, what a material without a normal map reads) is
  (0.5, 0.5, 1) exactly, in half floats: in 8 bits 0.5 is 128/255, which tilted every such surface by 0.3 degrees and turned
  a mirror's reflected rays by twice that (Strata 0.7.0; the surface target case of `GPU.SceneRenderer.Materials` checks it).
- A material has ten maps (`MaterialGPU::GetTextureMaps`, `c_TextureMapCount`, the order `MaterialGPU::Build` resolves
  them in): base color, roughness, metallic, normal, occlusion, emission, the clear coat's strength (R), roughness (G) and
  normal, and transmission (R). A list of a material's maps (`Material::GetTextureHandles`, which lists each texture
  once, `RenderSceneGPU`'s reverse index, the material editor's usage warnings in `AssetEdit::FindTextureUsageMismatches`)
  takes a new one in every place.
- Roughness, metallic and occlusion each read one channel of their own map (`MaterialChannel`; defaults G, B and R, glTF's
  packing, so a packed metallic-roughness, ARM or ORM map given to each slot reads right and a grayscale map reads alike in
  any channel). `RenderData::MaterialData::MapChannels` holds the three channels (`c_Material*ChannelShift`).
  `SampleMaterialMaps` (`Include/MaterialTextures.slang`) is the one read of them, for the forward pass and the prepass's
  surface target: it samples a texture two of the maps name once (the white texture of missing maps included), so only
  materials with separate maps pay for more samples. Material format version 2 has no packed slot: version 1's
  `MetallicRoughnessMap` reads as one texture in `RoughnessMap` and `MetallicMap`, and `material.create`/`set` still accept
  the name for that, as version 1 read it: it sets both maps and their channels G and B and leaves the factors alone. A
  roughness or metallic map given to a material without one sets its factor to 1 unless the factor is given too
  (`AssetEdit::BuildMaterialDocument`: the map's values as they are, as Blender reads a linked input), and clearing the map
  puts a factor of exactly 1 back to its default (Roughness 0.5, Metallic 0), as unlinking does there. One grayscale
  texture in several of the three maps whose factors let it show (Metallic 0 shows no metal whatever the map holds; unlit
  materials read none) is flagged (`AssetEdit::FindGrayscaleSharedMaps`, kind `grayscaleShared`, in the commands' answers
  and the Inspector, with a line above the properties saying under which rows), with a fix
  (`AssetEdit::MakeGrayscaleSharedFix`) that keeps it in the map its name's suffix says it holds and puts a factor of 1
  behind the maps it clears back to its default. Whether a texture is grayscale is known once it is loaded, so the commands
  wait for it (deferred, so `editor.batch` refuses them; handles the project does not know, and textures that fail, are not
  waited for). Extraction
  resolves and streams a texture several maps name once (`SceneRenderer::ResolveMaterialTextures`).
- `RenderData::MaterialData` (160 bytes, `Include/Scene.slang`) holds the clear coat's strength and roughness, the
  transmission, `IOR`, `Thickness` and the volume's absorption per world unit (`MaterialGPU::GetAbsorption`: Beer's law
  from `AttenuationColor` and `AttenuationDistance`, 0 for none); its flags `c_MaterialClearcoat` (16) and
  `c_MaterialTransmissive` (32) are set for lit materials whose `Clearcoat` or `Transmission` is above 0. New `.stmat`
  keys with defaults keep the format version (an older reader only warns on keys it does not know); a key whose meaning
  changes raises it, with the old form read as before.

### Box-projected texture coordinates

- A material's `UVProjection` (`MaterialUVProjection`) is `Mesh` (the mesh's texture coordinates, the default),
  `BoxObject` or `BoxWorld`. With a box projection `UVTiling` is tiles per meter. It raised the material format to
  version 3 (versions 1 and 2 read as `Mesh`), although new keys with defaults usually keep the version: an older reader
  ignoring the key would draw a box-projected material with the mesh's coordinates and a tiling meant per meter, so the
  same file would look different, and the version makes it refuse instead. The Manual's [Materials](Manual/Materials.md) says what each is for. `MaterialGPU::Build` sets
  `c_MaterialBoxObject` (64) or `c_MaterialBoxWorld` (128) in `MaterialData::Flags`, and `MaterialGPU::GetFlags` sets
  the culling flag `c_CullMaterialBoxProjected`.
- **One projection function.** `GetMaterialUV` (`Include/MaterialTextures.slang`) is the one place a pixel's texture
  coordinates come from, in every pass that samples materials: the forward pass, the prepass (alpha and surface target;
  entity ids come from it), the alpha-masked shadow casters (`ShadowMask.frag`, cascades and local lights; `ShadowMesh.vert`
  passes the camera-relative position) and both draw paths, which run the same shaders. It returns a `MaterialUV` (the
  coordinates, their screen derivatives, the box face's tangent and whether it is a box); `SampleMaterialTexture`,
  `SampleMaterialMaps`, `GetMappedNormal` and `GetShadingNormal` take it. A new pass that samples materials calls it;
  one that reads a mesh's texture coordinates for anything else does not.
- **No cost for Mesh.** Box-projected draws get pipelines of their own: `PipelineKey::BoxProjected` (from
  `SceneDrawBatch::BoxProjected`, the CPU's sort key bit `SceneDrawKey::c_BoxProjectedShift`, or the GPU-driven buckets' box
  bits `c_CullViewBoxProjected`, `c_CullShadowBoxProjected` and `c_CullLocalShadowBoxProjected`, which double the
  bucket slots, `c_CullBuckets` 1472) takes the pixel shader's
  specialization (`SceneRenderer::GetBoxSpecialization`), which sets the specialization constant `c_BoxProjectedDraws`.
  Without it `GetMaterialUV` returns the mesh's coordinates whatever the material says, so the driver drops the box's
  code, its derivatives and its sampling branches from every other draw. Shadow casters split only when alpha-masked (the
  others run no pixel shader), and scenes without box-projected materials make no box buckets
  (`RenderSceneGPU::HasBoxProjectedMaterials`). The CPU's sort key puts the box bit with the pipeline state, above the
  mesh (`SceneDrawKey`: skinned, box, mesh, submesh, LOD, material), so `DrawBuckets` binds each state once per pass
  however box and mesh materials mix over meshes. The Release A/B measured why: with the box's code in the same shader
  behind a branch on the material, Mesh materials lost 2 to 6% of the opaque pass, though their instructions were the
  same. With the specialization a Mesh scene draws the same bits (an identity scene's hash, both paths) and its frame takes
  the GPU time it took before box projections within 1% (400 textured cubes, both paths, near and far; the opaque pass
  moves by -2 to +3% between builds of the same shaders); `GPU.Cull` takes 1 to 2 microseconds more in some Mesh-only
  scenes. A scene that loads a box material, drawn or not, makes the GPU-driven path's box buckets, whose empty draws cost
  the prepass about 1.6 microseconds at 400 cubes (frame +0.5%). Box-projected cubes cost 4 to 9% of the opaque pass
  there, 1.5 to 2.5% of the frame (A/B 2 of stream M1b). A new pass that samples materials sets `BoxProjected` in its
  pipeline keys.
- **The box.** The face comes from the dominant axis of the **geometric** normal (`cross(ddx, ddy)` of the
  camera-relative position, turned to the triangle's own front by `SV_IsFrontFace`), never the shading normal, so smoothed normals
  cannot split a flat face; ties go to Y, then X, then Z by a margin of 1e-3. Each face lays the texture as
  `MeshFactory::CreateCube` lays its own coordinates (+Z: right +X, up +Y; the others turned to match), so Box object on
  the built-in cube reads exactly its mesh coordinates and no face is mirrored. The tangent for normal maps is the face's
  right axis with a bitangent sign of -1, the cube's own frame: a normal-mapped box shades every face alike, and as with
  Mesh. Box object works in the instance's axes scaled to meters (the world matrix's columns over their lengths; a
  mirrored instance's X axis is negated back, so it stays upright), centered on the instance's origin, so it moves with
  the entity and keeps its size when scaled; resizing from one side moves the origin, so the texture shifts by half the
  drag (the Manual sends static blockout to Box world). Box world works in world axes from the world's origin: tile
  edges lie on whole multiples of 1/tiling, so blocks snapped to the grid start on a tile edge. Posed skinned instances
  (`ST_SKINNED`, `RenderProxyFlags::Skinned`: an animator gives them a palette) read their mesh coordinates whatever the
  projection, since a box would slide over a bending body; a skinned mesh without an animator draws as a static mesh,
  projection included. Facing is the triangle's own in every pass: the rect lights' back-face shadow views
  (`Pass::LocalShadowBack*`) cull the front faces rather than turn the winding round, so `SV_IsFrontFace` and the box's
  face stay those of the view, and an alpha-masked box caster cuts its holes in both views where it does on screen.
- **Mips.** Box coordinates are sampled with `SampleGrad` and the derivatives of the chosen face's coordinates
  (`SampleMaterialTextureGrad`), so the level does not jump where the face changes (implicit derivatives would span two
  faces there). Mesh materials keep the implicit `Sample` call.
- **World precision.** Box world needs world positions, which shaders do not have (camera-relative rule). The coordinate
  is split: the camera's place in its tiles, `frac(camera * tiling)` per axis, worked out in double on the CPU
  (`MaterialGPU::GetBoxWorldOffset`; a whole number of tiles drops out), plus the camera-relative position's tiles in
  float. A point 20 km out lands within a thousandth of a texel of where it does at the origin (`Renderer.Material`'s
  case checks the float sum against double; the same sum with the camera's tiles in float misses by texels). The offsets
  are per renderer, since renderers of other cameras share the render scene's GPU copy: `RenderSceneGPU` lists the
  box-world material slots (`GetBoxWorldSlots`; `MaterialData::ProjectionIndex` is a material's entry, entries are reused),
  and `SceneRenderer::UploadBoxWorldOffsets` writes a `float4` per entry (`u_BoxWorldOffsets`, scene layout `t66`) after
  the frame constants, only when one changed.
- **Streaming and the other consumers.** Box coordinates are in meters, so the texture streamer measures box-projected,
  non-skinned users by their world pixels (`UVPixels = worldPixels`, the tiling applied as with Mesh), on the CPU
  (`SceneRendererExtraction`) and in `Cull.comp` alike. The GI voxels read the CPU's means of a material's maps (Global
  illumination), which no projection changes. A projection change rebuilds the material in the GPU copy, which moves
  `TablesVersion`, the version the sun's and the local lights' shadow caches compare: alpha-masked casters are drawn
  again with the new projection. Thumbnails and previews of box-projected materials show them on a block two tiles wide
  (`ThumbnailCache::GetMaterialPreviewShape`; clamped to 0.05 to 50 m), since the box's seams cut a sphere into six
  patches (`ThumbnailCache::c_Version` 12).
- **Defaults.** The Create menu's Cube and Plane (`SceneHierarchyPanel`'s block presets) draw the built-in blockout
  material (`BuiltinAssets::BlockoutMaterial`, `Renderer/BlockoutMaterial`: a 128 x 128 sRGB grid of meters with
  quarter lines, `BlockoutGridTexture`, laid by Box object at a tile per meter), so blocks show their size in meters; other
  shapes keep the default material. A material starts with `Mesh` (`material.create` without `UVProjection`, the Content
  Browser's New Material). The Inspector's New Material (`InspectorPanel::DrawMaterialSection`) passes `BoxObject` when every selected
  entity draws the built-in cube or plane (the blocks the Create menu makes), and nothing for other meshes: round shapes
  keep their own coordinates, since the box's seams show where a surface curves. The Wedge, when it lands, joins the
  blocks there.
- **Tests:** `GPU.SceneRenderer.BoxProjection`: the built-in cube's six faces in Box object equal to its mesh
  coordinates and upright, mirrored instances too; a 1 m cube and a 4 x 1 x 1 box showing tiles of the same size on both
  paths; Box world continuing across two boxes exactly as over one, both paths equal; Box world at the origin equal to
  Box object there (every axis's offset), still as the camera moves, per renderer; a box-world scene 20 km out equal to
  the origin's; mip levels picked from the face's own derivatives, as with Mesh, facing and turned; a normal-mapped box
  lit from the side shading every face alike and as with Mesh; alpha-masked boxes cutting out alike in the view, the
  entity ids and the selection outline, blended ones keeping their tiles; alpha-masked sun and spot shadows following
  the projection, the caches drawn again when it changes, on both paths; a rect light's front and back shadow views of a
  masked box caster equal to the mesh projection's; streaming by world pixels on the CPU and in the GPU's feedback;
  posed skinned meshes keeping their coordinates; box-projected draws apart from mesh-projected ones of the same mesh on
  both paths, their opaque shadow casters together, and one state each over many meshes on the CPU path.
  `GPU.RenderSceneGPU`'s box-world entries (taken, given back, reused), `Renderer.Material` (the document, the flags,
  the precision of every offset axis 20 km out either way, the CPU sort key), `Editor.Thumbnails`' preview shape, `Editor.UI`'s New Material for blocks, round shapes and mixed selections, `Editor.UI.Placement`'s blockout
  material, and the feature project's Box object wall and Box world steps.

### Overlays

- Overlays (`SceneRenderOptions`, all off by default) are drawn after post-processing with exact display
  colors into the output texture (then copied into an external target): the infinite grid (on the ground, or on the
  plane x = 0 or z = 0 that an axis view faces: `SceneRenderOptions::GridPlane`, carried in `GridParameters::Plane`; its
  levels go by `GridMajorEvery`, each faded in as the one below grows denser than a few pixels, so some level shows at
  any zoom, and `GridFadeDistance` 0 never fades; the editor fades perspective views at `max(100 m, 10 * orbit
  distance)` and orthographic ones not at all: `ViewportView::SetEditorGrid`), the
  selection outline (from the entity-ID buffer, so alpha-blended surfaces get none; glass writes its ids and is
  outlined) and `DebugDraw` line
  lists, depth-tested against the scene or always on top. Fill a `DebugDraw` each frame (gameplay
  debugging, or `DrawSceneGizmos` for light, camera and collider shapes) and pass it to `Render`. Collider shapes come
  from the components' registrations (`ComponentInfoBuilder::Gizmo`, `Reflection/ComponentGizmo.h`: a function of the
  component's module fills a box, sphere, capsule or mesh-bounds shape), so the renderer draws physics' colliders and a
  game's components without naming their types. Give
  `DrawSceneGizmos` the view (`SceneGizmoSettings::View`): it then leaves out shapes outside it or beyond `MaxDistance`
  and draws lights and cameras whose shapes would be smaller than `MinShapePixels` on screen as icons of `IconPixels`,
  so thousands of lights cost what is near and in view; colliders can be limited to a list (the editor: the selection,
  unless `ViewportSettings::AllColliders`), and so can the range spheres and cones of lights (`AllLightRanges`,
  `LightRangeEntities`; the editor shows the selection's only, the others as icons). Entity tints (`EntityTints`, `Overlay/StatusTint.frag`) come first: listed
  entities' pixels in the entity-ID buffer are blended with their color and no other pixel changes (debug views such as
  the editor's streaming, LOD and mip views). The motion view (`ShowMotionVectors`, `Overlay/MotionView.frag`, the
  editor's `motion` debug view) comes before them: each pixel's motion as a color (hue the direction, strength the speed,
  full at 16 pixels a frame) over the image under 65% black. In frames with temporal anti-aliasing the overlays draw with
  the frame constants written again without the jitter, so their lines and glyphs stay steady, and those placed in the
  scene (the grid, world-space text, depth-tested lines, world-space canvases: `SceneOverlayFrame::JitteredDepth`) bias
  their depth tests by one pixel's depth slope against the jittered depth (`SetJitteredDepthBias`; the grid adds the
  jitter to its own bias); where a silhouette hides an overlay, that edge follows the jittered depth by up to a pixel.
  The selection outline then comes from a selection mask instead of the jittered entity IDs: the selected entities'
  opaque and alpha-masked submeshes drawn again unjittered into an R8 target (`Scene/SelectionMask.frag`, a prepass
  variant; draws built on the CPU on both paths, at the view's levels of detail), which `Overlay/OutlineMask.frag`
  outlines. Code that needs the level of detail the renderer draws uses `LODSelection`
  (`Renderer/LODSelection.h`), the functions `SceneRenderer` calls, with the renderer's `GetLODCriteria()`.
- Levels of detail: generated levels (`MeshUtils::GenerateLODs`) carry their error (`MeshLOD::Error`, in the mesh's
  units) and are chosen by it (`RendererQualitySettings::LODErrorPixels`); levels without one (cooked meshes before
  version 3, meshes made in code) by halving the screen fraction (`LODThreshold`). A change to either rule changes
  `LODSelection.cpp` and `Include/LODSelection.slang` together: `GPU.Renderer.LODSelection` compares them on 10,000
  fractions, and the CPU form multiplies once and compares, as the shader's `precise` product does. Meshes made in code
  that want error-based selection give every simplified level a positive `Error`.

### Text and fonts

- `TextComponent`s are drawn with the overlays by `TextRenderer`: signed distance field glyphs from a
  per-font `FontAtlas` (stb_truetype, filled on demand), laid out by `LayoutText` (UTF-8, lines,
  alignment). World-space text is depth-tested, screen-space text goes over everything. Text without a
  font, or whose font is loading, uses `Font::GetDefault()` (Roboto, embedded with
  `strata_embed_file` from `CMake/StrataEmbeddedFiles.cmake`).
- Text is measured without rasterizing: a font's `FontFace` (`Font::GetFace`, made on first use, main thread only)
  holds the glyph metrics (code points to glyphs, advances, kerning, vertical metrics, the plane bounds and raster
  sizes of the distance fields) and `ShapeText(face, text, TextShapeOptions, ShapedText&)` lays text out from them:
  alignment, word wrap (after spaces and hyphens, inside words longer than a line, `\n` kept), line spacing, vertical
  alignment in a box, and truncation by height or width with or without an ellipsis (U+2026, or "..." when the font
  lacks it). `FontAtlas` places and rasterizes what the face describes; `FontAtlas::Resolve` turns shaped text into
  quads, and `LayoutText` is `ShapeText` with the atlas's kerning cache followed by `Resolve`. Layout code (the game
  UI's fit-to-content and wrapping) never rasterizes to measure.
- A `SceneRenderer`'s atlases are a `FontAtlasCache` (one atlas per font) shared by every pass that draws glyphs: the
  text renderer first, then the overlay passes (the game UI). `BeginFrame` gives the frame
  `TextRenderer::c_FrameRasterBudget`, which each pass lends to the atlases it asks for glyphs and gives back what is
  left, and drops, at the start of the next frame, atlases no pass used whose font only the cache still holds.
- Glyph atlases stay bounded: glyphs live in cells of up to `FontAtlasSpecification::MaxPages` texture
  array pages, the least recently used ones (never those of the current frame) are evicted, and only
  changed rows are uploaded. New glyphs are rasterized within `TextRenderer::c_FrameRasterBudget` per
  frame; the rest are drawn on later frames (`SceneRendererStats::PendingTextGlyphs`), so GPU tests of
  text with many distinct glyphs render until no glyphs are pending. A glyph whose rasterization would
  cost more than `FontAtlas::c_MaxGlyphRasterCost` (four frame budgets; `FontAtlas::GetRasterCost`
  counts texels times vertices, curves and composite assembly) is rasterized at half or a quarter of
  the resolution, and not drawn beyond that.
- Font files are untrusted input and stb_truetype does no bounds checking: `Font::Create` validates
  everything stb_truetype can read (`Renderer/FontValidation.h`), rejects malformed fonts and fonts with
  CFF outlines (OTTO), and disables kerning that is not fully bounded (in what stb_truetype reads,
  in the GPOS lookups it searches per glyph pair, and in the work to validate it). Inconsistent
  format 4 character map search parameters, which stb_truetype trusts, are corrected in the font's
  copy (`Font::GetData`) rather than rejected. Bound time as
  well as reads: offsets in font tables may share targets, so count work with repeats. Before
  calling another stb_truetype function, extend the validator to cover what it reads, with
  crafted-font tests.

### Readback, the game renderer and tests

- Reading GPU data back: `TextureReadback` copies a texture region and reports when the GPU is done (poll `IsReady`
  once per frame, never wait in a frame); `Renderer::ReadTexture` is the blocking form for tests and tools. Picking
  uses `SceneRenderer::ReadEntityIDAsync` and `GetEntityFromID`; a renderer made with
  `SceneRendererSpecification::EntityIDs` off writes no entity-ID buffer (it picks nothing, and leaves selection
  outlines and entity tints out with an error).
- `GameRenderer` (`Runtime/`) draws a running game into the window's back buffer from the scene's primary camera, or a
  message frame naming the problem when the scene has none; it writes no entity-ID buffer (games do not pick by pixel).
  It draws at the project's Graphics Quality, followed every frame by its version, unless `SetQualityOverride` sets one
  (`StrataRuntime --quality`), and logs each change of the preset or its source ("Quality settings").
- GPU tests of the scene renderer share `StrataTests/src/Renderer/SceneRendererTestUtils.h`. Verify that a
  new regression test fails without its fix before relying on it. Renderers whose pixels are compared with exact values
  take `Tests::ExactSpecification()` (texture streaming and the output's dither off, "Post-processing"), and their scenes
  `AddNeutralPostProcess` (no tone curve, exposure, vignette, bloom, ambient occlusion or anti-aliasing).

### GPU timing

- Every GPU pass is timed in a GPU stage (`FrameStageKind::GPU`, Docs/Architecture.md, "Frame profiler"): a command list's
  passes with one `GPUPassTimer` (constructed where the first pass begins, `Next(stage)` where each next one begins, `End()`
  before the command list closes, on every path that closes it). A new pass goes into the stage it belongs to, or a new stage.
- A new GPU stage is registered where its pass runs in the frame (`RendererGPUStages::Get` registers in frame order,
  near the stage its pass follows; one exception: `GPU.DepthOfField` was registered after `GPU.MotionBlur`, where wave
  7's plan placed it, and is timed before it), and added at the same position to the five lists that name the stages:
  `editor.perf`'s description (`EditorStateCommands.cpp`), `EditorProfilerTests.cpp`, `FramePerfLogTests.cpp`,
  Architecture.md's stage table and the editor-automation skill. Registration order sets the stages' ids and perf-log
  columns, so inserting one moves the later ones; nothing depends on that, since ids are compared only within a build
  and perf-log readers find columns by name. A new resource of the scene layout takes the next free slot that
  `Include/Scene.slang`'s comment lists (assigned slots included), and a pass that does not run binds a dummy there.
  Wave 8's assignments are in `Include/Scene.slang` (SRV 30-31, 34-40; `ReflectionParams.y` and `.z`) and its plan
  (`GPU.Volumetric` after `GPU.Shadows`; `GPU.RadianceCascades` after `GPU.AO` is global illumination's, registered; debug
  views after `albedo`: `voxels`, then `gi`, `open` and `probes` with the GI's later stages).
- Register a module's GPU stages when the module registers (`RegisterRendererModule` registers `RendererGPUStages`), so they
  exist before a perf log writes its header (`GPU.UI` by `RegisterGameUIModule`), and so are the CPU stages its passes
  time (`Render.UI`): a stage `ST_PROFILE_STAGE` first registers in a frame after the header gets no column; a stage of a
  program that only some programs have (`GPU.ImGui`) registers where it is first used.
- An overlay pass (`ISceneOverlayPass`) times its draws with the renderer's timer, `SceneOverlayFrame::GPUTimer`:
  `Next(its stage)` before them and `Next` back to the stage the timer had after them, as `GameUIRenderer` does.
- Timed command lists are executed in the frame they were recorded in, in any order: the profiler resets a frame's slot
  when it opens it (on the host, `GPUTimestampPool::ResetCompleted`, never in a frame's command list, where a list executed
  earlier could write the slot before the reset ran), resolves the frame's timestamps once the GPU completed what was
  submitted in it, and drops a frame whose timestamps were never written.
- Never wait for timestamps in a frame: `SceneRenderer::GetGPUStats` and the frame profiler's GPU times arrive 2-3 frames
  late. Tests and tools that need the last frame's call `SceneRenderer::ResolveGPUStats(true)`.
- A timestamp recorded inside a render pass instance may be written when the pass ends on tile-based drivers (MoltenVK):
  stage boundaries that matter go where passes end.

## Automation (editor RPC + MCP)

The editor exposes its features to tools and AI agents through `RpcServer` (`Strata/src/Strata/Network/`):
JSON-RPC 2.0, one compact JSON message per line, over TCP on loopback. `StrataCLI` is the client (`call`,
`list`, `status`, `launch`) and an MCP server on stdio (`StrataCLI mcp`). How an agent drives the editor is
described in `.claude/skills/strata-editor-automation/SKILL.md`.

- **Launching waits for progress, not a fixed time.** The editor publishes its session within its startup (its
  project's assets are scanned in the background). `StrataCLI launch` (`CLI::LaunchEditor`) bounds only the wait for the
  session (`--wait-timeout`); with a project it then polls `editor.status {sections: ["sceneLoad"]}` every 250 ms until
  `assets.scanning` and `sceneLoad` are null (an editor that refuses `sections` is asked without them), reporting the
  progress (stderr; `strata_launch_editor` sends MCP `notifications/progress`, growing only, when the call names a
  `progressToken`), and fails, stopping the editor, only when the editor exits or nothing progressed for
  `--stall-timeout` (60 s). `--no-wait-scan` returns at the session. The test executable's fake editor
  (`STRATA_TEST_FAKE_EDITOR`) reports a scan as `STRATA_TEST_FAKE_SCAN` says (`<milliseconds>` or `stall`) and, in its
  `sceneLoad` section only (like the real compact answer), a start scene's load as `STRATA_TEST_FAKE_SCENE_LOAD` says;
  with `STRATA_TEST_FAKE_STATUS=no-sections` it refuses `sections` and reports the load in its plain answer.

### Commands and requests

- **Commands are the API:** `EditorAutomation` (`StrataEditor/src/Editor/`) owns the editor's server and offers
  every command of the `EditorCommandRegistry` as a method with the command's name, description and parameter
  schema; commands registered later (or again, with another description or schema) are picked up on the next
  frame. `rpc.listMethods` lists them, and `StrataCLI mcp` turns those of its enabled toolsets into tools (`entity.create`
  -> `entity_create`, `inputSchema` = the parameter schema). So a new feature reaches agents by registering a
  command; no RPC code is needed. Write commands for agents: a description that says what the command does
  and returns, a complete schema (property descriptions, `required`), IDs as 16-digit hex strings, assets by
  handle or path, results as JSON objects with camelCase keys, and images as
  `{"Image": {"MimeType": ..., "Data": <base64>}}` (MCP clients receive image content; `StrataCLI call
  --save-image` writes the file).
- **Requests** run on the main thread from `EditorAutomation::Update` (once per frame, after the runner's
  update) through the `EditorCommandRunner`: deferred commands answer when they complete; a client that
  disconnects meanwhile only loses the answer. Requests are logged at trace level (`Automation: #<n> <method>
  <params> -> <outcome> (<time>)`).

### Activity journal

- **Activity journal** (`Editor/CommandJournal`, shown by the Activity panel, `Panels/ActivityPanel`: a row per entry with
  its summary, `CommandJournal::Summarize`, the undo step with the entities' names or the error's first line, and an
  arrow that shows its raw parameters and result in lines below it; filters, the selected entry's JSON, Copy as script,
  Re-run, Undo to here): every command `EditorCommandRegistry::Execute` runs is recorded once
  with its origin (`CommandOrigin`), parameters, outcome, duration and undo step; a deferred one when its result becomes
  final. Pass `CommandOrigin { CommandSource::UI }` when UI code runs a command (`RunEditorCommand` and the panels do);
  automation passes the client's name, command scripts their source, and code that passes nothing counts as the editor
  itself (Internal). `editor.activity` reads it and `editor.activity.export` turns it into a command script (see the
  command scripts above). Clients name themselves in `rpc.handshake` (`clientName`, optional, at
  most 64 characters, sanitized, never trusted): `RpcClient::Connect`'s `clientName`, "StrataCLI", and the MCP client's
  `clientInfo.name` through `StrataCLI mcp`; `editor.status` lists them (`automation.connectedClients`).

### Errors

- **Errors** map from `EditorCommandError`: unknown command -32601 (`MethodNotFound`), `InvalidParameters`
  -32602 (`data`: `{"command", "parameters": <schema>}`), `Failed` -32005 (`OperationFailed`), `Cancelled`
  -32006, `Internal` -32603. Transport errors are -32001 to -32004 (`JsonRpc::ErrorCode`).

### Lifecycle

- **Lifecycle:** the editor starts automation after opening its project, on 127.0.0.1 with a fresh token and a
  free port (`--automation-port <port>` picks one, `--no-automation` turns it off), and publishes its session.
  The session moves along when the editor opens or creates another project. On exit the editor cancels pending
  commands (their clients get `Cancelled`), removes the session files and stops the server with a grace period
  (`RpcServer::Stop(gracePeriod)`) so the last answers, such as `editor.quit`'s, still arrive. A headless editor
  without `--frames` runs until `editor.quit`, Ctrl+C or a termination signal (which close it in order; a killed editor
  leaves a stale session file, which clients prune), or, with `--idle-timeout <seconds>`, until no client has been
  connected and no request
  pending for that long (unsaved changes are then discarded, with a warning). The status bar's automation pill shows
  the port, or who is connected ("Agent connected · <name>", from `clientName`); `editor.status` has an `automation`
  section. The viewport names the latest automation command that changed something (kind Edit, or an edit of the
  running copy; queries do not count) in a chip at its toolbar's right ("Agent: entity.create · 3 s ago"; a click shows
  it in the Activity panel) and outlines the entities it changed for 600 ms in the accent
  (`CommandJournal::GetLatestAutomationActivity`, `ViewportPanel::DrawAgentFlash`).

### Security model

- **Security model:** any local process, and any web page in a local browser, can reach the port; only
  holders of the session token are trusted. The server binds loopback addresses only and refuses to start
  without a token (`EditorSession::GenerateSessionToken`, from the OS secure random generator). Every
  connection starts with a challenge-response handshake (`RpcAuthentication`) in which the token never
  crosses the wire: `rpc.handshake` sends a client nonce and returns a server nonce with the server's HMAC
  proof, which `RpcClient` verifies before it proves anything in return (so clients never talk to a process
  that took over a dead editor's port); `rpc.authenticate` then sends the client's HMAC proof. Anything else
  closes the connection. Clients refuse to connect without a token. Unauthenticated connections get tiny
  limits and a deadline; authenticated ones get size limits and backpressure. Never log or print tokens.

### Session files

- **Session files:** `<per-user data>/Strata/Sessions/<pid>.json` (`Platform::FindUserDataDirectory`, e.g.
  `%LOCALAPPDATA%\Strata\Sessions`) holds the full session (address, port, token,
  process start time). It is written owner-only (`Platform::WritePrivateFile`) into a private directory. A
  session counts only while its process id is alive with the recorded start time (a reused id does not
  match). Files of exited editors are pruned; a live process whose start time cannot be verified is skipped,
  never deleted. `<project>/.strata/EditorSession.json` only names the editor's process; it
  is untrusted (the project may be shared) and never contains the port or token. An editor that cannot publish
  its session does not serve automation (nothing could find it).

### Clients and environment

- **Clients:** discovery prefers `--port` (+ `STRATA_EDITOR_TOKEN`), then `--project <dir>`, then the newest
  session. A connection that has connected stays with that editor process (also after it opens another
  project) or, after a restart, an editor with the same project; it never switches to another editor silently.
  `launch`/`strata_launch_editor` start an editor (optionally for a project; `--headless`, `--no-gpu`) that runs
  until `editor.quit`; an editor that does not become reachable in time is stopped. Editors the MCP server
  starts get `--idle-timeout 600` (`StrataCLI mcp --idle-timeout <s>`, 0: never) so they do not outlive the agent
  session, and a request for another editor without a project reuses the one it started. `launch` passes
  `--idle-timeout` only when given. `call` reads params as JSON text, from stdin (`-`) or a file (`@path`).
  Exit codes: 0 success, 1 the editor answered with an error, 2 no editor reachable or connection lost, 3 usage,
  4 no answer within `--timeout` (the command may still finish), 5 `--save-image` failed.
- **Environment:** `STRATA_SESSION_DIR` overrides the session directory for editors and clients alike (tests
  use it to stay isolated from real editors). An editor started with it set also keeps its recent projects,
  preferences and 0.5.0 settings there (`EditorSession::GetSessionDirectoryOverride`), so an agent's windowed run never
  lists its scratch projects in the person's launcher, answers the launcher's keymap question or changes their keys.
  `STRATA_EDITOR_PORT`/`STRATA_EDITOR_TOKEN` select an explicit endpoint, and `STRATA_EDITOR_PATH` the editor executable
  for `launch`/`strata_launch_editor`.

### MCP toolsets

- **Toolsets:** MCP clients take a limited number of tools (some 128) and pay for every tool definition in tokens, so
  `StrataCLI mcp` lists only the commands of its enabled toolsets (`CLI/McpToolsets`): `core` by default, the commands
  a game is made and tested with (`McpToolsets::GetCoreCommands`), plus one toolset per command group: `scene`
  (`scene.`, `entity.`, `component.`, `prefab.`, `selection.`, `edit.`, `lighting.`, and `asset.place` by its exact name, so
  an agent placing props gets `scene.raycast`, `asset.place`, `prefab.instantiate` and `entity.dropToGround` together),
  `assets` (`asset.`, `material.`, `project.`),
  `play` (`play.`, `input.`, `audio.`: game-ui's `input.click` and `input.type` too), `scripts`, `animation` (`animation.`, `animgraph.`), `viewport`
  (`viewport.`, `camera.`), `streaming` (`asset.stats`, `asset.setBudget`), `perf` (`editor.perf`), `editor` (`editor.`,
  `log.`), `ui` (`ui.create`, `ui.layout`, `ui.hitTest`), `world` (`world.`, `physics.`) and `settings` (the project's
  settings: `project.settings`, `project.setSettings`, `project.setCollisionLayers`, `project.setGameInfo`, `project.save`, the project's other
  commands staying in `assets`; the input actions, `inputActions.`;
  and the preferences, `preferences.`). Exact names win over
  prefixes; a group the table does not know gets a toolset named after it, but a new built-in group goes into the table
  (`CLI.McpToolsets` checks that every command maps to a toolset it names, and what the `ui`, `play` and `settings`
  toolsets hold).
  `--toolsets <a,b>|all` picks them at start, the generic tool `strata_toolsets {enable, disable}` while it runs (the
  client hears `notifications/tools/list_changed`), `strata_describe` lists the toolsets, a toolset's commands (one line
  each) or one command's full description and schema, and `strata_call` runs any command. Tools of commands outside the
  enabled toolsets still answer when called by name. `strata_list_methods` answers older clients but is not listed.
- **Compact definitions:** tools carry the description's first sentence (at most 160 characters, with "(details:
  strata_describe)" when cut) and property descriptions cut to their first sentence (100 characters); types, enums,
  ranges and `required` stay (`McpToolsets::MakeCompactToolDefinition`). So the first sentence of a command's
  description says what it does, and a property's first sentence what it is. The default list stays at most 32 tools
  and 30 KiB of `tools/list` JSON (`CLI.McpToolsets`). It is at the tool limit: 27 core commands and 5 generic tools, about 21.8 KB; every command
  is about 101 KB of definitions (152 commands; `CLI.McpToolsets` prints the figure). A command added to `core` takes the place
  of another.

### Other methods and tests

- **Other methods:** endpoints that are not editor commands use `RpcServer::RegisterMethod` with a description
  and a JSON Schema (`ReplaceMethod` swaps one in a single step). Handlers run on the main thread from
  `ProcessRequests()`; keep the `Ref<RpcResponder>` to answer later. Names starting with `rpc.` are reserved.
- **Tests:** `Editor.Automation` drives `EditorAutomation` in-process with `RpcClient`; the CLI and MCP suites
  never need a real editor (`Tests::PumpedRpcServer` plays the editor, `Tests::LiveProcess` gives fake sessions
  a running process id, and `STRATA_TEST_FAKE_EDITOR=1` makes the test executable act as a launched editor, see
  `StrataTests/src/Network/FakeEditorProcess.h`); the `EndToEnd` suites run the real editor and StrataCLI.

## Working with third-party code

AGENTS.md, [Working with third-party code](../AGENTS.md#working-with-third-party-code), states the rules for
submodules, Slang, the editor's fonts and ImGuizmo in short, and its golden rule 1 the rule for code from other
projects. In full:

**Submodules:** every dependency except the committed copies below is a pinned shallow submodule in `Strata/vendor/`,
built by `Strata/vendor/CMakeLists.txt` (vendor code builds with warnings disabled and is consumed as SYSTEM includes).
To upgrade one: check out the new tag in the submodule, rebuild, run all tests, update `ThirdPartyNotices.md`, and
commit the submodule bump separately. Slang is no submodule: `CMake/StrataSlang.cmake` pins its release archives by
SHA-256, fetched once into a per-user cache (offline: `STRATA_SLANG_ROOT`; [Shaders](#shaders), the pin); a bump is a
commit of its own.

**Code from other projects** (golden rule 1; the owner's ruling of 2026-11-01): nothing is read or used from other folders
of the machine an agent works on (other checkouts, other projects, personal files); this repository, the open-source
projects an agent fetches for the work and its own scratch directories are not other folders. Open-source projects, their
documentation, papers and talks are read as much as helps. Their code is copied, ported or adapted only under a permissive
license (MIT, BSD, Apache-2.0, zlib, Boost, public domain or CC0): `ThirdPartyNotices.md`'s "Code derived from other
projects" gains a row (the project with its link, the version or commit, the license, the Strata files that hold the
derived code, what was derived) and the license's full text below its table, since games ship that file and no submodule
carries the text, and the commit message names the project, its commit and its files. Copyleft code (GPL, LGPL, AGPL, MPL
and the like) is read for ideas, never copied or ported: Strata's license is the owner's choice, and copied copyleft code
would make it. Large pieces still come in as pinned submodules under `Strata/vendor/` by the rules of AGENTS.md's
[Working with third-party code](../AGENTS.md#working-with-third-party-code). Engine code adapted from a submodule gets
no row, since the submodules' table at the top of `ThirdPartyNotices.md` already names its license; its commit message
names the submodule, its commit and its files. When a submodule is removed while engine code derived from it stays, that
code follows the notice rule above from then on (its project is no longer a submodule).

The editor's fonts are not submodules: the release files of Inter, JetBrains Mono and Lucide (with Lucide's codepoint
map) and their licenses are committed in `StrataEditor/Resources/Fonts/` and compiled in (`strata_embed_file`). To
upgrade one, replace its files with those of the new release, update `ThirdPartyNotices.md` and, for Lucide, run
`StrataEditor/Tools/GenerateIconHeader.py --version <release>` and commit the regenerated `UI/Icons.h` with it.

ImGuizmo, the editor's transform gizmo, is a committed copy too, because Strata changes it: `Strata/vendor/ImGuizmo/`
holds upstream's `src/ImGuizmo.h`, `src/ImGuizmo.cpp` and `LICENSE` (MIT) of the commit its `STRATA_CHANGES.md` names,
with the changes that file lists, each marked `// Strata:` in the code; `ThirdPartyNotices.md` names the copy as
modified. A change to the copy adds its entry to `STRATA_CHANGES.md` in the same commit. To upgrade: take the new
upstream files, re-apply every listed change (dropping those upstream made its own), update the commit in
`STRATA_CHANGES.md` and `ThirdPartyNotices.md`, and run the gizmo tests (`Editor.UI.Gizmo`) with the editor's other UI
tests.

box3d, the physics library, is built by `Strata/vendor/CMakeLists.txt` from its sources (not through its own CMake,
which adds install rules, `/W4` and a cache entry inside the source tree): C17 with extensions, `-ffp-contract=off` on
GCC and Clang (`/clang:-ffp-contract=off` for clang-cl; contraction is the one value-changing transform compilers make
by default, and box3d's results match across platforms only without it), its AVX2 kernels with `/arch:AVX2` on MSVC x64
(box3d picks them at run time), asserts on in Debug and Release like `ST_CORE_ASSERT`, and
`B3_MAX_MESH_CONTACT_TRIANGLES` raised from 512 to 4096 (box3d keeps at most that many triangles of a mesh per convex
shape, silently, so a large body on a dense mesh collider lost its support: "A large crate rests on a dense mesh
floor"). Its assert and log hooks
are installed once per process by `PhysicsRuntime` (asserts go through Strata's assert handling), and its step tasks
run on the JobSystem through `PhysicsTaskSystem`. An upgrade must keep `Physics.Box3D`'s golden hash case passing: it
runs box3d's own determinism scenario (`shared/determinism.c`, compiled for the tests only) with one worker and with
Strata's task system on four, against box3d's golden values; take the new values from box3d's
`test/test_determinism.c` when the upgrade changes them.

### Samples

A sample project under `Samples/<Directory>` is made the way a person's game would be, through the editor (skills
`strata-make-a-game` and `strata-editor-automation`): projects, imports, materials, prefabs, scenes, worlds,
controllers, UI and export settings are editor commands, so `.stscene`, `.stmat`, `.stproj` and `.meta` files are never
edited by hand; the only hand-written files are script sources, `README.md`, `CREDITS.md` and files generated outside the
project and then imported. Each sample has:

- `README.md` (what it shows, mapped to the engine's features with links to the manual, its controls, how to open it, how
  it was made, its credits; links name files of the sample or `https://` pages, the repository's for the manual, guides
  and skills, since copies open anywhere and release archives lay out the documents differently), `CREDITS.md` and `Picture.png` (the project's own `.strata/Thumbnail.png`, 480 x 270, copied
  once the start scene looks right; the launcher shows it), and optionally up to three PNGs in `Screenshots/` (3 MB
  together) that the README shows;
- an entry in `Samples.json` (one or two sentences for people) and a CTest on `StrataTests/Editor/SampleProject.cmake`
  (label `package`) that plays it by its command script, exports it in full and pruned and runs both games headless;
- the game's identity (`project.setGameInfo`): its title, a version and `Assets/Icon.png`, a 256 x 256 `viewport.capture`
  of the sample imported as a texture and credited as a render of it (`Strata`). Captures of a world need its cells
  loaded around the view first (`world.loadCells`). Exports carry them ([Exporting games](#exporting-games)).

Assets made by others are CC0 or CC-BY 4.0 with the attribution it asks for; anything whose license is unclear stays
out. Downloads are untrusted data: each goes into a new, empty scratch directory, scripts that inspect or trim them run
from elsewhere with `python3 -I`, and files reach a project only through the importers (a crash or hang on a downloaded
file is an engine bug, fixed with a crafted-file test). `CREDITS.md` holds one table, `| Files | Source | Author | License
| Attribution | Changes |`: `Files` is a path relative to the sample or a directory ending in `/`, `License` is `CC0-1.0`,
`CC-BY-4.0` (with `Attribution`) or `Strata` (made for this repository, by a committed generator or by the agent that made
the sample), and `Changes` says what was trimmed or converted. Every CC0 and CC-BY source appears in
`ThirdPartyNotices.md`'s "Sample assets" table, which exported games ship.

`Samples.Content` (`StrataTests/src/Samples/`) checks every sample the index lists and that no directory is unlisted: the
files above, every source asset under `Assets/` (the extensions importers read) credited by exactly one row, no row that
credits nothing, the licenses, attributions and notices, the links of `README.md` and `CREDITS.md`, and the budgets (MB = 1,000,000 bytes): 25 MB of source assets
and 20 MB of documents per sample, 55 MB of binary files over the standard samples (they barely compress) and 50 MB of
documents over all samples (about tenfold smaller in archives), so that the standard samples grow release archives by
at most about 60 MB. A graphical
showcase's entry in `Samples.json` says `"Budget": "Showcase"` (any other value is refused): it may hold 80 MB of source
assets, and the showcases' binary files count against 85 MB of their own, apart from the others' 55 MB
(`SampleBudgetClass`, `SampleBudgets::ShowcaseSourceAssetBytes`, `ShowcaseTotalBinaryBytes`), and up to six screenshots
in 8 MB, one per shot of its tour (`ShowcaseScreenshotBytes`, `ShowcaseMaxScreenshots`), so that with showcases release
archives grow by at most about 145 MB (140 MB of binary files over all samples). Textures are 1K (2K only where 1K
visibly fails; showcase scans 1K, 2K only for the surfaces its key shots frame within 10 m), JPEG for color and PNG
where alpha or exact palettes need it.

#### The showcase

`Samples/Showcase` (High Desert Outpost) is the presets' reference scene: wave 8's look is judged on its six shots, and
every later change to rendering is measured on them. Two standard-library generators make everything that is not a scan
and keep it reproducible: `Tools/GenerateShowcaseTerrain.py` (the valley, the apron, its water and mud) and
`Tools/GenerateShowcaseProps.py` (the bus, the tanks, the pipes, the hut, the bare steel's color, metal/roughness and
normal maps: rust, rain streaks, and the sheet's waves and dents, which break the sun's reflection on a flat panel into
streaks instead of one even glare). Both seed their noise,
use no transcendental functions where a vertex depends on them and quantize every attribute, so every platform writes
the same bytes; `selftest` (CTests `StrataTools.ShowcaseTerrain` and `.ShowcaseProps`, label `tools`) writes twice, compares
with the committed files (the maps by their pixels), checks the design's rules (the golden sun clears the hills from the
apron, the pads are flat, the letterboard is vertical, the shots' mirror points lie on their surfaces, the dusk sun
stands beside the bus and above the hills from the fire, the lantern, the fuel tank and the hut's door) and that the
scripts' `Scripts/Stations.h` rows equal the generator's table. The terrain's `selftest` also holds the copies of the
stations' steps to what `setup` writes (`StrataTests/Editor/ShowcaseRenderCommands.json` in the script form,
`Tools/LookDev/Shots.json`'s `showcase.shot<N>` shots in the look-dev form: after a change to the table, write them
again with `setup --station <name> --format script|lookdev`, never by hand), checks the pictures script (below; scripts
with one thing wrong must fail the check) and that `Picture.png` shows what `Screenshots/Shot2.png` shows (the mean
codes of 16 x 9 blocks, within 1 on average and 4 in any block). To change the ground or a prop, change the generator,
write in place (`terrain` or `props --output Samples/Showcase/Assets/Generated/...`): the editor reimports and keeps the
handles. The generators' command scripts (`materials`, `prefabs`, `layout`, `controls`, `dress`, `bake`) are run once
with `StrataEditor --quit-after-commands` (on Windows through `Start-Process -Wait`: the editor is a GUI program, and a
second run would add `dress`'s props again); `layout` builds a fresh scene only, later edits are commands of their own.
The materials' values live in `GenerateShowcaseProps.py`'s table: change them there and run its `tune` script, which
sets them on the existing materials.

The three times of day are stations: the sun's direction and the values that go with it (`Stations.h`, `setup --station`).
A station's sun must reach what its shots show lit: the probes hold no sun (a bake draws neither its disk nor the
highlights it makes), so what stands in a shadow has the sky's light and the local lights' alone. Dusk's azimuth, 16, is
where the last sun passes beside the bus (the checks' rule 7); at 32 the bus's shadow lay over the hut's front, the fire
and the fuel tank's near end, which came out near black. A change to a station's sun or to what stands in the yard runs
`check` before anything is baked.
Each has two reflection probe entities, `Probe.<Dawn, Golden or Dusk>.<Yard or Hut>`, never two probes baked three times
(a bake trashes the capture an earlier bake made for that entity). `bake` sets each station with only its own probes
active and bakes them eight times (`BAKE_PASSES`), Golden last, the saved station. A bake draws the probes' present
captures, the baked probe's own too, so every pass adds a bounce and a few passes leave captures that depend on those the
project held: two passes begun from the sample's earlier captures left the dusk hut's 18% above where it settles. A pass
leaves about 0.16 of the difference in the hut; after eight, bakes begun from different captures agree to 0.01% in every
64 x 64 block's mean, so one run reproduces the committed captures (`selftest` holds the script to the probes' table:
`check_bake`). Rebake after any change the probes see, only through `bake`, and never in a session that does not save
(the old captures would be trashed under the saved scene). The hut's box is its interior, so nothing outside takes the
dark interior's light; its capture is taken in the back corner away from the sun's patches (from the middle the hut came
out only 0.3 EV below the yard), so `bake` moves the probe there and back, and the probe projects no box (`BoxProjection`
off: its capture is not at the box's center).
The director switches stations with `SetActive`, holding the old probes on for a second with the new ones' priority raised,
so a box never falls to the sky while its capture converts; `Assets::GetLoadProgress` in `OnCreate` keeps all six loaded.

`StrataEditor.Showcase` plays the tour four times faster through its six shots, walks, flies, opens the photo mode and
exports; `StrataEditor.ShowcaseRender` (label `gpu`) renders the six shots at their times of day expecting nothing pending,
the dawn cascades at 550 m and the hut a third of the yard's light (the yard's EV is pinned: a change of the yard's light
measures it again); `StrataRuntime.ShowcaseWindowed` checks the exported game's shot 2 in a window. The LookDev project
`Showcase` holds the `showcase.*` shots ([Look-dev harness](#look-dev-harness)), and `PerfGPU.Samples` measures the tour at
High and Ultra ([Perf tests](#perf-tests)). A change to the showcase's look retakes its screenshots, `Picture.png`, its
icon and its look-dev shots: `GenerateShowcaseTerrain.py pictures` writes the command script that captures the six shots
and the icon, each right after its station's steps from its look-dev shot's camera, saves the scene at Golden and waits
for the project's thumbnail (the scene's camera stands at shot 2's key). Every capture expects a complete picture (nothing
loading, no texture below the level the view wants, the local lights' shadow views and the probes drawn, the exposure
settled and temporal anti-aliasing's history holding its eight phases: `viewport.capture` returns a picture that lacks
one of them after its wait, saying so), so the script stops instead of leaving such a picture. Run it on the sample in
place after `bake`, in a session of its own, then `GenerateShowcaseTerrain.py picture --project Samples/Showcase`, which
copies `.strata/Thumbnail.png` to `Picture.png` and refuses a thumbnail that is missing, not 480 x 270, older than a
screenshot or the icon, or that does not show what `Screenshots/Shot2.png` shows.
