# SPDX-License-Identifier: GPL-3.0-or-later
"""Runs in the person's own Blender window, which Strata opened on a .blend: shows a clip at a frame, makes new clips, keeps every clip on
saving, tells Strata what was saved, and adds the Strata panel to the 3D view's sidebar.

Job: {"id": as a request's, "file": the .blend, "model": the name people know, "folder": a folder of the person's own for the files below, "clip": the key of the
clip to show (for an action without a key: its name), "action": the name Strata knows it by, which tells copies with one key apart,
"frame": counted from the clip's first one, "rate": the frames a second the scene goes back to (absent: they stay), "create": [{"name",
"key", and "numbers" (strata_blender.make_clip) or "from": the clip (as "clip" is) whose pose at "fromFrame" (counted from its first
one, absent: that one) it starts and ends with, "frames": its length}]}.
Files in "folder", each replaced in one step:
  request.json  Strata -> Blender: {"id", "clip", "action", "frame", "rate", "create"}: show another clip in the open window. One older
                than the job's file is an earlier window's and is left alone.
  state.json    Blender -> Strata: {"process", "file", "answered": the last request's or the job's id, "problem", "created": {key: action}, "leftOut"}.
                Removed when the window closes.
  saved.json    Blender -> Strata: {"file", "sha256", "size", "opened": the keys (or names) of the clips this window showed until then} of
                the last save from this window. Only such a file is taken by itself, and only clips that were opened are replaced unasked.
  taken.json    Strata -> Blender: {"sha256": of the save it is about, "text": what became of it, a sentence for the panel, "problem": true
                when that is bad news}.
Either side may read a file while the other replaces it, which Windows refuses: the scripts try again."""
import array
import atexit
import hashlib
import json
import os
import sys
import time
import traceback

sys.dont_write_bytecode = True
# At the end: a file here must never stand for a module of Python's or Blender's.
sys.path.append(os.path.dirname(os.path.abspath(__file__)))

import bpy
from bpy.app.handlers import persistent

import strata_blender
import strata_rules

POLL_SECONDS = 0.25
MOST_STATES = 24
# How often a file of Strata's that cannot be read is tried, once a poll, before its content counts as broken.
MOST_READS = 20


class Session:
    job = {}
    state = {}
    looked = False       # The window was arranged
    tab_tries = 20       # How often the Strata tab is still asked for: Blender knows a sidebar's tabs once it has drawn it
    stamps = {}          # {file of Strata's: when the content that was read last was written}
    reads = {}           # {file of Strata's: how often it could not be read since}
    unwritten = {}       # {file for Strata: content that could not be written yet}
    errors = set()       # What went wrong in the timer, each told once
    # Actions are known by their session_uid, which a rename and an undo keep.
    curves = {}          # {action: [its earlier states, the latest last]}
    shown = None         # The action on the armature
    opened = set()       # Every action that was on it in this window
    standing = {}        # {(path, index): value} of the channels it has no curves for, where they were not at rest when it was shown
    touched = True       # Something changed since the timer looked at the pose and the clips
    unkeyed = []         # Bones whose pose is not in the clip
    saved_clips = {}     # {action: (name, digest)} as in the file on disk
    changed = set()      # Actions that differ from it
    unsaved = False      # The clips are not as in the file on disk
    saved_hash = ""      # Of the last save from this window
    taken = {}           # What Strata said about a save
    notice = ""          # A sentence to show when the timer runs: a handler of a save cannot


def session_path(name):
    return os.path.join(Session.job["folder"], name)


def patiently(work, tries=12):
    """Does something with a file that another program may hold for a moment."""
    while True:
        try:
            return work()
        except OSError:
            tries -= 1
            if tries <= 0:
                raise
            time.sleep(0.015)


def write_json(name, content, tries=12):
    """Replaces a file for Strata. What cannot be written now is written by the timer, unless something newer took its place."""
    path = session_path(name)

    def replace():
        with open(path + ".part", "w", encoding="utf-8") as file:
            json.dump(content, file)
        os.replace(path + ".part", path)

    Session.unwritten[name] = content
    try:
        patiently(replace, tries)
        del Session.unwritten[name]
    except OSError as error:
        tell_error("Strata: %s could not be written yet: %s" % (name, error))


