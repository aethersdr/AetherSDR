# MFJ-998 test tools

Developer tools for `src/core/Mfj998Connection` (Linux or macOS; they use a pty).

- `mock_tuner.py`: a pty that behaves like the MFJ-998 (wake/sleep, reads,
  step, toggle and bypass writes, SSB records with a stale key-down record).
  `python3 -I mock_tuner.py $PWD/tty0 rx.log <mode> [seconds]`; modes: idle,
  ssb, rfawake (RF from the start), rflate (RF at 3 s, after the first
  reads), rflatemute (as rflate; the first write on the air gets no reply
  and is not carried out), mutestep (the first step is carried out but its
  reply is lost), bypassed (starts at C 0 / L 0, antenna side), chainmiss
  (the first L read after a bypass gets no reply), ffzero, mute30. As on the
  998: 02 / 03 0d nn step C / L by nn, 04 00 toggles the capacitor side,
  05 00 bypasses, set L / set C are not carried out with no RF, tune 06 01
  is answered 06 01 then 06 00 (finished), and with RF a frame is answered
  only after a 00 (answered FA); without it the frame is lost. It runs for
  12 s unless told otherwise.
- `conn_harness.cpp`: drives `Mfj998Connection` against the mock.
  `mfj998_harness <pty> <case> [seconds]`. Cases: idle, ssb, all, busy, tx,
  txhot, txhigh, txnopow, txant, store, txstore, off, lidle, lup, ldown,
  lhigh, lmute, mutestep, tune, bypass, bypassrestore (20 s), bypassed,
  restorein, restorenone, bypasstx, side, sidetx, chainmiss (mock mode
  chainmiss), tuneforget (mock mode rfawake). Pass absolute pty paths.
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
