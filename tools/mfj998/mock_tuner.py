# Mock MFJ-998 with state, for conn_harness. Usage:
#   mock_tuner.py <link to create> <log file> <mode> [seconds]
# Behaviour, from the station captures ("MFJ-998 serial protocol reference",
# 2026-12-20) and the owner's tests:
#  - asleep it answers nothing but a 00, which it answers FA and a no-power
#    record with its flags; it sleeps (FB) ~98 ms after the last byte;
#  - on the air a frame is answered only after a 00 (answered FA while
#    awake); without it the frame is lost;
#  - 02 / 03 0d nn step C / L by nn (BCD, relative), reply = the new count;
#    04 00 toggles the capacitor side (reply = new side);
#  - 05 01 is the native bypass toggle: engaged -> bypassed (C 0 / L 0,
#    reply 05 01 00 00, flags 0C); bypassed -> engaged with the match in use
#    before (reply 05 01 01 00, flags 1C). It sends no status record. A
#    settings write (21 03 / 06 / 14) from bypass engages the held match;
#  - reads 10 40 (SWR), 10 41 / 10 42, 10 43 (01 00 engaged, 00 00 bypassed
#    or C 0 / L 0), 11 00 / 01 / 02 / 03 / 05 / 06 / 14 / 16, and 11 80 for
#    the last measured frequency (answered 11 81 42 25: 14.225 MHz);
#  - tune 06 01 with RF: 06 01 00 00, then 06 00 00 10 1.5 s later;
#  - with RF, a power record every 200 ms (auto-status).
# Modes:
#  idle; rfawake (RF from 0.3 s, 9.5 W reports); rfhigh (90 W from 3 s); rflow (3 W from 3 s); rfampoff (9.5 W from 3 s, amp relay off); rfbadswr (SWR 3.5); mute30 is on the air from 3 s; rflate / rflatemute (RF from 3 s; the
#  latter drops the first on-air write, not carried out); mutestep (the
#  first step's reply is lost, the step is carried out); bypassed (starts
#  bypassed, nothing held: a toggle engages at C 0 / L 0); chainmiss (the
#  first 10 42 after a 05 01 gets no reply); sleepafter (sleeps right after
#  the first 05 01 reply, as FlexWeb's mock15); togglemute (the first 05 01
#  reply is lost, the toggle is carried out); recall (7 s: the network is
#  engaged again from the front panel); antchange (7 s: ANT 2 from the front
#  panel); burst (7 s: 1.5 s of RF at 3.8 W); autotune (7 s: an AUTO tune with
#  RF); tunemute (tune requests get no answer); ssb; ffzero; mute30 (STORE
#  gets no answer); nofa (the first wake byte gets no FA); fbwake (the
#  first wake byte meets the tuner going to sleep: FB, no FA); jump (RF; the
#  first on-air 00 is followed at once by a 50 W report); peak (RF; a 50 W
#  report after every on-air 00 from 3.45 s); tuneduring (an
#  AUTO tune starts instead of the first C step's reply; nothing moves).
# badburst: burst with SWR 3.5.
# blackout: the first 05 01 is carried out, then the tuner answers nothing
# for 5 s (its state cannot be read back).
# ffsparse: a report on one wake in four, and one after every 10 43 reply;
# ffnone: no report at all (no 0 W evidence: commands are not sent).
# Replies come RL after the frame (30-60 ms on the tuner).
# A mode may end in +slow (idle+slow): the station's timing on 2026-12-20 -
# replies ~390 ms after the frame, and the wake's no-power record arriving
# in two pieces 20 ms apart.
# A mode may end in @speed (idle@57600): the tuner's serial speed (4800 by
# default). Bytes sent at another speed are noise to it: unanswered, and a
# wake byte gets a garbled byte back. 11 15 reads the speed's index. Mode
# dead: never answers; speedchange: 4800, then 9600 from 7 s.
import os, pty, sys, time, select, tty, termios
m, s = pty.openpty(); tty.setraw(s)
os.symlink(os.ttyname(s), sys.argv[1])
log = open(sys.argv[2], "w")
mode, _, speed = sys.argv[3].partition("@")
mode, _, extra = mode.partition("+")
SLOW = extra == "slow"
TS = int(speed) if speed else 4800
SPEEDS = [4800, 9600, 19200, 38400, 57600]
BCONST = {termios.B4800: 4800, termios.B9600: 9600, termios.B19200: 19200, termios.B38400: 38400, termios.B57600: 57600}
def pc_speed():
    try: return BCONST.get(termios.tcgetattr(s)[4], 0)
    except Exception: return 0
