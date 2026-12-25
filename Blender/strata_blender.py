# SPDX-License-Identifier: GPL-3.0-or-later
"""What Strata's three scripts share inside Blender: jobs and results, armatures, actions, what an action depends on."""
import hashlib
import json
import math
import sys

import bpy
from mathutils import Matrix, Quaternion, Vector

from strata_rules import split_bone_path

RESULT = "STRATA-RESULT "
OLDEST_BLENDER = (4, 5)
KEY_PROPERTY = "strata_key"
LEG_CONSTRAINT = "Strata leg"


class Refusal(Exception):
    """The job cannot be done with this file, for a reason a person can act on."""


def job_path():
    """The job file named after "--"."""
    return sys.argv[sys.argv.index("--") + 1]


def read_job():
    with open(job_path(), encoding="utf-8") as file:
        return json.load(file)


def run_job(work):
    """Runs work(job) and prints the line Strata waits for: what work returns, or why it refused. Other errors end Blender with a
    traceback and an exit code (--python-exit-code)."""
    try:
        if bpy.app.version[:2] < OLDEST_BLENDER:
            raise Refusal("This is Blender %d.%d. Strata needs Blender %d.%d or newer." % (*bpy.app.version[:2], *OLDEST_BLENDER))
        result = work(read_job())
    except Refusal as refusal:
        result = {"refused": str(refusal)}
    result["blender"] = list(bpy.app.version)
    print("\n" + RESULT + json.dumps(result), flush=True)


def open_file(path):
    """Opens a .blend without running anything in it; refuses one of a newer Blender, which this one would read only in part."""
    try:
        bpy.ops.wm.open_mainfile(filepath=path, use_scripts=False, load_ui=False)
    except RuntimeError as error:
        # What Blender says ("Error: File format is not supported in file '<path>'") goes to the log: the path is that of Strata's copy.
        print(str(error).strip(), flush=True)
        raise Refusal("Blender %d.%d cannot open the file: it is damaged, or no Blender file. Save it again in Blender, or bring back an earlier version "
            "(Blender keeps the one before as .blend1)." % bpy.app.version[:2]) from error
    if tuple(bpy.data.version[:2]) > bpy.app.version[:2]:
        raise Refusal("The file was saved by Blender %d.%d, and Strata uses Blender %d.%d. Choose the newer one in Preferences > Blender."
            % (*bpy.data.version[:2], *bpy.app.version[:2]))


def get_rate(scene):
    return scene.render.fps / scene.render.fps_base


def set_rate(scene, rate, for_gltf=False):
    """Blender plays fps / fps_base frames a second. Its glTF importer and exporter (4.5 to 5.3) count fps * fps_base: `for_gltf` sets the
    base they need. Both are the same for whole rates; the callers check the times that come out."""
    scene.render.fps = max(1, round(rate))
    scene.render.fps_base = rate / scene.render.fps if for_gltf else scene.render.fps / rate


def find_armature(name=None):
    """The armature with the most bones, or the one called `name`."""
    armatures = [o for o in bpy.data.objects if o.type == "ARMATURE" and len(o.data.bones)]
    if name and any(o.name == name for o in armatures):
        return next(o for o in armatures if o.name == name)
    return max(armatures, key=lambda o: len(o.data.bones), default=None)


def get_size(armature):
    """The largest extent of the armature's joints at rest, in its own units."""
    places = [bone.head_local for bone in armature.data.bones]
    return max((max(p[c] for p in places) - min(p[c] for p in places) for c in range(3)), default=0.0) or 1.0


def find_slot(armature, action):
    """The slot of an action that moves the armature: the one with curves of its bones, else the one made for it. None without."""
    bones = armature.data.bones
    slots = [slot for slot in action.slots if slot.target_id_type in ("OBJECT", "UNSPECIFIED")]
    slots.sort(key=lambda slot: slot.identifier != "OB" + armature.name)
    for slot in slots:
        if any(path and path[0] in bones for path in (split_bone_path(curve.data_path) for curve in slot_curves(action, slot))):
            return slot
    return next((slot for slot in slots if slot.identifier == "OB" + armature.name), None)


