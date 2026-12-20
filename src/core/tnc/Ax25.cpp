#include "core/tnc/Ax25.h"

namespace AetherSDR::ax25 {

namespace {

// U-frame control octets with the P/F bit (0x10) cleared. The P/F bit is OR'd
// in separately. These are the canonical AX.25 v2.x values.
constexpr quint8 kPollFinalBit = 0x10;
constexpr quint8 kCtrlUI = 0x03;
constexpr quint8 kCtrlDM = 0x0F;
constexpr quint8 kCtrlSABM = 0x2F;
constexpr quint8 kCtrlSABME = 0x6F; // AX.25 v2.2 mod-128 connect; decoded, never sent
constexpr quint8 kCtrlDISC = 0x43;
constexpr quint8 kCtrlUA = 0x63;
constexpr quint8 kCtrlFRMR = 0x87;
constexpr quint8 kCtrlXID = 0xAF;
constexpr quint8 kCtrlTEST = 0xE3;

// S-frame supervisory bits (bits 2-3).
constexpr quint8 kSupRR = 0x00;
constexpr quint8 kSupRNR = 0x04;
constexpr quint8 kSupREJ = 0x08;
constexpr quint8 kSupSREJ = 0x0C;

// AX.25 v2.2 XID constants (Format ID 0x82, Group ID 0x80).
constexpr quint8 kXidFormatId = 0x82;
constexpr quint8 kXidGroupId = 0x80;
constexpr quint8 kXidPiClasses = 2;
constexpr quint8 kXidPiHdlcOpts = 3;
constexpr quint8 kXidPiRxIfield = 6;
constexpr quint8 kXidPiRxWindow = 8;
constexpr quint8 kXidPiAckTimer = 9;
constexpr quint8 kXidPiRetries = 10;

// AX.25 v2.2 §4.3.3.7, Figure 4.6. The first octet carries bits 0..7.
// appendParam and the decoder treat the wire octets as a big-endian value.
constexpr quint32 kXidOptRej = 0x020000;
constexpr quint32 kXidOptSrej = 0x040000;
constexpr quint32 kXidOptMod8 = 0x000400;
constexpr quint32 kXidOptMod128 = 0x000800;
constexpr quint32 kXidOptExtendedAddress = 0x800000;
constexpr quint32 kXidOptTest = 0x002000;
constexpr quint32 kXidOptFcs16 = 0x008000;
constexpr quint32 kXidOptSyncTx = 0x000002;

// Classes use the same bit order. ABM + half duplex is 21 00.
constexpr quint16 kXidClassBalancedAbm = 0x0100;
constexpr quint16 kXidClassHalfDuplex = 0x2000;
constexpr quint16 kXidClassFullDuplex = 0x4000;

// Reserved SSID-octet bits 5-6, conventionally set to 1.
constexpr quint8 kSsidReserved = 0x60;

void appendAddress(QByteArray& out, const Address& addr, bool last, bool cOrHBit)
{
    QString call = addr.call.trimmed().toUpper();
    for (int i = 0; i < 6; ++i) {
        const char ch = (i < call.size()) ? call.at(i).toLatin1() : ' ';
        out.append(static_cast<char>(static_cast<quint8>(ch) << 1));
    }
    quint8 ssidByte = kSsidReserved
        | static_cast<quint8>((addr.ssid & 0x0F) << 1)
        | (last ? 0x01 : 0x00)
        | (cOrHBit ? 0x80 : 0x00);
    out.append(static_cast<char>(ssidByte));
}

std::optional<Address> readAddress(const QByteArray& frame, int offset, bool& lastOut)
{
    if (offset + 7 > frame.size())
        return std::nullopt;

    Address addr;
    for (int i = 0; i < 6; ++i) {
        const quint8 ch = static_cast<quint8>(frame.at(offset + i)) >> 1;
        if (ch < 0x20 || ch == 0x7F) {
            return std::nullopt;
        }
        if (ch != ' ') {
            addr.call.append(QLatin1Char(static_cast<char>(ch)));
        }
    }
    const quint8 ssidByte = static_cast<quint8>(frame.at(offset + 6));
    addr.ssid = (ssidByte >> 1) & 0x0F;
    addr.hasBeenRepeated = (ssidByte & 0x80) != 0;
    addr.commandResponse = (ssidByte & 0x80) != 0;
    lastOut = (ssidByte & 0x01) != 0;
    if (addr.call.isEmpty())
        return std::nullopt;
    return addr;
}

} // namespace

QString Address::toString() const
{
    const QString base = call.trimmed().toUpper();
    if (ssid == 0)
        return base;
    return QStringLiteral("%1-%2").arg(base).arg(ssid);
}

std::optional<Address> Address::parse(const QString& text)
{
    const QString trimmed = text.trimmed().toUpper();
    if (trimmed.isEmpty())
        return std::nullopt;

    Address addr;
    const int dash = trimmed.indexOf(QLatin1Char('-'));
    if (dash < 0) {
        addr.call = trimmed;
        addr.ssid = 0;
    } else {
        addr.call = trimmed.left(dash);
        bool ok = false;
        addr.ssid = trimmed.mid(dash + 1).toInt(&ok);
        if (!ok)
            return std::nullopt;
    }
    if (addr.call.isEmpty() || addr.call.size() > 6 || addr.ssid < 0 || addr.ssid > 15)
        return std::nullopt;
    return addr;
}

QString frameTypeName(FrameType type)
{
    switch (type) {
    case FrameType::I: return QStringLiteral("I");
    case FrameType::RR: return QStringLiteral("RR");
    case FrameType::RNR: return QStringLiteral("RNR");
    case FrameType::REJ: return QStringLiteral("REJ");
    case FrameType::SREJ: return QStringLiteral("SREJ");
    case FrameType::SABM: return QStringLiteral("SABM");
    case FrameType::SABME: return QStringLiteral("SABME");
    case FrameType::DISC: return QStringLiteral("DISC");
    case FrameType::DM: return QStringLiteral("DM");
    case FrameType::UA: return QStringLiteral("UA");
    case FrameType::FRMR: return QStringLiteral("FRMR");
    case FrameType::UI: return QStringLiteral("UI");
    case FrameType::XID: return QStringLiteral("XID");
    case FrameType::TEST: return QStringLiteral("TEST");
    case FrameType::Unknown: break;
    }
    return QStringLiteral("?");
}

QByteArray Frame::encode() const
{
    QByteArray out;
    out.reserve(16 + via.size() * 7 + info.size());

    const bool hasVia = !via.isEmpty();
    // Command/response sense lives in the two address C bits (AX.25 v2.x):
    // command frame  -> dest C=1, src C=0; response frame -> dest C=0, src C=1.
    appendAddress(out, dest, /*last=*/false, /*cOrH=*/command);
    appendAddress(out, src, /*last=*/!hasVia, /*cOrH=*/!command);
    for (int i = 0; i < via.size(); ++i) {
        const bool last = (i == via.size() - 1);
        appendAddress(out, via.at(i), last, via.at(i).hasBeenRepeated);
    }

    quint8 control = 0;
    bool carriesPid = false;
    switch (type) {
    case FrameType::I:
        control = static_cast<quint8>((nr & 0x07) << 5)
            | (pollFinal ? kPollFinalBit : 0)
            | static_cast<quint8>((ns & 0x07) << 1);
        carriesPid = true;
        break;
    case FrameType::RR:
    case FrameType::RNR:
    case FrameType::REJ:
    case FrameType::SREJ: {
        const quint8 sup = (type == FrameType::RR) ? kSupRR
            : (type == FrameType::RNR) ? kSupRNR
            : (type == FrameType::REJ) ? kSupREJ : kSupSREJ;
        control = static_cast<quint8>((nr & 0x07) << 5)
            | (pollFinal ? kPollFinalBit : 0) | sup | 0x01;
        break;
    }
    case FrameType::UI:
        control = kCtrlUI | (pollFinal ? kPollFinalBit : 0);
        carriesPid = true;
        break;
    case FrameType::SABM: control = kCtrlSABM | (pollFinal ? kPollFinalBit : 0); break;
    // Encodable for round-trip/test symmetry only — the data link never sends
    // SABME, because we implement the mod-8 sequence space.
    case FrameType::SABME: control = kCtrlSABME | (pollFinal ? kPollFinalBit : 0); break;
    case FrameType::DISC: control = kCtrlDISC | (pollFinal ? kPollFinalBit : 0); break;
    case FrameType::DM:   control = kCtrlDM | (pollFinal ? kPollFinalBit : 0); break;
    case FrameType::UA:   control = kCtrlUA | (pollFinal ? kPollFinalBit : 0); break;
    case FrameType::FRMR: control = kCtrlFRMR | (pollFinal ? kPollFinalBit : 0); break;
    case FrameType::XID:  control = kCtrlXID | (pollFinal ? kPollFinalBit : 0); break;
    case FrameType::TEST: control = kCtrlTEST | (pollFinal ? kPollFinalBit : 0); break;
    case FrameType::Unknown: control = kCtrlUI; carriesPid = true; break;
    }
    out.append(static_cast<char>(control));

    if (carriesPid) {
        out.append(static_cast<char>(pid));
        out.append(info);
    } else if (type == FrameType::FRMR || type == FrameType::XID || type == FrameType::TEST) {
        out.append(info); // FRMR reason / XID parameters / TEST echo payload
    }
    return out;
}

std::optional<Frame> Frame::decode(const QByteArray& rawNoFcs)
{
    // Minimum: dest(7) + src(7) + control(1).
    if (rawNoFcs.size() < 15)
        return std::nullopt;

    Frame frame;
    bool last = false;
    int offset = 0;

    auto dest = readAddress(rawNoFcs, offset, last);
    if (!dest)
        return std::nullopt;
    const bool destC = dest->commandResponse;
    frame.dest = *dest;
    offset += 7;
    if (last) // dest must not be the last address
        return std::nullopt;

    auto src = readAddress(rawNoFcs, offset, last);
    if (!src)
        return std::nullopt;
    const bool srcC = src->commandResponse;
    frame.src = *src;
    offset += 7;

    int guard = 0;
    while (!last && guard < 8) {
        auto via = readAddress(rawNoFcs, offset, last);
        if (!via) {
            return std::nullopt;
        }
        frame.via.append(*via);
        offset += 7;
        ++guard;
    }
    if (!last) {
        return std::nullopt; // more than 8 digipeaters / unterminated address block
    }

    if (offset >= rawNoFcs.size()) {
        return std::nullopt;
    }
    const quint8 control = static_cast<quint8>(rawNoFcs.at(offset++));

    // AX.25 v2.x command/response: command frame has dest C=1, src C=0.
    // Equal C-bits indicate an AX.25 v1.x frame with no wire C/R sense.
    frame.isV1 = (destC == srcC);
    frame.command = destC && !srcC ? true : (!destC && srcC ? false : true);
    frame.pollFinal = (control & kPollFinalBit) != 0;

    bool carriesPid = false;
    if ((control & 0x01) == 0x00) {
        frame.type = FrameType::I;
        frame.ns = (control >> 1) & 0x07;
        frame.nr = (control >> 5) & 0x07;
        carriesPid = true;
    } else if ((control & 0x03) == 0x01) {
        frame.nr = (control >> 5) & 0x07;
        const quint8 sup = control & 0x0C;
        frame.type = (sup == kSupRR) ? FrameType::RR
            : (sup == kSupRNR) ? FrameType::RNR
            : (sup == kSupREJ) ? FrameType::REJ
            : (sup == kSupSREJ) ? FrameType::SREJ : FrameType::Unknown;
    } else { // U frame
        const quint8 modifier = control & ~kPollFinalBit;
        switch (modifier) {
        case kCtrlUI: frame.type = FrameType::UI; carriesPid = true; break;
        case kCtrlDM: frame.type = FrameType::DM; break;
        case kCtrlSABM: frame.type = FrameType::SABM; break;
        case kCtrlSABME: frame.type = FrameType::SABME; break;
        case kCtrlDISC: frame.type = FrameType::DISC; break;
        case kCtrlUA: frame.type = FrameType::UA; break;
        case kCtrlFRMR:
            frame.type = FrameType::FRMR;
            frame.info = rawNoFcs.mid(offset);
            break;
        case kCtrlXID:
            frame.type = FrameType::XID;
            frame.info = rawNoFcs.mid(offset);
            break;
        case kCtrlTEST:
            frame.type = FrameType::TEST;
            frame.info = rawNoFcs.mid(offset);
            break;
        default: frame.type = FrameType::Unknown; break;
        }
    }

    if (carriesPid) {
        if (offset >= rawNoFcs.size())
            return std::nullopt;
        frame.pid = static_cast<quint8>(rawNoFcs.at(offset++));
        frame.info = rawNoFcs.mid(offset);
    }
    return frame;
}

Frame Frame::makeU(const Address& dest, const Address& src, FrameType u,
                   bool pollFinal, bool command)
{
    Frame f;
    f.dest = dest;
    f.src = src;
    f.type = u;
    f.pollFinal = pollFinal;
    f.command = command;
    return f;
}

Frame Frame::makeS(const Address& dest, const Address& src, FrameType s,
                   int nr, bool pollFinal, bool command)
{
    Frame f;
    f.dest = dest;
    f.src = src;
    f.type = s;
    f.nr = nr & 0x07;
    f.pollFinal = pollFinal;
    f.command = command;
    return f;
}

Frame Frame::makeI(const Address& dest, const Address& src, int ns, int nr,
                   bool pollFinal, const QByteArray& info, quint8 pid)
{
    Frame f;
    f.dest = dest;
    f.src = src;
    f.type = FrameType::I;
    f.ns = ns & 0x07;
    f.nr = nr & 0x07;
    f.pollFinal = pollFinal;
    f.command = true; // I frames are always commands
    f.pid = pid;
    f.info = info;
    return f;
}

Frame Frame::makeUI(const Address& dest, const Address& src,
                    const QVector<Address>& via, const QByteArray& info, quint8 pid)
{
    Frame f;
    f.dest = dest;
    f.src = src;
    f.via = via;
    f.type = FrameType::UI;
    f.pollFinal = false;
    f.command = true;
    f.pid = pid;
    f.info = info;
    return f;
}

QByteArray encodeXidInfo(const XidParams& params)
{
    QByteArray body;
    auto appendParam = [&](quint8 pi, quint32 val, int width) {
        body.append(static_cast<char>(pi));
        body.append(static_cast<char>(width));
        for (int shift = (width - 1) * 8; shift >= 0; shift -= 8) {
            body.append(static_cast<char>((val >> shift) & 0xFF));
        }
    };

    const quint16 classes = kXidClassBalancedAbm
        | (params.halfDuplex ? kXidClassHalfDuplex : kXidClassFullDuplex);
    appendParam(kXidPiClasses, classes, 2);

    quint32 opts = kXidOptExtendedAddress | kXidOptTest | kXidOptFcs16 | kXidOptSyncTx;
    if (params.rejSupported) {
        opts |= kXidOptRej;
    }
    if (params.srejSupported) {
        opts |= kXidOptSrej;
    }
    if (params.mod8) {
        opts |= kXidOptMod8;
    }
    if (params.mod128) {
        opts |= kXidOptMod128;
    }
    appendParam(kXidPiHdlcOpts, opts, 3);

    if (params.rxPaclenBytes > 0) {
        appendParam(kXidPiRxIfield, static_cast<quint32>(params.rxPaclenBytes * 8), 2);
    }
    if (params.rxWindow > 0) {
        appendParam(kXidPiRxWindow, static_cast<quint32>(params.rxWindow), 1);
    }
    if (params.t1Ms > 0) {
        appendParam(kXidPiAckTimer, static_cast<quint32>(params.t1Ms), 2);
    }
    if (params.n2Retries > 0) {
        appendParam(kXidPiRetries, static_cast<quint32>(params.n2Retries), 1);
    }

    QByteArray out;
    out.reserve(4 + body.size());
    out.append(static_cast<char>(kXidFormatId));
    out.append(static_cast<char>(kXidGroupId));
    out.append(static_cast<char>((body.size() >> 8) & 0xFF));
    out.append(static_cast<char>(body.size() & 0xFF));
    out.append(body);
    return out;
}

std::optional<XidParams> decodeXidInfo(const QByteArray& info)
{
    if (info.size() < 4) {
        return std::nullopt;
    }
    if (static_cast<quint8>(info.at(0)) != kXidFormatId
        || static_cast<quint8>(info.at(1)) != kXidGroupId) {
        return std::nullopt;
    }
    const int groupLen = (static_cast<quint8>(info.at(2)) << 8)
        | static_cast<quint8>(info.at(3));
    if (4 + groupLen > info.size()) {
        return std::nullopt;
    }

    XidParams params;
    int pos = 4;
    const int end = 4 + groupLen;
    while (pos + 2 <= end) {
        const quint8 pi = static_cast<quint8>(info.at(pos));
        const int pl = static_cast<quint8>(info.at(pos + 1));
        pos += 2;
        if (pos + pl > end) {
            return std::nullopt;
        }
        quint32 val = 0;
        const int readLen = std::min(pl, 4);
        for (int i = 0; i < readLen; ++i) {
            val = (val << 8) | static_cast<quint8>(info.at(pos + i));
        }
        pos += pl;

        switch (pi) {
        case kXidPiClasses:
            if (pl != 2) { return std::nullopt; }
            params.halfDuplex = (val & kXidClassFullDuplex) == 0;
            break;
        case kXidPiHdlcOpts:
            if (pl != 3) { return std::nullopt; }
            params.hdlcOptionsPresent = true;
            params.rejSupported = (val & kXidOptRej) != 0;
            params.srejSupported = (val & kXidOptSrej) != 0;
            params.mod8 = (val & kXidOptMod8) != 0;
            params.mod128 = (val & kXidOptMod128) != 0;
            break;
        case kXidPiRxIfield:
            params.rxPaclenBytes = static_cast<int>(val / 8);
            break;
        case kXidPiRxWindow:
            params.rxWindow = static_cast<int>(val);
            break;
        case kXidPiAckTimer:
            params.t1Ms = static_cast<int>(val);
            break;
        case kXidPiRetries:
            params.n2Retries = static_cast<int>(val);
            break;
        default:
            break;
        }
    }
    if (pos != end) { return std::nullopt; }
    return params;
}

} // namespace AetherSDR::ax25
