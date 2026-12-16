#include "Mfj998Connection.h"

#include <QIODevice>
#include <QLoggingCategory>

#ifdef HAVE_SERIALPORT
#include <QSerialPort>
#endif
#include <QTimer>

#include <algorithm>
#include <cmath>

Q_LOGGING_CATEGORY(lcMfj998, "aether.mfj998", QtInfoMsg)

namespace AetherSDR {

namespace {
// An auto-status value as the bytes on the wire: 0x3005 -> "30 05".
QString cfgHex(int v)
{
    return QStringLiteral("%1 %2").arg(v >> 8 & 0xFF, 2, 16, QLatin1Char('0')).arg(v & 0xFF, 2, 16, QLatin1Char('0')).toUpper();
}
}  // namespace

Mfj998Connection::Mfj998Connection(QObject* parent)
    : QObject(parent)
{
    m_clock.start();
    m_reopenTimer = new QTimer(this);
    m_reopenTimer->setSingleShot(true);
    m_reopenTimer->setInterval(5000);
    connect(m_reopenTimer, &QTimer::timeout, this, &Mfj998Connection::tryOpen);
    m_pollTimer = new QTimer(this);
    m_pollTimer->setSingleShot(true);
    connect(m_pollTimer, &QTimer::timeout, this, &Mfj998Connection::startPoll);
    m_periodicTimer = new QTimer(this);
    m_periodicTimer->setInterval(60000);
    connect(m_periodicTimer, &QTimer::timeout, this, &Mfj998Connection::startPoll);
    m_stepTimer = new QTimer(this);
    m_stepTimer->setSingleShot(true);
    connect(m_stepTimer, &QTimer::timeout, this, &Mfj998Connection::pollTimeout);
    m_overEndTimer = new QTimer(this);
    m_overEndTimer->setSingleShot(true);
    m_overEndTimer->setInterval(kOverHoldMs);
    connect(m_overEndTimer, &QTimer::timeout, this, [this]() {
        if (m_tracker.status().awake) {
            return;
        }
        endOver();
        publish();
    });
    m_tickTimer = new QTimer(this);
    m_tickTimer->setInterval(1000);
    connect(m_tickTimer, &QTimer::timeout, this, [this]() {
        if (m_tracker.status().tuning) {
            publish();
        } else {
            m_tickTimer->stop();
        }
    });
}

Mfj998Connection::~Mfj998Connection()
{
    // No signals from a half-destroyed object: the receivers may be gone.
    blockSignals(true);
    close();
}

void Mfj998Connection::open(const QString& portName)
{
    close();
    m_telemetryTries = 0;
    m_telemetryBlockLogged = false;
    m_portName = portName.trimmed();
    if (!m_portName.isEmpty()) {
        tryOpen();
    }
}

void Mfj998Connection::close()
{
    m_reopenTimer->stop();
    m_pollTimer->stop();
    m_periodicTimer->stop();
    m_stepTimer->stop();
    m_overEndTimer->stop();
    m_overOpen = false;
    m_lastOverStats = OverStats();
    m_pollState = PollState::Idle;
    m_pollQueue.clear();
    if (m_port) {
        const bool wasOpen = m_port->isOpen();
        m_port->close();
        m_port->deleteLater();
        m_port = nullptr;
        if (wasOpen) {
            emit disconnected();
        }
    }
    m_decoder.reset();
    m_tracker.reset();
}

QString Mfj998Connection::description() const
{
    if (isOpen()) {
        return QStringLiteral("%1 (4800 8N1)").arg(m_portName);
    }
    if (m_portName.isEmpty()) {
        return QStringLiteral("no serial port set");
    }
    return m_lastError.isEmpty() ? m_portName : QStringLiteral("%1: %2").arg(m_portName, m_lastError);
}

bool Mfj998Connection::isOpen() const
{
    return m_port && m_port->isOpen();
}

void Mfj998Connection::tryOpen()
{
    if (m_port) {
        m_port->deleteLater();
        m_port = nullptr;
    }
#ifdef HAVE_SERIALPORT
    auto* serial = new QSerialPort(this);
    m_port = serial;
    serial->setPortName(m_portName);
    serial->setBaudRate(4800);
    serial->setDataBits(QSerialPort::Data8);
    serial->setParity(QSerialPort::NoParity);
    serial->setStopBits(QSerialPort::OneStop);
    serial->setFlowControl(QSerialPort::NoFlowControl);
    if (!m_port->open(QIODevice::ReadWrite)) {
        const QString why = m_port->errorString();
        if (why != m_lastError) {
            qCWarning(lcMfj998).noquote() << "MFJ-998: cannot open" << m_portName << "-" << why;
        }
        m_lastError = why;
        emit connectionFailed(why);
        m_port->deleteLater();
        m_port = nullptr;
        publish();
        m_reopenTimer->start();
        return;
    }
    // Leave DTR/RTS as they are: the tuner does not use them.
    m_lastError.clear();
    qCInfo(lcMfj998).noquote() << "MFJ-998: listening on" << m_portName << "(4800 8N1)";
    emit connected();
    connect(serial, &QSerialPort::readyRead, this, &Mfj998Connection::onReadyRead);
    connect(serial, &QSerialPort::errorOccurred, this, [this](QSerialPort::SerialPortError e) {
        if (e == QSerialPort::NoError || !m_port) {
            return;
        }
        // A USB adapter unplugged (or upset by RF) reports a resource error.
        if (e == QSerialPort::ResourceError || e == QSerialPort::PermissionError
            || e == QSerialPort::DeviceNotFoundError) {
            m_lastError = m_port->errorString();
            qCWarning(lcMfj998).noquote() << "MFJ-998: port lost -" << m_lastError << "- reopening in 5 s";
            m_port->close();
            m_pollTimer->stop();
            m_periodicTimer->stop();
            m_stepTimer->stop();
            m_pollState = PollState::Idle;
            m_pollQueue.clear();
            m_decoder.reset();
            m_tracker.reset();
            m_overEndTimer->stop();
            m_overOpen = false;
            publish();
            emit disconnected();
            m_reopenTimer->start();
        }
    });
#else
    // Built without Qt SerialPort: there is no port to open.
    const QString why = QStringLiteral("serial port support is not built in");
    if (why != m_lastError) {
        qCWarning(lcMfj998).noquote() << "MFJ-998: cannot open" << m_portName << "-" << why;
    }
    m_lastError = why;
    emit connectionFailed(why);
    publish();
    return;
#endif
    publish();
    if (m_readsEnabled) {
        schedulePoll(2000);
        m_periodicTimer->start();
    }
}

void Mfj998Connection::onReadyRead()
{
    if (!m_port) {
        return;
    }
    const QByteArray data = m_port->readAll();
    const qint64 now = m_clock.elapsed();
    m_lastRxMs = now;
    bool changed = false;
    for (const Mfj998::Event& e : m_decoder.feed(data)) {
        const Mfj998::Status before = m_tracker.status();
        m_tracker.apply(e, now);
        changed = true;
        if (m_diag && e.kind == Mfj998::EventKind::Record) {
            // One line per raw record against the RF-KIT over the same window
            // (its readings since the previous record): mean power, mean of
            // sqrt (an average of voltage, squared), max and the last one.
            const AmpWindow& a = m_ampWin;
            qCInfo(lcMfj998).noquote() << QStringLiteral(
                "MFJ-998 diag: rec cfg=%1 t=%2 dt=%3 raw=%4 fwd=%5 ref=%6 flags=%7 awake=%8 | amp n=%9 mean=%10 vmean2=%11 max=%12 last=%13 lastAge=%14")
                                              .arg(cfgHex(m_telemetryTarget).remove(' '))
                                              .arg(now)
                                              .arg(m_diagPrevRecMs < 0 ? -1 : now - m_diagPrevRecMs)
                                              .arg(QString(e.bytes.toHex(' ').toUpper()))
                                              .arg(Mfj998::watts(e.fwd), 0, 'f', 1)
                                              .arg(Mfj998::watts(e.ref), 0, 'f', 1)
                                              .arg(QString::number(e.flags, 16).rightJustified(2, QLatin1Char('0')).toUpper())
                                              .arg(m_tracker.status().awake ? 1 : 0)
                                              .arg(a.n)
                                              .arg(a.n ? a.sum / a.n : 0, 0, 'f', 1)
                                              .arg(a.n ? (a.sumSqrt / a.n) * (a.sumSqrt / a.n) : 0, 0, 'f', 1)
                                              .arg(a.max, 0, 'f', 0)
                                              .arg(a.last, 0, 'f', 0)
                                              .arg(a.lastAtMs < 0 ? -1 : now - a.lastAtMs);
            m_diagPrevRecMs = now;
            const double keepLast = m_ampWin.last;
            const qint64 keepAt = m_ampWin.lastAtMs;
            m_ampWin = AmpWindow();
            m_ampWin.last = keepLast;
            m_ampWin.lastAtMs = keepAt;
        }
        // The key-down record (first after FA) carries the previous over's
        // measurement: it is not part of this over's peak or average.
        if (e.kind == Mfj998::EventKind::Record && m_tracker.status().awake
            && !m_tracker.status().keydownRecord) {
            m_tunerPowerW = std::max(0.0, Mfj998::watts(e.fwd));
            m_tunerPowerAtMs = now;
            if (m_tunerPowerW > 0.2) {
                ++m_over.n;
                m_over.sum += m_tunerPowerW;
                m_over.max = std::max(m_over.max, m_tunerPowerW);
                m_over.refMax = std::max(m_over.refMax, std::max(0.0, Mfj998::watts(e.ref)));
            }
        }
        {
            const Mfj998::Reading& lv = m_tracker.status().live;
            if (lv.valid && !lv.noValue) {
                m_heldLive = lv;
            }
        }
        if (!before.tuning && m_tracker.status().tuning) {
            m_bypassL = -1;
            m_bypassC = -1;
        }
        if (!before.awake && m_tracker.status().awake) {
            m_overEndTimer->stop();
            if (!m_overOpen) {  // a new over, not the next word of this one
                m_over = OverStats();
                m_over.startMs = now;
                m_heldLive = Mfj998::Reading();
                m_overOpen = true;
            }
        }
        if (before.awake && !m_tracker.status().awake && m_overOpen) {
            m_overLastMs = now;
            m_overEndTimer->start();  // endOver() unless RF is back within kOverHoldMs
        }
        const bool polling = m_pollState != PollState::Idle;
        if (polling) {
            using K = Mfj998::EventKind;
            if (e.kind == K::Record) {
                // 2026-12-15 12:38:37: a record came 9 ms after a frame with no
                // RF on the line. Only one that shows power is RF.
                const bool power = !(Mfj998::watts(e.fwd) <= 0.2 && e.ref == 0);
                // With auto-status on, our own wake brings a no-power record
                // every 200 ms: only a record with power is worth the log.
                if (power) {
                    qCInfo(lcMfj998).noquote() << "MFJ-998: record during a command"
                                               << e.bytes.toHex(' ').toUpper() << (power ? "- RF" : "- no power, ignored");
                }
                if (power && !m_pollQueue.isEmpty() && m_pollQueue.first().hot) {
                    if (m_pollQueue.first().fn != 0x30 && Mfj998::watts(e.fwd) > kHotMaxWatts) {
                        endPoll("over 20 W on the line");
                    }
                } else if (power) {
                    endPoll("RF on the line");
                }
            } else if (e.kind == K::Wake && m_pollState == PollState::WaitWake) {
                // The frame 5 ms after FA, as the probe did (W9MDB: "sleep 3ms").
                m_pollState = PollState::WaitReply;
                m_stepTimer->stop();
                QTimer::singleShot(5, this, [this]() {
                    if (m_pollState != PollState::WaitReply || !m_port || m_pollQueue.isEmpty()) {
                        return;
                    }
                    Op& op = m_pollQueue.first();
                    op.sent = true;
                    if (op.write) {
                        qCInfo(lcMfj998).noquote() << "MFJ-998:" << op.label << "-" << op.frame.toHex(' ').toUpper();
                    }
                    m_port->write(op.frame);
                    m_stepTimer->start(op.write ? 600 : 400);
                });
            } else if (e.kind == K::Frame && m_pollState == PollState::WaitReply && !m_pollQueue.isEmpty()
                && e.bytes.size() == 8
                && ((quint8(e.bytes[2]) == m_pollQueue.first().fn && quint8(e.bytes[3]) == m_pollQueue.first().sub)
                    || (quint8(e.bytes[2]) == 0x00 && quint8(e.bytes[3]) == 0x01)
                    || m_pollQueue.first().write)) {
                m_stepTimer->stop();
                const Op op = m_pollQueue.takeFirst();
                const bool refused = quint8(e.bytes[2]) == 0x00 && quint8(e.bytes[3]) == 0x01;
                if (op.write) {
                    qCInfo(lcMfj998).noquote() << "MFJ-998:" << op.label << "reply"
                                               << e.bytes.toHex(' ').toUpper() << Mfj998::frameName(e.bytes);
                    if (refused) {
                        // Error = not executed: drop its read-back.
                        if (!m_pollQueue.isEmpty() && m_pollQueue.first().readback) {
                            m_pollQueue.removeFirst();
                        }
                        commandResult(op.label, QStringLiteral("refused: ") + Mfj998::frameName(e.bytes), false);
                    } else if (m_pollQueue.isEmpty() || !m_pollQueue.first().readback) {
                        commandResult(op.label, QStringLiteral("done (reply %1)").arg(QString::fromLatin1(e.bytes.toHex(' ').toUpper())), true);
                    }
                } else if (refused) {
                    qCInfo(lcMfj998).noquote() << "MFJ-998: read refused -" << Mfj998::frameName(e.bytes);
                    if (op.readback) {
                        commandResult(op.label, QStringLiteral("read-back refused: ") + Mfj998::frameName(e.bytes), false);
                    }
                } else if (op.readback) {
                    const int v = Mfj998::replyValue(e.bytes, op.query);
                    auto show = [&op](int x) {
                        return op.query == Mfj998::Query::Inductance ? QStringLiteral("%1 uH").arg(x / 100.0, 0, 'f', 2)
                            : op.query == Mfj998::Query::Capacitance ? QStringLiteral("%1 pF").arg(x)
                            : op.query == Mfj998::Query::AmpRelay    ? QString(x ? "on" : "off")
                            : op.query == Mfj998::Query::Antenna     ? QStringLiteral("ANT %1").arg(x)
                            : op.query == Mfj998::Query::AutoStatus  ? QString::number(x, 16).rightJustified(4, QLatin1Char('0')).toUpper()
                                                                     : QString::number(x, 16).toUpper();
                    };
                    const QString now = v < 0 ? QStringLiteral("?") : show(v);
                    const QString was = op.before < 0 ? QString() : show(op.before) + QStringLiteral(" -> ");
                    if (op.expect >= 0) {
                        commandResult(op.label, (v == op.expect ? QStringLiteral("ok: ") : QStringLiteral("asked %1, reads ").arg(show(op.expect))) + was + now, v == op.expect);
                    } else {
                        commandResult(op.label, (v == op.before ? QStringLiteral("no change: ") : QStringLiteral("ok: ")) + was + now,
                            v >= 0 && v != op.before);
                    }
                }
                // Power telemetry: the read cycle checks the auto-status
                // setting and sets the chosen target when it is anything else
                // (the tuner was found at 00 00; a power cycle may reset it).
                // Only with control writes allowed: with them off nothing is
                // ever written, and the tuner's own setting is used as found.
                if (!op.write && !op.readback && !refused && op.query == Mfj998::Query::AutoStatus) {
                    const int want = m_telemetryTarget;
                    const int v = Mfj998::replyValue(e.bytes, op.query);
                    if (!m_controlAllowed && v >= 0 && v != want && !m_telemetryBlockLogged) {
                        m_telemetryBlockLogged = true;
                        qCInfo(lcMfj998).noquote() << "MFJ-998: auto-status reads" << cfgHex(v)
                                                   << QStringLiteral("(setting %1); not written, control writes are off").arg(cfgHex(want));
                    }
                    bool queued = false;  // a write already waiting (two reads in one round)
                    for (const Op& q : m_pollQueue) {
                        if (q.write && q.fn == 0x21 && q.sub == 0x16) {
                            queued = true;
                        }
                    }
                    if (m_controlAllowed && v >= 0 && v != want && m_telemetryTries < 3 && !queued) {
                        ++m_telemetryTries;
                        Op w;
                        w.frame = Mfj998::autoStatusCommand(quint8(want >> 8), quint8(want));
                        w.fn = 0x21;
                        w.sub = 0x16;
                        w.write = true;
                        w.label = QStringLiteral("power telemetry (auto-status %1, was %2)").arg(cfgHex(want), cfgHex(v));
                        Op r = readOp(Mfj998::Query::AutoStatus);
                        r.readback = true;
                        r.label = w.label;
                        r.expect = want;
                        r.before = v;
                        m_pollQueue.append(w);
                        m_pollQueue.append(r);
                    }
                }
                if (refused && !op.write && !op.readback) {
                    endPoll("refused");
                } else {
                    m_pollState = PollState::WaitSleep;
                    m_stepTimer->start(400);
                }
            } else if (e.kind == K::Sleep && m_pollState == PollState::WaitSleep) {
                m_pollState = PollState::Gap;  // let it settle before the next wake
                m_stepTimer->start(300);
            } else if (e.kind == K::Frame || e.kind == K::BadFrame || e.kind == K::Stray) {
                endPoll("unexpected bytes");
            }
        } else if (e.kind == Mfj998::EventKind::Sleep && before.awake && m_readsEnabled) {
            schedulePoll(3000);  // an over or a tune ended: L/C may have moved
        }
        if (e.kind == Mfj998::EventKind::Frame) {
            const Mfj998::Status& st = m_tracker.status();
            const bool lcFrame = polling && quint8(e.bytes[2]) != 0x00;
            const bool lcChanged = st.capPf != before.capPf || st.indUh != before.indUh
                || st.antennaSel != before.antennaSel;
            const QString name = Mfj998::frameName(e.bytes);
            if (!lcFrame || lcChanged) {
                qCInfo(lcMfj998).noquote() << "MFJ-998:" << e.bytes.toHex(' ').toUpper()
                                           << (name.isEmpty() ? QStringLiteral("(unknown frame)") : name);
            }
        } else if (e.kind == Mfj998::EventKind::BadFrame || e.kind == Mfj998::EventKind::Stray) {
            qCDebug(lcMfj998).noquote() << "MFJ-998: unexpected bytes" << e.bytes.toHex(' ').toUpper();
        }
    }
    if (m_tracker.status().tuning && !m_tickTimer->isActive()) {
        m_tickTimer->start();
    }
    if (changed && m_pollState == PollState::Idle) {
        publish();
    }
}

void Mfj998Connection::setReadsEnabled(bool on)
{
    m_readsEnabled = on;
    if (!on) {
        m_pollTimer->stop();
        m_periodicTimer->stop();
    } else if (isOpen()) {
        schedulePoll(2000);
        m_periodicTimer->start();
    }
}

void Mfj998Connection::schedulePoll(int ms)
{
    if (!m_readsEnabled || m_pollState != PollState::Idle) {
        return;
    }
    if (!m_pollTimer->isActive() || m_pollTimer->remainingTime() > ms) {
        m_pollTimer->start(ms);
    }
}

void Mfj998Connection::startPoll()
{
    if (!m_readsEnabled || !isOpen() || m_pollState != PollState::Idle) {
        return;
    }
    const Mfj998::Status& st = m_tracker.status();
    const qint64 quiet = m_clock.elapsed() - m_lastRxMs;
    if (st.awake || st.tuning || m_transmitting || quiet < 1500) {
        schedulePoll(3000);  // try again when it is quiet
        return;
    }
    m_pollQueue = { readOp(Mfj998::Query::Capacitance), readOp(Mfj998::Query::Inductance),
        readOp(Mfj998::Query::Antenna), readOp(Mfj998::Query::AmpRelay),
        readOp(Mfj998::Query::AutoStatus) };
    m_tracker.setPolling(true);
    pollStep();
}

Mfj998Connection::Op Mfj998Connection::readOp(Mfj998::Query q)
{
    Op op;
    op.frame = Mfj998::queryCommand(q);
    op.fn = quint8(op.frame[2]);
    op.sub = quint8(op.frame[3]);
    op.query = q;
    return op;
}

bool Mfj998Connection::powerNow(double* w) const
{
    const qint64 now = m_clock.elapsed();
    // The higher of the fresh readings: the tuner's looks like a short average
    // (SSB read under 10 % of the amp's peaks, 2026-12-15), the amp's is close
    // to the peak, and the relays see the peaks.
    bool any = false;
    *w = 0;
    if (m_tunerPowerAtMs >= 0 && now - m_tunerPowerAtMs <= kHotPowerFreshMs) {
        *w = std::max(*w, m_tunerPowerW);
        any = true;
    }
    if (m_linePowerAtMs >= 0 && now - m_linePowerAtMs <= kHotPowerFreshMs) {
        *w = std::max(*w, m_linePowerW);
        any = true;
    }
    return any;
}

void Mfj998Connection::endOver()
{
    // One line per over: the tuner's readings (key-down record left out)
    // against the amp's.
    if (m_overOpen && m_over.n > 0) {
        qCInfo(lcMfj998).noquote() << QStringLiteral("MFJ-998: over %1 s - tuner %2 readings, avg %3 W, max %4 W, max ref %5 W | amp max %6")
                                          .arg((m_overLastMs - m_over.startMs) / 1000.0, 0, 'f', 1)
                                          .arg(m_over.n)
                                          .arg(m_over.sum / m_over.n, 0, 'f', 1)
                                          .arg(m_over.max, 0, 'f', 1)
                                          .arg(m_over.refMax, 0, 'f', 1)
                                          .arg(m_over.ampMax >= 0 ? QStringLiteral("%1 W").arg(m_over.ampMax, 0, 'f', 0) : QStringLiteral("-"));
    }
    if (m_overOpen && m_over.n > 0) {
        m_lastOverStats = m_over;
    }
    m_over = OverStats();
    m_overOpen = false;
}

void Mfj998Connection::setLinePower(double watts, double refWatts)
{
    m_linePowerW = watts;
    m_linePowerAtMs = m_clock.elapsed();
    if (m_diag) {
        m_ampWin.n++;
        m_ampWin.sum += std::max(0.0, watts);
        m_ampWin.sumSqrt += std::sqrt(std::max(0.0, watts));
        m_ampWin.max = std::max(m_ampWin.max, watts);
        m_ampWin.last = watts;
        m_ampWin.lastAtMs = m_linePowerAtMs;
        if (watts >= 1 || m_tracker.status().awake || m_overOpen) {
            qCInfo(lcMfj998).noquote() << QStringLiteral("MFJ-998 diag: amp t=%1 fwd=%2 ref=%3")
                                              .arg(m_linePowerAtMs)
                                              .arg(watts, 0, 'f', 0)
                                              .arg(refWatts, 0, 'f', 0);
        }
    }
    if (m_tracker.status().awake || m_overOpen) {
        m_over.ampMax = std::max(m_over.ampMax, watts);
    }
    if (m_pollState != PollState::Idle && !m_pollQueue.isEmpty() && m_pollQueue.first().hot
        && m_pollQueue.first().fn != 0x30 && watts > kHotMaxWatts) {
        endPoll("over 20 W on the line");
    }
}

bool Mfj998Connection::requestControl(Mfj998::Control c, int value, QString* reason)
{
    auto refuse = [reason](const char* r) { if (reason){ *reason = QString::fromLatin1(r);
} return false; };
    if (!m_controlAllowed) {
        return refuse("nocontrol");
    }
    if (!isOpen()) {
        return refuse("offline");
    }
    const Mfj998::Status& st = m_tracker.status();
    if (st.tuning) {
        return refuse("tuning");
    }
    // On the air only the matching network may be trimmed, and only at low
    // power: the relays switch under RF (manual, Manual Tuning: "less than 20
    // watts"). Store moves no relay and is the manual's own on-air step (it
    // refuses a setting over SWR 3.0, so it needs RF; W9MDB stores right after
    // a tune): any power. Antenna, amp relay and mode stay receive-only.
    const bool lc = c == Mfj998::Control::SetL || c == Mfj998::Control::SetC
        || c == Mfj998::Control::CUp || c == Mfj998::Control::CDown;
    const bool store = c == Mfj998::Control::StoreMemory;
    const bool hot = m_transmitting || st.awake;
    if (hot && store) {
        // no power limit
    } else if (hot) {
        if (!lc) {
            return refuse(m_transmitting ? "transmitting" : "rf");
        }
        double w = 0;
        if (!powerNow(&w)) {
            return refuse("powerunknown");
        }
        if (w > kHotMaxWatts) {
            return refuse("power");
        }
    }
    for (const Op& op : m_pollQueue) {
        if (op.write) {
            return refuse("busy");
        }
    }
    QVector<Op> ops = controlOps(c, value, hot);
    if (ops.isEmpty()) {
        return refuse("range");
    }
    commandResult(ops.first().label, QStringLiteral("sending"), true);
    enqueue(ops);
    return true;
}

// The write and its read-back for one control; empty when out of range.
QVector<Mfj998Connection::Op> Mfj998Connection::controlOps(Mfj998::Control c, int value, bool hot) const
{
    const Mfj998::Status& st = m_tracker.status();
    Op w;
    w.frame = Mfj998::controlCommand(c, value);
    if (w.frame.isEmpty()) {
        return {};
    }
    w.fn = quint8(w.frame[2]);
    w.sub = quint8(w.frame[3]);
    w.write = true;
    w.hot = hot;
    switch (c) {
    case Mfj998::Control::SetC: w.label = QStringLiteral("set C %1 pF").arg(value); break;
    case Mfj998::Control::SetL:
        w.label = QStringLiteral("set L %1 uH (%2 steps)")
                      .arg(Mfj998::lHundredths(Mfj998::lSteps(value)) / 100.0, 0, 'f', 2)
                      .arg(Mfj998::lSteps(value));
        break;
    case Mfj998::Control::CUp: w.label = QStringLiteral("C up"); break;
    case Mfj998::Control::CDown: w.label = QStringLiteral("C down"); break;
    case Mfj998::Control::Antenna: w.label = QStringLiteral("antenna %1").arg(value); break;
    case Mfj998::Control::AmpRelay: w.label = QStringLiteral("amp relay %1").arg(value ? "on" : "off"); break;
    case Mfj998::Control::TuningMode: w.label = QStringLiteral("tuning mode %1").arg(value ? "semi-auto" : "auto"); break;
    case Mfj998::Control::StoreMemory: w.label = QStringLiteral("store memory"); break;
    }
    QVector<Op> ops { w };
    Mfj998::Query q;
    if (Mfj998::readbackFor(c, &q)) {
        Op r = readOp(q);
        r.readback = true;
        r.hot = hot;
        r.label = w.label;
        const bool step = c == Mfj998::Control::CUp || c == Mfj998::Control::CDown;
        r.expect = step ? -1 : c == Mfj998::Control::SetL ? Mfj998::lHundredths(Mfj998::lSteps(value))
                                                          : value;
        r.before = q == Mfj998::Query::Capacitance ? st.capPf
            : q == Mfj998::Query::Inductance       ? (st.indUh < 0 ? -1 : int(std::lround(st.indUh * 100)))
            : q == Mfj998::Query::Antenna          ? (st.antennaSel ? st.antennaSel : -1)
            : q == Mfj998::Query::AmpRelay         ? st.ampRelay
                                                   : st.tuningMode;
        ops.append(r);
    }
    return ops;
}

void Mfj998Connection::enqueue(const QVector<Op>& ops)
{
    if (m_pollState == PollState::Idle) {
        m_pollTimer->stop();
        m_pollQueue = ops;
        m_tracker.setPolling(true);
        pollStep();
    } else {
        // Next, ahead of the reads - but behind the read already on the line
        // (its reply is matched against the head of the queue).
        const bool inFlight = m_pollState == PollState::WaitWake || m_pollState == PollState::WaitReply;
        const int at = inFlight && !m_pollQueue.isEmpty() ? 1 : 0;
        for (int i = 0; i < ops.size(); ++i) {
            m_pollQueue.insert(at + i, ops[i]);
        }
    }
}

// BYPASS: the matching network out - L 0 and C 0, which the tuner itself
// reports as bypass (flag bit 4 clear, 2026-12-16), the L / C in use kept
// for RESTORE. Receive only: two relay banks switch. A tune clears the
// saved values (the tuner found a new match).
bool Mfj998Connection::requestBypass(bool on, QString* reason)
{
    auto refuse = [reason](const char* r) { if (reason){ *reason = QString::fromLatin1(r);
} return false; };
    if (!m_controlAllowed) {
        return refuse("nocontrol");
    }
    if (!isOpen()) {
        return refuse("offline");
    }
    const Mfj998::Status& st = m_tracker.status();
    if (st.tuning) {
        return refuse("tuning");
    }
    if (m_transmitting) {
        return refuse("transmitting");
    }
    if (st.awake) {
        return refuse("rf");
    }
    for (const Op& op : m_pollQueue) {
        if (op.write) {
            return refuse("busy");
        }
    }
    int lH = -1, cPf = -1;
    if (on) {
        if (st.indUh < 0 || st.capPf < 0) {
            return refuse("lcunknown");
        }
        const int nowL = int(std::lround(st.indUh * 100));
        if (nowL != 0 || st.capPf != 0) {
            m_bypassL = nowL;
            m_bypassC = st.capPf;
        }
        lH = 0;
        cPf = 0;
    } else {
        if (m_bypassL < 0 || m_bypassC < 0) {
            return refuse("nosaved");
        }
        lH = m_bypassL;
        cPf = m_bypassC;
    }
    QVector<Op> ops = controlOps(Mfj998::Control::SetL, lH, false);
    ops += controlOps(Mfj998::Control::SetC, cPf, false);
    if (ops.size() < 4) {
        return refuse("range");
    }
    const QString what = on ? QStringLiteral("bypass (L 0, C 0)")
                            : QStringLiteral("restore L %1 uH, C %2 pF").arg(lH / 100.0, 0, 'f', 2).arg(cPf);
    qCInfo(lcMfj998).noquote() << "MFJ-998:" << what << "requested";
    if (!on) {
        m_bypassL = -1;
        m_bypassC = -1;
    }
    commandResult(what, QStringLiteral("sending"), true);
    enqueue(ops);
    return true;
}

void Mfj998Connection::commandResult(const QString& label, const QString& result, bool ok)
{
    m_lastCommand = QJsonObject();
    m_lastCommand["what"] = label;
    m_lastCommand["result"] = result;
    m_lastCommand["ok"] = ok;
    m_lastCommand["atMs"] = double(m_clock.elapsed());
    if (result != QLatin1String("sending")) {
        qCInfo(lcMfj998).noquote() << "MFJ-998:" << label << "-" << result;
    }
    publish();
}

void Mfj998Connection::pollStep()
{
    const bool awake = m_tracker.status().awake;
    // Keyed: the background reads are dropped, an on-air L / C / store goes on.
    if (m_transmitting || awake) {
        while (!m_pollQueue.isEmpty() && !m_pollQueue.first().hot && !m_pollQueue.first().write
            && !m_pollQueue.first().readback) {
            m_pollQueue.removeFirst();
        }
    }
    if (m_pollQueue.isEmpty()) {
        endPoll(nullptr);
        return;
    }
    if (m_pollQueue.first().hot) {
        double w = 0;
        if (m_pollQueue.first().fn != 0x30 && powerNow(&w) && w > kHotMaxWatts) {
            endPoll("over 20 W on the line");
            return;
        }
        if (awake) {
            // The tuner is awake with RF: no wake byte, the frame at once
            // (as the tune request is sent during an over).
            Op& op = m_pollQueue.first();
            m_pollState = PollState::WaitReply;
            op.sent = true;
            qCInfo(lcMfj998).noquote() << "MFJ-998:" << op.label << (op.write ? "(on the air) -" : "read-back (on the air) -")
                                       << op.frame.toHex(' ').toUpper();
            m_port->write(op.frame);
            m_stepTimer->start(op.write ? 600 : 400);
            return;
        }
    } else if (m_transmitting || awake) {
        endPoll("transmitting / RF on the line");
        return;
    }
    m_decoder.reset();
    m_pollState = PollState::WaitWake;
    m_port->write(QByteArray(1, '\0'));
    m_stepTimer->start(200);
}

void Mfj998Connection::pollTimeout()
{
    switch (m_pollState) {
    case PollState::WaitWake:
        endPoll("no FA after the wake byte");
        break;
    case PollState::WaitReply:
        if (!m_pollQueue.isEmpty() && m_pollQueue.first().write) {
            // A write may not answer: its read-back says what it did.
            const Op op = m_pollQueue.takeFirst();
            qCInfo(lcMfj998).noquote() << "MFJ-998:" << op.label << "- no reply";
            if (m_pollQueue.isEmpty() || !m_pollQueue.first().readback) {
                commandResult(op.label, QStringLiteral("sent, no reply"), true);
            }
            m_pollState = PollState::WaitSleep;
            m_stepTimer->start(400);
            break;
        }
        endPoll("no reply");
        break;
    case PollState::WaitSleep:  // no FB seen: carry on after a gap
    case PollState::Gap: pollStep(); break;
    case PollState::Idle: break;
    }
}

void Mfj998Connection::endPoll(const char* why)
{
    if (why) {
        for (const Op& op : m_pollQueue) {
            if (op.write || op.readback) {
                commandResult(op.label, QStringLiteral("stopped: %1%2").arg(QString::fromLatin1(why), !op.write ? QStringLiteral(" (sent, not read back)") : op.sent ? QStringLiteral(" (sent, no answer - read it again to see)")
                                                                                                                                                                     : QStringLiteral(" (not sent)")),
                    false);
                break;
            }
        }
    }
    m_stepTimer->stop();
    m_pollState = PollState::Idle;
    m_pollQueue.clear();
    m_tracker.setPolling(false);
    if (why) {
        if (++m_pollFailures == 1 || m_pollFailures % 10 == 0) {
            qCInfo(lcMfj998).noquote() << "MFJ-998: L/C read stopped -" << why
                                       << QStringLiteral("(%1 in a row)").arg(m_pollFailures);
        }
    } else {
        m_pollFailures = 0;
    }
    publish();
}

bool Mfj998Connection::requestTune(QString* reason)
{
    auto refuse = [reason](const char* r) { if (reason){ *reason = QString::fromLatin1(r);
} return false; };
    if (!m_tuneAllowed) {
        return refuse("disabled");
    }
    if (!isOpen()) {
        return refuse("offline");
    }
    if (!m_tracker.status().awake) {
        return refuse("norf");  // the tuner tunes only with RF
    }
    if (m_tracker.status().tuning) {
        return refuse("tuning");
    }
    if (m_pollState != PollState::Idle) {
        return refuse("busy");
    }
    const qint64 now = m_clock.elapsed();
    if (m_lastTuneRequestMs && now - m_lastTuneRequestMs < 3000) {
        return refuse("busy");
    }
    m_lastTuneRequestMs = now;
    const QByteArray cmd = Mfj998::tuneCommand();
    qCInfo(lcMfj998).noquote() << "MFJ-998: tune request" << cmd.toHex(' ').toUpper();
    m_port->write(cmd);
    return true;
}

bool Mfj998Connection::requestTelemetry(int config, QString* reason)
{
    auto refuse = [reason](const char* r) { if (reason){ *reason = QString::fromLatin1(r);
} return false; };
    if (!m_controlAllowed) {
        return refuse("nocontrol");
    }
    if (!telemetryTested(config)) {
        return refuse("untested");
    }
    if (!isOpen()) {
        return refuse("offline");
    }
    const Mfj998::Status& st = m_tracker.status();
    if (st.tuning) {
        return refuse("tuning");
    }
    if (m_transmitting || st.awake) {
        return refuse(m_transmitting ? "transmitting" : "rf");
    }
    for (const Op& op : m_pollQueue) {
        if (op.write) {
            return refuse("busy");
        }
    }
    m_telemetryTarget = config;
    m_telemetryTries = 0;
    const QString label = QStringLiteral("power telemetry %1").arg(cfgHex(config));
    qCInfo(lcMfj998).noquote() << "MFJ-998:" << label << QStringLiteral("requested (%1 ms between readings)").arg((config & 0xFF) * 100);
    if (st.autoStatus == config) {
        commandResult(label, QStringLiteral("no change: already set"), true);
        publish();
        return true;
    }
    // A read of 11 16: the read cycle writes the target and reads it back.
    commandResult(label, QStringLiteral("sending"), true);
    const QVector<Op> ops { readOp(Mfj998::Query::AutoStatus) };
    if (m_pollState == PollState::Idle) {
        m_pollTimer->stop();
        m_pollQueue = ops;
        m_tracker.setPolling(true);
        pollStep();
    } else {
        const bool inFlight = m_pollState == PollState::WaitWake || m_pollState == PollState::WaitReply;
        m_pollQueue.insert(inFlight && !m_pollQueue.isEmpty() ? 1 : 0, ops.first());
    }
    return true;
}

void Mfj998Connection::setDiagnostic(bool on)
{
    if (m_diag == on) {
        return;
    }
    m_diag = on;
    m_ampWin = AmpWindow();
    m_diagPrevRecMs = -1;
    qCInfo(lcMfj998).noquote() << "MFJ-998 diag:" << (on ? "on" : "off")
                               << QStringLiteral("(auto-status %1)").arg(cfgHex(m_telemetryTarget));
    publish();
}

QJsonObject Mfj998Connection::snapshot() const
{
    Mfj998::Status st = m_tracker.status();
    const bool held = m_overOpen && !st.awake;  // a pause inside an over
    // Between FA and the first record, after the zeros record and in a
    // pause: the over's last reading, so SWR does not blink to "-".
    if (m_overOpen && !st.live.valid && m_heldLive.valid) {
        st.live = m_heldLive;
    }
    QJsonObject o = Mfj998::toJson(st, m_clock.elapsed());
    if (held) {
        o["rfHeld"] = true;
    }
    // The over's MFJ readings with power (key-down record left out): the
    // applet's sampled peak and average. "over" while it is open, then
    // "overDone" for the last one.
    auto overJson = [](const OverStats& v) {
        QJsonObject j;
        j["n"] = v.n;
        j["max"] = v.max;
        j["avg"] = v.n ? v.sum / v.n : 0.0;
        j["refMax"] = v.refMax;
        return j;
    };
    if (m_overOpen && m_over.n > 0) {
        o["over"] = overJson(m_over);
    }
    if (m_lastOverStats.n > 0) {
        o["overDone"] = overJson(m_lastOverStats);
    }
    if (m_bypassL >= 0 && m_bypassC >= 0) {
        QJsonObject b;
        b["lUh"] = m_bypassL / 100.0;
        b["cPf"] = m_bypassC;
        o["bypassSaved"] = b;
    }
    o["telemetryTarget"] = QString::number(m_telemetryTarget, 16).rightJustified(4, QLatin1Char('0'));
    if (m_diag) {
        o["diag"] = true;
    }
    o["connected"] = isOpen();
    o["port"] = m_portName;
    o["tuneAllowed"] = m_tuneAllowed;
    o["readsEnabled"] = m_readsEnabled;
    o["controlAllowed"] = m_controlAllowed;
    if (!m_lastCommand.isEmpty()) {
        QJsonObject c = m_lastCommand;
        c["agoMs"] = double(m_clock.elapsed()) - c["atMs"].toDouble();
        c.remove("atMs");
        o["lastCommand"] = c;
    }
    if (!isOpen() && !m_lastError.isEmpty()) {
        o["error"] = m_lastError;
    }
    return o;
}

void Mfj998Connection::publish()
{
    emit statusChanged(snapshot());
}

}  // namespace AetherSDR
