#include "LiveMonitor.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QTimer>

#include <cmath>

namespace AetherSDR::txlin {
namespace {
constexpr int kAudioRate = 24000;
constexpr float kRail = 0.999f;
constexpr int kRailRun = 3;   // consecutive full-scale samples: a flat top
}  // namespace

LiveMonitor::LiveMonitor(QObject* parent) : QObject(parent)
{
    qRegisterMetaType<AetherSDR::txlin::LiveMonitor::SnapshotPtr>();
    m_thread.setObjectName(QStringLiteral("TxLinearityLive"));
}

LiveMonitor::~LiveMonitor()
{
    setRunning(false);
}

void LiveMonitor::setAudioTap(std::shared_ptr<TxAudioTap> tap)
{
    const bool wasRunning = m_running;
    setRunning(false);
    m_tap = std::move(tap);
    setRunning(wasRunning);
}

void LiveMonitor::setRunning(bool on)
{
    if (on == m_running) {
        return;
    }
    m_running = on;
    if (m_tap) {
        m_tap->setEnabled(on && m_wanted.source == LiveSource::AetherTxOutput);
    }
    if (m_stepped) {
        m_config = m_wanted;
        return;
    }
    if (!on) {
        m_thread.quit();
        m_thread.wait();
        m_context = nullptr;
        // Whatever is still queued is old by the time a view opens again.
        IqBlock stale;
        while (m_iq.pop(stale)) {
        }
        return;
    }
    m_config = m_wanted;   // the thread is not running yet
    m_context = new QObject;
    m_context->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_context, &QObject::deleteLater);
    QMetaObject::invokeMethod(m_context, [this, context = m_context] {
        auto* timer = new QTimer(context);
        timer->setTimerType(Qt::PreciseTimer);
        auto clock = std::make_shared<QElapsedTimer>();
        clock->start();
        connect(timer, &QTimer::timeout, context, [this, clock] {
            const double elapsed = double(clock->restart()) / 1000.0;
            tick(QDateTime::currentMSecsSinceEpoch(), elapsed);
        });
        timer->start(kTickMs);
    });
    m_thread.start();
}

void LiveMonitor::setConfig(const LiveConfig& config)
{
    m_wanted = config;
    if (m_tap) {
        m_tap->setEnabled(m_running && config.source == LiveSource::AetherTxOutput);
    }
    if (!m_running) {
        return;   // taken over by the next start
    }
    if (m_stepped) {
        m_config = config;
        return;
    }
    QMetaObject::invokeMethod(m_context, [this, config] { m_config = config; });
}

void LiveMonitor::submitIq(const QVector<float>& interleaved, int sampleRateHz)
{
    if (!m_running) {
        return;
    }
    // A full ring means the analysis fell behind: the next block it does take
    // follows a hole.
    if (!m_iq.push({interleaved, sampleRateHz, m_gap.exchange(false)})) {
        m_gap.store(true);
    }
}

void LiveMonitor::step(qint64 nowEpochMs, double elapsedSec)
{
    if (m_running) {
        tick(nowEpochMs, elapsedSec);
    }
}

void LiveMonitor::drainIq(qint64 nowMs)
{
    const float scale = float(1.0 / m_fullScale.load());
    IqBlock block;
    while (m_iq.pop(block)) {
        if (m_config.source != LiveSource::RadioOutput) {
            continue;
        }
        if (block.rate != m_iqRate) {
            m_iqRate = block.rate;
            LiveConfig config = m_config;
            config.sampleRateHz = double(m_iqRate);
            m_analyzer.configure(config);
        }
        if (block.gapBefore) {
            m_analyzer.discontinuity();
        }
        const std::size_t pairs = std::size_t(block.samples.size()) / 2;
        m_samples.resize(pairs);
        const float* src = block.samples.constData();
        for (std::size_t i = 0; i < pairs; ++i) {
            m_samples[i] = {src[2 * i] * scale, src[2 * i + 1] * scale};
        }
        m_analyzer.push(m_samples, nowMs);
    }
}

void LiveMonitor::drainAudio(qint64 nowMs)
{
    if (!m_tap || m_config.source != LiveSource::AetherTxOutput) {
        return;
    }
    m_audio.resize(4096);
    while (const std::size_t count = m_tap->pop(m_audio.data(), m_audio.size())) {
        const std::span<const float> audio(m_audio.data(), count);
        for (float s : audio) {
            m_railRun = std::abs(s) >= kRail ? m_railRun + 1 : 0;
            if (m_railRun == kRailRun) {
                m_analyzer.noteClipping(nowMs);
            }
        }
        m_analytic.process(audio, m_samples);
        m_analyzer.push(m_samples, nowMs);
    }
}

void LiveMonitor::tick(qint64 nowEpochMs, double elapsedSec)
{
    LiveConfig config = m_config;
    config.sampleRateHz = config.source == LiveSource::AetherTxOutput ? double(kAudioRate)
                                                                      : double(m_iqRate);
    m_analyzer.configure(config);
    m_analyzer.setKeyed(m_keyed.load());
    drainIq(nowEpochMs);
    drainAudio(nowEpochMs);
    auto snapshot = std::make_shared<LiveSnapshot>();
    m_analyzer.snapshot(nowEpochMs, elapsedSec, *snapshot);
    m_transforms.store(m_analyzer.transforms());
    emit snapshotReady(snapshot);
}

}  // namespace AetherSDR::txlin
