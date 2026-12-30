import numpy as np
AP=np.array([0,2,3,4,5,6,7,9,12,15,18,22,27,32,39,48,56,67,80,94,111,132,154,179,207,236,300,400])
class Solar:
    """Three published numbers only: last daily F10.7 (out at 00 UT next day), last daily Ap (out 1 h after the day ends), last 3-hour ap (out 1 h after its end)."""
    def __init__(s,d):
        k=d[['h','ap']].dropna().drop_duplicates('h').sort_values('h'); s.kh=k.h.values+4; s.ap=k.ap.values.astype(float)
        g=lambda c:d[['h',c]].dropna().query(f'{c}>=0').assign(day=lambda x:x.h//24).drop_duplicates('day').sort_values('day')
        f=g('f107obs'); f=f[f.f107obs>0]; s.fh=(f.day.values+1)*24; s.f=f.f107obs.values.astype(float); a=g('Ap'); s.ah=(a.day.values+1)*24+1; s.a=a.Ap.values.astype(float)
    def at(s,T):
        z=lambda h,v:v[np.maximum(np.searchsorted(h,T,'right')-1,0)]
        return z(s.fh,s.f),z(s.ah,s.a),z(s.kh,s.ap)
def nominal(sol):
    """solar inputs of the climatology table: F10.7 rounded to 20, quiet field"""
    return (float(np.round(sol[0]/20)*20),7.,6.)
