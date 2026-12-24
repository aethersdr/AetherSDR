#!/usr/bin/env python3
"""
Self-test for tools/check_shared_core_flags.py.

Each case writes two synthetic compile_commands.json files into scratch build
directories, runs the checker's check() on them, and requires either no finding
or a finding containing each given substring.

Usage:
    python tools/test_check_shared_core_flags.py
"""

from __future__ import annotations

import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_shared_core_flags as checker  # noqa: E402

SAME = {"core/A.cpp": "-DX=1 -I{build}/autogen -O2 -fPIC",
        "tests/a_test.cpp": "-O2 -fPIE"}

# (name, static flags, shared flags, minimum count, substrings: [] = clean)
CASES = [
    ("same flags, each naming its own build directory", SAME, SAME, 1, []),
    ("-fPIC on one side only",
     {**SAME, "core/A.cpp": "-DX=1 -I{build}/autogen -O2"}, SAME, 1,
     ["core/A.cpp", "static only: (none); shared only: -fPIC"]),
    ("a define on one side only",
     SAME, {**SAME, "core/A.cpp": "-DX=1 -Dcore_EXPORTS -I{build}/autogen -O2 -fPIC"}, 1,
     ["shared only: -Dcore_EXPORTS"]),
    ("a repeated flag is a difference",
     SAME, {**SAME, "tests/a_test.cpp": "-O2 -fPIE -fPIE"}, 1,
     ["shared only: -fPIE"]),
    ("a different order is a difference",
     SAME, {**SAME, "tests/a_test.cpp": "-fPIE -O2"}, 1,
     ["same flags in a different order"]),
    ("a file only the static build compiles",
     {**SAME, "core/B.cpp": "-O2"}, SAME, 1,
     ["1 file(s) are compiled only in the static build", "core/B.cpp"]),
    ("a file only the shared build compiles",
     SAME, {**SAME, "core/B.cpp": "-O2"}, 1,
     ["1 file(s) are compiled only in the shared build", "core/B.cpp"]),
    ("too few commands to be a full configure", SAME, SAME, 3,
     ["the static build lists only 2", "the shared build lists only 2"]),
]


def write_build(build: Path, files: dict[str, str]) -> None:
    build.mkdir()
    entries = []
    for source, flags in files.items():
        output = f"{build}/CMakeFiles/{source}.o"
        entries.append({
            "directory": str(build), "file": f"/src/{source}", "output": output,
            "command": f"c++ {flags.format(build=build)} -o {output} -c /src/{source}"})
    (build / "compile_commands.json").write_text(json.dumps(entries), encoding="utf-8")


def main() -> int:
    failures = 0
    for name, static, shared, minimum, expected in CASES:
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch).resolve()
            write_build(root / "static", static)
            write_build(root / "shared", shared)
            errors, _ = checker.check(root / "static", root / "shared", minimum)
        text = "\n".join(errors)
        ok = all(want in text for want in expected) if expected else not errors
        print(f"{'PASS' if ok else 'FAIL'}: {name}")
        if not ok:
            failures += 1
            print(f"  expected: {expected or 'no finding'}")
            print(f"  got: {text or '(no finding)'}")
    print(f"{len(CASES) - failures}/{len(CASES)} passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
