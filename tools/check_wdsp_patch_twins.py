#!/usr/bin/env python3
"""Check that each AetherSDR object-scoped WDSP setter still matches its TXA twin.

AetherSDR patches 28-30 (third_party/wdsp/AETHERSDR-PATCHES.md) add setters
that take a WDSP object instead of a channel, so the standalone RFC #4836
blocks (port/aether_cfc.c, port/aether_leveler.c, port/aether_cessb.c) can be
driven without a TXA channel. Each is the body of an upstream `SetTXA*`
property minus the channel plumbing. When a WDSP refresh changes a property
(a new clamp, a new recalculation), its twin must change with it, or the
standalone block silently drifts from what the radio-side stage does.

For every pair in TWINS this script extracts both function bodies from the
same file under third_party/wdsp/upstream/ and compares them after removing
exactly the expected differences:

  * the `if (!unit_open (channel, N)) return;` line,
  * the `X a = txa[channel].Y.p;` lookup, and any other `txa[channel].Y.p`,
    which becomes the object `a`,
  * the `EnterCriticalSection (&ch[channel].csDSP);` /
    `LeaveCriticalSection (&ch[channel].csDSP);` pair,
  * comments and whitespace,
  * the statements a pair lists as twin-only (each one named and justified
    in the table below and in the patch's registry entry).

Any other difference is a finding. Stdlib only. Usage:
    python3 tools/check_wdsp_patch_twins.py          # exit 1 on a finding
    python3 tools/check_wdsp_patch_twins.py --root DIR   # check another tree
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
UPSTREAM = Path("third_party/wdsp/upstream")

# (patch, file, object setter, TXA twin, twin-only statements after
# normalization). Getters with no TXA twin are not listed; the parity test
# (wdsp_patch_parity_test) covers them.
TWINS: list[tuple[int, str, str, str, tuple[str, ...]]] = [
    (28, "cfcomp.c", "setProfile_cfcomp", "SetTXACFCOMPprofile", ()),
    (28, "cfcomp.c", "setPrecomp_cfcomp", "SetTXACFCOMPPrecomp", ()),
    (28, "cfcomp.c", "setPeqRun_cfcomp", "SetTXACFCOMPPeqRun", ()),
    (28, "cfcomp.c", "setPrePeq_cfcomp", "SetTXACFCOMPPrePeq", ()),
    (29, "wcpAGC.c", "setAttack_wcpagc", "SetTXALevelerAttack", ()),
    (29, "wcpAGC.c", "setDecay_wcpagc", "SetTXALevelerDecay", ()),
    (29, "wcpAGC.c", "setHang_wcpagc", "SetTXALevelerHang", ()),
    (30, "compress.c", "setGain_compressor", "SetTXACompressorGain", ()),
    # A standalone overshoot control has no TXA bandpasses to redesign.
    (30, "osctrl.c", "setRun_osctrl", "SetTXAosctrlRun", ("TXASetupBPFilters (channel);",)),
]

C_BLOCK_COMMENT = re.compile(r"/\*.*?\*/", re.S)
C_LINE_COMMENT = re.compile(r"//[^\n]*")


def function_body(text: str, name: str) -> str | None:
    """The text between the braces of `name`'s definition, or None."""
    for m in re.finditer(r"\b%s\s*\(" % re.escape(name), text):
        depth, i = 0, m.end() - 1
        while i < len(text):  # skip the parameter list
            if text[i] == "(":
                depth += 1
            elif text[i] == ")":
                depth -= 1
                if depth == 0:
                    break
            i += 1
        j = i + 1
        while j < len(text) and text[j].isspace():
            j += 1
        if j >= len(text) or text[j] != "{":
            continue  # a declaration or a call
        depth, k = 0, j
        while k < len(text):
            if text[k] == "{":
                depth += 1
            elif text[k] == "}":
                depth -= 1
                if depth == 0:
                    return text[j + 1:k]
            k += 1
    return None


def normalize(body: str) -> str:
    body = C_LINE_COMMENT.sub("", C_BLOCK_COMMENT.sub("", body))
    s = re.sub(r"\s+", "", body)
    s = re.sub(r"if\(!unit_open\(channel,\d+\)\)return;", "", s)
    s = re.sub(r"\w+a=txa\[channel\]\.\w+\.p;", "", s)
    s = re.sub(r"txa\[channel\]\.\w+\.p", "a", s)
    s = s.replace("EnterCriticalSection(&ch[channel].csDSP);", "")
    s = s.replace("LeaveCriticalSection(&ch[channel].csDSP);", "")
    return s


def first_difference(a: str, b: str) -> str:
    i = 0
    while i < min(len(a), len(b)) and a[i] == b[i]:
        i += 1
    lo = max(0, i - 40)
    return f"setter: ...{a[lo:i + 40]}...\n      twin:   ...{b[lo:i + 40]}..."


def check(root: Path) -> list[str]:
    findings = []
    for patch, fname, setter, twin, twin_only in TWINS:
        path = root / UPSTREAM / fname
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError as e:
            findings.append(f"patch {patch}: cannot read {path}: {e}")
            continue
        sb, tb = function_body(text, setter), function_body(text, twin)
        if sb is None or tb is None:
            missing = setter if sb is None else twin
            findings.append(f"patch {patch}: {missing} not defined in {UPSTREAM / fname}")
            continue
        ns, nt = normalize(sb), normalize(tb)
        for stmt in twin_only:
            compact = re.sub(r"\s+", "", stmt)
            if compact not in nt:
                findings.append(f"patch {patch}: {twin} no longer contains its listed "
                                f"twin-only statement {stmt!r}; update TWINS")
            nt = nt.replace(compact, "")
        if ns != nt:
            findings.append(f"patch {patch}: {setter} differs from {twin} ({UPSTREAM / fname})\n"
                            f"      {first_difference(ns, nt)}")
    return findings


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--root", type=Path, default=REPO, help="repository root to check")
    args = ap.parse_args()
    findings = check(args.root)
    for f in findings:
        print(f"wdsp-patch-twins: {f}")
    if findings:
        print(f"wdsp-patch-twins: {len(findings)} finding(s). Port the upstream change into "
              "the object setter (AETHERSDR-PATCHES.md patches 28-30), or record a "
              "justified twin-only statement.")
        return 1
    print(f"wdsp-patch-twins: {len(TWINS)} setter(s) match their TXA twins")
    return 0


if __name__ == "__main__":
    sys.exit(main())
