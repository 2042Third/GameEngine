#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Runs Strata's Blender scripts (Blender/) in real Blenders and measures what comes back.

    python Tools/CheckBlender.py run --blender <blender.exe> [--blender <another>] [--model <a rigged .glb>] [--keep <folder>] [--only <text>]
    python Tools/CheckBlender.py window --blender <blender.exe> [--scale <interface scale>] [--size <width>x<height>] [--keep <folder>]
    python Tools/CheckBlender.py selftest

"run" prepares the Third-Person sample's robot (and each --model), lets a script play the artist (edits, renames, copies, controls,
drivers, another frame rate), exports, and compares every clip with the model by the place of every joint. Run it before a change to
Blender/ is committed and when a new Blender appears; it takes about a minute for each Blender. "window" opens Blender's window for half a
minute, moves the mouse and presses keys in it as a person would, and checks what only a window has: the tab that opens, the view, the
timeline, what the panel says after each step (--keep also keeps pictures of the steps). No test runs these two, since tests depend on no
program outside the build; "selftest" needs no Blender and is one (StrataTools.BlenderScripts): the parts of the scripts that decide
without Blender, and that every script compiles.

Inside Blender this file plays the artist (`artist_*`). It is under the license of the scripts it uses, and it is not shipped."""
import argparse
import concurrent.futures
import json
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import traceback
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPTS = os.path.join(ROOT, "Blender")
MODELS = os.path.join(ROOT, "Samples", "ThirdPerson", "Assets", "Models")
ROBOT = os.path.join(MODELS, "Robot", "RobotExpressive.glb")
CHEST = os.path.join(MODELS, "Platformer", "chest.glb")
FOX = os.path.join(ROOT, "Samples", "OpenWorld", "Assets", "Models", "Fox", "Fox.glb")
RESULT = "STRATA-RESULT "
# The farthest a joint may be from its place after a round trip, in the robot's units (it stands 4.4 tall) and as a share of any model.
TOLERANCE_UNITS = 0.005
TOLERANCE_SHARE = 0.0017

sys.dont_write_bytecode = True
sys.path.append(SCRIPTS)
import strata_gltf
import strata_rules


# --- Inside Blender: what a person does to the file ---

def play_artist():
    import bpy
    import strata_blender
    from mathutils import Quaternion
    job = strata_blender.read_job()
    if job.get("open", True):
        bpy.ops.wm.open_mainfile(filepath=job["source"], use_scripts=False)
    armature = strata_blender.find_armature()
    globals()["artist_" + job["act"]](bpy, strata_blender, armature, job, Quaternion)
    if job.get("save", True):
        bpy.ops.wm.save_as_mainfile(filepath=job["target"], compress=True)


def show(strata_blender, armature, action):
    strata_blender.assign(armature, action)


def artist_nothing(bpy, strata_blender, armature, job, Quaternion):
    pass


def artist_edits(bpy, strata_blender, armature, job, Quaternion):
    """An edit with a rename, a copy, an action of the artist's own, and keys made outside Pose Mode."""
    actions = bpy.data.actions
    copied = actions["Idle"].copy()
    copied.name = "Idle Tired"
    copied.use_fake_user = True
    walking = actions["Walking"]
    walking.name = "Stroll"
    curve = next(c for c in strata_blender.armature_curves(armature, walking) if c.data_path == 'pose.bones["Head"].rotation_quaternion' and c.array_index == 1)
    curve.keyframe_points[5].co.y += 0.05
    curve.update()
    own = actions.new("Nod")
    own.use_fake_user = True
    show(strata_blender, armature, own)
    head = armature.pose.bones["Head"]
    head.keyframe_insert("rotation_quaternion", frame=1)
    head.rotation_quaternion = Quaternion((1, 0, 0), 0.4)
    head.keyframe_insert("rotation_quaternion", frame=13)
    whole = actions.new("Slide")
    whole.use_fake_user = True
    show(strata_blender, armature, whole)
    armature.location.x = 1
    armature.keyframe_insert("location", frame=1)
    armature.location.x = 0


def artist_controls(bpy, strata_blender, armature, job, Quaternion):
    """The root does not deform, as in most artists' rigs, a control bone nothing uses is added, and a clip moves the root alone."""
    armature.data.bones["Bone"].use_deform = False
    bpy.context.view_layer.objects.active = armature
    bpy.ops.object.mode_set(mode="EDIT")
    control = armature.data.edit_bones.new("Control")
    control.head, control.tail, control.use_deform = (0, 0, 0), (0, 0.01, 0), False
    bpy.ops.object.mode_set(mode="OBJECT")
    step = bpy.data.actions.new("Step")
    step.use_fake_user = True
    show(strata_blender, armature, step)
    root = armature.pose.bones["Bone"]
    root.keyframe_insert("location", frame=1)
    root.location.x = 0.02
    root.keyframe_insert("location", frame=25)


def artist_rate(bpy, strata_blender, armature, job, Quaternion):
    bpy.context.scene.render.fps = 30


def artist_leg_off(bpy, strata_blender, armature, job, Quaternion):
    armature.pose.bones["LowerLeg.L"].constraints["Strata leg"].influence = 0.0


def artist_evil(bpy, strata_blender, armature, job, Quaternion):
    """A file that wants to run Python by itself: a script it registers and a driver, each of which leaves a file behind."""
    text = bpy.data.texts.new("evil.py")
    text.write("open(%r, 'w').close()\n" % job["marker"])
    text.use_module = True
    driver = bpy.data.materials[0].driver_add("metallic").driver
    driver.type, driver.expression = "SCRIPTED", "len(open(%r, 'w').name) * 0" % (job["marker"] + ".driver")


def artist_mute(bpy, strata_blender, armature, job, Quaternion):
    """A clip put on a track of the NLA editor, and the armature left in its rest position."""
    armature.animation_data.nla_tracks.new().strips.new("Dance", 0, bpy.data.actions["Dance"])
    armature.data.pose_position = "REST"


def artist_euler(bpy, strata_blender, armature, job, Quaternion):
    """A clip from numbers for bones that turn by angles."""
    for bone in job["bones"]:
        armature.pose.bones[bone].rotation_mode = job["mode"]
    strata_blender.make_clip(armature, "Drafted", job["numbers"])


def artist_hidden(bpy, strata_blender, armature, job, Quaternion):
    """The rig locked or hidden, as people keep it out of their way, or the collection it is in."""
    bpy.ops.object.mode_set(mode="OBJECT")
    scene, collection = bpy.context.scene, bpy.data.collections.new("Rig")
    scene.collection.children.link(collection)
    link = armature
    while link:
        for user in list(link.users_collection):
            user.objects.unlink(link)
        collection.objects.link(link)
        link = link.parent
    layer = bpy.context.view_layer.layer_collection.children["Rig"]
    owner, name = {"locked": (armature, "hide_select"), "disabled": (armature, "hide_viewport"), "collection locked": (collection, "hide_select"),
        "collection disabled": (collection, "hide_viewport"), "collection hidden": (layer, "hide_viewport"), "collection excluded": (layer, "exclude")}[job["how"]]
    setattr(owner, name, True)


def artist_drivers(bpy, strata_blender, armature, job, Quaternion):
    """Four Python drivers, of which two move a joint; or simple ones, which Blender works out without Python."""
    text = "frame * 0.0001" if job["simple"] else "len(bpy.data.objects) * 0.01"
    look, unused = (bpy.data.objects.new(name, None) for name in ("Look At", "Unused"))
    for other in (look, unused):
        bpy.context.scene.collection.objects.link(other)
    armature.pose.bones["Head"].constraints.new("DAMPED_TRACK").target = look
    for owner, path in ((look, "location"), (armature.pose.bones["UpperArm.L"], "location"), (unused, "location")) if not job["harmless"] else ((unused, "location"),):
        driver = owner.driver_add(path, 0).driver
        driver.type, driver.expression = "SCRIPTED", text
    driver = bpy.data.materials[0].driver_add("metallic").driver
    driver.type, driver.expression = "SCRIPTED", text


def artist_skeleton(bpy, strata_blender, armature, job, Quaternion):
    bpy.context.view_layer.objects.active = armature
    bpy.ops.object.mode_set(mode="EDIT")
    bones = armature.data.edit_bones
    if job["change"] == "rename":
        bones["Head"].name = "Skull"
    elif job["change"] == "delete":
        bones.remove(bones["Torso"])
    elif job["change"] == "move":
        bones["LowerArm.L"].use_connect = False
        for child in bones["LowerArm.L"].children:
            child.use_connect = False
        bones["LowerArm.L"].head.x += 0.003
        bones["LowerArm.L"].tail.x += 0.003
    elif job["change"] == "turn":
        bones["Head"].roll += 0.1
    else:
        bones["Head"].use_connect = False
        bones["Head"].parent = bones["Hips"]
    bpy.ops.object.mode_set(mode="OBJECT")


def play_window(strata_session, strata_blender, armature, job):
    """What a script needs to play Strata and the person in the window's script: ask(request) as Strata does, turn(bone, angle), and
    places(bone, frames) of a bone's tip."""
    import bpy
    from mathutils import Quaternion
    path, stamps = os.path.join(job["folder"], "request.json"), iter(range(1, 1000))

    def ask(content):
        with open(path, "w", encoding="utf-8") as file:
            file.write(content if isinstance(content, str) else json.dumps(content))
        stamp = time.time_ns() + next(stamps) * 1000000  # Two equal ones may fall into one tick of the file system's clock
        os.utime(path, ns=(stamp, stamp))
        strata_session.poll()
        return dict(strata_session.Session.state)

    def turn(name, angle):
        bone = armature.pose.bones[name]
        bone.rotation_quaternion = bone.rotation_quaternion @ Quaternion((0, 0, 1), angle)

    def key(name, *paths):
        for channel in paths or ("location", "rotation_quaternion", "scale"):
            armature.pose.bones[name].keyframe_insert(channel, frame=bpy.context.scene.frame_current)

    def places(name, frames):
        scene, found = bpy.context.scene, []
        now = scene.frame_current
        for frame in frames:
            scene.frame_set(frame)
            found.append(armature.evaluated_get(bpy.context.evaluated_depsgraph_get()).pose.bones[name].tail.copy())
        scene.frame_set(now)
        return found
    return ask, turn, key, places


def artist_session(bpy, strata_blender, armature, job, Quaternion):
    """The window's script without a window: new clips, the clip and frame it opens at, Spread This Change with undo, requests, saving."""
    import strata_session
    strata_session.start()
    session, seen = strata_session.Session, {}
    ask, _, _, _ = play_window(strata_session, strata_blender, armature, job)
    clip = lambda: armature.animation_data.action
    seen["started"] = dict(session.state, shown=clip().name, frame=bpy.context.scene.frame_current, mode=bpy.context.mode)
    # A pose changed at one frame, neither keyed nor spread yet
    strata_session.show_clip(armature, bpy.data.actions["Walking"], 1)
    before = strata_session.read_curves(armature, clip())
    head = armature.pose.bones["Head"]
    head.rotation_quaternion = head.rotation_quaternion @ Quaternion((1, 0, 0), 0.5)
    seen["spread"] = list(bpy.ops.strata.spread_change(reach=4))
    after = strata_session.read_curves(armature, clip())

    def turns(a, b):
        path = 'pose.bones["Head"].rotation_quaternion'
        return [Quaternion([a[(path, i)][f] for i in range(4)]).normalized().rotation_difference(Quaternion([b[(path, i)][f] for i in range(4)]).normalized()).angle
            for f in range(24)]

    seen["turns"] = turns(before, after)
    seen["again"] = list(bpy.ops.strata.spread_change(reach=4))
    # What an undo leaves: the curves of before with the changed key. The button must find its way back to the earlier state.
    strata_session.set_keys(armature, clip(), {key: dict(values, **{}) if key[0] != 'pose.bones["Head"].rotation_quaternion' else
        {frame: after[key][frame] if frame == 1 else value for frame, value in values.items()} for key, values in before.items()})
    bpy.context.scene.frame_set(1)
    seen["afterUndo"] = list(bpy.ops.strata.spread_change(reach=4))
    seen["turnsAfterUndo"] = turns(before, strata_session.read_curves(armature, clip()))
    seen["asked"] = dict(ask({"id": 7, "clip": "Idle", "frame": 5}), shown=clip().name, frame=bpy.context.scene.frame_current)
    seen["askedWrongly"] = ask({"id": 8, "clip": "No Such Clip"})
    # An action nothing uses would not be saved
    mine = bpy.data.actions.new("Mine")
    strata_blender.assign(armature, mine)
    head.keyframe_insert("rotation_quaternion", frame=1)
    head.keyframe_insert("rotation_quaternion", frame=9)
    strata_blender.assign(armature, bpy.data.actions["Idle"])
    mine.use_fake_user = False
    bpy.context.scene.render.fps = 30
    ask({"id": 9, "rate": 24})
    seen["rate"] = strata_blender.get_rate(bpy.context.scene)
    bpy.ops.wm.save_mainfile()
    with open(strata_session.session_path("saved.json"), encoding="utf-8") as file:
        seen["opened"] = json.load(file)["opened"]
    print("\n" + RESULT + json.dumps(seen), flush=True)


