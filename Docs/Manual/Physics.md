# Physics

Bodies fall, collide and push each other with a Rigid Body and colliders; characters walk with a Character Controller;
physics joints hold bodies together. This guide is for people working in the editor; the Developer Guide's "Physics" and
"Joints" sections explain how the engine does it, and the [scripting
skill](../../.claude/skills/strata-scripting/SKILL.md) ("Physics", "Character controllers", "Contacts") lists every call
scripts have.

The physics runs only while the game plays (and in Simulate): in the editor bodies stay where you placed them. It steps
at the project's fixed rate (Project Settings > Physics > Timing, [Settings.md](Settings.md#project-settings)), 60 times
a second by default, whatever the frame rate, and moving bodies are drawn between their last two steps so that they
glide.

## Bodies and colliders

An entity takes part in the physics with two kinds of component, both in the Inspector's **Add Component** menu under
**Physics**:

- a **collider** gives it a shape: **Box Collider** (Half Extents, the default 0.5 m fits the editor's 1 m cube),
  **Sphere Collider** (Radius), **Capsule Collider** (Radius and the Half Height of its straight part, standing along
  the entity's local Y) or **Mesh Collider** (the Mesh Renderer's mesh, or another you pick). Each has an **Offset**
  from the entity's origin. The entity's scale stretches the shape: a cube scaled to (4, 0.2, 4) with a Box Collider is
  a 4 x 0.2 x 4 m slab. A sphere takes the largest of the three scales, a capsule's radius the larger of X and Z. The
  Scene view outlines the colliders of the selected entities and their children.
- a **Rigid Body** makes it a body that the physics moves. Its **Type** is what kind:

  | Type | Moves | For |
  | --- | --- | --- |
  | **Dynamic** | by gravity, collisions, joints and scripts' forces | crates, barrels, balls, debris |
  | **Kinematic** | only where you or a script put it; pushes dynamic bodies and is never pushed | moving platforms, lifts, doors driven by a script |
  | **Static** | never | the ground, walls, buildings |

An entity with colliders and no Rigid Body (on itself or on a parent) is static, so the ground and the walls need only
their colliders. Colliders on children without a Rigid Body of their own are parts of their parent's body: a table is
one body with a box for its top and four for its legs. A child with its own Rigid Body is a separate body.

A dynamic body's other fields:

- **Mass** in kilograms, spread over its colliders; **Center Of Mass Offset** moves that center (lower it to steady a
  cart or a tall prop).
- **Friction** (0.5: wood on wood; 0 slides like ice, 1 grips like rubber) and **Restitution**, how much it bounces (0
  not at all, 1 back to the height it fell from). Bodies bounce only when they hit faster than 1 m/s.
- **Linear Damping** and **Angular Damping** slow it down as air would; **Gravity Scale** multiplies the scene's gravity
  (0 floats, -1 falls upwards).
- **Lock Rotation X, Y, Z** keep it from turning about the world's axes: lock X and Z to keep a sliding box upright.
- **Continuous Collision** for bullets and other small, fast bodies: every dynamic body is kept from passing through
  static walls and floors, and this also keeps it from passing through moving bodies.
- **Layer**, its collision layer (below), and **Is Trigger** (below).

A Mesh Collider is **Convex** by default: the physics wraps the mesh in a hull, which is what moving bodies need. Clear
Convex for the exact triangles of a static body, such as a terrain or a cave; a dynamic or kinematic body cannot be
concave. Prefer boxes, spheres and capsules wherever they fit: they cost less and roll and stack more steadily. A floor
of many tiles is better as one long box than as a box per tile, whose edges bodies sliding over it can bump into.

Bodies that start inside each other are pushed apart at up to 3 m/s (the project's **Overlap push speed**), which can
throw a light body over a wall: place and spawn bodies apart. A body that rests long enough falls asleep and costs nothing until something touches it; how quickly
is the project's **Sleep threshold** ([Settings.md](Settings.md#project-settings), "Simulation").

## Triggers

A trigger is a body that notices what enters it without colliding: a pickup, a checkpoint, a door's sensor, a kill zone
below the level. Give an entity a collider and a Rigid Body with **Is Trigger** ticked; its type is usually Static (a
zone) or Kinematic (a zone that moves). Bodies and characters pass through it, and the scripts of both entities hear of
it:

```cpp
void OnTriggerEnter(const Collision& collision) override
{
	if (collision.Other.GetTag() == "Player")
		GetEntity().Destroy(); // A coin picked up
}
void OnTriggerExit(const Collision& collision) override {}
```

Every enter is followed by one exit, also when one of them is destroyed or deactivated. A trigger notices dynamic and
kinematic bodies and character controllers on layers its layer collides with; two static bodies never notice each other,
and a trigger passes through Mesh Colliders that are not Convex without noticing them. Raycasts and overlap queries in
scripts skip triggers unless they ask for them. Solid contacts reach scripts the same way, as `OnCollisionEnter` and
`OnCollisionExit` ([Writing scripts](Scripting.md)).

## Collision layers

Every Rigid Body and Character Controller is on one of 32 collision layers (its **Layer** field), and two bodies collide
only when the project lets their layers collide. Everything is on layer 0 and collides with everything until you say
otherwise. The layers belong to the project: name them and clear the pairs that should pass through each other in
**Project Settings > Physics > Collision Layers** ([Settings.md](Settings.md#project-settings)). The Inspector's Layer
field then offers the names.

Typical uses: a "Held" layer that does not collide with the player, so that what the player carries does not push them
(the First Person kit does this); debris that does not collide with other debris; ghosts that pass through walls.
Scripts find a layer by its name (`Physics::GetLayerIndex("Debris")`), ask queries for some layers only, and can let two
layers pass through each other while the game plays (`Physics::SetLayersCollide`), until the next scene starts.

## Character Controller

A player or an NPC that walks rather than tumbles is a **Character Controller** (Add Component > Physics), not a Rigid
Body: an upright capsule whose bottom is the entity's origin, so place the entity where its feet are. Its scripts give
it a walking speed every frame and the controller does the rest at every fixed step: it falls, slides along walls, walks
up steps and slopes, follows the ground down and stops at what it cannot climb. It moves the entity's position, never
its rotation: turn the entity yourself to face where it walks. Its fields:

- **Height** and **Radius** of the capsule, in meters (1.8 and 0.3: an adult). The entity's scale and rotation do not
  change them.
- **Step Height**, the highest step it walks up and how far it follows the ground down (0.35 m), and **Max Slope
  Degrees**, the steepest slope it walks up (45 degrees); on steeper ground it slides.
- **Gravity Scale** times the scene's gravity; at 0 it flies or swims, and the walking speed's up and down count.
- **Push Strength**: the largest force, in newtons, with which it pushes the dynamic bodies it walks into (200 by
  default: on a floor of the default friction it moves a 20 kg crate, which friction holds with about 100 N, but not a
  200 kg barrel, held with about 1,000 N). 0 pushes nothing. Its weight, that of a 70 kg person, presses on a dynamic
  body it stands on, so a plank on a hinge tips under it.
- **Layer** and **Enabled**: a disabled controller neither moves nor collides, and its entity can be moved freely (a cut
  scene, a ladder a script climbs).

```cpp
CharacterController controller = GetEntity().GetCharacterController();
controller.Move(direction * 4.0f);         // Walk at 4 m/s in a world direction, until the next Move
if (controller.IsGrounded() && Input::IsActionPressed("Jump"))
	controller.Jump(5.0f);                 // Upward speed, in meters per second
controller.Teleport(spawnPoint);           // Feet at that point, at once
```

**Riding platforms.** A character standing on something that moves (a kinematic platform, a lift, a dynamic raft) moves
with it, and keeps that motion for a moment when it walks or jumps off, as a person would. A platform that turns carries
the character around with it but does not turn it: turn the entity in its script if it should face along. What it walks
on and into reaches its script as `OnCollisionEnter` and `OnCollisionExit`, triggers it walks through as
`OnTriggerEnter` and `OnTriggerExit`; dynamic bodies land on its head, raycasts find it.

An entity with both a Rigid Body and a Character Controller is simulated as the rigid body, with a warning. The First
Person kit's player ([Writing scripts](Scripting.md#start-from-the-first-person-kit)) is a complete controller to start
from.

## Kinematic platforms

A kinematic body moves only where it is put, and pushes and carries everything else: lifts, moving platforms, sliding
doors and turntables. Give it a collider and a Rigid Body of type **Kinematic**, and move it from a script's
`OnFixedUpdate` by setting its Transform's position and rotation:

```cpp
#include <cmath>

class Platform : public Script
{
public:
	void OnCreate() override
	{
		m_Start = GetTransform().GetTranslation();
	}

	void OnFixedUpdate(float timestep) override
	{
		m_Time += timestep;
		const float offset = std::sin(m_Time * 0.5f) * 3.0f; // Back and forth over 6 m
		GetTransform().SetTranslation(m_Start + glm::vec3(offset, 0.0f, 0.0f));
	}
private:
	glm::vec3 m_Start = glm::vec3(0.0f);
	float m_Time = 0.0f;
};

ST_SCRIPT_CLASS(Platform)
{
}
```

The physics takes the new pose at its next step and moves the body there with the speed that takes, so crates on it are
carried by friction and characters ride it. Move it in `OnFixedUpdate`, not `OnUpdate`: what it carries steps at the
fixed rate, and the riders of a platform moved every frame are drawn a step behind it, and seem to shake. Static bodies
can be moved too, but they jump to the new place and carry nothing: use Kinematic for anything that moves while the game
plays. A kinematic door or lift that should stop at what is in its way needs its script to check (a
`Physics::OverlapBox` before it closes): it pushes dynamic bodies aside, however heavy. For a door that swings when
pushed, use a dynamic body on a Hinge joint (below) instead.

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
- **Held at 48 of 95 degrees by 'Hall South 2'**, below the button, on a hinge or a slider: the door has stopped before it
  reached the angle its spring or motor drives it to, and this is what it stands against, or what it drags on, such as the
  floor. Click it to select that. The door's own Rigid Body section says it too. A door that opens only half way often turns its own edge into the wall it hangs in: move
  the hinge in from the edge (a few centimeters, more for a thick door), as the First Person Kit's door has it.

### Joints for agents

Agents use the same operations through commands (the `world` toolset):

- `physics.connect` connects bodies as Connect does: `{"entities": [...], "type": "Hinge", "active": ..., "pivot":
  "MedianPoint" | "ActiveElement" | "Cursor" | [x, y, z], "pattern": "SelectedToActive" | "Chain", "rotation": [x, y, z],
  "properties": {...}}`. It refuses what Connect's menu disables, changing nothing; `properties` never name the bodies
  (in any case: `bodyA` too), and a chain's `Cursor` is its median.
- `physics.jointState` answers how each joint is set up (its bodies as physics takes them and what would keep it from
  being simulated) and, while the game runs, its state and readings, with the `target` of a hinge's or slider's drive and
  what it stands against short of that (`heldBy`).
- `physics.breakJoint` and `physics.repairJoint` break and repair joints of the running game.
- Joint components are edited with `component.set` as any other.
