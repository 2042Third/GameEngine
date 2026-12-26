# Navigation

Characters find their way around walls with a **navigation mesh**: the surface they can walk, baked from the level's
static colliders. Scripts ask it for paths, and **NavAgents** walk it on their own, around the walls and each other.
This guide is for people working in the editor; the [Developer Guide](../DeveloperGuide.md#navigation) explains how the
engine does it, and the [strata-scripting skill](../../.claude/skills/strata-scripting/SKILL.md) has the script side for agents.

## Bake the walkable surface

1. **Add a surface.** In the Hierarchy, **Create > Navigation > Surface** (Shift+A in the Scene view) adds a
   **Navigation Surface** entity whose **NavMesh Surface** component's box (Use Bounds, Bounds Size) covers every static
   collider of the scene with a meter to spare, and whose agent settings fit the scene's Character Controllers (the widest
   radius, the tallest height, the highest step and the steepest slope). A scene has one surface: when it has one, the
   menu selects it. Its box is drawn with the colliders. A level with a roof or a ceiling: lower the box's top (Bounds
   Size Y) below it, or the roof's top is walkable too.
2. **Match your characters.** The surface's settings describe the widest character that walks it: **Agent Radius** (walls
   are kept this far from where it walks), **Agent Height** (the lowest overhang it passes under), **Max Climb** (its
   Character Controller's Step Height) and **Max Slope** (its Max Slope). Smaller **Cell Size** and **Cell Height** follow
   the level more closely and bake slower (half the radius keeps narrow doors open). **Include Layers** chooses which
   collision layers count; **Min Region Area** drops tabletops and other small islands.
3. **Bake.** The surface's **Bake** button in the Inspector (or **Entity > Bake Navigation**; agents use
   `navigation.bake`) bakes in the background and writes `<scene>.stnavmesh` next to the scene: the first bake creates
   the asset and sets the surface's **NavMesh** (one undo step), later bakes rewrite it and rebuild only the tiles whose
   colliders or settings changed. Save the scene first: a scene never saved has no folder for the asset. Only static
   colliders count (a Rigid Body of type Static, or colliders without a Rigid Body); bodies that move, triggers and
   inactive entities do not.
4. **Look at it.** Select the surface (or an agent): the Scene view draws the walkable surface in blue, its outline, and
   its edges where characters cannot step off, within 150 m of the camera. The view's **NavMesh** chip (shown while the
   scene has a surface) keeps it drawn whatever is selected. While the game plays it also draws, in yellow, the way each
   agent still has to go.

The Inspector's status line says how many tiles and polygons the last bake made and when; it warns when the surface's
settings changed since (bake again). The bake warns when a Character Controller of the scene is wider than the Agent
Radius (paths may lead it through gaps it does not fit) or steps higher than the Max Climb (the mesh leaves out steps it
could climb); it names the character and the value to set. It also warns when the Agent Height is more than 255 cells of
Cell Height (nothing would be walkable).

Change the level, then bake again: only the tiles whose colliders or settings changed are rebuilt (`navigation.bake`
rebuilds every tile unless it is given `scope: "stale"`). A bake happens in the
editor only; games load the baked asset.

## Paths in scripts

`Navigation::FindPath(from, to)` returns the corners of the shortest path along the surface (`NavPath`: a status and its
points). `Complete` reaches the goal; `Partial` ends as near an unreachable goal as the surface allows; `NoPath` means
the start or the goal is not on the surface (within 2 m across and 4 m up or down); `NotReady` means the mesh has not
loaded yet. A path has at most 256 corners: a longer one is cut there and is `Partial`. `FindClosestPoint` (the nearest
point of the surface within a straight-line distance; any distance is cheap), `Raycast` (a walk along the surface that
stops at its edge), `GetRandomPoint` (repeatable by its seed) and `IsReadyAround` complete the queries.

## Doors

The surface knows nothing of bodies that move, so a door needs a **Nav Door**: agents then go round the door while it is
shut, or wait in front of it, and walk on as soon as it opens.

