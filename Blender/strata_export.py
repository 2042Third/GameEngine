# SPDX-License-Identifier: GPL-3.0-or-later
"""A saved .blend -> a .glb without meshes for every clip that changed. Runs in a Blender without a window and never saves the .blend.

Job: {"source": the .blend, "folder": where the clips go, "rate": the frames a second Strata recorded (absent: the file's own),
"joints": [{"name", "parent", "translation", "rotation", "scale"}] of the model's skeleton (absent: every bone that deforms),
"known": [{"key", "action", "fingerprint"}] of the clips Strata has, "actions": only these (absent: all), "all": also unchanged ones,
"otherRest": also a file whose bones rest elsewhere than the model's joints, as one that Blender's importer made with Guess Original Bind
Pose on: what a clip does not key then stands where the model's joints rest}.
Result: {"rate", "fileRate", "savedBy", "clips": [{"action", "key", "fingerprint", "cyclic", "frames", "changed", "file", "bytes"}] ("file"
and "bytes" of the exported ones), "wholeObject": [{"action", "fingerprint"}] of actions that move the armature and none of its bones, "leftOut": joints Blender
keeps as objects, which a clip cannot carry, "restsElsewhere": the bones that rest elsewhere, in words, "" without any}."""
import os
import sys

sys.dont_write_bytecode = True
# At the end: a file here must never stand for a module of Python's or Blender's.
sys.path.append(os.path.dirname(os.path.abspath(__file__)))

import bpy

import strata_blender
import strata_gltf
import strata_rules


def select_armature(armature):
    """Only the armature and what it hangs from is exported: no meshes."""
    view, scene = bpy.context.view_layer, bpy.context.scene
    for other in view.objects:
        other.select_set(False)
    chain, link = [], armature
    while link:
        chain.append(link)
        link = link.parent
    # People lock and hide a rig, or the collection it is in, and Blender then selects nothing. One of its own is neither; the file on disk
    # stays as it is.
    shown = bpy.data.collections.new("Strata")
    scene.collection.children.link(shown)
    for link in chain:
        shown.objects.link(link)
        link.hide_viewport = link.hide_select = False
    view.update()
    for link in chain:
        link.hide_set(False)
        link.select_set(True)
        if not link.select_get():
            raise RuntimeError("%s cannot be selected" % link.name)
    view.objects.active = armature


def refuse_scripted_drivers(reach):
    scripted = reach.scripted_drivers()
    if scripted:
        described = []
        for owner, path in scripted:
            bone = strata_rules.split_bone_path(path)
            described.append("%s of %s" % (bone[1], bone[0]) if bone else "%s of %s" % (path, owner))
        raise strata_blender.Refusal("Python drivers move this rig (%s). Strata never runs Python from a file, so these bones would stand "
            "still. In Blender, bake the clip: select all bones, Pose > Animation > Bake Action with Visual Keying on, then delete the drivers."
            % strata_rules.listed(described))


def export_clip(armature, action, target, rate, whole=False):
    """`whole`: also what stands still. Blender leaves out channels that stay at the file's own rest."""
    scene = bpy.context.scene
    strata_blender.assign(armature, action)
    first, last = strata_blender.whole_range(action)
    scene.frame_start, scene.frame_end = first, last
    expected = (last - first) / rate
    # The add-on's idea of a fractional rate is turned round (strata_blender.set_rate); a Blender that mends it shows by the length.
    for for_gltf in (True, False):
        strata_blender.set_rate(scene, rate, for_gltf)
        bpy.ops.export_scene.gltf(filepath=target, export_format="GLB", use_selection=True, export_animation_mode="ACTIONS",
            export_anim_single_armature=False, export_force_sampling=True, export_anim_slide_to_zero=True, export_def_bones=True,
            export_reset_pose_bones=True, export_frame_range=False, export_optimize_animation_keep_anim_armature=False,
            export_optimize_animation_size=not whole, export_yup=True, export_extras=False)
        exported = strata_gltf.Model(target)
        if armature.name not in exported.names:
            raise RuntimeError("Blender wrote %s without its rig" % action.name)
        if len(exported.clips) == 1 and abs(exported.clips[0].length - expected) < 0.25 / rate:
            return exported
        if not exported.clips or expected <= 0:
            break
    # A clip that never moves has no length of its own: Blender writes it at rest, or with one key.
    if len(exported.clips) <= 1 and (not exported.clips or exported.clips[0].length <= expected):
        return exported
    raise RuntimeError("Blender wrote %s with a length of %s instead of %.3f seconds" % (action.name, [clip.length for clip in exported.clips], expected))


