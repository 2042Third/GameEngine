# Importing models

Strata reads models as glTF 2.0 (`.gltf` with its buffers and images, or one `.glb` file), the format Blender, Maya,
3ds Max and most other tools export. This guide is for people bringing models into a project in the editor;
[DeveloperGuide.md](../DeveloperGuide.md) ("Asset pipeline", "Importers") explains how imports work inside the engine.

## Bring a model in

Drag the file from your file manager into a folder of the Content Browser, or into the Scene view. The editor copies it
into the project (a `.gltf` model with the buffers and images it reads, in a folder named after it) and imports it in the
background: you can keep working while it imports. Agents and scripts do the same with `asset.import {file}`, which
answers once the import is done.

The model becomes an asset you place as often as you like: drag it from the Content Browser into the Scene view, or
use **Add to Scene** in its Asset tab. Each placed model is an instance that follows the model's file (see
[Prefabs.md](Prefabs.md)).

## Units and axes

A unit in Strata is one metre, and up is +Y, as in glTF itself. A model exported to glTF in metres comes in at its size
and standing up:

- **Blender:** keep the scene's Unit Scale at 1.0 (Scene Properties, Units) and export with File, Export, glTF 2.0,
  leaving **+Y Up** on (Blender works with Z up; the exporter turns the model so that it stands in glTF's +Y up).
  Apply the objects' scale (Ctrl+A, Scale) before exporting, so that what you see is what is exported. A 2 m tall box in
  Blender is 2 m tall in Strata.
- **Other tools:** export in metres. A tool that works in centimetres (Maya and 3ds Max by default) writes its models a
  hundred times too large unless the exporter converts them.

### When the size is wrong

After an import, the editor measures the model. When its longest side is over 50 m or under 1 cm, the size most likely
comes from a mistake of units, and the editor says so:

- `asset.import` and `asset.info` list a warning with the model's size and the import Scale that fixes it
  (`suggestedScale`). An import of many models checks the first 16.
- Files dragged onto the Content Browser: the warning goes to the Console, a notification names it, and the model's
  Asset tab comes to the front.
- The model's Asset tab shows its size at its top, the warning under it, and a **Set Scale to 0.01** button (for a model
  authored in centimetres) or **Set Scale to 100** (for one scaled down on export). The button imports the model again
  with that Scale (its import settings, `asset.setImportSettings {"Scale": 0.01}`). Where that Scale would be beyond what
  the importer takes (0.0001 to 10000), there is no button: fix the size in the file.

The Asset tab shows every model's size (width, height and depth). The import Scale is baked into the
model's meshes, node positions, skeleton and animations; each instance's root keeps a scale of 1, so instances already
placed take the new size at once. A model that is meant to be that large (a mountain range, a city block) can keep its
size: the warning changes nothing.

### Leave parts of a model out

Character packs often ship a figure holding every weapon and shield it can carry. The model's import settings list its
parts under **Parts**: clear a part's box, then Apply, and the model is imported without it (and without the meshes only
it draws). The Size row under **Scale** shows the model's width, height and depth; parts you clear change it once you
Apply (it says "parts: after Apply" until then). A name that is wrong in a list (`*_Sheild`), or a list that leaves every
part out, shows under the parts before you Apply. Parts that share a name have no box: Exclude Nodes compares names, so
write a pattern, or clear the part above them. The boxes edit **Exclude Nodes**, which also
takes wildcards (`*Shield, 2H_*`; `*` stands for any run of characters, `?` for one, and letters match in either case);
**Include Nodes** imports only the parts named there, with what is under them. A part left out takes everything under
it with it. From the command line: `asset.modelNodes {"asset"}` lists the parts and what the settings make of them,
and `asset.setImportSettings {"asset", "settings": {"ExcludeNodes": "1H_Sword_Offhand, *_Shield"}}` applies a list.

## Change a model and export it again