def written_at(name):
    """(time, size) of a file: two writes may fall into one tick of the file system's clock."""
    found = os.stat(session_path(name))
    return found.st_mtime_ns, found.st_size


def read_json(name):
    """A file of Strata's when it changed since the last call; None otherwise, also while it cannot be read. One that stays unreadable, or
    holds something else than an object, is a ValueError, once."""
    try:
        stamp = written_at(name)
    except FileNotFoundError:
        Session.stamps.pop(name, None)
        return None
    except OSError:
        return None  # Being replaced
    if stamp == Session.stamps.get(name):
        return None
    try:
        with open(session_path(name), encoding="utf-8") as file:
            content = json.load(file)
        if not isinstance(content, dict):
            raise ValueError("it holds no object")
    except (OSError, ValueError) as error:
        Session.reads[name] = Session.reads.get(name, 0) + 1
        if Session.reads[name] < MOST_READS:
            return None
        Session.stamps[name], Session.reads[name] = stamp, 0
        raise ValueError("%s could not be read: %s" % (name, error)) from error
    Session.stamps[name], Session.reads[name] = stamp, 0
    return content


def write_state(**changes):
    Session.state.update(changes)
    write_json("state.json", Session.state)


def tell_error(text):
    if text not in Session.errors:
        Session.errors.add(text)
        print(text, flush=True)


def is_our_file():
    """Whether the window still shows the file Strata opened: the person may open another one, or save a copy elsewhere."""
    try:
        return bool(bpy.data.filepath) and os.path.samefile(bpy.data.filepath, Session.job["file"])
    except OSError:
        return False


def window_context():
    """A 3D view to work in: timers and requests have no context of their own."""
    for window in bpy.context.window_manager.windows:
        for area in window.screen.areas:
            if area.type == "VIEW_3D":
                region = next((region for region in area.regions if region.type == "WINDOW"), None)
                if region:
                    return {"window": window, "area": area, "region": region}
    windows = bpy.context.window_manager.windows
    return {"window": windows[0]} if windows else {}


# --- Clips ---

def find_clip(armature, key, name=None):
    """The action of a clip: the one that carries the key, or an action without a key that is called so. A clip's name can be another's key,
    so names of actions with a key do not count. Copies carry their original's key: of several, the one called `name` or like the key."""
    actions = strata_blender.bone_actions(armature) + strata_blender.object_actions(armature)
    carriers = [a for a in actions if str(a.get(strata_blender.KEY_PROPERTY, "")) == key]
    if carriers:
        return next((a for wanted in (name, key) for a in carriers if a.name == wanted), carriers[0])
    return next((a for a in actions if strata_blender.KEY_PROPERTY not in a and a.name in (key, name)), None)


def shown_action(armature):
    return armature.animation_data.action if armature and armature.animation_data else None


def enter_pose_mode(armature):
    """Pose Mode on the armature, whatever was selected or open for editing."""
    view = bpy.context.view_layer
    if view.objects.active != armature:
        if view.objects.active and bpy.context.mode != "OBJECT":
            bpy.ops.object.mode_set(mode="OBJECT")
        for other in view.objects:
            other.select_set(False)
        armature.hide_set(False)
        armature.select_set(True)
        view.objects.active = armature
    if armature.mode != "POSE":
        bpy.ops.object.mode_set(mode="POSE")


def show_clip(armature, action, frame=None):
    scene = bpy.context.scene
    enter_pose_mode(armature)
    strata_blender.assign(armature, action)
    Session.shown, Session.standing = action.session_uid, {}
    Session.opened.add(action.session_uid)
    scene.use_preview_range = False
    scene.frame_start, scene.frame_end = strata_blender.whole_range(action)
    scene.frame_set(min(scene.frame_start + round(frame or 0), scene.frame_end))


