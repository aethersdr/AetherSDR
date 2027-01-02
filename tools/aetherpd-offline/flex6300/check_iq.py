"""Read an existing receive-only DAX IQ export. No radio, socket or packet capture."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import struct


def inspect(rows):
    digest = hashlib.sha256()
    previous = None
    discontinuities = samples = packets = 0
    power = peak = 0.0
    rates = {0x02e3: 24000, 0x02e4: 48000, 0x02e5: 96000, 0x02e6: 192000}
    for line in rows:
        if len(line) > 8194:
            raise ValueError("oversized record")
        packet = bytes.fromhex(line)
        if len(packet) < 36 or len(packet) > 4096:
            raise ValueError("bad record length")
        header, stream, oui, cls, seconds, ps = struct.unpack_from(">IIIIIQ", packet)
        count = (header >> 16) & 15
        rate = rates.get(cls & 0xffff)
        if (header & 0xfff00000 not in (0x18600000, 0x1c600000)
                or (header & 0xffff) * 4 != len(packet) or not stream or oui != 0x1c2d
                or cls >> 16 != 0x534c or not rate or ps >= 10**12):
            raise ValueError("unexpected DAX IQ header")
        payload = packet[28:-4] if header & 0x04000000 else packet[28:]
        if not payload or len(payload) % 8:
            raise ValueError("incomplete pair")
        timestamp = seconds * 10**12 + ps
        if previous:
            sid, hz, seq, stamp, length = previous
            if (sid, hz) != (stream, rate):
                raise ValueError("stream or rate changed")
            error = (timestamp - stamp) * rate - length * 10**12
            if count != (seq + 1) % 16 or abs(error) > 5 * 10**11:
                discontinuities += 1
        previous = stream, rate, count, timestamp, len(payload) // 8
        for i, q in struct.iter_unpack("<ff", payload):
            magnitude = math.hypot(i, q)
            if not math.isfinite(magnitude):
                raise ValueError("nonfinite sample")
            peak = max(peak, magnitude)
            power += magnitude ** 2
            samples += 1
        digest.update(packet)
        packets += 1
    if packets < 2:
        raise ValueError("need two or more packets")
    return dict(sha256=digest.hexdigest(), packets=packets, samples=samples, rate_hz=rate,
                seconds=samples / rate, discontinuities=discontinuities, peak_raw=peak,
                rms_raw=math.sqrt(power / samples), adc_headroom=None, rf_qualified=False)


def fixture():
    for n in range(18):
        header = struct.pack(">IIIIIQ", 0x18600107 | (n % 16 << 16), 1, 0x1c2d,
                             0x534c02e4, 1, n * 128 * 10**12 // 48000)
        yield (header + struct.pack("<ff", .25, -.5) * 128).hex()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file", type=Path, nargs="?")
    args = parser.parse_args()
    if args.file:
        with args.file.open(encoding="ascii") as records:
            result = inspect(records)
        result["source"] = "supplied file"
    else:
        frames = list(fixture())
        result = inspect(frames)
        if (result["discontinuities"] or result["samples"] != 2304
                or inspect(frames[:2] + frames[3:])["discontinuities"] != 1
                or inspect(frames + frames)["discontinuities"] != 1):
            raise RuntimeError("fixture mismatch")
        result["source"] = "synthetic self-test"
    print(json.dumps(result, indent=2, allow_nan=False))
    if result["discontinuities"] or not result["peak_raw"]:
        raise SystemExit(1)
