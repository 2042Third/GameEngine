# Materials

A material says how a surface looks: its color, roughness, metal, the texture maps that vary them over the surface, and
how those textures are laid on it. This guide covers the parts people meet first: putting a texture library's maps
into a material, laying textures so that bricks keep their size on a wall you resize, and laying a material over other
surfaces with decals. It is for people working in the editor; the Developer Guide's "Material texture slots",
"Box-projected texture coordinates" and "Decals" sections explain how the renderer does it.

Click a material in the Content Browser to open it in the **Asset** tab beside the Inspector, or press **Edit material
(shared)** under a Mesh Renderer's material in the Inspector. Agents (StrataCLI, the MCP server) use `material.create` and
`material.set` with the same property names (`material.get` lists them all).

Every change is one undo step: **Ctrl+Z** takes it back, **Ctrl+Shift+Z** or **Ctrl+Y** redoes it, and a drag is one
step however long it lasts. This works while the game plays too: the running game shows the change, and its undo, at
once, and the material keeps the change after Stop.

## Maps from texture libraries

A download from ambientCG, Poly Haven or a similar library is a set of images, one per map, named by what they hold.
Import the folder (drag it into the Content Browser), then give each image its slot:

| File name ends with | Slot |
| --- | --- |
| `_diff`, `_diffuse`, `_albedo`, `_col`, `_color`, `_basecolor` | Base Color Map |
| `_nor_gl`, `_normal`, `_normalgl`, `_nrm` (`_nor_dx`, `_normaldx`: DirectX normal maps, imported with green flipped) | Normal Map |
| `_rough`, `_roughness` | Roughness Map |
| `_metal`, `_metallic`, `_metalness` | Metallic Map |
| `_ao`, `_occlusion` | Occlusion Map |
| `_arm` (or `_orm`): occlusion, roughness and metal packed in one image | Roughness Map, Metallic Map and Occlusion Map |

- **Channels.** Roughness, Metallic and Occlusion each read one channel of their map. A single grayscale map reads alike
  in any channel. The defaults read glTF's packing (occlusion in R, roughness in G, metal in B), so an `_arm` or `_orm`
  map given to all three slots reads right without changing anything. Change **Roughness Channel**, **Metallic Channel**
  or **Occlusion Channel** only for a map packed another way.
- **Factors.** A roughness or metallic map multiplies **Roughness** or **Metallic**. Giving a material its first
  roughness or metallic map sets that factor to 1, so the map's values show as they are, as Blender reads a linked
  input. Clearing the map puts a factor of 1 back to its default.
- **How images import.** The importer reads an image's use from the end of its name: a name ending in a color suffix
  (`metal_plate_diff_1k`) imports as Color (sRGB), even with a data word inside it; one ending in `_rough`, `_metal`,
  `_ao`, `_nor`, `_disp` or `_arm` imports as Data (linear); a normal suffix as a Normal Map. A size like `_1k` or `_2k`
  at the end is skipped. When a slot reads an image imported as something else (a normal map imported as Color), a
  warning appears under the slot with a button that imports it again as what the slot needs (**Import as Normal Map**,
  **Import as Data**).
- **One gray map in several slots.** A grayscale map given to two or more of Roughness, Metallic and Occlusion (a
  roughness map dragged into all three, say) makes its bright areas metal and its dark ones shadowed. The material shows
  a warning above its properties and under the slots, naming the map and what it does wrong, with a button **Keep Only
  in Roughness Map** (or whichever slot the map's name says it holds) that clears the others. A packed `_arm` map in
  all three slots is not grayscale and is not flagged.
- **Specular.** Models from Blender that use its Specular IOR Level keep it: glTF's `KHR_materials_specular` imports as
  the material's **Specular** (Blender's level times 2: its 0.5 is 1 here).

## UV Projection

**UV Projection** chooses where the material's textures come from:

- **Mesh** (the default): the texture coordinates the mesh was made with. Imported models, characters and round shapes
  keep the layout their artist painted or unwrapped. The texture stretches with the entity: a cube scaled to a 10 m
  wall shows one stretched tile.
- **Box (Object)**: the texture is laid in meters on each face of an imaginary box around the entity, in its own axes,
  centered on the entity. Each surface takes the side of the box it faces most (up, down, front, back, left or right),
  and the texture lies on it upright and never mirrored. Scaling the entity keeps the texture's size: a 10 m wall shows
  ten times the bricks of a 1 m cube. The texture moves and turns with the entity.
