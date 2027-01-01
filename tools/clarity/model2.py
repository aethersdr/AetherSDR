"""Clarity network: causal per-band gains, then a fixed phase rotator and an envelope clip+filter. Everything at 8 kHz complex (one-sided)."""
import math, numpy as np, torch, torch.nn as nn, torch.nn.functional as F
from scipy import signal
import os
FR = 8000; W = int(os.environ.get('NW', 192)); H = 64; NB = int(os.environ.get('NB', 24)); LO, HI = float(os.environ.get('NLO', 200)), float(os.environ.get('NHI', 2850))
HOLD, LEAK, FLOOR_DB = 60, 10**(-20*H/FR/10), -52.   # 0.48 s hold, then 20 dB/s, down to a room-noise floor
def ssb(lo, hi, n, beta=5.0):
    h = signal.firwin(n, (hi-lo)/2, fs=FR, window=('kaiser', beta)); k = np.arange(n)-(n-1)/2
    return torch.tensor(2*h*np.exp(2j*np.pi*(lo+hi)/2*k/FR), dtype=torch.complex64)
def fconv(z, h, delay=0):             # FFT convolution along time, output advanced by `delay`
    n = z.shape[-1]+len(h)-1; m = 1 << (n-1).bit_length(); y = torch.fft.ifft(torch.fft.fft(z, m)*torch.fft.fft(h.to(z.device), m)); return y[..., delay:delay+z.shape[-1]]
def rotator(stages=6, f0=338., n=512):
    t = math.tan(math.pi*f0/FR); c = (t-1)/(t+1); x = np.zeros(n); x[0] = 1
    for _ in range(stages): x = signal.lfilter([c, 1], [1, c], x)
    return torch.tensor(x, dtype=torch.complex64)
class Net(nn.Module):
    def __init__(s, hid=96, look=1):
        super().__init__(); s.look = look
        f = np.arange(W//2+1)*FR/W; mel = lambda f: 1127*np.log(1+f/700); e = np.linspace(mel(150), mel(2900), NB); m = mel(f); T = np.stack([np.interp(m, e, np.eye(NB)[i]) for i in range(NB)], 1)
        s.register_buffer('B', torch.tensor(T, dtype=torch.float32)); s.register_buffer('BE', torch.tensor(T/np.maximum(T.sum(0), 1e-6), dtype=torch.float32))
        s.register_buffer('win', torch.sqrt(torch.hann_window(W))); s.register_buffer('h', ssb(LO, HI, 81)/2); s.register_buffer('rot', rotator())
        s.inp = nn.Linear(2*NB+1, hid); s.gru = nn.GRU(hid, hid, batch_first=True); s.out = nn.Linear(hid, NB+1)
        nn.init.zeros_(s.out.weight); fc = 700*(np.exp(e/1127)-1); g0 = 8/(1+(1200/fc)**2.5)-4
        s.g0 = nn.Parameter(torch.tensor(g0, dtype=torch.float32)); nn.init.zeros_(s.out.bias)
    def gains(s, E):                   # E: B,T,NB band power -> dB gains
        FLOOR = 10**(FLOOR_DB/10); L = 10*torch.log10(E+1e-9); a = E.mean(-1); v = []; x = a[:, 0]*0+1e-2
        c = x*0                       # frames since speech last opened the gate; after HOLD the reference leaks down, never under FLOOR
        for t in range(a.shape[1]):
            o = a[:, t] > .05*x; c = torch.where(o, 0*c, c+1)
            x = torch.where(o, x+(a[:, t]-x)*torch.where(a[:, t] > x, .1, .012), torch.where(c > HOLD, torch.maximum(x*LEAK, torch.clamp(x, max=FLOOR)), x)); v.append(x)
        R = 10*torch.log10(torch.stack(v, 1)+1e-9)[..., None]; X = torch.cat([(L-R)/12, F.pad((L[:, 1:]-L[:, :-1]), (0, 0, 1, 0))/12, (R+20)/12], -1)
        y, _ = s.gru(torch.tanh(s.inp(X))); y = s.out(y); lev = 20*torch.tanh(y[..., NB:]/2)
        comp = .6*torch.clamp(R-10*torch.log10(E.mean(-1, keepdim=True)+1e-9), -10, 18)
        return -R + s.g0 + 15*torch.tanh(y[..., :NB]/3) + lev + comp
    def forward(s, z, amt=1.0, drive=10., passes=3):
        n = z.shape[-1]; z = F.pad(z, (W, 2*W+s.look*H+(-(n+3*W+s.look*H-W))%H)); fr = z.unfold(-1, W, H)*s.win; X = torch.fft.fft(fr)[..., :W//2+1]
        E = (X.abs()**2)@s.BE/W; g = s.gains(F.pad(E, (0, 0, 0, 0))); g = torch.cat([g[:, s.look:], g[:, -1:].expand(-1, s.look, -1)], 1)
        G = 10**((g*amt)@s.B.T/20); Y = F.pad(X*G, (0, W-W//2-1)); y = torch.fft.ifft(Y)*s.win
        T = y.shape[1]; o = F.fold(torch.cat([y.real, y.imag], 0).transpose(1, 2), (1, (T-1)*H+W), (1, W), stride=(1, H))[:, 0, 0]; b = z.shape[0]
        z = torch.complex(o[:b], o[b:])/(W/2/H); z = fconv(z, s.rot)[..., W:W+n]; z = z*10**(drive/20)
        for _ in range(passes): z = fconv(z/torch.clamp(z.abs(), min=1), s.h, 40)
        return z, g
