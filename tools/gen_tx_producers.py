#!/usr/bin/env python3
"""Generate the review manifest for callers of the transmit authority seam."""

import argparse
import json
from pathlib import Path
import re
import sys

from tx_review_source import closing_delimiter, cpp_source, source_files


REPO = Path(__file__).resolve().parent.parent
OUTPUT = "docs/architecture/tx-producers.json"
RADIO = "src/models/RadioModel.h"
CONTROLLER = "src/models/TxController.h"
COORDINATOR = "src/core/TxCoordinator.h"
# Keying intent whose declaration carries no producer, request or input.
INTENT_VERBS = {"requestVoxEnable", "setVoxEnable", "beginLocalTxActivity"}
# A helper can invoke a setter through a pointer without spelling the verb
# at the call site. Keep its caller visible to reviewers.
MODEL_MEMBER = re.compile(r"&\s*(?:::\s*)?(?:AetherSDR\s*::\s*)?"
                          r"(?:RadioModel|TransmitModel)\s*::\s*(\w+)")
ROLE = re.compile(r"\bTxCoordinator\s*::\s*(?:Producer|Request|Input|Operation)\b")
# A callback receiving media authority is a producer binding. Ordinary
# downstream packet consumers also take Context, but never publish it.
MEDIA_SINK = re.compile(r"\bfunction\s*<[^>]*\bTxCoordinator\s*::\s*Context\b")
OWNERSHIP_TYPE = re.compile(r"\bTxCoordinator\s*::\s*(?:Producer|Request|Input)\b")
ACCESS = re.compile(r"(?m)^[ \t]*(public(?:[ \t]+slots)?|protected(?:[ \t]+slots)?|"
                    r"private(?:[ \t]+slots)?|signals|Q_SIGNALS)\s*:")
METHOD = re.compile(r"(?m)^[ \t]*(?P<result>(?:(?:\[\[[^\]]+\]\]|[\w:<>,*&]+)[ \t]+)+)"
                    r"(?P<name>[A-Za-z_]\w*)\s*\(")
ACTIVITY_USE = re.compile(r"\b(?:TxActivity|Activity)\s*::\s*([A-Za-z_]\w*)")
PRODUCER_DECLARATION = re.compile(r"\bTxCoordinator\s*::\s*Producer\b\s*(?:const\s+)?[&*]*\s*([A-Za-z_]\w*)")
INPUT_DECLARATION = re.compile(r"\b(?:TxCoordinator\s*::\s*(?:Request|Input)|TxController\s*::\s*Input)"
                               r"\b\s*(?:const\s+)?[&*]*\s*([A-Za-z_]\w*)")
CONTROLLER_INPUT_DECLARATION = re.compile(r"\bTxController\s*::\s*Input\b\s*(?:const\s+)?[&*]*\s*([A-Za-z_]\w*)")
CONSTRUCT_CONTROLLER = re.compile(r"\b(?:make_shared|make_unique)\s*<\s*(?:AetherSDR::)?TxController\s*>\s*\("
                                  r"|\bTxController\s+\w+\s*[({]")


def public_methods(code, class_name):
    """Yield the name, return type and arguments of public class declarations."""
    declaration = re.search(rf"\bclass\s+{class_name}\b[^;{{]*\{{", code)
    if not declaration:
        raise ValueError(f"could not find the {class_name} declaration")
    start = declaration.end() - 1
    body = code[start + 1:closing_delimiter(code, start, "{", "}")]
    # Remove nested classes and inline bodies, retaining the surrounding declaration.
    pieces = []
    offset = 0
    while (opening := body.find("{", offset)) >= 0:
        pieces.append(body[offset:opening])
        finish = closing_delimiter(body, opening, "{", "}") + 1
        pieces.append(re.sub(r"[^\n]", " ", body[opening:finish]))
        offset = finish
    pieces.append(body[offset:])
    sections = ACCESS.split("".join(pieces))
    for name, public in zip(sections[1::2], sections[2::2]):
        if not name.startswith("public"):
            continue
        for match in METHOD.finditer(public):
            start = match.end() - 1
            arguments = public[start + 1:closing_delimiter(public, start, "(", ")")]
            yield match.group("name"), match.group("result"), arguments


