#!/usr/bin/env python3
"""
AetherSDR static/shared compile-flag checker.

A static build and an AETHER_SHARED_CORE build must compile every file with the
same command. ccache reuses an object only when the flags match, so one flag
that differs (-fPIC on one side is enough) makes a developer's static build and
the shared build of a worktree or CI share nothing.

Reads compile_commands.json from two build directories configured from one
source tree with -DCMAKE_EXPORT_COMPILE_COMMANDS=ON, one of them with
-DAETHER_SHARED_CORE=ON. Each build directory's own path is replaced by a
placeholder; everything else, argument order included, must be equal, because
ccache hashes the arguments in order. Nothing is compiled.

Stdlib only. Usage:
    python tools/check_shared_core_flags.py <static build dir> <shared build dir>
"""

from __future__ import annotations

import argparse
import json
import shlex
import sys
from collections import Counter, defaultdict
from pathlib import Path

# Far below the real count (over 4,000), far above an empty or truncated file.
MIN_COMMANDS = 1000
EXAMPLES = 10


def load(build_dir: Path) -> dict[str, list[str]]:
    """Object path -> compile arguments, with the build directory replaced."""
    build_dir = build_dir.resolve()
    entries = json.loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
    commands: dict[str, list[str]] = {}
    for entry in entries:
        args = [arg.replace(str(build_dir), "<build>") for arg in shlex.split(entry["command"])]
        output = entry.get("output") or args[args.index("-o") + 1]
        commands[output.replace(str(build_dir), "<build>")] = args
    return commands


def describe(static: list[str], shared: list[str]) -> str:
    """What differs between two argument lists, as one line."""
    only_static = sorted((Counter(static) - Counter(shared)).elements())
    only_shared = sorted((Counter(shared) - Counter(static)).elements())
    if not only_static and not only_shared:
        return "same flags in a different order"
    return (f"static only: {' '.join(only_static) or '(none)'}; "
            f"shared only: {' '.join(only_shared) or '(none)'}")


def check(static_dir: Path, shared_dir: Path,
          min_commands: int = MIN_COMMANDS) -> tuple[list[str], int]:
    static, shared = load(static_dir), load(shared_dir)
    errors: list[str] = []
    for name, commands in (("static", static), ("shared", shared)):
        if len(commands) < min_commands:
            errors.append(f"the {name} build lists only {len(commands)} compile commands "
                          f"(expected at least {min_commands}); it is not a full configure.")
    for name, only in (("static", static.keys() - shared.keys()),
                       ("shared", shared.keys() - static.keys())):
        if only:
            listed = ", ".join(sorted(only)[:EXAMPLES])
            errors.append(f"{len(only)} file(s) are compiled only in the {name} build: {listed}")

    differences: dict[str, list[str]] = defaultdict(list)
    for output in sorted(static.keys() & shared.keys()):
        if static[output] != shared[output]:
            differences[describe(static[output], shared[output])].append(output)
    for difference, outputs in sorted(differences.items(), key=lambda d: -len(d[1])):
        errors.append(f"{len(outputs)} file(s), e.g. {outputs[0]}: {difference}")
    return errors, len(static)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("static_dir", type=Path)
    parser.add_argument("shared_dir", type=Path)
    args = parser.parse_args()
    errors, count = check(args.static_dir, args.shared_dir)
    for error in errors[:EXAMPLES]:
        print(f"::error::{error}")
    if errors:
        if len(errors) > EXAMPLES:
            print(f"... and {len(errors) - EXAMPLES} more finding(s).")
        print("Static and AETHER_SHARED_CORE builds must compile with the same flags so "
              "ccache can share objects between them. Set the flag in both, or in neither.")
        return 1
    print(f"Static and shared compile flags match ({count} files).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
