#!/usr/bin/env python3
"""Generates the First Person kit's music: a slow, quiet loop of soft chords with a few bell notes over them.

The file is committed, and a CTest (StrataTools.Music) keeps it equal to what this script writes:

    python3 -I Tools/GenerateMusic.py write --output Samples/FirstPerson/Assets/Sounds/Music/Room.wav
    python3 -I Tools/GenerateMusic.py check --committed Samples/FirstPerson/Assets/Sounds/Music/Room.wav

The loop has no seam: every sustained tone has a whole number of cycles in it, and what rings past its end goes on at its
beginning (the chords' envelopes, the bells and their echoes are laid on a circle). It breathes in from silence at the loop
point, so starting it there makes no click. It keeps clear of the frequencies footsteps and impacts live in, and its level
is set for a source at full volume beneath a game's sounds.

Standard library only. check allows the least significant bit to differ: the platforms' sines do. Exit codes: 0 done, 1 a
check failed, 2 usage.
"""

import argparse
import array
import io
import math
import os
import sys
import wave

RATE = 22050                # Hz: nothing in it reaches 6 kHz
CHORD_SECONDS = 8
PEAK = 0.4                  # Of full scale
CROSSFADE_SECONDS = 3.0     # One chord into the next
BREATH_SECONDS = 1.6        # The swell from silence at the loop point, and into it

# The chords, as MIDI notes: A minor with its ninth, F major seventh, C major seventh over G, E minor seventh. Their upper
# voices move by a step or stay, so the change is felt more than heard.
CHORDS = (
    (45, 52, 59, 60, 64),
    (41, 48, 57, 60, 64),
    (43, 48, 55, 59, 64),
    (40, 47, 55, 59, 62),
)
# A tone's harmonics, soft as a bowed glass; the higher notes take the quieter weights.
HARMONICS = (1.0, 0.34, 0.12, 0.05)
NOTE_LEVELS = (0.9, 0.62, 0.5, 0.42, 0.36)
DETUNE_CENTS = (-4.0, 4.0)  # Two voices a note, one to each side, whose beating keeps the chord alive
# The bells: seconds into the loop, MIDI note, level.
BELLS = ((2.5, 76, 0.5), (5.75, 71, 0.34), (11.0, 72, 0.46), (14.25, 69, 0.3), (18.5, 79, 0.36), (19.25, 76, 0.42),
         (23.0, 71, 0.3), (26.5, 74, 0.42), (29.0, 67, 0.3))
BELL_PARTIALS = ((1.0, 1.0, 1.5), (2.0, 0.3, 0.7), (3.01, 0.1, 0.3))   # Ratio, level, decay seconds
ECHOES = ((0.46, 0.42, 0), (0.71, 0.36, 1), (1.17, 0.2, 0), (1.64, 0.14, 1), (2.35, 0.07, 0))  # Seconds, level, side

FRAMES = RATE * CHORD_SECONDS * len(CHORDS)


def frequency(note):
    return 440.0 * 2.0 ** ((note - 69) / 12.0)


def smooth(t):
    t = min(max(t, 0.0), 1.0)
    return 0.5 - 0.5 * math.cos(math.pi * t)


def chord_envelope(index):
    """The chord's (first frame, gains): it fades in over the end of the one before it and out into the next."""
    fade = int(CROSSFADE_SECONDS * RATE)
    length = CHORD_SECONDS * RATE
    first = index * length - fade // 2
    gains = [1.0] * (length + fade)
    for frame in range(fade):
        gain = math.sin(0.5 * math.pi * smooth(frame / fade))  # Equal power: the two chords are unrelated tones
        gains[frame] = gain
        gains[-1 - frame] = gain
    return first, gains


def render():
    """The loop as two lists of floats, before it is leveled."""
    # One cycle of a tone with its harmonics, which every note reads at its own pace.
    cycle = [sum(weight * math.sin(2.0 * math.pi * harmonic * frame / FRAMES) for harmonic, weight in enumerate(HARMONICS, 1))
             for frame in range(FRAMES)]
    sides = ([0.0] * FRAMES, [0.0] * FRAMES)
    for index, chord in enumerate(CHORDS):
        first, gains = chord_envelope(index)
        for note, level in zip(chord, NOTE_LEVELS):
            amplitude = level / len(chord)
            for side, cents in enumerate(DETUNE_CENTS):
                # A whole number of cycles in the loop: at most 1/64 Hz from the note.
                cycles = round(frequency(note) * 2.0 ** (cents / 1200.0) * FRAMES / RATE)
                near, far = sides[side], sides[1 - side]
                for frame, gain in enumerate(gains, first):
                    value = cycle[cycles * frame % FRAMES] * gain * amplitude
                    frame %= FRAMES
                    near[frame] += value
                    far[frame] += 0.35 * value
    for frame in range(FRAMES):
        seconds = min(frame, FRAMES - frame) / RATE
        breath = smooth(seconds / BREATH_SECONDS)
        sides[0][frame] *= breath
        sides[1][frame] *= breath
    for start, note, level in BELLS:
        add_bell(sides, start, frequency(note), 0.32 * level)
    return sides


