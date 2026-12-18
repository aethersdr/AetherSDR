# Mock MFJ-998 with state, for conn_harness. Usage:
#   mock_tuner.py <link to create> <log file> <mode> [seconds]
# As measured on the 998:
#  - 2026-12-17: set L / set C (21 01 / 21 00) are echoed but carried out
#    only with RF on the line; 02 02 / 02 03 answer error 02.
#  - 2026-12-18: 02 0d nn / 03 0d nn step C / L by nn (BCD, relative), reply
#    = the new step count; 04 00 toggles the capacitor side (reply = new
#    side); 05 00 bypasses (C 0, L 0, flags 1C -> 0C, echoed); 11 00 / 11 01
#    / 11 02 read C steps, L steps and side. C 15.5 pF and L 0.095 uH a step.
#  - 2026-12-18 (update 3): on the air a frame is answered only after a 00
#    (answered FA while awake); without it the frame is lost. Tune 06 01 is
#    answered 06 01 00 00, then 06 00 00 10 (finished, SWR 1.0) 1.5 s later.
# Modes: rfawake (RF from 0.3 s), rflate / rflatemute (RF from 3 s; the
# latter drops the first on-air write, not carried out), mutestep (the first
# step's reply is lost but the step is carried out), bypassed (starts at C 0
# / L 0, side antenna), chainmiss (the first 10 42 after a 05 00 is lost), ssb,
# ffzero, mute30, badC.
import os, pty, sys, time, select, tty
m, s = pty.openpty(); tty.setraw(s)
os.symlink(os.ttyname(s), sys.argv[1])
log = open(sys.argv[2], "w")
mode = sys.argv[3]
runfor = float(sys.argv[4]) if len(sys.argv) > 4 else 12
# 12 C steps = 186 pF, 9 L steps = 0.85 uH
st = {"Cs": 12, "Ls": 9, "side": 0, "ant": 0, "relay": 1, "mode": 0, "as": (0, 0)}
if mode == "bypassed":
    st.update(Cs=0, Ls=0, side=1)
def cpf(): return int(st["Cs"] * 15.5)
def lhund(): return int(st["Ls"] * 9.5)
def flags(): return 0x1C if (st["Cs"] or st["Ls"]) else 0x0C   # bit 4: network in
def bcd(v): return bytes([((v//1000)<<4)|((v//100)%10), (((v//10)%10)<<4)|(v%10)])
def unbcd(b): return (b[0]>>4)*1000+(b[0]&15)*100+(b[1]>>4)*10+(b[1]&15)
def fr(b): return b"\xFE\xFE"+b+bytes([(-sum(b))&255])+b"\xFD"
def clamp(v): return max(0, min(255, v))
buf=b""; last=None; awake=False; t0=time.time()
sentrf=False
rf_at = {"rfawake":0.3, "rflate":3.0, "rflatemute":3.0}.get(mode)
rf = False
muted = False
sentk=-1
inword=False   # ssb: a word is on the air
pre00=False    # on the air: a 00 came before this frame
tune_end=None  # time to send 06 00 (tune finished)
while time.time()-t0 < runfor:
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
    if tune_end is not None and now >= tune_end:
        os.write(m,fr(bytes([6,0,0,0x10]))); tune_end=None; last=now
    if r:
        d=os.read(m,100); last=now
        for b in d:
            log.write(f"{now-t0:.3f} RX {b:02X}\n"); log.flush()
            if not awake and b==0:
                # The 998 sends a no-power record with its flags at a wake.
                time.sleep(0.0045); os.write(m,b"\xFA"+bytes([0xFF,0,0,0,0,flags()])); awake=True; buf=b""
                if mode=="ffzero": time.sleep(0.009); os.write(m,bytes.fromhex("FF0001000018"))
                continue
            if awake and rf and b==0 and not buf:
                # on the air: the 00 is answered FA, and lets the next frame in
                time.sleep(0.002); os.write(m,b"\xFA"); pre00=True
                continue
            buf+=bytes([b])
            if len(buf)>=8 and buf[-1]==0xFD and (sum(buf[-6:-1])&255)==0:
                f=buf[-8:]; buf=b""; b1,b2=f[2],f[3]; x=f[4:6]; rep=None
                log.write(f"{now-t0:.3f} FRAME {f.hex(' ').upper()}\n"); log.flush()
                if rf and not pre00:
                    log.write(f"{now-t0:.3f} LOST (no 00 first)\n"); log.flush(); continue
                pre00=False
                if mode=="chainmiss" and b1==0x05: st["armed"]=True
                if mode=="chainmiss" and b1==0x10 and b2==0x42 and st.get("armed") and not muted:
                    muted=True; continue      # one chained read lost
                if b1==0x06 and b2==0x01 and rf:
                    time.sleep(0.005); os.write(m,fr(bytes([6,1,0,0]))); tune_end=time.time()+1.5; continue
                if mode=="rflatemute" and rf and not muted and b1 in (0x02,0x03,0x21,0x30):
                    muted=True; continue      # on the air ~1 in 10: no reply, not carried out
                if b1==0x10 and b2==0x41: rep=fr(bytes([0x10,0x41])+bcd(cpf()))
                elif b1==0x10 and b2==0x42: rep=fr(bytes([0x10,0x42])+bcd(lhund()))
                elif b1==0x11 and b2==0x00: rep=fr(bytes([0x11,0x00])+bcd(st["Cs"]))
                elif b1==0x11 and b2==0x01: rep=fr(bytes([0x11,0x01])+bcd(st["Ls"]))
                elif b1==0x11 and b2==0x02: rep=fr(bytes([0x11,0x02,st["side"],0]))
                elif b1==0x11 and b2==0x16: rep=fr(bytes([0x11,0x16])+bytes(st["as"]))
                elif b1==0x21 and b2==0x16: st["as"]=(x[0],x[1]); rep=f
                elif b1==0x11 and b2 in (3,6,0x14): rep=fr(bytes([0x11,b2,{3:st["ant"],6:st["relay"],0x14:st["mode"]}[b2],0]))
                elif b1==0x21 and b2 in (0,1): rep=f      # set C / set L: echoed, not carried out with no RF
                elif b1 in (0x02,0x03) and b2 in (0,1):
                    k = "Cs" if b1==0x02 else "Ls"
                    st[k] = clamp(st[k] + (unbcd(x) if b2==0 else -unbcd(x)))
                    rep=fr(bytes([b1,b2])+bcd(st[k]))
                    if mode=="mutestep" and not muted: muted=True; rep=None   # carried out, reply lost
                elif b1==0x02: rep=fr(bytes([0,1,2,0]))   # 02 02 / 02 03: error 02
                elif b1==0x04 and b2==0: st["side"]^=1; rep=fr(bytes([4,0,st["side"],0]))
                elif b1==0x05 and b2==0: st["Cs"]=0; st["Ls"]=0; rep=f
                elif b1==0x21 and b2==3: st["ant"]=x[0]; rep=f
                elif b1==0x21 and b2==6: st["relay"]=x[0]; rep=f
                elif b1==0x21 and b2==0x14: st["mode"]=x[0]; rep=f
                elif b1==0x30: rep=None if mode=="mute30" else f
                else: rep=fr(bytes([0,1,1,0]))
                if rep: time.sleep(0.005); os.write(m,rep); last=time.time()
    if awake and last and now-last>0.098 and not rf and not inword:
        os.write(m,b"\xFB"); awake=False
