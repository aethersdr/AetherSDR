"""MFJ-998 auto-status byte-3 comparison: which statistic of the RF-KIT's
forward power does each tuner record follow, per configuration?

Reads AetherSDR's log (aether.mfj998 diag lines). For each keyed record (fwd > 0)
compares the tuner's fwd with the amp's readings over windows ending at the
record: mean power, mean voltage squared ((mean sqrt P)^2), max, over the
record's own interval and trailing 0.1 .. 3 s. A good fit has high
correlation and a steady ratio (tuner / amp: tuner loss and meter scale)."""
import math, re, statistics as st, sys
from collections import defaultdict

rec_re = re.compile(r"diag: rec cfg=(\w+) t=(\d+) dt=(-?\d+) raw=([0-9A-F ]+) fwd=([\d.]+) ref=([\d.]+) flags=(\w+) awake=(\d)")
amp_re = re.compile(r"diag: amp t=(\d+) fwd=(-?\d+) ref=(-?\d+)")
recs, amps = [], []
for line in open(sys.argv[1], errors="replace"):
    m = rec_re.search(line)
    if m:
        recs.append(dict(cfg=m[1], t=int(m[2]), dt=int(m[3]), raw=m[4].strip(), fwd=float(m[5]),
                         ref=float(m[6]), flags=int(m[7], 16), awake=m[8] == "1"))
        continue
    m = amp_re.search(line)
    if m: amps.append((int(m[1]), max(0.0, float(m[2]))))
amps.sort()
ts = [a[0] for a in amps]

def window(t0, t1):
    import bisect
    i, j = bisect.bisect_right(ts, t0), bisect.bisect_right(ts, t1)
    return [amps[k][1] for k in range(i, j)]

def stats(v):
    if not v: return None
    return dict(mean=sum(v) / len(v), vmean2=(sum(math.sqrt(x) for x in v) / len(v)) ** 2, max=max(v))

def corr(x, y):
    if len(x) < 3 or st.pstdev(x) == 0 or st.pstdev(y) == 0: return float("nan")
    mx, my = st.mean(x), st.mean(y)
    return sum((a - mx) * (b - my) for a, b in zip(x, y)) / (len(x) * st.pstdev(x) * st.pstdev(y))

print(f"{len(recs)} tuner records, {len(amps)} amp readings")
by = defaultdict(list)
for r in recs: by[r["cfg"]].append(r)
for cfg, rs in sorted(by.items()):
    keyed = [r for r in rs if r["fwd"] > 0.2]
    dts = [r["dt"] for r in rs if r["dt"] > 0]
    fl = defaultdict(int)
    for r in rs: fl[f"{r['flags']:02X}"] += 1
    print(f"\n=== auto-status {cfg[:2]} {cfg[2:]}: {len(rs)} records, {len(keyed)} with power;"
          f" interval median {st.median(dts) if dts else '-'} ms; flags {dict(fl)}")
    if not keyed: continue
    print(f"    tuner fwd: median {st.median(r['fwd'] for r in keyed):.1f} W, max {max(r['fwd'] for r in keyed):.1f} W")
    rows = []
    for span in ["own", 100, 200, 500, 1000, 2000, 3000]:
        for k in ["mean", "vmean2", "max"]:
            xs, ys = [], []
            for r in keyed:
                w = window(r["t"] - (r["dt"] if span == "own" else span), r["t"]) if (span != "own" or r["dt"] > 0) else []
                s = stats(w)
                if s and s[k] > 1: xs.append(s[k]); ys.append(r["fwd"])
            if len(xs) >= 3:
                ratio = st.median(y / x for x, y in zip(xs, ys))
                rows.append((corr(xs, ys), span, k, ratio, len(xs)))
    rows.sort(key=lambda r: -r[0] if r[0] == r[0] else 9)
    print("    best fits (correlation, window, statistic, median tuner/amp ratio, n):")
    for c, span, k, ratio, n in rows[:6]:
        print(f"      r={c:+.2f}  {str(span) + (' ms' if span != 'own' else ' interval'):>12}  {k:7}  ratio {ratio:.3f}  n={n}")
