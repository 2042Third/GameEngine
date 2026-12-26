# Animate in Blender

Pose a character in your own Blender and play the clip in the game a moment after every Ctrl+S. This page goes all the way
from a new animation to a robot that strafes, without opening a script, then through changing a clip that exists, working in
your own `.blend`, and repairing a character somebody exported over.

It works for any `.glb` or `.gltf` with bones, also one you downloaded. Strata never writes the model's file: your clips are
kept beside it ([Clips kept beside a model](Importing.md#clips-kept-beside-a-model)). You need Blender 4.5 or newer, installed
or unpacked anywhere. **File > Preferences... > Blender** shows the one Strata found, or lets you choose.

On this page: [Make the robot strafe](#make-the-robot-strafe) ·
[From an empty clip](#from-an-empty-clip) ·
[When the player's script never lets it strafe](#when-the-players-script-never-lets-it-strafe) ·
[A new animation](#a-new-animation) · [Change an animation](#change-an-animation) ·
[With your own Blender file](#with-your-own-blender-file) ·
[If you already exported over the model](#if-you-already-exported-over-the-model) ·
[What the Asset tab may say](#what-the-asset-tab-may-say)

## Make the robot strafe

With a new copy of the Third-Person sample. Its robot strafes already, with clips of Strata's (`StepLeft`, `StepRight`,
`StepBack`); your own take their place.

1. **Get the sample.** In the launcher, **Open Sample**, **Third-Person Adventure**, and a folder. In the Content Browser,
   open the folder `Scenes` and double-click **Course**.
2. **Ask for a clip.** In the Hierarchy, right-click **Robot** (inside **Player**), then **Animation > New Animation...**.
   As **What is it for?** choose **Moving: step left**. That fills in the name `StrafeLeft` and a mirrored clip `StrafeRight` for the
   other side, and the robot in the Scene view steps to its left: a draft Strata made from its walk. **Length of its steps** and
   **Turn into the way it goes** change it while you look, and the view beside the dialog turns, moves and zooms as always.
3. **Take it, or make it yours.** **Use the Draft** adds both clips as you see them; go on with step 5. **Pose in Blender** adds them too
   and opens Blender on the draft, in Pose Mode, to go on from there. A draft has a key on every frame: change a pose, press **I**, then
   **Spread This Change** in the **Strata** tab of the sidebar (**N**), which fades it over the frames beside it.
4. **Ctrl+S** in Blender. From your first save on `StrafeLeft` is your own clip and no draft any more. **Play StrafeLeft** plays it on the
   robot in the Scene view, if you want to look first.
5. **Use it.** Press **Use for Movement** in the dialog (it is also in the robot's Asset tab, under **New, not used yet**, and in
   the clip's own menu). Strata reads off the feet which way the clip goes and puts both sides into the robot's animation
   graph, in place of the sample's. It says when each plays, and what is missing.
6. **Play.** Press **Play the Game** in that answer. Hold the **right mouse button** and walk with A and D. The robot faces where
   the camera looks and strafes.

Every later correction is posing and Ctrl+S, also while the game runs: the timing of the steps and the playing speed
follow the new keys by themselves. A step back works the same way with **Moving: backward**, and
one between two directions with **Moving: ahead and left** or **Moving: back and left**.

A draft follows the walk it is made from, also when you change that one later. **Change the Draft...** in the clip's menu has
the two sliders again, and **Edit in Blender** makes it your own at the first save.

**If the feet slide**, the step covers less ground than the robot moves: Strata plays a clip at up to twice its own
speed, and **Use for Movement** says how many metres a second that makes. There are three ways out:

- **A wider step:** lower the hips (the bone `Body`) while the feet are apart.
- **A quicker step:** in the Dope Sheet, go to frame 0, select all keys and scale them together (**S**; it works from the frame you are
  at). Then set the scene's end frame to the last key.
- **A slower character:** for the sample, **Strafe Speed** in the Inspector of the **Player** (its Third Person Player script).
  Another script says it where it moves the character, in the speed it gives `Move`.

**To look at a direction without playing**, press **Show the Graph** in the answer (or **Edit Graph** in the graph's Asset tab),
select the character, open the graph's **Parameters** and drag `Side` in the Preview column with the Scene tab in front.

### From an empty clip

To pose the step yourself, choose a pose such as **Idle** under **Starts as** in place of the draft, and press **Pose in Blender**.
That is also the way for a character without a walk to draft from (when Strata only does not find its feet, the dialog
leads to where you name them). Blender opens on the new clip, whose first and last pose are the
same already, so it repeats. Drag a foot and the leg follows. A step to the left, in five poses (the robot's left is on your right when
it faces you):

| Frame | Left foot | Right foot |
| --- | --- | --- |
| 0 | as it is | as it is |
| 4 | lifted, halfway out to the left | on the ground, halfway out to the right |
| 8 | on the ground, all the way out: the leg nearly straight | on the ground, all the way out |
| 12 | on the ground, halfway back | lifted, halfway back |
| 16 | as it is | as it is |

Press **I** to key each pose, and **Ctrl+S** at the end. Dragged further than its leg reaches, a foot comes off it. The clip has 16
frames, two thirds of a second: a slower step falls behind the robot, which walks 1.9 m a second while it aims. The character steps on
the spot, as the game moves it, so a foot on the ground glides back under the body as fast as the body goes on. For an even glide, turn
the Timeline into a Dope Sheet (Shift+F12 with the pointer over it), select the feet's keys and choose **Key > Interpolation Mode >
Linear**.

## When the player's script never lets it strafe

A script that always turns the character to where it walks never moves it to the side, whatever clips its graph has.
Copies of the sample made before 0.11.0 have such a script, and so have many games. **Use for Movement** then offers what
to do about it, and so does the Animation Graph panel once it has seen the character in the running game:

- **Update the Player Script** appears while nobody has changed the sample's script. One click gives the project the
  sample's player of today and the input action **Aim**. A game that is running gets the new script a moment later, once it is
  built. Undo takes it back, and the old files also go to the project's trash (`.strata/Trash`).
- **Show Me the Lines** is for a script you changed or wrote. It shows the lines below with **Copy**, **Open the Script**, which
  opens your code editor where the script turns the character, and **Add the Aim Action**.

Paste the lines at the end of `OnUpdate`, after the script has turned the character:

```cpp
	// While Aim is held the character turns to where the camera looks, so it steps to the side and back.
	static float s_Aim = 0.0f; // How far it has turned there, 0 to 1: a sixth of a second each way
	const bool aims = Strata::Input::IsActionDown("Gameplay/Aim");
	s_Aim = glm::clamp(s_Aim + (aims ? 6.0f : -6.0f) * Strata::Time::GetDeltaTime(), 0.0f, 1.0f);
	if (s_Aim > 0.0f)
	{
		const glm::vec3 view = Strata::Scene::GetPrimaryCamera().GetTransform().GetForward();
		const glm::quat ahead = glm::angleAxis(glm::atan(-view.x, -view.z), glm::vec3(0.0f, 1.0f, 0.0f));
		GetTransform().SetWorldRotation(glm::slerp(GetTransform().GetWorldRotation(), ahead, s_Aim));
	}
```

While it aims, let the character move no faster than its steps reach, or its feet slide: the dialog says how fast that is with
your clips. It is the speed your script gives `Move`, and the lines cannot change it.

**Play** builds the script. **Aim** is on the right mouse button and the gamepad's left trigger; other controls are in **Project
Settings > Input Actions**. How clips and directions work together is in
[Letting a character strafe](Animation.md#letting-a-character-strafe).

## A new animation

Right-click the model in the Content Browser, or the character in the scene (**Animation**), and choose **New
Animation...**. Give it a name, or say what it is for, which fills one in and offers the other side, mirrored, for a step to
one side. A step to a side or back starts as a draft of the character's walk ([above](#make-the-robot-strafe)); for any other clip choose
the pose it starts in and press **Pose in Blender**. Blender opens on the new clip in Pose Mode. Pose, press
**I** to key, and **Ctrl+S**.

The clip lasts a second, or two thirds of one for a step: move its last keys in the Dope Sheet to make it longer or shorter. The dialog then has a **Play**
button for it, and the model's Asset tab says **New, not used yet** until a scene, a graph or another asset uses the clip.
**New Animation from This Pose...** in the Clip Timeline's **Blender** menu starts it in the pose at the playhead.

**Play** moves the character in the scene with the clip (place the model in the scene first) and turns the Scene view to it
when it is out of sight. The view says **Playing** and the clip's name: **Stop** there, or Escape in the view, ends it.

A clip that is no step (a dance, a hit, a wave) goes in with **Use...**, in the same places as Use for Movement: say whether the character
stays in it, does it once, or makes it a gesture while it walks on, and Strata puts it into the character's graph and shows the lines
that start it from a script ([Animation.md](Animation.md#letting-a-character-strafe)).

The first time, Strata makes `<model>.blend` beside the model. It is yours from then on: Strata opens and reads it, and
never writes over it. Commit it to version control if others should go on with it. When you move the model in Strata, the
`.blend` stays where it is and the model still finds it.

## Change an animation

Right-click the clip in the Asset tab, the Content Browser or its node in an animation graph and choose **Edit in Blender**.
From the Clip Timeline (**Blender**) it opens at the frame you are looking at. Every save changes the clip, also in a
running game. **Go Back to the Version Before** in the clip's menu takes the last change back; Strata keeps the last ten.
Clips you add in that Blender window yourself come along with your save.

A clip from a file has a key on every frame, so a pose changed on one frame alone jerks: after the change press **Spread This
Change** in the **Strata** tab of Blender's sidebar (**N**), which fades it over the frames beside it. The same tab switches
between the character's clips.

## With your own Blender file

Choose **Use My .blend...** in the character's or the model's menu, also for a file you made with Blender's File > Import. Its skeleton must be the
model's; if it is not, Strata names the bones that differ. Nothing changes yet: the Asset tab lists the clips that differ,
and **Bring In** takes them. From then on **Edit in Blender** opens that file.

Two things about actions Blender itself does not tell:

- **Press the shield button** beside the action's name (**Fake User**) for every action you make in a window Strata did not
  open. Blender forgets an action nothing shows when it saves the file, so the clip you looked at last would be the only
  one left. In a window Strata opened it is done for you.
- Keys on the armature itself, made in Object Mode, move the whole object and are no clip. Press Ctrl+Tab for Pose Mode.

## If you already exported over the model

Exporting from Blender over a character Blender did not make breaks it: it sinks into the ground with its arms out, in every
clip, and before Strata 0.11.0 parts of its body could swap places
([why](Importing.md#do-not-export-from-blender-over-a-model-you-did-not-make)). Your animation is not lost: it is in your
`.blend`.

1. **Put the original file back** in the place of the damaged one: from version control, from the archive it came in or, for a
   sample's model, from a new copy of the sample (for the robot, `Assets/Models/Robot/RobotExpressive.glb`). Copy it with your file manager
   while Strata is open: the character stands right again a moment later. Leave the `.meta` file beside it alone: it holds what
   scenes and graphs refer to. If the damage happened with Strata 0.10.0, the model's Asset tab may say that this file is older
   and that some parts are others than before: that is the repair.
2. **Look at the character.** Its clips are as they were and its parts in their places, also those of characters placed in the
   open scene. If parts of one are still in wrong places, its scene was saved with Strata 0.10.0 after the damage: delete that
   character and place the model again.
3. **Bring your clip in.** Right-click the character, **Animation > Use My .blend...**, and choose the file you exported from.
   The model's Asset tab comes forward and says that your clip **is in the Blender file and not in the model yet**: press
   **Bring In**. Clips that differ because the damaged import was in the way are listed too: **Leave** those you did not
   change. A graph state or clip setup that played the clip from the damaged file finds it again by itself when it has the
   same name.
4. **Make the other side.** In the tab's list **Clips**, right-click your `StrafeLeft`, choose **Add Mirrored Clip...** and
   press **Add**.
5. **Use them.** In the same list, right-click either of the two and choose **Use for Movement**: the other side goes along, as
   in step 5 [above](#make-the-robot-strafe). In a copy of the sample made before 0.11.0, press
   [**Update the Player Script**](#when-the-players-script-never-lets-it-strafe) in what it answers.

From then on **Edit in Blender** opens that `.blend`, and Ctrl+S is all it takes. Do not export from it any more.

Without a Blender that Strata can use (4.5 or newer), export the clip by hand:

1. Open that file, select the armature, go to Pose Mode and select every bone (A, with the pointer over the 3D view):
   the Action Editor shows only the keys of selected bones, and what it does not show stays as it is.
2. Choose the clip in the Action Editor and select every key (A, with the pointer over the Action Editor). Move them so
   that the first one is at frame 0 (G, `-1`, Enter for a clip that starts at frame 1).
3. Export as in step 3 of
   [Do not export from Blender over a model you did not make](Importing.md#do-not-export-from-blender-over-a-model-you-did-not-make)
   with one more change: turn **Sampling Animations** off (under Animation). Then the clip
   holds only the bones you keyed, and they come out right. With it on, the clip also carries the wrong rest pose of all
   the others. **Remember Export Settings** matters even more here: the next export with the settings Blender starts
   with would bring the wrong rest pose back.
4. Save it under a new name and save the `.blend`, as in step 4 there. Where a clip setup or a graph played the old
   clip, pick the one from the new file.

## What the Asset tab may say

- **Changes in X.blend that are not here yet:** something else than the window Strata opened wrote it. **Bring In** takes
  the changes. When Strata could not take a save, the line says why, with **Try Again**.
- **... is in the Blender file and not in the model yet:** a clip from another window or program. **Bring In** adds it,
  **Leave** keeps it out until it changes in Blender again.
- **... differs in the Blender file and was not open there:** the save would replace a clip of yours. **Bring In** or
  **Leave**.
- **... differs a little in the Blender file:** by so little that the trip through Blender may have done it. **Leave** it
  unless you made a small change yourself.
- **The file now runs at another frame rate:** say whether the clips keep their speed or play at the new one.
- **... moves the whole object, not its bones:** the keys are on the armature, in Object Mode. Press Ctrl+Tab in Blender
  for Pose Mode, pose the bones and delete that action.
- **... is no longer in the Blender file; Strata keeps it:** remove the clip here too, or keep it.
- **Blender was closed before ... was saved:** open it again, or forget the clip.
- **The rest pose of the model's bones moved, and 14 of its 14 clips changed with it:** the model was exported over its own
  file. See [above](#if-you-already-exported-over-the-model).
- **X.blend is gone:** the clips stay. **Make It Again** writes a new file from the model and your clips. If you moved the
  file, choose **Use My .blend...** and then **Bring In** what differs.

To look at saves before they reach the project, turn off **Every save in Blender reaches the project** in **File >
Preferences... > Blender**.