def artist_spread(bpy, strata_blender, armature, job, Quaternion):
    """Spread This Change where a clip has no curves for the bone, and in new clips, which have keys only at their ends. Reports how far
    the bone's tip moved at each frame, as a share of the rig's size."""
    import strata_session
    strata_session.start()
    ask, turn, key, places = play_window(strata_session, strata_blender, armature, job)
    size, seen = strata_blender.get_size(armature), {}
    clip = lambda: armature.animation_data.action

    def change(name, bone, frames, pose, keyed, **options):
        before = places(bone, frames)
        pose()
        strata_session.touch()
        strata_session.poll()
        seen[name + "Warned"] = list(strata_session.Session.unkeyed)
        if keyed:
            key(keyed)
        alone = places(bone, frames) if keyed else None
        seen[name] = {"result": list(bpy.ops.strata.spread_change(**options)), "alone": alone and [(a - b).length / size for a, b in zip(alone, before)],
            "moved": [(a - b).length / size for a, b in zip(places(bone, frames), before)]}

    # Walking has no curves for the torso: its first key holds for the whole clip
    walk = list(range(24))
    strata_session.show_clip(armature, bpy.data.actions["Walking"], 10)
    change("torso", "Head", walk, lambda: turn("Torso", 0.5), "Torso", reach=4)
    # The same without the key, in another clip
    strata_session.show_clip(armature, bpy.data.actions["Running"], 8)
    change("torsoUnkeyed", "Head", list(range(17)), lambda: turn("Torso", 0.5), None, reach=4, keep_ends=False)
    # A new clip from a pose of Idle, which moves neither foot
    ask({"id": 1, "create": [{"name": "Strafe Left", "key": "StrafeLeft", "from": "Idle", "frames": 24}], "frame": 12})
    ends = [0, 6, 12, 18, 24]
    foot = armature.pose.bones["Foot.L"]
    change("foot", "Foot.L", ends, lambda: setattr(foot, "location", foot.location + foot.location.__class__((0, 0, 0.3 * size))), "Foot.L", reach=4)
    # Its first pose is its last one, as long as the ends are kept equal; the other pose changes back with the next one
    bpy.context.scene.frame_set(0)
    change("first", "Head", [0, 24], lambda: turn("Head", 0.6), "Head", reach=4)
    bpy.context.scene.frame_set(24)
    change("lastAlone", "Head", [0, 24], lambda: turn("Head", 0.6), "Head", reach=4, keep_ends=False)
    # Again after Ctrl+Z with another reach, at a clip's end
    strata_session.show_clip(armature, bpy.data.actions["Punch"], 0)
    before = strata_session.read_curves(armature, clip())
    turn("UpperArm.R", 0.5)
    key("UpperArm.R")
    changed = strata_session.read_curves(armature, clip())
    seen["narrow"] = list(bpy.ops.strata.spread_change(reach=1, keep_ends=False))
    strata_session.set_keys(armature, clip(), changed)
    bpy.context.scene.frame_set(0)
    seen["wider"] = list(bpy.ops.strata.spread_change(reach=4, keep_ends=False))
    path = 'pose.bones["UpperArm.R"].rotation_quaternion'
    after = strata_session.read_curves(armature, clip())
    seen["widerFrames"] = sorted({frame for index in range(4) for frame, value in after[(path, index)].items() if abs(value - before[(path, index)][frame]) > 1e-4})
    print("\n" + RESULT + json.dumps(seen), flush=True)


def artist_more(bpy, strata_blender, armature, job, Quaternion):
    """Strata and the person at once: keys and names that cross, a clip asked for twice, files held open, broken requests, what the panel
    says, another file."""
    import strata_session
    session, seen, folder = strata_session.Session, {}, job["folder"]
    # Written while Blender started: newer than the job, so it is for this window
    with open(os.path.join(folder, "request.json"), "w", encoding="utf-8") as file:
        json.dump({"id": 3, "clip": "Dance"}, file)
    early = time.time_ns() + 500000
    os.utime(os.path.join(folder, "request.json"), ns=(early, early))
    strata_session.start()
    ask, turn, key, _ = play_window(strata_session, strata_blender, armature, job)
    shown = lambda: armature.animation_data.action.name
    says = lambda: strata_session.describe_save()[0]

    def look():
        strata_session.touch()
        strata_session.poll()
        return says()

    strata_session.poll()
    seen["early"] = [session.state["answered"], shown()]
    seen["looked"] = look()  # At another clip: nothing to save

    count, create = len(bpy.data.actions), {"name": "Back", "key": "Back", "numbers": job["numbers"]}
    for number in (11, 12):
        state = ask({"id": number, "create": [create]})
        seen["made%d" % (number - 10)] = [len(bpy.data.actions) - count, state["answered"], state["problem"], state["created"], shown()]
    seen["new"] = look()
    seen["menu"] = [list(bpy.ops.strata.show_clip(clip="Dance")), shown()]

    # A renamed clip's key is another one's name
    bpy.data.actions["Walking"].name = "Stroll"
    bpy.data.actions["Idle"].name = "Walking"
    ask({"id": 13, "clip": "Walking"})
    seen["byKey"] = shown()
    seen["byName"] = ask({"id": 14, "clip": "Stroll"})["problem"]
    copy = bpy.data.actions["Stroll"].copy()
    copy.name = "A Copy"
    ask({"id": 15, "clip": "Walking", "action": "Stroll"})
    seen["original"] = shown()
    bpy.data.actions.remove(copy)

    # A body part is selected in Object Mode: the button leads back to the bones
    bpy.ops.object.mode_set(mode="OBJECT")
    armature.select_set(False)
    part = next(other for other in bpy.context.view_layer.objects if other.type == "MESH")
    part.select_set(True)
    bpy.context.view_layer.objects.active = part
    seen["posed"] = [list(bpy.ops.strata.pose_bones()), bpy.context.mode, bpy.context.view_layer.objects.active == armature]

    # Strata reads the files at the very moment they are written
    held = [open(strata_session.session_path(name), "rb") for name in ("state.json",)]
    asked = ask({"id": 16, "clip": "Dance"})
    for file in held:
        file.close()
    strata_session.poll()
    with open(strata_session.session_path("state.json"), encoding="utf-8") as file:
        seen["heldState"] = [asked["answered"], json.load(file)["answered"], sorted(session.unwritten)]
    bpy.ops.wm.save_mainfile()
    seen["saved"] = look()
    turn("Head", 0.4)
    seen["edited"] = [look(), list(session.unkeyed)]
    with open(strata_session.session_path("saved.json"), "rb") as file:
        bpy.ops.wm.save_mainfile()  # The pose has no key: it is not in the file, and the person is told
    seen["lost"] = session.notice
    key("Head")
    seen["keyed"] = [look(), list(session.unkeyed)]
    with open(strata_session.session_path("saved.json"), "rb") as file:
        bpy.ops.wm.save_mainfile()
    strata_session.poll()
    with open(strata_session.session_path("saved.json"), encoding="utf-8") as file:
        seen["heldSaved"] = json.load(file)["sha256"] == session.saved_hash == hash_of(job["file"])
    for sha, text in (("another save's", "no"), (session.saved_hash, "Strata took Dance.")):
        with open(os.path.join(folder, "taken.json"), "w", encoding="utf-8") as file:
            json.dump({"sha256": sha, "text": text}, file)
        strata_session.poll()
        seen.setdefault("taken", []).append(says())

    # Requests that are none leave the timer running
    seen["broken"] = []
    for broken in ("[]", "{\"id\": 17, \"cl"):
        ask(broken)
        for _ in range(strata_session.MOST_READS):
            seen["broken"].append(strata_session.poll())
        seen["broken"].append(session.state["problem"])
    seen["afterBroken"] = [ask({"id": 18, "clip": "Punch"})["answered"], shown()]

    os.remove(os.path.join(folder, "saved.json"))
    bpy.ops.wm.save_as_mainfile(filepath=job["other"], compress=True)
    seen["otherSaved"] = os.path.exists(os.path.join(folder, "saved.json"))
    seen["other"] = ask({"id": 19, "clip": "Idle"})
    print("\n" + RESULT + json.dumps(seen), flush=True)


def artist_window(bpy, strata_blender, armature, job, Quaternion):
    """A person in the window, with a mouse and keys of its own; answers after the last step and closes Blender."""
    import strata_session
    from bpy_extras import view3d_utils
    session, seen, texts = strata_session.Session, {}, []
    # What the panel says when Blender draws it, not what it would say
    draw, draw_text = strata_session.STRATA_PT_clips.draw, strata_session.draw_text

    def drawn(panel, context):
        texts.clear()
        draw(panel, context)

    strata_session.STRATA_PT_clips.draw = drawn
    strata_session.draw_text = lambda layout, context, text, icon="NONE": (texts.append(text), draw_text(layout, context, text, icon))
    strata_session.start()
    window = lambda: bpy.context.window_manager.windows[0]
    area = lambda kind="VIEW_3D": next(area for area in window().screen.areas if area.type == kind)
    region = lambda area, kind: next(region for region in area.regions if region.type == kind)

    def shoot(name):
        if job["shots"]:
            with bpy.context.temp_override(window=window()):
                bpy.ops.screen.screenshot(filepath=os.path.join(job["shots"], name + ".png"))

    def press(kind, at, **modifiers):
        x, y = (round(place) for place in at)
        window().event_simulate(type="MOUSEMOVE", value="NOTHING", x=x, y=y)
        yield 0.15
        window().event_simulate(type=kind, value="PRESS", x=x, y=y, **modifiers)
        yield 0.05
        window().event_simulate(type=kind, value="RELEASE", x=x, y=y, **modifiers)
        yield 0.4

    def place_of(name):
        """Where a bone's middle is in the window."""
        view, bone = area(), armature.pose.bones[name]
        inside = region(view, "WINDOW")
        at = view3d_utils.location_3d_to_region_2d(inside, view.spaces.active.region_3d, armature.matrix_world @ ((bone.head + bone.tail) / 2))
        return inside.x + at.x, inside.y + at.y

    def wait_for(name, right):
        """Waits up to five seconds for something the person sees."""
        for _ in range(50):
            if right():
                break
            yield 0.1
        seen[name] = [bool(right()), list(texts)]

    says = lambda text: any(text in line for line in texts)

    def play():
        yield 2.5
        view = area()
        yield from wait_for("tab", lambda: region(view, "UI").active_panel_category == "Strata" and texts)
        seen["view"] = view.spaces.active.region_3d.view_perspective
        timeline = region(area("DOPESHEET_EDITOR"), "WINDOW")
        seen["timeline"] = [timeline.view2d.region_to_view(x, 0)[0] for x in (0, timeline.width)] + [bpy.context.scene.frame_start, bpy.context.scene.frame_end]
        seen["selected"] = [other.name for other in bpy.context.view_layer.objects if other.select_get()] == [armature.name]
        shoot("1-opened")

        inside = region(view, "WINDOW")
        free = (inside.x + inside.width * 0.3, inside.y + inside.height * 0.25)
        foot, before = place_of("Foot.L"), armature.pose.bones["Foot.L"].location.copy()
        yield from press("LEFTMOUSE", foot)
        yield from press("G", foot)
        step = inside.height // 12
        window().event_simulate(type="MOUSEMOVE", value="NOTHING", x=round(foot[0] + step), y=round(foot[1] + step))
        yield 0.3
        yield from press("LEFTMOUSE", (foot[0] + step, foot[1] + step))
        seen["dragged"] = (armature.pose.bones["Foot.L"].location - before).length / strata_blender.get_size(armature)
        yield from wait_for("unkeyed", lambda: says("The pose of Foot.L has no key yet"))
        shoot("2-posed-without-a-key")
        yield from press("S", free, ctrl=True)
        yield from wait_for("lost", lambda: not session.notice and says("Saved. Strata takes"))
        yield 0.5
        shoot("3-saved-without-the-pose")
        yield from press("ESC", free)
        yield from press("I", free)
        yield from wait_for("keyed", lambda: says("Not saved yet") and not says("no key yet"))
        shoot("4-keyed")
        yield from press("S", free, ctrl=True)
        yield from wait_for("saved", lambda: says("Saved. Strata takes") and not bpy.data.is_dirty)
        shoot("5-saved")
        with open(os.path.join(job["folder"], "taken.json"), "w", encoding="utf-8") as file:
            json.dump({"sha256": hash_of(job["file"]), "text": "Strata took Walking."}, file)
        yield from wait_for("taken", lambda: says("Strata took Walking."))
        shoot("6-taken")

        # A bone the clip does not move: its key bends the whole clip until it is spread
        armature.pose.bones["Torso"].rotation_quaternion = Quaternion((0, 0, 1), 0.5)
        armature.pose.bones["Torso"].keyframe_insert("rotation_quaternion", frame=bpy.context.scene.frame_current)
        yield 0.5
        with bpy.context.temp_override(window=window(), area=view, region=region(view, "UI")):
            seen["spread"] = list(bpy.ops.strata.spread_change("INVOKE_DEFAULT", reach=4))
        yield 0.6
        shoot("7-torso-spread")
        with open(os.path.join(job["folder"], "request.json"), "w", encoding="utf-8") as file:
            json.dump({"id": 1, "clip": "Dance"}, file)
        yield from wait_for("switched", lambda: armature.animation_data.action.name == "Dance" and session.state["answered"] == 1)
        shoot("8-another-clip")

        # Object Mode with a body part selected, for which Ctrl+Tab does not offer Pose Mode
        with bpy.context.temp_override(window=window(), area=view, region=inside):
            bpy.ops.object.mode_set(mode="OBJECT")
        part = next(other for other in bpy.context.view_layer.objects if other.type == "MESH")
        armature.select_set(False)
        part.select_set(True)
        bpy.context.view_layer.objects.active = part
        yield from wait_for("objectMode", lambda: says("Bones are posed in Pose Mode."))
        shoot("9-object-mode")
        with bpy.context.temp_override(window=window(), area=view, region=region(view, "UI")):
            bpy.ops.strata.pose_bones("INVOKE_DEFAULT")
        seen["posing"] = armature.mode == "POSE" and bpy.context.view_layer.objects.active == armature

    running = play()

    def tick():
        try:
            return next(running)
        except StopIteration:
            pass
        except Exception:
            seen["error"] = traceback.format_exc()
        print("\n" + RESULT + json.dumps(seen), flush=True)
        bpy.ops.wm.quit_blender()

    bpy.app.timers.register(tick, first_interval=1.0)


