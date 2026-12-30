"""One operator, one issue time: inputs for every asked (receiver, band, hour). numpy only.
Uses only the operator's own reports and on-air hours before issue time, locations, own power and published solar values."""
import numpy as np, features as F
BANDS=np.array([80,60,40,30,20,17,15,12,10]); KEYS=np.array([3,5,7,10,14,18,21,24,28]); BI={int(b):i for i,b in enumerate(BANDS)}
HG=np.arange(0,24,3)
W3=np.array([.5**abs(o) for o in range(-3,4)])
def dist(la1,lo1,la2,lo2):
    a=F.vec(np.asarray(la1)*F.D,np.asarray(lo1)*F.D); b=F.vec(np.asarray(la2)*F.D,np.asarray(lo2)*F.D); return np.arccos(np.clip(a@b.T,-1,1))*6371
def geo(tla,tlo,rla,rlo,bi,h,sol,pwr):
    n=len(rla); f=lambda v: np.broadcast_to(np.asarray(v,float),(n,))
    X=F.core(f(tla),f(tlo),rla,rlo,KEYS[bi],np.asarray(h)*3600.,f(sol[0]),f(sol[1]),f(sol[2])); X['pwr']=f(pwr)
    return X
GEO=['freq','dist','hops','el_tx','el_rx','el_mid','el_a','el_b','el_min','el_max','el_mean','dayfrac','el_mid3','el_mid1','el_tx3','el_rx3','ml_max','ml_mid','ml_tx','ml_rx','midlat','ssin','scos','hemi','az_e','az_n','f107','ap24','ap3','pwr'] # ap24 = last daily Ap
def mat(X,names): return np.column_stack([X[k] for k in names]).astype('float32')
def tgeo(tla,tlo,bi,h,sol,pwr):
    """inputs for the expected number of listeners"""
    n=len(h); f=lambda v: np.broadcast_to(np.asarray(v,float),(n,)); t=np.asarray(h)*3600.+1800; v=F.vec(f(tla)*F.D,f(tlo)*F.D); c=[]
    for o in (0,-10800,10800): dc,g=F.sun(t+o); c.append((v*F.vec(dc,-g)).sum(1))
    ph=2*np.pi*(t/86400%365.2425)/365.2425
    return np.column_stack(c+[f(tla),f(tlo),KEYS[bi],f(pwr),f(sol[0]),f(sol[1]),np.sin(ph),np.cos(ph)]).astype('float32')
def table(aux,tla,tlo,pwr,rla,rlo,week,solw,bands):
    """climatology of chance and signal by receiver, band, hour of day, for the week holding the issue time"""
    R=len(rla); nb=len(bands); hh=week*168+72+HG
    r,b,k=[x.ravel() for x in np.meshgrid(np.arange(R),bands,np.arange(8),indexing='ij')]
    X=mat(geo(tla,tlo,rla[r],rlo[r],b,hh[k],solw,pwr),GEO); P=aux.chance(X).reshape(R,nb,8); S=aux.signal(X).reshape(R,nb,8)
    C=np.zeros((R,9,24),'float32'); Z=np.zeros((R,9,24),'float32')
    for a,o in ((P,C),(S,Z)):
        i=np.arange(24)//3; w=(np.arange(24)%3)/3; o[:,bands,:]=a[:,:,i]*(1-w)+a[:,:,(i+1)%8]*w
    return C,Z