def copy_pose(source, armature, name, from_frame, frames):
    """A new action that starts and ends with one pose of another. Every bone gets its keys, also one the other clip leaves at rest: what a
    person poses in between then fades in and out, instead of holding for the whole clip."""
    pose = {(curve.data_path, curve.array_index): curve.evaluate(from_frame) for curve in strata_blender.armature_curves(armature, source)}
    for bone in armature.pose.bones:
        for path in bone_paths(bone)[:2]:
            for index in range(CHANNELS[path.rpartition(".")[2]]):
                pose.setdefault((path, index), strata_rules.rest_value(path, index))
    action, bag = strata_blender.new_clip(armature, name)
    for (data_path, index), value in pose.items():
        path = strata_rules.split_bone_path(data_path)
        copied = strata_blender.new_curve(bag, data_path, index, path[0] if path else "Object Transforms")
        for frame in (0, frames):
            key = copied.keyframe_points.insert(frame, value)
            key.handle_left_type = key.handle_right_type = "AUTO_CLAMPED"
        copied.update()
    return action


def create_clips(armature, wanted):
    created, left_out = {}, []
    for clip in wanted:
        key = clip.get("key") or clip["name"]
        action = find_clip(armature, key)
        if action is None:  # Asked twice, a clip is made once: the person may have worked on it since
            if "numbers" in clip:
                action, missing = strata_blender.make_clip(armature, clip["name"], clip["numbers"])
                left_out += missing
            else:
                source = find_clip(armature, clip["from"])
                if source is None:
                    raise strata_blender.Refusal("The Blender file has no clip called %s to start from." % clip["from"])
                first, last = strata_blender.whole_range(source)
                action = copy_pose(source, armature, clip["name"], min(first + clip.get("fromFrame", 0), last), max(1, round(clip["frames"])))
            action[strata_blender.KEY_PROPERTY] = key
            remember(armature, action)
        created[key] = action.name
    return created, left_out


def serve(request):
    """Does what a job or a request asks: new clips, then the clip to show."""
    armature = strata_blender.find_armature(request.get("armature"))
    if armature is None:
        raise strata_blender.Refusal("The Blender file has no armature with bones.")
    if request.get("rate"):
        strata_blender.set_rate(bpy.context.scene, request["rate"])
    created, left_out = create_clips(armature, request.get("create", []))
    wanted = request.get("clip")
    action = find_clip(armature, wanted or "", request.get("action")) if wanted or request.get("action") else None
    if action is None and (wanted or request.get("action")):
        raise strata_blender.Refusal("The Blender file has no clip called %s." % (request.get("action") or wanted))
    if action is None and created:
        action = bpy.data.actions[list(created.values())[-1]]
    if action is not None:
        show_clip(armature, action, request.get("frame"))
    if created:
        bpy.ops.ed.undo_push(message="New Clip from Strata")
    return created, left_out


# --- Poses and keys ---

CHANNELS = {"location": 3, "rotation_quaternion": 4, "rotation_axis_angle": 4, "rotation_euler": 3, "scale": 3}


def bone_paths(bone):
    """The paths of what a person poses: a bone's place, its rotation in the bone's own mode, its scale."""
    rotation = {"QUATERNION": "rotation_quaternion", "AXIS_ANGLE": "rotation_axis_angle"}.get(bone.rotation_mode, "rotation_euler")
    return ['pose.bones["%s"].%s' % (bpy.utils.escape_identifier(bone.name), name) for name in ("location", rotation, "scale")]


def read_curves(armature, action):
    """Every curve of the clip as strata_rules reads it."""
    curves = {}
    for curve in strata_blender.armature_curves(armature, action):
        values = [0.0] * (2 * len(curve.keyframe_points))
        curve.keyframe_points.foreach_get("co", values)
        curves[(curve.data_path, curve.array_index)] = {round(frame, 3): value for frame, value in zip(values[::2], values[1::2])}
    return curves


def remember(armature, action, curves=None):
    states = Session.curves.setdefault(action.session_uid, [])
    states.append(curves if curves is not None else read_curves(armature, action))
    del states[:-MOST_STATES]


def remember_new_clips():
    armature = strata_blender.find_armature()
    for action in strata_blender.bone_actions(armature) if armature else []:
        if action.session_uid not in Session.curves:
            remember(armature, action)


