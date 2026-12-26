#!/usr/bin/env python3
"""Generates the binary and generated assets of the Strata feature test project.

The outputs are committed (CI never runs this script); run it again only to change them:

    python StrataTests/FeatureTest/Tools/GenerateAssets.py

Every asset is tiny and computed without randomness, so a given Python installation writes the same bytes on every
run. Other installations may differ in two places: the PNG's pixel data is compressed by the zlib Python links
(another zlib version or implementation, such as zlib-ng, may produce other compressed bytes for the same pixels), and
the WAV samples come from the platform's math.sin (rounded to 16 bits, so a difference is unlikely but possible). The
other files use integer and string operations and float arithmetic that IEEE 754 makes exact or correctly rounded
everywhere (+, -, *, /, sqrt, frexp, log2 of powers of two, shortest float repr in JSON). After regenerating, commit
only files whose content changed on purpose; the .meta files keep the handles either way. The assets:
    Assets/Textures/Checker.png    64x64 RGBA checkerboard (sRGB color texture; larger than the 32x32 tail that stays
                                   resident, so its finer levels stream)
    Assets/Textures/Bumps_normal.png 16x16 RGB normal map of a grid of bumps (cooks to BC5)
    Assets/Textures/Roughness.png  16x16 grayscale ramp (one-channel data: cooks to BC4, sampled as gray)
    Assets/Textures/Packed_mask.png 16x16 RGB data map with a different pattern per channel (a packed map: the feature
                                   materials read metallic and occlusion from its R and G channels, and the light panel's
                                   version 1 material reads it as glTF's metallic-roughness map)
    Assets/Textures/Splat.png      32x32 grayscale disc with a soft rim, white on black (no alpha: its .meta's Alpha,
                                   Brightness, makes one for the feature decal)
    Assets/Textures/Sky.hdr        16x8 Radiance HDR sky gradient (equirectangular environment map) with a sun: one texel
                                   of 900 nits (lighting.extractSun makes it a light; its .meta's RemoveSun paints it out)
    Assets/Lighting/Feature/Probe.hdr 32x16 Radiance HDR capture of a room (a reflection probe's, as lighting.bakeProbes
                                   writes them: warm walls, a bright window toward +X, a dark floor)
    Assets/Lighting/Feature/RoomLight.hdr 96x136 Radiance HDR light by place of a room (a reflection probe's RoomLight, as
                                   lighting.bakeProbes writes them): each of the six directions has its own light, more
                                   toward the box's +Z and its top
    Assets/Audio/Blip.wav          0.1 s mono 16-bit PCM tone
    Assets/Fonts/FeatureBlocks.ttf TrueType font: every printable ASCII character is a solid block
    Assets/Models/Platform.gltf    glTF 2.0 model: a 4 x 0.5 x 4 platform with a pyramid "Beacon" child node and a
                                   "LeftOut" child node (its .meta's ExcludeNodes leaves it out of the import), two
                                   materials (one textured with Checker.png, clear-coated and with a specular level, the
                                   Beacon's glass: transmission, volume and index of refraction), buffers embedded as a
                                   data URI
    Assets/Models/Arm.gltf         glTF 2.0 skinned model: a 104-vertex tube skinned to a three-joint arm (Shoulder,
                                   Elbow, Wrist below an "Armature" node), with a "Grip" joint under the shoulder where the
                                   wrist rests (an IK control, as rigs exported with IK have them; no vertex follows it), and
                                   two animations, "Wave" (linear, baked at 30 keys per second) and "Swing" (linear root
                                   travel, a cubic spline turn, a step scale); its quaternions come from math.sin and
                                   math.cos, like Blip.wav's samples
    Assets/Models/Arm.gltf.stkeys  the clips kept beside Arm.gltf (ModelClipFile): "Wave Left", which the import makes from
                                   "Wave", left and right swapped
    Assets/Models/Walker.gltf      glTF 2.0 model without a mesh: five joints that walk (Root, Hips, Head, Foot.L, Foot.R) and
                                   the animation "StepLeft", which steps to its left on the spot, half a unit a second
    Assets/Models/Walker.gltf.stkeys clips as a person's Blender leaves them: a "StepLeft" of a unit a second, which plays
                                   in place of the model's own, "StepBack", which the model does not have, and "StepRight",
                                   the mirror image of the first
    Assets/Models/Strider.gltf     glTF 2.0 skinned model: a figure of boxes, 1.8 tall, with whole legs (Thigh, Shin and Foot of
                                   each side below its Hips) and the animation "Walk", 0.9 units a second ahead on the spot
    Assets/Models/Strider.gltf.stkeys two clips the import makes of that walk: the draft of a strafe, "StrideLeft", and its
                                   mirror image "StrideRight"
    Assets/Lighting/Feature/Warm.cube 17x17x17 3D color lookup (Cube LUT text): a warm grade that lifts the reds' mid-tones
                                   and lowers the blues', with a title, a comment and the default domain

The .meta sidecars are not generated: they hold the stable asset handles the scene, prefab and material reference.
"""

import base64
import json
import math
import os
import struct
import zlib

PROJECT_DIRECTORY = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASSET_DIRECTORY = os.path.join(PROJECT_DIRECTORY, "Assets")


def write_bytes(relative_path, data):
    path = os.path.join(ASSET_DIRECTORY, relative_path)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as file:
        file.write(data)
    print(f"{relative_path}: {len(data)} bytes")


################################################################################
# Checker.png
################################################################################

def png_chunk(kind, payload):
    return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF)


def encode_png(width, height, color_type, texel):
    """A PNG of 8-bit channels; texel(x, y) returns the channels of color_type (0: gray, 2: RGB, 6: RGBA)."""
    rows = bytearray()
    for y in range(height):
        rows.append(0)  # Filter type: none
        for x in range(width):
            rows.extend(texel(x, y))
    header = struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header) + png_chunk(b"IDAT", zlib.compress(bytes(rows), 9))
            + png_chunk(b"IEND", b""))


