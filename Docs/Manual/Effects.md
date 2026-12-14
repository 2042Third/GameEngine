# Effects

Fire, smoke, sparks and dust are *particle effects*: an effect asset (`.stparticles`) describes one or more *emitters*,
each spawning particles and changing them over their life with *modules*, and an entity plays it through its
**Particle System** component. This guide is for people making scenes in the editor;
[DeveloperGuide.md](../DeveloperGuide.md) ("The effect editor" and the particle bullets of "Rendering") explains how the
engine simulates and draws them, and the [strata-scripting skill](../../.claude/skills/strata-scripting/SKILL.md) has the script
API for agents.

## Placing a preset

- In the Scene view, **Shift+A > Effects** places Fire, Smoke, Sparks, Dust or an Empty effect where you click: the
  effect's origin goes on the surface under the mouse. Hover an entry for what it makes.
- The first placement of a preset makes its asset in `Effects/` (`Effects/Fire.stparticles`); later placements share
  it while it still holds the preset as made. Once you changed that copy, the next placement makes a fresh one
  (`Fire 2`), so a placed preset always looks as the preset does.
- The presets are textured: their flames, smoke and dust play flipbooks (see "Textures and flipbooks" below). The first
  placement copies the flipbooks your project does not have yet into `Effects/Flipbooks` (a flame, a smoke puff and its
  normals) and imports them, which takes a moment; the effect appears once they are in. **Ctrl+Z** takes the whole
  placement back: the entity, the effect and the flipbooks it copied.
- The Content Browser's **New > Particle Effect** makes an effect (Empty or a preset, with its flipbooks) in the open
  folder without placing it; drag it into the Scene view to place it.
- The presets come with Strata, in the `Presets/VFX` folder beside the editor. Change your project's copy, not those
  files: an update of Strata replaces them.

| Preset | What it is | Start from it for |
| --- | --- | --- |
| Fire | A campfire about a meter tall: flame tongues (2,500 nits, a flipbook drawn upright), embers rising from them and lit wood smoke above | Campfires, braziers, burning wrecks (scale the entity) |
| Smoke | A rising column of many faint, lit puffs (albedo 0.55) that widen as they climb | Chimneys, smoldering ruins, signal fires |
| Sparks | A burst of stretched sparks (50,000 nits) that fall, bounce and die, with a few puffs of smoke | Impacts, welding, a hammer on an anvil |
| Dust | A low cloud of lit, sandy puffs that spread and settle | Footfalls, landings, a vehicle on a dirt road |

Every preset is judged in a new project at noon and at dusk, close up and from 6 meters, with TAA on and off. A fire
reads faint in full sun, as real flames do; at night or dusk it lights nothing but itself, so place a Point Light above
the flames (see "The Showcase's fire" below).

## Seeing effects while you edit

Effects play in the Scene view while you edit, without pressing Play, and never change the scene:

- **Play All** (on by default) plays every effect of the scene, so what you placed stays visible while you place other
  things. Turned off, only the selected effects play.
- The **preview bar** at the top of the Scene view shows while effects play, and in a scene with effects also when none
  plays, so that Play All can always be turned back on. It plays, pauses, stops and restarts the preview, changes its
  speed, and seeks to a time: the effects are simulated again from the start, so a seek shows the same particles every
  time.
- Effects with a one-shot burst (sparks) replay a moment after they end.
- While effects play, the editor draws at its full frame rate so that they move smoothly; **Pause** on the preview bar
  lets it slow down when idle.

## Changing an effect

- Select the entity and press **Edit** on its Particle System component in the Inspector, or **Edit** on the Scene
  view's preview bar: the effect opens in the **Asset** tab. Edit is turned off, with a tooltip saying why, when the
  selected entities play different effects or when the component names no effect or one the project no longer has.
- The Asset tab lists the effect's values, its parameters and a card per emitter with its modules. Numbers can be a
  constant, a range or a curve over the particle's life; colors a swatch, a gradient or a temperature in kelvin (a
  blackbody's color, as fire glows). Click a curve or gradient bar to edit it.
- Every edit is saved and can be undone, and every instance of the effect in the scene follows at once.

## How particles look

- The emitter's **Renderer** decides how its particles are drawn: facing the camera (Billboard), stretched along their
  motion (Stretched, for sparks and rain), lying flat (Horizontal) or upright (Vertical).
- **Lighting** is Unlit (the particle shines with its Emission, as flames and sparks do) or Lit (the sky, the sun with
  its shadow and the lights light its Albedo, as smoke and dust are lit).
- Without a texture, **Shape** draws a round, soft **Dot** or a **Puff**: a cloudy, noisy blob that drifts as the
  particle ages, so that smoke and flames without textures do not look like bubbles. Puffs are drawn only where a
  particle covers enough pixels to show them; tiny particles stay dots.
- **Blend** goes from alpha blending (0: smoke, dust) to adding light (1: sparks, flames).
- The graphics quality's **Effects density** (see [Graphics.md](Graphics.md)) spawns fewer particles on Low.

## Textures and flipbooks

A *flipbook* is one image holding a grid of frames: a flame tongue or a smoke puff drawn at its birth, through its life,
to its death, left to right and top to bottom. Each particle plays it over its own life, so a hundred particles show a
hundred moments of it, and the fire never looks like a pattern.

**The fastest way to a textured fire** is the Showcase sample's. Make a copy of the sample from the launcher (Samples),
then, in your own project, choose the Content Browser's **Import > Folder...** twice, for two folders of the copy:
`Assets/Generated/VFX` (the flipbooks) and `Assets/Effects` (the `Campfire` and `LanternFlame` effects). A folder comes
in whole with its `.meta` files, so the images keep their import settings and the effects find their textures. Drag
`Campfire` into the Scene view, and it burns as it does in the Showcase. Change its copy as you like; the values are
explained below.

