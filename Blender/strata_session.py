# SPDX-License-Identifier: GPL-3.0-or-later
"""Runs in the person's own Blender window, which Strata opened on a .blend: shows a clip at a frame, makes new clips, keeps every clip on
saving, tells Strata what was saved, and adds the Strata panel to the 3D view's sidebar.

Job: {"file": the .blend, "model": the name people know, "folder": a folder of the person's own for the files below, "clip": the action
to show (or a clip's key), "frame", "create": [{"name", "key", and "numbers" (strata_blender.make_clip) or "from": an action whose pose at
"fromFrame" the clip starts and ends with, "frames": its length}]}.
Files in "folder", each replaced in one step:
  request.json  Strata -> Blender: {"id", "clip", "frame", "create"}: show another clip in the open window.
  state.json    Blender -> Strata: {"process", "file", "answered": the last request's id, "problem", "created": {key: action}, "leftOut"}.
                Removed when the window closes.
  saved.json    Blender -> Strata: {"file", "sha256", "size"} of the last save from this window. Only such a file is taken by itself."""
import atexit
import hashlib
import json
import os
import sys

sys.dont_write_bytecode = True
# At the end: a file here must never stand for a module of Python's or Blender's.
sys.path.append(os.path.dirname(os.path.abspath(__file__)))

import bpy
from bpy.app.handlers import persistent

import strata_blender
import strata_rules

POLL_SECONDS = 0.25
MOST_STATES = 24


class Session:
    job = {}
    state = {}
    request_stamp = None
    looked = False       # The window was arranged
    tab_tries = 20       # How often the Strata tab is still asked for: Blender knows a sidebar's tabs once it has drawn it
    curves = {}          # {action name: [its earlier states, the latest last]}


def session_path(name):
    return os.path.join(Session.job["folder"], name)


def write_json(name, content):
    path = session_path(name)
    with open(path + ".part", "w", encoding="utf-8") as file:
        json.dump(content, file)
    os.replace(path + ".part", path)


def write_state(**changes):
    Session.state.update(changes)
    write_json("state.json", Session.state)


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

def find_clip(armature, name):
    """The action called `name`, or the one that carries it as its key."""
    actions = strata_blender.bone_actions(armature) + strata_blender.object_actions(armature)
    return next((a for a in actions if a.name == name), None) or next((a for a in actions if a.get(strata_blender.KEY_PROPERTY) == name), None)


def show_clip(armature, action, frame=None):
    scene, view = bpy.context.scene, bpy.context.view_layer
    if view.objects.active != armature:
        if view.objects.active and bpy.context.mode != "OBJECT":
            bpy.ops.object.mode_set(mode="OBJECT")
        for other in view.objects:
            other.select_set(False)
        armature.hide_set(False)
        armature.select_set(True)
        view.objects.active = armature
    strata_blender.assign(armature, action)
    scene.use_preview_range = False
    scene.frame_start, scene.frame_end = strata_blender.whole_range(action)
    scene.frame_set(scene.frame_start if frame is None else round(frame))
    if armature.mode != "POSE":
        bpy.ops.object.mode_set(mode="POSE")


def copy_pose(source, armature, name, from_frame, frames):
    """A new action that starts and ends with one pose of another: the curves of every control the other one moves, two keys each."""
    action, bag = strata_blender.new_clip(armature, name)
    for curve in strata_blender.armature_curves(armature, source):
        path = strata_rules.split_bone_path(curve.data_path)
        value = curve.evaluate(from_frame)
        copied = strata_blender.new_curve(bag, curve.data_path, curve.array_index, path[0] if path else "Object Transforms")
        for frame in (0, frames):
            key = copied.keyframe_points.insert(frame, value)
            key.handle_left_type = key.handle_right_type = "AUTO_CLAMPED"
        copied.update()
    return action


def create_clips(armature, wanted):
    created, left_out = {}, []
    for clip in wanted:
        key = clip.get("key") or clip["name"]
        action = find_clip(armature, key) if any(a.get(strata_blender.KEY_PROPERTY) == key for a in bpy.data.actions) else None
        if action is None:  # Asked twice, a clip is made once: the person may have worked on it since
            if "numbers" in clip:
                action, missing = strata_blender.make_clip(armature, clip["name"], clip["numbers"])
                left_out += missing
            else:
                source = find_clip(armature, clip["from"])
                if source is None:
                    raise strata_blender.Refusal("The Blender file has no clip called %s to start from." % clip["from"])
                action = copy_pose(source, armature, clip["name"], clip.get("fromFrame", strata_blender.whole_range(source)[0]), max(1, round(clip["frames"])))
            action[strata_blender.KEY_PROPERTY] = key
        remember(armature, action)
        created[key] = action.name
    return created, left_out