def vocabulary(get_code):
    enum = re.search(r"\benum\s+class\s+Activity\b[^;{]*\{([^}]*)\}", get_code(COORDINATOR))
    if not enum:
        raise ValueError("could not find TxCoordinator::Activity")
    activities = {name for name in re.findall(r"(?:^|,)\s*([A-Za-z_]\w*)", enum[1])}

    creators = set()
    verbs = set(INTENT_VERBS)
    for name, result, _ in public_methods(get_code(COORDINATOR), "TxCoordinator"):
        if re.search(r"\b(?:Producer|Request)\b", result):
            creators.add(name)
    for name, result, args in public_methods(get_code(RADIO), "RadioModel"):
        if OWNERSHIP_TYPE.search(result):
            creators.add(name)
        elif ROLE.search(args) or MEDIA_SINK.search(args):
            verbs.add(name)
    for name, result, _ in public_methods(get_code(CONTROLLER), "TxController"):
        if name == "current":  # Reads the established input.
            continue
        if OWNERSHIP_TYPE.search(result) or re.search(r"\bInput\b|<\s*TxController\s*>", result):
            creators.add(name)
    input_verbs = {name for name, _, _ in public_methods(get_code(CONTROLLER), "Input")
                   if name not in {"valid", "belongsTo", "active", "request", "media", "derive"}}
    if (not activities or not creators or not input_verbs
            or not verbs - INTENT_VERBS):
        raise ValueError("the transmit source vocabulary is incomplete")
    return activities, creators, verbs, input_verbs


def call_pattern(names):
    return re.compile(r"\b(" + "|".join(re.escape(name) for name in sorted(names)) + r")\s*\(")


def receiver_calls(code, declarations, methods):
    receivers = set(declarations)
    if not receivers or not methods:
        return set()
    expression = r"\b(?:" + "|".join(re.escape(name) for name in sorted(receivers)) + r")\s*(?:\.|->)\s*"
    return {match[1] for match in re.finditer(expression + call_pattern(methods).pattern, code)}


def chained_calls(code, factories, methods):
    """Return methods called directly on a factory's result, as in capture(...).start()."""
    chained = re.compile(r"\s*\.\s*" + call_pattern(methods).pattern)
    results = (closing_delimiter(code, match.end() - 1, "(", ")") + 1
               for match in call_pattern(factories).finditer(code))
    return {call[1] for end in results if (call := chained.match(code, end))}


def make_manifest(paths, get_code):
    activities, creators, verbs, input_verbs = vocabulary(get_code)
    creator_pattern = call_pattern(creators)
    verb_pattern = call_pattern(verbs)
    path_set = set(paths)
    rows = []
    for path in sorted(path_set - {RADIO, CONTROLLER, COORDINATOR, "src/models/TransmitModel.h"}):
        source = get_code(path)
        sibling = Path(path).with_suffix(".h").as_posix()
        declaration_code = source + (get_code(sibling) if sibling != path and sibling in path_set else "")
        calls = {match[1] for match in verb_pattern.finditer(source)
                 if not re.search(r"\b(?:RadioModel|TransmitModel)\s*::\s*$", source[max(0, match.start() - 60):match.start()])}
        calls.update(verbs.intersection(MODEL_MEMBER.findall(source)))
        captures = {match[1] for match in creator_pattern.finditer(source)
                    if match[1] != "capture" or re.search(r"\bTxController\b", declaration_code)}
        if CONSTRUCT_CONTROLLER.search(source):
            captures.add("TxController constructor")
        if receiver_calls(source, PRODUCER_DECLARATION.findall(declaration_code), {"request"}):
            captures.add("TxCoordinator::Producer::request")
        if receiver_calls(source, INPUT_DECLARATION.findall(declaration_code), {"derive"}):
            captures.add("derive TX input")
        input_calls = receiver_calls(source, CONTROLLER_INPUT_DECLARATION.findall(declaration_code), input_verbs)
        if re.search(r"\bTxController\b", declaration_code):
            # current() creates nothing, but its result can be keyed or stopped too.
            input_calls |= chained_calls(source, creators | {"current"}, input_verbs)
        calls.update(f"TxController::Input::{verb}" for verb in input_calls)
        if captures or calls:
            rows.append({"path": path, "creates": sorted(captures), "calls": sorted(calls),
                         "activities": sorted(activities.intersection(ACTIVITY_USE.findall(source)))})

    return {
        "generated_by": "tools/gen_tx_producers.py",
        "activity_enum": sorted(activities),
        "producer_api": sorted(verbs),
        "controller_input_api": sorted(input_verbs),
        "producers": rows,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="fail if the committed manifest is stale")
    args = parser.parse_args()
    try:
        codes = {path.relative_to(REPO).as_posix(): cpp_source(path.read_text(encoding="utf-8"))[0]
                 for path in source_files(REPO)}
        expected = json.dumps(make_manifest(codes, codes.__getitem__), indent=2) + "\n"
        output = REPO / OUTPUT
        if not args.check:
            output.write_text(expected, encoding="utf-8", newline="\n")
        elif not output.is_file() or output.read_text(encoding="utf-8") != expected:
            print(f"{OUTPUT} is stale. Run python tools/gen_tx_producers.py.", file=sys.stderr)
            return 1
    except (KeyError, OSError, ValueError) as error:
        print(f"Could not generate the TX producer manifest. {error}", file=sys.stderr)
        return 2
    print(f"TX producer manifest {'matches the source' if args.check else 'generated'}.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