def slot_curves(action, slot):
    curves = []
    for layer in action.layers:
        for strip in layer.strips:
            bag = strip.channelbag(slot) if slot and strip.type == "KEYFRAME" else None
            curves += bag.fcurves if bag else ()
    return curves


def armature_curves(armature, action):
    return slot_curves(action, find_slot(armature, action))


def moves_bones(armature, action):
    paths = (split_bone_path(curve.data_path) for curve in armature_curves(armature, action))
    return any(path and path[0] in armature.data.bones for path in paths)


def bone_actions(armature):
    """The actions that key a bone of the armature: the clips."""
    return [action for action in bpy.data.actions if moves_bones(armature, action)]


def object_actions(armature):
    """The actions that move the armature as a whole and none of its bones: keys made outside Pose Mode."""
    return [action for action in bpy.data.actions if armature_curves(armature, action) and not moves_bones(armature, action)]


def assign(armature, action):
    """Makes an action the armature's, from the rest pose: a bone the action does not key must not keep an earlier pose."""
    data = armature.animation_data or armature.animation_data_create()
    if data.use_tweak_mode:
        data.use_tweak_mode = False
    data.action = None
    for bone in armature.pose.bones:
        bone.matrix_basis.identity()
        bone.matrix_basis = Matrix.Identity(4)
    data.action = action
    if action is not None:
        slot = find_slot(armature, action)
        data.action_slot = slot or action.slots.new("OBJECT", armature.name)


def whole_range(action):
    first, last = action.frame_range
    return math.floor(first + 1e-3), math.ceil(last - 1e-3)


def evaluated_bones(armature):
    evaluated = armature.evaluated_get(bpy.context.evaluated_depsgraph_get())
    return {bone.name: bone.matrix.copy() for bone in evaluated.pose.bones}


def prepare_actions(armature):
    """Clips keep their action when another one is shown: Blender does not save an action that nothing uses."""
    for action in bone_actions(armature):
        action.use_fake_user = True


# --- What an action depends on ---

_NOT_STATE = {"active", "show_expanded", "is_valid", "error_location", "error_rotation", "is_override_data", "select"}


def _describe(struct, step=1e-5):
    """The settings of a constraint, a modifier or a driver as plain values; numbers rounded to a fixed step."""
    state = []
    for prop in struct.bl_rna.properties:
        if prop.identifier in _NOT_STATE:
            continue
        value = getattr(struct, prop.identifier, None)
        if prop.type == "FLOAT":
            state.append((prop.identifier, [_steps(v, step) for v in value] if getattr(prop, "is_array", False) and not isinstance(value, Matrix)
                else [_steps(v, step) for row in value for v in row] if isinstance(value, Matrix) else _steps(value, step)))
        elif prop.type in ("INT", "BOOLEAN", "STRING", "ENUM"):
            state.append((prop.identifier, sorted(value) if isinstance(value, set) else list(value) if getattr(prop, "is_array", False) else value))
        elif prop.type == "POINTER" and isinstance(value, bpy.types.ID):
            state.append((prop.identifier, value.name))
    return state


def _steps(value, step):
    # A share of the step off the middle: numbers people type (0, 0.5) stay away from the edge between two steps.
    return math.floor(value / step + 0.5000123) if math.isfinite(value) else str(value)


def _constraint_targets(constraint):
    """(object, bone name or "") of everything a constraint reads."""
    pairs = [(getattr(constraint, "target", None), getattr(constraint, "subtarget", "")),
        (getattr(constraint, "pole_target", None), getattr(constraint, "pole_subtarget", ""))]
    pairs += [(target.target, target.subtarget) for target in getattr(constraint, "targets", [])]
    return [(target, bone) for target, bone in pairs if target]


def _drivers(owner):
    data = getattr(owner, "animation_data", None)
    return [driver for driver in data.drivers if not driver.mute] if data else []