def serve(request):
    """Does what a job or a request asks: new clips, then the clip to show."""
    armature = strata_blender.find_armature(request.get("armature"))
    if armature is None:
        raise strata_blender.Refusal("The Blender file has no armature with bones.")
    created, left_out = create_clips(armature, request.get("create", []))
    wanted = request.get("clip")
    action = find_clip(armature, wanted) if wanted else None
    if wanted and action is None:
        raise strata_blender.Refusal("The Blender file has no clip called %s." % wanted)
    if action is None and created:
        action = bpy.data.actions[list(created.values())[-1]]
    if action is not None:
        show_clip(armature, action, request.get("frame"))
    if created:
        bpy.ops.ed.undo_push(message="New Clip from Strata")
    return created, left_out


# --- Spread This Change ---

def read_curves(armature, action):
    """Every curve of the clip as strata_rules reads it."""
    curves = {}
    for curve in strata_blender.armature_curves(armature, action):
        values = [0.0] * (2 * len(curve.keyframe_points))
        curve.keyframe_points.foreach_get("co", values)
        curves[(curve.data_path, curve.array_index)] = {round(frame, 3): value for frame, value in zip(values[::2], values[1::2])}
    return curves


def remember(armature, action, curves=None):
    states = Session.curves.setdefault(action.name, [])
    states.append(curves if curves is not None else read_curves(armature, action))
    del states[:-MOST_STATES]


def remember_new_clips():
    armature = strata_blender.find_armature()
    for action in strata_blender.bone_actions(armature) if armature else []:
        if action.name not in Session.curves:
            remember(armature, action)


def key_pose(armature, action, frame):
    """A pose that was changed but not keyed yet is keyed where the clip has curves, so the button does not lose it."""
    keyed = 0
    for curve in strata_blender.armature_curves(armature, action):
        path = strata_rules.split_bone_path(curve.data_path)
        bone = armature.pose.bones.get(path[0]) if path else None
        value = getattr(bone, path[1], None) if bone and path[1] in ("location", "rotation_quaternion", "rotation_euler", "scale") else None
        if value is not None and abs(value[curve.array_index] - curve.evaluate(frame)) > strata_rules.SAME * 10:
            interpolation = curve.keyframe_points[0].interpolation if len(curve.keyframe_points) else "BEZIER"
            curve.keyframe_points.insert(frame, value[curve.array_index]).interpolation = interpolation
            keyed += 1
    return keyed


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
        if action.name not in Session.curves:
            self.report({"WARNING"}, "Strata has not seen this clip before your change. Change the pose again, then press the button.")
            remember(armature, action)
            return {"CANCELLED"}
        if action.library:
            self.report({"WARNING"}, "The clip belongs to another file and cannot be changed here.")
            return {"CANCELLED"}
        key_pose(armature, action, frame)
        curves = read_curves(armature, action)
        reference = strata_rules.closest_state(curves, Session.curves[action.name])
        changed = strata_rules.changed_frames(curves, reference)
        if frame not in changed:
            others = sorted(changed)
            hint = " Frame %d has: go there first." % others[0] if others else " Pose a bone first."
            self.report({"WARNING"}, "Nothing has changed at frame %d.%s" % (frame, hint))
            return {"CANCELLED"}
        if not strata_rules.is_dense(reference, frame):
            self.report({"INFO"}, "This clip has no keys beside frame %d: Blender already eases into your pose." % frame)
            return {"FINISHED"}
        loops = self.keep_ends and strata_rules.ends_match(reference)
        changes = strata_rules.spread_change(curves, reference, frame, self.reach, loops)
        set_keys(armature, action, changes)
        remember(armature, action, strata_rules.without_frames(read_curves(armature, action), reference, changed - {frame}))
        context.scene.frame_set(frame)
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
        action = armature.animation_data.action if armature.animation_data else None
        layout.menu("STRATA_MT_clips", text=action.name if action else "Choose a Clip", icon="ACTION", translate=False)
        if action and strata_blender.armature_curves(armature, action) and not strata_blender.moves_bones(armature, action):
            draw_text(layout.box(), context, "%s moves the whole object, not its bones. Press Ctrl+Tab for Pose Mode." % action.name, "ERROR")
        elif armature.mode != "POSE":
            draw_text(layout.box(), context, "Press Ctrl+Tab for Pose Mode to pose the bones.", "INFO")

        column = layout.column(align=True)
        column.prop(context.window_manager, "strata_reach")
        column.prop(context.window_manager, "strata_keep_ends")
        spread = column.operator("strata.spread_change", icon="SMOOTHCURVE")
        spread.reach, spread.keep_ends = context.window_manager.strata_reach, context.window_manager.strata_keep_ends
        draw_text(layout, context, "Not saved yet. Ctrl+S sends your changes to Strata." if bpy.data.is_dirty else "Ctrl+S sends your changes to Strata.",
            "FILE_TICK")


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
    digest, size = hashlib.sha256(), 0
    with open(bpy.data.filepath, "rb") as file:
        while block := file.read(1 << 20):
            digest.update(block)
            size += len(block)
    write_json("saved.json", {"file": bpy.data.filepath, "sha256": digest.hexdigest(), "size": size})
    # The panel says whether the file is saved, and nothing else draws it again now.
    for window in bpy.context.window_manager.windows:
        for area in window.screen.areas:
            if area.type == "VIEW_3D":
                area.tag_redraw()


