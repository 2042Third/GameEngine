# Shaping

Level blocks, walls, beams and floors are shaped from one side: drag a face of a box and that face moves while the
opposite one stays where it is, as you would in Blender or a level editor. This guide is for people working in the
editor; the Developer Guide's "Shaping" section explains how the editor does it.

## What has a size

The editor measures what an entity draws: the bounds of its mesh, or, without a mesh, its box, sphere and capsule
colliders together, or a decal's box (its Size; see [Materials](Materials.md)). Sizes are in meters in the world, along the entity's own X, Y and Z axes, whatever its rotation, its
scale and its parents. An entity that draws nothing and has none of those colliders (an empty, a light) has no size and
cannot be resized; while its mesh is still loading the editor waits for it. A model imported from Blender usually has
its meshes on child entities and none on its root: select the part you want to shape.

A texture keeps its size when its material lays it in meters (UV Projection **Box (Object)** or **Box (World)**, see
[Materials](Materials.md)): a brick wall made twice as tall gets twice as many bricks. Cubes and planes from the Create
menu draw the blockout grid, laid that way, and a new material made for them with the Inspector's **New Material**
starts with Box (Object). Box (Object) lays its texture from the block's center, which a resize from one side moves, so
the texture shifts by half the drag; **Box (World)** stays still while you resize and suits walls, floors and steps that
do not move in play. With the mesh's own texture coordinates (UV Projection **Mesh**) textures stretch with the size, as
they do when you scale.

Sphere and capsule colliders stay round: a sphere stretched along one axis draws as an egg but collides as a sphere as
large as its longest axis. Change the collider's radius or height instead when it must keep its shape.

## The Resize tool

Press **T** in the Scene view, or choose **Resize** on the toolbar next to Move, Rotate and Scale, to turn on the Resize
tool in every view (press T again to go back to the tool you had, or choose another one). A line at the bottom left of the view says that the tool is on, or why the selection cannot be resized. The
selection's box shows its edges in the accent color and a round handle just outside the middle of each of its six
faces, joined to its face by a short stem, in the color of the face's axis (red X, green Y, blue Z). Handles of faces
turned away from you are smaller and fainter, and hidden where a nearer handle covers them; a face you look at head-on
(within about 10 degrees) is faded and cannot be dragged, because the mouse could not move it along its axis: turn the
view a little.

Drag a handle: the face follows the mouse along its axis and the opposite face stays exactly where it was. A label at
the mouse shows the size and how much it changed ("4.00 m (+1.50)", with "| grid" or "| surface" after it while the
face snaps). Release to keep it; it is one undo step.

Or click a handle without dragging, as with Blender's tools: the face then follows the mouse with no button held. Type
a size, or move the mouse, and press **Enter** or click to place the face; **Esc** or a right click puts it back.

- **Snapping:** with the toolbar's **Snap** on, the face lands on the grid's positions in the world (the move step, 0.5
  m by default), so walls built this way meet exactly. Hold **Ctrl** to invert it for the drag. A box turned away from
  the world's axes has no grid positions along its faces: its size then grows in whole steps. With vertices, edges or
  the 3D cursor ticked in the snap menu, a face stops where the one near the mouse lies along its axis ("| vertex").
- **Onto a surface:** hold **Shift** while dragging and the face lands on the surface under the mouse (the floor, the
  next wall), ignoring the box being resized.
- **Typing a size:** while dragging, or after clicking a handle, type a number to give the size in meters: **2** makes
  the box 2 m long, **+1.5** or **-0.5** change its size by that much. **Backspace** erases a character, **Enter** (or
  releasing the button of a drag) applies it.
- **Cancelling:** **Esc** or a right click puts everything back exactly, with no undo step.

A face never passes the opposite one: the smallest size is 1 mm (and the largest 1000 km).

## Several entities

With several entities selected the handles are on one box around them all. When they are all turned alike the box
follows their axes; otherwise it follows the world's. Resizing it stretches the entities whose own axis lies along the
box's axis and only moves the others, so nothing is sheared: a row of planks laid along X grows longer, a post turned
at an angle moves with the box.

## Children

By default the children of a resized entity keep their place, rotation and size in the world: a lamp hanging from a
beam does not stretch when the beam grows. A child turned freely relative to its parent keeps its place exactly and its
shape as closely as a transform can. A Planar Reflection laid on its parent is the exception: it is the mirror of that
surface, so it grows and shrinks with it (a lake keeps its reflection). Through commands (below) all children can follow
their parent instead.

