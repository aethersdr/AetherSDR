#!/usr/bin/env python3
"""Pack the path forecast's LightGBM models in the file PathForecastModel loads.

    export_weights.py <folder with m_ch.txt, m_sg.txt, m_re.txt, m_one_open.txt, m_one_snr.txt> weights.bin

Layout, little-endian:
  char[4] "PFT1", u32 header size, JSON header, then the arrays of each model
  header  {"models": {name: [[array, type, length], ...]}, "inputs": {name: [input, ...]}}
  arrays  root i4[trees], leaf0 i4[trees]: first node and first leaf of each tree
          feat u1[nodes], thr f4[nodes]: go left when input <= threshold
          left i2[nodes], right i2[nodes]: offset in the tree; negative = leaf ~n
          leaf f4[leaves]
Models are sorted by name, trees have no gaps, and children come after their parent.
A raw score is the sum of one leaf per tree.
"""
import json
import struct
import sys

import numpy as np

from feats import GEO

MODELS = ("ch", "one_open", "one_snr", "re", "sg")
REACH = ["sun_sine", "sun_sine_minus3h", "sun_sine_plus3h", "lat", "lon", "freq", "pwr",
         "f107", "ap24", "ssin", "scos"]


def pack_trees(booster):
    root, leaf0, feat, thr, left, right, leaf = [], [], [], [], [], [], []

    def walk(node, base, first_leaf):
        if "split_feature" not in node:
            leaf.append(node["leaf_value"])
            return ~(len(leaf) - 1 - first_leaf)
        assert node["decision_type"] == "<="
        i = len(feat)
        feat.append(node["split_feature"])
        thr.append(node["threshold"])
        left.append(0)
        right.append(0)
        left[i] = walk(node["left_child"], base, first_leaf)
        right[i] = walk(node["right_child"], base, first_leaf)
        return i - base

    for tree in booster.dump_model()["tree_info"]:
        root.append(len(feat))
        leaf0.append(len(leaf))
        if walk(tree["tree_structure"], len(feat), len(leaf)) < 0:  # a tree of one leaf
            for column, value in ((feat, 0), (thr, 0.0), (left, -1), (right, -1)):
                column.append(value)
    exact = np.array(thr)
    # Inputs are f4, so a threshold rounded down keeps every decision.
    thr = exact.astype("<f4")
    thr = np.where(thr.astype(float) > exact, np.nextafter(thr, np.float32(-np.inf)), thr)
    return dict(root=np.array(root, "<i4"), leaf0=np.array(leaf0, "<i4"), feat=np.array(feat, "u1"),
                thr=thr.astype("<f4"), left=np.array(left, "<i2"), right=np.array(right, "<i2"),
                leaf=np.array(leaf, "<f4"))


def pack(boosters):
    """boosters: name -> LightGBM booster. The one_* models carry their input names."""
    assert tuple(sorted(boosters)) == MODELS
    header, body = dict(models={}, inputs={}), b""
    for name in MODELS:
        trees = pack_trees(boosters[name])
        header["models"][name] = [[k, v.dtype.str, len(v)] for k, v in trees.items()]
        names = REACH if name == "re" else GEO if name in ("ch", "sg") else boosters[name].feature_name()
        assert len(names) == boosters[name].num_feature()
        header["inputs"][name] = names
        body += b"".join(v.tobytes() for v in trees.values())
    text = json.dumps(header).encode()
    return b"PFT1" + struct.pack("<I", len(text)) + text + body


def read(data):
    """The header, and the arrays of each model."""
    assert data[:4] == b"PFT1"
    size = struct.unpack("<I", data[4:8])[0]
    header, at, models = json.loads(data[8:8 + size]), 8 + size, {}
    for name, arrays in header["models"].items():
        models[name] = {}
        for array, kind, length in arrays:
            models[name][array] = np.frombuffer(data, kind, length, at)
            at += models[name][array].nbytes
    assert at == len(data)
    return header, models


def score(trees, x):
    """Raw scores of the rows of x."""
    x = np.asarray(x, "float32")
    total, rows = np.zeros(len(x)), np.arange(len(x))
    for root, leaf0 in zip(trees["root"], trees["leaf0"]):
        node, todo = np.zeros(len(x), int), rows
        while len(todo):
            i = root + node[todo]
            goes_left = x[todo, trees["feat"][i]] <= trees["thr"][i]
            node[todo] = np.where(goes_left, trees["left"][i], trees["right"][i])
            todo = todo[node[todo] >= 0]
        total += trees["leaf"][leaf0 + ~node]
    return total


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    import hashlib

    import lightgbm
    data = pack({name: lightgbm.Booster(model_file=f"{sys.argv[1]}/m_{name}.txt") for name in MODELS})
    with open(sys.argv[2], "wb") as f:
        f.write(data)
    print(f"{sys.argv[2]}: {len(data)} bytes, SHA-256 {hashlib.sha256(data).hexdigest()}")


if __name__ == "__main__":
    main()