- **Box (World)**: the same, in the world's axes and meters, starting at the world's origin: at a tile per meter, tile
  edges fall on whole meters, on the edges of blocks snapped to the grid. Two walls side by side continue each other's
  bricks, a floor made of many blocks shows one pattern across them, and the texture stays put while you resize a block.
  The texture stays where it is when an entity moves through it, as wallpaper would.

**UV Tiling** repeats the texture: with Mesh it is repeats over the mesh's coordinates, with the box projections it is
tiles per meter. For a texture made to cover S meters, set it to 1/S: a 2 m brick texture is 0.5, a 50 cm tile pattern
2. Texture libraries list each texture's real size on its page. Switching the projection keeps the number, which then
means something else, so set it again. **UV Offset** shifts the texture by parts of a tile.

Which to choose:

| Surface | Projection |
| --- | --- |
| Static walls, floors, steps and blocks you shape with the Resize tool, or build from many blocks that must continue | Box (World) |
| Pieces that move or turn in play (doors, platforms, crates), and walls turned to an angle | Box (Object) |
| Imported models, characters, spheres, cylinders, cones, anything round | Mesh |

Things to know:

- **Resizing from one side.** The Resize tool moves one face and keeps the opposite one where it is, which moves the
  entity's center. Box (Object) lays its texture from the center, so the texture on the whole block shifts by half the
  drag. Box (World) does not move at all. For blockout pieces that stay still in play, Box (World) is the better choice.
- **Turned walls.** Box (World) follows the world's axes: on a wall turned 30 degrees the texture stretches along it, and
  at 45 degrees the wall takes whichever side wins. Use Box (Object) for turned pieces.