def read_unkeyed(armature, action, frame):
    """{(path, index): value} of the pose that the clip does not play at a frame: what is lost at the next one."""
    curves = {(curve.data_path, curve.array_index): curve for curve in strata_blender.armature_curves(armature, action) if len(curve.keyframe_points)}
    driven = {driver.data_path for driver in armature.animation_data.drivers}
    found = {}
    for bone in armature.pose.bones:
        for path in bone_paths(bone):
            if path in driven:
                continue
            for index, value in enumerate(getattr(bone, path.rpartition(".")[2])):
                curve = curves.get((path, index))
                if curve is None:
                    rest = strata_rules.rest_value(path, index)
                    expected = (rest, Session.standing.get((path, index), rest))
                else:
                    expected = (value if curve.mute else curve.evaluate(frame),)
                if all(abs(value - other) > strata_rules.SAME * 10 for other in expected):
                    found[(path, index)] = value
    return found


def notice_shown_clip(armature, action):
    """Blender's own list of actions leaves bones the new clip does not key as the clip before had them: that is no pose of the person's."""
    Session.opened.add(action.session_uid)
    if action.session_uid != Session.shown:
        Session.shown, Session.standing = action.session_uid, {}
        keyed = {(curve.data_path, curve.array_index) for curve in strata_blender.armature_curves(armature, action)}
        Session.standing = {channel: value for channel, value in read_unkeyed(armature, action, bpy.context.scene.frame_current_final).items()
            if channel not in keyed}


def key_pose(armature, action, frame):
    """A pose that was changed but not keyed yet is keyed, so the button does not lose it."""
    notice_shown_clip(armature, action)
    curves = {(curve.data_path, curve.array_index): curve for curve in strata_blender.armature_curves(armature, action) if len(curve.keyframe_points)}
    unkeyed, first_keys = read_unkeyed(armature, action, frame), set()
    for channel, value in unkeyed.items():
        curve = curves.get(channel)
        if curve is None:
            first_keys.add(channel[0])
        else:
            curve.keyframe_points.insert(frame, value).interpolation = curve.keyframe_points[0].interpolation
    for path in first_keys:
        bone, _ = strata_rules.split_bone_path(path)
        armature.pose.bones[bone].keyframe_insert(path.rpartition(".")[2], frame=frame, group=bone)


def add_keys(armature, action, missing, interpolation):
    for curve in strata_blender.armature_curves(armature, action):
        values = missing.get((curve.data_path, curve.array_index))
        if not values:
            continue
        for frame, value in values.items():
            curve.keyframe_points.insert(frame, value, options={"FAST"})
        for key in curve.keyframe_points:
            key.interpolation = interpolation
            key.handle_left_type = key.handle_right_type = "AUTO_CLAMPED"
        curve.update()


def set_keys(armature, action, changes):
    for curve in strata_blender.armature_curves(armature, action):
        values = changes.get((curve.data_path, curve.array_index))
        if not values:
            continue
        for key in curve.keyframe_points:
            value = values.get(round(key.co.x, 3))
            if value is not None:
                # The handles go with their key: the curve keeps its shape there.
                key.handle_left.y += value - key.co.y
                key.handle_right.y += value - key.co.y
                key.co.y = value
        curve.update()


# --- Spread This Change ---

