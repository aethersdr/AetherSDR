#!/usr/bin/env python3
"""
AetherSDR test-registration checker.

Every test target is declared in tests/tests.cmake. The root CMakeLists.txt used
to hold all 300+ of them and was 6,357 lines because of it; the split cut it to
~2,780. The risk after a move like that is drift back: someone — a contributor
following a stale doc, or an agent pattern-matching on the neighbourhood where
the tests used to live — appends a new target to the root file, and it works.
Nothing breaks. It just quietly rebuilds the pile.

tests/tests.cmake already fails the CONFIGURE step if that happens, which is the
primary guard and gives the fastest feedback. This is the second line: it catches
the cases a configure-time check cannot, notably a reviewer reading a diff on
GitHub without building it, and a stale build tree that never re-runs cmake.

Test executables in the canonical file also need a CTest command that invokes
them or a local "# not registered: <reason>" comment. Match the command rather
than its test name so scenario names and CMake wrappers can differ from targets.

Usage:
    python tools/check_test_registration.py            # report, exit 0
    python tools/check_test_registration.py --strict   # fail on a stray or missing registration
"""

from __future__ import annotations

import argparse
import re
import sys
from collections.abc import Iterator
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
CANONICAL = Path("tests/tests.cmake")

# Strip # comments before scanning: the root file's tombstone comment names the
# very patterns below, on purpose, so that a grep for them lands on the sign that
# says where they went.
# CMake bracket comments (#[=[ ... ]=]) span lines and are now a load-bearing
# idiom in tests.cmake (retired fixture declarations live inside them). Strip
# them FIRST: the line-comment regex below only eats the opener's own line, so
# without this pass a bracket-commented add_executable/add_test elsewhere would
# be reported as a live stray declaration.
BRACKET_COMMENT = re.compile(r"#\[(=*)\[.*?\]\1\]", re.S)
QUOTED_OR_COMMENT = re.compile(r'\\.|"(?:\\.|[^"\\])*"|\[(=*)\[.*?\]\1\]|(#[^\n]*)', re.S)
TEST_TARGET = re.compile(r'^[ \t]*add_executable\s*\(\s*"?([A-Za-z0-9_-]+_test)"?(?=\s|\))',
                         re.M | re.I)
TEST_REGISTER = re.compile(r"^[ \t]*add_test\s*\(", re.M | re.I)
PARENTHESES = re.compile(r'"(?:\\.|[^"\\])*"|\[(=*)\[.*?\]\1\]|\\.|[()]', re.S)
TEST_NAME = r'(?:"[^"]+"|[^"\s]+)'
TEST_COMMAND = re.compile(rf'^\s*(?:NAME\s+{TEST_NAME}\s+(?:{TEST_NAME}\s+)*?COMMAND\s+|(?!NAME\s){TEST_NAME}\s+)'
                          r'(?:"([^"]+)"|([^\s)]+))')
TARGET_FILE = re.compile(r"\$<TARGET_FILE:([A-Za-z0-9_-]+)>")
EXCLUSION = re.compile(r"#\s*not registered:\s*\S", re.I)


def erase(comment: re.Match[str]) -> str:
    return re.sub(r"[^\n]", " ", comment.group())


def scan_code(raw: str) -> tuple[str, str]:
    # Keep line numbers and columns so diagnostics and exclusion comments refer
    # to the same declaration. Comments inside quoted arguments are literal.
    uncommented_blocks = BRACKET_COMMENT.sub(erase, raw)
    code = QUOTED_OR_COMMENT.sub(
        lambda match: erase(match) if match.group(2) else match.group(),
        uncommented_blocks)
    return uncommented_blocks, code


def declarations(pattern: re.Pattern[str], code: str) -> Iterator[re.Match[str]]:
    # Ignore lines inside a multi-line string or bracket argument. Keep the
    # original match for argument parsing and diagnostics.
    masked = QUOTED_OR_COMMENT.sub(erase, code)
    return (match for match in pattern.finditer(code)
            if masked[match.start():match.end()].strip())


def closing_paren(code: str, start: int) -> int | None:
    depth = 1
    for token in PARENTHESES.finditer(code, start):
        if token.group() == "(":
            depth += 1
        elif token.group() == ")":
            depth -= 1
        if depth == 0:
            return token.start()
    return None