class Reach:
    """Everything that can move the joints Strata has: bones of the armature, and other objects that constraints, drivers and parents
    read. What lies outside cannot change a clip, so it neither makes one count as changed nor stops an export."""

    def __init__(self, armature, joints=None):
        self.armature = armature
        self.bones = set()
        self.objects = []
        self._pending = []
        self._add_object(armature)
        for name in joints if joints is not None else [bone.name for bone in armature.data.bones]:
            self._add_bone(name)
        while self._pending:
            self._pending.pop()()
        # Drivers on bones outside do not count.
        self.drivers = [(owner, driver) for owner in self.objects + [armature.data] for driver in _drivers(owner) if self._counts(owner, driver)]

    def _counts(self, owner, driver):
        path = split_bone_path(driver.data_path) if owner == self.armature else None
        return path is None or path[0] in self.bones

    def _add_target(self, target, bone):
        if target == self.armature and bone:
            self._add_bone(bone)
        elif isinstance(target, bpy.types.Object):
            self._add_object(target)

    def _add_object(self, target):
        if target in self.objects:
            return
        self.objects.append(target)
        self._pending.append(lambda: self._follow_object(target))

    def _follow_object(self, target):
        if target.parent:
            self._add_target(target.parent, target.parent_bone if target.parent_type == "BONE" else "")
        for constraint in target.constraints:
            for other, bone in _constraint_targets(constraint):
                self._add_target(other, bone)
        if target.type == "ARMATURE" and target != self.armature:
            for bone in target.pose.bones:
                for constraint in bone.constraints:
                    for other, name in _constraint_targets(constraint):
                        self._add_target(other, name)
        self._follow_drivers(target, lambda path: target != self.armature or path is None)
        self._follow_drivers(target.data, lambda path: True)

    def _add_bone(self, name):
        bone = self.armature.pose.bones.get(name)
        if bone is None or name in self.bones:
            return
        self.bones.add(name)
        self._pending.append(lambda: self._follow_bone(bone))

    def _follow_bone(self, bone):
        if bone.parent:
            self._add_bone(bone.parent.name)
        for constraint in bone.constraints:
            for other, name in _constraint_targets(constraint):
                self._add_target(other, name)
            # An inverse kinematics chain is solved as one: what bends it is read by all of it.
            if constraint.type in ("IK", "SPLINE_IK"):
                chain, above = [bone], bone.parent
                while above and (constraint.chain_count == 0 or len(chain) < constraint.chain_count):
                    chain.append(above)
                    above = above.parent
                for link in chain:
                    self._add_bone(link.name)
        self._follow_drivers(self.armature, lambda path: path is not None and path[0] == bone.name)
        # A chain that ends below this bone moves it too.
        for other in self.armature.pose.bones:
            if other.name not in self.bones and bone in other.parent_recursive and any(c.type in ("IK", "SPLINE_IK") for c in other.constraints):
                self._add_bone(other.name)

    def _follow_drivers(self, owner, wanted):
        for driver in _drivers(owner):
            if wanted(split_bone_path(driver.data_path)):
                for variable in driver.driver.variables:
                    for target in variable.targets:
                        path = split_bone_path(target.data_path or "")
                        self._add_target(target.id, target.bone_target or (path[0] if path else ""))

    def scripted_drivers(self):
        """[(owner, path)] of the drivers that need Python: with scripts off, what they move silently stands still."""
        return [(owner.name, driver.data_path) for owner, driver in self.drivers
            if driver.driver.type == "SCRIPTED" and not driver.driver.is_simple_expression]

    def describe(self):
        """The rig as it stands, without its actions: joints, constraints, drivers, and what else moves them."""
        armature, step = self.armature, get_size(self.armature) * 1e-5
        # Where the armature stands matters only to a bone that follows something else in the scene.
        above, link = set(), armature.parent
        while link:
            above.add(link)
            link = link.parent
        follows = any(other not in above for other in self.objects[1:])
        state = [_steps(value, 1e-5) for row in armature.matrix_basis for value in row] if follows else []
        for name in sorted(self.bones):
            bone = armature.pose.bones[name]
            settings = [(key, _steps(value, 1e-5)) for key, value in sorted(bone.items()) if isinstance(value, (int, float))]
            state.append((name, bone.parent.name if bone.parent else "", bone.rotation_mode, bone.bone.inherit_scale, bone.bone.use_inherit_rotation,
                bone.bone.use_local_location, bone.bone.use_connect,
                [_steps(value, step if c == 3 else 1e-5) for row in bone.bone.matrix_local for c, value in enumerate(row)],
                [_describe(constraint) for constraint in bone.constraints], settings))
        for other in self.objects[1:]:
            action = other.animation_data.action if other.animation_data else None
            state.append((other.name, other.parent.name if other.parent else "", other.parent_bone, [_steps(value, 1e-5) for row in other.matrix_basis for value in row],
                [_describe(constraint) for constraint in other.constraints], _describe_curves(slot_curves(action, other.animation_data.action_slot), 1e-5) if action else []))
        for owner, driver in self.drivers:
            variables = [(v.name, v.type, [(t.id.name if t.id else "", t.data_path, t.bone_target, t.transform_type) for t in v.targets]) for v in driver.driver.variables]
            state.append((owner.name, driver.data_path, driver.array_index, driver.driver.type, driver.driver.expression, variables, _describe_curves([driver], 1e-5)))
        return state

    def fingerprint(self, action, rig):
        """Changes when what the action plays can change. `rig` is describe()'s; the frame rate is not in it (it is recorded beside it)."""
        curves = []
        for curve in armature_curves(self.armature, action):
            path = split_bone_path(curve.data_path)
            if path is None or path[0] in self.bones:
                curves.append(curve)
        state = (rig, _describe_curves(curves, 1e-5, get_size(self.armature) * 1e-5), bool(action.use_cyclic),
            [_steps(value, 1e-3) for value in action.frame_range])
        return hashlib.sha256(repr(state).encode()).hexdigest()[:32]


