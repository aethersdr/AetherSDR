"""Compare preserved RF captures with two revisions of TX Linearity. No radio I/O."""
import base64
import gzip
import hashlib
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
OLD = "6b5fba6ccd81c1d6df887d858e62f58c0120ece5"
SOURCE = "3309687fdec707501d1e0b34e9c305735aa32cdf"
PAIRS = [
    ("20261116-acquisition-installed/acquisition-rf/5w/{}-01.json",
     ("off", "on"), [(-28.1, -27.6), (-47.6, -47.9)]),
    ("20261116-diagnostics-rf-reboot/rf/5w/{}-02.json",
     ("off", "on"), [(-28.1, -27.5), (-44.5, -54.6)]),
    ("20261117-post-PTT-RF-comparison/post-PTT-native-{}-10W-01/measurement.json.gz",
     ("baseline", "corrected"), None),
]


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT)


def build(work, revision):
    sources = []
    for name in ["txlinearity/ImdAnalyzer", "txlinearity/TxSpectrumAnalyzer",
                 "txlinearity/SpectrumWindow", "dsp/FftwPlannerLock",
                 "txlinearity/TxLinearityTypes"]:
        for suffix in ([".h"] if name.endswith("Types") else [".h", ".cpp"]):
            path = "src/core/" + name + suffix
            target = work / path
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(git("show", revision + ":" + path))
            if suffix == ".cpp":
                sources.append(target)
    binary = work / revision
    subprocess.run(["g++", "-std=c++20", "-I", work / "src",
                    Path(__file__).with_name("spectrum.cpp"), *sources,
                    "-lfftw3", "-o", binary], check=True)
    return binary


def read_capture(name, corrected, watts):
    data = git("show", SOURCE + ":tools/pd-waveform/evidence/" + name)
    record = json.loads(gzip.decompress(data) if name.endswith(".gz") else data)
    if (record["correction_active"] is not corrected or record["sample_rate_hz"] != 48000
            or record["center_hz"] != 7150000 or record["nominal_power_setting_w"] != watts
            or record["full_scale_known"] or len(record["captures"]) != 4):
        raise ValueError(name)
    samples = bytearray()
    for capture in record["captures"]:
        raw = base64.b64decode(capture["iq_f32le"], validate=True)
        if (len(raw) != 16384 * 8 or capture["sample_count"] != 16384
                or hashlib.sha256(raw).hexdigest() != capture["sha256"]):
            raise ValueError(capture["id"])
        samples.extend(raw)
    if watts == 5 and samples != git("show", SOURCE + ":tools/pd-waveform/evidence/"
                                    + name.removesuffix(".json") + ".f32le"):
        raise ValueError("IQ differs from standalone capture")
    return samples


def analyze(binary, samples):
    lines = subprocess.check_output([binary], input=samples).decode().splitlines()
    tones = list(map(float, lines[0].split()))
    if (not all(map(math.isfinite, tones)) or abs(tones[0] - 710) > 1
            or abs(tones[1] - 1900) > 1):
        raise ValueError(tones)
    products = {}
    for line in lines[1:]:
        order, upper, value, limited = line.split()
        if limited != "0" or not math.isfinite(float(value)):
            raise ValueError(line)
        products[int(order), int(upper)] = float(value)
    return tones + [products[n, side] for n in (3, 5, 7) for side in (0, 1)]


def compare(work, revision):
    binaries = [build(work, rev) for rev in (OLD, revision)]
    print(OLD, revision)
    for pattern, states, expected in PAIRS:
        for index, state in enumerate(states):
            name = pattern.format(state)
            samples = read_capture(name, bool(index), 5 if expected else 10)
            old, new = [analyze(binary, samples) for binary in binaries]
            print(name, hashlib.sha256(samples).hexdigest(), *new)
            if max(abs(a - b) for a, b in zip(old, new, strict=True)) > 1e-6:
                raise ValueError((old, new))
            if expected and any(abs(a - b) > 0.051 for a, b in zip(new[5:7], expected[index])):
                raise ValueError(new)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        compare(Path(directory), git("rev-parse", "--verify", sys.argv[1]).decode().strip())
