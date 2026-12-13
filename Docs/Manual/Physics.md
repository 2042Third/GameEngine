# Physics

Bodies fall, collide and push each other with a Rigid Body and colliders; physics joints hold bodies together. This guide
is for people working in the editor; the Developer Guide's "Physics" and "Joints" sections explain how the engine does
it.

## Joints

A **physics joint** holds two bodies together, or a body to the world: a door on its hinges, a lamp on a chain, a
lift on its rails, a car's wheels. It is not a **skeleton joint**, a bone of an animated character's skeleton
(Animation's Attach to Joint follows those): this page says "joint" for physics joints only.

### What a joint is

A joint is an entity of its own with one joint component, found in the Inspector's **Add Component** menu under
**Physics > Joints**:

| Joint | Holds | Its main axis | For |
| --- | --- | --- | --- |
| **Fixed Joint** | everything, rigidly or springy | none | a fence that breaks, planks nailed together |
| **Hinge Joint** | everything but turning about the axis | local Y | a door, a lever, a gate, a see-saw |
| **Slider Joint** | everything but sliding along the axis | local Y | a lift, a sliding door, a piston |
| **Ball Joint** | the point, turning within a cone and a twist | local Y | a chain link, a hanging lamp, a shoulder |
| **Distance Joint** | the length between two points | the line between them | a rod, a rope, a spring |
| **Wheel Joint** | the wheel on its axle, with suspension and steering | local X (axle), local Y (suspension) | a car's wheel |
| **Motor Joint** | drives the body to the joint's pose and speeds | none | a moving platform, a powered arm |

The joint entity's position is the **anchor**, the point the two bodies share, and its rotation is the joint's frame:
the hinge turns about the entity's local Y (green) axis, the slider slides along it. Move and turn the joint entity
with the gizmo to place the hinge on the door's edge or the slider along the lift's shaft; switch the gizmo to **Local**
(toolbar) to see the joint's own axes once it is turned. The angles and positions a joint keeps (limits, targets) count
from the pose the bodies were in when it was placed.

A joint is usually the child of a body, and bodies made from primitives are stretched cubes: a door is a cube scaled
(1, 2, 0.08). The joint's Transform is then in that stretched space (its Scale reads 1 / 0.5 / 12.5, and typing a
Translation or Rotation does not give meters and degrees in the world). The Inspector says so under such a body and
shows where the joint sits in the world and where its local Y points: move and turn it with the gizmo in **World**
space, and leave its Scale alone (physics ignores a joint's scale).

Every joint has **Body A**, what it hangs from, and **Body B**, what it holds:

- **Body A** empty is the **world**: the door hangs from nothing that moves. The Inspector says "World".
- **Body B** empty is the nearest body at or above the joint entity: put the joint under the door and it holds the
  door. The Inspector names that body, "Door (parent)".
- An entity with only a collider under a body stands for its body.
- At least one of the two must be a dynamic body (static and kinematic ones do not give way), and they must be two
  different bodies.

**Collide Connected** off (the default) keeps the two bodies from colliding with each other, so a door does not catch
on its own frame.

### Connecting bodies

The quickest way to make joints is **Connect**, as Blender's Object > Rigid Body > Connect:

1. Select the bodies to join. Select the one the others hang from **last**: it is the active body (the frame of a
   door, the ceiling of a chain). Select a single body to hang it from the world.
2. Right click in the Scene view, or open the **Entity** menu, and choose **Connect with Joint**, then the joint (Hinge,
   Fixed, Slider, Ball, Distance, Wheel or Motor).

Each selected body gets a joint to the active body, made a child of the body it holds and named after its kind ("Hinge
Joint"). The new joints come out selected with the move gizmo, ready to be placed. Connecting is one undo step.

Where the joints go follows the toolbar's **pivot**:

- **Median Point**, **Bounding Box Center** and **Individual Origins**: halfway between each body and the active one (a
  body hung from the world: on its origin).
- **Active Element**: on the active body's origin.
- **3D Cursor**: on the 3D cursor (Shift+right click places it), the easy way to put a hinge on a door's edge; while
  the cursor is hidden, as Median Point (Connect's tooltip says so). A chain's joints go between their bodies, so a
  chain takes Median Point here.

**Connect as Joint Chain** (three bodies or more) starts from the active body and joins each body to the nearest one
not yet joined, with the joints halfway between the two: select the links of a chain, the ceiling last, and choose
Connect as Joint Chain > Ball.

Connect is disabled when it would make a joint physics cannot simulate, and its tooltip says why: a selected entity
without a body (give it a Rigid Body or a collider first), two selected entities that are one body, or a pair of which
neither is dynamic (static and kinematic bodies do not give way). The keymap also has a **Connect (Joints Menu)** action
that opens the joint types under the mouse; as in Blender, where Connect lives in menus, neither preset gives it keys
yet.

### Seeing joints

The Scene view draws every joint's anchor as a small grey diamond, and in yellow the whole shape of the selected joints
and of the joints of selected bodies: the hinge's axis and the arc of its limits, the slider's rail, the ball's cone,
the rope's line. A joint physics would not simulate is drawn in red, the warning color. Turn joints off in a view with
the view's menu (click the view's name at its top left) > **Joints**; joints are gizmos, so the item is disabled while
**Gizmos** is off, which hides them with every other gizmo.

The Hierarchy shows each joint with the icon of its kind: a door for hinges, a disc for wheels.

### The Inspector

A joint's Inspector groups its fields, from top to bottom:

- **Bodies**: **Enabled**, **Body A** and **Body B** (with "World" and "Door (parent)" for empty ones; "Door (above)"
  when the joint sits under an empty child of the door, "Door (this entity)" when the joint component is on the door
  itself), **Collide Connected**. The pointer button after a body selects it. **Swap** after Body A exchanges the two
  bodies in one step: the joint then holds what it hung from. A joint cannot hold the world, so Swap is disabled while
  Body A is the world.
- The joint's own groups: **Limits**, **Spring**, **Motor** (a hinge's and a slider's Friction sits with the motor: it
  resists turning while the motor is off), and for the other types **Friction**, **Length**, **Suspension**,
  **Steering**, **Drive** or **Velocity**.
- **Breaking**: **Breakable**, **Break Force** and **Break Torque**: a breakable joint breaks for good when it has to
  hold more.

While editing, a warning above the fields says when physics would not simulate the joint as it is set up, and how to
fix it: "Not simulated: this joint connects a body to itself (clear Body A to hold it to the world, or name another
body)". An entity with two joint components is simulated with the first only (in the order Fixed, Hinge, Slider, Ball,
Distance, Wheel, Motor): each of them says which.

