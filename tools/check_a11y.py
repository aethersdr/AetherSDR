#!/usr/bin/env python3
"""
AetherSDR accessibility static checker.

Scans changed (or all) src/gui/ C++/header files for common accessibility
omissions and emits GitHub Actions annotation-format warnings so findings
appear inline on PRs.

Exit 0 always -- accessibility issues are informational, not build-blocking.
Sighted developers should see the findings without being blocked by them.

Usage:
    python tools/check_a11y.py [file1.cpp file2.h ...]
    git diff --name-only origin/main...HEAD | python tools/check_a11y.py
    python tools/check_a11y.py          # scans all of src/gui/
"""

import re
import sys
from pathlib import Path


# ---------------------------------------------------------------------------
# Annotation helpers
# ---------------------------------------------------------------------------

def warn(filepath: str, line: int, title: str, message: str) -> None:
    """Emit a GitHub Actions warning annotation."""
    clean = filepath.lstrip("./")
    print(f"::warning file={clean},line={line},title={title}::{message}")


# ---------------------------------------------------------------------------
# File collection
# ---------------------------------------------------------------------------

def collect_files(args: list) -> list:
    candidates = []

    if args:
        candidates = args
    elif not sys.stdin.isatty():
        candidates = [line.strip() for line in sys.stdin if line.strip()]

    if candidates:
        return [
            Path(p) for p in candidates
            if re.search(r"src[/\\]gui[/\\]", p)
            and p.endswith((".cpp", ".h"))
            and Path(p).is_file()
        ]

    # Full scan fallback
    gui_root = Path("src/gui")
    if not gui_root.is_dir():
        gui_root = Path(__file__).parent.parent / "src" / "gui"
    if not gui_root.is_dir():
        print("::warning title=a11y-check::Could not locate src/gui/ -- skipping scan")
        return []

    return list(gui_root.rglob("*.cpp")) + list(gui_root.rglob("*.h"))


# ---------------------------------------------------------------------------
# Per-file checks
# ---------------------------------------------------------------------------

def check_file(path: Path) -> list:
    """Run all accessibility checks on a single file.
    Returns list of (line_number, title, message) tuples.
    """
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError as exc:
        return [(1, "a11y-check-error", f"Could not read file: {exc}")]

    # File-level suppression. A widget that is genuinely decorative (custom
    # badges, gradient backgrounds, layout-only frames) can opt out of the
    # whole scan by adding `// a11y-check: skip-file` anywhere in the file.
    # Keeps the lint accommodating — contributors aren't forced to either
    # add ceremony or argue with the linter on legitimate decoration.
    if re.search(r"//\s*a11y-check\s*:\s*skip-file", text):
        return []

    lines = text.splitlines()
    findings = []
    findings += check_interactive_labels(lines)
    findings += check_value_change_methods(lines)
    declarations = ""
    if path.suffix == ".cpp":
        try:
            declarations = path.with_suffix(".h").read_text(encoding="utf-8", errors="replace")
        except OSError:
            # Standalone source files can declare widgets without a companion header.
            declarations = ""
    findings += check_widget_constructor_names(lines, declarations)
    findings += check_custom_painted_widgets(lines, path)
    findings += check_disabled_reason_is_accessible(lines)
    return findings


# ---------------------------------------------------------------------------
# Check 1 -- Interactive QLabel
# ---------------------------------------------------------------------------

