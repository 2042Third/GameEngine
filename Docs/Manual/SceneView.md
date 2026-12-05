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

The first two are off and Auto Perspective is on, as in Blender.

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

## Cost

Every view renders the scene for itself, so four views cost more than one, though they share the same pixels: in the
showcase at Medium, a frame of the quad view takes about three times as long as a frame of a single view. Each view
shown keeps rendering while the game plays (as Unity's Scene view and Blender's playback do), beside the Game view when you dock it next to the Scene view. The first view draws at the project's
Graphics Quality unless you choose another; the views a layout adds draw at their own quality, **Medium** by default.
The quality chip's tooltip names the GPU memory the active view's quality holds at its size (its shadow maps,
reflections, probes and global illumination): four views at High in a scene with global illumination hold about 2.4 GiB,
the extra views at Medium far less. A view that has not shown for 5 seconds (outside the layout, or with the Scene view
hidden behind the Game view's tab) lets go of all of its GPU memory; it renders again when it shows. The views a
maximized view hides keep theirs, so showing the layout again is instant.

## For agents

Commands that work through a view (`camera.get`, `camera.set`, `camera.focus`, `viewport.getSettings`,
`viewport.setSettings`, `viewport.capture`, `scene.raycast` and `asset.place`) take `view` (1 to 4, the active view by
default) and name the view in their answers. `viewport.getLayout` and `viewport.setLayout` read and change the layout,
the active view, the split and the maximized view; `editor.status {sections: ["sceneLayout"]}` and `editor.perf`'s
`viewRenderStats` report them. See `.claude/skills/strata-editor-automation/SKILL.md`.