class STRATA_OT_spread_change(bpy.types.Operator):
    """Fade the pose you changed at this frame over the frames beside it. A clip from a file has a key on every frame, so a pose changed at one frame alone jerks"""
    bl_idname = "strata.spread_change"
    bl_label = "Spread This Change"
    bl_options = {"REGISTER", "UNDO"}

    reach: bpy.props.IntProperty(name="Frames Each Side", description="How many frames before and after the current one take part of the change",
        default=4, min=1, soft_max=24, max=250)
    keep_ends: bpy.props.BoolProperty(name="Keep Ends Equal", description="In a clip that ends in the pose it starts with, carry the change on "
        "round the end, so the clip still loops", default=True)

    @classmethod
    def poll(cls, context):
        armature = strata_blender.find_armature()
        return bool(armature and armature.animation_data and armature.animation_data.action and context.mode in ("POSE", "OBJECT"))

    def execute(self, context):
        armature = strata_blender.find_armature()
        action, frame = armature.animation_data.action, context.scene.frame_current
        if action.session_uid not in Session.curves:
            self.report({"WARNING"}, "Strata has not seen this clip before your change. Change the pose again, then press the button.")
            remember(armature, action)
            return {"CANCELLED"}
        if action.library:
            self.report({"WARNING"}, "The clip belongs to another file and cannot be changed here.")
            return {"CANCELLED"}
        key_pose(armature, action, frame)
        curves = read_curves(armature, action)
        original = strata_rules.closest_state(curves, Session.curves[action.session_uid], frame)
        reference = strata_rules.with_rest(original, curves)
        changed = strata_rules.changed_frames(curves, reference)
        if frame not in changed:
            others = sorted(changed)
            hint = " Frame %d has: go there first." % others[0] if others else " Pose a bone first."
            self.report({"WARNING"}, "Nothing has changed at frame %d.%s" % (frame, hint))
            return {"CANCELLED"}
        dense = strata_rules.is_dense(original, frame)
        missing = strata_rules.missing_keys(curves, original, frame)
        if missing:
            add_keys(armature, action, missing, "LINEAR" if dense else "BEZIER")
            curves = read_curves(armature, action)
        loops = self.keep_ends and strata_rules.ends_match(reference)
        changes = strata_rules.spread_change(curves, reference, frame, self.reach if dense else 0, loops)
        set_keys(armature, action, changes)
        remember(armature, action, strata_rules.without_frames(read_curves(armature, action), reference, changed - {frame}))
        context.scene.frame_set(frame)
        touch()
        if not dense:
            first = frame == min(frame for keys in reference.values() for frame in keys)
            self.report({"INFO"}, "The %s pose follows, so the clip still loops." % ("last" if first else "first") if changes else
                "This clip has no keys beside frame %d: Blender already eases into your pose." % frame)
            return {"FINISHED"}
        bones = {strata_rules.split_bone_path(path)[0] for path, _ in changes if strata_rules.split_bone_path(path)}
        frames = {other for keys in changes.values() for other in keys}
        self.report({"INFO"}, "Spread the change of %s over %d frames." % (strata_rules.listed(sorted(bones), 3), len(frames)))
        return {"FINISHED"}


# --- The panel ---

class STRATA_OT_show_clip(bpy.types.Operator):
    """Show this clip on the character"""
    bl_idname = "strata.show_clip"
    bl_label = "Show Clip"
    bl_options = {"REGISTER", "UNDO", "INTERNAL"}

    clip: bpy.props.StringProperty()

    def execute(self, context):
        armature = strata_blender.find_armature()
        action = bpy.data.actions.get(self.clip)
        if armature is None or action is None:
            return {"CANCELLED"}
        show_clip(armature, action)
        show_whole_clip()
        return {"FINISHED"}


class STRATA_OT_pose_bones(bpy.types.Operator):
    """Select the character's skeleton and switch to Pose Mode, where its bones are moved"""
    bl_idname = "strata.pose_bones"
    bl_label = "Pose the Bones"
    bl_options = {"REGISTER", "UNDO", "INTERNAL"}

    def execute(self, context):
        armature = strata_blender.find_armature()
        if armature is None:
            return {"CANCELLED"}
        enter_pose_mode(armature)
        return {"FINISHED"}


class STRATA_MT_clips(bpy.types.Menu):
    bl_idname = "STRATA_MT_clips"
    bl_label = "Clips"

    def draw(self, context):
        armature = strata_blender.find_armature()
        for action in strata_blender.bone_actions(armature) if armature else []:
            self.layout.operator("strata.show_clip", text=action.name, translate=False, icon="ACTION").clip = action.name


def wrap(text, width):
    """Lines of at most `width` characters: Blender cuts a longer label off."""
    lines = [""]
    for word in text.split():
        if lines[-1] and len(lines[-1]) + 1 + len(word) > width:
            lines.append("")
        lines[-1] += (" " if lines[-1] else "") + word
    return lines


def draw_text(layout, context, text, icon="NONE"):
    # A label's room follows the sidebar's width and the interface's scale.
    column = layout.column(align=True)
    column.scale_y = 0.8
    width = max(16, int(context.region.width / (7.2 * context.preferences.system.ui_scale)) - (5 if icon != "NONE" else 1))
    for number, line in enumerate(wrap(text, width)):
        column.label(text=line, icon=icon if number == 0 else "BLANK1" if icon != "NONE" else "NONE", translate=False)


