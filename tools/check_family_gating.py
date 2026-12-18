#!/usr/bin/env python3
"""Freeze direct radio-family checks and concrete backend downcasts above the seam.

This lexical check covers conventional family names, literal comparisons and
concrete types declared as IRadioBackend subclasses. It does not infer the
values of variables or resolve C++ aliases.
"""

import re
from collections import Counter
from pathlib import Path


REPO = Path(__file__).resolve().parent.parent
SOURCE = REPO / "src"
BACKENDS = SOURCE / "core" / "backends"
SOURCE_SUFFIXES = {".h", ".hh", ".hpp", ".inl", ".cpp", ".cc", ".cxx", ".mm"}
RADIO_TAGS = {"flex", "icom", "hl2", "anan", "sim", "rtl", "aetherd"}

# Receiver names are part of the expression, so a rename requires review.
# Keep routing exceptions visible until the corresponding code moves.
BASELINE = {
    # Discovery target validation and certification routing still name radio families.
    "src/core/AutomationServer.cpp": (
        'family!=QLatin1String("flex")',
        'family!=QLatin1String("hl2")',
        'family!=QLatin1String("icom")',
    ),
    "src/core/DroopCalibration.h": (
        'caps.family==QLatin1String("anan")',
    ),
    "src/core/RadioCertification.cpp": (
        'm_radio->family().compare(QStringLiteral("hl2"),Qt::CaseInsensitive)',
        'm_radio->family()==QLatin1String("icom")',
        'usesFlexCommandPlane()',
    ),
    # Legacy settings and memory scope identities use literal device namespaces.
    "src/core/RadioSettingsIdentity.h": (
        'family==QLatin1String("rtl")',
    ),
    "src/core/RadioStateMemory.cpp": (
        'scope.family()!=QLatin1String("rtl")',
        'scope.family()!=QLatin1String("rtl")',
    ),
    "src/core/RtlDeviceSettings.cpp": (
        'm_scope.family()==QLatin1String("rtl")',
    ),
    "src/core/RtlSliceSettings.cpp": (
        'm_scope.family()!=QLatin1String("rtl")',
        'm_scope.family()!=QLatin1String("rtl")',
        'm_scope.family()!=QLatin1String("rtl")',
    ),
    # Existing Icom TCI status and unkey timing compatibility.
    "src/core/TciProtocol.cpp": (
        'family!=QLatin1String("icom")',
    ),
    "src/core/TciServer.cpp": (
        'm_model->family()==QLatin1String("icom")',
        'm_model->family()!=QLatin1String("icom")',
    ),
    # Connection and presentation code still uses concrete radio identity.
    "src/gui/ConnectionPanel.cpp": (
        'info.family.compare(QLatin1String("flex"),Qt::CaseInsensitive)',
    ),
    "src/gui/ExperimentalRadioSupport.h": (
        'family.trimmed().compare(QLatin1String("icom"),Qt::CaseInsensitive)',
    ),
    "src/gui/MainWindow.cpp": (
        'family==QLatin1String("flex")',
        'dynamic_cast<SimBackend*>',
        'dynamic_cast<hl2::Hl2Backend*>',
        'dynamic_cast<SimBackend*>',
        'usesFlexCommandPlane()',
    ),
    "src/gui/MainWindow_DspApplets.cpp": (
        'usesFlexCommandPlane()',
        'usesFlexCommandPlane()',
        'usesFlexCommandPlane()',
    ),
    "src/gui/MainWindow_Nets.cpp": (
        'usesFlexCommandPlane()',
    ),
    "src/gui/MainWindow_Session.cpp": (
        'family.compare(QLatin1String("icom"),Qt::CaseInsensitive)',
        'dynamic_cast<SimBackend*>',
    ),
    "src/gui/MainWindow_Wiring.cpp": (
        'usesFlexCommandPlane()',
    ),
    "src/gui/MemoryDialog.cpp": (
        'capabilities.family==QLatin1String("icom")',
    ),
    "src/gui/PskReporterMapDialog.cpp": (
        'usesFlexCommandPlane()',
    ),
    "src/gui/RadioSetupDialog.cpp": (
        'backend->capabilities().family==QLatin1String("anan")',
    ),
    "src/gui/RfGainRestore.h": (
        'family!=u"hl2"',
        'family!=u"anan"',
    ),
    "src/gui/RxApplet.cpp": (
        'scope.family()!=QLatin1String("icom")',
    ),
    "src/gui/SpectrumOverlayMenu.cpp": (
        'm_radioFamily.compare(QLatin1String("icom"),Qt::CaseInsensitive)',
    ),
    # Existing backend selection, settings identity and vendor object wiring.
    "src/models/RadioModel.cpp": (
        'family.compare(QLatin1String("aetherd"),Qt::CaseInsensitive)',
        'family.compare(QLatin1String("anan"),Qt::CaseInsensitive)',
        'family.compare(QLatin1String("icom"),Qt::CaseInsensitive)',
        'family.compare(QLatin1String("hl2"),Qt::CaseInsensitive)',
        'family.compare(QLatin1String("anan"),Qt::CaseInsensitive)',
        'family.compare(QLatin1String("icom"),Qt::CaseInsensitive)',
        'family.compare(QLatin1String("sim"),Qt::CaseInsensitive)',
        'family.compare(QLatin1String("rtl"),Qt::CaseInsensitive)',
        'm_family==QLatin1String("rtl")',
        'm_family!=QLatin1String("flex")',
        'dynamic_cast<FlexBackend*>',
        'dynamic_cast<SimBackend*>',
        'dynamic_cast<FlexBackend*>',
        'dynamic_cast<SimBackend*>',
        'usesFlexCommandPlane()',
    ),
    "src/models/RadioModel.h": (
        'm_family==QLatin1String("rtl")',
        'm_family==QLatin1String("flex")',
    ),
}

