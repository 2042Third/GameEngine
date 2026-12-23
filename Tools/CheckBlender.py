#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Runs Strata's Blender scripts (Blender/) in real Blenders and measures what comes back.

    python Tools/CheckBlender.py run --blender <blender.exe> [--blender <another>] [--model <a rigged .glb>] [--keep <folder>] [--only <text>]
    python Tools/CheckBlender.py selftest

"run" prepares the Third-Person sample's robot (and each --model), lets a script play the artist (edits, renames, copies, controls,
drivers, another frame rate), exports, and compares every clip with the model by the place of every joint. Run it before a change to
Blender/ is committed and when a new Blender appears; it takes about a minute for each Blender. No test runs it, since tests depend on no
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
    else:
        bones["Head"].use_connect = False
        bones["Head"].parent = bones["Hips"]
    bpy.ops.object.mode_set(mode="OBJECT")


def artist_session(bpy, strata_blender, armature, job, Quaternion):
    """The window's script without a window: new clips, the clip and frame it opens at, Spread This Change with undo, requests, saving."""
    import strata_session
    strata_session.start()
    session, seen = strata_session.Session, {}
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
    with open(os.path.join(job["folder"], "request.json"), "w", encoding="utf-8") as file:
        json.dump({"id": 7, "clip": "Idle", "frame": 5}, file)
    strata_session.poll()
    seen["asked"] = dict(session.state, shown=clip().name, frame=bpy.context.scene.frame_current)
    with open(os.path.join(job["folder"], "request.json"), "w", encoding="utf-8") as file:
        json.dump({"id": 8, "clip": "No Such Clip"}, file)
    os.utime(os.path.join(job["folder"], "request.json"), (1, 1))
    strata_session.poll()
    seen["askedWrongly"] = dict(session.state)
    # An action nothing uses would not be saved
    mine = bpy.data.actions.new("Mine")
    strata_blender.assign(armature, mine)
    head.keyframe_insert("rotation_quaternion", frame=1)
    head.keyframe_insert("rotation_quaternion", frame=9)
    strata_blender.assign(armature, bpy.data.actions["Idle"])
    mine.use_fake_user = False
    bpy.ops.wm.save_mainfile()
    print("\n" + RESULT + json.dumps(seen), flush=True)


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

    def run(self, script, job, name, file=None):
        """Runs a script as Strata does; the result it printed, and the seconds."""
        job_path, log_path = self.path(name + ".json"), self.path(name + ".log")
        with open(job_path, "w", encoding="utf-8") as output:
            json.dump(job, output, ensure_ascii=False)
        command = [self.blender, "--background", "--factory-startup", "--disable-autoexec", "--offline-mode", "--python-exit-code", "1"]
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


def make_uneven_rate(source, target):
    """The robot at 24000/1001 frames a second: every key time a thousandth later, patched in place."""
    model = strata_gltf.Model(source)
    with open(source, "rb") as file:
        data = bytearray(file.read())
    length = struct.unpack_from("<I", data, 12)[0]
    binary = 20 + length + 8
    for index in {sampler["input"] for animation in model.json["animations"] for sampler in animation["samplers"]}:
        accessor = model.json["accessors"][index]
        view = model.json["bufferViews"][accessor["bufferView"]]
        for k in range(accessor["count"]):
            offset = binary + view.get("byteOffset", 0) + accessor.get("byteOffset", 0) + k * view.get("byteStride", 4)
            struct.pack_into("<f", data, offset, struct.unpack_from("<f", data, offset)[0] * 1.001)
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
    strata_blender.assign(armature, None)
    bpy.ops.export_scene.gltf(filepath=job["target"][:-6] + ".glb", export_format="GLB", export_animations=False)


