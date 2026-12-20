#!/usr/bin/env python3
"""Check that raw transmitter keying stays below the radio backend boundary."""

import argparse
from collections import Counter
from dataclasses import dataclass
from codecs import escape_decode
from pathlib import Path
import re
import subprocess
import sys

from tx_review_source import CPP_SUFFIXES, cpp_source, source_files


REPO = Path(__file__).resolve().parent.parent
BACKENDS = "src/core/backends/"
SEAM = {"src/models/RadioModel_TxCoordinator.cpp"}
# Current main has no raw wire operations above the seam. If the baseline
# ever contains an exception, track each operation by file and spelling.
BASELINE = {}

FLEX_COMMAND = re.compile(
    r"^(?P<command>xmit|transmit[ \t]+tune|cw[ \t]+(?:key|ptt)|"
    r"cwx[ \t]+(?:macro[ \t]+)?send)(?:[ \t]|$)|^(?P<atu>atu[ \t]+start)(?:[ \t]|$)"
)
HL2_CALL = re.compile(r"\b(?P<name>setCwMox|withMox)\s*\(")
ICOM_QUALIFIED_CALL = re.compile(r"\b(?:icom|CivCodec)\s*::\s*(?P<name>cmdSetPtt)\s*\(")
ICOM_VISIBLE_CALL = re.compile(r"\b(?P<name>cmdSetPtt)\s*\(")
ICOM_CODEC_SCOPE = re.compile(
    r"\busing\s+(?:(?:AetherSDR\s*::\s*)?(?:icom|CivCodec)\s*::\s*cmdSetPtt"
    r"|namespace\s+(?:AetherSDR\s*::\s*)?(?:icom|CivCodec))\s*;"
    r"|\bnamespace\s+AetherSDR\s*::\s*icom\s*\{"
)
DIAGNOSTIC = re.compile(
    r"^\s*(?:return\s+err\(\s*(?:QStringLiteral\()?|"
    r"qC(?:Debug|Info|Warning|Critical)\([^()]*\)(?:\.noquote\(\))?\s*<<)\s*$"
)


@dataclass(frozen=True)
class Finding:
    line: int
    operation: str


def under_wire_boundary(path):
    return path.startswith(BACKENDS) or path in SEAM


def wire_operations(source):
    code, literals = cpp_source(source)
    combined = []
    for literal in literals:
        if combined and not code[combined[-1][1]:literal.start].strip():
            start, _, previous = combined[-1]
            combined[-1] = (start, literal.end, previous + literal.text)
        else:
            combined.append((literal.start, literal.end, literal.text))

    findings = []
    for start, _, value in combined:
        value = value.lstrip(" \t")
        match = FLEX_COMMAND.match(value)
        if not match:
            continue
        command = match.group("command") or match.group("atu")
        # Commands other than ATU start need an argument or a space for one.
        if match.group("command") and len(value) == len(command):
            continue
        begin_line = code.rfind("\n", 0, start) + 1
        if not DIAGNOSTIC.fullmatch(code[begin_line:start]):
            findings.append(Finding(source.count("\n", 0, start) + 1, value))

    for pattern in (HL2_CALL, ICOM_VISIBLE_CALL if ICOM_CODEC_SCOPE.search(code) else ICOM_QUALIFIED_CALL):
        for match in pattern.finditer(code):
            findings.append(Finding(source.count("\n", 0, match.start()) + 1, match.group("name")))
    return sorted(findings, key=lambda finding: finding.line)


def violations(path, source):
    if under_wire_boundary(path):
        return []
    remaining = Counter(BASELINE.get(path, {}))
    findings = []
    for finding in wire_operations(source):
        if remaining[finding.operation]:
            remaining[finding.operation] -= 1
        else:
            findings.append(finding)
    return findings


def changed_sources(diff):
    """Read destination paths from file headers and ignore hunk contents."""
    files = set()
    in_header = False
    for line in diff.split(b"\n"):
        if line.startswith(b"diff --git "):
            in_header = True
        elif line.startswith(b"@@"):
            in_header = False
        elif in_header and line.startswith(b"+++ "):
            name = line[4:].rstrip(b"\t")
            if name.startswith(b'"') and name.endswith(b'"'):
                name = escape_decode(name[1:-1])[0]
            if name.startswith(b"b/src/"):
                path = name[2:].decode("utf-8", "surrogateescape")
                if Path(path).suffix in CPP_SUFFIXES:
                    files.add(path)
    return sorted(files)


def git(root, *args):
    return subprocess.check_output(["git", *args], cwd=root)


def revision(root, name):
    return git(root, "rev-parse", "--verify", "--end-of-options", name + "^{commit}").decode().strip()


def diff_sources(root, base, head):
    diff = git(root, "-c", "core.quotePath=false", "diff", "--no-ext-diff", "--no-renames",
               "--src-prefix=a/", "--dst-prefix=b/", "-U0", base, head, "--", "src/")
    for path in changed_sources(diff):
        if not under_wire_boundary(path):
            yield path, git(root, "show", f"{head}:{path}").decode("utf-8", "replace")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", metavar="REV", help="check changed files since a base revision")
    parser.add_argument("--head", metavar="REV", default="HEAD", help="revision to check with --base")
    args = parser.parse_args()
    count = 0
    try:
        if args.base:
            sources = diff_sources(REPO, revision(REPO, args.base), revision(REPO, args.head))
        else:
            sources = ((path.relative_to(REPO).as_posix(), path.read_text(encoding="utf-8"))
                       for path in source_files(REPO) if not under_wire_boundary(path.relative_to(REPO).as_posix()))
        for path, source in sources:
            for finding in violations(path, source):
                count += 1
                print(f"{path}:{finding.line}: raw TX wire operation {finding.operation!r}")
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Could not check the TX wire boundary. {error}", file=sys.stderr)
        return 2
    if count:
        return 1
    print("TX wire boundary check passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
