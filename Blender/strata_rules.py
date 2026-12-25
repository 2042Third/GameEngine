# SPDX-License-Identifier: GPL-3.0-or-later
"""What Strata's scripts decide without Blender: rates, legs, names, differences, corrections. Standard library only (no bpy)."""
import math
import re

from strata_gltf import degrees_between, normalize, slerp

# Rates people animate at, the likeliest first.
COMMON_RATES = (24.0, 25.0, 30.0, 60.0, 50.0, 48.0, 120.0, 100.0, 24000 / 1001, 30000 / 1001, 60000 / 1001)
# The rate of a file whose keys follow none.
FALLBACK_RATE = 60.0
_BONE_PATH = re.compile(r'^pose\.bones\["((?:[^"\\]|\\.)*)"\]\.?(.+)$', re.DOTALL)


def split_bone_path(path):
    """('Foot.L', 'location') of 'pose.bones["Foot.L"].location'; None for a path that is no bone's."""
    match = _BONE_PATH.match(path)
    return (re.sub(r"\\(.)", r"\1", match.group(1)), match.group(2)) if match else None


def find_rate(times):
    """(frames a second, whether every key stands on a whole frame) for the key times of a file. Nearly every key decides: a clip cut off
    between two frames does not make a file of 24 frames a second one of 120."""
    times = sorted({time for time in times if time > 0})
    if not times:
        return COMMON_RATES[0], True
    share = lambda rate: sum(abs(time * rate - round(time * rate)) < 0.01 for time in times) / len(times)
    for rate in COMMON_RATES:
        if share(rate) >= 0.9:
            return rate, share(rate) == 1
    steps = sorted(b - a for a, b in zip([0.0] + times, times) if b - a > 1e-4)
    rate = float(round(1 / steps[len(steps) // 2])) if steps else 0.0
    if 1 <= rate <= 240 and share(rate) >= 0.9:
        return rate, share(rate) == 1
    return FALLBACK_RATE, False


def _bend(hip, end, place):
    """How far and to which side a place stands off the line from the hip to the leg's end."""
    axis = [e - h for e, h in zip(end, hip)]
    length = math.sqrt(sum(a * a for a in axis)) or 1e-9
    offset = [p - h for p, h in zip(place, hip)]
    along = sum(o * a for o, a in zip(offset, axis)) / (length * length)
    return [o - a * along for o, a in zip(offset, axis)]


def _angle(a, b):
    lengths = math.sqrt(sum(x * x for x in a)) * math.sqrt(sum(x * x for x in b))
    return math.degrees(math.acos(max(-1.0, min(1.0, sum(x * y for x, y in zip(a, b)) / lengths)))) if lengths > 1e-18 else 180.0


def _most(values):
    """The largest of the values without the largest tenth."""
    values = sorted(values)
    return values[max(0, math.ceil(len(values) * 0.9) - 1)]


def find_legs(model, moments=5):
    """The limbs whose end does not hang from them, as [{"upper", "lower", "end", "pole"}] of joint names: a joint (a foot) that stands
    where a chain of two joints ends in nearly every pose, but is no part of the chain. An inverse kinematics constraint can give such a limb
    back what its first author had: moving the foot moves the leg. `pole` is the joint the knee points to, or None."""
    joints = set(model.joints)
    height = model.height()
    poses = [None]
    for clip in model.clips:
        if clip.channels:
            poses += [clip.pose(clip.start + (clip.length - clip.start) * k / max(moments - 1, 1)) for k in range(moments)]
    poses = poses[:1] + poses[1::max(1, (len(poses) - 1) // 60)]
    places = [model.places(pose) for pose in poses]
    unique = set(model.named_nodes().values())
    legs = []
    # Exporters mark a chain's end with a node that is no joint, at the last bone's tip.
    for tip in range(len(model.nodes)):
        lower = model.parents[tip]
        if tip in joints or lower not in joints or "mesh" in model.nodes[tip]:
            continue
        upper = model.parents[lower]
        if upper not in joints or not {upper, lower} <= unique:
            continue
        if any(math.dist(place[a], place[b]) < 0.02 * height for place in places[:1] for a, b in ((upper, lower), (lower, tip))):
            continue  # No limb: its bones have no length
        above = set(model.ancestors(tip))
        ends = []
        for end in joints & unique:
            if end in above or lower in model.ancestors(end):
                continue
            # A clip may pull a foot further away than its leg is long: nearly every pose decides, not each.
            gap = _most([math.dist(place[tip], place[end]) for place in places])
            if gap < 0.02 * height and math.dist(places[0][tip], places[0][end]) < 0.02 * height:
                ends.append((gap, end))
        if not ends:
            continue
        end = min(ends)[1]
        pole, best = None, 5.0
        for joint in joints & unique:
            family = {upper, lower, end} | above | set(model.ancestors(end))
            if joint in family or upper in model.ancestors(joint):
                continue
            angles = []
            for place in places:
                knee, away = (_bend(place[upper], place[end], place[j]) for j in (lower, joint))
                if math.hypot(*knee) < 0.02 * height:
                    continue  # A straight leg points nowhere
                angles.append(_angle(knee, away) if math.hypot(*away) > 0.02 * height else 180.0)
            if angles and _most(angles) < best:
                pole, best = joint, _most(angles)
        legs.append({"upper": model.names[upper], "lower": model.names[lower], "end": model.names[end], "pole": model.names[pole] if pole is not None else None})
    return legs


def compare_clips(model, own, other_model, other, moments=25):
    """How far `other`, a clip of another file, is from the clip `own` of `model` when `model` plays both, as Strata would: joints are
    matched by name, and one the clip does not move stands at rest. {"place": the farthest joint, as a share of the model's height,
    "turn": the most a joint turns differently, in degrees, "joint": where, "length": the difference in seconds}."""
    nodes = model.named_nodes()
    named = [(node, nodes[other_model.names[node]]) for node in range(len(other_model.nodes)) if other_model.names[node] in nodes]
    translate = dict(named)
    joints = set(model.joints)
    height, place, turn, joint = model.height(), 0.0, 0.0, ""
    length = max(own.length, other.length)
    for k in range(moments):
        time = length * k / max(moments - 1, 1)
        mine = own.pose(time)
        theirs = {translate[node]: values for node, values in other.pose(time).items() if node in translate}
        a, b = model.places(mine), model.places(theirs)
        for node in joints:
            distance = math.dist(a[node], b[node]) / height
            if distance > place:
                place, joint = distance, model.names[node]
            turn = max(turn, degrees_between(model.local(node, mine)[1], model.local(node, theirs)[1]))
    return {"place": place, "turn": turn, "joint": joint, "length": abs(own.length - other.length)}


def check_skeleton(joints, exported, bones, objects):
    """Compares the model's skeleton with an exported file's. `joints`: [{"name", "parent", "translation", "rotation", "scale"}] as Strata
    stores them, `bones`: the names of the exported bones, `objects`: {name: the bone it hangs from, or ""} of the Blender file's. Returns (problems in words, joints
    that are objects in Blender, {joint: (its rest in the file, the model's)} of those that rest elsewhere, which is no problem yet)."""
    found = {}
    for node in exported.order:  # Parents first: an armature may be called like one of its bones
        if exported.names[node] in bones:
            found[exported.names[node]] = node
    known = {joint["name"]: joint for joint in joints}
    # What stands above every bone, the armature and its parents, is a joint for Strata and an object for Blender.
    carriers = set()
    for joint in joints:
        chain, name = [], joint["parent"] if joint["name"] in found else None
        while name in known and name not in found and name not in chain:
            chain.append(name)
            name = known[name]["parent"]
        if name not in found:
            carriers.update(chain)
    height = exported.height()
    missing, moved, hung, left_out = [], {}, [], []
    for joint in joints:
        name = joint["name"]
        if name not in found:
            if name not in carriers:
                # A body part may be called like a bone that is gone: an object is the joint only where the joint hung.
                hangs_from = joint["parent"] if joint["parent"] in found else ""
                (left_out if objects.get(name) == hangs_from else missing).append(name)
            continue
        node = found[name]
        parent = exported.parents[node]
        parent = exported.names[parent] if parent is not None and found.get(exported.names[parent]) == parent else None
        expected = joint["parent"] if joint["parent"] in found else None
        if parent != expected:
            # Where a joint between them is gone, that one is named instead.
            if joint["parent"] in found or joint["parent"] in carriers or not joint["parent"]:
                hung.append("%s hangs from %s instead of %s" % (name, parent or "no bone", expected or "no bone"))
            continue
        translation, rotation, scale = exported.rest[node]
        # A joint's place is in its parent's units.
        unit = 1.0
        for above in exported.ancestors(node):
            unit *= max(abs(s) for s in exported.rest[above][2]) or 1.0
        if (math.dist(translation, joint["translation"]) * unit > 0.002 * height or degrees_between(rotation, joint["rotation"]) > 0.2
                or math.dist(scale, joint["scale"]) > 0.002):
            moved[name] = (exported.rest[node], (joint["translation"], joint["rotation"], joint["scale"]))
    problems = []
    if missing:
        problems.append("it has no bone named %s" % listed(missing))
    if hung:
        problems.append(listed(hung))
    return problems, left_out, moved


def describe_moved(moved):
    return "%s %s elsewhere in the rest pose" % (listed(moved), "stands" if len(moved) == 1 else "stand")


def listed(names, most=4):
    """'A', 'A and B', 'A, B and C', 'A, B, C, D and 3 more'."""
    names = list(names)
    shown = names if len(names) <= most else names[:most] + ["%d more" % (len(names) - most)]
    return shown[0] if len(shown) == 1 else ", ".join(shown[:-1]) + " and " + shown[-1] if shown else ""


def find_unchanged(actions, known):
    """The names of the actions that are as Strata has them. `actions`: [{"action", "key", "fingerprint"}] of the file; `known`: the same
    of the clips Strata has. A copied action carries its original's key: of several, only the one Strata knows by name is the clip."""
    carriers = {}
    for action in actions:
        if action["key"]:
            carriers.setdefault(action["key"], []).append(action["action"])
    unchanged = set()
    for action in actions:
        for clip in known:
            alone = bool(action["key"]) and action["key"] == clip.get("key") and len(carriers[action["key"]]) == 1
            if action["fingerprint"] == clip.get("fingerprint") and (alone or action["action"] == clip.get("action")):
                unchanged.add(action["action"])
    return unchanged


# --- Spread This Change ---
# A clip from a file has a key on every frame, so a pose corrected at one frame jerks. Its difference from the pose before is faded over
# the frames beside it. Curves are {(path, index): {frame: value}}.

SAME = 1e-5


def spread_weight(distance, reach):
    """How much of a correction reaches a frame `distance` away: all of it at 0, none beyond `reach` frames, without a kink."""
    return 0.5 * (1 + math.cos(math.pi * distance / (reach + 1))) if distance <= reach else 0.0


def value_at(keys, frame):
    """A curve's value at a frame, straight between keys."""
    if frame in keys:
        return keys[frame]
    before, after = max((f for f in keys if f < frame), default=None), min((f for f in keys if f > frame), default=None)
    if before is None or after is None:
        return keys[after if before is None else before]
    return keys[before] + (keys[after] - keys[before]) * (frame - before) / (after - before)


def rest_value(path, index):
    """What a bone's channel holds in the rest pose; None for one that has no such value (a constraint's influence, a slider, the whole
    object's place)."""
    bone = split_bone_path(path)
    return {"location": 0.0, "rotation_euler": 0.0, "scale": 1.0, "rotation_quaternion": float(index == 0),
        "rotation_axis_angle": float(index == 2)}.get(bone[1]) if bone else None


def with_rest(reference, curves):
    """An earlier state, with the rest pose over the whole clip for each channel of `curves` that it lacks: a bone gets its first curves
    when a person keys it, and it stood at rest until then."""
    frames = sorted({frame for keys in reference.values() for frame in keys})
    added = {}
    for channel in curves:
        rest = rest_value(*channel) if not reference.get(channel) else None
        if rest is not None and frames:
            added[channel] = dict.fromkeys(frames, rest)
    return {**reference, **added}


def changed_frames(curves, reference):
    """The keys, by their frames, at which curves differ from an earlier state of them."""
    frames = set()
    for channel, keys in curves.items():
        earlier = reference.get(channel)
        if not earlier:
            continue
        frames.update(frame for frame, value in keys.items() if abs(value - (earlier[frame] if frame in earlier else value_at(earlier, frame))) > SAME)
    return frames


def differing_frames(curves, state):
    """The frames of the keys, of either state of a clip, at which the two play differently."""
    frames = set()
    for channel in curves.keys() | state.keys():
        ours, theirs, rest = curves.get(channel), state.get(channel), rest_value(*channel)
        if ours and theirs and ours != theirs:
            frames.update(frame for frame in ours.keys() | theirs.keys() if abs(value_at(ours, frame) - value_at(theirs, frame)) > SAME)
        elif not (ours and theirs) and rest is not None:
            frames.update(frame for frame, value in (ours or theirs or {}).items() if abs(value - rest) > SAME)
    return frames


def closest_state(curves, states, frame):
    """The earlier state that curves were changed from at `frame`: the one that differs at the fewest frames; of several one that differs
    at `frame`, then the latest. It also finds its way back after an undo."""
    def distance(k):
        frames = differing_frames(curves, states[k])
        return len(frames), frame not in frames, -k
    return states[min(range(len(states)), key=distance)]


def ends_match(curves, tolerance=1e-3):
    """Whether a clip ends in the pose it starts with."""
    return all(abs(keys[min(keys)] - keys[max(keys)]) <= tolerance for keys in curves.values() if keys)


def is_dense(curves, frame):
    """Whether keys stand on the frames beside `frame`, as in every clip that came from a file."""
    return any(frame - 1 in keys or frame + 1 in keys for keys in curves.values())


def missing_keys(curves, original, frame):
    """The keys a change made at `frame` lacks to stay a change of that frame: {(path, index): {frame: value}} with the values of the
    earlier state `original`. A bone's first key alone holds for the whole clip, so its other frames get the rest pose. In a clip with a
    key on every frame the same goes for a curve with fewer."""
    reference = with_rest(original, curves)
    frames, dense = {f for keys in reference.values() for f in keys}, is_dense(original, frame)
    paths = {channel[0] for channel, keys in curves.items() if reference.get(channel) and frame in keys
        and abs(keys[frame] - value_at(reference[channel], frame)) > SAME}
    missing = {}
    for channel, keys in curves.items():
        if channel[0] in paths and reference.get(channel) and (dense or not original.get(channel)):
            added = {f: value_at(reference[channel], f) for f in frames - keys.keys()}
            if added:
                missing[channel] = added
    return missing


def _quaternion_product(a, b):
    """Of rotations as w x y z."""
    return (a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3], a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2],
        a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1], a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0])


def spread_change(curves, reference, frame, reach, loops):
    """The keys that fade a change made at `frame` over `reach` frames each side: {(path, index): {frame: value}} of the keys to change.
    `reference` is the state before the change. Frames changed by hand keep their pose. With `loops` the change goes on round the clip's
    end, so that the first and the last pose stay equal; a `reach` of 0 is that alone."""
    by_hand = changed_frames(curves, reference) - {frame}
    frames = [f for keys in curves.values() for f in keys]
    length = max(frames) - min(frames)
    weights = {}
    for other in set(frames) - by_hand - {frame}:
        distance = abs(other - frame)
        if loops:
            distance = min(distance, abs(length - distance))
        weight = spread_weight(distance, reach)
        if weight > 0:
            weights[other] = weight
    result = {}
    for path in {path for path, _ in curves}:
        indices = [index for index in range(4) if (path, index) in curves and (path, index) in reference and frame in curves[(path, index)]]
        if not indices:
            continue
        before = [value_at(reference[(path, index)], frame) for index in indices]
        after = [curves[(path, index)][frame] for index in indices]
        if all(abs(a - b) <= SAME for a, b in zip(after, before)):
            continue
        turn = None
        if path.endswith("rotation_quaternion") and len(indices) == 4:
            before, after = normalize(before), normalize(after)
            turn = _quaternion_product((before[0], -before[1], -before[2], -before[3]), after)
        for other, weight in weights.items():
            present = [curves[(path, index)].get(other) for index in indices]
            if None in present:
                continue
            if turn:
                # On the side of the sphere the key was on: slerp turns at most half round from standing still.
                values = _quaternion_product(normalize(present), slerp((1.0, 0.0, 0.0, 0.0), turn, weight))
            else:
                values = [value + (a - b) * weight for value, a, b in zip(present, after, before)]
            for index, value in zip(indices, values):
                result.setdefault((path, index), {})[other] = value
    return result


def without_frames(curves, reference, frames):
    """The curves with some frames as in `reference`: changes made there by hand still wait to be spread."""
    return {channel: {frame: value_at(reference[channel], frame) if frame in frames and reference.get(channel) else value for frame, value in keys.items()}
        for channel, keys in curves.items()}
