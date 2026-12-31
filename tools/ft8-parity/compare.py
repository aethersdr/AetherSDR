#!/usr/bin/env python3
"""Compares the FT8 decodes of several WSJT-X releases through AetherSDR's live receive path. See README.md.

  compare.py --driver build/ft8_live_decode --wav FOLDER 3.0.2=/path/to/jt9 3.0.0=/path/to/jt9 ...

The first release is the reference. Exit 1 when another one gives different messages.
"""
import argparse
import glob
import os
import subprocess
import sys
import time


def run(driver, start, jt9, wavs):
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen")
    return subprocess.Popen([driver, jt9, str(start), *wavs], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            text=True, env=env)


def decodes(process, name):
    out, err = process.communicate()
    if process.returncode:
        sys.exit(f"{name}: exit {process.returncode}\n{err[-800:]}")
    found = {}
    for line in out.splitlines():
        slot, snr, dt, hz, _, message = line.split("\t")
        found.setdefault((int(slot), message), (snr, dt, hz))
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--driver", required=True)
    parser.add_argument("--wav", required=True, help="a folder of yyMMdd_hhmmss.wav files, one FT8 slot each")
    parser.add_argument("jt9", nargs="+", metavar="RELEASE=PATH")
    args = parser.parse_args()
    wavs = sorted(glob.glob(os.path.join(args.wav, "*.wav")))
    releases = [r.split("=", 1) for r in args.jt9]
    if not wavs or len(releases) < 2:
        parser.error("needs at least one .wav file and two releases")

    # Two at a time, on the same slots: macOS has shared memory for two decoders.
    different = False
    reference_name, reference_path = releases[0]
    for name, path in releases[1:]:
        start = (int(time.time()) // 15 + 2) * 15
        pair = [run(args.driver, start, p, wavs) for p in (reference_path, path)]
        reference, other = decodes(pair[0], reference_name), decodes(pair[1], name)
        both = reference.keys() & other.keys()
        same = sum(reference[k] == other[k] for k in both)
        print(f"{reference_name}: {len(reference)} decodes; {name}: {len(other)}; in both {len(both)}, "
              f"{same} with the same SNR, DT and frequency")
        for label, only in ((reference_name, reference.keys() - other.keys()), (name, other.keys() - reference.keys())):
            for slot, message in sorted(only):
                print(f"  only {label}: slot {slot}  {message}")
                different = True
    return 1 if different else 0


if __name__ == "__main__":
    sys.exit(main())
