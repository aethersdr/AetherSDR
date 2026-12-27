// Mfj998Connection against a scripted MFJ-998 on an injected QIODevice (no
// socket or pty), at the tuner's real timing: asleep it answers only a 00; on the
// air a frame is taken only after a 00; replies come 35 ms after the frame; FB
// ~100 ms after the last byte with no RF. Runs in real time (about four minutes).

#include "core/Mfj998Connection.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QIODevice>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>

#include <cstdio>
#include <functional>
#include <memory>
#include <utility>

using namespace AetherSDR;
using C = Mfj998::Control;

namespace {

int g_failed = 0;
QString g_messageWithBytes;  // a message for the operator that shows protocol bytes

void report(const char* what, bool ok, const QString& detail = QString())
{
    std::printf("[%s] %s%s%s\n", ok ? " OK " : "FAIL", what, detail.isEmpty() ? "" : " - ",
                qPrintable(detail));
    if (!ok) {
        g_failed = 1;
    }
}

void waitMs(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

bool waitFor(const std::function<bool()>& cond, int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    while (!cond()) {
        if (t.elapsed() > timeoutMs) {
            return false;
        }
        waitMs(20);
    }
    return true;
}

QByteArray bcd(int v)
{
    QByteArray b(2, '\0');
    b[0] = char(((v / 1000) << 4) | ((v / 100) % 10));
    b[1] = char((((v / 10) % 10) << 4) | (v % 10));
    return b;
}

int unbcd(quint8 hi, quint8 lo)
{
    return (hi >> 4) * 1000 + (hi & 15) * 100 + (lo >> 4) * 10 + (lo & 15);
}

QByteArray frame(quint8 a, quint8 b, quint8 c, quint8 d)
{
    QByteArray f;
    f.append(char(0xFE)).append(char(0xFE)).append(char(a)).append(char(b)).append(char(c)).append(char(d));
    f.append(char(-(a + b + c + d) & 0xFF)).append(char(0xFD));
    return f;
}

QByteArray frame(quint8 a, quint8 b, const QByteArray& x)
{
    return frame(a, b, quint8(x[0]), quint8(x[1]));
}

class FakeTuner : public QIODevice {
public:
    // 12 C steps = 186 pF, 9 L steps = 0.85 uH, transmitter side, ANT 1,
    // amplifier relay on, AUTO, network engaged.
    int cSteps = 12, lSteps = 9, side = 0, ant = 0, relay = 1, mode = 0, sticky = 1;
    bool net = true;
    bool held = false;
    int heldC = 0, heldL = 0, heldSide = 0;
    bool awake = false, rf = false, pre00 = false;
    int rfTenths = 95;    // power on the air, tenths of a watt
    int swrTenths = 12;   // SWR on the air
    bool records = true;  // power records while RF is on
    QSet<quint8> muteNext;  // carried out, reply lost (once per function)
    int muteRead = -1;      // this read (function << 8 | selector) gets no reply, once
    int deafAfter = -1;     // carried out, then nothing answered for 6 s (once)
    qint64 deafUntil = -1;  // answers nothing until then
    bool knowsFirmware = true;
    int splitMs = 0;        // the second half of every frame and record is this late
    QList<QByteArray> frames;

    FakeTuner()
    {
        m_clock.start();
        m_sleep.setSingleShot(true);
        m_sleep.setInterval(100);
        QObject::connect(&m_sleep, &QTimer::timeout, [this]() {
            if (awake && !rf) {
                awake = false;
                out(QByteArray(1, char(0xFB)), 0);
            }
        });
        m_records.setInterval(200);
        QObject::connect(&m_records, &QTimer::timeout, [this]() {
            if (rf && records) {
                out(record(rfTenths), 0);
            }
        });
        open(QIODevice::ReadWrite);
    }

    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return m_out.size() + QIODevice::bytesAvailable(); }

    int count(quint8 fn, int sub = -1) const
    {
        int n = 0;
        for (const QByteArray& f : frames) {
            if (quint8(f[2]) == fn && (sub < 0 || quint8(f[3]) == sub)) {
                ++n;
            }
        }
        return n;
    }

    bool engaged() const { return net && (cSteps || lSteps); }
    quint8 flags() const { return quint8((engaged() ? 0x10 : 0) | (relay ? 0x0C : 0) | (ant ? 1 : 0) | (mode ? 0x20 : 0)); }

    QByteArray record(int fwdTenths) const
    {
        QByteArray r(1, char(0xFF));
        r += bcd(fwdTenths);
        r += bcd(0);
        r += char(flags());
        return r;
    }

    // The transmitter keyed (or unkeyed) at the tuner's input.
    void setRf(bool on, int tenths = 95)
    {
        rfTenths = tenths;
        if (on && !rf) {
            rf = true;
            awake = true;
            out(QByteArray(1, char(0xFA)) + record(0), 0);
            m_records.start();
        } else if (!on && rf) {
            rf = false;
            m_records.stop();
            out(record(0), 0);
            m_sleep.start();
        }
    }

    // One power record now (SSB: a 0 W report between words).
    void sendRecord(int tenths) { out(record(tenths), 0); }
    void sendBytes(const QByteArray& bytes) { out(bytes, 0); }

    // AUTO starts a tune by itself and keeps tuning until finishTune().
    void startAutoTune() { out(frame(0x06, 0x01, 0x01, 0x00), 0); }
    void finishTune() { out(frame(0x06, 0x00, 0x00, 0x10), 0); }

protected:
    qint64 readData(char* data, qint64 max) override
    {
        const qint64 n = qMin<qint64>(max, m_out.size());
        memcpy(data, m_out.constData(), size_t(n));
        m_out.remove(0, int(n));
        return n;
    }

    qint64 writeData(const char* data, qint64 len) override
    {
        for (qint64 i = 0; i < len; ++i) {
            take(quint8(data[i]));
        }
        return len;
    }

private:
    void out(const QByteArray& bytes, int delayMs)
    {
        QTimer::singleShot(delayMs, this, [this, bytes]() { arrive(bytes); });
    }

    void arrive(const QByteArray& bytes)
    {
        if (m_holding) {
            m_queue.append(bytes);  // the line keeps its order
            return;
        }
        const int first = splitMs > 0 && bytes.size() > 1 ? bytes.size() / 2 : int(bytes.size());
        deliver(bytes.left(first));
        if (first < bytes.size()) {
            m_holding = true;
            QTimer::singleShot(splitMs, this, [this, rest = bytes.mid(first)]() {
                m_holding = false;
                deliver(rest);
                const QList<QByteArray> queue = std::exchange(m_queue, {});
                for (const QByteArray& b : queue) {
                    arrive(b);
                }
            });
        }
    }

    void deliver(const QByteArray& bytes)
    {
        m_out += bytes;
        emit readyRead();
        if (awake && !rf) {
            m_sleep.start();
        }
    }

    void take(quint8 b)
    {
        if (deafUntil >= 0 && m_clock.elapsed() < deafUntil) {
            return;
        }
        if (!awake && b == 0) {
            awake = true;
            m_buf.clear();
            out(QByteArray(1, char(0xFA)) + record(0), 4);
            return;
        }
        if (awake && rf && b == 0 && m_buf.isEmpty()) {
            pre00 = true;
            out(QByteArray(1, char(0xFA)), 2);
            return;
        }
        if (awake && !rf) {
            m_sleep.start();
        }
        m_buf.append(char(b));
        if (m_buf.size() >= 8 && b == 0xFD) {
            const QByteArray f = m_buf.right(8);
            int sum = 0;
            for (int k = 2; k < 7; ++k) {
                sum += quint8(f[k]);
            }
            if (quint8(f[0]) == 0xFE && quint8(f[1]) == 0xFE && (sum & 0xFF) == 0) {
                m_buf.clear();
                onFrame(f);
            }
        }
    }

    void unbypass()
    {
        if (!net && held) {
            cSteps = heldC;
            lSteps = heldL;
            side = heldSide;
            net = true;
        }
    }

    void onFrame(const QByteArray& f)
    {
        frames.append(f);
        if (!awake) {
            return;
        }
        if (rf && !pre00) {
            return;  // on the air a frame needs a 00 first
        }
        pre00 = false;
        const quint8 b1 = quint8(f[2]), b2 = quint8(f[3]), x0 = quint8(f[4]), x1 = quint8(f[5]);
        QByteArray rep;
        if (b1 == 0x10 && b2 == 0x40) {
            rep = frame(0x10, 0x40, bcd(rf ? swrTenths : 10));
        } else if (b1 == 0x10 && (b2 == 0x10 || b2 == 0x11) && knowsFirmware) {
            rep = b2 == 0x10 ? frame(0x10, 0x10, 0x12, 0x08) : frame(0x10, 0x11, 0x02, 0x01);
        } else if (b1 == 0x10 && b2 == 0x41) {
            rep = frame(0x10, 0x41, bcd(int(cSteps * 15.5)));
        } else if (b1 == 0x10 && b2 == 0x42) {
            rep = frame(0x10, 0x42, bcd(int(lSteps * 9.5)));
        } else if (b1 == 0x10 && b2 == 0x43) {
            rep = frame(0x10, 0x43, engaged() ? 1 : 0, 0);
        } else if (b1 == 0x11 && b2 == 0x00) {
            rep = frame(0x11, 0x00, bcd(cSteps));
        } else if (b1 == 0x11 && b2 == 0x01) {
            rep = frame(0x11, 0x01, bcd(lSteps));
        } else if (b1 == 0x11 && b2 == 0x02) {
            rep = frame(0x11, 0x02, quint8(side), 0);
        } else if (b1 == 0x11 && b2 == 0x05) {
            rep = frame(0x11, 0x05, quint8(sticky), 0);
        } else if (b1 == 0x11 && b2 == 0x80) {
            rep = frame(0x11, 0x81, 0x42, 0x25);
        } else if (b1 == 0x11 && b2 == 0x16) {
            rep = frame(0x11, 0x16, 0, 0);
        } else if (b1 == 0x11 && (b2 == 0x03 || b2 == 0x06 || b2 == 0x14)) {
            rep = frame(0x11, b2, quint8(b2 == 0x03 ? ant : b2 == 0x06 ? relay : mode), 0);
        } else if ((b1 == 0x02 || b1 == 0x03) && b2 <= 1) {
            int& v = b1 == 0x02 ? cSteps : lSteps;
            v = qBound(0, v + (b2 == 0 ? 1 : -1) * unbcd(x0, x1), 255);
            net = true;
            rep = frame(b1, b2, bcd(v));
        } else if (b1 == 0x04 && b2 == 0x00) {
            side ^= 1;
            rep = frame(0x04, 0x00, quint8(side), 0);
        } else if (b1 == 0x05 && b2 == 0x01 && x0 == 0 && x1 == 0) {
            if (engaged()) {
                held = true;
                heldC = cSteps;
                heldL = lSteps;
                heldSide = side;
                cSteps = lSteps = 0;
                net = false;
                rep = frame(0x05, 0x01, 0, 0);
            } else {
                unbypass();
                net = true;
                rep = frame(0x05, 0x01, 1, 0);
            }
        } else if (b1 == 0x21 && (b2 == 0x03 || b2 == 0x05 || b2 == 0x06 || b2 == 0x14)) {
            unbypass();
            (b2 == 0x03 ? ant : b2 == 0x05 ? sticky : b2 == 0x06 ? relay : mode) = x0;
            if (b2 == 0x06) {
                sticky = 0;  // manual: the amp relay toggle disables StickyTune
            }
            rep = f;
        } else if (b1 == 0x30) {
            rep = f;
        } else if (b1 == 0x06 && b2 == 0x01) {
            rep = rf ? frame(0x06, 0x01, 0, 0) : frame(0x06, 0x01, 0x80, 0);
        } else {
            rep = frame(0x00, 0x01, 1, 0);
        }
        if (muteRead == (b1 << 8 | b2)) {
            muteRead = -1;
            return;
        }
        if (muteNext.remove(b1)) {
            return;  // carried out, the reply lost
        }
        if (deafAfter == b1) {
            deafAfter = -1;
            deafUntil = m_clock.elapsed() + 6000;
            return;
        }
        out(rep, b1 == 0x06 ? 350 : 35);  // 06 01 is answered after ~350 ms
    }

    QByteArray m_out;
    QList<QByteArray> m_queue;
    bool m_holding = false;
    QByteArray m_buf;
    QTimer m_sleep;
    QTimer m_records;
    QElapsedTimer m_clock;
};

struct Rig {
    std::unique_ptr<Mfj998Connection> conn = std::make_unique<Mfj998Connection>();
    FakeTuner* tuner = new FakeTuner;  // owned by the connection

