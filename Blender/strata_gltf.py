# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads what Strata's scripts need of a glTF file: its nodes, joints, rest poses and clips. Standard library only (no bpy)."""
import base64
import bisect
import json
import math
import os
import struct
import urllib.parse

COMPONENT_COUNTS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT2": 4, "MAT3": 9, "MAT4": 16}
COMPONENT_FORMATS = {5120: "b", 5121: "B", 5122: "h", 5123: "H", 5125: "I", 5126: "f"}
# Normalized integers to numbers from -1 or 0 to 1 (rotations and weights may be stored so).
COMPONENT_SCALES = {5120: 127.0, 5121: 255.0, 5122: 32767.0, 5123: 65535.0}
IDENTITY = ((1.0, 0.0, 0.0, 0.0), (0.0, 1.0, 0.0, 0.0), (0.0, 0.0, 1.0, 0.0))
REST = ((0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0), (1.0, 1.0, 1.0))
PATHS = ("translation", "rotation", "scale")


class GltfError(ValueError):
    """The file is no glTF file these scripts can read."""


def multiply(a, b):
    """The product of two affine matrices of three rows (the fourth is 0 0 0 1)."""
    return tuple(tuple(a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c] + (a[r][3] if c == 3 else 0.0) for c in range(4))
        for r in range(3))


def compose(transform):
    """The matrix of (translation, rotation as x y z w, scale)."""
    (tx, ty, tz), (x, y, z, w), (sx, sy, sz) = transform
    return (
        ((1 - 2 * (y * y + z * z)) * sx, 2 * (x * y - z * w) * sy, 2 * (x * z + y * w) * sz, tx),
        (2 * (x * y + z * w) * sx, (1 - 2 * (x * x + z * z)) * sy, 2 * (y * z - x * w) * sz, ty),
        (2 * (x * z - y * w) * sx, 2 * (y * z + x * w) * sy, (1 - 2 * (x * x + y * y)) * sz, tz))


def decompose(m):
    """(translation, rotation, scale) of a matrix without shear."""
    scale = [math.sqrt(sum(m[r][c] ** 2 for r in range(3))) for c in range(3)]
    determinant = (m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
        + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]))
    if determinant < 0:
        scale[0] = -scale[0]
    n = [[m[r][c] / scale[c] if scale[c] else float(r == c) for c in range(3)] for r in range(3)]
    trace = n[0][0] + n[1][1] + n[2][2]
    if trace > 0:
        s = math.sqrt(trace + 1) * 2
        q = ((n[2][1] - n[1][2]) / s, (n[0][2] - n[2][0]) / s, (n[1][0] - n[0][1]) / s, s / 4)
    else:
        i = max(range(3), key=lambda k: n[k][k])
        j, k = (i + 1) % 3, (i + 2) % 3
        s = math.sqrt(max(1 + n[i][i] - n[j][j] - n[k][k], 1e-30)) * 2
        q = [0.0, 0.0, 0.0, (n[k][j] - n[j][k]) / s]
        q[i], q[j], q[k] = s / 4, (n[j][i] + n[i][j]) / s, (n[k][i] + n[i][k]) / s
    return tuple(m[r][3] for r in range(3)), normalize(q), tuple(scale)


def normalize(q):
    length = math.sqrt(sum(x * x for x in q))
    return tuple(x / length for x in q) if length > 1e-12 else (0.0, 0.0, 0.0, 1.0)


def slerp(a, b, u):
    """Between two rotations the short way round (any order of components)."""
    dot = sum(x * y for x, y in zip(a, b))
    if dot < 0:
        b, dot = tuple(-x for x in b), -dot
    if dot > 0.9995:
        return normalize([x + (y - x) * u for x, y in zip(a, b)])
    angle = math.acos(min(dot, 1.0))
    p, q = math.sin((1 - u) * angle) / math.sin(angle), math.sin(u * angle) / math.sin(angle)
    return tuple(x * p + y * q for x, y in zip(a, b))


def degrees_between(a, b):
    """The angle between two rotations."""
    a, b = normalize(a), normalize(b)
    if sum(x * y for x, y in zip(a, b)) < 0:
        b = tuple(-x for x in b)
    # By the chord: the cosine is flat where the angle is small, and would lose what is looked for.
    return math.degrees(4 * math.asin(min(math.dist(a, b) / 2, 1.0)))


