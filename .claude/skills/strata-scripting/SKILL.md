---
name: strata-scripting
description: How to write, build, attach, debug and ship Strata game scripts (C++ script classes in a game project's script module, built against the StrataScriptCore SDK) through the editor's script.* commands - the lifecycle, the whole gameplay API (entities, components, transforms, input with keyboard, mouse, gamepads and the cursor, the project's rebindable input actions, time, physics bodies, raycasts, contacts and collision layers, physics joints and grabbing bodies, character controllers, navigation paths and agents, audio, quitting and loading scenes, the game window, save files, random numbers, timers, key repeat) and how to test it. Use when creating gameplay logic or whole games for a project, adding script classes or fields, spawning prefabs from scripts, iterating with hot reload, diagnosing script build errors or crashes, or exporting a scripted game.
---

# Writing Strata game scripts

Game logic lives in C++ script classes compiled into a **script module** (a shared library). Scripts see only the
SDK in `StrataScriptCore/Include/StrataScript/` - never engine headers. Include one header:

```cpp
#include "StrataScript/StrataScript.h"
```

The SDK (`StrataScriptCore/`) and Strata's executables (StrataEditor, StrataRuntime, StrataCLI) are in the Strata
folder of a downloaded release; in a source checkout the SDK is at its root and the executables are in
`build/<preset>/bin/<Config>/`. In a source checkout, the engine-side rules (ABI, adding host functions) are in
AGENTS.md, section "Scripting", and their details in Docs/DeveloperGuide.md, section "Scripting".

## A script class

```cpp
#include "StrataScript/StrataScript.h"

#include "Projectile.h" // Declares class Projectile (its ST_SCRIPT_CLASS is in Projectile.cpp)

using namespace Strata;

class Turret : public Script
{
public:
	// Fields: public members registered below. Shown in the inspector, stored per entity in the scene and kept across
	// hot reloads. The initializer is the default.
	float FireInterval = 0.5f;
	AssetHandle Bullet;            // Set in the editor (a prefab)
	Entity Target;                 // Another entity of the scene
	std::string Label = "Turret";

	void OnCreate() override
	{
		// Fields already hold their per-entity values here. Request assets you will spawn later.
		Assets::RequestLoad(Bullet);
	}

	void OnUpdate(float deltaTime) override
	{
		m_Cooldown -= deltaTime;
		if (m_Cooldown > 0.0f || !Target.IsValid())
			return;
		m_Cooldown = FireInterval;

		TransformComponent transform = GetTransform();
		Entity bullet = Scene::Instantiate(Bullet, transform.GetWorldPosition(), transform.GetWorldRotation());
		if (Projectile* projectile = bullet.GetScript<Projectile>()) // Exists right away; its OnCreate runs later
			projectile->Speed = 20.0f;
	}
private:
	float m_Cooldown = 0.0f; // Not a field: reset by hot reload
};

ST_SCRIPT_CLASS(Turret)
{
	ST_SCRIPT_FIELD(FireInterval);
	ST_SCRIPT_FIELD(Bullet);
	ST_SCRIPT_FIELD(Target);
	ST_SCRIPT_FIELD(Label);
}
```

- One `ST_SCRIPT_CLASS` per class, in a `.cpp` file (never in a header). The class name used by Script components is
  the spelled type name: `Turret`, or `Game::Turret` for `ST_SCRIPT_CLASS(Game::Turret)`.
- Field types: `bool`, `int32_t`, `float`, `glm::vec2/3/4`, `glm::quat`, `std::string`, `Strata::Entity`,
  `Strata::AssetHandle`. Fields must be public data members (of the class or a base class).
- Classes must be default constructible. The module constructs each class once while loading (without an entity) to
  read the defaults, so constructors must not have side effects - initialize in `OnCreate`.
- To use a script class from another `.cpp` (e.g. `GetScript<Projectile>()`), declare the class in a header and keep
  its `ST_SCRIPT_CLASS` in exactly one `.cpp`.

## Lifecycle

| Callback | When |
| --- | --- |
| constructor | Instance created; then the entity's stored field values are applied. |
| `OnCreate()` | Once, before the first update, after every script that exists at that moment was constructed. Physics and audio already run. |
| `OnUpdate(dt)` | Every frame. Order: entity hierarchy (parents first), then the order of scripts on the entity. |
| `OnFixedUpdate(dt)` | Zero or more times per frame at the fixed timestep (gameplay physics). |
| `OnLateUpdate(dt)` | Every frame after the fixed updates. |
| `OnDestroy()` | Entity destroyed (still valid here), script removed, or play stopped (descendants first). |
| `OnReload()` | After a hot reload, instead of `OnCreate`. Re-acquire cached pointers and non-field state. |
| `OnCollisionEnter/Exit(collision)` | The entity's physics body starts/stops touching another body (after a fixed step). |
| `OnTriggerEnter/Exit(collision)` | The same for contacts where either body is a trigger. Triggers see convex colliders (boxes, spheres, capsules, convex meshes) and characters, never triangle-mesh colliders: a moving trigger crossing a mesh wall or floor reports nothing (box3d's sensors skip them; give such a wall a box collider if a trigger must see it). |
| `OnAnimationEvent(name)` | The entity's animator passed an event (after the animators were evaluated): a version 1 state's event, or a graph's clip setup event (an ID event by its id, a foot phase by its name), once when it starts. |
| `OnUIClick(widget)` | The player clicked a UI button on the entity, or one whose `EventTarget` is the entity (before `OnUpdate`). |
| `OnUIValueChanged(widget, value)` | The player changed a slider (its value) or a toggle (1 on, 0 off) on the entity or targeting it. |
| `OnUIFocusChanged(widget, focused)` | A selectable on the entity or targeting it gained or lost the keyboard/gamepad focus. |
| `OnUISubmit(widget)` | The player pressed Enter (or gamepad A) in a UI input field on the entity or targeting it; read `widget.GetUI().GetText()`. |
| `OnJointBreak(jointBreak)` | A physics joint broke (past its threshold, or `Joint::Break`): called on the joint entity, then on body A and body B, each once (after the fixed step). |

- Inactive entities (or children of inactive entities) get no update callbacks.
- Entities destroyed during a frame stay valid and keep updating until the frame ends.
- Scripts added or spawned during a frame exist immediately and start (`OnCreate`) before their first update.
- Implement only the callbacks you need; the engine skips the others entirely.

## API cheat sheet

- `GetEntity()`, `GetTransform()` - the script's own entity.
- `Entity`: `IsValid`, `GetName/SetName`, `GetTag/SetTag`, `IsActive/IsActiveInHierarchy/SetActive`,
  `GetParent/SetParent/GetChildren`, `Destroy` (end of frame), `HasComponent/AddComponent/RemoveComponent(name)`,
  `GetProperty<T>(component, property)` / `SetProperty(component, property, value)` for **every** registered component
  ("Camera", "MeshRenderer", "Text", "RigidBody", ...; names and properties as in the inspector, case-insensitive),
  `GetComponent(name)` proxy, `GetScript<T>/AddScript<T>/HasScript/RemoveScript`.
  Enum properties are integers, colors are `glm::vec3/vec4`, rotations `glm::quat`.
  Lighting a script may drive the same way: a time of day turns the `DirectionalLight` entity (`SetEulerAngles` on its
  transform; with a `SkyLight` whose `Source` is Atmosphere the sky, its light and the sunset colors follow at once) and
  sets its `Intensity` (lux); `SetProperty("HeightFog", "Density", 0.08f)` thickens the fog (night, a storm), and
  `SetProperty("SkyLight", "AerialPerspectiveScale", 8.0f)` deepens the atmosphere's distance haze (a hazy morning;
  `"AerialPerspective"` false turns it off). Reflection
  probes keep what they were baked with: a moving sun does not relight them (Docs/Manual/Lighting.md).
- `TransformComponent`: local `Get/SetTranslation`, `Get/SetRotation`, `Get/SetScale`, `Get/SetEulerAngles` (radians),
  world `Get/SetWorldPosition`, `Get/SetWorldRotation`, `GetWorldScale`, `GetForward/Right/Up` (-Z is forward).
- `Scene`: `CreateEntity(name, parent)`, `GetEntity(id)`, `FindEntityByName`, `FindEntitiesByTag`, `GetRootEntities`,
  `GetPrimaryCamera`, `Instantiate(prefabOrModel [, translation, rotation, scale] [, parent])` by handle or asset path.
- `Assets`: `Find(path)`, `IsLoaded`, `RequestLoad`, `Release`. `Instantiate` never waits: for an asset that is not
  loaded yet it starts the load and returns a null entity - request assets early (in `OnCreate`) and spawn once
  `IsLoaded`. A requested asset stays loaded while the scene plays (the engine does not unload it to stay within its
  memory budgets); `Release(asset)` ends that once it is no longer needed (e.g. a level's assets after leaving it), and
  stopping play releases everything the scripts requested.
- `Input`: `IsKeyDown/Pressed/Released(Key::W)`, `IsMouseButtonDown/Pressed/Released(Mouse::ButtonLeft)`,
  `GetMousePosition` (viewport pixels), `GetMouseDelta`, `GetScrollDelta`. In the editor, scripts receive device input only
  while the Game view (the tab beside the Scene view) is focused in play mode; positions are in the image's pixels (its
  render resolution). Tools play the game with the `input.*` editor commands (simulated input, see the editor automation skill),
  which reach the scripts whether or not the viewport has the focus. Gamepads and the cursor: see
  [Gamepads and the cursor](#gamepads-and-the-cursor).
- Input timing: `Pressed`/`Released` are transitions since the previous frame, so read them in `OnUpdate` (once per
  frame); `OnFixedUpdate` runs zero or several times in a frame and would miss or repeat them. Held state (`IsKeyDown`,
  sticks) is fine in either. Simulated input (`input.*`, `input.sequence`) lasts whole fixed steps of the game, and
  `play.step` and `input.sequence` run one step per frame: a script that applies held input per fixed step (or scales by
  the frame's `deltaTime`) behaves the same in tests at any frame rate.
- `Time`: `GetDeltaTime`, `GetFixedDeltaTime` (the scene's step: the project's `Scene.Timing` rate when it sets one),
  `GetElapsedTime`, `GetFrameIndex`, `Get/SetTimeScale`,
  `GetUnscaledDeltaTime` and `GetRealTime` (they go on at time scale 0: pause menus, fades), `GetStepAlpha` (how far
  between the last two fixed steps' poses the frame draws what they move; 1 while nothing interpolates).
- Drawn poses: games, Play and Simulate draw what fixed steps move (bodies, characters, what `OnFixedUpdate` moves, what
  rides on them) between its last two poses (the project's `Scene.Timing` Interpolation). Cameras and effects that follow
  a moving body read `GetTransform().GetDrawnPosition()`/`GetDrawnRotation()` in `OnLateUpdate`, or the body judders against
  them. Teleport with the body's or the controller's `Teleport` or, after setting a transform far away in
  `OnFixedUpdate`, `GetTransform().ResetInterpolation()`; move what others ride in `OnFixedUpdate`.
- `Input::GetTypedText()`: the UTF-8 text typed this frame (name entry, chat).
- Input actions (the project's named controls, rebindable by players): `Input::IsActionDown/Pressed/Released("Jump")`,
  `GetActionValue`, `GetActionAxis`, `SetActionMapEnabled`/`IsActionMapEnabled`,
  `GetActionBindings`/`SetActionBindings`, `ResetActionBindings`, `SaveBindings`, the capture
  `BeginBindingCapture(InputDevices)`/`PollBindingCapture`/`CancelBindingCapture`: see
  [Input actions and rebinding](#input-actions-and-rebinding).
- `Graphics` (`StrataScript/Graphics.h`): the players' graphics options, see [Graphics options](#graphics-options).
- `UIElement` (`entity.GetUI()`) and `UI`: the game UI, see [Game UI](#game-ui).
- `Log::Info/Warn/Error/Trace(args...)` - arguments are concatenated (`Log::Info("Health ", health)`).
- `RigidBody` (`GetEntity().GetRigidBody()`), `Physics` (raycasts, overlaps, `Grab`), `Collision` (contact callbacks),
  `Joint` (`entity.GetJoint()`: read, drive, break and repair physics joints),
  `CharacterController` (`GetEntity().GetCharacterController()`: walk, jump, ground state),
  `ParticleSystem` (`GetEntity().GetParticleSystem()`: play, stop, emit, parameters) and `Effects` (`PlayAt`),
  `AudioSource` (`GetEntity().GetAudioSource()`), `Audio` (one-shots, master volume), `Animator`
  (`GetEntity().GetAnimator()`: states, parameters, joints), `Game` (quit, load scenes, the window, save files),
  `Random`, `Timer`, `KeyRepeat`, `Motion` (`LookAt`, `SmoothDamp`): see [Gameplay API](#gameplay-api).

Every call on a missing entity, unknown component or wrong value type fails harmlessly (`false`, empty `optional`,
null entity) and the engine logs a warning naming the calling script.

## Gameplay API

### Physics

Bodies are entities with a `RigidBody` component and colliders (`BoxCollider`, `SphereCollider`, `CapsuleCollider`,
`MeshCollider` on the entity or its descendants). Set up type (Static/Dynamic/Kinematic), mass, friction, layer,
`IsTrigger`, `LockRotation*` and `GravityScale` as component properties (in the scene, or with `SetProperty`).

```cpp
RigidBody body = GetEntity().GetRigidBody();
body.SetLinearVelocity({ 0.0f, 5.0f, 0.0f });      // Dynamic bodies only (velocities can be read from any body)
body.AddImpulse({ 0.0f, 7.0f, 0.0f });             // Changes the velocity at once (jumps, hits)
body.AddForce({ 10.0f, 0.0f, 0.0f });              // Acts during the next fixed step only: apply in OnFixedUpdate
body.Teleport({ 0.0f, 2.0f, 0.0f });               // Moves body and entity at once (respawns), keeps velocities

// Queries see the bodies as of the last fixed step. Layer masks select RigidBody layers (bit n = layer n).
const glm::vec3 down(0.0f, -1.0f, 0.0f);
if (std::optional<RaycastHit> hit = Physics::Raycast(origin, down, 1.1f, Physics::c_AllLayers, GetEntity()))
	grounded = hit->Distance < 1.05f;        // hit->HitEntity, hit->Point, hit->Normal
std::vector<Entity> nearby = Physics::OverlapSphere(center, 3.0f);
```

- `RigidBody`: `Get/SetLinearVelocity`, `Get/SetAngularVelocity` (radians/s), `AddForce`, `AddForceAtPosition`,
  `AddImpulse`, `AddImpulseAtPosition`, `AddTorque`, `AddAngularImpulse`, `Teleport(position [, rotation])`.
- `Physics`: `Raycast` (closest hit), `RaycastAll` (sorted by distance), `OverlapSphere`, `OverlapBox`; triggers are
  skipped unless `includeTriggers` is set, `ignore` skips one entity (usually the caster).
- Collision layers: every body and character controller is on one layer (0-31, `Layer`), and two of them collide only
  when the project's layer matrix lets their layers (everything collides by default). The layers are the project's, the
  same in every scene and prefab: name them and set the matrix in the editor (Project Settings > Collision Layers; or
  `project.setCollisionLayers {layerNames, layerCollisions}`), then use names in code: `Physics::GetLayerIndex("Debris")`
  (-1 for a name the project lacks), `1u << layer` as a query mask, `Physics::SetLayersCollide(a, b, false)` to let two
  layers pass through each other while the scene plays (e.g. a ghost power-up; it lasts until the next scene starts),
  `Physics::GetLayersCollide(a, b)`.
- Worlds (a scene whose World component names a World asset streams its cells around the streaming sources): before a
  teleport or a spawn far away, prefetch and wait, so the ground there exists and has collision:

  ```cpp
  m_Prefetch = World::RequestCellsAround(destination, 10.0f); // WorldCellRequest: cells stream before every source's
  // ... each OnUpdate until it is in:
  if (World::IsLoadedAround(destination, 10.0f))
  {
  	GetEntity().GetRigidBody().Teleport(destination);
  	m_Prefetch.Release(); // they stay while a source is near
  }
  ```

  `World::SetLayerEnabled("Props", false)` unloads a layer's cells (on again with `true`), `World::IsLayerEnabled("Props")`
  answers `std::optional<bool>` (nullopt for a layer the world lacks). Keep the request in a field as its `GetID()` (an
  int) if it must survive a hot reload: `WorldCellRequest(static_cast<uint64_t>(id)).Release()`. In a scene that is no
  world every call fails, reported once.
- The simulation is box3d. Every dynamic body is swept against static ones, so fast bodies do not pass through walls
  and floors; set `ContinuousCollision` on bullets that must not pass through moving (kinematic or dynamic) bodies either.
  Bodies bounce (`Restitution`) only when they hit faster than 1 m/s; damping multiplies the velocity by
  `1 / (1 + damping * h)` in every sub-step `h` (a quarter of the fixed step per collision step), which keeps a little more
  of it than Jolt's `1 - damping * dt` per fixed step: bodies damp slightly less (a damping of 2 leaves 0.55 of the speed
  after a second, not 0.52). A box landing flat may slide a few millimeters. Bodies that start overlapping are pushed
  apart at up to 3 m/s, enough to throw light ones over a wall: spawn them apart, remembering that `Instantiate` with a
  translation sets the root's whole local transform, scale included (1 unless passed), and `InstantiateMany` takes it
  from each matrix; only `Instantiate(prefab)` without a transform keeps the prefab root's scale.
- Moving a body by writing its transform works too (kinematic platforms, editor-like placement) but takes effect at the
  next fixed step; `Teleport` is immediate. Results always name the entity that owns the body (the RigidBody entity,
  also for colliders on its children).

### Joints and grabbing

A joint is an entity with one joint component (`FixedJoint`, `HingeJoint`, `SliderJoint`, `BallJoint`, `DistanceJoint`,
`WheelJoint`, `MotorJoint`), usually a child of the body it holds (body B) with `BodyA` naming what it hangs from (none:
the world); its main axis is its local Y (a door hinge, a lift's slider). Make them in the editor (components) or from
scripts (`AddComponent("HingeJoint")` and `SetProperty`). Scripts read and drive them through `Joint`:

```cpp
Joint hinge = Scene::FindEntityByName("Door Hinge").GetJoint();
hinge.GetType();                    // std::optional<JointType>: Fixed, Hinge, Slider, Ball, Distance, Wheel, Motor
hinge.GetStatus();                  // JointStatus::Pending (bodies not built yet, or no joint: GetType() is nullopt), Active, Broken, Disabled
hinge.GetAngle();                   // Degrees about the axis (hinge, ball twist, wheel steering); GetPosition() meters (slider, distance)
hinge.GetSpeed(); hinge.GetForce(); hinge.GetTorque(); // What it does and holds now (newtons, newton-meters)
hinge.GetBodyA(); hinge.GetBodyB(); // What it connects (a null entity is the world)
hinge.SetMotor(90.0f, 200.0f);      // Speed (deg/s or m/s) and the most torque or force; the motor on (hinge, slider, wheel)
hinge.SetMotorEnabled(false);
hinge.SetLimits(-5.0f, 95.0f);      // And SetLimitsEnabled (hinge, slider, ball twist, wheel suspension, distance)
hinge.SetTarget(0.0f);              // Where the spring pulls (hinge, slider); SetSpringEnabled(true) turns it on
hinge.Break(); hinge.Repair();      // Repair makes it again where its entity is now
hinge.SetEnabled(false);            // Off removes it from the simulation, on makes it again
wheel.SetSteering(20.0f);           // Wheel joints; distance joints SetLength(meters); motor joints SetDriveVelocity(linear, angular)
```

Setters return false (and change nothing) when the joint's type has no such field. Motor speeds, targets, steering and
lengths are drive fields: write them every frame if you like, and they leave a broken joint broken (a wheel that broke
off stays off while the car steers); any other edit of the component repairs it. A `Breakable` joint breaks past its
`BreakForce`/`BreakTorque`, and the scripts of the joint and both bodies hear it:

```cpp
void OnJointBreak(const JointBreak& jointBreak) override // jointBreak.Joint, BodyA, BodyB, Force, Torque
{
	Audio::PlayOneShotAt(SnapSound, GetTransform().GetWorldPosition());
}
```

Pick things up, drag doors and levers with `Physics::Grab` (a spring of 7.5 Hz to the target, as an editor's mouse drag,
at most `maxForce` newtons; 0 is a hundred times the body's weight). A grab of something that cannot move (a wall, the
floor, a kinematic platform) is an invalid `Grab`, without a log: try whatever is under the cursor. With `holdRotation`
the rotation `MoveTo` takes is the body's world rotation, so keep the item's turn relative to the hand from the moment
it is picked up, or it whips round to the camera's rotation:

```cpp
Grab m_Held;                // Not a field: grabs end on a hot reload, so grab again when you find it gone
glm::quat m_HoldOffset;     // The item's rotation relative to the camera when it was picked up
void OnUpdate(float) override // On the player's camera
{
	const glm::vec3 eye = GetTransform().GetWorldPosition();
	const glm::quat look = GetTransform().GetWorldRotation();
	const glm::vec3 hand = eye + GetTransform().GetForward() * 1.5f;
	if (!m_Held.IsValid() && Input::IsActionPressed("Use"))
	{
		if (std::optional<RaycastHit> hit = Physics::Raycast(eye, GetTransform().GetForward(), 2.0f))
		{
			m_Held = Physics::Grab(hit->HitEntity, hit->Point, 0.0f, true); // true: also hold its rotation
			m_HoldOffset = glm::inverse(look) * hit->HitEntity.GetTransform().GetWorldRotation();
		}
	}
	// MoveTo returns false once the grab ended (the body was destroyed, play or a reload let go): drop the handle.
	if (m_Held.IsValid() && (!m_Held.MoveTo(hand, look * m_HoldOffset) || Input::IsActionReleased("Use")))
		m_Held.Release();
}
```

Without `holdRotation` the body hangs from the grabbed point and turns freely (doors, levers, a lamp on a chain); a
target too far for `maxForce` is simply not reached (a 0.5 g grab never lifts the body).

### Particle effects

An entity with a `ParticleSystem` component plays an effect asset (`.stparticles`); its properties (`Effect`,
`PlayOnStart`, `Seed`, scales, `Tint`, `Brightness`, `StopAction`) are the component's. Scripts drive it, and play
effects without an entity for impacts and muzzle flashes:

```cpp
ParticleSystem fire = GetEntity().GetParticleSystem();
fire.Play();                          // From the start once finished, else resumes after Pause
fire.Stop();                          // Stops spawning, the particles live on; Stop(true) clears them at once
fire.Pause(); fire.Restart();
fire.Emit(20);                        // A burst (every emitter; Emit(20, 1): the second); fails while the asset loads
fire.SetParameter("Intensity", 2.0f); // The effect's user parameters: float, glm::vec3 or glm::vec4 (a color)
fire.SetSimulationSpeed(0.5f);        // On top of the component's SimulationSpeed
fire.IsPlaying(); fire.IsAlive();     // Spawning; or particles still alive (exact without a GPU too)

// Effects open along +Y: turn +Y to the surface's normal (never glm::quatLookAt, which turns -Z)
EffectInstance hit = Effects::PlayAt(SparksEffect, hitPoint, glm::quat(glm::vec3(0.0f, 1.0f, 0.0f), normal), 1.0f);
Effects::Stop(hit);                   // One-shots end once nothing of them lives (a looping one once stopped)
```

Request effect assets early (`Assets::RequestLoad` in `OnCreate`) so bursts are not refused while they load. Changes
take effect at the next fixed step. An `EffectInstance` is not a field: a hot reload drops it, and a looping effect
played with `PlayAt` then plays until play stops. So `PlayAt` is for effects that end by themselves (impacts, flashes,
explosions); put looping ones on entities (`ParticleSystem`). Calls from `OnDestroy` when play stops fail quietly.
There is no decal API for scripts yet.

### Character controllers

A player or NPC that walks rather than tumbles: an entity with a `CharacterController` component (an upright capsule
whose bottom is the entity's origin: `Height`, `Radius`, `StepHeight`, `MaxSlopeDegrees`, `Layer`, `GravityScale`,
`PushStrength`, `Enabled`) and no `RigidBody`. Physics moves it every fixed step: it falls, slides along walls, walks up
steps and walkable slopes, follows the ground down and pushes dynamic bodies, and writes the entity's position (never its
rotation: turn the entity yourself).

```cpp
CharacterController controller = GetEntity().GetCharacterController();
controller.Move(direction * Speed);   // Walk velocity (m/s, world space), kept until the next Move; Move(glm::vec3(0)) stops
if (controller.IsGrounded() && Input::IsKeyPressed(Key::Space))
	controller.Jump(5.0f);            // Upward speed at the next fixed step (also in the air: check IsGrounded)
controller.Teleport(spawnPoint);      // Feet at that point, at once (respawns)
controller.GetGroundState();          // GroundState::OnGround, OnSteepGround (sliding), NotSupported, InAir
controller.GetGroundNormal(); controller.GetGroundEntity(); controller.GetGroundVelocity(); // What it stands on
controller.GetVelocity();             // How it actually moved in the last step (zero against a wall)
```

Move from `OnUpdate` (input) or `OnFixedUpdate`; the vertical part of the walk velocity counts only with `GravityScale` 0
(flying, swimming). What it walks on and into reaches its script as `OnCollisionEnter/Exit` (the ground too: the normal
points down to it), triggers it walks through as `OnTriggerEnter/Exit`; raycasts and overlaps find it, and dynamic
bodies land on it. An entity with both a `RigidBody` and a `CharacterController` is the rigid body (with a warning).

### Navigation

Characters that find their way round walls walk a **navigation mesh**: add a surface (`entity.create` with a
`NavMeshSurface` component, or the editor's Create > Navigation > Surface, which sizes its box to the static geometry),
match its `AgentRadius`, `AgentHeight`, `MaxClimb` and `MaxSlope` to the characters, and bake it with `navigation.bake`
(a saved scene; writes `<scene>.stnavmesh`; bake again after moving static colliders). `navigation.status` and
`navigation.findPath` check it without playing.

```cpp
#include <StrataScript/StrataScript.h>   // Navigation.h is part of it

NavPath path = Navigation::FindPath(from, to);   // path.Status: Complete, Partial (as near as it gets), NoPath, NotReady
if (path.IsUsable()) { /* path.Points: the corners, from `from` to (near) `to` */ }
Navigation::FindClosestPoint(position, 2.0f);    // std::optional<glm::vec3> on the mesh
Navigation::Raycast(from, to);                   // std::optional<NavRaycastHit>: the wall met walking along the mesh
Navigation::GetRandomPoint(center, 10.0f, seed); // A point within the radius (same seed, same point): wandering
Navigation::IsReadyAround(position, 5.0f);       // The mesh has loaded there (queries answer nothing before)

NavAgent agent = GetEntity().GetNavAgent();      // An entity with a NavAgent component
agent.SetDestination(player.GetTransform().GetWorldPosition()); // Plans within the next fixed step; call again as it moves
agent.GetStatus();       // NavAgentStatus::Idle, Pending, Moving, Arrived, NoPath, Stopped, Waiting (at a shut door)
agent.Stop(); agent.Resume(); agent.Warp(spawn);  // Hold and walk on; respawn on the mesh
agent.GetRemainingDistance(); agent.GetVelocity(); agent.GetDesiredVelocity(); agent.GetPath(); agent.HasArrived();
```

The `NavAgent` component's `Movement` chooses what moves: `CharacterController` (the entity's controller walks with the
steered velocity: steps, slopes, gravity and pushes as for a player; the default `Auto` picks it when there is one),
`Transform` (the agent moves the entity's position along the mesh) or `Manual` (nothing: read `GetDesiredVelocity`).
`Radius`, `Height`, `MaxSpeed`, `Acceleration`, `StoppingDistance`, `AutoRotate` and `TurnSpeed`, `Avoidance` (None, Low,
Medium, High) and `SeparationWeight` shape the walk; a `Target` entity is followed without a script (`RepathDistance`).
Following a Target with a solid body (a Character Controller, box, sphere or capsule colliders; not a trigger),
`GetRemainingDistance()` and `StoppingDistance` count from where the two touch: the agent is `Arrived` standing beside
the player, so act on `HasArrived()` or a small remaining distance.
Agents never walk where the mesh does not go: a box the mesh does not know blocks a Character Controller agent, which plans
again and then reports `NoPath`. Calling `SetDestination` every frame works, every few frames is enough. Once an agent
with nowhere to go (Idle, Stopped, Arrived, NoPath) has braked it moves its entity no more: `Stop()` it and your own
`CharacterController::Move` (a patrol, a knockback) works again until the next destination.

A door needs a `NavDoor` component on its entity (`component.add` fits its box, `Size` and `Offset`, to the entity's mesh or
colliders; it must span the whole doorway, down to the floor; `WaitDistance`: its width when it swings toward agents), and a bake
with the door shut. `navigation.status` says for each door what is wrong with it, if anything (`state`, `message`). The door's
script then opens and shuts it for agents, without a bake:

```cpp
door.SetProperty("NavDoor", "Open", true);       // Once it has swung out of the way; false as it closes
path.Door;                                       // The shut door that alone keeps a Partial path from its goal, or null
agent.GetDoor();                                 // The shut door the agent walks up to or waits at (Waiting), or null
```

An agent goes round a shut door, or waits in front of it and walks on by itself once it opens. One that may open doors does so
while it is `Waiting`: `agent.GetDoor().GetScript<Door>()->Use()`, or your door script's own call.

### Contacts

Override the contact callbacks on the script of an entity that owns a body (or a character controller):

```cpp
void OnCollisionEnter(const Collision& collision) override  // Solid contacts begin
{
	if (collision.Other.GetTag() == "Enemy" && collision.Normal.y < -0.7f) // Normal points from us to the other
		collision.Other.Destroy();                                        // Safe: destruction happens at frame end
}
void OnCollisionExit(const Collision& collision) override {}
void OnTriggerEnter(const Collision& collision) override {}   // Either body is a trigger (IsTrigger): pickups, zones
void OnTriggerExit(const Collision& collision) override {}
```

They run after the fixed step that found the change, for the scripts of both entities. Every Enter is followed by one
Exit, also when the entity is deactivated meanwhile (a pooled pickup ends its contacts when it is disabled), so
counters of touching bodies stay balanced. `collision.Other` may name an entity that is already gone in an Exit caused by
its destruction: check `IsValid()` before using it.

### Audio

```cpp
AudioSource music = GetEntity().GetAudioSource(); // Entity with an AudioSource component (clip, volume, loop, 3D...)
music.Play();  music.Pause();  music.Stop();  music.Seek(1.5f);  music.IsPlaying();  music.GetPlaybackPosition();
Audio::PlayOneShot(clip, 0.8f);                    // Fire and forget (UI, pickups); pauses and stops with the scene
Audio::PlayOneShotAt(clip, position);              // 3D one-shot heard from the listener
Audio::PlayOneShot(sting, 1.0f, 1.0f, AudioGroup::Music); // Follows the music's volume; Effects is the default
Audio::SetMasterVolume(0.5f);                      // Game-wide volume option
Audio::SetGroupVolume(AudioGroup::Music, 0.4f);    // The players' Music slider (Effects: every other sound); GetGroupVolume
```

Request clips early (`Assets::RequestLoad(clip)` in `OnCreate`): a one-shot whose clip takes longer than a quarter
second to load is dropped. Clip, group (`Music` for the score), volume, pitch, looping and spatial settings are
`AudioSource` properties.

### Animation

Characters are entities with an `Animator` component (a model's root gets one on import: its skeleton and first clip)
whose meshes carry `Skin` components naming it. Its `Controller` is an animation graph (`.stanimator` version 2: state
machines, blends, layers, IK; built with the `animgraph.*` commands, see the editor automation skill, or in the
Animation Graph panel, `Docs/Manual/Animation.md`) or an older version 1 controller (states and transitions,
`animation.createController`). Either way scripts mostly set parameters and let the graph do the rest:

```cpp
Animator animator = GetEntity().GetAnimator();
animator.SetFloat("Speed", glm::length(velocity));   // Idle <-> Walk transitions test it
animator.SetBool("Grounded", grounded);
if (Input::IsKeyPressed(Key::Space))
	animator.SetTrigger("Jump");                     // Consumed by the transition that fires on it
animator.Play("Wave");                               // Jump to a state; CrossFade("Wave", 0.2f) blends to it
animator.Play(clip);                                 // A clip asset directly, without the controller's transitions
animator.SetSpeed(1.5f);
// Animation graphs (version 2 controllers) also take Vector, ID and Target parameters:
animator.SetVector("MoveDirection", localDirection);  // A Blend2D's input, for example
animator.SetID("Stance", "Crouched");
animator.SetTarget("HandTarget", handle.GetTransform().GetWorldPosition()); // A TwoBoneIK with TargetSpace World reaches it
animator.SetJointTarget("HandTarget", "Spine2", glm::vec3(0.2f, 0.0f, 0.3f)); // Or a joint plus an offset in its space
animator.ClearTarget("HandTarget");                  // Unset: the IK is off at once (drive its Enable input to blend out)
std::string state = animator.GetCurrentState();      // "Walk" (empty while a clip plays directly)
float progress = animator.GetNormalizedTime();       // 1.5: halfway through the second loop
if (std::optional<JointTransform> hand = animator.GetJointTransform("Hand_R"))
	sword.GetTransform().SetWorldPosition(hand->Position);

void OnAnimationEvent(std::string_view name) override // A clip setup's "Footstep", a foot phase ("LeftFootDown")...
{
	if (name == "Footstep")
		Audio::PlayOneShotAt(step, GetTransform().GetWorldPosition());
}
```

- Parameters and states are named as in the controller; commands given while it loads apply once it has loaded.
- **Graph parameters** have the types the graph gives them: `SetFloat` (finite), `SetBool` (holds until changed: a
  stance, `Grounded`, a dance that lasts until the player moves), `SetTrigger` (set once when the thing happens; it
  stays set until the transition that tests it fires and consumes it, so a held key must not set it every update:
  `Input::IsActionPressed`, not `IsActionDown`), `SetVector`, `SetID` and the Target setters. A setter of the wrong
  type, or a name the graph lacks, fails (and logs).
- **`Play` and `CrossFade` on graphs** force a state of the graph's state machines by name (`"Locomotion/Dance"`, the
  machine node's id and the state, when two machines have a state of that name); the machine takes it in its next update
  and its own transitions go on from there. `Play` is a fade of 0, which restarts the state if it plays.
  `GetCurrentState` and `GetNormalizedTime` answer for the outermost state machine (with layers, the base's machine
  before a layer's); `Play(clip)` is refused by graphs. Prefer parameters: a transition that tests them keeps the
  graph's blends and time matches.
- **Events from graphs** come from clip setups (`.stclip`, the `clip.*` commands): an ID track's events by their id,
  a Foot track's by their phase's name (`LeftFootDown`, `RightFootPassing`, `RightFootDown`, `LeftFootPassing`), once
  each, when they start. While two clips blend in step (walk into run) both emit their events: ignore a repeat within
  a short interval (the Third-Person sample's `Footsteps` script keeps 0.12 s between steps).
- The Third-Person sample's `ThirdPersonPlayer` is a complete example: `Speed` and `Grounded` every update, the `Jump`
  trigger when it jumps, `Wave` and `ThumbsUp` triggers on input actions while walking or running (an upper-body layer
  plays them over the legs), and a `Dance` Bool held until the player moves.
- **When the graph does not do what the script asks**, look at the update that should have: while playing,
  `animation.debug {"entity"}` gives the latest update's parameters as it began (`consumedTriggers`: which triggers it
  used), the state machines' states and transitions and the nodes that ran with their weights; `animation.record`
  around the action keeps the updates to read afterwards (`animation.debug {"entity", "update": i}`), and
  `animation.setParameter` tries a value without changing the script. The graph editor's Debugger panel shows the same
  (Docs/Manual/Animation.md, "Checking it in play").
- Prefer an `AttachToJoint` component (Animator entity and joint name) over copying joint transforms every frame: the
  animation system places the entity after each pose.
- `ApplyRootMotion` on the component moves the entity by the clip's root travel (walk cycles that do not slide); on an
  entity with a `CharacterController` the controller walks that travel, so walls stop it and it keeps to the ground;
  `CullingMode` `WhenVisible` skips the pose of characters no camera sees, neither them nor their shadows, wherever their
  clips take them (time, events and root motion go on; `GetJointTransform` then reads the latest pose). An animator that
  skins no mesh but moves attached parts poses every frame.

### Game UI

Menus and HUDs are UI canvases (`UICanvas` with `UIRect` children: `UIText`, `UIImage`, buttons, toggles, sliders; see
the editor automation skill for building them with commands). Scripts change what they show and react to the player:

```cpp
Entity ScoreLabel;                                   // Fields pointing at UI elements
Entity PauseMenu;

void OnUpdate(float) override
{
	ScoreLabel.GetUI().SetText("Score: " + std::to_string(score)); // Setting the same text again costs nothing
	if (UI::IsActionPressed(UIAction::Cancel))       // UI/Cancel: Escape or gamepad B unless rebound
	{
		const bool paused = !PauseMenu.IsActive();
		PauseMenu.SetActive(paused);
		Time::SetTimeScale(paused ? 0.0f : 1.0f);    // The menu still works: the UI runs on unscaled time
		if (paused)
			Scene::FindEntityByName("Resume").GetUI().Focus(); // Keyboard and gamepad start there
	}
	if (Input::IsMouseButtonPressed(Mouse::ButtonLeft)) // Never true for clicks the UI took
		Shoot();
}

void OnUIClick(Entity widget) override              // Buttons whose EventTarget is this entity (or on it)
{
	if (widget.GetName() == "Resume")
		Time::SetTimeScale(1.0f);
	else if (widget.GetName() == "Quit")
		Game::Quit(0);
}

void OnUIValueChanged(Entity widget, float value) override // Sliders and toggles
{
	if (widget.GetName() == "Volume")
		Audio::SetMasterVolume(value / 10.0f);
}

void OnUISubmit(Entity widget) override             // Enter in an input field (the player's name, a chat line)
{
	PlayerName = widget.GetUI().GetText();
	UI::ClearFocus();                                // Stop editing: the keyboard is the game's again
}
```

- `UIElement`: `GetText/SetText` (an input field's text, cut to its character limit, else the UIText's),
  `GetImage/SetImage` (UIImage texture), `GetColor/SetColor` (image tint, else text color),
  `IsInteractable/SetInteractable`, `GetValue/SetValue` (slider value, toggle 0/1; switching a toggle on switches the
  others of its group off), `Focus`, `IsFocused`, `GetEntity`. Values set by scripts raise no callbacks.
- `UI`: `GetFocused`, `ClearFocus`, `IsPointerOverUI` (ignore gameplay mouse aiming while it is true),
  `IsActionPressed/IsActionDown(UIAction::Submit/Cancel/Up/Down/Left/Right)`.
- The UI takes the clicks and scrolling that start over it: `Input`'s mouse buttons report nothing for them. Keyboard and
  gamepad navigation (the map `UI`'s actions: by default arrows, d-pad, left stick; Enter, Space or gamepad A clicks)
  moves the focus by itself.
- A widget's callbacks reach the scripts on its entity and on its `EventTarget` (one controller script for a whole menu).
- `Motion::SmoothDamp(current, target, velocity, smoothTime, deltaTime)` eases values (cameras, health bars) without
  overshooting; `Motion::LookAt(from, to)` is the rotation that points -Z at a target.

### Game flow

`Game::Quit(exitCode)` ends the game (an exported game exits with the code, the editor stops play mode).
`Game::LoadScene(handleOrPath)` replaces the running scene; `Game::ReloadScene()` restarts it (e.g. after a game over).
The next scene and what it uses load in the background while the running scene goes on (its scripts keep
running); once it is in (with what it uses where that fits in the memory budgets, else the new scene streams that in as
it draws it), it replaces the running scene between
frames: every entity of the old scene goes away (scripts get `OnDestroy`), so pass state to the next scene through fields
set in that scene, or rebuild it there. Meanwhile `Game::GetSceneLoadProgress()` returns how far the next scene got, in
[0, 1] (a loading bar on a Text entity), and a negative value while no switch is under way. Asking again for the scene
that is loading changes nothing, so `if (lives <= 0) Game::LoadScene(GameOver);` in `OnUpdate` is fine; asking for
another scene replaces the load. A scene named in a field (the next level) is not loaded with the scene that names it.
In the editor `ReloadScene` restarts what play mode runs, including unsaved edits.

### Streaming: sub-scenes, loading progress, many instances

```cpp
SubScene m_Room;                                         // A member: re-create it after a hot reload if needed

void OnCreate() override
{
	m_Room = Scene::LoadAdditive("Levels/Room2.stscene");  // Loads next to what the scene holds; null if not a scene
	Assets::GetLoadProgress(Tree);                         // Starts loading the prefab and all it uses
}

void OnUpdate(float) override
{
	if (m_Room.IsLoaded() && PlayerLeft())
		m_Room.Unload();                                   // Leaves the game at once; its entities go over the next frames (OnDestroy runs)
	if (!m_Planted && Assets::GetLoadProgress(Tree) >= 1.0f)
	{
		std::vector<glm::mat4> transforms;                 // Translation, rotation and scale per instance
		for (int i = 0; i < 100; i++)
			transforms.push_back(glm::translate(glm::mat4(1.0f), glm::vec3(i * 3.0f, 0.0f, 0.0f)));
		const std::vector<Entity> trees = Scene::InstantiateMany(Tree, transforms); // Roots, in order
		m_Planted = !trees.empty();
	}
}
```

- A sub-scene's entities appear over the frames after its scene asset and everything it uses loaded, at most the scene's
  `MaxEntitiesInstantiatedPerFrame` per frame (5000 by default, scene settings), and behave like any other: their scripts
  get `OnCreate`, physics, audio and rendering pick them up. Destroying one of them while the rest still appear is fine:
  its children that did not exist yet are not created (they would have gone with it). They keep the IDs they have in
  their file, so loading the same
  sub-scene twice fails (an error is logged): unload it first. Keep the `SubScene` (or its `GetID()`) to unload it. A
  hot reload starts members that are not fields over, while the sub-scene stays loaded: keep its ID in an `int32_t` field
  as well (IDs count up from 1 per scene) and get it back in `OnReload` with
  `m_Room = SubScene(static_cast<uint64_t>(m_RoomID));`.
- `Assets::GetLoadProgress(asset)` loads what using an asset needs (a prefab's meshes, materials and textures; not other
  scenes it names) and keeps it loaded like `Assets::RequestLoad` until `Assets::Release(asset)`; at 1, instances draw
  complete in their first frame.
- `Scene::InstantiateMany(prefabOrModel, transforms, parent)` makes all instances in one call (much cheaper than a loop
  of `Instantiate`), or none when the asset is not loaded yet or a transform has a zero scale.

### Gamepads and the cursor

```cpp
if (Input::IsGamepadConnected())                                    // Gamepad 0 unless you pass another (0 to 3)
{
	const glm::vec2 stick = Input::GetGamepadStick(GamepadStick::Left); // +x right, +y up; round dead zone, length <= 1
	controller.Move((right * stick.x + forward * stick.y) * Speed);
	if (Input::IsGamepadButtonPressed(GamepadButton::A))             // Xbox layout: A bottom, B right, X left, Y top
		controller.Jump(5.0f);
	const float throttle = Input::GetGamepadAxis(GamepadAxis::RightTrigger); // 0 released to 1 pressed, dead zone 0.15
}
Input::SetCursorMode(CursorMode::Locked);  // Mouse look: hidden and kept in the window; read Input::GetMouseDelta()
Input::SetCursorMode(CursorMode::Normal);  // Menus (Hidden hides it over the game without locking)
```

`GetGamepadAxis(axis, gamepad, deadZone)` takes a dead zone (pass 0 for the raw value). The cursor mode applies while the
game has the input: in the editor while the Game view is focused (Shift+F1 frees the cursor, clicking the game view
takes it again, stopping play gives it back). Tools press buttons and move sticks with `input.gamepadButton` and
`input.gamepadAxis`.

### Input actions and rebinding

Read player controls through the project's input actions (Project Settings > Input Actions, or the
`inputActions.setMap`/`setAction` commands; define them before the scripts that read them), not fixed keys, wherever a
player could want another control:

```cpp
if (Input::IsActionPressed("Jump"))                     // Button: IsActionDown/Pressed/Released, like keys (read in OnUpdate)
	controller.Jump(5.0f);
const glm::vec2 move = Input::GetActionValue("Move");   // Vector2: sticks or 2D:Key/W,Key/S,Key/A,Key/D; dead zone applied, length <= 1
const float steer = Input::GetActionAxis("Steer");      // Axis: -1 to 1 (1D:Key/A,Key/D, Gamepad/LeftX...)
Input::SetActionMapEnabled("Vehicle", inCar);           // Off: held actions release once, then read as up; maps start as the project says
```

- Names: `"<Map>/<Action>"`, or the bare name when no other map has an action of that name (case is ignored). The map
  `UI` (`Submit`, `Cancel`, `Up`, `Down`, `Left`, `Right`: what menus navigate with) always exists, so a game's own `Left`
  is read as `"Gameplay/Left"`. Unknown and ambiguous names read as up and log a warning naming the script (once per
  function).
- A rebinding menu: `Input::GetActionBindings("Jump")` lists the binding texts (`Key/Space`, `Mouse/Left`, `Gamepad/A`,
  `Gamepad/LeftX+`, `Gamepad/LeftStick`, `1D:...`, `2D:...`); `Input::SetActionBindings("Jump", {"Key/J", "Gamepad/B"})`
  replaces them for the player from the next frame on (false, changing nothing, when one is no binding or one the kind
  cannot use: a Button takes keys, buttons and half axes; an Axis also whole axes and 1D composites; a Vector2 sticks
  and 2D composites; at most 8; `{}` unbinds); `Input::ResetActionBindings("Jump")` (no name: every action) restores the
  project's. Call `Input::SaveBindings()` when the menu closes: the engine keeps them in the game's save directory (not
  among `ListSaveFiles`) and loads them when the game starts (in the editor at every Play, from `<project>/.strata/Saves`).
- "Press a control": `Input::BeginBindingCapture(InputDevices::All)` (`Keyboard`, `Mouse`, `Gamepad`,
  `KeyboardAndMouse`), then `Input::PollBindingCapture()` every frame until it returns the binding (once; nullopt while it
  listens), which goes to `SetActionBindings`. Meanwhile every action reads as up and the captured control stays up for
  actions until released, so the press moves no action (Escape does not close a menu that closes on `UI/Cancel`) and a
  left click captured presses no UI button; `Input::IsKeyPressed` and the other device reads see it as any press. Give up with
  `Input::CancelBindingCapture()` after a timeout; play stopping cancels it. A test drives it with `input.key` or
  `input.gamepadButton` while the menu listens.
- Tools press actions' bindings with the `input.*` commands (`input.key`, `input.gamepadButton`...).

### Graphics options

A settings menu offers the project's Graphics Quality (Project Settings > Graphics Quality, the section
`Renderer.Quality`) to players by name:

```cpp
Graphics::SetPreset(QualityPreset::Low);         // Low, Medium, High, Ultra; GetPreset() reads it (Custom: none of them)
Graphics::Set<int32_t>("ShadowCascades", 2);    // A row of the presets: the preset becomes Custom, from the look in effect
Graphics::Set("FilmGrain", "Off");              // A players' row (AntiAliasing, MotionBlur, DepthOfField, FilmGrain,
                                                // ChromaticAberration): every preset leaves it alone, the preset stays
Graphics::Set("ShadowResolution", "2048");      // A Choice row takes a choice's name (never its position)
Graphics::Get<std::string>("ShadowResolution"); // The value in effect; Get<int32_t>, Get<float>, Get<bool> for the others
Graphics::Reset();                              // A name, or none: every choice; the project's (or the recommended) quality applies
Graphics::Save();                               // Kept for the next run (the engine's GraphicsOptions.json)
```

- `Graphics::Options()` lists every option (`Name`, `Title`, `Description`, `Type`, `Min`/`Max`, `Choices`, `Source`:
  Project, Player, CommandLine or Recommended: an exported game whose project keeps the default preset, High, starts a
  player who chose none with what suits their graphics card, and `Graphics::Reset("Preset")` returns to it) in the engine's order, "Preset" first; `FindOption(name)` one of them. Read and set them
  by name: rows a later engine adds appear without new code.
- A menu row of four toggles in one toggle group (Low to Ultra): call `SetPreset` and `Save` on the toggle's event with a
  value of 1 and ignore the 0 events (switching one on switches the others off first; acting on those would switch the
  clicked one off again); show the preset in effect with `GetPreset()` when the menu opens. The Third-Person sample's
  `SettingsMenu` does this.
- Changes apply from the next frame; a shadow resolution change rebuilds the shadow maps once (a menu, not gameplay).
  `StrataRuntime --quality` fixes the preset for one run: a choice made then is kept as the player's and its `Source`
  reads CommandLine. In the editor, play loads the saved choices from `<project>/.strata/Saves` and forgets unsaved ones
  when it stops; `graphics.resetPlayerOptions` deletes the file.

### The window and save files

```cpp
Game::SetWindowMode(WindowMode::Fullscreen);   // Windowed, Fullscreen (exclusive), Borderless
Game::SetResolution(1920, 1080);               // Pixels; false outside 1 to 16384
Game::SetVSync(false);
glm::uvec2 size = Game::GetWindowSize();       // What the game renders at now
std::string title = Game::GetTitle();          // The project's title (its name without one): what a main menu writes
bool here = Game::IsFocused();                 // False while the player is in another program: pause, or turn sound down
AssetHandle level = Game::GetScene();          // The running scene's asset: what a save keeps for Game::LoadScene

Game::WriteSaveFile("Slot 1", "level=3;score=1200");     // Text or std::span<const uint8_t>; replaces the file whole
std::optional<std::string> slot = Game::ReadSaveText("Slot 1"); // Nothing when there is no such save (yet)
std::vector<std::string> slots = Game::ListSaveFiles();  // Sorted names
Game::DeleteSaveFile("Slot 1");
```

`Game::IsFocused` is the focus of the window the game runs in: in play mode the editor's own window, so a click in the
Inspector is no loss; a headless game is always focused. Pause when it turns false, not while it is false, so that a game
started behind other windows runs (the First Person kit's `PauseMenu`); `input.focus {"focused": false}` tests it. A
minimized game (Alt+Tab minimizes a fullscreen one) stands still and silent, and its first update once it is back still
reads false.

Window requests apply after the frame in an exported game; the editor's play mode only records them (`editor.status
{"sections": ["game"]}`, a notice over the Game view, whose "Game's request" resolution renders at it), its own window stays. Saves go to `<user data>/<Game>/Saves` in an exported
game and to `<project>/.strata/Saves` in the editor. Names are 1 to 64 ASCII letters, digits, spaces, `-`, `_` and `.`
(not first or last), without `..` (no paths); the calls read and write the disk before they return, so save at quiet
moments (checkpoints, menus) and keep saves small.

`SaveData` (StrataScript/SaveData.h, runs in the module over those calls) is a game's progress as one save file, so you
need no format of your own: keyed ints, floats, strings and vectors, plus records of entities (active state and local
transform).

```cpp
SaveData save;
save.SetInt("Level", level);
save.SetVector("Checkpoint", player.GetTransform().GetWorldPosition());
save.RecordEntities("Coin");                     // Every entity tagged Coin, and that these were all of them
save.Write("Slot 1");

SaveData loaded;
if (loaded.Read("Slot 1"))                       // False, changing nothing, for no file or one that holds no save
{
	level = static_cast<int32_t>(loaded.GetInt("Level", 1)); // Fallbacks for absent keys (or keys of another type)
	loaded.RestoreEntities("Coin");              // Recorded coins as they were; coins collected before the save are destroyed
}
```

`RecordEntity(entity)` and `RestoreEntities()` do the same for single entities (doors, switches, moved crates). Records
are by entity id: the entities a scene was made with keep their ids in every run, spawned ones do not (save what they
stand for as values). Floats are written bit-exactly.

### Text, spawning and other building blocks

- On-screen text (score, lives, messages): a `UIText` element on a UI canvas (it scales with the screen); change it with
  `entity.GetUI().SetText("Score: " + std::to_string(score))` (see [Game UI](#game-ui)).
- Spawning: `Scene::Instantiate(prefab, position)` (request the prefab early; this form sets the root's scale too, 1
  unless passed: pass the prefab's scale when its root is scaled), `Scene::InstantiateMany` for many at once,
  `Scene::CreateEntity` plus `AddComponent`/`SetProperty` for simple shapes; `entity.Destroy()` removes it at the end of
  the frame.
- `Random` (StrataScript/Gameplay.h): seedable and deterministic on every platform - `Random random(seed);
  random.Range(1, 6); random.Range(-1.0f, 1.0f); random.NextFloat(); random.Chance(0.25f); random.Seed(seed)`.
- `Timer`: `Timer spawn(2.0f, true);` then `for (int32_t i = spawn.Update(deltaTime); i > 0; i--) SpawnEnemy();`
  (`Start`, `Stop`, `IsRunning`, `GetRemaining`, `GetProgress`). Pass scaled delta times so pauses stop it. A duration that is
  not positive leaves the timer stopped (a designer's 0 never floods the game).
- `KeyRepeat`: `KeyRepeat left { Key::Left, 0.2f, 0.05f };` and `if (left.Update(deltaTime)) MoveLeft();` - fires on
  the press, after the delay, then at the interval while held (menus, falling-block games).
- Helpers and other members that are not fields start over on hot reload: keep what matters in fields, re-create the
  rest in `OnReload`.

### Recipes

A platformer player: a dynamic capsule body with `LockRotationX/Y/Z` set (so it does not tip over), friction 0, a
`Text` entity named "HUD" for the score, and the input actions `Gameplay/Move` (Axis: `1D:Key/A,Key/D`,
`Gamepad/LeftX`) and `Gameplay/Jump` (Button: `Key/Space`, `Gamepad/A`).

```cpp
class Player : public Script
{
public:
	float Speed = 6.0f;
	float JumpSpeed = 7.0f;
	int32_t Coins = 0;
	AssetHandle CoinSound;

	void OnCreate() override { Assets::RequestLoad(CoinSound); }

	void OnFixedUpdate(float) override
	{
		RigidBody body = GetEntity().GetRigidBody();
		glm::vec3 velocity = body.GetLinearVelocity();
		velocity.x = Input::GetActionAxis("Gameplay/Move") * Speed; // Held state: safe to read in OnFixedUpdate
		body.SetLinearVelocity(velocity);
	}

	void OnUpdate(float) override
	{
		const glm::vec3 feet = GetTransform().GetWorldPosition();
		const glm::vec3 down(0.0f, -1.0f, 0.0f);
		const bool grounded = Physics::Raycast(feet, down, 1.1f, Physics::c_AllLayers, GetEntity()).has_value();
		if (grounded && Input::IsActionPressed("Gameplay/Jump")) // A press: read in OnUpdate
		{
			RigidBody body = GetEntity().GetRigidBody();
			glm::vec3 velocity = body.GetLinearVelocity();
			velocity.y = JumpSpeed;
			body.SetLinearVelocity(velocity);
		}
		if (feet.y < -20.0f)
			Game::ReloadScene(); // Fell off the level
	}

	void OnTriggerEnter(const Collision& collision) override
	{
		if (collision.Other.GetTag() != "Coin")
			return;
		Entity coin = collision.Other;
		coin.Destroy();
		Coins++;
		Audio::PlayOneShot(CoinSound);
		Scene::FindEntityByName("HUD").SetProperty("Text", "Text", "Coins: " + std::to_string(Coins));
	}
};
```

A falling-block game needs no physics: keep the grid in the script, show cells as entities and move them with
`TransformComponent::SetTranslation`.

```cpp
class Board : public Script
{
public:
	int32_t Seed = 1;
	float DropInterval = 0.5f;

	void OnCreate() override
	{
		m_Random.Seed(static_cast<uint64_t>(Seed));    // The same seed gives the same pieces
		m_Drop.Start(DropInterval, true);
	}

	void OnUpdate(float deltaTime) override
	{
		if (m_Left.Update(deltaTime))
			TryMove(-1, 0);
		if (m_Right.Update(deltaTime))
			TryMove(1, 0);
		for (int32_t drops = m_Drop.Update(deltaTime); drops > 0; drops--)
		{
			if (!TryMove(0, -1))
				LockPieceAndSpawn(m_Random.Range(0, 6)); // Destroys full rows' cell entities, Game::Quit on game over
		}
	}
private:
	bool TryMove(int32_t dx, int32_t dy);         // Definitions omitted: grid bookkeeping
	void LockPieceAndSpawn(int32_t pieceType);

	Random m_Random;
	Timer m_Drop;
	KeyRepeat m_Left { Key::Left, 0.2f, 0.05f };
	KeyRepeat m_Right { Key::Right, 0.2f, 0.05f };
};
```

## Rules

- Use the engine only from callbacks, on the thread that calls you. Never call it from threads you start.
- Do not keep `T*` from `GetScript<T>()` across frames - fetch it when needed (the target may be destroyed or reloaded).
  Store `Entity` values instead; check `IsValid()`.
- Exceptions thrown by a script disable that instance (logged with the message); other scripts keep running.
- A crash (null pointer, division by zero, stack overflow; on Windows also `abort()` or a failed `assert()`, which end
  the process on Linux and macOS) disables the whole module (`ScriptEngine::IsFaulted`; hosts
  such as the editor stop play mode) and the log names the class, callback and entity. Fix it and rebuild; reloading the
  module clears the fault.
- Never block: no sleeps, no busy loops, no synchronous file or network I/O. An infinite loop freezes the editor.

## The workflow in a game project (through editor commands)

An agent drives the editor through its commands (`StrataCLI` / MCP tools, or `StrataEditor --commands script.json`);
every step below is a command, and source files are written with your own file tools.

1. **Project.** `project.create {"directory": "<absolute>", "name": "Tetris"}` creates `Tetris.stproj`, `Assets/` and
   `Scripts/` with a `CMakeLists.txt` (do not change the module's name or output directory) and an example script
   `Scripts/Spinner.cpp`; with `"template": "basic3d"` it also saves a lit start scene (camera, sun, sky, ground). Older projects get the same with `script.init {"example": true}`. `script.status` shows the
   script directory (`sourceDirectory`), the module file the build produces (`projectModule`, and `projectModuleBuilt`)
   and, once a module is loaded, its name (`moduleName`, empty before) and file (`module`).
2. **Write scripts.** `script.create {"class": "Player", "fields": {"Speed": "float", "Target": "entity"}}` writes
   `Scripts/Player.cpp` with the class, `OnCreate`/`OnUpdate` and the fields (`"template": "empty"` for the bare class;
   `"path": "Gameplay/Player.cpp"` for another place; it refuses names the project or the SDK declare); or put
   `.cpp`/`.h` files anywhere under `Scripts/` yourself (one `ST_SCRIPT_CLASS` per class, see above). New files are
   picked up by the next build. Folders whose names start with `.` and build trees (folders holding a `CMakeCache.txt`)
   are neither compiled nor watched. `script.list` names every source file with the classes it registers (find the file
   of a class before changing it). `script.open {"file": "Scripts/Player.cpp", "line": 12}` shows a file to the person
   at the editor in their code editor.
3. **Build.** `script.build` (waits by default) configures CMake on the first run and after files were added or removed
   (a few seconds) and builds with the editor's configuration and a C++ toolchain (`script.status` -> `toolchain`) into
   `.strata/Scripts/Bin`, then loads the module. In a source checkout that is the engine's toolchain; a downloaded
   Strata finds one on the machine (Windows: Visual Studio 2022 17.10 or later or 2026 with the C++ workload, or its
   Build Tools, and CMake; Linux: g++ or clang++, Ninja or Make, and CMake 3.25 or later; macOS: the Xcode Command Line
   Tools and CMake), and without one the build fails naming what to install. On failure the command fails with the first
   errors (`File(Line,Column): error C2065: ...`, undefined references or symbols of the linker, CMake
   errors), followed by the end of the build log when only summaries such as `ld returned 1 exit status` were found;
   `script.status` -> `build.last` lists every diagnostic (`file`, `line`, `column`, `severity`, `code`, `message`)
   and the end of the build log (`log`). Fix and build again. One build runs at a time (a second request fails while
   one runs; `script.build {"wait": false}` returns at once and `script.status` -> `build.running` tells when it is
   done). The build output also streams into the editor log (`log.read`). On Windows (Visual Studio generator) a project
   whose folder path is too long for MSBuild (more than about 133 characters) builds in a per-user folder instead
   (`script.status` -> `build.last.buildDirectory`); only when even that is too deep does the build fail with "The
   project's path is too long". **Play builds first:** `play.start` builds the scripts when their sources changed since
   the last build (or the module is not loaded while scenes use scripts) and answers once the game plays (with
   `built: {build, seconds, reason}`), or fails with the build's errors; `script.status` -> `playBuildsFirst` says
   whether it will. `play.start {"build": false}` plays what is loaded.
4. **Inspect.** `script.status` -> `classes` lists every class with its fields (`name`, `type`, `default`) and
   implemented callbacks. `script.get {"entity": "<id>"}` shows the field values of an entity's scripts: what the scene
   stores, or while playing what the live instances hold now.
5. **Attach.** `script.add {"entity": "<id>", "class": "Player", "fields": {"Speed": 4.5, "Target": "<entity id>",
   "Bullet": "Prefabs/Bullet.stprefab"}}`; change one field with `script.setField {"entity", "class", "field", "value"}`
   (value `null` resets to the class default); detach with `script.remove {"entity", "class"}`. These are undoable,
   validated against the loaded module (class names, field names and types), and need a built module. Field values:
   bool, integer, number, arrays for vec2/3/4, `[x, y, z, w]` or Euler degrees `[pitch, yaw, roll]` for quaternions,
   text, an entity ID, an asset handle or path. Save the scene (`scene.save`) to keep them.
6. **Play and observe.** `play.start`, `editor.wait {"frames": 60}`, then read state with `component.get`,
   `entity.find`, `scene.hierarchy`; script `Log::Info(...)` output is in `log.read`. Play it like a person with
   simulated input: `input.key {"key": "Left"}` (a tap), `{"key": "Space", "steps": 20}` (held for 20 fixed steps: input
   durations count the game's fixed steps, its `OnFixedUpdate` ticks, not frames; `seconds` gives game time), `input.mouseMove`,
   `input.mouseButton`. While playing, `script.setField` changes the live instance too (and the running copy only:
   `play.stop` discards it).
7. **Iterate with hot reload.** Edit the sources and `script.build` again while the scene plays: the module is reloaded
   in place, every instance keeps its field values (same name and type) and gets `OnReload` instead of `OnCreate`.
   A build that fails keeps the running module. `script.reload` reloads the module file without building.
8. **Crashes.** A crash (null pointer, division by zero, stack overflow) stops play mode; the log and `script.status` ->
   `fault`/`lastFault` name the module, class, callback, entity and the crash, and, once `symbolized` is true (a moment
   later), `location` (`file` and `line` on Windows from the module's PDB, the `function` elsewhere) and the `stack`
   (innermost first; frames with `inlined: true` are calls the compiler inlined at the same address as the frames after
   them, so `location` is the line that ran even in an optimized build). `play.start` fails until the module is
   rebuilt (`script.build`; after a crash a successful build loads the module again even when nothing had to be
   compiled, e.g. when you fixed a field value with `script.setField`) or reloaded (`script.reload`). An exception
   thrown by a script only disables that instance (the message is logged).
9. **Ship.** `project.setStartScene`, then `project.export {"directory": "<absolute, outside the project>"}` writes the
   game: the runtime executable, the asset pack, the script module (the one the editor runs) and the `.stgame`
   manifest naming it. The exported game loads the module before its start scene; run it headless with
   `<Game> --headless --frames 600` to check it (exit code 2 means the scripts crashed). Export refuses while a build
   runs, when the module file changed since the editor loaded it (e.g. a build whose module did not load: fix it, or
   `script.reload`), and when scenes use scripts but no module is loaded. A pruned export (`"prune": true`) ships only
   the assets scenes reference: assets scripts load by path need `project.setExportSettings {"alwaysInclude": [...]}`.

The UI does the same with Scripts > New Script... (which starts a build, so that the new class can be attached once it
finished), Scripts > Build Scripts (Ctrl+B), the toolbar's Play (which builds first when the sources changed since the last
build) and Build Scripts buttons, the Problems panel (build errors and crashes; a double click opens the line in the
external editor, Scripts > External Editor..., the Preferences page that lists the editors found on the machine), the Content Browser's
Scripts root (the script files with their classes, below the asset folders; what `script.list` returns) and the
inspector's Script section (add a class from the module, edit fields with their default shown and a reset button). People's guide:
`Docs/Manual/Scripting.md` in the Strata folder (a download or a source checkout).

## Building outside the editor

A game's `Scripts/CMakeLists.txt` uses the StrataScriptCore package (`STRATA_ENGINE_DIR` names the Strata folder that
holds `StrataScriptCore/`, a downloaded release or a source checkout; `script.build` sets it):

```cmake
cmake_minimum_required(VERSION 3.25)
project(MyGameScripts CXX)
set(STRATA_ENGINE_DIR "" CACHE PATH "The Strata folder, a source checkout or an installation")
find_package(StrataScriptCore CONFIG REQUIRED PATHS "${STRATA_ENGINE_DIR}/StrataScriptCore/CMake" NO_DEFAULT_PATH)
strata_add_script_module(MyGameScripts SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
```

Build it with the toolchain and configuration `script.status` -> `toolchain` names once its `found` is true (a
downloaded Strata finds its toolchain in the first `script.build`; `engineDirectory` is the value for
`STRATA_ENGINE_DIR`). The editor watches the module it runs and reloads it when the file changes (an IDE build works
too). Rebuilding while the game runs is safe with hot reload enabled
(`ScriptEngine::SetHotReloadEnabled`, on in the editor): the engine then runs a private copy of the module and reloads
the new build once the file is completely written. A build that fails to load (or crashes while loading) leaves the
running version in place. Field values survive the reload when the field keeps its name and type. Without hot reload
(shipped games) the module runs from its file. In a source checkout, the engine's test modules use
`strata_add_script_module(<Target> SOURCE_DIR <dir>)` directly and load with `script.load {"path": "<module file>"}`.

Prefer static libraries for third-party code in scripts. Shared libraries the module links against must sit next to the
module file (Windows) or be reachable through its RUNPATH (Linux, macOS; `$ORIGIN` does not work under hot reload,
because the module then runs from a private copy; Docs/DeveloperGuide.md in a source checkout has the details).

## Testing scripts

A game project tests its scripts with command scripts (`StrataEditor --commands`, see the `strata-make-a-game` skill,
"Leave a regression test"). The rest of this section is for a source checkout of the engine.
Engine-side tests load a module, play a scene and inspect fields: see `StrataTests/src/Scripting/` (helpers in
`ScriptTestUtils.h`: `ScopedScriptEngine`, `AddScriptEntry`, `AddFieldOverride`, `GetField<T>`, `RunFrames`).
Editor-side tests drive the script commands on a new project with in-tree modules (`script.load`):
`StrataTests/src/Editor/EditorScriptTests.cpp` (`ScriptHarness`). Tests that compile a project's scripts for real
(`script.build`, hot reload, diagnostics) are `package` tests: doctest suites named `Package*`
(`ScriptBuildPackageTests.cpp`) and `StrataTests/Editor/ScriptsEndToEnd.cmake` (the real editor and exported game).

## Extending the script API: the feature test

Source checkout only (changing the engine's script API): `StrataTests/FeatureTest/Scripts/` is a script module that uses
the **whole** SDK in the feature scene
(`StrataTests/FeatureTest/Assets/Scenes/Feature.stscene`), and `StrataTests.FeatureTest` fails when any public SDK
function or macro is unused there, or any host function of `StrataScriptHostAPI` is never called during the run.
When you add or change script API:

1. Use it in the feature script whose topic fits (`EntityFeatures`, `ComponentFeatures`, `TransformFeatures`,
   `FieldFeatures`, `LifecycleFeatures`, `TimeFeatures`, `InputFeatures`, `SpawnFeatures`, `ScriptFeatures`,
   `PhysicsFeatures`, `PhysicsApiFeatures`, `CollisionFeatures`, `CharacterFeatures`, `AudioFeatures`,
   `AnimationFeatures`, `GameFeatures`, `LogFeatures`), or
   add a class deriving from `FeatureTest::FeatureScript` on a new entity of the scene. Verify the effect with
   `Expect(condition, "what is checked")` and set `Completed = true` when the scenario ended; journal `OnCreate` with
   `Journal(*this, "<Class>", "OnCreate")`. Keep state that spans frames in fields: the runner hot reloads the module
   after frame 100. The coverage check counts a call only on the class it belongs to:
   call static functions as `Class::Name(...)` and member functions on a receiver of declared type (`Entity target =
   ...; target.Name(...)`), see `StrataTests/src/FeatureTest/SDKReader.h`.
2. A new host function is also appended to `ST_SCRIPT_HOST_FUNCTIONS` in `ScriptHostAPI.cpp` (the build fails until
   it is). A new field type, callback or asset type is picked up automatically by the coverage checks: declare a field
   of the new type in a feature script, register it with `ST_SCRIPT_FIELD` and override it in the scene; implement the
   callback in a feature script that runs and journal its first call (`Journal(*this, "<Class>", "<Callback>")`, as
   `LifecycleFeatures` does); add such an asset.
3. Input the scripts need is simulated by `PlayFeatureScene` (`StrataTests/src/FeatureTest/FeatureTestUtils.cpp`);
   messages logged on purpose belong in `c_ExpectedLogMessages` there (any other warning or error fails the run).
4. Run `StrataTests.exe --test-suite=FeatureTest,Editor.FeatureTest` (or `ctest -L feature`). A failure names the
   class, entity and check, the unused SDK function or the uncalled host function.