def check_interactive_labels(lines: list) -> list:
    findings = []
    label_vars = set()
    qlabel_decl = re.compile(r"\bQLabel\s*\*?\s*(\w+)\s*(?:=|;|\()")
    for ln, line in enumerate(lines, 1):
        m = qlabel_decl.search(line)
        if m:
            label_vars.add(m.group(1))

    subclass_qlabel = re.compile(r"class\s+\w+\s*:\s*public\s+QLabel")
    mouse_press = re.compile(r"\bmousePressEvent\b")
    event_filter = re.compile(r"\beventFilter\b")
    full_text = "\n".join(lines)
    is_qlabel_subclass = bool(subclass_qlabel.search(full_text))

    for ln, line in enumerate(lines, 1):
        if is_qlabel_subclass and mouse_press.search(line):
            findings.append((
                ln,
                "interactive-label-no-role",
                "QLabel subclass overrides mousePressEvent -- replace with QPushButton "
                "or add keyboard activation + QAccessibleInterface returning Button role.",
            ))

        if event_filter.search(line):
            for var in label_vars:
                start = max(0, ln - 6)
                end = min(len(lines), ln + 5)
                context = "\n".join(lines[start:end])
                if re.search(rf"\b{re.escape(var)}\b", context):
                    findings.append((
                        ln,
                        "interactive-label-no-role",
                        f"QLabel '{var}' appears in eventFilter -- replace with "
                        "QPushButton or add keyboard activation path.",
                    ))
                    break

    return findings


# ---------------------------------------------------------------------------
# Check 2 -- Value-change methods missing live-region update
# ---------------------------------------------------------------------------

def check_value_change_methods(lines: list) -> list:
    """Flag out-of-line method DEFINITIONS that change a displayed value but
    never fire QAccessible::updateAccessibility.

    The earlier version of this check matched any call site of the listed
    methods, so a one-time `m_button->setText("Cancel")` inside a widget
    constructor body fired the warning. With ~5 button-label setText() calls
    per dialog, the empirical noise floor was ~840 findings across src/gui/
    — enough that the signal (S-meter, VFO, level readouts) drowned in
    button labels.

    Scoping to `ClassName::method(` removes call sites entirely:
        FooDialog::FooDialog() { m_btn->setText("Cancel"); }   <- skipped
        void SMeterWidget::setLevel(float dbm) { ... }          <- checked

    setText is intentionally NOT on the watched list — it is used on every
    QLabel/QPushButton constructor and the call/definition split alone is
    not enough to keep it quiet. Custom widgets that override setText for
    live values can adopt one of the domain-specific names below
    (updateReadout, updateLabel, etc.) which makes the intent explicit at
    the call site too.
    """
    findings = []
    value_method_re = re.compile(
        r"\b\w+::(setLevel|setDbm|setFrequency|updateFreqLabel|"
        r"updateReadout|updateLabel|updateLevel|updateValue)\s*\("
    )
    update_a11y_re = re.compile(r"QAccessible::updateAccessibility")
    suppress_re = re.compile(r"//\s*a11y-check\s*:\s*skip")

    i = 0
    while i < len(lines):
        line = lines[i]
        m = value_method_re.search(line)
        if m:
            method_start = i + 1
            method_name = m.group(1)

            brace_depth = 0
            body_lines = []
            j = i
            found_open = False
            while j < len(lines):
                for ch in lines[j]:
                    if ch == "{":
                        brace_depth += 1
                        found_open = True
                    elif ch == "}":
                        brace_depth -= 1
                if found_open:
                    body_lines.append(lines[j])
                    if brace_depth == 0:
                        break
                j += 1

            if found_open and body_lines:
                body_text = "\n".join(body_lines)
                # Per-method suppression: `// a11y-check: skip` on the
                # method-definition line or anywhere in its body.
                suppressed = bool(
                    suppress_re.search(line) or suppress_re.search(body_text)
                )
                if not suppressed and not update_a11y_re.search(body_text):
                    findings.append((
                        method_start,
                        "value-method-missing-a11y-update",
                        f"{method_name}() changes a displayed value but never calls "
                        "QAccessible::updateAccessibility -- screen readers won't "
                        "announce the change. Add: "
                        "QAccessibleValueChangeEvent ev(this, newValue); "
                        "QAccessible::updateAccessibility(&ev); "
                        "(For high-rate updaters, throttle to settled values "
                        "to avoid screen-reader spam — see docs/a11y.md. "
                        "To suppress this warning, add '// a11y-check: skip' "
                        "on the method line.)",
                    ))
            i = j + 1
            continue
        i += 1

    return findings


