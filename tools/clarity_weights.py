#!/usr/bin/env python3
"""Weight files and references for ClientClarity (docs/architecture/tx-clarity.md).

  CHAIN="--model MODEL.py --look 1 --drive 10 --passes 3"
  clarity_weights.py export CKPT.pt OUT.bin $CHAIN
  clarity_weights.py verify CKPT.pt OUT.bin $CHAIN --input 48k.wav
  clarity_weights.py reference CKPT.pt OUT.ref $CHAIN [--input 48k.wav]
                     [--amount 1.0] [--double] [--stride 1]
  clarity_weights.py random OUT.pt --model MODEL.py --hid 12 --look 1 --seed 1

hid, W and NB come from the checkpoint. The model file, look, drive and passes
are not in it, so all four are required. `verify` checks an exported file
against them and runs the native stage and the prototype on one recording: give
it the values from the training run, not from the export command, since a wrong
value given to both looks right. `reference` runs the offline prototype (its model.py) and writes what
tx_clarity_test --parity compares the native stage with. `random` makes the
small untrained network of the committed fixture.
Needs numpy, scipy and torch.
"""
import argparse
import hashlib
import importlib.util
import os
import struct
import subprocess
import sys
import tempfile

import numpy as np
from scipy import signal

RATE = 8000
FORMAT_VERSION = 2
ARCHITECTURE = 1
HEADER_BYTES = 128
# The level tracker's constants that the prototype has as literals: start level,
# gate, attack, release. The other three it names: HOLD, LEAK and FLOOR_DB.
TRACKER = (1e-2, 0.05, 0.1, 0.012)


def one_sided_taps(lo, hi, n):
    """The prototype's ssb(): a real signal in, its positive-frequency half out."""
    h = signal.firwin(n, (hi - lo) / 2, fs=RATE, window=("kaiser", 5.0))
    k = np.arange(n) - (n - 1) / 2
    return 2 * h * np.exp(2j * np.pi * (lo + hi) / 2 * k / RATE)


def rotator_response(stages, f0, n):
    t = np.tan(np.pi * f0 / RATE)
    c = (t - 1) / (t + 1)
    x = np.zeros(n)
    x[0] = 1
    for _ in range(stages):
        x = signal.lfilter([c, 1], [1, c], x)
    return x


def tracker_constants(proto):
    leak_db_per_second = -10 * np.log10(proto.LEAK) * RATE / proto.H
    return (*TRACKER, float(proto.HOLD), round(leak_db_per_second, 6), float(proto.FLOOR_DB))


def packed_dimensions(args, proto, sd):
    """The header from offset 48: what `export` writes and `verify` expects."""
    fields = struct.pack("<11I2f7f", ARCHITECTURE, RATE, sd["win"].shape[0], proto.H,
                         sd["B"].shape[1], sd["inp.weight"].shape[0], args.look, args.passes,
                         args.rotator_stages, args.input_taps, sd["h"].shape[0], args.rotator_hz,
                         args.drive, *tracker_constants(proto))
    assert len(fields) == HEADER_BYTES - 48
    return fields


