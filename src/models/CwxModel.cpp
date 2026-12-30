#include "CwxModel.h"
#include "core/LogManager.h"
#include <QDebug>
#include <QMap>
#include <QScopeGuard>
#include <QPointer>
#include <QRegularExpression>
#include <algorithm>
#include <iterator>
#include <limits>
#include <utility>

namespace AetherSDR {

namespace {
// CWX keyer speed is clamped to the FlexLib-supported 5–100 wpm range at every
// entry point (user setSpeed and +/- modifier expansion) — one definition so
// the two clamp sites can't drift. (#3949 review)
inline int clampWpm(int wpm) { return qBound(5, wpm, 100); }
constexpr qsizetype kMaximumSpeedEchoes = 256;

}

CwxModel::CwxModel(QObject* parent)
    : QObject(parent)
{}

CwxModel::~CwxModel()
{
    m_queueValid->store(false, std::memory_order_release);
    m_speedIntentValid->store(false, std::memory_order_release);
}

CwxModel::TransmissionPermit CwxModel::queuedTransmissionPermit() const
{
    const std::shared_ptr<std::atomic<bool>> valid = m_queueValid;
    return [valid] { return valid->load(std::memory_order_acquire); };
}

QString CwxModel::macro(int idx) const
{
    if (idx < 0 || idx >= 12) return {};
    return m_macros[idx].text;
}

void CwxModel::setDxCall(const QString& call)
{
    QString kept;
    for (const QChar ch : call.toUpper()) {
        const ushort c = ch.unicode();
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/') {
            kept += ch;
            if (kept.size() == kMaxDxCallLength) { break; }
        }
    }
    if (kept == m_dxCall) { return; }
    m_dxCall = kept;
    emit dxCallChanged(m_dxCall);
}

namespace {
// {CALL} is the only placeholder. Any other {...} pair is text and is keyed
// as typed, as is a brace without its partner.
const QRegularExpression& callPlaceholder()
{
    static const QRegularExpression re(QStringLiteral("\\{\\s*CALL\\s*\\}"),
                                       QRegularExpression::CaseInsensitiveOption);
    return re;
}
}

bool CwxModel::hasCallPlaceholder(const QString& text)
{
    return callPlaceholder().match(text).hasMatch();
}

QString CwxModel::withoutCallPlaceholder(const QString& text)
{
    QString out;
    qsizetype copied = 0;
    QRegularExpressionMatchIterator it = callPlaceholder().globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        out += QStringView(text).mid(copied, match.capturedStart() - copied);
        copied = match.capturedEnd();
        const bool atEnd = copied >= text.size();
        const bool spaceAfter = !atEnd && text[copied] == QLatin1Char(' ');
        if (spaceAfter && (out.isEmpty() || out.endsWith(QLatin1Char(' ')))) {
            ++copied;
        } else if (atEnd && out.endsWith(QLatin1Char(' '))) {
            out.chop(1);
        }
    }
    out += QStringView(text).mid(copied);
    return out;
}

std::optional<QString> CwxModel::resolvePlaceholders(const QString& text, QString* reason) const
{
    QString resolved;
    qsizetype copied = 0;
    QRegularExpressionMatchIterator it = callPlaceholder().globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        if (m_dxCall.isEmpty()) {
            if (reason) { *reason = tr("CWX send refused: {CALL} needs a DX call, and none is set."); }
            return std::nullopt;
        }
        resolved += QStringView(text).mid(copied, match.capturedStart() - copied);
        resolved += m_dxCall;
        copied = match.capturedEnd();
    }
    if (copied == 0) { return text; }
    resolved += QStringView(text).mid(copied);
    return resolved;
}

std::optional<QString> CwxModel::resolveForSend(const QString& text)
{
    QString reason;
    std::optional<QString> resolved = resolvePlaceholders(text, &reason);
    if (!resolved) {
        qCWarning(lcCw) << reason;
        emit requestRejected(reason);
    }
    return resolved;
}

