"""C++ source views shared by the transmit review checks."""

from dataclasses import dataclass
from pathlib import Path
import re


CPP_SUFFIXES = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".inl", ".mm"}
SOURCE_TOKEN = re.compile(
    r"//(?:\\\r?\n|[^\n])*|/\*.*?(?:\*/|\Z)"
    r'|(?:u8|[uUL])?R"(?P<delimiter>[^ ()\\\s]{0,16})\((?P<raw>.*?)\)(?P=delimiter)"'
    r'|(?:u8|[uUL])?"(?P<string>(?:\\(?:\r?\n|.)|[^"\\\n])*)"'
    r"|(?<![\w'])(?:u8|[uUL])?'(?:\\.|[^'\\\n])*'",
    re.DOTALL,
)


@dataclass(frozen=True)
class StringLiteral:
    start: int
    end: int
    text: str


def source_files(root):
    return sorted(path for path in (root / "src").rglob("*")
                  if path.suffix in CPP_SUFFIXES and path.is_file())


def cpp_source(text):
    """Return code with comments and literals masked, plus string literal spans."""
    pieces = []
    literals = []
    end = 0
    for match in SOURCE_TOKEN.finditer(text):
        pieces.append(text[end:match.start()])
        pieces.append(re.sub(r"[^\n]", " ", match.group()))
        raw, string = match.group("raw", "string")
        if raw is not None or string is not None:
            literal = raw if raw is not None else re.sub(r"\\\r?\n", "", string)
            literals.append(StringLiteral(match.start(), match.end(), literal))
        end = match.end()
    pieces.append(text[end:])
    return "".join(pieces), literals


def closing_delimiter(code, start, opening, closing):
    depth = 1
    for offset in range(start + 1, len(code)):
        if code[offset] == opening:
            depth += 1
        elif code[offset] == closing:
            depth -= 1
            if depth == 0:
                return offset
    raise ValueError(f"unclosed {opening} in C++ declaration")
