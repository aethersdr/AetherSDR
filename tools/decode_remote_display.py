"""Decode one reassembled AEDP v1 message. No connection or credential needed."""
import argparse
import json
import math
import struct
from pathlib import Path


def require(condition):
    if not condition:
        raise ValueError("invalid AEDP message")


def decode(data):
    require(116 <= len(data) <= 262144)
    magic, version, kind, flags, size, original, n, height, binding, epoch, ordinal, source, revision, center, span = (
        struct.unpack_from("<4sBBH4I5QqQ", data)
    )
    require((magic, version) == (b"AEDP", 1) and kind in (1, 2))
    require(0 < n <= original <= 65535 and height <= 65535)
    require(len(data) == size + 80 and size == 4*n + (48 if kind == 1 else 32))
    require(0 < binding <= 0xffffffff and all((epoch, ordinal, source, revision)))
    require(flags < 128 and flags & 48 != 48 and not (flags & 80 == 80 and not height))
    require((0 <= center <= 10**12 and 0 < span <= 10**12) if flags & 1 else center == span == 0)
    result = dict(kind=kind, flags=flags, original=original, height=height, binding=binding,
                  epoch=str(epoch), ordinal=str(ordinal), source=str(source), revision=str(revision),
                  centerHz=center, bandwidthHz=span)
    if kind == 1:
        tag, v, k, reserved, alias, count, seq, stamp, scale, lo, hi = struct.unpack_from(
            "<4sBBHIIQqQff", data, 80)
        require((tag, v, k, reserved, alias, count) == (b"AESP", 1, 1, 0, binding, n))
        require(seq and not flags & 12 and bool(flags & 2) == (original > n))
        require(bool(flags & 64) == bool(scale) and math.isfinite(lo) and math.isfinite(hi))
        require(not scale or (-180 <= lo < hi <= 80 and 10 <= hi-lo <= 180))
        result.update(sequence=str(seq), generation=str(scale), minimum=lo, maximum=hi)
    else:
        lo, hi, tc, black, stamp = struct.unpack_from("<ddIIq", data, 80)
        require(n == original and not flags & 66 and flags & 12 != 12)
        require((flags & 8 or not black) and -1e6 <= lo < hi <= 1e6)
        result.update(lowMHz=lo, highMHz=hi, timecode=tc, black=black if flags & 8 else None)
    values = struct.unpack_from(f"<{n}f", data, len(data) - 4*n)
    require(stamp >= 0 and all(map(math.isfinite, values)))
    return dict(result, emittedNs=str(stamp), values=values)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("message", type=Path)
    with parser.parse_args().message.open("rb") as stream:
        print(json.dumps(decode(stream.read(262145)), allow_nan=False))