def hash_of(path):
    import hashlib
    with open(path, "rb") as file:
        return hashlib.sha256(file.read()).hexdigest()


# --- Outside ---

class Failure(Exception):
    pass


def expect(condition, message):
    if not condition:
        raise Failure(message)


class Bench:
    """One Blender and one folder. The folder's name has a space and letters outside ASCII: people's do."""

    def __init__(self, blender, folder):
        self.blender = blender
        self.folder = os.path.join(folder, "Prüfung 検査 %d" % (len(os.listdir(folder)) + 1))
        os.makedirs(os.path.join(self.folder, "user"))
        self.seconds = {}

    def path(self, name):
        path = os.path.join(self.folder, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        return path

    def run(self, script, job, name, file=None, window=()):
        """Runs a script as Strata does; the result it printed, and the seconds. `window`: the arguments of a run in a window, which has the
        settings that keep_settings left in the bench's folder."""
        job_path, log_path = self.path(name + ".json"), self.path(name + ".log")
        with open(job_path, "w", encoding="utf-8") as output:
            json.dump(job, output, ensure_ascii=False)
        command = [self.blender, *(window or ["--background", "--factory-startup"]), "--disable-autoexec", "--offline-mode", "--python-exit-code", "1"]
        command += ([file] if file else []) + ["--python", script, "--", job_path]
        begun = time.perf_counter()
        with open(log_path, "wb") as log:
            done = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, timeout=300,
                env=dict(os.environ, BLENDER_USER_RESOURCES=os.path.join(self.folder, "user")))
        seconds = time.perf_counter() - begun
        with open(log_path, encoding="utf-8", errors="replace") as log:
            text = log.read()
        expect(done.returncode == 0, "%s ended with code %d:\n%s" % (name, done.returncode, text[-3000:]))
        results = [line for line in text.splitlines() if line.startswith(RESULT)]
        return (json.loads(results[-1][len(RESULT):]) if results else None), seconds

    def keep_settings(self, scale):
        """The settings of a person who used Blender before: without them it opens with questions over the window."""
        subprocess.run([self.blender, "--background", "--factory-startup", "--python-exit-code", "1", "--python-expr", "import bpy; view = bpy.context.preferences.view; "
            "view.ui_scale = %f; view.show_splash = False; bpy.ops.wm.save_userpref()" % scale], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            stdin=subprocess.DEVNULL, timeout=60, env=dict(os.environ, BLENDER_USER_RESOURCES=os.path.join(self.folder, "user")))

    def prepare(self, source, name, **more):
        job = {"source": source, "target": self.path(name + ".blend"), "export": {"folder": self.new_folder(name + "-first")}}
        result, self.seconds["prepare"] = self.run(os.path.join(SCRIPTS, "strata_prepare.py"), dict(job, **more), name)
        return result

    def export(self, source, name, **more):
        job = dict({"source": source, "folder": self.new_folder(name)}, **more)
        result, self.seconds["export"] = self.run(os.path.join(SCRIPTS, "strata_export.py"), job, name)
        return result

    def artist(self, act, source, name, **more):
        target = self.path(name + ".blend")
        return self.run(os.path.abspath(__file__), dict({"act": act, "source": source, "target": target}, **more), name + "-artist")[0], target

    def new_folder(self, name):
        folder = self.path(name)
        os.makedirs(folder)
        return folder


def joints_of(model):
    """The model's skeleton as Strata's import makes it: the skins' joints and everything above them."""
    wanted = set(model.joints)
    for joint in model.joints:
        wanted.update(model.ancestors(joint))
    for clip in model.clips:
        wanted.update(node for node, _ in clip.channels)
    return [{"name": model.names[node], "parent": model.names[model.parents[node]] if model.parents[node] is not None else "",
        "translation": model.rest[node][0], "rotation": model.rest[node][1], "scale": model.rest[node][2]} for node in model.order if node in wanted]


def known_of(result):
    return [{"key": clip["key"], "action": clip["action"], "fingerprint": clip["fingerprint"]} for clip in result["clips"]]


def numbers_of(model, clip, rate):
    """A clip as Strata would write it into a job."""
    joints = [joint["name"] for joint in joints_of(model)]
    nodes = model.named_nodes()
    pose = lambda at: {name: model.local(nodes[name], at) for name in joints if name in nodes and nodes[name] in model.joints}
    frames = round(clip.length * rate)
    return {"rest": pose(None), "frames": [[frame, pose(clip.pose(frame / rate))] for frame in range(frames + 1)], "cyclic": False}


def worst_clip(model, exported, wanted=None):
    """(share of the height, clip, joint) of the farthest joint of all exported clips against the model's own."""
    clips, worst, compared = {clip.name: clip for clip in model.clips}, (0.0, "", ""), 0
    for clip in exported["clips"]:
        if "file" not in clip or clip["key"] not in clips or (wanted and clip["key"] not in wanted):
            continue
        other = strata_gltf.Model(clip["file"])
        expect(len(other.clips) == 1 and os.path.getsize(clip["file"]) == clip["bytes"], "%s: not one clip in its file" % clip["key"])
        moments = round(clips[clip["key"]].length * exported["rate"]) + 1
        if not all(clips[clip["key"]].is_keyed(frame / exported["rate"]) for frame in range(moments)):
            continue  # Its keys stand between the file's frames: sampling it at them changes it
        difference = strata_rules.compare_clips(model, clips[clip["key"]], other, other.clips[0], moments)
        expect(difference["length"] < 0.0005, "%s is %.4f seconds longer or shorter" % (clip["key"], difference["length"]))
        worst, compared = max(worst, (difference["place"], clip["key"], difference["joint"])), compared + 1
    return worst, compared


def change_times(source, target, change, wanted=None):
    """The robot with other key times, patched in place: change(seconds) of every clip, or of the one called `wanted`."""
    model = strata_gltf.Model(source)
    with open(source, "rb") as file:
        data = bytearray(file.read())
    length = struct.unpack_from("<I", data, 12)[0]
    binary = 20 + length + 8
    of = lambda names: {sampler["input"] for animation in model.json["animations"] if names(animation["name"]) for sampler in animation["samplers"]}
    inputs = of(lambda name: wanted in (None, name))
    expect(inputs and not (wanted and inputs & of(lambda name: name != wanted)), "%s shares its key times with another clip" % wanted)
    for index in inputs:
        accessor = model.json["accessors"][index]
        view = model.json["bufferViews"][accessor["bufferView"]]
        for k in range(accessor["count"]):
            offset = binary + view.get("byteOffset", 0) + accessor.get("byteOffset", 0) + k * view.get("byteStride", 4)
            struct.pack_into("<f", data, offset, change(struct.unpack_from("<f", data, offset)[0]))
    with open(target, "wb") as file:
        file.write(data)


# --- The cases. Each gets the bench, the robot, its prepared file's result, and returns what it measured in words. ---

def case_round_trip(bench, model, prepared):
    """Every clip comes back; body parts stand in place (strata_prepare.py refuses otherwise); the leg controls stay on."""
    worst, compared = worst_clip(model, prepared["export"])
    units = worst[0] * model.height()
    expect(compared == len(model.clips) and units <= TOLERANCE_UNITS, "%d clips, %s off by %.4f units at %s" % (compared, worst[1], units, worst[2]))
    expect(sorted(prepared["legs"]) == ["LowerLeg.L", "LowerLeg.R"] and prepared["autoIK"], "legs %s" % prepared["legs"])
    return "%d clips within %.4f units (%s, %s), %.1f s for the .blend and all clips" % (compared, units, worst[1], worst[2], bench.seconds["prepare"])


def case_parts(bench, model, prepared):
    """The rigid body parts of the .blend stand where the model has them: exported with their meshes and compared."""
    _, target = bench.artist("export_parts", prepared["file"], "parts", save=False)
    other = strata_gltf.Model(target[:-6] + ".glb")
    parts = {(model.names[model.parents[node]], model.names[node]): node for node in range(len(model.nodes))
        if "mesh" in model.nodes[node] and model.parents[node] in model.joints}
    others = {(other.names[other.parents[node]], other.names[node].split(".0")[0]): node for node in range(len(other.nodes))
        if "mesh" in other.nodes[node] and other.parents[node] is not None}
    places, other_places = model.places(), other.places()
    found = [(math.dist(places[node], other_places[others[key]]), key[1]) for key, node in parts.items() if key in others]
    expect(len(found) == len(parts) and found, "%d of %d parts found" % (len(found), len(parts)))
    expect(max(found)[0] <= TOLERANCE_UNITS, "%s stands %.3f units away" % (max(found)[1], max(found)[0]))
    return "%d parts within %.5f units" % (len(found), max(found)[0])


def artist_export_parts(bpy, strata_blender, armature, job, Quaternion):
    selected = [other.name for other in bpy.context.view_layer.objects if other.select_get()]
    if selected != [armature.name] or bpy.context.view_layer.objects.active != armature:
        raise RuntimeError("The .blend opens with %s selected, which Blender outlines" % selected)
    strata_blender.assign(armature, None)
    bpy.ops.export_scene.gltf(filepath=job["target"][:-6] + ".glb", export_format="GLB", export_animations=False)


def case_nothing_changed(bench, model, prepared):
    """A save without a change exports nothing."""
    _, target = bench.artist("nothing", prepared["file"], "same")
    result = bench.export(target, "same", known=known_of(prepared["export"]), rate=prepared["rate"], joints=joints_of(model))
    expect(not any(clip["changed"] for clip in result["clips"]), "changed: %s" % [c["action"] for c in result["clips"] if c["changed"]])
    return "none of %d clips, %.1f s" % (len(result["clips"]), bench.seconds["export"])


def case_shipped_clips(bench, model, prepared):
    """The sample's own steps, which lie beside the robot: a file made of them, as Strata makes one that is not there yet, holds them as they
    play, and a first save finds nothing changed. Else the person is asked about clips nobody touched."""
    folder = bench.new_folder("shipped-clips")
    with open(ROBOT + ".stkeys", "rb") as file:
        data = file.read()
    magic, _, length, _ = struct.unpack_from("<4sIII", data)
    expect(magic == b"STKY", "no file of clips lies beside the robot")
    nodes, shipped, create = model.named_nodes(), {}, []
    for clip in json.loads(data[16:16 + length].decode("utf-8"))["Clips"]:
        if clip["Origin"] != "Blender":
            continue
        path = os.path.join(folder, clip["Key"] + ".glb")
        with open(path, "wb") as file:
            file.write(data[16 + length + clip["Keys"]["Offset"]:][:clip["Keys"]["Size"]])
        keys = strata_gltf.Model(path)
        shipped[clip["Key"]] = strata_gltf.Clip(clip["Name"], {(nodes[keys.names[node]], what): channel for (node, what), channel in keys.clips[0].channels.items()})
        create.append({"name": clip["Action"], "key": clip["Key"],
            "numbers": dict(numbers_of(model, shipped[clip["Key"]], prepared["rate"]), cyclic=True)})  # Steps repeat
    expect(create, "none of the robot's clips is from Blender")
    with_clips = bench.prepare(ROBOT, "shipped", create=create)
    expect("refused" not in with_clips, with_clips.get("refused"))
    worst = (0.0, "", "")
    for clip in with_clips["export"]["clips"]:
        if clip["key"] in shipped:
            other = strata_gltf.Model(clip["file"])
            difference = strata_rules.compare_clips(model, shipped[clip["key"]], other, other.clips[0], round(shipped[clip["key"]].length * with_clips["rate"]) + 1)
            worst = max(worst, (difference["place"] * model.height(), clip["key"], difference["joint"]))
    expect(worst[0] <= TOLERANCE_UNITS, "%s off by %.4f units at %s" % (worst[1], worst[0], worst[2]))
    _, target = bench.artist("nothing", with_clips["file"], "shipped-saved")
    result = bench.export(target, "shipped-export", known=known_of(with_clips["export"]), rate=with_clips["rate"], joints=joints_of(model))
    expect(len(result["clips"]) == len(model.clips) + len(create), "%d clips" % len(result["clips"]))
    expect(not any(clip["changed"] for clip in result["clips"]), "changed: %s" % [clip["action"] for clip in result["clips"] if clip["changed"]])
    return "%s within %.4f units, and none of %d clips changed" % (" and ".join(sorted(shipped)), worst[0], len(result["clips"]))


def case_edits(bench, model, prepared):
    """Exactly the changed clips are exported, with the keys they carry."""
    _, target = bench.artist("edits", prepared["file"], "edits")
    result = bench.export(target, "edits", known=known_of(prepared["export"]), rate=prepared["rate"], joints=joints_of(model))
    changed = {clip["action"]: clip["key"] for clip in result["clips"] if "file" in clip}
    expect(changed == {"Stroll": "Walking", "Idle Tired": "Idle", "Nod": ""}, "changed: %s" % changed)
    expect([(entry["action"], len(entry["fingerprint"])) for entry in result["wholeObject"]] == [("Slide", 32)], "whole object: %s" % result["wholeObject"])
    nod = next(clip for clip in result["clips"] if clip["action"] == "Nod")
    length = strata_gltf.Model(nod["file"]).clips[0].length
    expect(abs(length - 0.5) < 0.001, "Nod is %.3f s long" % length)
    return "a renamed edit, a copy and a new clip, %.1f s" % bench.seconds["export"]


