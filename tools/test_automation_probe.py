#!/usr/bin/env python3
"""Focused request-mapping checks for tools/automation_probe.py."""

import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import automation_probe  # noqa: E402
from automation_batch import batch_connection, mismatch, run_batch, validate_plan


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def test_drag_at_mapping():
    request = automation_probe.MAPPERS["dragAt"](
        ["SpectrumWidget", "1550", "250", "0", "400", "control"])
    check(request == {
        "target": "SpectrumWidget",
        "value": "1550 250 0 400 control",
    }, f"unexpected dragAt mapping: {request}")


def test_memory_mapping():
    request = automation_probe.MAPPERS["memory"](["activate", "7", "0x40000000"])
    check(request == {
        "action": "activate",
        "value": "7 0x40000000",
    }, f"unexpected memory mapping: {request}")


def test_audio_capture_mapping():
    mapper = automation_probe.MAPPERS["audioCapture"]
    check(mapper([]) == {"action": "status"},
          "audioCapture defaults to a status request")
    check(mapper(["probeNr2Stereo"]) == {"action": "probeNr2Stereo"},
          "legacy probeNr2Stereo stays a no-option action")
    check(mapper(["probeDspStereo", "all", "strict"]) == {
        "action": "probeDspStereo", "value": "all strict",
    }, "legacy all strict probe forwards unchanged")
    check(mapper(["probeDspStereo", "RN2", "rate=Native48k",
                  "output=ProcessedMono", "blocks=480,960"]) == {
        "action": "probeDspStereo",
        "value": "RN2 rate=Native48k output=ProcessedMono blocks=480,960",
    }, "RN2 key=value options forward unchanged")
    check(mapper(["read", "/tmp/aether-audio.json"]) == {
        "action": "read", "path": "/tmp/aether-audio.json",
    }, "audioCapture read retains its JSON path field")


def test_token_attachment():
    captured = {}
    bridge = automation_probe.Bridge.__new__(automation_probe.Bridge)

    def fake_request_line(text, timeout_seconds=None):
        captured.update(json.loads(text))
        captured["timeout"] = timeout_seconds
        return {"ok": True}

    bridge.request_line = fake_request_line
    old_token = os.environ.get("AETHER_MCP_TOKEN")
    os.environ["AETHER_MCP_TOKEN"] = "test-token"
    try:
        response = bridge.request({"cmd": "verbs"}, timeout_seconds=3)
    finally:
        if old_token is None:
            os.environ.pop("AETHER_MCP_TOKEN", None)
        else:
            os.environ["AETHER_MCP_TOKEN"] = old_token

    check(response == {"ok": True}, f"unexpected bridge response: {response}")
    check(captured.get("token") == "test-token", f"token not attached: {captured}")
    check(captured.get("timeout") == 3, f"timeout not forwarded: {captured}")


def test_batch():
    from unittest.mock import Mock
    from threading import Event

    identity = {"ok": True, "build": {"sha": "abc"}}
    steps = validate_plan([
        {"request": {"cmd": "invoke", "target": "example", "action": "click"}},
        {"request": {"cmd": "get", "model": "radio"}, "expect": {"radio.ready": True}, "wait_ms": 300},
        {"request": {"cmd": "grab", "target": "example"}},
    ])
    bridge = Mock()
    bridge.request.side_effect = [identity, {"ok": True}, {"ok": True, "radio": {"ready": False}},
                                  {"ok": True, "radio": {"ready": True}}, {"ok": True, "path": "a.png"}]
    connect = Mock(return_value=bridge)
    with batch_connection(connect) as request:
        verdict = run_batch(steps, request)
    check(verdict == {"ok": True, "buildSha": "abc", "passed": 3, "artifacts": ["a.png"]}, str(verdict))
    connect.assert_called_once()
    bridge.close.assert_called_once()
    commands = [call.args[0]["cmd"] for call in bridge.request.call_args_list]
    check(commands == ["ping", "invoke", "get", "get", "grab"], str(commands))

    for req in ({"cmd": "invoke"}, {"cmd": "get", "model": "eqstats", "property": "reset"},
                {"cmd": "get", "args": "panstats reset"}):
        try:
            validate_plan([steps[0], {"request": req, "expect": {"ok": True}, "wait_ms": 5}])
        except ValueError as exc:
            check("step 2" in str(exc), str(exc))
        else:
            raise AssertionError(f"accepted polling request {req}")
    check(mismatch({}, {"a": None})["missing"], "missing field matched null")
    check(mismatch({"a": 1}, {"a": True}) is not None, "number matched boolean")

    bridge.request.side_effect = [identity, {"ok": False, "error": "disabled"}]
    with batch_connection(connect) as request:
        verdict = run_batch(steps, request)
    check(not verdict["ok"] and verdict["step"] == 1 and verdict["error"] == "disabled", str(verdict))

    unblock = Event()
    def stalled_request(req, timeout_seconds):
        if req["cmd"] == "ping":
            return identity
        unblock.wait(3)
        return {"ok": True}

    bridge.request.side_effect = stalled_request
    try:
        with batch_connection(connect) as request:
            verdict = run_batch([{"request": {"cmd": "whoami"}, "expect": {"ok": True}, "wait_ms": 25}], request)
        check(not verdict["ok"] and verdict["step"] == 1, "stalled transport escaped the deadline")
    finally:
        unblock.set()


if __name__ == "__main__":
    test_drag_at_mapping()
    test_memory_mapping()
    test_audio_capture_mapping()
    test_token_attachment()
    test_batch()
    print("automation probe request-mapping checks passed")
