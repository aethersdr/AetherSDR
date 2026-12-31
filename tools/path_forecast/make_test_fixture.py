#!/usr/bin/env python3
"""Write tests/fixtures/path_forecast from the Python reference (feats.py), with made-up operators only.

    make_test_fixture.py <output dir> [weights.bin]

weights.bin: tiny models trained on made-up data. forecast.json: made-up operators, and for
each query the inputs and answers of the reference. With a weights file as second argument,
that one is used instead and nothing is trained; such output is for local checks only.
"""
import base64
import json
import os
import sys

import lightgbm as lgb
import numpy as np

import export_weights
import features as F
from aux_model import Aux, sig
from feats import BANDS, GEO, KEYS, dist, feats, tgeo
from solar import nominal

rng = np.random.default_rng(11)
HOUR0 = 24 * 20000


class Trees:
    """The models of a weights file, evaluated without LightGBM."""

    def __init__(self, data):
        self.header, self.models = export_weights.read(data)
        self.aux = Aux(self.raw("ch"), self.raw("sg"), self.raw("re"))
        self.names = self.header["inputs"]["one_open"]

    def raw(self, name):
        return lambda x: export_weights.score(self.models[name], x)


def places(n, near=None):
    if near is None:
        return np.column_stack([np.degrees(np.arcsin(rng.uniform(-.95, .95, n))), rng.uniform(-180, 180, n)]).round(2)
    lat = np.clip(near[0] + rng.normal(0, 12, n), -89, 89)
    return np.column_stack([lat, (near[1] + rng.normal(0, 20, n) + 180) % 360 - 180]).round(2)


