import runpy
import struct
from pathlib import Path

here = Path(__file__).resolve().parent
decode = runpy.run_path(str(here.parent / "tools/decode_remote_display.py"))["decode"]
spectrum, row = map(bytes.fromhex, (here / "remote_display_vectors.txt").read_text().splitlines())
for item in (spectrum, row):
    frame = decode(item)
    assert frame["ordinal"] == str(2**54+1) and frame["values"] == (-100.5, -57)
    for bad in (item[:-1], item + b"x", item[:-4] + struct.pack("<f", float("inf")),
                item[:5] + bytes([9]) + item[6:], item[:24] + bytes(8) + item[32:]):
        try:
            decode(bad)
        except ValueError:
            continue
        raise AssertionError("malformed message accepted")
assert decode(row)["lowMHz"] == -0.5 and decode(row)["black"] == 0
assert decode(spectrum)["minimum"] == -140 and decode(spectrum)["sequence"] == "5"
