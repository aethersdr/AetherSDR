"""Run an ordered JSON proof plan over a single automation bridge connection."""

import json
import sys
import time
from contextlib import closing, contextmanager
from queue import Empty, SimpleQueue
from threading import Thread


def validate_step(step):
    if not isinstance(step, dict) or set(step) - {"request", "expect", "wait_ms"}:
        raise ValueError("expected a step with request, optional expect and wait_ms")
    req = step.get("request")
    cmd = req.get("cmd") if isinstance(req, dict) else None
    if not isinstance(cmd, str) or not cmd or cmd != cmd.strip():
        raise ValueError("request needs a bridge cmd")
    if "token" in req:
        raise ValueError("provide the access token through AETHER_MCP_TOKEN")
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


def validate_plan(steps):
    if not isinstance(steps, list) or not steps:
        raise ValueError("expected a nonempty JSON array of steps")
    for index, step in enumerate(steps, 1):
        try:
            validate_step(step)
        except ValueError as exc:
            raise ValueError(f"step {index}: {exc}") from exc
    return steps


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
    timed_out = False

    def request(obj, timeout):
        nonlocal timed_out
        requests.put((obj, timeout))
        try:
            reply = replies.get(timeout=timeout)
        except Empty:
            timed_out = True
            raise TimeoutError("bridge request timed out") from None
        if isinstance(reply, Exception):
            raise reply
        return reply

    try:
        yield request
    finally:
        requests.put(None)
        if not timed_out:
            thread.join()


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
        result["buildSha"] = identity.get("build", {}).get("sha")
        for index, step in enumerate(steps, 1):
            req = step["request"]
            cmd = req["cmd"]
            wait_ms = step.get("wait_ms")
            deadline = time.monotonic() + (wait_ms / 1000 if wait_ms else 120)
            difference = None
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
                if cmd == "grab" and reply.get("path"):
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
