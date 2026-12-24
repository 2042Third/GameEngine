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
| Screen-space reflections (scenes that use them) | Off | Half resolution, TAA only | Every pixel | Every pixel, longer rays |
| Motion blur samples (scenes with motion blur) | Off | 8 | 12 | 16 |
| Reflection probe resolution (per face) | 128 | 128 | 256 | 256 |
| Global illumination (experimental; scenes that use it) | Off | Off | High | High |
| Effects density (the share of particles effects make) | 0.5 | 1 | 1 | 1 |
| Memory of one view, 1920 x 1080 (see below) | 66 MiB | 262 MiB | 863 MiB | 2.17 GiB |
| Memory of one view, 3840 x 2160 | 66 MiB | 394 MiB | 2.05 GiB | 2.44 GiB |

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
  (Medium's 2 x 6 is Strata 0.6.0's). High and Ultra also keep a few smaller copies of the depth, which make them
  a quarter to a half cheaper at 4K, for 42 MiB more memory there (11 MiB at 1080p).
- **Sky reflection resolution** is the size of the sky's reflection map: 512 keeps mirror-like reflections of the sky
  sharp at 4K, for 12 MiB more memory (4 MiB at 256, 16 MiB at 512; the physical atmosphere keeps two maps while the sun
  moves). It is filtered only when the sky changes.
- **Reflection probe resolution** is the size of the reflection probes' pictures: 256 keeps polished metal's reflections
  of nearby things sharp, for 51 MiB more memory in views that show a probe (17 MiB at 128, 68 MiB at 256, for up to 16
  probes) and a little more GPU time when a probe's picture is prepared (in the `GPU.Reflections` stage). After a change
  the old pictures stay on screen until the probes in view have their new ones, two per frame, so nothing flashes to the sky
  (both sizes are in memory for those frames).
- **Screen-space reflections** apply only to scenes whose Post Process turns them on. Medium keeps 0.6.0's half-resolution
  trace, which needs TAA; High and Ultra trace every pixel at full resolution with any anti-aliasing (Ultra's rays take more
  steps), for GPU time in the `GPU.Reflections` stage and memory: 20 MiB at 1920 x 1080 and 79 MiB at 3840 x 2160 at
  Medium, 58 MiB and 232 MiB at High and Ultra. Low turns them off. With them, a scene's look changes with the preset:
  the reflections it asks for show at full resolution from High on, and not at all at Low.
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
  machine with an NVIDIA GPU only: on integrated and Apple GPUs choose Low until measured there.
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
- The memory is that of one view, the shadow maps and atlas (with the rect lights' depth ranges over it and their back faces, a second atlas of its size, both made with the first rect light that casts a shadow), the sky's reflection map, the screen-space reflections'
  and motion blur's targets, the ambient occlusion's copies of the depth and global illumination's field: each renderer holds its own (the editor's Scene and Game views and its captures, the
  exported game one); shadow maps exist only while a light casts shadows, the sky's map only with a sky, the reflections'
  and motion blur's targets, the ambient occlusion's copies and global illumination only while a scene uses them.
- The page also shows how long the Scene view's shadows and meshes take on the GPU now, so you can see a change's cost.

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
effect), and `Graphics::Reset()` goes back to the project's quality. The choices last for the session until
`Graphics::Save()` writes them to `GraphicsOptions.json` beside the game's save files (in the editor: the project's
`.strata/Saves` folder); the game reads them when it starts. A player's preset replaces the project's: while a saved
choice exists, changing the project's preset does not show when you play in the editor. The Graphics Quality page says so
and offers **Reset Player Options** (`graphics.resetPlayerOptions`), which deletes the file. The Third-Person Adventure's
settings menu has a Graphics row made this way.

## Why there is no render scale

Strata draws every image at the resolution it is shown and never upscales it from a smaller one, temporally or
otherwise: an upscaled image is softer and smears in motion, which no quality setting should trade for speed. To spend
less, lower the presets' costs (shadows, lights, detail); to spend more, raise them.
