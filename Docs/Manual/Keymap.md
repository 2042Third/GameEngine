# Keymap

Every shortcut, camera drag and selection click of the editor comes from its keymap, in one of two presets:

- **Strata** (the default) is close to Unity's and Godot's keys: W, E and R pick the gizmo, Alt + left drag orbits, the
  right drag flies, Ctrl+D duplicates.
- **Blender** is for hands that know Blender: the middle button navigates (a middle drag orbits, Shift + middle pans,
  Ctrl + middle zooms; Alt + left drag orbits too, as Blender's "Emulate 3 Button Mouse"), G, R and S move, turn and scale
  from where the pointer is, Shift+D duplicates and moves the copy, X or Delete deletes, A selects all.

The launcher asks which one your hands know the first time (Blender, or Unity and Godot for Strata). Change it any time
under **File > Preferences... > Keymap**, which also lists the active keys and would show any conflict. **Help >
Keyboard Shortcuts** lists every action with its keys and a search field, and **F1** opens this Manual. While you work, the right of the status bar
shows the keys of the panel under the pointer (in the quad view, of the view under it: a view that cannot turn pans
where the others orbit), and those of a move, turn, scale or resize while one runs.

## Search for an action (F3)

Forgot a key? Press **F3** (with the Strata preset also **Ctrl+Shift+P**), or choose **Edit > Search Actions...**, and
type part of a name: "hide" lists Hide, Hide Unselected and Reveal Hidden with their keys, "quad" Toggle Quad View,
"console" the Console panel, "keymap" this page of the Preferences. Blender's words find Strata's actions too: "unhide"
finds Reveal Hidden, "view selected" Frame Selection, "cube" the Scene view's Add menu. **Up** and **Down** move through
the list, **Enter** or a click runs what is highlighted, **Esc** or a click outside closes it. Actions of the Scene view
run in the view the pointer was over last (its Add menu opens under the pointer), the selection's on the selection,
wherever the pointer is now; what ran last comes first the next time. An action with nothing to work on (Move with nothing selected) says so in a message at the
bottom right. Actions that only work elsewhere (a panel's own keys, a key held during a move, a drag of the mouse) are
listed grayed out with where they work, so the list also teaches the keys. The search finds key actions, panels and
Preferences pages; what only the menus have (File > Export Game..., the Entity menu's shapes) stays in the menus, as the
list says when nothing matches.

Keys belong to the area under the pointer: the Scene view's keys work while the pointer is over it (with the Strata
preset, the selection's keys, such as Delete, also while the view has the keyboard after a click in it), the Hierarchy's
while it has the keyboard (the tables' "Where"). A key takes exactly the modifiers shown (Shift+W is not W), except the
camera's drags, the wheel and the keys that must work whatever else is held, such as X, Y and Z during a move, turn or
scale: while one runs, its keys come first, so Ctrl+Z constrains it to Z (Ctrl snaps meanwhile) and the editor's own
shortcuts (undo, save) wait until it ends. **Ctrl+Z, Esc or a right click while you drag a number, a slider or a
color** cancels the drag: the value from before it comes back, and nothing else is undone.

## Add something by name (Shift+A)

With the pointer over the Scene view, **Shift+A** opens the menu of everything you can add. Start typing and it lists what
the text names, from its submenus too, the nearest first: "cube" leaves the Cube and the plain mesh, "fire" the effect, "sun"
and "uv sphere" (Blender's names) the Directional Light and the Sphere. **Enter** adds the highlighted one where the pointer
was, **Up** and **Down** pick another, **Backspace** takes a letter back and **Esc** closes the menu. The Hierarchy's **+**
and its right-click menu below the rows take typing the same way.

## Move, rotate and scale as in Blender

With the Blender preset and the pointer over the Scene view, press **G** (move), **R** (rotate) or **S** (scale): the
selection follows the pointer from where it is, and a strip at the top of the view says what happens ("Move X: 2.5 m").

- **X**, **Y** or **Z** constrains it to that world axis, the same key again to the entity's own axis, a third time
  frees it; **Shift+X**, **Shift+Y** or **Shift+Z** keeps it in the plane without that axis. A colored line shows the
  axis. A world axis scales along the world: S X on a wall turned a quarter stretches it along world X, whichever of
  its own axes lies there.
- **The keys name Blender's axes: Z is up.** **G Z** lifts, **R Z** turns about the vertical, **Shift+Z** slides on
  the ground, and in the Front view **G X** and **G Z** move right and up on the screen, as in Blender. Strata itself is
  Y-up with its Z pointing to the front, so Blender's Y is Strata's -Z (as a Blender model exported to glTF lands). The
  gizmo, the Inspector, commands and scripts keep Strata's axes and colors, and the line drawn during the move does
  too (green for up). The strip names both before Enter ("Move Z (up) = Strata Y: 2 m", "Rotate Y = Strata -Z: 90°"),
  and the selection already shows the change. To have the keys name Strata's axes instead (G Y lifts, "Move Y (up)"),
  turn off **X, Y and Z keys use Blender's axes (Z up)** under **File > Preferences... > Keymap**. A free move (G without
  an axis) shows Strata's numbers, named: "Move: Strata X 0.5, Y (up) 1, Z -0.2 m". Editors before 0.10 do not read
  keymap preferences that 0.10 saved: they start with Strata's keys until the preset is chosen again there.
- Type an amount instead of moving the pointer: digits, a decimal point and a minus (metres, degrees or a factor),
  **Backspace** to take one back. G X 2 Enter moves two metres along X; G Z 2 Enter lifts it two metres; R Z 90 Enter
  turns a quarter about the vertical; S 0.5 Enter halves the size, S X -1 mirrors it along X. A typed scale never
  reaches 0 (0 scales to a ten-thousandth).
- **R** again during a rotation turns it into the **trackball**: moving the pointer across turns the selection about the
  view's vertical, up and down about its horizontal, both at once ("Trackball (the mouse turns it): 20°, 15°"; typed
  numbers do not apply to it). **R** once more goes back to a turn about one axis from where the pointer is, and an axis
  key constrains it again the same way. Snapping rounds each turn to the rotation step.
- **Ctrl** inverts snapping while held; **Shift** makes the pointer ten times slower from where it is.
- **Enter** or a left click keeps the change (one undo step); **Esc** or a right click puts everything back.
- While moving, the pointer wraps around the view's edges, so a long move never runs out of screen (where the system
  lets programs place the pointer: not on Wayland, where the move goes on past the view's edge instead).
- **Shift+D** duplicates the selection and moves the copies; Esc leaves them where they were made. The duplicate and
  its move are one undo step: Ctrl+Z takes the copies away.
- **Shift+R** (or **Edit > Repeat Last**, with any keymap) repeats the last duplicate and move: Shift+D, G X 2, Enter,
  then Shift+R four times lays out five posts 2 m apart, each one undo step, from whichever Scene view you are in. Any
  other edit in between ends it; a Shift+R that has nothing to repeat says so in a notification. For many copies at
  once, or copies that touch, use **Entity > Array...**: the number of copies, a gap between them (0: touching, along
  X, Y (up) or Z of their own axes or the world's) or an offset, and a turn per copy about their origin or the 3D
  cursor. **Make Array** applies it at once and selects the originals with their copies; Ctrl+Z takes it back. Strata's
  Y is up: a Blender user's Z is Strata's Y.
- **Alt+G**, **Alt+R** and **Alt+S** clear the position, rotation and scale.

## Pivot and snapping

What the selection turns and scales around is the **pivot**: the toolbar's pivot button, or the period key over the
Scene view with the Blender preset, chooses the **Median Point** of the selected entities (the default), the **Bounding
Box Center** around them, the **Active Element** (the entity selected last), **Individual Origins** (each entity turns
and scales where it is) or the **3D Cursor** (Shift and a right click place it). The gizmo sits at the pivot. Scaling a
selection moves the entities away from the pivot, as Blender does, except with Individual Origins.

The toolbar's magnet turns snapping on (**Shift+Tab** over the Scene view with the Blender preset). Its arrow opens the
steps and **Snap moves to**. Its **Step** row: **Increment** moves by whole steps, **Grid** puts the moved position on
the grid's lines (an entity at x = 0.37 moved along X lands on 0.5, then 1.0), and **None** (once an element below is
ticked) lets moves follow the mouse between elements. Rotation and scale always snap in steps. While a snapped
drag runs, the step shows next to the amount.

Under the steps, tick what a move snaps onto when the mouse comes near it, as Blender's Snap To does: **Vertex** (the
corners of meshes and boxes), **Edge**, **Edge Center**, **Surface** (the surface under the mouse) and the **3D Cursor**.
While one is near, a ring marks it and the move lands there (the header or the gizmo's label says what: "| vertex");
away from all of them the step applies again (the step None for free moves between them). Ticked elements do nothing
while the magnet is off (hold Ctrl to snap for one move): the menu says so. **Snap with** chooses
which point of the selection lands on the target: **Closest** (the corner nearest it, or on a surface the selection
resting on it), **Center** (the gizmo's point), **Median** or **Active** (the origins). **Align to surface** turns the
selection's up axis along the surface's normal. A constrained move (G X, a gizmo arrow) snaps along its axis only, and
a gizmo plane handle along its two axes. What
you move, hidden entities and those outside local view are never targets. The Resize tool's faces snap onto the same
targets.

## The keys

These tables are made from the editor's keymap (the documentation's tests compare them); `editor.shortcuts
{"preset": "Blender", "markdown": true}` answers them too. "Unbound" marks an action the preset leaves without keys on
purpose: its other keys do that work.

### Strata

<!-- keymap-table: Strata -->
| Action | Where | Keys |
| --- | --- | --- |
| Play / Stop | Everywhere | Ctrl+P |
| Undo | Everywhere | Ctrl+Z |
| Redo | Everywhere | Ctrl+Y, Ctrl+Shift+Z |
| Save Scene | Everywhere | Ctrl+S |
| Save Scene As | Everywhere | Ctrl+Shift+S |
| Open Scene | Everywhere | Ctrl+O |
| Bake Navigation | Everywhere | unbound |
| Build Scripts | Everywhere | Ctrl+B |
| Search Actions | Everywhere | Ctrl+Shift+P, F3 |
| Open the Manual | Everywhere | F1 |
| Delete | Scene view and Hierarchy | Delete |
| Duplicate | Scene view and Hierarchy | Ctrl+D |
| Copy | Scene view and Hierarchy | Ctrl+C |
| Cut | Scene view and Hierarchy | Ctrl+X |
| Paste | Scene view and Hierarchy | Ctrl+V |
| Select All | Scene view and Hierarchy | Ctrl+A |
| Drop to Ground | Scene view and Hierarchy | End |
| Rename | Scene view and Hierarchy | F2 |
| Deselect All | Scene view and Hierarchy | Escape |
| Parent to Active | Scene view and Hierarchy | unbound |
| Clear Parent | Scene view and Hierarchy | unbound |
| Hide | Scene view and Hierarchy | H |
| Hide Unselected | Scene view and Hierarchy | Shift+H |
| Reveal Hidden | Scene view and Hierarchy | Alt+H |
| Select Linked | Scene view and Hierarchy | unbound |
| Select (No Gizmo) | Scene view | Q |
| Move | Scene view | W |
| Rotate | Scene view | E |
| Scale | Scene view | R |
| Frame Selection | Scene view | F, Numpad . |
| Frame All | Scene view | Home |
| Game Camera | Scene view | F8, Numpad 0 |
| Path Traced / Normal Picture | Scene view | F9 |
| Orbit | Scene view | Alt+Left drag |
| Pan | Scene view | Middle drag |
| Fly | Scene view | Right drag |
| Zoom (Drag) | Scene view | Alt+Right drag |
| Dolly (Fly Speed While Flying) | Scene view | Mouse wheel |
| Select | Scene view | Left click |
| Add to the Selection | Scene view | Shift+Left click |
| Toggle in the Selection | Scene view | Ctrl+Left click |
| Invert Snapping (Hold) | Scene view | Ctrl |
| Toggle Snapping | Scene view | unbound |
| Tool Menu | Scene view | unbound |
| Edit Prefab / Back | Scene view | unbound |
| Pivot Menu | Scene view | unbound |
| Move (Modal) | Scene view | unbound |
| Rotate (Modal) | Scene view | unbound |
| Scale (Modal) | Scene view | unbound |
| Duplicate and Move | Scene view | unbound |
| Repeat Last (Duplicate and Move) | Scene view | unbound |
| Clear Position | Scene view | unbound |
| Clear Rotation | Scene view | unbound |
| Clear Scale | Scene view | unbound |
| Resize from One Side | Scene view | T |
| Measure | Scene view | unbound |
| Snap to Surfaces (Hold) | Scene view | Shift |
| Place the 3D Cursor | Scene view | Shift+Right click |
| 3D Cursor Menu | Scene view | Shift+S |
| Context Menu | Scene view | Right click |
| Add (Create Menu) | Scene view | Shift+A |
| Local View | Scene view | Numpad / |
| Box Select | Scene view | Left drag |
| Box Select (Add) | Scene view | Shift+Left drag |
| Box Select (Remove) | Scene view | Ctrl+Left drag |
| Box Select (Key) | Scene view | unbound |
| Toggle Select Through | Scene view | unbound |
| Select Menu (What Is Under the Mouse) | Scene view | unbound |
| Select Similar | Scene view | unbound |
| Connect (Joints Menu) | Scene view | unbound |
| Fly Forward | Scene view, while flying | W |
| Fly Backward | Scene view, while flying | S |
| Fly Left | Scene view, while flying | A |
| Fly Right | Scene view, while flying | D |
| Fly Up | Scene view, while flying | E |
| Fly Down | Scene view, while flying | Q |
| Fly Faster (Hold) | Scene view, while flying | Shift |
| Cancel the Operation | Scene view, while transforming | Escape, Right button |
| Confirm the Operation | Scene view, while transforming | Enter, Numpad Enter, Left button |
| Constrain to X | Scene view, while transforming | X |
| Constrain to Y | Scene view, while transforming | Y |
| Constrain to Z | Scene view, while transforming | Z |
| Constrain to the YZ Plane | Scene view, while transforming | Shift+X |
| Constrain to the XZ Plane | Scene view, while transforming | Shift+Y |
| Constrain to the XY Plane | Scene view, while transforming | Shift+Z |
| Erase a Typed Character | Scene view, while transforming | Backspace |
| Precise Movement (Hold) | Scene view, while transforming | Shift |
| Trackball (During a Rotation) | Scene view, while transforming | unbound |
| Front View | Scene view | Numpad 1 |
| Back View | Scene view | Ctrl+Numpad 1 |
| Right View | Scene view | Numpad 3 |
| Left View | Scene view | Ctrl+Numpad 3 |
| Top View | Scene view | Numpad 7 |
| Bottom View | Scene view | Ctrl+Numpad 7 |
| Perspective / Orthographic | Scene view | Numpad 5 |
| Orbit Left | Scene view | Numpad 4 |
| Orbit Right | Scene view | Numpad 6 |
| Orbit Up | Scene view | Numpad 8 |
| Orbit Down | Scene view | Numpad 2 |
| Opposite Side | Scene view | Numpad 9 |
| Zoom In | Scene view | Numpad + |
| Zoom Out | Scene view | Numpad - |
| Pan Left | Scene view | Ctrl+Numpad 4 |
| Pan Right | Scene view | Ctrl+Numpad 6 |
| Pan Up | Scene view | Ctrl+Numpad 8 |
| Pan Down | Scene view | Ctrl+Numpad 2 |
| Toggle Quad View | Scene view | Ctrl+Alt+Q |
| Maximize View | Scene view | Ctrl+Space |
| Leave the Game View | Game view | Shift+F1 |
| Play / Pause | Timelines | Space |
| Previous Frame | Timelines | Left arrow |
| Next Frame | Timelines | Right arrow |
| Delete | Timelines | Delete |
| Parent Folder | Content Browser | Backspace |
| Delete | Content Browser | Delete |
| Rename | Content Browser | F2 |
| Delete | Animation graph | Delete |
| Copy | Animation graph | Ctrl+C |
| Paste | Animation graph | Ctrl+V |
| Frame All | Animation graph | F |
| Add Node | Animation graph | Shift+A |
| Up a Level | Animation graph | Alt+Up arrow |
| Enter or Leave | Animation graph | unbound |
| Delete Point or Stop | Curve and gradient editors | Delete |
| Frame All | Curve and gradient editors | F |
| Add Point or Stop | Curve and gradient editors | Ctrl+Left click |
| Pan | Curve and gradient editors | Middle drag |
| Zoom | Curve and gradient editors | Mouse wheel |
| Zoom Time | Curve and gradient editors | Ctrl+Mouse wheel |
| Zoom Values | Curve and gradient editors | Alt+Mouse wheel |
| Pause / Resume | Performance panel | Space |
| Copy Value | Inspector | Ctrl+C |
| Paste Value | Inspector | Ctrl+V |
| Reset to Default | Inspector | Backspace |
<!-- end keymap-table -->

### Blender

<!-- keymap-table: Blender -->
| Action | Where | Keys |
| --- | --- | --- |
| Play / Stop | Everywhere | F5 |
| Undo | Everywhere | Ctrl+Z |
| Redo | Everywhere | Ctrl+Shift+Z, Ctrl+Y |
| Save Scene | Everywhere | Ctrl+S |
| Save Scene As | Everywhere | Ctrl+Shift+S |
| Open Scene | Everywhere | Ctrl+O |
| Bake Navigation | Everywhere | unbound |
| Build Scripts | Everywhere | Ctrl+B |
| Search Actions | Everywhere | F3 |
| Open the Manual | Everywhere | F1 |
| Delete | Scene view and Hierarchy | Delete, X |
| Duplicate | Scene view and Hierarchy | Ctrl+D |
| Copy | Scene view and Hierarchy | Ctrl+C |
| Cut | Scene view and Hierarchy | Ctrl+X |
| Paste | Scene view and Hierarchy | Ctrl+V |
| Select All | Scene view and Hierarchy | A |
| Drop to Ground | Scene view and Hierarchy | End |
| Rename | Scene view and Hierarchy | F2 |
| Deselect All | Scene view and Hierarchy | Alt+A |
| Parent to Active | Scene view and Hierarchy | Ctrl+P |
| Clear Parent | Scene view and Hierarchy | Alt+P |
| Hide | Scene view and Hierarchy | H |
| Hide Unselected | Scene view and Hierarchy | Shift+H |
| Reveal Hidden | Scene view and Hierarchy | Alt+H |
| Select Linked | Scene view and Hierarchy | Shift+L |
| Select (No Gizmo) | Scene view | unbound |
| Move | Scene view | unbound |
| Rotate | Scene view | unbound |
| Scale | Scene view | unbound |
| Frame Selection | Scene view | F, Numpad . |
| Frame All | Scene view | Home |
| Game Camera | Scene view | F8, Numpad 0 |
| Path Traced / Normal Picture | Scene view | F9 |
| Orbit | Scene view | Middle drag, Alt+Left drag |
| Pan | Scene view | Shift+Middle drag |
| Fly | Scene view | Right drag |
| Zoom (Drag) | Scene view | Ctrl+Middle drag |
| Dolly (Fly Speed While Flying) | Scene view | Mouse wheel |
| Select | Scene view | Left click |
| Add to the Selection | Scene view | unbound |
| Toggle in the Selection | Scene view | Shift+Left click |
| Invert Snapping (Hold) | Scene view | Ctrl |
| Toggle Snapping | Scene view | Shift+Tab |
| Tool Menu | Scene view | Shift+Space |
| Edit Prefab / Back | Scene view | Tab |
| Pivot Menu | Scene view | Period |
| Move (Modal) | Scene view | G |
| Rotate (Modal) | Scene view | R |
| Scale (Modal) | Scene view | S |
| Duplicate and Move | Scene view | Shift+D |
| Repeat Last (Duplicate and Move) | Scene view | Shift+R |
| Clear Position | Scene view | Alt+G |
| Clear Rotation | Scene view | Alt+R |
| Clear Scale | Scene view | Alt+S |
| Resize from One Side | Scene view | T |
| Measure | Scene view | unbound |
| Snap to Surfaces (Hold) | Scene view | Shift |
| Place the 3D Cursor | Scene view | Shift+Right click |
| 3D Cursor Menu | Scene view | Shift+S |
| Context Menu | Scene view | Right click |
| Add (Create Menu) | Scene view | Shift+A |
| Local View | Scene view | Numpad / |
| Box Select | Scene view | Left drag |
| Box Select (Add) | Scene view | Shift+Left drag |
| Box Select (Remove) | Scene view | Ctrl+Left drag |
| Box Select (Key) | Scene view | B |
| Toggle Select Through | Scene view | Alt+Z |
| Select Menu (What Is Under the Mouse) | Scene view | Alt+Left click |
| Select Similar | Scene view | Shift+G |
| Connect (Joints Menu) | Scene view | unbound |
| Fly Forward | Scene view, while flying | W |
| Fly Backward | Scene view, while flying | S |
| Fly Left | Scene view, while flying | A |
| Fly Right | Scene view, while flying | D |
| Fly Up | Scene view, while flying | E |
| Fly Down | Scene view, while flying | Q |
| Fly Faster (Hold) | Scene view, while flying | Shift |
| Cancel the Operation | Scene view, while transforming | Escape, Right button |
| Confirm the Operation | Scene view, while transforming | Enter, Numpad Enter, Left button |
| Constrain to X | Scene view, while transforming | X |
| Constrain to Y | Scene view, while transforming | Y |
| Constrain to Z | Scene view, while transforming | Z |
| Constrain to the YZ Plane | Scene view, while transforming | Shift+X |
| Constrain to the XZ Plane | Scene view, while transforming | Shift+Y |
| Constrain to the XY Plane | Scene view, while transforming | Shift+Z |
| Erase a Typed Character | Scene view, while transforming | Backspace |
| Precise Movement (Hold) | Scene view, while transforming | Shift |
| Trackball (During a Rotation) | Scene view, while transforming | R |
| Front View | Scene view | Numpad 1 |
| Back View | Scene view | Ctrl+Numpad 1 |
| Right View | Scene view | Numpad 3 |
| Left View | Scene view | Ctrl+Numpad 3 |
| Top View | Scene view | Numpad 7 |
| Bottom View | Scene view | Ctrl+Numpad 7 |
| Perspective / Orthographic | Scene view | Numpad 5 |
| Orbit Left | Scene view | Numpad 4 |
| Orbit Right | Scene view | Numpad 6 |
| Orbit Up | Scene view | Numpad 8 |
| Orbit Down | Scene view | Numpad 2 |
| Opposite Side | Scene view | Numpad 9 |
| Zoom In | Scene view | Numpad + |
| Zoom Out | Scene view | Numpad - |
| Pan Left | Scene view | Ctrl+Numpad 4 |
| Pan Right | Scene view | Ctrl+Numpad 6 |
| Pan Up | Scene view | Ctrl+Numpad 8 |
| Pan Down | Scene view | Ctrl+Numpad 2 |
| Toggle Quad View | Scene view | Ctrl+Alt+Q |
| Maximize View | Scene view | Ctrl+Space |
| Leave the Game View | Game view | Shift+F1 |
| Play / Pause | Timelines | Space |
| Previous Frame | Timelines | Left arrow |
| Next Frame | Timelines | Right arrow |
| Delete | Timelines | Delete |
| Parent Folder | Content Browser | Backspace |
| Delete | Content Browser | Delete |
| Rename | Content Browser | F2 |
| Delete | Animation graph | Delete |
| Copy | Animation graph | Ctrl+C |
| Paste | Animation graph | Ctrl+V |
| Frame All | Animation graph | F |
| Add Node | Animation graph | Shift+A |
| Up a Level | Animation graph | Alt+Up arrow |
| Enter or Leave | Animation graph | Tab |
| Delete Point or Stop | Curve and gradient editors | X, Delete |
| Frame All | Curve and gradient editors | Home, F |
| Add Point or Stop | Curve and gradient editors | Ctrl+Left click |
| Pan | Curve and gradient editors | Middle drag |
| Zoom | Curve and gradient editors | Mouse wheel |
| Zoom Time | Curve and gradient editors | Ctrl+Mouse wheel |
| Zoom Values | Curve and gradient editors | Alt+Mouse wheel |
| Pause / Resume | Performance panel | Space |
| Copy Value | Inspector | Ctrl+C |
| Paste Value | Inspector | Ctrl+V |
| Reset to Default | Inspector | Backspace |
<!-- end keymap-table -->
