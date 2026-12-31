#pragma once

#include "CaptureRing.h"
#include "ITxCaptureSource.h"
#include "ImdAnalyzer.h"
#include "SpectrumWindow.h"
#include "TxLinearitySafety.h"

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QThread>

#include <functional>
#include <memory>
#include <optional>

class QTimer;

namespace AetherSDR::txlin {

// Analysis worker. Lives on its own thread and does every transform.
//
// Separate from the controller so the FFT work is structurally incapable of
// running on the GUI thread — a 16384-point transform every few milliseconds
// would stall the panadapter, and a stalled GUI while the radio is keyed is
// exactly the condition in which an operator cannot press Stop.
class TxAnalysisWorker : public QObject {
    Q_OBJECT

public:
    TxAnalysisWorker(int fftSize, WindowKind window, ImdConfig imd, int targetAverages);
    ~TxAnalysisWorker() override;

    // Producer side. Never blocks.
    void submit(CaptureFrame&& frame);

public slots:
    // Drain whatever the ring holds and, once enough frames have averaged,
    // publish a result. Invoked via a queued connection from the controller's
    // tick so the worker owns no timer of its own.
    void drain();
    void resetAverages();

signals:
    void resultReady(const AetherSDR::txlin::LinearityResult& result);
    void progress(int averages, int target);
    void silentFeedback();

private:
    std::unique_ptr<class TxSpectrumAnalyzer> m_analyzer;
    ImdConfig m_imd;
    int m_targetAverages = 8;
    int m_fftSize = 0;
    double m_sampleRateHz = 0.0;
    bool m_clippedSinceReset = false;
    std::vector<std::complex<float>> m_lastFrame;
    CaptureRing<CaptureFrame> m_ring{16};
};

// Runs one two-tone test: preflight, key, settle, then capture and measure over
// and over until the operator stops it or the time limit does, and unkey.
//
// Radio operations are injected, so this has no RadioModel and the interlocks
// can be tested without one. Every path fails closed: stopRun() releases the
// key before anything else and is idempotent, the destructor releases it too,
// and the time limit depends on nothing but the clock.
class TxLinearityController : public QObject {
    Q_OBJECT

public:
    struct RunConfig {
        CaptureConfig capture;
        ImdConfig imd;
        WindowKind window = WindowKind::BlackmanHarris7;
        // Welch averages in one result. resultReady() comes once for each.
        int targetAverages = 8;
    };

    struct TelemetrySnapshot {
        TxTelemetry telemetry;
        // When the radio last sent a transmit meter, on nowMs()'s clock. Empty:
        // never. Must not be stamped by the reader.
        std::optional<qint64> lastSampleMs;
    };

    // `accepted` false means nothing was keyed; `reason` is shown as is.
    struct KeyResult {
        bool accepted = false;
        QString reason;
    };
    using KeyRequest = std::function<KeyResult(bool key)>;
    using TelemetryProvider = std::function<TelemetrySnapshot()>;

    explicit TxLinearityController(QObject* parent = nullptr);
    ~TxLinearityController() override;

    // The controller does not own the source; the UI does, because the source
    // needs Qt signal wiring to the radio that the controller deliberately has
    // no access to.
    void setCaptureSource(ITxCaptureSource* source);
    [[nodiscard]] ITxCaptureSource* captureSource() const { return m_source; }

    void setKeyRequest(KeyRequest fn) { m_keyRequest = std::move(fn); }
    void setTelemetryProvider(TelemetryProvider fn) { m_telemetry = std::move(fn); }

    [[nodiscard]] TxLinearitySafety& safety() { return m_safety; }
    [[nodiscard]] const TxLinearitySafety& safety() const { return m_safety; }

    [[nodiscard]] PreflightResult preflight(const RunRequest& request) const;

    // Runs preflight itself and refuses if it does not pass — a caller cannot
    // skip the interlocks by not calling preflight().
    bool startRun(const RunRequest& request, const RunConfig& config);
    // While a run is being admitted this withdraws it: startRun() then keys
    // nothing, or releases once what the radio had already accepted.
    void stopRun(AbortReason reason = AbortReason::OperatorStop);

    // The radio left transmit, or somebody else ended the tune.
    void noteTransmitEnded();

    [[nodiscard]] bool running() const { return m_running; }
    [[nodiscard]] qint64 nowMs() const;
    [[nodiscard]] qint64 remainingMs() const;

    // For replays and tests: analysis on the calling thread, time from `clock`,
    // and step() in place of the timer. Set before the first run.
    void setStepped(std::function<qint64()> clock);
    void step() { tick(); }

signals:
    void runStateChanged(bool running);
    void resultReady(const AetherSDR::txlin::LinearityResult& result);
    void progress(int averages, int target);
    void aborted(AetherSDR::txlin::AbortReason reason, const QString& text);
    // Emitted when preflight refuses, so the UI has one place to show refusals
    // whether they came from the explicit call or from startRun().
    void refused(const QString& message, const QStringList& warnings);

private:
    void tick();
    void releaseKey();
    void stopSource();
    void teardown();

    ITxCaptureSource* m_source = nullptr;
    KeyRequest m_keyRequest;
    TelemetryProvider m_telemetry;

    TxLinearitySafety m_safety;
    RunConfig m_config;

    bool m_running = false;
    bool m_admitting = false;   // inside startRun(), before the run exists
    bool m_withdrawn = false;   // and stopped there
    bool m_keyed = false;
    bool m_gateOpened = false;
    bool m_measured = false;   // this run has a valid result
    qint64 m_keyedAtMs = 0;
    std::uint64_t m_samplesSeen = 0;
    qint64 m_samplesSeenAtMs = 0;

    std::function<qint64()> m_steppedClock;
    QElapsedTimer m_clock;
    QTimer* m_tick = nullptr;
    QThread m_analysisThread;
    TxAnalysisWorker* m_worker = nullptr;
};

}  // namespace AetherSDR::txlin

Q_DECLARE_METATYPE(AetherSDR::txlin::LinearityResult)
Q_DECLARE_METATYPE(AetherSDR::txlin::AbortReason)
