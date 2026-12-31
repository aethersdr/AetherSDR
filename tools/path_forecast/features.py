"""Geography, sun and geomagnetic inputs for the path forecast. Pure closed-form math so the
same code can be ported line for line to JavaScript and C++. Hour features use mid-hour (H+30 min)."""
import numpy as np
D = np.pi/180
FREQ = {3:3.57,5:5.29,7:7.04,10:10.14,14:14.10,18:18.11,21:21.10,24:24.93,28:28.13}
POLE = (80.8*D, -72.8*D)            # geomagnetic dipole pole, epoch 2025
FRAC = (0.0, 0.17, 0.33, 0.5, 0.67, 0.83, 1.0)

def sun(epoch_s):
    """Declination and Greenwich hour angle (radians) for unix seconds."""
    d = np.asarray(epoch_s, float)/86400.0 - 10957.5
    g = (357.529 + 0.98560028*d)*D
    q = 280.459 + 0.98564736*d
    L = (q + 1.915*np.sin(g) + 0.020*np.sin(2*g))*D
    e = (23.439 - 3.6e-7*d)*D
    ra = np.arctan2(np.cos(e)*np.sin(L), np.cos(L))
    gmst = (18.697374558 + 24.06570982441908*d)*15*D
    return np.arcsin(np.sin(e)*np.sin(L)), np.mod(gmst - ra, 2*np.pi)

def vec(lat, lon):
    return np.stack([np.cos(lat)*np.cos(lon), np.cos(lat)*np.sin(lon), np.sin(lat)], -1)

def core(tlat, tlon, rlat, rlon, band, hour_epoch, f107, ap24, ap3):
    """All arrays, degrees; hour_epoch = unix seconds at the start of the hour."""
    a = vec(np.asarray(tlat, float)*D, np.asarray(tlon, float)*D)
    b = vec(np.asarray(rlat, float)*D, np.asarray(rlon, float)*D)
    w = np.arccos(np.clip((a*b).sum(-1), -1, 1)); s = np.maximum(np.sin(w), 1e-6)
    dist = w*6371.0
    t = np.asarray(hour_epoch, float) + 1800
    dec, gha = sun(t); dec3, gha3 = sun(t - 3*3600); decp, ghap = sun(t + 3600)
    def sv(dc, gh): return vec(dc, -gh)
    s0, s3, s1 = sv(dec, gha), sv(dec3, gha3), sv(decp, ghap)
    pole = vec(np.array(POLE[0]), np.array(POLE[1]))
    el, ml = [], []
    for f in FRAC:
        p = (np.sin((1-f)*w)/s)[:, None]*a + (np.sin(f*w)/s)[:, None]*b
        el.append((p*s0).sum(-1)); ml.append(np.abs(np.arcsin(np.clip(p@pole, -1, 1)))/D)
        if f == 0.5: mid = p
    el = np.stack(el, 1); ml = np.stack(ml, 1)
    ph = 2*np.pi*(t/86400.0 % 365.2425)/365.2425
    midlat = np.arcsin(np.clip(mid[:, 2], -1, 1))/D
    e_dir = a[:, 0]*b[:, 1] - a[:, 1]*b[:, 0]                       # eastward component
    n_dir = b[:, 2]*np.cos(np.asarray(tlat)*D) - np.sin(np.asarray(tlat)*D)*(np.cos(np.asarray(tlat)*D)*0 + (a[:, :2]*b[:, :2]).sum(-1)/np.maximum(np.cos(np.asarray(tlat)*D), 1e-6))
    r = np.hypot(e_dir/np.maximum(np.cos(np.asarray(tlat)*D), 1e-6), n_dir) + 1e-9
    X = dict(freq=np.vectorize(FREQ.get, otypes=[float])(band), dist=dist, hops=np.ceil(dist/3000.0),
        el_tx=el[:, 0], el_rx=el[:, -1], el_mid=el[:, 3], el_a=el[:, 1], el_b=el[:, 5],
        el_min=el.min(1), el_max=el.max(1), el_mean=el.mean(1), dayfrac=(el > -0.1).mean(1),
        el_mid3=(mid*s3).sum(-1), el_mid1=(mid*s1).sum(-1), el_tx3=(a*s3).sum(-1), el_rx3=(b*s3).sum(-1),
        ml_max=ml.max(1), ml_mid=ml[:, 3], ml_tx=ml[:, 0], ml_rx=ml[:, -1],
        midlat=midlat, ssin=np.sin(ph), scos=np.cos(ph),
        hemi=np.cos(ph)*np.sign(midlat), az_e=e_dir/np.maximum(np.cos(np.asarray(tlat)*D), 1e-6)/r, az_n=n_dir/r,
        f107=np.asarray(f107, float), ap24=np.asarray(ap24, float), ap3=np.asarray(ap3, float))
    return X