    explicit Rig(bool control = true)
    {
        conn->setReadsEnabled(true);
        conn->setControlAllowed(control);
        conn->setTuneAllowed(true);
        QObject::connect(conn.get(), &Mfj998Connection::statusChanged, conn.get(), [](const QJsonObject& s) {
            const QString text = s.value("lastCommand").toObject().value("result").toString();
            static const QRegularExpression bytes(QStringLiteral("\\b[0-9A-F]{2} [0-9A-F]{2}\\b|\\bF[AB]\\b"));
            if (text.contains(bytes)) {
                g_messageWithBytes = text;
            }
        });
        conn->openDevice(tuner, QStringLiteral("fake"));
    }

    QJsonObject snap() const { return conn->snapshot(); }
    QJsonObject lc() const { return snap().value("lc").toObject(); }
    QString network() const { return snap().value("network").toString(); }
    QJsonObject last() const { return snap().value("lastCommand").toObject(); }
    // The first full read: C, L, network, side, antenna, relay ...
    bool idleRead()
    {
        return waitFor([this]() { return lc().value("cPf").toInt(-1) == 186 && lc().contains("ampRelay"); }, 10000);
    }
    bool done(const QString& what)
    {
        return waitFor([this, what]() {
            const QJsonObject c = last();
            return c.value("what").toString() == what && c.value("result").toString() != QLatin1String("sending");
        }, 8000);
    }
    QString control(C c, int v = 0)
    {
        QString why;
        return conn->requestControl(c, v, &why) ? QStringLiteral("accepted") : why;
    }
    QString bypass()
    {
        QString why;
        return conn->requestBypass(&why) ? QStringLiteral("accepted") : why;
    }
    QString restore()
    {
        QString why;
        return conn->requestRestore(&why) ? QStringLiteral("accepted") : why;
    }
    QString tune()
    {
        QString why;
        return conn->requestTune(&why) ? QStringLiteral("accepted") : why;
    }
    // Keyed: the radio transmits, the tuner sees RF.
    void key(int tenths, bool radioTune)
    {
        conn->setTransmitting(true);
        conn->setRadioTune(radioTune);
        tuner->setRf(true, tenths);
        waitMs(700);  // a few power records
    }
    void unkey()
    {
        tuner->setRf(false);
        conn->setRadioTune(false);
        conn->setTransmitting(false);
        waitMs(1500);
    }
};

void testReceiveStep()
{
    Rig r;
    report("reads: C, L and the network read from the tuner", r.idleRead() && r.network() == QLatin1String("in"));
    const QString a = r.control(C::LUp);
    report("receive: L up accepted", a == QLatin1String("accepted"), a);
    report("receive: L up done", r.done(QStringLiteral("L up")) && r.last().value("ok").toBool(),
           r.last().value("result").toString());
    report("receive: one 03 frame, L moved one step", r.tuner->count(0x03) == 1 && r.tuner->lSteps == 10);
}

void testCondition1()
{
    Rig r;
    r.idleRead();
    r.key(95, false);
    report("condition 1: on the air outside the radio's TUNE carrier: refused notunecarrier",
           r.control(C::LUp) == QLatin1String("notunecarrier"));
    report("condition 1: nothing sent", r.tuner->count(0x03) == 0);
    r.conn->setRadioTune(true);
    const QString a = r.control(C::LUp);
    report("condition 1: during the radio's TUNE carrier at 9.5 W: accepted", a == QLatin1String("accepted"), a);
    report("condition 1: the step was carried out once", r.done(QStringLiteral("L up"))
           && r.tuner->count(0x03) == 1 && r.tuner->lSteps == 10, r.last().value("result").toString());
    r.tuner->rfTenths = 500;  // 50 W
    waitMs(700);
    report("condition 1: TUNE carrier at 50 W: refused power", r.control(C::CUp) == QLatin1String("power"));
    r.conn->setRadioTune(false);
    report("on the air: antenna refused (transmitting)", r.control(C::Antenna, 2) == QLatin1String("transmitting"));
    report("on the air: BYPASS refused (transmitting)", r.bypass() == QLatin1String("transmitting"));
    r.unkey();
}

void testPowerUnknown()
{
    Rig r;
    r.idleRead();
    r.tuner->records = false;
    r.key(95, true);
    waitMs(1200);  // the key-down record is more than a second old
    report("condition 1: TUNE carrier with no fresh power reading: refused powerunknown",
           r.control(C::LUp) == QLatin1String("powerunknown"));
    r.unkey();
}

void testRfWithoutTransmit()
{
    Rig r;
    r.idleRead();
    r.tuner->setRf(true, 95);  // RF on the line, the radio not transmitting
    waitMs(700);
    report("RF on the line: antenna refused rf", r.control(C::Antenna, 2) == QLatin1String("rf"));
    report("RF on the line, not the radio's TUNE carrier: L refused notunecarrier",
           r.control(C::LUp) == QLatin1String("notunecarrier"));
    r.tuner->setRf(false);
}

void testBypassRestoreAndStore()
{
    Rig r;
    r.idleRead();
    report("RESTORE with no BYPASS this session: refused nosnapshot", r.restore() == QLatin1String("nosnapshot"));
    report("RESTORE while engaged: refused", r.restore() != QLatin1String("accepted"));
    report("direct 05 01 refused (only through BYPASS / RESTORE)", r.control(C::BypassToggle) == QLatin1String("range"));
    const QString a = r.bypass();
    report("BYPASS accepted", a == QLatin1String("accepted"), a);
    report("BYPASS: network reads bypassed, RESTORE available", waitFor([&r]() {
        return r.network() == QLatin1String("bypass")
            && r.snap().value("bypassSnapshot").toObject().value("restoreAvailable").toBool();
    }, 8000), r.last().value("result").toString());
    report("BYPASS: one 05 01 sent", r.tuner->count(0x05, 0x01) == 1);
    waitMs(300);
    report("BYPASS while bypassed: refused alreadybypassed", r.bypass() == QLatin1String("alreadybypassed"));
    report("condition 4: STORE at C 0 / L 0: refused storebypass", r.control(C::StoreMemory) == QLatin1String("storebypass"));
    report("condition 4: no 30 frame sent", r.tuner->count(0x30) == 0);
    const QString b = r.restore();
    report("RESTORE accepted", b == QLatin1String("accepted"), b);
    report("RESTORE: the snapshot's C and L back, network engaged", waitFor([&r]() {
        return r.network() == QLatin1String("in") && r.lc().value("cPf").toInt() == 186
            && qAbs(r.lc().value("lUh").toDouble() - 0.85) < 0.005;
    }, 8000), r.last().value("result").toString());
    report("RESTORE: a second 05 01, no relay steps", r.tuner->count(0x05, 0x01) == 2 && r.tuner->count(0x02) == 0
           && r.tuner->count(0x03) == 0);
    waitMs(300);
    report("RESTORE again after it was used: refused", r.restore() != QLatin1String("accepted"));
    const QString s = r.control(C::StoreMemory);
    report("STORE with the match in: accepted", s == QLatin1String("accepted"), s);
    report("STORE: one 30 frame", r.done(QStringLiteral("store memory")) && r.tuner->count(0x30) == 1);
}

void testNoResend()
{
    Rig r;
    r.idleRead();
    r.tuner->muteNext.insert(0x03);
    r.control(C::LUp);
    report("no resend: lost step reply settled by the read-back", r.done(QStringLiteral("L up")),
           r.last().value("result").toString());
    waitMs(1500);
    report("no resend: one 03 frame, the step carried out once", r.tuner->count(0x03) == 1 && r.tuner->lSteps == 10);

    r.tuner->muteNext.insert(0x05);
    r.bypass();
    waitFor([&r]() { return r.network() == QLatin1String("bypass"); }, 8000);
    waitMs(1500);
    report("no resend: one 05 01 when its reply was lost", r.tuner->count(0x05, 0x01) == 1);
    r.restore();
    waitFor([&r]() { return r.network() == QLatin1String("in"); }, 8000);
    waitMs(1000);

    r.tuner->muteNext.insert(0x30);
    r.control(C::StoreMemory);
    r.done(QStringLiteral("store memory"));
    waitMs(1500);
    report("no resend: one 30 frame when STORE got no answer", r.tuner->count(0x30) == 1,
           r.last().value("result").toString());
    report("no resend: STORE's lost answer reported", !r.last().value("ok").toBool());
}

void testStateUnknown()
{
    Rig r;
    r.idleRead();
    // The toggle is carried out, then the tuner answers nothing for 6 s.
    r.tuner->deafAfter = 0x05;
    r.bypass();
    const bool held = waitFor([&r]() { return r.snap().contains("stateUnknown"); }, 9000);
    report("state unknown: keys held while the tuner cannot be read", held);
    report("state unknown: L refused stateunknown", r.control(C::LUp) == QLatin1String("stateunknown"));
    report("state unknown: RESTORE refused", r.restore() != QLatin1String("accepted"));
    report("state unknown: cleared by itself once the tuner answers",
           waitFor([&r]() { return !r.snap().contains("stateUnknown"); }, 12000));
    report("state unknown: the tuner read as bypassed afterwards", r.network() == QLatin1String("bypass"));
    report("state unknown: the toggle was never sent again", r.tuner->count(0x05, 0x01) == 1);
}

void testTuneRefusals()
{
    {
        Rig r;
        r.conn->setTuneAllowed(false);
        r.idleRead();
        report("TUNE off in Setup: refused disabled", r.tune() == QLatin1String("disabled"));
    }
    Rig r;
    r.idleRead();
    report("TUNE with no RF: refused norf", r.tune() == QLatin1String("norf"));
    r.key(95, false);  // MOX: a steady 9.5 W carrier, not the radio's TUNE
    waitMs(1300);
    const QString mox = r.tune();
    waitMs(100);
    report("TUNE during MOX: refused tuneradio, nothing sent", mox == QLatin1String("tuneradio") && r.tuner->count(0x06) == 0, mox);
    // The TUNE carrier dropped between the 00 and the frame.
    r.conn->setRadioTune(true);
    const QString late = r.tune();
    r.conn->setRadioTune(false);
    waitMs(200);
    report("TUNE carrier off before the frame: not sent", late == QLatin1String("accepted") && r.tuner->count(0x06) == 0
               && r.last().value("result").toString().startsWith(QLatin1String("not sent")), late);
    r.conn->setRadioTune(true);
    waitMs(3000);
    r.tuner->sendRecord(0);  // a pause between words: not a steady carrier
    waitMs(300);
    const QString ns = r.tune();
    report("TUNE with a 0 W report in the last 1.2 s (SSB): refused notsteady", ns == QLatin1String("notsteady"), ns);
    waitMs(1300);
    r.tuner->rfTenths = 30;
    waitMs(500);
    report("TUNE at 3 W: refused tunelow", r.tune() == QLatin1String("tunelow"));
    r.tuner->rfTenths = 1500;
    waitMs(500);
    report("TUNE at 150 W: refused tunehigh", r.tune() == QLatin1String("tunehigh"));
    r.tuner->rfTenths = 95;
    waitMs(500);
    const QString a = r.tune();
    report("TUNE on a steady 9.5 W carrier: accepted", a == QLatin1String("accepted"), a);
    report("TUNE: one 06 01 sent", waitFor([&r]() { return r.tuner->count(0x06, 0x01) == 1; }, 3000));
    report("TUNE again within 3 s: refused busy", r.tune() == QLatin1String("busy"));
    r.unkey();

    Rig off;
    off.tuner->relay = 0;  // the tuner's Amplifier Bypass Control off
    off.idleRead();
    off.key(95, true);
    waitMs(900);  // past the key-down record's 0 W
    const QString ab = off.tune();
    report("TUNE with the Amplifier Bypass Control off: refused ampbypassoff", ab == QLatin1String("ampbypassoff"), ab);
    off.unkey();
}

void testOtherRefusals()
{
    {
        Rig r(false);
        r.idleRead();
        report("control writes off: refused nocontrol", r.control(C::LUp) == QLatin1String("nocontrol")
               && r.bypass() == QLatin1String("nocontrol") && r.restore() == QLatin1String("nocontrol"));
    }
    {
        Mfj998Connection c;
        c.setControlAllowed(true);
        QString why;
        c.requestControl(C::LUp, 0, &why);
        report("not connected: refused offline", why == QLatin1String("offline"));
    }
    {
        Rig r;
        report("STORE before C and L were read: refused lcunknown", r.control(C::StoreMemory) == QLatin1String("lcunknown"));
        r.idleRead();
        const QString a = r.control(C::LUp);
        report("a second command while one is in progress: refused busy",
               a == QLatin1String("accepted") && r.control(C::CUp) == QLatin1String("busy"));
        r.done(QStringLiteral("L up"));
    }
    {
        Rig r;
        r.idleRead();
        r.tuner->swrTenths = 35;
        r.key(95, true);
        waitMs(1500);  // an on-air SWR read
        report("STORE on the air, this setting reads SWR 3.5: refused swrhigh, nothing sent",
               r.control(C::StoreMemory) == QLatin1String("swrhigh") && r.tuner->count(0x30) == 0);
        // A step changes the setting: the 3.5 does not apply to it.
        const QString l = r.control(C::LUp);
        r.done(QStringLiteral("L up"));
        const QString s = r.control(C::StoreMemory);
        report("STORE right after an L step, not measured yet: sent - the tuner decides",
               l == QLatin1String("accepted") && s == QLatin1String("accepted")
                   && r.done(QStringLiteral("store memory")) && r.tuner->count(0x30) == 1, l + " / " + s);
        waitMs(1500);  // the next on-air SWR read measures the new setting
        report("STORE once the new setting reads SWR 3.5: refused swrhigh",
               r.control(C::StoreMemory) == QLatin1String("swrhigh") && r.tuner->count(0x30) == 1);
        r.unkey();
        const QString rx = r.control(C::StoreMemory);
        report("STORE with no RF after a bad over: sent - no reading of this moment, the tuner decides",
               rx == QLatin1String("accepted") && r.done(QStringLiteral("store memory")) && r.tuner->count(0x30) == 2, rx);
    }
    {
        Rig r;
        r.idleRead();
        r.key(95, true);
        waitMs(1500);  // SWR 1.2
        const QString s = r.control(C::StoreMemory);
        report("STORE on the air at SWR 1.2: sent",
               s == QLatin1String("accepted") && r.done(QStringLiteral("store memory")) && r.tuner->count(0x30) == 1, s);
        r.unkey();
    }
    {
        Rig r;
        r.idleRead();
        r.tuner->setRf(true, 95);
        r.tuner->startAutoTune();
        waitMs(300);
        report("while the tuner tunes: refused tuning", r.control(C::LUp) == QLatin1String("tuning")
               && r.bypass() == QLatin1String("tuning"));
        r.tuner->finishTune();
        r.tuner->setRf(false);
    }
    {
        Rig r;
        r.idleRead();
        r.bypass();
        waitFor([&r]() { return r.network() == QLatin1String("bypass"); }, 8000);
        waitMs(300);
        // The front panel engages the network: RESTORE ends.
        r.control(C::Antenna, 2);
        waitFor([&r]() { return !r.snap().value("bypassSnapshot").toObject().value("restoreAvailable").toBool(); }, 8000);
        r.tuner->cSteps = r.tuner->lSteps = 0;
        r.tuner->net = false;
        waitMs(2500);
        const QString why = r.restore();
        report("RESTORE after a settings write engaged the network: refused", why == QLatin1String("restoreinvalid")
               || why == QLatin1String("notbypassed"), why);
    }
}

void testAutoAmpInterlock()
{
    Rig r;  // AUTO, amp relay on
    report("interlock: AUTO and the amp relay read in the poll",
           waitFor([&r]() { return r.lc().value("mode").toString() == QLatin1String("auto") && r.lc().contains("ampRelay"); }, 10000));
    report("interlock: amp relay off in AUTO: refused ampoffauto", r.control(C::AmpRelay, 0) == QLatin1String("ampoffauto"));
    report("interlock: no 21 06 sent", r.tuner->count(0x21, 0x06) == 0);
    const QString semi = r.control(C::TuningMode, 1);
    report("interlock: SEMI accepted", semi == QLatin1String("accepted") && r.done(QStringLiteral("tuning mode semi-auto")), semi);
    report("interlock: StickyTune read on", waitFor([&r]() { return r.snap().value("stickyTune").toBool(); }, 8000));
    waitMs(300);
    const QString off = r.control(C::AmpRelay, 0);
    report("interlock: amp relay off in SEMI: accepted", off == QLatin1String("accepted") && r.done(QStringLiteral("amp relay off")), off);
    report("interlock: StickyTune read back off after the relay write",
           waitFor([&r]() { return r.snap().contains("stickyTune") && !r.snap().value("stickyTune").toBool(); }, 3000));
    waitMs(300);
    report("interlock: AUTO with the amp relay off: refused autoampoff", r.control(C::TuningMode, 0) == QLatin1String("autoampoff"));
    report("interlock: StickyTune on with the amp relay off: refused stickyampoff, nothing sent",
           r.control(C::StickyTune, 1) == QLatin1String("stickyampoff") && r.tuner->count(0x21, 0x05) == 0);
    report("interlock: one 21 14 sent (SEMI only)", r.tuner->count(0x21, 0x14) == 1);
    const QString on = r.control(C::AmpRelay, 1);
    report("interlock: amp relay on: accepted", on == QLatin1String("accepted") && r.done(QStringLiteral("amp relay on")), on);
    waitMs(300);
    const QString au = r.control(C::TuningMode, 0);
    report("interlock: then AUTO: accepted", au == QLatin1String("accepted") && r.done(QStringLiteral("tuning mode auto")), au);
}

void testRefreshOwed()
{
    {
        Rig r;
        r.idleRead();
        waitMs(3000);  // the first pass and its follow-ups are over
        const int before = r.tuner->count(0x10, 0x41);
        waitMs(4000);
        report("refresh: our own wakes and sleeps start no reads", r.tuner->count(0x10, 0x41) == before,
               QString::number(r.tuner->count(0x10, 0x41) - before));
        // Front panel during a command: a memory recall moves C and the
        // antenna while the L step is on the line.
        const QString a = r.control(C::LUp);
        waitMs(60);
        r.tuner->cSteps = 20;
        r.tuner->ant = 1;
        r.tuner->sendRecord(0);
        report("refresh: L up accepted", a == QLatin1String("accepted") && r.done(QStringLiteral("L up")), a);
        report("refresh: a flag change during a command is read after it",
               waitFor([&r]() { return r.lc().value("cPf").toInt() == 310; }, 8000),
               QString::number(r.lc().value("cPf").toInt()));
    }
    {
        Rig r;
        r.idleRead();
        waitFor([&r]() { return r.lc().value("mode").toString() == QLatin1String("auto"); }, 8000);
        waitMs(1500);
        // The SEMI bit changes in a report during a command (front panel MODE).
        const QString a = r.control(C::LDown);
        waitMs(60);
        r.tuner->mode = 1;
        r.tuner->sendRecord(0);
        report("refresh: L down accepted", a == QLatin1String("accepted") && r.done(QStringLiteral("L down")), a);
        report("refresh: a SEMI bit change is read (AUTO / SEMI reads SEMI)",
               waitFor([&r]() { return r.lc().value("mode").toString() == QLatin1String("semi"); }, 8000),
               r.lc().value("mode").toString());
    }
}

// STORE never saves a bypass, by the live network bit: on the air C and L are
// read only after a tune.
void testStoreLiveNetwork()
{
    {
        Rig r;
        r.idleRead();
        r.key(95, true);
        r.tuner->held = true;
        r.tuner->cSteps = r.tuner->lSteps = 0;
        r.tuner->net = false;  // bypassed at the front panel
        waitFor([&r]() { return r.network() == QLatin1String("bypass"); }, 3000);
        const QString a = r.control(C::StoreMemory);
        waitMs(300);
        report("store: refused on the air after a front-panel bypass (C still shows the old match)",
               a == QLatin1String("storebypass") && r.lc().value("cPf").toInt() == 186 && r.tuner->count(0x30) == 0, a);
    }
    {
        Rig r;
        r.idleRead();
        r.bypass();
        r.done(QStringLiteral("bypass"));
        waitMs(2500);
        report("store: refused while bypassed in receive", r.control(C::StoreMemory) == QLatin1String("storebypass"));
        r.key(95, true);
        r.tuner->startAutoTune();
        waitMs(300);
        r.tuner->cSteps = 48;
        r.tuner->lSteps = 2;
        r.tuner->net = true;
        r.tuner->finishTune();
        // The network bit comes with the next report, before the read after the tune.
        waitFor([&r]() { return r.network() == QLatin1String("in"); }, 1000);
        const int shown = r.lc().value("cPf").toInt(-1);
        QString a;
        waitFor([&]() { a = r.control(C::StoreMemory); return a != QLatin1String("busy"); }, 2000);
        r.done(QStringLiteral("store memory"));
        report("store: sent on the air after a tune from bypass (C / L read before it are old)",
               shown == 0 && a == QLatin1String("accepted") && r.tuner->count(0x30) == 1, a);
    }
}

// Nothing else goes to the tuner between a TUNE request and its answer.
void testTuneAnswerWindow()
{
    Rig r;
    r.idleRead();
    r.key(150, true);
    waitMs(1500);
    int asked = 0, early = 0;
    QString step, store;
    for (int k = 0; k < 8; ++k) {
        waitMs(3100 + k * 125);  // spread over the once-a-second SWR read
        r.tuner->frames.clear();
        if (r.tune() != QLatin1String("accepted")) {
            continue;
        }
        ++asked;
        waitMs(120);
        step = r.control(C::LUp);
        store = r.control(C::StoreMemory);
        waitMs(200);
        early += r.tuner->frames.size() - r.tuner->count(0x06);
        waitMs(400);
        r.tuner->finishTune();
    }
    report("tune: no frame between the request and its answer", asked >= 5 && early == 0,
           QStringLiteral("%1 in %2 requests").arg(early).arg(asked));
    report("tune: a step and STORE are refused until it is answered",
           step == QLatin1String("busy") && store == QLatin1String("busy"), step + QLatin1Char('/') + store);
}

// The amplifier relay switched off at the front panel shows in flag bit 3.
void testAmpRelayFlag()
{
    Rig r;
    r.idleRead();
    r.key(150, true);
    waitMs(1200);
    r.tuner->relay = 0;
    waitMs(600);
    const QString a = r.tune();
    waitMs(100);
    report("amp relay off at the front panel on the air: TUNE refused",
           a == QLatin1String("ampbypassoff") && r.tuner->count(0x06) == 0, a);
    r.unkey();
    report("amp relay: the setting is read again after the over",
           waitFor([&r]() { return !r.lc().value("ampRelay").toBool(true); }, 8000));
}

// C, L and the side are read once after a tune that ends with RF still on;
// a command goes first, and a lost reply is not asked for again.
void testReadAfterTune()
{
    Rig r;
    r.idleRead();
    auto tuneTo = [&r](int c, int l) {
        r.tuner->startAutoTune();
        waitMs(300);
        r.tuner->cSteps = c;
        r.tuner->lSteps = l;
        r.tuner->frames.clear();
        r.tuner->finishTune();
    };
    auto reads = [&r]() {
        return r.tuner->count(0x10, 0x41) + r.tuner->count(0x10, 0x42) + r.tuner->count(0x11, 0x02);
    };
    r.key(95, true);
    r.tuner->side = 1;
    tuneTo(20, 30);
    const bool shown = waitFor([&r]() {
        const QJsonObject lc = r.lc();
        return lc.value("cPf").toInt() == 310 && qAbs(lc.value("lUh").toDouble() - 2.85) < 0.001
            && lc.value("cSide").toString() == QLatin1String("antenna");
    }, 1500);
    report("read after a tune: C, L and the side shown while still keyed", shown);
    waitMs(1500);
    report("read after a tune: each read once, nothing written", reads() == 3 && r.tuner->count(0x02) == 0
           && r.tuner->count(0x03) == 0 && r.tuner->count(0x30) == 0, QString::number(reads()));

    tuneTo(24, 9);
    waitFor([&r]() { return r.tuner->count(0x10, 0x41) == 1; }, 1500);
    const QString a = r.control(C::LUp);
    r.done(QStringLiteral("L up"));
    waitMs(700);
    int step = -1, side = -1;
    for (int i = 0; i < r.tuner->frames.size(); ++i) {
        const QByteArray& f = r.tuner->frames.at(i);
        if (quint8(f[2]) == 0x03) {
            step = i;
        } else if (quint8(f[2]) == 0x11 && quint8(f[3]) == 0x02) {
            side = i;
        }
    }
    report("read after a tune: an L step goes next and the reads are dropped",
           a == QLatin1String("accepted") && step >= 0 && side < 0 && r.tuner->count(0x03) == 1 && r.tuner->lSteps == 10, a);

    waitMs(1500);
    tuneTo(28, 9);
    r.tuner->muteRead = 0x1041;
    waitFor([&r]() { return r.tuner->count(0x10, 0x41) == 1; }, 1500);
    const QString b = r.control(C::LUp);
    report("read after a tune: no answer to it does not lose the L step", b == QLatin1String("accepted")
           && r.done(QStringLiteral("L up")) && r.tuner->count(0x03) == 1 && r.tuner->lSteps == 10,
           r.last().value("result").toString());
    waitMs(1500);
    report("read after a tune: not asked again on the air", r.tuner->count(0x10, 0x41) == 1);

    tuneTo(30, 9);
    waitMs(100);
    r.tuner->startAutoTune();
    waitMs(1500);
    report("read after a tune: none while another tune runs", reads() == 0, QString::number(reads()));
    r.tuner->finishTune();
    waitMs(50);
    r.unkey();
    waitMs(3000);  // the read after the over
    r.tuner->frames.clear();
    r.key(95, false);
    waitMs(800);
    report("read after a tune: RF off drops it, none at the next key-down", reads() == 0, QString::number(reads()));
    r.unkey();
}

// StickyTune: one write each, read back, receive only.
void testStickyTune()
{
    Rig r;
    r.idleRead();
    waitFor([&r]() { return r.snap().value("stickyTune").toBool(); }, 8000);
    waitMs(1500);
    const QString off = r.control(C::StickyTune, 0);
    report("sticky: off accepted, sent once, read back", off == QLatin1String("accepted") && r.done(QStringLiteral("StickyTune off"))
           && r.last().value("ok").toBool() && r.tuner->count(0x21, 0x05) == 1 && r.tuner->sticky == 0
           && !r.snap().value("stickyTune").toBool(true), r.last().value("result").toString());
    waitMs(1500);
    const QString on = r.control(C::StickyTune, 1);
    report("sticky: on accepted, sent once, read back", on == QLatin1String("accepted") && r.done(QStringLiteral("StickyTune on"))
           && r.last().value("ok").toBool() && r.tuner->count(0x21, 0x05) == 2 && r.tuner->sticky == 1
           && r.snap().value("stickyTune").toBool(), r.last().value("result").toString());
    r.key(95, true);
    report("sticky: refused on the air", r.control(C::StickyTune, 0) == QLatin1String("transmitting") && r.tuner->count(0x21, 0x05) == 2);
    r.unkey();
}

// RESTORE's "matches the snapshot" is about the match a new tune replaces.
void testRestoreMessage()
{
    Rig r;
    r.idleRead();
    r.bypass();
    waitFor([&r]() { return r.snap().value("bypassSnapshot").toObject().value("restoreAvailable").toBool(); }, 8000);
    waitMs(300);
    r.restore();
    const bool shown = waitFor([&r]() {
        return r.last().value("result").toString().contains(QLatin1String("matches the snapshot"));
    }, 8000);
    r.key(95, false);
    waitMs(500);
    report("restore message: shown, and kept at key-down without a tune", shown
           && r.last().value("what").toString() == QLatin1String("restore"));
    r.tuner->startAutoTune();
    report("restore message: cleared when a tune starts", waitFor([&r]() { return r.last().isEmpty(); }, 1000),
           r.last().value("result").toString());
    r.tuner->finishTune();
    waitMs(500);
    r.unkey();
    waitMs(2000);
    const QString s = r.control(C::StoreMemory);
    const bool stored = r.done(QStringLiteral("store memory"));
    r.key(95, false);
    r.tuner->startAutoTune();
    waitMs(500);
    report("restore message: a tune leaves another command's result", s == QLatin1String("accepted") && stored
           && r.last().value("what").toString() == QLatin1String("store memory"), s);
    r.tuner->finishTune();
    r.unkey();
}

// The last tune's result belongs to the match it found.
void testLastTuneMatch()
{
    Rig r;
    r.idleRead();
    auto tune = [&r]() { return r.snap().value("lastTune").toObject(); };
    r.key(95, false);
    r.tuner->startAutoTune();
    waitMs(300);
    r.tuner->cSteps = 128;
    r.tuner->finishTune();
    waitMs(1200);
    report("last tune: current after it ends", tune().contains("earlier") && !tune().value("earlier").toBool()
           && !tune().value("matchChanged").toBool(true));
    r.unkey();
    waitMs(2500);
    report("last tune: still current after the over", !tune().value("earlier").toBool(true) && !tune().value("matchChanged").toBool(true));
    r.key(95, false);  // another band: the tuner recalls a stored match, no 06 frame
    r.tuner->cSteps = 10;
    report("last tune: from an earlier over at the next key-down", tune().value("earlier").toBool());
    r.unkey();
    report("last tune: the match changed without a tune", waitFor([&]() { return tune().value("matchChanged").toBool(); }, 8000));
    r.tuner->cSteps = 128;
    r.key(95, false);
    r.unkey();
    report("last tune: back on that match", waitFor([&]() { return !tune().value("matchChanged").toBool(true); }, 8000));
}

// The radio's TUNE carrier is on and the tuner reports nothing.
void testNoPower()
{
    Rig r;
    r.idleRead();
    waitMs(1500);
    const auto shown = [&r]() { return r.snap().value("noPower").toBool(); };
    r.conn->setTransmitting(true);
    waitMs(2000);
    report("no power: not said for MOX or voice, only the TUNE carrier", !shown());
    r.tuner->frames.clear();
    r.conn->setRadioTune(true);
    waitMs(1000);
    const bool early = shown();
    waitMs(800);
    report("no power: said 1.5 s into a TUNE carrier", !early && shown());
    report("no power: nothing sent, BYPASS refused while transmitting", r.bypass() == QLatin1String("transmitting") && r.tuner->frames.isEmpty());
    r.conn->setRadioTune(false);
    r.conn->setTransmitting(false);
    waitMs(500);
    report("no power: still said after unkeying", shown());
    report("no power: BYPASS clears it", r.bypass() == QLatin1String("accepted") && waitFor([&]() { return !shown(); }, 5000));
    waitFor([&r]() { return r.last().value("result").toString().startsWith(QLatin1String("ok")); }, 5000);
    waitMs(1500);
    r.conn->setTransmitting(true);
    r.conn->setRadioTune(true);
    waitMs(2000);
    report("no power: not said with the tuner bypassed", !shown());
}

void testNoPowerEndsWithPower()
{
    Rig r;
    r.idleRead();
    waitMs(1500);
    r.conn->setTransmitting(true);
    r.conn->setRadioTune(true);
    waitMs(1800);
    const bool said = r.snap().value("noPower").toBool();
    r.tuner->setRf(true, 95);
    waitMs(700);
    report("no power: ends when the tuner sees power", said && !r.snap().value("noPower").toBool());
    r.unkey();
    bool ever = false;
    QObject::connect(r.conn.get(), &Mfj998Connection::statusChanged, r.conn.get(),
                     [&ever](const QJsonObject& o) { ever = ever || o.value("noPower").toBool(); });
    r.key(95, true);
    waitMs(1500);
    report("no power: never said on a normal TUNE carrier", !ever);
    r.unkey();
    QObject::disconnect(r.conn.get(), &Mfj998Connection::statusChanged, r.conn.get(), nullptr);
}

// Keyed just after a round of reads: the over is seen, and L / C read after it.
void testKeyAfterReads()
{
    Rig r;
    r.idleRead();
    waitMs(2000);
    r.key(95, false);
    r.tuner->frames.clear();
    r.tuner->setRf(false);
    r.conn->setTransmitting(false);
    waitFor([&r]() { return r.tuner->count(0x11, 0x16) > 0; }, 5000);
    waitMs(250);  // the tuner has just gone to sleep
    r.tuner->cSteps = 20;
    r.key(95, false);
    report("keyed just after the reads: RF and power shown", r.snap().value("awake").toBool()
           && qAbs(r.snap().value("live").toObject().value("watts").toDouble() - 9.5) < 0.1);
    report("keyed just after the reads: SWR read", r.tuner->count(0x10, 0x40) >= 1);
    r.unkey();
    report("keyed just after the reads: C read after the over",
           waitFor([&r]() { return r.lc().value("cPf").toInt() == 310; }, 5000));
}

// AUTO / SEMI and the amplifier relay changed at the front panel while keyed
// show from the power reports, with nothing sent.
void testLiveSettings()
{
    Rig r;
    r.idleRead();
    waitFor([&r]() { return r.lc().value("mode").toString() == QLatin1String("auto"); }, 8000);
    r.key(95, false);
    r.tuner->frames.clear();
    r.tuner->mode = 1;
    r.tuner->relay = 0;
    const bool shown = waitFor([&r]() {
        return r.lc().value("mode").toString() == QLatin1String("semi") && !r.lc().value("ampRelay").toBool(true);
    }, 1000);
    report("on the air: SEMI and AMP OFF show from the power reports", shown);
    report("on the air: neither setting was read", r.tuner->count(0x11) == 0);
    r.tuner->mode = 0;
    r.tuner->relay = 1;
    report("on the air: AUTO and AMP ON show again", waitFor([&r]() {
        return r.lc().value("mode").toString() == QLatin1String("auto") && r.lc().value("ampRelay").toBool(false);
    }, 1000));
    r.unkey();
}

// A command on the line when the port closes does not stay "sending".
void testCloseMidCommand()
{
    Rig r;
    r.idleRead();
    waitMs(1600);
    const QString a = r.control(C::Antenna, 2);
    r.conn->close();
    const QJsonObject c = r.last();
    report("close mid-command: the last command says it was stopped",
           a == QLatin1String("accepted") && !c.value("ok").toBool(true)
               && c.value("result").toString().startsWith(QLatin1String("stopped")),
           a + QLatin1Char(' ') + c.value("result").toString());
}

QStringList g_log;
QStringList g_reportLog;

// The firmware version goes to the log once per connection, and a tuner that does
// not give it is asked nothing more.
void testFirmware()
{
    const QtMessageHandler before = qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& m) {
        if (m.contains(QLatin1String("firmware"))) {
            g_log.append(m);
        } else if (m.contains(QLatin1String("power-report setting")) || m.contains(QLatin1String("StickyTune reads"))) {
            g_reportLog.append(m);
        }
    });
    auto logged = [](int ms) { return waitFor([]() { return !g_log.isEmpty(); }, ms); };
    {
        Rig r;
        r.tuner->muteRead = 0x1010;  // the first answer is lost
        const bool ok = logged(10000);
        report("firmware: the version is logged", ok && g_log.value(0) == QLatin1String("MFJ-998: firmware 1208.02.01"), g_log.join('|'));
        report("firmware: the power-report setting is logged with it",
               g_reportLog.contains(QStringLiteral("MFJ-998: power-report setting 00 00 - not at intervals")), g_reportLog.join('|'));
        report("firmware: the first StickyTune reading is logged once",
               g_reportLog.filter(QStringLiteral("StickyTune reads")) == QStringList { QStringLiteral("MFJ-998: StickyTune reads on") },
               g_reportLog.join('|'));
        const int c = r.tuner->count(0x10, 0x41);
        r.conn->setReadsEnabled(true);  // another full read
        const bool again = waitFor([&r, c]() { return r.tuner->count(0x10, 0x41) > c; }, 6000);
        waitMs(1500);
        report("firmware: read once per connection",
               again && r.tuner->count(0x10, 0x10) == 2 && r.tuner->count(0x10, 0x11) == 1 && g_log.size() == 1,
               QStringLiteral("%1 %2 %3").arg(r.tuner->count(0x10, 0x10)).arg(r.tuner->count(0x10, 0x11)).arg(g_log.size()));
    }
    g_log.clear();
    {
        Rig r;
        r.tuner->knowsFirmware = false;
        const bool ok = logged(10000);
        waitMs(1000);
        report("firmware: a refusal is logged and asked no more",
               ok && g_log.value(0).contains(QLatin1String("not known")) && r.tuner->count(0x10, 0x10) == 1 && r.tuner->count(0x10, 0x11) == 0);
        report("firmware: the keys work after a refusal", r.control(C::CUp) == QLatin1String("accepted") && r.done(QStringLiteral("C up")) && r.last().value("ok").toBool());
    }
    qInstallMessageHandler(before);
}