QVector<CwxModel::SpeedSegment>
CwxModel::expandSpeedModifiers(const QString& text, int baseWpm, int step)
{
    QVector<SpeedSegment> segs;
    if (text.isEmpty())
        return segs;

    QString accumText;
    int     accumWpm    = baseWpm;
    bool    prevWasSpace = true;  // string start acts like after-space

    for (int i = 0; i < text.size(); ) {
        // Whitespace (space/tab/newline) is a word boundary and keys as a word
        // gap. Macros come from multi-line QTextEdit widgets, so a raw '\n'/'\t'
        // must not be treated as a word char — it would bleed a modifier across
        // the line and, un-DEL-encoded, corrupt the cwx send command. Map each
        // whitespace character to one space; runs are not collapsed. (#272)
        if (text[i].isSpace()) {
            accumText += ' ';
            prevWasSpace = true;
            ++i;
            continue;
        }

        // Count +/- modifier prefix — only valid at a word boundary
        int plus = 0, minus = 0;
        int j = i;
        if (prevWasSpace) {
            while (j < text.size() && (text[j] == '+' || text[j] == '-')) {
                if (text[j] == '+') ++plus; else ++minus;
                ++j;
            }
            // Treat as modifier only when immediately followed by a word char
            // (non-space, non-modifier).  Standalone +/- are prosigns/hyphens.
            if (j >= text.size() || text[j].isSpace()) {
                plus = minus = 0;
                j = i;
            }
        }

        // Scan word body to end-of-word
        const int wordStart = j;
        while (j < text.size() && !text[j].isSpace()) ++j;
        const QString wordBody = text.mid(wordStart, j - wordStart);

        const bool hasModifier = (plus > 0 || minus > 0);
        const int  delta   = (plus - minus) * step;
        const int  wordWpm = hasModifier
                           ? clampWpm(baseWpm + delta)
                           : baseWpm;

        if (wordWpm != accumWpm) {
            if (!accumText.isEmpty())
                segs.append({accumText, accumWpm});
            accumText.clear();
            accumWpm = wordWpm;
        }

        accumText   += wordBody;
        prevWasSpace = false;

        if (hasModifier) {
            // Speed resets to base after each modifier word
            segs.append({accumText, accumWpm});
            accumText.clear();
            accumWpm = baseWpm;
        }

        i = j;
    }

    if (!accumText.isEmpty())
        segs.append({accumText, accumWpm});

    return segs;
}

CwxModel::TransmissionPermit CwxModel::admitTransmission(const TransmissionRoute& route)
{
    const QPointer<CwxModel> self(this);
    if (m_clearing) {
        return {};
    }
    const SendAvailability available = m_sendAvailability;
    if (available && !available()) {
        qCWarning(lcCw) << "CWX send refused: TUNE is active (#5422)";
        return {};
    }
    if (!self) { return {}; }
    const int epoch = m_drainEpoch;
    const TransmissionAdmission admission = route.admit ? route.admit : m_transmissionAdmission;
    const TransmissionPermit permit = admission ? admission() : TransmissionPermit{};
    if (!self) { return {}; }
    const bool permitted = !admission || (permit && permit());
    if (!self || !permitted) {
        return {};
    }
    return [self, permit, epoch] {
        return self && epoch == self->m_drainEpoch && (!permit || permit()) && self;
    };
}

ReceiveDispatch CwxModel::dispatchRequest(const CwTextRequest& request, int epoch, int nChars,
                                          const TransmissionRoute& route)
{
    if (!request.valid()) {
        const QString reason = tr("CWX request refused: invalid text or keyer settings.");
        qCWarning(lcCw) << reason;
        emit requestRejected(reason);
        return ReceiveDispatch::Unsupported;
    }
    const RequestSender sender = route.command ? route.command : m_requestSender;
    const QPointer<CwxModel> self(this);
    const TransmissionPermit batch = queuedTransmissionPermit();
    const std::shared_ptr<std::atomic<bool>> speed = m_speedIntentValid;
    const bool speedRequest = request.field == CwTextRequest::Field::Speed;
    const bool batchRequest = request.keys() || request.origin != CwTextRequest::Origin::Operator
        || request.field == CwTextRequest::Field::Clear || request.field == CwTextRequest::Field::Erase;
    const TransmissionPermit current = [batch, speed, speedRequest, batchRequest] {
        return (!batchRequest || batch())
            && (!speedRequest || speed->load(std::memory_order_acquire));
    };
    // Install correlation before dispatch: a synchronous sender may report
    // status or a newer edit before it returns. Keep accepted tickets even
    // when that newer edit retires this write's permit.
    const std::shared_ptr<const int> echo = speedRequest ? std::make_shared<const int>(request.value) : nullptr;
    if (echo) { m_pendingWpmEchoes.append(echo); }
    // Dispatch before notifying observers: a nested, newer edit must follow
    // this write, not be queued before an older request resumes its stack.
    const ReceiveDispatch result = sender ? sender(request, epoch, nChars, current) : ReceiveDispatch::LocalOnly;
    if (!self) { return ReceiveDispatch::Unsupported; }
    if (echo && result != ReceiveDispatch::Dispatched) { m_pendingWpmEchoes.removeOne(echo); }
    if ((batchRequest && epoch != self->m_drainEpoch) || !current()) {
        return ReceiveDispatch::Unsupported;
    }
    if (nChars >= 0) {
        emit replyControlRequested(request, epoch, nChars);
    } else {
        emit controlRequested(request);
    }
    if (!self || (batchRequest && epoch != self->m_drainEpoch) || !current()) {
        return ReceiveDispatch::Unsupported;
    }
    return result;
}