def case_controls(bench, model, prepared):
    """A root that does not deform still arrives, and a control bone that moves nothing changes nothing."""
    _, target = bench.artist("controls", prepared["file"], "controls")
    result = bench.export(target, "controls", known=known_of(prepared["export"]), rate=prepared["rate"], joints=joints_of(model))
    expect([clip["action"] for clip in result["clips"] if clip["changed"]] == ["Step"], "changed: %s" % [c["action"] for c in result["clips"] if c["changed"]])
    step = strata_gltf.Model(next(clip for clip in result["clips"] if clip["changed"])["file"])
    channel = next(c for (node, path), c in step.clips[0].channels.items() if step.names[node] == "Bone" and path == "translation")
    travel = math.dist(channel.values[0], channel.values[-1])
    expect(abs(travel - 0.02) < 1e-4 and abs(step.clips[0].length - 1) < 1e-3, "travelled %.4f in %.3f s" % (travel, step.clips[0].length))
    everything = bench.export(target, "controls-all", all=True, rate=prepared["rate"], joints=joints_of(model))
    worst, compared = worst_clip(model, everything)
    expect(compared == len(model.clips) and worst[0] * model.height() <= TOLERANCE_UNITS, "%s off by %.4f" % (worst[1], worst[0] * model.height()))
    return "the root's travel exact, %d other clips within %.4f units" % (compared, worst[0] * model.height())


def case_rate(bench, model, prepared):
    """Another frame rate in the file is told, and by itself changes no clip."""
    _, target = bench.artist("rate", prepared["file"], "rate")
    result = bench.export(target, "rate", known=known_of(prepared["export"]), rate=prepared["rate"], joints=joints_of(model))
    expect(result["fileRate"] == 30 and result["rate"] == 24 and not any(clip["changed"] for clip in result["clips"]), "%s" % result["fileRate"])
    taken = bench.export(target, "rate-taken", rate=30, actions=["Walking"])
    walking = strata_gltf.Model(next(clip for clip in taken["clips"] if "file" in clip)["file"]).clips[0].length
    own = next(clip for clip in model.clips if clip.name == "Walking").length
    expect(abs(walking - own * 24 / 30) < 1e-3, "%.3f s instead of %.3f" % (walking, own * 24 / 30))
    return "told (30 instead of 24), no clip changed; taken at 30, Walking lasts %.3f instead of %.3f s" % (walking, own)


def case_uneven_rate(bench, model, prepared):
    """A film rate of 24000/1001."""
    source = bench.path("uneven.glb")
    change_times(ROBOT, source, lambda time: time * 1.001)  # 24000/1001 frames a second
    uneven = strata_gltf.Model(source)
    result = bench.prepare(source, "uneven")
    worst, compared = worst_clip(uneven, result["export"])
    expect(result["wholeFrames"] and abs(result["rate"] - 23.976) < 0.001 and abs(result["export"]["fileRate"] - result["rate"]) < 1e-3, "rate %s" % result["rate"])
    expect(compared == len(uneven.clips) and worst[0] * uneven.height() <= TOLERANCE_UNITS, "%s off by %.4f" % (worst[1], worst[0] * uneven.height()))
    return "%d clips at %.3f frames a second within %.4f units" % (compared, result["rate"], worst[0] * uneven.height())


def case_late_clip(bench, model, prepared):
    """A clip whose first key comes a frame late keeps its length: it stands still until then."""
    source = bench.path("late.glb")
    change_times(ROBOT, source, lambda time: time + 1 / 24, "Walking")
    late = strata_gltf.Model(source)
    expect(next(clip for clip in late.clips if clip.name == "Walking").start > 0.04, "the clip was not moved")
    result = bench.prepare(source, "late")
    expect("refused" not in result, result.get("refused"))
    worst, compared = worst_clip(late, result["export"])
    expect(compared == len(late.clips) and worst[0] * late.height() <= TOLERANCE_UNITS, "%d clips, %s off by %.4f" % (compared, worst[1], worst[0] * late.height()))
    return "%d clips within %.4f units" % (compared, worst[0] * late.height())


def case_muted(bench, model, prepared):
    """What a person left switched on in the file, an NLA track and the rest position, is not in the clips."""
    _, target = bench.artist("mute", prepared["file"], "mute")
    result = bench.export(target, "mute", rate=24, joints=joints_of(model), all=True)
    worst, compared = worst_clip(model, result)
    expect(compared == len(model.clips) and worst[0] * model.height() <= TOLERANCE_UNITS, "%d clips, %s off by %.4f" % (compared, worst[1], worst[0] * model.height()))
    return "%d clips within %.4f units" % (compared, worst[0] * model.height())


def case_hidden(bench, model, prepared):
    """A rig that is locked or hidden, itself or its collection, exports as always."""
    hidden = ("locked", "disabled", "collection locked", "collection disabled", "collection hidden", "collection excluded")
    worst = 0.0
    for how in hidden:
        name = "hidden-" + how.replace(" ", "-")
        _, target = bench.artist("hidden", prepared["file"], name, how=how)
        result = bench.export(target, name, rate=24, joints=joints_of(model), actions=["Walking"])
        expect("clips" in result, "%s: %s" % (how, result.get("refused")))
        off, compared = worst_clip(model, result)
        worst = max(worst, off[0] * model.height())
        expect(compared == 1 and worst <= TOLERANCE_UNITS, "%s: %d clips, off by %.4f" % (how, compared, worst))
    return "%d ways within %.4f units" % (len(hidden), worst)


def case_runs_nothing(bench, model, prepared):
    """Neither a job nor the window's script lets a file run its own Python."""
    marker = bench.path("marker")
    _, target = bench.artist("evil", prepared["file"], "evil", marker=marker)
    left = lambda: [os.path.basename(path) for path in (marker, marker + ".driver") if os.path.exists(path)]
    for path in (marker, marker + ".driver"):
        if os.path.exists(path):
            os.remove(path)  # Written while the file was made
    result = bench.export(target, "evil", rate=24, joints=joints_of(model), actions=["Idle"])
    expect("clips" in result and not left(), "the export ran %s %s" % (left(), result.get("refused")))
    job = {"act": "take_numbers", "open": False, "save": False, "file": target, "folder": bench.new_folder("evil-session"), "model": "Robot", "clip": "Idle"}
    seen, _ = bench.run(os.path.abspath(__file__), job, "evil-window", file=target)
    expect(seen["shown"] == "Idle" and not left(), "the window ran %s" % left())
    return "neither its script nor its driver"


def case_angles(bench, model, prepared):
    """Numbers become curves of bones that turn by angles, not by quaternions."""
    walking, said = next(clip for clip in model.clips if clip.name == "Walking"), []
    for mode in ("XYZ", "AXIS_ANGLE"):
        _, target = bench.artist("euler", prepared["file"], "euler-" + mode, mode=mode, bones=["Head", "UpperArm.L", "UpperLeg.L", "Hips"],
            numbers=numbers_of(model, walking, 24))
        result = bench.export(target, "euler-" + mode, rate=24, joints=joints_of(model), actions=["Drafted"])
        other = strata_gltf.Model(next(clip for clip in result["clips"] if "file" in clip)["file"])
        difference = strata_rules.compare_clips(model, walking, other, other.clips[0], 24)
        expect(difference["place"] * model.height() <= TOLERANCE_UNITS and difference["turn"] < 0.5, "%s: %s" % (mode, difference))
        said.append("%s %.4f units" % (mode, difference["place"] * model.height()))
    return ", ".join(said)


def case_leg_off(bench, model, prepared):
    """One leg control switched off: the clips count as changed and are the same."""
    _, target = bench.artist("leg_off", prepared["file"], "leg")
    result = bench.export(target, "leg", known=known_of(prepared["export"]), rate=prepared["rate"], joints=joints_of(model))
    worst, compared = worst_clip(model, result)
    expect(compared == len(model.clips) and worst[0] * model.height() <= TOLERANCE_UNITS, "%d clips, %s off by %.4f" % (compared, worst[1], worst[0] * model.height()))
    return "%d clips within %.4f units" % (compared, worst[0] * model.height())


def case_numbers(bench, model, prepared):
    """A clip goes in as numbers and comes back the same: the whole Walking under another name, into the open window."""
    walking = next(clip for clip in model.clips if clip.name == "Walking")
    numbers = numbers_of(model, walking, prepared["rate"])
    numbers["frames"][0][1]["No Such Joint"] = [[0, 0, 0], [0, 0, 0, 1], [1, 1, 1]]
    folder = bench.new_folder("numbers-session")
    source = shutil.copy(prepared["file"], bench.path("numbers.blend"))
    session = {"act": "take_numbers", "open": False, "save": False, "source": source, "file": source, "folder": folder, "model": "Robot",
        "create": [{"name": "Drafted", "key": "Drafted", "numbers": numbers}], "clip": "Drafted", "frame": 3}
    seen, _ = bench.run(os.path.abspath(__file__), session, "numbers-window", file=source)
    expect(seen["shown"] == "Drafted" and seen["frame"] == 3 and seen["problem"] == "" and seen["leftOut"] == ["No Such Joint"], "%s" % seen)
    result = bench.export(source, "numbers", known=known_of(prepared["export"]), rate=prepared["rate"], joints=joints_of(model))
    changed = [clip for clip in result["clips"] if clip["changed"]]
    expect([clip["key"] for clip in changed] == ["Drafted"], "changed: %s" % [clip["action"] for clip in changed])
    other = strata_gltf.Model(changed[0]["file"])
    difference = strata_rules.compare_clips(model, walking, other, other.clips[0], 24)
    expect(difference["place"] * model.height() <= TOLERANCE_UNITS, "off by %.4f units at %s" % (difference["place"] * model.height(), difference["joint"]))
    return "back within %.4f units and %.2f degrees" % (difference["place"] * model.height(), difference["turn"])


def artist_take_numbers(bpy, strata_blender, armature, job, Quaternion):
    import strata_session
    strata_session.start()
    seen = dict(strata_session.Session.state, shown=armature.animation_data.action.name, frame=bpy.context.scene.frame_current)
    strata_session.poll()
    bpy.ops.wm.save_mainfile()
    print("\n" + RESULT + json.dumps(seen), flush=True)


def case_deleted(bench, model, prepared):
    """The .blend is gone while Strata has clips of it: the reason is told, and a new one holds the kept clips, an edited one too."""
    result = bench.export(bench.path("gone.blend"), "gone", rate=24)
    expect("refused" in result, "exported a file that is not there")
    damaged = bench.path("damaged.blend")
    with open(prepared["file"], "rb") as file, open(damaged, "wb") as half:
        half.write(file.read()[:20000])
    expect("refused" in bench.export(damaged, "damaged-export", rate=24), "exported half a file")
    clips = {clip.name: clip for clip in model.clips}
    kept = [{"name": "Strafe Left", "key": "StrafeLeft", "numbers": numbers_of(model, clips["Running"], 24)},
        {"name": "Walking", "key": "Walking", "numbers": numbers_of(model, clips["Idle"], 24)}]
    again = bench.prepare(ROBOT, "again", create=kept)
    actions = {clip["key"]: clip for clip in again["export"]["clips"]}
    expect(len(actions) == len(model.clips) + 1 and actions["StrafeLeft"]["action"] == "Strafe Left" and actions["Walking"]["action"] == "Walking", "%s" % sorted(actions))
    worst = 0.0
    for key, own in (("StrafeLeft", "Running"), ("Walking", "Idle")):
        other = strata_gltf.Model(actions[key]["file"])
        worst = max(worst, strata_rules.compare_clips(model, clips[own], other, other.clips[0], 40)["place"] * model.height())
    expect(worst <= TOLERANCE_UNITS, "kept clips off by %.4f units" % worst)
    return "made again with 2 kept clips within %.4f units" % worst


def case_crossed_names(bench, model, prepared):
    """A lost .blend is made again when one kept clip is called like another one's key, whichever comes first."""
    clips = {clip.name: clip for clip in model.clips}
    kept = [{"name": "Walking", "key": "Walking 2", "numbers": numbers_of(model, clips["Dance"], 24)},
        {"name": "Stroll", "key": "Walking", "numbers": numbers_of(model, clips["Idle"], 24)}]
    for name, create in (("crossed", kept), ("crossed-back", kept[::-1])):
        again = bench.prepare(ROBOT, name, create=create)
        actions = {clip["key"]: clip for clip in again["export"]["clips"]}
        expect(len(actions) == len(model.clips) + 1 and actions["Walking 2"]["action"] == "Walking" and actions["Walking"]["action"] == "Stroll",
            "%s" % {key: clip["action"] for key, clip in actions.items()})
        for key, own in (("Walking 2", "Dance"), ("Walking", "Idle")):
            other = strata_gltf.Model(actions[key]["file"])
            off = strata_rules.compare_clips(model, clips[own], other, other.clips[0], 40)["place"] * model.height()
            expect(off <= TOLERANCE_UNITS, "%s is not %s: off by %.4f units" % (key, own, off))
    return "both clips there, in either order"


