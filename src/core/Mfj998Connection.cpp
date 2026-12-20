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
    m_detectTimer = new QTimer(this);
    m_detectTimer->setSingleShot(true);
    connect(m_detectTimer, &QTimer::timeout, this, &Mfj998Connection::detectTimeout);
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
    // A reconnection: the tuner may have been changed meanwhile.
    invalidateRestore(QStringLiteral("the tuner was disconnected"));
    m_tunePending = false;
    m_detect = DetectState::Off;
    m_detectTimer->stop();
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
        if (detectingBaud()) {
            return QStringLiteral("%1 (finding the serial speed)").arg(m_portName);
        }
        return m_autoBaud ? QStringLiteral("%1 (%2 8N1, found automatically)").arg(m_portName).arg(m_activeBaud)
                          : QStringLiteral("%1 (%2 8N1)").arg(m_portName).arg(m_activeBaud);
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
    serial->setBaudRate(m_activeBaud);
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
    qCInfo(lcMfj998).noquote() << "MFJ-998: listening on" << m_portName
                               << QStringLiteral("(%1 8N1%2)").arg(m_activeBaud).arg(m_autoBaud ? QStringLiteral(", automatic") : QString());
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
            m_tunePending = false;
            m_detect = DetectState::Off;
            m_detectTimer->stop();
            invalidateRestore(QStringLiteral("the tuner was disconnected"));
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
    if (m_autoBaud && m_readsEnabled) {
        startDetect();
    } else if (m_readsEnabled) {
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
    if (detectingBaud()) {
        for (const Mfj998::Event& e : m_decoder.feed(data)) {
            detectEvent(e);
        }
        return;
    }
    bool changed = false;
    for (const Mfj998::Event& e : m_decoder.feed(data)) {
        const Mfj998::Status before = m_tracker.status();
        m_tracker.apply(e, now);
        if (e.kind == Mfj998::EventKind::Sleep) {
            m_lastSleepMs = now;
        } else if (e.kind == Mfj998::EventKind::Wake) {
            m_noFaRounds = 0;
        }
        changed = true;
        if (m_diag && e.kind == Mfj998::EventKind::Record) {
            // One line per raw record against the RF-KIT over the same window
            // (its readings since the previous record): mean power, mean of
            // sqrt (an average of voltage, squared), max and the last one.
            const AmpWindow& a = m_ampWin;
            qCInfo(lcMfj998).noquote() << QStringLiteral(
                "MFJ-998 diag: rec cfg=%1 t=%2 dt=%3 raw=%4 fwd=%5 ref=%6 flags=%7 awake=%8 | amp n=%9 mean=%10 vmean2=%11 max=%12 last=%13 lastAge=%14")
                                              .arg(m_tracker.status().autoStatus < 0 ? QStringLiteral("?") : cfgHex(m_tracker.status().autoStatus).remove(' '))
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
                // RF: the bypass snapshot no longer describes what RESTORE
                // would bring back (AUTO may tune; the operator may have
                // changed something on the air).
                invalidateRestore(QStringLiteral("RF since the bypass"));
                // The on-air SWR read goes right after a fresh report, at
                // most once a second: the request is answered before the
                // tuner's next report (v0.7 design: one read per report).
                if (m_swrReadAtMs < 0 || now - m_swrReadAtMs >= 1000) {
                    m_swrReadAtMs = now;
                    QTimer::singleShot(0, this, &Mfj998Connection::readSwrOnAir);
                }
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
            if (e.kind == K::Wake) {
                m_pollAwake = true;
            } else if (e.kind == K::Sleep) {
                m_pollAwake = false;
                if (m_pollState == PollState::WaitWake) {
                    // The tuner was going to sleep as the wake byte went: its
                    // FB, not an FA. Wake again after a short pause.
                    pollTimeout();
                } else if (m_pollState == PollState::WaitReply && !m_pollQueue.isEmpty()) {
                    // Asleep: nothing more will be answered in this wake. A
                    // frame not yet sent waits for a fresh wake; one sent is
                    // handled as unanswered now, not after its full timeout.
                    m_stepTimer->stop();
                    if (!m_pollQueue.first().sent) {
                        ++m_sendGen;
                        m_pollState = PollState::Gap;
                        m_stepTimer->start(kAfterSleepMs);
                    } else {
                        pollTimeout();
                    }
                }
            }
            if (e.kind == K::Record) {
                // 2026-12-15 12:38:37: a record came 9 ms after a frame with no
                // RF on the line. Only one that shows power is RF.
                const bool power = !(Mfj998::watts(e.fwd) <= 0.2 && e.ref == 0);
                // With auto-status on, our own wake brings a no-power record
                // every 200 ms: only a record with power is worth the log.
                // With RF the tuner sends a record every 100 ms: one line per
                // command, not one per record (2026-12-16 log).
                if (power && !m_rfRecordLogged) {
                    qCInfo(lcMfj998).noquote() << "MFJ-998: record during a command"
                                               << e.bytes.toHex(' ').toUpper() << "- RF";
                    m_rfRecordLogged = true;
                }
                if (power && !m_pollQueue.isEmpty() && m_pollQueue.first().hot) {
                    // On the air: only an L / C step stops over 20 W (a read
                    // and STORE move no relay).
                    if (relayMove(m_pollQueue.first()) && Mfj998::watts(e.fwd) > kHotMaxWatts) {
                        endPoll("over 20 W on the line");
                    }
                } else if (power) {
                    endPoll("RF on the line");
                }
            } else if (e.kind == K::Wake && m_pollState == PollState::WaitWake) {
                m_wakeTries = 0;
                // The frame 5 ms after FA (W9MDB: "sleep 3ms") and no sooner
                // than 30 ms after the 00: an FA that comes quickly no longer
                // brings the frame within a few ms of the wake.
                m_pollState = PollState::WaitReply;
                m_stepTimer->stop();
                const int sinceWake = int(m_clock.elapsed() - m_wakeSentMs);
                const int delay = qMax(Mfj998::kFaToFrameMs, Mfj998::kWakeToFrameMs - sinceWake);
                const quint32 gen = m_sendGen;
                const qint64 due = m_clock.elapsed() + delay;
                QTimer::singleShot(delay, Qt::PreciseTimer, this, [this, gen, due]() {
                    if (gen != m_sendGen || m_pollState != PollState::WaitReply || !m_port || m_pollQueue.isEmpty()) {
                        return;
                    }
                    noteLate(due);
                    Op& op = m_pollQueue.first();
                    op.sent = true;
                    m_rfRecordLogged = false;
                    if (op.write) {
                        qCInfo(lcMfj998).noquote() << "MFJ-998:" << op.label << "-" << op.frame.toHex(' ').toUpper();
                    }
                    m_port->write(op.frame);
                    m_stepTimer->start(op.write ? op.replyMs : 400);
                });
            } else if (e.kind == K::Frame && m_pollState == PollState::WaitReply && !m_pollQueue.isEmpty()
                && e.bytes.size() == 8
                // A read's reply (11 80 is answered 11 80 / 81 / 82) or an
                // error; anything at all after a write.
                // A tune frame (06, AUTO's own start) is never a write's
                // reply: it ends the command below as "a tune started".
                && ((m_pollQueue.first().write && quint8(e.bytes[2]) != 0x06)
                    || Mfj998::isReplyTo(e.bytes, m_pollQueue.first().query))) {
                m_stepTimer->stop();
                const Op op = m_pollQueue.takeFirst();
                const bool refused = quint8(e.bytes[2]) == 0x00 && quint8(e.bytes[3]) == 0x01;
                if (op.write) {
                    qCInfo(lcMfj998).noquote() << "MFJ-998:" << op.label << "reply"
                                               << e.bytes.toHex(' ').toUpper() << Mfj998::frameName(e.bytes);
                    if (op.seq && quint8(e.bytes[2]) == 0x05 && quint8(e.bytes[3]) == 0x01) {
                        m_seq.toggleReply = quint8(e.bytes[4]);
                    }
                    if (refused && op.seq) {
                        seqFail(op, QStringLiteral("refused: ") + Mfj998::frameName(e.bytes));
                    } else if (refused) {
                        // Error = not executed: drop its read-back.
                        if (!m_pollQueue.isEmpty() && m_pollQueue.first().readback) {
                            m_pollQueue.removeFirst();
                        }
                        commandResult(op.label, QStringLiteral("refused: ") + Mfj998::frameName(e.bytes), false);
                    } else if (!op.seq && (m_pollQueue.isEmpty() || !m_pollQueue.first().readback)) {
                        commandResult(op.label, QStringLiteral("done (reply %1)").arg(QString::fromLatin1(e.bytes.toHex(' ').toUpper())), true);
                    }
                } else if (refused && op.seq) {
                    seqFail(op, QStringLiteral("read refused: ") + Mfj998::frameName(e.bytes));
                } else if (op.seq) {
                    seqReply(op, Mfj998::replyValue(e.bytes, op.query));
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
                            : op.query == Mfj998::Query::CSide       ? QString(x ? "antenna side" : "transmitter side")
                                                                     : QString::number(x, 16).toUpper();
                    };
                    const QString now = v < 0 ? QStringLiteral("?") : show(v);
                    const QString was = op.before < 0 ? QString() : show(op.before) + QStringLiteral(" -> ");
                    if (op.afterNoReply && v == op.before) {
                        commandResult(op.label, QStringLiteral("not carried out (no reply), still %1 - press again").arg(now), false);
                    } else if (op.afterNoReply) {
                        commandResult(op.label, QStringLiteral("no reply; reads %1%2 (the tuner may have changed it itself)").arg(was, now), false);
                    } else if (op.expect >= 0) {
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
                if (!op.write && !op.readback && !refused && op.query == Mfj998::Query::AutoStatus
                    && m_telemetryWant >= 0) {
                    const int want = m_telemetryWant;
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
                if (refused && !op.write && !op.readback && !op.airRead) {
                    endPoll("refused");
                } else if (m_pollQueue.isEmpty() && (op.airRead || m_tracker.status().awake)) {
                    // On the air nothing waits for FB: done.
                    endPoll(nullptr);
                } else if (!m_pollQueue.isEmpty() && m_pollQueue.first().hot && m_tracker.status().awake) {
                    // On the air no FB comes while RF is on: the next frame
                    // (an on-air read-back, its own 00 first) goes now. It
                    // waited 400 ms for an FB before.
                    m_pollState = PollState::Gap;
                    m_stepTimer->start(Mfj998::kFaToFrameMs);
                } else if (op.chain && !m_pollQueue.isEmpty() && m_pollQueue.first().chain && m_pollAwake) {
                    // Next frame of the chain, 5 ms after this reply.
                    m_pollState = PollState::WaitReply;
                    m_stepTimer->stop();
                    const quint32 gen = ++m_sendGen;
                    const qint64 due = m_clock.elapsed() + Mfj998::kFaToFrameMs;
                    QTimer::singleShot(Mfj998::kFaToFrameMs, Qt::PreciseTimer, this, [this, gen, due]() {
                        if (gen == m_sendGen) {
                            noteLate(due);
                            sendChained();
                        }
                    });
                } else {
                    waitForSleep();
                }
            } else if (e.kind == K::Sleep && m_pollState == PollState::WaitSleep) {
                // Let it settle before the next wake: 300 ms between
                // background reads, 50 ms before an operator's command or
                // its read-back (5 of 5 good on the tuner, 2026-12-18).
                m_pollState = PollState::Gap;
                const bool operatorOp = !m_pollQueue.isEmpty()
                    && (m_pollQueue.first().seq || m_pollQueue.first().write || m_pollQueue.first().readback);
                m_stepTimer->start(operatorOp ? kAfterSleepMs : 300);
            } else if (e.kind == K::Frame || e.kind == K::BadFrame || e.kind == K::Stray) {
                qCInfo(lcMfj998).noquote() << "MFJ-998: unexpected during a command:"
                                           << e.bytes.toHex(' ').toUpper() << Mfj998::frameName(e.bytes);
                const bool tune = e.kind == K::Frame && e.bytes.size() == 8 && quint8(e.bytes[2]) == 0x06;
                if (m_pollState == PollState::WaitWake && e.kind != K::Frame) {
                    // Noise where FA should be: the PC and the tuner are
                    // probably not at the same speed (changed on the tuner?).
                    endPoll("noise instead of FA - the serial speed may not match the tuner's");
                    if (m_autoBaud) {
                        QTimer::singleShot(0, this, &Mfj998Connection::startDetect);
                    }
                } else {
                    endPoll(tune ? "a tune started" : "unexpected bytes");
                }
            }
        } else if (e.kind == Mfj998::EventKind::Sleep && before.awake && m_readsEnabled) {
            // An over, a tune or a front-panel key ended: L / C may have moved.
            // Read half a second after the tuner sleeps (it was 3 s, and a
            // front-panel L press showed 3.5 s late, 2026-12-17); the read
            // stops by itself if RF comes back.
            schedulePoll(500);
        }
        if (e.kind == Mfj998::EventKind::Frame && e.bytes.size() == 8 && quint8(e.bytes[2]) == 0x06) {
            m_tuneAnswered = true;  // tune started / finished
            const bool refusedTune = quint8(e.bytes[3]) == 0x01 && quint8(e.bytes[4]) >= 0x80;
            if (!refusedTune) {
                // A tune (ours, AUTO's or the front panel's) sets a new match.
                invalidateRestore(QStringLiteral("a tune since the bypass"));
            }
            if (m_tunePending && quint8(e.bytes[3]) == 0x01) {
                m_tunePending = false;
                commandResult(QStringLiteral("tune"), refusedTune ? QStringLiteral("refused by the tuner: ") + Mfj998::frameName(e.bytes)
                                                                  : QStringLiteral("ok: tune started"),
                    !refusedTune);
            }
        }
        if (m_overOpen && m_tracker.status().swrAtMs != before.swrAtMs) {
            m_over.swrTenths = m_tracker.status().swrTenths;
        }
        if (m_snap.eligible) {
            const Mfj998::Status& st = m_tracker.status();
            // Engaged by anything but RESTORE (a memory recall, the front
            // panel): what RESTORE would bring back is not the snapshot.
            if ((st.network == 1 && st.networkAtMs != before.networkAtMs)
                || (st.capPf > 0 && st.lcAtMs != before.lcAtMs) || (st.indUh > 0 && st.lcAtMs != before.lcAtMs)) {
                invalidateRestore(QStringLiteral("the network was engaged since the bypass (memory recall or front panel)"));
            }
            int ant = 0;
            if (e.kind == Mfj998::EventKind::Record) {
                ant = Mfj998::flagAntenna2(e.flags) ? 2 : 1;
            } else if (st.antennaSel != before.antennaSel || (e.kind == Mfj998::EventKind::Frame && e.bytes.size() == 8
                                                                  && quint8(e.bytes[2]) == 0x11 && quint8(e.bytes[3]) == 0x03)) {
                ant = st.antennaSel;
            }
            if (ant && m_snap.antenna > 0 && ant != m_snap.antenna) {
                invalidateRestore(QStringLiteral("the antenna was changed since the bypass"));
            }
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
            // Info, not debug: what the tuner says to an unexpected command
            // (a tune request with no RF, 2026-12-17) was not in the log.
            qCInfo(lcMfj998).noquote() << "MFJ-998: unexpected bytes" << e.bytes.toHex(' ').toUpper()
                                       << (e.kind == Mfj998::EventKind::BadFrame ? "(bad frame)" : "(stray)");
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
        if (detectingBaud()) {
            // Detection sends a wake and a read: not with reads off.
            m_detect = DetectState::Off;
            m_detectTimer->stop();
        }
    } else if (isOpen() && m_autoBaud && !m_foundBaud) {
        startDetect();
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
    if (st.awake || st.tuning || m_transmitting || quiet < 400) {
        schedulePoll(1000);  // try again when it is quiet
        return;
    }
    m_pollQueue = { readOp(Mfj998::Query::Capacitance), readOp(Mfj998::Query::Inductance),
        readOp(Mfj998::Query::NetworkState), readOp(Mfj998::Query::CSteps), readOp(Mfj998::Query::LSteps),
        readOp(Mfj998::Query::CSide), readOp(Mfj998::Query::Antenna), readOp(Mfj998::Query::AmpRelay),
        readOp(Mfj998::Query::StickyTune), readOp(Mfj998::Query::Frequency),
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
    // In receive every read follows the previous reply in the same wake,
    // 5 ms after it (~50 ms a read instead of ~450 ms with a wake each).
    op.chain = true;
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
    m_swrReadAtMs = -1;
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
    if (m_pollState != PollState::Idle && !m_pollQueue.isEmpty() && relayMove(m_pollQueue.first())
        && watts > kHotMaxWatts) {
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
    if (detectingBaud()) {
        return refuse("detecting");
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
    if (c == Mfj998::Control::BypassToggle) {
        return refuse("range");  // requestBypass / requestRestore only
    }
    const bool lc = c == Mfj998::Control::CUp || c == Mfj998::Control::CDown
        || c == Mfj998::Control::LUp || c == Mfj998::Control::LDown;
    if (lc) {
        value = 1;  // one step a press (03 0d 00 01 for L since 2026-12-18)
    }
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
    if (seqActive()) {
        return refuse("busy");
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
    w.relative = Mfj998::isRelative(c);
    // In receive the command follows the reply on the line in the same wake;
    // a write is still never sent twice.
    w.chain = !hot;
    // In receive a large step count or the toggle may take longer (one L reply
    // came ~3 s late, 2026-12-18); on the air every step is one step.
    w.replyMs = !hot && (w.fn == 0x02 || w.fn == 0x03 || w.fn == 0x05) ? 3000 : 600;
    const QString n = value > 1 ? QStringLiteral(" %1 steps").arg(value) : QString();
    switch (c) {
    case Mfj998::Control::CUp: w.label = QStringLiteral("C up") + n; break;
    case Mfj998::Control::CDown: w.label = QStringLiteral("C down") + n; break;
    case Mfj998::Control::LUp: w.label = QStringLiteral("L up") + n; break;
    case Mfj998::Control::LDown: w.label = QStringLiteral("L down") + n; break;
    case Mfj998::Control::CSideToggle: w.label = QStringLiteral("capacitor side toggle"); break;
    case Mfj998::Control::BypassToggle: w.label = QStringLiteral("bypass toggle"); break;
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
        r.chain = !hot;
        r.label = w.label;
        r.expect = w.relative ? -1 : value;
        r.before = q == Mfj998::Query::Capacitance ? st.capPf
            : q == Mfj998::Query::Inductance       ? (st.indUh < 0 ? -1 : int(std::lround(st.indUh * 100)))
            : q == Mfj998::Query::Antenna          ? (st.antennaSel ? st.antennaSel : -1)
            : q == Mfj998::Query::AmpRelay         ? st.ampRelay
            : q == Mfj998::Query::CSide            ? st.cSide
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
    // The on-air SWR read means something only with RF, and never during a
    // tune (reads pause while the tuner tunes).
    while (!m_pollQueue.isEmpty() && m_pollQueue.first().airRead
        && (!awake || m_tracker.status().tuning)) {
        m_pollQueue.removeFirst();
    }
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
    ++m_sendGen;  // a frame still scheduled from before is not sent
    if (m_pollQueue.first().hot) {
        double w = 0;
        if (relayMove(m_pollQueue.first()) && powerNow(&w) && w > kHotMaxWatts) {
            endPoll("over 20 W on the line");
            return;
        }
        if (awake) {
            // The tuner is awake with RF: 00, then the frame 30 ms later
            // (sendHotFrame checks the power again first). Its FA, if any,
            // is not a new over.
            const Op& op = m_pollQueue.first();
            m_pollState = PollState::WaitReply;
            m_wakeSentMs = m_clock.elapsed();
            m_port->write(QByteArray(1, '\0'));
            const quint32 gen = m_sendGen;
            QTimer::singleShot(Mfj998::kWakeToFrameMs, Qt::PreciseTimer, this, [this, gen]() { sendHotFrame(gen); });
            m_stepTimer->start((op.write ? op.replyMs : 400) + Mfj998::kWakeToFrameMs);
            return;
        }
    } else if (m_transmitting || awake) {
        endPoll("transmitting / RF on the line");
        return;
    }
    // Not straight after the tuner's FB: a wake byte that meets the tuner
    // going to sleep gets no FA (v0.5 sent a wake before the last FB, and
    // the read was lost).
    const qint64 sinceSleep = m_clock.elapsed() - m_lastSleepMs;
    if (m_lastSleepMs >= 0 && sinceSleep < kAfterSleepMs) {
        m_pollState = PollState::Gap;
        m_stepTimer->start(int(kAfterSleepMs - sinceSleep));
        return;
    }
    m_decoder.reset();
    m_pollState = PollState::WaitWake;
    m_pollAwake = false;
    m_wakeSentMs = m_clock.elapsed();
    m_port->write(QByteArray(1, '\0'));
    m_stepTimer->start(200);
}

// The on-air frame, 30 ms after its 00 - unless the command was stopped
// meanwhile, and for an L / C step only with fresh power of 20 W or less
// (power can rise in those 30 ms).
void Mfj998Connection::sendHotFrame(quint32 gen)
{
    if (gen != m_sendGen || m_pollState != PollState::WaitReply || !m_port || m_pollQueue.isEmpty()) {
        return;
    }
    noteLate(m_wakeSentMs + Mfj998::kWakeToFrameMs);
    Op& op = m_pollQueue.first();
    if (m_tracker.status().tuning) {
        endPoll("the tuner is tuning");
        return;
    }
    if (relayMove(op)) {
        double w = 0;
        if (!powerNow(&w)) {
            endPoll("power on the line not known");
            return;
        }
        if (w > kHotMaxWatts) {
            endPoll("over 20 W on the line");
            return;
        }
    }
    op.sent = true;
    qCInfo(lcMfj998).noquote() << "MFJ-998:" << op.label << (op.write ? "(on the air) -" : "read-back (on the air) -")
                               << op.frame.toHex(' ').toUpper();
    m_rfRecordLogged = false;
    m_port->write(op.frame);
}

// A frame that left later than planned: the event loop was busy (the
// tuner sleeps ~100 ms after its last byte, so a late frame can miss it).
void Mfj998Connection::noteLate(qint64 dueMs)
{
    const qint64 late = m_clock.elapsed() - dueMs;
    if (late < kLateMs) {
        return;
    }
    ++m_lateFrames;
    if (m_lateFrames == 1 || m_lateFrames % 20 == 0) {
        qCInfo(lcMfj998).noquote() << QStringLiteral("MFJ-998: frame sent %1 ms late (%2 so far) - the program was busy").arg(late).arg(m_lateFrames);
    }
}

// After a reply, before the next wake: the tuner's FB, or a fallback that
// counts from the last byte received rather than from the reply.
void Mfj998Connection::waitForSleep()
{
    m_pollState = PollState::WaitSleep;
    m_sleepWaitStartMs = m_clock.elapsed();
    m_stepTimer->start(400);
}

void Mfj998Connection::pollTimeout()
{
    switch (m_pollState) {
    case PollState::WaitWake:
        // A wake byte changes nothing on the tuner: once more after a pause.
        if (++m_wakeTries < 2) {
            qCInfo(lcMfj998).noquote() << "MFJ-998: no FA after the wake byte - waking again";
            ++m_sendGen;
            m_pollState = PollState::Gap;
            m_stepTimer->start(kAfterSleepMs);
        } else {
            endPoll("no FA after the wake byte (twice)");
            if (m_autoBaud && ++m_noFaRounds >= 1) {
                // Automatic speed: the tuner's speed may have been changed
                // on its front panel. Find it again.
                QTimer::singleShot(0, this, &Mfj998Connection::startDetect);
            }
        }
        break;
    case PollState::WaitReply:
        if (!m_pollQueue.isEmpty() && m_pollQueue.first().airRead) {
            // The on-air SWR read: the next one comes in a second.
            qCDebug(lcMfj998).noquote() << "MFJ-998: SWR read on the air - no reply";
            endPoll(nullptr);
            break;
        }
        if (!m_pollQueue.isEmpty() && m_pollQueue.first().chain && !m_pollQueue.first().write
            && !m_pollQueue.first().chainRetried && m_port) {
            // A chained read with no answer in 200 ms (once in five runs the
            // tuner slept ~50 ms after waking): once more - a read is safe
            // to send twice; the toggle never is. Still awake: the frame
            // alone; asleep: a wake first.
            Op& op = m_pollQueue.first();
            op.chainRetried = true;
            qCInfo(lcMfj998).noquote() << "MFJ-998:" << op.label << "- no answer in 200 ms, sent again"
                                       << op.frame.toHex(' ').toUpper();
            if (m_pollAwake) {
                m_port->write(op.frame);
                m_stepTimer->start(200);
            } else {
                pollStep();
            }
            break;
        }
        if (!m_pollQueue.isEmpty() && !m_pollQueue.first().write && m_pollQueue.first().chainRetried
            && !m_pollQueue.first().wakeRetried && m_port) {
            // The read sent again in the same wake got no answer either (the
            // tuner had gone to sleep, FlexWeb 2026-12-18 09:19): once more
            // after its FB and a fresh wake.
            Op& op = m_pollQueue.first();
            op.wakeRetried = true;
            op.sent = false;
            qCInfo(lcMfj998).noquote() << "MFJ-998:" << op.label << "- no answer, read again after a new wake";
            m_pollState = PollState::Gap;
            m_stepTimer->start(300);
            break;
        }
        if (!m_pollQueue.isEmpty() && m_pollQueue.first().write) {
            // No write is sent twice (a lost reply after the move would make
            // a second move): its read-back says what it did.
            const Op op = m_pollQueue.takeFirst();
            qCInfo(lcMfj998).noquote() << "MFJ-998:" << op.label << "- no reply (not sent again; read back instead)";
            if (op.seq) {
                m_seq.toggleNoReply = true;
            } else if (m_pollQueue.isEmpty() || !m_pollQueue.first().readback) {
                commandResult(op.label, QStringLiteral("sent, no reply - not sent again; there is no read-back for it"), false);
            } else {
                m_pollQueue.first().afterNoReply = true;
            }
            waitForSleep();
            break;
        }
        endPoll("no reply");
        break;
    case PollState::WaitSleep: {
        // No FB seen: carry on once the line has been quiet 250 ms (FB came
        // up to 167 ms after the last byte), at most 1 s after the reply.
        const qint64 now = m_clock.elapsed();
        const qint64 quiet = now - m_lastRxMs;
        if (quiet < 250 && now - m_sleepWaitStartMs < 1000) {
            m_stepTimer->start(int(250 - quiet));
            break;
        }
        pollStep();
        break;
    }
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
    ++m_sendGen;
    m_wakeTries = 0;
    m_pollState = PollState::Idle;
    m_pollQueue.clear();
    m_seq = SeqState();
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

// ---- BYPASS / RESTORE: the tuner's native toggle, 05 01 -----------------
// Captured 2026-12-18: 05 01 answered 05 01 00 00 (bypassed, flags 0C), a
// second 05 01 answered 05 01 01 00 (engaged, flags 1C) and brought back the
// unsaved match in use before (124 pF / 2.37 uH). Each operator press sends
// it once; nothing here sends it twice in a row or falls back to stepping
// relays. Both are receive only and run as one queue of reads and the
// toggle, chained in one wake; a read's value decides what follows
// (seqReply).

bool Mfj998Connection::seqActive() const
{
    for (const Op& op : m_pollQueue) {
        if (op.seq || op.write) {
            return true;
        }
    }
    return false;
}

QString Mfj998Connection::seqLabel(int seq)
{
    return seq == kSeqBypass ? QStringLiteral("bypass") : QStringLiteral("restore");
}

QString Mfj998Connection::lcText(int cPf, int lHund, int side)
{
    return QStringLiteral("C %1 pF, L %2 uH, %3 side")
        .arg(cPf)
        .arg(lHund / 100.0, 0, 'f', 2)
        .arg(side == 1 ? QStringLiteral("antenna") : side == 0 ? QStringLiteral("transmitter") : QStringLiteral("unknown"));
}

void Mfj998Connection::invalidateRestore(const QString& why)
{
    if (!m_snap.valid || !m_snap.eligible) {
        return;
    }
    m_snap.eligible = false;
    m_snap.blockedBy = why;
    qCInfo(lcMfj998).noquote() << "MFJ-998: RESTORE no longer available -" << why
                               << "- the bypass snapshot is kept for reference";
    publish();
}

Mfj998Connection::Op Mfj998Connection::seqRead(Mfj998::Query q, int seq, int stage, bool chain) const
{
    Op op = readOp(q);
    op.chain = chain;
    op.readback = true;  // endPoll reports it; RF stops it (pollStep)
    op.seq = seq;
    op.stage = stage;
    op.label = seqLabel(seq);
    return op;
}

Mfj998Connection::Op Mfj998Connection::seqWrite(Mfj998::Control c, int value, int seq, int stage) const
{
    QVector<Op> ops = controlOps(c, value, false);
    Op w = ops.isEmpty() ? Op() : ops.first();
    w.seq = seq;
    w.stage = stage;
    w.chain = true;  // in the same wake as the reads; never sent twice (pollTimeout)
    w.label = seqLabel(seq) + QStringLiteral(": ") + w.label;
    return w;
}

void Mfj998Connection::seqFail(const Op& op, const QString& why)
{
    for (int i = m_pollQueue.size() - 1; i >= 0; --i) {
        if (m_pollQueue[i].seq) {
            m_pollQueue.removeAt(i);
        }
    }
    m_seq = SeqState();
    commandResult(seqLabel(op.seq), why, false);
}

void Mfj998Connection::seqReply(const Op& op, int v)
{
    using Q = Mfj998::Query;
    using C = Mfj998::Control;
    if (v < 0) {
        seqFail(op, QStringLiteral("stopped: a read was not understood - nothing more sent"));
        return;
    }
    switch (op.query) {
    case Q::NetworkState: m_seq.net = v; break;
    case Q::Capacitance: m_seq.cPf = v; break;
    case Q::Inductance: m_seq.lHund = v; break;
    case Q::CSide: m_seq.side = v; break;
    case Q::Antenna: m_seq.antenna = v; break;
    default: break;
    }
    const QString toggleNote = m_seq.toggleNoReply ? QStringLiteral(" (the toggle got no reply; read back)") : QString();
    QVector<Op> next;
    if (op.seq == kSeqBypass) {
        if (op.stage == 5) {  // network, C, L, side and antenna read
            if (m_seq.net == 0) {
                seqFail(op, QStringLiteral("refused: the network already reads bypassed (10 43 00 00) - nothing sent; the snapshot is unchanged"));
                return;
            }
            // The snapshot. Not eligible until the bypass is verified.
            BypassSnapshot snap;
            snap.valid = true;
            snap.cPf = m_seq.cPf;
            snap.lHund = m_seq.lHund;
            snap.side = m_seq.side;
            snap.antenna = m_seq.antenna;
            snap.flags = m_tracker.status().flags;
            snap.atMs = m_clock.elapsed();
            snap.blockedBy = QStringLiteral("the bypass was not verified");
            m_snap = snap;
            qCInfo(lcMfj998).noquote() << "MFJ-998: bypass - snapshot" << lcText(snap.cPf, snap.lHund, snap.side)
                                       << QStringLiteral(", ANT %1, network engaged").arg(snap.antenna);
            next = { seqWrite(C::BypassToggle, 0, kSeqBypass, 6), seqRead(Q::NetworkState, kSeqBypass, 7, true),
                seqRead(Q::Capacitance, kSeqBypass, 8, true), seqRead(Q::Inductance, kSeqBypass, 9, true),
                seqRead(Q::CSide, kSeqBypass, 10, true) };
        } else if (op.stage == 10) {
            const QString now = lcText(m_seq.cPf, m_seq.lHund, m_seq.side);
            const QString snapText = QStringLiteral("snapshot %1, ANT %2").arg(lcText(m_snap.cPf, m_snap.lHund, m_snap.side)).arg(m_snap.antenna);
            const bool ok = m_seq.net == 0 && m_seq.cPf == 0 && m_seq.lHund == 0;
            if (ok) {
                m_snap.eligible = true;
                m_snap.blockedBy.clear();
                commandResult(seqLabel(op.seq), QStringLiteral("ok: bypassed (network reads bypassed, C 0 / L 0)%1; %2")
                    .arg(toggleNote, snapText), true);
            } else {
                commandResult(seqLabel(op.seq), QStringLiteral("not verified: network reads %1, %2%3 - RESTORE not offered; %4")
                    .arg(m_seq.net == 0 ? QStringLiteral("bypassed") : QStringLiteral("engaged"), now, toggleNote, snapText), false);
            }
            m_seq = SeqState();
        }
    } else if (op.seq == kSeqRestore) {
        if (op.stage == 2) {  // network and antenna read
            if (m_seq.net != 0) {
                invalidateRestore(QStringLiteral("the network was engaged since the bypass (memory recall or front panel)"));
                seqFail(op, QStringLiteral("refused: the network reads engaged - nothing sent; RESTORE is no longer available"));
                return;
            }
            if (m_seq.antenna != m_snap.antenna) {
                invalidateRestore(QStringLiteral("the antenna was changed since the bypass"));
                seqFail(op, QStringLiteral("refused: ANT %1 selected, the snapshot was taken on ANT %2 - nothing sent")
                    .arg(m_seq.antenna).arg(m_snap.antenna));
                return;
            }
            // One toggle per press: the snapshot cannot be used again.
            m_snap.eligible = false;
            m_snap.blockedBy = QStringLiteral("used by RESTORE");
            next = { seqWrite(C::BypassToggle, 0, kSeqRestore, 3), seqRead(Q::NetworkState, kSeqRestore, 4, true),
                seqRead(Q::Capacitance, kSeqRestore, 5, true), seqRead(Q::Inductance, kSeqRestore, 6, true),
                seqRead(Q::CSide, kSeqRestore, 7, true) };
        } else if (op.stage == 7) {
            const QString now = lcText(m_seq.cPf, m_seq.lHund, m_seq.side);
            const QString want = lcText(m_snap.cPf, m_snap.lHund, m_snap.side);
            const bool engaged = m_seq.net == 1;
            const bool match = m_seq.cPf == m_snap.cPf && m_seq.lHund == m_snap.lHund && m_seq.side == m_snap.side;
            if (engaged && match) {
                commandResult(seqLabel(op.seq), QStringLiteral("ok: engaged, %1 - matches the snapshot%2").arg(now, toggleNote), true);
            } else if (engaged) {
                commandResult(seqLabel(op.seq), QStringLiteral("engaged, but reads %1; the snapshot was %2 - not corrected%3")
                    .arg(now, want, toggleNote), false);
            } else {
                commandResult(seqLabel(op.seq), QStringLiteral("not verified: the network still reads bypassed%1 - not sent again")
                    .arg(toggleNote), false);
            }
            m_seq = SeqState();
        }
    }
    for (int i = 0; i < next.size(); ++i) {
        if (next[i].frame.isEmpty()) {
            seqFail(op, QStringLiteral("stopped: could not build the command"));
            return;
        }
        m_pollQueue.insert(i, next[i]);
    }
}

bool Mfj998Connection::requestBypass(QString* reason)
{
    auto refuse = [reason](const char* r) {
        if (reason) {
            *reason = QString::fromLatin1(r);
        }
        return false;
    };
    if (!m_controlAllowed) {
        return refuse("nocontrol");
    }
    if (!isOpen()) {
        return refuse("offline");
    }
    if (detectingBaud()) {
        return refuse("detecting");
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
    if (st.network == 0) {
        return refuse("alreadybypassed");
    }
    if (seqActive()) {
        return refuse("busy");
    }
    m_seq = SeqState();
    commandResult(seqLabel(kSeqBypass), QStringLiteral("sending"), true);
    using Q = Mfj998::Query;
    enqueue({ seqRead(Q::NetworkState, kSeqBypass, 1, true), seqRead(Q::Capacitance, kSeqBypass, 2, true),
        seqRead(Q::Inductance, kSeqBypass, 3, true), seqRead(Q::CSide, kSeqBypass, 4, true),
        seqRead(Q::Antenna, kSeqBypass, 5, true) });
    return true;
}

bool Mfj998Connection::requestRestore(QString* reason)
{
    auto refuse = [reason](const char* r) {
        if (reason) {
            *reason = QString::fromLatin1(r);
        }
        return false;
    };
    if (!m_controlAllowed) {
        return refuse("nocontrol");
    }
    if (!isOpen()) {
        return refuse("offline");
    }
    if (detectingBaud()) {
        return refuse("detecting");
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
    if (!m_snap.valid) {
        return refuse("nosnapshot");
    }
    if (!m_snap.eligible) {
        return refuse("restoreinvalid");
    }
    if (st.network == 1) {
        return refuse("notbypassed");
    }
    if (seqActive()) {
        return refuse("busy");
    }
    m_seq = SeqState();
    commandResult(seqLabel(kSeqRestore), QStringLiteral("sending"), true);
    enqueue({ seqRead(Mfj998::Query::NetworkState, kSeqRestore, 1, true),
        seqRead(Mfj998::Query::Antenna, kSeqRestore, 2, true) });
    return true;
}

void Mfj998Connection::setBaudRate(int baud)
{
    m_autoBaud = baud == 0;
    m_baud = m_autoBaud ? 0 : Mfj998::tunerBaud(baud);
    m_activeBaud = m_autoBaud ? (m_foundBaud ? m_foundBaud : 4800) : m_baud;
}

// ---- Automatic serial speed --------------------------------------------
// At each candidate speed only the wake byte 00 goes out (a single byte is
// no command: a frame needs FE FE, four bytes, a checksum and FD). Only a
// tuner at that speed answers a clean FA; then 11 15 must name the same
// speed (it read 04 00 at 57600, 2026-12-20), so an adapter's echo or
// noise is not taken for the tuner. Nothing received while searching goes
// to the tracker. AetherSDR never changes the tuner's speed.

void Mfj998Connection::startDetect()
{
    if (!isOpen() || !m_autoBaud || !m_readsEnabled) {
        return;
    }
    if (m_pollState != PollState::Idle) {
        endPoll(nullptr);
    }
    m_pollTimer->stop();
    m_periodicTimer->stop();
    m_detectQueue.clear();
    for (int b : { m_foundBaud, 4800, 9600, 57600, 19200, 38400 }) {
        if (b > 0 && !m_detectQueue.contains(b)) {
            m_detectQueue.append(b);
        }
    }
    qCInfo(lcMfj998).noquote() << "MFJ-998: finding the tuner's serial speed (wake byte only at each speed)";
    detectNext();
    publish();
}

void Mfj998Connection::setPortSpeed(int baud)
{
#ifdef HAVE_SERIALPORT
    if (auto* serial = qobject_cast<QSerialPort*>(m_port)) {
        serial->setBaudRate(baud);
    }
#endif
    m_activeBaud = baud;
}

void Mfj998Connection::detectNext()
{
    if (!isOpen()) {
        m_detect = DetectState::Off;
        return;
    }
    if (m_detectQueue.isEmpty()) {
        qCWarning(lcMfj998).noquote() << "MFJ-998: no answer at any serial speed (4800-57600) - is the tuner on and "
                                         "connected? Trying again in 30 s";
        m_lastError = QStringLiteral("no answer at any serial speed");
        m_detect = DetectState::Retry;
        m_detectTimer->start(30000);
        publish();
        return;
    }
    m_detectBaud = m_detectQueue.takeFirst();
    setPortSpeed(m_detectBaud);
    m_port->readAll();  // bytes from the previous speed
    m_decoder.reset();
    m_detectNoise = false;
    m_detect = DetectState::WaitFa;
    m_wakeSentMs = m_clock.elapsed();
    m_port->write(QByteArray(1, '\0'));
    m_detectTimer->start(200);
}

void Mfj998Connection::detectEvent(const Mfj998::Event& e)
{
    if (e.kind == Mfj998::EventKind::Stray || e.kind == Mfj998::EventKind::BadFrame) {
        // Noise: the wrong speed. An FA that came with it is not trusted,
        // and 11 15 is not sent at this speed.
        m_detectNoise = true;
        return;
    }
    if (m_detect == DetectState::WaitFa && e.kind == Mfj998::EventKind::Wake && !m_detectNoise) {
        m_detect = DetectState::WaitReply;
        m_detectTimer->stop();
        const int sinceWake = int(m_clock.elapsed() - m_wakeSentMs);
        const int delay = qMax(Mfj998::kFaToFrameMs, Mfj998::kWakeToFrameMs - sinceWake);
        const int baud = m_detectBaud;
        QTimer::singleShot(delay, Qt::PreciseTimer, this, [this, baud]() {
            if (m_detect != DetectState::WaitReply || m_detectBaud != baud || !m_port) {
                return;
            }
            if (m_detectNoise) {
                m_detect = DetectState::Pause;
                m_detectTimer->start(300);
                return;
            }
            m_port->write(Mfj998::queryCommand(Mfj998::Query::SerialSpeed));
            m_detectTimer->start(400);
        });
        return;
    }
    if (m_detect == DetectState::WaitReply && e.kind == Mfj998::EventKind::Frame
        && Mfj998::isReplyTo(e.bytes, Mfj998::Query::SerialSpeed)) {
        m_detectTimer->stop();
        const int reads = Mfj998::baudForIndex(Mfj998::replyValue(e.bytes, Mfj998::Query::SerialSpeed));
        if (reads != m_detectBaud) {
            qCInfo(lcMfj998).noquote() << QStringLiteral("MFJ-998: at %1 the reply to 11 15 was %2 - not taken")
                                              .arg(m_detectBaud)
                                              .arg(QString::fromLatin1(e.bytes.toHex(' ').toUpper()));
            m_detect = DetectState::Pause;
            m_detectTimer->start(300);
            return;
        }
        m_detect = DetectState::Off;
        m_foundBaud = m_detectBaud;
        m_noFaRounds = 0;
        m_lastError.clear();
        m_decoder.reset();
        qCInfo(lcMfj998).noquote() << QStringLiteral("MFJ-998: serial speed %1 found (FA, and 11 15 reads %2)")
                                          .arg(m_foundBaud)
                                          .arg(QString::fromLatin1(e.bytes.mid(4, 2).toHex(' ').toUpper()));
        publish();
        // Reads begin once the tuner is back asleep.
        schedulePoll(500);
        m_periodicTimer->start();
    }
}

void Mfj998Connection::detectTimeout()
{
    switch (m_detect) {
    case DetectState::WaitFa:
    case DetectState::WaitReply:
        qCDebug(lcMfj998).noquote() << "MFJ-998: no answer at" << m_detectBaud;
        // Let the tuner go back to sleep (FB ~0.1 s after its last byte).
        m_detect = DetectState::Pause;
        m_detectTimer->start(300);
        break;
    case DetectState::Pause: detectNext(); break;
    case DetectState::Retry: startDetect(); break;
    case DetectState::Off: break;
    }
}

void Mfj998Connection::setTelemetryPreference(int value)
{
    m_telemetryWant = Mfj998::isKnownTelemetry(value) ? value : -1;
    m_telemetryTries = 0;
    m_telemetryBlockLogged = false;
}

// The SWR (10 40) at most once a second while RF is on the line, right
// after a fresh power report: the tuner's own
// reading, not one worked out from forward and reflected. Not during a tune
// or a command, and only with fresh RF evidence (FA alone is not RF).
void Mfj998Connection::readSwrOnAir()
{
    const Mfj998::Status& st = m_tracker.status();
    const qint64 now = m_clock.elapsed();
    const bool rf = m_tunerPowerAtMs >= 0 && now - m_tunerPowerAtMs <= 1500 && m_tunerPowerW > 0.2;
    if (!isOpen() || !m_readsEnabled || !st.awake || st.tuning || !rf) {
        return;
    }
    if (m_pollState != PollState::Idle) {
        return;
    }
    Op op = readOp(Mfj998::Query::Swr);
    op.hot = true;
    op.airRead = true;
    enqueue({ op });
}

// On the air the tuner is awake and no wake byte went before a frame - and
// the first command of every transmission got no reply and was not carried
// out (2026-12-18 03:33:38 L up, 03:34:15 L up, 03:35:36 C down; every later
// one in the same transmission answered; the first tune request of a carrier
// too, 2026-12-17). So the frame goes as in receive: 00 first, the frame
// 30 ms later (it was 10 ms; the guided RF tests that answered 404 of 405
// reads used ~31 ms).
void Mfj998Connection::sendOnAir(const QByteArray& frame)
{
    if (!m_port) {
        return;
    }
    m_wakeSentMs = m_clock.elapsed();
    m_port->write(QByteArray(1, '\0'));
    QTimer::singleShot(Mfj998::kWakeToFrameMs, this, [this, frame]() {
        if (m_port) {
            m_port->write(frame);
        }
    });
}

void Mfj998Connection::sendChained()
{
    if (m_pollState != PollState::WaitReply || !m_port || m_pollQueue.isEmpty()) {
        return;
    }
    Op& op = m_pollQueue.first();
    op.sent = true;
    m_rfRecordLogged = false;
    if (op.write) {
        qCInfo(lcMfj998).noquote() << "MFJ-998:" << op.label << "-" << op.frame.toHex(' ').toUpper();
    }
    m_port->write(op.frame);
    // Read replies came in 30-60 ms; the toggle gets a write's full time, so
    // a late reply is not taken for a stray.
    m_stepTimer->start(op.write ? op.replyMs : 200);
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
    if (detectingBaud()) {
        return refuse("detecting");
    }
    if (!m_tracker.status().awake) {
        return refuse("norf");  // the tuner tunes only with RF
    }
    if (m_tracker.status().tuning) {
        return refuse("tuning");
    }
    // The on-air SWR read gives way to the operator's request.
    if (m_pollState != PollState::Idle && m_pollQueue.size() == 1 && m_pollQueue.first().airRead) {
        endPoll(nullptr);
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
    commandResult(QStringLiteral("tune"), QStringLiteral("sending"), true);
    sendOnAir(cmd);
    // Sent once. No "tune started" in 1.5 s: say so; the operator decides
    // whether to press again (a tune request is never repeated by itself).
    m_tuneAnswered = false;
    m_tunePending = true;
    QTimer::singleShot(1500, this, [this]() {
        if (!m_tunePending) {
            return;
        }
        m_tunePending = false;
        qCInfo(lcMfj998).noquote() << "MFJ-998: tune request not answered in 1.5 s - not sent again";
        commandResult(QStringLiteral("tune"), QStringLiteral("no answer in 1.5 s - not sent again; press TUNE again if no tune started"), false);
    });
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
    qCInfo(lcMfj998).noquote() << "MFJ-998 diag:" << (on ? "on" : "off");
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
        if (v.swrTenths >= 0) {
            j["swrRead"] = v.swrTenths / 10.0;  // the tuner's own SWR (10 40)
        }
        return j;
    };
    if (m_overOpen && m_over.n > 0) {
        o["over"] = overJson(m_over);
    }
    if (m_lastOverStats.n > 0) {
        o["overDone"] = overJson(m_lastOverStats);
    }
    if (m_snap.valid) {
        // What BYPASS read before its toggle (measured values, 10 41 / 10 42).
        QJsonObject m;
        m["cPf"] = m_snap.cPf;
        m["lUh"] = m_snap.lHund / 100.0;
        m["cSide"] = m_snap.side == 1 ? QStringLiteral("antenna") : QStringLiteral("transmitter");
        m["antenna"] = m_snap.antenna;
        m["flags"] = QString::number(m_snap.flags, 16).rightJustified(2, QLatin1Char('0')).toUpper();
        m["agoMs"] = double(m_clock.elapsed() - m_snap.atMs);
        m["restoreAvailable"] = m_snap.eligible;
        if (!m_snap.eligible) {
            m["blockedBy"] = m_snap.blockedBy;
        }
        o["bypassSnapshot"] = m;
    }
    o["telemetrySetting"] = m_telemetryWant < 0 ? 0 : (m_telemetryWant & 0xFF) * 100;  // 0 = as found
    o["baud"] = m_activeBaud;
    o["baudAuto"] = m_autoBaud;
    if (detectingBaud()) {
        o["detectingBaud"] = true;
    }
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
