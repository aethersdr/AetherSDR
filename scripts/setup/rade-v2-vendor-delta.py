#!/usr/bin/env python3
"""Re-derive the rade_c vendoring control for third_party/radae_v2.

THIS IS THE CONTROL. third_party/radae_v2/AETHER_VENDORING.md records an
expected delta set -- which upstream files we drop, which we add, which we
patch. Re-running this before and after a re-vendor is the only thing that
proves a local delta was not silently dropped, because a dropped delta is
invisible: the build still succeeds and the tests still pass.

Compares CRLF-normalised content, so it is immune to autocrlf checkouts.

Usage:
    python -I scripts/setup/rade-v2-vendor-delta.py <ours> <upstream> [subdir...]

  <ours>      third_party/radae_v2
  <upstream>  an extracted rade_c tarball at the commit in question
  [subdir]    defaults to: src cmake

Run it TWICE on a re-vendor:
  1. ours vs the OLD pin  -> your true local deltas (what must be re-applied)
  2. ours vs the NEW pin  -> conflates your deltas with upstream drift; it
                             should equal (1) once the re-vendor is complete

Output is ASCII only: this runs on Windows consoles under cp1252.
"""
import sys, os, hashlib

ROOT_FILES = [("LICENSE", "LICENSE"),
              ("RadeAPIUse.md", "RadeAPIUse.md"),
              ("CMakeLists.upstream.txt", "CMakeLists.txt")]


def digest(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read().replace(b"\r\n", b"\n")).hexdigest()


def tree(root):
    out = {}
    for d, _, files in os.walk(root):
        for f in files:
            full = os.path.join(d, f)
            out[os.path.relpath(full, root).replace("\\", "/")] = full
    return out


def compare(label, ours_dir, up_dir):
    o = tree(ours_dir) if os.path.isdir(ours_dir) else {}
    u = tree(up_dir) if os.path.isdir(up_dir) else {}
    deleted = sorted(set(u) - set(o))
    added = sorted(set(o) - set(u))
    modified = sorted(k for k in set(o) & set(u) if digest(o[k]) != digest(u[k]))
    same = len(set(o) & set(u)) - len(modified)

    print("=" * 70)
    print("%-10s  upstream %3d   ours %3d   identical %3d" % (label, len(u), len(o), same))
    print("=" * 70)
    for name, items in (("DELETED  (upstream has, we dropped)", deleted),
                        ("ADDED    (we have, upstream does not)", added),
                        ("MODIFIED (both have, content differs)", modified)):
        print("  %s: %d" % (name, len(items)))
        for k in items:
            print("      %s" % k)
    print()
    return len(deleted), len(added), len(modified)


def main(argv):
    if len(argv) < 3:
        sys.exit(__doc__)
    ours, up = argv[1], argv[2]
    subdirs = argv[3:] or ["src", "cmake"]
    totals = []
    for sub in subdirs:
        totals.append(compare(sub + "/", os.path.join(ours, sub), os.path.join(up, sub)))

    print("=" * 70)
    print("root files (vendored verbatim; any MODIFIED here is a local delta)")
    print("=" * 70)
    for ours_name, up_name in ROOT_FILES:
        op, upp = os.path.join(ours, ours_name), os.path.join(up, up_name)
        if not os.path.exists(op):
            state = "MISSING locally"
        elif not os.path.exists(upp):
            state = "not in upstream"
        else:
            state = "same" if digest(op) == digest(upp) else "DIFFERS"
        print("  %-26s %s" % (ours_name, state))
    print()
    print("Compare these numbers against AETHER_VENDORING.md's recorded set.")
    for sub, (d, a, m) in zip(subdirs, totals):
        print("  %-6s deleted=%d added=%d modified=%d" % (sub, d, a, m))


if __name__ == "__main__":
    main(sys.argv)
