# Graphics quality

Graphics quality is how much the renderer spends on drawing what a scene asks for: how fine the sun's and the lamps'
shadows are, how many lights cast them, how far meshes keep their detail, how finely ambient occlusion and reflections are
traced. It never changes the settings a scene stores (its lights, its Post Process and its sky stay as they are): a
preset only decides how finely they are drawn, and leaves out what costs too much (Low draws no screen-space
reflections). No setting renders below the screen's resolution: the picture is always drawn at the size it is shown.

## The presets

Choose one in **Project Settings > Graphics Quality**. The page shows the presets side by side, a row per setting, with
what each one costs:

| Setting | Low | Medium | High (default) | Ultra |
| --- | --- | --- | --- | --- |
| Sun shadow resolution (each cascade) | 1024 | 2048 | Auto fine: 4096 below 1440 rows, 8192 from 1440 | 8192 |
| Sun shadow cascades | 3 | 4 | 5 | 5 |
| Point and spot shadow atlas | 2048 | 4096 | 4096 | 8192 |
| Largest point and spot shadow tile | 512 | 1024 | 1024 | 2048 |
| Point and spot lights with shadows | 4 | 16 | 64 | 256 |
| Point and spot shadow updates per frame (views) | 12 | 12 | 24 | 48 |
| Level of detail error (pixels) | 2 | 1 | 1 | 0.5 |
| Smallest drawn size (pixels) | 1 | 0.5 | 0.5 | 0.25 |
| Point and spot shadow softness | Fixed | Fixed | LightSize | LightSize |
| Shadow filter taps (the sun's and soft point and spot lights' wide soft edges; rect lights take twice as many) | 8 | 16 | 24 | 32 |
| Contact shadow steps | Off | Off | Off | Off |
| Ambient occlusion samples (slices x steps each side) | 1 x 4 | 2 x 6 | 3 x 8 | 4 x 12 |
| Sky reflection resolution (per face) | 256 | 256 | 512 | 512 |
| Reflections (scenes whose Post Process asks for them) | Off | Half resolution, TAA only | Every pixel | Every pixel, longer rays |
| Motion blur samples (scenes with motion blur) | Off | 8 | 12 | 16 |
| Reflection probe resolution (per face) | 128 | 128 | 256 | 256 |
| Planar reflections (scenes with mirrors; how many at once, and their size) | 1, half size | 1, half size | 2, half size | 2, full size |
| Global illumination (experimental; scenes that use it) | Off | Off | High | High |
| Effects density (the share of particles effects make) | 0.5 | 1 | 1 | 1 |
| Memory of one view, 1920 x 1080 (see below) | 136 MiB | 396 MiB | 1.09 GiB | 2.53 GiB |
| Memory of one view, 3840 x 2160 | 263 MiB | 732 MiB | 2.48 GiB | 3.3 GiB |

- **Medium** keeps Strata 0.6.0's shadow map sizes and sample counts. **High**, the default, adds smoother wide sun
  penumbrae at every size, and sharper sun shadows at every size: twice Medium's shadow map size each way below 1440
  rows and four times from 1440 rows on, with a fifth cascade for what lies within about 1.5 m of the camera.
  **Ultra** is for large GPUs; **Low** for older and integrated ones.
- **Point and spot shadow softness**: at LightSize (High, Ultra) the shadows of point and spot lights with a Source
  Radius soften by the bulb's or flame's size, sharp where they touch what casts them and softer the farther they fall,
  as the sun's do; Fixed blurs every edge alike by the light's Shadow Filter Radius. LightSize costs GPU time wherever
  such a lamp's light reaches (a shade or cage near the bulb spreads its penumbrae over the whole room): two caged pendant
  lamps lighting the whole view add about 0.45 ms at 1920 x 1080 and 1.7 ms at 3840 x 2160 on a current high-end GPU.
