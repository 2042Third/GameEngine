# Third-Party Notices

Strata includes the following third-party software as pinned git submodules under `Strata/vendor/`
(ImGuizmo as a committed, modified copy there). Each project's full license text is in its directory.
Exported games ship this file alongside the executable. Slang, the shader compiler the build runs, is not a submodule:
`CMake/StrataSlang.cmake` fetches a pinned release archive at configure time; it is not shipped.

| Library | Version | License | Shipped in games | Purpose |
| --- | --- | --- | --- | --- |
| [GLFW](https://github.com/glfw/glfw) | 3.4 | zlib/libpng | Yes | Windowing and input |
| [NVRHI](https://github.com/NVIDIA-RTX/NVRHI) | 6b96fb0 | MIT | Yes | Rendering hardware interface |
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | 1.4.352 | Apache-2.0 OR MIT | Yes | Vulkan API headers |
| [glm](https://github.com/g-truc/glm) | 1.0.3 | MIT | Yes | Math |
| [EnTT](https://github.com/skypjack/entt) | 3.16.0 | MIT | Yes | Entity-component system |
| [box3d](https://github.com/erincatto/box3d) | efca0c1 | MIT | Yes | Physics |
| [Recast & Detour](https://github.com/recastnavigation/recastnavigation) | 9f4ce64 | zlib | Yes | Navigation meshes: baking (Recast) and path queries (Detour) |
| [miniaudio](https://github.com/mackron/miniaudio) | 0.11.25 | Public domain (Unlicense) or MIT-0 | Yes | Audio |
| [spdlog](https://github.com/gabime/spdlog) (bundles [fmt](https://github.com/fmtlib/fmt)) | 1.17.0 | MIT | Yes | Logging |
| [nlohmann/json](https://github.com/nlohmann/json) | 3.12.0 | MIT | Yes | JSON serialization |
| [Dear ImGui](https://github.com/ocornut/imgui) (docking) | 1.92.9 | MIT | Yes | Immediate-mode UI |
| [ImGuizmo](https://github.com/CedricGuillemet/ImGuizmo) | 18cef5e, modified | MIT | Editor only | Transform gizmos (a committed copy with Strata's changes, listed in `Strata/vendor/ImGuizmo/STRATA_CHANGES.md`) |
| [stb](https://github.com/nothings/stb) | 2c980bb | MIT or public domain | Yes | Image decoding/encoding, mip filtering, block compression (editor), font rasterization |
| [cgltf](https://github.com/jkuhlmann/cgltf) | 1.15 | MIT | Editor only | glTF import |
| [meshoptimizer](https://github.com/zeux/meshoptimizer) | 1.3 | MIT | Editor only | Mesh optimization and LOD generation |
| [MikkTSpace](https://github.com/mmikk/MikkTSpace) | 3e895b4 | zlib | Editor only | Tangent generation |
| [Slang](https://github.com/shader-slang/slang) | 2026.20 | Apache-2.0 WITH LLVM-exception (its components' licenses are in the archive's LICENSES/ and third-party-notices/) | No (build tool) | Shader compiler (HLSL-syntax Slang to SPIR-V) |
| [nativefiledialog-extended](https://github.com/btzy/nativefiledialog-extended) | 1.4.1 | zlib | Editor only | Native file dialogs |
| [doctest](https://github.com/doctest/doctest) | 2.5.3 | MIT | No (tests) | Unit testing |
| [Tracy](https://github.com/wolfpld/tracy) | 0.14.1 | BSD-3-Clause | Optional | Profiler instrumentation |
| [Zstandard](https://github.com/facebook/zstd) | 1.5.7 | BSD-3-Clause (dual-licensed with GPL-2.0; used under BSD) | Yes (decompression; compression editor only) | Asset pack compression |

The editor (not exported games) embeds these fonts, committed as release files with their license texts in
`StrataEditor/Resources/Fonts/`:

| Font | Version | License | Files | Purpose |
| --- | --- | --- | --- | --- |
| [Inter](https://github.com/rsms/inter) by The Inter Project Authors | 4.1 | SIL Open Font License 1.1 (`Inter-OFL.txt`) | `Inter-Regular.ttf`, `Inter-SemiBold.ttf` (from `Inter-4.1.zip`, `extras/ttf/`) | UI text and headers |
| [JetBrains Mono](https://github.com/JetBrains/JetBrainsMono) by The JetBrains Mono Project Authors | 2.304 | SIL Open Font License 1.1 (`JetBrainsMono-OFL.txt`) | `JetBrainsMono-Regular.ttf` (from `JetBrainsMono-2.304.zip`, `fonts/ttf/`) | Logs, IDs and numbers |
| [Lucide](https://github.com/lucide-icons/lucide) by Lucide Icons and Contributors | 1.47.0 | ISC; icons derived from [Feather](https://github.com/feathericons/feather) also MIT (Cole Bemis), see `Lucide-LICENSE.txt` | `Lucide.ttf`, `Lucide-codepoints.json` (from `lucide-font-1.47.0.zip`) | Icons |

The engine embeds the font [Roboto Medium](https://fonts.google.com/specimen/Roboto) by Christian Robertson
(Apache License 2.0, https://www.apache.org/licenses/LICENSE-2.0) as the default font of text rendering. It is
compiled in from the copy that Dear ImGui distributes (`Strata/vendor/imgui/misc/fonts/Roboto-Medium.ttf`) and ships in
every game.

## Scripts under another license

The scripts Strata runs inside the person's Blender, in `Blender/` beside the editor (and `Tools/CheckBlender.py` in the
repository, which checks them), are Strata's own work under the GNU General Public License, version 3 or later
(`GPL-3.0-or-later`), as Blender asks of scripts that use its Python interface. Their folder holds the license's text
(`Blender/LICENSE`) and their source. The rest of Strata starts Blender as a separate program and exchanges files with it;
exported games hold none of these scripts.

## Code derived from other projects

Code that Strata copied, ported or adapted from open-source projects that are not submodules, each under its permissive
license (Docs/DeveloperGuide.md, "Working with third-party code"). Each project gets a row of a table here (project,
version, license, Strata's files, what was derived) and its license's full text below the table.

| Project | Version | License | Strata's files | What was derived |
| --- | --- | --- | --- | --- |
| [radiance-cascades-lab](https://github.com/dequevedo/radiance-cascades-lab) | as of 2026-11-03 | MIT | `Strata/shaders/Include/Voxelize.slang`, `Include/GIMarch.slang`, `Include/GIProbes.slang`, `Include/GIField.slang`, `Strata/shaders/GI/VoxelTriangles.comp.slang`, `VoxelFill.comp.slang`, `VoxelFinalize.comp.slang`, `VoxelInject.comp.slang`, `CascadeMarch.comp.slang`, `ProbeWeights.comp.slang`, `FieldReduce.comp.slang`, `VoxelMovers.comp.slang` | Akenine-Moller's triangle-box test in its form, the winding steps along columns and their fill, the emission's coverage (from `src/rc/shaders/voxelize_mesh.comp`, `fill_solid.comp`); the march through soft occupancy with its gain (2.5) and the facing weight `smoothstep(-0.15, 0.25, ...)` of a surface the ray meets, and the merge's mean of the four parent directions a ray covers (`cascade3d.comp`); the sun's march starting off the surface along its normal (`inject.comp`, as an idea: the walk through exact voxels is Strata's); the probes' merge weights (`probe_weights.comp`); the forward gather's eight probes weighted by visibility and facing, with a second pass when none is visible (`gather3d.comp`); the ambient cube of cascade 0's probes (`ambient.comp`); a coverage per voxel for moving boxes, written where it is more than the voxel holds (`voxelize_boxes.comp`, as an idea: the analytic weights, the bricks and the backup are Strata's) |
| [ltc_code](https://github.com/selfshadow/ltc_code) | 31e5e96b | BSD 2-Clause with a third condition: a reference to the paper | `Strata/src/Strata/Renderer/LTCTable.inl` (written by `Tools/ConvertLTCTable.py`), `Strata/src/Strata/Renderer/AreaLights.h`, `AreaLights.cpp`, `Strata/shaders/Include/AreaLights.slang` | The fitted tables of linearly transformed cosines, value for value (`fit/results/ltc.js`: the lobes' inverse transforms, their magnitude and Fresnel term, the form factor of a sphere the horizon clips), with the layout `fit/fitLTC.cpp` packs them in; the shading of a rectangle with them, ported to C++ and to the forward pass's Slang (`webgl/shaders/ltc/ltc_quad.fs`: the frame and transform of the lobe, the edge integral with its rational fit, the vector form factor and its horizon term from the sphere's table). The paper: Eric Heitz, Jonathan Dupuy, Stephen Hill and David Neubelt, "Real-Time Polygonal-Light Shading with Linearly Transformed Cosines", ACM Transactions on Graphics (Proceedings of ACM SIGGRAPH 2016) 35(4), 2016, https://eheitzresearch.wordpress.com/415-2/ |
| [Esoterica](https://github.com/BobbyAnguelov/Esoterica) | c99a946 | MIT | `Strata/src/Strata/Animation/SyncTrack.h`, `SyncTrack.cpp`, `Strata/src/Strata/Animation/Graph/AnimationGraphTypes.h`, `AnimationGraphTypes.cpp`, `GraphNode.h`, `GraphNode.cpp`, `GraphContext.h`, `SampledEvents.h`, `PoseTask.h`, `PoseTask.cpp`, `AnimationGraphDefinition.h`, `AnimationGraphDefinition.cpp`, `AnimationGraphInstance.h`, `AnimationGraphInstance.cpp`, `AnimationGraphBinding.h`, `AnimationGraphBinding.cpp`, `BoneMaskTask.h`, `BoneMaskTask.cpp`, `ClipNode.h`, `ClipNode.cpp`, `ClipReferenceNode.h`, `SampleTask.h`, `SampleTask.cpp`, `BlendTasks.h`, `BlendTasks.cpp`, `ZeroPoseNode.h`, `ZeroPoseNode.cpp`, `ParameterNodes.h`, `ParameterNodes.cpp`, `StateMachineNode.h`, `StateMachineNode.cpp`, `StateConditionNodes.h`, `StateConditionNodes.cpp`, `EventConditionNodes.h`, `EventConditionNodes.cpp`, `ConstValueNodes.h`, `ConstValueNodes.cpp`, `BoolNodes.h`, `BoolNodes.cpp`, `FloatNodes.h`, `FloatNodes.cpp`, `IDNodes.h`, `IDNodes.cpp`, `VectorNodes.h`, `VectorNodes.cpp`, `Easing.h`, `CachedPose.h`, `CachedPose.cpp`, `SampledEvents.cpp`, `PoseNodeResults.h`, `PoseNodeResults.cpp`, `Strata/src/Strata/Animation/AnimationEventTypes.h`, `AnimationBlender.h`, `AnimationBlender.cpp`, `RootMotion.cpp` (average linear velocity), `Strata/src/Strata/Animation/Graph/Blend1DNode.h`, `Blend1DNode.cpp`, `Blend2DNode.h`, `Blend2DNode.cpp`, `BlendSpace2D.h`, `BlendSpace2D.cpp` (the weights; the triangulation is Strata's), `LayerNodes.h`, `LayerNodes.cpp`, `BoneMaskNodes.h`, `BoneMaskNodes.cpp`, `SpeedScaleNodes.h`, `SpeedScaleNodes.cpp`, `SelectorNodes.h`, `SelectorNodes.cpp`, `PoseNodeHelpers.h`, `PoseNodeHelpers.cpp`, `Strata/src/Strata/Animation/IK/TwoBoneIK.h`, `TwoBoneIK.cpp`, `Strata/src/Strata/Animation/Graph/TwoBoneIKNode.h`, `TwoBoneIKNode.cpp`, `FootIKNode.h`, `FootIKNode.cpp` | The animation graph's runtime shapes, ported into Strata's style: sync tracks with their event markers, sync times, update ranges, blended tracks by the least common multiple of event counts and start-event offsets (`Code/Engine/Animation/AnimationSyncTrack.*`); graph value types (`Graph/Animation_RuntimeGraph_ValueTypes.*`); pose and value nodes with reference-counted initialization, per-update activity and value caching (`Graph/Animation_RuntimeGraph_Node.*`); the graph context with its branch state (`Graph/Animation_RuntimeGraph_Context.h`); sampled events and their ranges (`Graph/Animation_RuntimeGraph_SampledEvents.h`); pose tasks with dependencies, update stages and pose buffer transfers (`TaskSystem/Animation_PoseTask.h`); the compiled definition's node layout in one aligned instance block (`Graph/Animation_RuntimeGraph_Definition.h`, `Code/EngineTools/Animation/ToolsGraph/Animation_ToolsGraph_Compilation.h`); the graph instance (`Graph/Animation_RuntimeGraph_Instance.*`); bone mask feathering (`AnimationBoneMask.cpp`) and bone mask task lists (`TaskSystem/Animation_BoneMaskTask.*`); foot and transition event types (`Events/AnimationEvent_Foot.h`, `AnimationEvent_Transition.h`); the clip reference node and the clip node with its event sampling, reversal and time reset (`Graph/Nodes/Animation_RuntimeGraphNode_AnimationClip.*`), a clip's average linear velocity (`Code/EngineTools/Animation/ResourceCompilers/ResourceCompiler_AnimationClip.cpp`), the sample, blend and default pose tasks (`TaskSystem/Tasks/Animation_Task_Sample.*`, `Animation_Task_Blend.*`, `Animation_Task_DefaultPose.*`), the control parameter nodes (`Graph/Nodes/Animation_RuntimeGraphNode_Parameters.*`), the constant, bool, float and ID value nodes (`Graph/Nodes/Animation_RuntimeGraphNode_ConstValues.*`, `Animation_RuntimeGraphNode_Bools.*`, `Animation_RuntimeGraphNode_Floats.*`, `Animation_RuntimeGraphNode_IDs.*`) and the vector info, create and negate nodes (`Graph/Nodes/Animation_RuntimeGraphNode_Vectors.*`, the info angles from `Code/Base/Math/MathUtils.h`) with the easing curves (`Code/Base/Math/Easing.h`), cached poses (`TaskSystem/Tasks/Animation_Task_CachedPose.*`, `TaskSystem/Animation_TaskPosePool.*`), sampled event weights, branches, queries and tracking (`Graph/Animation_RuntimeGraph_SampledEvents.*`), root motion and event blending in blend nodes (`Graph/Nodes/Animation_RuntimeGraphNode_Blend1D.cpp`, `Animation_RuntimeGraphNode_Transition.cpp`) and the blender's parent-space, additive and model-space blends (`AnimationBlender.*`), the state machine with its states, transitions (time matching, easing, interruption, bone mask starts) and transition order (`Graph/Nodes/Animation_RuntimeGraphNode_StateMachine.*`, `Animation_RuntimeGraphNode_State.*`, `Animation_RuntimeGraphNode_Transition.*`, `Code/EngineTools/Animation/ToolsGraph/Nodes/Animation_ToolsGraphNode_StateMachine.cpp`, `Animation_ToolsGraphNode_Transition.h`) and the state and event condition nodes (`Graph/Nodes/Animation_RuntimeGraphNode_StateConditions.*`, `Animation_RuntimeGraphNode_Events.*`); the 1D, velocity and 2D blend nodes with their parameterization and blend-space weights (`Graph/Nodes/Animation_RuntimeGraphNode_Blend1D.*`, `Animation_RuntimeGraphNode_Blend2D.*`), the layer blend (`Animation_RuntimeGraphNode_Layers.*`), the bone mask nodes (`Animation_RuntimeGraphNode_BoneMasks.*`), the speed scale nodes (`Animation_RuntimeGraphNode_SpeedScale.*`, `Animation_RuntimeGraphNode_Passthrough.*`), the selectors and clip selectors (`Animation_RuntimeGraphNode_Selector.*`) and the blend weighting of sampled events (`Animation_RuntimeGraph_SampledEvents.cpp`); the analytic two-bone IK solver (`IK/TwoBoneIK.*`, `IK/IK.h`), the two-bone and foot IK nodes and tasks (`Graph/Nodes/Animation_RuntimeGraphNode_{TwoBoneIK,FootIK}.*`, `TaskSystem/Tasks/Animation_Task_{TwoBoneIK,FootIK}.*`), targets (`AnimationTarget.*`) and the blend weight (`Base/Math/BlendWeight.*`) |
| [Esoterica](https://github.com/BobbyAnguelov/Esoterica) | c99a946 | MIT | `Strata/src/Strata/Animation/AnimationClipSetup.h`, `AnimationClipSetup.cpp`, `AnimationClipSetupSource.cpp`, `AnimationClipEventList.h`, `AnimationClipEventList.cpp` | Clip setups: the clip descriptor's events and options (`Code/EngineTools/Animation/ResourceDescriptors/ResourceDescriptor_AnimationClip.*`), typed event tracks with immediate and duration items (`Code/EngineTools/Animation/Events/AnimationEventTracks.*`, `Code/EngineTools/Timeline/Timeline.h`), foot phase and transition rule names (`Code/Engine/Animation/Events/AnimationEvent_Foot.cpp`, `AnimationEvent_Transition.cpp`), the sync track from the marked track and event clamping (`Code/EngineTools/Animation/ResourceCompilers/ResourceCompiler_AnimationClip.cpp`), event sampling (`Code/Engine/Animation/AnimationClip.cpp` `GetEventsForRange`, `Graph/Nodes/Animation_RuntimeGraphNode_AnimationClip.cpp` `SampleEvents`) |
| [Esoterica](https://github.com/BobbyAnguelov/Esoterica) | c99a946 | MIT | `StrataEditor/src/UI/Timeline.h`, `Timeline.cpp`, `StrataEditor/src/Panels/ClipTimelinePanel.h`, `ClipTimelinePanel.cpp`, `StrataEditor/src/Editor/Commands/ClipCommands.cpp` | The clip timeline editor, ported onto Strata's widget kit and commands: the timeline widget with its playback controls, ruler, playhead, zoom, track lanes and item move and resize modes (`Code/EngineTools/Timeline/TimelineEditor.*`, `Timeline.cpp`); the event tracks' items, colors and context menus, filling gaps (`Timeline.cpp` `FillGapsForDurationItems`, also in the `clip.setSyncTrack` command) and the sync track flag (`Code/EngineTools/Animation/Events/AnimationEventTimeline.cpp`, `AnimationEventTracks.cpp`); the clip editor's timeline and preview (`Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationClip.cpp`) |
| [Esoterica](https://github.com/BobbyAnguelov/Esoterica) | c99a946 | MIT | `StrataEditor/src/Editor/AnimationGraphEdit.h`, `AnimationGraphEdit.cpp`, `AnimationGraphNavigation.h`, `AnimationGraphNavigation.cpp`, `AnimationGraphValidation.h`, `AnimationGraphValidation.cpp`, `StrataEditor/src/UI/AnimationGraphCanvas.h`, `AnimationGraphCanvas.cpp`, `AnimationStateMachineCanvas.h`, `AnimationStateMachineCanvas.cpp`, `AnimationGraphEditor.h`, `AnimationGraphEditor.cpp`, `AnimationGraphViews.h`, `AnimationGraphViews.cpp`, `AnimationBoneMaskView.h`, `AnimationBoneMaskView.cpp` | The animation graph editor, ported into Strata's style: the link rules of flow graphs (no self links, equal types, no cycles, an input's link replaced, pose outputs feeding one input) and the transition rules of state machine graphs (`Code/EngineTools/NodeGraph/NodeGraph_FlowGraph.cpp`, `NodeGraph_StateMachineGraph.cpp`); the node view's grid, panning, zoom around the mouse, bezier links, pin and link hit tests, selection, box selection, node and link drags, context menus, comment boxes that move the nodes inside them and copy and paste, and the state machine view's states, entry state, transition arrows, transition drags and double clicks into child graphs (`NodeGraph_View.cpp`); the graph editor's navigation bar, navigation to nodes, control parameter preview values and renames that rename their uses, property grid and compilation log (`Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp`); the bone mask editor's weight tree, feathering toggles and weight colors (`ResourceEditor_Skeleton.cpp`) |
| [Esoterica](https://github.com/BobbyAnguelov/Esoterica) | c99a946 | MIT | `Strata/src/Strata/Animation/Graph/AnimationGraphDebug.h`, `AnimationGraphDebug.cpp`, `StrataEditor/src/Editor/AnimationDebugger.h`, `AnimationDebugger.cpp`, `StrataEditor/src/UI/AnimationGraphDebuggerView.h`, `AnimationGraphDebuggerView.cpp` | The animation graph debugger, ported into Strata's style: the graph recording's ring of updates with their parameters and node states (`Code/Engine/Animation/Graph/Animation_RuntimeGraph_Recording.*`); what a debug view shows of an update: active nodes, pose tasks and sampled events (`Code/Engine/Animation/Debug/DebugView_Animation.cpp`); the graph editor's debug target, debugger window and recorder (`Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp`) and debug information found by the document's ids (`Code/EngineTools/Animation/ToolsGraph/Animation_ToolsGraph_UserContext.h`) |
| [Esoterica](https://github.com/BobbyAnguelov/Esoterica) | c99a946 | MIT | `Strata/src/Strata/Math/FloatCurve.h`, `FloatCurve.cpp` | The particle effects' curves: piecewise cubic Hermite segments with free or locked tangents, their evaluation, editing and sorting (`Code/Base/Math/FloatCurve.*`) and the Hermite spline (`Code/Base/Math/Curves.h`, `CubicHermite::GetPoint`) |
| [Esoterica](https://github.com/BobbyAnguelov/Esoterica) | c99a946 | MIT | `StrataEditor/src/UI/CurveEditor.h`, `CurveEditor.cpp` | The effect editor's curve editor, ported onto Strata's theme, font-relative sizes and keymap: the canvas with its grid and legend, framing the curve, panning and zooming around the mouse (time or values alone with a modifier), point handles dragged within the view, in and out tangent handles locked to their half of the point (slopes from the handle's direction), free and locked tangents, the point and canvas context menus (`Code/Base/Imgui/ImguiCurveEditor.h`, `ImguiCurveEditor.cpp`) |
| [FidelityFX Parallel Sort](https://github.com/GPUOpen-Effects/FidelityFX-ParallelSort) | 0c539948 | MIT | `Strata/shaders/VFX/Sort.comp.slang`, `Strata/src/Strata/VFX/ParticleSort.h`, `ParticleSort.cpp` | The particles' depth sort: the stable 4-bit radix sort's kernels (count, reduce, scan, scan-add, scatter), their table sizes and the indirect setup, ported from `ffx-parallelsort/FFX_ParallelSort.h` and `sample/src/Common/shaders/ParallelSortCS.hlsl` with group-shared scans in place of wave intrinsics |
| [XeGTAO](https://github.com/GameTechDev/XeGTAO) | a5b1686c | MIT | `Strata/shaders/Effects/AODepthMips.comp.slang`, `GTAO.comp.slang` | The levels of the depth that ambient occlusion's far samples read: the average of the depths near the farthest of four, faded over the effect's radius, and several levels written by one dispatch through group-shared memory (`Source/Rendering/Shaders/XeGTAO.hlsli`, `XeGTAO_DepthMIPFilter` and `XeGTAO_PrefilterDepths16x16`; averaging device depths and keeping background are Strata's), and the level chosen by the logarithm of a sample's distance on screen less an offset (`XeGTAO_MainPass`) |

radiance-cascades-lab:

```
MIT License

Copyright (c) 2026 Daniel Quevedo

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

ltc_code:

```
Copyright (c) 2017, Eric Heitz, Jonathan Dupuy, Stephen Hill and David Neubelt.
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

* If you use (or adapt) the source code in your own work, please include a
  reference to the paper:

  Real-Time Polygonal-Light Shading with Linearly Transformed Cosines.
  Eric Heitz, Jonathan Dupuy, Stephen Hill and David Neubelt.
  ACM Transactions on Graphics (Proceedings of ACM SIGGRAPH 2016) 35(4), 2016.
  Project page: https://eheitzresearch.wordpress.com/415-2/

* Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.

* Redistributions in binary form must reproduce the above copyright notice,
  this list of conditions and the following disclaimer in the documentation
  and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

Esoterica:

```
MIT License

Copyright (c) 2022-2024 Bobby Anguelov

Copyright (c) 2024-2026 Bobby Anguelov and Kirill Bazhenov

Additional contributions by: Nikita Krupitskas

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

FidelityFX Parallel Sort:

```
Copyright (c) 2020-2021 Advanced Micro Devices, Inc. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

XeGTAO:

```
MIT License

Copyright (C) 2016-2021, Intel Corporation

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Sample assets

The sample projects under `Samples/` (and the games exported from them) use the asset packs below. Each sample's
`CREDITS.md` lists which of its files come from which pack, what was changed, and the files made for Strata. CC0 packs
are in the public domain; CC-BY packs ask for the attribution given here, which every game made from them must show.

| Sample | Pack | Source | Author | License | Attribution |
| --- | --- | --- | --- | --- | --- |
| Physics Playground | ambientCG Tiles101, Bricks076C, Planks037B, Concrete034, Plastic010, Metal032 | https://ambientcg.com/view?id=Tiles101, https://ambientcg.com/view?id=Bricks076C, https://ambientcg.com/view?id=Planks037B, https://ambientcg.com/view?id=Concrete034, https://ambientcg.com/view?id=Plastic010, https://ambientcg.com/view?id=Metal032 | ambientCG | CC0 1.0 | |
| Physics Playground | Kenney Impact Sounds, Interface Sounds, UI Pack, Kenney Fonts | https://kenney.nl/assets/impact-sounds, https://kenney.nl/assets/interface-sounds, https://kenney.nl/assets/ui-pack, https://kenney.nl/assets/kenney-fonts | Kenney | CC0 1.0 | |
| Open World | Kenney Nature Kit, Kenney Fonts | https://kenney.nl/assets/nature-kit, https://kenney.nl/assets/kenney-fonts | Kenney | CC0 1.0 | |
| Open World | Khronos glTF Sample Assets: Fox | https://github.com/KhronosGroup/glTF-Sample-Assets/tree/edc7c9e67c639d230715049ee31f9a96a6babbbe/Models/Fox | PixelMannen; tomkranis; @AsoboStudio and @scurest | CC0 1.0 (model); CC BY 4.0 (rigging, animation, glTF conversion) | Fox: model by PixelMannen (CC0 1.0); rigging and animation by tomkranis (CC BY 4.0), © 2014, tomkranis; glTF conversion by @AsoboStudio and @scurest (CC BY 4.0), © 2017, @AsoboStudio and @scurest |
| First Person Kit | Poly Haven Concrete Wall 008, Concrete Floor 02, Wooden Planks, Wooden Crate 02, Barrel 03, Hanging Industrial Lamp | https://polyhaven.com/a/concrete_wall_008, https://polyhaven.com/a/concrete_floor_02, https://polyhaven.com/a/wooden_planks, https://polyhaven.com/a/wooden_crate_02, https://polyhaven.com/a/barrel_03, https://polyhaven.com/a/hanging_industrial_lamp | Dario Barresi and Charlotte Baglioni; Rob Tuytel; James Ray Cock and Jurita Burger; Serhii Khromov; Kuutti Siitonen | CC0 1.0 | |
| First Person Kit | Kenney Impact Sounds, UI Pack | https://kenney.nl/assets/impact-sounds, https://kenney.nl/assets/ui-pack | Kenney | CC0 1.0 | |
| Third-Person Adventure | three.js example models: RobotExpressive | https://github.com/mrdoob/three.js/blob/f67dcda032208b367f5965bbd835c16f839909c8/examples/models/gltf/RobotExpressive/RobotExpressive.glb | Tomás Laulhé (Quaternius); modifications by Don McCurdy | CC0 1.0 | |
| Third-Person Adventure | Kenney Platformer Kit, Impact Sounds, Interface Sounds, UI Pack, Kenney Fonts | https://kenney.nl/assets/platformer-kit, https://kenney.nl/assets/impact-sounds, https://kenney.nl/assets/interface-sounds, https://kenney.nl/assets/ui-pack, https://kenney.nl/assets/kenney-fonts | Kenney | CC0 1.0 | |
| Third-Person Adventure | Poly Haven: Kloofendal 48d Partly Cloudy (Pure Sky) | https://polyhaven.com/a/kloofendal_48d_partly_cloudy_puresky | Greg Zaal; sky edits by Jarod Guest | CC0 1.0 | |
| High Desert Outpost | Poly Haven: 22 scans (rocky_terrain_02, dry_ground_01, asphalt_02, brown_mud_03, beige_wall_001, weathered_brown_planks, rusty_painted_metal, green_metal_rust, rusty_corrugated_iron, rusty_metal_03, namaqualand_boulder_02, namaqualand_boulder_03, namaqualand_cliff_01, dry_branches_medium_01, barrel_03, Barrel_01, Barrel_02, stone_fire_pit, Lantern_01, old_tyre, covered_car, ladder_sectioned_01) | https://polyhaven.com/a/rocky_terrain_02, https://polyhaven.com/a/dry_ground_01, https://polyhaven.com/a/asphalt_02, https://polyhaven.com/a/brown_mud_03, https://polyhaven.com/a/beige_wall_001, https://polyhaven.com/a/weathered_brown_planks, https://polyhaven.com/a/rusty_painted_metal, https://polyhaven.com/a/green_metal_rust, https://polyhaven.com/a/rusty_corrugated_iron, https://polyhaven.com/a/rusty_metal_03, https://polyhaven.com/a/namaqualand_boulder_02, https://polyhaven.com/a/namaqualand_boulder_03, https://polyhaven.com/a/namaqualand_cliff_01, https://polyhaven.com/a/dry_branches_medium_01, https://polyhaven.com/a/barrel_03, https://polyhaven.com/a/Barrel_01, https://polyhaven.com/a/Barrel_02, https://polyhaven.com/a/stone_fire_pit, https://polyhaven.com/a/Lantern_01, https://polyhaven.com/a/old_tyre, https://polyhaven.com/a/covered_car, https://polyhaven.com/a/ladder_sectioned_01 | Amal Kumar, Rob Tuytel, Dimitrios Savva, Rico Cilliers, Charlotte Baglioni, Greg Zaal, Jenelle van Heerden, Dario Barresi, Serhii Khromov, Jorge Camacho, Sebastian Platen, Rajil Jose Macatangay, MP | CC0 1.0 | |
