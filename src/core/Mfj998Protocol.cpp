#include "Mfj998Protocol.h"

#include <QJsonValue>
#include <cmath>

namespace AetherSDR {
namespace Mfj998 {

namespace {
constexpr int kRecordSize = 6;  // FF, forward, reflected, flags
constexpr int kFrameSize = 8;   // FE FE, four bytes, checksum, FD
constexpr int kMaxFrame = 40;  // FE FE ... FD longer than this is garbage

double swrFromRatio(double refOverFwd)
{
    if (refOverFwd <= 0) {
        return 1.0;
    }
    const double g = std::sqrt(refOverFwd);
    return g < 1.0 ? (1.0 + g) / (1.0 - g) : 0.0;
}
}  // namespace

bool Decoder::continues(const QByteArray& data) const
{
    if (buf_.isEmpty() || data.isEmpty()) {
        return false;
    }
    const bool frame = quint8(buf_[0]) == 0xFE;
    const int size = frame ? kFrameSize : kRecordSize;
    if (buf_.size() >= size) {
        return false;
    }
    const QByteArray m = (buf_ + data).left(size);
    int sum = 0;
    for (int k = 1; k < m.size(); ++k) {
        const quint8 x = quint8(m[k]);
        if (frame && k == 1) {
            if (x != 0xFE) {
                return false;
            }
        } else if (frame && k == size - 2) {
            if (((sum + x) & 0xFF) != 0) {
                return false;
            }
        } else if (frame && k == size - 1) {
            if (x != 0xFD) {
                return false;
            }
        } else if (x == 0xFA || x == 0xFB || x == 0xFE || x == 0xFF) {
            return false;
        } else {
            sum += x;
        }
    }
    return true;
}

QVector<Event> Decoder::feed(const QByteArray& data)
{
    buf_.append(data);
    QVector<Event> out;
    int i = 0;
    const int n = buf_.size();
    while (i < n) {
        const quint8 b = quint8(buf_[i]);
        if (b == 0xFA || b == 0xFB) {
            Event e;
            e.kind = b == 0xFA ? EventKind::Wake : EventKind::Sleep;
            e.bytes = buf_.mid(i, 1);
            out.append(e);
            ++i;
        } else if (b == 0xFF) {
            // A stray FF (a lost byte, line noise) must not swallow what
            // follows. A record's five bytes are BCD digit pairs and flags, never
            // FA, FB, FE or FF: with one of those inside, the FF is stray.
            bool stray = false;
            for (int k = i + 1; k < n && k <= i + 5; ++k) {
                const quint8 x = quint8(buf_[k]);
                if (x == 0xFA || x == 0xFB || x == 0xFE || x == 0xFF) {
                    stray = true;
                    break;
                }
            }
            if (stray) {
                Event e;
                e.kind = EventKind::Stray;
                e.bytes = buf_.mid(i, 1);
                out.append(e);
                ++i;
                continue;
            }
            if (n - i < 6) {
                break;  // wait for the rest
            }
            Event e;
            e.kind = EventKind::Record;
            e.bytes = buf_.mid(i, 6);
            e.fwd = quint16(quint8(buf_[i + 1]) << 8 | quint8(buf_[i + 2]));
            e.ref = quint16(quint8(buf_[i + 3]) << 8 | quint8(buf_[i + 4]));
            e.flags = quint8(buf_[i + 5]);
            out.append(e);
            i += 6;
        } else if (b == 0xFE) {
            if (n - i < 2) {
                break;
            }
            if (quint8(buf_[i + 1]) != 0xFE) {
                Event e;
                e.kind = EventKind::Stray;
                e.bytes = buf_.mid(i, 1);
                out.append(e);
                ++i;
                continue;
            }
            // The checksum byte can be FD itself: take the first FD at which
            // the checksum holds.
            int end = -1, firstFd = -1;
            for (int j = i + 2; j < n && j - i <= kMaxFrame; ++j) {
                if (quint8(buf_[j]) != 0xFD) {
                    continue;
                }
                if (firstFd < 0) {
                    firstFd = j;
                }
                if (frameChecksumOk(buf_.mid(i, j - i + 1))) {
                    end = j;
                    break;
                }
            }
            if (end >= 0) {
                Event e;
                e.kind = EventKind::Frame;
                e.bytes = buf_.mid(i, end - i + 1);
                out.append(e);
                i = end + 1;
            } else if (n - i > kMaxFrame) {
                const int stop = firstFd >= 0 ? firstFd : i + 1;
                Event e;
                e.kind = EventKind::BadFrame;
                e.bytes = buf_.mid(i, stop - i + 1);
                out.append(e);
                i = stop + 1;
            } else {
                break;  // incomplete: wait
            }
        } else {
            Event e;
            e.kind = EventKind::Stray;
            e.bytes = buf_.mid(i, 1);
            out.append(e);
            ++i;
        }
    }
    buf_.remove(0, i);
    return out;
}

static bool isMeasured(const QByteArray& f)
{
    return f.size() == 8 && quint8(f[2]) == 0x10 && quint8(f[3]) >= 0x40 && quint8(f[3]) <= 0x42;
}

static bool overRange(const QByteArray& f, int v)
{
    const quint8 b2 = quint8(f[3]);
    return b2 == 0x41 ? v > kMaxCapPf : b2 == 0x42 ? v > kMaxIndHundredths : quint8(f[4]) >= 0x80;
}

bool isNotice(const QByteArray& f)
{
    if (f.size() != 8) {
        return false;
    }
    const quint8 b1 = quint8(f[2]), b2 = quint8(f[3]), b3 = quint8(f[4]);
    return (b1 == 0x10 || b1 == 0x11) && b3 >= 0x80 && b3 <= 0x82 && !(b1 == 0x11 && b2 >= 0x80 && b2 <= 0x89);
}

int measuredValue(const QByteArray& f)
{
    if (!isMeasured(f)) {
        return -1;
    }
    const int v = bcd2(quint8(f[4]), quint8(f[5]));
    return v < 0 || overRange(f, v) ? -1 : v;
}

bool isOutOfRange(const QByteArray& f)
{
    if (!isMeasured(f)) {
        return false;
    }
    const int v = bcd2(quint8(f[4]), quint8(f[5]));
    return v >= 0 && overRange(f, v);
}

int bcd2(quint8 hi, quint8 lo)
{
    const int d[4] = { hi >> 4, hi & 0x0F, lo >> 4, lo & 0x0F };
    int v = 0;
    for (int x : d) {
        if (x > 9) {
            return -1;
        }
        v = v * 10 + x;
    }
    return v;
}

double watts(quint16 raw)
{
    const quint8 hi = quint8(raw >> 8), lo = quint8(raw & 0xFF);
    if ((hi >> 4) == 0x0A) {
        // 1000 W and over: whole watts with the leading 1 sent as A
        // (A4 39 = 1439 W, A6 00 = 1600 W, the top of the tuner's scale).
        const int v = bcd2(quint8(hi & 0x0F), lo);
        return v < 0 ? -1.0 : 1000.0 + v;
    }
    const int v = bcd2(hi, lo);
    return v < 0 ? -1.0 : v / 10.0;
}

double swrFromWatts(double fwdW, double refW)
{
    if (fwdW <= 0.2 || refW < 0) {
        return 0.0;
    }
    return swrFromRatio(refW / fwdW);
}

double swr(quint16 fwd, quint16 ref)
{
    return swrFromWatts(watts(fwd), watts(ref));
}

bool frameChecksumOk(const QByteArray& frame)
{
    if (frame.size() < 5 || quint8(frame[0]) != 0xFE || quint8(frame[1]) != 0xFE
        || quint8(frame[frame.size() - 1]) != 0xFD) {
        return false;
    }
    int sum = 0;
    for (int k = 2; k < frame.size() - 1; ++k) {
        sum += quint8(frame[k]);
    }
    return (sum & 0xFF) == 0;
}

QString frameName(const QByteArray& f)
{
    if (f.size() != 8) {
        return QString();
    }
    const QByteArray body = f.mid(2, 4).toHex().toUpper();
    if (isNotice(f)) {
        const quint8 code = quint8(f[4]);
        return QStringLiteral("tuner notice %1 (%2)").arg(code, 2, 16).arg(
            code == 0x80 ? "increase power" : code == 0x81 ? "decrease power" : "overload");
    }
    if (body == "06010100") {
        return QStringLiteral("tune started by AUTO");
    }
    if (body == "06010200") {
        return QStringLiteral("tune started by StickyTune");
    }
    if (body == "06010000") {
        return QStringLiteral("tune started by command/button");
    }
    const QString raw34 = QString::fromLatin1(f.mid(4, 2).toHex(' ').toUpper());
    if (quint8(f[2]) == 0x06 && quint8(f[3]) == 0x00) {
        return QStringLiteral("tune finished (result %1)").arg(raw34);
    }
    if (quint8(f[2]) == 0x06 && quint8(f[3]) == 0x01 && quint8(f[4]) >= 0x80) {
        return QStringLiteral("tune refused (%1)").arg(raw34);
    }
    if (body == "01000000") {
        return QStringLiteral("function 01 ack");
    }
    if (quint8(f[2]) == 0x10 && (quint8(f[3]) == 0x10 || quint8(f[3]) == 0x11)) {
        return QStringLiteral("firmware %1 %2").arg(quint8(f[3]) == 0x10 ? "version" : "build", raw34);
    }
    if (quint8(f[2]) == 0x10 && quint8(f[3]) == 0x41) {
        const int v = measuredValue(f);
        return v >= 0 ? QStringLiteral("C %1 pF").arg(v) : isOutOfRange(f) ? QStringLiteral("C (out of range)") : QStringLiteral("C (not BCD)");
    }
    if (quint8(f[2]) == 0x10 && quint8(f[3]) == 0x40) {
        const int v = measuredValue(f);
        return v >= 0 ? QStringLiteral("SWR %1").arg(v / 10.0, 0, 'f', 1) : isOutOfRange(f) ? QStringLiteral("SWR (out of range)") : QStringLiteral("SWR (not BCD)");
    }
    if (quint8(f[2]) == 0x10 && quint8(f[3]) == 0x43) {
        return quint8(f[4]) == 0x01 && quint8(f[5]) == 0x00 ? QStringLiteral("network engaged")
            : quint8(f[4]) == 0x00 && quint8(f[5]) == 0x00  ? QStringLiteral("network bypassed")
                                                             : QStringLiteral("network %1 (unknown)").arg(raw34);
    }
    if (quint8(f[2]) == 0x11 && quint8(f[3]) == 0x05) {
        return QStringLiteral("StickyTune %1").arg(quint8(f[4]) ? "on" : "off");
    }
    if (quint8(f[2]) == 0x11 && quint8(f[3]) == 0x15) {
        const int baud = quint8(f[5]) == 0x00 ? baudForIndex(quint8(f[4])) : -1;
        return baud > 0 ? QStringLiteral("serial speed %1").arg(baud) : QStringLiteral("serial speed (unknown setting)");
    }
    if (quint8(f[2]) == 0x11 && quint8(f[3]) >= 0x80 && quint8(f[3]) <= 0x82) {
        const int v = replyValue(f, Query::Frequency);
        return v > 0 ? QStringLiteral("last measured %1 MHz").arg(v / 1000.0, 0, 'f', 3)
            : v == 0 ? QStringLiteral("no frequency measured yet")
                     : QStringLiteral("frequency (not BCD)");
    }
    if (quint8(f[2]) == 0x10 && quint8(f[3]) == 0x42) {
        const int v = measuredValue(f);
        return v >= 0 ? QStringLiteral("L %1 uH").arg(v / 100.0, 0, 'f', 2) : isOutOfRange(f) ? QStringLiteral("L (out of range)") : QStringLiteral("L (not BCD)");
    }
    if (quint8(f[2]) == 0x11 && quint8(f[3]) <= 0x01) {
        const int v = bcd2(quint8(f[4]), quint8(f[5]));
        return QStringLiteral("%1 steps %2").arg(quint8(f[3]) == 0 ? "C" : "L", v >= 0 ? QString::number(v) : QStringLiteral("(not BCD)"));
    }
    if (quint8(f[2]) == 0x11 && quint8(f[3]) == 0x02) {
        return QStringLiteral("capacitor side %1").arg(quint8(f[4]) ? "antenna" : "transmitter");
    }
    if ((quint8(f[2]) == 0x02 || quint8(f[2]) == 0x03) && quint8(f[3]) <= 0x01) {
        const int v = bcd2(quint8(f[4]), quint8(f[5]));
        return QStringLiteral("%1 %2: %3 steps").arg(quint8(f[2]) == 0x02 ? "C" : "L", quint8(f[3]) == 0 ? "up" : "down",
                                                    v >= 0 ? QString::number(v) : QStringLiteral("?"));
    }
    if (quint8(f[2]) == 0x04 && quint8(f[3]) == 0x00) {
        return QStringLiteral("capacitor side toggled: %1").arg(quint8(f[4]) ? "antenna" : "transmitter");
    }
    if (quint8(f[2]) == 0x05 && quint8(f[3]) == 0x00) {
        return QStringLiteral("bypass (05 00)");
    }
    if (quint8(f[2]) == 0x05 && quint8(f[3]) == 0x01) {
        return quint8(f[4]) == 0x00 ? QStringLiteral("bypass toggle: bypassed")
            : quint8(f[4]) == 0x01  ? QStringLiteral("bypass toggle: engaged")
                                    : QStringLiteral("bypass toggle (%1)").arg(raw34);
    }
    if (quint8(f[2]) == 0x11 && quint8(f[3]) == 0x03) {
        return QStringLiteral("antenna %1").arg(quint8(f[4]) == 0 ? 1 : 2);
    }
    if (quint8(f[2]) == 0x11 && quint8(f[3]) == 0x06) {
        return QStringLiteral("amp relay %1").arg(quint8(f[4]) ? "on" : "off");
    }
    if (quint8(f[2]) == 0x11 && quint8(f[3]) == 0x14) {
        return QStringLiteral("tuning mode %1").arg(QString::number(quint8(f[4]), 16).rightJustified(2, QLatin1Char('0')).toUpper());
    }
    if ((quint8(f[2]) == 0x11 || quint8(f[2]) == 0x21) && quint8(f[3]) == 0x16) {
        return QStringLiteral("auto-status %1%2 %3").arg(quint8(f[2]) == 0x21 ? QStringLiteral("set ") : QString(), QString::number(quint8(f[4]), 16).rightJustified(2, QLatin1Char('0')).toUpper(), QString::number(quint8(f[5]), 16).rightJustified(2, QLatin1Char('0')).toUpper());
    }
    if (body == "30000000") {
        return QStringLiteral("store memory");
    }
    if (quint8(f[2]) == 0x21 || quint8(f[2]) == 0x22) {
        return QStringLiteral("write %1 %2").arg(QString::number(quint8(f[2]), 16).rightJustified(2, QLatin1Char('0')), QString::number(quint8(f[3]), 16).rightJustified(2, QLatin1Char('0'))).toUpper();
    }
    if (quint8(f[2]) == 0x00 && quint8(f[3]) == 0x01 && quint8(f[5]) == 0x00) {
        return QStringLiteral("error %1").arg(QString::number(int(quint8(f[4])), 16).rightJustified(2, QLatin1Char('0')).toUpper());
    }
    return QString();
}

QByteArray tuneCommand()
{
    return QByteArray::fromHex("FEFE06010100F8FD");
}

namespace {
void queryCode(Query q, quint8& fn, quint8& sub)
{
    switch (q) {
    case Query::Capacitance:
        fn = 0x10;
        sub = 0x41;
        break;
    case Query::Inductance:
        fn = 0x10;
        sub = 0x42;
        break;
    case Query::Antenna:
        fn = 0x11;
        sub = 0x03;
        break;
    case Query::AmpRelay:
        fn = 0x11;
        sub = 0x06;
        break;
    case Query::TuningMode:
        fn = 0x11;
        sub = 0x14;
        break;
    case Query::AutoStatus:
        fn = 0x11;
        sub = 0x16;
        break;
    case Query::CSteps:
        fn = 0x11;
        sub = 0x00;
        break;
    case Query::LSteps:
        fn = 0x11;
        sub = 0x01;
        break;
    case Query::CSide:
        fn = 0x11;
        sub = 0x02;
        break;
    case Query::NetworkState:
        fn = 0x10;
        sub = 0x43;
        break;
    case Query::Swr:
        fn = 0x10;
        sub = 0x40;
        break;
    case Query::StickyTune:
        fn = 0x11;
        sub = 0x05;
        break;
    case Query::Frequency:
        fn = 0x11;
        sub = 0x80;
        break;
    case Query::Firmware:
        fn = 0x10;
        sub = 0x10;
        break;
    case Query::FirmwareBuild:
        fn = 0x10;
        sub = 0x11;
        break;
    }
}

bool toBcd4(int v, quint8& hi, quint8& lo)
{
    if (v < 0 || v > 9999) {
        return false;
    }
    hi = quint8((v / 1000) << 4 | (v / 100) % 10);
    lo = quint8(((v / 10) % 10) << 4 | v % 10);
    return true;
}
}  // namespace

QByteArray frame4(quint8 b1, quint8 b2, quint8 b3, quint8 b4)
{
    QByteArray f = QByteArray::fromHex("FEFE");
    f.append(char(b1));
    f.append(char(b2));
    f.append(char(b3));
    f.append(char(b4));
    f.append(char(quint8(-(b1 + b2 + b3 + b4))));
    f.append(char(0xFD));
    return f;
}

QByteArray queryCommand(Query q)
{
    quint8 fn = 0, sub = 0;
    queryCode(q, fn, sub);
    return frame4(fn, sub, 0, 0);
}

bool isRelative(Control c)
{
    return c == Control::CUp || c == Control::CDown || c == Control::LUp || c == Control::LDown
        || c == Control::CSideToggle || c == Control::BypassToggle;
}

QByteArray controlCommand(Control c, int value)
{
    quint8 hi = 0, lo = 0;
    switch (c) {
    case Control::CUp:
    case Control::CDown:
    case Control::LUp:
    case Control::LDown: {
        if (value < 1 || value > kStepMax || !toBcd4(value, hi, lo)) {
            return QByteArray();
        }
        const quint8 fn = (c == Control::CUp || c == Control::CDown) ? 0x02 : 0x03;
        const quint8 dir = (c == Control::CUp || c == Control::LUp) ? 0x00 : 0x01;
        return frame4(fn, dir, hi, lo);
    }
    case Control::CSideToggle: return frame4(0x04, 0x00, 0x00, 0x00);
    case Control::BypassToggle: return frame4(0x05, 0x01, 0x00, 0x00);
    case Control::Antenna:
        if (value != 1 && value != 2) {
            return QByteArray();
        }
        return frame4(0x21, 0x03, quint8(value - 1), 0x00);
    case Control::AmpRelay:
        if (value != 0 && value != 1) {
            return QByteArray();
        }
        return frame4(0x21, 0x06, quint8(value), 0x00);
    case Control::TuningMode:
        if (value != 0 && value != 1) {
            return QByteArray();
        }
        return frame4(0x21, 0x14, quint8(value), 0x00);
    case Control::StickyTune:
        if (value != 0 && value != 1) {
            return QByteArray();
        }
        return frame4(0x21, 0x05, quint8(value), 0x00);
    case Control::StoreMemory: return frame4(0x30, 0x00, 0x00, 0x00);
    }
    return QByteArray();
}

bool readbackFor(Control c, Query* q)
{
    switch (c) {
    case Control::CUp:
    case Control::CDown: *q = Query::Capacitance; return true;
    case Control::LUp:
    case Control::LDown: *q = Query::Inductance; return true;
    case Control::CSideToggle: *q = Query::CSide; return true;
    case Control::Antenna: *q = Query::Antenna; return true;
    case Control::AmpRelay: *q = Query::AmpRelay; return true;
    case Control::TuningMode: *q = Query::TuningMode; return true;
    case Control::StickyTune: *q = Query::StickyTune; return true;
    case Control::BypassToggle: *q = Query::NetworkState; return true;
    case Control::StoreMemory: return false;
    }
    return false;
}

namespace {
// 11 80 is answered 11 80, 11 81 or 11 82: the selector carries a digit.
bool replyCodeMatches(const QByteArray& f, Query q)
{
    quint8 fn = 0, sub = 0;
    queryCode(q, fn, sub);
    const quint8 b1 = quint8(f[2]), b2 = quint8(f[3]);
    if (q == Query::Frequency) {
        return b1 == 0x11 && b2 >= 0x80 && b2 <= 0x82;
    }
    return b1 == fn && b2 == sub;
}
}  // namespace

int replyValue(const QByteArray& f, Query q)
{
    if (f.size() != 8 || !replyCodeMatches(f, q) || isNotice(f)) {
        return -1;
    }
    const quint8 b3 = quint8(f[4]), b4 = quint8(f[5]);
    switch (q) {
    case Query::Capacitance:
    case Query::Inductance:
    case Query::Swr: return measuredValue(f);
    case Query::Antenna: return b3 == 0 ? 1 : 2;
    case Query::AmpRelay: return b3 ? 1 : 0;
    case Query::TuningMode: return b3;
    case Query::AutoStatus: return b3 << 8 | b4;
    case Query::CSteps:
    case Query::LSteps: return bcd2(b3, b4);
    case Query::CSide: return b3 ? 1 : 0;
    case Query::NetworkState:
        return b3 == 0x01 && b4 == 0x00 ? 1 : b3 == 0x00 && b4 == 0x00 ? 0 : -1;
    case Query::Firmware:
    case Query::FirmwareBuild: return bcd2(b3, b4);
    case Query::StickyTune:
        return b3 == 0x01 && b4 == 0x00 ? 1 : b3 == 0x00 && b4 == 0x00 ? 0 : -1;
    case Query::Frequency: {
        const int v = bcd2(b3, b4);
        return v < 0 ? -1 : (quint8(f[3]) & 0x0F) * 10000 + v;
    }
    }
    return -1;
}

bool isReplyTo(const QByteArray& f, Query q)
{
    if (f.size() != 8) {
        return false;
    }
    const quint8 b1 = quint8(f[2]), b2 = quint8(f[3]);
    return replyCodeMatches(f, q) || (b1 == 0x00 && b2 == 0x01 && quint8(f[5]) == 0x00);
}

void Tracker::apply(const Event& e, qint64 nowMs)
{
    switch (e.kind) {
    case EventKind::Wake:
        // Our own wake byte (a read, or the 00 sent before a frame on the
        // air while RF already has the tuner awake), not a new over.
        if (polling_ || st_.awake) {
            break;
        }
        st_.awake = true;
        expectKeydown_ = true;
        st_.live = Reading();
        break;
    case EventKind::Sleep:
        st_.awake = false;
        expectKeydown_ = false;
        if (st_.tuning) {  // RF went before "tune finished"
            st_.tuning = false;
            st_.lastTuneResult = QStringLiteral("interrupted");
            st_.lastTuneBy = st_.tuneBy;
            st_.lastTuneMs = nowMs - st_.tuneStartMs;
            st_.lastTuneEndMs = nowMs;
            st_.lastTuneEarlier = false;
            st_.tunedCapPf = st_.tunedCSide = -1;
            st_.tunedIndUh = -1;
        }
        break;
    case EventKind::Record: {
        // A no-power record during our own exchange is not an over: keep
        // the last one shown.
        // Its flags are current, though.
        st_.network = flagNetworkIn(e.flags) ? 1 : 0;  // bit 4, as current as 10 43
        st_.networkAtMs = nowMs;
        // No power: a valid reading of 0.2 W or less. A record that is not
        // BCD is power not known, never zero.
        const double fwdW = watts(e.fwd);
        const bool zero = fwdW >= 0 && fwdW <= 0.2 && e.ref == 0;
        if (polling_ && !st_.awake && zero) {
            st_.flagsKnown = true;
            st_.flags = e.flags;
            st_.flagsAtMs = nowMs;
            break;
        }
        if (polling_ && !st_.awake) {  // RF arrived during a read
            st_.awake = true;
            expectKeydown_ = true;
        } else if (!st_.awake && fwdW > 0.2) {
            // RF whose FA was taken for the answer to our own wake byte.
            st_.awake = true;
            st_.live = Reading();
        }
        Reading r;
        r.valid = true;
        r.fwd = e.fwd;
        r.ref = e.ref;
        r.flags = e.flags;
        r.atMs = nowMs;
        r.noValue = zero;
        st_.flagsKnown = true;
        st_.flags = e.flags;
        st_.flagsAtMs = nowMs;
        st_.keydownRecord = expectKeydown_;
        if (expectKeydown_) {  // first record after FA: the previous over
            expectKeydown_ = false;
            st_.lastOver = r;
        } else if (e.fwd == 0 && e.ref == 0) {
            // RF off. With auto-status on, the over's last reading is the
            // last streamed one (the key-down record comes next wake).
            if (st_.live.valid && !st_.live.noValue) {
                st_.lastOver = st_.live;
            }
            st_.live = Reading();
        } else {
            st_.live = r;  // flag change mid-over: this carrier
        }
        break;
    }
    case EventKind::Frame: {
        st_.lastFrame = QString::fromLatin1(e.bytes.toHex(' ').toUpper());
        // An error is shown until the tuner's next ordinary frame.
        if (e.bytes.size() == 8 && !(quint8(e.bytes[2]) == 0x00 && quint8(e.bytes[3]) == 0x01)) {
            st_.lastError = -1;
        }
        if (e.bytes.size() != 8) {
            break;
        }
        const quint8 b1 = quint8(e.bytes[2]), b2 = quint8(e.bytes[3]),
                     b3 = quint8(e.bytes[4]), b4 = quint8(e.bytes[5]);
        const QString raw34 = QString::fromLatin1(e.bytes.mid(4, 2).toHex(' ').toUpper());
        if (isNotice(e.bytes)) {
            break;  // not a value of the register its header names
        }
        if (b1 == 0x06 && b2 == 0x01 && b3 >= 0x80) {
            // Refused: kept raw, the codes 80 / 81 / 82 are not confirmed.
            st_.lastTuneBy = st_.tuning ? st_.tuneBy : QString();
            if (st_.tuning) {
                st_.lastTuneMs = nowMs - st_.tuneStartMs;
            }
            st_.tuning = false;
            st_.lastTuneResult = QStringLiteral("failed");
            st_.lastTuneRaw = raw34;
            st_.lastTuneEndMs = nowMs;
            st_.lastTuneEarlier = false;
            st_.tunedCapPf = st_.tunedCSide = -1;
            st_.tunedIndUh = -1;
        } else if (b1 == 0x06 && b2 == 0x01 && b4 == 0x00) {
            st_.tuning = true;
            // 00 command / button, 01 AUTO (SWR over threshold), 02 StickyTune
            st_.tuneBy = b3 == 0x01 ? QStringLiteral("auto")
                : b3 == 0x02        ? QStringLiteral("sticky")
                                    : QStringLiteral("command");
            st_.tuneStartMs = nowMs;
        } else if (b1 == 0x06 && b2 == 0x00) {
            st_.lastTuneBy = st_.tuning ? st_.tuneBy : QString();
            if (st_.tuning) {
                st_.lastTuneMs = nowMs - st_.tuneStartMs;
            }
            st_.tuning = false;
            // The final SWR in BCD tenths, by observation: shown, never used to refuse.
            st_.lastTuneResult = QStringLiteral("finished");
            st_.lastTuneSwrTenths = bcd2(b3, b4);
            st_.lastTuneRaw = raw34;
            st_.lastTuneEndMs = nowMs;
            st_.lastTuneEarlier = false;
            st_.tunedCapPf = st_.tunedCSide = -1;
            st_.tunedIndUh = -1;
            ++st_.tunesCompleted;
            st_.cSteps = st_.lSteps = -1;  // moved by the tune: not known until read
        } else if (b1 == 0x00 && b2 == 0x01 && b4 == 0x00) {
            st_.lastError = b3;
        } else if (b1 == 0x10 && (b2 == 0x41 || b2 == 0x42)) {
            const int v = measuredValue(e.bytes);
            if (v >= 0) {
                if (b2 == 0x41) {
                    st_.capPf = v;
                    if (st_.tunedCapPf < 0 && st_.network != 0) {
                        st_.tunedCapPf = v;
                    }
                } else {
                    st_.indUh = v / 100.0;
                    if (st_.tunedIndUh < 0 && st_.network != 0) {
                        st_.tunedIndUh = st_.indUh;
                    }
                }
                st_.lcAtMs = nowMs;
            }
        } else if (b1 == 0x11 && b2 == 0x03) {
            st_.antennaSel = b3 == 0 ? 1 : 2;
            st_.lcAtMs = nowMs;
        } else if (b1 == 0x11 && b2 == 0x06) {
            st_.ampRelay = b3 ? 1 : 0;
            st_.ampRelayAtMs = nowMs;
        } else if (b1 == 0x11 && b2 == 0x14) {
            st_.tuningMode = b3;
            st_.tuningModeAtMs = nowMs;
        } else if (b1 == 0x11 && b2 == 0x16) {
            st_.autoStatus = b3 << 8 | b4;
        } else if ((b1 == 0x11 || b1 == 0x02 || b1 == 0x03) && b2 <= 0x01) {
            // 11 00 / 11 01 read; 02 0d / 03 0d step replies carry the new count.
            const int v = bcd2(b3, b4);
            const bool cap = b1 == 0x02 || (b1 == 0x11 && b2 == 0x00);
            if (v >= 0) {
                (cap ? st_.cSteps : st_.lSteps) = v;
            }
        } else if ((b1 == 0x11 && b2 == 0x02) || (b1 == 0x04 && b2 == 0x00)) {
            st_.cSide = b3 ? 1 : 0;
            if (st_.tunedCSide < 0 && b1 == 0x11 && st_.network != 0) {
                st_.tunedCSide = st_.cSide;
            }
        } else if (b1 == 0x10 && b2 == 0x43) {
            const int v = replyValue(e.bytes, Query::NetworkState);
            if (v >= 0) {
                st_.network = v;
                st_.networkAtMs = nowMs;
            }
        } else if (b1 == 0x05 && b2 == 0x01 && b4 == 0x00 && b3 <= 0x01) {
            // The toggle's reply is the new state. Bypassed: L and C are 0;
            // engaged: the reads that follow give them.
            st_.network = b3;
            st_.networkAtMs = nowMs;
            if (b3 == 0) {
                st_.capPf = 0;
                st_.indUh = 0;
                st_.cSteps = 0;
                st_.lSteps = 0;
                st_.lcAtMs = nowMs;
            } else {
                st_.cSteps = -1;  // unknown until read again
                st_.lSteps = -1;
            }
        } else if (b1 == 0x10 && b2 == 0x40) {
            const int v = measuredValue(e.bytes);
            if (v >= 0) {
                st_.swrTenths = v;
                st_.swrAtMs = nowMs;
            }
        } else if (b1 == 0x11 && b2 == 0x05) {
            const int v = replyValue(e.bytes, Query::StickyTune);
            if (v >= 0) {
                st_.stickyTune = v;
            }
        } else if (b1 == 0x11 && b2 >= 0x80 && b2 <= 0x82) {
            const int v = replyValue(e.bytes, Query::Frequency);
            if (v >= 0) {
                st_.freqKhz = v;
                st_.freqAtMs = nowMs;
            }
        }
        break;
    }
    case EventKind::BadFrame:
    case EventKind::Stray:
        break;
    }
}

namespace {
QJsonObject readingJson(const Reading& r)
{
    QJsonObject o;
    o["fwd"] = r.fwd;
    o["ref"] = r.ref;
    o["flags"] = QString::number(r.flags, 16).rightJustified(2, QLatin1Char('0')).toUpper();
    o["noValue"] = r.noValue;
    const double fw = watts(r.fwd), rw = watts(r.ref);
    if (fw >= 0) {
        o["watts"] = fw;
    }
    if (rw >= 0) {
        o["refWatts"] = rw;
    }
    if (!r.noValue) {
        const double s = swrFromWatts(fw, rw);
        if (s > 0) {
            o["swr"] = std::round(s * 100.0) / 100.0;
        }
    }
    return o;
}
}  // namespace

QJsonObject toJson(const Status& st, qint64 nowMs)
{
    QJsonObject o;
    o["type"] = "tuner";
    o["model"] = "MFJ-998";
    o["awake"] = st.awake;
    o["tuning"] = st.tuning;
    if (st.tuning) {
        o["tuneBy"] = st.tuneBy;
        o["tuneElapsedMs"] = double(nowMs - st.tuneStartMs);
    }
    if (st.flagsKnown) {
        o["antenna"] = st.antennaSel ? st.antennaSel : (flagAntenna2(st.flags) ? 2 : 1);
        // Provisional amplifier indications: raw, not an interlock.
        QJsonObject amp;
        amp["bit2"] = flagAmpBit2(st.flags);
        amp["bit3"] = flagAmpBit3(st.flags);
        o["ampFlags"] = amp;
        o["flags"] = QString::number(st.flags, 16).rightJustified(2, QLatin1Char('0')).toUpper();
    }
    if (st.network >= 0) {
        o["network"] = st.network ? "in" : "bypass";
    }
    if (st.stickyTune >= 0) {
        o["stickyTune"] = st.stickyTune == 1;
    }
    if (st.swrTenths >= 0) {
        QJsonObject w;
        w["swr"] = st.swrTenths / 10.0;
        w["agoMs"] = double(nowMs - st.swrAtMs);
        o["swrRead"] = w;
    }
    if (st.freqKhz >= 0) {
        QJsonObject f;
        f["kHz"] = st.freqKhz;
        f["agoMs"] = double(nowMs - st.freqAtMs);
        o["frequency"] = f;
    }
    if (st.live.valid) {
        o["live"] = readingJson(st.live);
    }
    if (st.lastOver.valid) {
        o["lastOver"] = readingJson(st.lastOver);
    }
    if (!st.lastTuneResult.isEmpty()) {
        QJsonObject t;
        t["result"] = st.lastTuneResult;
        t["durationMs"] = double(st.lastTuneMs);
        if (!st.lastTuneBy.isEmpty()) {
            t["by"] = st.lastTuneBy;
        }
        if (!st.lastTuneRaw.isEmpty()) {
            t["raw"] = st.lastTuneRaw;
        }
        if (st.lastTuneResult == QLatin1String("finished") && st.lastTuneSwrTenths >= 10) {
            t["swr"] = st.lastTuneSwrTenths / 10.0;
        }
        t["agoMs"] = double(nowMs - st.lastTuneEndMs);
        t["earlier"] = st.lastTuneEarlier;
        t["matchChanged"] = matchChangedSinceTune(st);
        o["lastTune"] = t;
    }
    o["tunesCompleted"] = st.tunesCompleted;
    if (st.capPf >= 0 || st.indUh >= 0 || st.antennaSel || st.cSteps >= 0 || st.lSteps >= 0 || st.cSide >= 0) {
        QJsonObject n;
        if (st.capPf >= 0) {
            n["cPf"] = st.capPf;
        }
        if (st.indUh >= 0) {
            n["lUh"] = st.indUh;
        }
        if (st.antennaSel) {
            n["antenna"] = st.antennaSel;
        }
        if (st.ampRelay >= 0) {
            n["ampRelay"] = ampRelayNow(st) == 1;
        }
        if (st.cSteps >= 0) {
            n["cSteps"] = st.cSteps;
        }
        if (st.lSteps >= 0) {
            n["lSteps"] = st.lSteps;
        }
        if (st.cSide >= 0) {
            n["cSide"] = st.cSide == 1 ? QStringLiteral("antenna") : QStringLiteral("transmitter");
        }
        if (const int mode = tuningModeNow(st); mode >= 0) {
            n["mode"] = mode == 1 ? QStringLiteral("semi")
                : mode == 0       ? QStringLiteral("auto")
                                  : QString::number(mode, 16).toUpper();
        }
        n["agoMs"] = double(nowMs - st.lcAtMs);
        if (!o.contains("antenna") && st.antennaSel) {
            o["antenna"] = st.antennaSel;
        }
        o["lc"] = n;
    }
    if (st.lastError >= 0) {
        o["lastError"] = st.lastError;
    }
    if (st.autoStatus >= 0) {
        o["telemetryMs"] = (st.autoStatus & 0xFF) * 100;  // 0 = off
    }
    o["provisional"] = false;  // BCD watts as the tuner reports them (its own calibration)
    return o;
}

}  // namespace Mfj998
}  // namespace AetherSDR