- **Shadow filter taps** smooth the sun's and soft point and spot lights' soft shadow edges where they are wider than a
  shadow texel (rect lights' soft shadows take twice as many), and
  **contact shadows** ground small objects the shadow maps are too coarse for (Custom only: no preset turns them on,
  because they can shimmer in motion; each sun's Contact Shadow Length sets how far they reach:
  [Lighting.md](Lighting.md#shadows)). Neither takes memory of its own; both cost GPU time in the
  `GPU.ScreenShadows` stage.
- **Level of detail error** and **Smallest drawn size** decide how much geometry a frame draws. Two debug views of the
  Scene view's debug view chip show it: **Wireframe** draws the edges of every triangle drawn over the image, so you see
  which level of detail each mesh is drawn at; **Culled** draws a box over everything around each mesh in view the frame
  left out, yellow where it is smaller on screen than the smallest drawn size (each box's diagonal grown to 6 pixels so
  it shows), red where it is hidden behind what is drawn (occlusion culling, on GPUs that cull on the GPU), with the counts
  in its legend. While the camera moves, the Occluded count may be a little ahead of the red boxes: it counts what the
  frame found hidden, and what was in view a frame before is drawn once more and gets its box in the next frame.
- **Ambient occlusion samples** set how finely the ambient occlusion that darkens creases and contacts is traced, in
  scenes whose Post Process turns it on: more samples give smoother, truer occlusion for GPU time in the `GPU.AO` stage
  (Medium's 2 x 6 is Strata 0.6.0's). Medium to Ultra also keep a few smaller copies of the depth, which make them
  cheaper at 4K, for 42 MiB more memory there (10 MiB at 1080p, where Medium needs none).
- **Sky reflection resolution** is the size of the sky's reflection map: 512 keeps mirror-like reflections of the sky
  sharp at 4K, for 12 MiB more memory (4 MiB at 256, 16 MiB at 512; the physical atmosphere keeps two maps while the sun
  moves). It is filtered only when the sky changes.
- **Reflection probe resolution** is the size of the reflection probes' pictures: 256 keeps polished metal's reflections
  of nearby things sharp, for 51 MiB more memory in views that show a probe (17 MiB at 128, 68 MiB at 256, for up to 16
  probes) and a little more GPU time when a probe's picture is prepared (in the `GPU.Reflections` stage). After a change
  the old pictures stay on screen until the probes in view have their new ones, two per frame, so nothing flashes to the sky
  (both sizes are in memory for those frames).
- **Planar reflections** are how many **Planar Reflection** components show at once: flat mirrors, still water with an opaque material,
  polished and wet floors ([Lighting.md](Lighting.md#planar-reflections)). A view draws one at once at Low and Medium and two at High and Ultra, the highest **Priority** first,
  then the largest on screen; the others show the reflections those surfaces have without one. Each draws the scene once more, at half the
  view's size each way or, at Ultra, at its full size. At High and 3840 x 2160 the first costs about 1.1 ms on a current high-end GPU and
  about 300 MiB of memory, two about 1.5 to 2 ms; at Ultra two cost about 2.1 to 2.6 ms. A small mirror costs nearly as much as a large floor. A
  scene without the component pays nothing. No preset turns them off, because a mirror is part of the scene: **Off** is a choice of
  Custom's, and so are **Three** and **Four** at half the size, for a scene with more mirrors in one view: every further one costs about
  0.5 ms and 200 MiB there (three 2.1 ms, four 2.5), and as much of the processor's time. In the editor mirrors show in the active view only: click the view to see them there.
- **Reflections** apply only to scenes whose Post Process turns them on (its **Reflections**): on the screen's own picture, or
  with rays (below). Of the screen-space ones, Medium traces one pixel
  of every four and needs TAA; High and Ultra trace every pixel at full resolution with any anti-aliasing (Ultra's rays take more
  steps), for GPU time in the `GPU.Reflections` stage and memory: 31 MiB at 1920 x 1080 and 127 MiB at 3840 x 2160 at
  Medium, 58 MiB and 232 MiB at High and Ultra. Low turns them off. With them, a scene's look changes with the preset:
  the reflections it asks for show at full resolution from High on, and not at all at Low.
- **Traced reflections** (the **Reflections** row's **Traced** and **TracedHigh**, set by hand or with the button below: no
  preset's) send rays through the scene instead of across the screen: wet ground, polished floors and metal then also show
  what is behind the camera, above the view or hidden behind something else, and nothing ends at the screen's edge. Lamps and
  bright windows leave soft pools of light on rough flat floors. Traced reflects surfaces up to roughness 0.5, TracedHigh
  every surface. They need a graphics card with ray tracing; on others the same choice draws as Every pixel (TracedHigh: with
  longer rays).
  - **What they cost**, on a current high-end card: Traced takes 0.5 to 3.1 ms at 3840 x 2160, up to 2.7 in a room
    with global illumination; over wet ground it takes 2.2 there, 1.4 at 2560 x 1440 and 0.8 at 1920 x 1080. Every pixel takes
    0.2 to 1.7 at 3840 x 2160 and up to 0.4 at 1920 x 1080, the least where little on screen reflects. Keeping the scene
    ready for rays takes 0.1 to 0.35 ms more. TracedHigh takes 2.4 to 2.7 ms outdoors, 3.6 in a room and 5.6 in a room with
    global illumination. Memory is 84 MiB at 1920 x 1080 and 335 MiB
    at 3840 x 2160, about 100 MiB more than Every pixel's there, and the scene's ray tracing structures on top.
  - **What they do not show:** particles, decals (a stain that a decal paints on a wall is missing from the puddle below it:
    [Lighting.md](Lighting.md#screen-space-reflections) says what to do), what lies behind glass, and
    reflections in reflections (a mirror in a mirror shows the reflection probes and the sky). On
    ground that is not flat (terrain, a sagging road) and on round things lamps hardly show, so that they leave no dots; a
    thin post before a lamp leaves no dark line in its light, and on rather smooth floors (roughness 0.15) a pool of light
    ends where a wide post hides the lamp. A lamp beside the view leaves little or no light on the ground before
    you. Small flat things, such as the boards of a crate across the room, show a window's
    light dimmer than it should be. Both are so that nothing flickers.
  - **A room looks darker than before?** Rays show the walls as dark as the engine lights them; without rays a floor shows the
    room's reflection probe instead, which is often brighter. Set Reflections to Every pixel (Spatial) and back to compare,
    and press **F9** in the Scene view for the path-traced picture, which shows how the light should lie. A lamp in the dark
    part helps.
- **Global illumination** (experimental) applies only to scenes whose Post Process turns it on (it is off by default, and
  in the template and the samples). The Low and Medium presets draw none; set to Low, it traces a coarser, shorter field for
  about 39 MiB of GPU memory per view, High a finer one for about 233 MiB and about 5.2-5.3 ms of GPU time at 3840 x 2160
  (the `GPU.RadianceCascades` stage; both levels keep a finer map of thin walls, which keeps light from passing through
  them, for 47 MiB and about 1.1 ms of that at High). Ultra (set by hand: no preset's) adds probes twice as fine within about 5 m of the
  camera, from 3 m below it to 1.6 m above it (where the finest voxels reach): most floors and walls there show slightly
  fewer blotches and follow the light more closely, though contact shadows deepen and some corners show seams of their own
  (which is why no preset uses it), for about 67 MiB and 2.9 ms more (8.1 ms in that stage against High's 5.2, and 2.3
  ms in `GPU.Opaque` against 1.3, in the sun room at 3840 x 2160); as the camera walks up to a wall, or a ceiling
  comes within reach, its light moves over to the finer probes' within about 0.8 m. The costs were measured on one Windows
  machine with an NVIDIA GPU only: on integrated and Apple GPUs choose Off. Rooms look much darker at Low than at High.
  **LowTraced**, **HighTraced** and **UltraTraced** (set by hand: no preset's) are the same three with their rays traced
  against the scene itself, on graphics cards with ray tracing; on others they draw as Low, High and Ultra. Rooms come out
  brighter and closer to the truth, lamps and characters light what is around them, and the stage takes 2.5 to 4 ms instead of 5
  at High at 3840 x 2160 (the most in the first minutes after the game starts, or the setting is chosen), and up to 0.3 ms more
  for the scene's ray tracing structures. It takes about 46 MiB more per view, which the memory rows count on every card, and the
  structures, which they do not count. In the first moments after a cut, and while the sun is dragged or turns quickly, the stage
  takes about half as much again, which keeps the light steady. The ground deep under a low car looks too bright from close by,
  light changes a little less smoothly right beside things that move, and smooth walls near openings may show soft bands of light
  and shade, and a corner a dark patch with a straight edge.
- **Effects density** is the share of particles fire, smoke, sparks and dust make over time: Low makes half of them,
  which halves the particle work where effects fill the screen (the `GPU.EffectsSimulate`, `GPU.Effects` and
  `GPU.EffectsDraw` stages), and thin smoke and fire look sparser. Bursts, such as an explosion's, keep their counts. It
  takes no memory of its own. A scene's effects simulate once for all its views, so where two views show one scene (the
  editor's Scene and Game views) the higher density of the two applies.
- **Motion blur samples** apply only to scenes whose Post Process turns motion blur on (it is off by default, and in the
  template and the samples): more samples show less streak noise where things move fast, for GPU time in the
  `GPU.MotionBlur` stage. Its targets take 12 bytes a pixel (24 MiB at 1920 x 1080, 97 MiB at 3840 x 2160), which the
  memory rows count; Low turns motion blur off. [Camera.md](Camera.md) says what motion blur does.
- **Players' choices**, below the table, are the same under every preset: comfort and taste rather than cost.
  **Anti-aliasing** chooses the method whatever the scene uses (Scene: the Post Process's; or Off, FXAA, TAA or
  Morphological: [AntiAliasing.md](AntiAliasing.md)). **Motion blur**, **Depth of field** (as the camera's lens says),
  **Film grain** and **Chromatic aberration** are Scene or Off: players may turn off what the scene uses, never turn on
  what it does not.
- **Custom** sets each value yourself: the table's Custom column is editable. Choosing a preset keeps your Custom values
  for later, and the column keeps showing them. Editing it while a preset is chosen switches to Custom, starting from
  the values the column shows: your earlier Custom values, or that preset's when you have none (its tooltip says which).
- The memory is that of one view, the shadow maps and atlas (with the rect lights' depth ranges over it and their back faces, a second atlas of its size, both made with the first rect light that casts a shadow), the sky's reflection map, the reflections'
  and motion blur's targets, the planar reflections' views (as many as the preset draws), the
  ambient occlusion's copies of the depth and global illumination's field: each renderer holds its own (the editor's Scene and Game views and its captures, the
  exported game one); shadow maps exist only while a light casts shadows, the sky's map only with a sky, the reflections'
  and motion blur's targets, the ambient occlusion's copies and global illumination only while a scene uses them, the planar reflections' views only
  while a scene has a Planar Reflection: without one a view takes 70, 122, 253 and 363 MiB less at 1920 x 1080, from Low to Ultra.
- The page also shows how long the Scene view's shadows and meshes take on the GPU now, so you can see a change's cost.

## What a player starts with

Players should not have to find the options menu before your game runs well. While the project's preset is **High**, the
default, an exported game looks at the player's computer each time it starts and draws with what suits it:

| The player's graphics card | Preset | Global illumination, in scenes that use it |
| --- | --- | --- |
| Part of the processor (integrated), or less than 5.5 GiB of its own memory | Low | Off |
| 5.5 to 9.5 GiB (sold with 6 and 8 GB) | High on displays up to 1440 rows, Medium above | Off |
| 9.5 to 15 GiB (sold with 10 and 12 GB) | High | Off |
| 15 GiB or more (sold with 16 GB and more) | High | High |

- **Most players see your game without global illumination.** If a scene uses it, give every closed room a baked Room Probe
  ([Lighting.md](Lighting.md#interiors)): with one, a room without global illumination keeps its mood and only looks flatter; without
  one, its walls take the open sky's light and look unlit, or it goes black. Then look at your game without it, as the next
  item says.
- **See what other players get** on your own computer: `<Game> --quality low` and `--quality medium` show those starts. For
  High without global illumination choose Custom with High's values, set **Global illumination** to Off and play (undo it
  afterwards: that choice would be every player's). In the Scene view alone, the quality chip's Medium draws none either.
- **It is an estimate**, meant for 60 frames per second in games about as large as the samples. The engine was measured on
  one graphics card, an NVIDIA RTX 5090; the other rows come from how much slower the common cards are said to be. Play
  your game on the computers you sell it for, and choose a preset yourself where the table is wrong for it.
  - Memory says little about speed: a slower card sold with 16 GB starts with global illumination too, and will not hold 60
    frames per second in scenes that use it. Offer the choice in your options menu.
  - Apple's computers count as integrated and start with Low, although their faster ones could do more.
- **It never chooses Ultra, and never changes a player's choice**: a preset they chose in the game's options stays theirs, also
  with a new graphics card.
- **It never changes yours**: Low, Medium, Ultra or Custom, once set for the project, is what every player starts with. High
  is the default and counts as no choice. When every player should start with High, choose Custom, which starts with High's
  values, or with your earlier Custom values if you set any: look at its column (later versions' changes to High then no
  longer reach your project).
- **It is not saved.** The same computer gets the same answer at every start; a new graphics card or a larger display may
  get another. The game's log names it: `Recommended graphics quality: Medium, without global illumination (for a graphics
  card with 8.0 GiB and a display of 2160 rows)`.
- **"High, recommended" and "High" can differ**: below 15 GiB the recommended High leaves global illumination out, and a player
  who then chooses High gets all of it, at its cost. The First Person kit's menu says "High without global illumination"
  where that is so.
- **Scripts** see it as the option's source, `GraphicsOptionSource::Recommended`; the First Person kit's settings menu shows
  it as **Recommended**, above Low to Ultra (**Default** in the editor, which never recommends). `Graphics::Reset("Preset")`
  returns to it, and the Third-Person Adventure's menu has **Recommended** for that too.
- The editor's views, play mode and pictures, `--quality`, and runs that end by themselves (`--frames`, `--seconds`) never
  use it: they draw the project's quality on every computer.

### The four settings that matter most

When your game runs too slowly, or looks worse than it could, start with these four. The times are GPU time per frame of
the First Person kit and the Showcase (the High Desert Outpost) on an RTX 5090, once the game has run for some seconds (the driver improves its shaders meanwhile); expect about four to seven times as much on the cards most people
have.

What the rows that differ between the presets take there at 3840 x 2160, in milliseconds, from the cheapest view to the dearest, standing
still, walking and turning. A whole frame also draws the scene itself, which costs about the same at every preset:

| Setting (and its GPU stage) | Low | Medium | High | Ultra |
| --- | --- | --- | --- | --- |
| The whole frame, without global illumination | 1.5 to 2.6 | 2.1 to 3.8 | 2.3 to 6.3 | 2.6 to 7.3 |
| Ambient occlusion samples (`GPU.AO`) | 0.2 to 0.5 | 0.3 to 0.6 | 0.4 to 0.9 | 0.6 to 1.4 |
| Reflections, in scenes that use them (`GPU.Reflections`) | none | 0.2 to 0.5 | 0.2 to 1.7 | 0.3 to 2.1 |
| Sun shadow resolution and cascades, while the camera moves (`GPU.Shadows`) | 0.04 to 0.4 | 0.06 to 0.5 | 0.7 to 1.2 | 0.5 to 1.2 |
| Shadow filter taps (`GPU.ScreenShadows`) | 0.1 to 0.3 | 0.1 to 0.3 | 0.2 to 0.8 | 0.2 to 0.8 |

The graph on the statistics panel usually shows a little more: other programs and the desktop take the graphics card too, for about a
tenth of the time.

1. **Global illumination**, in scenes that use it: about 5.5 ms at any size and 1.5 ms more at 3840 x 2160 at High, more
   than everything else together. Low takes about 1.3 ms, but leaves rooms much too dark. On a card with ray tracing
   HighTraced takes 1.3 to 1.5 ms less than High.
2. **Reflections**, in scenes that use them: 0.2 to 1.7 ms at High at 3840 x 2160 in the Showcase, the most over wet ground;
   traced ones 0.5 to 3.1, on a card with ray tracing. TracedHigh, which only you choose, costs up to 5.6 in a room with global
   illumination and shows little more.
3. **Ambient occlusion samples**: up to 0.6 ms at Medium, 0.9 at High and 1.4 at Ultra at 3840 x 2160, less on smaller displays.
4. **Sun shadow resolution** (with the number of cascades): 0.7 to 1.2 ms at High at 3840 x 2160 while the camera moves, next to
   nothing while it and the sun stand still, and the largest use of memory: 320 MiB below 1440 rows and 1.25 GiB from there.

## Ray tracing

When your graphics card can trace rays, the **Graphics Quality** page says so, with a button: **Use Ray Tracing** sets
**Reflections** to Traced, and **Global illumination**, where it is on, to the traced form of its level. They become Custom
values, one undo step; every other row keeps what it had. If the Custom column still holds values you chose earlier, it asks
before replacing them. **Stop Using Ray Tracing** goes back: to the preset you came from when nothing else was changed, or
else to the same rows without rays (its tooltip says which; a longer-rayed Every pixel, SpatialHigh, that you had chosen by hand
comes back with Undo only).

**Nothing changes?** A scene decides itself whether it has reflections and global illumination: turn on **Reflections** in its
**Post Process**. While the open scene asks for none, the page says so and offers **Turn On in This Scene**. Then look at something
smooth: surfaces rougher than about 0.6 show no traced reflections. If the page says that your card cannot trace rays, or that
they are switched off, the picture is the one without.

The choice is for every player of the game: all start with these Custom values, also those with a slow card, and no longer with
what suits theirs ([What a player starts with](#what-a-player-starts-with)). Players without ray tracing draw the same values with
the reflections High has (Every pixel), and with global illumination without rays: turned on from Low or Medium, that costs them more than
Low or Medium did. The page shows it on such a card, and `--no-ray-tracing` shows it on yours. In a game for many kinds
of computers, offer Traced in the game's own options instead and leave the project at High.

An exported game starts ray tracing only when something asks for it, since it takes about 76 MB of memory even unused: your
project, or the player's saved options. When your game's menu offers a traced choice and the project does not use one, it
takes effect the next time the player starts the game: say so beside it.

## Where quality is chosen

- **The project** (the page above, or `project.setSettings {"section": "Renderer.Quality", "value": {"Preset": "Low"}}`):
  what the exported game, the Game view and pictures of the scene's camera draw with. Each change is an undo step.
- **The Scene view** has a quality chip in its toolbar: **Project** follows the page, or choose a preset for this view
  alone, for your computer (`viewport.setSettings {"quality": "ultra"}` does the same). The Game view always draws as the
  game will, and so does the Scene view while it looks through the scene's camera (**Game camera**): its chip then names
  the game's preset, a player's choice while you play.
- **Pictures** (`viewport.capture`) draw at the quality of the view they show unless they ask for one
  (`{"quality": "ultra"}`). A picture waits a bounded number of frames for what it shows to load and settle; its result's
  `complete` says whether it got there, and `incomplete` names what it still lacked. A picture can also switch techniques
  off or on for itself alone, to show what they do (`{"renderer": {"SpecularAntiAliasing": false}}`, and the energy
  compensation, dithering, FXAA's sub-pixel amount, one bounce of global illumination...); the views and the game never
  draw with them. With automatic exposure each picture is exposed for its own light, so a switch that changes how much
  light there is (energy compensation, the bounces) brightens or darkens the whole picture too: compare such pairs with a
  fixed exposure (the Post Process's Auto Exposure off). The result's `renderStats.exposure` says what automatic
  exposure metered (null with a fixed exposure).
- **One run of a game**: `<Game> --quality low` (or `medium`, `high`, `ultra`) plays at that preset without saving
  anything.

## Players' options

Players change quality in your game's options menu. A row of toggles is a few lines of script
(`StrataScript/Graphics.h`):

```cpp
void OnUIValueChanged(Entity widget, float value) override
{
	if (widget == UltraToggle && value != 0.0f)
	{
		Graphics::SetPreset(QualityPreset::Ultra); // Applies from the next frame
		Graphics::Save();                          // Kept for the next run
	}
}
```

`Graphics::GetPreset()` shows what is in effect, `Graphics::Options()` lists every setting with its title, description
and choices, `Graphics::Set("ShadowCascades", 3)` changes one (the preset becomes Custom, starting from what was in
effect), and `Graphics::Reset()` goes back to the project's quality, or to the one
[recommended for the player's computer](#what-a-player-starts-with). The choices last for the session until
`Graphics::Save()` writes them to `GraphicsOptions.json` beside the game's save files (in the editor: the project's
`.strata/Saves` folder); the game reads them when it starts. A player's preset replaces the project's: while a saved
choice exists, changing the project's preset does not show when you play in the editor. The Graphics Quality page says so
and offers **Reset Player Options** (`graphics.resetPlayerOptions`), which deletes the file. The Third-Person Adventure's
settings menu has a Graphics row made this way, and the First Person kit's one with Recommended first.

## Why there is no render scale

Strata draws every image at the resolution it is shown and never upscales it from a smaller one, temporally or
otherwise: an upscaled image is softer and smears in motion, which no quality setting should trade for speed. To spend
less, lower the presets' costs (shadows, lights, detail); to spend more, raise them.