def case_nothing_changed(bench, model, prepared):
    """A save without a change exports nothing."""
    _, target = bench.artist("nothing", prepared["file"], "same")
    result = bench.export(target, "same", known=known_of(prepared["export"]), rate=prepared["rate"], joints=joints_of(model))
    expect(not any(clip["changed"] for clip in result["clips"]), "changed: %s" % [c["action"] for c in result["clips"] if c["changed"]])
    return "none of %d clips, %.1f s" % (len(result["clips"]), bench.seconds["export"])


def case_edits(bench, model, prepared):
    """Exactly the changed clips are exported, with the keys they carry."""
    _, target = bench.artist("edits", prepared["file"], "edits")
    result = bench.export(target, "edits", known=known_of(prepared["export"]), rate=prepared["rate"], joints=joints_of(model))
    changed = {clip["action"]: clip["key"] for clip in result["clips"] if "file" in clip}
    expect(changed == {"Stroll": "Walking", "Idle Tired": "Idle", "Nod": ""}, "changed: %s" % changed)
    expect(result["wholeObject"] == ["Slide"], "whole object: %s" % result["wholeObject"])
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
    make_uneven_rate(ROBOT, source)
    uneven = strata_gltf.Model(source)
    result = bench.prepare(source, "uneven")
    worst, compared = worst_clip(uneven, result["export"])
    expect(result["wholeFrames"] and abs(result["rate"] - 23.976) < 0.001 and abs(result["export"]["fileRate"] - result["rate"]) < 1e-3, "rate %s" % result["rate"])
    expect(compared == len(uneven.clips) and worst[0] * uneven.height() <= TOLERANCE_UNITS, "%s off by %.4f" % (worst[1], worst[0] * uneven.height()))
    return "%d clips at %.3f frames a second within %.4f units" % (compared, result["rate"], worst[0] * uneven.height())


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
    words = {"rename": "no bone named Head", "delete": "no bone named Torso", "move": "elsewhere in the rest pose", "hang": "Head hangs from Hips"}
    for change, word in words.items():
        _, target = bench.artist("skeleton", prepared["file"], "skeleton-" + change, change=change)
        refused = bench.export(target, "skeleton-" + change, rate=24, joints=joints_of(model), actions=["Idle"]).get("refused", "")
        expect(word in refused, "%s: %s" % (change, refused or "not refused"))
    return "%d changes told" % len(words)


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


CASES = [case_parts, case_nothing_changed, case_edits, case_controls, case_rate, case_uneven_rate, case_leg_off, case_numbers, case_deleted,
    case_drivers, case_skeleton, case_without_bones, case_other_animal, case_session]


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
        bench = Bench(blender, folder)
        prepared = bench.prepare(ROBOT, "robot")
        expect("refused" not in prepared, prepared.get("refused"))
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


# --- What needs no Blender ---