class STRATA_PT_clips(bpy.types.Panel):
    bl_label = "Strata"
    bl_space_type = "VIEW_3D"
    bl_region_type = "UI"
    bl_category = "Strata"

    def draw(self, context):
        layout = self.layout
        armature = strata_blender.find_armature()
        if armature is None or not is_our_file():
            draw_text(layout, context, "This file is not the one Strata opened (%s). Saving it sends nothing to Strata." % os.path.basename(Session.job["file"]), "INFO")
            return
        layout.label(text=Session.job.get("model") or armature.name, icon="ARMATURE_DATA", translate=False)
        action = shown_action(armature)
        layout.menu("STRATA_MT_clips", text=action.name if action else "Choose a Clip", icon="ACTION", translate=False)
        whole_object = action and strata_blender.armature_curves(armature, action) and not strata_blender.moves_bones(armature, action)
        if whole_object or armature.mode != "POSE":
            # A click in Object Mode selects a body part, for which Ctrl+Tab offers other modes: the button always leads to the bones.
            box = layout.box()
            if whole_object:
                draw_text(box, context, "%s moves the whole object, not its bones. Key the bones in Pose Mode." % action.name, "ERROR")
            else:
                draw_text(box, context, "Bones are posed in Pose Mode.", "INFO")
            if armature.mode != "POSE":
                box.operator("strata.pose_bones", icon="POSE_HLT")
        if Session.unkeyed:
            draw_text(layout.box(), context, "The pose of %s has no key yet and will be lost. Press I, or Spread This Change."
                % strata_rules.listed(Session.unkeyed, 3), "ERROR")

        column = layout.column(align=True)
        column.prop(context.window_manager, "strata_reach")
        column.prop(context.window_manager, "strata_keep_ends")
        spread = column.operator("strata.spread_change", icon="SMOOTHCURVE")
        spread.reach, spread.keep_ends = context.window_manager.strata_reach, context.window_manager.strata_keep_ends
        draw_text(layout, context, *describe_save())


def describe_save():
    """What the panel says about saving, and its icon."""
    if Session.unsaved:
        return "Not saved yet. Ctrl+S sends your changes to Strata.", "FILE_TICK"
    if not Session.saved_hash:
        return "Ctrl+S sends your changes to Strata.", "FILE_TICK"
    if Session.taken.get("sha256") == Session.saved_hash and Session.taken.get("text"):
        return str(Session.taken["text"]), "ERROR" if Session.taken.get("problem") else "CHECKMARK"
    return "Saved. Strata takes your changes while the project is open in it, or when you open it.", "CHECKMARK"


# --- What the panel tells ---

@persistent
def touch(*_):
    Session.touched = True


def redraw_views():
    """Nothing else draws the panel again when only what it tells changed."""
    for window in bpy.context.window_manager.windows:
        for area in window.screen.areas:
            if area.type == "VIEW_3D":
                area.tag_redraw()


def digest(armature, action):
    """Changes with every edit of the clip's curves."""
    state = hashlib.sha256()
    for curve in strata_blender.armature_curves(armature, action):
        count = len(curve.keyframe_points)
        state.update(repr((curve.data_path, curve.array_index, curve.mute, len(curve.modifiers), count)).encode())
        for name in ("co", "handle_left", "handle_right"):
            values = array.array("f", bytes(8 * count))
            curve.keyframe_points.foreach_get(name, values)
            state.update(values.tobytes())
        kinds = array.array("i", bytes(4 * count))
        curve.keyframe_points.foreach_get("interpolation", kinds)
        state.update(kinds.tobytes())
    return state.hexdigest()


def note_saved_clips():
    """The clips as they are now are the ones in the file on disk."""
    armature = strata_blender.find_armature()
    Session.saved_clips = {action.session_uid: (action.name, digest(armature, action)) for action in strata_blender.bone_actions(armature)} if armature else {}
    Session.changed, Session.unsaved = set(), False
    touch()