def _describe_curves(curves, step, location_step=None):
    state = []
    for curve in sorted(curves, key=lambda curve: (curve.data_path, curve.array_index)):
        value_step = location_step if location_step and curve.data_path.endswith("location") else step
        keys = []
        for key in curve.keyframe_points:
            state_of_key = [key.interpolation, _steps(key.co.x, 1e-3), _steps(key.co.y, value_step)]
            if key.interpolation == "BEZIER":
                state_of_key += [_steps(v, s) for handle in (key.handle_left, key.handle_right) for v, s in zip(handle, (1e-3, value_step))]
            elif key.interpolation not in ("LINEAR", "CONSTANT"):
                state_of_key += [key.easing, _steps(key.amplitude, 1e-5), _steps(key.period, 1e-5), _steps(key.back, 1e-5)]
            keys.append(state_of_key)
        state.append((curve.data_path, curve.array_index, curve.mute, curve.extrapolation, [_describe(modifier) for modifier in curve.modifiers], keys))
    return state


# --- Numbers from Strata ---

def to_matrix(transform):
    """The matrix of Strata's (translation, rotation as x y z w, scale)."""
    translation, (x, y, z, w), scale = transform
    return Matrix.LocRotScale(Vector(translation), Quaternion((w, x, y, z)), Vector(scale))


def new_clip(armature, name):
    """An empty action for the armature that is kept without a user. Returns it and where its curves go."""
    action = bpy.data.actions.new(name)
    action.use_fake_user = True
    slot = action.slots.new("OBJECT", armature.name)
    return action, action.layers.new("Layer").strips.new(type="KEYFRAME").channelbag(slot, ensure=True)


def new_curve(bag, path, index, group):
    curve = bag.fcurves.new(path, index=index)
    curve.group = bag.groups.get(group) or bag.groups.new(group)
    return curve


