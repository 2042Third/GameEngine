#!/usr/bin/env python3
"""Generates the particle effects' flipbook textures: a flame tongue and a smoke puff over their lives, and the smoke's
normals.

The textures are committed in two sets, and a CTest (StrataTools.VFXTextures) keeps each equal to what this script writes:
the Showcase sample's (Assets/Generated/VFX, every texture) and the editor's effect presets' (Presets/VFX/Flipbooks, the
flipbooks the Fire, Smoke and Dust presets draw, which the editor copies into projects with their .meta files):

    python3 -I Tools/GenerateVFXTextures.py textures --output Samples/Showcase/Assets/Generated/VFX
    python3 -I Tools/GenerateVFXTextures.py selftest --committed Samples/Showcase/Assets/Generated/VFX
    python3 -I Tools/GenerateVFXTextures.py textures --set presets --output Presets/VFX/Flipbooks
    python3 -I Tools/GenerateVFXTextures.py selftest --set presets --committed Presets/VFX/Flipbooks

A new texture's .meta is written by importing it in the editor (its handle); the presets' flipbooks keep the handles of
the Showcase's, so that a project holding both shares them.

Each texture is a flipbook of FRAMES_ACROSS x FRAMES_ACROSS frames of CELL x CELL texels, read left to right and top to
bottom, frame 0 at a particle's birth and the last at its death (the Flipbook module's OverLife mode with the same
Columns and Rows; the texture's import settings name the same grid, so its mips are made per frame):

Flame_mask.png    one channel (import it as Data): a flame tongue's light, 0-1, white in the core. Born a short, wide
                  tongue licking up from its base; it stretches, its edge is torn by noise rising through it, and late in
                  its life its foot lifts off and it breaks into wisps that thin out. Multiply by the emitter's color (a
                  blackbody's) and Emission.
Smoke_mask.png    one channel (Data): a smoke puff's density, 0-1. Born small and dense with a billowed edge; it swells,
                  softens and thins into wisps. Lit particles take the scene's light on it (Lighting Lit, an Albedo).
Smoke_nor_gl.png  the puff's normals (import it as a Normal Map; +X right, +Y up as OpenGL's convention): a sphere's
                  bulge under the billows' relief, so lit smoke shades as a volume with its own folds.

Embers_glow.png   one channel (import it as Color, Repeat): the fire pit's embers' glow, one tile: a dark crust
                  broken by glowing cracks, brighter where the bed is hottest. The Embers material's Emissive Map.

Every frame keeps a margin of MARGIN texels empty, so filtering never carries one frame into another. Standard library
only, seeded by SEED: value noise from a shuffled table, built only from + - * /, floor and sqrt, so runs on every
platform write the same bytes. selftest writes the textures to memory, compares them with the committed ones by their
pixels, checks their .meta files' import settings (IMPORT_SETTINGS) and checks every frame (light or density inside, its margin empty, its life's course: a flame's light grows then
wanes, the smoke's area grows, its normals are unit length and face the viewer). Exit codes: 0 done, 1 a check failed,
2 usage.
"""

import argparse
import json
import math
import os
import random
import struct
import sys
import zlib

SEED = 20261213
CELL = 128                  # Texels of a frame's side
FRAMES_ACROSS = 8           # Columns and rows: 64 frames
SIZE = CELL * FRAMES_ACROSS
MARGIN = 2                  # Empty texels around every frame
EMBERS_SIZE = 256           # Texels of the embers' glow's side (one tile)
# How the editor imports each texture (its .meta's ImportSettings, which selftest checks): the flipbooks name their grid
# (so their mips are made per frame) and clamp, the masks are one channel (Data), the smoke's normals a normal map, the
# embers' glow a color that repeats over the bed.
IMPORT_SETTINGS = {
    "Flame_mask.png": {"Usage": "Data", "Wrap": "Clamp", "FlipbookColumns": FRAMES_ACROSS, "FlipbookRows": FRAMES_ACROSS},
    "Smoke_mask.png": {"Usage": "Data", "Wrap": "Clamp", "FlipbookColumns": FRAMES_ACROSS, "FlipbookRows": FRAMES_ACROSS},
    "Smoke_nor_gl.png": {"Usage": "NormalMap", "Wrap": "Clamp", "FlipbookColumns": FRAMES_ACROSS, "FlipbookRows": FRAMES_ACROSS},
    "Embers_glow.png": {"Usage": "Color", "Wrap": "Repeat", "FlipbookColumns": 1, "FlipbookRows": 1},
}

