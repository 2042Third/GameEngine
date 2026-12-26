# Effect presets

The particle effects the editor offers under **Shift+A > Effects** and the Content Browser's **New > Particle Effect**
(`vfx.addPreset`, `vfx.create`): `Fire`, `Campfire`, `Smoke`, `Sparks` and `Dust`, each a particle effect document
(`.stparticles`), and the flipbooks they draw in `Flipbooks/`. The editor reads them from the `Presets` folder beside it
(the repository's `Presets/`, copied there by the build and installed with Strata). The sixth preset, `Empty`, is made in
code.

When a preset is placed in a project, the editor copies the flipbooks the project does not have yet into
`Effects/Flipbooks` with their `.meta` files, so they keep their handles (the ones the documents reference) and their
import settings (the 8 x 8 frame grid, Clamp, Data or NormalMap), and imports them; then it writes the effect into
`Effects/`. The copy is one undo step with the placement.

- `Flipbooks/Flame_mask.png`, `Smoke_mask.png` and `Smoke_nor_gl.png` are written by `Tools/GenerateVFXTextures.py`
  (`textures --set presets --output Presets/VFX/Flipbooks`) and checked against it by the `StrataTools.VFXPresetTextures`
  test. They are Strata's own and keep the handles of the Showcase sample's copies, so that a project holding both shares
  them. They duplicate the Showcase's `Assets/Generated/VFX` files on purpose (about 1.6 MB in a package): samples stay
  self-contained, and the editor copies presets from here alone.
- Fire and Campfire draw the flame and smoke flipbooks, Smoke and Dust the smoke puff (Dust without its normals: flatter, softer
  relief), and Sparks none (its few puffs of smoke are the soft untextured shape). The two fires' light is their Flames
  emitter's Light module, part of the document (no light entity is placed with it).
- The documents are stored as the editor writes them (`Editor.VFX` checks it). To change a preset, change its copy in a
  project in the Asset tab (or with `vfx.set`), then copy the project's `.stparticles` here; its texture handles must stay
  those of `Flipbooks/`. The values and why they were chosen are in the Manual's Effects page.