def registered_executables(code: str) -> set[str]:
    executables: set[str] = set()
    for start in declarations(TEST_REGISTER, code):
        end = closing_paren(code, start.end())
        if end is None:
            continue
        body = code[start.end():end]
        command = TEST_COMMAND.match(body)
        if command:
            executables.add(command.group(1) or command.group(2))
            executables.update(TARGET_FILE.findall(body[command.start():]))
    return executables


def registration_gaps(raw: str) -> list[tuple[int, str]]:
    comments, code = scan_code(raw)
    executables = registered_executables(code)
    lines = comments.splitlines()
    code_lines = code.splitlines()

    def has_exclusion(first: int, last: int) -> bool:
        for line in range(first, last + 1):
            if EXCLUSION.search(lines[line][len(code_lines[line].rstrip()):]):
                return True
        # A marker can head the adjacent comment block, but cannot cover a
        # later executable separated by a declaration or a blank line.
        for preceding in range(first - 1, -1, -1):
            if not lines[preceding].lstrip().startswith("#"):
                break
            if EXCLUSION.search(lines[preceding]):
                return True
        return False

    gaps = []
    for target in declarations(TEST_TARGET, code):
        if target.group(1) in executables:
            continue
        line = code.count("\n", 0, target.start())
        end = closing_paren(code, target.end())
        last = code.count("\n", 0, end) if end is not None else line
        if not has_exclusion(line, last):
            gaps.append((line + 1, target.group(1)))
    return gaps


def listfiles() -> list[Path]:
    """Every CMake listfile that is ours — vendored trees bring their own."""
    found = [REPO / "CMakeLists.txt"]
    found += sorted(REPO.glob("*.cmake"))
    for sub in ("src", "tests", "plugins", "hal-plugin", "packaging", "tools"):
        base = REPO / sub
        if base.is_dir():
            found += sorted(base.rglob("CMakeLists.txt"))
            found += sorted(base.rglob("*.cmake"))
    return [p for p in found if "third_party" not in p.parts]


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Check test target placement and CTest registration")
    parser.add_argument("--strict", action="store_true",
                        help="exit 1 on a stray declaration or missing registration")
    args = parser.parse_args()

    canonical = REPO / CANONICAL
    if not canonical.is_file():
        print(f"error: {CANONICAL} is missing — has test registration moved again?")
        print("       If so, update CANONICAL in this script and tests/README.md.")
        return 1

    strays: list[tuple[Path, int, str]] = []
    for path in listfiles():
        rel = path.relative_to(REPO)
        if rel == CANONICAL:
            continue
        # run_*.cmake / verify_*.cmake under tests/ are ctest DRIVER scripts —
        # they are invoked BY a test, they do not declare one.
        #
        # Matched by name, not by directory. A directory-wide skip would exempt
        # everything under tests/, including a future tests/CMakeLists.txt —
        # which is precisely the file .github/CODEOWNERS warns about someone
        # adding, and which the configure-time guard in tests/tests.cmake does
        # not cover either, since that one scans only the root listfile.
        if rel.parent == Path("tests") and rel.name.startswith(("run_", "verify_")):
            continue
        _, code = scan_code(path.read_text(encoding="utf-8", errors="replace"))
        for match in declarations(TEST_TARGET, code):
            line = code[:match.start()].count("\n") + 1
            strays.append((rel, line, f"add_executable({match.group(1)} ...)"))
        for match in declarations(TEST_REGISTER, code):
            line = code[:match.start()].count("\n") + 1
            strays.append((rel, line, "add_test(...)"))

    gaps = registration_gaps(canonical.read_text(encoding="utf-8", errors="replace"))
    if not strays and not gaps:
        print(f"test registration: OK — targets in {CANONICAL} are registered or marked")
        return 0

    if strays:
        print(f"test registration: {len(strays)} declaration(s) outside {CANONICAL}")
        for rel, line, what in sorted(strays):
            print(f"  {rel}:{line}: {what}")
        print(f"Move each test declaration to {CANONICAL}. See tests/README.md.")
    if gaps:
        print(f"test registration: {len(gaps)} executable(s) without a CTest command or exclusion")
        for line, executable in gaps:
            print(f"  {CANONICAL}:{line}: {executable}")
        print('Register each executable or add an adjacent "# not registered: <reason>" comment.')
    return 1 if args.strict else 0


if __name__ == "__main__":
    sys.exit(main())