# The textures each committed set holds (--set).
SETS = {
    "showcase": ("Flame_mask.png", "Smoke_mask.png", "Smoke_nor_gl.png", "Embers_glow.png"),
    "presets": ("Flame_mask.png", "Smoke_mask.png", "Smoke_nor_gl.png"),
}

# The noise: a shuffled table of 256 values; lattice points hash through the doubled permutation.
_rng = random.Random(SEED)
PERMUTATION = list(range(256))
_rng.shuffle(PERMUTATION)
PERMUTATION += PERMUTATION
LATTICE = [_rng.random() for _ in range(256)]


def smooth(t):
    return t * t * (3.0 - 2.0 * t)


def clamp01(v):
    return 0.0 if v < 0.0 else (1.0 if v > 1.0 else v)


def smoothstep(edge0, edge1, v):
    return smooth(clamp01((v - edge0) / (edge1 - edge0)))


def noise3(x, y, z):
    """Value noise in [0, 1] at (x, y, z): the lattice's values blended by smoothstep weights."""
    fx = math.floor(x)
    fy = math.floor(y)
    fz = math.floor(z)
    tx = smooth(x - fx)
    ty = smooth(y - fy)
    tz = smooth(z - fz)
    i = int(fx) & 255
    j = int(fy) & 255
    k = int(fz) & 255
    p = PERMUTATION
    a = p[i] + j
    b = p[i + 1] + j
    aa = p[a] + k
    ab = p[a + 1] + k
    ba = p[b] + k
    bb = p[b + 1] + k
    v = LATTICE
    x00 = v[p[aa]] + (v[p[ba]] - v[p[aa]]) * tx
    x10 = v[p[ab]] + (v[p[bb]] - v[p[ab]]) * tx
    x01 = v[p[aa + 1]] + (v[p[ba + 1]] - v[p[aa + 1]]) * tx
    x11 = v[p[ab + 1]] + (v[p[bb + 1]] - v[p[ab + 1]]) * tx
    y0 = x00 + (x10 - x00) * ty
    y1 = x01 + (x11 - x01) * ty
    return y0 + (y1 - y0) * tz


def fbm(x, y, z, octaves):
    """Fractal sum of `octaves` octaves (each twice the frequency and half the weight of the one before), in [0, 1]."""
    total = 0.0
    weight = 0.5
    norm = 0.0
    for octave in range(octaves):
        total += noise3(x, y, z + octave * 17.0) * weight
        norm += weight
        x = x * 2.03 + 3.1
        y = y * 2.03 + 1.7
        weight *= 0.5
    return total / norm


def tiled_noise(x, y, z, period):
    """Value noise in [0, 1] that repeats every `period` (a whole number of lattice cells) in x and y."""
    fx = math.floor(x)
    fy = math.floor(y)
    fz = math.floor(z)
    tx = smooth(x - fx)
    ty = smooth(y - fy)
    tz = smooth(z - fz)
    i0 = int(fx) % period
    j0 = int(fy) % period
    i1 = (i0 + 1) % period
    j1 = (j0 + 1) % period
    k = int(fz) & 255
    p = PERMUTATION
    v = LATTICE

    def at(i, j, kk):
        return v[p[p[p[i] + j] + kk]]

    x00 = at(i0, j0, k) + (at(i1, j0, k) - at(i0, j0, k)) * tx
    x10 = at(i0, j1, k) + (at(i1, j1, k) - at(i0, j1, k)) * tx
    x01 = at(i0, j0, k + 1) + (at(i1, j0, k + 1) - at(i0, j0, k + 1)) * tx
    x11 = at(i0, j1, k + 1) + (at(i1, j1, k + 1) - at(i0, j1, k + 1)) * tx
    y0 = x00 + (x10 - x00) * ty
    y1 = x01 + (x11 - x01) * ty
    return y0 + (y1 - y0) * tz


