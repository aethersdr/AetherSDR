#!/usr/bin/env python3
"""Convert the JSON tree model (page/model.json) to the file PathForecastModel loads.

    export_weights.py model.json weights.apfm

Little-endian, format version 1:
  header   char[4] "APFM", u32 version, u32 payload size, u8[32] SHA-256 of the payload
  payload  u32 inputs, u32 trees, u32 nodes, f64 bias
           inputs x (u8 length, name in UTF-8)
           trees  x u32 root node
           nodes  x (i32 input or -1 for a leaf, f64 threshold or leaf value, u32 left, u32 right)
Left is taken when input <= threshold. Children always come after their parent.
Values stay f64: rounding 7.04 to f32 would send freq 7.04 the other way.
"""
import hashlib
import json
import math
import struct
import sys

VERSION = 1


def pack(model):
    names, roots = model["names"], model["roots"]
    nodes = list(zip(model["feat"], model["thr"], model["left"], model["right"], strict=True))
    if not names or len(set(names)) != len(names) or not roots:
        raise ValueError("a model needs unique input names and at least one tree")
    out = [struct.pack("<IIId", len(names), len(roots), len(nodes), model.get("bias", 0))]
    for name in names:
        raw = name.encode()
        if not 1 <= len(raw) <= 255:
            raise ValueError(f"bad input name {name!r}")
        out.append(struct.pack("<B", len(raw)) + raw)
    for root in roots:
        if not 0 <= root < len(nodes):
            raise ValueError(f"bad root {root}")
        out.append(struct.pack("<I", root))
    for i, (feature, value, left, right) in enumerate(nodes):
        leaf = feature == -1
        if not math.isfinite(value) or not (
            leaf or (0 <= feature < len(names) and i < left < len(nodes) and i < right < len(nodes))
        ):
            raise ValueError(f"bad node {i}")
        out.append(struct.pack("<idII", feature, value, 0 if leaf else left, 0 if leaf else right))
    payload = b"".join(out)
    return b"APFM" + struct.pack("<II", VERSION, len(payload)) + hashlib.sha256(payload).digest() + payload


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with open(sys.argv[1], encoding="utf-8") as f:
        data = pack(json.load(f))
    with open(sys.argv[2], "wb") as f:
        f.write(data)
    print(f"{sys.argv[2]}: {len(data)} bytes, SHA-256 {hashlib.sha256(data).hexdigest()}")


if __name__ == "__main__":
    main()