CPP_LITERALS_AND_COMMENTS = re.compile(
    r'//(?:\\\n|[^\n])*|/\*[\s\S]*?\*/'
    r'|(?:u8|[uUL])?R"(?P<delimiter>[^()\\\s]{0,16})\([\s\S]*?\)(?P=delimiter)"'
    r'|(?:u8|[uUL])?"(?:\\[\s\S]|[^"\\])*"'
    r"|(?<![\w'])'(?:\\[\s\S]|[^'\\\n])*'"
)
STRING = r'(?:u8|[uUL])?"(?P<tag>[A-Za-z0-9]+)"(?:_s|_L1)?'
IS_FAMILY_STRING = re.compile(STRING)
STRING_WRAPPER = r"(?:QLatin1String(?:View)?|QL1S|QString(?:Literal|View|::from(?:Latin1|Utf8))?)"
TAG = (
    r'(?:u8|[uUL])?"(?i:' + "|".join(sorted(RADIO_TAGS)) + r')"'
    r"(?:_s|_L1)?"
)
TAG_LITERAL = re.compile(TAG)
TAG_VALUE = rf"(?:{STRING_WRAPPER}\s*\(\s*{TAG}\s*\)|{TAG})"
CALL = r"(?:\s*\(\s*\))?"
MEMBER = r"\s*(?:\.|->)\s*"
FAMILY = (
    rf"\b(?:[A-Za-z_]\w*{CALL}{MEMBER})*"
    rf"(?:family|m_family|(?:m_)?(?:radio|backend|connected)Family){CALL}"
    rf"(?:\s*\.\s*(?:trimmed|toLower|toUpper|toCaseFolded)\s*\(\s*\))*"
)
COMPARISON = re.compile(
    rf"{FAMILY}\s*(?:==|!=)\s*{TAG_VALUE}"
    rf"|{TAG_VALUE}\s*(?:==|!=)\s*{FAMILY}"
    rf"|{FAMILY}\s*\.\s*(?:compare|startsWith|endsWith|contains)\s*\(\s*{TAG_VALUE}"
    rf"\s*(?:,\s*Qt\s*::\s*Case(?:Sensitive|Insensitive)\s*)?\)"
)
LEGACY_PLANE = re.compile(
    r"(?<![:\w])usesFlexCommandPlane\s*\(\s*\)(?!\s*const\b)"
)
BACKEND_CLASS = re.compile(
    r"\b(?:class|struct)\s+([A-Za-z_]\w*)(?:\s+final)?\s*:"
    r"\s*public\s+(?:AetherSDR::)?IRadioBackend\b"
)