bool CwxModel::dispatchSpeed(int wpm, CwTextRequest::Origin origin, int epoch,
                             const TransmissionRoute& route)
{
    if (m_pendingWpmEchoes.size() >= kMaximumSpeedEchoes) {
        const QPointer<CwxModel> self(this);
        clearBuffer();
        if (self) {
            const QString reason = tr("CWX batch cancelled: too many unacknowledged speed changes.");
            qCWarning(lcCw) << reason;
            emit requestRejected(reason);
        }
        return false;
    }
    return dispatchRequest({CwTextRequest::Field::Speed, wpm, {}, 0, origin}, epoch, -1, route)
        != ReceiveDispatch::Unsupported;
}

void CwxModel::retireSpeedIntent(bool retainEchoes)
{
    m_speedIntentValid->store(false, std::memory_order_release);
    m_speedIntentValid = std::make_shared<std::atomic<bool>>(true);
    if (!retainEchoes) { m_pendingWpmEchoes.clear(); }
}

void CwxModel::emitExpandedSend(const QVector<SpeedSegment>& segs, const TransmissionPermit& permit,
                                const TransmissionRoute& route)
{
    // Only the last non-empty segment needs a reply-index drain watch. Earlier
    // segments retain their original operation and batch delivery fences.
    int lastNonEmpty = -1;
    for (int i = segs.size() - 1; i >= 0; --i) {
        if (!segs[i].text.isEmpty()) { lastNonEmpty = i; break; }
    }

    int cmdWpm = m_speed;
    const int epoch = m_drainEpoch;
    const std::shared_ptr<std::atomic<bool>> speedIntent = m_speedIntentValid;
    const QPointer<CwxModel> self(this);
    const auto restoreSpeed = qScopeGuard([self, &cmdWpm, epoch, speedIntent, &route] {
        // This is cleanup, not a fresh keying intent. Every early return must
        // restore the base speed too. An epoch change means clearBuffer already
        // restored it, or the original session has gone away; don't write into
        // a replacement batch/session from this old stack frame.
        if (self && speedIntent->load(std::memory_order_acquire)
            && epoch == self->m_drainEpoch && cmdWpm != self->m_speed) {
            self->dispatchSpeed(self->m_speed, CwTextRequest::Origin::Restore, epoch, route);
        }
    });
    for (int i = 0; i < segs.size(); ++i) {
        if (!permit()) {
            return;
        }
        const SpeedSegment& seg = segs[i];
        if (seg.wpm != cmdWpm) {
            cmdWpm = seg.wpm;
            if (!dispatchSpeed(seg.wpm, CwTextRequest::Origin::Transient, epoch, route)) {
                if (self && permit()) { clearBuffer(); }
                return;
            }
        }
        if (!permit()) {
            return;
        }
        if (!seg.text.isEmpty()) {
            if (m_nextBlock > quint64(std::numeric_limits<int>::max())) { clearBuffer(); return; }
            const CwTextRequest request{CwTextRequest::Field::Send, 0, seg.text, int(m_nextBlock++)};
            if (dispatchRequest(request, epoch, i == lastNonEmpty ? seg.text.length() : -1, route)
                == ReceiveDispatch::Unsupported) {
                if (self && permit()) { clearBuffer(); }
                return;
            }
        }
        if (!permit()) {
            return;
        }
        if (!seg.text.isEmpty() && !notifyTransmission(seg.text, seg.wpm, permit, route)) {
            return;
        }
    }
}

bool CwxModel::notifyTransmission(const QString& text, int wpm, const TransmissionPermit& permit,
                                  const TransmissionRoute& route)
{
    if (!permit()) {
        return false;
    }
    const TextSender sender = route.text ? route.text : m_textSender;
    if (sender && !sender(text, wpm)) {
        if (permit()) {
            clearBuffer();
        }
        return false;
    }
    if (!permit()) {
        return false;
    }
    emit transmissionRequested(text, wpm);
    return permit();
}

void CwxModel::send(const QString& text)
{
    send(text, {});
}

void CwxModel::setPracticeMode(bool on)
{
    if (on != m_practice) {
        m_practice = on;
        emit practiceModeChanged(m_practice);
    }
}