def tiled_fbm(x, y, period, octaves, z=0.0):
    """Fractal sum of tiled noise (each octave twice the frequency and period, half the weight), in [0, 1]."""
    total = 0.0
    weight = 0.5
    norm = 0.0
    for octave in range(octaves):
        total += tiled_noise(x, y, z + octave * 17.0, period) * weight
        norm += weight
        x *= 2.0
        y *= 2.0
        period *= 2
        weight *= 0.5
    return total / norm


def stretched(n, gain):
    """Fractal noise (which clusters about 0.5) spread over [0, 1] by `gain`."""
    return clamp01((n - 0.5) * gain + 0.5)


def margin_fade(column, row):
    """1 inside the cell, falling to 0 over the last texels before its margin (0 in the margin)."""
    edge = min(column, row, CELL - 1 - column, CELL - 1 - row) - MARGIN + 1
    return clamp01(edge / 4.0)


def flame_frame(index):
    """A flame tongue's light (CELL * CELL values, rows top to bottom) at frame `index` of its life."""
    t = index / (FRAMES_ACROSS * FRAMES_ACROSS - 1.0)
    # The foot lifts off late in life; the tongue stretches as it rises and its edge tears more.
    foot = 0.03 + 0.3 * t * t
    top = 0.70 + 0.27 * smoothstep(0.0, 0.45, t)
    width = 0.72 - 0.22 * t
    tearing = 0.55 + 0.7 * smoothstep(0.2, 1.0, t)
    rise = t * 3.0
    values = []
    for row in range(CELL):
        y = 1.0 - (row + 0.5) / CELL
        for column in range(CELL):
            x = (column + 0.5) / CELL * 2.0 - 1.0
            fade = margin_fade(column, row)
            span = top - foot
            u = (y - foot) / span
            if fade <= 0.0 or u <= 0.0 or u >= 1.0:
                values.append(0.0)
                continue
            # Noise rising through the tongue (its coordinates scroll down as its life goes on) sways it, more the higher it
            # reaches, and tears its edge.
            sway = (stretched(fbm(x * 1.1 + 7.0, y * 1.5 - rise, t * 1.3, 3), 2.0) - 0.5) * (0.15 + 0.75 * u * u)
            xs = x + sway
            # A teardrop: round at its foot, tapering to a tip.
            # (1 - u) to the power 0.75 through square roots, which every platform rounds the same (pow may not).
            root = math.sqrt(1.0 - u)
            half = width * math.sqrt(smoothstep(0.0, 0.22, u)) * root * math.sqrt(root)
            if half <= 1e-4:
                values.append(0.0)
                continue
            inside = 1.0 - abs(xs) / half
            if inside <= -0.3:
                values.append(0.0)
                continue
            # Turbulence at two scales tears the whole body, not only its edge: licks that break away near the tip.
            detail = stretched(fbm(xs * 3.4 + 1.0, y * 2.8 - rise * 1.6, t * 2.0 + 5.0, 6), 3.2)
            body = clamp01(inside * 1.7 + 0.25 - tearing * (1.0 - detail) * (0.55 + 1.1 * u))
            if body <= 0.0:
                values.append(0.0)
                continue
            body = smooth(body)
            # Filaments: thin bright sheets of burning gas rising through the tongue (fine across, long upward), with
            # darker gaps between them; the core burns brightest low in the tongue, the tips glow less.
            filaments = stretched(fbm(xs * 7.5 + 3.0, y * 1.6 - rise * 2.2, t * 1.7 + 9.0, 4), 3.0)
            core = clamp01((1.0 - u) * 1.4) * clamp01(inside * 1.5)
            light = body * (0.12 + 0.55 * core * core + 0.33 * filaments) * (0.55 + 0.45 * filaments)
            # The foot glows in rather than starting at a hard line.
            light *= smoothstep(0.0, 0.10, u)
            values.append(clamp01(light) * fade)
    return values


