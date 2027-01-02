"""Compare the final correction curves after the preserved full-window replay."""
from pathlib import Path
import math
import struct
import subprocess
import sys
import tempfile

from archive import ROOT
from replay import windows

# Probe a common drive grid after learning, independent of the fit worker's timing.
PROBE = """
 double grid[2 * block];
 for (int j = 0; j < block; ++j) {
    const double a = .7 * j / (block - 1);
    grid[2*j] = a * cos(j * .17);
    grid[2*j + 1] = a * sin(j * .17);
 }
 pd_core_correct(c, grid, block);
 FILE *probe = fopen("curve.bin", "wb");
 assert(probe && fwrite(grid, sizeof(grid), 1, probe) == 1);
 assert(fclose(probe) == 0);
"""


def compare(work, base, desktop, driver):
    marker = "pd_core_destroy(c);"
    text = driver.read_text()
    if text.count(marker) != 1:
        raise ValueError("unexpected driver")
    source = work / "probe.c"
    source.write_text(text.replace(marker, PROBE + marker))
    for name, libraries in (
        ("candidate", [base / "libaether_pd_test_core.a"]),
        ("desktop", [desktop / "tools/aetherpd-offline/dsp/libaether_pd_dsp.a",
                     desktop / "third_party/wdsp/libaether_wdsp.a", "-lfftw3"]),
    ):
        subprocess.run(["gcc", "-I", ROOT / "tools/aetherpd-offline/dsp", source, *libraries,
                        "-Wl,--gc-sections", "-lm", "-pthread", "-o", work / name], check=True)
    for capture, residual in windows(work):
        curves = []
        for name in ("candidate", "desktop"):
            line = subprocess.check_output([work / name, capture], cwd=work,
                                           text=True, timeout=25).strip()
            print(name, line)
            if (not line.endswith("solution 1 correcting 1 flags 0")
                    or f" EQ {residual} dB " not in line):
                raise ValueError(line)
            curve = struct.unpack("=1024d", (work / "curve.bin").read_bytes())
            if not all(map(math.isfinite, curve)):
                raise ValueError("nonfinite correction")
            curves.append(curve)
        clean = [(.7 * j / 511) * f(j * .17) for j in range(512) for f in (math.cos, math.sin)]
        scale = math.hypot(*clean)
        delta = math.dist(*curves) / scale
        effect = min(math.dist(clean, curve) / scale for curve in curves)
        print("relative RMS difference", delta, "minimum change from bypass", effect)
        if effect < .001 or delta > .02:
            raise ValueError("bypass or excessive correction difference")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        compare(Path(directory), *(Path(arg).resolve() for arg in sys.argv[1:]))