def export(job):
    strata_blender.open_file(job["source"])
    scene = bpy.context.scene
    armature = strata_blender.find_armature(job.get("armature"))
    if armature is None:
        raise strata_blender.Refusal("The Blender file has no armature with bones.")
    if bpy.context.mode != "OBJECT":
        bpy.ops.object.mode_set(mode="OBJECT")
    file_rate = strata_blender.get_rate(scene)
    rate = job.get("rate") or file_rate
    joints = job.get("joints")
    if joints is not None:
        # A rig's root often does not deform, and Blender's exporter leaves such bones out: the model's own list decides.
        wanted = {joint["name"] for joint in joints}
        for bone in armature.data.bones:
            bone.use_deform = bone.name in wanted
    deforming = [bone.name for bone in armature.data.bones if bone.use_deform]
    reach = strata_blender.Reach(armature, deforming)
    refuse_scripted_drivers(reach)
    if armature.animation_data:
        for track in list(armature.animation_data.nla_tracks):
            armature.animation_data.nla_tracks.remove(track)
        armature.animation_data.action_blend_type = "REPLACE"
        armature.animation_data.action_influence = 1.0
    armature.data.pose_position = "POSE"

    strata_blender.assign(armature, None)
    actions = strata_blender.bone_actions(armature)
    rig = reach.describe()
    clips = [{"action": action.name, "key": str(action.get(strata_blender.KEY_PROPERTY, "")), "fingerprint": reach.fingerprint(action, rig),
        "cyclic": bool(action.use_cyclic), "frames": list(strata_blender.whole_range(action))} for action in actions]
    unchanged = strata_rules.find_unchanged(clips, job.get("known", []))
    select_armature(armature)
    left_out, moved, checked = [], {}, False
    objects = {other.name: other.parent_bone if other.parent == armature and other.parent_type == "BONE" else "" for other in bpy.data.objects}
    for number, (action, clip) in enumerate(zip(actions, clips)):
        clip["changed"] = clip["action"] not in unchanged
        if not (clip["changed"] or job.get("all")) or clip["action"] not in job.get("actions", [clip["action"]]):
            continue
        clip["file"] = os.path.join(job["folder"], "%d.glb" % number)
        if checked and moved:
            strata_blender.rest_as_model(armature, action, moved)
        exported = export_clip(armature, action, clip["file"], rate, bool(moved))
        if joints is not None and not checked:
            problems, left_out, moved = strata_rules.check_skeleton(joints, exported, set(deforming), objects)
            if moved and not job.get("otherRest"):
                problems.append(strata_rules.describe_moved(moved))
            if problems:
                raise strata_blender.Refusal("The skeleton in the Blender file is not the model's: %s." % "; ".join(problems))
            if moved:
                strata_blender.rest_as_model(armature, action, moved)
                export_clip(armature, action, clip["file"], rate, True)
            checked = True
        clip["bytes"] = os.path.getsize(clip["file"])
    return {"rate": rate, "fileRate": file_rate, "savedBy": list(bpy.data.version), "clips": clips,
        "wholeObject": [{"action": action.name, "fingerprint": reach.fingerprint(action, rig)} for action in strata_blender.object_actions(armature)],
        "leftOut": left_out,
        "restsElsewhere": strata_rules.describe_moved(moved) if moved else ""}


if __name__ == "__main__":
    strata_blender.run_job(export)