# ---------------------------------------------------------------------------
# Check 3 -- Widget construction with no setAccessibleName calls
# ---------------------------------------------------------------------------

def balanced_cpp_end(code: str, start: int, opening: str, closing: str) -> int:
    """Return the position after a matched group in comment-free C++."""
    marks = re.compile(f"[{re.escape(opening + closing)}]")
    depth = 0
    for mark in marks.finditer(code, start):
        depth += 1 if mark.group() == opening else -1
        if depth == 0:
            return mark.end()
    return len(code)


def cpp_body(code: str, arguments: int) -> str:
    """Get an out-of-line function body, skipping constructor initializers."""
    end = balanced_cpp_end(code, arguments, "(", ")")
    next_group = re.compile(r"[({;]")
    while match := next_group.search(code, end):
        marker = match.group()
        start = match.start()
        if marker == ";":
            break
        if marker == "(":
            end = balanced_cpp_end(code, start, "(", ")")
            continue
        end = balanced_cpp_end(code, start, "{", "}")
        if re.match(r"\s*[,{]", code[end:]):
            continue
        return code[start + 1:end - 1]
    return ""


def check_widget_constructor_names(lines: list, declarations: str = "") -> list:
    qwidget_subclass_re = re.compile(
        r"\bclass\s+(\w+)\s*(?:final\s*)?:[^;{]*\b(?:CanonWindow|PersistentDialog|CanonApplet|Q(?:Widget|Frame|Dialog|MainWindow|GroupBox|"
        r"ScrollArea|StackedWidget|TabWidget|Splitter|DockWidget))\b"
    )
    helper_name = r"(?:build|setup)[A-Z]\w*"
    definition = re.compile(r"^[ \t]*(?:void\s+)?(?P<owner>\w+)::"
                            rf"(?P<method>(?P=owner)|{helper_name})\s*\(", re.MULTILINE)
    helper_call = re.compile(r"(?:(\b\w+)\s*(?:->|\.|::)\s*)?"
                             rf"\b({helper_name})\s*\(")
    new_qwidget_re = re.compile(r"\bnew\s+Q[A-Z]\w+\s*\(")
    accessible_name_re = re.compile(r"\bsetAccessibleName\s*\(")

    code = mask_cpp_non_code("\n".join(lines))
    widget_classes = set(qwidget_subclass_re.findall(code + "\n" + mask_cpp_non_code(declarations)))
    constructors = []
    helpers = {}
    for match in definition.finditer(code):
        owner, method = match.group("owner", "method")
        if owner not in widget_classes:
            continue
        body = cpp_body(code, match.end() - 1)
        if owner == method:
            constructors.append((owner, code.count("\n", 0, match.start()) + 1, body))
        else:
            helpers[(owner, method)] = body

    findings = []
    for owner, line, constructor in constructors:
        called_builders = (helpers.get((owner, helper), "")
                           for receiver, helper in helper_call.findall(constructor)
                           if receiver in ("", "this", owner))
        construction = "\n".join([constructor, *called_builders])
        if new_qwidget_re.search(construction) and not accessible_name_re.search(construction):
            findings.append((
                line,
                "constructor-missing-accessible-names",
                f"{owner}::{owner}() creates child widgets directly or through a UI "
                "builder but calls setAccessibleName() zero times. Add accessible "
                "names for interactive or informational child widgets.",
            ))
    return findings


# ---------------------------------------------------------------------------
# Check 4 -- Custom-painted widget without QAccessibleInterface companion
# ---------------------------------------------------------------------------

