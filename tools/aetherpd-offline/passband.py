"""Estimate coherent loop response from the archived aligned training pairs.

This includes sampler, feedback decimation and alignment. It cannot isolate the
radio filter or establish what the desktop LAN return would do.
"""
import cmath
import math
from pathlib import Path
import struct
import tempfile

from replay import windows

SIZE = 512
RATE = 24000
START = 12019
LENGTH = 24064


def estimate(pairs, hz):
    weights = [(0.5 - 0.5 * math.cos(math.tau * i / SIZE))
               * cmath.exp(-1j * math.tau * hz * i / RATE) for i in range(SIZE)]
    drive = feedback = 0.
    cross = 0j
    for start in range(0, LENGTH, SIZE):
        x = y = 0j
        for (tx, rx), weight in zip(pairs[start:start + SIZE], weights, strict=True):
            x += tx * weight
            y += rx * weight
        drive += abs(x) ** 2
        feedback += abs(y) ** 2
        cross += x.conjugate() * y
    if not (drive > 0 and feedback > 0):
        raise ValueError("missing signal")
    return drive, abs(cross) / drive, abs(cross) ** 2 / (drive * feedback)


def report(path):
    raw = path.read_bytes()[16 * START:16 * (START + LENGTH)]
    pairs = [(complex(i, q), complex(r, s)) for i, q, r, s in struct.iter_unpack("<ffff", raw)]
    if len(pairs) != LENGTH or not all(cmath.isfinite(x) and cmath.isfinite(y) for x, y in pairs):
        raise ValueError("invalid window")
    power, reference, coherence = estimate(pairs, 1000)
    if coherence < .95 or reference <= 0:
        raise ValueError("unreliable reference")
    print(path.name, "Hz drive_dBr coherence loop_dBr")
    for hz in sorted(set(range(-5000, 8500, 250)) | {-480, 710, 1900, 2900, 3090, 4280, 5470}):
        level, gain, confidence = estimate(pairs, hz)
        excitation = 10 * math.log10(level / power)
        trusted = confidence >= .95 and excitation >= -25
        value = f"{20 * math.log10(gain / reference):.2f}" if trusted else "unresolved"
        print(hz, f"{excitation:.2f}", f"{confidence:.4f}", value)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        for capture, _ in windows(Path(directory)):
            report(capture)
