# Navigation

Characters find their way around walls with a **navigation mesh**: the surface they can walk, baked from the level's
static colliders. Scripts ask it for paths around the walls. This guide is for people working in the editor; the
Developer Guide's "Navigation" section explains how the engine does it, and the [strata-scripting
skill](../../.claude/skills/strata-scripting/SKILL.md) has the script side for agents.

## Bake the walkable surface

1. **Add a surface.** In the Hierarchy, **Create > Navigation > Surface** (Shift+A in the Scene view) adds a
   **Navigation Surface** entity whose **NavMesh Surface** component's box (Use Bounds, Bounds Size) covers every static
   collider of the scene with a meter to spare, and whose agent settings fit the scene's Character Controllers (the
   widest radius, the tallest height, the highest step and the steepest slope). A scene has one surface: when it has
   one, the menu selects it. Its box is drawn with the colliders. A level with a roof or a ceiling: lower the box's top
   (Bounds Size Y) below it, or the roof's top is walkable too.
2. **Match your characters.** The surface's settings describe the widest character that walks it: **Agent Radius**
   (walls are kept this far from where it walks), **Agent Height** (the lowest overhang it passes under), **Max Climb**
   (its Character Controller's Step Height) and **Max Slope** (its Max Slope). Smaller **Cell Size** and **Cell Height**
   follow the level more closely and bake slower (half the radius keeps narrow doors open). **Include Layers** chooses
   which collision layers count; **Min Region Area** drops tabletops and other small islands.
3. **Bake.** The surface's **Bake** button in the Inspector (or **Entity > Bake Navigation**; agents use
   `navigation.bake`) bakes in the background and writes `<scene>.stnavmesh` next to the scene: the first bake creates
   the asset and sets the surface's **NavMesh** (one undo step), later bakes rewrite it and rebuild only the tiles whose
   colliders or settings changed. Save the scene first: a scene never saved has no folder for the asset. Only static
   colliders count (a Rigid Body of type Static, or colliders without a Rigid Body); bodies that move, triggers and
   inactive entities do not.
4. **Look at it.** Select the surface: the Scene view draws the walkable surface in blue, its outline, and
   its edges where characters cannot step off, within 150 m of the camera. The view's **NavMesh** chip (shown while the
   scene has a surface) keeps it drawn whatever is selected.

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

## What it does not do yet

The surface is baked in the editor only: moving a wall while the game runs does not change the paths scripts find. There
are no areas with costs, jumps or ladders between separate parts of the surface, and worlds of streamed cells have no
navigation yet.
