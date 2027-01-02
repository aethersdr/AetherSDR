"""Run the preserved driver against the desktop and bundled WDSP archives."""
import base64
import gzip
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

from archive import ROOT, SOURCE, git


def windows(work):
    for stem, count, residual in [("LOWESS-MANAGED", 114995, "-28.561212442"),
                                  ("PHASE-TRACKER-REPLAY", 134899, "-29.636309316")]:
        data = json.loads(gzip.decompress(git(
            "show", f"{SOURCE}:tools/pd-waveform/{stem}-EVIDENCE.json.gz")))
        pair, = [item for key, item in data.items()
                 if key.endswith("/lab-aligned.f32le") and "base64" in item]
        raw = base64.b64decode(pair["base64"], validate=True)
        if len(raw) != count * 16 or hashlib.sha256(raw).hexdigest() != pair["sha256"]:
            raise ValueError(stem)
        path = work / stem
        path.write_bytes(raw)
        yield path, residual


def replay(build, driver, work):
    binary = work / "desktop-replay"
    subprocess.run(["gcc", "-I", ROOT / "tools/aetherpd-offline/dsp", driver,
                    build / "tools/aetherpd-offline/dsp/libaether_pd_dsp.a",
                    build / "third_party/wdsp/libaether_wdsp.a", "-lfftw3",
                    "-lm", "-pthread", "-o", binary], check=True)
    for path, residual in windows(work):
        line = subprocess.check_output([binary, path], text=True, timeout=25).strip()
        print(line)
        if (not line.endswith("solution 1 correcting 1 flags 0")
                or f" EQ {residual} dB " not in line or int(line.split(" fits ")[1].split()[0]) < 1):
            raise ValueError(line)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        replay(Path(sys.argv[1]), Path(sys.argv[2]), Path(directory))
