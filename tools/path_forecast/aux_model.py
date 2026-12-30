import numpy as np
def sig(z): return 1/(1+np.exp(-z))
class Aux:
    """climatology: chance (gated), signal in dB when open, listeners per hour"""
    def __init__(s,ch,sg,re): s.ch,s.sg,s.re=ch,sg,re
    def chance(s,X): return sig(s.ch(X))
    def signal(s,X): return s.sg(X)
    def reach(s,X): return s.re(X)
    @staticmethod
    def logit(p): p=np.clip(p,1e-4,1-1e-4); return np.log(p/(1-p))
