#include "Mfj998Connection.h"

#include <QIODevice>
#include <QLoggingCategory>

#ifdef HAVE_SERIALPORT
#include <QSerialPort>
#endif
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <utility>

Q_LOGGING_CATEGORY(lcMfj998, "aether.mfj998", QtInfoMsg)

namespace AetherSDR {

namespace {

// An error reply (00 01 code) for the applet's message line; the log has the bytes.
QString refusalInWords(const QByteArray& f)
{
    switch (quint8(f[4])) {
    case 0x01:
    case 0x02: return QStringLiteral("the tuner does not know this command");
    case 0x03: return QStringLiteral("the tuner does not accept this value");
    case 0x05: return QStringLiteral("the tuner received it garbled");
    default: return QStringLiteral("the tuner reported an error");
    }
}

bool isFirmware(Mfj998::Query q)
{
    return q == Mfj998::Query::Firmware || q == Mfj998::Query::FirmwareBuild;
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
    m_recoverTimer = new QTimer(this);
    m_recoverTimer->setSingleShot(true);
    connect(m_recoverTimer, &QTimer::timeout, this, &Mfj998Connection::recoverState);
    m_noPowerTimer = new QTimer(this);
    m_noPowerTimer->setSingleShot(true);
    m_noPowerTimer->setInterval(kNoPowerMs);
    connect(m_noPowerTimer, &QTimer::timeout, this, [this]() {
        // Only for a tuner that answers its reads and is not known bypassed.
        const Mfj998::Status& st = m_tracker.status();
        if (!isOpen() || st.awake || m_overOpen || st.network != 1 || m_pollFailures > 0) {
            return;
        }
        m_noPower = true;
        qCInfo(lcMfj998).noquote() << "MFJ-998: the radio's TUNE carrier is on but the tuner reports no power";
        publish();
    });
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
        // While tuning, and while RF is on (the TUNE key goes dark when the
        // power reading goes stale).
        if (m_tracker.status().tuning || m_tracker.status().awake) {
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
    m_portName = portName.trimmed();
    if (!m_portName.isEmpty()) {
        tryOpen();
    }
}

void Mfj998Connection::close()
{
    // A reconnection: the tuner may have been changed meanwhile.
    invalidateRestore(QStringLiteral("the tuner was disconnected"));
    dropPendingCommand();
    m_tunePending = false;
    m_zeroAtMs = -1;
    m_lastRfMs = -1;
    m_lastFlags = -1;
    m_lcAirReadDueMs = -1;
    m_refreshOwed = false;
    m_verifyPending = false;  // a held state stays held until read
    m_reopenTimer->stop();
    m_pollTimer->stop();
    m_periodicTimer->stop();
    m_stepTimer->stop();
    m_overEndTimer->stop();
    m_noPowerTimer->stop();
    m_noPower = false;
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
    publish();
}

QString Mfj998Connection::description() const
{
    if (isOpen()) {
        return QStringLiteral("%1 (%2 8N1)").arg(m_portName).arg(Mfj998::kBaud);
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
    serial->setBaudRate(Mfj998::kBaud);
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
    // DTR and RTS on: some adapters and interface boxes take power or an
    // enable from them. The tuner itself has no flow control.
    serial->setDataTerminalReady(true);
    serial->setRequestToSend(true);
    qCInfo(lcMfj998).noquote() << "MFJ-998: listening on" << m_portName
                               << QStringLiteral("(%1 8N1, DTR and RTS on)").arg(Mfj998::kBaud);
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
            m_refreshOwed = false;
            m_decoder.reset();
            m_tracker.reset();
            m_tunePending = false;
            m_lcAirReadDueMs = -1;
            invalidateRestore(QStringLiteral("the tuner was disconnected"));
            dropPendingCommand();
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
    portOpened();
}

void Mfj998Connection::openDevice(QIODevice* device, const QString& name)
{
    close();
    m_portName = name;
    device->setParent(this);
    m_port = device;
    qCInfo(lcMfj998).noquote() << "MFJ-998: listening on" << m_portName << "(test device)";
    portOpened();
}

void Mfj998Connection::portOpened()
{
    m_lastError.clear();
    m_firmwareDone = false;
    m_firmware = m_firmwareBuild = -1;
    emit connected();
    connect(m_port, &QIODevice::readyRead, this, &Mfj998Connection::onReadyRead);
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
    if (m_decoder.pending() && (now - m_lastRxMs > kPartMs || !m_decoder.continues(data))) {
        // Part of a record or frame that never finished (a byte lost): it
        // would swallow the next FA or FB as its own bytes.
        qCDebug(lcMfj998).noquote() << "MFJ-998: unfinished bytes dropped after" << (now - m_lastRxMs) << "ms";
        m_decoder.reset();
    }
    m_lastRxMs = now;
    // A power report that came in two parts is as old as its first part.
    qint64 reportAt = m_decoder.pending() ? m_partAtMs : now;
    const QVector<Mfj998::Event> events = m_decoder.feed(data);
    if (m_decoder.pending() && (!events.isEmpty() || reportAt == now)) {
        m_partAtMs = now;
    }
    bool changed = false;
    for (const Mfj998::Event& e : events) {
        const qint64 at = std::exchange(reportAt, now);
        const Mfj998::Status before = m_tracker.status();
        m_tracker.apply(e, now);
        if (e.kind == Mfj998::EventKind::Sleep) {
            m_lastSleepMs = now;
        }
        changed = true;
        if (e.kind == Mfj998::EventKind::Record) {
            // The network (0x10), antenna (0x01), SEMI (0x20) or amplifier
            // relay (0x08) bit changed (front panel, InstantRecall, AUTO, or a
            // command of ours): read the tuner again once the line is quiet.
            // During a read pass or a command the refresh is owed and runs
            // when that work ends (schedulePoll), never lost.
            if (m_lastFlags >= 0 && ((e.flags ^ m_lastFlags) & 0x04)) {
                // AMP HELD follows bit 0x04 (undocumented, shown only): its changes are logged.
                qCInfo(lcMfj998).noquote() << QStringLiteral("MFJ-998: flags %1 -> %2 - amplifier bit %3")
                                                  .arg(m_lastFlags, 2, 16, QLatin1Char('0'))
                                                  .arg(e.flags, 2, 16, QLatin1Char('0'))
                                                  .arg((e.flags & 0x04) ? "set" : "clear (AMP HELD)");
            }
            if (m_lastFlags >= 0 && ((e.flags ^ m_lastFlags) & 0x39)) {
                qCInfo(lcMfj998).noquote() << QStringLiteral("MFJ-998: flags %1 -> %2 - reading the tuner again")
                                                  .arg(m_lastFlags, 2, 16, QLatin1Char('0'))
                                                  .arg(e.flags, 2, 16, QLatin1Char('0'));
                schedulePoll(500);
            }
            m_lastFlags = e.flags;
        }
        if (e.kind == Mfj998::EventKind::Record) {
            // Every report counts, the key-down one too: power in it is RF. One that
            // cannot be read is not evidence of an idle line.
            const double w = Mfj998::watts(e.fwd);
            if (w < 0) {
                m_zeroAtMs = -1;
            } else if (w > 0.2) {
                m_lastRfMs = now;
            } else {
                m_zeroAtMs = at;
            }
        }
        // The key-down record (first after FA) carries the previous over's
        // measurement: it is not part of this over's peak or average.
        if (e.kind == Mfj998::EventKind::Record && m_tracker.status().awake
            && !m_tracker.status().keydownRecord) {
            const double fw = Mfj998::watts(e.fwd);
            if (fw < 0) {
                // Not BCD: the power is not known, not zero.
                m_tunerPowerAtMs = -1;
            } else {
                m_tunerPowerW = fw;
                m_tunerPowerAtMs = at;
                if (fw >= kHotMaxWatts) {
                    m_highPowerAtMs = now;
                }
            }
            if (fw < 0) {
                // The tuner's state is not known: RESTORE ends.
                invalidateRestore(QStringLiteral("a power report that could not be read"));
            }
            if (fw > 0.2) {
                // RF alone does not end RESTORE; AUTO's tune does, by its 06 frame or
                // the network engaging (below).
                // The on-air SWR read goes right after a report, at most once a
                // second, so it is answered before the next one.
                if (m_lcAirReadDueMs >= 0 && now >= m_lcAirReadDueMs) {
                    QTimer::singleShot(0, this, [this]() {
                        readOnAir({ Mfj998::Query::Capacitance, Mfj998::Query::Inductance, Mfj998::Query::CSide, Mfj998::Query::Swr });
                    });
                } else if (m_swrReadAtMs < 0 || now - m_swrReadAtMs >= 1000) {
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
                m_tracker.markTuneEarlier();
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
                // The tuner also sends a no-power record in a read: only one that
                // shows power is RF.
                const bool power = !(Mfj998::watts(e.fwd) <= 0.2 && e.ref == 0);
                // With RF a record comes every 100-200 ms: one log line per command.
                if (power && !m_rfRecordLogged) {
                    qCInfo(lcMfj998).noquote() << "MFJ-998: record during a command"
                                               << e.bytes.toHex(' ').toUpper() << "- RF";
                    m_rfRecordLogged = true;
                }
                if (power && !m_pollQueue.isEmpty() && m_pollQueue.first().hot) {
                    // On the air: only an L / C step stops at 20 W or more (a
                    // read and STORE move no relay).
                    const double fw = Mfj998::watts(e.fwd);
                    if (relayMove(m_pollQueue.first()) && (fw < 0 || fw >= kHotMaxWatts)) {
                        endPoll(fw < 0 ? "power report not readable" : "20 W or more on the line");
                    }
                } else if (power) {
                    endPoll("RF on the line");
                }
            } else if (e.kind == K::Wake && m_pollState == PollState::WaitWake) {
                m_wakeTries = 0;
                // The frame goes 30-80 ms after the wake byte and at least 5 ms after
                // FA. A later one is not sent: the tuner may be going back to sleep.
                m_pollState = PollState::WaitReply;
                m_stepTimer->stop();
                const int sinceWake = int(m_clock.elapsed() - m_wakeSentMs);
                const int delay = qMax(Mfj998::kFaToFrameMs, Mfj998::kWakeToFrameMs - sinceWake);
                const quint32 gen = m_sendGen;
                QTimer::singleShot(delay, Qt::PreciseTimer, this, [this, gen]() { sendInWindow(gen); });
            } else if (e.kind == K::Frame && !m_pollQueue.isEmpty() && e.bytes.size() == 8
                && (m_pollState == PollState::WaitReply
                    // A read's reply that came after its 850 ms (or after
                    // FB) while the read waits for its next wake: taken - a
                    // read changes nothing, and it is that read's answer.
                    || (m_pollQueue.first().retries > 0 && !m_pollQueue.first().sent && !m_pollQueue.first().write
                        && Mfj998::isReplyTo(e.bytes, m_pollQueue.first().query)))
                // A read's reply (11 80 is answered 11 80 / 81 / 82) or an
                // error; anything at all after a write.
                // A tune frame (06, AUTO's own start) is never a write's
                // reply: it ends the command below as "a tune started".
                && ((m_pollQueue.first().write && quint8(e.bytes[2]) != 0x06)
                    || Mfj998::isReplyTo(e.bytes, m_pollQueue.first().query))) {
                m_stepTimer->stop();
                const Op op = m_pollQueue.takeFirst();
                const bool refused = quint8(e.bytes[2]) == 0x00 && quint8(e.bytes[3]) == 0x01;
                const bool garbled = refused && quint8(e.bytes[4]) == 0x05;  // not an answer: asked again later
                if (op.write) {
                    qCInfo(lcMfj998).noquote() << "MFJ-998:" << op.label << "reply"
                                               << e.bytes.toHex(' ').toUpper() << Mfj998::frameName(e.bytes);
                    if (op.seq && quint8(e.bytes[2]) == 0x05 && quint8(e.bytes[3]) == 0x01) {
                        m_seq.toggleReply = quint8(e.bytes[4]);
                    }
                    if (refused) {
                        endVerify();  // refused: not carried out
                    }
                    if (refused && op.seq) {
                        seqFail(op, QStringLiteral("refused: ") + refusalInWords(e.bytes));
                    } else if (refused) {
                        // Error = not executed: drop its read-back.
                        if (!m_pollQueue.isEmpty() && m_pollQueue.first().readback) {
                            m_pollQueue.removeFirst();
                        }
                        commandResult(op.label, QStringLiteral("refused: ") + refusalInWords(e.bytes), false);
                    } else if (!op.seq && (m_pollQueue.isEmpty() || !m_pollQueue.first().readback)) {
                        commandResult(op.label, QStringLiteral("done"), true);
                    }
                } else if (refused && op.seq) {
                    seqFail(op, QStringLiteral("read refused: ") + refusalInWords(e.bytes));
                } else if (op.seq) {
                    seqReply(op, Mfj998::replyValue(e.bytes, op.query));
                } else if (isFirmware(op.query) && !garbled) {
                    if (refused) {
                        m_pollQueue.removeIf([](const Op& o) { return isFirmware(o.query) && !o.write; });
                    } else {
                        (op.query == Mfj998::Query::Firmware ? m_firmware : m_firmwareBuild) = Mfj998::replyValue(e.bytes, op.query);
                    }
                    if (refused || op.query == Mfj998::Query::FirmwareBuild) {
                        logFirmware();
                    }
                } else if (refused) {
                    qCInfo(lcMfj998).noquote() << "MFJ-998: read refused -" << Mfj998::frameName(e.bytes);
                    if (op.readback) {
                        commandResult(op.label, QStringLiteral("read-back refused: ") + refusalInWords(e.bytes), false);
                    }
                } else if (op.readback) {
                    const int v = Mfj998::replyValue(e.bytes, op.query);
                    if (v >= 0) {
                        endVerify();
                    }
                    auto show = [&op](int x) {
                        return op.query == Mfj998::Query::Inductance ? QStringLiteral("%1 uH").arg(x / 100.0, 0, 'f', 2)
                            : op.query == Mfj998::Query::Capacitance ? QStringLiteral("%1 pF").arg(x)
                            : op.query == Mfj998::Query::AmpRelay    ? QString(x ? "on" : "off")
                            : op.query == Mfj998::Query::StickyTune  ? QString(x ? "on" : "off")
                            : op.query == Mfj998::Query::TuningMode  ? QString(x == 1 ? "SEMI" : x == 0 ? "AUTO" : "unknown")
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
                        // Changed: carried out, only the reply is missing. Not sent again.
                        commandResult(op.label, QStringLiteral("carried out (reply lost): %1%2").arg(was, now), true);
                    } else if (op.expect >= 0) {
                        commandResult(op.label, (v == op.expect ? QStringLiteral("ok: ") : QStringLiteral("asked %1, reads ").arg(show(op.expect))) + was + now, v == op.expect);
                    } else {
                        commandResult(op.label, (v == op.before ? QStringLiteral("no change: ") : QStringLiteral("ok: ")) + was + now,
                            v >= 0 && v != op.before);
                    }
                }
                if (!m_unknownWhy.isEmpty() && !op.write && !refused && op.query == m_verifyQuery
                    && Mfj998::replyValue(e.bytes, op.query) >= 0) {
                    m_unknownWhy.clear();
                    m_recoverTimer->stop();
                    // C, L, the side and the antenna read again in this round.
                    for (Mfj998::Query q : { Mfj998::Query::Capacitance, Mfj998::Query::Inductance,
                             Mfj998::Query::CSide, Mfj998::Query::Antenna }) {
                        m_pollQueue.append(readOp(q));
                    }
                    commandResult(m_verifyLabel, QStringLiteral("the tuner was read again - keys available"), true);
                }
                if (refused && !op.write && !op.readback && !op.airRead && (garbled || !isFirmware(op.query))) {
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
                } else if (op.chain && !m_pollQueue.isEmpty() && m_pollQueue.first().chain
                    && m_pollQueue.first().retries == 0 && m_pollAwake) {
                    // Next frame of the chain, 5 ms after this reply, in the
                    // same wake (a read that missed once gets a wake of its own).
                    m_pollState = PollState::WaitReply;
                    m_stepTimer->stop();
                    m_lastReplyMs = m_clock.elapsed();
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
                // Let it settle before the next wake: 300 ms between background reads,
                // 50 ms before an operator's command or its read-back.
                // Nothing left: end at once, so the next FA is taken as a key-down.
                if (m_pollQueue.isEmpty()) {
                    endPoll(nullptr);
                } else {
                    m_pollState = PollState::Gap;
                    const Op& next = m_pollQueue.first();
                    m_stepTimer->start(next.seq || next.write || next.readback ? kAfterSleepMs : 300);
                }
            } else if (e.kind == K::Frame || e.kind == K::BadFrame || e.kind == K::Stray) {
                qCInfo(lcMfj998).noquote() << "MFJ-998: unexpected during a command:"
                                           << e.bytes.toHex(' ').toUpper() << Mfj998::frameName(e.bytes);
                const bool tune = e.kind == K::Frame && e.bytes.size() == 8 && quint8(e.bytes[2]) == 0x06;
                if (m_pollState == PollState::WaitWake && e.kind != K::Frame) {
                    // Bytes that are no frame while waiting for FA (the tail
                    // of a power record, line noise): FA may still come. Only
                    // a frame ends the round.
                } else if (m_pollState == PollState::WaitWake || e.kind == K::Frame) {
                    endPoll(tune ? "a tune started" : "unexpected bytes");
                }
            }
        } else if (e.kind == Mfj998::EventKind::Sleep && before.awake && m_readsEnabled) {
            // An over, a tune or a front-panel key ended: L / C may have moved.
            // The read stops by itself if RF comes back.
            schedulePoll(500);
        }
        if (e.kind == Mfj998::EventKind::Frame && e.bytes.size() == 8 && quint8(e.bytes[2]) == 0x06) {
            m_tuneAnswered = true;  // tune started / finished
            const bool refusedTune = quint8(e.bytes[3]) == 0x01 && quint8(e.bytes[4]) >= 0x80;
            if (!refusedTune) {
                // A tune (ours, AUTO's or the front panel's) sets a new match.
                invalidateRestore(QStringLiteral("a tune since the bypass"));
                // "matches the snapshot" is no longer true. A failure or a
                // RESTORE still under way keeps its message.
                if (m_lastCommand.value("what").toString() == seqLabel(kSeqRestore) && m_lastCommand.value("ok").toBool()
                    && m_lastCommand.value("result").toString() != QLatin1String("sending")) {
                    m_lastCommand = QJsonObject();
                }
            }
            if (m_tunePending && quint8(e.bytes[3]) == 0x01) {
                m_tunePending = false;
                m_tracker.markTuneByHost();  // the start answers our own TUNE
                commandResult(QStringLiteral("tune"), refusedTune ? QStringLiteral("refused by the tuner")
                                                                  : QStringLiteral("ok: tune started"),
                    !refusedTune);
            }
        }
        {
            // The network changed: an SWR reading before this is not of the
            // setting in the tuner now.
            const Mfj998::Status& st = m_tracker.status();
            if (st.capPf != before.capPf || st.indUh != before.indUh || st.cSide != before.cSide
                || st.cSteps != before.cSteps || st.lSteps != before.lSteps
                || st.network != before.network || st.antennaSel != before.antennaSel
                || st.tuning != before.tuning || st.tunesCompleted != before.tunesCompleted
                || (st.flagsKnown && before.flagsKnown && ((st.flags ^ before.flags) & 0x11))) {
                m_networkChangedMs = m_clock.elapsed();
            }
            if (st.tunesCompleted != before.tunesCompleted || (before.network == 0 && st.network == 1)) {
                m_matchSinceMs = now;
            }
            // A tune that ended with RF still on: C, L and the side are read
            // once, on this carrier. RF going off drops it (the read after
            // every over follows), and so does another tune.
            if (st.tunesCompleted != before.tunesCompleted) {
                m_lcAirReadDueMs = now + kLcAfterTuneMs;
            } else if (st.tuning || !st.awake) {
                m_lcAirReadDueMs = -1;
            }
        }
        if (m_overOpen && m_tracker.status().swrAtMs != before.swrAtMs) {
            m_over.swrTenths = m_tracker.status().swrTenths;
            m_overSwrAtMs = m_clock.elapsed();
        }
        if (m_snap.eligible) {
            const Mfj998::Status& st = m_tracker.status();
            // Engaged by anything but RESTORE (a memory recall, the front
            // panel): what RESTORE would bring back is not the snapshot.
            if ((st.network == 1 && st.networkAtMs != before.networkAtMs)
                || (st.capPf > 0 && st.lcAtMs != before.lcAtMs) || (st.indUh > 0 && st.lcAtMs != before.lcAtMs)) {
                invalidateRestore(QStringLiteral("the network was engaged since the bypass (a settings write, a memory recall or the front panel)"));
            }
            // The network bit (0x10): any settings write sent from bypass engages
            // the network. RESTORE ends when a record or read shows it, not when
            // the write is sent.
            if (e.kind == Mfj998::EventKind::Record && (e.flags & 0x10)) {
                invalidateRestore(QStringLiteral("the network was engaged since the bypass"));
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
            const bool swrChanged = st.swrTenths != before.swrTenths;
            if (st.stickyTune != before.stickyTune) {
                qCInfo(lcMfj998).noquote() << QStringLiteral("MFJ-998: StickyTune reads %1%2").arg(st.stickyTune ? "on" : "off",
                    before.stickyTune < 0 ? "" : before.stickyTune ? " (was on)" : " (was off)");
            }
            if (!lcFrame || lcChanged || swrChanged || Mfj998::isOutOfRange(e.bytes) || Mfj998::isNotice(e.bytes)) {
                qCInfo(lcMfj998).noquote() << "MFJ-998:" << e.bytes.toHex(' ').toUpper()
                                           << (name.isEmpty() ? QStringLiteral("(unknown frame)") : name);
            }
        } else if (e.kind == Mfj998::EventKind::BadFrame || e.kind == Mfj998::EventKind::Stray) {
            // Info, not debug: an answer this code does not know must reach the log.
            qCInfo(lcMfj998).noquote() << "MFJ-998: unexpected bytes" << e.bytes.toHex(' ').toUpper()
                                       << (e.kind == Mfj998::EventKind::BadFrame ? "(bad frame)" : "(stray)");
        }
    }
    if ((m_tracker.status().tuning || m_tracker.status().awake) && !m_tickTimer->isActive()) {
        m_tickTimer->start();
    }
    if (m_noPower && (m_tracker.status().awake || m_tracker.status().network == 0)) {
        m_noPower = false;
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
    if (!m_readsEnabled) {
        return;
    }
    if (m_pollState != PollState::Idle) {
        m_refreshOwed = true;  // endPoll runs it; several become one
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
    if (st.awake || st.tuning || m_transmitting || m_tunePending || quiet < 400) {
        schedulePoll(1000);  // try again when it is quiet
        return;
    }
    m_pollQueue = { readOp(Mfj998::Query::Capacitance), readOp(Mfj998::Query::Inductance),
        readOp(Mfj998::Query::NetworkState), readOp(Mfj998::Query::CSteps), readOp(Mfj998::Query::LSteps),
        readOp(Mfj998::Query::CSide), readOp(Mfj998::Query::Antenna), readOp(Mfj998::Query::AmpRelay),
        readOp(Mfj998::Query::TuningMode), readOp(Mfj998::Query::StickyTune), readOp(Mfj998::Query::Frequency),
        readOp(Mfj998::Query::AutoStatus) };
    if (!m_firmwareDone) {
        m_pollQueue.append(readOp(Mfj998::Query::Firmware));
        m_pollQueue.append(readOp(Mfj998::Query::FirmwareBuild));
    }
    m_tracker.setPolling(true);
    pollStep();
}

void Mfj998Connection::logFirmware()
{
    m_firmwareDone = true;
    QString v = QStringLiteral("not known (no answer)");
    if (m_firmware >= 0) {
        v = QStringLiteral("%1").arg(m_firmware, 4, 10, QLatin1Char('0'));
        if (m_firmwareBuild >= 0) {
            v += QStringLiteral(".%1.%2").arg(m_firmwareBuild / 100, 2, 10, QLatin1Char('0')).arg(m_firmwareBuild % 100, 2, 10, QLatin1Char('0'));
        }
    }
    qCInfo(lcMfj998).noquote() << "MFJ-998: firmware" << v;
    // Read with 11 16 earlier in the same round; never written.
    const int rep = m_tracker.status().autoStatus;
    if (rep >= 0) {
        const int ms = (rep & 0xFF) * 100;
        qCInfo(lcMfj998).noquote() << QStringLiteral("MFJ-998: power-report setting %1 %2 - %3")
                                          .arg(rep >> 8, 2, 16, QLatin1Char('0')).arg(rep & 0xFF, 2, 16, QLatin1Char('0'))
                                          .arg(ms ? QStringLiteral("every %1 ms").arg(ms) : QStringLiteral("not at intervals"));
    }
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
    // The tuner's own forward power, if reported within kHotPowerFreshMs.
    // No other device is read.
    const qint64 now = m_clock.elapsed();
    *w = 0;
    if (m_tunerPowerAtMs >= 0 && now - m_tunerPowerAtMs <= kHotPowerFreshMs) {
        *w = std::max(0.0, m_tunerPowerW);
        return true;
    }
    return false;
}

const char* Mfj998Connection::carrierCheck() const
{
    double w = 0;
    if (!powerNow(&w)) {
        return "powerunknown";
    }
    if (w >= kHotMaxWatts
        || (m_highPowerAtMs >= 0 && m_clock.elapsed() - m_highPowerAtMs <= kPeakWindowMs)) {
        return "power";
    }
    return "";
}

void Mfj998Connection::endOver()
{
    m_swrReadAtMs = -1;
    // One line per over: the tuner's readings (key-down record left out).
    if (m_overOpen && m_over.n > 0) {
        qCInfo(lcMfj998).noquote() << QStringLiteral("MFJ-998: over %1 s - tuner %2 readings, avg %3 W, max %4 W, max ref %5 W")
                                          .arg((m_overLastMs - m_over.startMs) / 1000.0, 0, 'f', 1)
                                          .arg(m_over.n)
                                          .arg(m_over.sum / m_over.n, 0, 'f', 1)
                                          .arg(m_over.max, 0, 'f', 1)
                                          .arg(m_over.refMax, 0, 'f', 1);
    }
    if (m_overOpen && m_over.n > 0) {
        m_lastOverStats = m_over;
    }
    m_over = OverStats();
    m_overSwrAtMs = -1;
    m_overOpen = false;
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
    if (m_tunePending) {
        return refuse("busy");  // the tune request has not been answered yet
    }
    // On the air only the matching network may be trimmed, and only at low
    // power: the relays switch under RF (manual, Manual Tuning: "less than 20
    // watts"). Store moves no relay: any power, with or without RF. Antenna,
    // amp relay and mode stay receive-only.
    if (c == Mfj998::Control::BypassToggle) {
        return refuse("range");  // requestBypass / requestRestore only
    }
    const bool lc = c == Mfj998::Control::CUp || c == Mfj998::Control::CDown
        || c == Mfj998::Control::LUp || c == Mfj998::Control::LDown;
    if (lc) {
        value = 1;  // one step a press
    }
    const bool store = c == Mfj998::Control::StoreMemory;
    const bool hot = m_transmitting || st.awake;
    if (store) {
        // As the front panel's TUNE + C-DN + L-DN: the tuner itself applies the
        // manual's "Settings with SWR greater than 3.0 will not be stored".
        // Refused here only when that is known: on the air, a tuner SWR reading
        // over 3.0 on this carrier, taken after the network last changed.
        if (hot && m_overOpen && !st.tuning && m_over.swrTenths > kStoreMaxSwrTenths
            && m_overSwrAtMs > m_networkChangedMs) {
            return refuse("swrhigh");
        }
        // The tuner stores a bypass (C 0 / L 0) as a match, over a good memory (#8030).
        if (st.capPf < 0 || st.indUh < 0) {
            return refuse("lcunknown");
        }
        if (storeWouldSaveBypass()) {
            return refuse("storebypass");
        }
    } else if (hot) {
        if (!lc) {
            return refuse(m_transmitting ? "transmitting" : "rf");
        }
        // RFC #8030 condition 1: on the air only during the radio's own TUNE
        // carrier, never on SSB, CW or any other transmission.
        if (!m_radioTune || !m_transmitting) {
            return refuse("notunecarrier");
        }
        if (const char* why = carrierCheck(); *why) {
            return refuse(why);
        }
    }
    // Manual: the Amplifier Bypass Control "MUST be used when implementing
    // Auto-Tune". Never AUTO with it off, either way round, and never on a
    // guess: both settings must have been read.
    if (c == Mfj998::Control::AmpRelay && value == 0) {
        if (st.tuningMode < 0) {
            return refuse("modeunknown");
        }
        if (Mfj998::tuningModeNow(st) != 1 || st.tuningMode != 1) {
            return refuse("ampoffauto");  // SEMI first
        }
    }
    // StickyTune starts a tune at key-down, in AUTO and SEMI: the same rule.
    const bool stickyOn = c == Mfj998::Control::StickyTune && value == 1;
    if (stickyOn || (c == Mfj998::Control::TuningMode && value == 0)) {
        if (st.ampRelay < 0) {
            return refuse("ampunknown");
        }
        if (Mfj998::ampRelayOff(st)) {
            return refuse(stickyOn ? "stickyampoff" : "autoampoff");
        }
    }
    if (!m_unknownWhy.isEmpty()) {
        return refuse("stateunknown");  // a command's result is not known yet
    }
    if (seqActive()) {
        return refuse("busy");
    }
    for (const Op& op : m_pollQueue) {
        if (op.write) {
            return refuse("busy");
        }
    }
    dropAirReads();
    QVector<Op> ops = controlOps(c, value, hot);
    if (ops.isEmpty()) {
        return refuse("range");
    }
    commandResult(ops.first().label, QStringLiteral("sending"), true);
    enqueue(ops);
    return true;
}

QString Mfj998Connection::controlLabel(Mfj998::Control c, int value)
{
    const QString n = value > 1 ? QStringLiteral(" %1 steps").arg(value) : QString();
    switch (c) {
    case Mfj998::Control::CUp: return QStringLiteral("C up") + n;
    case Mfj998::Control::CDown: return QStringLiteral("C down") + n;
    case Mfj998::Control::LUp: return QStringLiteral("L up") + n;
    case Mfj998::Control::LDown: return QStringLiteral("L down") + n;
    case Mfj998::Control::CSideToggle: return QStringLiteral("capacitor side toggle");
    case Mfj998::Control::BypassToggle: return QStringLiteral("bypass toggle");
    case Mfj998::Control::Antenna: return QStringLiteral("antenna %1").arg(value);
    case Mfj998::Control::AmpRelay: return QStringLiteral("amp relay %1").arg(value ? "on" : "off");
    case Mfj998::Control::TuningMode: return QStringLiteral("tuning mode %1").arg(value ? "semi-auto" : "auto");
    case Mfj998::Control::StickyTune: return QStringLiteral("StickyTune %1").arg(value ? "on" : "off");
    case Mfj998::Control::StoreMemory: return QStringLiteral("store memory");
    }
    return QString();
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
    // In receive the relays may take longer (an L reply can take 3 s).
    w.replyMs = !hot && (w.fn == 0x02 || w.fn == 0x03 || w.fn == 0x05) ? 3000 : 600;
    w.label = controlLabel(c, value);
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
            : q == Mfj998::Query::StickyTune       ? st.stickyTune
                                                   : st.tuningMode;
        ops.append(r);
    }
    if (c == Mfj998::Control::AmpRelay) {
        // Manual: toggling the Amplifier Bypass Control disables StickyTune.
        Op s = readOp(Mfj998::Query::StickyTune);
        s.chain = true;
        ops.append(s);
    }
    if (w.fn == 0x21 && !hot) {
        // Any settings write can take the tuner out of bypass: read the network
        // after it. RESTORE ends if it reads engaged.
        Op n = readOp(Mfj998::Query::NetworkState);
        n.chain = true;
        ops.append(n);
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
    if (label != QLatin1String("store memory")) {
        // A step, a toggle, a tune or a settings write: the network may
        // have moved before any read shows it.
        m_networkChangedMs = m_clock.elapsed();
    }
    if (result != QLatin1String("sending")) {
        qCInfo(lcMfj998).noquote() << "MFJ-998:" << label << "-" << result;
    }
    publish();
}

void Mfj998Connection::reportRefusal(const QString& what, const QString& reason)
{
    qCInfo(lcMfj998).noquote() << "MFJ-998:" << what << "refused -" << reason;
    emit refused(reason);
}

void Mfj998Connection::dropPendingCommand()
{
    if (m_lastCommand.value("result").toString() == QLatin1String("sending")) {
        commandResult(m_lastCommand.value("what").toString(),
            QStringLiteral("stopped: the tuner was disconnected before its result was known"), false);
    }
}

bool Mfj998Connection::storeWouldSaveBypass() const
{
    const Mfj998::Status& st = m_tracker.status();
    if (st.network == 0) {
        return true;
    }
    const bool zero = st.capPf == 0 && st.indUh < 0.005;
    return zero && !(st.network == 1 && st.lcAtMs < m_matchSinceMs);
}

void Mfj998Connection::pollStep()
{
    const bool awake = m_tracker.status().awake;
    // On-air reads go only with RF, and never during a tune (reads pause
    // while the tuner tunes).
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
        if (relayMove(m_pollQueue.first()) && !m_radioTune) {
            endPoll("the radio's TUNE carrier is off");
            return;
        }
        if (relayMove(m_pollQueue.first()) && powerNow(&w) && w >= kHotMaxWatts) {
            endPoll("20 W or more on the line");
            return;
        }
        if (awake) {
            // The tuner is awake with RF: 00, then the frame 30 ms later
            // (sendInWindow checks the power again first). Its FA, if any,
            // is not a new over.
            m_pollState = PollState::WaitReply;
            m_wakeSentMs = m_clock.elapsed();
            m_port->write(QByteArray(1, '\0'));
            const quint32 gen = m_sendGen;
            QTimer::singleShot(Mfj998::kWakeToFrameMs, Qt::PreciseTimer, this, [this, gen]() { sendInWindow(gen); });
            return;
        }
    } else if (m_transmitting || awake) {
        endPoll("transmitting / RF on the line");
        return;
    }
    // Not straight after the tuner's FB: a wake byte that meets the tuner
    // going to sleep gets no FA.
    const qint64 sinceSleep = m_clock.elapsed() - m_lastSleepMs;
    if (m_lastSleepMs >= 0 && sinceSleep < kAfterSleepMs) {
        m_pollState = PollState::Gap;
        m_stepTimer->start(int(kAfterSleepMs - sinceSleep));
        return;
    }
    // The decoder is not reset: a power record's tail may still be arriving.
    m_pollState = PollState::WaitWake;
    m_pollAwake = false;
    m_wakeSentMs = m_clock.elapsed();
    m_port->write(QByteArray(1, '\0'));
    m_stepTimer->start(Mfj998::kFaWaitMs);
}

// Bytes still coming in: the last byte under kQuietMs ago, or part of a
// frame or record held by the decoder (a part that stopped arriving 30 ms
// ago is not waited for).
bool Mfj998Connection::lineBusy() const
{
    const qint64 quiet = m_clock.elapsed() - m_lastRxMs;
    return quiet < kQuietMs || (m_decoder.pending() && quiet < 30);
}

// The head op's frame, 30-80 ms after its wake byte and never while bytes are
// arriving. On the air an L / C step goes only with fresh power under 20 W
// (power can rise in those 30 ms). A frame that cannot go by 80 ms is not
// sent: the op gets a fresh wake.
void Mfj998Connection::sendInWindow(quint32 gen)
{
    if (gen != m_sendGen || m_pollState != PollState::WaitReply || !m_port || m_pollQueue.isEmpty()) {
        return;
    }
    Op& op = m_pollQueue.first();
    const qint64 sinceWake = m_clock.elapsed() - m_wakeSentMs;
    if (lineBusy() && sinceWake + 2 <= Mfj998::kFrameLatestMs) {
        QTimer::singleShot(2, Qt::PreciseTimer, this, [this, gen]() { sendInWindow(gen); });
        return;
    }
    if (sinceWake > Mfj998::kFrameLatestMs || lineBusy()) {
        ++m_sendGen;
        if (++op.windowMisses >= kWindowMisses) {
            endPoll(sinceWake > Mfj998::kFrameLatestMs ? "the program was too busy to send it in time"
                                                       : "the line never went quiet after the wake");
            return;
        }
        qCInfo(lcMfj998).noquote() << QStringLiteral("MFJ-998: %1 - not sent (%2 ms after the wake%3) - waking again")
                                          .arg(opName(op))
                                          .arg(sinceWake)
                                          .arg(lineBusy() ? QStringLiteral(", bytes arriving") : QString());
        m_pollState = PollState::Gap;
        m_stepTimer->start(op.hot ? Mfj998::kFaToFrameMs : kAfterSleepMs);
        return;
    }
    if (op.hot) {
        if (m_tracker.status().tuning) {
            endPoll("the tuner is tuning");
            return;
        }
        if (relayMove(op)) {
            if (!m_radioTune) {
                endPoll("the radio's TUNE carrier is off");
                return;
            }
            if (const char* why = carrierCheck(); *why) {
                endPoll(qstrcmp(why, "powerunknown") == 0 ? "power on the line not known" : "20 W or more on the line");
                return;
            }
        }
    }
    switch (idleGate()) {
    case Gate::Rf: endPoll("RF reported by the tuner in the last 1.2 s"); return;
    case Gate::Stale: endPoll("no fresh 0 W report from the tuner"); return;
    case Gate::Ok:
    case Gate::Refresh: break;  // the head is now the 10 43 read
    }
    Op& head = m_pollQueue.first();
    if (head.write && head.fn == 0x30 && storeWouldSaveBypass()) {
        endPoll("the network is bypassed");
        return;
    }
    head.sent = true;
    noteSent(head);
    m_rfRecordLogged = false;
    if (head.airRead) {
        // SWR goes once a second while keyed: the debug log only.
        qCDebug(lcMfj998).noquote() << "MFJ-998:" << opName(head) << "(on the air) -" << head.frame.toHex(' ').toUpper();
    } else if (head.write || head.hot) {
        qCInfo(lcMfj998).noquote() << "MFJ-998:" << opName(head)
                                   << (head.hot ? (head.write ? "(on the air) -" : "read-back (on the air) -") : "-")
                                   << head.frame.toHex(' ').toUpper();
    }
    m_port->write(head.frame);
    m_stepTimer->start(replyWaitMs(head));
}

// How long the op waits for its reply: longer for the relay-stepping writes.
int Mfj998Connection::replyWaitMs(const Op& op)
{
    return op.write ? qMax(op.replyMs, Mfj998::kReplyMs) : Mfj998::kReplyMs;
}

// The op's name for the log: its label, or for a background read the
// query's frame name.
QString Mfj998Connection::opName(const Op& op)
{
    return op.label.isEmpty() ? QStringLiteral("read %1").arg(QString::fromLatin1(op.frame.mid(2, 2).toHex(' ').toUpper())) : op.label;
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
        // No FA in 350 ms (or FB came instead): a wake byte changes nothing
        // on the tuner, so wake once more after a pause.
        if (++m_wakeTries < 2 || (m_verifyPending && m_clock.elapsed() - m_verifySentMs < kVerifyMs)) {
            // (A command's read-back keeps waking for up to kVerifyMs.)
            qCInfo(lcMfj998).noquote() << "MFJ-998: no FA after the wake byte - waking again";
            ++m_sendGen;
            m_pollState = PollState::Gap;
            m_stepTimer->start(kAfterSleepMs);
        } else {
            endPoll("the tuner did not wake up");
        }
        break;
    case PollState::WaitReply:
        if (!m_pollQueue.isEmpty() && m_pollQueue.first().airRead) {
            // Not sent again on the air: SWR is read every second, C / L after the over.
            qCDebug(lcMfj998).noquote() << "MFJ-998:" << opName(m_pollQueue.first()) << "(on the air) - no reply";
            m_pollQueue.removeFirst();
            dropAirReads();
            if (m_pollQueue.isEmpty()) {
                endPoll(nullptr);
            } else {
                pollStep();  // a command pressed meanwhile still goes
            }
            break;
        }
        if (!m_pollQueue.isEmpty() && !m_pollQueue.first().write && m_port
            && (m_pollQueue.first().retries < kReadRetries
                // The read-back of a command that may have changed the
                // tuner: again until it answers, for up to kVerifyMs.
                || (m_verifyPending && m_pollQueue.first().readback && m_clock.elapsed() - m_verifySentMs < kVerifyMs))) {
            // A read with no reply in 850 ms: again, at most twice, each after the
            // tuner's FB and a wake of its own. A read is safe to send again; a
            // write never is.
            Op& op = m_pollQueue.first();
            ++op.retries;
            op.sent = false;
            op.windowMisses = 0;
            qCInfo(lcMfj998).noquote() << "MFJ-998:" << opName(op)
                                       << (m_pollAwake ? QStringLiteral("- no reply in %1 ms").arg(Mfj998::kReplyMs)
                                                       : QStringLiteral("- the tuner went to sleep before it replied"))
                                       << QStringLiteral("- read again after a new wake (%1)").arg(op.retries);
            ++m_sendGen;
            waitForSleep();
            break;
        }
        if (!m_pollQueue.isEmpty() && m_pollQueue.first().write) {
            // No write is sent twice (a lost reply after the move would make
            // a second move): its read-back says what it did.
            const Op op = m_pollQueue.takeFirst();
            qCInfo(lcMfj998).noquote() << "MFJ-998:" << opName(op) << "- no reply (not sent again; read back instead)";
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
        if (!m_pollQueue.isEmpty() && isFirmware(m_pollQueue.first().query)) {
            logFirmware();
            m_pollQueue.removeIf([](const Op& o) { return isFirmware(o.query) && !o.write; });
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
    if (m_verifyPending) {
        // A command went out and its read-back never answered.
        stateUnknown(why ? QString::fromLatin1(why) : QStringLiteral("its read-back did not answer"));
    }
    m_stepTimer->stop();
    ++m_sendGen;
    m_wakeTries = 0;
    m_pollState = PollState::Idle;
    m_pollQueue.clear();
    m_seq = SeqState();
    m_tracker.setPolling(false);
    if (m_refreshOwed) {
        // Asked for while this work was on the line: one full read, after
        // the usual half second and only when the line is quiet (startPoll).
        m_refreshOwed = false;
        if (isOpen()) {
            qCInfo(lcMfj998).noquote() << "MFJ-998: reading the tuner again (asked for while busy)";
            schedulePoll(500);
        }
    }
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

// BYPASS / RESTORE with the tuner's own toggle, 05 01: bypassed -> engaged
// brings back the match in use before, stored or not. Sent once per operator
// press, receive only, as one queue of reads and the toggle in one wake; a
// read's value decides what follows (seqReply).
// docs/architecture/mfj998-tuner-design.md section 6.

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

void Mfj998Connection::beginVerify(const Op& write)
{
    // The read-back that follows it in the queue says what it did; a
    // command with none (STORE) is not waited for.
    for (int i = 1; i < m_pollQueue.size(); ++i) {
        const Op& r = m_pollQueue[i];
        if (r.write) {
            break;
        }
        if (r.readback && (r.seq == write.seq)) {
            m_verifyPending = true;
            m_verifySentMs = m_clock.elapsed();
            m_verifyQuery = write.seq ? Mfj998::Query::NetworkState : r.query;
            m_verifyToggle = write.seq != 0;
            m_verifyLabel = write.label;
            return;
        }
    }
}

void Mfj998Connection::endVerify()
{
    m_verifyPending = false;
}

void Mfj998Connection::stateUnknown(const QString& why)
{
    m_verifyPending = false;
    m_unknownWhy = why;
    qCInfo(lcMfj998).noquote() << "MFJ-998:" << m_verifyLabel << "- result not known (" + why
            + ") - keys held until the tuner is read again; nothing is sent again";
    if (m_verifyToggle) {
        invalidateRestore(QStringLiteral("the bypass toggle's result is not known"));
    }
    m_lastCommand = QJsonObject();
    m_lastCommand["what"] = m_verifyLabel;
    m_lastCommand["result"] = QStringLiteral("tuner state unknown - reading");
    m_lastCommand["ok"] = false;
    m_lastCommand["atMs"] = double(m_clock.elapsed());
    m_recoverTimer->start(kRecoverEveryMs);
}

// While the keys are held: the setting the command changed is read every
// kRecoverEveryMs (only when the line is idle); its answer frees them.
void Mfj998Connection::recoverState()
{
    if (m_unknownWhy.isEmpty()) {
        return;
    }
    const Mfj998::Status& st = m_tracker.status();
    if (isOpen() && m_pollState == PollState::Idle && !st.awake && !st.tuning && !m_transmitting) {
        Op r = readOp(m_verifyQuery);
        r.chain = false;
        enqueue({ r });
    }
    m_recoverTimer->start(kRecoverEveryMs);
}

// For a command in receive (an on-air L / C step or STORE has its own carrier
// checks): no RF report in the last 1.2 s and a 0 W report under 1.5 s old.
// Past 0.9 s, 10 43 reads go first, each with its own wake, until a report
// comes (up to 2 s, 8 reads).
Mfj998Connection::Gate Mfj998Connection::idleGate()
{
    Op& op = m_pollQueue.first();
    if (!op.write || op.hot) {
        return Gate::Ok;
    }
    const qint64 now = m_clock.elapsed();
    if (m_lastRfMs >= 0 && now - m_lastRfMs < kIdleNoRfMs) {
        qCInfo(lcMfj998).noquote() << "MFJ-998:" << opName(op) << QStringLiteral("- not sent: RF reported %1 ms ago").arg(now - m_lastRfMs);
        return Gate::Rf;
    }
    const qint64 age = m_zeroAtMs < 0 ? -1 : now - m_zeroAtMs;
    if (age >= 0 && age <= kZeroRefreshMs) {
        return Gate::Ok;
    }
    if (op.zeroCheckStartMs < 0) {
        op.zeroCheckStartMs = now;
    }
    if (op.zeroRefreshes < kZeroRefreshes && now - op.zeroCheckStartMs < kZeroCheckMs) {
        ++op.zeroRefreshes;
        // A wake of its own: a report comes after a wake or a reply, not
        // during a chain of reads already under way.
        Op r = readOp(Mfj998::Query::NetworkState);
        r.chain = false;
        if (op.zeroRefreshes == 1) {
            qCInfo(lcMfj998).noquote() << "MFJ-998:" << opName(op)
                                       << QStringLiteral("- 0 W report %1; reading the network until a fresh one comes")
                                              .arg(age < 0 ? QStringLiteral("missing") : QStringLiteral("%1 ms old").arg(age));
        }
        m_pollQueue.insert(0, r);
        return Gate::Refresh;
    }
    if (age >= 0 && age <= kZeroFreshMs) {
        return Gate::Ok;
    }
    qCInfo(lcMfj998).noquote() << "MFJ-998:" << opName(op)
                               << QStringLiteral("- not sent: no 0 W report from the tuner after %1 network reads").arg(op.zeroRefreshes);
    return Gate::Stale;
}

// A frame is going out. Only RESTORE's toggle uses the snapshot up: a RESTORE
// stopped earlier keeps it available.
void Mfj998Connection::noteSent(const Op& op)
{
    if (op.write && !op.hot) {
        beginVerify(op);
    }
    if (op.write && op.seq == kSeqRestore && m_snap.valid) {
        m_snap.eligible = false;
        m_snap.blockedBy = QStringLiteral("used by RESTORE");
    }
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
    if (op.query == Q::NetworkState && ((op.seq == kSeqBypass && op.stage >= 7) || (op.seq == kSeqRestore && op.stage >= 4))) {
        endVerify();  // the network after the toggle: what it did is known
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
                seqFail(op, QStringLiteral("refused: the network already reads bypassed - nothing sent; the snapshot is unchanged"));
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
            qCInfo(lcMfj998).noquote() << "MFJ-998: bypass - snapshot"
                                       << lcText(snap.cPf, snap.lHund, snap.side)
                                              + QStringLiteral(", ANT %1, network engaged").arg(snap.antenna);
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
                invalidateRestore(QStringLiteral("the network was engaged since the bypass (a settings write, a memory recall or the front panel)"));
                seqFail(op, QStringLiteral("refused: the network reads engaged - nothing sent; RESTORE is no longer available"));
                return;
            }
            if (m_seq.antenna != m_snap.antenna) {
                invalidateRestore(QStringLiteral("the antenna was changed since the bypass"));
                seqFail(op, QStringLiteral("refused: ANT %1 selected, the snapshot was taken on ANT %2 - nothing sent")
                    .arg(m_seq.antenna).arg(m_snap.antenna));
                return;
            }
            // The snapshot is used up when the toggle goes (noteSent).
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
    const Mfj998::Status& st = m_tracker.status();
    if (st.tuning) {
        return refuse("tuning");
    }
    if (m_tunePending) {
        return refuse("busy");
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
    if (!m_unknownWhy.isEmpty()) {
        return refuse("stateunknown");  // a command's result is not known yet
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
    const Mfj998::Status& st = m_tracker.status();
    if (st.tuning) {
        return refuse("tuning");
    }
    if (m_tunePending) {
        return refuse("busy");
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
    if (!m_unknownWhy.isEmpty()) {
        return refuse("stateunknown");  // a command's result is not known yet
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

// The SWR (10 40) at most once a second while RF is on the line, right
// after a fresh power report: the tuner's own
// reading, not one worked out from forward and reflected. Not during a tune
// or a command, and only with fresh RF evidence (FA alone is not RF).
void Mfj998Connection::readSwrOnAir()
{
    readOnAir({ Mfj998::Query::Swr });
}

void Mfj998Connection::dropAirReads()
{
    const bool inFlight = m_pollState == PollState::WaitReply;
    for (int i = m_pollQueue.size() - 1; i >= (inFlight ? 1 : 0); --i) {
        if (m_pollQueue.at(i).airRead) {
            m_pollQueue.removeAt(i);
        }
    }
}

void Mfj998Connection::readOnAir(const QVector<Mfj998::Query>& queries)
{
    const Mfj998::Status& st = m_tracker.status();
    const qint64 now = m_clock.elapsed();
    const bool rf = m_tunerPowerAtMs >= 0 && now - m_tunerPowerAtMs <= 1500 && m_tunerPowerW > 0.2;
    if (!isOpen() || !m_readsEnabled || !st.awake || st.tuning || m_tunePending || !rf) {
        return;
    }
    if (m_pollState != PollState::Idle) {
        return;
    }
    QVector<Op> ops;
    for (Mfj998::Query q : queries) {
        Op op = readOp(q);
        op.hot = true;
        op.airRead = true;
        op.label = q == Mfj998::Query::Swr ? QStringLiteral("SWR read") : QStringLiteral("read after the tune");
        ops.append(op);
    }
    if (queries.first() != Mfj998::Query::Swr) {
        m_lcAirReadDueMs = -1;
        m_swrReadAtMs = now;
    }
    enqueue(ops);
}

// On the air the tuner is awake, but without a 00 first the first frame of a
// transmission is lost. So the frame goes as in receive: 30 ms after a 00.
void Mfj998Connection::sendOnAir(const QByteArray& frame)
{
    if (!m_port) {
        return;
    }
    m_wakeSentMs = m_clock.elapsed();
    m_port->write(QByteArray(1, '\0'));
    QTimer::singleShot(Mfj998::kWakeToFrameMs, Qt::PreciseTimer, this, [this, frame]() { sendTuneFrame(frame); });
}

// The tune request, 30-80 ms after its 00 and not while a power record is
// arriving. Past 80 ms it is not sent: the operator presses TUNE again (it
// is a command, never resent on its own).
void Mfj998Connection::sendTuneFrame(const QByteArray& frame)
{
    if (!m_port || !m_tunePending) {
        return;
    }
    const qint64 sinceWake = m_clock.elapsed() - m_wakeSentMs;
    if (lineBusy() && sinceWake + 2 <= Mfj998::kFrameLatestMs) {
        QTimer::singleShot(2, Qt::PreciseTimer, this, [this, frame]() { sendTuneFrame(frame); });
        return;
    }
    if (sinceWake > Mfj998::kFrameLatestMs || lineBusy()) {
        m_tunePending = false;
        qCInfo(lcMfj998).noquote() << QStringLiteral("MFJ-998: tune request not sent (%1 ms after the wake) - press TUNE again").arg(sinceWake);
        commandResult(QStringLiteral("tune"), QStringLiteral("not sent: the program was too busy to send it in time - press TUNE again"), false);
        return;
    }
    if (!m_radioTune) {
        m_tunePending = false;
        commandResult(QStringLiteral("tune"), QStringLiteral("not sent: the radio's TUNE carrier is off"), false);
        return;
    }
    m_port->write(frame);
}

void Mfj998Connection::sendChained()
{
    if (m_pollState != PollState::WaitReply || !m_port || m_pollQueue.isEmpty()) {
        return;
    }
    Op& op = m_pollQueue.first();
    if (lineBusy()) {
        // Bytes still arriving after the reply: not sent over them. A short
        // wait; past it the op gets a wake of its own.
        const quint32 gen = m_sendGen;
        if (m_clock.elapsed() - m_lastReplyMs + 2 <= kChainQuietMaxMs) {
            QTimer::singleShot(2, Qt::PreciseTimer, this, [this, gen]() {
                if (gen == m_sendGen) {
                    sendChained();
                }
            });
            return;
        }
        ++m_sendGen;
        op.chain = false;
        waitForSleep();
        return;
    }
    switch (idleGate()) {
    case Gate::Rf: endPoll("RF reported by the tuner in the last 1.2 s"); return;
    case Gate::Stale: endPoll("no fresh 0 W report from the tuner"); return;
    case Gate::Ok:
    case Gate::Refresh: break;  // the head is now the 10 43 read
    }
    Op& head = m_pollQueue.first();
    if (head.write && head.fn == 0x30 && storeWouldSaveBypass()) {
        endPoll("the network is bypassed");
        return;
    }
    head.sent = true;
    noteSent(head);
    m_rfRecordLogged = false;
    if (head.write) {
        qCInfo(lcMfj998).noquote() << "MFJ-998:" << opName(head) << "-" << head.frame.toHex(' ').toUpper();
    }
    m_port->write(head.frame);
    m_stepTimer->start(replyWaitMs(head));
}

// "" when the MFJ-998 manual's conditions for TUNE hold; else the reason.
// The applet lights the TUNE key by it.
const char* Mfj998Connection::tuneReadiness() const
{
    if (!m_tuneAllowed) {
        return "disabled";
    }
    if (!isOpen()) {
        return "offline";
    }
    const Mfj998::Status& st = m_tracker.status();
    if (!st.awake) {
        return "norf";  // the tuner tunes only with RF
    }
    if (st.tuning) {
        return "tuning";
    }
    if (!m_radioTune) {
        return "tuneradio";  // MOX, SSB, CW ...: only the radio's TUNE carrier
    }
    // Manual: "keyed first with at least five watts", at most "100 watts with
    // foldback" while tuning, and "any in-line amplifier must be bypassed":
    // the tuner's Amplifier Bypass Control does that when it is on.
    double w = 0;
    if (!powerNow(&w)) {
        return "powerunknown";
    }
    if (w < kTuneMinWatts) {
        return "tunelow";
    }
    if (w > kTuneMaxWatts) {
        return "tunehigh";
    }
    // Manual: tune on "a carrier of 5-30 watts CW, FM or AM". A carrier: two
    // power reports or more on this over and no 0 W report in the last
    // kPeakWindowMs (SSB voice sends 0 W reports between words).
    if (m_over.n < 2 || (m_zeroAtMs >= 0 && m_clock.elapsed() - m_zeroAtMs <= kPeakWindowMs)) {
        return "notsteady";
    }
    if (st.ampRelay < 0) {
        return "ampunknown";
    }
    if (Mfj998::ampRelayOff(st)) {
        return "ampbypassoff";
    }
    return "";
}

bool Mfj998Connection::requestTune(QString* reason)
{
    auto refuse = [reason](const char* r) { if (reason){ *reason = QString::fromLatin1(r);
} return false; };
    if (const char* why = tuneReadiness(); *why) {
        return refuse(why);
    }
    if (!m_unknownWhy.isEmpty()) {
        return refuse("stateunknown");
    }
    // On-air reads give way to the operator's request.
    if (m_pollState != PollState::Idle && !m_pollQueue.isEmpty()
        && std::all_of(m_pollQueue.cbegin(), m_pollQueue.cend(), [](const Op& op) { return op.airRead; })) {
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

void Mfj998Connection::setRadioTune(bool on)
{
    if (m_radioTune == on) {
        return;
    }
    m_radioTune = on;
    watchCarrier();
    publish();
}

void Mfj998Connection::setTransmitting(bool on)
{
    m_transmitting = on;
    watchCarrier();
}

void Mfj998Connection::watchCarrier()
{
    if (!m_radioTune || !m_transmitting) {
        m_noPowerTimer->stop();
    } else if (!m_noPowerTimer->isActive()) {
        m_noPowerTimer->start();
    }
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
    o["baud"] = Mfj998::kBaud;
    o["radioTune"] = m_radioTune;
    o["noPower"] = m_noPower;
    o["connected"] = isOpen();
    if (!m_unknownWhy.isEmpty()) {
        o["stateUnknown"] = m_unknownWhy;  // keys held until the tuner is read again
    }
    o["description"] = description();
    o["port"] = m_portName;
    o["tuneAllowed"] = m_tuneAllowed;
    o["tuneReady"] = QString::fromLatin1(tuneReadiness());  // "" = the manual's TUNE conditions hold
    // STORE would be refused whatever the power: the applet dims its key.
    if (const Mfj998::Status& st = m_tracker.status(); st.capPf < 0 || st.indUh < 0) {
        o["storeBlocked"] = QStringLiteral("lcunknown");
    } else if (storeWouldSaveBypass()) {
        o["storeBlocked"] = QStringLiteral("storebypass");
    }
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
