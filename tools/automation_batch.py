"""Run an ordered JSON proof plan over a single automation bridge connection."""

import json
import os
import secrets
import sys
import tempfile
import time
from contextlib import closing, contextmanager
from queue import Empty, SimpleQueue
from threading import Thread

PAN_TARGETS = ("pan", "pan-visible", "pan-composite")


def capture_request(req):
    """Expand positional captures before sending absolute paths, which may contain spaces."""
    req = req.copy()
    if "args" in req:
        if not isinstance(req["args"], str):
            raise ValueError("capture args must be a string")
        if set(req) != {"cmd", "args"}:
            raise ValueError("use either positional capture args or named fields")
        args = req.pop("args").strip()
        first, _, rest = args.partition(" ")
        if req["cmd"] == "grab":
            req["target"] = first
            if first in PAN_TARGETS:
                req["selector"], _, rest = rest.strip().partition(" ")
            if rest:
                req["path"] = rest.strip()
        else:
            req["action"] = first
            if rest:
                req["value"] = rest.strip()

    if req["cmd"] == "grab":
        if not isinstance(req.get("target"), str) or not req["target"].strip():
            raise ValueError("grab needs a target")
        if req["target"] in PAN_TARGETS:
            selector = req.get("selector")
            if not isinstance(selector, str) or not selector.isdecimal():
                raise ValueError("pan grab needs a non-negative index as a string")
    elif str(req.get("action", "")).strip().lower() == "read" and "value" in req:
        if "path" in req:
            raise ValueError("audioCapture read takes a single output path")
        req["path"] = req.pop("value")

    if "path" in req:
        path = req["path"]
        if not isinstance(path, str) or not path.strip() or "\x00" in path:
            raise ValueError("capture path must be a nonempty string")
        if req["cmd"] == "audioCapture":
            path = path.strip()
        req["path"] = os.path.abspath(path)
    return req


def validate_step(step):
    if not isinstance(step, dict) or set(step) - {"request", "expect", "wait_ms"}:
        raise ValueError("expected a step with request, optional expect and wait_ms")
    req = step.get("request")
    cmd = req.get("cmd") if isinstance(req, dict) else None
    if not isinstance(cmd, str) or not cmd or cmd != cmd.strip():
        raise ValueError("request needs a bridge cmd")
    if "token" in req:
        raise ValueError("provide the access token through AETHER_MCP_TOKEN")
    # json.load accepts NaN and infinities, including overflow from a finite literal.
    json.dumps(step, allow_nan=False)
    if cmd.lower() == "log":
        action = str(req.get("action", "")).strip().lower()
        words = str(req.get("args", "")).lower().split()
        if action == "subscribe" or words[:1] == ["subscribe"]:
            raise ValueError("use automation_logwatch.py for subscriptions")

    expected = step.get("expect", {})
    if not isinstance(expected, dict) or any(
            not all(path.split(".")) or isinstance(value, (list, dict))
            for path, value in expected.items()):
        raise ValueError("expect maps dotted field names to JSON scalar values")
    if "wait_ms" in step:
        wait_ms = step["wait_ms"]
        if type(wait_ms) is not int or not 1 <= wait_ms <= 120000 or not expected:
            raise ValueError("wait_ms needs an expectation and an integer from 1 to 120000")
        allowed_fields = {"cmd", "model", "selector", "property"}
        resets_counters = "reset" in (req.get("selector"), req.get("property"))
        if cmd not in ("get", "ping", "whoami") or set(req) - allowed_fields or resets_counters:
            raise ValueError("only state reads can be polled")
    if cmd in ("grab", "audioCapture"):
        return dict(step, request=capture_request(req))
    return step


def validate_plan(steps):
    if not isinstance(steps, list) or not steps:
        raise ValueError("expected a nonempty JSON array of steps")
    plan = []
    destinations = set()
    for index, step in enumerate(steps, 1):
        try:
            step = validate_step(step)
            req = step["request"]
            if req["cmd"] in ("grab", "audioCapture") and "path" in req:
                destination = os.path.normcase(req["path"])
                if destination in destinations:
                    raise ValueError("each capture needs a distinct path")
                destinations.add(destination)
            plan.append(step)
        except ValueError as exc:
            raise ValueError(f"step {index}: {exc}") from exc
    return plan


