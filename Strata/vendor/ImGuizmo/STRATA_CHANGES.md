# Strata's copy of ImGuizmo

This folder is a copy of [ImGuizmo](https://github.com/CedricGuillemet/ImGuizmo) by Cedric Guillemet (MIT, `LICENSE`)
at upstream commit `18cef5e031d8c6973d80284c67f60549fafd78c1`, committed instead of a submodule because Strata changes
it. Every change is listed below and marked `// Strata:` in the code. To upgrade, take the new upstream files, re-apply
each change (dropping those upstream made its own), update the commit here and in `ThirdPartyNotices.md`, and run the
gizmo tests (`Editor.UI.Gizmo`) with the editor's other UI tests (Docs/DeveloperGuide.md, "Working with third-party
code").

## Changes

1. **Only what the editor builds.** The copy keeps `src/ImGuizmo.h`, `src/ImGuizmo.cpp` and `LICENSE`; upstream's other
   widgets (sequencer, curve and graph editors), examples, documentation and build files are left out. The folder's
   `.editorconfig` and `.clang-format` (Strata's) keep upstream's formatting (3 spaces, no reformatting), so that the
   repository's settings never reformat the copy and these changes stay small.
2. **Every rotation and scale handle answers at every view angle** (the gizmo study: rings seen edge-on and scale axes
   seen from the front were dead or could not be grabbed where they are drawn).
   - `GetRotateType` picks the ring nearest the mouse on screen, measured against the polyline `DrawRotationGizmo` draws
     (`ComputeRotationViewDirection`, `ComputeRotationRingScreen`), instead of intersecting the mouse ray with each ring's
     plane, which maps a ring seen edge-on to a point at its middle.
   - `HandleRotation` accumulates the signed screen angle the mouse turns around the gizmo's projected center, as
     Blender's rotate does (`mRotationMouseLast`, `mRotationAccumulated`): counterclockwise on screen is a right-handed
     turn about an axis that points at the viewer (`mRotationScreenSign`). Snapping applies to the accumulated angle.
   - `GetScaleType` measures the mouse itself against the drawn axis, as `GetMoveType` does, instead of the mouse ray's
     point on a plane (whose lines are removed).
   - A single-axis scale drags on the plane through the axis that faces the camera most.
3. **The view ring lies outside the axis rings.** Its radius is `viewRingFactor` (1.2) times the largest axis ring's,
   measured where each looks widest (`ComputeViewRingRadius`, `ComputeRotationRingFacingAngle`,
   `ComputeRotationRingPoint`), where upstream drew it at the axis rings' radius, through their ends, so a press on a
   ring's end turned about the view axis. Upstream's floor of 6% of the view's height (`screenRotateSize`, removed) is
   gone, so that the view ring keeps its size in UI units in tall views too. Drawing and picking compute it for the
   frame (picking read the radius the previous frame drew). The view ring is picked within `ringPickDistance`, as the
   axis rings are (upstream: 4 pixels), and the ring nearest the mouse wins. `DrawRotationGizmo` draws the rings through
   the helpers picking uses (`ComputeRotationViewDirection`, `ComputeRotationRingScreen`, `IsRotationRingShown`).
4. **Pick distances follow the UI scale.** `Style::PickDistanceScale` (1 by default) scales every distance in pixels
   within which a press grabs a handle: the rings' and the view ring's (8), the axes' (12), the center square's (10 each
   way) and the universal scale's band (17 to 23). The editor sets it to the UI scale with the line widths.
5. **The handle under the mouse stands out.** `Style::HoveredLineThicknessScale` (1 by default) makes the lines of the
   hovered or dragged handle (a ring, the view ring, a translation or scale axis) that many times as thick, and its arrow
   head or scale knob as much larger (`GetHandleSize`). The editor sets it to 1.5 and the selection color to its accent,
   opaque.
6. **No part of a ring seen face-on is dead.** Upstream draws (and, after change 2, Strata picks) the front half of each
   ring while the view ring is shown; seen face-on, that is half a circle whose other half answers nothing, and which
   half shows flips as the view turns a degree. `ComputeRotationRingScreen` now clips a ring as Blender clips its dials:
   it shows the points in front of a plane through the center facing the camera, moved back by `ringClipBias` (0.1)
   times the radius. A ring seen edge-on shows a little more than its front half, the arc grows as the ring turns
   toward the camera, and within about 6 degrees of facing it the whole ring shows and answers. Drawing uses a fixed
   array instead of `alloca`.
7. **Whether a handle is under the mouse in this frame.** `IsOverNow()` answers from this frame's `Manipulate` calls so
   far, where `IsOver()` answers from the previous frame's: the editor drops a click that pressed on a handle in the
   press's own frame, also when the gizmo could not take it.
8. **A gizmo behind the camera draws nothing, and leaves the clip rectangle as it found it.** `Manipulate` tells a gizmo
   behind a perspective camera by its clip-space w (the distance in front of the camera with every depth convention)
   instead of its z, which reversed-Z projections (the editor's) make positive behind the camera as well, so that the
   gizmo of an entity behind the camera was drawn and picked mirrored. And it pops the view's clip rectangle before
   returning there: upstream returned with it pushed, so everything the window drew afterwards (the Scene view's chips,
   another view's gizmo) was clipped to the view.
9. **A press on a handle while a field of another window is being edited takes the handle.** Upstream's `CanActivate`
   refuses every press while any ImGui item is active, so the first press on a handle after typing into the Inspector
   (without Enter) only ended that edit. Now an active item whose root window is not the gizmo's defers the press by a
   frame instead (`mDeferredPressID`, `mDeferredPressType`, `mDeferredPressFrame`): `IsPressDeferred()` tells the caller,
   which ends the edit (`ImGui::ClearActiveID`) so that its window applies the value in the press's frame, and in the next
   frame, while the button is still down, the gizmo starts the drag on the handle that was pressed (`GetDeferredPress`,
   without a second hit test) from the matrix the edit left. A drag thus starts from the typed value, also when the field
   was the dragged entity's own. An active item of the gizmo's own window still refuses the press.