class Channel:
    """One animated property of a node: its key times and values."""

    def __init__(self, times, values, interpolation):
        self.times, self.values, self.interpolation = times, values, interpolation

    def sample(self, time, rotation):
        times, cubic = self.times, self.interpolation == "CUBICSPLINE"
        value = lambda k: self.values[k * 3 + 1] if cubic else self.values[k]
        if time <= times[0]:
            return tuple(value(0))
        if time >= times[-1]:
            return tuple(value(len(times) - 1))
        i = bisect.bisect_right(times, time) - 1
        length = times[i + 1] - times[i]
        u = (time - times[i]) / length
        if self.interpolation == "STEP":
            return tuple(value(i))
        a, b = value(i), value(i + 1)
        if cubic:
            out, into = self.values[i * 3 + 2], self.values[(i + 1) * 3]
            c = (2 * u ** 3 - 3 * u ** 2 + 1, (u ** 3 - 2 * u ** 2 + u) * length, 3 * u ** 2 - 2 * u ** 3, (u ** 3 - u ** 2) * length)
            result = [c[0] * p + c[1] * o + c[2] * q + c[3] * t for p, o, q, t in zip(a, out, b, into)]
            return normalize(result) if rotation else tuple(result)
        return slerp(a, b, u) if rotation else tuple(x + (y - x) * u for x, y in zip(a, b))


class Clip:
    """One animation. `channels` holds the moving nodes: {(node, "translation" | "rotation" | "scale"): Channel}."""

    def __init__(self, name, channels):
        self.name, self.channels = name, channels
        self.start = min((c.times[0] for c in channels.values()), default=0.0)
        self.length = max((c.times[-1] for c in channels.values()), default=0.0)

    def is_keyed(self, time):
        """Whether everything that moves at a time has a key there: between keys, programs go different ways."""
        for channel in self.channels.values():
            i = bisect.bisect_left(channel.times, time - 1e-3)
            if channel.times[0] < time < channel.times[-1] and abs(channel.times[i] - time) > 1e-3:
                k = 3 if channel.interpolation == "CUBICSPLINE" else 1
                before, after = channel.values[(i - 1) * k:i * k], channel.values[i * k:(i + 1) * k]
                if any(abs(a - b) > 1e-4 for p, q in zip(before, after) for a, b in zip(p, q)) or (k == 3 and any(map(any, (before[2], after[0])))):
                    return False
        return True

    def pose(self, time):
        """{node: {path: value}} at a time in seconds: only what the clip moves."""
        pose = {}
        for (node, path), channel in self.channels.items():
            pose.setdefault(node, {})[path] = channel.sample(time, path == "rotation")
        return pose


