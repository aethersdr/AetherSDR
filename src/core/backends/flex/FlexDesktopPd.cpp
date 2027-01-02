#include "core/backends/flex/FlexDesktopPd.h"

#include "core/LogManager.h"
#include "core/backends/flex/CommandParser.h"
#include "core/backends/flex/FlexPdWorker.h"

#include <QPointer>
#include <QRandomGenerator>

#include <array>
#include <atomic>
#include <cmath>
#include <cstring>

namespace AetherSDR {

// What the connection's thread and the audio thread touch.
struct FlexDesktopPd::Tap final : FlexPdAudioTap {
    std::atomic<std::shared_ptr<FlexPdWorker>> worker;
    std::atomic<quint32> client{0};
    std::atomic<bool> onAir{false};      // from the radio's first step to READY

    void onLine(const ParsedMessage& line)
    {
        if (line.type != MessageType::Status || line.object != QLatin1String("interlock")) { return; }
        // A line may carry only what changed.
        const auto take = [&line](const char* key, QString& into) {
            const auto it = line.kvs.constFind(QLatin1String(key));
            if (it != line.kvs.cend()) { into = it->toUpper(); }
        };
        take("state", m_state);
        take("source", m_source);
        if (const auto it = line.kvs.constFind(QStringLiteral("tx_client_handle")); it != line.kvs.cend()) {
            m_owner = it->toUInt(nullptr, 16);
        }
        const auto now = worker.load();
        if (!now) {
            m_keyed = false;
            onAir = false;
            return;
        }
        const quint32 mine = client.load();
        const bool on = m_state == QLatin1String("PTT_REQUESTED") || m_state == QLatin1String("TRANSMITTING");
        // The tune carrier comes from the radio's own generator.
        const bool ours = mine && m_owner == mine && m_source != QLatin1String("TUNE");
        if (on && ours && !m_keyed) {
            m_keyed = true;
            onAir = true;
            now->key(++m_session);
        } else if (m_keyed && !(on && ours)) {
            m_keyed = false;
            now->unkey(m_state == QLatin1String("UNKEY_REQUESTED"));
        }
        if (!m_keyed && m_state != QLatin1String("UNKEY_REQUESTED")) { onAir = false; }
    }

    bool takeInt16Stereo(const QByteArray& pcm) override
    {
        const auto now = worker.load();
        if (!now) { return false; }
        for (qsizetype at = 0; at + 4 <= pcm.size();) {
            std::array<float, 256> mono;
            size_t n = 0;
            for (; n < mono.size() && at + 4 <= pcm.size(); ++n, at += 4) {
                std::array<qint16, 2> pair;
                std::memcpy(pair.data(), pcm.constData() + at, 4);
                mono[n] = float(int(pair[0]) + pair[1]) / 65536.0f;
            }
            now->submitAudio(std::span(mono).first(n));
        }
        return true;
    }