def make_checker_png():
    orange = (230, 120, 30, 255)
    cream = (240, 230, 200, 255)
    return encode_png(64, 64, 6, lambda x, y: orange if ((x // 16) + (y // 16)) % 2 == 0 else cream)


def make_bumps_normal_png():
    # Every 4x4 cell slopes away from its center: X and Y are exact binary fractions, Z a correctly rounded sqrt.
    def texel(x, y):
        slope_x = ((x % 4) - 1.5) / 4.0
        slope_y = ((y % 4) - 1.5) / 4.0
        normal = (slope_x, slope_y, math.sqrt(1.0 - slope_x * slope_x - slope_y * slope_y))
        return tuple(int((component * 0.5 + 0.5) * 255.0 + 0.5) for component in normal)
    return encode_png(16, 16, 2, texel)


def make_roughness_png():
    return encode_png(16, 16, 0, lambda x, y: (40 + 12 * x + y,))


def make_packed_mask_png():
    # Red: stripes along x; green: a ramp along y; blue: a checker. No two channels are equal anywhere it matters.
    return encode_png(16, 16, 2, lambda x, y: (60 + 180 * ((x // 2) % 2), 70 + 10 * y, 200 if (x + y) % 2 == 0 else 30))


def make_splat_png():
    # Integers only: the squared distance from the center in half texels, 0 to 961 along an axis.
    def texel(x, y):
        distance = (2 * x - 31) ** 2 + (2 * y - 31) ** 2
        return (max(0, min(255, (900 - distance) * 255 // 500)),)
    return encode_png(32, 32, 0, texel)


################################################################################
# Sky.hdr
################################################################################

def to_rgbe(color):
    brightest = max(color)
    if brightest < 1e-32:
        return bytes((0, 0, 0, 0))
    mantissa, exponent = math.frexp(brightest)
    scale = mantissa * 256.0 / brightest
    return bytes((int(color[0] * scale), int(color[1] * scale), int(color[2] * scale), exponent + 128))


# The sun of Sky.hdr: a texel 34 degrees up (row 2 of 8), far brighter than the sky around it.
SKY_SUN_TEXEL = (3, 2)
SKY_SUN_RADIANCE = (900.0, 850.0, 760.0)


def make_sky_hdr():
    width, height = 16, 8
    zenith = (0.25, 0.45, 1.2)
    horizon = (1.4, 1.3, 1.1)
    ground = (0.25, 0.2, 0.15)
    pixels = bytearray()
    for y in range(height):
        # Rows 0-3 are the upper hemisphere (zenith to horizon), rows 4-7 the ground.
        if y < height // 2:
            t = y / (height // 2 - 1)
            color = tuple(zenith[i] + (horizon[i] - zenith[i]) * t for i in range(3))
        else:
            color = ground
        for x in range(width):
            if (x, y) == SKY_SUN_TEXEL:
                pixels.extend(to_rgbe(SKY_SUN_RADIANCE))
                continue
            # A slightly warmer band around the sun's columns, so the map is not rotationally symmetric.
            warmth = 1.5 if x in (3, 4) and y == 2 else 1.0
            pixels.extend(to_rgbe((color[0] * warmth, color[1] * warmth, color[2])))
    # Rows narrower than 8 pixels or not starting with the 2, 2 run-length marker are stored flat.
    header = f"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {height} +X {width}\n".encode("ascii")
    return header + bytes(pixels)


def make_probe_hdr():
    width, height = 32, 16
    pixels = bytearray()
    for y in range(height):
        for x in range(width):
            # Columns 8-23 face +X (Include/IBL.slang: u = atan2(z, x) / 2 pi + 0.5); a window in the middle rows there.
            if y >= 12:
                color = (0.05, 0.04, 0.03)  # The floor
            elif 13 <= x <= 18 and 4 <= y <= 8:
                color = (3.0, 2.8, 2.5)  # The window
            elif y < 3:
                color = (0.6, 0.55, 0.5)  # The ceiling
            else:
                color = (0.5, 0.25, 0.12) if x < 16 else (0.15, 0.3, 0.45)  # Warm and cool walls
            pixels.extend(to_rgbe(color))
    header = f"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {height} +X {width}\n".encode("ascii")
    return header + bytes(pixels)


def make_room_light_hdr():
    # The layout of RenderData::c_RoomLightGrid (IBL/RoomLight.comp.slang): 16 x 8 x 16 points across the box, the directions
    # +X, -X, +Y, -Y, +Z and -Z side by side, the layers along Z under each other, and 8 rows more with the box's center.
    grid = (16, 8, 16)
    directions = ((1.2, 1.1, 0.9), (0.4, 0.35, 0.3), (0.7, 0.7, 0.7), (0.3, 0.28, 0.25), (0.6, 0.5, 0.4), (0.4, 0.5, 0.6))
    width, height = grid[0] * len(directions), grid[1] * (grid[2] + 1)
    data = bytearray(f"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {height} +X {width}\n".encode("ascii"))
    for row in range(height):
        layer, level = divmod(row, grid[1])
        share = 1.0 if layer == grid[2] else (0.5 + (layer + 0.5) / grid[2]) * (0.75 + 0.5 * (level + 0.5) / grid[1])
        texels = [to_rgbe(tuple(channel * share for channel in color)) for color in directions]
        # A run-length scanline: its marker and width, then each channel in runs, one a direction.
        data.extend((2, 2, width >> 8, width & 255))
        for channel in range(4):
            for texel in texels:
                data.extend((128 + grid[0], texel[channel]))
    return bytes(data)


################################################################################
# Blip.wav
################################################################################

def make_blip_wav():
    sample_rate = 11025
    sample_count = sample_rate // 10
    samples = bytearray()
    for index in range(sample_count):
        envelope = min(1.0, index / 64.0, (sample_count - index) / 64.0)
        value = 0.4 * envelope * math.sin(2.0 * math.pi * 880.0 * index / sample_rate)
        samples.extend(struct.pack("<h", int(round(value * 32767))))
    fmt = struct.pack("<HHIIHH", 1, 1, sample_rate, sample_rate * 2, 2, 16)  # PCM, mono, 16 bits
    body = b"WAVE" + b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"data" + struct.pack("<I", len(samples)) + bytes(samples)
    return b"RIFF" + struct.pack("<I", len(body)) + body


################################################################################
# FeatureBlocks.ttf
################################################################################

def table_checksum(data):
    padded = data + b"\0" * (-len(data) % 4)
    return sum(struct.unpack(f">{len(padded) // 4}I", padded)) & 0xFFFFFFFF


def make_cmap():
    # Format 4: space maps to glyph 1, '!'..'~' to glyph 2 (through the glyph id array), plus the final 0xFFFF segment.
    first, last = 33, 126
    seg_count = 3
    end_codes = [32, last, 0xFFFF]
    start_codes = [32, first, 0xFFFF]
    id_deltas = [1 - 32, 0, 1]
    id_range_offsets = [0, 2 * (seg_count - 1), 0]  # Segment 1 points at the start of the glyph id array
    glyph_ids = [2] * (last - first + 1)
    search_range = 2 * (2 ** int(math.log2(seg_count)))
    entry_selector = int(math.log2(search_range // 2))
    range_shift = 2 * seg_count - search_range
    body = struct.pack(">HHHH", 2 * seg_count, search_range, entry_selector, range_shift)
    body += struct.pack(f">{seg_count}H", *end_codes) + struct.pack(">H", 0)
    body += struct.pack(f">{seg_count}H", *start_codes)
    body += struct.pack(f">{seg_count}h", *id_deltas)
    body += struct.pack(f">{seg_count}H", *id_range_offsets)
    body += struct.pack(f">{len(glyph_ids)}H", *glyph_ids)
    subtable = struct.pack(">HHH", 4, 6 + len(body), 0) + body
    return struct.pack(">HH", 0, 1) + struct.pack(">HHI", 3, 1, 12) + subtable  # Windows, Unicode BMP


def make_block_glyph():
    # One clockwise contour of four on-curve points; coordinates are 16-bit deltas.
    points = [(50, 0), (50, 700), (550, 700), (550, 0)]
    data = struct.pack(">hhhhh", 1, 50, 0, 550, 700)
    data += struct.pack(">H", len(points) - 1) + struct.pack(">H", 0)  # End point of the contour, no instructions
    data += bytes([0x01] * len(points))  # On curve, long coordinates
    previous = (0, 0)
    x_deltas, y_deltas = [], []
    for point in points:
        x_deltas.append(point[0] - previous[0])
        y_deltas.append(point[1] - previous[1])
        previous = point
    data += struct.pack(f">{len(points)}h", *x_deltas) + struct.pack(f">{len(points)}h", *y_deltas)
    return data


def make_name_table():
    names = {
        1: "Strata Feature Blocks",
        2: "Regular",
        4: "Strata Feature Blocks Regular",
        6: "StrataFeatureBlocks-Regular",
    }
    records = b""
    strings = b""
    for name_id, text in names.items():
        encoded = text.encode("utf-16-be")
        records += struct.pack(">HHHHHH", 3, 1, 0x409, name_id, len(encoded), len(strings))
        strings += encoded
    return struct.pack(">HHH", 0, len(names), 6 + len(records)) + records + strings


def make_font():
    block = make_block_glyph()
    assert len(block) % 2 == 0
    glyph_count = 3  # .notdef and space are empty, glyph 2 is the block
    tables = {
        b"cmap": make_cmap(),
        b"glyf": block,
        b"head": struct.pack(">HHIIIHHqqhhhhHHhhh", 1, 0, 0x00010000, 0, 0x5F0F3CF5, 0x000B, 1000, 0, 0,
                             50, 0, 550, 700, 0, 8, 2, 0, 0),
        b"hhea": struct.pack(">HHhhhHhhhhhhhhhhhH", 1, 0, 800, -200, 0, 600, 50, 50, 550, 1, 0, 0, 0, 0, 0, 0, 0,
                             glyph_count),
        b"hmtx": struct.pack(">HhHhHh", 600, 0, 600, 0, 600, 50),
        b"loca": struct.pack(">4H", 0, 0, 0, len(block) // 2),
        b"maxp": struct.pack(">I14H", 0x00010000, glyph_count, 4, 1, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0),
        b"name": make_name_table(),
        b"post": struct.pack(">IIhhIIIII", 0x00030000, 0, -100, 50, 1, 0, 0, 0, 0),
    }

    tags = sorted(tables)
    entry_selector = int(math.log2(len(tags)))
    search_range = 16 * (2 ** entry_selector)
    directory = struct.pack(">IHHHH", 0x00010000, len(tags), search_range, entry_selector, 16 * len(tags) - search_range)
    offset = len(directory) + 16 * len(tags)
    records = b""
    body = b""
    for tag in tags:
        data = tables[tag]
        records += tag + struct.pack(">III", table_checksum(data), offset + len(body), len(data))
        body += data + b"\0" * (-len(data) % 4)
    font = bytearray(directory + records + body)

    # head.checkSumAdjustment makes the whole file sum to 0xB1B0AFBA.
    head_offset = struct.unpack(">I", records[tags.index(b"head") * 16 + 8:tags.index(b"head") * 16 + 12])[0]
    adjustment = (0xB1B0AFBA - table_checksum(bytes(font))) & 0xFFFFFFFF
    font[head_offset + 8:head_offset + 12] = struct.pack(">I", adjustment)
    return bytes(font)


################################################################################
# Platform.gltf
################################################################################

def box_faces(half):
    hx, hy, hz = half
    # (normal, four corners counter-clockwise seen from outside)
    return [
        ((0, 1, 0), [(-hx, hy, hz), (hx, hy, hz), (hx, hy, -hz), (-hx, hy, -hz)]),
        ((0, -1, 0), [(-hx, -hy, -hz), (hx, -hy, -hz), (hx, -hy, hz), (-hx, -hy, hz)]),
        ((0, 0, 1), [(-hx, -hy, hz), (hx, -hy, hz), (hx, hy, hz), (-hx, hy, hz)]),
        ((0, 0, -1), [(hx, -hy, -hz), (-hx, -hy, -hz), (-hx, hy, -hz), (hx, hy, -hz)]),
        ((1, 0, 0), [(hx, -hy, hz), (hx, -hy, -hz), (hx, hy, -hz), (hx, hy, hz)]),
        ((-1, 0, 0), [(-hx, -hy, -hz), (-hx, -hy, hz), (-hx, hy, hz), (-hx, hy, -hz)]),
    ]


def make_platform_mesh():
    positions, normals, uvs, indices = [], [], [], []
    for normal, corners in box_faces((2.0, 0.25, 2.0)):
        base = len(positions)
        positions.extend(corners)
        normals.extend([normal] * 4)
        uvs.extend([(0.0, 2.0), (2.0, 2.0), (2.0, 0.0), (0.0, 0.0)])
        indices.extend([base, base + 1, base + 2, base, base + 2, base + 3])
    return positions, normals, uvs, indices


def normalize(vector):
    length = math.sqrt(sum(component * component for component in vector))
    return tuple(component / length for component in vector)


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def subtract(a, b):
    return tuple(a[i] - b[i] for i in range(3))


def make_beacon_mesh():
    half, height = 0.3, 0.75
    apex = (0.0, height, 0.0)
    base_corners = [(-half, 0.0, half), (half, 0.0, half), (half, 0.0, -half), (-half, 0.0, -half)]
    positions, normals, uvs, indices = [], [], [], []
    for index in range(4):
        a, b = base_corners[index], base_corners[(index + 1) % 4]
        normal = normalize(cross(subtract(b, a), subtract(apex, a)))  # Counter-clockwise a, b, apex
        start = len(positions)
        positions.extend([a, b, apex])
        normals.extend([normal] * 3)
        uvs.extend([(0.0, 1.0), (1.0, 1.0), (0.5, 0.0)])
        indices.extend([start, start + 1, start + 2])
    start = len(positions)
    positions.extend(reversed(base_corners))  # Seen from below
    normals.extend([(0.0, -1.0, 0.0)] * 4)
    uvs.extend([(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)])
    indices.extend([start, start + 1, start + 2, start, start + 2, start + 3])
    return positions, normals, uvs, indices


def make_platform_gltf():
    buffer = bytearray()
    buffer_views = []
    accessors = []

    def add_view(data, target):
        while len(buffer) % 4:
            buffer.append(0)
        buffer_views.append({"buffer": 0, "byteOffset": len(buffer), "byteLength": len(data), "target": target})
        buffer.extend(data)
        return len(buffer_views) - 1

    def add_vectors(values, kind, with_bounds=False):
        width = len(values[0])
        data = b"".join(struct.pack(f"<{width}f", *value) for value in values)
        accessor = {"bufferView": add_view(data, 34962), "componentType": 5126, "count": len(values), "type": kind}
        if with_bounds:
            accessor["min"] = [min(value[i] for value in values) for i in range(width)]
            accessor["max"] = [max(value[i] for value in values) for i in range(width)]
        accessors.append(accessor)
        return len(accessors) - 1

    def add_indices(values):
        data = struct.pack(f"<{len(values)}H", *values)
        accessors.append({"bufferView": add_view(data, 34963), "componentType": 5123, "count": len(values), "type": "SCALAR"})
        return len(accessors) - 1

    meshes = []
    for name, (positions, normals, uvs, indices), material in (("Platform", make_platform_mesh(), 0), ("Beacon", make_beacon_mesh(), 1)):
        attributes = {
            "POSITION": add_vectors(positions, "VEC3", with_bounds=True),
            "NORMAL": add_vectors(normals, "VEC3"),
            "TEXCOORD_0": add_vectors(uvs, "VEC2"),
        }
        meshes.append({"name": name, "primitives": [{"attributes": attributes, "indices": add_indices(indices), "material": material}]})

    document = {
        "asset": {"version": "2.0", "generator": "Strata FeatureTest GenerateAssets.py"},
        "scene": 0,
        "scenes": [{"name": "Platform", "nodes": [0]}],
        "nodes": [
            {"name": "Platform", "mesh": 0, "children": [1, 2]},
            {"name": "Beacon", "mesh": 1, "translation": [0.0, 0.25, 0.0]},
            {"name": "LeftOut", "mesh": 1, "translation": [1.5, 0.25, 1.5]},
        ],
        "meshes": meshes,
        "materials": [
            {
                "name": "PlatformMaterial",
                "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0.0, "roughnessFactor": 0.8},
                "extensions": {
                    "KHR_materials_clearcoat": {
                        "clearcoatFactor": 0.6, "clearcoatRoughnessFactor": 0.15, "clearcoatTexture": {"index": 0},
                    },
                    "KHR_materials_specular": {"specularFactor": 0.5},
                },
            },
            {
                "name": "BeaconMaterial",
                "pbrMetallicRoughness": {"baseColorFactor": [0.2, 0.6, 1.0, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.3},
                "emissiveFactor": [0.1, 0.3, 0.6],
                "extensions": {
                    "KHR_materials_transmission": {"transmissionFactor": 0.8},
                    "KHR_materials_volume": {"thicknessFactor": 0.2, "attenuationColor": [0.6, 0.8, 1.0], "attenuationDistance": 1.0},
                    "KHR_materials_ior": {"ior": 1.45},
                },
            },
        ],
        "extensionsUsed": ["KHR_materials_clearcoat", "KHR_materials_transmission", "KHR_materials_volume", "KHR_materials_ior",
                           "KHR_materials_specular"],
        "textures": [{"source": 0, "sampler": 0}],
        "images": [{"uri": "../Textures/Checker.png"}],
        "samplers": [{"magFilter": 9728, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{
            "byteLength": len(buffer),
            "uri": "data:application/octet-stream;base64," + base64.b64encode(bytes(buffer)).decode("ascii"),
        }],
    }
    return (json.dumps(document, indent="\t") + "\n").encode("utf-8")


################################################################################
# Arm.gltf
################################################################################

def quaternion_about(axis, degrees):
    half = math.radians(degrees) * 0.5
    sine = math.sin(half)
    return (axis[0] * sine, axis[1] * sine, axis[2] * sine, math.cos(half))


def make_arm_mesh():
    """A square tube from y = 0 to 1 (13 rings of 8 vertices: every corner once per face) with its skin influences."""
    corners = [(-0.08, -0.08), (0.08, -0.08), (0.08, 0.08), (-0.08, 0.08)]
    positions, normals, joints, weights, indices = [], [], [], [], []
    rings = 13
    for ring in range(rings):
        y = ring / 12.0
        # Shoulder (joint 0) below 0.4, elbow (joint 1) from 0.6, wrist (joint 2) at the top; blended in between.
        if y < 0.4:
            influence = ((0, 1), (255, 0))
        elif y < 0.6:
            elbow = int(round((y - 0.4) / 0.2 * 255.0))
            influence = ((0, 1), (255 - elbow, elbow))
        elif y < 0.95:
            influence = ((1, 2), (255, 0))
        else:
            influence = ((2, 1), (255, 0))
        for face in range(4):
            a, b = corners[face], corners[(face + 1) % 4]
            normal = normalize(((a[0] + b[0]) * 0.5, 0.0, (a[1] + b[1]) * 0.5))
            for corner in (a, b):
                positions.append((corner[0], y, corner[1]))
                normals.append(normal)
                joints.append((influence[0][0], influence[0][1], 0, 0))
                weights.append((influence[1][0], influence[1][1], 0, 0))
    for ring in range(rings - 1):
        for face in range(4):
            bottom = ring * 8 + face * 2
            top = bottom + 8
            indices.extend([bottom, top + 1, bottom + 1, bottom, top, top + 1])  # Counter-clockwise seen from outside
    return positions, normals, joints, weights, indices


def make_arm_gltf():
    buffer = bytearray()
    buffer_views = []
    accessors = []

    def add(data, count, kind, component_type, normalized=False, bounds=None):
        while len(buffer) % 4:
            buffer.append(0)
        buffer_views.append({"buffer": 0, "byteOffset": len(buffer), "byteLength": len(data)})
        buffer.extend(data)
        accessor = {"bufferView": len(buffer_views) - 1, "componentType": component_type, "count": count, "type": kind}
        if normalized:
            accessor["normalized"] = True
        if bounds:
            accessor["min"], accessor["max"] = bounds
        accessors.append(accessor)
        return len(accessors) - 1

    def floats(values):
        return b"".join(struct.pack("<f", value) for value in values)

    positions, normals, joints, weights, indices = make_arm_mesh()
    attributes = {
        "POSITION": add(b"".join(struct.pack("<3f", *p) for p in positions), len(positions), "VEC3", 5126,
                        bounds=([min(p[i] for p in positions) for i in range(3)], [max(p[i] for p in positions) for i in range(3)])),
        "NORMAL": add(b"".join(struct.pack("<3f", *n) for n in normals), len(normals), "VEC3", 5126),
        "JOINTS_0": add(b"".join(struct.pack("<4B", *j) for j in joints), len(joints), "VEC4", 5121),
        "WEIGHTS_0": add(b"".join(struct.pack("<4B", *w) for w in weights), len(weights), "VEC4", 5121, normalized=True),
    }
    index_accessor = add(struct.pack(f"<{len(indices)}H", *indices), len(indices), "SCALAR", 5123)
    # Inverse bind matrices (column-major): the joints are bound where they rest, 0, 0.5 and 1 up the arm, and the grip at
    # the wrist.
    inverse_bind = []
    for height in (0.0, 0.5, 1.0, 1.0):
        inverse_bind.extend([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -height, 0, 1])
    inverse_bind_accessor = add(floats(inverse_bind), 4, "MAT4", 5126)

    # Wave: the elbow bends 0 -> 90 -> 0 degrees about +Z in one second, baked at 30 keys per second (linear; the importer
    # reduces it to its three corners).
    wave_times = [key / 30.0 for key in range(31)]
    wave_rotations = []
    for time in wave_times:
        wave_rotations.extend(quaternion_about((0.0, 0.0, 1.0), 90.0 * (1.0 - abs(1.0 - 2.0 * time))))
    wave_time_accessor = add(floats(wave_times), len(wave_times), "SCALAR", 5126, bounds=([0.0], [1.0]))
    wave_value_accessor = add(floats(wave_rotations), len(wave_times), "VEC4", 5126)

    # Swing: the shoulder (the root motion joint) travels 0.5 along +X (linear) while it turns 30 degrees about +Z along a
    # cubic spline, and the wrist steps to 1.25 times its size halfway.
    swing_times = [0.0, 1.0]
    swing_time_accessor = add(floats(swing_times), 2, "SCALAR", 5126, bounds=([0.0], [1.0]))
    travel_accessor = add(floats([0.0, 0.0, 0.0, 0.5, 0.0, 0.0]), 2, "VEC3", 5126)
    turn = quaternion_about((0.0, 0.0, 1.0), 30.0)
    spline = [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.2, 0.0,
              0.0, 0.0, 0.2, 0.0, turn[0], turn[1], turn[2], turn[3], 0.0, 0.0, 0.0, 0.0]
    spline_accessor = add(floats(spline), 6, "VEC4", 5126)
    step_times = [0.0, 0.5]
    step_time_accessor = add(floats(step_times), 2, "SCALAR", 5126, bounds=([0.0], [0.5]))
    step_accessor = add(floats([1.0, 1.0, 1.0, 1.25, 1.25, 1.25]), 2, "VEC3", 5126)

    document = {
        "asset": {"version": "2.0", "generator": "Strata FeatureTest GenerateAssets.py"},
        "scene": 0,
        "scenes": [{"name": "Arm", "nodes": [0, 1]}],
        "nodes": [
            {"name": "Arm", "mesh": 0, "skin": 0},
            {"name": "Armature", "children": [2]},
            {"name": "Shoulder", "children": [3, 5]},
            {"name": "Elbow", "translation": [0.0, 0.5, 0.0], "children": [4]},
            {"name": "Wrist", "translation": [0.0, 0.5, 0.0]},
            {"name": "Grip", "translation": [0.0, 1.0, 0.0]},
        ],
        "meshes": [{"name": "Arm", "primitives": [{"attributes": attributes, "indices": index_accessor, "material": 0}]}],
        "materials": [{
            "name": "ArmMaterial",
            "pbrMetallicRoughness": {"baseColorFactor": [0.9, 0.45, 0.15, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.6},
        }],
        "skins": [{"name": "ArmSkin", "joints": [2, 3, 4, 5], "skeleton": 2, "inverseBindMatrices": inverse_bind_accessor}],
        "animations": [
            {
                "name": "Wave",
                "samplers": [{"input": wave_time_accessor, "output": wave_value_accessor, "interpolation": "LINEAR"}],
                "channels": [{"sampler": 0, "target": {"node": 3, "path": "rotation"}}],
            },
            {
                "name": "Swing",
                "samplers": [
                    {"input": swing_time_accessor, "output": travel_accessor, "interpolation": "LINEAR"},
                    {"input": swing_time_accessor, "output": spline_accessor, "interpolation": "CUBICSPLINE"},
                    {"input": step_time_accessor, "output": step_accessor, "interpolation": "STEP"},
                ],
                "channels": [
                    {"sampler": 0, "target": {"node": 2, "path": "translation"}},
                    {"sampler": 1, "target": {"node": 2, "path": "rotation"}},
                    {"sampler": 2, "target": {"node": 4, "path": "scale"}},
                ],
            },
        ],
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{
            "byteLength": len(buffer),
            "uri": "data:application/octet-stream;base64," + base64.b64encode(bytes(buffer)).decode("ascii"),
        }],
    }
    return (json.dumps(document, indent="\t") + "\n").encode("utf-8")


################################################################################
# Warm.cube
################################################################################

def crc32c(data):
    checksum = 0xFFFFFFFF
    for byte in data:
        checksum ^= byte
        for _ in range(8):
            checksum = (checksum >> 1) ^ (0x82F63B78 if checksum & 1 else 0)
    return checksum ^ 0xFFFFFFFF


def make_arm_clips():
    clip = {"Key": "Wave Left", "Name": "Wave Left", "Origin": "Mirror", "MirrorOf": "Wave"}
    return make_clip_file([clip])


def make_clip_file(clips, keys=None):
    """The clips of an .stkeys file; `keys` holds the GLB of those that have keys of their own, by clip key."""
    data = b""
    for clip in clips:
        if keys and clip["Key"] in keys:
            own = keys[clip["Key"]]
            clip["Keys"] = {"Offset": len(data), "Size": len(own), "Checksum": crc32c(own)}
            data += own
    index = json.dumps({"Blend": "", "Clips": clips, "FrameRate": 0.0}, separators=(",", ":"), sort_keys=True).encode("utf-8")
    # Only readers of version 2 know drafts.
    version = 2 if any(clip["Origin"] == "Draft" for clip in clips) else 1
    return struct.pack("<4sIII", b"STKY", version, len(index), crc32c(index)) + index + data


################################################################################
# Walker.gltf
################################################################################

def make_walker(name, velocity):
    """The least that walks, without a mesh: a root that carries hips, a head and two feet, facing +Z, and one animation that
    steps on the spot the way of `velocity` (x, z in units per second; +X is its left): each foot is down for 0.6 of the
    stride and swings for the rest. The glTF document and its buffer."""
    down, lift = 0.6, 0.2
    buffer = bytearray()
    buffer_views = []
    accessors = []

    def add(values, kind, bounds=None):
        data = b"".join(struct.pack("<f", value) for value in values)
        buffer_views.append({"buffer": 0, "byteOffset": len(buffer), "byteLength": len(data)})
        buffer.extend(data)
        accessor = {"bufferView": len(buffer_views) - 1, "componentType": 5126, "count": len(values) // (3 if kind == "VEC3" else 1), "type": kind}
        if bounds:
            accessor["min"], accessor["max"] = bounds
        accessors.append(accessor)
        return len(accessors) - 1

    times = [key / 60.0 for key in range(61)]
    time_accessor = add(times, "SCALAR", ([0.0], [1.0]))
    channels, samplers = [], []
    for foot, (node, rest, lands) in enumerate(((3, 0.2, 0.1), (4, -0.2, 0.6))):
        values = []
        for time in times:
            through = (time - lands) % 1.0
            ahead, height = 1.0 - 2.0 * through / down, 0.0
            if through > down:
                swing = (through - down) / (1.0 - down)
                ahead, height = 2.0 * swing - 1.0, lift * math.sin(swing * math.pi)
            values.extend((rest + velocity[0] * down * 0.5 * ahead, 0.1 + height, velocity[1] * down * 0.5 * ahead))
        samplers.append({"input": time_accessor, "output": add(values, "VEC3"), "interpolation": "LINEAR"})
        channels.append({"sampler": foot, "target": {"node": node, "path": "translation"}})
    document = {
        "asset": {"version": "2.0", "generator": "Strata FeatureTest GenerateAssets.py"},
        "scene": 0,
        "scenes": [{"name": "Walker", "nodes": [0]}],
        "nodes": [
            {"name": "Root", "children": [1, 3, 4]},
            {"name": "Hips", "translation": [0.0, 1.0, 0.0], "children": [2]},
            {"name": "Head", "translation": [0.0, 0.8, 0.0]},
            {"name": "Foot.L", "translation": [0.2, 0.1, 0.0]},
            {"name": "Foot.R", "translation": [-0.2, 0.1, 0.0]},
        ],
        "animations": [{"name": name, "samplers": samplers, "channels": channels}],
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": len(buffer)}],
    }
    return document, bytes(buffer)


def make_walker_gltf():
    document, buffer = make_walker("StepLeft", (0.5, 0.0))
    document["buffers"][0]["uri"] = "data:application/octet-stream;base64," + base64.b64encode(buffer).decode("ascii")
    return (json.dumps(document, indent="\t") + "\n").encode("utf-8")


def make_walker_keys(name, velocity):
    document, buffer = make_walker(name, velocity)
    text = json.dumps(document, separators=(",", ":")).encode("utf-8")
    text += b" " * (-len(text) % 4)
    buffer += b"\0" * (-len(buffer) % 4)
    return (struct.pack("<III", 0x46546C67, 2, 28 + len(text) + len(buffer)) + struct.pack("<II", len(text), 0x4E4F534A) + text
            + struct.pack("<II", len(buffer), 0x004E4942) + buffer)


def make_walker_clips():
    clips = [
        {"Key": "StepLeft", "Name": "StepLeft", "Origin": "Blender"},
        {"Key": "StepRight", "Name": "StepRight", "Origin": "Mirror", "MirrorOf": "StepLeft"},
        {"Key": "StepBack", "Name": "StepBack", "Origin": "Blender"},
    ]
    keys = {"StepLeft": make_walker_keys("StepLeft", (1.0, 0.0)), "StepBack": make_walker_keys("StepBack", (0.0, -1.0))}
    return make_clip_file(clips, keys)


################################################################################
# Strider.gltf
################################################################################

# A joint's name, its parent and where it rests in the model. Facing +Z, its left is +X.
STRIDER_JOINTS = [
    ("Root", None, (0.0, 0.0, 0.0)),
    ("Hips", 0, (0.0, 1.0, 0.0)),
    ("Spine", 1, (0.0, 1.3, 0.0)),
    ("Head", 2, (0.0, 1.55, 0.0)),
    ("Thigh.L", 1, (0.1, 0.95, 0.0)),
    ("Shin.L", 4, (0.1, 0.5, 0.04)),
    ("Foot.L", 5, (0.1, 0.08, 0.0)),
    ("Thigh.R", 1, (-0.1, 0.95, 0.0)),
    ("Shin.R", 7, (-0.1, 0.5, 0.04)),
    ("Foot.R", 8, (-0.1, 0.08, 0.0)),
    ("Arm.L", 2, (0.21, 1.45, 0.0)),
    ("Arm.R", 2, (-0.21, 1.45, 0.0)),
]

# The box each joint carries: its lowest and highest corner in the model.
STRIDER_BOXES = [
    (1, (-0.15, 0.92, -0.08), (0.15, 1.12, 0.08)),
    (2, (-0.17, 1.12, -0.09), (0.17, 1.5, 0.09)),
    (3, (-0.09, 1.55, -0.1), (0.09, 1.8, 0.1)),
    (4, (0.035, 0.5, -0.05), (0.165, 0.95, 0.07)),
    (5, (0.045, 0.1, -0.05), (0.155, 0.5, 0.06)),
    (6, (0.045, 0.0, -0.08), (0.155, 0.1, 0.18)),
    (7, (-0.165, 0.5, -0.05), (-0.035, 0.95, 0.07)),
    (8, (-0.155, 0.1, -0.05), (-0.045, 0.5, 0.06)),
    (9, (-0.155, 0.0, -0.08), (-0.045, 0.1, 0.18)),
    (10, (0.18, 0.85, -0.04), (0.25, 1.48, 0.04)),
    (11, (-0.25, 0.85, -0.04), (-0.18, 1.48, 0.04)),
]


def get_strider_offset(joint):
    """Where a joint rests from its parent."""
    parent, place = STRIDER_JOINTS[joint][1], STRIDER_JOINTS[joint][2]
    return place if parent is None else tuple(a - b for a, b in zip(place, STRIDER_JOINTS[parent][2]))


def make_strider_leg(ankle, hip, thigh, shin):
    """Degrees that the thigh, the shin and the foot turn about +X, each from its parent, for the ankle to stand at `ankle`
    (y, z) below the hip joint at `hip`, with the knee ahead and the foot level. `thigh` and `shin`: the joints' bones at rest."""
    def length(vector):
        return math.sqrt(vector[0] * vector[0] + vector[1] * vector[1])

    def angle(vector):
        return math.atan2(vector[1], vector[0])

    whole = (ankle[0] - hip[0], ankle[1] - hip[1])
    upper, lower, reach = length(thigh), length(shin), length(whole)
    bend = math.acos((upper * upper + reach * reach - lower * lower) / (2.0 * upper * reach))
    # Angles grow from +Y over +Z: a knee ahead of the line down to the foot lies at a smaller one.
    upper_angle = (angle(whole) % (2.0 * math.pi)) - bend
    knee = (hip[0] + upper * math.cos(upper_angle), hip[1] + upper * math.sin(upper_angle))
    thigh_turn = upper_angle - angle(thigh)
    shin_turn = angle((ankle[0] - knee[0], ankle[1] - knee[1])) - angle(shin)
    turns = (thigh_turn, shin_turn - thigh_turn, -shin_turn)
    return [math.degrees((turn + math.pi) % (2.0 * math.pi) - math.pi) for turn in turns]


def make_strider_gltf():
    down, lift, speed = 0.6, 0.1, 0.9
    buffer = bytearray()
    buffer_views = []
    accessors = []

    def add(data, count, kind, component_type, bounds=None):
        buffer.extend(b"\0" * (-len(buffer) % 4))
        buffer_views.append({"buffer": 0, "byteOffset": len(buffer), "byteLength": len(data)})
        buffer.extend(data)
        accessor = {"bufferView": len(buffer_views) - 1, "componentType": component_type, "count": count, "type": kind}
        if bounds:
            accessor["min"], accessor["max"] = bounds
        accessors.append(accessor)
        return len(accessors) - 1

    def add_floats(values, kind, bounds=None):
        return add(b"".join(struct.pack("<f", value) for value in values), len(values) // {"SCALAR": 1, "VEC3": 3, "VEC4": 4, "MAT4": 16}[kind], kind, 5126, bounds)

    positions, normals, joints, indices = [], [], [], []
    for joint, low, high in STRIDER_BOXES:
        for axis in range(3):
            for side in (low, high):
                normal = [0.0, 0.0, 0.0]
                normal[axis] = -1.0 if side is low else 1.0
                first = len(positions)
                for u, v in ((0, 0), (1, 0), (1, 1), (0, 1)):
                    corner = [0.0, 0.0, 0.0]
                    corner[axis] = side[axis]
                    corner[(axis + 1) % 3] = (low, high)[u][(axis + 1) % 3]
                    corner[(axis + 2) % 3] = (low, high)[v][(axis + 2) % 3]
                    positions.append(tuple(corner))
                    normals.append(tuple(normal))
                    joints.append((joint, 0, 0, 0))
                # Counter-clockwise seen from outside
                order = (0, 1, 2, 0, 2, 3) if side is high else (0, 2, 1, 0, 3, 2)
                indices.extend(first + corner for corner in order)
    attributes = {
        "POSITION": add_floats([value for position in positions for value in position], "VEC3",
                               ([min(p[i] for p in positions) for i in range(3)], [max(p[i] for p in positions) for i in range(3)])),
        "NORMAL": add_floats([value for normal in normals for value in normal], "VEC3"),
        "JOINTS_0": add(b"".join(struct.pack("<4B", *joint) for joint in joints), len(joints), "VEC4", 5121),
        "WEIGHTS_0": add_floats([1.0, 0.0, 0.0, 0.0] * len(positions), "VEC4"),
    }
    index_accessor = add(struct.pack(f"<{len(indices)}H", *indices), len(indices), "SCALAR", 5123)
    inverse_bind = []
    for _, _, place in STRIDER_JOINTS:
        inverse_bind.extend([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -place[0], -place[1], -place[2], 1])
    inverse_bind_accessor = add_floats(inverse_bind, "MAT4")

    # Walk: each foot is down for 0.6 of the second and swings for the rest, the hips rise over the leg that stands.
    times = [key / 30.0 for key in range(31)]
    hips = []
    turns = {joint: [] for joint in (4, 5, 6, 7, 8, 9, 10, 11)}
    for time in times:
        height = 0.94 + 0.01 * math.cos(4.0 * math.pi * (time - 0.4))
        hips.extend((0.0, height, 0.0))
        for thigh, lands in ((4, 0.1), (7, 0.6)):
            through = (time - lands) % 1.0
            ahead, up = 1.0 - 2.0 * through / down, 0.0
            if through > down:
                swing = (through - down) / (1.0 - down)
                ahead, up = 2.0 * swing - 1.0, lift * math.sin(swing * math.pi)
            ankle = (0.08 + up, speed * down * 0.5 * ahead)
            degrees = make_strider_leg(ankle, (height + get_strider_offset(thigh)[1], 0.0), get_strider_offset(thigh + 1)[1:], get_strider_offset(thigh + 2)[1:])
            for joint, turn in zip(range(thigh, thigh + 3), degrees):
                turns[joint].extend(quaternion_about((1.0, 0.0, 0.0), turn))
            # The arm swings with the other side's leg.
            turns[10 if thigh == 4 else 11].extend(quaternion_about((1.0, 0.0, 0.0), 20.0 * math.cos(2.0 * math.pi * (time - lands))))
    time_accessor = add_floats(times, "SCALAR", ([0.0], [1.0]))
    samplers = [{"input": time_accessor, "output": add_floats(hips, "VEC3"), "interpolation": "LINEAR"}]
    channels = [{"sampler": 0, "target": {"node": 1, "path": "translation"}}]
    for joint, values in turns.items():
        channels.append({"sampler": len(samplers), "target": {"node": joint, "path": "rotation"}})
        samplers.append({"input": time_accessor, "output": add_floats(values, "VEC4"), "interpolation": "LINEAR"})

    nodes = []
    for joint, (name, _, _) in enumerate(STRIDER_JOINTS):
        node = {"name": name, "translation": list(get_strider_offset(joint))}
        children = [child for child, other in enumerate(STRIDER_JOINTS) if other[1] == joint]
        if children:
            node["children"] = children
        nodes.append(node)
    nodes.append({"name": "Strider", "mesh": 0, "skin": 0})
    document = {
        "asset": {"version": "2.0", "generator": "Strata FeatureTest GenerateAssets.py"},
        "scene": 0,
        "scenes": [{"name": "Strider", "nodes": [len(nodes) - 1, 0]}],
        "nodes": nodes,
        "meshes": [{"name": "Strider", "primitives": [{"attributes": attributes, "indices": index_accessor, "material": 0}]}],
        "materials": [{
            "name": "StriderMaterial",
            "pbrMetallicRoughness": {"baseColorFactor": [0.2, 0.42, 0.55, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.7},
        }],
        "skins": [{"name": "StriderSkin", "joints": list(range(len(STRIDER_JOINTS))), "skeleton": 0, "inverseBindMatrices": inverse_bind_accessor}],
        "animations": [{"name": "Walk", "samplers": samplers, "channels": channels}],
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": len(buffer), "uri": "data:application/octet-stream;base64," + base64.b64encode(bytes(buffer)).decode("ascii")}],
    }
    return (json.dumps(document, indent="\t") + "\n").encode("utf-8")


def make_strider_clips():
    return make_clip_file([
        {"Key": "StrideLeft", "Name": "StrideLeft", "Origin": "Draft", "DraftOf": "Walk", "Draft": {"Turn": 90.0, "Stride": 0.65, "HipTurn": 20.0}},
        {"Key": "StrideRight", "Name": "StrideRight", "Origin": "Mirror", "MirrorOf": "StrideLeft"},
    ])


def make_warm_cube():
    """A 17^3 lookup over display-encoded colors: each channel bent by c (1 - c), red up, green barely, blue down (the ends
    stay where they are, so black and white do not move)."""
    size = 17
    lines = ['TITLE "Feature Warm"', "# A warm grade for the feature test (GenerateAssets.py)", f"LUT_3D_SIZE {size}",
             "DOMAIN_MIN 0.0 0.0 0.0", "DOMAIN_MAX 1.0 1.0 1.0"]
    for blue in range(size):
        for green in range(size):
            for red in range(size):
                r, g, b = red / (size - 1), green / (size - 1), blue / (size - 1)
                lines.append(f"{r + 0.12 * r * (1 - r):.6f} {g + 0.03 * g * (1 - g):.6f} {b - 0.1 * b * (1 - b):.6f}")
    return ("\n".join(lines) + "\n").encode("ascii")


def main():
    write_bytes("Textures/Checker.png", make_checker_png())
    write_bytes("Textures/Bumps_normal.png", make_bumps_normal_png())
    write_bytes("Textures/Roughness.png", make_roughness_png())
    write_bytes("Textures/Packed_mask.png", make_packed_mask_png())
    write_bytes("Textures/Splat.png", make_splat_png())
    write_bytes("Textures/Sky.hdr", make_sky_hdr())
    write_bytes("Lighting/Feature/Probe.hdr", make_probe_hdr())
    write_bytes("Lighting/Feature/RoomLight.hdr", make_room_light_hdr())
    write_bytes("Audio/Blip.wav", make_blip_wav())
    write_bytes("Fonts/FeatureBlocks.ttf", make_font())
    write_bytes("Models/Platform.gltf", make_platform_gltf())
    write_bytes("Models/Arm.gltf", make_arm_gltf())
    write_bytes("Models/Arm.gltf.stkeys", make_arm_clips())
    write_bytes("Models/Walker.gltf", make_walker_gltf())
    write_bytes("Models/Walker.gltf.stkeys", make_walker_clips())
    write_bytes("Models/Strider.gltf", make_strider_gltf())
    write_bytes("Models/Strider.gltf.stkeys", make_strider_clips())
    write_bytes("Lighting/Feature/Warm.cube", make_warm_cube())


if __name__ == "__main__":
    main()
