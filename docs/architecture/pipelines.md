# AetherSDR — Thread Architecture & Data Pipelines

Extracted from CLAUDE.md for on-demand reference. Read this when debugging
thread safety, signal routing, or data flow issues.

For the authoritative audio ordering, sample formats, channel handling,
downmixing, metering taps, and VITA/Opus packetization details, see
[AetherSDR Audio Pipeline](audio-pipeline.md). This page is a thread and
high-level routing overview; it intentionally omits many audio-stage details.

### Flex display and telemetry handoff

`PanadapterStream` decodes spectrum, waterfall and meters on the existing network
worker, then deposits owning observations into `FlexReceiveData`. One queued
wake drains a bounded batch on the `FlexBackend` owner thread. Typed backend
signals reach `RadioModel`, which feeds the existing display and meter models.
The waterfall row retains its radio timecode, bounds and auto-black observation;
it is not synthesized from the Flex FFT. Transport telemetry is sampled on the
worker and cached by the backend. Audio/DAX/IQ keep their existing routes.
See [limits and lifetime rules](../aetherd-flex-receive-data.md).

### Data Pipelines

Multi-thread architecture — up to 16 threads depending on features enabled:
- **Main thread**: GUI rendering (paintEvent), RadioModel + all sub-models, TciServer control/routing/PTT, user input
- **Connection thread**: RadioConnection (TCP 4992 I/O, kernel TCP_INFO RTT)
- **Audio thread**: AudioEngine (RX/TX audio; NR2/RN2/NR4/DFNR/BNR/MNR DSP, QAudioSink/Source)
- **Network thread**: PanadapterStream (VITA-49 UDP parsing, FFT/waterfall/meter demux)
- **Icom session thread** (`IcomSessionThread`) runs RS-BA1 control, CI-V and audio socket I/O and timers for a networked Icom. The backend owns the worker and forwards replies on its own thread. Disconnect queues stop after the safety writes and fences late deliveries by session generation.
- **TCI thread** (`TciIo`): TciIoWorker owns WebSocket I/O, RX/TX audio conversion and TX_CHRONO. Flex DAX ingress bypasses the GUI event loop; host-backend slice PCM still crosses the model owner.
- **ExtControllers thread**: FlexControl, MIDI, SerialPort (USB/serial I/O, RtMidi callbacks)
- **Spot thread**: DxCluster, RBN, WSJT-X, POTA, FreeDV spot clients
- **CwDecoder thread**: ggmorse decode loop (QThread::create, on-demand)
- **DAX IQ thread**: DaxIqModel worker (byte-swap + pipe I/O)
- **IQ recorder thread** (`IqRecorder`): writes a DAX IQ channel to disk (#7707). On-demand: started by the first recording, then kept. The bounded queue of its `DaxReceive::subscribeIq()` subscription is the write queue
- **AX.25 TNC thread**: AetherAx25LibmodemShim worker (HDLC/AX.25 + AFSK decode, on-demand when the AetherModem/packet tab is active)
- **Data2G receive thread** (`Data2gReceive`): Data2gReceiveModel worker for AetherModem's receive-only HF Data monitor (on-demand: runs only while Monitor is on, HAVE_DATA2G). The vendored core's own helper threads are switched off (decode pool of one, pocketfft threading compiled out), so this is the only thread the monitor adds.
- **RADE thread** (`RADEV2Engine`): RADE V2 codec (on-demand: runs while a slice is in RAD2, HAVE_RADE_V2)
- **BNR**: NvidiaAfxFilter — in-process NVIDIA Maxine AFX GPU denoiser (runtime-loaded, HAVE_NVIDIA_AFX; runs inline on the audio thread, no dedicated thread)
- **DXCC parse thread**: DxccColorProvider ADIF log parser (one-shot at startup)
- **SystemInfoCollector thread**: per-thread CPU and process-memory sampler behind Tools → Runtime Monitor (#2554). On-demand: started when the dialog is shown, torn down when it is hidden. Every 1.5 s it takes one `ProcessMemorySnapshot::capture()` (emitted as `memorySampleReady` for the Memory tab, before the thread enumeration so a platform whose enumeration fails still gets a memory reading) and runs `SystemInfo::enumerateThreads()` off the GUI thread, emitting `sampleReady` / `thresholdExceeded` / `cpuSampleReady` (the process-level reading for the Overview tab: share of the whole machine from `SystemInfo::processCpuUsecs()` — the kernel's whole-process counter, so threads that exited between ticks still count — plus the busiest thread and the threads with a non-zero share this tick from the per-thread table) queued back to the dialog, so the sampler is not measured by the metric it gathers. The Overview's GUI tick-lag figure is NOT gathered here: it is read on the GUI thread from `UiTickLagMeter`, fed by MainWindow's 50 ms perf-heartbeat slot, when each CPU sample lands.

Thread names: Qt propagates `QThread::objectName()` to the OS thread name when it starts a thread, which covers the workers above. The main thread names itself `AetherSDR-GUI` in `main.cpp` (Qt-side only on Linux, where the main thread is the thread-group leader and its kernel name is the process name — renaming it would rename the process for `ps` and `pgrep`); the raw `std::thread` workers (`IambicKeyer`, `CwxLocalKeyer`, `AsyncLogWriter`) and the RtMidi callback thread (`MidiIn`) name themselves through `src/core/ThreadName.h`, which is Qt-free so the keyers' pthread-only test targets stay that way.

Thread QoS: the threads that carry audio and data streams — `AudioEngine`, `PanadapterStream`, `IcomSessionThread`, `TciIo`, `hl2-io`, `anan-io`, `DaxIq`, `IqRecorder`, `RADEV2Engine` and the demo radio's `SimSignalSource` — plus `hl2-dsp-build` / `anan-dsp-build` (they hold the FFTW planner mutex the io threads take, so a lower class would be a priority inversion) start through `startStreamThread()` (`src/core/AppActivity.h`), which calls `QThread::setServiceLevel(QThread::QualityOfService::High)` before `start()`. On macOS that is `QOS_CLASS_USER_INTERACTIVE` (the GUI thread's class; P-cores); on Windows it opts the thread out of EcoQoS power throttling; on Linux Qt makes it a no-op. Never add `setPriority()` / `start(priority)` to these threads: on macOS an explicit priority silently cancels the QoS class. Process-wide, `keepAppActive()` (`src/core/AppActivity.h`, called once from `main.cpp`) holds for the app's lifetime a macOS `NSActivityUserInitiatedAllowingIdleSystemSleep` activity (no App Nap; idle sleep still allowed; the option set also disables sudden/automatic termination, so logout sends a normal quit) and on Windows a process power-throttling opt-out (HighQoS, timer resolution honoured while minimized and silent on Windows 11, where older Windows rejecting the timer bit is logged as expected and leaves the HighQoS opt-out in place; the second `SetProcessInformation` call carries both bits because each call replaces the control mask). It never blocks sleep. While a radio is connected, each `RadioModel` also holds a macOS `NSActivityLatencyCritical` activity (`LatencyCriticalHold`, taken in `onConnected()`, released in `onDisconnected()`, on backend teardown and on destruction), which asks macOS for its highest timer and I/O precision while the app is in the background; no in-app measurement yet shows a difference. It carries no sleep or App Nap bits and may increase energy use while held. It is a no-op on Windows and Linux. Idle sleep is governed on every OS by "Prevent system sleep while connected" (`InhibitSleepWhileConnected`, `SleepInhibitor`, #1420), on by default, held from connect to disconnect. It blocks sleep only, never the screen lock: on Linux it uses GNOME's `org.gnome.SessionManager` suspend inhibit, else KDE's `org.freedesktop.PowerManagement.Inhibit`, else a systemd-logind `sleep` block (which polkit grants to an active desktop session; a manual Sleep then needs admin).

```
┌─────────────────────────────────────────────────────────────────────┐
│                      NETWORK LAYER                                  │
│                                                                     │
│  Radio UDP 4992 ──→ RadioDiscovery ──→ ConnectionPanel    [MAIN]    │
│  Radio TCP 4992 ──→ RadioConnection ──→ RadioModel        [CONN]→[MAIN] │
│  Radio UDP 4993 ──→ PanadapterStream (VITA-49 demux)      [NETWORK] │
│  TGXL  TCP 9010 ──→ TgxlConnection ──→ TunerModel        [MAIN]    │
│  WAN   TLS 4992 ──→ WanConnection ──→ RadioModel          [MAIN]    │
│  WAN   UDP 4993 ──→ PanadapterStream                      [NETWORK] │
└─────────────────────────────────────────────────────────────────────┘
                              │
                    ┌─────────┴─────────┐
                    │  PanadapterStream  │  ◄── NETWORK THREAD
                    │  (VITA-49 demux)   │      QMutex guards stream IDs
                    └──┬──┬──┬──┬──┬────┘
                       │  │  │  │  │
    ┌──────────────────┘  │  │  │  └──────────────────┐
    ▼ [queued]            ▼  │  ▼ [queued]            ▼ [queued]
┌────────┐         ┌────────┐│┌────────┐        ┌──────────┐
│PCC 8003│         │PCC 8004│││PCC 8002│        │PCC 03E3/ │
│FFT bins│         │WF tiles│││ meters │        │0123/8005 │
└───┬────┘         └───┬────┘│└───┬────┘        └────┬─────┘
    │                  │     │    │                   │
    ▼ MAIN             ▼     │    ▼ MAIN              ▼ AUDIO THREAD
SpectrumWidget   SpectrumWidget  MeterModel     AudioEngine
.updateSpectrum  .updateWfRow    .updateValues   .feedAudioData
    │                  │     │    │                   │
    │ (ring buffer)    │     │    ├─→ SMeterWidget    ├─→ NR2 (SpectralNR)
    │ + NB blanker     │     │    ├─→ TxApplet        ├─→ RN2 (RNNoiseFilter)
    ▼                  ▼     │    ├─→ TunerApplet     ├─→ BNR (NvidiaAfxFilter)
  paintEvent()    paintEvent │    └─→ StatusBar       ├─→ CwDecoder [MAIN]
  (~98% CPU)                 │                        ▼
                             │                   QAudioSink
                             │                   (speakers)
                             │
                      ┌──────┴──────┐
                      │ DAX streams │
                      └──────┬──────┘
                             ▼ MAIN / TCI
                     VirtualAudioBridge / PipeWireAudioBridge / TCI
                     (virtual devices, digital apps, modem paths;
                      TCI WebSocket send lives on the TciIo worker thread)

TX AUDIO ROUTING SUMMARY:                  ◄── AUDIO THREAD
  QAudioSource (PC mic) ──→ AudioEngine.onTxAudioReady()
                              │
              ┌───────────────┼────────────────┐
              ▼               ▼                ▼
      PC mic voice TX     DAX TX mode       RAD2 mode
              │               │                │
              │               │                ├─→ txRawPcmReady()
              │               │                └─→ RADEV2Engine.feedTxAudio()
              │               │                       │
              │               │                       ▼
              │               │                RadioModel.submitWaveformAudio()
              │               │                waveform data to the radio
              │               │
              │               └─ PC mic handler returns;
              │                  DAX/TCI enters AudioEngine.feedDaxTxAudio()
              │                  and bypasses client voice DSP
              │                       │
              │                       ├─→ low-latency VITA PCC 0x03E3
              │                       └─→ radio-native VITA PCC 0x0123
              │
              ▼
      device-rate Int16 → canonical mono → 48 kHz float normalization
        → RN2 → test tone → client TX DSP chain → PC mic gain
        → Quindar → final limiter → 48-to-24 kHz SRC
        → linked TPDF + Int16 quantization → monitors/meters/scopes
              │
              ├─→ backend TX seam (HL2/Icom, 24 kHz Int16)
              │       └─→ backend-native conversion/modulation
              │
              └─→ Flex Opus PCC 0x8005 / uncompressed PCC 0x03E3
                              └─→ [queued to NETWORK]
                                  PanadapterStream.sendToRadio()
                                      └─→ Radio UDP 4991

The PSK Reporter WSPR beacon is a one-shot, operator-armed digital source. A
precise timer on the AudioEngine worker thread generates sample-accurate 4-FSK
independently of microphone callbacks. It uses a client-owned `dax_tx` stream
on Flex and the normalized transmit-audio seam on Icom/HL2, in DIGU. Its
dedicated non-voice PTT source suppresses Quindar, and the generator holds
silence through the unkey edge.

Four conventions in that generator are taken from WSJT-X's `Modulator.cpp`
rather than invented, because a WSPR frame is judged by decoders we do not own:

- **Tone 0 sits at the requested audio frequency**, with the constellation
  running upward from it (`m_frequency + itone[isym] * m_toneSpacing`). Centring
  the four tones on it instead shifts every resulting spot 2.2 Hz low.
- **Both ends of the frame are tapered** over 0.017 symbols (11.6 ms). WSJT-X
  fades only the tail; the head ramp is ours. Phase is continuous across symbol
  boundaries, so these are the only two discontinuities in 111.6 s, and an
  untapered one is a broadband click in a 200 Hz-wide shared sub-band.
- **The lead-in is referenced to the slot**, not to whenever the pump started,
  so scheduling latency is absorbed rather than reported as DT.
- **A missed boundary truncates the head** of the frame instead of sliding the
  whole transmission later.

The beacon also borrows station state that is not slice state and hands it back
on stop. Arming takes only the transmit passband. Everything else is taken at
the KEY, in `reassertBeaconChannel()`: the slice mode, both passbands again, the
speech processor, the compander, the TX equalizer and VOX. None of the audio
four is bypassed by selecting DIGU and all of them misshape a constant-envelope
tone; VOX is taken because it can unkey part-way through a 111.6 s frame.

The key, not arm, is where those belong for one reason: arming happens up to
120 s ahead of the key — up to ~6 minutes once the permitted deferrals are
spent — so anything pushed at arm is stale by the time it matters. A cross-band
`slice tune` triggers an asynchronous band-stack recall that can land after the
mode and filter sent behind it (§6.2 of the FlexLib oracle; #2824), and another
client, a band button or a profile load can move the slice in that window. The
same staleness argument applies to the speech chain, which is additionally why
a station that is merely *armed* keeps its own audio processing and VOX intact.

TCP COMMAND PIPELINE (bidirectional):
  GUI widget ──→ SliceModel.setXxx() ──→ emit commandReady("slice ...")  [MAIN]
                 TransmitModel          ──→ emit commandReady("xmit ...")
                 TunerModel             ──→ emit commandReady("tgxl ...")
                 EqualizerModel         ──→ emit commandReady("eq ...")
                 TnfModel               ──→ emit commandReady("tnf ...")
                        │
                        ▼
                 RadioModel.sendCmd(cmd)                                  [MAIN]
                   │ stores callback in m_pendingCallbacks
                   │ allocates sequence number
                   ▼ [QMetaObject::invokeMethod → queued to CONN thread]
              ┌─────────────────┐
              │ RadioConnection  │  ◄── CONNECTION THREAD
              │ writeCommand()   │      heap-allocated, moveToThread
              │ QTcpSocket       │      init() creates socket on thread
              │ ping RTT timer   │      measures RTT at socket read time
              └────────┬────────┘
                       │
              ┌────────┴────────┐
              ▼                 ▼
         QTcpSocket       WanConnection    ◄── WAN stays on MAIN (TLS)
              │                 │
              └────────┬────────┘
                       ▼
                     Radio

  Radio ──→ "S<handle>|<object> key=val ..."
              │
              ▼ CONNECTION THREAD
        RadioConnection.processLine()
              │ emits lineReceived(line, epoch)
              ▼ [one queued hop to MAIN]
        FlexStatusIngress → FlexBackend → typed model receivers           [MAIN]
              │
              ├─→ SliceModel.applyChanges()            ──→ GUI signals
              ├─→ PanadapterModel.applyDisplayValues() ──→ SpectrumWidget
              ├─→ TransmitModel.applyChanges()         ──→ TxApplet
              ├─→ TunerModel.applyChanges()            ──→ TunerApplet
              ├─→ EqualizerModel.applyEqStatus()       ──→ EqApplet
              ├─→ MeterModel.defineMeter()             ──→ meter definitions
              └─→ Multi-Flex client tracking           ──→ TitleBar badge

        RadioConnection.commandResponse → FlexCommandSession              [MAIN]
              │ matches the session and sequence number
              └─→ invokes callback on main thread (safe model access)

EXTERNAL CONTROL PIPELINES:                 ◄── EXTCONTROLLERS THREAD
  FlexControl (USB serial) ──→ FlexControlManager ──┐
  MIDI (RtMidi)            ──→ MidiControlManager  ──┼─→ [auto-queued signals]
  SerialPort (PTT/CW)     ──→ SerialPortController ──┘       │
                                                              ▼ MAIN THREAD
                                                     MainWindow dispatches:
                                                       ├─→ RadioModel (tune, TX, CW)
                                                       ├─→ SliceModel (freq, gain, DSP)
                                                       └─→ AudioEngine (mute, mic gain)
  TGXL (TCP 9010)          ──→ TgxlConnection      ──→ TunerModel relay adjust [MAIN]

SPOT PIPELINES:                             ◄── SPOT WORKER THREAD
  DX Cluster (telnet)  ─┐
  RBN (telnet)         ─┤
  WSJT-X (UDP mcast)  ─┼──→ SpotModel (batched 1/sec) ──→ SpectrumWidget spots
  POTA (HTTP polling)  ─┤     + DxccColorProvider (ADIF lookup)
  FreeDV (WebSocket)   ─┘
```

**Thread summary:**

| Thread | Components | CPU | Creation | Notes |
|--------|-----------|-----|----------|-------|
| **Main** | QRhi render(), RadioModel, all sub-models, all GUI widgets | ~28% | Qt default | GPU waterfall + FFT; QPainter overlay cached |
| **Connection** | RadioConnection, QTcpSocket, kernel TCP_INFO RTT | ~0% | moveToThread | Heap-allocated, init() slot pattern |
| **Audio** | AudioEngine, NR2/RN2 DSP, QAudioSink/Source, TX encoding | ~1.5% | moveToThread | std::atomic flags, recursive_mutex for DSP lifecycle |
| **Network** | PanadapterStream, QUdpSocket, VITA-49 parsing, per-stream stats | ~0.3% | moveToThread | QMutex guards stream ID sets |
| **TCI** | TciIoWorker, WebSockets, RX/TX conversion, TX_CHRONO | workload-dependent | moveToThread on start | Model-free worker; main-thread TciServer controller owns lifecycle |
| **ExtControllers** | FlexControlManager, MidiControlManager, SerialPortController | ~0% | moveToThread | USB serial I/O, RtMidi, poll timers |
| **Spot** | DxCluster, RBN, WSJT-X, POTA, FreeDV clients | ~0% | moveToThread | Batched 1/sec forwarding |
| **CwDecoder** | ggmorse decode loop | ~0% | QThread::create | On-demand start/stop per CW mode |
| **DAX IQ** | DaxIqModel worker | ~0% | moveToThread | Byte-swap + pipe I/O |
| **IQ recorder** | IqRecorder | not yet measured in-app | moveToThread | SigMF file writes; on-demand, started by the first recording, then kept |
| **AX.25 TNC** | AetherAx25LibmodemShim worker | ~0% | moveToThread | HDLC/AX.25 + AFSK decode; on-demand when the packet tab is active |
| **Data2G receive** | Data2gReceiveModel worker | not yet measured in-app | moveToThread | Receive-only HF Data monitor; exists only while Monitor is on |
| **DXCC** | DxccColorProvider ADIF parser | ~0% | moveToThread | One-shot at startup |
| **RADE** | RADEV2Engine codec | not yet measured in-app | moveToThread | Only while a slice is in RAD2, HAVE_RADE_V2 |
| **BNR** | NvidiaAfxFilter in-process AFX denoiser | varies | audio thread | local NVIDIA GPU, HAVE_NVIDIA_AFX |

**TCI controller/worker boundary:** `TciServer` stays with `RadioModel`.
Its protocol handlers, slice routing, DAX ownership, PTT admission and settings
remain on that owner thread. The worker receives copied stream configurations,
revocable route bindings, owning `PcmFrame`s and TX cancellation handles. It
never dereferences a model or waits for the GUI. Start/stop use a one-way
controller-to-worker barrier; stop destroys sockets on their owner thread,
returns the idle worker to the controller, then joins before deletion. TCI is
stopped before AudioEngine teardown.

- Network → TCI: Flex DAX PCM enters a bounded mailbox through a lifetime-safe
  closure. It does not wait for a GUI event. The mailbox holds at most 256
  items / 4 MiB and drains at most 32 per event; overflow retires clients.
- Main → TCI: copied client configuration, RX bindings, gains and admitted TX
  contexts use the same ordered mailbox. Route retirement revokes an atomic
  token immediately, including frames already queued.
- TCI → Main: one unacknowledged text command per client, at most 64 queued
  commands / 64 KiB text per client. Inputs are captured before delivery;
  explicit releases discard captured TX inputs and disconnect invalidates
  producer authority immediately. Only Main can admit a request.
- TCI → Audio: converted TX PCM retains its original `TxCoordinator::Context`;
  the audio consumer rechecks authority before dispatch.
- TCI → Main: level notifications have at most one pending event per channel.
  Chrono diagnostics are copied into a mutex-protected snapshot once per
  second and on transitions; GUI inspection never invokes the worker.

IQ/spectrum conversion and host-backend slice PCM ingress still depend on the
model event loop. This split isolates Flex DAX audio and established TX chrono;
it does not claim that every radio/control path survives a stalled GUI.

**Cross-thread signals (auto-queued):**
- Connection → Main: `lineReceived(line, epoch)` to `FlexStatusIngress`,
  `commandResponse` to `FlexCommandSession`, `pingRttMeasured` to `FlexLanSession`
- Main → Connection: writeCommand (via QMetaObject::invokeMethod), connectToRadio, disconnectFromRadio
- Network → Main: spectrumReady, waterfallRowReady, meterDataReady, daxAudioReady
- Network → Audio: audioDataReady
- Audio → Network: txPacketReady (→ sendToRadio)
- Audio → Main: levelChanged, pcMicLevelChanged, nr2/rn2/bnrEnabledChanged
- Audio → CwDecoder: feedAudio (lock-free ring buffer)
- Main → Audio: setNr2/Rn2/BnrEnabled (via QMetaObject::invokeMethod)
- Main → Audio: startRxStream/stopRxStream (via helper methods)
- Main → Network: registerPanStream, setDbmRange (QMutex-protected setters)
- ExtControllers → Main: tuneSteps, buttonPressed, externalPttChanged, cwKeyChanged, paramAction
- Main → ExtControllers: setTransmitting, loadSettings, open/close (via QMetaObject::invokeMethod)
- CwDecoder → Main: textDecoded, statsUpdated (auto-queued)

**Design principle:** Everything except GUI rendering and model dispatch runs
on a dedicated worker thread. RadioModel owns all sub-models as value members
on the main thread — GUI accesses models directly with no pointer indirection.
Each worker thread has a single responsibility and communicates exclusively via
auto-queued signals. The main thread handles only paintEvent + model updates.

The primary PCM playback queue also accepts backend-neutral transport timing
through `RadioCapabilities::receiveAudioPlayout` and
`AudioEngine::setReceiveJitterBuffer`. Its prefill is consumed during delivery
gaps and restored after starvation; it is separate from Receive Sync's reserved
presentation delay. Flex requests up to 90 ms on LAN and SmartLink.
With no transport cap override the target is limited to the configured
cap minus one 10 ms drain interval. Networked Icom LAN receive requests
200 ms prefill / 400 ms
cap through this shared queue. Decoder taps retain their independent pre-monitor
timeline.

Networked Icom CI-V polling runs on the backend owner thread. Session I/O
runs on `IcomSessionThread`. The backend checks the session generation before
delivering a queued reply. Steady receive uses one read in flight. Initial
state, memory sync and transmit metering can use two or three paced reads.
PTT polling runs every 250 ms in steady state. During confirmation it runs
every 100 ms for up to 1.5 s after key-on and every 60 ms for up to 300 ms
after key-off. Emergency unkey preempts the read queue.

**GPU-accelerated rendering (#391):** When `AETHER_GPU_SPECTRUM=ON` (default),
`SpectrumWidget` inherits `QRhiWidget` instead of `QWidget`. The waterfall is
a GPU texture with incremental row uploads (~6KB/frame via ring buffer offset
in fragment shader). The FFT spectrum is a vertex buffer with per-vertex heat
map colors (blue→cyan→green→yellow→red). Overlays (grid, band plan, scales,
markers) are painted by QPainter into a cached QImage, uploaded as a texture
only when state changes. Main thread CPU reduced from ~97% to ~28%.

**Backing-store composition:** AetherSDR requires Qt 6.12 or newer. On macOS, pans share
the top-level Metal composition instead of each requesting a native child
window. This avoids repeated copies of the large QWidget backing store for
separate pan compositions. `AETHER_PAN_NATIVE_WINDOW=1` restores the legacy
native-leaf workaround for diagnosis; ancestor isolation remains paired with it.
There is no older-Qt default branch. The superseded
`AETHER_PAN_NO_NATIVE_WINDOW` opt-out is unnecessary because sharing is the default.
The original bug, Qt surface-handling implementation and live validation are
linked in the [performance report](../performance/backing-store-redraws.md#macos-native-window-workaround).

`WindowRepaintScheduler` is enabled by default for shared QRhi windows on
**Windows, Linux and macOS**, including QRhi software drivers such as WARP
and llvmpipe. It batches QWidget update-request delivery at the window's
screen refresh cadence. Radio/model updates, input handling and
elapsed-time meter ballistics continue normally. The existing pan scheduler
marks pan regions dirty immediately when the window owns pacing; Qt merges
them into its pending window update instead of adding a second frame delay. The native-leaf fallback keeps the original pan
pacing because window pacing reduced its fresh-pan frame rate in profiling.
The `AETHER_GPU_SPECTRUM=OFF` QPainter build also keeps its original pan pacing: immediate
dirty delivery reduced its paint throughput in profiling. Window pacing can
still be enabled explicitly through the bridge for comparisons. VFO meter
updates skip unchanged integer bar widths on both backends, without changing
the numeric readout or smoother's state. No repaint timer runs while idle.
While any window is minimized or not exposed, its update request is held and
delivered once when it is back: presenting to a hidden window can block the GUI
thread on Linux (#7286). Radio, audio and waterfall data continue meanwhile.

**Key QRhi lesson:** `fract()` must be in the fragment shader, not vertex
shader. Per-vertex `fract()` when UV spans 0→1 produces identical values
at both vertices (`fract(0+offset) == fract(1+offset)`), resulting in
constant UV across the quad.