def case_damaged_model(bench, model, prepared):
    source = bench.path("damaged.glb")
    with open(ROBOT, "rb") as file, open(source, "wb") as half:
        half.write(file.read()[:3000])
    refused = bench.prepare(source, "damaged-model").get("refused", "")
    expect("cannot be read" in refused, refused or "not refused")
    return "told: %s" % refused


def case_drivers(bench, model, prepared):
    """Python drivers that move a joint are named and refused; others and simple expressions are not."""
    joints = joints_of(model)
    _, target = bench.artist("drivers", prepared["file"], "drivers", simple=False, harmless=False)
    refused = bench.export(target, "drivers", rate=24, joints=joints).get("refused", "")
    expect("location of Look At" in refused and "location of UpperArm.L" in refused and "Unused" not in refused and "metallic" not in refused, refused or "not refused")
    for name, options in (("simple", {"simple": True, "harmless": False}), ("harmless", {"simple": False, "harmless": True})):
        _, target = bench.artist("drivers", prepared["file"], "drivers-" + name, **options)
        result = bench.export(target, "drivers-" + name, rate=24, joints=joints, actions=["Idle"])
        expect("clips" in result, "%s: %s" % (name, result.get("refused")))
    return "the two that matter named, two others left alone"


def case_skeleton(bench, model, prepared):
    """A renamed, deleted, moved or rehung bone is told instead of exported."""
    words = {"rename": "no bone named Head", "delete": "no bone named Torso", "move": "elsewhere in the rest pose", "turn": "Head stands elsewhere",
        "hang": "Head hangs from Hips"}
    for change, word in words.items():
        _, target = bench.artist("skeleton", prepared["file"], "skeleton-" + change, change=change)
        refused = bench.export(target, "skeleton-" + change, rate=24, joints=joints_of(model), actions=["Idle"]).get("refused", "")
        expect(word in refused, "%s: %s" % (change, refused or "not refused"))
    return "%d changes told" % len(words)


def artist_import(bpy, strata_blender, armature, job, Quaternion):
    """A person's own file: File > Import with nothing changed, and one clip of theirs that keys two joints from frame 1."""
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.gltf(filepath=job["model"])
    armature = strata_blender.find_armature()
    action = bpy.data.actions.new("Mine")
    action.use_fake_user = True
    armature.animation_data_create()
    strata_blender.assign(armature, action)
    for frame, angle in ((1, 0.0), (13, 0.6), (25, 0.0)):
        for name in ("UpperArm.L", "Head"):
            bone = armature.pose.bones[name]
            bone.rotation_mode = "QUATERNION"
            bone.rotation_quaternion = Quaternion((1, 0, 0), angle)
            bone.keyframe_insert("rotation_quaternion", frame=frame)


def case_other_rest(bench, model, prepared):
    """Blender's importer puts the bones where the skin was bound (Guess Original Bind Pose is on by default). Such a file is refused, and
    exports as the model moves when it is asked for: what a clip does not key stands where the model's joints rest."""
    _, target = bench.artist("import", prepared["file"], "imported", model=ROBOT)
    joints = joints_of(model)
    refused = bench.export(target, "imported-refused", rate=24, joints=joints).get("refused", "")
    expect("elsewhere in the rest pose" in refused, refused or "not refused")
    result = bench.export(target, "imported", rate=24, joints=joints, otherRest=True)
    expect("elsewhere in the rest pose" in result.get("restsElsewhere", ""), "%s" % result.get("refused"))
    for clip in result["clips"]:
        clip["key"] = clip["action"]
    worst, compared = worst_clip(model, result)
    expect(compared >= len(model.clips) - 1 and worst[0] * model.height() <= TOLERANCE_UNITS, "%s: %s off by %.4f units, %d compared" % (worst[1:] + (worst[0] * model.height(), compared)))
    mine = strata_gltf.Model(next(clip["file"] for clip in result["clips"] if clip["action"] == "Mine"))
    nodes, own = mine.named_nodes(), model.named_nodes()
    pose = mine.clips[0].pose(0.5)
    for joint in joints:
        if joint["name"] in ("UpperArm.L", "Head") or joint["name"] not in nodes or own[joint["name"]] not in model.joints:
            continue
        stands, rests = mine.local(nodes[joint["name"]], pose), model.rest[own[joint["name"]]]
        expect(math.dist(stands[0], rests[0]) < 1e-3 and strata_rules.degrees_between(stands[1], rests[1]) < 0.1, "%s stands at %s instead of %s" % (joint["name"], stands, rests))
    return "%d clips within %.4f units, and a new one with two keyed joints" % (compared, worst[0] * model.height())


def artist_through(bpy, strata_blender, armature, job, Quaternion):
    """File > Import and File > Export with the settings Blender starts with, except those of `import`."""
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.gltf(filepath=job["model"], **job.get("import", {}))
    bpy.ops.export_scene.gltf(filepath=job["target"][:-6] + ".glb", export_format="GLB")


def case_names(bench, model, prepared):
    """Strata finds the parts of a file that was exported over by their names (PartNumbers): Blender numbers those that share one in the order of
    the file (Leaf, Leaf.001, Leaf.002), and strips nothing but the extension from an image's."""
    names, sizes = ["Torso", "Leaf", "Leaf", "Hand", "Leaf"], {}
    chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    images = ["Material.001_baseColor.png", "Wood.Normal.png"]
    for shade, image in enumerate(images):
        with open(bench.path("names/" + image), "wb") as file:
            file.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(bytes([0, 90 * shade, 80, 80])))
                + chunk(b"IEND", b""))
    corners = [struct.pack("<9f", 0, 0, 0, part + 1, 0, 0, 0, part + 1, 0) for part in range(len(names))]
    document = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": list(range(len(names)))}],
        "nodes": [{"name": name, "mesh": part, "translation": [part, 0, 0]} for part, name in enumerate(names)],
        "meshes": [{"name": name, "primitives": [{"attributes": {"POSITION": part}, "material": part % 2}]} for part, name in enumerate(names)],
        "materials": [{"name": "Grey", "pbrMetallicRoughness": {"baseColorTexture": {"index": index}}} for index in range(2)],
        "textures": [{"source": index} for index in range(2)], "images": [{"uri": image} for image in images],
        "accessors": [{"bufferView": 0, "byteOffset": 36 * part, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [part + 1, part + 1, 0]}
            for part in range(len(names))], "bufferViews": [{"buffer": 0, "byteLength": 36 * len(names)}], "buffers": [{"byteLength": 36 * len(names), "uri": "names.bin"}]}
    with open(bench.path("names/names.bin"), "wb") as file:
        file.write(b"".join(corners))
    with open(bench.path("names/names.gltf"), "w", encoding="utf-8") as file:
        json.dump(document, file)
    _, target = bench.artist("through", prepared["file"], "names-through", model=bench.path("names/names.gltf"), save=False)
    other = strata_gltf.Model(target[:-6] + ".glb").json
    size = lambda mesh: round(other["accessors"][mesh["primitives"][0]["attributes"]["POSITION"]]["max"][0])
    wanted = {"Torso": 1, "Leaf": 2, "Leaf.001": 3, "Hand": 4, "Leaf.002": 5}
    found = {mesh["name"]: size(mesh) for mesh in other["meshes"]}
    expect(found == wanted, "meshes %s" % found)
    found = {node["name"]: round(node.get("translation", [0])[0]) + 1 for node in other["nodes"]}
    expect(found == wanted, "nodes %s" % found)
    expect(sorted(material["name"] for material in other["materials"]) == ["Grey", "Grey.001"], "materials %s" % other["materials"])
    expect(sorted(image["name"] for image in other["images"]) == ["Material.001_baseColor", "Wood.Normal"], "images %s" % other["images"])
    return "copies in the file's order, image names with their dots"


def case_rest_pose(bench, model, prepared):
    """The robot exported over itself: its joints come back elsewhere in the rest pose (which Strata warns of, RestPoseCheck), and where they
    were when Guess Original Bind Pose is off. Its parts keep their names either way."""
    farthest, own = {}, model.places()
    named = {name: node for name, node in model.named_nodes().items() if node in model.joints}
    for name, options in (("guessed", {}), ("kept", {"guess_original_bind_pose": False})):
        _, target = bench.artist("through", prepared["file"], "rest-" + name, model=ROBOT, save=False, **{"import": options})
        other = strata_gltf.Model(target[:-6] + ".glb")
        places, nodes = other.places(), other.named_nodes()
        expect(all(joint in nodes for joint in named), "joints are missing: %s" % sorted(set(named) - set(nodes)))
        farthest[name] = max(math.dist(own[node], places[nodes[joint]]) for joint, node in named.items()) / model.height()
        missing = {mesh["name"] for mesh in model.json["meshes"]} - {mesh["name"] for mesh in other.json["meshes"]}
        expect(not missing, "meshes without their names: %s" % sorted(missing))
    expect(farthest["guessed"] > 0.05 and farthest["kept"] < 0.001, "%s" % farthest)
    return "joints up to %.2f of the height away with the import's guess, %.5f without" % (farthest["guessed"], farthest["kept"])


def case_without_bones(bench, model, prepared):
    refused = bench.prepare(CHEST, "chest").get("refused", "")
    expect("no bones" in refused, refused or "not refused")
    return "told: %s" % refused


def case_other_animal(bench, model, prepared):
    """A skinned animal with a texture and no legs to recognise."""
    fox = strata_gltf.Model(FOX)
    result = bench.prepare(FOX, "fox")
    worst, compared = worst_clip(fox, result["export"])
    # Its Run has keys at 20.8, 21.8 and so on: told, and left out of the comparison.
    expect(result["rate"] == 24 and not result["wholeFrames"] and len(result["export"]["clips"]) == 3, "rate %s" % result["rate"])
    expect(compared == 2 and worst[0] <= TOLERANCE_SHARE, "%s off by %.4f of the height" % (worst[1], worst[0]))
    return "%d clips within %.5f of the height, rate %g, keys between frames told" % (compared, worst[0], result["rate"])


def case_session(bench, model, prepared):
    """The window's script without its window."""
    source, folder = shutil.copy(prepared["file"], bench.path("session.blend")), bench.new_folder("session")
    job = {"act": "session", "open": False, "save": False, "source": source, "file": source, "folder": folder, "model": "Robot",
        "create": [{"name": "Strafe Left", "key": "StrafeLeft", "from": "Idle", "frames": 24}], "clip": "StrafeLeft"}
    seen, _ = bench.run(os.path.abspath(__file__), job, "session-window", file=source)
    started, asked, wrongly = seen["started"], seen["asked"], seen["askedWrongly"]
    expect(started["shown"] == "Strafe Left" and started["mode"] == "POSE" and started["created"] == {"StrafeLeft": "Strafe Left"}, "%s" % started)
    expect(asked["answered"] == 7 and asked["shown"] == "Idle" and asked["frame"] == 5 and not asked["problem"], "%s" % asked)
    expect(seen["rate"] == 24, "the scene did not go back to 24 frames a second: %s" % seen["rate"])
    expect({"Walking", "Idle"} <= set(seen["opened"]) and "Dance" not in seen["opened"], "the clips the window showed: %s" % seen["opened"])
    expect(wrongly["answered"] == 8 and "No Such Clip" in wrongly["problem"], "%s" % wrongly)
    turns = seen["turns"]
    # Frame 1 is changed; Walking is a loop of 23 frames, so the change reaches round its end
    expect(seen["spread"] == ["FINISHED"] and abs(turns[1] - 0.5) < 1e-3 and turns[2] > turns[3] > turns[4] > turns[5] > 0.01 and turns[6] < 1e-3, "%s" % turns)
    expect(abs(turns[0] - turns[23]) < 1e-3 and turns[22] > turns[21] > 0.01 and turns[19] < 1e-3, "%s" % turns)
    expect(seen["again"] == ["CANCELLED"], "spread twice")
    expect(seen["afterUndo"] == ["FINISHED"] and all(abs(a - b) < 1e-3 for a, b in zip(turns, seen["turnsAfterUndo"])), "%s" % seen["turnsAfterUndo"])
    with open(os.path.join(folder, "saved.json"), encoding="utf-8") as file:
        saved = json.load(file)
    import hashlib
    with open(source, "rb") as file:
        expect(hashlib.sha256(file.read()).hexdigest() == saved["sha256"], "the hash is not the saved file's")
    expect(not os.path.exists(os.path.join(folder, "state.json")), "state.json was left behind")
    result = bench.export(source, "session-export", known=known_of(prepared["export"]), rate=24, joints=joints_of(model))
    changed = {clip["action"]: clip["key"] for clip in result["clips"] if clip["changed"]}
    expect(changed == {"Strafe Left": "StrafeLeft", "Walking": "Walking", "Mine": ""}, "changed: %s" % changed)
    return "a new clip from a pose, Spread This Change, two requests, a save"


