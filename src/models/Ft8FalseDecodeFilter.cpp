// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8FalseDecodeFilter.h"
#include "Ft8Jt9Version.h"

#include <QFile>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QStringList>

namespace AetherSDR {

Q_LOGGING_CATEGORY(lcFt8Fdr, "aether.ft8ft4", QtInfoMsg)

namespace {

// jt9's line: the SNR is the three characters after the first space, as
// WSJT-X's DecodedText::snr() reads it.
int snrOf(const QString& line)
{
    return line.mid(line.indexOf(QLatin1Char(' ')) + 1, 3).toInt();
}

bool has(const QString& s, const char* needle)
{
    return s.contains(QLatin1String(needle));
}

bool has(const QString& s, const QRegularExpression& re)
{
    return s.contains(re);
}

// Step 1's shapes (WSJT-X: not tied to the menu item, and only with no special operating activity):
// structurally suspect messages are only believed at SNR -12 or better.
bool step1(const QString& line, int snr)
{
    static const QRegularExpression twoP(QStringLiteral(R"((\w+)/P (\w+)/P )"));
    static const QRegularExpression twoR(QStringLiteral(R"((\w+)/R (\w+)/R )"));
    if (snr >= -12) return false;
    return has(line, "> <")                          // two hashes
        || has(line, twoP)                           // two /P calls
        || has(line, twoR)                           // two /R calls
        || (has(line, "/R ") && has(line, "?"))      // insecure /R decodes
        || (has(line, ";") && has(line, " R "));     // invalid combination
}

// Step 2, "Reduce false decodes": a higher SNR floor for rarer message shapes.
bool step2(const QString& line, int snr)
{
    static const QRegularExpression eightChars(QStringLiteral(R"(\w\w\w\w\w\w\w\w)"));
    static const QRegularExpression contest(QStringLiteral(R"(\d\d\d \d\d\d)"));
    const bool dt = has(line, "3.") || has(line, "2.");   // -1.9 < dt < 1.9
    const bool shape =
        (has(line, "/P ") && has(line, " R "))
        || (has(line, ";") && has(line, "/R "))
        || (has(line, ";") && has(line, "/P "))
        || (has(line, "<...>") && has(line, " R "))
        || (has(line, "<...>") && has(line, "/P "))
        || (has(line, "<...>") && has(line, ";"))
        || has(line, eightChars)                      // likely invalid callsigns
        || has(line, contest)                         // contest messages
        || dt;
    if (shape && snr < -15) return true;
    if ((has(line, "/R ") || has(line, " R ")) && snr < -18) return true;   // rover and contest calls
    const bool suspect = has(line, "<...>") || has(line, ";")   // unresolved hash and F/H messages
        || has(line, "? a")                                     // AP decodes of low confidence
        || has(line, "/R ") || has(line, " R ")
        || snr < -20;
    return suspect && dt;
}

QString stripSuffixes(QString s)
{
    s.replace(QLatin1Char('<'), QString()).replace(QLatin1Char('>'), QString());
    for (const char* x : {"/P", "/R", "/QRP", "/5W"}) s.replace(QLatin1String(x), QString());
    return s;
}

// The second word of the message, the "de" call (WSJT-X: DecodedText::
// deCallAndGrid): after "CQ", "DE" or "QRZ" and an optional tag such as DX.
QString deCallOf(const QString& message)
{
    QString msg = message;
    const int semi = msg.indexOf(QLatin1String("; "));
    if (semi >= 0) msg = msg.mid(semi + 2);
    const QStringList w = msg.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (w.isEmpty()) return {};
    int i = 1;
    if (w[0] == QLatin1String("CQ") || w[0] == QLatin1String("DE") || w[0] == QLatin1String("QRZ")) {
        // "CQ DX K1ABC": a tag has no digit, a call has.
        static const QRegularExpression hasDigit(QStringLiteral("\\d"));
        if (w.size() >= 3 && !w[1].contains(hasDigit) && w[2].contains(hasDigit)) i = 2;
    }
    return i < w.size() ? w[i] : QString();
}

bool plausibleCall(const QString& call)
{
    static const QRegularExpression a(QStringLiteral(R"(\w\d\w)"));
    static const QRegularExpression b(QStringLiteral(R"(\d\w\d)"));
    static const QRegularExpression c(QStringLiteral(R"(\w\w\d)"));
    const QString head = call.left(3);
    return head.contains(a) || head.contains(b) || head.contains(c);
}

// WSJT-X's ALLCALL7 stage, for SNR < -20: a call that is in neither the
// database nor a recognizable shape is not believed.
bool callsignCheck(const QString& line, const QString& allCall)
{
    // mid(24): the message part of "HHMMSS snr dt hz ~  text" (FT4: "+").
    static const QRegularExpression head(QStringLiteral(R"(^\d+\s+-?\d+\s+-?\d+\.\d+\s+\d+\s+\S+\s+)"));
    const auto m = head.match(line);
    const QString message = m.hasMatch() ? line.mid(m.capturedLength()) : line.mid(24);
    QString deCall = deCallOf(message);
    const QStringList word = stripSuffixes(message).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (word.isEmpty()) return false;

    bool notInAllCall = false;
    const bool hash = has(line, "<...>");
    if (deCall != QLatin1String("TNX") && deCall != QLatin1String("73") && deCall != QLatin1String("GL")
        && deCall != QLatin1String("HNY") && deCall != QLatin1String("TU")
        && !deCall.left(4).contains(QLatin1Char('/')) && !hash && !allCall.contains(deCall))
        notInAllCall = true;
    if (!allCall.contains(word[0])
        && !(has(line, " CQ ") || has(line, "TNX") || has(line, "...") || has(line, "HNY") || has(line, "QSY")
             || has(line, "73 ") || has(line, "GL ") || has(line, "PSE") || has(line, "/") || hash))
        notInAllCall = true;
    if (!notInAllCall) return false;

    deCall = stripSuffixes(deCall);
    if (deCall != QLatin1String("TNX") && deCall != QLatin1String("73") && deCall != QLatin1String("GL")
        && deCall != QLatin1String("HNY")
        && !(plausibleCall(deCall) || deCall.left(4).contains(QLatin1Char('/')) || hash))
        return true;
    const QString w0 = word[0];
    if (w0 != QLatin1String("CQ") && w0 != QLatin1String("TNX") && w0 != QLatin1String("73 ")
        && w0 != QLatin1String("HNY") && w0 != QLatin1String("QSY") && w0 != QLatin1String("PSE")
        && !(plausibleCall(w0) || has(line, "/") || hash))
        return true;
    return false;
}

} // namespace

QString Ft8FalseDecodeFilter::allCallPathFor(const QString& jt9Path)
{
    return ft8WsjtxDataDir(jt9Path) + QStringLiteral("/ALLCALL7.TXT");
}

bool Ft8FalseDecodeFilter::loadAllCallFor(const QString& jt9Path)
{
    if (m_tried && m_loadedFor == jt9Path) return hasAllCall();
    m_tried = true;
    m_loadedFor = jt9Path;
    m_allCall.clear();
    const QString path = allCallPathFor(jt9Path);
    QFile f(path);
    if (f.open(QIODevice::ReadOnly | QIODevice::Text))
        m_allCall = QString::fromUtf8(f.readAll());
    if (m_allCall.isEmpty())
        qCWarning(lcFt8Fdr).noquote() << "ALLCALL7.TXT not found at" << path
                                       << "- reduce false decodes runs without its callsign check";
    return hasAllCall();
}

namespace {
constexpr int kJt9LineWidth = 63;   // i6.6,i4,f5.1,i5,' ~ ',1x,a37,1x,a2
}

QString Ft8FalseDecodeFilter::repeatKey(const QString& line)
{
    return line.leftJustified(kJt9LineWidth, QLatin1Char(' ')).mid(23, 19);
}

// m_mode=="FT8" && ((m_multithreadFT8 && m_ft8DecoderStart<2) or m_freqNominal>45000000) (mainwindow.cpp:6191, 6945)
bool Ft8FalseDecodeFilter::repeatApplies(const Context& c) const
{
    return c.mode == Ft8Mode::Ft8 && (c.multithreadEarly || c.dialMhz > 45.0);
}

bool Ft8FalseDecodeFilter::shouldDrop(const QString& line, const Context& c) const
{
    const int snr = snrOf(line);
    // FDR step 1 (mainwindow.cpp:6190-6196).
    if (c.specOpNone || c.multithreadEarly) {
        if (repeatApplies(c) && m_earlySlotMs == c.slotStartMs && m_early.contains(repeatKey(line))) return true;
        if (c.specOpNone && step1(line, snr)) return true;
    }
    // FDR step 2 (:6198).
    return c.specOpNone && c.reduceFalseDecodes && c.mode == Ft8Mode::Ft8 && step2(line, snr);
}

bool Ft8FalseDecodeFilter::shouldDrop(const QString& line, bool reduceFalseDecodes, Ft8Mode mode) const
{
    Context c;
    c.reduceFalseDecodes = reduceFalseDecodes;
    c.mode = mode;
    return shouldDrop(line, c);
}

void Ft8FalseDecodeFilter::noteShown(const QString& line, const Context& c)
{
    if (!repeatApplies(c)) return;
    if (m_earlySlotMs != c.slotStartMs) {
        // WSJT-X empties earlyDecodes 10 s into each period (mainwindow.cpp:8289), between the last stage of one
        // period and the first of the next; a new period here does the same, and also between replayed files,
        // which WSJT-X never empties (a quirk not copied: a later file's lines would be judged against earlier ones).
        m_early.clear();
        m_earlySlotMs = c.slotStartMs;
    }
    m_early += line.leftJustified(kJt9LineWidth, QLatin1Char(' '));
}

bool Ft8FalseDecodeFilter::callsignCheckFails(const QString& line, const Context& c) const
{
    const int snr = snrOf(line);
    return c.mode == Ft8Mode::Ft8 && !c.multithread && c.reduceFalseDecodes && snr < -20 && hasAllCall()
        && callsignCheck(line, m_allCall);
}

} // namespace AetherSDR
