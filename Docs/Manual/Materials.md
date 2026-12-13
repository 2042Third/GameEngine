# Materials

A material says how a surface looks: its color, roughness, metal, maps, and how its textures are laid on the surface.
This guide covers the last part, which decides whether bricks keep their size on a wall you resize. It is for people
working in the editor; the Developer Guide's "Box-projected texture coordinates" section explains how the renderer does
it.

Select a material in the Content Browser to edit it in the Inspector. Agents and scripts use `material.set` with the
same property names (`material.get` lists them all).

## UV Projection

**UV Projection** chooses where the material's textures come from:

- **Mesh** (the default): the texture coordinates the mesh was made with. Imported models, characters and round shapes
  keep the layout their artist painted or unwrapped. The texture stretches with the entity: a cube scaled to a 10 m
  wall shows one stretched tile.
- **Box (Object)**: the texture is laid in meters on each face of an imaginary box around the entity, in its own axes.
  Each surface takes the side of the box it faces most (up, down, front, back, left or right), and the texture lies on
  it upright and never mirrored. Scaling and resizing the entity keep the texture's size: a 10 m wall shows ten times
  the bricks of a 1 m cube. The texture moves and turns with the entity.
- **Box (World)**: the same, in the world's axes and meters. Two walls side by side continue each other's bricks, and a
  floor made of many blocks shows one pattern across them. The texture stays where it is when an entity moves through
  it, as wallpaper would.

**Tiling** repeats the texture: with Mesh it is repeats over the mesh's coordinates, with the box projections it is
tiles per meter (2 makes each tile half a meter wide). **Offset** shifts the texture by parts of a tile.

Which to choose:

| Surface | Projection |
| --- | --- |
| Blocks, walls, floors, beams, steps you shape with the Resize tool | Box (Object) |
| Floors and walls made of many blocks that must continue | Box (World) |
| Imported models, characters, spheres, cylinders, cones, anything round | Mesh |

The box projections switch sides where a surface turns: on a sphere or a cylinder the seams between sides show, so
round shapes keep Mesh. Characters and other skinned meshes always read their mesh's coordinates, whatever the
material says, because a box projection would slide over them as they bend.

Normal maps follow the projection: their bumps face the same way on every side of a box, as on the built-in cube with
its own coordinates. Texture detail fades with distance as with Mesh, without lines where the sides meet.

Box (World) keeps its precision anywhere in a world: a floor 20 km from the origin shows the same texels as at the
origin.

## New materials for blocks

**New Material** next to a Mesh Renderer's material in the Inspector makes a material of the project for the selected
entities. For cubes and planes (the built-in meshes the Create menu and Shift+A give blocks) it starts with UV Projection
Box (Object), so a texture you then give it keeps its size however you shape the block; for other meshes it starts with
Mesh. Materials made in the Content Browser start with Mesh. Change it in the material's properties at any time.

## Cost

Mesh materials cost what they always did: they draw with shaders that hold none of the box projections' code. The box
projections work out their coordinates per pixel and draw in batches of their own: about 2 to 3% of the frame's GPU time
in a test scene of 400 textured cubes (Release, RTX 5090) where every cube used them.