def add_bell(sides, start, tone, level):
    length = int(5.0 * RATE)
    attack = int(0.012 * RATE)
    bell = [0.0] * length
    for ratio, weight, decay in BELL_PARTIALS:
        step = 2.0 * math.pi * tone * ratio / RATE
        for frame in range(length):
            bell[frame] += weight * math.exp(-frame / (decay * RATE)) * math.sin(step * frame)
    for frame in range(length):
        # Struck softly, and gone by the end of its list.
        bell[frame] *= level * smooth(frame / attack) * smooth((length - frame) / (0.5 * RATE))
    for delay, gain, side in ((0.0, 1.0, None),) + ECHOES:
        first = int((start + delay) * RATE)
        for channel in (0, 1):
            heard = gain if side is None or channel == side else 0.4 * gain
            samples = sides[channel]
            for frame, value in enumerate(bell):
                samples[(first + frame) % FRAMES] += heard * value


def make_samples():
    """The loop's interleaved 16-bit samples."""
    left, right = render()
    scale = PEAK * 32767.0 / max(max(abs(value) for value in side) for side in (left, right))
    samples = array.array("h")
    for frame in range(FRAMES):
        samples.append(round(left[frame] * scale))
        samples.append(round(right[frame] * scale))
    return samples


def encode(samples):
    if sys.byteorder == "big":
        samples = array.array("h", samples)
        samples.byteswap()
    data = io.BytesIO()
    with wave.open(data, "wb") as file:
        file.setnchannels(2)
        file.setsampwidth(2)
        file.setframerate(RATE)
        file.writeframes(samples.tobytes())
    return data.getvalue()


def read(path):
    with wave.open(path, "rb") as file:
        form = (file.getnchannels(), file.getsampwidth(), file.getframerate(), file.getnframes())
        samples = array.array("h", file.readframes(file.getnframes()))
    if sys.byteorder == "big":
        samples.byteswap()
    return form, samples


def check_loop(samples):
    """What a listener would notice, as a list of problems."""
    problems = []
    peak = max(abs(value) for value in samples) / 32767.0
    if not 0.9 * PEAK <= peak <= 1.01 * PEAK:
        problems.append(f"its peak is {peak:.3f} of full scale, not {PEAK}")
    # The loop point: the jump from the last frame to the first is no larger than those around it, and nearly silent.
    for channel in (0, 1):
        if abs(samples[channel] - samples[channel - 2]) > 200 or abs(samples[channel]) > 0.05 * PEAK * 32767.0:
            problems.append(f"channel {channel} clicks at the loop point")
    # A level that holds: every second after the breath is within 14 dB of the loudest.
    seconds = [math.sqrt(sum(value * value for value in samples[2 * RATE * second:2 * RATE * (second + 1)]) / (2 * RATE))
               for second in range(FRAMES // RATE)]
    if min(seconds[2:-2]) < 0.2 * max(seconds):
        problems.append("a second in the middle of it is nearly silent")
    # Neither side is empty or a copy of the other.
    if all(abs(samples[index] - samples[index + 1]) < 50 for index in range(0, len(samples), 2)):
        problems.append("it is not stereo")
    return problems


def main():
    parser = argparse.ArgumentParser(description="Generates the First Person kit's music.")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("write").add_argument("--output", required=True)
    commands.add_parser("check").add_argument("--committed", required=True)
    arguments = parser.parse_args()

    samples = make_samples()
    problems = check_loop(samples)
    if arguments.command == "write":
        if not problems:
            os.makedirs(os.path.dirname(os.path.abspath(arguments.output)), exist_ok=True)
            with open(arguments.output, "wb") as file:
                file.write(encode(samples))
    else:
        form, committed = read(arguments.committed)
        if form != (2, 2, RATE, FRAMES):
            problems.append(f"{arguments.committed} holds {form}, not {(2, 2, RATE, FRAMES)} (channels, bytes, rate, frames)")
        elif any(abs(ours - theirs) > 1 for ours, theirs in zip(samples, committed)):
            problems.append(f"{arguments.committed} is not what this script writes: run write")
    for problem in problems:
        print(f"GenerateMusic: {problem}", file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