void CwxModel::practiceSend(const QString& text)
{
    if (text.isEmpty()) {
        return;
    }
    const QPointer<CwxModel> self(this);
    const QVector<SpeedSegment> segs = m_speedModifiersEnabled
        ? expandSpeedModifiers(text, m_speed, m_speedStep)
        : QVector<SpeedSegment>{{text, m_speed}};
    for (const SpeedSegment& seg : segs) {
        if (!seg.text.isEmpty()) {
            emit transmissionRequested(seg.text, seg.wpm);
            if (!self || !m_practice) { return; }
        }
    }
}

bool CwxModel::practiceSendMacro(int idx)
{
    if (idx < 1 || idx > 12) {
        return false;
    }
    const std::optional<QString> resolved = resolveForSend(m_macros[idx - 1].text);
    if (!resolved) {
        return false;
    }
    if (resolved->isEmpty()) {
        emit requestRejected(tr("Practice: macro F%1 is empty or not loaded yet.").arg(idx));
        return false;
    }
    practiceSend(*resolved);
    return true;
}

void CwxModel::send(const QString& text, const TransmissionRoute& route)
{
    if (text.isEmpty()) {
        return;
    }
    if (m_practice) {   // before admission: practice never takes TX
        practiceSend(text);
        return;
    }
    const TransmissionPermit permit = admitTransmission(route);
    if (!permit) {
        return;
    }
    if (!m_speedModifiersEnabled) {
        notifyTransmission(text, m_speed, permit, route);
    } else {
        emitExpandedSend(expandSpeedModifiers(text, m_speed, m_speedStep), permit, route);
    }
    if (permit()) {
        if (route.dispatched) {
            route.dispatched(m_drainEpoch, false);
        } else {
            emit transmissionDispatched(m_drainEpoch, false);
        }
    }
}

void CwxModel::sendChar(const QString& ch)
{
    sendChar(ch, {});
}

void CwxModel::sendChar(const QString& ch, const TransmissionRoute& route)
{
    if (ch.isEmpty()) return;
    if (m_practice) { practiceSend(ch); return; }
    const TransmissionPermit permit = admitTransmission(route);
    if (!permit) {
        return;
    }
    // Live-mode chars go via the reply path (not fire-and-forget commandReady)
    // so each char's radio_index advances the drain watch. Without this a
    // live-typing-only session arms no watch and the ~60 s stuck-TX survives,
    // and chars typed after a macro would be truncated by a stale watch. (#3949)
    if (m_nextBlock > quint64(std::numeric_limits<int>::max())) { clearBuffer(); return; }
    const QPointer<CwxModel> self(this);
    const CwTextRequest request{CwTextRequest::Field::Send, 0, ch, int(m_nextBlock++)};
    if (dispatchRequest(request, m_drainEpoch, ch.length(), route) == ReceiveDispatch::Unsupported) {
        if (self && permit()) { clearBuffer(); }
        return;
    }
    if (permit() && notifyTransmission(ch, m_speed, permit, route)) {
        if (route.dispatched) { route.dispatched(m_drainEpoch, false); }
        else { emit transmissionDispatched(m_drainEpoch, false); }
    }
}

void CwxModel::sendMacro(int idx)
{
    sendMacro(idx, {});
}

void CwxModel::setStoredMacrosControl(CwStoredMacrosControl control)
{
    control.slotCount = qBound(0, control.slotCount, 12);
    control.maxMacroChars = qMax(0, control.maxMacroChars);
    m_macroControl = std::move(control);
}

QString CwxModel::macroName(int idx) const
{
    if (m_macroControl.memoryPrefix.isEmpty()) {
        return tr("F%1").arg(idx + 1);
    }
    return tr("%1%2 (F%2)").arg(m_macroControl.memoryPrefix).arg(idx + 1);
}

void CwxModel::refreshMacros()
{
    dispatchRequest({CwTextRequest::Field::RefreshMacros}, m_drainEpoch, -1);
}

bool CwxModel::macroLoaded(int idx) const
{
    return idx >= 0 && idx < storedMacroCount() && m_macros[idx].loaded;
}

bool CwxModel::macrosLoaded() const
{
    return std::all_of(m_macros.begin(), m_macros.begin() + storedMacroCount(),
                       [](const MacroSlot& slot) { return slot.loaded; });
}

QString CwxModel::macroReadOnlyReason(int idx) const
{
    if (idx < 0 || idx >= storedMacroCount()) {
        return tr("This radio has no memory for F%1.").arg(idx + 1);
    }
    if (lazyMacroLoad() && !macroLoaded(idx)) {
        return tr("Waiting for %1 from the radio. Reopen Setup to retry.").arg(macroName(idx));
    }
    if (m_macros[idx].overLimit) {
        return tr("%1 exceeds %2 characters. It is read-only and cannot be sent here.")
            .arg(macroName(idx)).arg(maxMacroChars());
    }
    return {};
}

