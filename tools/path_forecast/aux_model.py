import numpy as np
def sig(z): return 1/(1+np.exp(-z))
class Aux:
    """climatology: chance (gated), signal in dB when open, listeners per hour"""
    def __init__(self,ch,sg,re): self.ch,self.sg,self.re=ch,sg,re
    def chance(self,X): return sig(self.ch(X))
    def signal(self,X): return self.sg(X)
    def reach(self,X): return self.re(X)
    @staticmethod
    def logit(p): p=np.clip(p,1e-4,1-1e-4); return np.log(p/(1-p))
