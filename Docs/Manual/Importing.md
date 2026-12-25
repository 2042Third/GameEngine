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

**Parts stay the parts they were.** What a scene shows of a model (its meshes, materials and nodes) stays the same part when
the new file lists them in another order, as Blender's exporter may do: Strata finds them by name. Rename a part without
moving it in the list, add one, or remove one, and the others stay too; a part that comes back is the one it was. Give parts
that you use in scenes names of their own. When the file's parts change, Strata writes a list of the names into the model's
`.meta` file (`PartNumbers`): commit it with the model, so that everyone else gets the same parts, and leave it there. To take
the order of the file as it is, for a model nothing uses yet, turn **Keep Parts in Place** off in its import settings.

If you moved a part below another one in a scene, it stays there when the model changes.

**Do this only with the tool, and the file, the model was made from** (your own `.blend`, for a model you made in
Blender). A model you downloaded, or one that came with a sample, was usually written by another program: importing it
into Blender and exporting it over itself can damage it (see below).

The Asset tab's **Reimport** does the same by hand (a model's, a texture's or a sound's). Documents Strata writes itself
(materials, scenes, prefabs, animation controllers) are not imported from another file, so they have no Reimport: they
reload when they change.

### Two things a new scene in Blender adds to a character

A character imported into a new scene in Blender and exported from there can bring two mistakes along. The model's Asset tab, the
Console and `asset.info` warn of both:

- **"'Cube' is a mesh beside the armature..."**: every new scene starts with a cube, and the export takes it along: it then
  stands inside the character in every scene. Delete it in Blender and export again, or write `Cube` into **Exclude Nodes** in the
  model's import settings. Any other mesh beside the armature that no bone, clip or skin moves is told the same way (up to three: a file
  with more is a scene).
- **"The clips ... end a part of a frame early"**: a new scene has 24 frames a second, and most clips you download were made at 30.
  Blender then keys them on its own frames and drops what is left after the last whole one, so a walk hitches once per
  loop. Start again in a new scene: set **Frame Rate** to 30 (Output properties, under Format) *before* you import the original file, then
  export.

### Do not export from Blender over a model you did not make

Two things go wrong when a character such as the Third-Person sample's robot goes through Blender with the settings
Blender starts with, and comes back over its own file:

- **The animations it had come back wrong.** Blender's import guesses a new rest pose for the bones. The character then
  sinks into the ground and holds its arms out, in every clip, also those you never touched. The model's Asset tab warns
  that **the rest pose of the model's bones moved**, until the original file is back. If you moved the bones yourself, in the
  file the model was made from, its clips follow the new pose and nothing is wrong: press **Reimport**, and the warning goes.
- **Its parts could swap places** (a hand where the foot was) before Strata 0.11.0, since Blender writes the meshes in an
  order of its own. Now they are found by name. Strata cannot do that for a file that was replaced before the project had
  imported it: open the project with the original once, before you export over it.

To change such a model's shape, export it under a new name and place that model instead of the old one. For a character,
turn **Guess Original Bind Pose** off when you import it, as in step 1 below.

To add or change an animation of such a character, use [Edit in Blender](AnimateInBlender.md), which never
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

Put the original file back and bring your animation in from your `.blend`:
[If you already exported over the model](AnimateInBlender.md#if-you-already-exported-over-the-model).

## Clips kept beside a model

A file named after a model with `.stkeys` added (`RobotExpressive.glb.stkeys`) holds the clips and clip names made for it
outside its own file. Commit it to version control with the model: it cannot be made again from the model. Moving,
renaming, deleting and restoring the model in the editor takes it along; when you copy a model with another program, copy
both files. The Content Browser does not show the file: it belongs to the model.

**A clip in this file plays instead of the model's own clip of that name, also after you export the model again.** The
model's Asset tab says where its clips come from: the Animations row counts them ("17 (1 from Blender, 1 drafted, 1 mirrored)"), and
the list under **Clips** has those first, each marked; click a clip for its own tab, which names the file. If you change a clip in the
model and still see the old one, look there.

Right-click a clip in that list for:

- **Rename...** gives it another name without touching the model, and whatever plays the clip still does.
- **Add Mirrored Clip...** adds one with left and right swapped, which follows every change of the first.
- **Change the Draft...** (a step that Strata drafted from the walk) changes the length of its steps and how far it turns.
- **Remove** takes away a clip that the file added, unless something uses it or another clip is made from it. When the model has a clip of that name
  too, it gives the model's own back.

Each is one undo step (an agent's commands: `clip.rename`, `clip.mirror`, `clip.derive`, `clip.remove`).

Deleting the `.stkeys` file removes the clips it added, and what plays them stops. Clips it had replaced or renamed are
the model's own again.

A file that holds only animations (Mixamo's **Without Skin**, clips exported alone) says "Animations only" in its Asset
tab, lists its clips there and has a film strip instead of a picture. It has nothing to place in a scene: choose its clips in
an Animator or an animation graph. They play on any character whose bones have the same names.

## Import settings

A model's Asset tab lists its import settings (Scale, levels of detail, texture size and compression, materials,
cameras and lights); **Apply** imports it again with them. `asset.info` lists the same settings with their ranges, and
`asset.setImportSettings` changes them.

Each Apply is one step of the undo history: **Ctrl+Z** puts the settings back and imports the file again in the background, also
while the game plays. When the settings were changed in the meantime by something this history does not hold (another program
or a version control update wrote the `.meta` file, or you changed them while editing a prefab), the undo changes nothing, a
message says which setting differs, and that step leaves the history: the next Ctrl+Z takes back the step before it.

Two groups of them are about a character's clips. **Clip Steps** measures when the feet of the model's own walks and runs land, so that they
keep in step with other clips and raise `Footstep` events. New files have it on; a model your project had before Strata 0.11.0 has it
off until you turn it on. **Left Foot** and **Right Foot** say which bones are the feet when the bones' names do not
tell ([Clips and their events](Animation.md#clips-and-their-events)).