    bool takeFloatStereo(const QByteArray& pcm) override
    {
        const auto now = worker.load();
        if (!now) { return false; }
        for (qsizetype at = 0; at + 8 <= pcm.size();) {
            std::array<float, 256> mono;
            size_t n = 0;
            for (; n < mono.size() && at + 8 <= pcm.size(); ++n, at += 8) {
                std::array<float, 2> pair;
                std::memcpy(pair.data(), pcm.constData() + at, 8);
                mono[n] = (pair[0] + pair[1]) / 2;
            }
            now->submitAudio(std::span(mono).first(n));
        }
        return true;
    }

private:
    QString m_state, m_source;
    quint32 m_owner{0};
    bool m_keyed{false};
    quint64 m_session{0};
};

FlexDesktopPd::FlexDesktopPd(QObject* parent)
    : QObject(parent), m_tap(std::make_shared<Tap>())
{
    m_timer.setInterval(100);
    connect(&m_timer, &QTimer::timeout, this, &FlexDesktopPd::tick);
    m_deadline.setSingleShot(true);
    m_deadline.setInterval(4000);
    connect(&m_deadline, &QTimer::timeout, this, [this] {
        finish(tr("The radio did not answer"), modeName());
    });
}

FlexDesktopPd::~FlexDesktopPd()
{
    m_tap->worker.store(nullptr);
    if (m_worker) { m_worker->close(); }
}

std::shared_ptr<FlexPdAudioTap> FlexDesktopPd::audioTap() const { return m_tap; }

std::function<void(const ParsedMessage&)> FlexDesktopPd::lineTap() const
{
    return [tap = m_tap](const ParsedMessage& line) { tap->onLine(line); };
}

QString FlexDesktopPd::modeName() const
{
    return m_path.lower ? QStringLiteral("LSB") : QStringLiteral("USB");
}

bool FlexDesktopPd::send(const QString& command, Reply reply)
{
    return m_radio.send && m_radio.send(command, std::move(reply));
}

bool FlexDesktopPd::request(const PredistortionRequest& request)
{
    using Action = PredistortionRequest::Action;
    if (!request.valid()) { return false; }
    if (request.action == Action::Engage) { return engage(request.path, request.correct); }
    if (m_phase == Phase::Off) { return request.action == Action::Release; }
    switch (request.action) {
    case Action::Engage: break;
    case Action::Move:
        if (request.path.sliceId != m_path.sliceId || request.path.lower != m_path.lower) { return false; }
        if (request.path != m_path) {
            m_path = request.path;
            applyPath();
        }
        break;
    case Action::Correct:
        m_correct = request.correct;
        if (m_worker && !m_pathChanged) { m_worker->setLearning(m_correct); }
        break;
    case Action::Relearn:
        if (m_worker) { m_worker->forget(); }
        break;
    case Action::Release:
        leave({});
        break;
    }
    return true;
}

bool FlexDesktopPd::engage(const PredistortionPath& path, bool correct)
{
    if (m_phase != Phase::Off || m_radio.address.isNull() || !m_radio.clientHandle || !m_radio.send) {
        return false;
    }
    m_path = path;
    m_correct = correct;
    m_there = m_pathChanged = false;
    m_leaveReason.clear();
    m_worker = std::make_shared<FlexPdWorker>();
    m_port = m_worker->open(m_radio.address);
    if (!m_port) {
        m_worker.reset();
        return false;
    }
    m_phase = Phase::Registering;
    m_name = QStringLiteral("AetherPD%1").arg(QRandomGenerator::global()->bounded(0x1000000), 6, 16, QLatin1Char('0'));
    applyPath();
    m_deadline.start();
    m_timer.start();
    publish();
    const quint64 mine = ++m_engagement;
    const QPointer<FlexDesktopPd> self(this);
    const bool sent = send(QStringLiteral("waveform create name=%1 mode=%2 underlying_mode=RAW version=1.0.0")
                               .arg(m_name, kMode),
                           [self, mine](int code, const QString& body) {
        if (self && self->m_engagement == mine) { self->registered(code, body); }
    });
    if (!sent && m_engagement == mine && m_phase == Phase::Registering) {
        finish(tr("The radio did not answer"), {});
        return false;
    }
    return true;
}

void FlexDesktopPd::registered(int code, const QString& body)
{
    if (m_phase != Phase::Registering) { return; }
    const auto ids = CommandParser::parseKVs(body);
    const quint32 rx = ids.value(QStringLiteral("rx_stream_in_id")).toUInt(nullptr, 16);
    const quint32 tx = ids.value(QStringLiteral("tx_stream_in_id")).toUInt(nullptr, 16);
    if (code != 0 || !rx || !tx) {
        qCWarning(lcProtocol) << "AetherPD: waveform create" << Qt::hex << code << body;
        finish(tr("The radio did not accept the waveform"), {});
        return;
    }
    m_worker->setStreams(rx, tx);
    // The port last: the radio sends as soon as it knows one.
    m_phase = Phase::Entering;
    const bool sent = send(QStringLiteral("waveform set %1 tx=1").arg(m_name))
        && send(QStringLiteral("waveform set %1 udpport=%2").arg(m_name).arg(m_port))
        && send(QStringLiteral("slice set %1 mode=%2").arg(m_path.sliceId).arg(kMode));
    if (!sent) { finish(tr("The radio did not answer"), modeName()); }
}

// The worker refuses a new path while it transmits. Until then, no correction.
void FlexDesktopPd::applyPath()
{
    m_worker->setReceiveFilter(m_path.rxLowHz, m_path.rxHighHz);
    DesktopPd::Live live;
    live.lower = m_path.lower;
    live.lowHz = m_path.txLowHz;
    live.highHz = std::min(m_path.txHighHz, 10000);
    live.txMinusCenterHz = m_path.txMinusCenterHz;
    live.learn = m_path.feedbackRateHz > 0;
    if (live.learn) { live.feedbackRateHz = m_path.feedbackRateHz; }
    m_pathChanged = m_tap->onAir.load() || !m_worker->configure(live);
    m_worker->setLearning(m_correct && !m_pathChanged);
}

void FlexDesktopPd::tick()
{
    if (m_phase == Phase::Off) { return; }
    if (!m_tap->onAir.load()) {
        if (m_phase == Phase::Leaving) {
            finish(m_leaveReason, modeName());
            return;
        }
        if (m_pathChanged) { applyPath(); }
    }
    publish();
}

// Never in the middle of a transmission: that one ends uncorrected first.
void FlexDesktopPd::leave(const QString& reason)
{
    if (m_phase == Phase::Off || m_phase == Phase::Leaving) { return; }
    m_leaveReason = reason;
    if (m_tap->onAir.load()) {
        m_deadline.stop();
        m_phase = Phase::Leaving;
        m_correct = false;
        m_worker->setLearning(false);
        publish(reason);
        return;
    }
    finish(reason, modeName());
}

// `mode`: what the slice goes to, or empty if it has already left ours.
void FlexDesktopPd::finish(const QString& reason, const QString& mode)
{
    if (m_phase == Phase::Off) { return; }
    const bool created = m_phase != Phase::Registering;
    m_phase = Phase::Off;
    ++m_engagement;
    m_deadline.stop();
    m_timer.stop();
    m_tap->worker.store(nullptr);
    m_tap->onAir = false;
    m_worker->unkey(false);
    if (created && !mode.isEmpty()) {
        (void)send(QStringLiteral("slice set %1 mode=%2").arg(m_path.sliceId).arg(mode));
        if (mode == modeName()) {
            // The radio keeps a filter for each mode, and this one was changed here.
            (void)send(QStringLiteral("filt %1 %2 %3").arg(m_path.sliceId).arg(m_path.rxLowHz).arg(m_path.rxHighHz));
        }
    }
    // Also when the create is unanswered: it may have worked. The worker goes
    // with the answer, so that the receive audio lasts until the mode is left.
    (void)send(QStringLiteral("waveform remove %1").arg(m_name),
               [worker = m_worker](int, const QString&) { worker->close(); });
    m_worker.reset();
    m_there = false;
    if (!reason.isEmpty()) { qCInfo(lcProtocol) << "AetherPD off:" << reason; }
    publish(reason);
}

void FlexDesktopPd::leaveRadio()
{
    finish(tr("The radio was disconnected"), m_phase == Phase::Registering ? QString() : modeName());
}

void FlexDesktopPd::sessionEnded()
{
    m_radio = {};
    if (m_phase == Phase::Off) { return; }
    finish(tr("The radio was disconnected"), {});
}

void FlexDesktopPd::submitFeedback(std::span<const float> iq, double fullScale, bool gap)
{
    if (m_phase == Phase::Engaged && !m_pathChanged) { m_worker->submitFeedback(iq, fullScale, gap); }
}

void FlexDesktopPd::echo()
{
    SliceObservation slice;
    slice.sliceId = m_path.sliceId;
    slice.values.mode = modeName();
    slice.values.filterLow = m_path.rxLowHz;
    slice.values.filterHigh = m_path.rxHighHz;
    emit observed(slice);
}

bool FlexDesktopPd::takeMode(int sliceId, const QString& mode)
{
    if (m_phase == Phase::Off || sliceId != m_path.sliceId) { return false; }
    const QString wanted = mode.trimmed().toUpper();
    const bool lower = wanted == QLatin1String("LSB");
    if (!lower && wanted != QLatin1String("USB")) {
        if (m_tap->onAir.load()) {
            echo();   // not on the air
            return true;
        }
        finish(tr("AetherPD works in USB and LSB"), wanted);
        return true;
    }
    if (lower != m_path.lower && !m_tap->onAir.load()) {
        m_path.lower = lower;
        if ((m_path.rxLowHz + m_path.rxHighHz < 0) != lower) {
            m_path.rxLowHz = -std::exchange(m_path.rxHighHz, -m_path.rxLowHz);
        }
        applyPath();
    }
    echo();
    return true;
}

bool FlexDesktopPd::takeFilter(int sliceId, int lowHz, int highHz)
{
    if (m_phase == Phase::Off || sliceId != m_path.sliceId) { return false; }
    if (highHz > lowHz) {
        m_path.rxLowHz = lowHz;
        m_path.rxHighHz = highHz;
        m_worker->setReceiveFilter(lowHz, highHz);
    }
    echo();
    return true;
}

void FlexDesktopPd::mask(SliceObservation& slice)
{
    SliceDelta& values = slice.values;
    if (values.modeList) { values.modeList->removeAll(kMode); }
    if (slice.reportedModeList) {
        QStringList modes = slice.reportedModeList->split(QLatin1Char(','));
        if (modes.removeAll(kMode)) { slice.reportedModeList = modes.join(QLatin1Char(',')); }
    }
    const bool inOurs = values.mode == kMode;
    if (m_phase == Phase::Off || slice.sliceId != m_path.sliceId) {
        if (inOurs) {
            // On its way out, another client's, or left over: never adopted.
            const bool last = slice.sliceId == m_path.sliceId;
            values.mode = last ? modeName() : QStringLiteral("USB");
            if (!last && slice.ownerHandle && slice.ownerHandle == m_radio.clientHandle) {
                (void)send(QStringLiteral("slice set %1 mode=USB").arg(slice.sliceId));
            }
        }
        return;
    }
    if (inOurs && !m_there) {
        m_there = true;
        if (m_phase == Phase::Entering) {
            m_phase = Phase::Engaged;
            m_deadline.stop();
            m_tap->client = m_radio.clientHandle;
            m_tap->worker.store(m_worker);
            publish();
        }
    }
    if (values.inUse == false) {
        finish(tr("The slice was closed"), {});
        return;
    }
    if (m_there && values.mode && !inOurs) {
        finish(tr("The mode was changed elsewhere"), {});
        return;
    }
    if (inOurs) { values.mode = modeName(); }
    if (m_there) {
        if (values.filterLow) { values.filterLow = m_path.rxLowHz; }
        if (values.filterHigh) { values.filterHigh = m_path.rxHighHz; }
    }
}

void FlexDesktopPd::publish(const QString& reason)
{
    PredistortionStatus out;
    using State = PredistortionStatus::State;
    out.reason = reason.isEmpty() && m_phase == Phase::Leaving ? m_leaveReason : reason;
    if (m_phase != Phase::Off) {
        out.sliceId = m_path.sliceId;
        const auto s = m_worker->status();
        if (m_phase == Phase::Registering || m_phase == Phase::Entering) {
            out.state = State::Starting;
        } else if (!s.keyed) {
            out.state = State::Waiting;
        } else {
            switch (s.pd.state) {
            case DesktopPd::State::Idle:
            case DesktopPd::State::Bypass: out.state = State::Uncorrected; break;
            case DesktopPd::State::Acquiring: out.state = State::Searching; break;
            case DesktopPd::State::Equalizing:
            case DesktopPd::State::Learning: out.state = State::Learning; break;
            case DesktopPd::State::Correcting: out.state = State::Correcting; break;
            case DesktopPd::State::Degraded:
                out.state = m_correct && !m_pathChanged ? State::Lost : State::Uncorrected;
                break;
            case DesktopPd::State::Fault: out.state = State::Fault; break;
            }
        }
        constexpr int kBins = 16;
        out.held = s.pd.held;
        out.loudEnough = s.pd.state != DesktopPd::State::Learning || s.pd.fits > 0 || s.pd.fullBins >= kBins;
        out.delayMs = s.pd.delay / FlexPdWorker::kRateHz * 1000;
        out.coherence = s.pd.coherence;
        out.peakFeedback = s.pd.peakFeedback;
        out.peakDrive = s.peakDrive;
        out.fits = s.pd.fits;
        out.relearned = s.pd.relearned;
        out.feedbackGaps = s.feedbackGaps;
        out.missingAudio = s.emptyBlocks;
        out.worstAnswerMs = s.worstAnswerMs;
    }
    emit statusChanged(out);
}

} // namespace AetherSDR
