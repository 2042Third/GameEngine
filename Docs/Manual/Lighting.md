# Lighting

How a scene is lit and how its brightness reaches the screen: the lights and their units, exposure, the sky and fog,
shadows, reflection probes and screen-space reflections.
This guide is for people working in the editor; [DeveloperGuide.md](../DeveloperGuide.md) (Rendering, "Light units and
exposure") explains how the renderer computes it.

## Lights and their units

Strata's lights use the units of real light, on one scale, so values taken from the real world or from a lighting
reference work as they are. Hover a light's **Intensity** in the Inspector to see its unit.

- A **Directional Light** is the sun or the moon: it lights the whole scene from one direction (the entity's forward
  axis). Its **Intensity** is illuminance in **lux**: how much light falls on a surface facing it. Its **Angular
  Diameter** is the size of its disk in degrees (the sun 0.53, the default; the Overcast preset's soft sun 10): it softens
  its shadows (see Shadows) and sizes its highlight on smooth surfaces, so a mirror or a wet road shows the sun's disk at its
  size and an overcast sun gives a soft glow instead of a pin dot, the same light spread wider. 0 is a point: the smallest
  highlight. Saved scenes and scripts name it `ShadowSoftness`.
- A **Point Light** shines in every direction from its position, a **Spot Light** in a cone. Their **Intensity** is
  luminous intensity in **candela** (cd): how bright the light looks from one direction. A lamp sold as P lumens has
  P / 12.57 cd as a point light (an 800 lumen bulb is about 64 cd). A spot light's candela is the brightness along its
  axis: making its cone narrower does not make it brighter. Both fade with the square of the distance and reach zero at
  **Range**. Their **Source Radius** is the radius in meters of the bulb or the flame (0, a point, by default): metal and
  wet ground show the light's highlight at that size, the same light spread wider, instead of a pin dot. Give it the real
  size, never more: a lantern's bulb about 0.03 to 0.06, a fire pit's flames about 0.2 to 0.3. The light's brightness on
  matte surfaces stays as it is. With **Cast Shadows** on, at the High and Ultra Graphics Quality (Point and spot shadow
  softness: LightSize), the size softens the shadows too, as the sun's: sharp where a shadow touches what casts it, softer
  the farther it falls (a pendant lamp's shadow of its own fitting on the ceiling is a soft glow, a chair leg's on the
  floor stays crisp at its foot).
- A **Rect Light** is a glowing rectangle: a ceiling panel, a lit sign, a window's glow, a photographer's softbox. It
  shines from the entity's X-Y plane along its forward (-Z) axis (from both faces with **Two Sided**), **Width** by
  **Height** meters times the entity's scale, so a light scaled with its panel stays the panel's size. Its **Intensity** is
  the luminance of its face in **nits** (with **Units** Nits, the default: the same unit as an emissive material, so a
  light over a panel copies the panel's emission), or the power it emits in **lumens** (Units Lumens, what lamp catalogues
  give: a face of area A meters squared then shines with P / (3.14 A) nits, half of that from each face of a two-sided
  light). Resizing a nits light keeps its brightness and lets its power grow with its area; resizing a lumens light keeps
  its power. Its light reaches zero at **Range** from the face (not from its center). See Rect lights below.
- The **Sky Light** lights the scene from every direction and draws the background. What it shows is luminance in
  **nits** (candela per square meter): an environment map's pixel values, or the procedural sky's colors, times
  **Intensity**. A uniform sky of L nits puts about 3.14 x L lux on the ground.
- A material's **Emissive Color** times its **Emissive Intensity** is the luminance it emits, in nits: a monitor is
  about 200, a lit sign about 1,000.

Some real values, with the exposure that suits a scene lit by them (see below):

| Light | Value | Exposure |
| --- | --- | --- |
| Direct sun, mid-morning to noon | 32,000 to 100,000 lux | -13 to -15 |
| Clear blue sky, away from the sun | 3,000 to 8,000 nits | -12 |
| Overcast day | 1,000 to 10,000 lux | -8 to -12 |
| Office lighting | 300 to 500 lux | -7 |
| Full moon | 0.1 to 0.3 lux | +3.5 to +5 |
| Household lamp (800 lumens) | 64 cd | |
| Candle | 1 cd | |
| LED ceiling panel, 600 x 600 mm | 3,600 lm, about 3,200 nits | |
| Photographer's softbox | 10,000 nits | |
| Lit sign | 1,000 nits | |
| Television | 300 nits | |

New projects use real values: the Basic 3D template opens under the physical atmosphere with a 120,000 lux sun (the Clear
preset below). New lights and scenes made from nothing still use small values (a 3 lux sun, a procedural sky of a fraction
of a nit, 10 cd for a new point light, 25 nits for a new rect light, whose 1 x 0.5 m face then gives about 10 lux 1 m
below it), which look right at a manual exposure of 0; new scenes and most samples turn on
automatic exposure (see below).
Both work: what matters is that the lights of a scene agree with each other, and that the exposure matches them. A
scene twice as bright at one stop less exposure looks exactly the same.

Real daylight values work too: the renderer scales the brightness it stores by a power of two that follows the exposure
(its *pre-exposure*), so a real 100,000 lux sun, its shiny highlights and even the sun's own disk keep their detail
instead of being cut off at the 65,000 nits half floats can hold. The scaling is exact, so it changes nothing else: a
scene lit by a fraction of the real values (all of them divided by the same number, with the exposure raised to match,
e.g. a 100 lux sun at exposure -5) still looks exactly like the real one at -15. With automatic exposure a sunlit scene
meters around 15 stops, so its **Auto Exposure Max EV** must reach that (16, its default since 0.6; scenes saved with
12 keep it until it is raised). The pre-exposure takes
a few frames to find its value after a scene loads; viewport captures and the project's picture wait for it.

## Exposure

Exposure decides how bright the scene looks, like a camera's. It lives on the **Post Process** component, and
[Camera.md](Camera.md) explains it with the rest of the camera's image (metering, adaptation, the exposure key, the tone
curve, color). In the units of this page:

- **Exposure** (in EV, stops): with **Auto Exposure** off, each step of 1 doubles the brightness on screen. A camera
  setting of EV100 corresponds to an **Exposure** of about 0.5 - EV100 (a sunny day, EV100 15, is about -14.5).
- **Auto Exposure Min EV** and **Max EV** bound the average brightness automatic exposure adapts to, in stops of nits
  (EV100 minus 3): a night scene stays dark when its Min EV is above its brightness. Real sunlight needs **Max EV** 16.

## Rect lights

A rect light lights every pixel it reaches with its real light: a floor under a ceiling panel gets the panel's soft,
wide light, falling off as a panel's does rather than as a bulb's, and smooth and wet surfaces show its face's
reflection. A polished floor or a chrome sphere mirrors the rectangle with crisp edges, wet ground draws a streak shaped by
it, rough metal a soft glow of its shape. Nothing is sampled and nothing needs anti-aliasing to look right: the light is
worked out exactly for each pixel (the diffuse light) or from a fitted model of the highlight's shape (Heitz et al.'s
linearly transformed cosines), the same in every frame.

