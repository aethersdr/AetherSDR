#pragma once

#include <memory>

#include <QByteArray>
#include <QElapsedTimer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include "core/backends/sim/DemoRadioConstants.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/flex/FlexStatusIngress.h"
#include "core/backends/sim/NoiseMixer.h"
#include "core/backends/sim/SimSignalSource.h"

#include <utility>

class QThread;

namespace AetherSDR {

class RadioConnection;
class FlexLanSession;
class PanadapterStream;

// SimBackend — native in-process synthetic radio (demo mode, RFC #4288). Speaks
// no vendor wire: it emits AE's normalized deltas (RadioDelta/SliceDelta/…)
// directly at the IRadioBackend seam. Clean-room reimplementation of
// nigelfenton/flex-sim (GPL-3.0) against flex-sim/PROTOCOL.md.
//
// RX only: capabilities().canTransmit is false, so a demo radio never appears
// able to key a transmitter.
class SimBackend : public IRadioBackend {
    Q_OBJECT

public:
    explicit SimBackend(QObject* parent = nullptr);
    ~SimBackend() override;

    // ---- IRadioBackend ----
    RadioCapabilities capabilities() const override;
    // Real demodulated demo audio rides the seam; the PanadapterStream this
    // backend also vends still carries the old shim's synthetic scene.
    bool ownsRxAudio() const override { return true; }
    void connectRadio(const RadioConnectRequest& request) override;
    void disconnectRadio() override;
    void disconnectRadio(const RadioDisconnectRequest& request) override;
    std::optional<ConnectionSession> connectionSession() const override;
    bool hasCommandPlane() const override { return true; }
    ReceiveTransportResult startReceiveTransport(bool rebind = false) override;
    bool isConnected() const override;
    void setSliceFrequency(int sliceId, double hz) override;
    void setSliceMode(int sliceId, const QString& mode) override;
    void setSliceFilter(int sliceId, int lowHz, int highHz) override;
    // Added to IRadioBackend by the HL2 backend (#4448). The demo has no hardware
    // AGC and no DDC, but it must not silently swallow either intent: it records
    // them and echoes the slice state back so the UI reflects what the operator
    // set (Principle II — the radio is authoritative about its own state).
    void setSliceAgc(int sliceId, const QString& mode, int thresholdDb) override;
    ReceiveDispatch requestSliceDsp(int sliceId, const SliceDspRequest& request) override;
    void setPanCenter(const QString& panId, double hz,
                      PanCenterIntent intent) override;
    // Multi-pan demo (#4887 phase 4). Create/remove run over the synthetic
    // wire — the SAME status-line shape the connect script claims pan 0
    // with — so there is one path that creates a demo pane, not two.
    bool createPanadapter() override;
    ReceiveDispatch requestPanLifecycle(const PanLifecycleRequest& request,
        const PanLifecycleCompletion& completion = {}, const RadioControlFence& current = {}) override;
    bool removePanadapter(const QString& panId) override;
    void setKeying(bool key, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void invokeExtension(const QString& ns, const QString& verb,
                         quint64 requestId, const QVariant& arg = {}) override;

    // ---- Demo noise controls (RFC #4288) ----
    // Drive the SimSignalSource's NoiseMixer — the one whose output you hear.
    // The DemoApplet's controls route here. (PanadapterStream has a SECOND,
    // now-unused NoiseMixer from the old shim path; wiring the applet to that
    // one is why the controls did nothing.) The generator lives on a worker
    // thread (#4878), so these forward as QUEUED calls — same seam shape as
    // every other backend's wire objects. The birdie "hz" knob is RF-anchored:
    // it sets the carrier's offset above the VFO.
    void setDemoNoiseEnabled(const QString& channel, bool on);
    void setDemoNoiseLevel(const QString& channel, double levelDb);
    void setDemoNoiseKnob(const QString& channel, const QString& knob, double value);
    void loadDemoNoisePreset(const QString& presetName);

    // Auto-notch and noise-blanker, applied to the mixer that actually feeds the
    // speaker (m_audio). These used to live only on PanadapterStream's separate
    // NoiseMixer — the inaudible one — so engaging ANF or NB did nothing you
    // could hear. VFO and mode need no entry point here: they already arrive
    // through the IRadioBackend seam (setSliceFrequency/setSliceMode) and now
    // drive the birdie from there.
    void setDemoAnf(bool on);
    void setDemoNb(bool on);

    // Identity advertised in the connect descriptor / radio-list entry. Stable so
    // the UI can label the demo entry and match it back after connect.
    static QString demoModelName();
    static QString demoSerial();
    // The backend-family string for the demo ("sim"), as understood by
    // RadioModel::makeBackend()/setupBackend(). Single definition so the picker,
    // the factory and any test all agree — this is THE selector for which backend
    // a target gets, and a second parallel notion of "is this the demo" is exactly
    // what let the demo run on a FlexBackend.
    static QString familyName();

    // ---- Path B seam (RFC #4288): SimBackend OWNS a RadioConnection and a
    // PanadapterStream in synthetic-demo mode, exactly as FlexBackend owns its
    // real wire objects, and vends them here. RadioModel harvests these as
    // non-owning pointers at the RadioModel.cpp:507 factory and drives them
    // byte-for-byte as it drives FlexBackend's — the synthetic behaviour lives
    // inside RadioConnection::startSyntheticDemoConnect() and
    // PanadapterStream::tickSyntheticDemo() (both already built + verified). This
    // lets the demo reuse AE's entire real connect + spectrum path unchanged. ----
    RadioConnection*  connection() const { return m_connection; }
    PanadapterStream* panStream()  const { return m_panStream; }
    // The synthetic RX worker, so sim_backend_test can inject a spectrum row
    // into the forward on the owner thread (#6084).
    SimSignalSource*  signalSourceForTest() const { return m_signalSource; }
    // The synthetic connection's lines reach the model through the same
    // status ingress as a radio's (see FlexBackend::statusIngress()).
    FlexStatusIngress* statusIngress() { return &m_statusIngress; }

private:
    bool createPanadapterWithId(QString* createdId);
    friend struct SimReceiveContractTestAccess;
    // Emit the initial synthetic snapshot a freshly-connected radio would report:
    // the radio-global delta (model/nickname/slices) and one active slice on a
    // sensible default frequency/mode. Phase 2 grows this into the pan + meters.
    void emitInitialState();

    // Fault injection (RFC #4288 #4) via invokeExtension("sim", <fault>, …). Each
    // fault drives AE down a fail-closed path; nothing here can key TX.
    //   swr <ratio>  high reflected power (SWR protection / fold-back)
    //   dropslice    remove the active slice     stallscope  stop spectrum/waterfall
    //   disconnect   force a mid-op disconnect   malformed   garbled status line
    //   clear        cancel active faults
    // Returns true if the verb was a recognized fault.
    bool applyFault(const QString& fault, const QVariant& arg);
    void injectHighSwr(double ratio);   // define+report a high SWR meter reading
    void injectDropSlice();             // push "slice 0 … removed" wire status
    void injectMalformedStatus();       // push a deliberately garbled wire status line
    void clearFaults();                 // stallscope resume; SWR back to nominal
    // Route a synthetic wire status line through the owned RadioConnection's
    // receive path (queued to its worker thread) so AE decodes it as radio-sent.
    void pushFaultStatus(const QString& line);

    double m_lastSwr{1.0};          // last injected SWR (clearFaults resets to nominal)
    static constexpr int kSwrMeterIndex = 90;   // synthetic meter slot for the SWR fault
    // The SWR MeterDef, in one place: injectHighSwr() and clearFaults() both have
    // to define it, and a mismatch between them would route the clear to a
    // different meter than the fault.
    static MeterDef swrMeterDef();

    // Phase 2b (audio) — the synthesized-RX-audio engine, on its OWN worker
    // thread since #4878 (it was the only RX producer in the app on the GUI
    // thread; on software-GL machines its 3 ms precise timer plus ~200
    // allocating emissions a second was the reported multi-second input
    // backlog). SimSignalSource owns the NoiseMixer, the pacing timer and the
    // audio+spectrum emission; its signals cross back queued and this class
    // re-emits them over the IRadioBackend seam — the same producer topology
    // as FlexBackend's wire objects (#502).
    SimSignalSource* m_signalSource{nullptr};   // owned; lives on m_signalThread
    QThread*         m_signalThread{nullptr};

    bool   m_connected{false};
    // Live synthetic pans by WIRE id ("0x40000000"+index, lowercase), in
    // creation order. Pan 0 is seeded when the wire script claims it at
    // connect; the rest are minted by createPanadapter(). The set tracks
    // pans whose wire status is injected but whose normalized geometry has
    // not been emitted yet — geometry must land AFTER RadioModel claims the
    // pan (see the ctor's status-ingress listener).
    QStringList m_wirePanIds;
    QSet<QString> m_pansAwaitingGeometry;
    static QString wirePanIdFor(int index);
    static QString wireWfIdFor(int index);
    static int wirePanIndexOf(const QString& panId);
    void pushPanIndicesToSource();
    void pushPanCenterToSource(double mhz);
    double m_sliceFreqMhz{14.100};   // default: 20 m, a lively demo band
    QString m_sliceMode{QStringLiteral("USB")};
    int    m_filterLowHz{100};
    int    m_filterHighHz{2900};
    std::pair<int, int> m_preRttyFilter{100, 2900};   // restored on leaving RTTY (#7420)
    // Slice AGC (#4448 seam addition). Defaults mirror the slice model's own so
    // the first echo reports what the UI already shows.
    QString m_agcMode{QStringLiteral("med")};
    int     m_agcThresholdDb{65};
    static constexpr int kSliceId = 0;

public:
    // One waterfall row per this many audio frames — the source's cadence,
    // aliased here because RadioConnection's synthetic connect and the
    // constants below derive from it.
    static constexpr int kSpectrumRowEveryNFrames =
        SimSignalSource::kSpectrumRowEveryNFrames;
    // Row cadence in whole ms: 9 × 128 / 24000 s = 48 ms. Not put on the wire
    // (`line_duration` is a 1..100 rate, #4606); kept as the derivation of what the
    // demo produces, and kWaterfallRate's divergence note is stated against it.
    static constexpr int kWaterfallRowIntervalMs =
        (kSpectrumRowEveryNFrames * NoiseMixer::kFrameLen * 1000)
        / NoiseMixer::kSampleRate;
    // The 1..100 waterfall RATE the synthetic connect declares: the top of the
    // control, so RadioModel's pacer leaves the stream ungated (a rate of 48 would be
    // ~700 ms/row, core/WaterfallRate.h, #4606). The renderer interpolates scroll
    // over one row interval (#4425); the top seeds 40 ms/row
    // (kLocalFastestRowsPerSec) against the real 48 ms, so the first ~1 s scrolls
    // 17% fast until SpectrumWidget's measurement takes over. Demo only.
    static constexpr int kWaterfallRate = DemoRadio::kWaterfallRate;

private:
    static constexpr int kPanId = 0;
    // Demo pan span (MHz) = 8 kHz. This, the wire "display pan …
    // bandwidth=" field (RadioConnection) and the spectrum span kAudioSpanHz in
    // SimSignalSource are three publications of ONE value, and they are now
    // derived from it rather than kept in step by hand — the spectrum row is the
    // audio scene, and AE stretches it across this pan width, so a mismatch puts
    // the birdie at the wrong frequency / outside the passband. (RFC #4288)
    static constexpr double kDemoPanBandwidthMhz = DemoRadio::kPanBandwidthMhz;

    // ---- Path B owned wire objects (synthetic-demo mode) ----
    // Created on worker threads in the ctor (panStream first, matching
    // FlexBackend's load-bearing #502 order), torn down in the dtor. Non-owning
    // getters connection()/panStream() delegate to them. The demo behaviour is
    // driven entirely through these — SimBackend's own delta emission above is
    // the pure-Path-A skeleton kept for the unit tests, dormant on the live path.
    FlexStatusIngress m_statusIngress;
    std::unique_ptr<FlexLanSession> m_lanSession;
    RadioConnection*  m_connection{nullptr};   // owned; lives on m_connThread
    QThread*          m_connThread{nullptr};
    PanadapterStream* m_panStream{nullptr};    // owned; lives on m_networkThread
    QThread*          m_networkThread{nullptr};
};

}  // namespace AetherSDR
