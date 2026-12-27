# MFJ-998 test tools

Developer tools for `src/core/Mfj998Connection` (Linux or macOS; they use a pty).

- `mock_tuner.py`: a pty that behaves like the MFJ-998: asleep it answers only a 00 (FA
  and a no-power record, ~4.5 ms later) and sleeps (FB) ~98 ms after its
  last byte; replies come 35 ms after a frame; with RF a frame is answered
  only after a 00, and a power record comes every 200 ms. It models the
  05 01 bypass toggle, 02 / 03 / 04 steps, reads 10 40-43, 11 00-06, 11 14,
  11 16 and 11 80 (answered 11 81 42 25, 14.225 MHz), and tune 06 01.
  `python3 -I mock_tuner.py $PWD/tty0 rx.log <mode> [seconds]`. Modes:
  - idle; rfawake (RF from 0.3 s, 9.5 W reports); rfhigh (90 W from 3 s); rflow (3 W from 3 s); rfampoff (9.5 W from 3 s, amplifier relay off); rfbadswr (SWR 3.5); rflate / rflatemute (RF from 3 s; the
    latter loses the first on-air write); ssb; ffzero;
  - mutestep (the first step is carried out, its reply lost); mute30
    (STORE gets no answer); tunemute (tune requests get no answer);
  - bypassed (starts bypassed); chainmiss (the first L read after the
    toggle gets no answer); sleepafter (sleeps right after the toggle's
    reply); togglemute (the toggle's reply is lost, the toggle carried out);
  - recall / antchange / burst / autotune (at 7 s: the network engaged from
    the front panel, ANT 2, one second of RF, an AUTO tune);
  - any mode+slow, e.g. idle+slow: the slowest timing seen on the tuner -
    replies ~390 ms after the frame, and the wake's no-power record in two
    pieces 20 ms apart (the frame must wait for the tail);
  - nofa (the first wake after 3 s gets no FA); fbwake (that wake meets the
    tuner going to sleep: FB instead of FA); jump (RF; a 50 W report comes
    right after the first on-air 00 after 3.9 s); tuneduring (an AUTO tune
    start comes instead of the first C step's reply; nothing moves); peak
    (RF; a 50 W report after every on-air 00 from 3.45 s); badburst (burst
    with SWR 3.5);
  - blackout (the first toggle is carried out, then no answer for 5 s);
    ffsparse (a no-power report on one wake in four and after every 10 43
    reply); ffnone (no report at all: commands are not sent);
  - mode@speed, e.g. idle@57600: the tuner's serial speed; at any other the
    bytes are noise to it. dead (never answers); speedchange (4800, then
    9600 from 7 s).
- `conn_harness.cpp`: drives `Mfj998Connection` against the mock and prints
  each command result with the time since start (CMD … | t ms), refusals
  and an END summary. `mfj998_harness <pty> <case> [seconds]`. Cases and
  the mock mode each needs:
  - idle, freq, tel200, all, busy, side, store, toggledirect,
    bypass, bypassrestore, bypasstwice, restorenone: idle;
  - tx, sidetx, bypasstx (transmitting, refused): idle;
  - lup, ldown, txhot, swr: rfawake; tune: rflate; lhigh, txhigh, txstore,
    tunehigh: rfhigh; tunelow: rflow; tuneampoff: rfampoff; storeswr: rfbadswr;
    lmute: rflatemute; ljump: jump; lpeak: peak (50 W reports from 3.45 s);
  - mutestep, storemute (mute30), tunemute, ssb, bypassed, chainmiss,
    sleepafter, togglemute, recall, antchange, burst, autotune, nofa,
    fbwake, tuneduring: the mode of the same name.
  Pass absolute pty paths.
Building the harness by hand (Qt 6 Core and SerialPort):

```bash
moc src/core/Mfj998Connection.h -o /tmp/moc_mfj998.cpp
g++ -std=c++20 -fPIC -DHAVE_SERIALPORT -Isrc -Isrc/core tools/mfj998/conn_harness.cpp \
    src/core/Mfj998Connection.cpp src/core/Mfj998Protocol.cpp /tmp/moc_mfj998.cpp \
    $(pkg-config --cflags --libs Qt6Core Qt6SerialPort) -o /tmp/mfj998_harness
```

Then, for one case:

```bash
python3 -I tools/mfj998/mock_tuner.py $PWD/tty0 rx.log idle & sleep 0.5
QT_LOGGING_RULES="aether.mfj998.info=true" /tmp/mfj998_harness $PWD/tty0 idle
```
- `thread_harness.cpp`: drives `Mfj998Link` (the GUI side) with the engine
  on a worker thread, as AetherSDR runs it on ExtControllers, while the
  main thread busy-waits <stall> ms every <every> ms. `mfj998_thread_harness <pty> <reads|antswap|bypassrestore>
  <thread|main> <stall> <every> [seconds]`; "main" keeps the engine on the
  main thread for comparison. With 200 ms stalls every 230 ms (antswap,
  idle+slow): main - nothing read, ANT 1 refused busy; thread - ANT 2 and
  back to ANT 1, each read back.
