#!/usr/bin/env python3
"""Focused request-mapping checks for tools/automation_probe.py."""

import io
import json
import os
import sys
import tempfile
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from threading import Event
from unittest.mock import Mock, patch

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
    mapper = automation_probe.MAPPERS["memory"]
    for action, args in (("Activate", ["0"]), ("ACTIVATE", ["7", "0x40000000"])):
        check(mapper([action, *args]) == {"action": action, "value": " ".join(args)},
              "mixed-case positional recall preserves the index and optional pan")
    check(mapper(["list"]) == {"action": "list", "params": {}}, "memory list needs no arguments")
    for action in ("get", "create", "update", "delete"):
        params = {"id": "store:3", "fields": {"group": "Portland Metro"}}
        check(mapper([action, json.dumps(params)]) == {"action": action, "params": params},
              f"quoted params are preserved for memory {action}")
    for invalid in ("broken", "[]"):
        try:
            mapper(["create", invalid])
        except SystemExit:
            continue
        raise AssertionError("invalid memory params accepted")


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


def test_net_mapping():
    mapper = automation_probe.MAPPERS["net"]
    check(mapper(["list"]) == {"action": "list", "params": {}}, "net list needs no parameters")
    params = {"id": "net-a", "revision": "v1", "fields": {"name": "Tuesday ARES net", "preset": {"mode": "FM"}}}
    check(mapper(["edit", json.dumps(params)]) == {"action": "edit", "params": params},
          "net edit preserves the nested patch and spaces")
    for invalid in ([], ["add", "[]"], ["get", "{"], ["edit", "{}", "extra"]):
        try:
            mapper(invalid)
        except SystemExit:
            continue
        raise AssertionError(f"net mapper accepted {invalid}")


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


def run_cli(plan, bridge, filename=None):
    argv = ["automation_probe.py", "--socket", "unused", "batch", filename or "-"]
    out, err = io.StringIO(), io.StringIO()
    with patch.object(automation_probe, "Bridge", return_value=bridge) as connect, \
            patch.object(sys, "argv", argv), patch.object(sys, "stdin", io.StringIO(plan)), \
            redirect_stdout(out), redirect_stderr(err):
        try:
            automation_probe.main()
        except SystemExit as exc:
            status = exc.code
        else:
            raise AssertionError("batch did not exit")
    return status, out.getvalue(), err.getvalue(), connect.call_count


def test_batch_cli_failures():
    identity = {"ok": True, "build": {"sha": "abc"}}
    action = {"request": {"cmd": "invoke", "target": "example", "action": "click"},
              "expect": {"active": True}}
    later = {"request": {"cmd": "grab", "target": "example"}}
    plan = json.dumps([action, later])
    bridge = Mock()
    bridge.request.side_effect = [identity, {"ok": True, "active": False}, {"ok": True}]
    status, out, _, connections = run_cli(plan, bridge)
    check(status == 1 and connections == 1, out)
    check([call.args[0]["cmd"] for call in bridge.request.call_args_list] == ["ping", "invoke"],
          "a mismatched action must run once and stop the batch")
    check(json.loads(out) == {"ok": False, "buildSha": "abc", "passed": 0, "artifacts": [],
                             "step": 1, "cmd": "invoke", "error": "expectation failed",
                             "field": "active", "expected": True, "actual": False}, out)

    for reply in ({"ok": False, "error": "refused", "build": identity["build"]},
                  {"ok": True}, {"ok": True, "build": None},
                  {"ok": True, "build": {"sha": "  "}}, {"ok": True, "build": {"sha": 1}}):
        bridge = Mock()
        bridge.request.return_value = reply
        status, out, _, _ = run_cli(plan, bridge)
        result = json.loads(out)
        check(status == 1 and result["step"] == 0 and result["cmd"] == "ping"
              and bridge.request.call_count == 1, out)

    for invalid in ({"cmd": "log", "action": "subscribe"}, {"cmd": "log", "args": "subscribe"},
                    {"cmd": "ping", "token": "unused"}, {"cmd": "grab", "target": "a", "path": 7},
                    {"cmd": "invoke", "value": float("nan")}, {}):
        status, out, err, connections = run_cli(json.dumps([action, {"request": invalid}]), Mock())
        check(status == 2 and "step 2" in err and not out and not connections, err)
    for number in ("1e400", "NaN", "-Infinity"):
        invalid = '[{"request":{"cmd":"ping"},"expect":{"count":' + number + '}}]'
        status, out, err, connections = run_cli(invalid, Mock())
        check(status == 2 and not out and not connections, err)


