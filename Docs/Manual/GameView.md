# Playing and testing in the editor

The editor plays your game without exporting it: **Play** (Ctrl+P) starts the edited scene, **Stop** ends it. What the
game changes while it plays is a copy: stopping brings the scene back as it was. This guide is for people working in the
editor; [Architecture.md](../Architecture.md) (Editor, "Viewport") explains how the engine does it.

## The Scene view and the Game view

The editor shows the world in two views, docked as tabs of one panel by default:

- the **Scene** view is the editor's camera: orbit (Alt + left drag), pan (middle drag), fly (right drag with WASD, Q/E),
  zoom (Alt + right drag, or the wheel), frame the selection (F). It shows the editor's overlays (grid, gizmos, outlines)
  and lets you pick and move entities,
  also while the game plays (you then change the running copy);
- the **Game** view is what a player sees: the scene's primary camera with the game's HUD, without editor overlays.

A click in the Scene view selects what is under the pointer when you release the button, so a drag never changes the
selection, and a click inside the transform gizmo's circle but off its handles selects what is behind it. The gizmo's
handle under the pointer is drawn in the accent color, thicker, so you can see what a press would take. Turn a rotation
ring as in Blender: press on it and move the pointer around the gizmo's center; the object turns by the angle you sweep.
A ring seen edge-on (a line) turns the same way, by circling the center, not by sliding along the line. While you drag a
handle, **Esc** or a right click cancels the drag: the selected objects go back where they were, and nothing is added to
undo.

Pressing Play brings the Game view forward and gives it the keyboard, so the game gets your input; Stop brings the Scene
view back. Drag a tab beside the other to see both at once. To look through the game's camera in the Scene view (with the
overlays), press **F8** or the toolbar's **Game camera** chip.

While the game plays you can tune its assets: a change to a material, an effect, a clip's events or an animation graph
shows in the running game at once and stays after Stop (the Hierarchy's banner says so). **Ctrl+Z**, and **Ctrl+Shift+Z**
or **Ctrl+Y** (or the Edit menu), take such changes back and redo them while the game runs, once a click in the
Inspector or another panel has taken the keyboard from the game. Other steps (changes to the scene, project settings,
prefabs, or creating, renaming and deleting assets) wait until you stop: the Edit menu shows them greyed, hovering one
says why, and pressing Ctrl+Z for one shows a note instead of doing nothing.

A scene without a primary camera shows a notice in the Game view, as an exported game does: add a Camera component and
tick **Primary**. A scene without a camera that has a UI canvas (a main menu) shows its UI over black instead, as the game
does.

While you edit, animated characters show the first frame of what they play on start, so the level looks as it will.
The **Edit Pose** row of an Animator in the Inspector, and the Scene view's **Camera** chip, can stand them in their
skeleton's rest pose instead (**Rest pose**); the choice is saved with the project and changes nothing in the scene.

## Resolution

The Game view's resolution menu (its toolbar) picks the shape of the image: **Free** fills the view, **16:9**, **16:10**,
**4:3** and **21:9** keep their aspect ratio with bars around the image, and fixed sizes (**1920 x 1080**, **1280 x 720**
or your own) render at exactly those pixels, scaled to fit. **Game's request** follows what the game asks for
(`Game::SetResolution` in scripts). Mouse positions the game reads are in the rendered image's pixels, so a HUD button is
hit where it is drawn at every size.

## Input and the mouse

The game reads the keyboard, the mouse and gamepads only while the Game view has the focus (click into it; that click
reaches the game too) and the editor's window is the one in front: switch to another program and the game stops reading
them, a gamepad included, and gives back a cursor it locked; come back and it takes them again. A gamepad button or stick
you still hold as the game gets them back does nothing until you let it go, so a pad touched while you were in another
program presses nothing on the way back. Keys and mouse buttons are let go as the window loses the focus; a key you keep
holding as you come back presses again once your keyboard repeats it. A game that locks the cursor (a first-person
camera) takes the mouse; **Shift+F1** gives it back to the editor. The view says how for a few seconds each time the game
takes it.

## Pausing and stepping

**Pause** freezes the game; **Step** runs one fixed update and pauses again, to look at a moment frame by frame. The
status bar shows the play state, and the views' toolbars take its color while the game runs. While the game runs or is
paused, the text right of the play buttons gives its clock: the game time since Play, the fixed updates it ran and how
many it runs per second ("12.35 s · step 741 · 60 Hz", in minutes from a minute on: "2:03.50"); each Step adds one to the
step. Both go on when the game loads another scene.

## Testing with an agent

Agents test games the same way, through commands: `play.start`, `play.step {steps}` (it answers once the steps ran),
`input.key`, `input.sequence` (a whole input timeline, counted in fixed steps, so a test repeats exactly),
`viewport.capture` (the Game view's image) and `play.stop`. The
[editor automation skill](../../.claude/skills/strata-editor-automation/SKILL.md) has the details.