def smoke_frame(index):
    """A smoke puff's density (CELL * CELL values) and the height its normals are taken from, at frame `index`."""
    t = index / (FRAMES_ACROSS * FRAMES_ACROSS - 1.0)
    radius = 0.62 + 0.32 * smoothstep(0.0, 1.0, t)
    erosion = 0.3 + 0.6 * t
    contrast = 1.25 - 0.35 * t
    thinning = 1.0 - 0.4 * t
    scale = 2.2 - 0.6 * t  # The billows grow with the puff
    drift = t * 0.8
    density = []
    height = []
    for row in range(CELL):
        y = 1.0 - (row + 0.5) / CELL
        cy = y * 2.0 - 1.0
        for column in range(CELL):
            x = (column + 0.5) / CELL * 2.0 - 1.0
            r2 = (x * x + cy * cy) / (radius * radius)
            if r2 >= 1.0:
                density.append(0.0)
                height.append(0.0)
                continue
            sphere = 1.0 - r2
            # Billows: noise sharpened toward round lumps, slowly churning over life; thin wisps inside.
            billow = stretched(fbm(x * scale + 11.0, cy * scale - drift, t * 1.1 + 3.0, 5), 2.4)
            billow = 1.0 - (1.0 - billow) * (1.0 - billow)
            wisps = stretched(fbm(x * scale * 2.3 + 5.0, cy * scale * 2.3 - drift * 1.7, t * 1.6 + 8.0, 3), 2.0)
            # A soft ball, densest in its middle and thinning toward its edge ((1 - r^2) to the power 1.5), so overlapping
            # puffs build a plume without outlines; the billows erode its edge far more than its middle (no holes in a
            # young puff), and the wisps streak it more as it ages.
            soft = sphere * math.sqrt(sphere) * 1.5
            streaking = 0.15 + 0.3 * t
            d = (clamp01((soft - erosion * (1.0 - billow) * (0.25 + 0.75 * r2)) * contrast)
                 * (1.0 - streaking + streaking * wisps) * thinning)
            d *= margin_fade(column, row)
            density.append(d)
            height.append(math.sqrt(sphere) * 0.8 + billow * 0.35 + wisps * 0.1)
    return density, height


def embers_glow():
    """The embers' glow (EMBERS_SIZE squared values, tileable): a dark crust broken by glowing cracks, which burn
    brighter where the bed is hottest, and a few patches glowing through the crust."""
    values = []
    for row in range(EMBERS_SIZE):
        v = (row + 0.5) / EMBERS_SIZE
        for column in range(EMBERS_SIZE):
            u = (column + 0.5) / EMBERS_SIZE
            heat = stretched(tiled_fbm(u * 3.0, v * 3.0, 3, 3, 40.0), 2.2)
            cracks = tiled_fbm(u * 7.0, v * 7.0, 7, 4, 60.0)
            ridge = 1.0 - smoothstep(0.0, 0.045, abs(cracks - 0.5))
            glow = ridge * (0.25 + 0.75 * heat) + 0.5 * smoothstep(0.6, 0.95, heat) * (0.3 + 0.7 * stretched(cracks, 2.5))
            values.append(clamp01(glow))
    return values


def smoke_normals(height):
    """Normals (x, y, z per texel; +X right, +Y up) of a frame's height field over the cell's [-1, 1] square."""
    normals = []
    spacing = 2.0 / CELL
    for row in range(CELL):
        for column in range(CELL):
            left = height[row * CELL + max(column - 1, 0)]
            right = height[row * CELL + min(column + 1, CELL - 1)]
            above = height[max(row - 1, 0) * CELL + column]
            below = height[min(row + 1, CELL - 1) * CELL + column]
            slope_x = (right - left) / (2.0 * spacing)
            slope_y = (above - below) / (2.0 * spacing)
            length = math.sqrt(slope_x * slope_x + slope_y * slope_y + 1.0)
            normals.append((-slope_x / length, -slope_y / length, 1.0 / length))
    return normals


