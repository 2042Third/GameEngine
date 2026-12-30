# Effects

Fire, smoke, sparks and dust are *particle effects*: an effect asset (`.stparticles`) describes one or more *emitters*,
each spawning particles and changing them over their life with *modules*, and an entity plays it through its
**Particle System** component. This guide is for people making scenes in the editor;
[DeveloperGuide.md](../DeveloperGuide.md) ("The effect editor" and the particle bullets of "Rendering") explains how the
engine simulates and draws them, and the [strata-scripting skill](../../.claude/skills/strata-scripting/SKILL.md) has the script
API for agents.

## Placing a preset

- In the Scene view, **Shift+A > Effects** places Fire, Campfire, Smoke, Sparks, Dust or an Empty effect where you
  click: the
  effect's origin goes on the surface under the mouse. Hover an entry for what it makes.
- The first placement of a preset makes its asset in `Effects/` (`Effects/Fire.stparticles`); later placements share
  it while it still holds the preset as made. Once you changed that copy, the next placement makes a fresh one
  (`Fire 2`), so a placed preset always looks as the preset does.
- The presets are textured: their flames, smoke and dust play flipbooks (see "Textures and flipbooks" below). The first
  placement copies the flipbooks your project does not have yet into `Effects/Flipbooks` (a flame, a smoke puff and its
  normals) and imports them, which takes a moment; the effect appears once they are in. If you deleted them since, the
  next placement brings them back. **Ctrl+Z** takes the whole placement back: the entity, the effect, the flipbooks it
  copied and the folders it made for them.
- **Fire and Campfire light what is around them**: Fire's flames' **Light** module gives it a warm light 1.2 m above
  them (600 candela, Source Radius 0.25 m, with shadows) that flickers with the flames, comes up as the fire starts and
  dies down when it stops. Campfire's is dimmer (120 candela, 1.1 m up, Source Radius 0.35 m), so that the ground at
  dusk stays darker than its flames; raise it for a fire that should light a clearing. Change the light, or remove the
  module for a fire that should not light its surroundings, in the effect's Flames emitter (see "Lights" below).
- The Content Browser's **New > Particle Effect** makes an effect (Empty or a preset, with its flipbooks) in the open
  folder without placing it; drag it into the Scene view to place it.
- The presets come with Strata, in the `Presets/VFX` folder beside the editor. Change your project's copy, not those
  files: an update of Strata replaces them.

| Preset | What it is | Start from it for | GPU time at 3840 x 2160, 6 m away |
| --- | --- | --- | --- |
| Fire | A small fire about a meter tall: flame tongues (700 nits, added to what is behind them, a flipbook drawn upright), embers rising from them, lit wood smoke above, and its light | Braziers, torches and fires seen in the dark; for a bonfire, scale the entity and set the Particle System's **Size Scale** and **Spawn Scale** to the same factor (scaling the entity alone gives a ring of small flames) | 0.33-0.38 ms |
| Campfire | A log fire a meter wide and 1.5 m tall: a dense body of flame (20,000 nits) with taller tongues out of its middle (16,000 nits), opaque where it is thick, so it stands before a sunlit ground or sky; embers, a wider column of smoke, and a 120-candela light. The logs are yours: lay a few logs or stones across its foot, where the flames start | Campfires and signal fires outdoors, by day as at night | 0.38-0.39 ms |
| Smoke | A rising column of faint, lit puffs (albedo 0.55) that widen as they climb and drift with a light wind | Chimneys, smoldering ruins, signal fires | 0.45-0.51 ms (the costly one: every pixel of the column is shaded by several lit layers) |
| Sparks | A burst of thin stretched sparks (12,000 nits) that fall, bounce and die, with a few soft puffs of smoke | Impacts, welding, a hammer on an anvil | 0.15-0.21 ms |
| Dust | A low, wide cloud of many faint, sandy puffs that spread and settle | Footfalls, landings, a vehicle on a dirt road | 0.27-0.32 ms |

