# SPDX-License-Identifier: GPL-3.0-or-later
"""A model file -> a .blend a person can animate in. Runs in a Blender without a window.

Job: {"source": the .glb or .gltf, "target": the .blend to write, "create": optional, [{"name", "key", "numbers"}] (strata_blender.make_clip)
of the clips Strata has beside the model's own, which a lost .blend held; one with a model's clip's key takes its place, "export":
optional, a job for strata_export.py without "source": the first export of the new file, which later ones are compared with}.
Result: {"file", "bytes", "rate", "wholeFrames", "clips": [{"key", "action"}], "legs", "legsLeftOut", "connected", "autoIK", "worst": the
farthest a joint moved in any clip, as a share of the model's height, "leftOut": joints of "create" without a bone, "export"}."""
import os
import re
import sys

sys.dont_write_bytecode = True
# At the end: a file here must never stand for a module of Python's or Blender's.
sys.path.append(os.path.dirname(os.path.abspath(__file__)))

import bpy
from mathutils import Matrix, Vector

import strata_blender
import strata_gltf
import strata_rules

# The most a joint may move in any clip, as a share of the model's height, for a control or a connection to stay.
TOLERANCE = 0.005
# glTF is Y up, Blender Z up.
TO_BLENDER = Matrix(((1, 0, 0, 0), (0, 0, -1, 0), (0, 1, 0, 0), (0, 0, 0, 1)))


def import_model(source, rate):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    strata_blender.set_rate(scene, rate, for_gltf=True)
    try:
        # The guess would replace the rest pose with the skin's bind pose: every clip of the file is relative to the rest pose.
        bpy.ops.import_scene.gltf(filepath=source, guess_original_bind_pose=False, bone_heuristic="BLENDER")
    except RuntimeError as error:
        raise strata_blender.Refusal("Blender cannot import the model: %s" % str(error).strip()) from error
    strata_blender.set_rate(scene, rate)
    # The importer's bone shapes: shown instead of bones, they hide where a bone ends.
    for armature in bpy.data.objects:
        if armature.type == "ARMATURE":
            for bone in armature.pose.bones:
                bone.custom_shape = None
    shapes = bpy.data.collections.get("glTF_not_exported")
    if shapes:
        for shape in list(shapes.objects):
            bpy.data.objects.remove(shape)
        bpy.data.collections.remove(shapes)
    if bpy.data.images:
        bpy.ops.file.pack_all()
    return scene


def restore_parts(model, armature):
    """Rigid parts hang from bones. Blender's importer (4.5 to 5.3) puts them elsewhere when the armature is scaled: each is put where the
    model has it. Returns {object: its place at rest}."""
    world = model.world()
    nodes = {}
    for node, content in enumerate(model.nodes):
        parent = model.parents[node]
        if parent is not None and node not in model.joints:
            nodes.setdefault(model.names[parent], []).append(node)
    parts = {}
    for part in bpy.data.objects:
        if part.parent != armature or part.parent_type != "BONE":
            continue
        candidates = nodes.get(part.parent_bone, [])
        name = re.sub(r"\.\d{3}$", "", part.name)
        found = [node for node in candidates if model.names[node] in (part.name, name)] or candidates
        if len(found) == 1:
            matrix = Matrix([list(row) for row in world[found[0]]] + [[0, 0, 0, 1]])
            parts[part] = TO_BLENDER @ matrix @ TO_BLENDER.inverted()
        else:
            parts[part] = part.matrix_world.copy()
    return parts


def sample_clips(armature, actions, moments=13):
    """Every clip's joints at some whole frames: {action name: [(frame, {bone: matrix})]}."""
    scene, sampled = bpy.context.scene, {}
    for action in actions:
        strata_blender.assign(armature, action)
        first, last = strata_blender.whole_range(action)
        frames = sorted({round(first + (last - first) * k / (moments - 1)) for k in range(moments)})
        poses = []
        for frame in frames:
            scene.frame_set(frame)
            poses.append((frame, strata_blender.evaluated_bones(armature)))
        sampled[action.name] = poses
    return sampled


def measure(before, after, size, names=None):
    """The farthest a joint moved between two samplings: (share of the size, bone, action)."""
    return max((((after[action][k][1][bone].translation - matrix.translation).length / size, bone, action)
        for action, poses in before.items() for k, (_, pose) in enumerate(poses) for bone, matrix in pose.items() if names is None or bone in names),
        default=(0.0, "", ""))


