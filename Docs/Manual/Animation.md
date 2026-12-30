# Animation graphs

A character's animation is an *animation graph*: a controller asset (`.stanimator`) that the model's **Animator**
component plays. Its nodes pick clips, blend them by speed or direction, run state machines (idle, jump, dance), lay an
upper-body gesture over the legs through a mask, keep the feet on uneven ground with IK, and send events (footsteps) to
scripts. You build it in the editor's **Animation Graph** panel, and a script sets its parameters while the game plays.
This guide follows the Third-Person sample's robot (`Samples/ThirdPerson`, `Animations/Robot.stanimator`), which was
made this way; open the sample beside it. [Architecture.md](../Architecture.md) ("Animation") explains how graphs run,
and the [Developer Guide](../DeveloperGuide.md#animation) has every node and rule.

Graphs are Strata's port of the [Esoterica](https://github.com/BobbyAnguelov/Esoterica) engine's animation graphs.
Older projects may have controllers of the first kind (a table of states, edited in the Asset tab): they keep playing,
and the command `animation.upgradeController` turns one into a graph with the same states, transitions and events (an
agent runs it, or you through StrataCLI). Nodes are named below by their type, as the panel's search finds them.

## Before you start

1. **Import the character** (a skinned `.glb` or `.gltf`). It brings a skeleton and its animations as clips, which the
   model's Asset tab lists. Drag the model into the scene: its root entity carries the Animator, and its meshes follow
   it.
   To change an animation or add one of your own, also to a character you did not make (the sample's robot, a downloaded
   one), use **Edit in Blender** and **New Animation...** ([AnimateInBlender.md](AnimateInBlender.md)).
   Never export from Blender over the character's own file: that breaks the clips it has.

**A character that came with clips to stand and walk needs no more than the next section.** To build its graph by hand
instead:

2. **Set up the clips that need events or a phase.** Locomotion clips (walk, run, strafes) need their feet marked, so
   that blends keep them in step; clips that play sounds need their moments marked. See [Clips and their
   events](#clips-and-their-events).
3. **Make the graph:** in the Content Browser, **New > Animation Graph** (or right-click a folder, **New Animation
   Graph**). Double-click it, or press **Edit Graph** in its Asset tab, to open it in the Animation Graph panel.
4. **Give it to the character:** select the model's root and set the Animator's **Controller** to the graph.

While you edit, characters stand at the first frame of what they play on start. The Animator's **Edit Pose** row in the
Inspector can stand them in their skeleton's rest pose instead: it is an editor setting for every character in the
scene, not a property of this one (the Scene view's **Camera** chip offers the same choice).

## Make a character walk

A character downloaded, or exported from Blender, with clips to stand and walk walks after one form:

1. Give the model its size first: the speeds below are for the size it has now, which the form tells ("4.6 m tall"). **Scale**
   in its import settings changes it for good; or scale the character in the scene.
2. Click the model in the Content Browser and press **Make It Walk...** in its Asset tab (under **Clips**). The same button is
   under the **Animator** of a character that has no graph yet, in the model's right-click menu and in what **Use for
   Movement** says when no character has a graph. With an empty graph open, **Start from the model's clips** over its canvas
   opens the same form, and fills that graph.
3. The form has already guessed from the names which clip is **Idle**, **Walk** and **Run**, and the steps **left**,
   **right** and **back** (only a walk or a run is needed). Choose another clip where the guess is wrong: type a part of its name
   and press Enter. A yellow row steps another way than its name says.
4. Beside each clip is **how fast the character goes** with it. It starts at what the feet cover by themselves. If your game
   moves the character faster or slower, set the game's speed there: the clip then plays as much faster ("1.6x its pace"), so
   that the feet keep up with the ground. Up to about twice the clip's own pace looks natural.
5. Press **Create**.

The model is added to the scene, unless a character of it stands there already, and the Scene view shows it walking. Drag **Forward** and **Side** in
**Graph Parameters**: it steps the way it goes, and faster the faster it goes. One Undo takes everything back.

In the game nothing sets these two: they follow the character's own motion. So **in Play it stands until something moves it**, a
script with a [Character Controller](Physics.md) for example, as the player of the Third-Person sample
(`Scripts/ThirdPersonPlayer`). **Move it at the speeds of the form** (the notification repeats them). A walk made for 0.5 m/s in a
character that walks at 1.7 shows half a run, and above the run's speed the feet slide. To change a speed later, change it in two places
to the same number: **Match Ground Speed** of the clip's node, and the clip's place in the **Blend 2D** (its `Y` ahead, its `X` to the
side). The steps to the side and back show only when the character moves without turning: [Letting a character
strafe](#letting-a-character-strafe).

What it makes: a graph beside the model, with Idle in the middle of a blend by direction and speed, every other clip in
its direction at the speed its feet cover, and a clip setup per clip that marks its steps, so that the feet stay in step and
each raises a `Footstep` event ([Clips and their events](#clips-and-their-events)). It is an ordinary graph: open it and go on from there.

- **Other clips** lists the rest, which is left out. Tick one (a wave, a hit) and it plays once, over the whole body, when
  your script sets the trigger of its name (`animator.SetTrigger("Wave")`); then the character walks on. For a gesture while it
  walks, see [Layers and masks](#layers-and-masks).
- **"The feet step back, not forward"**: choose another clip. When every clip of the model steps that way, the model faces the wrong
  way: in Blender its front must face -Y (what Numpad 1 looks at).
- **"Steps not found"**: the clip does not step, or its feet have names Strata does not know. It still plays, as it was
  made, so its feet may slide.
- **"Carries the character along by itself"**: the clip moves the root bone. Turn on **Apply Root Motion** on the Animator, or
  export the clip on the spot (Mixamo's **In Place**).
- A character that already plays another graph keeps it unless you tick its line in the form.

## The Animation Graph panel

The panel shows one graph at a time; the breadcrumbs above it lead back from a state or transition to the graph that
holds it, with the state machine, state or transition you came out of selected and the view as you left it. Its
toolbar opens the panels the graph editor docks around it: **Parameters**, **Properties** (of the selected node, state
or transition), **Validation**, **Bone masks** and **Debugger** (see [Checking it in play](#checking-it-in-play)). A
banner says why the graph does not compile while it does not; the character then plays its Animator's clip instead.

- **Starting a graph:** a new graph has only its result; the banner says "Connect a pose to Result". Select a
  character (an entity with an Animator) and press **Start from the model's clips** ([Make a character
  walk](#make-a-character-walk)). For what does not walk (a door, a lift), **Make a state per clip instead** in that form
  adds a state machine with a state playing each of the model's clips (the first one is the state it starts in), linked to the
  result, in one undo step. Add transitions between the states to switch them.
- **Moving around:** drag with the right or middle mouse button to pan; the wheel zooms around the pointer. A graph
  opens fitted into the panel; **F** (or the frame button at the right end of the breadcrumbs) fits it again.
- **Between levels:** a double-click goes into a state machine, state or transition; **Alt+Up** goes up again, as the
  breadcrumbs do. With the Blender preset **Tab** does both, as for a node group: into what is selected, else up.
- **Adding nodes:** right-click empty canvas for the node types by category, with a search field at the top. **Add
  comment** draws a box (around the selection, when there is one) that moves the nodes inside it when you drag its
  title. Or drag a link from a pin and let go on empty canvas: the menu lists only the node types that can take it, and
  the one you pick is placed there, already linked.
- **Linking:** drag from a pin to another. The link turns green over a pin that takes it and red elsewhere; types must
  match (a pose into a pose input, a number into a number). **Alt**-click a link, or the pin it goes into, to break
  it. The graph's result (the final pose) is the node on the right; nothing plays until a pose reaches it.
- **Selecting and editing:** click to select (**Ctrl** or **Shift** adds), drag a box on empty canvas, drag nodes to
  move them, **Delete** to remove, **Ctrl+C** and **Ctrl+V** to copy and paste (also between graphs). Right-click a node
  with a variable number of inputs (blends, layers) to add or remove one. **Properties** edits the selection; values a
  property cannot take are refused, and properties another one turns off are greyed with the reason. Properties that
  name a joint (IK nodes and the like) list the joints of the skeleton the **Bone masks** panel shows, or of the
  selected character; type in the list to find one. A name the skeleton lacks can still be used (another character's
  skeleton may have it): it shows in the warning color.
- **Undo:** every change is one undo step (**Ctrl+Z**); a drag is one step when it ends.

**Validation** lists what keeps the graph from compiling (an input that must be linked and is not, a result nothing
reaches) and what is probably a mistake (nodes that feed nothing, states no transition enters, parameters no node
reads). Click an item to go to it.

## Parameters

Parameters are the values a game sets on a character: its speed, whether it is on the ground, that it should jump. The
**Parameters** panel adds them by type, renames them (every node naming one follows), sets their defaults and groups,
and deletes them (it lists the nodes that use one first). The types:

| Type | Holds | Typical use |
| --- | --- | --- |
| Float | a number | speed, aim angle |
| Bool | true or false, until changed | grounded, crouching, dancing |
| Trigger | true until something acts on it | jump, wave, attack |
| Vector | three numbers | a direction for a 2D blend |
| ID | a name | a stance, a weapon kind |
| Target | a position and rotation, or a joint | where a hand reaches |

A **trigger** stays set until the transition that tests it fires (or a clip it restarts): set it once, when the thing
happens, and the graph uses it once. Link parameter nodes (category Parameters: `FloatParameter` and so on) wherever their
value is needed.

**Parameters that follow the character.** A Float can take its value from how the character moves: in the column
**Follows** choose **Forward Speed**, **Side Speed** (to the right; negative to the left) or **Speed Any Way**, in metres
per second. No
script is needed, and turning, slopes and moving platforms are taken into account. As soon as a script sets such a
parameter, the script's value counts. In the preview the character stands, so drag the value yourself.

The robot's parameters are `Speed` (Float), `Grounded` (Bool), `Jump`, `Wave` and `ThumbsUp` (Triggers) and `Dance`
(Bool).

## Clips and their events

An imported clip has keyframes and nothing else. A **clip setup** (`.stclip`) names a clip and adds **event tracks**:

- **ID events** mark moments (a `Footstep` at each contact) or spans; scripts on the character hear them.
- **Foot phases** say where the feet are: `LeftFootDown`, `RightFootPassing` (the right foot swings past the left),
  `RightFootDown`, `LeftFootPassing`. They keep blended locomotion in step and tell foot IK when a foot is planted.
- **Transition windows** allow, conditionally allow or block a state machine's transitions during a span (an attack
  that can only be cancelled after its hit).

To make one, open a clip's Asset tab (click it under its model) and press **Set Up Events**: the setup is made beside
the model and opens in the **Clip Timeline** (docked with the Console). The timeline shows the clip's ruler and a lane
per track:

- **Add Track** adds a track: ID Events (moments), ID Spans, Foot Phases or Transition Windows.
- **Double-click** a lane to add an event there; drag events to move them and their ends to resize spans. Times snap to
  the clip's own frames (turn **Snap** off for free times). The fields under the timeline edit the selected event.
- The ruler scrubs: while the scene is edited, the character you have selected takes the pose of that frame, so you can
  see where a foot touches the ground. **Space** plays and stops, the arrow keys step a frame, **Ctrl** and the wheel
  zoom, **Shift** and the wheel pan.
- A lane's menu (right-click) makes it the **sync track**, or **Fill the Gaps and Use as the Sync Track**, which
  stretches its spans to cover the whole clip.

**The sync track** divides one loop of the clip into events. Clips with sync tracks of the same event names blend and
switch in phase: a walk and a run whose `Feet` tracks both say left foot down, right foot passing, right foot down,
left foot passing put down the same foot at the same moment while they blend, whatever their lengths. Mark the phases
where you see them: a foot is *down* from the frame it reaches the ground until it starts to lift, and *passing* while
it swings forward past the other. Only the order and names must match between clips; their lengths may differ.

A clip setup also says whether graphs may loop the clip and use its root motion (the **Loop** and **Root Motion** chips
on the Clip Timeline's toolbar). In the graph, a `Clip` node plays either a clip or a clip setup; pick the setup to get
its events.

**Clips from Blender bring their steps along.** When a walk, run or strafe that repeats is kept beside its model, Strata measures
when its feet land and how much ground they cover. Such a clip keeps in step with the others and raises a `Footstep`
event at each landing without a setup, and so does its mirror image. The clip's Asset tab says what was found, for
example "Steps left, covering 0.96 m a second at the size of 'Robot'", or why a clip has no steps (it does not repeat,
covers no ground, or never lifts a foot). A setup you make for it wins. The clips a model file itself brings do the same when
**Clip Steps** is on in the model's import settings: it is for every model you import from now on, and off for those a
project had before 0.11.0, whose game would suddenly hear footsteps. Clips of a file that holds only animations move a character
just as well but bring no events.

**Set Up Events** starts with what Strata measured: a `Feet` track, which is the sync track, and a `Footsteps` track. They follow the
clip when you save it again in Blender, or export the model again while its **Clip Steps** are on, until you change one of their events:
then the track is yours and stays as you made it (select a track to see which it is, under **Measured**). A foot that is
still down when the clip starts over shows faintly at the beginning of the track.

**A character whose bones have names that say nothing** (`Bone.012`) has no feet Strata could find; the empty fields say
which ones it did. Write the names of the two foot
bones into **Left Foot** and **Right Foot** in the model's import settings; its left is on your right when it faces you.

The robot's walk and run each have a `Feet` sync track and a `Footsteps` track of `Footstep` moments, and its running
jump a `Feet` track whose `LeftFootDown` is the landing.

## State machines

A `StateMachine` node plays one *state* at a time and blends to another when a *transition*'s condition holds.
Double-click the node (or choose **Open states**) to see its states as boxes:

- **Add state** (right-click empty space) makes a state with an empty graph of its own; double-click the state to build
  what it plays (often one Clip node into the result, or a blend). **Make entry state** chooses where the machine starts
  (a strip of the accent color marks it).
- **Tidy** (the button beside Frame all, at the right of the path bar) lays the states out in columns from the entry
  state, a column for each step along the transitions (a state only "any state" reaches goes just before the state it
  leads to), and in a graph the nodes in columns leading into the result; it is one undo step. Arrows that would pass
  through a state go around it. Clip nodes show the clip they play in their title ("Clip · Walking_A").
- **Alt**-drag from one state to another adds a transition; drag from the **Any state** box for a transition from
  whatever state plays (a jump, a hit reaction). Double-click a transition's arrow to build its condition: a Bool into
  its `Condition` result. `ParameterConditions` tests parameters in one node (Speed greater than 0.1, Jump set) and
  an exit time; `StateCompletedCondition` holds as the state's clip ends; `TimeCondition` compares how far the state
  is; event conditions test the events the clips emitted (a foot down, a transition window).
- A transition's **Properties**: **Duration** of the blend, its **Easing**, and **Time Match**, which says where the new
  state starts. `None` starts it at its beginning; `Synchronized` keeps both in phase through their sync tracks (walk to
  run); `MatchSyncEventIDAndPercentage` starts the target at the event of the same name and as far through it (a
  landing that goes on with the foot it lands on); `OffsetTimeInSeconds` starts it later (past a jump's crouch).
- Triggers a transition tests are used up when it fires. A transition can fire while another blends (an interruption):
  the blends chain and nothing snaps. A trigger no transition can use yet stays set until one fires; for an action that
  a second press should restart, give it a transition from **any state** with **Can Transition To Self**, so the press
  is used at once instead of firing after the action ends.
- An **off state** (**Is Off State** in its properties) plays nothing: in a layer it leaves the body to what is below.

The robot's `Locomotion` machine has four states. `Move` blends idle, walk and run by speed. `Jump` and `WalkJump` are
entered from any state on the `Jump` trigger (standing or moving), start about 0.1 s in, past the crouch, and go back
to `Move` once `Grounded` holds after 40% of the jump; the running jump lands with `MatchSyncEventIDAndPercentage`, so
the walk goes on with its feet where the jump left them. `Dance` plays while the `Dance` Bool is true and the robot stands.

## Blends

- **Blend 1D** (`Blend1D`) blends its sources by one number: give each source input a **Value** (right-click the node to add
  inputs) and link the number to **Parameter**. The robot's `Move` state has Idle at 0, Walking at 3 and Running at 6.5,
  driven by `Speed` in metres per second, so the clips blend as the robot speeds up. Its sources move through the blend
  of their sync tracks: give walk and run clip setups the same foot phases and their feet stay together.
- `VelocityBlend` is a `Blend1D` that places each clip at its own root speed, so its parameter is the speed to move at.
- **Blend 2D** (`Blend2D`) blends by two numbers (a direction: strafe and forward), each source at a point (**X**, **Y**). The
  points are joined into triangles, and the three clips around the parameters' point blend in phase. Idle at the centre
  and walks in four directions around it is the usual set.
- `FloatEase` smooths a number before a blend reads it (the robot eases `Speed` over a quarter second), `SpeedScale`
  and `DurationScale` change how fast their input plays, and the selector nodes (`Selector`, `ParameterizedSelector`,
  `ClipSelector`) pick one of several inputs when they start (an idle variant chosen by a parameter).

### Letting a character strafe

Open the Asset tab of a clip that steps to the side (a draft of the walk, one from Blender, or a mirror image) and press **Use for Movement**, or choose
it in the clip's menu, with the character in the open scene. Strata puts the clip into the state of its graph that blends by speed: the blend goes by
direction from then on, with Idle in the middle, walk and run ahead and the new clip on its side. Two parameters, `Side`
and `Forward`, follow the character by themselves. It is one step to undo. Walking ahead looks as before, its pace now
matched to the ground. Do the same with the clip for the other side and with a walk back: until then the character glides
where a direction has no clip, and the answer says which. The mirror image of the clip goes along by itself while nothing steps to
the other side; where another clip does, the answer offers it. A clip that goes the same way at about the same pace as one already
there takes its place; one with another pace, a jog between walk and run, joins them. To the side and back a new clip takes the
place of the one there whatever its pace. Clips from a file of their own work too when they move the character's joints.
Strata drafts the clips from the character's walk (**New Animation...**, **Moving: step left**). The whole way to a robot that
strafes is in [AnimateInBlender.md](AnimateInBlender.md).

To look at it, select the character, open **Parameters** (its **Preview** is on), bring the **Scene** tab to the front and
drag `Side` in the Preview column to -2 for a step to the left. With two keys the character goes between two clips; for
steps that fit exactly, add clips that go diagonally in the same way: **New Animation...** has **Moving: ahead and left** and
**Moving: back and left**, and the other side.

**Any other clip goes in with Use...**, beside Use for Movement in the clip's menu and Asset tab. It asks what the clip is for:

- **A state it stays in** (a dance, sitting): plays while a switch, a Bool parameter, is on. A clip that ends in the pose it starts
  in plays over and over; one that does not, such as sitting down, plays once, and the character stays in its last pose.
- **Once** (a hit, a jump): plays through from whatever the character does and goes back.
- **A gesture over what it does** (a wave, a nod): moves the upper body while the legs walk on.

The question says which character and graph it is about. The answer has lines for the end of `OnUpdate` in your script, with a
**Copy** button; the key K in them is an example. They name the script they are for: the Animator is mostly on the model, a child of
what the script moves.

```cpp
if (Strata::Input::IsKeyPressed(Strata::Key::K))
	Strata::Scene::FindEntityByName("Robot").GetAnimator().SetTrigger("Wave");
```

A state gets two, one that sets its switch and one that clears it when the key is let go. To see the clip without a script, set the parameter in the graph's **Preview**.

A graph built in another way is not changed: the clips get a state of their own, **Moving**, which the next clips join, and
you add the transitions to it.

If the character's script always turns it to where it walks, it never moves to the side, and the strafe can never show.
After a few seconds of play a notification says so, and its **Show the Graph** leads there. The script has to move the character without turning it, for
example while the player aims: **Update the Player Script** and **Show Me the Lines** are there, and in what **Use for Movement**
says ([When the player's script never lets it strafe](AnimateInBlender.md#when-the-players-script-never-lets-it-strafe)).

**Match Ground Speed** (on a `Clip` node, in metres per second; 0 is off) plays the clip as fast as its own stride needs to
cover that ground at the character's size, and the Properties panel says how fast that is. When you make the stride longer
in Blender, the clip plays slower by itself and the feet still do not slide. Use for Movement sets it.

A `Clip` node's **Speed** plays its clip faster or slower; the robot's walk and run play at 2 and 2.4 so that their feet
roughly match the ground the controller covers. **Start Sync Event Offset** starts a clip at a later event of its sync
track (the robot's run starts one event in, on the same foot as the walk).

## Layers and masks

A `LayerBlend` node lays poses over a base: link the base pose to **Base** and each layer (a `Layer` node) to a
**Layer** input. A layer's **Blend Mode** is Overlay (replace what the mask covers), Additive (add a clip made as a
difference) or ModelSpace (keep the layer's orientation in the character's space, for aiming); its **Weight** fades it,
and its
**Bone Mask** limits it to part of the body.

**Bone masks** are defined in the **Bone masks** panel: add a mask, choose a skeleton (or select the character), and
give joints a weight from 0 (untouched) to 1 (fully the layer's), or **Feather** to blend from their parent to their
children. Joints are colored by the weight they end with, and the Scene view colors the selected character the same
while the panel shows a mask: on its rest pose while nothing animates it, on the moving pose while the game plays or
the graph is previewed from **Parameters** (a line under the mask says which). A `BoneMask` node then names the mask in the graph.

A layer whose input is a state machine with an off state is the usual way to play actions over locomotion: while the
machine is in its off state the layer weighs nothing, and its other states fade in and out with their transitions. The
robot's `Gestures` machine (`None`, `Wave`, `ThumbsUp`, each entered from any state, so a gesture interrupts the other
and a second press restarts it) is an Overlay layer, so it waves while it walks or runs. A state can give the layer its
own mask (its **Layer Bone Mask** result): the robot's `Wave` takes only the head and right arm (`WaveArm`), `ThumbsUp`
the head and both forearms it moves (`ThumbsUpArm`). Mask only the joints the gesture's clip animates: a joint a clip
does not animate plays its rest pose, so a broad mask (the whole upper body) holds the free arm and torso still and
stops them swinging with the walk.

## Feet on the ground and hands on targets

`FootIK` keeps the feet on the ground the character stands on. Put it last, just before the result, and name the
**Left Foot**, **Right Foot** (ankles) and **Pelvis** joints. After physics it casts a ray under each foot, lowers the
pelvis so the lower foot reaches its ground (at most **Max Pelvis Drop**), lifts or lowers each foot to its ground and
turns it to the slope (**Align To Ground**, at most **Max Foot Angle**). Link a Bool to **Enable** (the robot uses
`Grounded`) so that it lets go in the air and takes hold again on landing, over **Blend In Time** and **Blend Out Time**.

- Some rigs have IK controls for feet, which do not hang from the shins (Blender's leg IK exported to glTF; the robot's
  `Foot.L` and `Foot.R`). For those, name the knees too (**Left Knee**, **Right Knee**: the robot's `LowerLeg.L` and
  `LowerLeg.R`); the feet then go where the legs end.
- **Lock Feet** keeps a planted foot (by its clip's foot phases) in place in the world. Use it only when the character
  moves by root motion; a character that a script moves at its own speed drags locked feet (the robot leaves it off).
- **Gap Width** is the width of the widest crack, notch or ditch the feet pass over instead of dipping into it, in the size the
  model is made in (the robot is drawn at 0.4 of its size, so its 2 is 0.8 metres, as wide as the player's capsule). A gap has
  walls that face each other: wider ditches and the edges of steps are stepped into, and 0 turns it off. Stairs that go down
  between walls closer together than this count as a gap too: make it smaller where a character walks down such stairs.
- **Max Step Down** is how far below the character the rays look for ground; **Knee Direction** is where straight
  legs bend.

`TwoBoneIK` bends a limb (shoulder, elbow, hand) to reach a target: a **Target** parameter the script sets (a door
handle in the world: **Target Space** World), or a joint and an offset. **Pole** says which way the elbow or knee
points; **Effector Rotation** keeps the hand's animated rotation (Animated), takes the target's (Target: a grip) or
turns it with the arm (Chain).

## Preview while you build

Select the character in the scene, open **Parameters** and turn on **Preview**: the graph runs on that character in the
Scene view while the scene is edited, with the values in the panel's preview column. Change a value and the graph
answers as in play (blends move, transitions fire); a trigger shows *Set* until the graph uses it. **Pause**, **Step**
(one frame) and **Restart** sit beside the toggle, and a note says why nothing runs (no character with this graph
selected, the game playing). Preview values are the editor's: they are never saved in the graph. Editing the graph
starts the preview over. The Clip Timeline's scrubbing and the preview take turns: **Restart** takes the character back.

## Driving the graph from scripts

A script on the character (or one that holds its entity) sets parameters every update:

```cpp
Animator animator = GetEntity().GetAnimator();
animator.SetFloat("Speed", groundSpeed);
animator.SetBool("Grounded", grounded);
if (Input::IsActionPressed("Gameplay/Jump"))
	animator.SetTrigger("Jump");
animator.CrossFade("Dance", 0.25f);          // Force a state, blending over 0.25 s ("Locomotion/Dance" if names repeat)
std::string state = animator.GetCurrentState();

void OnAnimationEvent(std::string_view name) override  // "Footstep", or a foot phase's name
{
	if (name == "Footstep")
		Audio::PlayOneShotAt(step, GetTransform().GetWorldPosition());
}
```

`Play` and `CrossFade` force a state of a state machine by its name (qualify it with the machine node's id when two
machines have states of that name); the state machine's own transitions take over after it. Vector, ID and Target
parameters have `SetVector`, `SetID`, `SetTarget`, `SetJointTarget` and `ClearTarget`. The robot's scripts are in
`Samples/ThirdPerson/Scripts`: `ThirdPersonPlayer` sets the parameters, `Footsteps` plays the steps (once within 0.12 s,
since walk and run both step while they blend) and `MenuRobot` makes the menu's robot dance and wave.
[Scripting](Scripting.md) covers scripts; the `strata-scripting` skill lists the whole animator API.

## Checking it in play

Press Play. Select the character: the Inspector shows its state (of the outermost state machine; with layers, the base's
machine comes before a layer's) and its Float, Bool and Trigger parameters as the game sets them. When the character
does something unexpected, check in this order: the parameter values (is the script setting what the graph reads?), the
transition's condition and its triggers, then the clip setups' tracks (a sync track missing on one of two blended
clips leaves it out of step). The graph editor's debug mode shows all three.

**Debug mode.** Open the character's graph in the Animation Graph panel and select the character while the game plays:
the canvases show what the graph did in its latest update. Nodes that ran are lit and the others dimmed, links carry
the weight or value that went along them, and pose nodes have a bar for their time in the clip. A state machine lights
its active state (its weight above it, its time through the loop below), outlines the states blending out, and shows
each transition under way with its progress.

The **Debugger** panel (the bug button on the toolbar) lists, for the update shown:

- the **parameters** as the update began. A trigger the update used is marked as consumed, so a jump that fired still
  shows the `Jump` it used, though its current value is false by then. While the game runs, even paused, change a value
  there to try it: the game takes it at its next update, and a drag is sent once, when you let go. Values set this way
  are the running game's, gone when play stops;
- the **pose tasks** (sampling, blends, IK) with their stage and their time in microseconds;
- the update's **events** (entered, continued or exited, with their weight and whether their branch counted), and a
  **log** of the events that entered and exited while you watched;
- the **root motion** the update produced.

**Recording.** Press the record button to keep the character's updates (600 by default, ten seconds at 60 updates a
second, the newest kept), then stop the recording, pause or stop the game and step or scrub through them: the canvases
and the panel show the chosen update, and the live button goes back to the running game. The recordings list keeps a
recording of each character that played the graph until the project closes, also of characters the game spawned and
removed since; up to eight are kept, and a new one drops the oldest stopped one. Debug mode covers the running game and
its recordings, not the edit-mode **Preview**.

Agents read the same through commands: `animation.info {"entity": ...}` (the state, every parameter, the nodes that
ran), `animation.debug {"entity": ...}` (the latest update as the Debugger panel shows it; with `"update": -1` the
newest recorded one, also after play), `animation.record` (start and stop a recording) and `animation.setParameter`
(set any parameter in the running game).

## Building graphs through commands

Everything above is a command an agent (or a script of commands) can run: `animgraph.startLocomotion` for the form that
makes a character walk, `animgraph.create`, `animgraph.addNode`,
`animgraph.connect`, `animgraph.addState`, `animgraph.addTransition` and the other `animgraph.*` commands for the graph,
`clip.create` and the other `clip.*` commands for clip setups. The robot was built that way; the Developer Guide's [A
character's graph: the Third-Person robot](../DeveloperGuide.md#a-characters-graph-the-third-person-robot) lists the
steps, and the `strata-editor-automation` skill shows the commands (its character recipe runs as a test on the feature
project's arm).

## Limits

- Graphs play forwards: a negative Animator **Speed** holds them (a Clip node's own **Speed** may be negative).
- Not yet: ragdolls, aim and orientation warps, graphs that reference other graphs, float curves in clips, and
  retargeting clips between skeletons.
- Foot sliding is matched by measurement, not removed: the ground speed a clip shows is its planted foot's speed in the
  clip times the model's scale and the Clip node's **Speed**; **Match Ground Speed** sets the speed that meets it. Far from
  a natural pace a clip looks hurried or slow: a strafe with a short stride suits slow aiming, not a run. Clips whose
  left and right steps differ still slide a little on one foot. Lock Feet removes sliding but needs root motion.