def code(v):
    return int(math.floor(clamp01(v) * 255.0 + 0.5))


def place(image, channels, frame, values):
    """Writes a frame's values (tuples of `channels` or plain floats) into its cell of the image."""
    origin_x = (frame % FRAMES_ACROSS) * CELL
    origin_y = (frame // FRAMES_ACROSS) * CELL
    for row in range(CELL):
        base = ((origin_y + row) * SIZE + origin_x) * channels
        for column in range(CELL):
            value = values[row * CELL + column]
            if channels == 1:
                image[base + column] = code(value)
            else:
                for c in range(channels):
                    image[base + column * channels + c] = code(value[c])


def png_bytes(width, height, channels, pixels):
    """An 8-bit grayscale (1 channel) or RGB (3) PNG, every row with filter 1 (Sub) and zlib level 9."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    stride = width * channels
    raw = bytearray()
    for y in range(height):
        row = pixels[y * stride:(y + 1) * stride]
        raw.append(1)
        raw += bytes((row[i] - (row[i - channels] if i >= channels else 0)) & 0xFF for i in range(stride))
    color_type = 0 if channels == 1 else 2
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))


def png_pixels(data):
    """(width, height, channels, pixels) of an 8-bit grayscale or RGB PNG without interlacing (any filter)."""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    offset = 8
    compressed = bytearray()
    width = height = channels = 0
    while offset < len(data):
        length, kind = struct.unpack(">I4s", data[offset:offset + 8])
        body = data[offset + 8:offset + 8 + length]
        if kind == b"IHDR":
            width, height, depth, color_type, _, _, interlace = struct.unpack(">IIBBBBB", body[:13])
            if depth != 8 or interlace != 0 or color_type not in (0, 2):
                raise ValueError("not an 8-bit grayscale or RGB PNG without interlacing")
            channels = 1 if color_type == 0 else 3
        elif kind == b"IDAT":
            compressed += body
        offset += 12 + length
    raw = zlib.decompress(bytes(compressed))
    stride = width * channels
    out = bytearray()
    prior = bytearray(stride)
    for y in range(height):
        kind = raw[y * (stride + 1)]
        row = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            left = row[i - channels] if i >= channels else 0
            up = prior[i]
            corner = prior[i - channels] if i >= channels else 0
            if kind == 1:
                row[i] = (row[i] + left) & 0xFF
            elif kind == 2:
                row[i] = (row[i] + up) & 0xFF
            elif kind == 3:
                row[i] = (row[i] + ((left + up) >> 1)) & 0xFF
            elif kind == 4:
                p = left + up - corner
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - corner)
                row[i] = (row[i] + (left if pa <= pb and pa <= pc else (up if pb <= pc else corner))) & 0xFF
            elif kind != 0:
                raise ValueError("row %d has the unknown filter %d" % (y, kind))
        out += row
        prior = row
    return width, height, channels, bytes(out)


def generate():
    """{file name: (channels, pixels)} of the three textures."""
    flame = bytearray(SIZE * SIZE)
    smoke = bytearray(SIZE * SIZE)
    normals = bytearray(SIZE * SIZE * 3)
    for frame in range(FRAMES_ACROSS * FRAMES_ACROSS):
        place(flame, 1, frame, flame_frame(frame))
        density, height = smoke_frame(frame)
        place(smoke, 1, frame, density)
        place(normals, 3, frame, [(n[0] * 0.5 + 0.5, n[1] * 0.5 + 0.5, n[2] * 0.5 + 0.5) for n in smoke_normals(height)])
    embers = bytes(code(value) for value in embers_glow())
    return {"Flame_mask.png": (1, bytes(flame)), "Smoke_mask.png": (1, bytes(smoke)), "Smoke_nor_gl.png": (3, bytes(normals)),
            "Embers_glow.png": (1, embers)}


def frame_values(pixels, channels, frame, channel=0):
    origin_x = (frame % FRAMES_ACROSS) * CELL
    origin_y = (frame // FRAMES_ACROSS) * CELL
    return [pixels[((origin_y + row) * SIZE + origin_x + column) * channels + channel] for row in range(CELL) for column in range(CELL)]


def check_textures(textures):
    """The problems of the generated textures (an empty list when every check passes)."""
    problems = []
    count = FRAMES_ACROSS * FRAMES_ACROSS
    for name in ("Flame_mask.png", "Smoke_mask.png"):
        channels, pixels = textures[name]
        for frame in range(count):
            values = frame_values(pixels, channels, frame)
            for row in range(CELL):
                for column in range(CELL):
                    if min(column, row, CELL - 1 - column, CELL - 1 - row) < MARGIN and values[row * CELL + column] != 0:
                        problems.append("%s frame %d has light in its margin at (%d, %d)" % (name, frame, column, row))
                        break
                else:
                    continue
                break
    flame = textures["Flame_mask.png"][1]
    totals = [sum(frame_values(flame, 1, frame)) for frame in range(count)]
    peak = max(range(count), key=lambda frame: totals[frame])
    if min(totals[:count - 4]) <= 0:
        problems.append("a flame frame before the last four is empty")
    if not 2 <= peak <= count // 2:
        problems.append("the flame's light peaks at frame %d (it should grow early, then wane)" % peak)
    if not totals[-1] < totals[peak] * 0.6:
        problems.append("the flame's last frame keeps %.0f%% of its peak's light" % (100.0 * totals[-1] / max(totals[peak], 1)))
    if max(frame_values(flame, 1, peak)) < 230:
        problems.append("the flame's core never reaches white")
    smoke = textures["Smoke_mask.png"][1]
    areas = [sum(1 for v in frame_values(smoke, 1, frame) if v > 8) for frame in range(count)]
    if min(areas) <= 0:
        problems.append("a smoke frame is empty")
    if not areas[count // 2] > areas[0] * 1.3:
        problems.append("the smoke puff does not swell (area %d at birth, %d at mid life)" % (areas[0], areas[count // 2]))
    normals = textures["Smoke_nor_gl.png"][1]
    for frame in (0, count // 2, count - 1):
        xs = frame_values(normals, 3, frame, 0)
        ys = frame_values(normals, 3, frame, 1)
        zs = frame_values(normals, 3, frame, 2)
        worst = 0.0
        for x, y, z in zip(xs, ys, zs):
            nx, ny, nz = x / 127.5 - 1.0, y / 127.5 - 1.0, z / 127.5 - 1.0
            worst = max(worst, abs(math.sqrt(nx * nx + ny * ny + nz * nz) - 1.0))
            if nz < 0.0:
                problems.append("a smoke normal of frame %d faces away" % frame)
                break
        if worst > 0.02:
            problems.append("smoke normals of frame %d are %.3f off unit length" % (frame, worst))
        # The puff's right side leans right and its top leans up (+X right, +Y up).
        middle = CELL // 2
        right = xs[middle * CELL + middle + CELL // 4]
        left = xs[middle * CELL + middle - CELL // 4]
        top = ys[(middle - CELL // 4) * CELL + middle]
        bottom = ys[(middle + CELL // 4) * CELL + middle]
        if not (right > left and top > bottom):
            problems.append("smoke normals of frame %d do not bulge toward +X right and +Y up" % frame)
    problems += check_embers(textures["Embers_glow.png"][1])
    return problems


def check_embers(glow):
    """The embers' glow: mostly dark crust with glowing cracks, and seamless where its tiles meet."""
    problems = []
    lit = sum(1 for v in glow if v > 96) / float(len(glow))
    if not 0.05 <= lit <= 0.4:
        problems.append("%.0f%% of the embers' glow is lit (5-40%% expected: cracks in a dark crust)" % (100.0 * lit))
    n = EMBERS_SIZE
    # Across the tile's seams the glow changes no more than between neighbours inside it.
    inner = sum(abs(glow[r * n + n // 2] - glow[r * n + n // 2 - 1]) + abs(glow[(n // 2) * n + r] - glow[(n // 2 - 1) * n + r]) for r in range(n))
    seams = sum(abs(glow[r * n] - glow[r * n + n - 1]) + abs(glow[r] - glow[(n - 1) * n + r]) for r in range(n))
    if seams > inner * 2.0 + n:
        problems.append("the embers' glow does not tile (its seams change by %d codes, its middle by %d)" % (seams, inner))
    return problems


def texture_size(name):
    """The side of a texture of the set: the embers' glow is one tile, the others flipbooks."""
    return EMBERS_SIZE if name == "Embers_glow.png" else SIZE


def encode(textures):
    return {name: png_bytes(texture_size(name), texture_size(name), channels, pixels) for name, (channels, pixels) in textures.items()}


def command_textures(arguments):
    textures = generate()
    problems = check_textures(textures)
    if problems:
        print("FAIL: %s; nothing written" % "; ".join(problems))
        return 1
    os.makedirs(arguments.output, exist_ok=True)
    for name, data in encode({name: textures[name] for name in SETS[arguments.set]}).items():
        with open(os.path.join(arguments.output, name), "wb") as file:
            file.write(data)
        print("%s: %d bytes" % (name, len(data)))
    return 0


def command_selftest(arguments):
    textures = generate()
    problems = check_textures(textures)
    for name in SETS[arguments.set]:
        channels, pixels = textures[name]
        committed = os.path.join(arguments.committed, name)
        if not os.path.isfile(committed):
            problems.append("%s is not committed in %s" % (name, arguments.committed))
            continue
        with open(committed, "rb") as file:
            stored = file.read()
        try:
            width, height, stored_channels, stored_pixels = png_pixels(stored)
        except (ValueError, zlib.error, struct.error, IndexError) as error:
            problems.append("the committed %s cannot be read (%s)" % (name, error))
            continue
        size = texture_size(name)
        if (width, height, stored_channels) != (size, size, channels) or stored_pixels != pixels:
            problems.append("the committed %s's pixels differ from what the generator writes (run textures again and commit them)" % name)
        problems += check_meta(committed + ".meta", name)
    print("FAIL: %s" % "; ".join(problems) if problems else "PASS")
    return 1 if problems else 0


def check_meta(path, name):
    """The problems of a committed texture's .meta: its import settings must be IMPORT_SETTINGS' (what the effects and the
    Embers material were made for)."""
    try:
        with open(path, encoding="utf-8") as file:
            settings = json.load(file)["ImportSettings"]
    except (OSError, ValueError, KeyError, TypeError) as error:
        return ["%s cannot be read (%s)" % (path, error)]
    wrong = ["%s %s, not %s" % (key, settings.get(key), value) for key, value in IMPORT_SETTINGS[name].items() if settings.get(key) != value]
    return ["%s imports with %s" % (name, ", ".join(wrong))] if wrong else []


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    textures = commands.add_parser("textures", help="Write the flipbooks")
    textures.add_argument("--output", required=True, help="The directory to write them into")
    textures.add_argument("--set", choices=sorted(SETS), default="showcase", help="Which textures (default: showcase, all of them)")
    selftest = commands.add_parser("selftest", help="Generate and compare with the committed textures")
    selftest.add_argument("--committed", required=True, help="The committed textures' directory")
    selftest.add_argument("--set", choices=sorted(SETS), default="showcase", help="Which textures it holds (default: showcase)")
    arguments = parser.parse_args()
    if arguments.command == "textures":
        return command_textures(arguments)
    return command_selftest(arguments)


if __name__ == "__main__":
    sys.exit(main())