To make a flipbook effect of your own:

1. Import the image, select it in the Content Browser, and in the **Asset** tab's **Import Settings** set **Flipbook
   Columns** and **Flipbook Rows** to its grid (each frame then gets mip levels of its own, so a distant particle never
   shows its neighbor's frame) and **Wrap** to Clamp, then press **Apply**. **Usage** is picked from the file's name (a
   name ending in `_mask` imports as Data, one ending in `_nor` or `_normal` as NormalMap); check it:
   - **Data** for a one-channel (grayscale) image: it is the particle's coverage, white times the emitter's color.
     Flames and smoke need nothing more, and it takes half the memory of color.
   - **Color** for an image with color and alpha.
   - **NormalMap** for a lit emitter's normals (OpenGL's convention, +Y up), so lit smoke shades as a volume with its
     own folds instead of a flat card.
2. On the emitter, add the **Flipbook** module with the same Columns and Rows (Mode Over Life, Blend on) and give the
   **Renderer** the texture (and the normal map).
3. Draw flames **Vertical** (upright, turning only about the vertical toward the camera, so they stand up even seen from
   above) with **Pivot** Y about -0.4, so the tongue's foot sits where the particle is born; draw smoke as Billboards
   with a random rotation.

Leave a few texels empty around every frame: a frame's edge must fade to nothing, or each particle shows a square
outline. The engine's flipbooks are written by `Tools/GenerateVFXTextures.py` (a flame tongue, a smoke puff and its
normals, 8 x 8 frames of 128 texels).

### The Showcase's fire, as an example

The Showcase sample's fire pit and lanterns burn at dusk with effects made this way (`Assets/Effects/Campfire` and
`LanternFlame`). The scene is saved at the golden hour, when they are off: to see them, press Play and then **6** (the
dusk shot), or open the photo mode (**P**) and set the time after 18:30; in the editor, turn on the `FirePit.Embers`
entity (or open `Effects/Campfire` in the Asset tab). Their values were set by looking at them at dusk at 3840 x 2160,
playing and paused, with temporal anti-aliasing on and off, and are a good start for fires of your own:

| Emitter | Light | Values |
| --- | --- | --- |
| Flames (Campfire) | Unlit, Blend 0.6, **Emission 1,500 nits** at their base | 60 a second from a cone of 0.3 m, 0.45-0.75 s, 0.26-0.4 m wide and growing to 1.9 times as tall; they rise slowly (0.1-0.3 m/s, a light upward pull, strong drag) and fade before their flipbook lifts their feet, so the tongues stay on the fire and grow instead of flying off; a blackbody gradient from 2,100 K to 1,200 K that dims as it cools (a flame's tips are far dimmer than its base); the flame flipbook, Vertical |
| Embers | Unlit, Blend 1, **30,000 nits** | Born where some of the flames die, 0.8-1.6 s, 1.2 cm, Stretched, 1,400-1,900 K |
| Smoke | Lit, **Albedo 0.42** (a darker wood smoke), alpha 0.09 | 20 a second from 1.6 m up (0.4 m above the fire's light: lit smoke much closer to a point light glows as a bright ball), 4-6 s, 0.6-0.85 m growing to 2.6 times; many thin puffs overlap into a column that widens and thins; the smoke flipbook with its normals, fading near the camera |
| Lantern flame | Unlit, Blend 0.6, **1,500 nits** | 16 a second on the burner, 0.35-0.5 s, 2.4-2.8 cm wide and 1.4 times as tall, inside clear glass |

Real flames are of the order of 10,000 nits, but at an exposure for a dusk sky a textured flame that bright burns to a
white blob with no tongues in it. Around 1,500 nits the tongues keep an orange body around a yellow-white core, as film
shows a fire at dusk; the Fire preset burns at 2,500 nits with a yellower gradient, so that it keeps some body at noon
in a new project's daylight and still shows tongues at dusk. In daylight a fire reads faint and orange, as real flames
do in sunlight. Smoke is lit by the scene: it glows where the fire's light and the low
sun reach it and is grey elsewhere, so give it a real albedo (0.3 to 0.6) rather than making it bright, and build its
density from many faint puffs rather than a few dense ones (those read as cotton balls).

The fire pit's light stands above the flames' middle (1.2 m) with its shadow filter at its widest (Shadow Filter Radius
8): a light low in the flames throws the stones' shadow as a hard black star around the pit. The embers glow through
cracks in a dark crust (an emissive map), not as one glowing color.

A flame inside glass needs glass that lets it through: a blended glass (Alpha Mode Blend, Base Color black with an alpha
of a few hundredths) shows the flame and keeps the glass's reflections, while a transmissive glass (Transmission above
0) is drawn with depth and hides the particles behind it. A white base color makes the glass scatter its own lantern's
light and read as a frosted globe.

## Effects in scripts

A script plays its entity's effect through `GetEntity().GetParticleSystem()`: `Play()`, `Stop()` (or `Stop(true)` to
clear the particles at once), `Restart()`, `Emit(count)` and `SetParameter(name, value)`. `Effects::PlayAt(effect,
position)` plays an effect where no entity is (an explosion), and `Effects::Stop` stops it. A script can also add the
component by name: `AddComponent("ParticleSystem")`, then set its `Effect` property. Turn off **Play On Start** on the
component for an effect a script starts.
