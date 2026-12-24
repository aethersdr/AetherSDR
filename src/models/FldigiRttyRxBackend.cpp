#include "FldigiRttyRxBackend.h"
#include "core/Resampler.h"
#include <QMetaObject>
#include <algorithm>
#include <cmath>
namespace AetherSDR {
namespace {
constexpr double kInputRate = 24000.0;
constexpr int kChunkSamples = 240;   // 10 ms at 24 kHz
constexpr int kChunkBytes = kChunkSamples * static_cast<int>(sizeof(float));
constexpr int kRingCapacity = static_cast<int>(kInputRate) * static_cast<int>(sizeof(float)) * 4;   // 4 s
// fldigi's one-tone settings name its filters: 1 "mark" is the upper one, 2 "space" the lower.
// The slice's mark is the lower audio tone unless REV is on, so the two change places.
FldigiRttyDemod::Settings forFilters(FldigiRttyDemod::Settings settings, bool reverse)
{
    if (!reverse && settings.selective != 0) { settings.selective = 3 - settings.selective; }
    return settings;
}
}
FldigiRttyRxBackend::FldigiRttyRxBackend() = default;
FldigiRttyRxBackend::~FldigiRttyRxBackend() { stop(); }
FldigiRttyDemod::Settings FldigiRttyRxBackend::settingsFrom(const QVariantMap& o)
{
    FldigiRttyDemod::Settings s;
    s.afc = o.value(QStringLiteral("afc"), s.afc).toBool();
    s.afcSpeed = std::clamp(o.value(QStringLiteral("afcSpeed"), s.afcSpeed).toInt(), 0, 2);
    s.squelch = o.value(QStringLiteral("squelch"), s.squelch).toBool();
    s.squelchLevel = std::clamp(o.value(QStringLiteral("squelchLevel"), s.squelchLevel).toDouble(), 0.0, 100.0);
    s.selective = std::clamp(o.value(QStringLiteral("selective"), s.selective).toInt(), 0, 2);
    s.unshiftOnSpace = o.value(QStringLiteral("unshiftOnSpace"), s.unshiftOnSpace).toBool();
    s.ita2Figures = o.value(QStringLiteral("ita2Figures"), s.ita2Figures).toBool();
    s.lowercase = o.value(QStringLiteral("lowercase"), s.lowercase).toBool();
    return s;
}
void FldigiRttyRxBackend::setOptions(const QVariantMap& options)
{
    QMutexLocker lock(&m_settingsMutex);
    m_settings = settingsFrom(options);
    m_settingsChanged = true;
}
void FldigiRttyRxBackend::start()
{
    if (m_running) { return; }
    m_running = true;
    m_toneChanged = true;
    m_settingsChanged = true;
    resetInput();
    auto* worker = QThread::create([this] { decodeLoop(); });
    worker->setObjectName(QStringLiteral("FldigiRttyDecoder"));
    m_workerThread.reset(worker);
    worker->start();
}
void FldigiRttyRxBackend::stop()
{
    if (!m_running) { return; }
    m_running = false;
    resetInput();
    if (m_workerThread) {
        m_workerThread->wait();
        m_workerThread.reset();
    }
}
void FldigiRttyRxBackend::feedPcmBlock(const DecoderPcmBlock& block)
{
    if (!m_running || !block.current() || block.samples.size() > PcmFrame::kMaxFrames) { return; }
    for (float sample : block.samples) {
        if (!std::isfinite(sample)) {
            resetInput();
            return;
        }
    }
    const QByteArray mono(reinterpret_cast<const char*>(block.samples.constData()),
                          block.samples.size() * static_cast<qsizetype>(sizeof(float)));
    QMutexLocker lock(&m_bufMutex);
    if (!m_running || !block.source.current()) { return; }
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
void FldigiRttyRxBackend::resetInput()
{
    QMutexLocker lock(&m_bufMutex);
    ++m_inputGeneration;
    m_ringBuf.clear();
    m_source = {};
    m_typedSource = false;
    queueResetStats(m_inputGeneration.load());
}
void FldigiRttyRxBackend::queueResetStats(quint64 generation)
{
    QMetaObject::invokeMethod(this, [this, generation] {
        if (m_inputGeneration.load() == generation) {
            emit statsReset();
            emit statsUpdated(0.0f, 0.0f, false);
            emit offsetChanged(0.0f);
        }
    }, Qt::QueuedConnection);
}
void FldigiRttyRxBackend::decodeLoop()
{
    FldigiRttyDemod demod;
    Resampler resampler(kInputRate, FldigiRttyDemod::kSampleRate, kChunkSamples);
    QByteArray resampled;
    quint64 workerGeneration = ~quint64{0};
    float lastOffset = 0.0f;
    bool tonesValid = true;
    quint64 callbackGeneration = ~quint64{0};
    bool callbackTyped = false;
    PcmStreamDescriptor callbackStream;
    while (m_running) {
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
        if (m_settingsChanged.exchange(false)) {
            QMutexLocker lock(&m_settingsMutex);
            demod.setSettings(forFilters(m_settings, m_reverse));
        }
        const bool toneChanged = m_toneChanged.exchange(false);
        if (workerGeneration != generation || toneChanged) {
            // queueResetStats() has already sent a zero offset for a new generation. After a tone
            // change the next reading sends it, so the pane never keeps the old tones' offset.
            if (workerGeneration != generation) { lastOffset = 0.0f; }
            workerGeneration = generation;
            // RTTY-mode audio: mark at the slice's Mark, space Shift above it; REV swaps them.
            const double m = m_markHz.load();
            const double s = m + m_shiftHz.load();
            const bool reverse = m_reverse;
            FldigiRttyDemod::Settings settings;
            {
                QMutexLocker lock(&m_settingsMutex);
                settings = forFilters(m_settings, reverse);
            }
            const bool wereValid = tonesValid;
            tonesValid = m > 0.0 && s > 0.0 && m <= FldigiRttyDemod::kHighestToneHz
                && s <= FldigiRttyDemod::kHighestToneHz;
            if (tonesValid) { demod.configure(reverse ? s : m, reverse ? m : s, m_baud.load(), settings); }
            else if (wereValid) {
                lastOffset = 0.0f;
                queueResetStats(generation);
            }
            resampler.reset();
        }
        // Tones the 8 kHz audio cannot carry hold the decoder idle until both are in range.
        if (!tonesValid) { continue; }
        const auto current = [this, generation, source, typed] {
            return m_running && m_inputGeneration.load() == generation && (!typed || source.current());
        };
        if (!current()) { continue; }
        // The callbacks carry this generation's revocation check; rebuild them only when it changes.
        if (callbackGeneration != generation || callbackTyped != typed
            || !(callbackStream == source.stream())) {
            callbackGeneration = generation;
            callbackTyped = typed;
            callbackStream = source.stream();
            demod.character = [this, current](char c, float score) {
                if (c == '\0' || c == '\a') { return; }
                const QString text(QChar::fromLatin1(c));
                QMetaObject::invokeMethod(this, [this, current, text, score] {
                    if (current()) { emit textDecoded(text, score); }
                }, Qt::QueuedConnection);
            };
            demod.statistics = [this, current, &demod, &lastOffset](float level, float snrDb, bool locked) {
                const float offset = static_cast<float>(std::round(demod.afcOffsetHz() * 10.0) / 10.0);
                const bool offsetMoved = offset != lastOffset;
                lastOffset = offset;
                QMetaObject::invokeMethod(this, [this, current, level, snrDb, locked, offset, offsetMoved] {
                    if (!current()) { return; }
                    emit statsUpdated(level, snrDb, locked);
                    if (offsetMoved) { emit offsetChanged(offset); }
                }, Qt::QueuedConnection);
            };
        }
        resampled.clear();
        const int n = resampler.process(reinterpret_cast<const float*>(chunk.constData()), kChunkSamples, resampled);
        if (n > 0) { demod.process(reinterpret_cast<const float*>(resampled.constData()), n); }
    }
}
}