def export(args):
    sd = {k: v.numpy() for k, v in load_checkpoint(args.checkpoint).items()}
    expected = {"g0", "B", "BE", "win", "h", "rot", "inp.weight", "inp.bias", "out.weight",
                "out.bias", "gru.weight_ih_l0", "gru.weight_hh_l0", "gru.bias_ih_l0",
                "gru.bias_hh_l0"}
    if set(sd) != expected:
        sys.exit(f"not this architecture; differing tensors: {sorted(set(sd) ^ expected)}")
    window = sd["win"].shape[0]
    bins, bands = sd["B"].shape
    hidden = sd["inp.weight"].shape[0]
    shapes = {"B": (window // 2 + 1, bands), "BE": (window // 2 + 1, bands), "g0": (bands,),
              "inp.weight": (hidden, 2 * bands + 1), "gru.weight_ih_l0": (3 * hidden, hidden),
              "gru.weight_hh_l0": (3 * hidden, hidden), "out.weight": (bands + 1, hidden)}
    for name, shape in shapes.items():
        if sd[name].shape != shape:
            sys.exit(f"{name} is {sd[name].shape}, expected {shape}")
    proto = load_prototype(args.model, window, bands)
    if window % proto.H:
        sys.exit("the window is not a whole number of hops")
    # Everything the model file fixes is a buffer in the checkpoint, so a
    # checkpoint from another model file shows here.
    for name, value in proto.Net(hidden, args.look).named_buffers():
        if value.shape != sd[name].shape or np.abs(value.numpy() - sd[name]).max() > 1e-6:
            sys.exit(f"{name} in the checkpoint is not what {args.model} builds")
    # The rotator ships as its two parameters; the checkpoint's response checks them.
    rot = rotator_response(args.rotator_stages, args.rotator_hz, sd["rot"].shape[0])
    if np.abs(rot - sd["rot"]).max() > 1e-6:
        sys.exit("the checkpoint's rotator is not --rotator-stages / --rotator-hz")

    taps_in = one_sided_taps(args.input_low, args.input_high, args.input_taps)
    taps = sd["h"]
    payload = [sd["win"], sd["B"], sd["BE"], sd["g0"],
               np.stack([taps_in.real, taps_in.imag], 1), np.stack([taps.real, taps.imag], 1),
               sd["inp.weight"], sd["inp.bias"], sd["gru.weight_ih_l0"], sd["gru.weight_hh_l0"],
               sd["gru.bias_ih_l0"], sd["gru.bias_hh_l0"], sd["out.weight"], sd["out.bias"]]
    body = packed_dimensions(args, proto, sd)
    body += b"".join(np.ascontiguousarray(p, dtype="<f4").tobytes() for p in payload)
    digest = hashlib.sha256(body).digest()
    data = b"AECLARTY" + struct.pack("<2I", FORMAT_VERSION, HEADER_BYTES) + digest + body
    with open(args.output, "wb") as f:
        f.write(data)
    print(f"{args.output}: W={window} H={proto.H} NB={bands} hid={hidden} look={args.look} "
          f"passes={args.passes} drive={args.drive} dB, {len(data)} bytes\n"
          f"  body sha256 {digest.hex()} (stored in the file)\n"
          f"  file sha256 {hashlib.sha256(data).hexdigest()} (what sha256sum prints)")


def load_checkpoint(path):
    import torch

    return torch.load(path, map_location="cpu", weights_only=True)


def load_prototype(path, window, bands):
    os.environ["NW"], os.environ["NB"] = str(window), str(bands)
    spec = importlib.util.spec_from_file_location("clarity_prototype", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    missing = [n for n in ("H", "HOLD", "LEAK", "FLOOR_DB") if not hasattr(module, n)]
    if missing:
        sys.exit(f"{path} has no {', '.join(missing)}: the native stage runs the leaking level "
                 "tracker (model2.py on)")
    return module


def synthetic_voice(n):
    """Pulses through three resonators, silence first. tx_clarity_test repeats
    this with the same constants, so the fixture carries no input."""
    out = np.zeros(n, dtype=np.float32)
    a1 = (1.9760, 1.9525, 1.8860)
    a2 = (-0.9850, -0.9800, -0.9750)
    gain = (0.020, 0.012, 0.010)
    level = (1.0, 0.25, 1.5, 0.05, 0.05, 0.05, 0.05, 0.05, 0.6, 0.0)
    st = [[0.0, 0.0] for _ in a1]
    next_pulse = 2400
    period = 380
    noise = 1
    for i in range(n):
        x = 0.0
        if i == next_pulse:
            x = level[(i // 7200) % 10]
            period = 340 + (period * 7 + 13) % 90
            next_pulse = i + period
        if i >= 2400:
            noise = (noise * 16807) % 2147483647
            x += 0.004 * (noise / 2147483647 - 0.5)
        y = 0.0
        for k in range(3):
            v = x + a1[k] * st[k][0] + a2[k] * st[k][1]
            st[k][1] = st[k][0]
            st[k][0] = v
            y += gain[k] * v
        out[i] = y
    return out


def limit_envelope(z, look=96):
    """The native stage's look-ahead limiter: sliding minimum, then two boxes."""
    need = np.minimum(1.0, 1.0 / np.maximum(np.abs(z), 1e-12))
    need = np.concatenate([np.ones(look), need, np.ones(look)])
    windows = np.lib.stride_tricks.sliding_window_view(need, look + 1)  # [n-look .. n], n >= 0
    low = np.concatenate([np.ones(look), windows.min(1)])
    box = np.ones(look // 2 + 1) / (look // 2 + 1)
    gain = np.convolve(low, np.convolve(box, box))[look:]
    return z * gain[look:look + len(z)]


def reference(args):
    import torch

    torch.set_num_threads(1)
    sd = load_checkpoint(args.checkpoint)
    window, bands = sd["win"].shape[0], sd["B"].shape[1]
    proto = load_prototype(args.model, window, bands)
    net = proto.Net(sd["inp.weight"].shape[0], args.look)
    net.load_state_dict(sd)
    real, cplx = torch.float32, torch.complex64
    taps_in = proto.ssb(args.input_low, args.input_high, args.input_taps)
    if args.double:
        real, cplx = torch.float64, torch.complex128
        for module in net.modules():
            for table in (module._parameters, module._buffers):
                for name, t in table.items():
                    if t is not None:
                        t = t.detach().to(cplx if t.is_complex() else real)
                        table[name] = torch.nn.Parameter(t) if table is module._parameters else t
        taps_in = taps_in.to(cplx)
    if args.input:
        rate, x = __import__("scipy.io.wavfile", fromlist=["read"]).read(args.input)
        if rate != 48000:
            sys.exit("the input must be 48 kHz")
        scale = 32768.0 if x.dtype == np.int16 else 1.0
        x = (x if x.ndim == 1 else x[:, 0]).astype(np.float32) / np.float32(scale)
    else:
        x = synthetic_voice(int(args.seconds * 48000))
    x = x[:len(x) // 6 * 6]
    low = signal.resample_poly(x.astype(np.float64), 1, 6)
    drive = args.drive * args.amount
    with torch.no_grad():
        z = net(proto.fconv(torch.tensor(low, dtype=cplx)[None], taps_in, len(taps_in) // 2),
                amt=args.amount, drive=drive, passes=args.passes)[0][0].numpy()
    # Up as the native stage does it, with a deeper stop band than the prototype's.
    out = limit_envelope(signal.resample_poly(z.astype(np.complex128), 6, 1,
                                              window=("kaiser", 9.0))).real
    stored = x if args.input else x[:0]
    with open(args.output, "wb") as f:
        f.write(b"AECLREF1" + struct.pack("<4If", len(x), len(stored), len(z), args.stride,
                                          args.amount))
        f.write(np.ascontiguousarray(stored, dtype="<f4").tobytes())
        f.write(np.stack([z.real, z.imag], 1).astype("<f4").tobytes())
        f.write(np.ascontiguousarray(out[::args.stride], dtype="<f4").tobytes())
    print(f"{args.output}: {len(x) / 48000:.2f} s, base peak {np.abs(z).max():.4f}, "
          f"output peak {np.abs(out).max():.4f}, {os.path.getsize(args.output)} bytes")


def verify(args):
    sd = load_checkpoint(args.checkpoint)
    proto = load_prototype(args.model, sd["win"].shape[0], sd["B"].shape[1])
    with open(args.weights, "rb") as f:
        header = f.read(HEADER_BYTES)
    ok = True
    if header[:8] != b"AECLARTY" or struct.unpack("<I", header[8:12])[0] != FORMAT_VERSION:
        sys.exit(f"{args.weights}: not a version {FORMAT_VERSION} weight file")
    names = ("architecture", "rate", "W", "H", "NB", "hid", "look", "passes", "rotator stages",
             "input taps", "clip taps", "rotator Hz", "drive", "start level", "gate", "attack",
             "release", "hold", "leak", "floor")
    layout = "<11I9f"
    for name, got, want in zip(names, struct.unpack(layout, header[48:]),
                               struct.unpack(layout, packed_dimensions(args, proto, sd))):
        if got != want:
            print(f"MISMATCH {name}: the file has {got:g}, this run {want:g}")
            ok = False
    with tempfile.TemporaryDirectory() as folder:
        args.output, args.double, args.stride = os.path.join(folder, "verify.ref"), False, 1
        for args.amount in (1.0, 0.5):
            reference(args)
            sys.stdout.flush()
            ok &= subprocess.run([args.native, "--parity", args.weights,
                                  args.output]).returncode == 0
    print("VERIFIED" if ok else "FAILED: do not use these weights")
    sys.exit(0 if ok else 1)


def random_net(args):
    import torch

    torch.manual_seed(args.seed)
    proto = load_prototype(args.model, args.window, args.bands)
    net = proto.Net(args.hid, args.look)
    torch.nn.init.normal_(net.out.weight, std=0.8)
    torch.nn.init.normal_(net.out.bias, std=0.5)
    torch.save(net.state_dict(), args.output)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    sub = ap.add_subparsers(required=True)

    def chain(p, second="output"):
        p.add_argument("checkpoint")
        p.add_argument(second)
        p.add_argument("--model", required=True, help="the model file it was trained with")
        p.add_argument("--look", type=int, required=True)
        p.add_argument("--drive", type=float, required=True)
        p.add_argument("--passes", type=int, required=True)
        p.add_argument("--input-low", type=float, default=100.0)
        p.add_argument("--input-high", type=float, default=2950.0)
        p.add_argument("--input-taps", type=int, default=81)
        p.add_argument("--rotator-stages", type=int, default=6)
        p.add_argument("--rotator-hz", type=float, default=338.0)

    p = sub.add_parser("export")
    chain(p)
    p.set_defaults(run=export)

    p = sub.add_parser("verify")
    chain(p, "weights")
    p.add_argument("--input", required=True, help="a 48 kHz recording")
    p.add_argument("--native", default="build-shared/tx_clarity_test")
    p.set_defaults(run=verify)

    p = sub.add_parser("reference")
    chain(p)
    p.add_argument("--input")
    p.add_argument("--seconds", type=float, default=1.6)
    p.add_argument("--amount", type=float, default=1.0)
    p.add_argument("--stride", type=int, default=1)
    p.add_argument("--double", action="store_true", help="run the prototype in float64")
    p.set_defaults(run=reference)

    p = sub.add_parser("random")
    p.add_argument("output")
    p.add_argument("--model", required=True)
    p.add_argument("--hid", type=int, default=12)
    p.add_argument("--look", type=int, default=1)
    p.add_argument("--window", type=int, default=192)
    p.add_argument("--bands", type=int, default=24)
    p.add_argument("--seed", type=int, default=1)
    p.set_defaults(run=random_net)

    args = ap.parse_args()
    args.run(args)


if __name__ == "__main__":
    main()
