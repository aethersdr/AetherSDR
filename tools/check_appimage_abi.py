#!/usr/bin/env python3
"""Check an AppImage's AppDir against the glibc floor it promises.

    check_appimage_abi.py APPDIR --max-glibc 2.35

The binaries are built with GCC 16, and the C++ runtime they need ships in
usr/optional/libstdc++ (AppRun puts it on the library path only when the
host's is older). Two things can quietly break a host this image claims to
support, so both fail the check:

  * any ELF file in the image needing a GLIBC_ version above --max-glibc,
    or a non-numbered one (GLIBC_ABI_DT_RELR) from a later glibc release, or
    one this check cannot place;
  * any symbol version needed from a library the image bundles (libstdc++,
    libgcc_s, libgomp, Qt, ...) that the bundled copy does not define.

It also checks that libstdc++.so.6 and libgcc_s.so.1 are in
usr/optional/libstdc++, with their license texts, and not in usr/lib, where
RUNPATH would load them unconditionally.

Reads version sections with `readelf -V`; nothing in the image is executed.
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

OPTIONAL = Path("usr/optional/libstdc++")
RUNTIME = ("libstdc++.so.6", "libgcc_s.so.1")
LICENSES = ("COPYING3", "COPYING.RUNTIME")   # GPL-3.0 + GCC Runtime Library Exception 3.1


# Symbol versions glibc defines that are not GLIBC_<release>, with the release
# that first defined each. Anything else not numbered is refused rather than
# read as version zero, which would pass every floor.
GLIBC_ABI_SINCE = {
    "GLIBC_ABI_DT_RELR": "2.36",   # DT_RELR packed relocations (ld -z pack-relative-relocs)
}


def version_key(v: str) -> tuple[int, ...]:
    return tuple(int(x) for x in re.findall(r"\d+", v))


def glibc_release(v: str) -> str | None:
    """The glibc release that first provides GLIBC_ version v, or None if unknown."""
    if re.fullmatch(r"GLIBC_\d+(\.\d+)*", v):
        return v.removeprefix("GLIBC_")
    return GLIBC_ABI_SINCE.get(v)


def is_elf(path: Path) -> bool:
    try:
        with path.open("rb") as f:
            return f.read(4) == b"\x7fELF"
    except OSError:
        return False


def read_versions(path: Path) -> tuple[set[str], dict[str, set[str]]]:
    """(versions this file defines, {needed file: versions needed from it})."""
    out = subprocess.run(["readelf", "-V", "-W", str(path)], capture_output=True, text=True,
                         check=True).stdout
    defined: set[str] = set()
    needed: dict[str, set[str]] = defaultdict(set)
    section = None
    current = None
    for line in out.splitlines():
        if "'.gnu.version_d'" in line:
            section = "d"
        elif "'.gnu.version_r'" in line:
            section = "r"
        elif "'.gnu.version'" in line:
            section = None
        elif section == "d":
            m = re.search(r"Flags: (\S+).*Name: (\S+)", line)
            if m and m.group(1) != "BASE":
                defined.add(m.group(2))
        elif section == "r":
            m = re.search(r"File: (\S+)", line)
            if m:
                current = m.group(1)
                continue
            m = re.search(r"Name: (\S+)", line)
            if m and current:
                needed[current].add(m.group(1))
    return defined, needed


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("appdir", type=Path)
    ap.add_argument("--max-glibc", required=True, help="highest GLIBC_ version any file may need")
    a = ap.parse_args(argv)
    root = a.appdir.resolve()
    problems: list[str] = []

    for name in RUNTIME:
        if not (root / OPTIONAL / name).is_file():
            problems.append(f"{OPTIONAL / name} is missing")
        if (root / "usr/lib" / name).exists():
            problems.append(f"usr/lib/{name} is bundled where RUNPATH loads it on every host")
    for name in LICENSES:
        if not (root / OPTIONAL / name).is_file():
            problems.append(f"{OPTIONAL / name}, the GCC runtime's license text, is missing")

    files = [p for p in sorted(root.rglob("*")) if p.is_file() and not p.is_symlink() and is_elf(p)]
    if not files:
        print(f"no ELF files under {root}", file=sys.stderr)
        return 1

    defined_by: dict[str, set[str]] = defaultdict(set)   # soname -> versions its bundled copies define
    needs: dict[Path, dict[str, set[str]]] = {}
    for path in files:
        defined, needed = read_versions(path)
        defined_by[path.name] |= defined
        needs[path] = needed
    # Libraries are reached through their soname links (libfoo.so.1 ->
    # libfoo.so.1.2.3); credit the definitions to every link name too.
    for link in root.rglob("*"):
        if link.is_symlink() and link.resolve().is_file() and link.resolve().is_relative_to(root):
            defined_by[link.name] |= defined_by.get(link.resolve().name, set())

    glibc_max = ("", None)
    highest: dict[str, tuple[str, Path]] = {}
    for path, needed in needs.items():
        rel = path.relative_to(root)
        for lib, versions in needed.items():
            for v in versions:
                family = v.split("_")[0]
                if family not in highest or version_key(v) > version_key(highest[family][0]):
                    highest[family] = (v, rel)
                if v.startswith("GLIBC_") and not v.startswith("GLIBC_PRIVATE"):
                    release = glibc_release(v)
                    if release is None:
                        problems.append(f"{rel} needs {v} from {lib}, and this check does not know "
                                        "which glibc release first provides it")
                        continue
                    if glibc_max[1] is None or version_key(release) > version_key(glibc_max[0]):
                        glibc_max = (release, rel)
                    if version_key(release) > version_key(a.max_glibc):
                        detail = "" if v == f"GLIBC_{release}" else f" (glibc {release})"
                        problems.append(f"{rel} needs {v}{detail} from {lib}, "
                                        f"above the {a.max_glibc} floor")
                elif lib in defined_by and v not in defined_by[lib]:
                    problems.append(f"{rel} needs {v} from {lib}, which the bundled {lib} does not define")

    print(f"{len(files)} ELF files under {root}")
    for family in ("GLIBC", "GLIBCXX", "CXXABI", "GCC", "GOMP"):
        if family not in highest:
            continue
        v, rel = highest[family]
        print(f"  highest {family:<8} needed: {v:<16} ({rel})")
    for name, prefix in zip(RUNTIME, ("GLIBCXX_", "GCC_")):
        defs = sorted((d for d in defined_by.get(name, ()) if re.fullmatch(prefix + r"[\d.]+", d)),
                      key=version_key)
        if defs:
            print(f"  bundled {name} defines up to {defs[-1]}")
    if problems:
        for p in problems:
            print(f"ERROR: {p}", file=sys.stderr)
        return 1
    newest = f"glibc {glibc_max[0]}" if glibc_max[1] else "no GLIBC"
    print(f"OK: nothing needs more than {newest} (floor {a.max_glibc}), "
          "and every version needed from a bundled library is defined by it")
    return 0


if __name__ == "__main__":
    sys.exit(main())