def rest_as_model(armature, action, moved):
    """In a file whose bones rest elsewhere than the model's joints (strata_rules.check_skeleton's `moved`), what an action does not key
    would stand where the file's bones rest: it gets one key where the model's joint does. What it keys is measured from the bone above
    and holds as it is."""
    slot = find_slot(armature, action)
    keyed = {(curve.data_path, curve.array_index) for curve in slot_curves(action, slot)}
    bag = next(strip.channelbag(slot, ensure=True) for layer in action.layers for strip in layer.strips if strip.type == "KEYFRAME")
    frame = whole_range(action)[0]
    for joint, (rest, wanted) in moved.items():
        bone = armature.pose.bones[joint]
        location, rotation, scale = (to_matrix(rest).inverted() @ to_matrix(wanted)).decompose()
        if bone.rotation_mode == "QUATERNION":
            turn = "rotation_quaternion", rotation
        elif bone.rotation_mode == "AXIS_ANGLE":
            turn = "rotation_axis_angle", (rotation.angle, *rotation.axis)
        else:
            turn = "rotation_euler", rotation.to_euler(bone.rotation_mode)
        for path, values in (("location", location), turn, ("scale", scale)):
            path = 'pose.bones["%s"].%s' % (bpy.utils.escape_identifier(joint), path)
            for index, value in enumerate(values):
                if (path, index) not in keyed:
                    new_curve(bag, path, index, joint).keyframe_points.insert(frame, value)


def make_clip(armature, name, numbers):
    """Makes an action from numbers: {"rest": {joint: transform}, "frames": [[frame, {joint: transform}], ...], "cyclic"}, transforms as
    Strata has them, [translation, rotation, scale] from the joint's parent. The rest pose is Strata's, so the file's bones only carry how
    far each joint is from it. Joints the file has no bone for are left out and returned."""
    action, bag = new_clip(armature, name)
    rest = {joint: to_matrix(transform).inverted() for joint, transform in numbers["rest"].items()}
    tracks, missing = {}, set()
    for frame, pose in sorted(numbers["frames"], key=lambda entry: entry[0]):
        for joint, transform in pose.items():
            bone = armature.pose.bones.get(joint)
            if bone is None or joint not in rest:
                missing.add(joint)
                continue
            location, rotation, scale = (rest[joint] @ to_matrix(transform)).decompose()
            track = tracks.setdefault(joint, [])
            # Neighbouring keys on one side of the sphere: curves run through each component by itself.
            if track and track[-1][2].dot(rotation) < 0:
                rotation.negate()
            track.append((frame, location, rotation, scale))
    for joint, track in tracks.items():
        bone = armature.pose.bones[joint]
        channels = [("location", 3, lambda key: key[1])]
        if bone.rotation_mode == "QUATERNION":
            channels.append(("rotation_quaternion", 4, lambda key: key[2]))
        elif bone.rotation_mode == "AXIS_ANGLE":
            channels.append(("rotation_axis_angle", 4, lambda key: (key[2].angle, *key[2].axis)))
        else:
            eulers = []
            for key in track:
                eulers.append(key[2].to_euler(bone.rotation_mode, eulers[-1]) if eulers else key[2].to_euler(bone.rotation_mode))
            by_frame = {key[0]: euler for key, euler in zip(track, eulers)}
            channels.append(("rotation_euler", 3, lambda key, by_frame=by_frame: by_frame[key[0]]))
        if any(abs(key[3][c] - 1) > 1e-4 for key in track for c in range(3)):
            channels.append(("scale", 3, lambda key: key[3]))
        prefix = 'pose.bones["%s"].' % bpy.utils.escape_identifier(joint)
        for path, count, value in channels:
            for index in range(count):
                curve = new_curve(bag, prefix + path, index, joint)
                curve.keyframe_points.add(len(track))
                curve.keyframe_points.foreach_set("co", [v for key in track for v in (key[0], value(key)[index])])
                for point in curve.keyframe_points:
                    # Keys on every frame hold the motion themselves; a few keys are poses to go on from, so Blender eases between them.
                    point.interpolation = "LINEAR" if len(track) > 8 else "BEZIER"
                    point.handle_left_type = point.handle_right_type = "AUTO_CLAMPED"
                curve.update()
    action.use_cyclic = bool(numbers.get("cyclic", False))
    return action, sorted(missing)