def check_against_model(model, armature, sampled, rate):
    """The farthest any joint is from where the model's own file has it, at the frames the file has keys for."""
    nodes, height = model.named_nodes(), model.height()
    clips = {clip.name: clip for clip in model.clips}
    worst = (0.0, "", "")
    for action, poses in sampled.items():
        clip = clips.get(action)
        if clip is None:
            continue
        for frame, pose in poses:
            if not clip.is_keyed(frame / rate):
                continue
            places = model.places(clip.pose(frame / rate))
            for bone, matrix in pose.items():
                if bone in nodes:
                    place = TO_BLENDER.inverted() @ (armature.matrix_world @ matrix.translation)
                    worst = max(worst, ((place - Vector(places[nodes[bone]])).length / height, bone, action))
    return worst


def lengthen_bones(armature, legs, size, moved):
    """glTF knows joints, not bones: each bone gets a length to its child, along its own axis, so no joint and no axis turns. Children
    that stand on their parent's axis and never leave it are connected, which is what Blender's Auto IK pulls along."""
    ends = {leg["lower"]: leg["end"] for leg in legs}
    bpy.ops.object.mode_set(mode="EDIT")
    bones = armature.data.edit_bones
    joined = []
    for bone in bones:
        axis = (bone.tail - bone.head).normalized()
        best = 0.0
        for child in [bones[ends[bone.name]]] if bone.name in ends else bone.children:
            away = child.head - bone.head
            if away.length > size * 1e-3 and away.normalized().dot(axis) > 0.99999:
                if child.parent == bone and child.name not in moved:
                    joined.append((child.name, away.length))
                best = max(best, away.length)
        # A joint without a child on its axis: short, but long enough to see and click.
        bone.length = best or size * 0.06
    connected = []
    for name, length in joined:
        child = bones[name]
        if (child.head - child.parent.tail).length < size * 1e-4:
            child.use_connect = True
            connected.append(name)
    bpy.ops.object.mode_set(mode="OBJECT")
    return connected


def hold_first_pose(armature, actions):
    """A clip whose keys begin later stands still until then. The export counts from an action's first key, so it gets one at the start."""
    for action in actions:
        if action.frame_range[0] > 1e-3:
            for curve in strata_blender.armature_curves(armature, action):
                first = curve.keyframe_points[0]
                key = curve.keyframe_points.insert(0, first.co.y)
                key.interpolation = curve.keyframe_points[min(1, len(curve.keyframe_points) - 1)].interpolation


def find_moved_bones(armature, actions, size):
    """Bones that a clip moves away from where they stand: a connected bone could not."""
    moved = set()
    for action in actions:
        for curve in strata_blender.armature_curves(armature, action):
            path = strata_rules.split_bone_path(curve.data_path)
            if path and path[1] == "location" and any(abs(key.co.y) > size * 1e-4 for key in curve.keyframe_points):
                moved.add(path[0])
    return moved


def add_leg(armature, leg):
    """Inverse kinematics from the leg's end, so that moving the foot moves the leg. The knee's side is the pole's, as at rest."""
    lower, upper = armature.pose.bones[leg["lower"]], armature.pose.bones[leg["upper"]]
    constraint = lower.constraints.new("IK")
    constraint.name = strata_blender.LEG_CONSTRAINT
    constraint.target, constraint.subtarget, constraint.chain_count = armature, leg["end"], 2
    if leg["pole"]:
        base, tip = upper.bone.matrix_local, lower.bone.tail_local
        hip, pole = base.translation, armature.data.bones[leg["pole"]].head_local
        axis = upper.bone.tail_local - hip
        toward = (tip - hip).cross(pole - hip).cross(axis)
        if toward.length > 1e-9:
            constraint.pole_target, constraint.pole_subtarget = armature, leg["pole"]
            across = base.to_3x3().col[0]
            angle = across.angle(toward)
            constraint.pole_angle = -angle if across.cross(toward).dot(axis) > 0 else angle
    return constraint


def add_legs(armature, actions, legs, size):
    """Adds the leg controls and keeps those that change no clip. Returns (kept, left out)."""
    if not legs:
        return [], []
    before = sample_clips(armature, actions)
    constraints = {leg["lower"]: add_leg(armature, leg) for leg in legs}
    after = sample_clips(armature, actions)
    left_out = []
    for leg in legs:
        distance, _, _ = measure(before, after, size, {leg["upper"], leg["lower"], leg["end"]})
        if distance > TOLERANCE:
            left_out.append(leg["lower"])
            armature.pose.bones[leg["lower"]].constraints.remove(constraints[leg["lower"]])
    return [leg["lower"] for leg in legs if leg["lower"] not in left_out], left_out