void CwxModel::clearMacros()
{
    // Clear the whole session before notifying any editor, including one
    // with focus and a draft in a slot whose last reported value was empty.
    m_macros = {};
    emit macrosCleared();
}

std::optional<QString> CwxModel::resolveMacroForSend(int idx)
{
    const QString reason = macroReadOnlyReason(idx);
    if (!reason.isEmpty()) {
        const QPointer<CwxModel> self(this);
        if (lazyMacroLoad() && idx >= 0 && idx < storedMacroCount() && !macroLoaded(idx)) {
            refreshMacros();
        }
        if (self) { emit requestRejected(reason); }
        return std::nullopt;
    }
    if (m_macros[idx].pendingSave) {
        const QPointer<CwxModel> self(this);
        refreshMacros();
        if (self) {
            emit requestRejected(tr("Waiting for the radio to confirm %1. Try again after readback.")
                                     .arg(macroName(idx)));
        }
        return std::nullopt;
    }
    const std::optional<QString> text = resolveForSend(m_macros[idx].text);
    if (!text || !lazyMacroLoad()) {
        return text;
    }
    QString error;
    if (text->isEmpty()) {
        error = tr("the memory is empty");
    } else if (maxMacroChars() > 0 && text->size() > maxMacroChars()) {
        error = tr("the expanded message exceeds %1 characters").arg(maxMacroChars());
    } else if (m_macroValidator) {
        error = m_macroValidator(*text);
    }
    if (!error.isEmpty()) {
        emit requestRejected(tr("%1 was not sent (%2).").arg(macroName(idx), error));
        return std::nullopt;
    }
    return text;
}

void CwxModel::sendMacro(int idx, const TransmissionRoute& route)
{
    if (idx < 1 || idx > storedMacroCount()) { return; }
    if (m_practice) { practiceSendMacro(idx); return; }
    // Refuse an unread, unconfirmed or invalid macro before TX admission.
    const std::optional<QString> resolved = resolveMacroForSend(idx - 1);
    if (!resolved) {
        return;
    }
    const QString text = *resolved;
    const TransmissionPermit permit = admitTransmission(route);
    if (!permit) {
        return;
    }
    if (text.isEmpty()) {
        // Local copy not yet synced (the macroN= status is still pending in the
        // first seconds after connect) — fall back to radio-side expansion so an
        // early F-key press still transmits instead of silently keying nothing.
        // The radio is authoritative for stored macros (Principle II).
        // No client-side character count exists, so this can only complete
        // local dispatch, never claim that the radio has finished transmitting.
        const QPointer<CwxModel> self(this);
        if (dispatchRequest({CwTextRequest::Field::SendMacro, idx}, m_drainEpoch, -1, route)
            == ReceiveDispatch::Unsupported) {
            if (self && permit()) { clearBuffer(); }
            return;
        }
        if (permit()) {
            if (route.dispatched) { route.dispatched(m_drainEpoch, true); }
            else { emit transmissionDispatched(m_drainEpoch, true); }
        }
        return;
    }
    if (!m_speedModifiersEnabled) {
        notifyTransmission(text, m_speed, permit, route);
    } else {
        // Expand speed modifiers client-side via cwx send blocks rather than
        // cwx macro send N.  When no modifiers are present the result is a
        // single cwx send identical in effect to the radio-side expansion, but
        // the unified path ensures + / - prefixes are never forwarded to the
        // radio where they would be misread as prosigns (AR / hyphen).
        emitExpandedSend(expandSpeedModifiers(text, m_speed, m_speedStep), permit, route);
    }
    if (permit()) {
        if (route.dispatched) { route.dispatched(m_drainEpoch, false); }
        else { emit transmissionDispatched(m_drainEpoch, false); }
    }
}

