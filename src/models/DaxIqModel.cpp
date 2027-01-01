#include "DaxIqModel.h"
#include "core/AppActivity.h"
#include "core/LogManager.h"
#include "core/ShutdownTrace.h"

#include <QDebug>
#include <QMetaMethod>
#include <QDir>
#include <QProcess>
#include <QtEndian>
#include <cmath>
#include <cstring>
#include <utility>
#include <QPointer>
#include <QTimer>
#ifndef Q_OS_WIN
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>   // mkfifo, mkdir, chmod, lstat, S_ISFIFO
#include <cerrno>       // errno
#endif

namespace AetherSDR {

#ifndef Q_OS_WIN
namespace {

// Per-user FIFO dir ($XDG_RUNTIME_DIR/aethersdr, else /run/user/<uid>/aethersdr,
// else /tmp/aethersdr-<uid>), created 0700. Mirrors PipeWireAudioBridge::daxFifoDir
// — owner-only, NOT world-writable /tmp (GHSA-x8xf-4g5v-ppf9).
QString iqFifoDir()
{
    QString base = QString::fromLocal8Bit(qgetenv("XDG_RUNTIME_DIR"));
    if (base.isEmpty()) {
        const QString runUser = QStringLiteral("/run/user/%1").arg(::getuid());
        base = QDir(runUser).exists() ? runUser
                                      : QStringLiteral("/tmp/aethersdr-%1").arg(::getuid());
    }
    const QString dir = base + QStringLiteral("/aethersdr");
    if (::mkdir(dir.toUtf8().constData(), 0700) != 0 && errno != EEXIST)
        return {};
    ::chmod(dir.toUtf8().constData(), 0700);
    return dir;
}

QString iqPipePath(int channel)
{
    const QString dir = iqFifoDir();
    return dir.isEmpty() ? QString()
                         : QStringLiteral("%1/iq-%2.pipe").arg(dir).arg(channel);
}

// TOCTOU-safe owner-only FIFO (mirrors PipeWireAudioBridge::makeOwnedFifo):
// mkfifo(0600); on EEXIST, only reuse it if it is our own FIFO, else refuse.
bool makeOwnedFifo(const QString& path)
{
    const QByteArray pb = path.toUtf8();
    if (::mkfifo(pb.constData(), 0600) == 0) return true;
    if (errno != EEXIST) return false;
    struct stat st{};
    if (::lstat(pb.constData(), &st) != 0 || !S_ISFIFO(st.st_mode)
        || st.st_uid != ::getuid())
        return false;                       // refuse to clobber a foreign file
    if (::unlink(pb.constData()) != 0) return false;
    return ::mkfifo(pb.constData(), 0600) == 0;
}

// Synchronous pactl; returns the loaded module index (0 on failure).
// Mirrors PipeWireAudioBridge::runPactl — replaces the old fire-and-forget
// QProcess::startDetached so we KNOW the module loaded (and can unload by index).
quint32 runPactlSync(const QStringList& args)
{
    QProcess proc;
    proc.start(QStringLiteral("pactl"), args);
    if (!proc.waitForFinished(5000)) {
        qCWarning(lcAudio) << "DaxIqWorker: pactl timed out:" << args;
        return 0;
    }
    if (proc.exitCode() != 0) {
        qCWarning(lcAudio) << "DaxIqWorker: pactl failed:"
                           << proc.readAllStandardError().trimmed();
        return 0;
    }
    bool ok = false;
    const quint32 idx = proc.readAllStandardOutput().trimmed().toUInt(&ok);
    return ok ? idx : 0;
}

DaxIqModel::PactlRunner& pactlRunnerForTest()
{
    static DaxIqModel::PactlRunner runner;
    return runner;
}

quint32 runPactl(const QStringList& args)
{
    const DaxIqModel::PactlRunner& runner = pactlRunnerForTest();
    return runner ? runner(args) : runPactlSync(args);
}

} // namespace
#endif // !Q_OS_WIN

// ─── DaxIqModel ──────────────────────────────────────────────────────────────

DaxIqModel::DaxIqModel(QObject* parent)
    : QObject(parent)
{
    for (int i = 0; i < NUM_CHANNELS; ++i)
        m_streams[i].channel = i + 1;

}

void DaxIqModel::enableOutputs()
{
    if (m_outputs) { return; }
    m_outputs = true;
    m_worker = new DaxIqWorker;
    m_workerThread.setObjectName(QStringLiteral("DaxIq"));
    m_worker->moveToThread(&m_workerThread);
    connect(&m_workerThread, &QThread::finished, m_worker, &QObject::deleteLater);
    startStreamThread(&m_workerThread);
    bindOutput();
}

void DaxIqModel::bindReceive(DaxReceive* source)
{
    disconnect(m_samples);
    disconnect(m_pipe);
    m_receive = source;
    if (m_receive) {
        m_samples = m_receive->subscribeIq(this, [this](const DaxIqFrame& frame) { receive(frame); });
        bindOutput();
    }
}

void DaxIqModel::bindOutput()
{
    if (m_receive && m_worker) {
        m_pipe = m_receive->subscribeIq(m_worker, [worker = m_worker](const DaxIqFrame& frame) {
            worker->writeFrame(frame);
        });
    }
}

DaxIqModel::~DaxIqModel()
{
    for (const AudioControlGuard& guard : m_createGuards) { guard.revoke(); }
    ShutdownTrace trace("dax_iq.thread.join");
    disconnect(m_pipe);
    disconnect(m_samples);
    if (!m_worker) { return; }
    m_workerThread.quit();
    m_workerThread.wait();
}

const DaxIqModel::IqStream& DaxIqModel::stream(int channel) const
{
    static const IqStream empty;
    int idx = channelIndex(channel);
    if (idx < 0 || idx >= NUM_CHANNELS) return empty;
    return m_streams[idx];
}

void DaxIqModel::receive(const DaxIqFrame& frame)
{
    const int idx = channelIndex(frame.channel);
    if (idx < 0 || idx >= NUM_CHANNELS || !frame.current()
        || stream(frame.channel).streamId != frame.streamId) { return; }
    Meter& meter = m_meters[idx];
    if (frame.discontinuity || frame.active != meter.lease) { meter = {0, 0, frame.active}; }
    for (float sample : frame.samples) {
        meter.sumSq += static_cast<double>(sample) * sample;
    }
    meter.count += frame.samples.size() / 2;
    if (meter.count >= 2400) {
        const float rms = static_cast<float>(std::sqrt(meter.sumSq / meter.count));
        meter = {0, 0, frame.active};
        const QPointer<DaxIqModel> alive(this);
        emit iqLevelReady(frame.channel, rms);
        if (!alive || !frame.current()) { return; }
    }
    if (frame.discontinuity) {
        const QPointer<DaxIqModel> alive(this);
        emit iqGap(frame.channel);
        if (!alive || !frame.current()) { return; }
    }
    emit iqSamplesReady(frame.channel, frame.samples, frame.sampleRate, frame.radioTimeNs);
}

void DaxIqModel::setPactlRunnerForTest(PactlRunner runner)
{
#ifndef Q_OS_WIN
    pactlRunnerForTest() = std::move(runner);
#else
    Q_UNUSED(runner);
#endif
}

void DaxIqModel::setSampleRateProvider(std::function<QList<int>()> provider)
{
    m_sampleRateProvider = std::move(provider);
}

QList<int> DaxIqModel::supportedSampleRates() const
{
    return m_sampleRateProvider ? m_sampleRateProvider() : QList<int>{};
}

bool DaxIqModel::supportsSampleRate(int rate) const
{
    return supportedSampleRates().contains(rate);
}

int DaxIqModel::sampleRateForPreference(int rate) const
{
    const QList<int> rates = supportedSampleRates();
    if (rates.contains(rate)) {
        return rate;
    }
    if (rate == 192000 && rates.contains(96000)) {
        return 96000;
    }
    return rates.contains(48000) ? 48000 : 0;
}

int DaxIqModel::requestedSampleRate(int channel) const
{
    const int idx = channelIndex(channel);
    if (idx < 0 || idx >= NUM_CHANNELS) {
        return 0;
    }
    return sampleRateForPreference(m_desiredRate[idx]);
}

ReceiveDispatch DaxIqModel::dispatch(AudioStreamRequest request, const AudioStreamCompletion& completion)
{
    if (QThread::currentThread() != thread() || !request.valid() || request.kind != AudioStreamKind::Iq
        || request.channel < 1 || request.channel > NUM_CHANNELS) { return ReceiveDispatch::Unsupported; }
    const QPointer<DaxIqModel> alive(this);
    const quint64 session = m_controlSession;
    const ControlDispatcher dispatcher = m_dispatcher;
    emit controlRequested(request);
    if (!alive) { return ReceiveDispatch::Unsupported; }
    const int idx = channelIndex(request.channel);
    if (session != m_controlSession || (request.guard.present() && !request.guard.permits())
        || (request.action == AudioStreamAction::SetIqRate && request.sampleRate != requestedSampleRate(request.channel))
        || (request.action == AudioStreamAction::Remove && m_wanted[idx])) {
        if (completion) { completion({{RadioControlReply::Kind::Cancelled, -1, QStringLiteral("IQ intent retired")}, 0}); }
        return ReceiveDispatch::Unsupported;
    }
    if (dispatcher) { return dispatcher(std::move(request), completion); }
    if (completion) { completion({{RadioControlReply::Kind::Refused, -1, QStringLiteral("no IQ control dispatcher")}, 0}); }
    return ReceiveDispatch::Unsupported;
}

bool DaxIqModel::createPending(int channel) const
{
    return channel >= 1 && channel <= NUM_CHANNELS && m_createPending[channel - 1];
}

quint64 DaxIqModel::streamRevision(int channel) const
{
    return channel >= 1 && channel <= NUM_CHANNELS ? m_streamRevisions[channel - 1] : 0;
}

bool DaxIqModel::retiringCreate(int channel) const
{
    return createPending(channel) && !m_wanted[channel - 1] && !m_createGuards[channel - 1].permits();
}

bool DaxIqModel::createStream(int channel)
{
    if (QThread::currentThread() != thread() || channel < 1 || channel > NUM_CHANNELS
        || supportedSampleRates().isEmpty()) { return false; }
    const int idx = channelIndex(channel);
    if (m_streams[idx].exists || (m_createPending[idx] && !retiringCreate(channel))) { return false; }
    m_intentKnown[idx] = true;
    m_wanted[idx] = true;
    ++m_streamRevisions[idx];
    // One ownership revision can span a cancelled predecessor's cleanup and
    // the new allocation. Never issue simultaneous creates on one channel.
    if (m_createPending[idx]) {
        m_retryAfterCancel[idx] = true;
        return false;
    }
    return issueCreate(channel);
}

bool DaxIqModel::issueCreate(int channel)
{
    const int idx = channelIndex(channel);
    m_createPending[idx] = true;
    m_createdIds[idx] = 0;
    m_createGuards[idx] = AudioControlGuard::create(30000);
    const quint64 session = m_controlSession;
    const QPointer<DaxIqModel> alive(this);
    const quint64 attempt = ++m_createAttempts[idx];
    QTimer::singleShot(30000, this, [alive, idx, session, attempt] {
        if (alive && alive->m_controlSession == session && alive->m_createAttempts[idx] == attempt
            && alive->m_createPending[idx]) {
            alive->removeStream(idx + 1);
            if (!alive || alive->m_controlSession != session || alive->m_createAttempts[idx] != attempt) { return; }
            alive->m_createPending[idx] = false;
            emit alive->streamChanged(idx + 1);
        }
    });
    AudioStreamRequest request{AudioStreamKind::Iq, AudioStreamAction::Create, 0, channel};
    request.guard = m_createGuards[idx];
    return dispatch(request, [alive, idx, session, attempt, channel](const AudioStreamReply& reply) {
        if (!alive || alive->m_controlSession != session || alive->m_createAttempts[idx] != attempt
            || !alive->m_createPending[idx]) { return; }
        if (reply.result.kind == RadioControlReply::Kind::Accepted) {
            alive->m_createdIds[idx] = reply.streamId;
            return;
        }
        if (reply.streamId != 0) { alive->m_ignoredStreams.insert(reply.streamId); }
        if (alive->m_wanted[idx] && std::exchange(alive->m_retryAfterCancel[idx], false)
            && reply.result.kind == RadioControlReply::Kind::Cancelled) {
            QTimer::singleShot(0, alive, [alive, idx, channel, session, attempt] {
                if (!alive || alive->m_controlSession != session || alive->m_createAttempts[idx] != attempt
                    || !alive->m_createPending[idx]) { return; }
                if (alive->m_wanted[idx]) {
                    alive->issueCreate(channel);
                } else {
                    alive->m_createPending[idx] = false;
                    emit alive->streamChanged(channel);
                }
            });
        } else {
            alive->m_createPending[idx] = false;
            alive->m_wanted[idx] = false;
            // Refusal has no allocation to retire. Future status is passive.
            if (reply.result.kind == RadioControlReply::Kind::Refused) { alive->m_intentKnown[idx] = false; }
            emit alive->streamChanged(channel);
        }
    }) == ReceiveDispatch::Dispatched;
}

void DaxIqModel::removeStream(int channel)
{
    if (QThread::currentThread() != thread()) { return; }
    int idx = channelIndex(channel);
    if (idx < 0 || idx >= NUM_CHANNELS) return;
    m_wanted[idx] = false;
    m_intentKnown[idx] = true;
    m_retryAfterCancel[idx] = false;
    m_createGuards[idx].revoke();
    const quint32 id = m_streams[idx].exists ? m_streams[idx].streamId : m_createdIds[idx];
    if (id == 0) { return; }
    if (!m_streams[idx].exists) {
        // The create reply already supplied an ID. No outstanding reply can
        // trigger a retry, even if its matching status never arrives.
        m_ignoredStreams.insert(id);
        m_createdIds[idx] = 0;
        m_createPending[idx] = false;
    }
    dispatch({AudioStreamKind::Iq, AudioStreamAction::Remove, id, channel});
}

void DaxIqModel::setSampleRate(int channel, int rate)
{
    if (QThread::currentThread() != thread()) { return; }
    int idx = channelIndex(channel);
    if (idx < 0 || idx >= NUM_CHANNELS) return;
    if (!supportsSampleRate(rate)) {
        qCWarning(lcProtocol) << "DaxIqModel: unsupported IQ sample rate" << rate;
        return;
    }
    m_desiredRate[idx] = rate;   // remember even if the stream isn't up yet
    if (!m_streams[idx].exists || m_streams[idx].streamId == 0) return;
    m_streams[idx].rateSettling = m_streams[idx].sampleRate != rate;
    dispatch({AudioStreamKind::Iq, AudioStreamAction::SetIqRate, m_streams[idx].streamId, channel, rate});
}

void DaxIqModel::applyStreamDelta(const AudioStreamDelta& delta)
{
    const quint32 streamId = delta.streamId;
    if (m_ignoredStreams.contains(streamId)) { return; }
    // Find which channel this stream belongs to
    const int ch = delta.channel.value_or(-1);

    // Try to find existing stream by ID
    int idx = -1;
    for (int i = 0; i < NUM_CHANNELS; ++i) {
        if (m_streams[i].streamId == streamId && m_streams[i].exists) {
            idx = i;
            break;
        }
    }

    // New stream — assign by channel
    bool isNew = false;
    if (idx < 0 && ch >= 1 && ch <= NUM_CHANNELS) {
        idx = channelIndex(ch);
        if ((m_intentKnown[idx] && !m_wanted[idx])
            || (m_createPending[idx] && !m_createGuards[idx].permits())) { return; }
        if (m_streams[idx].exists) { return; }
        if (!m_createPending[idx]) { ++m_streamRevisions[idx]; }
        m_streams[idx].streamId = streamId;
        m_streams[idx].exists = true;
        m_createPending[idx] = false;
        isNew = true;
        qCDebug(lcProtocol) << "DaxIqModel: new IQ stream ch" << ch
                            << "id" << Qt::hex << streamId;
    }

    if (idx < 0) return;

    auto& s = m_streams[idx];

    const int newRate = delta.iqRate.value_or(s.sampleRate);
    if (isNew || newRate != s.sampleRate) {
        s.sampleRate = newRate;
        if (m_worker && m_wanted[idx]) {
            QMetaObject::invokeMethod(m_worker, [worker = m_worker, ch = s.channel, newRate, streamId] {
                worker->destroyPipe(ch);
                worker->createPipe(ch, newRate, streamId);
            });
        }
    }

    // If the user selected a non-default rate before enabling, the radio creates
    // the stream at its 48k default; re-apply the desired rate now that it exists
    // (proven path: "stream set ... daxiq_rate="). The rate-change status it
    // produces flows back through the guard above and rebuilds the pipe at rate.
    const int desiredRate = m_wanted[idx] ? requestedSampleRate(s.channel) : 0;
    const bool reapplyPending = isNew && desiredRate != 0 && desiredRate != s.sampleRate;
    if (reapplyPending) {
        const quint64 revision = m_streamRevisions[idx];
        const QPointer<DaxIqModel> alive(this);
        dispatch({AudioStreamKind::Iq, AudioStreamAction::SetIqRate, s.streamId, s.channel, desiredRate});
        if (!alive || revision != m_streamRevisions[idx] || !m_wanted[idx]) { return; }
    }
    // "Rate-settling" until the actual sampleRate reaches the desired rate (the
    // applet holds its combo meanwhile). Tracks the rate gap itself, not
    // reapplyPending/isNew, so an interleaved non-rate status can't clear it early.
    // If the radio never echoes the rate it stays set; cosmetic only.
    s.rateSettling = desiredRate != 0 && desiredRate != s.sampleRate;

    if (delta.pan)
        s.panId = *delta.pan;
    if (delta.active)
        s.active = *delta.active;

    // Emit unconditionally so the On/Off button and meter gating sync the moment
    // the stream exists — even during the transient 48k state. Suppressing it
    // (as before) left a channel stuck "Off" with the meter pinned at 0 whenever
    // the radio rejected or never echoed the daxiq_rate re-apply, despite IQ
    // flowing. The applet suppresses only the *combo* sync while rateSettling, so
    // the user's rate selection still never visibly flips to 48k.
    emit streamChanged(s.channel);
}

void DaxIqModel::handleStreamRemoved(quint32 streamId)
{
    m_ignoredStreams.remove(streamId);
    for (int i = 0; i < NUM_CHANNELS; ++i) {
        if (m_streams[i].streamId == streamId) {
            m_createdIds[i] = 0;
            m_wanted[i] = false;
            m_intentKnown[i] = false;
            m_createGuards[i].revoke();
            ++m_streamRevisions[i];
            int ch = m_streams[i].channel;
            m_streams[i] = IqStream{};
            m_streams[i].channel = ch;
            if (m_worker) {
                QMetaObject::invokeMethod(m_worker, [worker = m_worker, ch] { worker->destroyPipe(ch); });
            }
            emit streamChanged(ch);
            qCDebug(lcProtocol) << "DaxIqModel: removed IQ stream ch" << ch;
            return;
        }
    }
}

void DaxIqModel::handleDisconnect()
{
    ++m_controlSession;
    m_ignoredStreams.clear();
    for (int i = 0; i < NUM_CHANNELS; ++i) {
        m_createGuards[i].revoke();
        m_createPending[i] = false;
        m_wanted[i] = false;
        m_intentKnown[i] = false;
        m_createdIds[i] = 0;
        m_retryAfterCancel[i] = false;
        ++m_streamRevisions[i];
    }
    // The radio won't send a per-stream "removed" status on a hard disconnect,
    // so tear every IQ stream down here (mirroring handleStreamRemoved): reset
    // the struct but keep the 1-based channel index, and destroy the pipe on the
    // worker thread. m_desiredRate is intentionally preserved — it's the user's
    // rate selection, re-applied by the applet's restore-on-reconnect. Leaving
    // exists stale here is what made restoreEnabledChannels() skip persisted
    // channels after a reconnect (shown "On" with no stream). (#3522)
    for (int i = 0; i < NUM_CHANNELS; ++i) {
        if (!m_streams[i].exists && m_streams[i].streamId == 0)
            continue;  // already clear
        int ch = m_streams[i].channel;
        m_streams[i] = IqStream{};
        m_streams[i].channel = ch;
        if (m_worker) {
            QMetaObject::invokeMethod(m_worker, [worker = m_worker, ch] { worker->destroyPipe(ch); });
        }
        emit streamChanged(ch);
        qCDebug(lcProtocol) << "DaxIqModel: reset IQ stream ch" << ch << "on disconnect";
    }
}

DaxIqWorker::DaxIqWorker(QObject* parent)
    : QObject(parent)
{
}

DaxIqWorker::~DaxIqWorker()
{
#ifndef Q_OS_WIN
    for (int i = 0; i < DaxIqModel::NUM_CHANNELS; ++i) {
        destroyPipe(i + 1);
    }
#endif
}

void DaxIqWorker::createPipe(int channel, int sampleRate, quint32 streamId)
{
#ifndef Q_OS_WIN
    int idx = channel - 1;
    if (idx < 0 || idx >= DaxIqModel::NUM_CHANNELS) return;
    if (m_pipeFds[idx] >= 0) destroyPipe(channel);

    const QString pipePath = iqPipePath(channel);
    if (pipePath.isEmpty()) {
        qCWarning(lcAudio) << "DaxIqWorker: cannot resolve IQ FIFO dir for ch" << channel;
        return;
    }

    // Create the owner-only FIFO ourselves first, THEN load the pipe-source.
    // (1) mkfifo-first removes the create-race: the old code fire-and-forgot
    //     `pactl` and raced a 200ms sleep to open a FIFO module-pipe-source had
    //     not created yet -> ENOENT "cannot open IQ pipe", no node ever appeared.
    // (2) 0600 under $XDG_RUNTIME_DIR/aethersdr (not /tmp/aethersdr-iq-N.pipe,
    //     which was prw-rw-rw-) closes the world-writable-FIFO IQ-injection
    //     vector, mirroring the DAX-audio hardening (GHSA-x8xf-4g5v-ppf9).
    if (!makeOwnedFifo(pipePath)) {
        qCWarning(lcAudio) << "DaxIqWorker: mkfifo failed for" << pipePath;
        return;
    }

    // Load module-pipe-source SYNCHRONOUSLY so we know it succeeded and capture
    // the module index for a clean unload. source_properties is single-quoted so
    // the spaced device.description survives pipewire-pulse's module-arg parser
    // (mirrors the DAX RX/TX naming fix); node.description drives the label shown
    // in qpwgraph / JACK / WSJT-X.
    const quint32 modIdx = runPactl({
        "load-module", "module-pipe-source",
        QStringLiteral("source_name=aethersdr-iq-%1").arg(channel),
        QStringLiteral("file=%1").arg(pipePath),
        QStringLiteral("format=float32le"),
        QStringLiteral("rate=%1").arg(sampleRate),
        QStringLiteral("channels=2"),
        QStringLiteral("source_properties='device.description=\"AetherSDR DAX IQ %1\"'").arg(channel),
    });
    if (modIdx == 0) {
        ::unlink(pipePath.toLocal8Bit().constData());
        qCWarning(lcAudio) << "DaxIqWorker: pactl load-module failed for IQ ch" << channel;
        return;
    }
    m_pipeModuleIdx[idx] = modIdx;

    // Open the write end. O_RDWR (not O_WRONLY) never ENXIOs even if the module's
    // read side has not attached yet; we only ever write this fd.
    int fd = ::open(pipePath.toLocal8Bit().constData(), O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        qCWarning(lcAudio) << "DaxIqWorker: cannot open IQ pipe" << pipePath
                           << strerror(errno);
        runPactl({"unload-module", QString::number(modIdx)});
        ::unlink(pipePath.toLocal8Bit().constData());
        m_pipeModuleIdx[idx] = 0;
        return;
    }
    m_pipeFds[idx] = fd;
    m_pipeStream[idx] = streamId;
    m_pipeRate[idx] = sampleRate;
    qCDebug(lcAudio) << "DaxIqWorker: opened IQ pipe ch" << channel << "rate" << sampleRate
                     << "module" << modIdx << "path" << pipePath;
#else
    Q_UNUSED(channel); Q_UNUSED(sampleRate); Q_UNUSED(streamId);
#endif
}

void DaxIqWorker::destroyPipe(int channel)
{
#ifndef Q_OS_WIN
    int idx = channel - 1;
    if (idx < 0 || idx >= DaxIqModel::NUM_CHANNELS) return;
    if (m_pipeFds[idx] < 0 && m_pipeModuleIdx[idx] == 0) { return; }
    m_pipeRate[idx] = 0;
    if (m_pipeFds[idx] >= 0) {
        ::close(m_pipeFds[idx]);
        m_pipeFds[idx] = -1;
    }
    // Unload the pipe-source module by its stored index (clean, no grep race),
    // then remove the FIFO we created.
    if (m_pipeModuleIdx[idx] != 0) {
        runPactl({"unload-module", QString::number(m_pipeModuleIdx[idx])});
        m_pipeModuleIdx[idx] = 0;
    }
    const QString pipePath = iqPipePath(channel);
    if (!pipePath.isEmpty())
        ::unlink(pipePath.toLocal8Bit().constData());
#else
    Q_UNUSED(channel);
#endif
}

void DaxIqWorker::writeFrame(const DaxIqFrame& frame)
{
#ifndef Q_OS_WIN
    const int idx = frame.channel - 1;
    if (idx < 0 || idx >= DaxIqModel::NUM_CHANNELS || m_pipeFds[idx] < 0
        || frame.streamId != m_pipeStream[idx] || frame.sampleRate != m_pipeRate[idx] || !frame.current()) { return; }
    const qsizetype bytes = frame.samples.size() * sizeof(float);
    [[maybe_unused]] const ssize_t written = ::write(m_pipeFds[idx], frame.samples.constData(), bytes);
#else
    Q_UNUSED(frame);
#endif
}

} // namespace AetherSDR
