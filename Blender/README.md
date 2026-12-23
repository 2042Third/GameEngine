# Strata's scripts for Blender

Strata runs these scripts inside the person's Blender (4.5 LTS or newer): they turn a rigged model into a `.blend` to
animate in, show its clips in Blender's window, and hand saved clips back to Strata.

| File | What it does |
| --- | --- |
| `strata_prepare.py` | Makes the `.blend` from a model: its clips as actions, leg controls where they hold the motion, the model's frame rate. No window. |
| `strata_export.py` | Writes each clip that changed in a saved `.blend` as a `.glb` without meshes, and says what cannot be a clip. No window; the `.blend` is never saved. |
| `strata_session.py` | Runs in the person's own window: shows a clip, makes new ones, adds the **Strata** tab to the 3D view's sidebar (N), and tells Strata what was saved. |
| `strata_blender.py` | What the three share inside Blender. |
| `strata_gltf.py`, `strata_rules.py` | What they decide without Blender (reading a model, rates, legs, names, differences); only the standard library. |

Each script reads a job, a JSON file named after `--`, and answers with one line, `STRATA-RESULT ` and JSON. The text at the
top of each script describes its job, its answer and its files. Strata's side is `StrataEditor/src/Editor/Blender/`.

`Tools/CheckBlender.py` in Strata's repository runs them in real Blenders and measures what comes back.

## License

Copyright (c) 2026 the Strata contributors.

The scripts in this folder use Blender's Python interface (`bpy`), so they are under the license Blender asks of such
scripts: you may redistribute and change them under the terms of the GNU General Public License as published by the Free
Software Foundation, either version 3 of the License, or (at your option) any later version (SPDX `GPL-3.0-or-later`). They
come without any warranty. `LICENSE` in this folder is the license's text.

It covers this folder and `Tools/CheckBlender.py`, not the rest of Strata: Strata starts Blender as a program of its own and
exchanges files with it. Neither the animations and models you make with these scripts nor the games you export are covered
by it, and games contain none of these scripts.