void CwxModel::saveMacro(int idx, const QString& text)
{
    const QString reason = macroReadOnlyReason(idx);
    if (!reason.isEmpty()) {
        emit requestRejected(reason);
        return;
    }
    // Edits arrive on every keystroke. A modal warning would take focus
    // and discard the draft before the operator can correct it.
    const QString portable = portableMacroText(text);
    if (maxMacroChars() > 0 && portable.size() > maxMacroChars()) {
        emit requestRejected(tr("%1 was not saved. The limit is %2 characters.")
                                 .arg(macroName(idx)).arg(maxMacroChars()), MessageSeverity::Info);
        return;
    }
    if (!m_macroControl.allowedCharacters.isEmpty()) {
        for (qsizetype i = 0; i < portable.size(); ++i) {
            if (!m_macroControl.allowedCharacters.contains(portable.at(i))) {
                emit requestRejected(tr("%1 was not saved. Unsupported character at position %2 in the memory text.")
                                         .arg(macroName(idx)).arg(i + 1), MessageSeverity::Info);
                return;
            }
        }
    }
    const CwTextRequest request{CwTextRequest::Field::SaveMacro, idx, portable};
    const QPointer<CwxModel> self(this);
    const bool needsReadback = lazyMacroLoad();
    const std::optional<QString> previous = m_macros[idx].pendingSave;
    if (needsReadback) {
        // Register before dispatch in case the sender reports synchronously.
        // The last confirmed macro and its local template remain untouched.
        m_macros[idx].pendingSave = text;
    }
    const ReceiveDispatch result = dispatchRequest(request, m_drainEpoch, -1);
    if (!self) { return; }
    if (result == ReceiveDispatch::Unsupported || (needsReadback && result != ReceiveDispatch::Dispatched)) {
        if (needsReadback && m_macros[idx].pendingSave == text) {
            m_macros[idx].pendingSave = previous;
        }
        if (request.valid() && needsReadback) {
            emit requestRejected(tr("%1 was not saved. The edit could not be sent to the radio.")
                                     .arg(macroName(idx)), MessageSeverity::Info);
        } else if (request.valid()) {
            emit requestRejected(tr("F%1 was not saved. The radio refused the memory text. "
                                    "Check the supported characters.").arg(idx + 1));
        }
        return;
    }
    if (!needsReadback) {
        m_macros[idx].text = text;
        if (m_macroTemplates.save) {
            m_macroTemplates.save(idx, hasCallPlaceholder(text) ? text : QString());
        }
    }
}

QString CwxModel::portableMacroText(const QString& typed) const
{
    // Strip the client-only +/- speed-modifier prefixes before writing to the
    // radio's shared macro store. The +/- syntax is an AetherSDR extension; a
    // Multi-Flex peer (SmartSDR/Maestro) that plays this stored slot would key a
    // leading '+' as the AR prosign (CWX.cs HandleSpecialStrings maps " + " ↔
    // " AR "). Store the plain keyed text so shared slots stay portable.
    // (Principle VII: sanitise at the boundary where the bytes leave.) The strip
    // reuses expandSpeedModifiers — its segment text has the modifier prefixes
    // already removed; joining the segments reconstructs the plain message.
    // {CALL} goes the same way: another client would key it as characters.
    if (!m_speedModifiersEnabled) {
        return withoutCallPlaceholder(typed);
    }
    QString plain;
    for (const auto& seg : expandSpeedModifiers(typed, m_speed, m_speedStep))
        plain += seg.text;
    return withoutCallPlaceholder(plain);
}

QString CwxModel::macroTextFor(int idx, const QString& reported)
{
    const QString typed = m_macroTemplates.load ? m_macroTemplates.load(idx) : QString();
    if (typed.isEmpty() || !hasCallPlaceholder(typed)) { return reported; }
    // A reported slot arrives with '*' read as '=' (the radio's BT alias), so
    // the typed text is compared the same way.
    QString expected = portableMacroText(typed);
    if (m_speedModifiersEnabled) {
        expected.replace(QLatin1Char('*'), QLatin1Char('='));
    }
    // A slot that differs was changed elsewhere, or belongs to another client
    // identity (the radio keeps a set of slots per GUI client): the radio's
    // text stands. The saved text is left alone; only saveMacro() replaces it.
    const Qt::CaseSensitivity sensitivity = m_speedModifiersEnabled
        ? Qt::CaseSensitive : Qt::CaseInsensitive;
    return expected.compare(reported, sensitivity) == 0 ? typed : reported;
}

void CwxModel::erase(int numChars)
{
    // Post-erase sent-index semantics need hardware qualification (#3949).
    // Preserve the existing cancellation behavior without guessing a new tail;
    // the original operation must retain this erase through terminal delivery.
    if (m_practice) {
        // Nothing leaves the client in practice, not even an erase that could
        // cut a real message still queued on the radio.
        emit practiceSidetoneCancelled();
        return;
    }
    const QPointer<CwxModel> self(this);
    dispatchRequest({CwTextRequest::Field::Erase, numChars}, m_drainEpoch, -1);
    if (!self) { return; }
    emit transmissionCancelled();
}

void CwxModel::clearBuffer()
{
    ++*m_clearCount;   // before the re-entry guard: a nested stop is still a stop
    if (m_clearing) {
        return;
    }
    m_clearing = true;
    const QPointer<CwxModel> self(this);
    const auto clearing = qScopeGuard([self] { if (self) { self->m_clearing = false; } });
    resetDrainWatch();    // abort pending watch + bump epoch (#3949)
    m_pendingWpmEchoes.clear();
    // Re-anchor WPM before clearing so ESC can't leave the radio parked at
    // a transient speed that was in-flight from an expandedSend sequence.
    dispatchRequest({CwTextRequest::Field::Speed, m_speed, {}, 0, CwTextRequest::Origin::Restore}, m_drainEpoch, -1);
    if (!self) { return; }
    dispatchRequest({CwTextRequest::Field::Clear}, m_drainEpoch, -1);
    if (!self) { return; }
    emit transmissionCancelled();
}

