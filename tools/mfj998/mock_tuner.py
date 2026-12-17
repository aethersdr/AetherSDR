# Mock MFJ-998 with state: reads and W9MDB's writes. Echoes each write.
# As measured on the 998 (2026-12-17): set L / set C are echoed but carried
# out only with RF on the line; 02 02 / 02 03 (no L step command) answer
# error 02; C steps are 15.5 pF.
import os, pty, sys, time, select, tty
m, s = pty.openpty(); tty.setraw(s)
os.symlink(os.ttyname(s), sys.argv[1])
log = open(sys.argv[2], "w")
mode = sys.argv[3]
st = {"C": 186, "L": 85, "ant": 0, "relay": 1, "mode": 0, "as": (0, 0)}
def bcd(v): return bytes([((v//1000)<<4)|((v//100)%10), (((v//10)%10)<<4)|(v%10)])
def unbcd(b): return (b[0]>>4)*1000+(b[0]&15)*100+(b[1]>>4)*10+(b[1]&15)
def fr(b): return b"\xFE\xFE"+b+bytes([(-sum(b))&255])+b"\xFD"
buf=b""; last=None; awake=False; t0=time.time()
sentrf=False
# RF on the line from rf_at s (the 998 carries out set L only with RF).
# rfawake: from the start; rflate / rflatemute: after the first reads, at 3 s.
rf_at = {"rfawake":0.3, "rflate":3.0, "rflatemute":3.0}.get(mode)
rf = False
muted = False
sentk=-1
inword=False   # ssb: a word is on the air
while time.time()-t0 < 12:
    r,_,_ = select.select([m],[],[],0.01); now=time.time()
    if mode=="ssb":
        # 4.0 s: five words of 0.4 s with 0.3 s pauses (FB in each), then a
        # 2 s silence, then one more word at 9.0 s (a second over).
        inword=False
        for ws in [4.0,4.7,5.4,6.1,6.8,9.0]:
            if ws <= now-t0 < ws+0.4:
                inword=True
                k=int((now-t0-ws)/0.2)
                if not awake: os.write(m,b"\xFA"+bytes.fromhex("FF5000000A1C")); awake=True; sentk=-1
                if k!=sentk: sentk=k; os.write(m,bytes([0xFF,0x01,0x20+k*0x10,0x00,0x05,0x1C]))
            elif ws+0.4 <= now-t0 < ws+0.42 and awake:
                os.write(m,bytes.fromhex("FF000000001C")); time.sleep(0.1); os.write(m,b"\xFB"); awake=False
    if rf_at is not None and not sentrf and now-t0>rf_at:
        os.write(m,bytes.fromhex("FA")+bytes.fromhex("FF0100000014")); awake=True; sentrf=True; rf=True
    if r:
        d=os.read(m,100); last=now
        for b in d:
            log.write(f"{now-t0:.3f} RX {b:02X}\n"); log.flush()
            if not awake and b==0:
                time.sleep(0.0045); os.write(m,b"\xFA"); awake=True; buf=b""
                if mode=="ffzero": time.sleep(0.009); os.write(m,bytes.fromhex("FF0001000018"))
                continue
            buf+=bytes([b])
            if len(buf)>=8 and buf[-1]==0xFD and (sum(buf[-6:-1])&255)==0:
                f=buf[-8:]; buf=b""; b1,b2=f[2],f[3]; x=f[4:6]; rep=None
                if mode=="rflatemute" and rf and not muted and b1 in (0x02,0x21,0x30):
                    muted=True; continue      # on the air ~1 in 10: no reply, not carried out
                if b1==0x10 and b2==0x41: rep=fr(bytes([0x10,0x41])+bcd(st["C"]))
                elif b1==0x10 and b2==0x42: rep=fr(bytes([0x10,0x42])+bcd(st["L"]))
                elif b1==0x11 and b2==0x16: rep=fr(bytes([0x11,0x16])+bytes(st["as"]))
                elif b1==0x21 and b2==0x16: st["as"]=(x[0],x[1]); rep=f
                elif b1==0x11 and b2 in (3,6,0x14): rep=fr(bytes([0x11,b2,{3:st["ant"],6:st["relay"],0x14:st["mode"]}[b2],0]))
                elif b1==0x21 and b2==0:
                    if rf: st["C"]=unbcd(x) if mode!="badC" else unbcd(x[::-1])
                    rep=f
                elif b1==0x21 and b2==1:
                    if rf: st["L"]=int(unbcd(x)*9.5)
                    rep=f
                elif b1==0x02 and b2 in (0,1): st["C"]+= 15 if b2==0 else -15; rep=f
                elif b1==0x02: rep=fr(bytes([0,1,2,0]))   # no L step command: error 02
                elif b1==0x21 and b2==3: st["ant"]=x[0]; rep=f
                elif b1==0x21 and b2==6: st["relay"]=x[0]; rep=f
                elif b1==0x21 and b2==0x14: st["mode"]=x[0]; rep=f
                elif b1==0x30: rep=None if mode=="mute30" else f
                else: rep=fr(bytes([0,1,1,0]))
                if rep: time.sleep(0.005); os.write(m,rep); last=time.time()
    if awake and last and now-last>0.098 and not rf and not inword:
        os.write(m,b"\xFB"); awake=False