def check_custom_painted_widgets(lines: list, path: Path) -> list:
    """Flag custom-painted widgets that ALSO display data (have a value-change
    method).

    Earlier this check fired on any paintEvent override — but src/gui/ has
    many small widgets that paint their own gradient/badge/border purely for
    visual decoration (no data to announce). Annotating each of those with a
    QAccessibleInterface subclass would be ceremony with no a11y payoff.

    Adding the "has at least one data-change setter" precondition narrows
    the scan to widgets that genuinely have screen-reader-relevant content
    (S-meter, spectrum, waterfall, scope, gauge). A decorative widget that
    happens to add `setText` doesn't trip this because setText is not on
    the watched list (see check_value_change_methods()).

    File-level escape hatch: `// a11y-check: skip-file` short-circuits
    this check (and the others) entirely.
    """
    findings = []
    paint_event_re = re.compile(r"\bpaintEvent\s*\(")
    accessible_iface_re = re.compile(r"QAccessibleInterface")
    qwidget_subclass_re = re.compile(
        r"class\s+(\w+)\s*:[^{]*\bQ(?:Widget|Frame|OpenGLWidget|GLWidget)\b"
    )
    # Same watched-name set as check_value_change_methods. A custom-painted
    # widget is "data-carrying" if it defines one of these or has a public
    # setter declaration matching one.
    data_setter_re = re.compile(
        r"\b(setLevel|setDbm|setFrequency|updateFreqLabel|"
        r"updateReadout|updateLabel|updateLevel|updateValue)\s*\("
    )
    full_text = "\n".join(lines)

    if not paint_event_re.search(full_text):
        return findings

    if not data_setter_re.search(full_text):
        # Decorative widget — no data setters, no payoff in a QAccessibleInterface.
        return findings

    widget_classes = [m.group(1) for m in qwidget_subclass_re.finditer(full_text)]
    if not widget_classes:
        return findings

    has_iface_here = bool(accessible_iface_re.search(full_text))
    stem = path.stem
    companion_patterns = [
        path.parent / f"{stem}Accessible.h",
        path.parent / f"{stem}Accessible.cpp",
        path.parent / f"{stem}_accessible.h",
        path.parent / f"{stem}_accessible.cpp",
    ]
    has_companion = any(p.is_file() for p in companion_patterns)

    if has_iface_here or has_companion:
        return findings

    for ln, line in enumerate(lines, 1):
        if paint_event_re.search(line):
            for cls in widget_classes:
                findings.append((
                    ln,
                    "custom-painted-widget-needs-accessible-interface",
                    f"{cls} overrides paintEvent AND exposes data setters, "
                    "but has no QAccessibleInterface subclass in this file "
                    "or a companion *Accessible.h -- screen readers cannot "
                    "read its custom-drawn content. Implement "
                    "QAccessibleInterface returning meaningful "
                    "text(Name)/text(Value) strings, or add "
                    "// TODO(a11y): QAccessibleInterface needed and open a "
                    "follow-up issue tagged 'GUI'. "
                    "(Purely decorative paintEvent? Add "
                    "'// a11y-check: skip-file' anywhere in the file.)",
                ))
            break

    return findings


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

# ---------------------------------------------------------------------------
# Check 5 -- a disabled control whose reason lives only in a tooltip
# ---------------------------------------------------------------------------
#
# #5262 M3a doctrine: a control the radio cannot support is DIMMED WITH A
# REASON, never hidden. The reason has to reach a screen reader, and a tooltip
# does not — Qt exposes accessibleDescription (widgets) and statusTip (actions)
# to accessibility clients, but a tooltip is a mouse affordance.
#
# This is the shape that already regressed twice. #5266 gave the Enforce Private
# IP button a disabled state, a tooltip AND an accessibleDescription; #5299
# replaced the lot with a bare setVisible() four days later. TX Band Settings
# and Inhibit-during-TUNE shipped with setEnabled + setToolTip and no accessible
# channel at all, short of their own acceptance criteria on the day they merged.
# Both are fixed; this stops the third one.
#
# Deliberately narrow: it fires only when a tooltip is set on the SAME OBJECT in
# the same lexical block as a disabling setEnabled, which is the "dimmed with a
# reason" pattern. A tooltip that merely describes a control is not a finding.

