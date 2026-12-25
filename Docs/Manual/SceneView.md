# The Scene view

The Scene view is where you look at and edit the world through the editor's own cameras. It shows one view or up to
four, side by side, each with its own camera, as Blender's 3D Viewport does. This guide is for people working in the
editor; [GameView.md](GameView.md) covers playing, and [Architecture.md](../Architecture.md) (Editor, "Viewport") how
the editor draws the views.

## Moving around

The chords depend on the keymap preset (**File > Preferences... > Keymap**; [Keymap.md](Keymap.md) lists every key):

| | Strata's keys | Blender's keys |
| --- | --- | --- |
| Orbit | Alt + left drag | Middle drag (or Alt + left drag) |
| Pan | Middle drag | Shift + middle drag |
| Zoom | Wheel, Alt + right drag | Wheel, Ctrl + middle drag |
| Fly | Right button held | Right button held |

While flying, WASD moves, Q and E go down and up, the wheel changes the speed and Shift is faster. F frames the
selection, Home the whole scene. A drag stays with the view it started in, even when the mouse leaves it. The numpad
below is Blender's in both presets.

**File > Preferences... > Navigation** holds Blender's options:

- **Zoom to Mouse Position**: the wheel zooms toward the point under the mouse instead of the middle of the view.
- **Orbit Around Selection**: an orbit drag turns around the middle of what is selected instead of the point the view
  looks at.
- **Auto Perspective**: the axis views below make a perspective view orthographic, and orbiting away turns it back.
- **Navigation Gizmo**: the ball in each view's top right corner (below).
- **Emulate Numpad**: the digits above the letters work as the numpad's below while the mouse is over the Scene view (1
  Front, 3 Right, 7 Top, 5 the projection, Ctrl for the other side), for keyboards without a numpad.

Zoom to Mouse Position, Orbit Around Selection and Emulate Numpad are off; Auto Perspective and the navigation gizmo are
on, as in Blender.

## The navigation gizmo

Each view shows Blender's navigation gizmo in its top right corner: a ball with the world's axes on it, X red, Y green
and Z blue, the positive ones filled and lettered, the negative ones hollow. It turns with the view, so it always shows
which way the axes point.

