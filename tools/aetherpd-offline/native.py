"""Linux host qualification only. Build pinned Git sources in disposable storage."""
from pathlib import Path
import os
import runpy
import subprocess
import tarfile
import tempfile

CANDIDATE = "aefb554797209f207d6c3f95edf1e9d6c83e4972"
HERE = Path(__file__).resolve().parent


def qualify(work):
    with subprocess.Popen(["git", "archive", CANDIDATE, "tools/pd-waveform",
                           "third_party/wdsp", "third_party/fftw3/include"],
                          cwd=HERE.parents[1], stdout=subprocess.PIPE) as archive:
        with tarfile.open(fileobj=archive.stdout, mode="r|") as tar:
            tar.extractall(work, filter="data")
        if archive.wait():
            raise RuntimeError("candidate unavailable")
    src = work / "tools/pd-waveform"
    cfg = runpy.run_path(str(src / "build.py"))
    wdsp = cfg["WDSP"]
    files = [(src / "vendor" if name in ("calcc", "iqc") else wdsp / "upstream")
             / (name + ".c") for name in cfg["WDSP_TUS"]]
    files.append(wdsp / "port/wdsp_port.c")
    files.extend(sorted(path for path in src.glob("pd_*.c")
                        if path.stem not in ("pd_waveform", "pd_sim", "pd_replay")))
    subprocess.run(["gcc", *cfg["CFLAGS"], *cfg["WDSP_INC"], "-c", *files],
                   cwd=work, check=True)

    def build(source):
        binary = work / source.stem
        subprocess.run(["gcc", *cfg["CFLAGS"], *cfg["WDSP_INC"], source,
                        *sorted(work.glob("*.o")), "-Wl,--gc-sections", "-pthread",
                        "-lm", "-o", binary], cwd=work, check=True)
        return binary

    def run(*args):
        subprocess.run(args, cwd=work, timeout=90, check=True,
                       env={"PATH": os.defpath, "HOME": str(work)})

    run(build(src / "pd_waveform.c"), "selftest")
    sim = build(src / "pd_sim.c")
    for bandwidth in ("0", "2900", "1800"):
        run(sim, "--frac-delay", "0.35", "--offset-hz", "0.05",
            "--filter-hz", bandwidth, "--seconds", "20")


if __name__ == "__main__":
    os.environ.pop("AETHER_PD_SOURCE_ROOT", None)
    with tempfile.TemporaryDirectory() as directory:
        qualify(Path(directory))
