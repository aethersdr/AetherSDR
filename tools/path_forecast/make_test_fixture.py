#!/usr/bin/env python3
"""Write tests/fixtures/path_forecast from the Python reference, with synthetic data only.

    make_test_fixture.py <output dir>

tiny.apfm + forecast.json: random trees (not trained on anything) and the inputs and
probabilities features.py gives for them. history.json: made-up reports and the history
inputs that build.py's query and model.py's ratios() give for them.
"""
import ast
import json
import math
import os
import subprocess
import sys
import tempfile

import numpy as np
import pandas as pd

import export_weights
import features as F

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = sys.argv[1]
rng = np.random.default_rng(7)
METERS = {3: 80, 5: 60, 7: 40, 10: 30, 14: 20, 18: 17, 21: 15, 24: 12, 28: 10}


def forecast():
    n = 60
    q = dict(
        tlat=rng.uniform(-75, 75, n).round(3), tlon=rng.uniform(-180, 180, n).round(3),
        rlat=rng.uniform(-75, 75, n).round(3), rlon=rng.uniform(-180, 180, n).round(3),
        band=np.resize(list(METERS), n), hour=rng.integers(473352, 499656, n) * 3600,
        f107=rng.uniform(70, 250, n).round(2), ap24=rng.uniform(2, 80, n).round(2),
        ap3=rng.integers(2, 100, n).astype(float), pwr=rng.integers(0, 50, n).astype(float))
    x = pd.DataFrame(F.core(q["tlat"], q["tlon"], q["rlat"], q["rlon"], q["band"], q["hour"],
                            q["f107"], q["ap24"], q["ap3"]))
    x["pwr"] = q["pwr"]
    x["L"] = np.resize([1.0, 24.0], n)  # an input the engine does not compute
    names = [str(c) for c in rng.permutation(x.columns)]
    v = x[names].values
    m = dict(names=names, bias=-0.25, roots=[], feat=[], thr=[], left=[], right=[])

    def threshold(c):
        if names[c] == "freq":
            return 7.04  # equality, and the wrong side if stored as f32
        s = np.unique(v[:, c])
        gaps = np.flatnonzero(np.diff(s) > 1e-6 * np.abs(s).max())
        i = rng.choice(gaps)
        return float((s[i] + s[i + 1]) / 2)

    def add(depth, first=None):
        i = len(m["feat"])
        for k in ("feat", "thr", "left", "right"):
            m[k].append(0)
        if depth == 0:
            m["feat"][i], m["thr"][i] = -1, float(rng.normal(0, 0.3))
            return i
        c = int(rng.integers(len(names))) if first is None else first
        m["feat"][i], m["thr"][i] = c, threshold(c)
        m["left"][i] = add(depth - 1)
        m["right"][i] = add(depth - 1)
        return i

    for c in range(len(names)):  # every input is the root of one tree
        m["roots"].append(add(3, c))

    def evaluate(row):
        s = m["bias"]
        for i in m["roots"]:
            while m["feat"][i] >= 0:
                i = m["left"][i] if row[m["feat"][i]] <= m["thr"][i] else m["right"][i]
            s += m["thr"][i]
        return 1 / (1 + math.exp(-s))

    with open(f"{OUT}/tiny.apfm", "wb") as f:
        f.write(export_weights.pack(m))
    cases = [dict(from_=[float(q["tlat"][i]), float(q["tlon"][i])], to=[float(q["rlat"][i]), float(q["rlon"][i])],
                  meters=METERS[int(q["band"][i])], epoch=int(q["hour"][i]),
                  inputs={k: float(x[k][i]) for k in x.columns}, p=evaluate(v[i])) for i in range(n)]
    with open(f"{OUT}/forecast.json", "w") as f:
        json.dump(cases, f, indent=0)


def history():
    ids = [f"Q{i}{'ABCDEFGHI'[i]}X" for i in range(9)]  # Q calls are never issued
    grid = ["FN31", "IO91", "PM95", "QF22", "GG66", "KP20", "DM04", "JO59", "KG33"]
    lat = [ord(g[1]) * 10 - 740 + int(g[3]) + .5 for g in grid]
    lon = [ord(g[0]) * 20 - 1480 + int(g[2]) * 2 + 1 for g in grid]
    h0 = 24 * 20000
    pos = [(ids[t], ids[r], 20, h0 + h, 1, s, s, 30)
           for t in range(3) for r in range(3, 9) for h in range(24 * 18)
           # station 0 is never heard by station 8, and is silent 10-13 UTC until the last days
           if not (t == 0 and (r == 8 or (h % 24 in range(10, 14) and h < 24 * 16)))
           if h == 0 or rng.random() < 0.12 * (1 + math.cos((h % 24 - 3 * r) * math.pi / 12)) / 2
           for s in [int(rng.integers(-28, 10))]]
    pos = pd.DataFrame(pos, columns=["tx", "rx", "band", "h", "n", "snr_max", "snr_med", "power_dbm"])
    with tempfile.TemporaryDirectory() as d:
        pos.to_parquet(f"{d}/pos_20.parquet")
        for role in ("tx", "rx"):
            # receivers listen in every hour, so closed path-hours are scored too
            act = pos[["tx", "h"]] if role == "tx" else pd.DataFrame(
                [(r, h) for r in ids[3:] for h in range(h0, h0 + 24 * 18)], columns=["rx", "h"])
            act.drop_duplicates().to_parquet(f"{d}/{role}_active_20.parquet")
        pd.concat(pd.DataFrame(dict(id=ids, role=r, lat=lat, lon=lon, continent="XX", power_dbm=30.))
                  for r in ("tx", "rx")).to_parquet(f"{d}/stations.parquet")
        subprocess.run([sys.executable, f"{HERE}/build.py", d, f"{d}/out.parquet", "5000", "20"], check=True)
        q = pd.read_parquet(f"{d}/out.parquet")
    with open(f"{HERE}/model.py", encoding="utf-8") as f:  # importing it would read the training data
        fn = next(n for n in ast.parse(f.read()).body if getattr(n, "name", "") == "ratios")
    scope = dict(np=np)
    exec(compile(ast.Module([fn], []), "model.py", "exec"), scope)
    r = {k: v for k, v in scope["ratios"](q).items() if not k.startswith("g")}
    own = ids[0]
    pick = q.index[q.tx == own]
    pick = rng.choice(pick, min(80, len(pick)), replace=False)
    for name, empty in (("poall", 0), ("or0", -1), ("psnr1", -99), ("plast", -999)):
        assert any(r[name][i] == empty for i in pick), f"no case for an empty {name}"
    out = dict(own=own, reports=[[p.rx, grid[ids.index(p.rx)], int(p.h), int(p.snr_max)]
                                 for p in pos[pos.tx == own].itertuples()],
               cases=[dict(far=q.rx[i], issue=int(q["T"][i]), target=int(q.h[i]),
                           inputs={k: float(v[i]) for k, v in r.items()}) for i in pick])
    with open(f"{OUT}/history.json", "w") as f:
        json.dump(out, f, separators=(",", ":"))
    print(len(out["reports"]), "reports,", len(out["cases"]), "history cases")


os.makedirs(OUT, exist_ok=True)
forecast()
history()
