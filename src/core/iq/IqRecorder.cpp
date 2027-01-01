#include "core/iq/IqRecorder.h"

#include "core/LogManager.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QStorageInfo>

#include <algorithm>
#include <chrono>
#include <utility>

namespace AetherSDR {

namespace {
constexpr std::chrono::milliseconds kCheckInterval{500};
constexpr qint64 kDiskCheckMs = 10000;
constexpr qint64 kDiskReserveBytes = 512LL * 1024 * 1024;

QString diskProblem(const QString& basePath)
{
    const QStorageInfo disk(QFileInfo(basePath).absolutePath());
    return disk.isValid() && disk.bytesAvailable() < kDiskReserveBytes
        ? QStringLiteral("Less than 512 MB is free on the disk.") : QString();
}
} // namespace

IqRecorder::IqRecorder(QObject* parent) : QObject(parent)
{
    m_timer.setInterval(kCheckInterval);
    connect(&m_timer, &QTimer::timeout, this, &IqRecorder::check);
}

void IqRecorder::start(const QString& basePath, int channel, double centerHz, const QString& hardware)
{
    if (m_status.state != IqRecorderStatus::State::Idle) { return; }
    m_basePath = basePath;
    m_hardware = hardware;
    m_centerHz = centerHz;
    m_status = {};
    m_status.state = IqRecorderStatus::State::Waiting;
    m_status.channel = channel;
    publish();
}

void IqRecorder::stop()
{
    if (m_status.state != IqRecorderStatus::State::Idle) { finish({}); }
}

void IqRecorder::endStream(const QString& reason)
{
    if (m_status.state != IqRecorderStatus::State::Idle) { finish(reason); }
}

void IqRecorder::setCenter(double centerHz)
{
    m_centerHz = centerHz;
    m_writer.setCenter(centerHz);
}

void IqRecorder::setTransmitting(bool keyed)
{
    m_keyed = keyed;
    m_writer.setTransmitting(keyed);
}

void IqRecorder::addLevelReading(double dbm, double lowHz, double highHz)
{
    m_writer.addLevelReading(dbm, lowHz, highHz);
}

void IqRecorder::dropLevelReference()
{
    m_writer.dropLevelReference();
}

QString IqRecorder::rateChangedText(int fromHz, int toHz)
{
    return QStringLiteral("The IQ rate changed from %1 to %2 kHz.").arg(fromHz / 1000).arg(toHz / 1000);
}

// Returns what went wrong, or nothing.
QString IqRecorder::open(const DaxIqFrame& frame)
{
    if (!QDir().mkpath(QFileInfo(m_basePath).absolutePath())) {
        return QStringLiteral("The recording folder could not be created.");
    }
    const QString problem = diskProblem(m_basePath);
    if (!problem.isEmpty()) { return problem; }
    if (!m_writer.open(m_basePath, {frame.sampleRate, m_centerHz, QDateTime::currentDateTimeUtc(), m_hardware})) {
        return m_writer.errorString();
    }
    m_writer.setTransmitting(m_keyed);
    m_gaps.reset();
    m_lease = frame.active;
    m_revoked = false;
    m_lastSaveMs = 0;
    m_status.state = IqRecorderStatus::State::Recording;
    m_status.sampleRate = frame.sampleRate;
    m_status.dataPath = m_writer.dataPath();
    m_sincePacket.start();
    m_sinceSave.start();
    m_sinceDiskCheck.start();
    m_timer.start();
    publish();
    return {};
}

void IqRecorder::finish(const QString& reason)
{
    m_timer.stop();
    m_lease.reset();
    m_status.endReason = reason;
    if (!m_writer.close()) {
        m_status.endReason = reason.isEmpty() ? m_writer.errorString()
                                              : reason + QLatin1Char(' ') + m_writer.errorString();
    }
    if (!m_status.endReason.isEmpty()) {
        qCWarning(lcDax) << "IQ recording ended:" << m_status.endReason;
    }
    m_status.state = IqRecorderStatus::State::Idle;
    publish();
}

void IqRecorder::publish()
{
    if (m_status.sampleRate > 0) {
        m_status.seconds = static_cast<double>(m_writer.samples()) / m_status.sampleRate;
        m_status.bytes = m_writer.samples() * SigMfWriter::kBytesPerSample;
        m_status.gaps = m_writer.gaps();
        m_status.gapSeconds = static_cast<double>(m_writer.lostSamples()) / m_status.sampleRate;
        m_status.gapsExact = m_writer.gapsExact();
    }
    emit statusChanged(m_status);
}

void IqRecorder::receive(const DaxIqFrame& frame)
{
    if (m_status.state == IqRecorderStatus::State::Idle || frame.channel != m_status.channel
        || frame.samples.size() < 2 || !frame.current()) { return; }
    if (m_status.state == IqRecorderStatus::State::Waiting) {
        const QString problem = open(frame);
        if (!problem.isEmpty()) {
            finish(problem);
            return;
        }
    }
    if (frame.sampleRate != m_status.sampleRate) {
        finish(rateChangedText(m_status.sampleRate, frame.sampleRate));
        return;
    }
    // The stream was registered anew, for a reason only its owner knows: nothing
    // more is written, and endStream() or check() ends the recording.
    if (frame.active != m_lease) { return; }
    m_sincePacket.start();
    const IqGapTracker::Step step = m_gaps.next(frame.packetCount, frame.radioNs,
        frame.samples.size() / 2, frame.sampleRate);
    if (step.late) { return; }
    m_writer.addGap(step.missingSamples, step.exact);
    if (!m_writer.write(frame.samples)) { finish(m_writer.errorString()); }
}

// A revoked stream delivers no packet, so its end is only seen from here.
void IqRecorder::check()
{
    // Its owner learns the cause a moment later, so endStream() gets one more
    // interval to say it.
    if (!m_lease->load(std::memory_order_acquire) && std::exchange(m_revoked, true)) {
        finish(QStringLiteral("The IQ stream ended."));
        return;
    }
    if (m_sincePacket.elapsed() > IqGapTracker::kLongestHoleSeconds * 1000) {
        finish(QStringLiteral("No IQ arrived for %1 seconds.").arg(IqGapTracker::kLongestHoleSeconds));
        return;
    }
    if (m_sinceDiskCheck.elapsed() >= kDiskCheckMs) {
        m_sinceDiskCheck.start();
        const QString problem = diskProblem(m_basePath);
        if (!problem.isEmpty()) {
            finish(problem);
            return;
        }
    }
    // The file is written whole each time, so a long list of gaps is written
    // less often. A save waits for the disk while packets queue up, so a slow one
    // is followed by a longer pause. A failure is tried again, last in close().
    const qint64 pauseMs = std::max<qint64>(1000 * (1 + m_writer.captures() / 1000), 10 * m_lastSaveMs);
    if (m_writer.metadataChanged() && m_sinceSave.elapsed() >= pauseMs) {
        m_sinceSave.start();
        m_writer.saveMetadata();
        m_lastSaveMs = m_sinceSave.restart();
    }
    publish();
}

} // namespace AetherSDR