// A USB adapter that holds back the second half of what the tuner sent.
void testLateBytes()
{
    {
        Rig r;
        r.tuner->splitMs = 150;
        const bool read = r.idleRead() && waitFor([&r]() { return r.tuner->count(0x11, 0x05) > 0; }, 5000);
        waitMs(1200);  // past a reply's 850 ms
        report("late bytes: every reply is taken", read);
        report("late bytes: no read is sent twice",
               r.tuner->count(0x10, 0x41) == 1 && r.tuner->count(0x10, 0x42) == 1 && r.tuner->count(0x11, 0x05) == 1,
               QStringLiteral("%1 %2 %3").arg(r.tuner->count(0x10, 0x41)).arg(r.tuner->count(0x10, 0x42)).arg(r.tuner->count(0x11, 0x05)));
    }
    Rig r;
    r.idleRead();
    waitMs(1600);
    r.key(95, true);
    r.tuner->records = false;
    waitMs(1200);
    report("late bytes: an old power report is not used", r.control(C::LUp) == QLatin1String("powerunknown"));

    // The rest of a frame never comes: the next report is still read.
    r.tuner->sendBytes(QByteArray::fromHex("fefe1040"));
    waitMs(100);
    r.tuner->sendRecord(95);
    waitMs(50);
    report("lost bytes: the next power report is read", r.control(C::LUp) == QLatin1String("accepted"));
    r.done(QStringLiteral("L up"));
    waitMs(1200);

    // A report in two parts is as old as its first part.
    r.tuner->splitMs = 600;
    r.tuner->sendRecord(95);
    waitMs(1250);
    report("late bytes: a late power report is not taken for a new one", r.control(C::LUp) == QLatin1String("powerunknown"));
    r.tuner->splitMs = 300;
    r.tuner->sendRecord(95);
    waitMs(400);
    report("late bytes: a power report in two parts counts", r.control(C::LUp) == QLatin1String("accepted"));
    r.unkey();
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    testReceiveStep();
    testCondition1();
    testPowerUnknown();
    testRfWithoutTransmit();
    testBypassRestoreAndStore();
    testNoResend();
    testStateUnknown();
    testTuneRefusals();
    testOtherRefusals();
    testAutoAmpInterlock();
    testRefreshOwed();
    testStoreLiveNetwork();
    testTuneAnswerWindow();
    testAmpRelayFlag();
    testReadAfterTune();
    testLiveSettings();
    testStickyTune();
    testLastTuneMatch();
    testRestoreMessage();
    testKeyAfterReads();
    testNoPower();
    testNoPowerEndsWithPower();
    testCloseMidCommand();
    testLateBytes();
    testFirmware();
    report("no message shows protocol bytes", g_messageWithBytes.isEmpty(), g_messageWithBytes);
    std::printf("%s\n", g_failed ? "FAILED" : "ALL PASSED");
    return g_failed ? 1 : 0;
}