def sm(x): return sum(W3[o+3]*np.roll(x,o,-1) for o in range(-3,4))
def lr(o,e,k): return np.log((o+k)/(e+k))
def feats(aux,tla,tlo,pwr,T,solq,solw,ab,ah,an,rr,rb,rh,rs,rla,rlo,qr,qb,qh,tab=None,RA=None):
    """ab,ah,an: own on-air band index, hour, listeners. rr,rb,rh,rs: reports (local receiver index, band, hour, dB).
    RA: None, or on/off history of the asked receivers [band, hours before T (0 = T-1), rank of receiver among the asked]. solq: last published (F10.7, daily Ap, 3 h ap); solw: nominal(solq). Returns dict of columns."""
    pwr=23. if not np.isfinite(pwr) else float(pwr)
    G=geo(tla,tlo,rla[qr],rlo[qr],qb,qh,solq,pwr); XG=mat(G,GEO); P0=aux.chance(XG).astype(float); S0=aux.signal(XG).astype(float)
    X={**G}; X['p0']=aux.logit(P0); X['s0']=S0; L=qh-T; X['lead']=L; hq=qh%24; R=len(rla); n=len(qr)
    if tab is None: tab=table(aux,tla,tlo,pwr,rla,rlo,int(T)//168,solw,np.unique(np.concatenate([ab,qb])).astype(int))
    C,Z=tab
    age=T-ah; rage=T-rh
    X['n_air']=np.full(n,len(np.unique(ah))); X['span']=np.full(n,(T-ah.min())/24 if len(ah) else 0.); 
    def cnt(w,rw,am=None,rm=None):
        A=np.zeros((9,24)); np.add.at(A,(ab,ah%24),w if am is None else w*am); O=np.zeros((R,9,24)); np.add.at(O,(rr,rb,rh%24),rw if rm is None else rw*rm); return A,O
    heard=np.zeros(R,bool); heard[rr]=True
    ones=np.ones(len(ah)); rones=np.ones(len(rh)); A,O=cnt(ones,rones); Ar,Or=cnt(.5**(age/72.),.5**(rage/72.))
    keep=None
    for nm,(a,o) in (('f',(A,O)),('r',(Ar,Or))):
        as_,os_=sm(a),sm(o); E=a*C; es=sm(E)
        a0,o0=a[qb,hq],o[qr,qb,hq]; a1,o1,e1=as_[qb,hq],os_[qr,qb,hq],es[qr,qb,hq]
        pb,pe,pa=o.sum(2),E.sum(2),a.sum(1); 
        r_pb=(pb[qr,qb]+1)/(pe[qr,qb]+1); r_p=(pb.sum(1)[qr]+1)/(pe.sum(1)[qr]+1)
        X['lr_path_'+nm]=np.log(r_p); X['lr_pband_'+nm]=np.log(r_pb); X['lr_slot_'+nm]=lr(o1,e1,.5)
        X['a1_'+nm]=a1; X['r1_'+nm]=(o1+.05)/(a1+.3)
        pr=np.clip(P0*((pb[qr,qb]+2*np.minimum(r_p,3))/(pe[qr,qb]+2)),0,1); X['eb_'+nm]=aux.logit((o1+pr)/(a1+1)); X['avg_'+nm]=aux.logit((o1+.4*P0)/(a1+.4))
        if nm=='f': X['r0']=(o0+.02)/(a0+.2); X['o_path']=pb.sum(1)[qr]; X['o_pband']=pb[qr,qb]; X['pbrate']=(pb[qr,qb]+.1)/(pa[qb]+1); keep=(os_,as_,es)
        # neighbors in distance, in band, and the station as a whole
        X['lr_band_'+nm]=lr(pb.sum(0)[qb],(pe*heard[:,None]).sum(0)[qb],3); X['lr_all_'+nm]=np.full(n,lr(pb.sum(),(pe*heard[:,None]).sum(),3))
    os_,as_,es=keep; base=(os_+.5*C)/(as_+.5)
    # how today differs from the station's own usual pattern
    for w,nm in ((24,'24'),(6,'6'),(3,'3')):
        a,o=cnt(ones,rones,age<=w,rage<=w); e=a*base; ob,eb=(o*heard[:,None,None]).sum(2),(e*heard[:,None,None]).sum(2)
        X['now_band'+nm]=lr(ob.sum(0)[qb],eb.sum(0)[qb],2); X['now_all'+nm]=np.full(n,lr(ob.sum(),eb.sum(),3))
        X['now_path'+nm]=lr(o.sum(2)[qr,qb],e.sum(2)[qr,qb],.5)
        X['now_pany'+nm]=lr(o.sum((1,2))[qr],e.sum((1,2))[qr],.5)
    # own reach near the target now against usual: other receivers, 700 km kernel
    uq,qi=np.unique(qr,return_inverse=True); near=np.exp(-.5*(dist(rla[uq],rlo[uq],rla,rlo)/700)**2)*heard; near[np.arange(len(uq)),uq]=0
    for w in (1,3,24):
        a,o=cnt(ones,rones,age<=w,rage<=w); X[f'near_lr{w}']=lr((near@o.sum(2))[qi,qb],(near@(a*base).sum(2))[qi,qb],1.)
    # last on-air hour on the band and same hour yesterday
    la=np.full(9,-10**6); np.maximum.at(la,ab,ah); lh=np.full((R,9),-10**6); np.maximum.at(lh,(rr,rb),rh)
    X['age_air']=np.minimum(T-la[qb],999); X['age_heard']=np.minimum(T-lh[qr,qb],999); X['heard_last']=np.where(la[qb]>0,(lh[qr,qb]==la[qb])*1.,-1); X['age_any']=np.minimum(T-lh.max(1)[qr],999)
    rep=set(zip(rr.tolist(),rb.tolist(),rh.tolist()))
    # was the far receiver listening at all? share of my on-air days on which it heard me on any band
    dn=(T-1-ah)//24; ud=np.unique(dn); DM=np.zeros((R,40),bool); DM[rr,np.minimum((T-1-rh)//24,39)]=True
    # hours that count only on days when that receiver showed it was up: heard me on this band / on any band that day
    nd=29; da=np.minimum((T-1-ah)//24,nd-1); dr=np.minimum((T-1-rh)//24,nd-1)
    AH=np.zeros((9,24,nd)); AH[ab,ah%24,da]=1; RH=np.zeros((R,9,24,nd),bool); RH[rr,rb,rh%24,dr]=True
    UB=RH.any(2); UA=UB.any(1); wd=.5**(np.arange(nd)/7.)
    ub=UB[qr,qb].astype(float); ua=UA[qr].astype(float); uh=RH[qr].any(1)                       # uh: heard on any band in that very hour
    N1=N2=N3=K1=0.
    for o in range(-3,4):
        j=(hq+o)%24; m=AH[qb,j]*wd*W3[o+3]; N1=N1+(m*ub).sum(1); N2=N2+(m*ua).sum(1); N3=N3+(m*uh[np.arange(n),j]).sum(1); K1=K1+(m*RH[qr,qb,j]).sum(1)
    for nm,N in (('ub',N1),('ua',N2),('uh',N3)): X['up_'+nm]=aux.logit((K1+.4*np.clip(P0*np.exp(np.clip(X['lr_pband_f'],-2,2)),0,.95))/(N+.4)); X['upn_'+nm]=N
    X['ubfr']=(ub.sum(1)+.1)/(np.minimum(AH.sum(1)[qb],1).sum(1)+.5)
    for k in (1,): X[f'h{k}']=np.where((ah==T-k)@(ab[:,None]==qb) if len(ah) else np.zeros(n,bool),np.array([(a,b,T-k) in rep for a,b in zip(qr.tolist(),qb.tolist())])*1.,-1)
    X['daysh']=DM.sum(1)[qr]; X['dayfr']=(DM.sum(1)[qr]+.1)/(len(ud)+.5)
    # signal strength against climatology, shrunk station -> band -> path -> path and band
    res=rs-Z[rr,rb,rh%24] if len(rr) else np.zeros(0)
    ns=len(res); ms=res.sum()/(ns+5); mb=(np.bincount(rb,res,9)+10*ms)/(np.bincount(rb,minlength=9)+10)
    RS=np.zeros((R,9)); RN=np.zeros((R,9)); np.add.at(RS,(rr,rb),res); np.add.at(RN,(rr,rb),1.)
    rb_=res-mb[rb] if ns else res; PR=np.bincount(rr,rb_,R) if ns else np.zeros(R); PN=np.bincount(rr,minlength=R)
    mp=PR[qr]/(PN[qr]+2)+mb[qb]; mpb=(RS[qr,qb]+3*mp)/(RN[qr,qb]+3)
    SS=np.zeros((R,9,24)); SN=np.zeros((R,9,24))
    if ns: w=.5**(rage/120.); np.add.at(SS,(rr,rb,rh%24),res*w); np.add.at(SN,(rr,rb,rh%24),w)
    msl=(sm(SS)[qr,qb,hq]+1.5*mpb)/(sm(SN)[qr,qb,hq]+1.5)
    X.update(g_st=np.full(n,ms),g_band=mb[qb],g_path=mp,g_pband=mpb,g_slot=msl,g_n=np.full(n,min(ns,999)),g_nb=np.minimum(np.bincount(rb,minlength=9)[qb],999),sexp=S0+msl)
    # listeners anywhere against what a typical station would get
    if len(ah):
        c=np.log1p(an)-aux.reach(tgeo(tla,tlo,ab,ah,solw,pwr)); m0=c.sum()/(len(c)+3); m1=(np.bincount(ab,c,9)+4*m0)/(np.bincount(ab,minlength=9)+4); z=age<=24; nz=np.bincount(ab[z],minlength=9)
        m2=(np.bincount(ab[z],c[z],9)+3*m1)/(np.bincount(ab[z],minlength=9)+3)
    else: m0=0.; m1=m2=nz=np.zeros(9)
    X.update(k_st=np.full(n,m0),k_band=m1[qb],k_day=np.where(nz>0,m2-m1,0.)[qb])
    if RA is not None: far(X,aux,P0,RA,C,A,O,Or,ab,ah,T,rr,rb,rh,qr,qb,hq,qi,uq)
    return X
def far(X,aux,P0,RA,C,A,O,Or,ab,ah,T,rr,rb,rh,qr,qb,hq,qi,uq):
    """the same path history, counting only hours when the far receiver was on"""
    U=len(uq); age=T-ah; G=RA[ab,age-1].astype(float) if len(ah) else np.zeros((0,U)); code=ab*24+ah%24
    def V(w):
        M=np.zeros((216,len(ah))); M[code,np.arange(len(ah))]=w; return (M@G).T.reshape(U,9,24)
    Vf,Vr=V(np.ones(len(ah))),V(.5**(age/72.)); base=None
    for nm,v,o in (('f',Vf,O[uq]),('r',Vr,Or[uq])):
        e=v*C[uq]; vs,os_,es=sm(v),sm(o),sm(e); n1,o1,e1=vs[qi,qb,hq],os_[qi,qb,hq],es[qi,qb,hq]; pb,pe=o.sum(2)[qi,qb],e.sum(2)[qi,qb]
        X['f_n_'+nm]=n1; X['f_avg_'+nm]=aux.logit((o1+.4*P0)/(n1+.4)); X['f_eb_'+nm]=aux.logit((o1+np.clip(P0*(pb+2)/(pe+2),0,1))/(n1+1)); X['f_lrpb_'+nm]=lr(pb,pe,1); X['f_lrsl_'+nm]=lr(o1,e1,.5)
        if nm=='f': base=(os_+.5*C[uq])/(vs+.5); X['f_lrpath']=lr(o.sum((1,2))[qi],e.sum((1,2))[qi],1)
    for w in (1,3,24):
        v=V((age<=w)*1.); k=T-rh<=w; o=np.zeros((len(C),9)); np.add.at(o,(rr[k],rb[k]),1.); e=(v*base).sum(2); X[f'f_now{w}']=lr(o[uq][qi,qb],e[qi,qb],.5); X[f'f_nown{w}']=v.sum(2)[qi,qb]
    H=RA.shape[1]; on=RA[qb,:,qi]; d=(np.arange(H)+1); X['f_on24']=on[:,:24].mean(1); X['f_on']=on.mean(1); X['f_age']=np.where(on.any(1),on.argmax(1)+1,999); X['f_onany24']=RA[:,:24].any(0).mean(0)[qi]