def operator(lat, lon, hours, power=23., f107=148., receivers=14, bands=range(9), step=5):
    """A made-up operator with `hours` hours of history before the issue hour."""
    issue = HOUR0 + int(rng.integers(24 * 400))
    at = np.concatenate([places(receivers // 2), places(receivers - receivers // 2, (lat, lon))])
    at = at[dist([lat], [lon], at[:, 0], at[:, 1])[0] > 500]
    air, reports = [], []
    for h in range(issue - hours, issue):
        for b in bands:
            up = hours == 1 or (h * 7 + b * 5) % step == 0 or (h > issue - 5 and b == 4)
            if not up:
                continue
            chance = .5 * (1 + np.cos((h % 24 - 2 * b - np.arange(len(at))) * np.pi / 12)) * .4
            heard = np.flatnonzero((rng.random(len(at)) < chance) & (np.arange(len(at)) != 1))
            air.append((b, h, max(1, len(heard) + int(rng.integers(3)))))
            reports += [(r, b, h, int(rng.integers(-28, 8))) for r in heard]
    return dict(station=(lat, lon, power), solar=(f107, float(rng.integers(3, 60)), float(rng.integers(2, 90))),
                issue=issue, at=at, air=np.array(air, int).reshape(-1, 3), reports=np.array(reports, int).reshape(-1, 4))


def questions(op, n):
    """(receiver or -1, lat, lon, band index, hour): known receivers, and places without a past."""
    known = rng.integers(0, len(op["at"]), n)
    place = op["at"][known]
    new = rng.random(n) < .4
    place = np.where(new[:, None], np.where(rng.random((n, 1)) < .5, places(n), places(n, op["station"])), place)
    hour = op["issue"] + rng.choice([0, 1, 2, 3, 7, 12, 23, 24, 48], n)
    return dict(receiver=np.where(new, -1, known), lat=place[:, 0], lon=place[:, 1],
                band=np.resize(rng.permutation(9), n), hour=hour)


def reference(aux, op, q):
    """Columns of feats.py for the questions."""
    n = len(op["at"])
    new = np.flatnonzero(q["receiver"] < 0)
    index = q["receiver"].copy()
    index[new] = n + np.arange(len(new))
    lat = np.concatenate([op["at"][:, 0], q["lat"][new]])
    lon = np.concatenate([op["at"][:, 1], q["lon"][new]])
    b, h, count = op["air"].T
    r, rb, rh, rs = op["reports"].T
    return feats(aux, *op["station"], op["issue"], op["solar"], nominal(op["solar"]), b, h, count.astype(float),
                 r, rb, rh, rs.astype(float), lat, lon, index, q["band"], q["hour"])


def columns(x, names):
    return np.column_stack([x[k] for k in names]).astype("float32")


def train():
    common = dict(num_threads=4, verbose=-1, seed=3, deterministic=True, force_col_wise=True, learning_rate=.2,
                  feature_fraction=.35, min_data_in_leaf=20, num_leaves=8)
    n = 6000
    a, b = places(n), places(n)
    band, hour = rng.integers(0, 9, n), HOUR0 + rng.integers(0, 24 * 400, n)
    x = F.core(a[:, 0], a[:, 1], b[:, 0], b[:, 1], KEYS[band], hour * 3600., rng.uniform(70, 250, n),
               rng.uniform(2, 60, n), rng.uniform(2, 90, n))
    x["pwr"] = rng.uniform(0, 50, n)
    x = columns(x, GEO)
    logit = x[:, GEO.index("el_mid")] * (x[:, 0] - 12) / 6 - x[:, 1] / 6000 + x[:, -1] / 30
    boost = {"ch": lgb.train(dict(common, objective="binary"), lgb.Dataset(x, rng.random(n) < sig(logit)), 10),
             "sg": lgb.train(dict(common, objective="regression"), lgb.Dataset(x, 4 * logit - 15 + rng.normal(0, 4, n)), 8)}
    z = np.concatenate([tgeo(p[0], p[1], band[i::300], hour[i::300], (rng.uniform(70, 250), 7., 6.), rng.uniform(0, 50))
                        for i, p in enumerate(a[:300])])
    boost["re"] = lgb.train(dict(common, objective="regression"), lgb.Dataset(z, 2 + z[:, 0] + z[:, 6] / 40), 6)
    aux = Aux(*[(lambda m: lambda v: m.predict(v, raw_score=True, num_threads=4))(boost[k]) for k in ("ch", "sg", "re")])

    rows, wins = [], []
    for i in range(60):
        lat, lon = places(1)[0]
        op = operator(lat, lon, int(rng.choice([0, 1, 24, 72, 336, 672])), float(rng.uniform(10, 47)), float(rng.uniform(70, 250)))
        got = reference(aux, op, questions(op, 90))
        names = [k for k in got if k not in GEO or k in ("freq", "dist", "ap24", "ap3", "pwr")]
        rows.append(columns(got, names))
        wins.append(got["eb_f"] + .4 * got["now_band24"] + .3 * got["near_lr24"] + .2 * got["k_day"] + .5 * got["h1"])
    x, wins = np.concatenate(rows), np.concatenate(wins)
    data = dict(feature_name=names)
    common.update(feature_fraction=.15, min_data_in_leaf=10)
    boost["one_open"] = lgb.train(dict(common, objective="binary"), lgb.Dataset(x, rng.random(len(x)) < sig(wins), **data), 60)
    boost["one_snr"] = lgb.train(dict(common, objective="regression"), lgb.Dataset(x, 3 * wins + x[:, names.index("sexp")], **data), 20)
    return export_weights.pack(boost)


def answer(trees, op, q):
    got = reference(trees.aux, op, q)
    x = columns(got, trees.names)
    # Every column, also those the models do not use, in a fixed order.
    every = GEO + [k for k in got if k not in GEO]
    return dict(names=every, x=columns(got, every), chance=sig(trees.raw("one_open")(x)), snr=trees.raw("one_snr")(x))


def record(name, op, q, got):
    t = op["issue"]
    return dict(
        name=name, station=[float(v) for v in op["station"]], solar=[float(v) for v in op["solar"]], issue=t,
        receivers=[[float(v) for v in p] for p in op["at"]],
        air=[[int(BANDS[b]), int(h) - t, int(n)] for b, h, n in op["air"]],
        reports=[[int(r), int(BANDS[b]), int(h) - t, int(s)] for r, b, h, s in op["reports"]],
        queries=[[int(q["receiver"][i]), float(q["lat"][i]), float(q["lon"][i]), int(BANDS[q["band"][i]]), int(q["hour"][i]) - t]
                 for i in range(len(q["band"]))],
        inputs=base64.b64encode(got["x"].astype("<f4").tobytes()).decode(),
        chance=[float(v) for v in got["chance"]], snr=[float(v) for v in got["snr"]])


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    if len(sys.argv) == 3:
        with open(sys.argv[2], "rb") as f:
            data = f.read()
    else:
        data = train()
    trees = Trees(data)
    cases = []
    for name, op, n in (
            ("empty history", operator(47.6, -122.3, 0), 18),
            ("one hour", operator(-33.9, 151.2, 1, f107=130.), 18),       # 6.5 steps of 20: rounds to even
            ("28 days", operator(51.5, -0.1, 672, 37., step=9), 45),
            ("silent today", operator(35.7, 139.7, 672, step=9), 27),
            ("north pole", operator(90., 0., 72, f107=70.), 18),
            ("date line", operator(-17.8, 179.9, 240, step=9), 27),
            ("one band, silent today", operator(35.7, 139.7, 672, bands=[6], step=3), 18)):
        if "silent" in name:
            op["air"] = op["air"][op["air"][:, 1] < op["issue"] - 30]
            op["reports"] = op["reports"][op["reports"][:, 2] < op["issue"] - 30]
        q = questions(op, n)
        if name == "date line":  # far points on both sides of 180 degrees, and the antipode
            q["receiver"][:3], q["lat"][:3], q["lon"][:3] = -1, (-40., 52., 17.8), (-179.9, 180., -.1)
        if name == "north pole":
            q["receiver"][:2], q["lat"][:2], q["lon"][:2] = -1, (-90., 60.), (0., -180.)
        got = answer(trees, op, q)
        cases.append(record(name, op, q, got))
    with open(f"{out}/weights.bin", "wb") as f:
        f.write(data)
    with open(f"{out}/forecast.json", "w") as f:
        json.dump(dict(names=got["names"], cases=cases), f, separators=(",", ":"))
    print(len(data), "bytes of weights,", sum(len(c["queries"]) for c in cases), "queries,",
          len(set(np.concatenate([trees.models[k]["feat"] for k in ("one_open", "one_snr")]).tolist())),
          "of", len(trees.names), "inputs used")


if __name__ == "__main__":
    main()
