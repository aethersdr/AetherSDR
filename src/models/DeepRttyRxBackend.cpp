#include "DeepRttyRxBackend.h"
#include "core/CwModelAssets.h"
#include "core/DeepRttyEngine.h"
#include "core/LogManager.h"
#include "core/Resampler.h"
#include <QDir>
#include <QMetaObject>
#include <QMutexLocker>
#include <QStandardPaths>
#include <QThread>
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <numbers>
#include <numeric>
#include <vector>
namespace AetherSDR {
namespace {
// The commit-pinned URL cannot move under us; size and SHA-256 are checked anyway. The model's
// other constants (window, FFT, bins) are compiled into DeepRttyEngine: a new model changes both.
constexpr auto kModelSha256 = "84b80f2cdea5b8bc21564ab2aa42839ee81d25b614a98309d9bef0ef1230bfa7";
constexpr auto kModelCommit = "9cc243b730f96ac1804386e21b8fc96b869c4df9";
const QString kModelFile = QStringLiteral("model.onnx");
QVector<CwModelAssets::Asset> deepRttyManifest()
{
    return {{kModelFile, 14035612, kModelSha256}};
}
constexpr double kInputRate = 24000.0;
constexpr int kChunkSamples = 240;   // 10 ms at 24 kHz
constexpr int kChunkBytes = kChunkSamples * static_cast<int>(sizeof(float));
constexpr int kRingCapacity = static_cast<int>(kInputRate) * static_cast<int>(sizeof(float)) * 4;   // 4 s
constexpr int kStatsSamples = DeepRttyEngine::kSampleRate / 2;   // statistics every 0.5 s
constexpr int kWindowSeconds = DeepRttyEngine::kWindowSamples / DeepRttyEngine::kSampleRate;
constexpr double kPi = std::numbers::pi;

// The level and LOCKED: the mean score of the last ten characters, as the other decoders show
// them (#7427) but with this model's own limit. Text arrives once per interval, so the mean is
// kept that much longer than their 1.5 s.
class LockMeter {
public:
    static constexpr double kLockScore = 0.93;
    void reset(int intervalSeconds)
    {
        m_scores.clear();
        m_idleSamples = static_cast<int>((intervalSeconds + 1.5) * DeepRttyEngine::kSampleRate);
        m_quiet = 0;
    }
    void advance(int samples)
    {
        m_quiet += samples;
        if (m_quiet > m_idleSamples) { m_scores.clear(); }
    }
    void add(double score)
    {
        m_quiet = 0;
        m_scores.push_back(score);
        if (m_scores.size() > 10) { m_scores.pop_front(); }
    }
    double mean() const   // 0.5 (nothing received) to 1.0
    {
        return m_scores.size() < 2 ? 0.5
            : std::accumulate(m_scores.begin(), m_scores.end(), 0.0) / static_cast<double>(m_scores.size());
    }

private:
    std::deque<double> m_scores;
    int m_idleSamples{0};
    int m_quiet{0};
};

bool modelTones(float baud, int shiftHz)
{
    return std::fabs(baud - DeepRttyEngine::kBaud) < 0.01 && shiftHz == static_cast<int>(DeepRttyEngine::kShiftHz);
}

// The slice's RTTY-mode audio at 24 kHz to the model's input: the pair moved to 800 Hz at 3200 Hz
// with the mark on the lower tone (mirrored when it is the upper one). Mixed to baseband at the
// pair's centre, both rails resampled to 3200 Hz, low-passed to +/-700 Hz (audio further from the
// centre would fold into the model's 650-950 Hz band when made real), conjugated to mirror, then
// mixed up to 800 Hz. The model normalises its own level.
class FrontEnd {
public:
    FrontEnd()
        : m_i(kInputRate, DeepRttyEngine::kSampleRate, kChunkSamples, kTransitionPercent),
          m_q(kInputRate, DeepRttyEngine::kSampleRate, kChunkSamples, kTransitionPercent)
    {
        constexpr int half = kTaps / 2;
        constexpr double fc = 700.0 / DeepRttyEngine::kSampleRate;
        double sum = 0.0;
        for (int n = 0; n < kTaps; ++n) {
            const double k = n - half;
            const double sinc = k == 0 ? 2.0 * fc : std::sin(2.0 * kPi * fc * k) / (kPi * k);
            const double w = 0.42 - 0.5 * std::cos(2.0 * kPi * n / (kTaps - 1)) + 0.08 * std::cos(4.0 * kPi * n / (kTaps - 1));
            m_taps[static_cast<size_t>(n)] = sinc * w;
            sum += m_taps[static_cast<size_t>(n)];
        }
        for (double& t : m_taps) t /= sum;
    }
    void configure(double markHz, double spaceHz)
    {
        m_step = 2.0 * kPi * 0.5 * (markHz + spaceHz) / kInputRate;
        m_mirror = markHz > spaceHz;
        reset();
    }
    void reset()
    {
        m_i.reset(); m_q.reset();
        m_phase = 0.0;
        m_histI.fill(0.0); m_histQ.fill(0.0);
        m_pos = 0;
        m_up = 0;
    }
    void process(const float* in, int n, std::vector<float>& out)
    {
        m_bufI.resize(static_cast<size_t>(n)); m_bufQ.resize(static_cast<size_t>(n));
        for (int k = 0; k < n; ++k) {
            m_bufI[static_cast<size_t>(k)] = static_cast<float>(in[k] * std::cos(m_phase));
            m_bufQ[static_cast<size_t>(k)] = static_cast<float>(-in[k] * std::sin(m_phase));
            m_phase += m_step;
            if (m_phase > 2.0 * kPi) m_phase -= 2.0 * kPi;
        }
        const int ni = m_i.process(m_bufI.data(), n, m_outI);
        const int nq = m_q.process(m_bufQ.data(), n, m_outQ);
        const auto* ri = reinterpret_cast<const float*>(m_outI.constData());
        const auto* rq = reinterpret_cast<const float*>(m_outQ.constData());
        for (int k = 0; k < std::min(ni, nq); ++k) {
            m_histI[static_cast<size_t>(m_pos)] = ri[k];
            m_histQ[static_cast<size_t>(m_pos)] = rq[k];
            double zi = 0.0, zq = 0.0;
            for (int t = 0; t < kTaps; ++t) {
                const size_t h = static_cast<size_t>((m_pos - t + kTaps) % kTaps);
                zi += m_taps[static_cast<size_t>(t)] * m_histI[h];
                zq += m_taps[static_cast<size_t>(t)] * m_histQ[h];
            }
            m_pos = (m_pos + 1) % kTaps;
            if (m_mirror) zq = -zq;
            // x 2 restores the real tone's amplitude; e^(j pi up/2) is the 800 Hz mix at 3200 Hz.
            const int phase = m_up++ & 3;
            const double y = phase == 0 ? zi : phase == 1 ? -zq : phase == 2 ? -zi : zq;
            out.push_back(static_cast<float>(2.0 * y));
        }
    }
private:
    static constexpr int kTaps = 129;
    // Passes the 700 Hz that the low-pass below keeps, and delays the audio by 0.04 s; the
    // resampler's default of 2 % delays it by 0.57 s.
    static constexpr double kTransitionPercent = 33.0;
    Resampler m_i, m_q;
    std::array<double, kTaps> m_taps{};
    std::array<double, kTaps> m_histI{}, m_histQ{};
    std::vector<float> m_bufI, m_bufQ;
    QByteArray m_outI, m_outQ;
    double m_phase{0.0}, m_step{0.0};
    bool m_mirror{false};
    int m_pos{0};
    unsigned m_up{0};
};
}

QString DeepRttyRxBackend::modelDirectory()
{
    const QString overridePath = qEnvironmentVariable("AETHER_DEEPRTTY_MODEL_DIR");
    return overridePath.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/models/deeprtty-9cc243b7")
        : overridePath;
}

QString DeepRttyRxBackend::modelPath() { return QDir(modelDirectory()).filePath(kModelFile); }

QByteArray DeepRttyRxBackend::modelSha256() { return kModelSha256; }

QString DeepRttyRxBackend::modelBaseUrl()
{
    return QStringLiteral("https://raw.githubusercontent.com/e04/DeepRTTY/%1/").arg(QLatin1String(kModelCommit));
}

DeepRttyRxBackend::DeepRttyRxBackend() : DeepRttyRxBackend(modelDirectory(), modelBaseUrl(), nullptr) {}

DeepRttyRxBackend::DeepRttyRxBackend(QString directory, QString baseUrl, QNetworkAccessManager* network)
    : m_assets(std::make_unique<CwModelAssets>(directory, std::move(baseUrl), deepRttyManifest(), network)),
      m_directory(std::move(directory))
{
    connect(m_assets.get(), &CwModelAssets::checking, this, [this] { setStatus(tr("Checking model…")); });
    connect(m_assets.get(), &CwModelAssets::progress, this, [this](qint64 got, qint64 total) {
        setStatus(tr("Download %1%").arg(total > 0 ? got * 100 / total : 0));
    });
    connect(m_assets.get(), &CwModelAssets::failed, this, [this](const QString& reason) {
        m_preparing = false;
        m_canRetry = true;
        m_detail = reason;
        setStatus(tr("Model unavailable"));
    });
    connect(m_assets.get(), &CwModelAssets::ready, this, [this] {
        if (!m_started || !m_preparing) { return; }
        m_preparing = false;
        m_detail.clear();
        setStatus(tr("Loading DeepRTTY…"));
        launchWorker();
    });
}

DeepRttyRxBackend::~DeepRttyRxBackend()
{
    // Destruction must not publish status into a still-connected owner.
    disconnect();
    stop();
}

void DeepRttyRxBackend::setStatus(const QString& status)
{
    if (status == m_status) { return; }
    m_status = status;
    emit statusChanged();
}

// Running: blank, or why no text is coming yet.
void DeepRttyRxBackend::refreshStatus()
{
    if (!m_started || m_preparing || !m_ready) { return; }
    setStatus(m_markHz <= 0 ? tr("Idle while Mark is 0 Hz")
              : !modelTones(m_baud, m_shiftHz) ? tr("DeepRTTY decodes 45.45 Bd, 170 Hz only")
              : m_listening ? tr("Listening: first text after about %1 s").arg(kWindowSeconds + m_intervalSeconds.load())
                            : QString{});
}

// A letter waits half an interval on average for its window, then the 0.5 s edge guard and one
// more interval until the next window confirms it (measured medians: 2.1, 3.5 and 6.6 s).
QString DeepRttyRxBackend::delayNote() const
{
    return tr("about %1 s late").arg(std::lround(0.5 + 1.5 * m_intervalSeconds.load()));
}

void DeepRttyRxBackend::setMarkFreqHz(int hz)
{
    if (m_markHz.exchange(hz) == hz) { return; }
    m_restart = true;
    refreshStatus();
}

void DeepRttyRxBackend::setShiftHz(int hz)
{
    if (m_shiftHz.exchange(hz) == hz) { return; }
    m_restart = true;
    refreshStatus();
}

void DeepRttyRxBackend::setBaudRate(float baud)
{
    if (m_baud.exchange(baud) == baud) { return; }
    m_restart = true;
    refreshStatus();
}

void DeepRttyRxBackend::setOptions(const QVariantMap& options)
{
    // The 6 s window leaves too little overlap for an interval of 5 s or more.
    const int wanted = options.value(QStringLiteral("interval"), 1).toInt();
    const int interval = (wanted == 2 || wanted == 4) ? wanted : 1;
    m_unshiftOnSpace = options.value(QStringLiteral("unshiftOnSpace"), true).toBool();
    if (m_intervalSeconds.exchange(interval) == interval) { return; }
    m_restart = true;
    refreshStatus();
    emit statusChanged();   // delayNote() follows the interval
}

void DeepRttyRxBackend::start()
{
    if (m_started) { return; }
    m_started = true;
    ++m_runId;
    resetInput();
    if (m_canceled) {
        m_canRetry = true;
        setStatus(tr("Download canceled"));
        return;
    }
    prepare();
}

void DeepRttyRxBackend::prepare()
{
    m_canceled = false;
    m_preparing = true;
    m_canRetry = false;
    m_ready = false;
    m_detail.clear();
    setStatus(tr("Checking model…"));
    m_assets->ensure();
}

void DeepRttyRxBackend::stop()
{
    m_started = false;
    if (m_preparing) {
        m_assets->cancel();
        m_preparing = false;
    }
    m_canRetry = false;
    m_ready = false;
    m_detail.clear();
    stopWorker();
    setStatus({});
}

void DeepRttyRxBackend::cancelPreparation()
{
    if (!m_preparing) { return; }
    m_assets->cancel();
    m_preparing = false;
    m_canRetry = true;
    m_canceled = true;
    setStatus(tr("Download canceled"));
}

void DeepRttyRxBackend::retry()
{
    if (!m_started || m_preparing || m_workerRun) { return; }
    stopWorker();   // joins a worker that exited on a failed load
    prepare();
}

void DeepRttyRxBackend::launchWorker()
{
    if (m_worker) { return; }
    // Input that arrived while the model was prepared (up to the ring's 4 s) is decoded.
    m_restart = true;
    m_listening = true;
    m_workerRun = true;
    const quint64 runId = m_runId;
    const QString modelPath = QDir(m_directory).filePath(kModelFile);
    m_worker = QThread::create([this, runId, modelPath] { decodeLoop(runId, modelPath); });
    m_worker->setObjectName(QStringLiteral("DeepRttyDecoder"));
    m_worker->start();
}

void DeepRttyRxBackend::stopWorker()
{
    if (!m_worker) { return; }
    m_workerRun = false;
    resetInput();
    m_worker->wait();
    delete m_worker;
    m_worker = nullptr;
}

void DeepRttyRxBackend::feedPcmBlock(const DecoderPcmBlock& block)
{
    if (!m_started || !block.current() || block.samples.size() > PcmFrame::kMaxFrames) { return; }
    for (float sample : block.samples) {
        if (!std::isfinite(sample)) {
            resetInput();
            return;
        }
    }
    const QByteArray mono(reinterpret_cast<const char*>(block.samples.constData()),
                          block.samples.size() * static_cast<qsizetype>(sizeof(float)));
    QMutexLocker lock(&m_bufMutex);
    if (!m_started || !block.source.current()) { return; }
    // A new source, a discontinuity or an overrun retires the decoder's state.
    if (block.discontinuity || !m_typedSource || block.source.stream() != m_source.stream()
        || m_ringBuf.size() + mono.size() > kRingCapacity) {
        ++m_inputGeneration;
        m_ringBuf.clear();
        queueResetStats(m_inputGeneration.load());
    }
    m_source = block.source;
    m_typedSource = true;
    m_ringBuf.append(mono);
}

void DeepRttyRxBackend::resetInput()
{
    QMutexLocker lock(&m_bufMutex);
    ++m_inputGeneration;
    m_ringBuf.clear();
    m_source = {};
    m_typedSource = false;
    queueResetStats(m_inputGeneration.load());
}

void DeepRttyRxBackend::queueResetStats(quint64 generation)
{
    QMetaObject::invokeMethod(this, [this, generation] {
        if (m_inputGeneration.load() == generation) {
            emit statsReset();
            emit statsUpdated(0.0f, 0.0f, false);
        }
    }, Qt::QueuedConnection);
}

void DeepRttyRxBackend::decodeLoop(quint64 runId, const QString& modelPath)
{
    DeepRttyEngine engine;
    const bool loaded = engine.loadModel(modelPath.toStdString());
    qCInfo(lcDsp) << "DeepRttyRxBackend: model load" << (loaded ? "ok" : "FAILED") << modelPath;
    if (!loaded) {
        QMetaObject::invokeMethod(this, [this, runId] {
            if (runId != m_runId || !m_started) { return; }
            m_canRetry = true;
            m_detail = tr("The DeepRTTY model did not load.");
            setStatus(tr("Model unavailable"));
        }, Qt::QueuedConnection);
        m_workerRun = false;
        return;
    }
    QMetaObject::invokeMethod(this, [this, runId] {
        if (runId != m_runId || !m_started) { return; }
        m_ready = true;
        refreshStatus();
    }, Qt::QueuedConnection);
    FrontEnd frontEnd;
    DeepRttyIta2 ita2;
    LockMeter meter;
    std::vector<float> model;
    quint64 workerGeneration = ~quint64{0};
    bool decodable = true;
    bool listening = true;
    int64_t firstTextAt = 0;
    int sinceStats = 0;
    const auto postListening = [this, runId](bool on) {
        QMetaObject::invokeMethod(this, [this, runId, on] {
            if (runId != m_runId || !m_started) { return; }
            m_listening = on;
            refreshStatus();
        }, Qt::QueuedConnection);
    };
    while (m_workerRun) {
        QByteArray chunk;
        quint64 generation = 0;
        PcmEpochLease source;
        bool typed = false;
        {
            QMutexLocker lock(&m_bufMutex);
            if (m_ringBuf.size() < kChunkBytes) {
                lock.unlock();
                QThread::msleep(10);
                continue;
            }
            chunk = m_ringBuf.left(kChunkBytes);
            m_ringBuf.remove(0, kChunkBytes);
            generation = m_inputGeneration.load();
            source = m_source;
            typed = m_typedSource;
        }
        const bool restart = m_restart.exchange(false);
        if (workerGeneration != generation || restart) {
            workerGeneration = generation;
            // RTTY-mode audio: mark at the slice's Mark, space Shift above it; REV swaps them.
            const double m = m_markHz.load();
            const double s = m + m_shiftHz.load();
            frontEnd.configure(m_reverse ? s : m, m_reverse ? m : s);
            DeepRttyEngine::Config config;
            const int interval = m_intervalSeconds.load();
            config.hopSeconds = interval;
            engine.start(config);
            ita2 = DeepRttyIta2();
            meter.reset(interval);
            listening = true;
            firstTextAt = static_cast<int64_t>(kWindowSeconds + interval) * DeepRttyEngine::kSampleRate;
            postListening(true);
            decodable = m > 0.0 && modelTones(m_baud.load(), m_shiftHz.load());
            sinceStats = 0;
        }
        const auto current = [this, generation, source, typed] {
            return m_workerRun && m_inputGeneration.load() == generation && (!typed || source.current());
        };
        if (!current()) { continue; }
        model.clear();
        frontEnd.process(reinterpret_cast<const float*>(chunk.constData()), kChunkSamples, model);
        sinceStats += static_cast<int>(model.size());
        meter.advance(static_cast<int>(model.size()));
        ita2.setUnshiftOnSpace(m_unshiftOnSpace);
        if (decodable && !model.empty()) {
            for (const DeepRttyToken& token : engine.push(model.data(), model.size())) {
                double score = 0.0;
                const char c = ita2.decodeToken(token, &score);
                score = std::clamp(score, 0.5, 1.0);   // a probability, on the pane's scale of 0.5 to 1.0
                // Before the filter below: a station that pauses sends LTRS, and stays LOCKED.
                meter.add(score);
                if (c == '\0' || c == '\a') { continue; }
                const float confidence = static_cast<float>(score);
                const QString text(QChar::fromLatin1(c));
                QMetaObject::invokeMethod(this, [this, current, text, confidence] {
                    if (current()) { emit textDecoded(text, confidence); }
                }, Qt::QueuedConnection);
            }
        }
        if (listening && decodable && engine.totalSamples() >= firstTextAt) {
            listening = false;
            postListening(false);
        }
        if (sinceStats >= kStatsSamples) {
            sinceStats -= kStatsSamples;
            const double mean = meter.mean();
            const float level = static_cast<float>(2.0 * (mean - 0.5));
            const bool locked = mean > LockMeter::kLockScore;
            QMetaObject::invokeMethod(this, [this, current, level, locked] {
                if (current()) { emit statsUpdated(level, 0.0f, locked); }
            }, Qt::QueuedConnection);
        }
    }
}
}