- **Where it shines**: one-sided lights (the default) light nothing behind their face, and nothing at all behind their
  plane. Two-sided ones shine from both faces: in nits each face has the light's luminance (twice the power), in lumens
  the faces share the power (each half as bright).
- **Range** fades the light smoothly to zero at that distance from the face. It does not change how the light falls off
  before that: a panel's own falloff is physical. Make it reach what the light should light; a smaller range costs less.
- **Shadows**: with **Cast Shadows** a rect light casts soft shadows filtered with its own size: sharp where an object
  meets the floor, wider and softer further from it and the larger the light. It takes six tiles of the point and spot
  lights' shadow atlas (a one-sided ceiling panel draws only five of them: nothing behind it needs a shadow, and that
  face's tile stays cleared) from the same budget (Max Shadowed Local Lights, the atlas size and largest tile), and at
  most four rect lights cast shadows at once: a fifth waits until one leaves the view or matters less, and a light
  losing its shadow fades it out. Very wide penumbrae (a large light close above an object) come out narrower than real
  ones: the filter reaches at most an eighth of the light's shadow tile; a light whose tile halves as you move away also
  draws its penumbrae about 9% narrower. Walls beside a lit floor do not shadow it. Each view is drawn twice, its front
  and its back faces, so the filter knows where a closed object's inside is and lets far less light through at a box's
  foot. An open mesh (a single plane) is known only by its front, and where one lies in front of a closed object the
  space between them counts as solid; a double-sided mesh is known only by its front. Some light still passes the corner
  of a box at its foot, the outer edge of a shadow under a ball reads a little dark, a shadow cast on a wall can read a
  little dark at its outer edge and light inside it, and the soft edge behind a thick object's top comes out slightly
  wider (8%) than a real one. The side of an object that faces away from the light's center but sees part of it (a post
  under a strip light) takes that part's light; a blocker in front of it is found, but not one hidden from the light's
  center by the object itself. The back faces take a second atlas of the point and spot atlas's size, made with the
  first rect light that casts a shadow. Shadows of shadowed rect lights cost every pixel near their penumbrae a filter
  of twice the Shadow Filter Quality's taps: four of them over a whole 4K view take about 7 ms of GPU time at High on an
  RTX 5090, so budget about 1.7 ms for each shadowed rect light that covers the view.
- **An emissive panel is not a light by itself.** A mesh with an emissive material shows its glow, but it lights the scene
  only through global illumination's probes, with their coarse resolution. To make a panel light the room, right-click it
  in the Hierarchy and choose **Make Area Light** (also in the Mesh Renderer's menu in the Inspector; agents:
  `lighting.makeAreaLight`). It adds a Rect Light as a child on the panel's emitting face, with the panel's size and its
  emission as the Intensity in nits, casting shadows, and tags the panel **Light Surface**, in one undo step; the panel keeps
  its look. A ceiling panel's lower face is found by itself; for a wall panel or a sign pick the face (Side) in the command.