void CwxModel::resetDrainWatch()
{
    m_queueValid->store(false, std::memory_order_release);
    m_queueValid = std::make_shared<std::atomic<bool>>(true);
    retireSpeedIntent();
    abandonDrainWatch();
}

void CwxModel::abandonDrainWatch()
{
    // Bumping the epoch invalidates any in-flight cwx-send reply so it can't
    // re-arm the watch for a batch the radio has discarded. Clearing the end
    // index also releases the monotonic guard in handleSendReply(), so a fresh
    // session after reconnect can arm at a smaller radio_index. (#3949)
    ++m_drainEpoch;
    m_cwxEndIndex = -1;
}

void CwxModel::handleSendReply(const CwTextReply& reply, int epoch, int nChars)
{
    // Stale-reply guard: a reply for a batch that was aborted (ESC/clear/
    // disconnect) after the command was sent carries the pre-abort epoch and
    // must not re-arm the watch. Without this, a late reply arriving after ESC
    // — easy over SmartLink latency — would arm at an index the radio already
    // discarded, causing a spurious mid-message xmit 0 later. (#3949)
    if (epoch != m_drainEpoch)
        return;
    if (reply.kind != CwTextReply::Kind::Queued) {
        qCWarning(lcCw) << "CwxModel: cwx send failed, result=" << reply.code;
        clearBuffer();
        return;
    }
    const int radioIndex = reply.startIndex;
    // radio_index is the FIRST-char (insertion-start) queue position of this
    // batch, so the last char — the value cwx sent= must reach to release TX —
    // is radio_index + nChars - 1. Verified on FLEX-6500 fw 4.2.20.41343 (see
    // handleSendReply() doc in the header). nChars is always >= 1 for a real
    // send; guard defensively so an empty batch can't retract the index. (#3949)
    if (radioIndex < 0 || nChars < 1 || radioIndex > std::numeric_limits<int>::max() - (nChars - 1)) {
        qCWarning(lcCw) << "CwxModel: invalid character count in send reply";
        clearBuffer();
        return;
    }
    const int endIndex = radioIndex + nChars - 1;
    // Only ever advance the watch, never retract it. cwx send replies on the
    // single command socket are normally ordered, but if two back-to-back
    // macros' replies arrive out of order, a smaller end index must not
    // overwrite a larger one — that would release TX while the later batch
    // still has chars queued. m_cwxEndIndex is -1 while idle, so the first
    // reply of a batch always takes. (#3949)
    if (endIndex > m_cwxEndIndex) {
        m_cwxEndIndex = endIndex;
    }
}

void CwxModel::setSpeed(int wpm)
{
    wpm = clampWpm(wpm);
    if (wpm != m_speed) {
        if (m_pendingWpmEchoes.size() >= kMaximumSpeedEchoes) {
            const QString reason = tr("CWX speed change refused: too many unacknowledged speed changes.");
            qCWarning(lcCw) << reason;
            emit requestRejected(reason);
            return;
        }
        const int previous = m_speed;
        retireSpeedIntent(true);
        const std::shared_ptr<std::atomic<bool>> intent = m_speedIntentValid;
        m_speed = wpm;
        const QPointer<CwxModel> self(this);
        const ReceiveDispatch result = dispatchRequest({CwTextRequest::Field::Speed, wpm}, m_drainEpoch, -1);
        if (!self || !intent->load(std::memory_order_acquire)) { return; }
        if (result == ReceiveDispatch::Unsupported && m_speed == wpm) {
            m_speed = previous;
            emit speedChanged(m_speed);
            return;
        }
        emit speedChanged(m_speed);
    }
}

void CwxModel::adoptSpeed(int wpm)
{
    wpm = clampWpm(wpm);
    if (wpm != m_speed) {
        retireSpeedIntent();
        m_speed = wpm;
        emit speedChanged(m_speed);
    }
}

void CwxModel::setSpeedStep(int step)
{
    step = qBound(1, step, 20);
    if (step != m_speedStep) {
        m_speedStep = step;
        emit speedStepChanged(m_speedStep);
    }
}

