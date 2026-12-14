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
  particles look" below). They read well from a few meters away; for close-ups, give the emitters a texture.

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

## Effects in scripts

A script plays its entity's effect through `GetEntity().GetParticleSystem()`: `Play()`, `Stop()` (or `Stop(true)` to
clear the particles at once), `Restart()`, `Emit(count)` and `SetParameter(name, value)`. `Effects::PlayAt(effect,
position)` plays an effect where no entity is (an explosion), and `Effects::Stop` stops it. A script can also add the
component by name: `AddComponent("ParticleSystem")`, then set its `Effect` property. Turn off **Play On Start** on the
component for an effect a script starts.
