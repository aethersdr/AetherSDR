#include "core/tnc/TncTerminal.h"

#include "core/tnc/Ax25Connection.h"
#include "core/tnc/HeardList.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QStringList>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <utility>

namespace AetherSDR {

using ax25::Address;
using ax25::Frame;

namespace {

QString humanBytes(quint64 n)
{
    if (n < 1024) {
        return QStringLiteral("%1").arg(n);
    }
    if (n < 1024 * 1024) {
        return QStringLiteral("%1k").arg(n / 1024.0, 0, 'f', 1);
    }
    return QStringLiteral("%1M").arg(n / (1024.0 * 1024.0), 0, 'f', 1);
}

QString formatAutoValue(int overrideVal, const QString& derivedText, const QString& unit = QString())
{
    if (overrideVal <= 0) {
        return QStringLiteral("Auto (%1)").arg(derivedText);
    }
    return unit.isEmpty() ? QString::number(overrideVal)
                          : QStringLiteral("%1%2").arg(overrideVal).arg(unit);
}

bool parseOnOff(const QString& arg, bool& outValue)
{
    if (arg.compare(QLatin1String("ON"), Qt::CaseInsensitive) == 0
        || arg == QLatin1String("1")) {
        outValue = true;
        return true;
    }
    if (arg.compare(QLatin1String("OFF"), Qt::CaseInsensitive) == 0
        || arg == QLatin1String("0")) {
        outValue = false;
        return true;
    }
    return false;
}

QString matchCase(const QString& typedPrefix, const QString& candidate)
{
    if (typedPrefix.isEmpty()) {
        return candidate;
    }
    bool allLower = true;
    bool hasAlpha = false;
    for (QChar ch : typedPrefix) {
        if (ch.isLetter()) {
            hasAlpha = true;
            if (ch.isUpper()) {
                allLower = false;
                break;
            }
        }
    }
    const QString tail = candidate.mid(typedPrefix.size());
    return typedPrefix + (hasAlpha && allLower ? tail.toLower() : tail);
}

// ANSI SGR helpers for formatted CP437 diagnostic tables.
constexpr int kTableInnerWidth = 76; // 78 total columns including left/right ║

QString stripAnsi(const QString& text)
{
    if (!text.contains(QLatin1Char('\x1B'))) {
        return text;
    }
    QString out;
    out.reserve(text.size());
    for (int i = 0; i < text.size(); ++i) {
        if (text.at(i).unicode() == 0x1B && i + 1 < text.size()
            && text.at(i + 1).unicode() == u'[') {
            i += 2;
            while (i < text.size()) {
                const char16_t c = text.at(i).unicode();
                if (c >= 0x40 && c <= 0x7E) {
                    break;
                }
                ++i;
            }
            continue;
        }
        out.append(text.at(i));
    }
    return out;
}

int visibleLength(const QString& ansiText)
{
    return stripAnsi(ansiText).size();
}

QString sgr(const char* code, const QString& text)
{
    return QStringLiteral("\x1B[%1m%2\x1B[0m").arg(QLatin1String(code), text);
}

QString borderText(const QString& s) { return sgr("36", s); }
QString headerText(const QString& s) { return sgr("1;36", s); }
QString keyText(const QString& s)    { return sgr("36", s); }
QString valText(const QString& s)    { return sgr("1;37", s); }
QString softText(const QString& s)   { return sgr("37", s); }
QString mutedText(const QString& s)  { return sgr("1;30", s); }
QString okText(const QString& s)     { return sgr("1;32", s); }
QString warnText(const QString& s)   { return sgr("1;33", s); }
QString alertText(const QString& s)  { return sgr("1;31", s); }

QString fitPlain(const QString& text, int width)
{
    if (text.size() <= width) {
        return text.leftJustified(width);
    }
    if (width <= 1) {
        return text.left(width);
    }
    return text.left(width - 1) + QChar(0x2026);
}

QString padAnsi(const QString& ansiText, int width)
{
    const int vis = visibleLength(ansiText);
    if (vis >= width) {
        return ansiText;
    }
    return ansiText + QString(width - vis, QLatin1Char(' '));
}

QString boxRow(const QString& inner)
{
    return borderText(QStringLiteral("\u2551"))
        + padAnsi(inner, kTableInnerWidth)
        + borderText(QStringLiteral("\u2551"));
}

QString boxTitleRow(const QString& title, const QString& rightHint)
{
    const QString left = QLatin1Char(' ') + headerText(title);
    const QString right = rightHint.isEmpty() ? QString() : mutedText(rightHint) + QLatin1Char(' ');
    const int gap = std::max(1, kTableInnerWidth - visibleLength(left) - visibleLength(right));
    return boxRow(left + QString(gap, QLatin1Char(' ')) + right);
}

QString boxTop()
{
    return borderText(QStringLiteral("\u2554") + QString(kTableInnerWidth, QChar(0x2550))
                      + QStringLiteral("\u2557"));
}

QString boxDoubleMid()
{
    return borderText(QStringLiteral("\u2560") + QString(kTableInnerWidth, QChar(0x2550))
                      + QStringLiteral("\u2563"));
}

QString boxSingleDiv()
{
    return borderText(QStringLiteral("\u255F") + QString(kTableInnerWidth, QChar(0x2500))
                      + QStringLiteral("\u2562"));
}

QString boxBottom()
{
    return borderText(QStringLiteral("\u255A") + QString(kTableInnerWidth, QChar(0x2550))
                      + QStringLiteral("\u255D"));
}

QString boxGridRule(QChar left, QChar fill, QChar join, QChar right,
                    std::initializer_list<int> widths)
{
    QString line;
    line.reserve(kTableInnerWidth + 2);
    line.append(left);
    bool first = true;
    for (int w : widths) {
        if (!first) {
            line.append(join);
        }
        first = false;
        line.append(QString(w, fill));
    }
    line.append(right);
    return borderText(line);
}

QString boxCells(std::initializer_list<std::pair<QString, int>> cells)
{
    QString inner;
    bool first = true;
    for (const auto& cell : cells) {
        if (!first) {
            inner += borderText(QStringLiteral("\u2502"));
        }
        first = false;
        inner += padAnsi(cell.first, cell.second);
    }
    return boxRow(inner);
}

QString charsetName(AnsiTerminalBuffer::Charset charset)
{
    switch (charset) {
    case AnsiTerminalBuffer::Charset::Cp437:
        return QStringLiteral("CP437");
    case AnsiTerminalBuffer::Charset::Utf8:
        return QStringLiteral("UTF8");
    case AnsiTerminalBuffer::Charset::Latin1:
        return QStringLiteral("LATIN1");
    }
    return QStringLiteral("CP437");
}

QString sanitizeCallForCompletion(const QString& raw)
{
    QString out;
    out.reserve(raw.size());
    for (QChar ch : raw) {
        if (ch.unicode() >= 0x20 && ch.unicode() < 0x7F) {
            out.append(ch);
        }
    }
    return out;
}

} // namespace

TncTerminal::TncTerminal(QObject* parent)
    : QObject(parent)
{
    m_link = new Ax25Connection(this);
    m_link->setMaxRetries(kDefaultMaxRetries);
    setLinkProfile(ax25::LinkTimingProfile::forBaud(1200));

    connect(m_link, &Ax25Connection::sendFrame, this, [this](const QByteArray& frame) {
        emit transmitFrame(frame, m_txProgram.derive());
    });
    connect(m_link, &Ax25Connection::activity, this, &TncTerminal::onLinkActivity);
    connect(m_link, &Ax25Connection::connected, this, &TncTerminal::onLinkConnected);
    connect(m_link, &Ax25Connection::disconnected, this, &TncTerminal::onLinkDisconnected);
    connect(m_link, &Ax25Connection::connectFailed, this, &TncTerminal::onLinkConnectFailed);
    connect(m_link, &Ax25Connection::dataReceived, this, &TncTerminal::onLinkData);
}

TncTerminal::~TncTerminal()
{
    // Parent dialog slots and child views may already be gone when
    // QWidget::~QWidget() deletes this child. Flush and close the log file
    // without emitting output().
    const QSignalBlocker blocker(this);
    setLogging(false);
}

void TncTerminal::setMyCall(const QString& callWithSsid)
{
    auto parsed = Address::parse(callWithSsid.trimmed());
    m_myCall = parsed ? *parsed : Address{};
    m_link->setLocalAddress(m_myCall);
    if (m_conokEnabled) {
        if (!m_myCall.isValid()) {
            setConokEnabled(false);
        } else if (m_conokValidator) {
            const QString err = m_conokValidator();
            if (!err.isEmpty()) {
                setConokEnabled(false);
                emitLine(QStringLiteral("*** CONOK disabled: %1").arg(err), OutputKind::System);
            }
        }
    }
    emit stateChanged();
}

QString TncTerminal::myCall() const
{
    return m_myCall.isValid() ? m_myCall.toString() : QString();
}

bool TncTerminal::hasMyCall() const
{
    return m_myCall.isValid();
}

void TncTerminal::setLastPeerCall(const QString& call)
{
    m_lastPeerCall = call.trimmed().toUpper();
}

void TncTerminal::setEscapeChar(QChar c)
{
    if (!c.isNull()) {
        m_escape = c;
    }
}

void TncTerminal::setRetryTimeoutMs(int t1) { m_link->setRetryTimeoutMs(t1); }
void TncTerminal::setMaxRetries(int n2) { m_link->setMaxRetries(std::clamp(n2, 1, kMaxTries)); }
void TncTerminal::setPaclen(int bytes) { m_link->setPaclen(bytes); }

void TncTerminal::setRetryOverrideSecs(int secs)
{
    m_retryOverrideSecs = std::clamp(secs, kAutoTiming, kMaxRetrySecs);
    if (m_retryOverrideSecs == kAutoTiming) {
        m_link->setRetryTimeoutMs(m_link->recommendedRetryTimeoutMs());
    } else {
        m_link->setRetryTimeoutMs(m_retryOverrideSecs * 1000);
    }
    emit stateChanged();
}

int TncTerminal::maxRetries() const
{
    return m_link->maxRetries();
}

void TncTerminal::setPaclenOverride(int bytes)
{
    if (bytes <= 0) {
        m_paclenOverride = kAutoTiming;
        m_link->setPaclen(recommendedPaclen());
    } else {
        m_paclenOverride = std::clamp(bytes, kMinPaclen, kMaxPaclen);
        m_link->setPaclen(m_paclenOverride);
    }
    emit stateChanged();
}

void TncTerminal::setTxDelayFlags(int flags)
{
    m_txDelayFlags = std::clamp(flags, kAutoTiming, kMaxTxDelayFlags);
    emit stateChanged();
}

void TncTerminal::setTxTailMs(int ms)
{
    m_txTailMs = std::clamp(ms, 0, kMaxTxTailMs);
    emit stateChanged();
}

void TncTerminal::setMonitorEnabled(bool on)
{
    if (m_monitorEnabled == on) {
        return;
    }
    m_monitorEnabled = on;
    emit stateChanged();
}

void TncTerminal::setAnsiEnabled(bool on)
{
    if (m_ansiEnabled == on) {
        return;
    }
    m_ansiEnabled = on;
    emit stateChanged();
}

void TncTerminal::setCharset(AnsiTerminalBuffer::Charset charset)
{
    if (m_charset == charset) {
        return;
    }
    m_charset = charset;
    emit stateChanged();
}

void TncTerminal::setConokEnabled(bool on)
{
    if (on && !m_myCall.isValid()) {
        return;
    }
    if (m_conokEnabled == on) {
        return;
    }
    m_conokEnabled = on;
    emit conokChanged(m_conokEnabled);
    emit stateChanged();
}

void TncTerminal::reportLocalNotice(const QString& text)
{
    if (!text.isEmpty()) {
        emitLine(text, OutputKind::System);
    }
}

TncTerminal::AirtimeEstimate TncTerminal::estimateAirtime(const QString& text) const
{
    AirtimeEstimate est;
    if (text.isEmpty()) {
        return est;
    }
    const QStringList lines = text.split(QLatin1Char('\n'));
    const int paclen = std::max(1, m_link ? m_link->paclen() : recommendedPaclen());
    const int rttMs = std::max(1, expectedRoundTripMs());
    est.lines = lines.size();
    for (const QString& line : lines) {
        const int lineBytes = AnsiTerminalBuffer::encodeString(line, m_charset).size() + 1;
        est.bytes += lineBytes;
        est.frames += (lineBytes + paclen - 1) / paclen;
    }
    est.estimatedMs = est.frames * rttMs;
    return est;
}

void TncTerminal::setLinkProfile(const ax25::LinkTimingProfile& profile)
{
    m_link->setLinkProfile(profile);
    m_link->setPaclen(m_paclenOverride > 0
                          ? m_paclenOverride
                          : ax25::recommendedPaclen(profile.baud));
    m_link->applyRecommendedTimers();
    if (m_retryOverrideSecs > 0) {
        m_link->setRetryTimeoutMs(m_retryOverrideSecs * 1000);
    }
}

int TncTerminal::recommendedRetryTimeoutMs() const { return m_link->recommendedRetryTimeoutMs(); }

int TncTerminal::recommendedPaclen() const
{
    return ax25::recommendedPaclen(m_link->linkProfile().baud);
}

int TncTerminal::expectedRoundTripMs() const { return m_link->expectedRoundTripMs(); }
int TncTerminal::idlePollMs() const { return m_link->idlePollMs(); }

bool TncTerminal::isConnected() const
{
    return m_link->isConnected();
}

QString TncTerminal::peerCall() const
{
    const Address peer = m_link->remoteAddress();
    return peer.isValid() ? peer.toString() : QString();
}

QString TncTerminal::statusSummary() const
{
    if (m_link->isConnected()) {
        return QStringLiteral("Connected to %1").arg(peerCall());
    }
    if (m_connecting) {
        return QStringLiteral("Connecting to %1...").arg(peerCall());
    }
    if (!m_myCall.isValid()) {
        return QStringLiteral("Set MYCALL to begin");
    }
    if (m_conokEnabled) {
        return QStringLiteral("Listening (CONOK) — %1").arg(myCall());
    }
    return QStringLiteral("Disconnected — %1 ready").arg(myCall());
}

QString TncTerminal::linkStats() const
{
    QString stats = QStringLiteral("TX %1  RX %2")
        .arg(humanBytes(m_txBytes), humanBytes(m_rxBytes));
    if (m_link->state() != Ax25Connection::State::Disconnected) {
        const auto& s = m_link->stats();
        stats = QStringLiteral("V(S)=%1 V(R)=%2  retry %3/%4  drop %5 resent %6  %7")
            .arg(m_link->sendSeq())
            .arg(m_link->recvSeq())
            .arg(m_link->retries())
            .arg(m_link->maxRetries())
            .arg(s.iDropped)
            .arg(s.iResent)
            .arg(stats);
    }
    return stats;
}

QString TncTerminal::compactTelemetry() const
{
    if (m_link->state() != Ax25Connection::State::Disconnected) {
        const auto& s = m_link->stats();
        QString third;
        if (m_link->retries() > 0) {
            third = QStringLiteral("RETRY %1/%2")
                .arg(m_link->retries())
                .arg(m_link->maxRetries());
        } else if (s.rttSamples > 0) {
            third = QStringLiteral("RTT %1s").arg(s.averageRttMs() / 1000.0, 0, 'f', 1);
        } else {
            third = QStringLiteral("TX %1 · RX %2")
                .arg(humanBytes(m_txBytes), humanBytes(m_rxBytes));
        }
        return QStringLiteral("V(S) %1  ·  V(R) %2  ·  %3")
            .arg(m_link->sendSeq())
            .arg(m_link->recvSeq())
            .arg(third);
    }

    const QString t1 = m_retryOverrideSecs == kAutoTiming
        ? QStringLiteral("T1 Auto")
        : QStringLiteral("T1 %1s").arg(m_retryOverrideSecs);
    const QString pac = QStringLiteral("PAC %1")
        .arg(m_paclenOverride == kAutoTiming ? recommendedPaclen() : m_paclenOverride);
    const QString txd = QStringLiteral("TXD %1").arg(effectiveTxDelayFlags());
    return QStringLiteral("%1  ·  %2  ·  %3").arg(t1, pac, txd);
}

bool TncTerminal::isLogging() const
{
    return m_logFile != nullptr;
}

bool TncTerminal::requiresTxAuthorization(const QString& rawLine) const
{
    if (m_mode == Mode::Converse) {
        if (rawLine.size() == 1 && rawLine.at(0) == m_escape) {
            return false;
        }
        return true;
    }
    const QString line = rawLine.trimmed();
    if (line.isEmpty()) {
        return false;
    }
    const int sp = line.indexOf(QLatin1Char(' '));
    const QString verb = (sp < 0 ? line : line.left(sp)).toUpper();
    if (verb == QLatin1String("CONOK")) {
        const QString args = (sp < 0 ? QString() : line.mid(sp + 1).trimmed());
        bool wantOn = false;
        return !args.isEmpty() && parseOnOff(args, wantOn) && wantOn;
    }
    return verb == QLatin1String("C")
        || verb == QLatin1String("CONNECT")
        || verb == QLatin1String("D")
        || verb == QLatin1String("DISC")
        || verb == QLatin1String("DISCONNECT")
        || verb == QLatin1String("B")
        || verb == QLatin1String("BYE");
}

QStringList TncTerminal::completionCandidates(const QString& input) const
{
    if (m_mode != Mode::Command) {
        return {};
    }

    static const QStringList kCommands = {
        QStringLiteral("CONNECT"),
        QStringLiteral("CONOK"),
        QStringLiteral("BYE"),
        QStringLiteral("CONV"),
        QStringLiteral("STATUS"),
        QStringLiteral("MYCALL"),
        QStringLiteral("MHEARD"),
        QStringLiteral("DISP"),
        QStringLiteral("FRACK"),
        QStringLiteral("RETRY"),
        QStringLiteral("PACLEN"),
        QStringLiteral("TXDELAY"),
        QStringLiteral("TXTAIL"),
        QStringLiteral("MONITOR"),
        QStringLiteral("LOG"),
        QStringLiteral("ANSI"),
        QStringLiteral("CHARSET"),
        QStringLiteral("ESCAPE"),
        QStringLiteral("CLEAR"),
        QStringLiteral("HELP"),
    };

    const int firstSpace = input.indexOf(QLatin1Char(' '));
    if (firstSpace < 0) {
        const QString prefix = input.trimmed();
        if (prefix.isEmpty()) {
            return {};
        }
        QStringList matches;
        for (const QString& cmd : kCommands) {
            if (cmd.startsWith(prefix, Qt::CaseInsensitive)
                && cmd.compare(prefix, Qt::CaseInsensitive) != 0) {
                matches.append(matchCase(prefix, cmd));
            }
        }
        return matches;
    }

    const QString verb = input.left(firstSpace).trimmed().toUpper();
    const QString afterVerb = input.mid(firstSpace + 1);

    if (verb == QLatin1String("C") || verb == QLatin1String("CONNECT")) {
        // Complete the final token (callsign or VIA digipeater) against heard
        // stations + last dialed peer.
        int tokenStart = input.size();
        while (tokenStart > firstSpace + 1
               && input.at(tokenStart - 1) != QLatin1Char(' ')
               && input.at(tokenStart - 1) != QLatin1Char(',')) {
            --tokenStart;
        }
        const QString head = input.left(tokenStart);
        const QString token = input.mid(tokenStart);

        QStringList calls;
        if (m_heard) {
            const auto stations = m_heard->stations(25);
            for (const auto& s : stations) {
                const QString c = sanitizeCallForCompletion(s.station.toString());
                if (!c.isEmpty() && !calls.contains(c, Qt::CaseInsensitive)) {
                    calls.append(c);
                }
            }
        }
        if (!m_lastPeerCall.isEmpty() && !calls.contains(m_lastPeerCall, Qt::CaseInsensitive)) {
            calls.append(m_lastPeerCall);
        }

        QStringList matches;
        for (const QString& call : calls) {
            if (token.isEmpty()) {
                matches.append(head + call);
            } else if (call.startsWith(token, Qt::CaseInsensitive)
                       && call.compare(token, Qt::CaseInsensitive) != 0) {
                matches.append(head + matchCase(token, call));
            }
        }
        return matches;
    }

    const QString arg = afterVerb.trimmed();
    const QString head = input.left(firstSpace + 1);
    auto matchWords = [&](const QStringList& words) -> QStringList {
        QStringList matches;
        for (const QString& w : words) {
            if (arg.isEmpty()) {
                matches.append(head + w);
            } else if (w.startsWith(arg, Qt::CaseInsensitive)
                       && w.compare(arg, Qt::CaseInsensitive) != 0) {
                matches.append(head + matchCase(arg, w));
            }
        }
        return matches;
    };

    if (verb == QLatin1String("LOG") || verb == QLatin1String("MONITOR")
        || verb == QLatin1String("MON") || verb == QLatin1String("M")
        || verb == QLatin1String("ANSI") || verb == QLatin1String("CONOK")) {
        return matchWords({QStringLiteral("ON"), QStringLiteral("OFF")});
    }
    if (verb == QLatin1String("CHARSET")) {
        return matchWords({QStringLiteral("CP437"), QStringLiteral("LATIN1"), QStringLiteral("UTF8")});
    }
    if (verb == QLatin1String("FRACK") || verb == QLatin1String("T1")
        || verb == QLatin1String("PACLEN") || verb == QLatin1String("TXDELAY")
        || verb == QLatin1String("TXD")) {
        return matchWords({QStringLiteral("AUTO")});
    }

    return {};
}

QString TncTerminal::completeInput(const QString& input) const
{
    const QStringList matches = completionCandidates(input);
    return matches.isEmpty() ? QString() : matches.first();
}

void TncTerminal::onMonitorFrame(const QString& formattedLine)
{
    if (!m_monitorEnabled || m_mode != Mode::Command || formattedLine.isEmpty()) {
        return;
    }
    emitLine(formattedLine, OutputKind::Monitor);
}

void TncTerminal::onAirFrame(const QByteArray& rawNoFcs)
{
    auto frame = Frame::decode(rawNoFcs);
    if (!frame) {
        return;
    }
    if (m_link->state() == Ax25Connection::State::Disconnected && !m_connecting) {
        if (!m_conokEnabled || !m_txProgram.valid()) {
            return;
        }
        if (frame->type != ax25::FrameType::SABM && frame->type != ax25::FrameType::SABME) {
            return;
        }
    }
    m_link->onFrameReceived(*frame);
}

void TncTerminal::submitLine(const QString& line)
{
    if (m_mode == Mode::Converse) {
        if (line.size() == 1 && line.at(0) == m_escape) {
            enterCommandMode();
            return;
        }
        sendToPeer(line);
        return;
    }
    handleCommand(line);
}

void TncTerminal::enterCommandMode()
{
    if (m_mode == Mode::Command) {
        return;
    }
    setMode(Mode::Command);
    emitLine(QStringLiteral("*** Command mode (link still up — K to resume, BYE to disconnect)"),
             OutputKind::System);
}

void TncTerminal::disconnectLink()
{
    if (m_link->state() == Ax25Connection::State::Disconnected) {
        emitLine(QStringLiteral("*** Not connected"), OutputKind::System);
        return;
    }
    emitLine(QStringLiteral("*** Disconnecting from %1...").arg(peerCall()), OutputKind::System);
    m_link->disconnect();
}

void TncTerminal::reset()
{
    m_connecting = false;
    m_failureReported = false;
    m_link->reset();
    setMode(Mode::Command);
    emit linkIdle();
}

void TncTerminal::printHelp()
{
    cmdHelp();
}

void TncTerminal::printDisp()
{
    cmdDisp();
}

void TncTerminal::handleCommand(const QString& rawLine)
{
    const QString line = rawLine.trimmed();
    if (line.isEmpty()) {
        return;
    }

    const int sp = line.indexOf(QLatin1Char(' '));
    const QString verb = (sp < 0 ? line : line.left(sp)).toUpper();
    const QString args = (sp < 0 ? QString() : line.mid(sp + 1).trimmed());

    if (verb == QLatin1String("C") || verb == QLatin1String("CONNECT")) {
        if (m_link->state() != Ax25Connection::State::Disconnected) {
            emitLine(QStringLiteral("*** Already %1 — BYE first")
                .arg(m_link->isConnected() ? QStringLiteral("connected")
                                           : QStringLiteral("connecting")),
                OutputKind::System);
            return;
        }
        if (!m_myCall.isValid()) {
            emitLine(QStringLiteral("*** Set MYCALL first (MYCALL <yourcall>)"), OutputKind::System);
            return;
        }
        QString destText = args;
        QVector<ax25::Address> via;
        const QStringList tokens = args.split(QRegularExpression(QStringLiteral("[\\s,]+")),
                                              Qt::SkipEmptyParts);
        if (!tokens.isEmpty()) {
            destText = tokens.first();
            int i = 1;
            if (i < tokens.size()
                && (tokens.at(i).compare(QLatin1String("VIA"), Qt::CaseInsensitive) == 0
                    || tokens.at(i).compare(QLatin1String("V"), Qt::CaseInsensitive) == 0)) {
                ++i;
            }
            for (; i < tokens.size() && via.size() < 8; ++i) {
                auto hop = Address::parse(tokens.at(i));
                if (!hop) {
                    emitLine(QStringLiteral("*** Invalid digipeater: %1").arg(tokens.at(i)),
                             OutputKind::System);
                    return;
                }
                via.append(*hop);
            }
        }
        auto peer = Address::parse(destText);
        if (!peer) {
            emitLine(QStringLiteral("*** Usage: CONNECT <call> [VIA <digi>[,<digi>...]]"),
                     OutputKind::System);
            return;
        }
        m_connecting = true;
        m_failureReported = false;
        m_lastPeerCall = peer->toString();
        QString viaText;
        if (!via.isEmpty()) {
            QStringList vs;
            for (const auto& h : via) {
                vs << h.toString();
            }
            viaText = QStringLiteral(" via %1").arg(vs.join(QLatin1Char(',')));
        }
        emitLine(QStringLiteral("*** Connecting to %1%2 as %3...")
            .arg(peer->toString(), viaText, myCall()), OutputKind::System);
        emit connectRequested(peer->toString());
        emit stateChanged();
        m_link->connectTo(*peer, via);
        return;
    }

    if (verb == QLatin1String("CONOK")) {
        if (args.isEmpty()) {
            emitLine(QStringLiteral("CONOK %1")
                .arg(m_conokEnabled ? QStringLiteral("ON") : QStringLiteral("OFF")),
                OutputKind::CommandResult);
            return;
        }
        bool nextOn = false;
        if (!parseOnOff(args, nextOn)) {
            emitLine(QStringLiteral("*** Usage: CONOK [ON|OFF]"), OutputKind::System);
            return;
        }
        if (nextOn) {
            if (!m_myCall.isValid()) {
                emitLine(QStringLiteral("*** Set MYCALL first (MYCALL <yourcall>)"),
                         OutputKind::System);
                return;
            }
            if (m_conokValidator) {
                const QString err = m_conokValidator();
                if (!err.isEmpty()) {
                    emitLine(QStringLiteral("*** %1").arg(err), OutputKind::System);
                    return;
                }
            }
            setConokEnabled(true);
            emitLine(QStringLiteral("*** CONOK ON \u2014 accepting inbound AX.25 connects as %1")
                .arg(myCall()), OutputKind::System);
        } else {
            setConokEnabled(false);
            emitLine(QStringLiteral("*** CONOK OFF \u2014 ignoring inbound AX.25 connects"),
                     OutputKind::System);
        }
        return;
    }

    if (verb == QLatin1String("D") || verb == QLatin1String("DISC")
        || verb == QLatin1String("DISCONNECT") || verb == QLatin1String("B")
        || verb == QLatin1String("BYE")) {
        disconnectLink();
        return;
    }

    if (verb == QLatin1String("CONV") || verb == QLatin1String("CONVERSE")
        || verb == QLatin1String("K")) {
        if (!m_link->isConnected()) {
            emitLine(QStringLiteral("*** Not connected — CONNECT first"), OutputKind::System);
            return;
        }
        setMode(Mode::Converse);
        emitLine(QStringLiteral("*** Converse mode — Ctrl-C or '%1' returns to command mode")
            .arg(m_escape), OutputKind::System);
        return;
    }

    if (verb == QLatin1String("S") || verb == QLatin1String("STATUS")) {
        cmdStatus();
        return;
    }

    if (verb == QLatin1String("DISP") || verb == QLatin1String("SHOW")
        || verb == QLatin1String("PARAMS")) {
        cmdDisp();
        return;
    }

    if (verb == QLatin1String("MYCALL") || verb == QLatin1String("MY")) {
        if (args.isEmpty()) {
            emitLine(QStringLiteral("MYCALL %1")
                .arg(m_myCall.isValid() ? myCall() : QStringLiteral("(unset)")),
                OutputKind::CommandResult);
            return;
        }
        auto call = Address::parse(args);
        if (!call) {
            emitLine(QStringLiteral("*** Invalid callsign: %1").arg(args), OutputKind::System);
            return;
        }
        setMyCall(args);
        emit configChanged();
        emitLine(QStringLiteral("*** MYCALL set to %1").arg(myCall()), OutputKind::System);
        return;
    }

    if (verb == QLatin1String("MHEARD") || verb == QLatin1String("MH")
        || verb == QLatin1String("JHEARD") || verb == QLatin1String("J")) {
        cmdMheard();
        return;
    }

    if (verb == QLatin1String("FRACK") || verb == QLatin1String("T1")) {
        if (args.isEmpty()) {
            const QString derived = QStringLiteral("%1s").arg(recommendedRetryTimeoutMs() / 1000);
            emitLine(QStringLiteral("FRACK %1")
                .arg(formatAutoValue(m_retryOverrideSecs, derived, QStringLiteral("s"))),
                OutputKind::CommandResult);
            return;
        }
        if (args.compare(QLatin1String("AUTO"), Qt::CaseInsensitive) == 0) {
            setRetryOverrideSecs(kAutoTiming);
            emit configChanged();
            emitLine(QStringLiteral("*** FRACK set to Auto (%1s)")
                .arg(recommendedRetryTimeoutMs() / 1000), OutputKind::System);
            return;
        }
        bool ok = false;
        const int secs = args.toInt(&ok);
        if (!ok || secs < 0 || secs > kMaxRetrySecs) {
            emitLine(QStringLiteral("*** Usage: FRACK <1-%1|AUTO>").arg(kMaxRetrySecs),
                     OutputKind::System);
            return;
        }
        setRetryOverrideSecs(secs);
        emit configChanged();
        emitLine(secs == 0
            ? QStringLiteral("*** FRACK set to Auto (%1s)").arg(recommendedRetryTimeoutMs() / 1000)
            : QStringLiteral("*** FRACK set to %1s").arg(secs), OutputKind::System);
        return;
    }

    if (verb == QLatin1String("RETRY") || verb == QLatin1String("N2")) {
        if (args.isEmpty()) {
            emitLine(QStringLiteral("RETRY %1").arg(maxRetries()), OutputKind::CommandResult);
            return;
        }
        bool ok = false;
        const int tries = args.toInt(&ok);
        if (!ok || tries < 1 || tries > kMaxTries) {
            emitLine(QStringLiteral("*** Usage: RETRY <1-%1>").arg(kMaxTries), OutputKind::System);
            return;
        }
        setMaxRetries(tries);
        emit configChanged();
        emitLine(QStringLiteral("*** RETRY set to %1").arg(maxRetries()), OutputKind::System);
        return;
    }

    if (verb == QLatin1String("PACLEN")) {
        if (args.isEmpty()) {
            emitLine(QStringLiteral("PACLEN %1")
                .arg(formatAutoValue(m_paclenOverride, QString::number(recommendedPaclen()))),
                OutputKind::CommandResult);
            return;
        }
        if (args.compare(QLatin1String("AUTO"), Qt::CaseInsensitive) == 0) {
            setPaclenOverride(kAutoTiming);
            emit configChanged();
            emitLine(QStringLiteral("*** PACLEN set to Auto (%1)").arg(recommendedPaclen()),
                     OutputKind::System);
            return;
        }
        bool ok = false;
        const int bytes = args.toInt(&ok);
        if (!ok || (bytes != 0 && (bytes < kMinPaclen || bytes > kMaxPaclen))) {
            emitLine(QStringLiteral("*** Usage: PACLEN <%1-%2|AUTO>").arg(kMinPaclen).arg(kMaxPaclen),
                     OutputKind::System);
            return;
        }
        setPaclenOverride(bytes);
        emit configChanged();
        emitLine(bytes == 0
            ? QStringLiteral("*** PACLEN set to Auto (%1)").arg(recommendedPaclen())
            : QStringLiteral("*** PACLEN set to %1 bytes").arg(m_paclenOverride),
            OutputKind::System);
        return;
    }

    if (verb == QLatin1String("TXDELAY") || verb == QLatin1String("TXD")) {
        if (args.isEmpty()) {
            emitLine(QStringLiteral("TXDELAY %1")
                .arg(formatAutoValue(m_txDelayFlags, QString::number(m_profileDefaultTxDelayFlags))),
                OutputKind::CommandResult);
            return;
        }
        if (args.compare(QLatin1String("AUTO"), Qt::CaseInsensitive) == 0) {
            setTxDelayFlags(kAutoTiming);
            emit configChanged();
            emitLine(QStringLiteral("*** TXDELAY set to Auto (%1 flags)")
                .arg(m_profileDefaultTxDelayFlags), OutputKind::System);
            return;
        }
        bool ok = false;
        const int flags = args.toInt(&ok);
        if (!ok || flags < 0 || flags > kMaxTxDelayFlags) {
            emitLine(QStringLiteral("*** Usage: TXDELAY <1-%1|AUTO>").arg(kMaxTxDelayFlags),
                     OutputKind::System);
            return;
        }
        setTxDelayFlags(flags);
        emit configChanged();
        emitLine(flags == 0
            ? QStringLiteral("*** TXDELAY set to Auto (%1 flags)").arg(m_profileDefaultTxDelayFlags)
            : QStringLiteral("*** TXDELAY set to %1 flags").arg(flags),
            OutputKind::System);
        return;
    }

    if (verb == QLatin1String("TXTAIL")) {
        if (args.isEmpty()) {
            emitLine(QStringLiteral("TXTAIL %1 ms").arg(m_txTailMs), OutputKind::CommandResult);
            return;
        }
        bool ok = false;
        const int ms = args.toInt(&ok);
        if (!ok || ms < 0 || ms > kMaxTxTailMs) {
            emitLine(QStringLiteral("*** Usage: TXTAIL <0-%1> (ms)").arg(kMaxTxTailMs),
                     OutputKind::System);
            return;
        }
        setTxTailMs(ms);
        emit configChanged();
        emitLine(QStringLiteral("*** TXTAIL set to %1 ms").arg(m_txTailMs), OutputKind::System);
        return;
    }

    if (verb == QLatin1String("MONITOR") || verb == QLatin1String("MON")
        || verb == QLatin1String("M")) {
        bool nextOn = !m_monitorEnabled;
        if (!args.isEmpty() && !parseOnOff(args, nextOn)) {
            emitLine(QStringLiteral("*** Usage: MONITOR [ON|OFF]"), OutputKind::System);
            return;
        }
        setMonitorEnabled(nextOn);
        emit configChanged();
        emitLine(QStringLiteral("*** MONITOR %1")
            .arg(m_monitorEnabled ? QStringLiteral("ON") : QStringLiteral("OFF")),
            OutputKind::System);
        return;
    }

    if (verb == QLatin1String("LOG")) {
        bool nextOn = !isLogging();
        if (!args.isEmpty() && !parseOnOff(args, nextOn)) {
            emitLine(QStringLiteral("*** Usage: LOG [ON|OFF]"), OutputKind::System);
            return;
        }
        setLogging(nextOn);
        emit configChanged();
        return;
    }

    if (verb == QLatin1String("ANSI")) {
        bool nextOn = !m_ansiEnabled;
        if (!args.isEmpty() && !parseOnOff(args, nextOn)) {
            emitLine(QStringLiteral("*** Usage: ANSI [ON|OFF]"), OutputKind::System);
            return;
        }
        setAnsiEnabled(nextOn);
        emit configChanged();
        emitLine(QStringLiteral("*** ANSI %1")
            .arg(m_ansiEnabled ? QStringLiteral("ON") : QStringLiteral("OFF")),
            OutputKind::System);
        return;
    }

    if (verb == QLatin1String("CHARSET")) {
        if (args.isEmpty()) {
            emitLine(QStringLiteral("CHARSET %1").arg(charsetName(m_charset)),
                     OutputKind::CommandResult);
            return;
        }
        if (args.compare(QLatin1String("CP437"), Qt::CaseInsensitive) == 0
            || args.compare(QLatin1String("IBM"), Qt::CaseInsensitive) == 0
            || args.compare(QLatin1String("DOS"), Qt::CaseInsensitive) == 0) {
            setCharset(AnsiTerminalBuffer::Charset::Cp437);
            emit configChanged();
            emitLine(QStringLiteral("*** CHARSET set to CP437"), OutputKind::System);
            return;
        }
        if (args.compare(QLatin1String("LATIN1"), Qt::CaseInsensitive) == 0
            || args.compare(QLatin1String("ISO-8859-1"), Qt::CaseInsensitive) == 0
            || args.compare(QLatin1String("ISO8859-1"), Qt::CaseInsensitive) == 0) {
            setCharset(AnsiTerminalBuffer::Charset::Latin1);
            emit configChanged();
            emitLine(QStringLiteral("*** CHARSET set to LATIN1"), OutputKind::System);
            return;
        }
        if (args.compare(QLatin1String("UTF8"), Qt::CaseInsensitive) == 0
            || args.compare(QLatin1String("UTF-8"), Qt::CaseInsensitive) == 0) {
            setCharset(AnsiTerminalBuffer::Charset::Utf8);
            emit configChanged();
            emitLine(QStringLiteral("*** CHARSET set to UTF8"), OutputKind::System);
            return;
        }
        emitLine(QStringLiteral("*** Usage: CHARSET <CP437|LATIN1|UTF8>"), OutputKind::System);
        return;
    }

    if (verb == QLatin1String("ESCAPE") || verb == QLatin1String("ESC")) {
        if (args.size() == 1) {
            setEscapeChar(args.at(0));
            emitLine(QStringLiteral("*** Escape character set to '%1'").arg(m_escape),
                     OutputKind::System);
        } else {
            emitLine(QStringLiteral("*** Escape character is '%1' (or Ctrl-C)").arg(m_escape),
                     OutputKind::System);
        }
        return;
    }

    if (verb == QLatin1String("CLEAR") || verb == QLatin1String("CLS")) {
        noteScreenCleared();
        emit clearRequested();
        return;
    }

    if (verb == QLatin1String("HELP") || verb == QLatin1String("H")
        || verb == QLatin1String("?")) {
        cmdHelp();
        return;
    }

    emitLine(QStringLiteral("*** ? (unknown command — type HELP)"), OutputKind::System);
}

void TncTerminal::sendToPeer(const QString& line)
{
    if (!m_link->isConnected()) {
        emitLine(QStringLiteral("*** Not connected"), OutputKind::System);
        return;
    }
    QByteArray payload = AnsiTerminalBuffer::encodeString(line, m_charset);
    payload.append('\r');
    m_txBytes += static_cast<quint64>(payload.size());
    m_link->sendData(payload);
    emitLocal(line + QLatin1Char('\n'), OutputKind::LocalEcho);
    emit stateChanged();
}

void TncTerminal::onLinkConnected(const Address& peer)
{
    m_connecting = false;
    m_failureReported = false;
    m_txBytes = 0;
    m_rxBytes = 0;
    m_lastPeerCall = peer.toString();
    emitLine(QStringLiteral("*** CONNECTED to %1").arg(peer.toString()), OutputKind::System);
    setMode(Mode::Converse);
}

void TncTerminal::onLinkDisconnected(const Address& peer, bool byPeer)
{
    m_connecting = false;
    if (!m_failureReported) {
        emitLine(QStringLiteral("*** DISCONNECTED from %1%2")
            .arg(peer.toString(),
                 byPeer ? QStringLiteral(" (by peer)") : QString()),
            OutputKind::System);
    }
    m_failureReported = false;
    setMode(Mode::Command);
    emit linkIdle();
}

void TncTerminal::onLinkConnectFailed(const Address& peer, const QString& reason)
{
    m_connecting = false;
    m_failureReported = true;
    emitLine(QStringLiteral("*** CONNECT to %1 FAILED: %2").arg(peer.toString(), reason),
             OutputKind::System);
    emit stateChanged();
}

void TncTerminal::onLinkData(const QByteArray& data)
{
    m_rxBytes += static_cast<quint64>(data.size());
    if (!data.isEmpty()) {
        emit peerDataReceived(data);
    }
    QString text = AnsiTerminalBuffer::decodeBytes(data, m_charset);
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    if (!text.isEmpty()) {
        emitOutput(text);
    }
    emit stateChanged();
}

void TncTerminal::setMode(Mode mode)
{
    if (m_mode == mode) {
        emit stateChanged();
        return;
    }
    m_mode = mode;
    emit stateChanged();
}

void TncTerminal::onLinkActivity(const QString& msg)
{
    emit activity(msg);
    if (m_verbose) {
        emitLine(QStringLiteral("\xc2\xb7 %1").arg(msg), OutputKind::Monitor);
    }
    emit stateChanged();
}

void TncTerminal::emitLine(const QString& text, OutputKind kind)
{
    if (!m_atLineStart) {
        emitLocal(QStringLiteral("\n"), kind);
    }
    emitLocal(text + QLatin1Char('\n'), kind);
}

void TncTerminal::emitLocal(const QString& text, OutputKind kind)
{
    if (text.isEmpty()) {
        return;
    }
    emit localOutput(text, kind);
    emitOutput(stripAnsi(text));
}

void TncTerminal::emitOutput(const QString& text)
{
    if (text.isEmpty()) {
        return;
    }
    if (m_logFile && m_logFile->isOpen()) {
        m_logFile->write(text.toUtf8());
        m_logFile->flush();
    }
    emit output(text);
    m_atLineStart = text.endsWith(QLatin1Char('\n'));
}

void TncTerminal::cmdHelp()
{
    auto helpRow = [&](const QString& cmd, const QString& aliases, const QString& desc) {
        const QString inner = QStringLiteral("   ")
            + valText(fitPlain(cmd, 30))
            + QStringLiteral(" ")
            + mutedText(fitPlain(aliases, 9))
            + QStringLiteral(" ")
            + softText(fitPlain(desc, 31));
        emitLine(boxRow(inner), OutputKind::CommandResult);
    };
    auto sectionRow = [&](const QString& title) {
        emitLine(boxRow(QLatin1Char(' ') + headerText(title)), OutputKind::CommandResult);
    };

    emitLine(boxTop(), OutputKind::CommandResult);
    emitLine(boxTitleRow(QStringLiteral("AETHERMODEM TNC COMMANDS"),
                         QStringLiteral("Tab completes verbs & calls")),
             OutputKind::CommandResult);
    emitLine(boxDoubleMid(), OutputKind::CommandResult);

    sectionRow(QStringLiteral("SESSION"));
    helpRow(QStringLiteral("CONNECT <call> [VIA <d>,...]"), QStringLiteral("C"),
            QStringLiteral("Connect to a station or BBS"));
    helpRow(QStringLiteral("CONOK [ON|OFF]"), QString(),
            QStringLiteral("Accept inbound AX.25 connects"));
    helpRow(QStringLiteral("BYE / DISC"), QStringLiteral("B, D"),
            QStringLiteral("Disconnect active link"));
    helpRow(QStringLiteral("CONV"), QStringLiteral("K"),
            QStringLiteral("Return to converse mode"));
    helpRow(QStringLiteral("MHEARD"), QStringLiteral("MH, J"),
            QStringLiteral("Stations heard on frequency"));
    helpRow(QStringLiteral("STATUS"), QStringLiteral("S"),
            QStringLiteral("Link counters, seq & RTT"));
    helpRow(QStringLiteral("DISP"), QStringLiteral("SHOW"),
            QStringLiteral("Display TNC parameters"));

    emitLine(boxSingleDiv(), OutputKind::CommandResult);
    sectionRow(QStringLiteral("LINK PARAMETERS"));
    helpRow(QStringLiteral("MYCALL [call]"), QStringLiteral("MY"),
            QStringLiteral("Set or show station callsign"));
    helpRow(QStringLiteral("FRACK [1-60|AUTO]"), QStringLiteral("T1"),
            QStringLiteral("Retry timeout (seconds)"));
    helpRow(QStringLiteral("RETRY [1-20]"), QStringLiteral("N2"),
            QStringLiteral("Max retry attempts"));
    helpRow(QStringLiteral("PACLEN [16-256|AUTO]"), QString(),
            QStringLiteral("Max bytes per I-frame"));
    helpRow(QStringLiteral("TXDELAY [1-127|AUTO]"), QStringLiteral("TXD"),
            QStringLiteral("Leading HDLC preamble flags"));
    helpRow(QStringLiteral("TXTAIL [0-500]"), QString(),
            QStringLiteral("PTT tail (milliseconds)"));

    emitLine(boxSingleDiv(), OutputKind::CommandResult);
    sectionRow(QStringLiteral("TERMINAL & DISPLAY"));
    helpRow(QStringLiteral("MONITOR [ON|OFF]"), QStringLiteral("MON, M"),
            QStringLiteral("Echo decoded frames in cmd"));
    helpRow(QStringLiteral("LOG [ON|OFF]"), QString(),
            QStringLiteral("Log transcript to file"));
    helpRow(QStringLiteral("ANSI [ON|OFF]"), QString(),
            QStringLiteral("ANSI-BBS escape handling"));
    helpRow(QStringLiteral("CHARSET [CP437|LATIN1|UTF8]"), QString(),
            QStringLiteral("Peer character decoding"));
    helpRow(QStringLiteral("ESCAPE [char]"), QStringLiteral("ESC"),
            QStringLiteral("Converse escape character"));
    helpRow(QStringLiteral("CLEAR"), QStringLiteral("CLS"),
            QStringLiteral("Clear terminal (or Ctrl-L)"));

    emitLine(boxSingleDiv(), OutputKind::CommandResult);
    emitLine(boxRow(QLatin1Char(' ')
        + mutedText(QStringLiteral("Converse: type to send \u00b7 Ctrl-C or '%1' returns to cmd: without drop")
            .arg(m_escape))),
        OutputKind::CommandResult);
    emitLine(boxBottom(), OutputKind::CommandResult);
}

void TncTerminal::cmdDisp()
{
    const QString my = m_myCall.isValid() ? valText(fitPlain(myCall(), 14))
                                          : warnText(fitPlain(QStringLiteral("(unset)"), 14));
    const QString pac = valText(fitPlain(
        formatAutoValue(m_paclenOverride, QString::number(recommendedPaclen())), 14));
    const QString frack = valText(fitPlain(
        formatAutoValue(m_retryOverrideSecs,
                        QStringLiteral("%1s").arg(recommendedRetryTimeoutMs() / 1000),
                        QStringLiteral("s")), 13));
    const QString retry = valText(fitPlain(QString::number(maxRetries()), 14));
    const QString txd = valText(fitPlain(
        formatAutoValue(m_txDelayFlags, QString::number(m_profileDefaultTxDelayFlags)), 14));
    const QString txtail = valText(fitPlain(QStringLiteral("%1 ms").arg(m_txTailMs), 13));

    const QString mon = m_monitorEnabled ? okText(fitPlain(QStringLiteral("ON"), 14))
                                         : mutedText(fitPlain(QStringLiteral("OFF"), 14));
    const QString log = isLogging() ? okText(fitPlain(QStringLiteral("ON"), 14))
                                    : mutedText(fitPlain(QStringLiteral("OFF"), 14));
    const QString esc = valText(fitPlain(QStringLiteral("Ctrl-C / %1").arg(m_escape), 13));
    const QString ansi = m_ansiEnabled ? okText(fitPlain(QStringLiteral("ON"), 14))
                                       : mutedText(fitPlain(QStringLiteral("OFF"), 14));
    const QString charset = valText(fitPlain(charsetName(m_charset), 14));
    const QString conok = m_conokEnabled ? okText(fitPlain(QStringLiteral("ON"), 13))
                                         : mutedText(fitPlain(QStringLiteral("OFF"), 13));
    const QString modeVal = m_mode == Mode::Converse
        ? okText(fitPlain(QStringLiteral("Converse"), 13))
        : headerText(fitPlain(QStringLiteral("Command"), 13));

    auto kv = [](const QString& label, const QString& val) {
        return QLatin1Char(' ') + keyText(fitPlain(label, 8)) + QLatin1Char(' ') + val;
    };

    emitLine(boxTop(), OutputKind::CommandResult);
    emitLine(boxTitleRow(QStringLiteral("TNC PARAMETERS"),
                         QStringLiteral("DISP \u00b7 Type <param> <value> to change")),
             OutputKind::CommandResult);
    emitLine(boxGridRule(QChar(0x2560), QChar(0x2550), QChar(0x2564), QChar(0x2563), {25, 25, 24}),
             OutputKind::CommandResult);

    emitLine(boxCells({
        {kv(QStringLiteral("MYCALL"), my), 25},
        {kv(QStringLiteral("PACLEN"), pac), 25},
        {kv(QStringLiteral("FRACK"), frack), 24},
    }), OutputKind::CommandResult);
    emitLine(boxCells({
        {kv(QStringLiteral("RETRY"), retry), 25},
        {kv(QStringLiteral("TXDELAY"), txd), 25},
        {kv(QStringLiteral("TXTAIL"), txtail), 24},
    }), OutputKind::CommandResult);

    emitLine(boxGridRule(QChar(0x255F), QChar(0x2500), QChar(0x253C), QChar(0x2562), {25, 25, 24}),
             OutputKind::CommandResult);

    emitLine(boxCells({
        {kv(QStringLiteral("MONITOR"), mon), 25},
        {kv(QStringLiteral("LOG"), log), 25},
        {kv(QStringLiteral("ESCAPE"), esc), 24},
    }), OutputKind::CommandResult);
    emitLine(boxCells({
        {kv(QStringLiteral("ANSI"), ansi), 25},
        {kv(QStringLiteral("CHARSET"), charset), 25},
        {kv(QStringLiteral("CONOK"), conok), 24},
    }), OutputKind::CommandResult);
    emitLine(boxCells({
        {kv(QStringLiteral("MODE"), modeVal), 25},
        {QString(), 25},
        {QString(), 24},
    }), OutputKind::CommandResult);

    emitLine(boxGridRule(QChar(0x255A), QChar(0x2550), QChar(0x2567), QChar(0x255D), {25, 25, 24}),
             OutputKind::CommandResult);
}

void TncTerminal::cmdStatus()
{
    const auto& s = m_link->stats();
    const QString statePlain = m_link->isConnected()
        ? QStringLiteral("Connected (%1)")
              .arg(m_mode == Mode::Converse ? QStringLiteral("converse") : QStringLiteral("command"))
        : (m_connecting ? QStringLiteral("Connecting")
                        : QStringLiteral("Disconnected"));
    const QString stateStyled = m_link->isConnected() ? okText(statePlain)
        : (m_connecting ? warnText(statePlain) : mutedText(statePlain));

    const QString myVal = m_myCall.isValid() ? valText(myCall()) : warnText(QStringLiteral("(unset)"));
    const QString peerVal = peerCall().isEmpty() ? mutedText(QStringLiteral("-")) : valText(peerCall());
    const QString dataVal = QStringLiteral("TX %1 B  \u00b7  RX %2 B")
        .arg(humanBytes(m_txBytes), humanBytes(m_rxBytes));
    const QString seqVal = QStringLiteral("V(S)=%1  V(R)=%2  unack %3")
        .arg(m_link->sendSeq()).arg(m_link->recvSeq()).arg(m_link->unacked());
    const QString queueVal = QStringLiteral("%1 B pending").arg(m_link->sendQueueBytes());
    const QString retriesVal = QStringLiteral("%1 / %2  (T1 timeouts %3)")
        .arg(m_link->retries()).arg(m_link->maxRetries()).arg(s.t1Timeouts);

    auto topLeft = [](const QString& label, const QString& val) {
        return QLatin1Char(' ') + keyText(fitPlain(label, 8)) + QLatin1Char(' ') + val;
    };
    auto topRight = [](const QString& label, const QString& val) {
        return QLatin1Char(' ') + keyText(fitPlain(label, 8)) + QLatin1Char(' ') + val;
    };

    emitLine(boxTop(), OutputKind::CommandResult);
    {
        const QString left = QLatin1Char(' ') + headerText(QStringLiteral("AX.25 LINK STATUS"));
        const QString right = stateStyled + QLatin1Char(' ');
        const int gap = std::max(1, kTableInnerWidth - visibleLength(left) - visibleLength(right));
        emitLine(boxRow(left + QString(gap, QLatin1Char(' ')) + right), OutputKind::CommandResult);
    }
    emitLine(boxGridRule(QChar(0x2560), QChar(0x2550), QChar(0x2564), QChar(0x2563), {37, 38}),
             OutputKind::CommandResult);

    emitLine(boxCells({
        {topLeft(QStringLiteral("MyCall"), myVal), 37},
        {topRight(QStringLiteral("Seq"), valText(seqVal)), 38},
    }), OutputKind::CommandResult);
    emitLine(boxCells({
        {topLeft(QStringLiteral("Peer"), peerVal), 37},
        {topRight(QStringLiteral("Queue"), softText(queueVal)), 38},
    }), OutputKind::CommandResult);
    emitLine(boxCells({
        {topLeft(QStringLiteral("Data"), softText(dataVal)), 37},
        {topRight(QStringLiteral("Retries"),
                  m_link->retries() > 0 ? warnText(retriesVal) : softText(retriesVal)), 38},
    }), OutputKind::CommandResult);

    emitLine(boxGridRule(QChar(0x255F), QChar(0x2500), QChar(0x2534), QChar(0x2562), {37, 38}),
             OutputKind::CommandResult);

    auto statRow = [&](const QString& cat, const QString& c1, const QString& c2,
                       const QString& c3, const QString& c4) {
        const QString inner = QStringLiteral("   ")
            + keyText(fitPlain(cat, 10))
            + QLatin1Char(' ') + softText(fitPlain(c1, 14))
            + QLatin1Char(' ') + softText(fitPlain(c2, 14))
            + QLatin1Char(' ') + softText(fitPlain(c3, 14))
            + QLatin1Char(' ') + softText(fitPlain(c4, 15));
        emitLine(boxRow(inner), OutputKind::CommandResult);
    };

    emitLine(boxRow(QLatin1Char(' ') + headerText(QStringLiteral("Packets & Acks"))),
             OutputKind::CommandResult);
    statRow(QStringLiteral("I-Frames"),
            QStringLiteral("sent %1").arg(s.iSent),
            QStringLiteral("resent %1").arg(s.iResent),
            QStringLiteral("rcvd %1").arg(s.iRcvd),
            QStringLiteral("dropped %1").arg(s.iDropped));
    statRow(QStringLiteral("Acks"),
            QStringLiteral("RR rcvd %1").arg(s.rrRcvd),
            QStringLiteral("REJ sent %1").arg(s.rejSent),
            QStringLiteral("REJ rcvd %1").arg(s.rejRcvd),
            QStringLiteral("RNR %1").arg(s.rnrRcvd));
    statRow(QStringLiteral("Link"),
            QStringLiteral("T2 defer %1").arg(s.t2Acks),
            QStringLiteral("T3 polls %1").arg(s.t3Polls),
            QStringLiteral("FRMR %1").arg(s.frmrRcvd),
            QStringLiteral("bad-N(R) %1").arg(s.invalidNr));

    emitLine(boxSingleDiv(), OutputKind::CommandResult);
    emitLine(boxRow(QLatin1Char(' ') + headerText(QStringLiteral("Timing & Measured RTT"))),
             OutputKind::CommandResult);
    statRow(QStringLiteral("Contract"),
            QStringLiteral("T1 %1 ms").arg(m_link->retryTimeoutMs()),
            QStringLiteral("T3 %1 s").arg(m_link->idlePollMs() / 1000),
            QStringLiteral("paclen %1").arg(m_link->paclen()),
            QStringLiteral("RTT %1 ms").arg(m_link->expectedRoundTripMs()));

    if (s.rttSamples > 0) {
        const bool t1Short = s.averageRttMs() >= m_link->retryTimeoutMs();
        const QString measured = QStringLiteral("RTT min %1 / avg %2 / max %3 ms (%4 sample%5)")
            .arg(s.rttMinMs).arg(s.averageRttMs()).arg(s.rttMaxMs).arg(s.rttSamples)
            .arg(s.rttSamples == 1 ? QString() : QStringLiteral("s"));
        const QString suffix = t1Short ? QStringLiteral("  ") + alertText(QStringLiteral("T1 TOO SHORT"))
                                       : QString();
        emitLine(boxRow(QStringLiteral("   ") + keyText(fitPlain(QStringLiteral("Measured"), 10))
                        + QLatin1Char(' ') + valText(measured) + suffix),
                 OutputKind::CommandResult);
    } else {
        emitLine(boxRow(QStringLiteral("   ") + keyText(fitPlain(QStringLiteral("Measured"), 10))
                        + QLatin1Char(' ') + mutedText(QStringLiteral("No round-trip samples yet"))),
                 OutputKind::CommandResult);
    }

    emitLine(boxBottom(), OutputKind::CommandResult);
}

void TncTerminal::cmdMheard()
{
    if (!m_heard || m_heard->isEmpty()) {
        emitLine(QStringLiteral("*** Nothing heard yet."), OutputKind::System);
        return;
    }
    const auto stations = m_heard->stations(25);
    emitLine(boxTop(), OutputKind::CommandResult);
    emitLine(boxTitleRow(QStringLiteral("STATIONS HEARD"),
                         QStringLiteral("%1 station(s) \u00b7 UTC").arg(m_heard->size())),
             OutputKind::CommandResult);
    emitLine(boxGridRule(QChar(0x2560), QChar(0x2550), QChar(0x2564), QChar(0x2563), {12, 14, 48}),
             OutputKind::CommandResult);
    emitLine(boxCells({
        {QLatin1Char(' ') + keyText(fitPlain(QStringLiteral("CALLSIGN"), 10)), 12},
        {QLatin1Char(' ') + keyText(fitPlain(QStringLiteral("LAST HEARD"), 12)), 14},
        {QLatin1Char(' ') + keyText(fitPlain(QStringLiteral("LAST BEACON"), 46)), 48},
    }), OutputKind::CommandResult);
    emitLine(boxGridRule(QChar(0x255F), QChar(0x2500), QChar(0x253C), QChar(0x2562), {12, 14, 48}),
             OutputKind::CommandResult);

    for (const auto& s : stations) {
        const QString callStr = fitPlain(s.station.toString(), 10);
        const QString utcStr = fitPlain(s.utc.toString(QStringLiteral("MM/dd HH:mmZ")), 12);
        const QString beaconStr = s.lastBeacon.isEmpty()
            ? mutedText(fitPlain(QStringLiteral("-"), 46))
            : softText(fitPlain(s.lastBeacon, 46));
        emitLine(boxCells({
            {QLatin1Char(' ') + valText(callStr), 12},
            {QLatin1Char(' ') + mutedText(utcStr), 14},
            {QLatin1Char(' ') + beaconStr, 48},
        }), OutputKind::CommandResult);
    }

    emitLine(boxGridRule(QChar(0x255A), QChar(0x2550), QChar(0x2567), QChar(0x255D), {12, 14, 48}),
             OutputKind::CommandResult);
}

void TncTerminal::setLogging(bool on)
{
    if (on == isLogging()) {
        return;
    }
    if (!on) {
        if (m_logFile) {
            emitLine(QStringLiteral("*** Session logging stopped (%1)")
                .arg(m_logFile->fileName()), OutputKind::System);
            m_logFile->close();
            delete m_logFile;
            m_logFile = nullptr;
        }
        emit stateChanged();
        return;
    }
    if (m_logDir.isEmpty()) {
        emitLine(QStringLiteral("*** Logging unavailable (no log directory configured)"),
                 OutputKind::System);
        return;
    }
    QDir().mkpath(m_logDir);
    const QString stamp =
        QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    const QString path =
        QDir(m_logDir).filePath(QStringLiteral("terminal-%1.log").arg(stamp));
    auto* file = new QFile(path);
    if (!file->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        emitLine(QStringLiteral("*** Could not open log file: %1").arg(path), OutputKind::System);
        delete file;
        return;
    }
    m_logFile = file;
    emitLine(QStringLiteral("*** Session logging to %1").arg(path), OutputKind::System);
    emit stateChanged();
}

QString charsetName(AnsiTerminalBuffer::Charset charset)
{
    switch (charset) {
    case AnsiTerminalBuffer::Charset::Cp437:
        return QStringLiteral("CP437");
    case AnsiTerminalBuffer::Charset::Utf8:
        return QStringLiteral("UTF8");
    case AnsiTerminalBuffer::Charset::Latin1:
        return QStringLiteral("LATIN1");
    }
    return QStringLiteral("CP437");
}

QString sanitizeCallForCompletion(const QString& raw)
{
    QString out;
    out.reserve(raw.size());
    for (QChar ch : raw) {
        if (ch.unicode() >= 0x20 && ch.unicode() < 0x7F) {
            out.append(ch);
        }
    }
    return out;
}

} // namespace AetherSDR