runfor = float(sys.argv[4]) if len(sys.argv) > 4 else 12
# 12 C steps = 186 pF, 9 L steps = 0.85 uH
st = {"Cs": 12, "Ls": 9, "side": 0, "ant": 0, "relay": 1, "mode": 0, "as": (0, 0),
      "net": 1, "held": None, "sticky": 1}
if mode == "rfampoff":
    st["relay"] = 0   # Amplifier Bypass Control off at the tuner
if mode == "bypassed":
    st.update(Cs=0, Ls=0, side=1, net=0)
def cpf(): return int(st["Cs"] * 15.5)
def lhund(): return int(st["Ls"] * 9.5)
def engaged(): return 1 if (st["net"] and (st["Cs"] or st["Ls"])) else 0
def unbypass():
    # A settings write takes the tuner out of bypass (6 of 6 in the native
    # logs, 2026-12-20): the held match is back.
    if not st["net"] and st["held"]:
        st["Cs"],st["Ls"],st["side"]=st["held"]; st["net"]=1
def flags(): return (0x10 if engaged() else 0) | (0x0C if st["relay"] else 0) | (1 if st["ant"] else 0)
def bcd(v): return bytes([((v//1000)<<4)|((v//100)%10), (((v//10)%10)<<4)|(v%10)])
def unbcd(b): return (b[0]>>4)*1000+(b[0]&15)*100+(b[1]>>4)*10+(b[1]&15)
def fr(b): return b"\xFE\xFE"+b+bytes([(-sum(b))&255])+b"\xFD"
def clamp(v): return max(0, min(255, v))
def say(t, what): log.write(f"{t:.3f} {what}\n"); log.flush()
RL = 0.39 if SLOW else 0.035
buf=b""; last=None; awake=False; t0=time.time()
once=set()
sentrf=False
rf_at = {"rfawake":0.3, "rfhigh":3.0, "rflow":3.0, "rfampoff":3.0, "rfbadswr":0.3, "mute30":3.0, "rflate":3.0, "rflatemute":3.0, "tunemute":3.0, "jump":0.3, "peak":0.3}.get(mode)
rf = False
muted = False
sentk=-1
inword=False   # ssb: a word is on the air
pre00=False    # on the air: a 00 came before this frame
tune_end=None  # time to send 06 00 (tune finished)
next_rec=0.0   # next auto-status record while RF is on
done_event=False
while time.time()-t0 < runfor:
    r,_,_ = select.select([m],[],[],0.01); now=time.time(); t=now-t0
    if mode=="speedchange" and TS==4800 and t >= 7.0:
        TS=9600; say(t, "EVENT front-panel serial speed 9600")
    if mode=="ssb":
        # 4.0 s: five words of 0.4 s with 0.3 s pauses (FB in each), then a
        # 2 s silence, then one more word at 9.0 s (a second over).
        inword=False
        for ws in [4.0,4.7,5.4,6.1,6.8,9.0]:
            if ws <= t < ws+0.4:
                inword=True
                k=int((t-ws)/0.2)
                if not awake: os.write(m,b"\xFA"+bytes.fromhex("FF5000000A1C")); awake=True; sentk=-1
                if k!=sentk: sentk=k; os.write(m,bytes([0xFF,0x01,0x20+k*0x10,0x00,0x05,0x1C]))
            elif ws+0.4 <= t < ws+0.42 and awake:
                os.write(m,bytes.fromhex("FF000000001C")); time.sleep(0.1); os.write(m,b"\xFB"); awake=False
    if rf_at is not None and not sentrf and t>rf_at:
        os.write(m,b"\xFA"+bytes([0xFF,0x01,0,0,0,flags()])); awake=True; sentrf=True; rf=True; next_rec=t+0.2
    if rf and t >= next_rec and mode == "rfhigh":
        os.write(m,bytes([0xFF,0x09,0x00,0x00,0x50,flags()])); next_rec=t+0.2   # 90 W
    if rf and t >= next_rec and mode == "rflow":
        os.write(m,bytes([0xFF,0x00,0x30,0x00,0x01,flags()])); next_rec=t+0.2   # 3 W
    if rf and t >= next_rec and mode in ("rfawake","rflate","rflatemute","autotune","tunemute","jump","peak","rfbadswr","mute30","rfampoff"):
        os.write(m,bytes([0xFF,0x00,0x95,0x00,0x05,flags()])); next_rec=t+0.2   # 9.5 W
    if rf and t >= next_rec and mode in ("burst","badburst"):
        # 3.8 W, under AUTO's 5 W: the tuner stays bypassed (native log
        # 2026-12-20 16:23:19) and RESTORE still brings the snapshot back.
        os.write(m,bytes([0xFF,0x00,0x38,0x00,0x01,flags()])); next_rec=t+0.2
    # Front-panel and RF events at 7 s
    if not done_event and t >= 7.0 and mode in ("recall","antchange","burst","badburst","autotune"):
        done_event=True
        if mode=="recall":       # a short TUNE press brings the last match back
            if st["held"]: st["Cs"], st["Ls"], st["side"] = st["held"]
            st["net"]=1; say(t, "EVENT front-panel recall")
            os.write(m,b"\xFA"+bytes([0xFF,0,0,0,0,flags()])); time.sleep(0.1); os.write(m,b"\xFB")
        elif mode=="antchange":
            st["ant"]=1; say(t, "EVENT front-panel ANT 2")
            os.write(m,b"\xFA"+bytes([0xFF,0,0,0,0,flags()])); time.sleep(0.1); os.write(m,b"\xFB")
        elif mode in ("burst","badburst"):
            say(t, "EVENT RF burst"); os.write(m,b"\xFA"+bytes([0xFF,0,0,0,0,flags()])); awake=True; rf=True; next_rec=t
        elif mode=="autotune":
            say(t, "EVENT AUTO tune"); os.write(m,b"\xFA"+fr(bytes([6,1,1,0]))); awake=True; rf=True
            next_rec=t+0.05; tune_end=now+1.0
    if mode in ("burst","badburst","autotune") and rf and t >= 8.5:
        os.write(m,bytes([0xFF,0,0,0,0,flags()])); time.sleep(0.1); os.write(m,b"\xFB"); awake=False; rf=False
    if tune_end is not None and now >= tune_end:
        os.write(m,fr(bytes([6,0,0,0x10]))); tune_end=None; last=now
    if r:
        d=os.read(m,100); last=now
        if mode=="dead":
            continue
        if pc_speed() != TS:
            say(t, f"NOISE at {pc_speed()} ({d.hex(' ').upper()})")
            if b"\x00" in d: time.sleep(0.004); os.write(m,b"\x9A")   # a garbled FA
            continue
        if st.get("deaf_until",0) > t:
            say(t, f"DEAF ({d.hex(' ').upper()})"); continue
        for b in d:
            say(t, f"RX {b:02X}")
            if not awake and b==0 and mode=="nofa" and "nofa" not in once and t > 3:
                once.add("nofa"); say(t, "WAKE IGNORED"); continue
            if not awake and b==0 and mode=="fbwake" and "fbwake" not in once and t > 3:
                once.add("fbwake"); time.sleep(0.003); os.write(m,b"\xFB"); say(t, "FB INSTEAD OF FA"); continue
            if not awake and b==0:
                # The 998 sends a no-power record with its flags at a wake.
                time.sleep(0.0045)
                st["wakes"]=st.get("wakes",0)+1
                if mode=="ffnone" or (mode=="ffsparse" and st["wakes"]%4):
                    os.write(m,b"\xFA")   # no report on this wake
                elif SLOW:
                    os.write(m,b"\xFA\xFF\x00\x00"); time.sleep(0.02); os.write(m,bytes([0,0,flags()]))
                else:
                    os.write(m,b"\xFA"+bytes([0xFF,0,0,0,0,flags()]))
                awake=True; buf=b""
                if mode=="ffzero": time.sleep(0.009); os.write(m,bytes.fromhex("FF0001000018"))
                continue
            if awake and rf and b==0 and not buf:
                # on the air: the 00 is answered FA, and lets the next frame in
                time.sleep(0.002); os.write(m,b"\xFA"); pre00=True
                if (mode=="jump" and "jump" not in once and t > 3.9) or (mode=="peak" and t > 3.45):
                    once.add("jump"); time.sleep(0.008); os.write(m,bytes([0xFF,0x05,0x00,0x00,0x05,flags()]))
                    say(t, "50 W REPORT")
                continue
            buf+=bytes([b])
            if len(buf)>=8 and buf[-1]==0xFD and (sum(buf[-6:-1])&255)==0:
                f=buf[-8:]; buf=b""; b1,b2=f[2],f[3]; x=f[4:6]; rep=None
                say(t, f"FRAME {f.hex(' ').upper()}")
                if not awake:
                    say(t, "ASLEEP (not answered)"); continue
                if rf and not pre00:
                    say(t, "LOST (no 00 first)"); continue
                pre00=False
                if mode=="chainmiss" and b1==0x05: st["armed"]=True
                if mode=="chainmiss" and b1==0x10 and b2==0x42 and st.get("armed") and not muted:
                    muted=True; continue      # one chained read lost
                if b1==0x06 and b2==0x01:
                    if mode=="tunemute": say(t, "TUNE IGNORED"); continue
                    if rf: time.sleep(0.005); os.write(m,fr(bytes([6,1,0,0]))); tune_end=time.time()+1.5; continue
                    rep=fr(bytes([6,1,0x80,0]))   # no RF: refused
                if mode=="rflatemute" and rf and not muted and b1 in (0x02,0x03,0x21,0x30):
                    muted=True; continue      # on the air ~1 in 10: no reply, not carried out
                if mode=="tuneduring" and b1==0x02 and "tune" not in once:
                    once.add("tune"); time.sleep(0.02); os.write(m,fr(bytes([6,1,1,0]))); last=time.time()
                    say(t, "AUTO TUNE STARTED"); continue
                if rep: pass
                elif b1==0x10 and b2==0x40: rep=fr(bytes([0x10,0x40])+bcd((35 if mode in ("rfbadswr","badburst") else 12) if rf else 10))
                elif b1==0x10 and b2==0x41: rep=fr(bytes([0x10,0x41])+bcd(cpf()))
                elif b1==0x10 and b2==0x42: rep=fr(bytes([0x10,0x42])+bcd(lhund()))
                elif b1==0x10 and b2==0x43: rep=fr(bytes([0x10,0x43,engaged(),0]))
                elif b1==0x11 and b2==0x00: rep=fr(bytes([0x11,0x00])+bcd(st["Cs"]))
                elif b1==0x11 and b2==0x01: rep=fr(bytes([0x11,0x01])+bcd(st["Ls"]))
                elif b1==0x11 and b2==0x02: rep=fr(bytes([0x11,0x02,st["side"],0]))
                elif b1==0x11 and b2==0x05: rep=fr(bytes([0x11,0x05,st["sticky"],0]))
                elif b1==0x11 and b2==0x80: rep=fr(bytes([0x11,0x81,0x42,0x25]))
                elif b1==0x11 and b2==0x16: rep=fr(bytes([0x11,0x16])+bytes(st["as"]))
                elif b1==0x11 and b2==0x15: rep=fr(bytes([0x11,0x15,SPEEDS.index(TS),0]))
                elif b1==0x21 and b2==0x16: st["as"]=(x[0],x[1]); rep=f
                elif b1==0x11 and b2 in (3,6,0x14): rep=fr(bytes([0x11,b2,{3:st["ant"],6:st["relay"],0x14:st["mode"]}[b2],0]))
                elif b1 in (0x02,0x03) and b2 in (0,1):
                    k = "Cs" if b1==0x02 else "Ls"
                    st[k] = clamp(st[k] + (unbcd(x) if b2==0 else -unbcd(x)))
                    st["net"]=1
                    rep=fr(bytes([b1,b2])+bcd(st[k]))
                    if mode=="mutestep" and not muted: muted=True; rep=None   # carried out, reply lost
                elif b1==0x04 and b2==0: st["side"]^=1; rep=fr(bytes([4,0,st["side"],0]))
                elif b1==0x05 and b2==1 and x==b"\x00\x00":
                    if engaged():
                        st["held"]=(st["Cs"],st["Ls"],st["side"]); st["Cs"]=0; st["Ls"]=0; st["net"]=0
                        rep=fr(bytes([5,1,0,0]))
                    else:
                        if st["held"]: st["Cs"],st["Ls"],st["side"]=st["held"]
                        st["net"]=1; rep=fr(bytes([5,1,1,0]))
                    if mode=="togglemute" and not muted: muted=True; say(t, "TOGGLE REPLY LOST"); rep=None
                    if mode=="blackout" and not muted:
                        muted=True; rep=None; st["deaf_until"]=t+5.0; say(t, "TOGGLE DONE, THEN SILENT FOR 5 S")
                    if mode=="sleepafter" and not muted and rep:
                        muted=True; time.sleep(0.005); os.write(m,rep); os.write(m,b"\xFB"); awake=False
                        say(t, "SLEPT after the toggle"); rep=None
                elif b1==0x21 and b2==3: unbypass(); st["ant"]=x[0]; rep=f
                elif b1==0x21 and b2==6: unbypass(); st["relay"]=x[0]; rep=f
                elif b1==0x21 and b2==0x14: unbypass(); st["mode"]=x[0]; rep=f
                elif b1==0x30: rep=None if mode=="mute30" else f
                elif b1==0x02: rep=fr(bytes([0,1,2,0]))
                else: rep=fr(bytes([0,1,1,0]))
                if rep and mode=="ffsparse" and b1==0x10 and b2==0x43:
                    rep+=bytes([0xFF,0,0,0,0,flags()])   # a report after the network reply
                if rep: time.sleep(RL); os.write(m,rep); last=time.time()
    if awake and last and now-last>0.098 and not rf and not inword:
        os.write(m,b"\xFB"); awake=False