def build_gltf(nodes, skins=(), clips=()):
    """A .gltf document. `nodes`: [(name, parent index or None, translation, more)], `clips`: [(name, {(node, path): (times, values)})]."""
    import base64
    data, views, accessors = bytearray(), [], []

    def add(values):
        width = len(values[0])
        views.append({"buffer": 0, "byteOffset": len(data), "byteLength": 4 * width * len(values)})
        data.extend(struct.pack("<%df" % (width * len(values)), *(x for value in values for x in value)))
        accessors.append({"bufferView": len(views) - 1, "componentType": 5126, "count": len(values), "type": {1: "SCALAR", 3: "VEC3", 4: "VEC4"}[width]})
        return len(accessors) - 1

    document = {"asset": {"version": "2.0"}, "nodes": [dict({"name": name, "translation": list(translation)}, **more) for name, _, translation, more in nodes]}
    for index, (_, parent, _, _) in enumerate(nodes):
        if parent is not None:
            document["nodes"][parent].setdefault("children", []).append(index)
    document["skins"] = [{"joints": list(joints)} for joints in skins]
    animations = []
    for name, channels in clips:
        samplers = [{"input": add([(t,) for t in times]), "output": add(values)} for times, values in channels.values()]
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

        def walker(self, attached=True, pole=True):
            """Hips with a leg of two bones; the foot and the knee's pole hang from the root. The leg bends in both keys."""
            bend = turn(0.6), turn(-1.2)
            # Where the shin ends with the hip at (0, 2, 0): two units of length one turned about x
            foot = lambda a, b: (0.0, 2 - math.cos(a) - math.cos(a + b), -math.sin(a) - math.sin(a + b))
            nodes = [("Root", None, (0, 0, 0), {}), ("Hips", 0, (0, 2, 0), {}), ("Thigh", 1, (0, 0, 0), {}), ("Shin", 2, (0, -1, 0), {}),
                ("Shin_end", 3, (0, -1, 0), {}), ("Foot", 0, (0, 0, 0), {}), ("Pole", 0, (0, 1, -3), {})]
            times = [0.0, 1.0]
            channels = {(2, "rotation"): (times, [bend[0], turn(0.9)]), (3, "rotation"): (times, [bend[1], turn(-1.8)]),
                (5, "translation"): (times, [foot(0.6, -1.2), foot(0.9, -1.8)] if attached else [(0, 0, 0), (0, 0, 0)])}
            joints = [0, 1, 2, 3, 5] + ([6] if pole else [])
            if not pole:
                nodes = nodes[:6]
            return self.model(build_gltf(nodes, [joints], [("Walk", channels)]))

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

        def test_compares_clips(self):
            model = self.walker()
            clip = model.clips[0]
            self.assertEqual(strata_rules.compare_clips(model, clip, model, clip)["place"], 0)
            other = self.walker(attached=False)
            difference = strata_rules.compare_clips(model, clip, other, other.clips[0])
            self.assertEqual(difference["joint"], "Foot")
            self.assertGreater(difference["place"], 0.05)

        def test_checks_the_skeleton(self):
            rows = [("Armature", None, (0, 0, 0), {"scale": [100, 100, 100]}), ("Root", 0, (0, 0, 0), {}), ("Hips", 1, (0, 0.01, 0), {}), ("Head", 2, (0, 0.01, 0), {})]
            joints = joints_of(self.model(build_gltf(rows, [[1, 2, 3]])))
            self.assertEqual([joint["name"] for joint in joints], ["Armature", "Root", "Hips", "Head"])
            check = lambda rows, bones=("Root", "Hips", "Head"), extra=(): strata_rules.check_skeleton(joints + list(extra), self.model(build_gltf(rows)), set(bones), objects)
            objects = {"Armature": "", "Lid": "", "Head": "Head"}  # A body part may be called like its bone
            self.assertEqual(check(rows), ([], []))
            lid = {"name": "Lid", "parent": "", "translation": (0, 0, 0), "rotation": (0, 0, 0, 1), "scale": (1, 1, 1)}
            self.assertEqual(check(rows, extra=[lid]), ([], ["Lid"]))
            # An armature called like one of its bones is not taken for it.
            self.assertEqual(check([("Root",) + rows[0][1:]] + rows[1:]), ([], []))
            moved = rows[:3] + [("Head", 2, (0, 0.0101, 0), {})]
            self.assertIn("Head stands elsewhere", check(moved)[0][0])
            self.assertEqual(check(rows[:3] + [("Head", 2, (0, 0.010001, 0), {})])[0], [])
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
            self.assertIs(strata_rules.closest_state(changed, [first, spread]), first)
            self.assertIs(strata_rules.closest_state(spread, [first, spread]), spread)
            self.assertTrue(strata_rules.is_dense(first, 3))
            self.assertFalse(strata_rules.is_dense(self.curves(frames=(0, 12, 24)), 12))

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
    chosen = parser.parse_args()
    if chosen.command == "selftest":
        return selftest()
    return run(chosen)


if __name__ == "__main__":
    code = main()
    if code:
        sys.exit(code)