While the game plays, the top of the Inspector shows the joint live:

- **State**: Active, Waiting (its bodies are not built yet, physics takes a joint made while playing at its next step,
  or it cannot be simulated: the warning under it says why), Broken or Disabled.
- The joint's **Angle** (hinge), **Position** (slider) or **Twist** (ball), counted from the pose it was placed in, its
  **Length** (distance: the length between its anchors now) or **Steering** (wheel: straight ahead is 0), and how fast
  it changes.
- The **Force** and **Torque** it holds, the values Break Force and Break Torque are compared with: watch them while
  the game plays to choose those limits. A joint that holds nothing (broken, waiting or disabled) shows a dash.
- **Break** breaks an active joint, as if it had to hold too much (scripts hear of it), and **Repair** makes a broken one
  again at the joint entity's pose now. Both change the running game only: Stop forgets them.

### Joints for agents

Agents use the same operations through commands (the `world` toolset):

- `physics.connect` connects bodies as Connect does: `{"entities": [...], "type": "Hinge", "active": ..., "pivot":
  "MedianPoint" | "ActiveElement" | "Cursor" | [x, y, z], "pattern": "SelectedToActive" | "Chain", "rotation": [x, y, z],
  "properties": {...}}`. It refuses what Connect's menu disables, changing nothing; `properties` never name the bodies
  (in any case: `bodyA` too), and a chain's `Cursor` is its median.
- `physics.jointState` answers how each joint is set up (its bodies as physics takes them and what would keep it from
  being simulated) and, while the game runs, its state and readings.
- `physics.breakJoint` and `physics.repairJoint` break and repair joints of the running game.
- Joint components are edited with `component.set` as any other.