def keep_code(match):
    """Keep radio literals and preserve line offsets when masking everything else."""
    value = match.group()
    literal = IS_FAMILY_STRING.fullmatch(value)
    if literal and literal["tag"].lower() in RADIO_TAGS:
        return value
    if value.startswith(("//", "/*")):
        return re.sub(r"[^\n]", " ", value)
    return re.sub(r"[^\n]", "#", value)


def code_only(text):
    return CPP_LITERALS_AND_COMMENTS.sub(keep_code, text)


def concrete_backend_casts(headers):
    classes = {
        name
        for path in headers
        for name in BACKEND_CLASS.findall(code_only(path.read_text(encoding="utf-8")))
    }
    if not classes:
        raise ValueError("no IRadioBackend subclasses found")
    target = "|".join(sorted(classes))
    return re.compile(
        rf"\b(?:dynamic|static|qobject)_cast\s*<\s*(?:const\s+)?"
        rf"(?:::)?(?:[A-Za-z_]\w*\s*::\s*)*(?:{target})\b"
        rf"\s*(?:const\s*)?(?:[*&]\s*)?>"
    )


def findings(text, backend_casts):
    matchers = []
    if TAG_LITERAL.search(text):
        matchers.append(COMPARISON)
    if "_cast" in text:
        matchers.append(backend_casts)
    if "usesFlexCommandPlane" in text:
        matchers.append(LEGACY_PLANE)
    if not matchers:
        return
    code = code_only(text)
    for matcher in matchers:
        for match in matcher.finditer(code):
            yield code.count("\n", 0, match.start()) + 1, re.sub(r"\s+", "", match.group())


def unused_slots(baseline, observed):
    for file, expressions in baseline.items():
        unused = Counter(expressions) - Counter(observed.get(file, ()))
        for expression in unused.elements():
            yield file, expression


def main():
    try:
        backend_casts = concrete_backend_casts(BACKENDS.rglob("*.h"))
        paths = sorted(
            path for path in SOURCE.rglob("*")
            if path.suffix in SOURCE_SUFFIXES and path.is_file()
            and not path.is_relative_to(BACKENDS)
        )
        scanned_roots = {path.relative_to(SOURCE).parts[0] for path in paths}
        missing = {"core", "models", "gui", "aetherd"} - scanned_roots
        if missing:
            raise ValueError("above-seam source directories missing or empty: " + ", ".join(sorted(missing)))
        errors = 0
        observed = {}
        for path in paths:
            file = path.relative_to(REPO).as_posix()
            allowed = Counter(BASELINE.get(file, ()))
            for line, expression in findings(path.read_text(encoding="utf-8"), backend_casts):
                observed.setdefault(file, []).append(expression)
                known = allowed[expression] > 0
                allowed[expression] -= 1
                errors += not known
                severity = "warning" if known else "error"
                print(f"::{severity} file={file},line={line},title=Radio family gating::{expression}")
        for file, expression in unused_slots(BASELINE, observed):
            print(f"::notice file={file},title=Unused family baseline::Remove unused entry: {expression}")
    except (OSError, ValueError) as exc:
        print(f"::error title=Radio family gating::{exc}")
        return 1
    print(f"Scanned {len(paths)} above-seam files. New family-gating expressions: {errors}.")
    return int(bool(errors))


if __name__ == "__main__":
    raise SystemExit(main())
