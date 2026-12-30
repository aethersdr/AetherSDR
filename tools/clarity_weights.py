#!/usr/bin/env python3
"""Weight files and references for ClientClarity (docs/architecture/tx-clarity.md).

  CHAIN="--model MODEL.py --look 1 --drive 10 --passes 3"
  clarity_weights.py export CKPT.pt OUT.bin $CHAIN
  clarity_weights.py verify CKPT.pt OUT.bin $CHAIN --input 48k.wav
  clarity_weights.py reference CKPT.pt OUT.ref $CHAIN [--input 48k.wav]
                     [--amount 1.0] [--double] [--stride 1]
                     [--passband LO HI] [--change SECONDS LO HI]
  clarity_weights.py random OUT.pt --model MODEL.py --hid 12 --look 1 --seed 1

The model file decides the architecture: narrow (model2.py, 8 kHz inside, one
passband) or wide (model3.py, 16 kHz, a passband chosen at run time). A narrow
checkpoint with a wide model file goes through its widen(). `verify` runs a wide
file at VERIFY_PASSBANDS and with a change of passband under way.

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

FORMAT_VERSION = 2
NARROW, WIDE = 1, 2
HEADER_BYTES = {NARROW: 128, WIDE: 180}
# What the wide prototype has as literals: the scales of the two edge features,
# the highest passband it was trained for, how far outside an edge a band is
# still active (below, above), how many bands below the top one always are, how
# much wider the input band-pass is and its lowest edge.
WIDE_LITERALS = {"low scale": 200.0, "high scale": 3150.0, "max high": 6000.0, "below": 60.0,
                 "above": 90.0, "min bands": 3.0, "margin": 100.0, "floor": 20.0, "beta": 5.0}
VERIFY_PASSBANDS = ((215, 2820), (100, 4000), (100, 6000))
VERIFY_CHANGES = (((215, 2820), (100, 6000)), ((100, 6000), (215, 2820)))
# The level tracker's constants that the prototype has as literals: start level,
# gate, attack, release. The other three it names: HOLD, LEAK and FLOOR_DB.
TRACKER = (1e-2, 0.05, 0.1, 0.012)


def is_wide(proto):
    return hasattr(proto, "FC")


def one_sided_taps(lo, hi, n, rate=8000):
    """The prototype's ssb(): a real signal in, its positive-frequency half out."""
    h = signal.firwin(n, (hi - lo) / 2, fs=rate, window=("kaiser", 5.0))
    k = np.arange(n) - (n - 1) / 2
    return 2 * h * np.exp(2j * np.pi * (lo + hi) / 2 * k / rate)


def rotator_response(stages, f0, n, rate):
    t = np.tan(np.pi * f0 / rate)
    c = (t - 1) / (t + 1)
    x = np.zeros(n)
    x[0] = 1
    for _ in range(stages):
        x = signal.lfilter([c, 1], [1, c], x)
    return x


def tracker_constants(proto):
    leak_db_per_second = -10 * np.log10(proto.LEAK) * proto.FR / proto.H
    return (*TRACKER, float(proto.HOLD), round(leak_db_per_second, 6), float(proto.FLOOR_DB))


def packed_dimensions(args, proto, sd):
    """The header from offset 48: what `export` writes and `verify` expects."""
    wide = is_wide(proto)
    clip_taps = args.input_taps if wide else sd["h"].shape[0]
    fields = struct.pack("<11I2f7f", WIDE if wide else NARROW, proto.FR, sd["win"].shape[0],
                         proto.H, sd["B"].shape[1], sd["inp.weight"].shape[0], args.look,
                         args.passes, args.rotator_stages, args.input_taps, clip_taps,
                         args.rotator_hz, args.drive, *tracker_constants(proto))
    if wide:
        c = WIDE_LITERALS
        fields += struct.pack("<13f", proto.LO, proto.HI, c["low scale"], c["high scale"],
                              c["max high"], proto.TOP, c["below"], c["above"], c["min bands"],
                              c["margin"], c["floor"], c["beta"], proto.Q)
    assert len(fields) == HEADER_BYTES[WIDE if wide else NARROW] - 48
    return fields


def load(args):
    """The prototype module and the checkpoint, widened if it has to be."""
    sd = load_checkpoint(args.checkpoint)
    proto = load_prototype(args.model, sd["win"].shape[0], sd["B"].shape[1])
    if is_wide(proto) and sd["g0"].shape[0] < proto.NB:
        sd = proto.widen(sd, sd["inp.weight"].shape[0], args.look)
    if args.input_taps is None:
        args.input_taps = 161 if is_wide(proto) else 81
    return proto, sd


