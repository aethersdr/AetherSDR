#!/usr/bin/env python3
"""GPU trainer. gtrain.py <out name> [steps=3000 bs=16 drive=10 passes=3 lr=2e-3 hid=96 look=1 init=ckpt evalonly=0 nq=1.0]"""
import sys, os, json, glob, time, random, importlib, numpy as np, soundfile as sf, torch, torch.nn.functional as F
from scipy import signal
from concurrent.futures import ProcessPoolExecutor
import asr
D = os.environ.get('DEV', 'cuda'); R = os.environ.get('CLARITY_WORK', '.')
HF = os.environ.get('HF_DATA', R+'/data/hf')
K = dict(steps=3000, bs=16, drive=10., passes=3, lr=2e-3, hid=96, look=1, init='', evalonly=0, model='model', sec=9.0, n=6000, cap=5.0, smooth=2e-4, pmin=0., pmax=12., spread=1, rec='Whisper', every=250, jump=0, data='hf', nclean=0, wclean=1.0)
for a in sys.argv[2:]: k, v = a.split('=', 1); K[k] = type(K[k])(v)
M = importlib.import_module(K['model']); FR = M.FR; rng = np.random.default_rng(int(time.time()) if K['evalonly'] else 0)
rx = M.ssb(300, 2700, 201, 7.).to(D); wide = M.ssb(100, 2950, 81).to(D); txf = M.ssb(100, 2900, 161, 7.).to(D)/2
def rd(a):
    p, t, sec = a; x, fs = sf.read(p)
    if len(x) > sec*fs: return None
    e = np.square(x[:len(x)//320*320]).reshape(-1, 320).mean(1); x = x/np.sqrt(e[e > e.max()*1e-3].mean())*.1; return np.clip(signal.resample_poly(np.concatenate([np.zeros(fs//4), x, np.zeros(fs//4)]), 1, 2)*16000, -32767, 32767).astype(np.int16), t   # int16 keeps a large corpus small
def corpus():
    L = [(f'{os.path.dirname(HF)}/{d}/'+l.strip().split(' ', 1)[0], l.strip().split(' ', 1)[1]) for d in K['data'].split(',') for l in open(f'{os.path.dirname(HF)}/{d}/all.txt')]; random.Random(1).shuffle(L); L = [(f'{i}.flac', t.lower(), K['sec']) for i, t in L if 5 <= len(t.split()) <= 30]
    with ProcessPoolExecutor(8) as ex: o = [r for r in ex.map(rd, L, chunksize=32) if r]
    return o[:K['n']]
def pad(xs): L = (max(map(len, xs))+255)//256*256; return torch.tensor(np.stack([np.pad(x, (0, L-len(x))) for x in xs]), device=D)
def crandn(sh, g=None): return torch.complex(torch.randn(sh, device=D, generator=g), torch.randn(sh, device=D, generator=g))/2**.5
def augment(x):                       # microphone colour, room noise, level error
    n = x.shape[1]; X = torch.fft.rfft(x); f = torch.linspace(0, FR/2, X.shape[1], device=D)[None]; o = torch.log2(f.clamp(min=50)/1000); b = x.shape[0]; u = lambda a, c: torch.empty(b, 1, device=D).uniform_(a, c)
    G = u(-2.5, 2.5)*o+u(-4, 4)*torch.exp(-((o-u(-2, 1.4))/.7)**2)-10*torch.log10(1+(u(50, 300)/f.clamp(min=20))**4); x = torch.fft.irfft(X*10**(G/20), n)
    N = torch.fft.irfft(torch.fft.rfft(torch.randn_like(x))*10**(-u(0, 5)*o.clamp(-3, 2)/20), n); x = x+N/N.std(1, keepdim=True)*.1*10**(u(-60, -28)/20); x = x*10**(u(-9, 6)/20)
    if K['jump']:                     # level steps and loud thumps, so the level reference must recover
        t = torch.arange(n, device=D)[None]/n; x = x*10**(torch.where((t > u(.2, .8)) & (torch.rand(b, 1, device=D) < .3), u(-14, 6), 0.)/20)
        q = u(0, .6); x = x+(torch.rand(b, 1, device=D) < .15)*((t > q) & (t < q+u(.01, .06)))*torch.randn_like(x)*u(.1, .6)
    return x.clamp(-1, 1)
def fade(z, d, sp, g=None):
    n = z.shape[-1]; m = n//160+300; k = torch.arange(-100, 101, device=D)/50; h = torch.exp(-(np.pi*sp*k)**2); o = 0
    for dl in (0, d):
        w = crandn((z.shape[0], m), g); q = M.fconv(w, h.to(w.dtype))[:, 200:]/h.square().sum().sqrt(); q = F.interpolate(torch.stack([q.real, q.imag], 1), scale_factor=160, mode='linear', align_corners=True)[..., :n]
        o = o+torch.complex(q[:, 0], q[:, 1])*torch.roll(z, dl, -1)
    return o/2**.5
def air(z, pnr, cond=0, g=None):
    z = M.fconv(z, txf, 80); z = z/z.abs().amax(1, keepdim=True)
    if cond: z = fade(z, 8*cond, .5*cond, g)
    z = z+crandn(z.shape, g)*(10**(-pnr/20)*(FR/2700)**.5)[:, None]; y = M.fconv(z, rx, 100).real; y = y/(y.square().mean(1, keepdim=True)+1e-8).sqrt()*.1
    Y = torch.fft.rfft(y); return torch.fft.irfft(F.pad(Y, (0, y.shape[1]//2)), n=2*y.shape[1])*2
V = json.load(open(R+'/data-val/val.json')); PN = (1., 4., 7., 10., 40.)
def vload(n):                         # already processed 24 kHz audio, or the raw input for the network
    o = []
    for v in V:
        p = f"{R}/data-val/{v['id']}.{n}.wav"; x, fs = sf.read(p); x = x[:, 0] if x.ndim > 1 else x; d = v['delay'].get(n, 0)
        if n == 'in': o.append(signal.resample_poly(x, 1, 6).astype(np.float32)); continue
        a, b = int((v['t0']+d-.25)*fs), int((v['t1']+d+.25)*fs); pk = 1.; z = signal.fftconvolve(x, signal.firwin(401, 1400, fs=fs, window=('kaiser', 7.))*2*np.exp(2j*np.pi*1500/fs*(np.arange(401)-200)), 'same'); z = z/np.abs(z).max(); o.append(signal.resample_poly(z[a:b], 1, fs//FR).astype(np.complex64))
    return o
@torch.no_grad()
def vscore(zs, rec):                  # list of per-item complex envelopes (peak 1 over the whole over)
    out = np.zeros((len(rec), len(V), len(PN))); order = np.argsort([v['t1']-v['t0'] for v in V], kind='stable')
    for i in range(0, len(V), 24):       # order and padding come from V alone, so every chain meets the same noise and fades
        ix = order[i:i+24]; L = (int((max(V[j]['t1']-V[j]['t0'] for j in ix)+.55)*FR)+255)//256*256; z = pad([zs[j][:L] for j in ix]+[np.zeros(L, np.complex64)])[:-1]; t = [V[j]['text'] for j in ix]
        for k, p in enumerate(PN):
            for c in (0, 1):
                g = torch.Generator(D).manual_seed(1000*i+10*k+c); w = airv(z, torch.full((len(ix),), p, device=D), c, g)
                for r, m in enumerate(rec): out[r, ix, k] += m.loss(w, t).clamp(max=8).cpu().numpy()/2
    return out
def airv(z, pnr, c, g):               # validation keeps the over's own peak: no per-clip renormalisation
    if c: z = fade(z, 8, .5, g)
    z = z+crandn(z.shape, g)*(10**(-pnr/20)*(FR/2700)**.5)[:, None]; y = M.fconv(z, rx, 100).real; y = y/(y.square().mean(1, keepdim=True)+1e-8).sqrt()*.1
    Y = torch.fft.rfft(y); return torch.fft.irfft(F.pad(Y, (0, y.shape[1]//2)), n=2*y.shape[1])*2
def shift(a, b):                      # dB by which b beats a, from mean loss curves (first four levels)
    p = np.array(PN[:4]); a, b = -np.minimum.accumulate(a[:4]), -np.minimum.accumulate(b[:4]); lo, hi = max(a[0], b[0]), min(a[-1], b[-1])
    if hi <= lo: return float('nan')
    v = np.linspace(lo, hi, 11)[1:-1]; e = np.arange(4)*1e-6; return float(np.mean(np.interp(v, a+e, p)-np.interp(v, b+e, p)))
def report(tag, S, ref, spk, nb=200):
    r = np.random.default_rng(0); u = sorted(set(spk)); ix = {s: [i for i, q in enumerate(spk) if q == s] for s in u}; d = [shift(ref[k].mean(0), S[k].mean(0)) for k in range(len(S))]; b = []
    for _ in range(nb): j = sum((ix[u[q]] for q in r.integers(0, len(u), len(u))), []); b.append(np.mean([shift(ref[k][j].mean(0), S[k][j].mean(0)) for k in range(len(S))]))
    print(f"{tag:14s} by level {S.mean(1).round(2).tolist()}"); print(f"{tag:14s} vs b2: {np.mean(d):+.2f} dB [{np.nanpercentile(b,2.5):+.2f},{np.nanpercentile(b,97.5):+.2f}]  each {' '.join(f'{x:+.2f}' for x in d)}  no-noise loss {S[:, :, 4].mean(1).round(2)}", flush=True); return np.mean(d)
@torch.no_grad()
def netval(net, xs, **kw):
    zs = [None]*len(V); o = np.argsort([len(x) for x in xs])
    for i in range(0, len(V), 24):
        ix = o[i:i+24]; x = pad([xs[j] for j in ix]); z = net(M.fconv(x.to(torch.complex64), wide, 40), **kw)[0]; z = M.fconv(z, txf, 80)
        for q, j in enumerate(ix): v = V[j]; y = z[q, :len(xs[j])]; y = y/y.abs().max(); zs[j] = y[int((v['t0']-.25)*FR):int((v['t1']+.25)*FR)].cpu().numpy()
    return zs
def main():
    if D == 'cuda': torch.cuda.set_per_process_memory_fraction(11.0*2**30/torch.cuda.get_device_properties(0).total_memory)
    torch.manual_seed(0); rec = [getattr(asr, q)() for q in K['rec'].split(',')]
    for r in rec: r.m.to(D); [setattr(r, k, getattr(r, k).to(D)) for k in ('mel', 'win') if hasattr(r, k)]
    spk = [v['spk'] for v in V]; ref = vscore(vload('b2'), rec); np.save(R+'/out/ref.npy', ref); xs = vload('in')
    if K['evalonly']:
        for n in ('b1', 'dx', 'byp'): report(n, vscore(vload(n), rec), ref, spk)
    net = M.Net(K['hid'], K['look']).to(D); kw = dict(drive=K['drive'], passes=K['passes'])
    if K['init']: net.load_state_dict(torch.load(f"{R}/models/{K['init']}.pt", map_location=D))
    report('start', vscore(netval(net, xs, **kw), rec), ref, spk)
    if not K['evalonly']: json.dump({**K, 'NB': M.NB, 'W': M.W}, open(f'{R}/models/{sys.argv[1]}.json', 'w'))   # what a checkpoint needs to be exported
    if K['evalonly']: return
    C = corpus(); C.sort(key=lambda c: len(c[0])); print(len(C), 'clips', sum(p.numel() for p in net.parameters()), 'params', flush=True); opt = torch.optim.AdamW(net.parameters(), K['lr'], weight_decay=1e-4); t0 = time.time(); best = -9; ac = 0
    for i in range(K['steps']):
        for q in opt.param_groups: q['lr'] = K['lr']*min(1, (i+1)/100)*(.5*(1+np.cos(np.pi*i/K['steps']))*.97+.03)
        j = int(rng.integers(0, len(C)-K['bs']*3)); b = [C[q] for q in j+rng.permutation(K['bs']*3)[:K['bs']]]; x = augment(pad([c[0].astype(np.float32)/16000 for c in b])); t = [c[1] for c in b]
        z, g = net(M.fconv(x.to(torch.complex64), wide, 40), **kw); pnr = torch.empty(len(b), device=D).uniform_(K['pmin'], K['pmax']); nc = K['nclean'] or max(1, len(b)//8); pnr[:nc] = torch.empty(nc, device=D).uniform_(25., 50.) if K['nclean'] else 40.
        w = air(z, pnr, int(rng.choice([0, 0, 1, 2]))); l = rec[i % len(rec)].loss(w, t); l = torch.where(l > K['cap'], K['cap']+(l-K['cap'])*.1, l); wt = torch.ones_like(l); wt[:nc] = K['wclean']; loss = (l*wt).mean()+K['smooth']*(g[:, 1:]-g[:, :-1]).square().mean()
        opt.zero_grad(); loss.backward(); torch.nn.utils.clip_grad_norm_(net.parameters(), 1.); opt.step(); ac += loss.item()
        if i % K['every'] == K['every']-1:
            print(f'{i+1} loss {ac/K['every']:.3f} {time.time()-t0:.0f}s ', end=''); ac = 0; s = report(sys.argv[1], vscore(netval(net, xs, **kw), rec), ref, spk); torch.save(net.state_dict(), f'{R}/models/{sys.argv[1]}.pt'); torch.save(net.state_dict(), f'{R}/models/{sys.argv[1]}-{i+1}.pt')
if __name__ == '__main__': main()