void CwxModel::setDelay(int ms)
{
    ms = qBound(0, ms, 2000);
    if (ms != m_delay) {
        const int previous = m_delay;
        m_delay = ms;
        const QPointer<CwxModel> self(this);
        const ReceiveDispatch result = dispatchRequest({CwTextRequest::Field::Delay, ms}, m_drainEpoch, -1);
        if (!self) { return; }
        if (result == ReceiveDispatch::Unsupported && m_delay == ms) { m_delay = previous; }
        emit delayChanged(m_delay);
    }
}

void CwxModel::setQsk(bool on)
{
    if (on != m_qsk) {
        const bool previous = m_qsk;
        m_qsk = on;
        const QPointer<CwxModel> self(this);
        const ReceiveDispatch result = dispatchRequest({CwTextRequest::Field::Qsk, on ? 1 : 0}, m_drainEpoch, -1);
        if (!self) { return; }
        if (result == ReceiveDispatch::Unsupported && m_qsk == on) { m_qsk = previous; }
        emit qskChanged(m_qsk);
    }
}

void CwxModel::setLive(bool on)
{
    if (on != m_live) {
        m_live = on;
        emit liveChanged(m_live);
    }
}

void CwxModel::applyStatusDelta(const CwxStatusDelta& d)
{
    // Applied in the order the radio's keys sort, as the key/value loop did.
    const QPointer<CwxModel> self(this);
    if (d.breakInDelay && *d.breakInDelay != m_delay) {
        m_delay = *d.breakInDelay;
        emit delayChanged(m_delay);
        if (!self) { return; }
    }
    if (d.erase) {
        emit erased(d.erase->first, d.erase->second);
        if (!self) { return; }
    }
    for (const auto& [index, text] : d.macros) {
        if (index < 0 || index >= storedMacroCount()) { continue; }
        MacroSlot& slot = m_macros[index];
        slot.loaded = true;
        slot.overLimit = maxMacroChars() > 0 && text.size() > maxMacroChars();
        const std::optional<QString> pending = std::exchange(slot.pendingSave, std::nullopt);
        const bool confirmed = pending && portableMacroText(*pending).compare(text, Qt::CaseInsensitive) == 0;
        if (confirmed) {
            const QString saved = hasCallPlaceholder(*pending) ? *pending : QString();
            slot.text = saved.isEmpty() ? text : saved;
            if (m_macroTemplates.save) {
                m_macroTemplates.save(index, saved);
                if (!self) { return; }
            }
        } else {
            slot.text = slot.overLimit ? text : macroTextFor(index, text);
        }
        emit macroChanged(index, slot.text);
        if (self && pending && !confirmed) {
            emit requestRejected(tr("%1 did not match the edit. Using the radio memory.")
                                     .arg(macroName(index)), MessageSeverity::Info);
        }
        if (!self) { return; }
    }
    if (d.qsk && *d.qsk != m_qsk) {
        m_qsk = *d.qsk;
        emit qskChanged(m_qsk);
        if (!self) { return; }
    }
    if (d.queueDrained) {
        // Legacy path: an empty queue= would mean the radio's CWX buffer has
        // drained. Firmware doesn't actually emit this (confirmed on FLEX-6500
        // fw 4.2.20.41343 — the reply-radio_index watch exists precisely
        // because queue= never arrives), so this is a belt-and-suspenders
        // fallback should a future firmware start sending it. If it does, the
        // reply-radio_index machinery can be retired in favour of this path —
        // tracked in #4028 (protocol/upstream). (#3949)
        emit queueEmpty();
        if (!self) { return; }
    }
    if (d.sent) {
        const int idx = *d.sent;
        m_sentIndex = idx;
        emit charSent(idx);
        if (!self) { return; }
        // Queue drain detection: radio_index captured from cwx send
        // reply tells us the last char position of the queued batch.
        // Fire queueEmpty() so RadioModel can release MOX. (#3949)
        if (m_cwxEndIndex >= 0 && idx >= m_cwxEndIndex) {
            m_cwxEndIndex = -1;
            emit queueEmpty();
            if (!self) { return; }
        }
    }
    if (d.wpm) {
        const int v = *d.wpm;
        const auto echo = std::find_if(m_pendingWpmEchoes.cbegin(), m_pendingWpmEchoes.cend(),
            [v](const std::shared_ptr<const int>& pending) { return *pending == v; });
        if (echo != m_pendingWpmEchoes.cend()) {
            // A newer echo may skip superseded writes that never reached
            // the terminal. Retain later tickets so an older operator or
            // transient echo cannot retire the newest queued speed edit.
            m_pendingWpmEchoes.erase(m_pendingWpmEchoes.cbegin(), std::next(echo));
        } else if (v != m_speed) {
            retireSpeedIntent();
            m_speed = v;
            emit speedChanged(m_speed);
            if (!self) { return; }
        }
    }
}

} // namespace AetherSDR