- **Light Surface** marks the mesh that shows a light's face, so that its glow is not counted twice: screen-space
  reflections show the light's own highlight instead of the panel's image a second time, reflection probes capture it dark
  (the light lights what they hold), and the light's own shadows leave it out (the light sits on or in it). The mesh still
  draws, is picked and casts the sun's and other lights' shadows. Put it only on meshes a light stands for: on any other
  emissive mesh it only takes that mesh's glow out of reflections and probes. A glowing bulb with a point or spot light in it
  takes it too, for [the path-traced view](#the-path-traced-view): see "A lamp in a glowing bulb" there. With global
  illumination on, the panel's glow still reaches the GI as well as the light's (counted twice: a known issue until area
  lights reach the GI).
- **What it costs**: each rect light costs every pixel it reaches a few hundred arithmetic operations and twelve table
  reads (an integral over its face for the diffuse light, another for the highlight), and a clear-coated surface a third
  integral and eight reads more; lights that reach few pixels cost little. Besides, a scene that has a rect light, lit or
  not and wherever it is, draws all its surfaces with the shaders that can shade one, which cost more everywhere: an unlit
  rect light added to the showcase costs its opaque pass 2.7% at Medium. Scenes without
  rect lights pay none of this. Turning a light off and on keeps those shaders; adding the first rect light to a running
  scene (or removing the last) switches them, and the first frame with one prepares them (6 to 7 ms for the one kind of
  surface of a small test scene, the first time in a program; a scene drawing more kinds prepares shaders for each, and
  neither that nor a first run on a new machine was measured).
- **Its limits**: a light's highlight on surfaces of middling roughness seen at grazing angles is the fitted model's, which
  can be brighter than the real one near the reflection of the face (seen 87 degrees from the normal, 1.1 to 1.4 times as
  bright at roughness 0.25 and 1.6 to 2.4 times at 0.5), and under a light that fills the whole sky a white metal of
  roughness 0.3 to 0.6 reflects 0.91 to 0.92 of it seen 78 degrees from its normal (0.94 to 0.98 at 60 degrees) where the
  real one would reflect all of it. Smooth and fully rough surfaces keep all their light. Seen within 54 degrees of their
  normal, the highlight's median error over the measured lights and views is under 3%, but one in twenty is off by more
  than 11% at roughness 0.25, 33% at 0.5 and 48% at 0.75, mostly from lights that catch only the edge of the highlight
  (less than a twentieth of its lobe): from lights that catch more, one in twenty is off by more than 5%, 7% and 9%.
  A light wholly below a surface's horizon (behind the surface as seen from it) gives that surface nothing, and one the
  horizon cuts lights it with its part above.

## The sky

Select nothing to see the scene's settings in the Inspector: the **Sky** section shows the sky light that lights the
scene, or offers **Add Procedural Sky** when there is none (the scene is then lit only by its lights, over black).

- **Procedural**: a gradient from **Zenith Color** through **Horizon Color** to **Ground Color**, with the sun's disk
  where the directional light comes from (**Sun Size** degrees across, **Sun Intensity** nits times the light's color).
  The colors are luminances in nits.
- **Environment Map**: an HDR image (an equirectangular `.hdr` texture) around the scene, turned by **Rotation**.
  Without a map, **Ambient Color** lights the scene evenly instead. A map photographed under the sun holds the sun
  too, but light from the sky casts no shadows: press **Extract Sun** in the Sky section to make the scene's directional
  light that sun (it comes from where the sky shows it, in its color, as bright as the map's disk times the sky's
  **Intensity**, or a new "Sun" when the scene has no directional light), and the map's **Remove Sun** import setting is
  turned on, which paints the sun's disk out of the sky with the sky around it so that it does not light the scene a
  second time. One undo takes both back. A map whose sun is clipped (all its brightest pixels alike) gives a light that is at least that bright,
  and the editor says so. Bake the reflection probes again afterwards.
- **Atmosphere**: Earth's sky, computed from the directional light the way air and haze scatter sunlight: deep blue
  overhead and paler toward the horizon at noon, orange and red around a low sun, dark once it has set. The light's
  **Intensity** is the sun's illuminance above the air (about 120,000 lux for the real sun); the atmosphere dims and
  reddens it on its way down, so the scene's sunlight turns warm at sunset by itself, and the sun's disk (**Sun Size**
  degrees across) carries its light. **Atmosphere Density** thickens the air (1 is Earth's), **Atmosphere Haze** adds
  haze, the whitish glow around the sun, and **Ground Albedo** is how much light the ground sends back up into the sky.
  Use real values with it: a 120,000 lux sun and automatic exposure (**Max EV** 16). A sun that moves keeps the sky and
  its own light up to date at once; the light the sky casts on the scene follows every half degree, computed over a few
  frames and then switched to.
  - **Aerial Perspective** (on by default): the air between the camera and distant surfaces dims them and adds its own
    light, so mountains and far trees fade into the sky's blue, as they do outdoors (and toward orange at sunset).
    **Aerial Perspective Scale** multiplies the distances the air is measured over: 1 is Earth's air, in which a few
    hundred meters barely haze; worlds smaller than real ones show the depth of larger ones with a higher scale (4 makes a
    1 km view look like 4 km; the Open World sample uses 6). Turn it off to keep the look of scenes made before 0.7.0.
    Closed rooms stay clear with a [Room Probe](#interiors).

**Show Background** draws the sky behind the scene (otherwise the background is the clear color) and **Background
Blur** softens it (the atmosphere's background is always sharp).

## Height fog

**Add Height Fog**, in the Sky section, creates fog that is densest at **Base Height** and thins with height
(**Height Falloff**). **Density** says how much it hides (0.02 hides half of what lies 35 m away), **Start Distance**
keeps it away from the camera and **Max Opacity** caps it, so the sky at the horizon shows through. With **Color From
Sky** the fog takes the sky's light, so it meets the horizon without a seam; **Sun Scattering** makes it glow toward the
sun (with the atmosphere, fog takes the sky's color at the horizon in each direction, brighter toward the sun). The first
active height fog in a scene applies. Closed rooms stay clear with a [Room Probe](#interiors).

## Shadows

The directional light casts shadows up to **Shadow Distance** (meters) from the camera, in cascades that are finer near
the camera. **Cascade Blend** hides the seams between the cascades and fades the shadows out at the distance.

The cascades depend only on where the camera is and how it looks: each covers a fixed range of distances, the same
whichever way the camera turns, and moves with the camera in whole steps of its shadow texels. So the shadows are final
in the first frame after the camera turns, moves or cuts, never coarse first and sharper later, and they stay still on
the ground while the camera moves past them; nothing in the scene, such as a thrown ball, changes them. **Cascade
Distribution** (0 to 1, 0.9 by default) decides how the cascades share the distances from 1.5 m to the Shadow Distance:
0 evenly, 1 each cascade the same ratio farther than the previous one; higher puts more of the detail near the camera. At
the default and a Shadow Distance of 80 m the four cascades end at about 5.8, 14, 33 and 80 m; the first one ends within
7.5 m at any Shadow Distance. The High and Ultra presets add a fifth cascade before them, for what lies within about 1.5 m
of the camera (1.4 m with a 70 degree lens), whose shadows are about four times sharper.

**Angular Diameter** is the light's apparent size in degrees: 0.53 is the sun's (the default; scenes saved with another
value keep it). It sizes the sun's highlight too (see Lights and their units). Shadows are sharp where an object touches the ground and soften with the distance from their caster as a
real sun's do: a 0.53 degree sun blurs an edge from 10% to 90% of its light over about 0.64 cm per metre between the
caster and the ground (a pole's shadow 4 m away has a 2.5 cm soft edge), 2 degrees over about 2.4 cm per metre (a hazy
sun), 0 is a point light's hard edge. The soft edges are the same in every frame, with or without anti-aliasing: nothing
in them flickers or crawls. The filter never misses a caster the shadow map holds, however thin, but the map holds only
what is at least about one of its texels wide: far from the camera, where the cascades' texels are a few centimetres
across, a wire or a blade of grass can lose its shadow, and casters smaller than a texel are left out of those cascades.
Near the camera, Contact Shadow Length grounds such small things when the Graphics Quality's Custom Contact Shadows has
steps (no preset draws them: they can shimmer in motion).

**Shadow Bias** and **Shadow Normal Bias** remove the speckles ("acne") a surface can cast on itself: raise them a little
when lit surfaces show dark stripes, lower them when shadows detach from their casters.

**Contact Shadow Length** (meters, 0.3 by default, at most 2) grounds what is smaller than the cascades can show, such as a
foot on the ground or a thin plate on a table: with Custom Contact Shadows the renderer looks this far toward
the sun over what the camera sees and shades where something is in the way. 0 turns them off for the light. Like every
effect worked out from the image, they come from every opaque surface on screen, also from meshes whose **Cast Shadows**
is off, and from nothing off screen or hidden behind something; they fade out toward the shadow distance and the image's
edges, and transparent surfaces neither cast nor receive them.

The project's **Graphics Quality** (Project Settings, [Graphics.md](Graphics.md)) decides what the sun's shadows cost:

| Setting | Low | Medium | High | Ultra |
| --- | --- | --- | --- | --- |
| Shadow resolution (texels each way of every cascade) | 1024 | 2048 | 4096, 8192 from 1440 output rows | 8192 |
| Shadow cascades | 3 | 4 | 4 | 4 |
| Shadow Filter Quality (taps of the sun's and soft point and spot lights' wide soft edges; rect lights take twice as many) | 8 | 16 | 24 | 32 |
| Contact Shadows (steps; off in every preset) | off | off | off | off |

High and Ultra's shadow maps are large (four 8192 texel cascades take 1 GiB of video memory) because stable cascades
cover the whole view around the camera; on a GPU with little memory, choose Medium. More filter taps only matter where
soft edges are wider than a shadow texel (a large Angular Diameter, tall casters): they cost a little more there and
leave less grain for the screen-space blur to remove. Contact shadows, when Custom turns them
on, cost a march of their
steps for each lit pixel nearer than the shadow distance (about 0.2-0.3 ms at 3840x2160 on a current GPU).

To see where the cascades are and how fine they are, choose **Shadows** in the Scene view's debug menu: every surface is
colored by how many screen pixels one shadow texel covers there (green about one, yellow two, red four or more), with the
cascades outlined and their blend bands hatched. Agents read the same as numbers: `viewport.capture {"debugView": "shadows"}`
reports each cascade's distances, texel size and pixels per texel.

Point and spot lights cast shadows when **Cast Shadows** is on (it is off by default). A spot light's shadow covers its
cone, a point light's every direction (the renderer draws it as the six faces of a cube). **Shadow Filter Radius** softens
the shadow's edge (0 is sharp, 8 the softest), and **Shadow Bias** and **Shadow Normal Bias** work as for the sun; all
three are measured in texels of the light's shadow map, whose detail follows how large the light's range looks on
screen. Where the Graphics Quality's **Point and spot shadow softness** is LightSize (High and Ultra) and the light has a
**Source Radius**, its shadows soften by its size and by how far they fall from their caster instead, with the filter
radius as the least softness; Fixed (Low and Medium) softens every edge alike by the filter radius.

They cost more than the sun's shadows, so use them where they show:

- The Graphics Quality decides how many point and spot lights in view cast shadows at a time: 4 at Low, 16 at Medium, 64
  at High and 256 at Ultra (Custom: any number the shadow atlas holds, about 37, 149 and 597 point lights in a 2048,
  4096 and 8192 atlas, six times as many spot lights). They go to the lights that matter most: those around the camera,
  then those whose range looks largest, the brighter ones before dim ones. A light that drops out fades its shadow out
  over a fifth of a second and one that comes in fades it in, and a light near the cut keeps its shadow until another
  one clearly matters more, so shadows neither pop nor flicker while the camera moves. The others still light the scene,
  without shadows.
- A light's shadow is sharper the larger its range looks on screen; when there are many, the less important ones get
  smaller shadow maps. When the shadow atlas is full every light's map steps down in turn, so at High and Ultra, with
  many lamps in view, even the nearest lamps' shadows can be softer than at Medium, which shadows 16: under Custom,
  **Shadowed point and spot lights** 16 keeps their detail. A light whose shadow map changes size keeps its old shadow
  until the new one is drawn.
- A light's shadow is drawn again only when something in its range moves or changes, or the light itself does: a still
  lantern over a still room costs nothing after its first frame, while a light carried around, or one over moving
  characters, redraws every frame. A point light costs six times what a spot light costs. A few lights redraw per frame
  (12 views at Low and Medium, 24 at High, 48 at Ultra; a point light has six): the others keep their previous shadow
  meanwhile, no light waits long, and a light just switched on fades its shadow in over a fifth of a second.
- Keep the lamp's own model out of its light's shadow: turn **Cast Shadows** off on the lamp's mesh (Mesh Renderer), or
  place the light outside it, or the model darkens everything around.

## Reflection probes

Shiny surfaces reflect the sky everywhere unless something tells them what is around them: in a room, a courtyard or
a cave, add a **Reflection Probe** (Add Component, Rendering) where a viewer would stand. Its **Capture** is a picture of
the scene all around the probe (an HDR texture); inside its box (**Extents**, the half size along the entity's axes),
surfaces reflect that picture and take their ambient light from it instead of from the sky. How sharp the reflected picture
is follows Graphics Quality: 256 texels per face at High and Ultra (polished metal shows nearby things sharply), 128 at Low
and Medium; a probe's picture is prepared over a frame or two when it first comes into view. No bake needs repeating for
it.

**Bake**, in the probe's section of the Inspector (or **Bake Reflection Probes** in the Sky section, with nothing
selected, for all of them; agents use `lighting.bakeProbes`), takes the picture: the editor renders what the probe sees, saves it as
`Assets/Lighting/<scene>/<probe>.hdr` and sets **Capture** to it, in one step you can undo. Bake again after you change
the lighting or move things: the probe shows the new picture from then on.

The earlier picture stays in the project until you save the scene, since the scene on the disk still names it: close
without saving, or lose the editor to a crash, and the scene opens with the light it was saved with. With the save,
bakes' pictures that nothing uses any more go to the project's trash (`.strata/Trash`), however many bakes came before
it. Undoing past the save brings them back.

A bake draws every probe's present picture, the baked probe's own included, so each bake adds a bounce of light, and
part of the light of the pictures before stays in the new ones: after a large change of the lighting, bake again until
the pictures no longer change (the showcase's script bakes eight times). Pictures are not taken while the game runs: a
probe shows the scene as it was baked (a day-night cycle or a moving door is not reflected).

- **Box Projection** (on by default) makes reflections land where the walls are, as in a room whose walls are the box's
  faces; turn it off for open spaces, where what the probe saw is far away, or fit the box to what bounds the yard.
- A bake does not draw the sun's disk or the lights' highlights into the picture: the sun already lights the scene, with
  its shadows, and a highlight seen from the probe's position would show on shiny ground in the wrong place.
- **Blend Distance** fades the probe out over that many meters before its box's faces, into the sky's lighting or a
  weaker probe's. Where boxes overlap, the higher **Priority** wins, then the smaller box; two probes blend at most.
- **Intensity** brightens or darkens what the probe shows.
- At most 16 probes in view light a scene: those whose boxes hold the camera, then the nearest ones. The renderer
  prepares a probe's picture once, when the probe first comes into view (its reflections appear a few frames later), and
  keeps it (about 1 MB of video memory each at Low and Medium, 4 MB at High and Ultra); afterwards a probe costs only a
  little shading where its box is on screen.

### Times of day with baked probes

A probe's picture is fixed, but a game that shows a few times of day can bake one probe per time: give each time its own
probe entities with the same boxes (a yard and a hut at dawn, golden hour and dusk: six probes, never one probe baked
three times, since a probe shows one picture, and the save after the next bake trashes the earlier one), bake each
with the sun, fog and lights of its time and only its own probes active, and switch them with `SetActive` from a
script. Keep the old probes on for a second with the
new ones' **Priority** raised: a probe whose picture is still being prepared is left out, and its box would show the sky
meanwhile. A script that asks `Assets::GetLoadProgress` of every probe's **Capture** when the game starts keeps them
loaded, so a switch never waits. The showcase sample (`Samples/Showcase`) works this way.

## Interiors

Walls block the sun (they cast its shadow) but not the sky's light: without a probe, a room is lit by the open sky as
though it stood outdoors, its walls about as bright as the ground outside and its floor reflecting the blue sky. A
reflection probe fitted to the room gives it the light that really reaches it, through its windows and doors.

**One Room Probe per room, then Bake until settled.** In the Scene view, point the mouse at the room's floor and choose
**Shift+A > Room Probe**: the editor places a reflection probe a meter off the surface under the mouse, fits its box to
the room, selects it and bakes it until its light settles (the probe's Inspector section shows "Baking 2 of up to 12..."
meanwhile). From the Hierarchy's Create menu the probe goes a meter above the 3D cursor (Shift+right-click on the floor
puts it there), or without a 3D cursor a meter off the surface the view looks at. Agents use `lighting.addRoomProbe`.
For a probe you already have, its section of the Inspector has **Fit to Room** (which fits and then bakes until
settled), **Bake** (until settled) and **Bake once** (a single bake, to see a change of lights quickly); the Sky
section's **Bake Reflection Probes** bakes every probe until settled (`lighting.fitProbe`, `lighting.bakeProbes` with
`untilSettled`).

- **Fit to Room** sends rays from the probe toward its box's six faces and puts each face just short of the far side of
  the wall it meets (the bottom face at the floor slab's underside, the top face at the ceiling's top), so a door set in
  the wall's thickness, and a doorway's sides, take the room's light. It then sets a blend distance small enough that
  the probe lights the walls', floor's and ceiling's surfaces fully, and turns on Box Projection and **Room**. It finds the walls
  past windows, doorways and furniture in the way. A wall made of a plane (no far side) gets the face just beyond it.
  Where the outside of a closed door looks black from the yard, move the box's face there to the middle of the door
  (Extents and Translation) and bake again: the door's outside then takes the light of the yard. The light then changes there
  on the doorway's sides too, in a line you can see while the door stands open, and through a gap around the closed door the
  yard's light shows as a bright outline. A door that fills its opening, or a frame or door stop over the gap, hides both.
  It refuses where a direction meets nothing within 50 m ("Not a closed room": for a yard or a hall without a roof, add
  an Empty, give it a Reflection Probe with Add Component and size its box yourself), where it meets only steep slopes
  (a pitched roof: size the box yourself, or turn the probe to face them) and where the probe stands inside a wall or
  against a surface. The box follows the probe's rotation: turn the probe with the room first. Fit and Room Probe are
  one step you can undo; the bake is another.
- **Room keeps the weather outside.** The haze of the sky's **Aerial Perspective** and the **Height Fog** fill the air
  between the camera and whatever it sees, walls or not: without Room, a dark crypt under a hazy sky looks as though it
  were full of fog. A probe with Room on is a room with its own, clear air: haze and fog count only along the part of the
  view outside the box, so the room shows its own light, the landscape through its window stays hazy, and nothing
  jumps as you walk through the door. It works from the moment you turn it on, also before the probe is baked. At most 32
  rooms are kept clear at a time, the nearest to the camera; farther ones show the haze again. Rooms that touch or overlap
  count as one space.
  - The box must reach into the walls, the floor and the ceiling: a strip of the room outside it, along the ceiling for
    instance, stays hazy. Fit to Room makes it so.
  - Room Probe and Fit to Room turn it on. Turn it on yourself for a closed room whose box you sized by hand, and leave
    it off for a probe outdoors, in a yard or on a porch, or in a room you want full of fog.
  - Rooms made before 0.11.0 have it off, so your scene keeps its look until you decide. When haze or fog fills such a
    room, the **Problems** panel says so ("Outdoor haze still fills Room Probe") with a button, **Keep It Out**, that
    turns Room on for all of them in one step you can undo; a toast points there when you open such a scene, and the
    probe's Inspector section shows the same line. If the fog in there is what you want, leave the line be: nothing else
    asks. Agents use `lighting.keepHazeOut`.
  - The probe's picture was taken with the haze in it, so bake the room again afterwards (**Bake**, also on the toast that
    follows Keep It Out).
- **Bake rooms made before 0.11.0 again.** Until 0.11.0 every wall of a room took the light of its middle, so the wall
  across from a window was up to three times too bright and the ceiling too dark. A bake now also works out how much light
  each place of the room gets, and keeps it in the probe's **Room Light** (a small texture beside the picture, `<probe>
  light.hdr`). A room baked earlier looks as it did until then. Room Light needs **Room**, which rooms from 0.10.0 have
  off, and **Box Projection** on: **Fit to Room** turns both on and bakes. The Inspector section of such a room says
  "Baked before 0.11: turn on Room and bake again", or only "bake again" once Room is on; where haze or fog fills the room,
  Keep It Out turns Room on first. Bake again, too, when you move or resize the box.
- **Bake until settled** starts the probe's picture from black and bakes again, each bake adding the light that bounces
  once more around the room, until no part of the picture changes by 1% or more, at most twelve times; pale rooms take
  the most. The bakes in between stay in memory: the view keeps the probe's earlier light until the last bake is done,
  only the last is written into the project, and undo takes the whole bake back. When twelve bakes still change the
  picture, the editor says so in a warning: the room's surfaces reflect almost all the light (the default material is
  pure white), so give them real materials and bake again. A single bake of a new probe would show the room lit by the
  sky, as though outdoors.
- **A doorway** lets the light of what lies beyond it in: the probe's picture shows the bright yard through the door, so the
  floor and the walls facing the doorway get its light and shiny floors reflect it, while walls beside it stay darker. A
  room with a large opening is brighter than a closed one, as it is in life.
- **Two rooms through a doorway**: each Room Probe's box reaches to the far side of the wall between them, so the boxes
  overlap across the wall's thickness and the doorway changes from one room's light to the other's within it.
- **One probe suits a room you can see all of from its middle.** Each place of the box gets its own light, but only from
  what the probe sees from where it stands: an alcove behind a corner, the far leg of an L-shaped room or the room behind a
  thick pillar gets light as if the corner were not there, and reflections show the picture from the middle everywhere. For
  such rooms, and very long ones, give each part its own
  probe and size the boxes by hand: each box covers its part and reaches about a meter into the next, with a Blend
  Distance of about half a meter, so the light changes over that meter where they overlap (the smaller box wins there).
- **Lamps show a pool of light** where their light outshines the room's light from the probe: a lamp's light falls off
  with the square of the distance, so a 600 lumen lamp's pool shows on the floor of a dim room, at dusk or by night, but
  hardly in a room lit by the midday sky through a large window, as in life. Bake the probe again after you add, move or
  switch lamps.
- **With global illumination on**, a room without a probe is still lit by the sky beyond the reach of global
  illumination's light (it fades out from 7.5 m to 9.5 m around the camera at High): the far walls of a large room glow
  with the sky's light while the near ones are dark. Give every room a Room Probe also with global illumination on: the
  far walls then take the room's light from the probe. The two do not agree exactly yet, so a wall still reads about
  one to two stops brighter from beyond global illumination's reach than up close.

## Screen-space reflections

Probes and the sky reflect a fixed picture. **Reflections** (in the **Post Process**) adds what the screen
shows: a polished floor, a pond or a metal plate reflects the characters and things standing on or beside it, and the
reflections move with them. Each frame the renderer follows the reflected rays across the image and takes the color the
previous frame showed where a ray meets a surface. How depends on the project's Graphics Quality (its **Reflections**
row): at **High** and **Ultra** every pixel traces at full resolution and neighboring pixels share what they found, with or
without TAA, so reflections are sharp and need no history; at **Medium** (Strata 0.6.0's) they trace at half resolution
and need TAA to smooth them; at **Low** there are none. With **Traced**, on a graphics card with ray tracing, the rays go through
the scene itself: see the end of this section.

- Only what is on screen can be reflected. Things behind the camera, beside the view or hidden behind others are not:
  there the probes and the sky reflect as before. A reflection fades only where its ray would have gone on beyond the
  screen's edge (over the last tenth of the screen before it leaves): a wall beside the edge that the ray reaches stays.
- An object in front of a mirror shows its back there, which the screen does not hold: the mirror shows only the part of
  it the camera also sees (often a crescent), and the probes or the sky where its back would be, never its front's colors
  in the back's place.
- Ambient occlusion does not darken what these reflections found (they already see what blocks them); a material's own
  occlusion map still does.
- **Reflections Max Roughness** (0.5): rougher surfaces get none, and they fade out over the last quarter
  below it. These reflections are sharp, so keep it low; matte materials (roughness near 1, as most low-poly kits use)
  show none at all.
- **Reflections Intensity** (1): how much they replace the probes' and the sky's reflection.
- Transparent surfaces do not get them.
- At Medium they need TAA (Anti Aliasing Method TAA): with FXAA or without anti-aliasing they are not drawn. Cost there:
  about half a millisecond of GPU time at 1920x1080 on an Apple M2 Max with every surface reflecting, and about 20 MB of
  video memory per view. At High and Ultra they work with any anti-aliasing and take about 230 MB of video memory per
  view at 3840x2160 (about 60 MB at 1920x1080).
- The first frame of a view has nothing to reflect from yet: reflections appear from the second frame on (captures wait
  for it).

**On a graphics card with ray tracing** the same switch can do better: **Use Ray Tracing** on the project's Graphics Quality
page ([Graphics.md](Graphics.md#ray-tracing)). Rays then find what the screen does not show, also behind the camera and the
backs of things in front of a mirror, lit by the sun and the four strongest lamps there with their shadows, and rougher surfaces blur it as
their material says. They go up to roughness 0.5, fading out at 0.65 (TracedHigh: to any), whatever the Max Roughness above says; the
Intensity applies. What they show lies behind the haze and the fog on its way, and water in them ripples. Particles, decals and what lies
behind glass are not in them: a stain that a decal paints on a wall is missing from the puddle below it (give the wall a material of its own
where that matters, or lay a Planar Reflection on the puddle, which shows both). A mirror in a mirror shows the probes and the sky. A glowing bulb leaves its pool of light on a rough floor that is flat; on ground that rolls and on round things it hardly shows: there, give the
lamp a point or spot light too, whose highlight every surface shows. Where a Planar Reflection covers a surface whole, it alone shows;
where it fades out, rays fill in, so no line shows between them. What a lamp beside or behind the view leaves on wet ground is faint, or
missing where the ground is rather smooth: its own point or spot light shows there as well.

## Planar reflections

**A mirror to hang up:** point the mouse at a wall in the Scene view and choose **Shift+A > Mirror**. It hangs there, 1 m wide and 1.6 m high, and shows the
room at once; on a floor it stands and looks at you. Scale it to any size: its reflection goes along. A view shows two mirrors at once at High and Ultra
and one at Low and Medium; when more are in view, the others show the room's light blurred. The Inspector of a selected mirror says so, with a link to the setting.
Agents use `lighting.addMirror`.

A **Planar Reflection** makes a flat surface that is there already show its whole reflection, also of what is behind the camera or beside the view: a
polished or wet floor, a table top, a wall mirror you modeled. In the Scene view, point the mouse at its face
and choose **Shift+A > Planar Reflection**: the editor lays it on the face, as large as the face, and the surface shows its reflection
in a moment. From the Hierarchy or the Entity menu, or with the mouse over nothing, it goes onto the selected object. Agents use
`lighting.addPlanarReflection`.

Every surface that lies in the rectangle takes the reflection, blurred by its own roughness and bent by its normal map; nothing on
the material changes. **Size** is the rectangle's, times the scale of the entity and of its parents (**Dimensions** shows the meters); the green arrow
points out of the mirror.

- **A wall mirror needs a metal:** Metallic 1 and Roughness 0, which is what **Use Mirror Material** gives. Anything else reflects strongly only at a low
  angle, as a polished floor or water does: seen from the front it returns about 4% of the light and looks like a painted wall. The component's section says so.
- **Moving or resizing the object** takes the reflection along: it is a child of its surface. Click **Fit to Surface** in the component's section when the mesh's
  shape changed or you put the plane on another surface; a **Blend Distance** or **Max Roughness** you set yourself stays. Or drag its edges with the
  [Resize tool](Shaping.md#the-resize-tool).
- **Nothing shows?** The top of the component's section says why, and what to do:
  - *Is too rough to mirror*: the material has to be smoother than **Max Roughness** (0.5; the reflection fades out over the last 30% below it), its **Roughness Map**
    included, as most floors have one. A new block's material is rougher. Click **Use Mirror Material** for a perfect mirror, or lower the material's
    **Roughness**, which multiplies the map: 0.1 to 0.3 is a polished floor.
  - *Is transparent*: clear water and glass do not show planes yet. Use an opaque material; for water a dark one, of roughness 0 to 0.05 and
    an IOR of 1.33.
  - *Not drawn*: the camera is behind it, it is too small on the screen, farther than its **Max Distance**, or the graphics quality draws no more at once (raise its
    **Priority**, or follow the link to [Graphics Quality](Graphics.md)). The outline of such a plane is faint in the view you work in.
- **The surface goes on beyond it** (a floor of several tiles, one of which has the plane): the reflection ends there, and the rest takes its light from the
  probes, the sky or screen-space reflections, whose color and sharpness differ. Enlarge the rectangle with the Resize tool, or let it end at a wall or where the
  material changes. **Blend Distance** softens the edge. The fit sets it to 0 for a mirror with a frame, and around a puddle it leaves the rougher ground out.
- **What it costs** is in its section too: "Drawn at 1280 x 720: 0.8 ms of the frame's 6.4 on the GPU". A small mirror costs nearly as much as a large
  floor. Out of view it costs nothing.
- **Two show at once** in a view at High and Ultra, one at Low and Medium, the highest **Priority** first; a scene that needs three or four chooses so in
  Custom: [Graphics.md](Graphics.md).
- **A mirror you stand in front of looks soft** below the Ultra preset, which draws it at half the view's size: set **Resolution** to 2 for that
  one. Thin things, a wire or a far pole, may flicker in it at half size. Rough floors do not need it.
- A lamp shows as its bulb in a mirror. A light without any bulb or fixture shows nothing there, as it does when you look at it.

## Water

In the Scene view point the mouse at the ground and choose **Shift+A > Water**: a lake of 20 x 20 m with ripples and its true reflection. **Ctrl+Z**
takes all of it back. Make it any size with the Scale or the Resize tool or by its Dimensions: the reflection goes with it, and the ripples keep their
size. Press Play to see them move; in the edited scene and while the game is paused they rest. What you change in the material while playing stays.

The lake is a flat plane, 5 cm over the ground you pointed at, and everything above it stands out of the water. A shore takes ground that is lower there:
model a hollow in Blender and import it ([Importing](Importing.md)), or stand banks around the lake, blocks or rocks that reach below its surface. Nothing
collides with it, so a character walks on the bed. Seen from below there is no water: keep the camera above it, or keep players out with a collider.

How the water looks is in its material, `Materials/Water.stmat`, which all lakes of the project share until you change it; the next lake then gets
its own. Under **Edit material**, below the **Ripples** heading at its end:

- **Ripples** is the wind: 0.1 a pond, 0.2 (as made) a breeze, 0.5 a windy lake, 1 as steep as it goes.
- **Ripple Size** is the length of the longest waves in meters: 0.3 for a puddle, 1 for a pond, 2 to 5 for a lake. Gusts, many times that long, make them
  steeper here and flatter there.
- **Ripple Direction** is where the wind drives them, **Ripple Speed** how fast against real water (1).
- **Base Color**, at the material's top, is what the depth looks like: near black for a deep lake, a brown green for a muddy one.

The water is opaque: its bed does not show through. For water seen through, a glass of it or a pool's tiles, use a material with **Transmission**
([Materials](Materials.md)), which shows no planar reflection yet. The reflection has the limits and the cost of any
[planar reflection](#planar-reflections): one at once at Low and Medium, two at High and Ultra, and none from farther than its **Max Distance** (500 m for a lake).
A lake beyond them, or with its Planar Reflection deleted, takes its light from the sky and the probes: it ripples, and shows nothing of what stands around it,
unless the scene's Post Process turns on **Reflections**.

## Materials that keep their energy

A rough metal scatters the light it receives between the tiny facets of its surface before it leaves; Strata counts that
light, so a white metal reflects all the light around it however rough it is, and rough metals look as bright as their
color says (since 0.7.0; before, a metal of roughness 1 lost about two thirds of its light and looked dull gray). Colored
metals such as copper or gold keep less at high roughness, as real ones do: each bounce between the facets takes some of
the light. Materials made darker to look right before may now be set to their measured colors.

A non-metal's **IOR** sets how much it reflects head-on: water (1.33) reflects 2%, glass and most plastics and paints (1.5,
the default) 4%, diamond (2.42) 17%, and 1 nothing (every surface still reflects more toward grazing angles). Give water
and wet ground 1.33: their reflections then have water's strength. Imported glTF materials keep the IOR their file gives
(`KHR_materials_ior`).

Highlights hold at 4K without sparkling: where a surface's normal map or curvature changes faster than the pixels can
show, its highlight spreads over the pixels it covers instead of flickering between single bright pixels (specular
anti-aliasing, since 0.7.0). Distant normal-mapped and curved surfaces therefore look slightly rougher than their
material says; flat surfaces are unchanged. Reflections that a normal map would turn into the surface itself fade out
instead of showing what lies below the surface. At the High and Ultra graphics quality the sky's reflections are filtered
at 512 texels per face (256 at Low and Medium), so mirror-like surfaces reflect a sharp sky at 4K.

## Sun and sky presets

The Sky section of the Inspector has four presets, each a sky and a sun of real values in one undo step (agents run
`lighting.applySkyPreset`): **Clear** (the physical atmosphere and a 120,000 lux sun 40 degrees up: sunny, deep blue
shadows), **Hazy** (thicker air: a paler sky and softer contrast), **Overcast** (an even gray sky of about 7,700 lux and a
faint, very soft sun) and **Golden Hour** (the sun 6 degrees up: warm light and long shadows). They keep the sun's direction
around the horizon and make the sky and the sun a scene lacks. A real sun would turn the image white under a manual
exposure (an **Exposure** of 0 suits a 3 lux sun), so a preset turns the Post Process's **Auto Exposure** on (its
**Exposure** compensation back to 0) and raises its **Auto Exposure Max EV** to 16 when lower; undo brings the old
exposure back.

How sunny a scene looks depends most on its **sun to sky ratio**: the light flat ground gets from the sun over what it gets
from the sky (the lighting debug views' legend names it).

| Light | Sun : sky on flat ground |
| --- | --- |
| Clear noon | 6 to 10 |
| Hazy day | 3 to 5 |
| Golden hour | about 1 to 2 |
| Overcast | below 0.3 |

Below 3 a sunny scene looks flat and gray; far above 10 its shadows turn black. New procedural skies are balanced for the
default 3 lux sun (about 8).

Models from kits whose exporter writes sRGB colors into glTF's linear base color factors (Kenney's, for one) look washed
out: lighter and paler than their artist chose. Turn on **Base Color Factors Are sRGB** in their import settings.

## Ambient occlusion

The **Post Process**'s **Ambient Occlusion** darkens the light from the sky and the surroundings in creases and corners and
under objects, where less of the sky is seen, so things sit on the ground. It is computed from the image each frame, clean
without TAA.

- **Ambient Occlusion Radius** (1 m): how far around a surface occluders darken it. On screen it stays between 0.3% and 12%
  of the view's height: far away objects keep a thin contact line, close-ups do not turn into dark halos.
- **Ambient Occlusion Intensity** (1): how strongly; above 1 darker.
- **Ambient Occlusion Multi Bounce** (on): bright surfaces reflect light into their own creases, so white plaster stays
  light in its corners while dark soil darkens fully. It also applies to materials' occlusion maps.
- Its cost follows the **Graphics Quality**'s ambient occlusion quality (Low, Medium, High, Ultra: more samples per pixel).
  The occlusion only sees what is on screen: things behind others or outside the view do not occlude.

## Global illumination (experimental)

The **Post Process**'s **Global Illumination** (off by default) adds bounce light traced in the world around the camera: a
sunlit floor lights the walls and the ceiling, a red floor tints them, glowing surfaces light their surroundings, light
goes on bouncing between the surfaces as it does in life (at High: a room lit by a lamp in its ceiling has a lit ceiling,
and colored walls tint the floor beside them), and a closed room stays dark, whether the source is on screen or not. The
engine keeps a voxel copy of the scene around the camera, lights it with the sun every frame and gathers it in probes;
moving the sun moves the bounce in the same frame.
The probes keep a history in the world, not on the screen: their rays turn every frame and each probe averages what they
saw, which smooths away most of the blotches one set of rays leaves on walls, so it neither smears behind a moving camera
nor crawls on thin geometry such as fences. Light that changes (the sun turns, a lamp switches) is followed at once and
averaged again from there; a sun that keeps moving trails a little behind.

- **Global Illumination Intensity** (1): how much of the traced light shades surfaces; 1 as traced.
- It runs at the **Graphics Quality**'s Global illumination level: High at High and Ultra, none at Low and Medium (see
  Graphics). Without it, the image is exactly what it was before.
- **The first time you switch it on**, or choose another level, its shaders are made ready beside your work: the view goes on
  as it was, says "Global illumination is getting ready", and the light shows a few seconds later. Later starts have them.
- **Most players of an exported game start without it**: while the project's preset is High, the default, only graphics cards
  with 15 GiB or more get it ([What a player starts with](Graphics.md#what-a-player-starts-with)). Give every closed room a
  baked Room Probe as well, and look at your scene without it before you give the game away.
- **Walls:** the voxels are 10 cm at High and 20 cm at Low. A wall thinner than two of them, 20 cm at High and 40 cm at
  Low, is lit from both sides at once: give rooms walls at least that thick, so that they stay lit from inside only.
- **The first frames after a cut:** when the camera jumps (a cut, a teleport, a scene just opened), the voxels around the
  new place are built first, and until they are the image shows the light without global illumination. Then each further
  bounce arrives a frame after the one before: rooms fill with light over 12 frames when their brightest surface is
  plaster-like (albedo 0.58), 17 for a white of 0.73 and up to 38 for the brightest whites, and so they do when the light
  changes (the sun moves, an object is placed). The probes' history then takes about 50 more frames to smooth the
  light. The editor's captures and the project's picture wait for it.
- **Moving objects** take part while they move: a crate pushed across a floor shades the floor beside it and tints it with
  its color in the same frame. While it moves the engine takes each of its parts as a box of its size with soft edges; a
  quarter of a second after it stops, it rebuilds the object's exact shape and eases the light around it over to that
  within another quarter of a second, as it does when the object starts to move. Most of the object's shade and tint
  is there the moment it stops; the rest arrives in that half second, and close to the object the light visibly
  shifts then: under an open sky by up to a quarter of a nearby point's light in small steps, in a closed room lit
  only by bounce light by up to half, a quarter of it in a single frame. Animated characters receive the bounce light
  but do not block or bounce it yet.
- **Debug views** (the viewport's debug view chip): **GI** shows the bounce light on surfaces made white, **Open** the share
  of the sky each surface sees, **Voxels** the voxel copy of the scene (walls too thin in the error color) and **Probes**
  the probes, dead ones dark red.
- It is experimental:
  - The east wall and the ceiling of a sunlit room get about half of their first bounce.
  - At Low, light bounces only once, as it did before every bounce came: a room lit by a panel in its ceiling keeps a
    dark ceiling there. Low's coarser probes would let bounced light into a closed room's corners; High bounces on.
  - A surface that the probes around it see little of gets little indirect light, darker than without global
    illumination: gaps, recesses and ledges thinner than about two voxels (20 cm at High, 40 cm at Low) and the bases of
    walls beside bright patches can go dark (at High and Ultra never black: a gap that no probe sees keeps about a
    twentieth of the light of the probes on the camera's side of it, about what bounces carry that far in, which beside
    sunlit ground still looks nearly black, as a real gap does; at Low the walls' and floors' far corners can still go
    black). Outdoors this shows at the foot of large boxes on the ground and on ThirdPerson's ledges, fence rails and
    ground folds; indoors as a dark band where the floor meets a wall below a sunlit window, under low overhangs (the
    floor under a ball's rim), in narrow gaps between an object and a wall and on the floor along the foot of a tall box
    beside a wall.
  - Low is too dark.
  - Its light fades out from 7.5 m to 9.5 m around the camera and from 5.5 m to 7.5 m above and below it at High
    (Low: 7 m to 9 m, and 2.8 m to 4.8 m), and outdoors that edge can show.
  - Round objects read a few percent dark at their sides.
  - A wall that stands at an angle to the world's axes glows softly around a patch of sunlight on it (up to about two
    and a half times the bounce light of its shadowed part).
  - A moving ball, barrel or hollow object shades and bounces light as the box around it would, until it rests. More than
    64 parts moving at once, or very large moving objects, are left out of the bounce light until they rest. In a room
    lit by bounce light, the floor right before a moving object visibly flickers as the object advances: by about a
    tenth of its brightness, a few frames at a time, about every half meter at High.
  - It costs about 5.2-5.3 ms of GPU time at 3840 x 2160 at High.

  Use it for interiors and look at them with the **GI** debug view.

## The path-traced view

**Path Traced**, in the list the viewport's **debug view** chip opens, shows the scene lit by light paths followed from
the camera through the world, bounce after bounce (up to 32). It is a reference to judge the normal picture by, not a way
to play a game, and games never contain it.

- The picture is grainy at once and clears while nothing moves: one sample of every pixel a frame while you work, as many
  as fit into 25 milliseconds a frame half a second after you stop. Outdoors and by lamps that is seconds; a room lit by small
  glowing surfaces alone takes minutes. The note in the view's corner counts them ("Path traced: 469 of 16,384 samples"); at
  16,384 the picture is finished and costs nothing more.
- It starts again when the camera or anything in the scene moves or changes, and when a texture arrives sharper. The
  note says what it still waits for ("Waiting for 3 textures").
- **F9** opens the view, then flips between it and the normal picture (also **Flip to the normal picture** in the chip's
  list). The samples are kept meanwhile, so flip back and forth and look at what changes. The exposure is the normal
  picture's in both. **View > Path Traced Picture** turns the view on and off; so does **Lit** in the chip's list.
- It needs a graphics card with ray tracing; without one the entry is gray and its tooltip says why.
- It holds 16 bytes of graphics memory for every pixel (127 MiB at 4K), besides what rays need of the scene, and lets go
  of all of it when you choose another view.

It shows the sun and its disk, the sky, point, spot and rect lights with the shadows their size casts, glowing surfaces, haze
and height fog (not inside a room whose probe has [**Room**](#interiors) on), and every bounce between them. Like the normal
picture it lets a lamp shine through walls while its **Cast Shadows** is off.

**A lamp in a glowing bulb.** Give the bulb's mesh the **Light Surface** tag (**Add Component > Lighting**). The bulb then looks as
bright as its material says and the light in it lights the room, once. Without the tag the bulb's glow lights the room as well as
the lamp does, and leaves bright dots that take many samples to clear. The bulb's material must be single-sided, as it is
unless you turn **Double Sided** on: a double-sided shell keeps the lamp's light in, here and in the normal picture's shadows.

**A room may look too bright in it.** Both pictures have the exposure the normal picture calls for. By lamp light the normal picture
lacks most of the light that walls and ceilings send on, so it opens the exposure further than the traced picture needs. Compare
where the light goes, not whether white burns out, or set the exposure by hand (Post Process, **Auto Exposure** off).

**Some things it leaves out**, and the note names those your scene has: "Not shown: clear coat, 4 decals". More samples do
not bring these:

- characters beyond the nearest 64 (one made of several meshes counts as many);
- refraction in glass: glass reflects and tints, and lets you see straight through it;
- other see-through surfaces, clear coat, decals, and particles with the light of their effects;
- occlusion maps, on purpose: they darken corners by hand, which the paths do by themselves.

Compare only what the note does not name. Two more differences are the normal picture's own approximations at work: a bumpy
surface that faces away from the sun shows no highlight in the traced picture, and what you hide for editing leaves the
view but keeps lighting and shadowing the rest.

**As a number.** Agents and scripts ask `viewport.comparePathTraced` how far the normal picture lies from this one: the whole
picture's light over the reference's (`bias`, 0.1 is 10% too bright), the error over small areas and in stops, the place that is
furthest off, and a picture of the difference, red where the normal picture is too bright and blue where it is too dark. A light
source in view, such as the sun's disk, is thousands of times brighter than everything it lights: it counts with a limited
brightness, so that the numbers speak of the rest.

## Debug views

The **debug view** chip on the viewport's toolbar has views that show the scene's light instead of its image, each
with a legend:

- **Lighting**: every surface white, lit as the scene lights it. Shadows, the sky's color and how bright the sun is
  against the sky show without the materials' colors in the way.
- **AO**: the ambient occlusion that darkens the indirect light, white where nothing occludes.
- **Indirect**: only the light from the sky, reflection probes and reflections, without the sun and the other lights.
- **Luminance**: how bright each part of the image really is, in bands one exposure value (EV100) wide: each band twice
  as bright as the one below it. An interior lit by a window is about EV 7 to 9, a sunlit street about 14 to 15, the
  sunlit sky above 13.
- **Albedo**: the materials' base colors. Real materials lie between about 0.03 (charcoal, fresh asphalt) and 0.85 (fresh
  snow): darker ones are marked blue, brighter ones striped red, with their share of the image in the legend. Colors
  outside that range make lighting look wrong however it is set up.
- **Specular** and **Diffuse**: only the light surfaces reflect as highlights and reflections, or only the light they
  scatter, without emission, fog and the light glass lets through. They show which kind of light a look comes from; they
  do not add up to the picture: the sky shows in both, and automatic exposure meters each view on its own.
- **Clusters**: how many point and spot lights each pixel's light cluster lists, in bands (none, 1, 2-3, 4-7, ..., up to
  a full cluster, 256 lights unless the renderer lists more): every pixel's shading walks its cluster's list, so crowded
  bands are where many lights cost the most.

Every view's legend names the **sun to sky ratio** on flat ground: how much more light a horizontal surface in the sun gets
than one in the shade. A clear day gives 6 to 10, a hazy one 3 to 5, golden hour about 1 to 2, an overcast day below 0.3.
