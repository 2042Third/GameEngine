# Prefabs

A *prefab* is a group of entities saved as an asset (`.stprefab`) that you place in scenes as many times as you like.
Each placed copy is an *instance*: it stays linked to its prefab, so a change of the prefab reaches every instance, while
each instance can still keep values of its own. Imported models (glTF) are placed the same way and stay linked to their
import. This guide is for people working in the editor; [Architecture.md](../Architecture.md) (Editor, "Prefab
instances") explains how the engine keeps instances in step.

## Make a prefab

Select the entities in the Hierarchy and drag them into a folder of the Content Browser, or right-click them and choose
**Create Prefab** (it goes to the project's `Prefabs` folder). The entities become the prefab's first instance (they keep
their place in the scene).

Prefabs do not nest yet. When the entities hold a placed copy of another prefab or of a model (a group with a Crate in
it, or a barrel imported from Blender), the new prefab holds its own copy, which later changes to the Crate (or a new
export of the barrel) no longer reach, so the editor asks first: "'Corner / Crate (1)' is a placed copy of the prefab
Crate. The new prefab Prefabs/Corner will hold its own copy, which later changes to Crate will not reach. Make it
anyway?" A room full of props is counted ("The entities hold 80 placed copies of the prefab Crate and 2 of the model
barrel.glb...") rather than listed. **Make It Anyway** (for models alone, **Make Prefab**: that is how a prefab of a
model is made) makes it; **Cancel** (or Escape) makes nothing. Edit > Undo removes the new prefab and links the copies
again.

## Place instances

Drag the prefab from the Content Browser into the Scene view: while you drag, a box shows where it will land, resting on
the surface under the pointer, and a label beside the pointer names the surface ("Crate on 'Ground'"). Where nothing is
under the pointer the box is dimmed: the prefab would land on the grid (the ground plane at height 0, up to 500 m away),
or in front of the camera when the grid is farther than that. Release to place it (one undo step); press **Escape** to
cancel the drag. The toolbar's **Snap** puts it on the grid step along the surface and **Ctrl** inverts it, as for the
gizmo. With **Game camera** on, the drop goes where the scene's camera sees the pointer. Models and meshes (a model's
mesh, or a built-in one) are dropped the same way; a mesh becomes an entity with a Mesh Renderer. Drag a material onto a
mesh to give it the material: the mesh it would go to is tinted. Assets that cannot be dropped say so at the pointer
("Cannot place a Texture here").

The Asset tab's **Add to Scene** (also in the Content Browser's context menu) places one where the view looks. Several
instances of one prefab among the same siblings get numbered names ("Crate", "Crate (1)", ...).

An instance's root has its own place and name: moving, rotating, scaling or renaming the root never counts as a change of
the instance.

## Overrides: values of an instance's own

Change a value of an instance (a light's intensity, a script's field, a component you add or remove) and it becomes an
*override*: that instance keeps it, whatever the prefab says later. The Inspector shows the instance's prefab bar at the
top: the prefab, **Select** (the instance's root), **Edit** (the prefab alone, below; for an imported model **Open** shows
it in the Asset tab) and the **Overrides** menu, which lists every
override of the instance with **Apply All** and **Revert All**. Overridden values are marked:

