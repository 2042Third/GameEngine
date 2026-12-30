# The Strata Manual

Guides for making games in the editor. If this is your first hour with Strata, start below; if you met a word you do not
know, look in [Words the editor uses](#words-the-editor-uses); for everything else there is
[a guide for each part of the editor](#all-guides). **Help > Manual** (**F1**) in the editor opens this page.

## Your first hour

1. **Pick your keys.** The launcher asks once which keys your hands know: **Blender**, or **Unity, Godot** (Strata's own).
   You can change it later under **File > Preferences... > Keymap**, and **Help > Keyboard Shortcuts** lists every key. If
   you remember only one, take **F3**: it finds any action by its name. See [Keymap](Keymap.md).
2. **Play something finished.** In the launcher choose **Open Sample > First Person Kit**, name your copy and press
   **Play** at the top. The first Play builds the game's scripts, which takes a compiler (the editor says which one if it
   finds none) and about half a minute. The game starts in its main menu: click its **Play** button to enter the level.
   Walk with W, A, S and D, look with the mouse, use things with E. **Shift+F1** gives the mouse back to the editor; the
   Play button at the top, now Stop, ends the game. See [Playing and testing](GameView.md).
3. **Start your own.** **File > New Project...**, template **Basic 3D**: a sun, a sky, a ground and a camera. More levels
   begin the same way: **File > New Scene** (**New Empty Scene**: without any of it), and the first **Ctrl+S**, or **Save
   Scene As...**, asks for the level's name and folder. The button beside the folder saves into a new one inside it, which is
   made only as the scene is saved; a name the folder has already is refused, so nothing is overwritten.
4. **Look around.** With Strata's keys, hold the right mouse button to look and fly with W, A, S and D, and hold Alt with
   the left one to orbit. With Blender's, the middle button orbits, with Shift it pans, and the wheel zooms. **F** frames
   what is selected. See [The Scene view](SceneView.md).
5. **Put something in it.** With the mouse over the ground press **Shift+A** and type what you want: "cu" leaves Cube,
   Enter places it where the mouse was. Move it with the arrows of the Move tool (W; G with Blender's keys) and press
   **T** to pull one side at a time, for walls and floors. See [Shaping](Shaping.md). Your own models come in by dropping
   the file on the window: [Importing models](Importing.md).
6. **Let it fall.** Lift the cube, press **Add Component > Physics > Rigid Body** in the Inspector, then **Play**. Stop
   puts everything back as it was before Play. See [Physics](Physics.md).
7. **Give it a surface.** **New > Material** in the Content Browser, drop your textures into its slots and drop the
   material on the cube. See [Materials](Materials.md).
8. **Light it.** Turn the Sun until the light suits you; a room with walls needs a **Room Probe** (Shift+A) to be as dark
   as a room is. See [Lighting](Lighting.md), [The camera's image](Camera.md) and [Effects](Effects.md) for fire and smoke.
9. **Make it do something.** **Scripts > New Script...** writes a C++ class for you, **Ctrl+B** builds it, and **Add
   Component > Script** puts it on an entity. See [Writing scripts](Scripting.md).
10. **Give it to somebody.** Save (**Ctrl+S**), then **File > Export Game...** makes a folder that runs on its own. See
    [Exporting a game](Exporting.md).

**Ctrl+Z** takes back anything you do to a scene or an asset's values, and a deleted asset goes to the project's trash, so try things.

## All guides

### Working in the editor

- [Keymap](Keymap.md): Strata's and Blender's keys, F3, and every action's keys.
- [The Scene view](SceneView.md): moving around, axis views, several views at once, selecting and hiding.
- [Playing and testing](GameView.md): the Game view, its resolutions, pausing and stepping.
- [Project settings and preferences](Settings.md): the start scene, the game's name and icon, and your own settings.

### Building levels

- [Shaping](Shaping.md): sizing blocks from one side, snapping, the 3D cursor, measuring.
- [Importing models](Importing.md): files from Blender, their size, and changing them again.
- [Prefabs](Prefabs.md): things you place often, and values an instance keeps for itself.
- [Materials](Materials.md): textures, projections that keep a texture's size, and decals.
- [Worlds](Worlds.md): levels too large to keep loaded.

### Light and image

- [Lighting](Lighting.md): lights, the sky, haze, shadows, rooms and reflections.
- [The camera's image](Camera.md): exposure, tone, color, bloom, motion blur and depth of field.
- [Anti-aliasing](AntiAliasing.md): FXAA, Morphological and TAA.
- [Graphics quality](Graphics.md): the presets, what each costs, and the players' options.
- [Effects](Effects.md): fire, smoke, sparks and dust.

### Characters and rules

- [Physics](Physics.md): bodies, colliders, triggers, character controllers and joints.
- [Animation graphs](Animation.md): idle, walk, run and actions, blended and in step.
- [Animate in Blender](AnimateInBlender.md): new and changed clips from your own Blender, in the game after every save.
- [Navigation](Navigation.md): characters that find their way.
- [Writing scripts](Scripting.md): C++ scripts, hot reload, errors and crashes.
- [Sound](Audio.md): clips, 3D sound and music.

### A finished game

- [Game UI](GameUI.md): menus and HUDs.
- [Saving and settings](Saving.md): progress, save files and the players' settings.
- [Exporting a game](Exporting.md): the game's folder, its options and its log.

## Words the editor uses

A short glossary.

| Word | What it means |
| --- | --- |
| **Agent radius, max climb** | How wide a character is, and how high a step it can take, for the surface characters find their way on. Walls are kept a radius away ([Navigation](Navigation.md#bake-the-walkable-surface)). |
| **Asset** | A file of the project the game can use: a texture, a material, a scene, a sound. |
| **Bake** | Work the editor does once and stores, so that the game need not: a probe's light, a navigation surface. Bake again after changing what it was made from. |
| **Blend 1D, Blend 2D** | Nodes that mix clips by one number (speed: idle, walk, run) or two (sideways and forward: strafes) ([Blends](Animation.md#blends)). |
| **Bone mask** | Which part of a body an animation layer moves, a weight for each bone ([Layers and masks](Animation.md#layers-and-masks)). |
| **Clip, clip setup** | An animation as it was imported, and the file that adds its events and foot phases ([Clips and their events](Animation.md#clips-and-their-events)). |
| **Collider** | The shape physics sees; the mesh is what the camera sees ([Bodies and colliders](Physics.md#bodies-and-colliders)). |
| **Component** | One ability of an entity: a light, a collider, a script. The Inspector shows them as sections. |
| **Damping ratio** | How a joint's spring comes to rest: at 0 it swings on, at 1 it stops without swinging past ([Joints](Physics.md#joints)). |
| **Decal** | A material laid over other surfaces from a box: a stain, a sign, a crack ([Decals](Materials.md#decals)). |
| **Entity** | A thing in a scene, Blender's object. It has a name, a place and components. |
| **EV** | A step of exposure, a photographer's stop: 1 EV more is twice as bright ([Exposure](Camera.md#exposure)). |
| **Layer blend** | An animation laid over another: a wave over a walk ([Layers and masks](Animation.md#layers-and-masks)). |
| **Lux, candela, nit** | Units of light: falling on a surface (the sun), sent in a direction (a lamp), shown by a surface (a screen, a flame) ([Lights and their units](Lighting.md#lights-and-their-units)). |
| **Off state** | A state of an animation layer that plays nothing and leaves the body to the layer below ([State machines](Animation.md#state-machines)). |
| **Override** | A value an instance of a prefab keeps for itself, whatever the prefab says ([Overrides](Prefabs.md#overrides-values-of-an-instances-own)). |
| **Prefab** | An entity with its children saved as an asset and placed as often as you like; a change of it reaches every instance ([Prefabs](Prefabs.md)). |
| **Probe** | A picture of a room's surroundings that lights what is in the room and shows in its shiny surfaces ([Interiors](Lighting.md#interiors)). |
| **Root motion** | Movement that is in the clip itself: the character travels as the animation does. |
| **Sort order** | Which of two overlapping decals, or canvases of the UI, lies on top: the higher one ([Decals](Materials.md#decals)). |
| **Sync track** | The marks of a clip that say where in its stride it is, so that a walk and a run blend with the same foot down ([Clips and their events](Animation.md#clips-and-their-events)). |
| **Trigger** | A collider that nothing bumps into and that tells scripts what is inside it ([Triggers](Physics.md#triggers)). |