class Model:
    """A .glb or .gltf file."""

    def __init__(self, path):
        try:
            with open(path, "rb") as file:
                data = file.read()
            self._folder = os.path.dirname(os.path.abspath(path))
            self._binary = b""
            if data[:4] == b"glTF":
                self._read_container(data)
            else:
                self.json = json.loads(data.decode("utf-8-sig"))
            if not isinstance(self.json, dict):
                raise GltfError("its content is no glTF document")
            self._buffers = {}
            self.nodes = self.json.get("nodes", [])
            self.parents = [None] * len(self.nodes)
            for index, node in enumerate(self.nodes):
                for child in node.get("children", []):
                    self.parents[child] = index
            self.names = [node.get("name", "node %d" % index) for index, node in enumerate(self.nodes)]
            self.rest = [self._rest(node) for node in self.nodes]
            # The joints of every skin, in the order they are named.
            self.joints = list(dict.fromkeys(joint for skin in self.json.get("skins", []) for joint in skin["joints"]))
            self.order = self._parents_first()
            self.clips = [self._read_clip(index, animation) for index, animation in enumerate(self.json.get("animations", []))]
        except GltfError:
            raise
        except (OSError, ValueError, KeyError, IndexError, TypeError, struct.error, RecursionError) as error:
            raise GltfError("%s cannot be read as glTF: %s" % (os.path.basename(path), error or type(error).__name__)) from error

    def _read_container(self, data):
        _, version, length = struct.unpack_from("<4sII", data, 0)
        if version != 2 or length > len(data):
            raise GltfError("the file is cut short, or it is not a version 2 .glb")
        offset = 12
        self.json = None
        while offset + 8 <= length:
            size, kind = struct.unpack_from("<I4s", data, offset)
            chunk = data[offset + 8:offset + 8 + size]
            if len(chunk) != size:
                raise GltfError("the file is cut short")
            if kind == b"JSON" and self.json is None:
                self.json = json.loads(chunk.decode("utf-8"))
            elif kind == b"BIN\0" and not self._binary:
                self._binary = chunk
            offset += 8 + size

    def _parents_first(self):
        order, seen = [], set()
        for start in range(len(self.nodes)):
            chain, node = [], start
            while node is not None and node not in seen:
                seen.add(node)
                chain.append(node)
                node = self.parents[node]
            if node is not None and node in chain:
                raise GltfError("its nodes hang from each other in a circle")
            order += reversed(chain)
        return order

    @staticmethod
    def _rest(node):
        if "matrix" in node:
            m = node["matrix"]
            return decompose([[m[c * 4 + r] for c in range(4)] for r in range(3)])
        return tuple(tuple(float(x) for x in node.get(path, default)) for path, default in zip(PATHS, REST))

    def _buffer(self, index):
        if index not in self._buffers:
            uri = self.json["buffers"][index].get("uri")
            if uri is None:
                self._buffers[index] = self._binary
            elif uri.startswith("data:"):
                self._buffers[index] = base64.b64decode(uri.split(",", 1)[1])
            else:
                with open(os.path.join(self._folder, urllib.parse.unquote(uri)), "rb") as file:
                    self._buffers[index] = file.read()
        return self._buffers[index]

    def read_accessor(self, index):
        """The accessor's elements as tuples of numbers."""
        accessor = self.json["accessors"][index]
        count, kind, components = accessor["count"], accessor["componentType"], COMPONENT_COUNTS[accessor["type"]]
        layout = struct.Struct("<%d%s" % (components, COMPONENT_FORMATS[kind]))

        def elements(view_index, offset, layout, count, stride=None):
            view = self.json["bufferViews"][view_index]
            data, base = self._buffer(view.get("buffer", 0)), view.get("byteOffset", 0) + offset
            stride = stride or view.get("byteStride", layout.size)
            return [layout.unpack_from(data, base + k * stride) for k in range(count)]

        if "bufferView" in accessor:
            values = elements(accessor["bufferView"], accessor.get("byteOffset", 0), layout, count)
        else:
            values = [(0,) * components] * count
        if "sparse" in accessor:
            sparse = accessor["sparse"]
            places, replaced = sparse["indices"], sparse["values"]
            index_layout = struct.Struct("<" + COMPONENT_FORMATS[places["componentType"]])
            for (place,), value in zip(elements(places["bufferView"], places.get("byteOffset", 0), index_layout, sparse["count"], index_layout.size),
                    elements(replaced["bufferView"], replaced.get("byteOffset", 0), layout, sparse["count"], layout.size)):
                values[place] = value
        if accessor.get("normalized") and kind in COMPONENT_SCALES:
            values = [tuple(max(x / COMPONENT_SCALES[kind], -1.0) for x in value) for value in values]
        return values

    def _read_clip(self, index, animation):
        channels = {}
        for channel in animation["channels"]:
            target, sampler = channel["target"], animation["samplers"][channel["sampler"]]
            if "node" not in target or target["path"] not in PATHS:
                continue
            times = [time for (time,) in self.read_accessor(sampler["input"])]
            values, interpolation = self.read_accessor(sampler["output"]), sampler.get("interpolation", "LINEAR")
            if not times or len(values) != len(times) * (3 if interpolation == "CUBICSPLINE" else 1):
                raise GltfError("the clip %s has keys without values" % animation.get("name", index))
            channels[(target["node"], target["path"])] = Channel(times, values, interpolation)
        return Clip(animation.get("name", ""), channels)

    def local(self, node, pose=None):
        """A node's (translation, rotation, scale) in a pose; at rest without one."""
        moved = pose.get(node) if pose else None
        rest = self.rest[node]
        return tuple(moved.get(path, rest[k]) for k, path in enumerate(PATHS)) if moved else rest

    def world(self, pose=None):
        """Every node's matrix in the model's space."""
        world = [IDENTITY] * len(self.nodes)
        for node in self.order:
            matrix = compose(self.local(node, pose))
            parent = self.parents[node]
            world[node] = matrix if parent is None else multiply(world[parent], matrix)
        return world

    def places(self, pose=None):
        """Every node's place in the model's space."""
        return [(m[0][3], m[1][3], m[2][3]) for m in self.world(pose)]

    def height(self):
        """The largest extent of the joints at rest: what lengths are judged against."""
        places = self.places()
        joints = self.joints or range(len(self.nodes))
        if not joints:
            return 1.0
        return max((max(places[j][c] for j in joints) - min(places[j][c] for j in joints) for c in range(3)), default=0.0) or 1.0

    def ancestors(self, node):
        found = []
        while self.parents[node] is not None:
            node = self.parents[node]
            found.append(node)
        return found

    def named_nodes(self):
        """{name: node} of what a clip can move by name: the joints, and the other nodes whose name is only theirs. (A rigid part often
        has the name of the joint it hangs from: the joint is meant.)"""
        counts = {}
        for group in (self.joints, range(len(self.nodes))):
            for node in group:
                counts.setdefault(self.names[node], []).append(node)
        joints = set(self.joints)
        named = {}
        for name, nodes in counts.items():
            nodes = set(nodes)
            mine = nodes & joints or nodes
            if len(mine) == 1:
                named[name] = next(iter(mine))
        return named