@contextmanager
def batch_connection(connect):
    # A stalled Windows named pipe has no socket timeout. The worker owns the
    # handle so a timed-out CLI can exit without blocking again during close.
    requests = SimpleQueue()
    replies = SimpleQueue()

    def worker():
        try:
            with closing(connect()) as bridge:
                for obj, timeout in iter(requests.get, None):
                    replies.put(bridge.request(obj, timeout_seconds=timeout))
        except Exception as exc:
            replies.put(exc)

    thread = Thread(target=worker, daemon=True)
    thread.start()
    waiting = False

    def request(obj, timeout):
        nonlocal waiting
        deadline = time.monotonic() + timeout
        waiting = True
        requests.put((obj, timeout))
        # On Windows a pending Ctrl-C may only surface when Queue.get returns.
        # Wake the client periodically without repeating the bridge request.
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("bridge request timed out")
            try:
                reply = replies.get(timeout=min(remaining, 0.05))
                break
            except Empty:
                continue
        waiting = False
        if isinstance(reply, Exception):
            raise reply
        return reply

    try:
        yield request
    finally:
        requests.put(None)
        # A timeout or Ctrl-C can leave the daemon blocked inside a pipe read.
        if not waiting:
            thread.join(timeout=0.25)


def mismatch(reply, expected):
    for path, wanted in expected.items():
        actual = reply
        for key in path.split("."):
            if not isinstance(actual, dict) or key not in actual:
                return {"field": path, "expected": wanted, "missing": True}
            actual = actual[key]
        if actual != wanted or isinstance(actual, bool) != isinstance(wanted, bool):
            if isinstance(actual, (dict, list)):
                actual = {"type": type(actual).__name__, "length": len(actual)}
            return {"field": path, "expected": wanted, "actual": actual}
    return None


def run_batch(steps, request, verbose=False):
    result = {"ok": False, "passed": 0, "artifacts": []}
    index = 0
    cmd = "ping"
    try:
        identity = request({"cmd": cmd}, 10)
        if not isinstance(identity, dict):
            raise ValueError("invalid build identity reply")
        if identity.get("ok") is not True:
            raise ValueError(identity.get("error", "build identity check failed"))
        build = identity.get("build")
        sha = build.get("sha") if isinstance(build, dict) else None
        if not isinstance(sha, str) or not sha.strip():
            raise ValueError("missing or invalid build.sha")
        result["buildSha"] = sha
        for index, step in enumerate(steps, 1):
            req = step["request"]
            cmd = req["cmd"]
            difference = None
            if cmd == "grab" and "path" not in req:
                # The bridge otherwise reuses one filename per widget.
                path = os.path.join(tempfile.gettempdir(), f"aether-grab-{secrets.token_hex(16)}.png")
                req = dict(req, path=path)
            wait_ms = step.get("wait_ms")
            deadline = time.monotonic() + (wait_ms / 1000 if wait_ms else 120)
            while True:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError("expectation timed out")
                reply = request(req, remaining)
                if verbose:
                    print(json.dumps({"step": index, "reply": reply}), file=sys.stderr)
                if not isinstance(reply, dict):
                    raise ValueError("expected a bridge reply object")
                if reply.get("ok") is not True:
                    raise ValueError(reply.get("error", "bridge refused request"))
                if cmd in ("grab", "audioCapture") and reply.get("path"):
                    result["artifacts"].append(reply["path"])
                difference = mismatch(reply, step.get("expect", {}))
                if not difference:
                    break
                if not wait_ms:
                    raise ValueError("expectation failed")
                time.sleep(min(0.1, wait_ms / 10000, max(0, deadline - time.monotonic())))
            result["passed"] += 1
    except (OSError, ValueError) as exc:
        result.update(step=index, cmd=cmd, error=str(exc) or "bridge request timed out")
        if index and difference:
            result.update(difference)
        return result
    result["ok"] = True
    return result