# Keep the receiver, including the menuAction() indirection, as its identity.
RECEIVER = r"(\w+(?:\s*->\s*menuAction\s*\(\s*\))?)"
DISABLE_RE = re.compile(RECEIVER + r"\s*->\s*setEnabled\s*\(([^;]*)")
TOOLTIP_RE = re.compile(RECEIVER + r"\s*->\s*setToolTip\s*\(")
ACCESSIBLE_RE = re.compile(RECEIVER + r"\s*->\s*(?:setAccessibleDescription|setStatusTip)\s*\(")
# Mask comments and literals before counting braces; QSS strings often contain
# entire blocks. Preserve newlines so annotations still point at source lines.
CPP_NON_CODE_RE = re.compile(
    r'//[^\n]*|/\*.*?\*/|R"(?P<delimiter>[^ ()\\\t\r\n]{0,16})\(.*?\)(?P=delimiter)"'
    r'|"(?:\\.|[^"\\])*"|(?<![0-9a-fA-F])\'(?:\\.|[^\'\\\n])*\'', re.DOTALL)


def mask_cpp_non_code(text: str) -> str:
    return CPP_NON_CODE_RE.sub(lambda match: re.sub(r"[^\n]", " ", match.group()), text)


def check_disabled_reason_is_accessible(lines: list) -> list:
    findings = []
    code = mask_cpp_non_code("\n".join(lines)).splitlines()
    # A lexical block is deliberately narrower than a function: a reason in
    # another branch (or another function's local variable of the same name)
    # must not suppress this gate. This is a heuristic, not a C++ dataflow pass.
    blocks = [{}]
    window = 12

    def finish(block):
        for name, calls in block.items():
            for tip in calls["tip"]:
                if any(abs(disabled - tip) <= window for disabled in calls["disabled"]) \
                        and not any(abs(accessible - tip) <= window for accessible in calls["accessible"]):
                    findings.append((tip + 1, "a11y-disabled-reason-not-announced",
                        f"`{name}` is disabled and given a tooltip reason, but no "
                        "accessibleDescription (widget) or statusTip (QAction) nearby "
                        "in the same block. Put the reason on the accessible channel "
                        "as well as the tooltip. (#5262 M3a doctrine, #4896)"))

    for i, line in enumerate(code):
        # Process braces in source order, including one-line inline functions.
        for fragment in re.split(r"([{}])", line):
            if fragment == "{":
                blocks.append({})
                continue
            if fragment == "}":
                if len(blocks) > 1:
                    finish(blocks.pop())
                continue
            if re.search(r"//\s*a11y-check\s*:\s*skip-line", lines[i]):
                continue
            for pattern, kind in ((DISABLE_RE, "disabled"), (TOOLTIP_RE, "tip"),
                                  (ACCESSIBLE_RE, "accessible")):
                for match in pattern.finditer(fragment):
                    if kind == "disabled" and re.match(r"\s*true\s*\)", match.group(2)):
                        continue
                    name = re.sub(r"\s+", "", match.group(1))
                    calls = blocks[-1].setdefault(name, {"disabled": [], "tip": [], "accessible": []})
                    calls[kind].append(i)
    for block in blocks:
        finish(block)
    return sorted(findings)


def main() -> None:
    files = collect_files(sys.argv[1:])

    if not files:
        print("a11y-check: no src/gui/ files to check.")
        sys.exit(0)

    total_findings = 0
    file_count = 0

    for path in sorted(files):
        findings = check_file(path)
        if findings:
            file_count += 1
            for (line, title, message) in findings:
                warn(str(path), line, title, message)
                total_findings += 1

    print()
    print("=== AetherSDR accessibility check summary ===")
    print(f"Files scanned      : {len(files)}")
    print(f"Files with findings: {file_count}")
    print(f"Total findings     : {total_findings}")
    if total_findings == 0:
        print("No accessibility issues found.")
    else:
        print(
            "These are warnings only -- the build is not blocked. "
            "Findings appear inline on the PR diff."
        )

    sys.exit(0)


if __name__ == "__main__":
    main()