def prepare(job):
    try:
        model = strata_gltf.Model(job["source"])
    except strata_gltf.GltfError as error:
        raise strata_blender.Refusal("The model cannot be read: %s." % str(error).rstrip(".")) from error
    if not model.joints:
        raise strata_blender.Refusal("The model has no bones: its animation moves whole objects, and there is nothing to pose.")
    rate, whole = strata_rules.find_rate([time for clip in model.clips for channel in clip.channels.values() for time in channel.times])
    scene = import_model(job["source"], rate)
    armature = strata_blender.find_armature()
    if armature is None:
        raise strata_blender.Refusal("Blender found no bones in the model.")
    view, size = bpy.context.view_layer, strata_blender.get_size(armature)
    actions = strata_blender.bone_actions(armature)
    data = armature.animation_data
    while data and data.nla_tracks:
        data.nla_tracks.remove(data.nla_tracks[0])
    hold_first_pose(armature, actions)
    strata_blender.assign(armature, None)
    armature.data.pose_position = "REST"
    view.update()
    parts = restore_parts(model, armature)
    for part, matrix in parts.items():
        part.matrix_world = matrix
    armature.data.pose_position = "POSE"
    view.update()

    imported = sample_clips(armature, actions)
    distance, bone, action = check_against_model(model, armature, imported, rate)
    if distance > TOLERANCE:
        raise strata_blender.Refusal("Blender %d.%d reads the model differently: in %s, %s stands %.1f%% of the model's height away from its place."
            % (*bpy.app.version[:2], action, bone, distance * 100))

    names = {bone.name for bone in armature.data.bones}
    legs = [leg for leg in strata_rules.find_legs(model) if {leg["upper"], leg["lower"], leg["end"]} <= names]
    view.objects.active = armature
    armature.hide_set(False)
    armature.select_set(True)
    connected = lengthen_bones(armature, legs, size, find_moved_bones(armature, actions, size))
    if connected and measure(imported, sample_clips(armature, actions), size)[0] > TOLERANCE / 10:
        bpy.ops.object.mode_set(mode="EDIT")
        for name in connected:
            armature.data.edit_bones[name].use_connect = False
        bpy.ops.object.mode_set(mode="OBJECT")
        connected = []
    kept, left_out = add_legs(armature, actions, legs, size)
    worst = measure(imported, sample_clips(armature, actions), size)
    if worst[0] > TOLERANCE:
        raise strata_blender.Refusal("Preparing the model would change its clip %s (%s moves by %.1f%% of the model's height)."
            % (worst[2], worst[1], worst[0] * 100))
    # A bone's length moves what hangs from its end.
    strata_blender.assign(armature, None)
    armature.data.pose_position = "REST"
    view.update()
    for part, matrix in parts.items():
        part.matrix_world = matrix
    armature.data.pose_position = "POSE"

    armature.show_in_front = True
    armature.pose.use_auto_ik = bool(connected)
    # A clip's key can be another clip's name by now, so only the model's own clips are looked up by it, before there are others.
    left_out_joints, kept_keys = [], {clip["key"] for clip in job.get("create", [])}
    for replaced in [action for action in actions if action.name in kept_keys]:
        actions.remove(replaced)
        bpy.data.actions.remove(replaced)
    for clip in job.get("create", []):
        action, missing = strata_blender.make_clip(armature, clip["name"], clip["numbers"])
        action[strata_blender.KEY_PROPERTY] = clip["key"]
        actions.append(action)
        left_out_joints += missing
    clips = []
    for action in actions:
        action.use_fake_user = True
        # Kept through a rename, an edit and a save: what tells Strata which clip an action is.
        if strata_blender.KEY_PROPERTY not in action:
            action[strata_blender.KEY_PROPERTY] = action.name
        clips.append({"key": action[strata_blender.KEY_PROPERTY], "action": action.name})
    if actions:
        strata_blender.assign(armature, actions[0])
        scene.frame_start, scene.frame_end = strata_blender.whole_range(actions[0])
        scene.frame_set(scene.frame_start)
    # The import leaves every part selected, which outlines them all while the person poses.
    for other in view.objects:
        other.select_set(other == armature)
    bpy.ops.object.mode_set(mode="POSE")
    bpy.ops.wm.save_as_mainfile(filepath=job["target"], compress=True, check_existing=False)
    result = {"file": job["target"], "bytes": os.path.getsize(job["target"]), "rate": rate, "wholeFrames": whole, "clips": clips, "legs": kept,
        "legsLeftOut": left_out, "connected": connected, "autoIK": bool(connected), "worst": worst[0], "leftOut": sorted(set(left_out_joints))}
    if "export" in job:
        import strata_export
        result["export"] = strata_export.export(dict(job["export"], source=job["target"], rate=rate))
    return result


if __name__ == "__main__":
    strata_blender.run_job(prepare)