1. **Select the door and add it** (Add Component > Navigation > Nav Door, on the door's own entity). Its box takes the size of the
   door's mesh or colliders; the Scene view draws it in red, crossed out, while the door is shut and in cyan while it is open.
   The box must span the whole doorway, down to the floor: where the door is narrower, widen **Size**. Size and **Offset** are
   in meters along the entity's axes and grow with its Scale. **Fit** takes the door's size again. The door stands shut in the
   edited scene.
2. **Bake.** The bake marks the ground under the box. The Inspector then says "Shut: agents go round it, or wait in front of
   it" or "Open: agents walk through", or what keeps the door from working and what to do: moved or resized since the bake
   (with a **Bake** button there), agents pass beside the box, something static in the doorway. The surface says how many
   doors changed since its bake.
3. **Open** is what the game changes while it plays, at once and without a bake. Without a script that sets it, agents wait
   for ever. A sliding door of your own is below; the First Person kit's door does it already.
4. **Wait Distance** is how far from the door agents wait. A door that swings toward them needs its own width (1 m), or it
   opens into them; a sliding door needs none.

The door's own colliders are no walls to the bake, with or without a Rigid Body. A frame around it stays one, whether it is an
entity of its own or below the door.

Select the door, or turn on the view's **NavMesh** chip, to see its doorway on the surface: red while it is shut, green while
it is open.

When a shut door is the only way, `FindPath` is `Partial`, ends in front of the door and names it (`path.Door`). An agent
walks up to it, its status is **Waiting** and `GetDoor()` names the door; several agents queue there. When the door opens they
walk on in the next fixed step. Agents on their way elsewhere take the opened door when that is shorter. A door that shuts
before an agent sends it another way, or lets it wait. A door that is destroyed or deactivated is open.

### A sliding door

A door that slides aside when the player comes near, and tells agents:

1. **Create > Cube**, scaled to fill the doorway (its Dimensions row takes meters). Add a **Rigid Body** and set its Type to
   Kinematic, since the script moves it. Add a **Nav Door**, then bake.
2. **Scripts > New Script...**, named `SlidingDoor`; replace everything in the file with this and press **Ctrl+B**:

```cpp
#include "StrataScript/StrataScript.h"

using namespace Strata;

class SlidingDoor : public Script
{
public:
	float OpenDistance = 3.0f; // Meters from the player at which it opens
	glm::vec3 Slide = glm::vec3(1.2f, 0.0f, 0.0f); // Where it goes from where it stands, in meters
	float Seconds = 0.5f; // How long it takes

	void OnCreate() override
	{
		m_Shut = GetTransform().GetTranslation();
		m_Doorway = GetTransform().GetWorldPosition();
	}

	void OnFixedUpdate(float deltaTime) override
	{
		const Entity player = Scene::FindEntityByName("Player");
		const bool open = player && glm::distance(player.GetTransform().GetWorldPosition(), m_Doorway) < OpenDistance;
		m_Opened = glm::clamp(m_Opened + (open ? deltaTime : -deltaTime) / Seconds, 0.0f, 1.0f);
		GetTransform().SetTranslation(m_Shut + Slide * m_Opened);
		// Agents fit through once it is most of the way aside.
		GetEntity().SetProperty("NavDoor", "Open", m_Opened > 0.7f);
	}
private:
	glm::vec3 m_Shut = glm::vec3(0.0f);
	glm::vec3 m_Doorway = glm::vec3(0.0f);
	float m_Opened = 0.0f;
};

ST_SCRIPT_CLASS(SlidingDoor)
{
	ST_SCRIPT_FIELD(OpenDistance);
	ST_SCRIPT_FIELD(Slide);
	ST_SCRIPT_FIELD(Seconds);
}
```

3. Select the door, **Add Component > Script**, choose `SlidingDoor` and press **Play**.

### The First Person kit's door

`Prefabs/Door.stprefab` has a Nav Door that its script keeps in step: agents pass from seven tenths of its swing, and wait 1 m
away, out of its way. A project made from the kit before 0.11.0 has a door without it: open `Prefabs/Door.stprefab`, add a Nav
Door (Size 1.04, 2.2, 0.05, Wait Distance 1), save, and take `Scripts/Door.h` and `Scripts/Door.cpp` from a new copy of the kit.

## Agents

A **Nav Agent** component (Add Component > Navigation) makes its entity walk the surface; **Create > Navigation >
Agent** adds a capsule character ready to walk (a Character Controller, a Nav Agent of its size and a capsule to see it
by). Give it a destination in a script (`GetNavAgent().SetDestination(position)`), or name an entity it follows in its
**Target**. Agents plan their path, slow down as they arrive, steer around each other and keep apart.

- **Movement** says what moves: **Character Controller** (the entity's controller walks with the steered velocity, so
  steps, slopes, gravity and pushes work as for a player), **Transform** (the agent moves the entity's position along the
  surface itself), **Manual** (nothing moves: scripts read the desired velocity, for root motion or vehicles). **Auto**
  picks the controller when the entity has one.
- **Radius** and **Height** are the room it keeps from other agents (walls are kept the surface's Agent Radius away).
  **Max Speed**, **Acceleration** and **Stopping Distance** (how near counts as there) shape its walk; **Auto Rotate** turns
  it to face where it walks at **Turn Speed**.
- **Target** follows an entity, planning again once it moved more than **Repath Distance**; a destination a script
  gives takes over until the target moves. A target with a solid body (a Character Controller, or box, sphere or capsule
  colliders: its own, and with a Rigid Body those of its children that join it) is reached when the agent stands against
  it: Stopping Distance and the meters to go count from where the two touch, along the side the agent comes from (a long
  box is reached at its side as at its end), so an agent following the player says Arrived beside them instead of pushing
  into them, and walks again once they walk away. A trigger is no body to stand against: an agent sent to a checkpoint
  walks into it. Mesh colliders, and the colliders of a target's children when it has no Rigid Body, do not count: such
  a target is reached at its position.
- **Avoidance** (None, Low, Medium, High) is how carefully it steers around agents near it; **Separation Weight** how hard
  it keeps apart from them. That includes an agent it follows as its Target: a follower that must reach its leader (rather
  than circle at a distance) has a Separation Weight of 0.

A script reads how the agent is doing: `GetStatus()` is Idle (no destination), Pending (planning, or waiting for the
mesh), Moving, Arrived, NoPath (it cannot get there: it walked as near as it could, or something the mesh does not know
blocks it and it gave up after planning three times) or Stopped (`Stop()`, until `Resume()`). `GetRemainingDistance()`,
`GetVelocity()`, `GetPath()` and `Warp(position)` (a respawn) complete it. An agent with nowhere to go (Idle, Stopped,
Arrived, NoPath) stops moving its entity once it has braked, so a script can walk it itself (a patrol, a knockback) until
it gives the agent a destination again. Waiting is none of these: the agent stands in front of a shut door (`GetDoor()`) and
walks on by itself ([Doors](#doors)).

While the game plays, the agent's Inspector says what it does (Moving with the meters to go, Arrived...) and, when it
waits, why: no surface, a surface not baked, an agent that is not on the mesh (placed in the air or beyond its edge), or
a mesh still loading. A game whose agents have no baked mesh to walk also says so once in the Console.

## A chasing enemy

Try it in a copy of the First Person kit (**Open Sample > First Person Kit**), whose level has a yard, a room and a
player:

1. Open `Scenes/Level.stscene`. With the mouse over the Scene view press **Shift+A**, type "surface", press Enter, and press
   the new surface's **Bake** button in the Inspector.
2. With the mouse over the yard's ground, **Shift+A > Navigation > Agent** adds the enemy. Lower its **Max Speed** a
   little under the player's Walk Speed, so that it can be outrun.
3. **Scripts > New Script...**, named `Chaser`, makes `Scripts/Chaser.cpp` and opens it. Replace everything in the file with
   this, save it and press **Ctrl+B** in the editor to build it:

```cpp
#include "StrataScript/StrataScript.h"

using namespace Strata;

class Chaser : public Script
{
public:
	// How often it looks for a new way to the player, in seconds.
	float RepathInterval = 0.2f;

	void OnUpdate(float deltaTime) override
	{
		m_Repath -= deltaTime;
		Entity player = Scene::FindEntityByName("Player");
		if (player && m_Repath <= 0.0f)
		{
			m_Repath = RepathInterval;
			GetEntity().GetNavAgent().SetDestination(player.GetTransform().GetWorldPosition());
		}
	}
private:
	float m_Repath = 0.0f;
};

ST_SCRIPT_CLASS(Chaser)
{
	ST_SCRIPT_FIELD(RepathInterval);
}
```

4. Select the Agent, **Add Component > Script**, choose `Chaser` and press **Play**.

A new path five times a second is often enough; the agent turns the enemy and walks it round the walls. Setting the
agent's **Target** to the Player does the same without a script.

While you are in the room and its door is shut, the enemy waits in front of it. To let it open doors, add this at the end of
`OnUpdate`, and `#include "Door.h"` at the top:

```cpp
		const NavAgent agent = GetEntity().GetNavAgent();
		if (agent.GetStatus() == NavAgentStatus::Waiting)
		{
			Door* door = agent.GetDoor().GetScript<Door>();
			if (door && !door->IsLocked() && !door->IsOpen)
				door->Use();
		}
```

A locked door stops it until someone pulls the lever.

## What it does not do yet

The surface is baked in the editor only: moving a wall while the game runs does not change where agents walk (a box the
mesh does not know blocks a Character Controller agent, which plans again and then reports NoPath). A Nav Door opens and
shuts, but one that is moved, or spawned while the game runs, is not where the last bake saw it. There are no areas
with costs, jumps or ladders between separate parts of the surface, and worlds of streamed cells have no navigation yet.