@persistent
def after_load(*_):
    Session.curves.clear()
    remember_new_clips()


def answer(request):
    """Serves the job or a request and tells Strata how it went; what went wrong is also shown in the window."""
    problem, created, left_out = "", {}, []
    try:
        with bpy.context.temp_override(**window_context()):
            created, left_out = serve(request)
    except strata_blender.Refusal as refusal:
        problem = str(refusal)
    except Exception as error:  # The window belongs to the person: it goes on, and Strata tells what happened
        import traceback
        traceback.print_exc()
        problem = "%s: %s" % (type(error).__name__, error)
    if problem and not bpy.app.background:
        with bpy.context.temp_override(**window_context()):
            bpy.context.window_manager.popup_menu(lambda menu, _: menu.layout.label(text=problem, translate=False), title="Strata", icon="ERROR")
    write_state(answered=request.get("id", 0), problem=problem, created=created, leftOut=left_out)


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


@persistent
def poll():
    """Every quarter of a second: a request from Strata, clips made meanwhile."""
    try:
        if is_our_file():
            if not Session.looked:
                Session.looked = True
                arrange_window()
            elif Session.tab_tries > 0:
                open_tab()
            remember_new_clips()
        path = session_path("request.json")
        stamp = os.stat(path).st_mtime_ns if os.path.exists(path) else None
        if stamp != Session.request_stamp:
            Session.request_stamp = stamp
            if stamp is not None:
                with open(path, encoding="utf-8") as file:
                    request = json.load(file)
                if is_our_file():
                    answer(request)
                    show_whole_clip()
                else:
                    write_state(answered=request.get("id", 0), problem="Another file is open in the Blender window.", created={}, leftOut=[])
    except (OSError, ValueError) as error:
        print("Strata: a request could not be read:", error)
    return POLL_SECONDS


def close():
    try:
        os.remove(session_path("state.json"))
    except OSError:
        pass


def start():
    Session.job = strata_blender.read_job()
    request = session_path("request.json")
    Session.request_stamp = os.stat(request).st_mtime_ns if os.path.exists(request) else None
    for registered in (STRATA_OT_spread_change, STRATA_OT_show_clip, STRATA_MT_clips, STRATA_PT_clips):
        bpy.utils.register_class(registered)
    manager = bpy.types.WindowManager
    manager.strata_reach = bpy.props.IntProperty(name="Frames Each Side", description="How many frames before and after the current one take part of the change",
        default=4, min=1, soft_max=24, max=250)
    manager.strata_keep_ends = bpy.props.BoolProperty(name="Keep Ends Equal", description="In a clip that ends in the pose it starts with, carry the "
        "change on round the end, so the clip still loops", default=True)
    bpy.app.handlers.save_pre.append(before_save)
    bpy.app.handlers.save_post.append(after_save)
    bpy.app.handlers.load_post.append(after_load)
    remember_new_clips()
    atexit.register(close)
    Session.state = {"process": os.getpid(), "file": Session.job["file"]}
    answer(dict(Session.job, id=0))
    bpy.app.timers.register(poll, first_interval=POLL_SECONDS, persistent=True)


if __name__ == "__main__":
    start()
