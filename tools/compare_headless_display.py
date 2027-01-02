#!/usr/bin/env python3
"""Compare two single-pan PAN_STATS captures. Input logs can contain private data."""

import argparse
import json
import math
from pathlib import Path


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read(path):
    with path.open(encoding="utf-8", errors="replace") as source:
        for line in source:
            if "PAN_STATS " in line:
                yield json.loads(line.split("PAN_STATS ", 1)[1])


def summarize(records, minimum):
    records = list(records)
    require(records and len({r["pan"] for r in records}) == 1, "need one pan lifetime")
    require(not any(r["final"] for r in records[:-1]), "restarted capture")
    records = [r for r in records if not r["final"]]
    require(len(records) >= 2, "missing intervals")
    # Exclude startup and compare complete intervals bounded by two fresh counters.
    first, last = records[0], records[-1]
    rates = (first["fps"], first["waterfallRate"])
    require(all(rate > 0 for rate in rates), "unknown rates")
    for r in records:
        require(r["trafficCurrent"], "stale telemetry")
        require((r["fps"], r["waterfallRate"]) == rates, "rate changed")
        require((r["bins"], r["samples"], r["x"], r["y"]) ==
                (first["bins"], first["samples"], first["x"], first["y"]), "dimensions changed")
    elapsed = (last["ageMs"] - first["ageMs"]) / 1000
    seconds = (last["trafficMs"] - first["trafficMs"]) / 1000
    require(elapsed >= minimum and seconds > 0, "short window")
    for a, b in zip(records, records[1:]):
        require(b["ms"] > 0 and abs(b["ageMs"] - a["ageMs"] - b["ms"]) < 0.1,
                "missing interval")
        require(b["trafficMs"] > a["trafficMs"], "stale counters")
    result = {"seconds": elapsed, "rates": rates, "bins": first["bins"], "samples": first["samples"]}
    for plane in ("fft", "rows"):
        data = [r[plane] for r in records]
        counter_names = ("bytes", "packets", "errors", "late", "reordered")
        for a, b in zip(data, data[1:]):
            require(all(b[k] >= a[k] >= 0 for k in counter_names), "counter reset")
            require(b["packets"] > a["packets"] and b["bytes"] > a["bytes"], "no traffic")
            require(b["count"] > 0 and not b["invalid"] and b["state"] == "active", "feed inactive")
            require(math.isfinite(b["min"]) and math.isfinite(b["max"]), "nonfinite samples")
        deltas = {k: data[-1][k] - data[0][k] for k in counter_names}
        window = data[1:]
        count = sum(d["count"] for d in window)
        result[plane] = dict(deltas, count=count, hz=count / elapsed,
                             bytesPerSecond=deltas["bytes"] / seconds,
                             maxGapMs=max(d["gapMs"] for d in window),
                             minimum=min(d["min"] for d in window),
                             maximum=max(d["max"] for d in window),
                             nonflat=sum(d["nonflat"] for d in window) / count)
    return result


def compare(base, candidate):
    require(base["rates"] == candidate["rates"], "incomparable radio rates")
    return {p: candidate[p]["hz"] / base[p]["hz"] for p in ("fft", "rows")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    args = parser.parse_args()
    try:
        base = summarize(read(args.baseline), 60)
        candidate = summarize(read(args.candidate), 300)
        ratios = compare(base, candidate)
    except (KeyError, ValueError, TypeError, OSError) as error:
        parser.error(str(error))
    print(json.dumps(dict(baseline=base, candidate=candidate, cadenceRatio=ratios), indent=2))
    return int(min(ratios.values()) < 0.95)


if __name__ == "__main__":
    raise SystemExit(main())