Every preset is judged in a new project at noon and at dusk (the sun 2 degrees up, 240 lux), close up and from 6
meters, with TAA on and off, paused and playing. In full sun Fire reads faint: its thin
flames only add their light to the bright ground behind them. Campfire holds there, as the thick, sooty flames of a log
fire do: they hide what is behind them (its flames' **Blend** is 0 to 0.1, not 1) and are bright enough for noon. At
dusk both pool their light on the ground around them. A new project's camera exposes automatically, and at dusk
it opens up for the dark ground (the flames themselves are not metered); the flames still keep their tongues and their
orange, because a glowing particle far brighter than what the camera exposes for rolls off (**Roll Off Emission**,
below) instead of burning white. Campfire's flames roll off sooner than Fire's, so its thick body stays golden there,
where Fire's middle goes pale. The Effects Density row of the quality settings thins every effect on Low. The GPU
times (measured on an RTX 5090) include about 0.13-0.17 ms that the first effect in view pays for sorting and setup,
whatever it draws; more effects share it.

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
- Every edit is saved and is one undo step (**Ctrl+Z**; redo **Ctrl+Shift+Z** or **Ctrl+Y**; a drag is one step), also
  while the game plays, and every instance of the effect in the scene follows at once.

## How particles look

- The emitter's **Renderer** decides how its particles are drawn: facing the camera (Billboard), stretched along their
  motion (Stretched, for sparks and rain), lying flat (Horizontal) or upright (Vertical).
- **Lighting** is Unlit (the particle shines with its Emission, as flames and sparks do) or Lit (the sky, the sun with
  its shadow and the lights light its Albedo, as smoke and dust are lit).
- Without a texture, **Shape** draws a round, soft **Dot** or a **Puff**: a cloudy, noisy blob that drifts as the
  particle ages, so that smoke and flames without textures do not look like bubbles. Puffs are drawn only where a
  particle covers enough pixels to show them; tiny particles stay dots.
- **Blend** goes from alpha blending (0: smoke, dust) to adding light (1: sparks, flames).
- **Roll Off Emission** (on) keeps a glowing particle from burning white when the camera exposes for something much
  darker, as a fire at dusk does: up to **Emission Headroom** (3 stops, eight times brighter than middle gray) above what
  the camera exposes for its Emission is as given; beyond that it eases toward 2 stops more, and its color and the
  flipbook's detail stay. In daylight, or with the Exposure set for the fire, nothing changes. It follows the exposure
  of the frame before, so the flames brighten and dim with the auto exposure as you look around, as film does. Effects
  never move the auto exposure themselves: the camera exposes for the scene around them (their light on the ground
  counts, the particles do not), so a burst of sparks does not darken the picture. Turn Roll Off Emission off for an
  effect that must be exactly as bright as its Emission says.
- The graphics quality's **Effects density** (see [Graphics.md](Graphics.md)) spawns fewer particles on Low.

## Lights

Particles themselves light nothing around them. An emitter's **Light** module gives its effect a point light, as a
fire, a lantern or a magic glow has:

- **Color** and **Intensity** (candela, as a Point Light's; a range or a curve over the emitter's cycle), **Range**,
  **Offset** (where the light is, from the effect's origin; it turns and scales with the entity) and **Source Radius**.
- **Flicker** (0 steady, 0.3 a lively fire: up to 30% brighter or darker) at **Flicker Rate** times a second. The
  flicker follows the effect's time, so a replay flickers the same way.
- **Fade In** and **Fade Out**: seconds the light takes to come up when the emitter starts spawning and to die down when
  it stops. A paused effect keeps its light; an inactive entity's effect has none.
- **Cast Shadows** with **Shadow Bias**, **Shadow Normal Bias** and **Shadow Filter Radius**, as a Point Light's. A
  flickering light keeps its shadow; it takes one of the scene's shadowed lights' places like any point light.
- The entity's Particle System **Tint** colors the light and its **Brightness** scales it. Scaling the entity widens the
  light's Range and Source Radius with it; its Intensity stays the effect's, so raise it for a bonfire.
- A prewarmed loop (the Fire and Campfire presets) starts at full light, as its flames do.
- The light belongs to the effect, not the entity: every fire placed from one effect shares it, so changing it changes
  them all (duplicate the effect for a fire of its own), and the entity's Brightness and Tint act on its flames and its
  light together.
- In the editor the light shows while its effect plays or is paused in the preview: Stop, or Play All off for effects
  you have not selected, puts it out with the particles, and a reflection probe baked then sees no fire light.
- A scene draws at most 64 such lights at once: those nearest the camera, a kept light holding its place until another
  is a quarter nearer, so they do not trade places as you move. The editor's `editor.status` reports how many were
  left out (its `renderStats.transientLightsDropped`).

## Textures and flipbooks

A *flipbook* is one image holding a grid of frames: a flame tongue or a smoke puff drawn at its birth, through its life,
to its death, left to right and top to bottom. Each particle plays it over its own life, so a hundred particles show a
hundred moments of it, and the fire never looks like a pattern.

**The fastest way to a textured fire** is that of the Showcase (the **High Desert Outpost** sample). Make a copy of the
sample from the launcher (Samples), then, in your own project, choose the Content Browser's **Import > Folder...** twice, for two folders of the copy:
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
shows a fire at dusk. The Fire preset's flames are added to what is behind them (Blend 1) at 700 nits, with a yellower
gradient: a flame never darkens what is behind it (in sun, a partly blended flame darker than the sunlit ground reads
as brown straw), and the overlapping tongues add up to the Showcase's brightness at dusk. In daylight such a fire reads
faint and yellow. The Campfire preset is made for the sun as well: blended, but more than twenty times as bright, so that
its flames are brighter than the sunlit ground they hide, and with a very low **Emission Headroom** (0.1 stops in the body,
0.3 in the tongues), which holds that brightness just above what the camera exposes for once it exposes for dusk. The
lower the headroom, the more of their color the flames keep; a glowing thing that should read as blinding wants more.

Smoke is lit by the scene: it glows where the fire's light and the low sun reach it and is grey elsewhere, so give it a
real albedo (0.3 to 0.6) rather than making it bright, and build its density from many faint puffs rather than a few
dense ones (those read as cotton balls).

The fire pit's light stands above the flames' middle (1.2 m) with its shadow filter at its widest (Shadow Filter Radius
8): a light low in the flames throws the stones' shadow as a hard black star around the pit. On open ground so wide a
filter darkened the ground beyond the square right below the light at Low and Medium before 0.10, so the Fire preset's
light filters 3 texels. The ground just beyond the stones sees none of the flames, so under that light alone it is a
black ring at dusk; real stones, smoke and embers throw some light back into it, which the Campfire gives with a dim
Light module on its Flames emitter (80 candela, 0.6 m up, no shadows, range 4 m). The embers glow through cracks in a
dark crust (an emissive map), not as one glowing color.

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
