# MFJ-998 test tools

Developer tools for `src/core/Mfj998Connection` (Linux or macOS; they use a pty).

- `mock_tuner.py`: a pty that behaves like the MFJ-998 as captured in the
  owner's protocol reference (2026-12-20): asleep it answers only a 00 (FA
  and a no-power record, ~4.5 ms later) and sleeps (FB) ~98 ms after its
  last byte; replies come 35 ms after a frame; with RF a frame is answered
  only after a 00, and a power record comes every 200 ms. It models the
  05 01 bypass toggle, 02 / 03 / 04 steps, reads 10 40-43, 11 00-06, 11 14,
  11 16 and 11 80 (answered 11 81 42 25, 14.225 MHz), and tune 06 01.
  `python3 -I mock_tuner.py $PWD/tty0 rx.log <mode> [seconds]`. Modes:
  - idle; rfawake (RF from 0.3 s); rflate / rflatemute (RF from 3 s; the
    latter loses the first on-air write); ssb; ffzero;
  - mutestep (the first step is carried out, its reply lost); mute30
    (STORE gets no answer); tunemute (tune requests get no answer);
  - bypassed (starts bypassed); chainmiss (the first L read after the
    toggle gets no answer); sleepafter (sleeps right after the toggle's
    reply); togglemute (the toggle's reply is lost, the toggle carried out);
  - recall / antchange / burst / autotune (at 7 s: the network engaged from
    the front panel, ANT 2, one second of RF, an AUTO tune);
  - any mode@speed, e.g. idle@57600: the tuner at that serial speed (4800
    by default); bytes at another speed are noise to it (unanswered; a wake
    gets a garbled byte back), and 11 15 reads its speed; dead (never
    answers); speedchange (4800, then 9600 from 7 s);
  - nofa (the first wake after 3 s gets no FA); fbwake (that wake meets the
    tuner going to sleep: FB instead of FA); jump (RF; a 50 W report comes
    right after the first on-air 00 after 3.9 s); tuneduring (an AUTO tune
    start comes instead of the first C step's reply; nothing moves).
- `conn_harness.cpp`: drives `Mfj998Connection` against the mock and prints
  each command result with the time since start (CMD … | t ms), refusals
  and an END summary. `mfj998_harness <pty> <case> [seconds]`. Cases and
  the mock mode each needs:
  - automatic serial speed: abaud4800 (idle), abaud96 (idle@9600), abaud38
    (idle@38400), abaud57 (idle@57600), abaudnone (dead), abaudchange
    (speedchange; C steps at 9 s and 12 s);
  - baud (idle@9600), baud57 (idle@57600): a fixed speed;
  - idle, freq, tel200, all, busy, side, store, toggledirect,
    bypass, bypassrestore, bypasstwice, restorenone: idle;
  - tx, sidetx, bypasstx (transmitting, refused): idle;
  - lup, ldown, lhigh, tune, txstore, txhot, txhigh, swr: rfawake;
    lmute: rflatemute; ljump: jump;
  - mutestep, storemute (mute30), tunemute, ssb, bypassed, chainmiss,
    sleepafter, togglemute, recall, antchange, burst, autotune, nofa,
    fbwake, tuneduring: the mode of the same name.
  Pass absolute pty paths.
- `analyze_diag_log.py`: fits the tuner's DIAG records against the RF-KIT's
  readings for each power-telemetry setting. AetherSDR has no DIAG key: the
  records come from the harness (`Mfj998Connection::setDiagnostic`).
  `python3 -I analyze_diag_log.py aethersdr.log`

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