def test_capture_destinations():
    with tempfile.TemporaryDirectory() as tmp:
        first = {"cmd": "grab", "target": "example"}
        steps = [first, first, {"cmd": "grab", "args": "pan-visible 1"},
                 {"cmd": "audioCapture", "action": "read", "path": "sound.json"},
                 {"cmd": "grab", "args": "example relative.png"},
                 {"cmd": "audioCapture", "args": "read proof with spaces.json"}]
        plan = Path(tmp) / "proof.json"
        plan.write_text(json.dumps([{"request": req} for req in steps]), encoding="utf-8")
        bridge = Mock()
        saved = []

        def capture(req, timeout_seconds):
            if req["cmd"] == "ping":
                return {"ok": True, "build": {"sha": "abc"}}
            saved.append(req)
            return {"ok": True, "path": req["path"]}

        bridge.request.side_effect = capture
        with patch("tempfile.gettempdir", return_value=tmp):
            status, out, _, connections = run_cli("", bridge, str(plan))
        check(status == 0 and connections == 1, out)
        paths = json.loads(out)["artifacts"]
        check(len(set(paths)) == 6 and all(os.path.isabs(p) for p in paths), out)
        check(saved[2]["target"] == "pan-visible" and saved[2]["selector"] == "1", str(saved))
        check(paths[-3:] == [os.path.abspath(p) for p in ("sound.json", "relative.png",
                                                          "proof with spaces.json")], out)
        duplicate = [{"request": {"cmd": "grab", "args": "example relative.png"}},
                     {"request": dict(first, path="./relative.png")}]
        status, _, err, connections = run_cli(json.dumps(duplicate), Mock())
        check(status == 2 and "step 2" in err and not connections, err)


def test_interrupt_during_request():
    # Interrupt the client wait while the worker is still inside the transport.
    from queue import Empty, SimpleQueue

    started, release, closed = Event(), Event(), Event()
    bridge = Mock()
    bridge.close.side_effect = closed.set

    def stalled(req, timeout_seconds):
        started.set()
        release.wait(3)
        return {"ok": True}

    def interrupt(timeout):
        check(started.wait(2), "worker never started")
        check(0 < timeout <= 0.1, "a Windows interrupt can be deferred for the whole queue wait")
        if replies.get.call_count == 1:
            raise Empty
        raise KeyboardInterrupt

    bridge.request.side_effect = stalled
    replies = Mock()
    replies.get.side_effect = interrupt
    try:
        with patch("automation_batch.SimpleQueue", side_effect=[SimpleQueue(), replies]):
            status, _, _, _ = run_cli('[{"request":{"cmd":"whoami"}}]', bridge)
        check(status == 130 and not closed.is_set(), "interrupt waited for the stalled worker")
    finally:
        release.set()
    check(closed.wait(2), "released worker did not close its connection")
    bridge.request.assert_called_once()


if __name__ == "__main__":
    test_drag_at_mapping()
    test_memory_mapping()
    test_audio_capture_mapping()
    test_net_mapping()
    test_token_attachment()
    test_batch()
    test_batch_cli_failures()
    test_capture_destinations()
    test_interrupt_during_request()
    print("automation probe request-mapping checks passed")