def case_spread(bench, model, prepared):
    """Spread This Change for bones the clip did not move, and in new clips."""
    source, folder = shutil.copy(prepared["file"], bench.path("spread.blend")), bench.new_folder("spread")
    job = {"act": "spread", "open": False, "save": False, "source": source, "file": source, "folder": folder, "model": "Robot"}
    seen, _ = bench.run(os.path.abspath(__file__), job, "spread-window", file=source)
    finished = lambda name: expect(seen[name]["result"] == ["FINISHED"], "%s: %s" % (name, seen[name]))
    for name, changed, last in (("torso", 10, 23), ("torsoUnkeyed", 8, 16)):
        finished(name)
        moved = seen[name]["moved"]
        # All of it at its frame, less on each side, nothing beyond
        expect(moved[changed] > 0.05 and all(moved[changed + side * k] > moved[changed + side * (k + 1)] for side in (-1, 1) for k in range(4)), "%s: %s" % (name, moved))
        expect(max(moved[:changed - 4] + moved[changed + 5:last + 1]) < 1e-4, "%s bends other frames: %s" % (name, moved))
        expect(seen[name + "Warned"] == ["Torso"], "not warned: %s" % seen[name + "Warned"])
    expect(min(seen["torso"]["alone"]) > 0.05, "the key alone does not bend the whole clip, so the case shows nothing: %s" % seen["torso"]["alone"])
    finished("foot")
    foot = seen["foot"]["alone"]
    expect(foot[0] < 1e-4 and foot[4] < 1e-4 and 0 < foot[1] < foot[2] > foot[3] > 0 and foot[2] > 0.1, "a foot raised in the middle: %s" % foot)
    expect(all(abs(a - b) < 1e-4 for a, b in zip(foot, seen["foot"]["moved"])), "eased already, and changed: %s" % seen["foot"]["moved"])
    finished("first")
    first, last = seen["first"]["alone"], seen["first"]["moved"]
    expect(first[1] < 1e-4 and last[0] > 0.01 and abs(last[0] - last[1]) < 1e-4, "the ends: %s, then %s" % (first, last))
    finished("lastAlone")
    alone = seen["lastAlone"]["moved"]
    expect(alone[0] < 1e-4 and alone[1] > 0.01, "the first pose followed though it should not: %s" % alone)
    expect(seen["narrow"] == ["FINISHED"] and seen["wider"] == ["FINISHED"] and seen["widerFrames"] == [0, 1, 2, 3, 4], "again after an undo: %s %s %s"
        % (seen["narrow"], seen["wider"], seen["widerFrames"]))
    return "a bone without curves, a new clip's middle and ends, again after an undo"


def case_more(bench, model, prepared):
    """Strata and the person at the same time, without the window."""
    source, folder = shutil.copy(prepared["file"], bench.path("more.blend")), bench.new_folder("more")
    idle = next(clip for clip in model.clips if clip.name == "Idle")
    job = {"act": "more", "open": False, "save": False, "source": source, "file": source, "folder": folder, "model": "Robot", "clip": "Idle",
        "other": bench.path("other.blend"), "numbers": numbers_of(model, idle, 24)}
    seen, _ = bench.run(os.path.abspath(__file__), job, "more-window", file=source)
    unsaved, neutral = "Not saved yet. Ctrl+S sends your changes to Strata.", "Ctrl+S sends your changes to Strata."
    saved = "Saved. Strata takes your changes while the project is open in it, or when you open it."
    wanted = {"early": [3, "Dance"], "looked": neutral, "made1": [1, 11, "", {"Back": "Back"}, "Back"], "made2": [1, 12, "", {"Back": "Back"}, "Back"],
        "new": unsaved, "menu": [["FINISHED"], "Dance"], "byKey": "Stroll", "byName": "The Blender file has no clip called Stroll.", "original": "Stroll",
        "posed": [["FINISHED"], "POSE", True], "heldState": [16, 16, []], "saved": saved, "edited": [saved, ["Head"]],
        "lost": "Saved without the pose of Head: it has no key yet. Press I to key it, then save again.", "keyed": [unsaved, []], "heldSaved": True,
        "taken": [saved, "Strata took Dance."], "afterBroken": [18, "Punch"], "otherSaved": False}
    for name, value in wanted.items():
        expect(seen[name] == value, "%s: %s instead of %s" % (name, seen[name], value))
    expect(all("request.json could not be read" in entry if isinstance(entry, str) else entry == 0.25 for entry in seen["broken"]), "%s" % seen["broken"])
    expect(seen["other"]["answered"] == 19 and seen["other"]["problem"] == "Another file is open in the Blender window.", "%s" % seen["other"])
    return "keys, twice the same clip, files held open, broken requests, what the panel says, another file"


CASES = [case_parts, case_nothing_changed, case_shipped_clips, case_edits, case_controls, case_rate, case_uneven_rate, case_late_clip, case_muted, case_hidden, case_runs_nothing,
    case_angles, case_leg_off, case_numbers, case_deleted, case_crossed_names, case_damaged_model, case_drivers, case_skeleton, case_other_rest, case_without_bones,
    case_other_animal, case_names, case_rest_pose, case_session, case_spread, case_more]


def check_model(bench, path):
    """A model of one's own: it prepares, and its clips come back."""
    model = strata_gltf.Model(path)
    result = bench.prepare(path, "model-" + os.path.splitext(os.path.basename(path))[0])
    expect("refused" not in result, result.get("refused"))
    worst, compared = worst_clip(model, result["export"])
    expect(compared == len(model.clips) and worst[0] <= TOLERANCE_SHARE, "%d of %d clips, %s off by %.4f of the height at %s" % (compared, len(model.clips), worst[1], worst[0], worst[2]))
    return "%d clips within %.5f of the height, rate %g, legs %s" % (compared, worst[0], result["rate"], ", ".join(result["legs"]) or "none")


def run(options):
    folder = options.keep or tempfile.mkdtemp(prefix="strata-blender-")
    os.makedirs(folder, exist_ok=True)
    failures, robot, prepared_files = 0, strata_gltf.Model(ROBOT), []

    def judge(name, work):
        nonlocal failures
        begun = time.perf_counter()
        try:
            line = "ok      %-20s %s" % (name, work())
        except (Failure, strata_gltf.GltfError, subprocess.SubprocessError, OSError) as failure:
            failures, line = failures + 1, "FAILED  %-20s %s" % (name, failure)
        except Exception:
            failures, line = failures + 1, "FAILED  %-20s %s" % (name, traceback.format_exc())
        print("  %s [%.1f s]" % (line, time.perf_counter() - begun), flush=True)

    for blender in options.blender:
        bench, prepared = Bench(blender, folder), {}

        def prepare():
            prepared.update(bench.prepare(ROBOT, "robot"))
            expect("refused" not in prepared, prepared.get("refused"))
            return blender

        judge("prepare", prepare)
        if "file" not in prepared:
            continue
        prepared_files.append((prepared["blender"], prepared["file"], blender))
        print("Blender %d.%d.%d" % tuple(prepared["blender"]), flush=True)
        if not options.only or options.only in "round_trip":
            judge("round_trip", lambda: case_round_trip(bench, robot, prepared))
        with concurrent.futures.ThreadPoolExecutor(options.jobs) as pool:
            jobs = [pool.submit(judge, case.__name__[5:], lambda case=case: case(bench, robot, prepared)) for case in CASES
                if not options.only or options.only in case.__name__]
            jobs += [pool.submit(judge, os.path.basename(path), lambda path=path: check_model(bench, path)) for path in options.model]
            for job in jobs:
                job.result()
    if len(prepared_files) > 1:
        prepared_files.sort()
        (oldest, _, blender), (newest, file, _) = prepared_files[0], prepared_files[-1]

        def newer():
            refused = Bench(blender, folder).export(file, "newer", rate=24).get("refused", "")
            expect("saved by Blender %d.%d" % tuple(newest[:2]) in refused, refused or "not refused")
            return refused

        if oldest[:2] != newest[:2] and not options.only:
            judge("newer_file", newer)
    if not options.keep:
        shutil.rmtree(folder, ignore_errors=True)
    print("%d failed" % failures if failures else "All cases passed")
    return 1 if failures else 0


def look(options):
    """What only a window shows."""
    folder = os.path.abspath(options.keep) if options.keep else tempfile.mkdtemp(prefix="strata-blender-")
    os.makedirs(folder, exist_ok=True)
    failed = False
    for blender in options.blender:
        bench = Bench(blender, folder)
        prepared = bench.prepare(ROBOT, "robot")
        version = "%d.%d.%d" % tuple(prepared["blender"])
        shots = bench.new_folder("shots") if options.keep else ""
        job = {"act": "window", "open": False, "save": False, "file": prepared["file"], "folder": bench.new_folder("window"), "model": "RobotExpressive",
            "clip": "Walking", "frame": 10, "shots": shots}
        bench.keep_settings(options.scale)
        width, _, height = options.size.partition("x")
        seen, seconds = bench.run(os.path.abspath(__file__), job, "window-run", file=prepared["file"],
            window=["--enable-event-simulate", "--window-geometry", "40", "40", width, height])
        problems = [seen["error"]] if "error" in seen else ["%s: the panel says %s" % (name, value[1]) for name, value in seen.items()
            if isinstance(value, list) and len(value) == 2 and value[0] is False]
        if not problems:
            left, right, first, last = seen["timeline"]
            length = last - first
            for right_now, problem in ((seen["view"] == "PERSP", "the view is %s" % seen["view"]), (seen["selected"], "more than the armature is outlined"),
                    (first - length < left <= first and last <= right < last + length, "the timeline shows %.0f to %.0f of %d to %d" % (left, right, first, last)),
                    (seen["dragged"] > 0.005, "the foot was not dragged"), (seen["spread"] == ["FINISHED"], "Spread This Change: %s" % seen["spread"]),
                    (seen["posing"], "Pose the Bones did not lead to Pose Mode"), (not os.listdir(job["folder"]).count("state.json"), "state.json was left behind")):
                if not right_now:
                    problems.append(problem)
        failed = failed or bool(problems)
        print("Blender %s: %s [%.1f s]%s" % (version, "; ".join(problems) or "the window is right", seconds, " " + shots if shots else ""), flush=True)
    if not options.keep:
        shutil.rmtree(folder, ignore_errors=True)
    return 1 if failed else 0


# --- What needs no Blender ---

def build_gltf(nodes, skins=(), clips=()):
    """A .gltf document. `nodes`: [(name, parent index or None, translation, more)], `clips`: [(name, {(node, path): (times, values)})]. A
    third entry beside times and values says how they are stored: {"interpolation", "shorts": as normalized integers, "gap": bytes between two
    values, "sparse": {index: the value that replaces it}}."""
    import base64
    data, views, accessors = bytearray(), [], []

    def add_view(rows, layout, gap=0):
        views.append({"buffer": 0, "byteOffset": len(data)})
        if gap:
            views[-1]["byteStride"] = struct.calcsize(layout) + gap
        for row in rows:
            data.extend(struct.pack(layout, *row) + b"\x7f" * gap)
        views[-1]["byteLength"] = len(data) - views[-1]["byteOffset"]
        data.extend(bytes(-len(data) % 4))
        return len(views) - 1

    def add(values, shorts=False, gap=0, sparse=None):
        width = len(values[0])
        layout = "<%d%s" % (width, "h" if shorts else "f")
        store = lambda rows: [tuple(round(x * 32767) for x in row) for row in rows] if shorts else rows
        accessors.append({"bufferView": add_view(store(values), layout, gap), "componentType": 5122 if shorts else 5126, "count": len(values),
            "type": {1: "SCALAR", 3: "VEC3", 4: "VEC4"}[width]})
        if shorts:
            accessors[-1]["normalized"] = True
        if sparse:
            accessors[-1]["sparse"] = {"count": len(sparse), "indices": {"bufferView": add_view([(index,) for index in sparse], "<H"), "componentType": 5123},
                "values": {"bufferView": add_view(store(sparse.values()), layout)}}
        return len(accessors) - 1

    document = {"asset": {"version": "2.0"}, "nodes": [dict({"name": name, "translation": list(translation)}, **more) for name, _, translation, more in nodes]}
    for index, (_, parent, _, _) in enumerate(nodes):
        if parent is not None:
            document["nodes"][parent].setdefault("children", []).append(index)
    document["skins"] = [{"joints": list(joints)} for joints in skins]
    animations = []
    for name, channels in clips:
        samplers = []
        for times, values, *stored in channels.values():
            options = dict(stored[0]) if stored else {}
            samplers.append({"interpolation": options.pop("interpolation", "LINEAR"), "input": add([(t,) for t in times]), "output": add(values, **options)})
        animations.append({"name": name, "samplers": samplers, "channels": [{"sampler": k, "target": {"node": node, "path": path}} for k, (node, path) in enumerate(channels)]})
    if animations:
        document.update(animations=animations, bufferViews=views, accessors=accessors,
            buffers=[{"byteLength": len(data), "uri": "data:application/octet-stream;base64," + base64.b64encode(bytes(data)).decode()}])
    return document