def look_at_clips():
    """What the panel warns of: a pose without a key, and clips that are not saved. Only the clip on the armature is read: the others were
    when they were on it."""
    armature = strata_blender.find_armature()
    windows = bpy.context.window_manager.windows
    busy = any(window.screen.is_animation_playing or any(running.bl_idname.startswith("TRANSFORM_OT_") for running in window.modal_operators) for window in windows)
    if not Session.touched or armature is None or busy:
        return
    Session.touched = False
    action, unkeyed = shown_action(armature), []
    clips = {clip.session_uid: clip for clip in strata_blender.bone_actions(armature)}
    looked_at = Session.changed | {Session.shown}
    if action:
        notice_shown_clip(armature, action)
        looked_at.add(action.session_uid)
        found = read_unkeyed(armature, action, bpy.context.scene.frame_current_final)
        unkeyed = list(dict.fromkeys(strata_rules.split_bone_path(path)[0] for path, _ in found))
    Session.changed = {uid for uid in looked_at if uid in clips and digest(armature, clips[uid]) != Session.saved_clips.get(uid, ("", ""))[1]}
    unsaved = bool(Session.changed) or {uid: clip.name for uid, clip in clips.items()} != {uid: name for uid, (name, _) in Session.saved_clips.items()}
    if (unkeyed, unsaved) != (Session.unkeyed, Session.unsaved):
        Session.unkeyed, Session.unsaved = unkeyed, unsaved
        redraw_views()


# --- Saving, requests, the window ---

@persistent
def before_save(*_):
    armature = strata_blender.find_armature()
    if armature and is_our_file():
        strata_blender.prepare_actions(armature)


@persistent
def after_save(*_):
    if not is_our_file():
        return

    def read():
        content, size = hashlib.sha256(), 0
        with open(bpy.data.filepath, "rb") as file:
            while block := file.read(1 << 20):
                content.update(block)
                size += len(block)
        return content.hexdigest(), size

    armature = strata_blender.find_armature()
    action = shown_action(armature)
    if action:
        Session.opened.add(action.session_uid)
    opened = [str(clip.get(strata_blender.KEY_PROPERTY, clip.name)) for clip in bpy.data.actions if clip.session_uid in Session.opened]
    Session.saved_hash, size = patiently(read)
    write_json("saved.json", {"file": bpy.data.filepath, "sha256": Session.saved_hash, "size": size, "opened": opened})
    note_saved_clips()
    unkeyed = read_unkeyed(armature, action, bpy.context.scene.frame_current_final) if action else {}
    if unkeyed:
        bones = list(dict.fromkeys(strata_rules.split_bone_path(path)[0] for path, _ in unkeyed))
        Session.notice = "Saved without the pose of %s: it has no key yet. Press I to key it, then save again." % strata_rules.listed(bones, 3)
    redraw_views()


@persistent
def after_load(*_):
    Session.curves.clear()
    Session.shown, Session.unkeyed, Session.opened = None, [], set()
    remember_new_clips()
    note_saved_clips()


def show_message(text):
    if text and not bpy.app.background:
        with bpy.context.temp_override(**window_context()):
            bpy.context.window_manager.popup_menu(lambda menu, _: menu.layout.label(text=text, translate=False), title="Strata", icon="ERROR")


def answer(request):
    """Serves the job or a request and tells Strata how it went; what went wrong is also shown in the window."""
    problem, created, left_out = "", {}, []
    try:
        with bpy.context.temp_override(**window_context()):
            created, left_out = serve(request)
    except strata_blender.Refusal as refusal:
        problem = str(refusal)
    except Exception as error:  # The window belongs to the person: it goes on, and Strata tells what happened
        traceback.print_exc()
        problem = "%s: %s" % (type(error).__name__, error)
    touch()
    write_state(answered=request.get("id", 0), problem=problem, created=created, leftOut=left_out)
    show_message(problem)


def arrange_window():
    """Once, after the window was drawn: the character fills the view, and the sidebar is open."""
    context = window_context()
    if "area" not in context:
        return
    space = context["area"].spaces.active
    space.show_region_ui = True
    armature = strata_blender.find_armature()
    with bpy.context.temp_override(**context):
        if armature:
            bpy.ops.view3d.view_axis(type="FRONT")
            bpy.ops.view3d.view_orbit(angle=0.6, type="ORBITRIGHT")
            bpy.ops.view3d.view_orbit(angle=0.25, type="ORBITUP")
            bpy.ops.view3d.view_all(use_all_regions=False)
            space.region_3d.view_perspective = "PERSP"  # The front view above left it without
    show_whole_clip()