- the property's label is bold, with a bar in the accent color at the row's left; right-click it for **Apply to Prefab**
  (the prefab takes this value; every other instance follows) or **Revert** (the instance takes the prefab's value again);
- the header of a component with overrides is marked too, and its menu has **Apply to Prefab** and **Revert to Prefab**
  for the whole component.

Models are not edited in the editor: their instances offer Revert only.

Hiding an instance in the Scene view (H, or the Hierarchy's eye) or locking it is never an override: it is the editor's
view of the scene, not a value of the instance, and the prefab and its other instances do not change
([SceneView.md](SceneView.md#hiding)).

## Change the prefab

**Apply All** (or a property's **Apply to Prefab**) writes the instance into the prefab file. Every other instance of the
prefab in the open scene takes the change at once, except where it overrides it, and the whole change is one undo step:
undo restores the file and the instances. Instances in scenes that are not open follow when their scene opens, unless
they were changed since they last took their prefab's values (the Hierarchy then marks them *outdated*: revert them and
make their changes again; Apply refuses an outdated instance, whose older values would overwrite the prefab's later
changes). When the prefab's change does reach an instance, the scene opens marked unsaved with one undo step per prefab
(*Update Instances of* and the prefab's or model's name): save to keep it, or undo it.

Editing the `.stprefab` file another way (another editor, a version control update) reaches the instances the same way:
the editor notices the file changed.

After you update Strata, the editor may import your models again in the background, and prefabs saved by the older
version may lack a setting a component has since gained. Where that leaves an instance's values as they are, nothing
is recorded: the scene opens without an undo step and without an unsaved mark, and the Hierarchy does not mark the
instances modified.

## Edit a prefab alone

**Edit** in the Inspector's prefab bar, **Edit Prefab** in the Asset tab, the Hierarchy's context menu or the Content
Browser's, or a double click on a prefab's tile opens the prefab alone: its entities are the scene shown, under the
Scene view's preview sun and sky (its own lights add to them, so a lamp glows as it would in daylight; the **Preview
lighting** chip turns them off to see it lit by its own lights alone), and the scene you were editing waits behind it as
you left it, with its unsaved changes, its selection, its views, its hidden entities and its undo history. With the
Blender keymap, Tab over the Scene view does the same for the selection's prefab (when the selection is no prefab's
instance a notice says so) and Tab again goes back.

The Hierarchy shows where you are as a breadcrumb: **Main › Lamp**, with **Save** and **Back**; the Scene view's
toolbar starts with a **Prefab: Lamp** chip (a click goes back), the status bar says **Editing prefab**, the window's title
names both, and with nothing selected the Inspector names the prefab (a prefab has no scene settings). Everything you do edits
the prefab, with an undo history of its own; Save (or Ctrl+S) writes the prefab file. **Back** (or the scene's name in the
breadcrumb) returns to the scene: when the prefab has unsaved changes you are asked first (Save, Don't Save or Cancel).
Back in the scene, its instances take what changed, except what each overrides, as one undo step on top of the scene's
history (undo takes it back).

The prefab's root keeps the transform and name it was made with, and each instance places, turns, scales and names its
own root: moving, turning, scaling or renaming the root here changes no instance (only how new instances start), as the
Inspector says on the root. Change its children instead, or the instances in the scene; the root's other components and
everything below it reach the instances.

While a prefab is edited, Play, Save Scene As and the scene's settings are off (go back to play), and prefabs do not nest
yet: the prefab cannot hold an instance of a prefab or a model (Add to Scene, dropping one in and linking Create Prefab
are off, and saving a prefab that holds one says which to unpack), nor be saved empty. Asset changes made meanwhile (a
material, a new prefab file) stay, but their undo steps go with the prefab's history at Back. Opening another scene, a new scene or another project first brings the scene back, then asks about its changes;
changes discarded on the way (Don't Save, or an agent's `force`) are kept as recovery data like a scene's, and recovering
a prefab's opens it alone again. Imported models cannot be edited alone: their content is their file's (change it and
reimport, or make a prefab of an instance).

## Revert and unpack

**Revert All** gives the instance its prefab's values again: entities keep their IDs, entities the prefab lacks go and
entities the instance lacks come back, each below the parent it has in the prefab; the root keeps its place and name.
**Unpack Prefab** (the Hierarchy's context menu) ends the link: the entities stay, as ordinary entities.

## For agents

The same through commands: `prefab.create`, `prefab.instantiate` (also many at once: `{prefab, instances: [...]}`),
`prefab.status` (the overrides, whether the instance is modified or outdated), `prefab.apply` and `prefab.revert` (the
whole instance, or one override with `component` and `property`) and `prefab.unpack`; `prefab.edit` and `prefab.endEdit`
edit a prefab alone (`editor.status` reports the mode as `prefabEdit`). `scene.raycast` says what a ray
or a pixel of the Scene view hits, and `asset.place` places a prefab, model or mesh where a ray, a pixel or a point lands,
as a drop does (both in the MCP `scene` toolset). The
[editor automation skill](../../.claude/skills/strata-editor-automation/SKILL.md) has the details.