Keep working on the model in your tool and export it again over the file in the project's `Assets` folder (the model's
Asset tab shows its path under its name). The editor notices the changed file, imports it again in the background, and
every instance in the open scene shows the new version. The scene does not become unsaved: it stores where its
instances are, not the model's contents. One thing stays as it was: a clip that has a version in the file beside the model
([Clips kept beside a model](#clips-kept-beside-a-model)).

**Do this only with the tool, and the file, the model was made from** (your own `.blend`, for a model you made in
Blender). A model you downloaded, or one that came with a sample, was usually written by another program: importing it
into Blender and exporting it over itself can damage it, without a message (see below).

The Asset tab's **Reimport** does the same by hand (a model's, a texture's or a sound's). Documents Strata writes itself
(materials, scenes, prefabs, animation controllers) are not imported from another file, so they have no Reimport: they
reload when they change.

### Do not export from Blender over a model you did not make

Two things go wrong when a character such as the Third-Person sample's robot goes through Blender with the settings
Blender starts with, and comes back over its own file:

- **The animations it had come back wrong.** Blender's import guesses a new rest pose for the bones. The character then
  sinks into the ground and holds its arms out, in every clip, also those you never touched.
- **Its parts can swap places** (a hand where the foot was). Blender writes the meshes in an order of its own, and a
  character whose parts are entities of the scene, as the sample's robot is, finds its meshes by their order in the
  file.

To change such a model's shape, export it under a new name and place that model instead of the old one. For a character,
turn **Guess Original Bind Pose** off when you import it, as in step 1 below.

To add or change an animation of such a character, use [Edit in Blender](#animate-a-character-in-blender), which never
touches the model's file. Without it, bring the animation in as a file of its own. Clips
find their joints by name, so it plays on the character like the clips it came with:

1. In Blender, start with a new file and choose File, Import, glTF 2.0. Before you import, turn **Guess Original Bind
   Pose** off (under Bones & Skin).
2. Select the armature and go to Pose Mode. The Action Editor shows a clip the import left there: unlink it (the X
   beside its name; the clip is not lost), then press **New**, name the action (`StrafeLeft`) and pose it. To start from
   a clip the character has, choose that clip (`Walking`) instead of unlinking and press the New Action button beside
   its name: Blender copies it, with a key on every frame. If you skip both, your new action begins as a copy of
   whatever clip was there.
3. Back in Object Mode, select the armature and nothing else, and choose File, Export, glTF 2.0. Turn on **Remember
   Export Settings** (at the top), **Selected Objects** (under Include) and **Set All glTF Animation Starting at 0**
   (under Animation, Rest & Ranges; without it, a clip keyed from frame 1 waits a frame each time it starts over).
4. Save it **under a new name** beside the character (`RobotMoves.glb`), never over the character's file. Then save the
   `.blend`: it keeps the export settings.
5. In Strata, pick the clip in a Clip node or a clip setup: type `StrafeLeft` in the picker, which shows the file beside
   each clip (`RobotMoves.glb`). The new file also holds copies of the clips the character had: ignore them, and do not
   place it in the scene (it has bones and no meshes).

Later changes go the same way: open that `.blend`, select the armature alone, export over `RobotMoves.glb`, and
everything that plays the clip plays the new version. Look at the export settings before you press the button: without
**Remember Export Settings** Blender forgets them when the file is closed, and the next export writes everything in the
`.blend`, also the cube a new file starts with.

### If you already exported over it

Put the original file back in the place of the damaged one: from version control, from the archive it came in or, for a
sample's model, from a new copy of the sample. The `.meta` file beside the model, which holds what scenes and graphs
refer to, did not change, so the animations are as they were. Whether the character's parts are too depends on how it is
in the scene. Select it and look at the top of the Inspector:

- **No prefab bar:** its parts are entities of the scene, as those of the sample's robot are. They are right again.
- **A prefab bar** (**Select**, **Open**, **Overrides**): it is still linked to its model, as a character you dragged in
  from the Content Browser is ([Prefabs.md](Prefabs.md#overrides-values-of-an-instances-own)), and can keep parts in
  wrong places. If you have not saved the scene since the damage, open it again without saving. If you have, delete the
  character and place the model again.

A clip you made on the damaged character is still in your `.blend`. Once the original model is back, choose **Use My
.blend...** in the model's menu and name that file: Strata lists the clips that differ, and **Bring In** takes yours.

Without a Blender that Strata can use (4.5 or newer), export the clip by hand:

1. Open that file, select the armature, go to Pose Mode and select every bone (A, with the pointer over the 3D view):
   the Action Editor shows only the keys of selected bones, and what it does not show stays as it is.
2. Choose the clip in the Action Editor and select every key (A, with the pointer over the Action Editor). Move them so
   that the first one is at frame 0 (G, `-1`, Enter for a clip that starts at frame 1).
3. Export as in step 3 above with one more change: turn **Sampling Animations** off (under Animation). Then the clip
   holds only the bones you keyed, and they come out right. With it on, the clip also carries the wrong rest pose of all
   the others. **Remember Export Settings** matters even more here: the next export with the settings Blender starts
   with would bring the wrong rest pose back.
4. Save it under a new name and save the `.blend`, as in step 4 above. Where a clip setup or a graph played the old
   clip, pick the one from the new file.

## Animate a character in Blender

Strata opens a character in your own Blender, ready to pose, and takes your changes back when you press Ctrl+S there. It
works for any `.glb` or `.gltf` with bones, also one you downloaded. You need Blender 4.5 or newer (**File >
Preferences... > Blender** shows the one Strata found, or lets you choose).

**A new animation:** right-click the model in the Content Browser, or the character in the scene (**Animation**), and
choose **New Animation...**. Give it a name, or say what it is for, which fills one in and offers the other side,
mirrored, for a step to one side. Choose the pose it starts in and press **Pose in Blender**. Blender opens on the new
clip in Pose Mode. Pose, press **I** to key, and **Ctrl+S**. The clip lasts one second: move its last keys in the Dope
Sheet to make it longer or shorter. The dialog then has a **Play** button for it, and the model's Asset tab says **New,
not used yet** until a scene, a graph or another asset uses the clip.

**Play** moves the character in the scene with the clip (place the model in the scene first) and turns the Scene view to
it when it is out of sight. The view says **Playing** and the clip's name: **Stop** there, or Escape in the view, ends
it.

**An existing animation:** right-click the clip in the Asset tab, the Content Browser or its node in an animation graph
and choose **Edit in Blender**. From the Clip Timeline (**Blender**) it opens at the frame you are looking at. Every
save changes the clip, also in a running game. **Go Back to the Version Before** in the clip's menu takes the last
change back; Strata keeps the last ten. Clips you add in that Blender window yourself come along with your save.
A clip from a file has a key on every frame, so a pose changed on one frame alone jerks: after the change press **Spread
This Change** in the **Strata** tab of Blender's sidebar, which fades it over the frames beside it.

**The start of a new clip from a pose:** **New Animation from This Pose...** in the Clip Timeline's **Blender** menu
starts it in the pose at the playhead.

The first time, Strata makes `<model>.blend` beside the model. It is yours from then on: Strata opens and reads it, and
never writes over it. Commit it to version control if others should go on with it. When you move the model in Strata, the
`.blend` stays where it is and the model still finds it.

**With your own file:** choose **Use My .blend...** in the same menu, also for one you made with Blender's File >
Import. Its skeleton must be the model's; if it is not, Strata names the bones that differ. Nothing changes yet: the
Asset tab lists the clips that differ, and **Bring In** takes them.

What the Asset tab may say:

- **Changes in X.blend that are not here yet:** something else than the window Strata opened wrote it. **Bring In** takes
  the changes. When Strata could not take a save, the line says why, with **Try Again**.
- **... is in the Blender file and not in the model yet:** a clip from another window or program. **Bring In** adds it,
  **Leave** keeps it out until it changes in Blender again.
- **... differs in the Blender file and was not open there:** the save would replace a clip of yours. **Bring In** or
  **Leave**.
- **... differs a little in the Blender file:** by so little that the trip through Blender may have done it. **Leave** it
  unless you made a small change yourself.
- **The file now runs at another frame rate:** say whether the clips keep their speed or play at the new one.
- **... moves the whole object, not its bones:** the keys are on the armature, in Object Mode. Press Ctrl+Tab in Blender
  for Pose Mode, pose the bones and delete that action.
- **... is no longer in the Blender file; Strata keeps it:** remove the clip here too, or keep it.
- **Blender was closed before ... was saved:** open it again, or forget the clip.
- **X.blend is gone:** the clips stay. **Make It Again** writes a new file from the model and your clips. If you moved the
  file, choose **Use My .blend...** and then **Bring In** what differs.

To look at saves before they reach the project, turn off **Every save in Blender reaches the project** in **File >
Preferences... > Blender**.

## Clips kept beside a model

A file named after a model with `.stkeys` added (`RobotExpressive.glb.stkeys`) holds the clips and clip names made for it
outside its own file. Commit it to version control with the model: it cannot be made again from the model. Moving,
renaming, deleting and restoring the model in the editor takes it along; when you copy a model with another program, copy
both files. The Content Browser does not show the file: it belongs to the model.

**A clip in this file plays instead of the model's own clip of that name, also after you export the model again.** The
model's Asset tab says where its clips come from: the Animations row counts them ("16 (2 from Blender, 1 mirrored)"), and
the list under **Clips** has those first, each marked; click a clip for its own tab, which names the file. If you change a clip in the
model and still see the old one, look there.

Right-click a clip in that list for:

- **Rename...** gives it another name without touching the model, and whatever plays the clip still does.
- **Add Mirrored Clip...** adds one with left and right swapped, which follows every change of the first.
- **Remove** takes away a clip that the file added, unless something uses it. When the model has a clip of that name
  too, it gives the model's own back.

Each is one undo step (an agent's commands: `clip.rename`, `clip.mirror`, `clip.remove`).

Deleting the `.stkeys` file removes the clips it added, and what plays them stops. Clips it had replaced or renamed are
the model's own again.

A file that holds only animations (Mixamo's **Without Skin**, clips exported alone) says "Animations only" in its Asset
tab, lists its clips there and has a film strip instead of a picture. It has nothing to place in a scene: choose its clips in
an Animator or an animation graph. They play on any character whose bones have the same names.

## Import settings

A model's Asset tab lists its import settings (Scale, levels of detail, texture size and compression, materials,
cameras and lights); **Apply** imports it again with them. `asset.info` lists the same settings with their ranges, and
`asset.setImportSettings` changes them.