- **Slopes.** A face between two sides of the box takes the side it faces most and shows the texture longer along its
  slope: up to 1.4 times at 45 degrees (a ramp or a wedge's slope). Turn **UV Tiling** up on a material made for ramps,
  or use Mesh there.
- **Round shapes.** The box projections switch sides where a surface turns: on a sphere or a cylinder the seams between
  sides show, so round shapes keep Mesh.
- **Characters.** Skinned meshes that are posed by an animator always read their mesh's coordinates, whatever the
  material says, because a box projection would slide over them as they bend.
- **Normal maps** follow the projection: their bumps face the same way on every side of a box, as on the built-in cube
  with its own coordinates. Texture detail fades with distance as with Mesh, without lines where the sides meet.
- **Far from the origin.** Box (World) keeps its precision anywhere in a world: a floor 20 km from the origin shows the
  same texels as at the origin.
- **Thumbnails.** A box-projected material's thumbnail and preview show it on a block sized to two tiles, not on the
  sphere Mesh materials are shown on.

## Ripples

**Ripples** above 0 makes a surface shade as water in the wind (0.1 a pond, 0.2 a breeze, 0.5 a windy lake, 1 as steep as it goes): light and reflections
bend with waves that run over it while the game plays, and the surface itself stays flat. **Ripple Size** is the longest wave's length in meters, **Ripple Speed** how fast they run against real water's 1, **Ripple Direction** the way
they go, in degrees about the up axis (0 is +X, 90 is -Z). They lie on the world, not on the object: scaling it does not stretch them, two planes side by side
continue each other's, and steep faces show none. They add to a normal map, so a river can keep its own.

The quickest way to use them is **Shift+A > Water**, which makes a lake with its reflection ([Lighting](Lighting.md#water)). For wet ground give a dark, smooth
material (Roughness 0.05, IOR 1.33) Ripples of 0.05 and a Ripple Size of 0.3.

## Blocks and new materials

- **Create menu blocks.** A **Cube** or **Plane** from the Create menu (or Shift+A in the Scene view) draws the
  built-in **blockout grid**: a light gray grid of meters, with a line every quarter meter, laid by Box (Object). A
  block shows its size in meters however you shape it. Spheres, cylinders and the other round shapes draw the plain
  default material.
- **New Material** next to a Mesh Renderer's material in the Inspector makes a material of the project for the selected
  entities. For cubes and planes it starts with UV Projection Box (Object), so a texture you then give it keeps its
  size however you shape the block; for other meshes, and for a selection that mixes blocks and other meshes, it starts
  with Mesh. Materials made in the Content Browser (**+ New > Material**) start with Mesh. Change it in the material's
  properties at any time.
- A material dragged onto a block keeps its own projection: a library material imported with Mesh stretches on a
  scaled block until you set it to a box projection.

## Decals

A **Decal** lays a material over the surfaces inside a box: a stain on a floor, a sign on a wall, a crack, a wet patch,
scorch marks. Make one with **Decal** in the Create menu (Shift+A, a right click in the view, or the Hierarchy's +): it
lies flat on the surface under the mouse, ready for a material. (Add Component, Rendering, adds one to any entity.)
The box is the entity's: **Size** is the image's width along X and its height along Z (on a floor, its length), and Y
how far the box reaches into and out of the surface, all times the entity's scale. It projects down its -Y axis onto
the surfaces that face its +Y, the green axis: on a wall, turn it so the green axis points out of the wall (a wall
facing +Z: Rotation X 90); turned the other way it shows nothing. A selected decal shows its box and an arrow the way it
projects; the others show an icon. Click a decal where it covers a surface to select it (the topmost where several lie);
click again at the same spot to select the surface under it. The **Resize** tool's face handles shape the box (a face
moves, the opposite one stays), as they shape blocks. The image's top lies toward -Z.

- **The material** is a regular one. Its base color's alpha says how much the decal covers (paint the stain's shape into
  the alpha), times **Opacity**. A picture without an alpha covers the whole box. When its shape is in its brightness, as in
  most free splats, cracks and stamps, select the texture and set **Alpha From** in its import settings: **Brightness**
  for a light shape on black, **Darkness** for a dark shape on white, and press **Apply**. The paper need not be pure
  white (nor the black pure black): where the picture's border is mostly one even color near it, as a scan's is, that color becomes clear, grain and
  all. The Asset tab and the Content Browser show the result over a checkerboard. The clear part takes the shape's own color, so no
  dark or light rim is left around it, and the material's base color still tints it. A decal without a material shows
  nothing (its other settings are greyed out until you pick one), and nothing of it shows while its material or base
  color texture loads.
- **Affects** says what it replaces where it covers: the **Color**, the **Normal** (the material's normal map: cracks
  and seams; without a normal map the surface keeps its own, so paint follows the bumps under it), **Roughness & Metal**
  (the material's roughness and metallic; its occlusion map darkens the surface's own occlusion, which stays under the
  decal: a wet patch is a decal with a smooth roughness and no color) and the **Emission** (glowing signs). A decal with
  every switch off changes nothing and is not drawn.
- **Fades.** Surfaces turned away from the projection fade out from **Normal Fade** degrees to a right angle, so a floor
  decal does not run up the walls. **Edge Fade** fades it out toward the box's top and bottom faces, so a box that cuts
  through a slope shows no hard edge. **Fade Start** and **Fade End** fade it out between two distances from the camera
  (Fade End 0: it never fades); past the end it costs nothing.
- **Order.** Where decals overlap, the higher **Sort Order** lies on top; decals of equal order keep a fixed order of
  their own (by entity ID), so give overlapping decals different orders.
- **Receive Decals**, on a Mesh Renderer, keeps decals off that mesh: characters (imported skinned meshes) take none by
  default; turn it off for props that move through a decal on the ground.
- Decals lie on opaque, lit surfaces: glass, transparent and unlit materials take none. A smooth decal reflects the sky
  and the reflection probes but not the objects beside it: screen-space reflections and ambient occlusion see the
  surface under the decal.
- Hiding a decal in the view (H) or leaving it out of a local view hides what it paints there.

## Cost

Mesh materials cost what they always did: they draw with shaders that hold none of the box projections' code. The box
projections work out their coordinates per pixel and sample with their own derivatives: a box-projected surface costs
about 4 to 9% more in the opaque pass than the same surface with Mesh (in a test scene of 400 textured cubes, Release,
RTX 5090, that was 1.5 to 2.5% of the frame when every cube used them).

Ripples cost only the surfaces that have them.

Decals cost nothing while none is in view (or near enough to show): the frame draws with the shaders of before decals.
With decals in view every opaque, lit pixel looks up the decals near it and samples each one's maps where it covers it.
In the same 400 cubes, one decal in view costs 2 to 5% of the frame, 64 overlapping decals over the whole view 6 to 14%,
1,000 of them 30 to 37%;
keep decals where they are seen, and let Fade End retire those far away.