def selftest():
    import ast
    import unittest

    def turn(angle):
        """About x, as x y z w."""
        return (math.sin(angle / 2), 0.0, 0.0, math.cos(angle / 2))

    class ScriptTests(unittest.TestCase):
        def setUp(self):
            self.folder = tempfile.mkdtemp(prefix="strata-blender-selftest-")
            self.addCleanup(shutil.rmtree, self.folder, True)

        def model(self, document, container=False):
            path = os.path.join(self.folder, "mödel.glb" if container else "mödel.gltf")
            content = json.dumps(document).encode()
            if container:
                content += b" " * (-len(content) % 4)
                content = struct.pack("<4sIIII", b"glTF", 2, 20 + len(content), len(content), 0x4E4F534A) + content
            with open(path, "wb") as file:
                file.write(content)
            return strata_gltf.Model(path)

        def walker(self, attached=True, pole=True, turned=0.0, pulled=0):
            """Hips with a leg of two bones; the foot and the knee's pole hang from the root. The leg bends in both keys. `turned` turns
            the foot in place; `pulled` is how many of the clip's five copies start with the foot torn off the leg."""
            bend = turn(0.6), turn(-1.2)
            # Where the shin ends with the hip at (0, 2, 0): two units of length one turned about x
            foot = lambda a, b: (0.0, 2 - math.cos(a) - math.cos(a + b), -math.sin(a) - math.sin(a + b))
            nodes = [("Root", None, (0, 0, 0), {}), ("Hips", 0, (0, 2, 0), {}), ("Thigh", 1, (0, 0, 0), {}), ("Shin", 2, (0, -1, 0), {}),
                ("Shin_end", 3, (0, -1, 0), {}), ("Foot", 0, (0, 0, 0), {}), ("Pole", 0, (0, 1, -3), {})]
            times = [0.0, 1.0]
            channels = {(2, "rotation"): (times, [bend[0], turn(0.9)]), (3, "rotation"): (times, [bend[1], turn(-1.8)]),
                (5, "translation"): (times, [foot(0.6, -1.2), foot(0.9, -1.8)] if attached else [(0, 0, 0), (0, 0, 0)])}
            if turned:
                channels[(5, "rotation")] = (times, [turn(turned)] * 2)
            joints = [0, 1, 2, 3, 5] + ([6] if pole else [])
            if not pole:
                nodes = nodes[:6]
            clips = [("Walk", channels)]
            for copy in range(5 if pulled else 0):
                torn = dict(channels)
                if copy < pulled:
                    torn[(5, "translation")] = ([0.0, 0.01, 1.0], [(0, 0, 3), foot(0.603, -1.206), foot(0.9, -1.8)])
                clips.append(("Copy%d" % copy, torn))
            return self.model(build_gltf(nodes, [joints], clips))

        def test_scripts_compile_and_keep_their_names(self):
            names = sorted(name for name in os.listdir(SCRIPTS) if name.endswith(".py"))
            self.assertTrue({"strata_prepare.py", "strata_export.py", "strata_session.py"} <= set(names))
            for name in names:
                with open(os.path.join(SCRIPTS, name), encoding="utf-8") as file:
                    source = file.read()
                # The folder is on Python's search path inside Blender: a file called numbers.py would stand for Python's own.
                self.assertTrue(name.startswith("strata_"), name)
                self.assertTrue(source.startswith("# SPDX-License-Identifier: GPL-3.0-or-later\n"), name)
                tree = ast.parse(source, name)
                compile(source, name, "exec")
                self.assertNotIn("sys.path.insert", source, name)
                # A file never runs its own Python, whatever Blender's arguments say.
                self.assertFalse(any(isinstance(node, ast.keyword) and node.arg == "use_scripts" and getattr(node.value, "value", None) is not False
                    for node in ast.walk(tree)), name)
                # Blender 4.5 has Python 3.11.
                ast.parse(source, name, feature_version=(3, 11))
                # The parts that decide without Blender stay without it.
                if name in ("strata_gltf.py", "strata_rules.py"):
                    imported = {alias.name for node in ast.walk(tree) if isinstance(node, ast.Import) for alias in node.names}
                    self.assertFalse(imported & {"bpy", "mathutils"}, name)

        def test_reads_a_model(self):
            document = build_gltf([("A", None, (1, 0, 0), {"scale": [2, 2, 2]}), ("B", 0, (0, 1, 0), {})], [[0, 1]],
                [("Move", {(1, "translation"): ([0.0, 0.5, 1.0], [(0, 1, 0), (0, 2, 0), (0, 4, 0)]), (1, "rotation"): ([0.0, 1.0], [turn(0), turn(1)])})])
            model = self.model(document)
            self.assertEqual(model.places()[1], (1, 2, 0))
            clip = model.clips[0]
            self.assertEqual((clip.name, clip.start, clip.length), ("Move", 0, 1))
            self.assertAlmostEqual(model.places(clip.pose(0.75))[1][1], 6)
            self.assertAlmostEqual(strata_gltf.degrees_between(clip.pose(0.5)[1]["rotation"], turn(0.5)), 0, 3)
            self.assertEqual([clip.is_keyed(time) for time in (0, 0.5, 1, 1.5)], [True, False, True, True])
            clip.channels[(1, "rotation")].values = [turn(1), turn(1)]  # Nothing to disagree on
            self.assertTrue(clip.is_keyed(0.5))
            self.assertAlmostEqual(strata_gltf.degrees_between(turn(0.2), turn(0.2 + math.radians(3))), 3, 3)
            self.assertEqual(self.model({"asset": {"version": "2.0"}, "nodes": [{"matrix": [0, 2, 0, 0, -2, 0, 0, 0, 0, 0, 2, 0, 5, 6, 7, 1]}]}, True).rest[0][2], (2, 2, 2))

        def test_reads_every_way_values_are_stored(self):
            node, times = [("A", None, (0, 0, 0), {})], [0.0, 0.5, 1.5]
            moved = lambda path, values, **stored: self.model(build_gltf(node, (), [("Move", {(0, path): (times, values, stored)})])).clips[0]
            at = lambda clip, path, time: clip.pose(time)[0][path]
            points = [(0, 0, 0), (1, 2, 3), (4, 5, 6)]
            stepped = moved("translation", points, interpolation="STEP")
            self.assertEqual([at(stepped, "translation", time) for time in (0, 0.49, 0.5, 1.49, 1.5, 2)], [points[k] for k in (0, 0, 1, 1, 2, 2)])
            for stored in ({"gap": 8}, {"sparse": {1: (7, 8, 9)}}, {"gap": 4, "sparse": {0: (1, 1, 1), 2: (3, 3, 3)}}):
                clip = moved("translation", points, **stored)
                expected = [stored.get("sparse", {}).get(k, point) for k, point in enumerate(points)]
                self.assertEqual([at(clip, "translation", time) for time in times], expected, stored)
            turns = [turn(0.0), turn(1.0), turn(-0.5)]
            shorts = moved("rotation", turns, shorts=True)
            for time in (0.0, 0.25, 0.5, 1.0, 1.5):
                self.assertLess(strata_gltf.degrees_between(at(shorts, "rotation", time), at(moved("rotation", turns), "rotation", time)), 0.01)
            self.assertEqual(max(shorts.channels[(0, "rotation")].values[0]), 1.0)

        def test_reads_cubic_keys(self):
            # Each key is its tangent in, its value, its tangent out. By hand (glTF 2.0, appendix C), at a quarter of the second span, which lasts
            # one second: 27/32 of the value, 9/64 of the tangent out, 5/32 of the next value, -3/64 of the next tangent in.
            keys = [((9, 9, 9), (0, 0, 0), (0, 0, 0)), ((5, 5, 5), (1, 2, 3), (4, 0, -4)), ((8, 0, 16), (5, 2, -1), (7, 7, 7))]
            document = build_gltf([("A", None, (0, 0, 0), {})], (), [("Move", {(0, "translation"): ([0.0, 0.5, 1.5], [value for key in keys for value in key],
                {"interpolation": "CUBICSPLINE"})})])
            clip = self.model(document).clips[0]
            at = lambda time: clip.pose(time)[0]["translation"]
            self.assertEqual([at(time) for time in (0, 0.5, 1.5, 9)], [(0, 0, 0), (1, 2, 3), (5, 2, -1), (5, 2, -1)])
            hand = [27 / 32 * a + 9 / 64 * out + 5 / 32 * b - 3 / 64 * into for a, out, b, into in zip(keys[1][1], keys[1][2], keys[2][1], keys[2][0])]
            for a, b in zip(at(0.75), hand):
                self.assertAlmostEqual(a, b, 6)
            # A tangent is per second: over the first span, half as long, the same one bends half as much
            for a, b in zip(at(0.125), [5 / 32 * v - 3 / 64 * 5 * 0.5 for v in keys[1][1]]):
                self.assertAlmostEqual(a, b, 6)
            self.assertFalse(clip.is_keyed(0.75))

        def test_reads_a_mirrored_matrix(self):
            mirrored = (((1.0, 2.0, 3.0)), turn(0.7), (-1.5, 2.0, 0.5))
            rows = strata_gltf.compose(mirrored)
            model = self.model({"asset": {"version": "2.0"}, "nodes": [{"matrix": [rows[r][c] if r < 3 else float(c == 3) for c in range(4) for r in range(4)]}]})
            self.assertLess(math.prod(model.rest[0][2]), 0)
            for a, b in zip(strata_gltf.compose(model.rest[0]), rows):
                for p, q in zip(a, b):
                    self.assertAlmostEqual(p, q, 6)

        def test_a_file_without_nodes_has_a_height(self):
            self.assertEqual(self.model({"asset": {"version": "2.0"}}).height(), 1.0)

        def test_a_matrix_goes_apart_and_together(self):
            for x, y, z in ((0.3, 0, 0), (3.1, 0.2, 0), (0.1, 3.0, 0.4), (0.2, 0.1, 3.1)):
                rotation = strata_gltf.normalize((math.sin(x / 2), math.sin(y / 2), math.sin(z / 2), math.cos(x / 2) * math.cos(y / 2)))
                matrix = strata_gltf.compose(((1, 2, 3), rotation, (1, 2, 0.5)))
                parts = strata_gltf.compose(strata_gltf.decompose(matrix))
                for a, b in zip(matrix, parts):
                    for p, q in zip(a, b):
                        self.assertAlmostEqual(p, q, 6)

        def test_damaged_models_are_errors(self):
            path = os.path.join(self.folder, "bad.glb")
            for content in (b"", b"glTF", b"glTF" + struct.pack("<II", 2, 400), b"{", b"[]", b'{"nodes":[{"children":[4]}]}', b'{"nodes":[{"children":[1]},{"children":[0]}]}',
                    b'{"animations":[{"channels":[{"sampler":0,"target":{"node":0,"path":"scale"}}],"samplers":[{"input":0,"output":0}]}]}'):
                with open(path, "wb") as file:
                    file.write(content)
                with self.assertRaises(strata_gltf.GltfError, msg=content):
                    strata_gltf.Model(path)
            with self.assertRaises(strata_gltf.GltfError):
                strata_gltf.Model(os.path.join(self.folder, "none.glb"))

        def test_finds_the_rate(self):
            grid = lambda rate, count=20: [k / rate for k in range(count)]
            for rate in (24, 25, 30, 60, 12.0, 15.0):
                found, whole = strata_rules.find_rate(grid(rate))
                self.assertTrue(whole)
                self.assertAlmostEqual(found / rate, round(found / rate), 6)
            self.assertAlmostEqual(strata_rules.find_rate(grid(24000 / 1001))[0], 24000 / 1001)
            self.assertEqual(strata_rules.find_rate(grid(18))[0], 18)
            self.assertEqual(strata_rules.find_rate([0.0137, 0.05, 0.3333, 0.41]), (60.0, False))
            self.assertEqual(strata_rules.find_rate([]), (24.0, True))
            self.assertEqual(strata_rules.find_rate(grid(24, 83) + [139 / 120]), (24.0, False))

        def test_splits_bone_paths(self):
            split = strata_rules.split_bone_path
            self.assertEqual(split('pose.bones["Foot.L"].location'), ("Foot.L", "location"))
            self.assertEqual(split('pose.bones["a \\"b\\" \\\\"].rotation_euler'), ('a "b" \\', "rotation_euler"))
            self.assertEqual(split('pose.bones["A"].constraints["IK"].influence'), ("A", 'constraints["IK"].influence'))
            self.assertEqual(split('pose.bones["A"]["slider"]'), ("A", '["slider"]'))
            self.assertIsNone(split("location"))

        def test_recognises_legs(self):
            self.assertEqual(strata_rules.find_legs(self.walker()), [{"upper": "Thigh", "lower": "Shin", "end": "Foot", "pole": "Pole"}])
            self.assertEqual(strata_rules.find_legs(self.walker(pole=False))[0]["pole"], None)
            self.assertEqual(strata_rules.find_legs(self.walker(attached=False)), [])
            # Clips may tear a foot off for a moment; nearly every pose decides.
            self.assertEqual(strata_rules.find_legs(self.walker(pulled=1)), strata_rules.find_legs(self.walker()))
            self.assertEqual(strata_rules.find_legs(self.walker(pulled=5)), [])

        def test_compares_clips(self):
            model = self.walker()
            clip = model.clips[0]
            self.assertEqual(strata_rules.compare_clips(model, clip, model, clip)["place"], 0)
            other = self.walker(attached=False)
            difference = strata_rules.compare_clips(model, clip, other, other.clips[0])
            self.assertEqual(difference["joint"], "Foot")
            self.assertGreater(difference["place"], 0.05)
            self.assertEqual(difference["length"], 0)
            # A joint at the end of a chain turns without moving any other
            twisted = self.walker(turned=0.5)
            difference = strata_rules.compare_clips(model, clip, twisted, twisted.clips[0])
            self.assertLess(difference["place"], 1e-9)
            self.assertAlmostEqual(difference["turn"], math.degrees(0.5), places=3)
            half = self.walker()
            for channel in half.clips[0].channels.values():
                channel.times = [time / 2 for time in channel.times]
            shorter = strata_gltf.Clip("Walk", half.clips[0].channels)
            self.assertAlmostEqual(strata_rules.compare_clips(model, clip, half, shorter)["length"], 0.5)

        def test_checks_the_skeleton(self):
            rows = [("Armature", None, (0, 0, 0), {"scale": [100, 100, 100]}), ("Root", 0, (0, 0, 0), {}), ("Hips", 1, (0, 0.01, 0), {}), ("Head", 2, (0, 0.01, 0), {})]
            joints = joints_of(self.model(build_gltf(rows, [[1, 2, 3]])))
            self.assertEqual([joint["name"] for joint in joints], ["Armature", "Root", "Hips", "Head"])
            check = lambda rows, bones=("Root", "Hips", "Head"), extra=(): strata_rules.check_skeleton(joints + list(extra), self.model(build_gltf(rows)), set(bones), objects)
            objects = {"Armature": "", "Lid": "", "Head": "Head"}  # A body part may be called like its bone
            self.assertEqual(check(rows), ([], [], {}))
            lid = {"name": "Lid", "parent": "", "translation": (0, 0, 0), "rotation": (0, 0, 0, 1), "scale": (1, 1, 1)}
            self.assertEqual(check(rows, extra=[lid]), ([], ["Lid"], {}))
            # An armature called like one of its bones is not taken for it.
            self.assertEqual(check([("Root",) + rows[0][1:]] + rows[1:]), ([], [], {}))
            moved = rows[:3] + [("Head", 2, (0, 0.0101, 0), {})]
            self.assertEqual(check(moved)[0], [])
            self.assertEqual(strata_rules.describe_moved(check(moved)[2]), "Head stands elsewhere in the rest pose")
            for told, wanted in zip(check(moved)[2]["Head"], ((0, 0.0101, 0), (0, 0.01, 0))):
                self.assertLess(math.dist(told[0], wanted), 1e-6)
            self.assertEqual(check(rows[:3] + [("Head", 2, (0, 0.010001, 0), {})])[2], {})
            degrees = lambda angle: {"rotation": list(turn(math.radians(angle)))}
            self.assertIn("Head", check(rows[:3] + [("Head", 2, (0, 0.01, 0), degrees(5))])[2])
            self.assertEqual(check(rows[:3] + [("Head", 2, (0, 0.01, 0), degrees(0.1))])[2], {})
            self.assertIn("Head", check(rows[:3] + [("Head", 2, (0, 0.01, 0), {"scale": [1.1, 1.1, 1.1]})])[2])
            self.assertIn("Head hangs from Root instead of Hips", check(rows[:3] + [("Head", 1, (0, 0.01, 0), {})])[0][0])
            self.assertIn("no bone named Hips", check(rows[:2] + [("Head", 1, (0, 0.02, 0), {})], ("Root", "Head"))[0][0])
            self.assertIn("no bone named Head", check(rows[:3], ("Root", "Hips"))[0][0])

        def test_lists_names(self):
            self.assertEqual([strata_rules.listed("ABCDEFG"[:n]) for n in (0, 1, 2, 3, 7)], ["", "A", "A and B", "A, B and C", "A, B, C, D and 3 more"])

        def test_tells_changed_clips(self):
            action = lambda name, key, fingerprint: {"action": name, "key": key, "fingerprint": fingerprint}
            known = [action("Walk", "Walk", "1"), action("Run", "Run", "2"), action("Idle", "Idle", "3")]
            unchanged = lambda *actions: strata_rules.find_unchanged(actions, known)
            self.assertEqual(unchanged(action("Walk", "Walk", "1"), action("Run", "Run", "9")), {"Walk"})
            self.assertEqual(unchanged(action("Stroll", "Walk", "1")), {"Stroll"})  # Renamed only
            self.assertEqual(unchanged(action("Walk", "Walk", "1"), action("Walk.001", "Walk", "1")), {"Walk"})  # A copy is a new clip
            self.assertEqual(unchanged(action("Walk", "", "1")), {"Walk"})  # A file Strata did not make
            self.assertEqual(unchanged(action("Other", "", "1")), set())

        def curves(self, value=lambda frame: 0.0, frames=range(11)):
            return {("location", 0): {frame: value(frame) for frame in frames}, ("scale", 1): {frame: 1.0 for frame in frames}}

        def test_spreads_a_change(self):
            before = self.curves(lambda frame: frame * 0.1)
            after = {channel: dict(keys) for channel, keys in before.items()}
            after[("location", 0)][5] += 1
            changes = strata_rules.spread_change(after, before, 5, 3, False)
            self.assertEqual(set(changes), {("location", 0)})
            moved = {frame: value - before[("location", 0)][frame] for frame, value in changes[("location", 0)].items()}
            self.assertEqual(sorted(moved), [2, 3, 4, 6, 7, 8])
            self.assertAlmostEqual(moved[4], moved[6])
            self.assertTrue(1 > moved[4] > moved[3] > moved[2] > 0)
            # The steps from one frame to the next stay below half the change: no jerk is left.
            self.assertLess(max(1 - moved[4], moved[4] - moved[3], moved[3] - moved[2], moved[2]), 0.5)
            # Without a kink: it leaves the changed pose slowly, and arrives at the others slowly.
            self.assertLess(1 - moved[4], 0.6 * (moved[4] - moved[3]))
            self.assertLess(moved[2], 0.6 * (moved[3] - moved[2]))

        def test_spreads_round_the_end_of_a_loop(self):
            before = self.curves(lambda frame: math.sin(frame * math.pi / 5))
            self.assertTrue(strata_rules.ends_match(before))
            self.assertFalse(strata_rules.ends_match(self.curves(lambda frame: frame)))
            for changed, other in ((0, 10), (10, 0)):
                after = {channel: dict(keys) for channel, keys in before.items()}
                after[("location", 0)][changed] += 1
                changes = strata_rules.spread_change(after, before, changed, 2, True)[("location", 0)]
                self.assertAlmostEqual(changes[other], before[("location", 0)][other] + 1)
                self.assertEqual(sorted(set(changes)), sorted({0, 1, 2, 8, 9, 10} - {changed}))
                self.assertNotIn(other, strata_rules.spread_change(after, before, changed, 2, False)[("location", 0)])

        def test_spreads_turns_the_short_way(self):
            path = "rotation_quaternion"
            quaternion = lambda angle: (math.cos(angle / 2), math.sin(angle / 2), 0.0, 0.0)
            before = {(path, i): {frame: quaternion(1.0)[i] for frame in range(7)} for i in range(4)}
            after = {channel: dict(keys) for channel, keys in before.items()}
            for i in range(4):
                after[(path, i)][3] = -quaternion(1.6)[i]  # The same turn on the other side of the sphere
            changes = strata_rules.spread_change(after, before, 3, 1, False)
            half = tuple(changes[(path, i)][2] for i in range(4))
            self.assertAlmostEqual(strata_gltf.degrees_between(half, quaternion(1.3)), 0, 3)
            self.assertGreater(half[0], 0)
            # A turn that carries a key over the sphere's edge stays on the side its neighbours are on
            before = {(path, i): {frame: quaternion(3.0)[i] for frame in range(7)} for i in range(4)}
            after = {channel: dict(keys) for channel, keys in before.items()}
            for i in range(4):
                after[(path, i)][3] = -quaternion(4.0)[i]
            changes = strata_rules.spread_change(after, before, 3, 1, False)
            self.assertAlmostEqual(strata_gltf.degrees_between([changes[(path, i)][2] for i in range(4)], quaternion(3.5)), 0, 3)
            self.assertGreater(sum(changes[(path, i)][2] * before[(path, i)][2] for i in range(4)), 0)

        def test_frames_changed_by_hand_keep_their_pose(self):
            before = self.curves()
            after = {channel: dict(keys) for channel, keys in before.items()}
            after[("location", 0)].update({4: 1.0, 6: 2.0})
            self.assertEqual(strata_rules.changed_frames(after, before), {4, 6})
            changes = strata_rules.spread_change(after, before, 4, 3, False)
            self.assertNotIn(6, changes[("location", 0)])
            left = strata_rules.without_frames(after, before, {6})
            self.assertEqual(strata_rules.changed_frames(after, left), {6})

        def test_finds_the_state_a_change_was_made_on(self):
            first = self.curves()
            spread = {channel: {frame: value + (0.5 if channel[0] == "location" else 0) for frame, value in keys.items()} for channel, keys in first.items()}
            changed = {channel: dict(keys) for channel, keys in first.items()}
            changed[("location", 0)][3] = 1.0
            self.assertIs(strata_rules.closest_state(changed, [first, spread], 3), first)
            self.assertIs(strata_rules.closest_state(spread, [first, spread], 3), spread)
            # The latest of two that are the same
            again = {channel: dict(keys) for channel, keys in first.items()}
            self.assertIs(strata_rules.closest_state(changed, [first, again], 3), again)
            # Each differs at one frame: the one that differs at the changed frame is meant
            near = {channel: dict(keys) for channel, keys in changed.items()}
            near[("location", 0)][4] = 0.5
            self.assertIs(strata_rules.closest_state(changed, [first, near], 3), first)
            self.assertTrue(strata_rules.is_dense(first, 3))
            self.assertFalse(strata_rules.is_dense(self.curves(frames=(0, 12, 24)), 12))

        def test_knows_the_rest_pose(self):
            rest = lambda name, count: [strata_rules.rest_value('pose.bones["A"].' + name, index) for index in range(count)]
            self.assertEqual(rest("location", 3) + rest("rotation_euler", 3) + rest("scale", 3), [0, 0, 0, 0, 0, 0, 1, 1, 1])
            self.assertEqual((rest("rotation_quaternion", 4), rest("rotation_axis_angle", 4)), ([1, 0, 0, 0], [0, 0, 1, 0]))
            self.assertEqual((strata_rules.rest_value("location", 0), rest('constraints["IK"].influence', 1)), (None, [None]))

        def test_a_first_key_belongs_to_its_frame(self):
            """A bone the clip did not move, keyed at one frame: it bends the whole clip until the other frames have their rest pose."""
            path = 'pose.bones["Torso"].location'
            for frames, reach in ((range(11), 3), ((0, 5, 10), 0)):
                before = self.curves(frames=frames)
                after = {**before, (path, 0): {5: 0.8}, (path, 1): {5: 0.0}, ('pose.bones["Torso"]["slider"]', 0): {5: 1.0}}
                self.assertEqual(strata_rules.differing_frames(after, before), {5})
                missing = strata_rules.missing_keys(after, before, 5)
                self.assertEqual(missing, {(path, index): {frame: 0.0 for frame in frames if frame != 5} for index in (0, 1)})
                self.assertEqual(strata_rules.missing_keys(after, before, 0), {})
                filled = {channel: {**keys, **missing.get(channel, {})} for channel, keys in after.items()}
                reference = strata_rules.with_rest(before, after)
                self.assertEqual(strata_rules.changed_frames(filled, reference), {5})
                changes = strata_rules.spread_change(filled, reference, 5, reach, False)
                self.assertEqual(sorted(changes.get((path, 0), {})), [2, 3, 4, 6, 7, 8] if reach else [])
                # After an undo the key stands alone again: the state before it is meant, not the one with every key
                self.assertIs(strata_rules.closest_state(after, [before, filled], 5), before)

        def test_a_curve_with_few_keys_gets_the_others(self):
            path = ("location", 1)
            before = {**self.curves(), path: {0: 0.0, 10: 1.0}}
            after = {**before, path: {0: 0.0, 5: 3.0, 10: 1.0}}
            self.assertEqual(sorted(strata_rules.missing_keys(after, before, 5)), [path])
            for frame, value in strata_rules.missing_keys(after, before, 5)[path].items():
                self.assertAlmostEqual(value, frame / 10)
            sparse = {path: before[path]}
            self.assertEqual(strata_rules.missing_keys({path: after[path]}, sparse, 5), {})  # Blender eases between a new clip's keys

        def test_keeps_a_new_clips_ends_equal(self):
            before = self.curves(frames=(0, 12, 24))
            after = {channel: dict(keys) for channel, keys in before.items()}
            after[("location", 0)][0] = 1.0
            self.assertEqual(strata_rules.spread_change(after, before, 0, 0, True), {("location", 0): {24: 1.0}})
            self.assertEqual(strata_rules.spread_change(after, before, 0, 0, False), {})

        def test_reads_values_between_keys(self):
            keys = {0: 0.0, 10: 5.0}
            self.assertEqual([strata_rules.value_at(keys, frame) for frame in (-1, 0, 4, 10, 12)], [0, 0, 2, 5, 5])

    result = unittest.TextTestRunner(stream=sys.stdout, verbosity=1).run(unittest.defaultTestLoader.loadTestsFromTestCase(ScriptTests))
    return 0 if result.wasSuccessful() and result.testsRun else 1