## Dimensions in the Inspector

Under the Transform the Inspector shows **Dimensions**: the selection's size in the world along each of its own axes.
Type a size or drag the field; when you finish, every selected entity gets that size (one undo step). Sizes that differ
between selected entities show as "--". **Anchor** says, per axis, which face stays when the size changes: the center
(both faces move; the default, shown as "Mid X"), the minimum face ("-X": the size grows toward +) or the maximum face
("+X"). Click an anchor to cycle through them in that order.

A group (an entity that draws nothing itself, such as a model's root or an empty holding parts) shows the size of its
parts along its own axes, greyed: resize its parts, or scale the group.

## The 3D cursor

The 3D cursor is a point you put in the world to say where things go, drawn as a red and white ring with a crosshair
over a dark outline.

- **Shift and a right click** in the Scene view put it on the surface under the mouse, or on the ground (height 0) where
  there is no surface (looking at the sky: as far away as the cursor was). Moving the mouse, or flying with the keys,
  with the right button down still flies the camera, faster with Shift, and places nothing.
- **Shift+S** opens its menu (and shows the cursor, at the world origin until you place it); while you fly it is the
  fast backward flight instead: **Cursor to Selected** (the middle of the selected entities' origins), **Cursor to
  Active** (the active entity's origin and rotation), **Cursor to World Origin**, **Cursor to Grid** (the nearest point of
  the grid moves snap to: the toolbar's move step), **Selection to Cursor** (each selected entity's origin goes to the
  cursor), **Selection to Cursor (Keep Offset)** (the selection moves together, its middle onto the cursor), **Selection
  to Grid** (each selected entity's origin to its nearest grid point) and **Selection to Active** (the other selected
  entities to the active one's origin). Moving the selection is one undo step; the cursor itself is part of the view,
  never an undo step: each scene keeps its own, also when the project opens again.
- While it shows, what **Shift+A** and the Create menus add sits on it, and the toolbar's pivot can be the **3D
  Cursor**: turning and scaling then happen around it, so a beam scaled with the cursor on one end keeps that end in
  place.

## Measuring

The **Measure** tool (the ruler on the toolbar, or Measure in the tool menu; no key, as in Blender) measures jump gaps,
door heights and corridor widths; the hint at the bottom of the view names the key back to Move (W in Strata's keys, as
the status bar's line of keys does). Drag from a point to a point: the ends land on the surface
under the mouse, or on the ground, and with **Ctrl** held on the nearest vertex, edge or edge center (a marker shows
it). Escape or a right click drops the drag. The ruler stays, showing its length ("4.00 m") and under it the rise (up
and down: Strata's Y is up), the run across the ground (with its X and Z) and the slope ("rise 1.00  run 2.24 (x 1.00,
z -2.00)  slope 24.1°"), whichever tool you use next; with the Measure tool on, the x on its label removes it, and
**Clear Rulers** in the tool menu or the View menu removes them all. A Scene view's **Rulers** overlay (its view menu,
"This view shows") hides them in that view while another tool is on. Rulers are part of the view, never an undo step:
each scene keeps its own, also when the project opens again, and the Game view and the game's captures never show them.

## With commands

Agents and command scripts shape entities through the same operations:

- `entity.resize {entities, axis, side, size | delta, space, children, individually}` resizes along `axis` ("x", "y"
  or "z"): `side` is the face that moves ("max", "min", or "both" to keep the center), `size` the new size in meters or
  `delta` the change; `space` "local" (the default) or "world"; `children` "keep" (the default) or "follow";
  `individually` gives each entity the size in a box of its own (as the Inspector's Dimensions do). It returns each
  box's size before and after and which entities stretched or moved.
- `viewport.setCursor {position, rotation}` or `{at: "selection" | "active" | "origin"}` places the 3D cursor,
  `viewport.getCursor` tells where it is, and `entity.moveTo {entities, position, keepOffsets}` moves entities to a
  point; it fails without moving anything when an entity cannot move (a parent scaled to zero).
- `viewport.addRuler {start, end}` adds a ruler and returns its length, its runs and its slope; `viewport.getRulers`
  lists the scene's rulers and `viewport.clearRulers {index}` removes one, or all without `index`;
  `viewport.setSettings {rulers: false}` hides them in a view.