def export(args):
    proto, sd = load(args)
    wide = is_wide(proto)
    sd = {k: v.numpy() for k, v in sd.items()}
    expected = {"g0", "B", "BE", "win", "rot", "inp.weight", "inp.bias", "out.weight",
                "out.bias", "gru.weight_ih_l0", "gru.weight_hh_l0", "gru.bias_ih_l0",
                "gru.bias_hh_l0"} | (set() if wide else {"h"})
    if set(sd) != expected:
        sys.exit(f"not this architecture; differing tensors: {sorted(set(sd) ^ expected)}")
    window = sd["win"].shape[0]
    bins, bands = sd["B"].shape
    hidden = sd["inp.weight"].shape[0]
    shapes = {"B": (window // 2 + 1, bands), "BE": (window // 2 + 1, bands), "g0": (bands,),
              "inp.weight": (hidden, 2 * bands + (3 if wide else 1)), "gru.weight_ih_l0": (3 * hidden, hidden),
              "gru.weight_hh_l0": (3 * hidden, hidden), "out.weight": (bands + 1, hidden)}
    for name, shape in shapes.items():
        if sd[name].shape != shape:
            sys.exit(f"{name} is {sd[name].shape}, expected {shape}")
    if window % proto.H:
        sys.exit("the window is not a whole number of hops")
    # Everything the model file fixes is a buffer in the checkpoint, so a
    # checkpoint from another model file shows here.
    for name, value in proto.Net(hidden, args.look).named_buffers():
        if value.shape != sd[name].shape or np.abs(value.numpy() - sd[name]).max() > 1e-6:
            sys.exit(f"{name} in the checkpoint is not what {args.model} builds")
    # The rotator ships as its two parameters; the checkpoint's response checks them.
    rot = rotator_response(args.rotator_stages, args.rotator_hz, sd["rot"].shape[0], proto.FR)
    if np.abs(rot - sd["rot"]).max() > 1e-6:
        sys.exit("the checkpoint's rotator is not --rotator-stages / --rotator-hz")

    if wide:
        bands_or_taps = [proto.FC]
    else:
        taps_in, taps = one_sided_taps(args.input_low, args.input_high, args.input_taps), sd["h"]
        bands_or_taps = [np.stack([t.real, t.imag], 1) for t in (taps_in, taps)]
    payload = [sd["win"], sd["B"], sd["BE"], sd["g0"], *bands_or_taps,
               sd["inp.weight"], sd["inp.bias"], sd["gru.weight_ih_l0"], sd["gru.weight_hh_l0"],
               sd["gru.bias_ih_l0"], sd["gru.bias_hh_l0"], sd["out.weight"], sd["out.bias"]]
    body = packed_dimensions(args, proto, sd)
    body += b"".join(np.ascontiguousarray(p, dtype="<f4").tobytes() for p in payload)
    digest = hashlib.sha256(body).digest()
    data = b"AECLARTY" + struct.pack("<2I", FORMAT_VERSION, HEADER_BYTES[WIDE if wide else NARROW])
    data += digest + body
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


def input_taps(proto, args, band):
    """The prototype's band-pass ahead of the network, as its runner builds it."""
    low, high = args.input_low, args.input_high
    if band:
        low = max(WIDE_LITERALS["floor"], band[0] - WIDE_LITERALS["margin"])
        high = band[1] + WIDE_LITERALS["margin"]
    return proto.ssb(low, high, args.input_taps)


def run_with_change(proto, net, x, args, drive, old, new, at):
    """The wide prototype's gains() and forward(), with the passband changing at
    48 kHz sample `at` the way the native stage does it: from the first hop that
    completes there, one hop's fade from the old filters to the new, the network
    and every filter history going on. The prototype has one passband a run, so
    this is a second implementation; each run checks that without a change it is
    the prototype."""
    import torch

    if old != new:
        still = run_with_change(proto, net, x, args, drive, old, old, at)
        taps = input_taps(proto, args, old).to(x.dtype)
        want = net(proto.fconv(x, taps, len(taps) // 2), amt=args.amount, drive=drive,
                   passes=args.passes, lo=old[0], hi=old[1])[0]
        if (still - want).abs().max() > 2e-5:
            sys.exit(f"the step-through is not the prototype: {(still - want).abs().max():.1e}")
    W, H, look, NB, n = proto.W, proto.H, args.look, proto.NB, x.shape[-1]
    center = args.input_taps // 2
    # The hop grid starts where the filters put the first sample.
    ahead = 10 + center
    start = (H - ahead % H) % H
    hop = 0
    while 48000 // proto.FR * ((hop + 1) * H - start - 1) < at:
        hop += 1
    first = hop * H - (start + ahead)

    def fade(a, b, begin):
        w = ((torch.arange(n) - begin + 1) / H).clamp(0, 1).to(a.real.dtype)
        return a + w * (b - a)

    def both(z, taps, begin):
        a, b = (proto.fconv(z, t.to(z.dtype), center) for t in taps)
        return fade(a, b, begin)

    z = both(x, [input_taps(proto, args, b) for b in (old, new)], first)
    z = torch.nn.functional.pad(z, (W, 2 * W + look * H + (-(n + 3 * W + look * H - W)) % H))
    X = torch.fft.fft(z.unfold(-1, W, H) * net.win)[..., :W // 2 + 1]
    E = (X.abs() ** 2) @ net.BE / (W * proto.Q)
    frames, switch = E.shape[1], first // H + 1

    c = WIDE_LITERALS
    mask, weight = torch.zeros(frames, NB), torch.zeros(frames, NB)
    index, edges = torch.zeros(frames, NB, dtype=torch.long), torch.zeros(frames, 2)
    for (lo, hi), span in ((old, slice(0, switch)), (new, slice(switch, None))):
        on = [b for b in range(NB) if proto.FC[b] <= hi + c["above"]]
        on = [b for b in on if proto.FC[b] >= lo - c["below"] or b >= on[-1] - c["min bands"]]
        mask[span, on] = 1
        weight[span, on] = 1
        weight[span, on[-1]] = 10 ** (-proto.TOP / 10)
        index[span] = torch.arange(NB).clamp(on[0], on[-1])
        edges[span] = torch.tensor([(lo - proto.LO) / c["low scale"],
                                    (hi - proto.HI) / c["high scale"]])
    power = ((E * weight).sum(-1) / mask.sum(-1))[0]
    floor = 10 ** (proto.FLOOR_DB / 10)
    level, closed, levels = torch.tensor(TRACKER[0], dtype=E.dtype), 0, []
    for p in power:
        if p > TRACKER[1] * level:
            closed = 0
            level = level + (p - level) * (TRACKER[2] if p > level else TRACKER[3])
        else:
            closed += 1
            if closed > proto.HOLD:
                level = torch.maximum(level * proto.LEAK, torch.clamp(level, max=floor))
        levels.append(level)
    R = 10 * torch.log10(torch.stack(levels) + 1e-9)[None, :, None]
    L = 10 * torch.log10(E + 1e-9)
    delta = torch.zeros_like(L)
    delta[:, 1:] = L[:, 1:] - L[:, :-1]
    y, _ = net.gru(torch.tanh(net.inp(torch.cat(
        [(L - R) / 12 * mask, delta / 12 * mask, (R + 20) / 12, edges[None].to(L.dtype)], -1))))
    y = net.out(y)
    even = 0.6 * torch.clamp(R - 10 * torch.log10(power[None, :, None] + 1e-9), -10, 18)
    g = -R + net.g0 + 15 * torch.tanh(y[..., :NB] / 3) + 20 * torch.tanh(y[..., NB:] / 2) + even
    g = torch.gather(g, 2, index[None])
    g = torch.cat([g[:, look:], g[:, -1:].expand(-1, look, -1)], 1)

    Y = X * 10 ** ((g * args.amount) @ net.B.T / 20)
    y = torch.fft.ifft(torch.nn.functional.pad(Y, (0, W - W // 2 - 1))) * net.win
    z = torch.zeros((frames - 1) * H + W, dtype=y.dtype)
    for t in range(frames):
        z[t * H:t * H + W] += y[0, t]
    z = proto.fconv(z[None] / (W / 2 / H), net.rot)[..., W:W + n] * 10 ** (drive / 20)
    begin = first + H - look * H - W
    for _ in range(args.passes):
        begin -= center
        z = both(z / torch.clamp(z.abs(), min=1),
                 [proto.ssb(*b, args.input_taps) / 2 for b in (old, new)], begin)
    return z


def reference(args):
    import torch

    torch.set_num_threads(1)
    proto, sd = load(args)
    wide, ratio = is_wide(proto), 48000 // proto.FR
    if (args.passband or args.change) and not wide:
        sys.exit("a narrow network has one passband")
    band = tuple(args.passband or (proto.LO, proto.HI)) if wide else None
    net = proto.Net(sd["inp.weight"].shape[0], args.look)
    net.load_state_dict(sd)
    real, cplx = torch.float32, torch.complex64
    taps_in = input_taps(proto, args, band)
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
        # A file cut to its first sample rings before it in a stream and not in
        # the prototype, and the network remembers that for seconds.
        x = np.concatenate([np.zeros(4800, np.float32), x])
    else:
        x = synthetic_voice(int(args.seconds * 48000))
    x = x[:len(x) // 6 * 6]
    low = signal.resample_poly(x.astype(np.float64), 1, ratio)
    change = args.change and (int(args.change[0] * 48000), tuple(args.change[1:]))
    drive = args.drive * args.amount
    with torch.no_grad():
        low = torch.tensor(low, dtype=cplx)[None]
        if change:
            z = run_with_change(proto, net, low, args, drive, band, change[1], change[0])
        else:
            kw = dict(lo=band[0], hi=band[1]) if wide else {}
            z = net(proto.fconv(low, taps_in, len(taps_in) // 2), amt=args.amount, drive=drive,
                    passes=args.passes, **kw)[0]
        z = z[0].numpy()
    # Up as the native stage does it, with a deeper stop band than the prototype's.
    # 121 taps at either rate.
    out = limit_envelope(signal.resample_poly(
        z.astype(np.complex128), ratio, 1,
        window=signal.firwin(121, 1 / ratio, window=("kaiser", 9.0)))).real
    stored = x if args.input else x[:0]
    with open(args.output, "wb") as f:
        f.write((b"AECLREF2" if wide else b"AECLREF1")
                + struct.pack("<4If", len(x), len(stored), len(z), args.stride, args.amount))
        if wide:  # passband, the 48 kHz sample at which it changes (0: never), the new one
            f.write(struct.pack("<5I", *map(int, band), change[0] if change else 0,
                                *map(int, change[1] if change else band)))
        f.write(np.ascontiguousarray(stored, dtype="<f4").tobytes())
        f.write(np.stack([z.real, z.imag], 1).astype("<f4").tobytes())
        f.write(np.ascontiguousarray(out[::args.stride], dtype="<f4").tobytes())
    print(f"{args.output}: {len(x) / 48000:.2f} s, base peak {np.abs(z).max():.4f}, "
          f"output peak {np.abs(out).max():.4f}, {os.path.getsize(args.output)} bytes")


def verify(args):
    proto, sd = load(args)
    wide = is_wide(proto)
    with open(args.weights, "rb") as f:
        header = f.read(HEADER_BYTES[WIDE if wide else NARROW])
    ok = True
    if header[:8] != b"AECLARTY" or struct.unpack("<I", header[8:12])[0] != FORMAT_VERSION:
        sys.exit(f"{args.weights}: not a version {FORMAT_VERSION} weight file")
    names = ("architecture", "rate", "W", "H", "NB", "hid", "look", "passes", "rotator stages",
             "input taps", "clip taps", "rotator Hz", "drive", "start level", "gate", "attack",
             "release", "hold", "leak", "floor")
    layout = "<11I9f"
    if wide:
        names += ("reference low", "reference high", "low scale", "high scale", "max high",
                  "top band dB", "band below", "band above", "min bands", "input margin",
                  "input floor", "Kaiser beta", "power divisor")
        layout += "13f"
    if len(header) != struct.calcsize(layout) + 48:
        sys.exit(f"{args.weights}: too short")
    if struct.unpack("<I", header[48:52])[0] != (WIDE if wide else NARROW):
        sys.exit(f"{args.weights} and {args.model} are not the same architecture")
    for name, got, want in zip(names, struct.unpack(layout, header[48:]),
                               struct.unpack(layout, packed_dimensions(args, proto, sd))):
        if got != want:
            print(f"MISMATCH {name}: the file has {got:g}, this run {want:g}")
            ok = False
    with tempfile.TemporaryDirectory() as folder:
        args.output, args.double, args.stride = os.path.join(folder, "verify.ref"), False, 1
        runs = [(amount, None, None) for amount in (1.0, 0.5)]
        if wide:
            runs = [(amount, band, None) for band in VERIFY_PASSBANDS for amount in (1.0, 0.5)]
            runs += [(1.0, old, (1.5, *new)) for old, new in VERIFY_CHANGES]
        for args.amount, args.passband, args.change in runs:
            if wide:
                print(f"passband {args.passband}, amount {args.amount}"
                      + (f", {args.change[1:]} from {args.change[0]} s" if args.change else ""))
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
    if is_wide(proto):
        torch.nn.init.normal_(net.g0, std=4.0)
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
        p.add_argument("--input-taps", type=int, help="default 81 narrow, 161 wide")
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
    p.add_argument("--passband", type=int, nargs=2, metavar=("LO", "HI"))
    p.add_argument("--change", type=float, nargs=3, metavar=("SECONDS", "LO", "HI"))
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