def show_whole_clip():
    """The timelines show the clip from end to end, not Blender's first 250 frames."""
    for window in bpy.context.window_manager.windows:
        for area in window.screen.areas:
            region = next((region for region in area.regions if region.type == "WINDOW"), None)
            if area.type == "DOPESHEET_EDITOR" and region:
                with bpy.context.temp_override(window=window, area=area, region=region):
                    if bpy.ops.action.view_all.poll():
                        bpy.ops.action.view_all()


def open_tab():
    """Shows the Strata tab, until it did once: then the sidebar is the person's."""
    Session.tab_tries -= 1
    context = window_context()
    if "area" not in context:
        return
    region = next((region for region in context["area"].regions if region.type == "UI"), None)
    try:
        if region.active_panel_category != "Strata":
            region.active_panel_category = "Strata"
        if region.active_panel_category == "Strata":
            Session.tab_tries = 0
        region.tag_redraw()
    except (AttributeError, TypeError):
        pass  # Not drawn yet, or closed: the tab is beside the one it shows


def look_after_window():
    if is_our_file():
        if not Session.looked:
            Session.looked = True
            arrange_window()
        elif Session.tab_tries > 0:
            open_tab()
        remember_new_clips()
        look_at_clips()


def take_request():
    try:
        request = read_json("request.json")
    except ValueError as error:
        write_state(problem="Strata's %s" % error)
        return
    if request is None:
        return
    if is_our_file():
        answer(request)
        show_whole_clip()
    else:
        write_state(answered=request.get("id", 0), problem="Another file is open in the Blender window.", created={}, leftOut=[])


def take_answer():
    taken = read_json("taken.json")
    if taken is not None:
        Session.taken = taken
        redraw_views()


def write_again():
    for name, content in list(Session.unwritten.items()):
        write_json(name, content, 1)


def show_notice():
    notice, Session.notice = Session.notice, ""
    show_message(notice)


@persistent
def poll():
    """Every quarter of a second: a request from Strata, clips made meanwhile, what the panel tells. Blender drops a timer whose function
    fails, and nobody would answer Strata any more: what goes wrong is told once, and the rest goes on."""
    for work in (look_after_window, take_request, take_answer, write_again, show_notice):
        try:
            work()
        except Exception:
            tell_error(traceback.format_exc())
    return POLL_SECONDS


def close():
    Session.unwritten.pop("state.json", None)
    write_again()
    try:
        if os.path.exists(session_path("state.json")):
            patiently(lambda: os.remove(session_path("state.json")))
    except OSError:
        pass  # Its process tells Strata that it is an old one


def start():
    Session.job = strata_blender.read_job()
    # What an earlier window left there is not for this one. What Strata wrote since it wrote the job is, though Blender was still starting.
    begun = os.stat(strata_blender.job_path()).st_mtime_ns
    for name in ("request.json", "taken.json"):
        if os.path.exists(session_path(name)) and written_at(name)[0] < begun:
            Session.stamps[name] = written_at(name)
    for registered in (STRATA_OT_spread_change, STRATA_OT_show_clip, STRATA_OT_pose_bones, STRATA_MT_clips, STRATA_PT_clips):
        bpy.utils.register_class(registered)
    manager = bpy.types.WindowManager
    manager.strata_reach = bpy.props.IntProperty(name="Frames Each Side", description="How many frames before and after the current one take part of the change",
        default=4, min=1, soft_max=24, max=250)
    manager.strata_keep_ends = bpy.props.BoolProperty(name="Keep Ends Equal", description="In a clip that ends in the pose it starts with, carry the "
        "change on round the end, so the clip still loops", default=True)
    bpy.app.handlers.save_pre.append(before_save)
    bpy.app.handlers.save_post.append(after_save)
    bpy.app.handlers.load_post.append(after_load)
    for changes in (bpy.app.handlers.depsgraph_update_post, bpy.app.handlers.frame_change_post, bpy.app.handlers.undo_post, bpy.app.handlers.redo_post):
        changes.append(touch)
    remember_new_clips()
    note_saved_clips()
    atexit.register(close)
    Session.state = {"process": os.getpid(), "file": Session.job["file"]}
    answer(Session.job)
    bpy.app.timers.register(poll, first_interval=POLL_SECONDS, persistent=True)


if __name__ == "__main__":
    start()
