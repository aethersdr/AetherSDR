"""Wide clarity network, 16 kHz complex. Same 41.7 Hz bins and 8 ms frames as model2; its 24 bands plus 10 more up to 6 kHz; passband (lo, hi) given at run time.
At 200..2850 Hz with weights from widen() it reproduces model2."""
import math, numpy as np, torch, torch.nn as nn, torch.nn.functional as F
from scipy import signal
FR = 16000; Q = 2; W = 384; H = 128; N0 = 24; NB = 34; LO, HI = 215., 2820.   # keeps 99% bandwidth level with the strongest existing chain
HOLD, LEAK, FLOOR_DB = 60, 10**(-20*H/FR/10), -52.
def ssb(lo, hi, n, beta=5.0):
    h = signal.firwin(n, (hi-lo)/2, fs=FR, window=('kaiser', beta)); k = np.arange(n)-(n-1)/2
    return torch.tensor(2*h*np.exp(2j*np.pi*(lo+hi)/2*k/FR), dtype=torch.complex64)
def fconv(z, h, delay=0):
    n = z.shape[-1]+len(h)-1; m = 1 << (n-1).bit_length(); y = torch.fft.ifft(torch.fft.fft(z, m)*torch.fft.fft(h.to(z.device), m)); return y[..., delay:delay+z.shape[-1]]
def rotator(stages=6, f0=338., n=512*Q):
    t = math.tan(math.pi*f0/FR); c = (t-1)/(t+1); x = np.zeros(n); x[0] = 1
    for _ in range(stages): x = signal.lfilter([c, 1], [1, c], x)
    return torch.tensor(x, dtype=torch.complex64)
MEL = lambda f: 1127*np.log(1+f/700); STEP = (MEL(2900)-MEL(150))/(N0-1); EDGES = MEL(150)+STEP*np.arange(NB); FC = 700*(np.exp(EDGES/1127)-1)
TOP = 7.13
class Net(nn.Module):
    def __init__(s, hid=96, look=1):
        super().__init__(); s.look = look; m = MEL(np.arange(W//2+1)*FR/W); T = np.stack([np.interp(m, EDGES, np.eye(NB)[i]) for i in range(NB)], 1)
        s.register_buffer('B', torch.tensor(T, dtype=torch.float32)); s.register_buffer('BE', torch.tensor(T/np.maximum(T.sum(0), 1e-6), dtype=torch.float32))
        s.register_buffer('win', torch.sqrt(torch.hann_window(W))); s.register_buffer('rot', rotator())
        s.inp = nn.Linear(2*NB+3, hid); s.gru = nn.GRU(hid, hid, batch_first=True); s.out = nn.Linear(hid, NB+1); s.g0 = nn.Parameter(torch.zeros(NB))
    def gains(s, E, lo, hi):
        on = np.flatnonzero(FC <= hi+90); on = on[(FC[on] >= lo-60) | (on >= on[-1]-3)]; i0, i1 = int(on[0]), int(on[-1]); M = torch.zeros(NB, device=E.device); M[i0:i1+1] = 1
        FLOOR = 10**(FLOOR_DB/10); L = 10*torch.log10(E+1e-9); wt = M.clone(); wt[i1] = 10**(-TOP/10); a = (E*wt).sum(-1)/M.sum(); v = []; x = a[:, 0]*0+1e-2; c = x*0
        for t in range(a.shape[1]):
            o = a[:, t] > .05*x; c = torch.where(o, 0*c, c+1)
            x = torch.where(o, x+(a[:, t]-x)*torch.where(a[:, t] > x, .1, .012), torch.where(c > HOLD, torch.maximum(x*LEAK, torch.clamp(x, max=FLOOR)), x)); v.append(x)
        R = 10*torch.log10(torch.stack(v, 1)+1e-9)[..., None]; p = torch.ones_like(R)
        X = torch.cat([(L-R)/12*M, F.pad((L[:, 1:]-L[:, :-1]), (0, 0, 1, 0))/12*M, (R+20)/12, p*(lo-LO)/200, p*(hi-HI)/3150], -1)
        y, _ = s.gru(torch.tanh(s.inp(X))); y = s.out(y); lev = 20*torch.tanh(y[..., NB:]/2); comp = .6*torch.clamp(R-10*torch.log10(a[..., None]+1e-9), -10, 18)
        g = -R+s.g0+15*torch.tanh(y[..., :NB]/3)+lev+comp; return g[..., torch.arange(NB, device=g.device).clamp(i0, i1)]   # bands outside the passband follow the nearest one inside
    def forward(s, z, amt=1.0, drive=10., passes=3, lo=LO, hi=HI):
        n = z.shape[-1]; z = F.pad(z, (W, 2*W+s.look*H+(-(n+3*W+s.look*H-W))%H)); fr = z.unfold(-1, W, H)*s.win; X = torch.fft.fft(fr)[..., :W//2+1]
        s.E = E = (X.abs()**2)@s.BE/(W*Q); g = s.gains(E, lo, hi); g = torch.cat([g[:, s.look:], g[:, -1:].expand(-1, s.look, -1)], 1)
        G = 10**((g*amt)@s.B.T/20); Y = F.pad(X*G, (0, W-W//2-1)); y = torch.fft.ifft(Y)*s.win
        T = y.shape[1]; o = F.fold(torch.cat([y.real, y.imag], 0).transpose(1, 2), (1, (T-1)*H+W), (1, W), stride=(1, H))[:, 0, 0]; b = z.shape[0]
        z = torch.complex(o[:b], o[b:])/(W/2/H); z = fconv(z, s.rot)[..., W:W+n]; z = z*10**(drive/20); h = ssb(lo, hi, 80*Q+1)/2
        for _ in range(passes): z = fconv(z/torch.clamp(z.abs(), min=1), h, 40*Q)
        return z, g
def widen(sd, hid=96, look=1):        # model2 weights -> model3 weights that do the same at 200..2850 Hz
    net = Net(hid, look); o = net.state_dict(); A = torch.zeros_like(o['inp.weight']); w = sd['inp.weight']
    A[:, :N0] = w[:, :N0]; A[:, NB:NB+N0] = w[:, N0:2*N0]; A[:, 2*NB] = w[:, 2*N0]; o['inp.weight'] = A; o['inp.bias'] = sd['inp.bias']-w[:, N0-1]*TOP/12   # model2's top band averaged in empty bins up to 4 kHz
    for k in sd:
        if k.startswith('gru'): o[k] = sd[k]
    j = torch.tensor(list(range(N0))+[N0-1]*(NB-N0)); O = sd['out.weight'][j]*1.; b = sd['out.bias'][j]*1.; o['out.weight'] = torch.cat([O, sd['out.weight'][N0:]]); o['out.bias'] = torch.cat([b, sd['out.bias'][N0:]]); o['g0'] = sd['g0'][j]*1.   # new bands start by following the top band
    return o
