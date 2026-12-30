#!/usr/bin/env python3
"""Writes SYtem's system sounds (README: Dźwięki systemowe) as small WAV files: 22050 Hz,
mono, 16-bit PCM, made here from sine tones with soft edges, so they belong to SYtem.

    python3 tools/make_sounds.py OUTPUT_FOLDER
"""
import math
import random
import struct
import sys
from pathlib import Path

RATE = 22050


def tone(notes, length, level=0.32, decay=6.0):
    """notes: (start in seconds, frequency in Hz, weight); each rings and fades"""
    samples = [0.0] * int(RATE * length)
    for start, frequency, weight in notes:
        first = int(start * RATE)
        for i in range(first, len(samples)):
            t = (i - first) / RATE
            attack = min(1.0, t / 0.006)
            samples[i] += weight * attack * math.exp(-decay * t) * (
                math.sin(2 * math.pi * frequency * t) + 0.25 * math.sin(4 * math.pi * frequency * t))
    return finish(samples, level)


def finish(samples, level):
    peak = max(abs(value) for value in samples) or 1.0
    fade = int(RATE * 0.02)
    for i in range(fade):  # no click at the end
        samples[-1 - i] *= i / fade
    return [int(value / peak * level * 32767) for value in samples]


def shutter():
    noise = random.Random(7)
    samples = []
    for i in range(int(RATE * 0.16)):
        t = i / RATE
        click = math.exp(-60 * t) + 0.7 * math.exp(-60 * max(0.0, t - 0.07)) * (t >= 0.07)
        samples.append(click * (noise.random() * 2 - 1))
    return finish(samples, 0.30)


SOUNDS = {
    "START.WAV": lambda: tone([(0.00, 523.25, 1.0), (0.12, 659.25, 0.9), (0.24, 783.99, 0.9),
                               (0.36, 1046.5, 0.8)], 1.4, decay=3.0),
    "LOCK.WAV": lambda: tone([(0.00, 880.0, 1.0), (0.09, 659.25, 1.0)], 0.5, decay=9.0),
    "UNLOCK.WAV": lambda: tone([(0.00, 659.25, 1.0), (0.09, 880.0, 1.0)], 0.5, decay=9.0),
    "NOTIFY.WAV": lambda: tone([(0.00, 987.77, 1.0), (0.11, 1318.5, 0.8)], 0.7, decay=6.0),
    "ERROR.WAV": lambda: tone([(0.00, 311.13, 1.0), (0.16, 233.08, 1.0)], 0.6, decay=7.0),
    "SHUTTER.WAV": shutter,
}


def wav(samples):
    data = struct.pack(f"<{len(samples)}h", *samples)
    return (b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVE" +
            b"fmt " + struct.pack("<IHHIIHH", 16, 1, 1, RATE, RATE * 2, 2, 16) +
            b"data" + struct.pack("<I", len(data)) + data)


def main(folder):
    Path(folder).mkdir(parents=True, exist_ok=True)
    for name, make in SOUNDS.items():
        (Path(folder) / name).write_bytes(wav(make()))


if __name__ == "__main__":
    main(sys.argv[1])
