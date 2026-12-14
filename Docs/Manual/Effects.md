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
- The Content Browser's **New > Particle Effect** makes an effect (Empty or a preset) in the open folder without placing
  it; drag it into the Scene view to place it.
- The presets come without textures: their flames, smoke and dust are drawn as soft procedural puffs (see "How
  particles look" below). They read well from a few meters away; for close-ups, give the emitters a flipbook (see
  "Textures and flipbooks" below), as the Showcase sample's fire pit does.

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

1. Import the image and set its **import settings** (Content Browser, select it, Import tab): **Flipbook Columns** and
   **Flipbook Rows** to its grid (each frame then gets mip levels of its own, so a distant particle never shows its
   neighbor's frame), **Wrap** Clamp, and **Usage**:
   - **Data** for a one-channel (grayscale) image: it is the particle's coverage, white times the emitter's color. Flames
     and smoke need nothing more, and it takes half the memory of color.
   - **Color** for an image with color and alpha.
   - **Normal Map** for a lit emitter's normals (OpenGL's convention, +Y up), so lit smoke shades as a volume with its
     own folds instead of a flat card.
2. On the emitter, add the **Flipbook** module with the same Columns and Rows (Mode Over Life, Blend on) and give the
   **Renderer** the texture (and the normal map).
3. Draw flames **Vertical** (upright, turning only about the vertical toward the camera, so they stand up even seen from
   above) with **Pivot** Y about -0.4, so the tongue's foot sits where the particle is born; draw smoke as Billboards with
   a random rotation.

Leave a few texels empty around every frame: a frame's edge must fade to nothing, or each particle shows a square
outline. The engine's flipbooks are written by `Tools/GenerateVFXTextures.py` (a flame tongue, a smoke puff and its
normals, 8 x 8 frames of 128 texels); copy them from the Showcase sample (`Assets/Generated/VFX/`) into your project.

### The Showcase's fire, as an example

The Showcase sample's fire pit and lanterns burn at dusk with effects made this way (`Assets/Effects/Campfire` and
`LanternFlame`). Their values were set by looking at them at dusk at 3840 x 2160, with temporal anti-aliasing on and
off, and are a good start for fires of your own:

| Emitter | Light | Values |
| --- | --- | --- |
| Flames (Campfire) | Unlit, Blend 0.6, **Emission 3,500 nits** at their base | 34 a second from a cone of 0.2 m, 0.55-0.9 s, 0.34-0.5 m wide and growing to 1.6 times as tall; a blackbody gradient from 2,100 K to 1,200 K that dims as it cools (a flame's tips are far dimmer than its base); the flame flipbook, Vertical |
| Embers | Unlit, Blend 1, **30,000 nits** | Born where a quarter of the flames die, 1.2-2.4 s, 1.2 cm, Stretched, 1,400-1,900 K |
| Smoke | Lit, **Albedo 0.42** (wood smoke), alpha 0.3 | 7 a second from 0.75 m up, 4-6 s, 0.45-0.7 m growing to 3.2 times, stopped by colliders, the smoke flipbook with its normals, fading near the camera |
| Lantern flame | Unlit, Blend 0.6, **2,500 nits** | 16 a second on the burner, 0.35-0.5 s, 2.4-2.8 cm wide and about twice as tall, inside clear glass |

Real flames are of the order of 10,000 nits, but at an exposure for a dusk sky a textured flame that bright burns to a
white blob with no tongues in it. Between 3,000 and 5,000 nits the tongues keep their orange body around a white core,
as film shows a fire at dusk; the untextured Fire preset's soft puffs take more (16,000). At noon the same fire reads as
a pale flicker, as real flames do in sunlight. Smoke is lit by the scene: it glows where the fire's light and the low
sun reach it and is dark grey elsewhere, so give it a real albedo (0.3 to 0.6) rather than making it bright.

A flame inside glass needs glass that lets it through: a blended glass (Alpha Mode Blend, a base color alpha of a few
hundredths) shows the flame, while a transmissive glass (Transmission above 0) is drawn with depth and hides the
particles behind it.

## Effects in scripts

A script plays its entity's effect through `GetEntity().GetParticleSystem()`: `Play()`, `Stop()` (or `Stop(true)` to
clear the particles at once), `Restart()`, `Emit(count)` and `SetParameter(name, value)`. `Effects::PlayAt(effect,
position)` plays an effect where no entity is (an explosion), and `Effects::Stop` stops it. A script can also add the
component by name: `AddComponent("ParticleSystem")`, then set its `Effect` property. Turn off **Play On Start** on the
component for an effect a script starts.
