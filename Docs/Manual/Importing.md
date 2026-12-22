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
instances are, not the model's contents.

**Do this only with the tool, and the file, the model was made from** (your own `.blend`, for a model you made in
Blender). A model you downloaded, or one that came with a sample, was written by another program: importing it into
Blender and exporting it over itself damages it, without a message (see below).

The Asset tab's **Reimport** does the same by hand (a model's, a texture's or a sound's). Documents Strata writes itself
(materials, scenes, prefabs, animation controllers) are not imported from another file, so they have no Reimport: they
reload when they change.

### Do not export from Blender over a model Blender did not make

Two things go wrong when a character such as the Third-Person sample's robot goes through Blender with the settings
Blender starts with, and comes back over its own file:

- **The animations it had come back wrong.** Blender's import guesses a new rest pose for the bones. The character then
  sinks into the ground and holds its arms out, in every clip, also those you never touched.
- **Its parts can swap places** (a hand where the foot was). Blender writes the meshes in an order of its own, and a
  character whose parts are entities of the scene, as the sample's robot is, finds its meshes by their order in the
  file.

To add an animation to such a character, leave its file alone and bring the animation in as a file of its own. Clips
find their joints by name, so it plays on the character like the clips it came with:

1. In Blender, start with an empty file and choose File, Import, glTF 2.0. Before you import, turn **Guess Original
   Bind Pose** off (under Bones & Skin).
2. Select the armature, make a new action in the Action Editor, name it (`StrafeLeft`) and pose it.
3. Select the armature and nothing else, and choose File, Export, glTF 2.0. Turn on **Selected Objects** (under
   Include) and **Set All glTF Animation Starting at 0** (under Animation, Rest & Ranges; without it, a clip keyed from
   frame 1 waits a frame each time it starts over).
4. Save it **under a new name** beside the character (`RobotStrafe.glb`), never over the character's file.
5. In Strata, pick the clip under the new file (`RobotStrafe.glb`, `StrafeLeft`) in a Clip node or a clip setup. The
   new file also holds copies of the clips the character had: ignore them, and do not place it in the scene (it has
   bones and no meshes).

Later changes go the same way: export over `RobotStrafe.glb`, and everything that plays the clip plays the new version.

### If you already exported over it

Put the original file back in the place of the damaged one: from version control, from the archive it came in or, for a
sample's model, from a new copy of the sample. The animations are then as they were, and so is a character whose parts
are entities of the scene, such as the sample's robot: the `.meta` file beside the model, which holds what scenes and
graphs refer to, did not change.

A character you dragged in from the Content Browser, still linked to its model, can keep parts in wrong places. If you
have not saved the scene since the damage, open it again without saving. If you have, delete the character and place the
model again.

A clip you made on the damaged character is still in your `.blend`. To bring it in:

1. Open that file and select every key of the clip in the Action Editor (A). Make the keys linear (T, Linear): with
   curved keys Blender can export a bone turned the wrong way for a moment.
2. Select the armature and export as in step 3 above with one more change: turn **Sampling Animations** off (under
   Animation). Then the file holds only the bones you keyed, and they come out right. With it on, the clip also carries
   the wrong rest pose of all the others.
3. Save it under a new name, as in step 4 above. Where a clip setup or a graph played the old clip, pick the one from
   the new file.

## Import settings

A model's Asset tab lists its import settings (Scale, levels of detail, texture size and compression, materials,
cameras and lights); **Apply** imports it again with them. `asset.info` lists the same settings with their ranges, and
`asset.setImportSettings` changes them.