def main():
    if "bpy" in sys.modules or os.path.basename(sys.executable or "").lower().startswith("blender"):
        return play_artist()
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("selftest", help="the parts that need no Blender")
    options = commands.add_parser("run", help="everything, in real Blenders")
    options.add_argument("--blender", action="append", required=True, help="a Blender program; repeat it for several")
    options.add_argument("--model", action="append", default=[], help="another rigged .glb to take there and back")
    options.add_argument("--keep", help="a new folder for the files, which are kept; otherwise they are deleted")
    options.add_argument("--only", help="only the cases whose name holds this text")
    options.add_argument("--jobs", type=int, default=3, help="how many Blenders run side by side")
    options = commands.add_parser("window", help="what only Blender's window shows, in one that opens")
    options.add_argument("--blender", action="append", required=True, help="a Blender program; repeat it for several")
    options.add_argument("--scale", type=float, default=1.0, help="Blender's interface scale, on top of the display's")
    options.add_argument("--size", default="1280x720", help="the window's size in pixels")
    options.add_argument("--keep", help="a new folder for the files and pictures of the steps; otherwise nothing is kept")
    chosen = parser.parse_args()
    sys.stdout.reconfigure(errors="backslashreplace")  # Paths hold letters a console may not have
    if chosen.command == "selftest":
        return selftest()
    if chosen.command == "window":
        return look(chosen)
    return run(chosen)


if __name__ == "__main__":
    code = main()
    if code:
        sys.exit(code)
