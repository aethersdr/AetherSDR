#!/usr/bin/env python3
"""Report unnamed controls in the current AetherSDR window tree."""

import argparse
import json
from pathlib import Path
import sys

from automation_probe import Bridge, discover_socket


def audit_tree(reply):
    """Summarize the effective Qt name checks reported by the bridge."""
    if not reply.get("ok"):
        raise ValueError(reply.get("error", "The bridge could not read the widget tree"))
    if reply.get("accessibilityAudit") is not True:
        raise ValueError("This AetherSDR build lacks the accessibility audit option")

    report = {"audited": 0, "missing": []}

    def walk(nodes, ancestors=()):
        for index, node in enumerate(nodes):
            kind = node["class"].rsplit("::", 1)[-1]
            name = node.get("objectName")
            locator = f"{kind}#{name}" if name else f"{kind}[{index}]"
            path = (*ancestors, locator)
            if node.get("visible") and "accessibilityNamed" in node:
                report["audited"] += 1
                if not node["accessibilityNamed"]:
                    report["missing"].append({
                        "path": "/".join(path),
                        "enabled": node["enabled"],
                    })
            walk(node.get("children", []), path)

    walk(reply["roots"])
    return report


def run_audit(socket_path=None, json_path=None):
    try:
        socket_path = socket_path or discover_socket()
        if not socket_path:
            raise ValueError("No agent automation bridge found. Start AetherSDR with AETHER_AUTOMATION=1")
        bridge = Bridge(socket_path)
        try:
            report = audit_tree(bridge.request({"cmd": "dumpTree", "action": "accessibility"},
                                               timeout_seconds=15))
        finally:
            bridge.close()
        if json_path:
            Path(json_path).write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    except (OSError, ValueError) as error:
        print(f"Accessibility audit failed. {error}", file=sys.stderr)
        return 2

    print(f"Audited {report['audited']} visible controls. {len(report['missing'])} have no accessible name.")
    for item in report["missing"]:
        state = "" if item["enabled"] else " (disabled)"
        print(f"  {item['path']}{state}")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--socket", help="override the agent automation bridge socket path")
    parser.add_argument("--json", metavar="FILE", help="write the summary and findings to FILE")
    args = parser.parse_args()
    return run_audit(args.socket, args.json)


if __name__ == "__main__":
    sys.exit(main())
