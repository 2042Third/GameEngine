#!/usr/bin/env python3
"""Generates the particle effects' flipbook textures: a flame tongue and a smoke puff over their lives, and the smoke's
normals.

The textures are committed (the Showcase sample's Assets/Generated/VFX) and a CTest (StrataTools.VFXTextures) keeps them
equal to what this script writes:

    python3 -I Tools/GenerateVFXTextures.py textures --output Samples/Showcase/Assets/Generated/VFX
    python3 -I Tools/GenerateVFXTextures.py selftest --committed Samples/Showcase/Assets/Generated/VFX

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

Every frame keeps a margin of MARGIN texels empty, so filtering never carries one frame into another. Standard library
only, seeded by SEED: value noise from a shuffled table, built only from + - * /, floor and sqrt, so runs on every
platform write the same bytes. selftest writes the textures to memory, compares them with the committed ones by their
pixels and checks every frame (light or density inside, its margin empty, its life's course: a flame's light grows then
wanes, the smoke's area grows, its normals are unit length and face the viewer). Exit codes: 0 done, 1 a check failed,
2 usage.
"""

import argparse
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
    foot = 0.03 + 0.5 * t * t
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
            detail = stretched(fbm(x * 2.6 + 1.0, y * 2.4 - rise * 1.6, t * 2.0 + 5.0, 5), 2.6)
            body = clamp01(inside * 1.7 + 0.25 - tearing * (1.0 - detail) * (0.55 + 1.1 * u))
            if body <= 0.0:
                values.append(0.0)
                continue
            body = smooth(body)
            # Streaks of brighter gas rise through it; the core burns brightest low in the tongue, the tips glow less.
            streaks = stretched(fbm(x * 4.5 + 3.0, y * 1.8 - rise * 2.2, t * 1.7 + 9.0, 3), 2.2)
            core = clamp01((1.0 - u) * 1.4) * clamp01(inside * 1.5)
            light = body * (0.22 + 0.55 * core * core + 0.23 * streaks)
            # The foot glows in rather than starting at a hard line.
            light *= smoothstep(0.0, 0.10, u)
            values.append(clamp01(light) * fade)
    return values


def smoke_frame(index):
    """A smoke puff's density (CELL * CELL values) and the height its normals are taken from, at frame `index`."""
    t = index / (FRAMES_ACROSS * FRAMES_ACROSS - 1.0)
    radius = 0.58 + 0.36 * smoothstep(0.0, 1.0, t)
    erosion = 0.45 + 0.5 * t
    contrast = 1.7 - 0.7 * t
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
            d = clamp01((sphere * 1.3 - erosion * (1.0 - billow)) * contrast) * (0.55 + 0.45 * wisps) * thinning
            d *= margin_fade(column, row)
            density.append(d)
            height.append(math.sqrt(sphere) * 0.8 + billow * 0.35 + wisps * 0.1)
    return density, height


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
    return {"Flame_mask.png": (1, bytes(flame)), "Smoke_mask.png": (1, bytes(smoke)), "Smoke_nor_gl.png": (3, bytes(normals))}


def frame_values(pixels, channels, frame, channel=0):
    origin_x = (frame % FRAMES_ACROSS) * CELL
    origin_y = (frame // FRAMES_ACROSS) * CELL
    return [pixels[((origin_y + row) * SIZE + origin_x + column) * channels + channel] for row in range(CELL) for column in range(CELL)]


def check_textures(textures):
    """The problems of the generated textures (an empty list when every check passes)."""
    problems = []
    count = FRAMES_ACROSS * FRAMES_ACROSS
    for name, (channels, pixels) in textures.items():
        for frame in range(count):
            values = frame_values(pixels, channels, frame)
            for row in range(CELL):
                for column in range(CELL):
                    if min(column, row, CELL - 1 - column, CELL - 1 - row) < MARGIN and name.endswith("_mask.png") and values[row * CELL + column] != 0:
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
    return problems


def encode(textures):
    return {name: png_bytes(SIZE, SIZE, channels, pixels) for name, (channels, pixels) in textures.items()}


def command_textures(arguments):
    textures = generate()
    problems = check_textures(textures)
    if problems:
        print("FAIL: %s; nothing written" % "; ".join(problems))
        return 1
    os.makedirs(arguments.output, exist_ok=True)
    for name, data in encode(textures).items():
        with open(os.path.join(arguments.output, name), "wb") as file:
            file.write(data)
        print("%s: %d bytes" % (name, len(data)))
    return 0


def command_selftest(arguments):
    textures = generate()
    problems = check_textures(textures)
    for name, (channels, pixels) in textures.items():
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
        if (width, height, stored_channels) != (SIZE, SIZE, channels) or stored_pixels != pixels:
            problems.append("the committed %s's pixels differ from what the generator writes (run textures again and commit them)" % name)
    print("FAIL: %s" % "; ".join(problems) if problems else "PASS")
    return 1 if problems else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    textures = commands.add_parser("textures", help="Write the flipbooks")
    textures.add_argument("--output", required=True, help="The directory to write them into")
    selftest = commands.add_parser("selftest", help="Generate and compare with the committed textures")
    selftest.add_argument("--committed", required=True, help="The committed textures' directory")
    arguments = parser.parse_args()
    if arguments.command == "textures":
        return command_textures(arguments)
    return command_selftest(arguments)


if __name__ == "__main__":
    sys.exit(main())