- **Click an axis** to look along it toward the middle: the green Y gives the Top view, the blue Z the Front view, the
  red X the Right view, the hollow ones the opposite sides (as the numpad's keys, with Auto Perspective). Clicking the
  axis of the view already shown turns to the opposite side: Y in the Top view gives the Bottom view.
- **Drag the ball** to orbit, as Alt + left drag does (around the selection with Orbit Around Selection).
- The buttons below it: **drag the magnifier** up and down to zoom, **drag the hand** to pan, **click the grid** to
  switch perspective and orthographic, **click the camera** to look through the game's camera and back.

Its tooltips open to its left and name the keys that do the same ("Top view (Numpad 7)"). A press on the gizmo is the
gizmo's: a selected entity's move, turn or scale handles under it do not take it, while the pointer only passing over it
changes nothing, and a box select dragged across it goes on. In a view whose rotation is locked (the quad view's Top, Front and Right), the gizmo is only the hand, which
pans. A view too small to hold it beside its picture leaves it out.

Cameras show their view as a short pyramid, a metre long, as Blender draws a camera at its display size, so cameras
far from your work never cross the view; a selected camera shows its frustum up to 10 m, or to its far plane if nearer.

## Axis views and the numpad

The numpad turns the view under the mouse as in Blender:

| Key | View |
| --- | --- |
| 1, 3, 7 | Front, Right, Top (with Ctrl: Back, Left, Bottom) |
| 5 | Perspective or orthographic |
| 2, 4, 6, 8 | Orbit down, left, right, up by 15 degrees |
| 9 | The opposite side (an axis view's opposite axis; any other view turned half way round, its tilt kept) |
| + and - | Zoom in and out by a step |
| Ctrl + 2, 4, 6, 8 | Pan down, left, right, up by a tenth of the view |
| 0 | The game's camera (the same as F8) |
| . | Frame the selection (the same as F) |

Without a numpad, click the view's name in its top left corner ("Perspective", "Top · Orthographic", "Game camera"):
its menu has the projections, the six axes, the rotation lock, framing and the game's camera. An orthographic view
shows what the perspective view showed at the point it looks at, so switching keeps the framing. Zooming an orthographic
view changes how much it shows, not where its eye is: the eye stays at least 50 m from the point the view looks at (so
what stands above it is never cut off, and the sun's shadows stay sharp there), and at most half way to the far plane.

A view whose rotation is locked (a lock shows before its name) pans where it would orbit or fly: the quad view's Top,
Front and Right views are locked. The numpad keys that turn a view (1 to 9) turn the first view of the layout that is not
locked when the mouse is over a locked one, as Blender's quad view does; zoom and pan keys still move the view under the
mouse.

Every view draws the grid in the plane it faces: the ground in perspective and in the Top and Bottom views, the upright
plane through the origin in the Front, Back, Right and Left views. In those four the grid is a backdrop: it shows only
where nothing of the scene does, whether the scene stands in front of the plane or behind it. An orthographic grid never
fades out, so a zoomed-out Top view still shows where the ground's lines run.

## Layouts

The first chip of the Scene view's toolbar chooses the layout:

- **Single**: one view.
- **Side by Side**: two views, the second looking down from the top.
- **Stacked**: two views, one above the other, the second from the front.
- **Quad**: four views, Blender's: Top upper left, your view upper right, Front lower left, Right lower right.

When a layout shows a view that another layout showed before, the view takes the new layout's role (its axis and, in
Quad, the rotation lock) looking at the point the first view looks at, from as far: Side by Side then Quad gives Quad's
Top, Front and Right views. Going back to a layout keeps the cameras its views had, so Quad, Single and Quad again keeps
where you moved them. A scene that opens centers the other views on the first one.

**Ctrl+Alt+Q** switches to Quad and back to the layout you had. **Ctrl+Space** shows the view under the mouse alone and,
pressed again, the layout again; the layout chip says "maximized" meanwhile, and its menu maximizes the active view and
shows the layout again too, as **View > Scene Layout** does. Drag the lines between the views to share the room
differently; no view gets narrower or lower than eight lines of text.

Keys go to the view under the mouse (or to the active view when the mouse is over none of them). A click in a view makes
it the active one, outlined in the accent color and its name shown in the accent: the toolbar's chips (grid, outlines,
gizmos, debug view, quality, game camera) show and change the active view's settings. Each view's name opens its own
menu, whose "This view shows" toggles (grid, selection outline, gizmos, stats) change that view without making it the
active one. The gizmo, snapping and the Game view's size are the same for every
view. The 2D canvas mode shows the first view alone and leaves the layout as it was for when you turn it off.

The stats' last lines say whether your graphics card has ray tracing, or why not.

## Selecting

A click selects what is under the mouse; Shift adds it to the selection (with the Blender preset Shift toggles) and Ctrl
toggles it. A second click on the same spot, while what the first one picked is all that is selected, takes what lies
behind it, and so on through the stack, back to the front.

A left drag that starts on empty space or on an object (not on a gizmo handle, which still moves the selection) draws a
rectangle and selects what it shows: what you can see inside it, read from the view's own image, so an object hidden
behind another one stays out. Shift + drag adds, Ctrl + drag removes; with the Blender preset **B** starts a rectangle
too, and while you drag the status bar shows the keys that add, remove and cancel (Escape or a right click). Lights and
cameras are taken when their icon's center is inside, while the view shows its gizmos. Turn on **Select Through** (the
chip on the toolbar, the view's menu, or Alt+Z with the Blender preset) and the rectangle takes everything inside it,
hidden behind other objects or not.

With the Blender preset, Alt + click lists everything under the mouse, nearest first; choose one to select it (an Alt
drag still orbits). Shift+G selects what is like the selection: instances of the same prefab, the same mesh, the same
material or the same tag (the Hierarchy's **Select** menu has the same entries; an entry the selection has nothing for is
greyed out, and one that finds nothing says so), and Shift+L the other instances of the selection's prefabs.

Coming from Unity, you can have what a click would pick show a faint tint while the mouse rests over a view: turn on
**File > Preferences... > Navigation > Highlight What a Click Picks** (off by default, as Blender has none).

## Hiding

**H** hides the selection, **Shift+H** everything else, and **Alt+H** shows again everything hidden (and selects it). The
eye at the right of a Hierarchy row hides an entity and its children, and the row's name turns grey; the Hierarchy's
header and each view's name ("Perspective · 12 hidden") show how many are hidden, and both the header's chip and the
view's menu have **Reveal**, which also selects what it shows. Hiding is for working on the scene only, as Blender's eye is: a hidden entity still plays, still shows in the
Game view and in the game, and it is no undo step and no change of the scene. To turn an entity off in the game, use
**Deactivate** in the row's menu. What you hide stays hidden when you open the project again (the project's
`.strata/EditorViewport.json` keeps it per scene, never the scene file).

A hidden entity is left out of every editor view and of the editor's own captures, and nothing in the editor sees it: a
click, a rectangle, the 3D cursor, placing and snapping go through it, and framing (Home) leaves it out. A hidden light
loses only its icon and shapes: it still lights the scene, as the scene's global illumination and reflection probes still
see what you hide. A hidden UI canvas is left out of the Scene view and takes no click there, and still shows in the
Game view; the Scene view draws or leaves out whole canvases, so hide a canvas, not an element inside it. A selected
hidden entity (from the Hierarchy) shows no gizmo.

The hand beside the eye **locks** an entity: it stays visible, but clicks, rectangles and the hover tint in the views go
through it (the Hierarchy still selects it). Placing and snapping still rest on it. Use it for floors and walls you keep
picking by mistake.

**Numpad /** shows the selection alone in the view under the mouse (Blender's local view), framed; the view's name says
"Local". Each of the four views has its own, and pressing it again brings back the view's camera and everything else.
What you make in a view in local view (a duplicate, a paste, a placed asset, a new entity you select) joins it, and
placing, the 3D cursor and snapping there rest only on what it shows. Local view ends once none of its entities is left,
or when another scene opens.

## Cost

Every view renders the scene for itself, so four views cost more than one, though they share the same pixels: in the
showcase at Medium, a frame of the quad view takes about three times as long as a frame of a single view. Each view
shown keeps rendering while the game plays (as Unity's Scene view and Blender's playback do), beside the Game view when you dock it next to the Scene view. The first view draws at the project's
Graphics Quality unless you choose another; the views a layout adds draw at their own quality, **Medium** by default.
The quality chip's tooltip names the GPU memory the active view's quality holds at its size (its shadow maps,
reflections, probes and global illumination): at High, with global illumination, a view of 1920 x 1080 holds about
0.85 GiB and one of 3840 x 2160 about 2 GiB, so four views at High hold four times that; the extra views at Medium hold
far less (0.26 GiB at 1920 x 1080; [Graphics.md](Graphics.md) gives every preset's figures). A view that has not shown for 5 seconds (outside the layout, or with the Scene view
hidden behind the Game view's tab) lets go of all of its GPU memory; it renders again when it shows. The views a
maximized view hides keep theirs, so showing the layout again is instant.

## What the picture shows

The debug view chip on the toolbar chooses what a view shows: the scene as the game draws it, its light or its geometry
alone ([Lighting.md](Lighting.md#debug-views)), or **Path Traced** (F9), a reference of how the light should be, which is
still an early view ([Lighting.md](Lighting.md#the-path-traced-view-early)).

## For agents

Commands that work through a view (`camera.get`, `camera.set`, `camera.focus`, `viewport.getSettings`,
`viewport.setSettings`, `viewport.capture`, `scene.raycast` and `asset.place`) take `view` (1 to 4, the active view by
default) and name the view in their answers. `viewport.getLayout` and `viewport.setLayout` read and change the layout,
the active view, the split and the maximized view; `editor.status {sections: ["sceneLayout"]}` and `editor.perf`'s
`viewRenderStats` report them. `viewport.hide`, `viewport.reveal`, `viewport.lock`, `viewport.localView` and
`viewport.getHidden` hide, lock and isolate (`editor.status` counts the hidden and locked entities); `selection.box
{view, rect, mode, through}` selects in a rectangle, `selection.similar {by}` what is like the selection and
`scene.raycast {all: true}` returns everything along a ray. See the [editor automation
skill](../../.claude/skills/strata-editor-automation/SKILL.md).
