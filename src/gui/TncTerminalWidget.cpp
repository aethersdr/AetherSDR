#include "gui/TncTerminalWidget.h"

#include "core/ThemeManager.h"

#include <QAccessible>
#include <QAccessibleTextInterface>
#include <QAccessibleWidget>
#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QFocusEvent>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPen>
#include <QResizeEvent>
#include <QScrollBar>
#include <QStyleHints>
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
#include <QAccessibilityHints>
#endif
#include <QTimer>

#include <algorithm>
#include <array>

namespace AetherSDR {

namespace {

constexpr int kMinMarginX = 16;
constexpr int kMarginY = 10;
constexpr int kMaxHistoryEntries = 100;
constexpr int kCursorBlinkMs = 530;
constexpr int kA11ySettleMs = 120;
constexpr int kA11yMaxDelayMs = 450;

// Sentinel color indices in AnsiTerminalBuffer::Cell::fg for local semantic
// TNC lines (mapped to theme tokens in resolveColor()).
constexpr uint8_t kSemanticPrompt  = 240;
constexpr uint8_t kSemanticSystem  = 241;
constexpr uint8_t kSemanticMonitor = 242;
constexpr uint8_t kSemanticEcho    = 243;

QString stripAnsiForA11y(const QString& text)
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

QString formatAirtimeDuration(int ms)
{
    const int totalSec = std::max(1, (ms + 500) / 1000);
    if (totalSec < 60) {
        return QStringLiteral("~%1 s").arg(totalSec);
    }
    const int mins = totalSec / 60;
    const int secs = totalSec % 60;
    if (mins < 60) {
        return secs > 0
            ? QStringLiteral("~%1m %2s").arg(mins).arg(secs)
            : QStringLiteral("~%1m").arg(mins);
    }
    const int hrs = mins / 60;
    const int remMins = mins % 60;
    return QStringLiteral("~%1h %2m").arg(hrs).arg(remMins);
}

QFont chooseTerminalFont(const QWidget* widget, double pointSize)
{
    QFont font = ThemeManager::instance().font(widget, QStringLiteral("font.family.mono"));
    font.setStyleHint(QFont::Monospace);
    font.setFixedPitch(true);
    font.setPointSizeF(pointSize);
    if (font.family().isEmpty() || !QFontInfo(font).fixedPitch()) {
        font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        font.setPointSizeF(pointSize);
    }
    return font;
}

bool prefersReducedMotion()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    if (const auto* hints = QGuiApplication::styleHints()) {
        if (const auto* a11y = hints->accessibility()) {
            return a11y->motionPreference() == Qt::MotionPreference::ReducedMotion;
        }
    }
#endif
    return false;
}

class TncTerminalWidgetAccessible final
    : public QAccessibleWidget
    , public QAccessibleTextInterface {
public:
    explicit TncTerminalWidgetAccessible(TncTerminalWidget* widget)
        : QAccessibleWidget(widget, QAccessible::EditableText)
    {
    }

    void* interface_cast(QAccessible::InterfaceType t) override
    {
        if (t == QAccessible::TextInterface) {
            return static_cast<QAccessibleTextInterface*>(this);
        }
        return QAccessibleWidget::interface_cast(t);
    }

    QAccessible::State state() const override
    {
        QAccessible::State s = QAccessibleWidget::state();
        s.multiLine = true;
        s.editable = true;
        return s;
    }

    QString text(QAccessible::Text t) const override
    {
        if (t == QAccessible::Value) {
            if (const auto* term = terminal()) {
                return term->plainText();
            }
        }
        return QAccessibleWidget::text(t);
    }

    // QAccessibleTextInterface
    void selection(int selectionIndex, int* startOffset, int* endOffset) const override
    {
        if (startOffset) {
            *startOffset = 0;
        }
        if (endOffset) {
            *endOffset = 0;
        }
        const auto* term = terminal();
        if (!term || selectionIndex != 0) {
            return;
        }
        const auto doc = term->accessibleDocument();
        if (doc.selStart >= 0 && doc.selEnd > doc.selStart) {
            if (startOffset) {
                *startOffset = doc.selStart;
            }
            if (endOffset) {
                *endOffset = doc.selEnd;
            }
        }
    }

    int selectionCount() const override
    {
        const auto* term = terminal();
        if (!term) {
            return 0;
        }
        const auto doc = term->accessibleDocument();
        return (doc.selStart >= 0 && doc.selEnd > doc.selStart) ? 1 : 0;
    }

    void addSelection(int startOffset, int endOffset) override
    {
        if (auto* term = terminal()) {
            term->setAccessibleSelection(startOffset, endOffset);
        }
    }

    void removeSelection(int selectionIndex) override
    {
        if (selectionIndex == 0) {
            if (auto* term = terminal()) {
                term->setAccessibleSelection(-1, -1);
            }
        }
    }

    void setSelection(int selectionIndex, int startOffset, int endOffset) override
    {
        if (selectionIndex == 0) {
            if (auto* term = terminal()) {
                term->setAccessibleSelection(startOffset, endOffset);
            }
        }
    }

    int cursorPosition() const override
    {
        const auto* term = terminal();
        return term ? term->accessibleDocument().cursorOffset : 0;
    }

    void setCursorPosition(int position) override
    {
        if (auto* term = terminal()) {
            term->setAccessibleCursorPosition(position);
        }
    }

    QString text(int startOffset, int endOffset) const override
    {
        const auto* term = terminal();
        if (!term) {
            return {};
        }
        const QString full = term->plainText();
        const int len = full.size();
        const int s = std::clamp(startOffset, 0, len);
        const int e = std::clamp(endOffset, 0, len);
        if (e <= s) {
            return {};
        }
        return full.mid(s, e - s);
    }

    int characterCount() const override
    {
        const auto* term = terminal();
        return term ? term->plainText().size() : 0;
    }

    QRect characterRect(int offset) const override
    {
        const auto* term = terminal();
        return term ? term->accessibleCharRect(offset) : QRect();
    }

    int offsetAtPoint(const QPoint& point) const override
    {
        const auto* term = terminal();
        return term ? term->accessibleOffsetAtPoint(point) : -1;
    }

    void scrollToSubstring(int, int) override {}

    QString attributes(int offset, int* startOffset, int* endOffset) const override
    {
        const int count = characterCount();
        if (startOffset) {
            *startOffset = std::clamp(offset, 0, count);
        }
        if (endOffset) {
            *endOffset = count;
        }
        return {};
    }

private:
    TncTerminalWidget* terminal() const
    {
        return qobject_cast<TncTerminalWidget*>(object());
    }
};

QAccessibleInterface* tncTerminalAccessibleFactory(const QString& key, QObject* object)
{
    if (key == QLatin1String("AetherSDR::TncTerminalWidget")) {
        if (auto* term = qobject_cast<TncTerminalWidget*>(object)) {
            return new TncTerminalWidgetAccessible(term);
        }
    }
    return nullptr;
}

} // namespace

TncTerminalWidget::TncTerminalWidget(QWidget* parent)
    : QAbstractScrollArea(parent)
    , m_buffer(AnsiTerminalBuffer::kDefaultCols, AnsiTerminalBuffer::kDefaultRows)
{
    static bool s_accessibilityFactoryInstalled = false;
    if (!s_accessibilityFactoryInstalled) {
        s_accessibilityFactoryInstalled = true;
        QAccessible::installFactory(tncTerminalAccessibleFactory);
    }

    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_InputMethodEnabled, true);
    setProperty("aetherTextEntry", true);
    viewport()->setCursor(Qt::IBeamCursor);
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent, true);

    setAccessibleName(QStringLiteral("TNC Terminal"));
    setAccessibleDescription(QStringLiteral(
        "Direct-input 80-column AX.25 packet radio terminal with CP437, Latin-1, UTF-8 and ANSI-BBS support. "
        "Type TNC commands at the cmd prompt or message text while connected."));

    m_blinkTimer = new QTimer(this);
    m_blinkTimer->setInterval(kCursorBlinkMs);
    connect(m_blinkTimer, &QTimer::timeout, this, [this] {
        if (prefersReducedMotion()) {
            m_cursorVisible = true;
            m_blinkTimer->stop();
        } else {
            m_cursorVisible = !m_cursorVisible;
        }
        viewport()->update();
    });

    m_a11yTimer = new QTimer(this);
    m_a11yTimer->setSingleShot(true);
    m_a11yTimer->setInterval(kA11ySettleMs);
    connect(m_a11yTimer, &QTimer::timeout, this, &TncTerminalWidget::flushAccessibilityAnnouncement);

    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this] {
        updateFontAndMetrics();
        viewport()->update();
    });

    updateFontAndMetrics();
    updateScrollBar(true);
}

void TncTerminalWidget::setMode(TncTerminal::Mode mode)
{
    if (m_mode == mode) {
        return;
    }
    if (m_mode == TncTerminal::Mode::Converse) {
        // A peer disconnect must never turn staged text into a command.
        m_input.clear();
        m_inputCursor = 0;
        m_ghostSuffix.clear();
    }
    m_mode = mode;
    if (m_mode == TncTerminal::Mode::Command) {
        m_buffer.ensureLineStart();
        updateScrollBar(isPinnedToBottom());
    }
    m_completionMatches.clear();
    m_completionIndex = -1;
    m_completionSeed.clear();
    updateGhostCompletion();
    viewport()->update();
}

void TncTerminalWidget::setAnsiEnabled(bool enabled)
{
    m_buffer.setAnsiEnabled(enabled);
}

void TncTerminalWidget::setCharset(AnsiTerminalBuffer::Charset charset)
{
    m_buffer.setCharset(charset);
}

void TncTerminalWidget::appendPeerBytes(const QByteArray& rawBytes)
{
    if (rawBytes.isEmpty()) {
        return;
    }
    const bool pinned = isPinnedToBottom();
    const int beforeOffset = accessibleDocument().editStartOffset;
    m_buffer.feedBytes(rawBytes);
    syncEvictions(pinned);
    updateScrollBar(pinned);
    viewport()->update();

    QString decoded = AnsiTerminalBuffer::decodeBytes(rawBytes, m_buffer.charset());
    decoded = stripAnsiForA11y(decoded);
    decoded.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    decoded.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    queueAccessibilityText(decoded, beforeOffset);
}

void TncTerminalWidget::appendLocalText(const QString& text, TncTerminal::OutputKind kind)
{
    if (text.isEmpty()) {
        return;
    }
    const bool pinned = isPinnedToBottom();
    const int beforeOffset = accessibleDocument().editStartOffset;
    uint8_t fg = AnsiTerminalBuffer::kDefaultColor;
    uint8_t flags = 0;

    switch (kind) {
    case TncTerminal::OutputKind::System:
        fg = kSemanticSystem;
        m_buffer.ensureLineStart();
        break;
    case TncTerminal::OutputKind::CommandResult:
        fg = AnsiTerminalBuffer::kDefaultColor;
        break;
    case TncTerminal::OutputKind::LocalEcho:
        fg = kSemanticEcho;
        break;
    case TncTerminal::OutputKind::Monitor:
        fg = kSemanticMonitor;
        m_buffer.ensureLineStart();
        break;
    }

    QString cleaned = text;
    if ((kind == TncTerminal::OutputKind::System || kind == TncTerminal::OutputKind::Monitor)
        && cleaned == QLatin1String("\n")) {
        return;
    }

    if (cleaned.contains(QLatin1Char('\x1B'))) {
        m_buffer.writeAnsiLocalText(cleaned);
    } else {
        m_buffer.writeLocalText(cleaned, fg, AnsiTerminalBuffer::kDefaultColor, flags);
    }
    syncEvictions(pinned);
    updateScrollBar(pinned);
    viewport()->update();

    queueAccessibilityText(stripAnsiForA11y(cleaned), beforeOffset);
}

void TncTerminalWidget::clearTerminal()
{
    clearSelection();
    m_buffer.clearAll();
    m_a11yPendingText.clear();
    m_a11yInsertOffset = -1;
    if (m_a11yTimer) {
        m_a11yTimer->stop();
    }
    updateScrollBar(true);
    viewport()->update();
}

QString TncTerminalWidget::plainText() const
{
    return accessibleDocument().text;
}

TncTerminalWidget::AccessibleDocument TncTerminalWidget::accessibleDocument() const
{
    AccessibleDocument doc;
    const int total = m_buffer.totalLines();
    int lastRow = m_buffer.cursorVirtualRow();
    for (int r = total - 1; r > lastRow; --r) {
        const AnsiTerminalBuffer::Row& row = m_buffer.rowAt(r);
        for (const AnsiTerminalBuffer::Cell& c : row) {
            if (c.ch != u' ' && c.ch != u'\0') {
                lastRow = r;
                break;
            }
        }
        if (lastRow == r) {
            break;
        }
    }

    CellPos selA = m_selAnchor;
    CellPos selB = m_selEnd;
    if (selA.virtualRow > selB.virtualRow
        || (selA.virtualRow == selB.virtualRow && selA.col > selB.col)) {
        std::swap(selA, selB);
    }

    const int liveVRow = liveBaseVirtualRow();
    const int endCommittedRow = std::min(total - 1, std::max(lastRow, liveVRow - 1));
    QString out;
    for (int r = 0; r <= endCommittedRow; ++r) {
        const AnsiTerminalBuffer::Row& row = m_buffer.rowAt(r);
        QString line;
        line.reserve(static_cast<int>(row.size()));
        for (const AnsiTerminalBuffer::Cell& c : row) {
            line.append(QChar(c.ch));
        }
        while (!line.isEmpty() && line.back() == QLatin1Char(' ')) {
            line.chop(1);
        }
        const int lineStart = out.size();
        if (m_hasSelection) {
            if (r == selA.virtualRow) {
                doc.selStart = lineStart + std::clamp(selA.col, 0, static_cast<int>(line.size()));
            }
            if (r == selB.virtualRow) {
                doc.selEnd = lineStart + std::clamp(selB.col + 1, 0, static_cast<int>(line.size()));
            }
        }
        out.append(line);
        if (r < endCommittedRow) {
            out.append(QLatin1Char('\n'));
        }
    }

    const QString prompt = (m_mode == TncTerminal::Mode::Command)
        ? QStringLiteral("cmd: ") : QString();
    if (!out.isEmpty() && (liveVRow > endCommittedRow || m_mode == TncTerminal::Mode::Command)) {
        if (m_mode == TncTerminal::Mode::Command && endCommittedRow == liveVRow && m_buffer.cursorCol() == 0) {
            // Live cmd: sits on this already-blank cursor row.
        } else if (!out.endsWith(QLatin1Char('\n'))) {
            out.append(QLatin1Char('\n'));
        }
    }

    doc.editStartOffset = out.size() + prompt.size();
    out.append(prompt);
    out.append(m_input);
    doc.cursorOffset = doc.editStartOffset + std::clamp(m_inputCursor, 0, static_cast<int>(m_input.size()));
    doc.text = out;
    return doc;
}

QRect TncTerminalWidget::accessibleCharRect(int offset) const
{
    const AccessibleDocument doc = accessibleDocument();
    const int clamped = std::clamp(offset, 0, static_cast<int>(doc.text.size()));
    const int firstRow = verticalScrollBar() ? verticalScrollBar()->value() : 0;
    int screenRow = 0;
    int col = 0;
    if (clamped >= doc.editStartOffset) {
        const QString prompt = (m_mode == TncTerminal::Mode::Command)
            ? QStringLiteral("cmd: ") : QString();
        const int idxWithPrompt = prompt.size() + (clamped - doc.editStartOffset);
        const CellPos cp = liveCellForIndex(idxWithPrompt);
        screenRow = cp.virtualRow - firstRow;
        col = cp.col;
    } else {
        int lineIdx = 0;
        int colIdx = 0;
        for (int i = 0; i < clamped; ++i) {
            if (doc.text.at(i) == QLatin1Char('\n')) {
                ++lineIdx;
                colIdx = 0;
            } else {
                ++colIdx;
            }
        }
        screenRow = lineIdx - firstRow;
        col = std::clamp(colIdx, 0, std::max(0, m_buffer.cols() - 1));
    }
    const QPoint topLeft = viewport()->mapToGlobal(
        QPoint(m_originX + col * m_cellW, m_originY + screenRow * m_cellH));
    return QRect(topLeft, QSize(m_cellW, m_cellH));
}

int TncTerminalWidget::accessibleOffsetAtPoint(const QPoint& globalPos) const
{
    const QPoint local = viewport()->mapFromGlobal(globalPos);
    const CellPos cp = pixelToCell(local);
    const AccessibleDocument doc = accessibleDocument();
    int curRow = 0;
    int curCol = 0;
    for (int i = 0; i < doc.text.size(); ++i) {
        if (curRow == cp.virtualRow && curCol >= cp.col) {
            return i;
        }
        if (doc.text.at(i) == QLatin1Char('\n')) {
            if (curRow == cp.virtualRow) {
                return i;
            }
            ++curRow;
            curCol = 0;
        } else {
            ++curCol;
        }
    }
    return doc.text.size();
}

void TncTerminalWidget::setAccessibleCursorPosition(int offset)
{
    const AccessibleDocument doc = accessibleDocument();
    if (offset < doc.editStartOffset) {
        return;
    }
    const int next = std::clamp(offset - doc.editStartOffset, 0, static_cast<int>(m_input.size()));
    if (next != m_inputCursor) {
        m_inputCursor = next;
        updateGhostCompletion();
        resetCursorBlink();
        viewport()->update();
        notifyAccessibleCursorMoved();
    }
}

void TncTerminalWidget::setAccessibleSelection(int startOffset, int endOffset)
{
    if (startOffset < 0 || endOffset <= startOffset) {
        clearSelection();
        viewport()->update();
        return;
    }
    const AccessibleDocument doc = accessibleDocument();
    const int len = doc.text.size();
    const int s = std::clamp(startOffset, 0, len);
    const int e = std::clamp(endOffset, s, len);
    auto offsetToCell = [&](int off) -> CellPos {
        int r = 0;
        int c = 0;
        for (int i = 0; i < off; ++i) {
            if (doc.text.at(i) == QLatin1Char('\n')) {
                ++r;
                c = 0;
            } else {
                ++c;
            }
        }
        return CellPos{std::clamp(r, 0, std::max(0, m_buffer.totalLines() - 1)),
                       std::clamp(c, 0, std::max(0, m_buffer.cols() - 1))};
    };
    m_selAnchor = offsetToCell(s);
    m_selEnd = offsetToCell(std::max(s, e - 1));
    m_hasSelection = true;
    m_selecting = false;
    viewport()->update();
}

void TncTerminalWidget::queueAccessibilityText(const QString& addedText, int insertOffset)
{
    if (addedText.isEmpty()) {
        return;
    }
    if (m_a11yPendingText.isEmpty()) {
        m_a11yInsertOffset = insertOffset;
        m_a11yFirstPending.restart();
    }
    m_a11yPendingText.append(addedText);
    if (m_a11yFirstPending.isValid() && m_a11yFirstPending.elapsed() >= kA11yMaxDelayMs) {
        flushAccessibilityAnnouncement();
    } else if (m_a11yTimer) {
        m_a11yTimer->start();
    }
}

void TncTerminalWidget::flushAccessibilityAnnouncement()
{
    if (m_a11yTimer) {
        m_a11yTimer->stop();
    }
    if (m_a11yPendingText.isEmpty()) {
        return;
    }
    const QString text = m_a11yPendingText;
    const int offset = std::max(0, m_a11yInsertOffset);
    m_a11yPendingText.clear();
    m_a11yInsertOffset = -1;
    QAccessibleTextInsertEvent ev(this, offset, text);
    QAccessible::updateAccessibility(&ev);
}

void TncTerminalWidget::notifyAccessibleCursorMoved()
{
    QAccessibleTextCursorEvent ev(this, accessibleDocument().cursorOffset);
    QAccessible::updateAccessibility(&ev);
}

QString TncTerminalWidget::selectedText() const
{
    if (!m_hasSelection) {
        return {};
    }
    return m_buffer.extractText(m_selAnchor.virtualRow, m_selAnchor.col,
                                m_selEnd.virtualRow, m_selEnd.col);
}

void TncTerminalWidget::copySelection()
{
    const QString text = selectedText();
    if (text.isEmpty()) {
        return;
    }
    if (QClipboard* cb = QApplication::clipboard()) {
        cb->setText(text);
    }
}

void TncTerminalWidget::pasteClipboard()
{
    const QClipboard* cb = QApplication::clipboard();
    if (!cb) {
        return;
    }
    QString text = cb->text();
    if (m_mode == TncTerminal::Mode::Converse) {
        // Enter terminates the final pasted line.
        if (text.endsWith(QLatin1String("\r\n"))) {
            text.chop(2);
        } else if (text.endsWith(QLatin1Char('\n')) || text.endsWith(QLatin1Char('\r'))) {
            text.chop(1);
        }
    }
    stageText(text);
}

void TncTerminalWidget::inputMethodEvent(QInputMethodEvent* event)
{
    const int size = static_cast<int>(m_input.size());
    const int start = std::clamp(m_inputCursor + event->replacementStart(), 0, size);
    const int count = std::clamp(event->replacementLength(), 0, size - start);
    if (count > 0 || !event->commitString().isEmpty()) {
        m_input.remove(start, count);
        m_inputCursor = start;
        stageText(event->commitString());
    }
    event->accept();
}

QVariant TncTerminalWidget::inputMethodQuery(Qt::InputMethodQuery query) const
{
    switch (query) {
    case Qt::ImCursorRectangle: {
        const int prompt = m_mode == TncTerminal::Mode::Command ? QStringLiteral("cmd: ").size() : 0;
        const CellPos caret = liveCellForIndex(prompt + m_inputCursor);
        const int row = caret.virtualRow - verticalScrollBar()->value();
        const QPoint pos(m_originX + caret.col * m_cellW, m_originY + row * m_cellH);
        return QRect(viewport()->mapTo(this, pos), QSize(m_cellW, m_cellH));
    }
    case Qt::ImAnchorPosition:
    case Qt::ImCursorPosition:
        return m_inputCursor;
    case Qt::ImSurroundingText:
        return m_input;
    default:
        return QAbstractScrollArea::inputMethodQuery(query);
    }
}

void TncTerminalWidget::stageText(QString text)
{
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    QString sanitized;
    sanitized.reserve(text.size());
    for (QChar ch : text) {
        if (ch == QLatin1Char('\n')) {
            if (m_mode == TncTerminal::Mode::Command) {
                sanitized.append(QLatin1Char(' '));
            } else {
                sanitized.append(ch);
            }
        } else if (ch.unicode() >= 0x20 && ch.unicode() != 0x7F) {
            sanitized.append(ch);
        }
    }

    clearSelection();
    m_input.insert(m_inputCursor, sanitized);
    m_inputCursor += sanitized.size();
    m_completionMatches.clear();
    m_completionIndex = -1;
    updateGhostCompletion();
    updateScrollBar(true);
    scrollToBottom();
    resetCursorBlink();
    viewport()->update();
    notifyAccessibleCursorMoved();
}

TncTerminal::AirtimeEstimate TncTerminalWidget::estimateConverseSend(const QString& text) const
{
    if (m_airtimeEstimator) {
        return m_airtimeEstimator(text);
    }
    TncTerminal::AirtimeEstimate est;
    const QStringList lines = text.split(QLatin1Char('\n'));
    est.lines = lines.size();
    constexpr int kFallbackPaclen = 128;
    constexpr int kFallbackRttMs = 2000;
    for (const QString& line : lines) {
        const int lineBytes = line.toUtf8().size() + 1;
        est.bytes += lineBytes;
        est.frames += (lineBytes + kFallbackPaclen - 1) / kFallbackPaclen;
    }
    est.estimatedMs = est.frames * kFallbackRttMs;
    return est;
}

bool TncTerminalWidget::confirmLargeConverseSend(const TncTerminal::AirtimeEstimate& est)
{
    if (m_largeSendConfirmer) {
        return m_largeSendConfirmer(est);
    }
    const QString detail = QStringLiteral(
        "Transmit %1 line(s) (%2 bytes, ~%3 AX.25 frame(s))?\n\n"
        "Estimated on-air time: %4")
        .arg(est.lines)
        .arg(est.bytes)
        .arg(est.frames)
        .arg(formatAirtimeDuration(est.estimatedMs));
    return QMessageBox::question(
               this,
               QStringLiteral("Confirm Packet Transmission"),
               detail,
               QMessageBox::Yes | QMessageBox::Cancel,
               QMessageBox::Cancel)
        == QMessageBox::Yes;
}

void TncTerminalWidget::updateFontAndMetrics()
{
    const int availW = std::max(320, viewport()->width() - 2 * kMinMarginX);
    double pt = 13.0;
    QFont candidate = chooseTerminalFont(this, pt);
    QFontMetrics fm(candidate);
    int cw = std::max(6, fm.horizontalAdvance(QLatin1Char('M')));

    while (cw * AnsiTerminalBuffer::kDefaultCols > availW && pt > 8.5) {
        pt -= 0.5;
        candidate = chooseTerminalFont(this, pt);
        fm = QFontMetrics(candidate);
        cw = std::max(5, fm.horizontalAdvance(QLatin1Char('M')));
    }

    m_font = candidate;
    m_boldFont = candidate;
    m_boldFont.setBold(true);

    m_cellW = cw;
    m_cellH = std::max(12, fm.height());
    m_ascent = fm.ascent();

    m_originX = kMinMarginX;
    m_originY = kMarginY;

    const int availH = std::max(m_cellH * 6, viewport()->height() - 2 * kMarginY);
    const int targetRows = std::max(6, availH / m_cellH);
    m_buffer.setSize(AnsiTerminalBuffer::kDefaultCols, targetRows);
}

void TncTerminalWidget::syncEvictions(bool pinned)
{
    const int evicted = m_buffer.takeEvictedCount();
    if (evicted <= 0) {
        return;
    }
    if (m_hasSelection) {
        m_selAnchor.virtualRow -= evicted;
        m_selEnd.virtualRow -= evicted;
        if (m_selAnchor.virtualRow < 0 && m_selEnd.virtualRow < 0) {
            clearSelection();
        } else {
            m_selAnchor.virtualRow = std::max(0, m_selAnchor.virtualRow);
            m_selEnd.virtualRow = std::max(0, m_selEnd.virtualRow);
        }
    }
    if (!pinned) {
        if (QScrollBar* sb = verticalScrollBar()) {
            sb->setValue(std::max(0, sb->value() - evicted));
        }
    }
}

int TncTerminalWidget::liveBaseVirtualRow() const
{
    if (m_mode == TncTerminal::Mode::Command && m_buffer.cursorCol() > 0) {
        return m_buffer.cursorVirtualRow() + 1;
    }
    return m_buffer.cursorVirtualRow();
}

int TncTerminalWidget::liveBaseCol() const
{
    return (m_mode == TncTerminal::Mode::Command) ? 0 : m_buffer.cursorCol();
}

TncTerminalWidget::CellPos TncTerminalWidget::liveCellForIndex(int indexWithPrompt) const
{
    const int cols = std::max(1, m_buffer.cols());
    const QString prompt = (m_mode == TncTerminal::Mode::Command)
        ? QStringLiteral("cmd: ") : QString();
    int vRow = liveBaseVirtualRow();
    int col = liveBaseCol();
    const int promptLen = prompt.size();
    const int totalLen = promptLen + m_input.size() + m_ghostSuffix.size();
    const int target = std::clamp(indexWithPrompt, 0, totalLen);

    for (int i = 0; i < target; ++i) {
        QChar ch;
        if (i < promptLen) {
            ch = prompt.at(i);
        } else if (i < promptLen + m_input.size()) {
            ch = m_input.at(i - promptLen);
        } else {
            ch = m_ghostSuffix.at(i - promptLen - m_input.size());
        }
        if (ch == QLatin1Char('\n')) {
            ++vRow;
            col = 0;
        } else {
            ++col;
            if (col >= cols) {
                ++vRow;
                col = 0;
            }
        }
    }
    return CellPos{vRow, col};
}

int TncTerminalWidget::liveInputExtraRows() const
{
    const QString prompt = (m_mode == TncTerminal::Mode::Command)
        ? QStringLiteral("cmd: ") : QString();
    const CellPos endPos = liveCellForIndex(prompt.size() + m_input.size() + m_ghostSuffix.size());
    const int bottomScreenRow = m_buffer.scrollbackSize() + m_buffer.rows() - 1;
    return std::max(0, endPos.virtualRow - bottomScreenRow);
}

void TncTerminalWidget::updateScrollBar(bool followBottom)
{
    QScrollBar* sb = verticalScrollBar();
    if (!sb) {
        return;
    }
    const int maxVal = m_buffer.scrollbackSize() + liveInputExtraRows();
    sb->setPageStep(m_buffer.rows());
    sb->setSingleStep(1);
    sb->setRange(0, maxVal);
    if (followBottom) {
        sb->setValue(maxVal);
    }
}

void TncTerminalWidget::scrollToBottom()
{
    if (QScrollBar* sb = verticalScrollBar()) {
        sb->setValue(sb->maximum());
    }
}

bool TncTerminalWidget::isPinnedToBottom() const
{
    const QScrollBar* sb = verticalScrollBar();
    return !sb || sb->value() >= sb->maximum();
}

void TncTerminalWidget::resetCursorBlink()
{
    m_cursorVisible = true;
    if (hasFocus() && !prefersReducedMotion()) {
        m_blinkTimer->start();
    } else {
        m_blinkTimer->stop();
    }
}

void TncTerminalWidget::updateGhostCompletion()
{
    m_ghostSuffix.clear();
    if (m_mode != TncTerminal::Mode::Command || !m_completionProvider
        || m_input.isEmpty() || m_inputCursor != m_input.size()) {
        return;
    }
    const QStringList matches = m_completionProvider(m_input);
    if (matches.isEmpty()) {
        return;
    }
    const QString& first = matches.first();
    if (first.size() > m_input.size() && first.startsWith(m_input, Qt::CaseInsensitive)) {
        m_ghostSuffix = first.mid(m_input.size());
    }
}

void TncTerminalWidget::clearSelection()
{
    m_selecting = false;
    m_hasSelection = false;
}

TncTerminalWidget::CellPos TncTerminalWidget::pixelToCell(const QPoint& pos) const
{
    const int firstRow = verticalScrollBar() ? verticalScrollBar()->value() : 0;
    const int relRow = std::clamp((pos.y() - m_originY) / std::max(1, m_cellH),
                                  0, std::max(0, m_buffer.rows() - 1));
    const int col = std::clamp((pos.x() - m_originX) / std::max(1, m_cellW),
                               0, m_buffer.cols() - 1);
    return CellPos{std::clamp(firstRow + relRow, 0, std::max(0, m_buffer.totalLines() - 1)), col};
}

bool TncTerminalWidget::isCellSelected(int virtualRow, int col) const
{
    if (!m_hasSelection) {
        return false;
    }
    CellPos a = m_selAnchor;
    CellPos b = m_selEnd;
    if (a.virtualRow > b.virtualRow || (a.virtualRow == b.virtualRow && a.col > b.col)) {
        std::swap(a, b);
    }
    if (virtualRow < a.virtualRow || virtualRow > b.virtualRow) {
        return false;
    }
    if (virtualRow == a.virtualRow && col < a.col) {
        return false;
    }
    if (virtualRow == b.virtualRow && col > b.col) {
        return false;
    }
    return true;
}

QColor TncTerminalWidget::resolveColor(uint8_t colorIdx, bool isForeground, uint8_t flags) const
{
    const auto& tm = ThemeManager::instance();
    if (colorIdx == AnsiTerminalBuffer::kDefaultColor) {
        if (isForeground) {
            return (flags & AnsiTerminalBuffer::kFlagBold)
                ? tm.color(this, QStringLiteral("color.canon.ink"))
                : tm.color(this, QStringLiteral("color.canon.inkSoft"));
        }
        return tm.color(this, QStringLiteral("color.terminal.background"));
    }
    if (colorIdx == kSemanticPrompt) {
        return tm.color(this, QStringLiteral("color.terminal.prompt"));
    }
    if (colorIdx == kSemanticSystem) {
        return tm.color(this, QStringLiteral("color.terminal.system"));
    }
    if (colorIdx == kSemanticMonitor) {
        return tm.color(this, QStringLiteral("color.terminal.monitor"));
    }
    if (colorIdx == kSemanticEcho) {
        return tm.color(this, QStringLiteral("color.canon.ink"));
    }

    uint8_t idx = colorIdx & 0x0Fu;
    // Classic VGA/DOS ANSI.SYS behavior: SGR bold (1) promotes standard fg
    // colors 0-7 to bright colors 8-15.
    if (isForeground && (flags & AnsiTerminalBuffer::kFlagBold) && idx < 8) {
        idx = static_cast<uint8_t>(idx + 8);
    }
    return tm.color(this, QStringLiteral("color.terminal.ansi.%1").arg(idx));
}

void TncTerminalWidget::paintEvent(QPaintEvent*)
{
    QPainter painter(viewport());
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    const QColor termBg = ThemeManager::instance().color(
        this, QStringLiteral("color.terminal.background"));
    painter.fillRect(viewport()->rect(), termBg);

    const int firstRow = verticalScrollBar() ? verticalScrollBar()->value() : 0;
    const int visibleRows = m_buffer.rows();
    const int total = m_buffer.totalLines();

    for (int r = 0; r < visibleRows; ++r) {
        const int vRow = firstRow + r;
        if (vRow >= total) {
            break;
        }
        const AnsiTerminalBuffer::Row& row = m_buffer.rowAt(vRow);
        const int y = m_originY + r * m_cellH;
        for (int c = 0; c < m_buffer.cols() && c < static_cast<int>(row.size()); ++c) {
            const int x = m_originX + c * m_cellW;
            const bool selected = isCellSelected(vRow, c);
            const AnsiTerminalBuffer::Cell& cell = row[static_cast<std::size_t>(c)];
            if (cell.ch == u' ' && cell.bg == AnsiTerminalBuffer::kDefaultColor
                && !(cell.flags & AnsiTerminalBuffer::kFlagReverse) && !selected) {
                continue;
            }
            drawCell(painter, x, y, cell, selected);
        }
    }

    drawLiveInputAndCursor(painter, firstRow, visibleRows);
}

void TncTerminalWidget::drawCell(QPainter& painter, int x, int y,
                                 const AnsiTerminalBuffer::Cell& cell, bool selected) const
{
    QColor fg = resolveColor(cell.fg, true, cell.flags);
    QColor bg = resolveColor(cell.bg, false, cell.flags);

    if (cell.flags & AnsiTerminalBuffer::kFlagReverse) {
        std::swap(fg, bg);
    }
    if (cell.flags & AnsiTerminalBuffer::kFlagDim) {
        fg.setAlphaF(fg.alphaF() * 0.65);
    }

    if (selected) {
        painter.fillRect(x, y, m_cellW, m_cellH,
                         ThemeManager::instance().color(this, QStringLiteral("color.terminal.selection")));
    } else if (cell.bg != AnsiTerminalBuffer::kDefaultColor
               || (cell.flags & AnsiTerminalBuffer::kFlagReverse)) {
        painter.fillRect(x, y, m_cellW, m_cellH, bg);
    }

    if (cell.ch != u' ' && cell.ch != u'\0') {
        if (!drawCp437Graphic(painter, x, y, cell.ch, fg)) {
            painter.setFont((cell.flags & AnsiTerminalBuffer::kFlagBold) ? m_boldFont : m_font);
            painter.setPen(fg);
            painter.drawText(x, y + m_ascent, QString(QChar(cell.ch)));
        }
    }

    if (cell.flags & AnsiTerminalBuffer::kFlagUnderline) {
        painter.fillRect(x, y + m_ascent + 1, m_cellW, 1, fg);
    }
}

bool TncTerminalWidget::drawCp437Graphic(QPainter& painter, int x, int y,
                                         char16_t ch, const QColor& fg) const
{
    // Pixel-exact rendering for IBM CP437 block, shade, and box-drawing glyphs
    // guarantees seamless ANSI-BBS art with zero font-fallback or row gaps.
    const int w = m_cellW;
    const int h = m_cellH;
    const int midX = x + w / 2;
    const int midY = y + h / 2;

    switch (ch) {
    case u'\u2588': // █ Full block
        painter.fillRect(x, y, w, h, fg);
        return true;
    case u'\u2580': // ▀ Upper half block
        painter.fillRect(x, y, w, h / 2, fg);
        return true;
    case u'\u2584': // ▄ Lower half block
        painter.fillRect(x, y + h / 2, w, h - h / 2, fg);
        return true;
    case u'\u258C': // ▌ Left half block
        painter.fillRect(x, y, w / 2, h, fg);
        return true;
    case u'\u2590': // ▐ Right half block
        painter.fillRect(x + w / 2, y, w - w / 2, h, fg);
        return true;
    case u'\u25A0': { // ■ Small centered square
        const int padX = std::max(1, w / 5);
        const int padY = std::max(2, h / 4);
        painter.fillRect(x + padX, y + padY, std::max(2, w - 2 * padX),
                         std::max(2, h - 2 * padY), fg);
        return true;
    }
    case u'\u2591': // ░ Light shade (25%)
    case u'\u2592': // ▒ Medium shade (50%)
    case u'\u2593': { // ▓ Dark shade (75%)
        const Qt::BrushStyle style = (ch == u'\u2591') ? Qt::Dense6Pattern
                                   : (ch == u'\u2592') ? Qt::Dense4Pattern
                                                       : Qt::Dense2Pattern;
        painter.fillRect(x, y, w, h, QBrush(fg, style));
        return true;
    }
    default:
        break;
    }

    // Box-drawing segments: 0 = none, 1 = single, 2 = double (up, right, down, left)
    struct BoxSpec {
        char16_t code;
        uint8_t up;
        uint8_t right;
        uint8_t down;
        uint8_t left;
    };
    static constexpr std::array<BoxSpec, 40> kBoxTable = {{
        {u'\u2500', 0, 1, 0, 1}, // ─
        {u'\u2502', 1, 0, 1, 0}, // │
        {u'\u250C', 0, 1, 1, 0}, // ┌
        {u'\u2510', 0, 0, 1, 1}, // ┐
        {u'\u2514', 1, 1, 0, 0}, // └
        {u'\u2518', 1, 0, 0, 1}, // ┘
        {u'\u251C', 1, 1, 1, 0}, // ├
        {u'\u2524', 1, 0, 1, 1}, // ┤
        {u'\u252C', 0, 1, 1, 1}, // ┬
        {u'\u2534', 1, 1, 0, 1}, // ┴
        {u'\u253C', 1, 1, 1, 1}, // ┼
        {u'\u2550', 0, 2, 0, 2}, // ═
        {u'\u2551', 2, 0, 2, 0}, // ║
        {u'\u2552', 0, 2, 1, 0}, // ╒
        {u'\u2553', 0, 1, 2, 0}, // ╓
        {u'\u2554', 0, 2, 2, 0}, // ╔
        {u'\u2555', 0, 0, 1, 2}, // ╕
        {u'\u2556', 0, 0, 2, 1}, // ╖
        {u'\u2557', 0, 0, 2, 2}, // ╗
        {u'\u2558', 1, 2, 0, 0}, // ╘
        {u'\u2559', 2, 1, 0, 0}, // ╙
        {u'\u255A', 2, 2, 0, 0}, // ╚
        {u'\u255B', 1, 0, 0, 2}, // ╛
        {u'\u255C', 2, 0, 0, 1}, // ╜
        {u'\u255D', 2, 0, 0, 2}, // ╝
        {u'\u255E', 1, 2, 1, 0}, // ╞
        {u'\u255F', 2, 1, 2, 0}, // ╟
        {u'\u2560', 2, 2, 2, 0}, // ╠
        {u'\u2561', 1, 0, 1, 2}, // ╡
        {u'\u2562', 2, 0, 2, 1}, // ╢
        {u'\u2563', 2, 0, 2, 2}, // ╣
        {u'\u2564', 0, 2, 1, 2}, // ╤
        {u'\u2565', 0, 1, 2, 1}, // ╥
        {u'\u2566', 0, 2, 2, 2}, // ╦
        {u'\u2567', 1, 2, 0, 2}, // ╧
        {u'\u2568', 2, 1, 0, 1}, // ╨
        {u'\u2569', 2, 2, 0, 2}, // ╩
        {u'\u256A', 1, 2, 1, 2}, // ╪
        {u'\u256B', 2, 1, 2, 1}, // ╫
        {u'\u256C', 2, 2, 2, 2}, // ╬
    }};

    const BoxSpec* spec = nullptr;
    for (const BoxSpec& b : kBoxTable) {
        if (b.code == ch) {
            spec = &b;
            break;
        }
    }
    if (!spec) {
        return false;
    }

    const int gap = std::max(1, std::min(w, h) / 6);
    const int leftX = midX - gap;
    const int rightX = midX + gap;
    const int topY = midY - gap;
    const int botY = midY + gap;

    auto hLine = [&](int x0, int x1, int yy) {
        if (x1 >= x0) {
            painter.fillRect(x0, yy, x1 - x0 + 1, 1, fg);
        }
    };
    auto vLine = [&](int xx, int y0, int y1) {
        if (y1 >= y0) {
            painter.fillRect(xx, y0, 1, y1 - y0 + 1, fg);
        }
    };

    const bool anyDoubleH = (spec->left == 2 || spec->right == 2);
    const bool anyDoubleV = (spec->up == 2 || spec->down == 2);

    // Horizontal arms
    if (spec->left == 1) {
        hLine(x, (spec->up == 2 || spec->down == 2) ? leftX : midX, midY);
    } else if (spec->left == 2) {
        const int stopTop = (spec->up == 2) ? leftX : (spec->down == 2 ? rightX : midX);
        const int stopBot = (spec->down == 2) ? leftX : (spec->up == 2 ? rightX : midX);
        hLine(x, stopTop, topY);
        hLine(x, stopBot, botY);
    }
    if (spec->right == 1) {
        hLine((spec->up == 2 || spec->down == 2) ? rightX : midX, x + w - 1, midY);
    } else if (spec->right == 2) {
        const int startTop = (spec->up == 2) ? rightX : (spec->down == 2 ? leftX : midX);
        const int startBot = (spec->down == 2) ? rightX : (spec->up == 2 ? leftX : midX);
        hLine(startTop, x + w - 1, topY);
        hLine(startBot, x + w - 1, botY);
    }

    // Vertical arms
    if (spec->up == 1) {
        vLine(midX, y, anyDoubleH ? topY : midY);
    } else if (spec->up == 2) {
        const int stopL = (spec->left == 2) ? topY : (spec->right == 2 ? botY : midY);
        const int stopR = (spec->right == 2) ? topY : (spec->left == 2 ? botY : midY);
        vLine(leftX, y, stopL);
        vLine(rightX, y, stopR);
    }
    if (spec->down == 1) {
        vLine(midX, anyDoubleH ? botY : midY, y + h - 1);
    } else if (spec->down == 2) {
        const int startL = (spec->left == 2) ? botY : (spec->right == 2 ? topY : midY);
        const int startR = (spec->right == 2) ? botY : (spec->left == 2 ? topY : midY);
        vLine(leftX, startL, y + h - 1);
        vLine(rightX, startR, y + h - 1);
    }

    if (!anyDoubleH && !anyDoubleV) {
        painter.fillRect(midX, midY, 1, 1, fg);
    }
    return true;
}

void TncTerminalWidget::drawLiveInputAndCursor(QPainter& painter,
                                               int firstVirtualRow, int visibleRows) const
{
    const auto& tm = ThemeManager::instance();
    const QString prompt = (m_mode == TncTerminal::Mode::Command)
        ? QStringLiteral("cmd: ") : QString();
    const int cols = std::max(1, m_buffer.cols());

    const QColor promptColor = tm.color(this, QStringLiteral("color.terminal.prompt"));
    const QColor inkColor = tm.color(this, QStringLiteral("color.canon.ink"));
    const QColor ghostColor = tm.color(this, QStringLiteral("color.terminal.ghost"));
    const QColor cursorBg = tm.color(this, QStringLiteral("color.terminal.cursor"));
    const QColor cursorFg = tm.color(this, QStringLiteral("color.terminal.cursorText"));
    const QColor bg = tm.color(this, QStringLiteral("color.terminal.background"));

    int curVRow = liveBaseVirtualRow();
    int curCol = liveBaseCol();
    auto drawNext = [&](QChar ch, const QColor& color) {
        if (ch == QLatin1Char('\n')) {
            ++curVRow;
            curCol = 0;
            return;
        }
        const int screenRow = curVRow - firstVirtualRow;
        if (screenRow >= 0 && screenRow < visibleRows) {
            const int x = m_originX + curCol * m_cellW;
            const int y = m_originY + screenRow * m_cellH;
            painter.fillRect(x, y, m_cellW, m_cellH, bg);
            painter.setFont(m_font);
            painter.setPen(color);
            painter.drawText(x, y + m_ascent, QString(ch));
        }
        ++curCol;
        if (curCol >= cols) {
            ++curVRow;
            curCol = 0;
        }
    };

    for (QChar ch : prompt) {
        drawNext(ch, promptColor);
    }
    const int inputStartOffset = prompt.size();
    for (QChar ch : m_input) {
        drawNext(ch, inkColor);
    }
    for (QChar ch : m_ghostSuffix) {
        drawNext(ch, ghostColor);
    }

    const CellPos caret = liveCellForIndex(inputStartOffset + m_inputCursor);
    const int caretRow = caret.virtualRow - firstVirtualRow;
    if (caretRow >= 0 && caretRow < visibleRows) {
        const int x = m_originX + caret.col * m_cellW;
        const int y = m_originY + caretRow * m_cellH;
        const QChar under = (m_inputCursor < m_input.size() && m_input.at(m_inputCursor) != QLatin1Char('\n'))
            ? m_input.at(m_inputCursor)
            : (!m_ghostSuffix.isEmpty() ? m_ghostSuffix.at(0) : QLatin1Char(' '));

        if (hasFocus()) {
            if (m_cursorVisible) {
                QColor halo = cursorBg;
                halo.setAlphaF(0.22);
                painter.fillRect(x - 1, y - 1, m_cellW + 2, m_cellH + 2, halo);
                painter.fillRect(x, y, m_cellW, m_cellH, cursorBg);
                if (under != QLatin1Char(' ')) {
                    painter.setFont(m_font);
                    painter.setPen(cursorFg);
                    painter.drawText(x, y + m_ascent, QString(under));
                }
            }
        } else {
            QColor outline = cursorBg;
            outline.setAlphaF(0.65);
            painter.setPen(QPen(outline, 1));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(x, y, m_cellW - 1, m_cellH - 1);
        }
    }

    if (!m_ghostSuffix.isEmpty() && caretRow >= 0 && caretRow < visibleRows) {
        const QString hint = QStringLiteral("Tab \u21E5");
        QFont hintFont = m_font;
        hintFont.setPointSizeF(std::max(9.0, m_font.pointSizeF() - 2.0));
        QFontMetrics hfm(hintFont);
        const int pillW = hfm.horizontalAdvance(hint) + 14;
        const int pillH = std::min(m_cellH + 2, hfm.height() + 4);
        const int pillX = m_originX + cols * m_cellW - pillW;
        const int pillY = m_originY + caretRow * m_cellH + (m_cellH - pillH) / 2;
        const CellPos endPos{curVRow, curCol};
        const int endX = m_originX + (endPos.col + 2) * m_cellW;
        if (endPos.virtualRow != caret.virtualRow || endX < pillX) {
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing, true);
            painter.setPen(QPen(tm.color(this, QStringLiteral("color.canon.lineHi")), 1));
            painter.setBrush(tm.color(this, QStringLiteral("color.canon.nested")));
            painter.drawRoundedRect(QRectF(pillX, pillY, pillW, pillH), 4.0, 4.0);
            painter.setFont(hintFont);
            painter.setPen(tm.color(this, QStringLiteral("color.canon.muted")));
            painter.drawText(QRect(pillX, pillY, pillW, pillH), Qt::AlignCenter, hint);
            painter.restore();
        }
    }
}

bool TncTerminalWidget::event(QEvent* ev)
{
    if (ev && ev->type() == QEvent::ShortcutOverride) {
        const auto* keyEv = static_cast<QKeyEvent*>(ev);
        const int key = keyEv->key();
        const Qt::KeyboardModifiers mods = keyEv->modifiers();
#ifdef Q_OS_MACOS
        const bool ctrlKey = (mods & Qt::MetaModifier) != 0;
#else
        const bool ctrlKey = (mods & Qt::ControlModifier) != 0;
#endif
        // Claim Ctrl+W for delete-word on all platforms while keeping Escape
        // and macOS Cmd+W closing the window.
        const bool isCtrlWDeleteWord = ctrlKey && key == Qt::Key_W;
        const bool isWindowClose = (key == Qt::Key_Escape)
            || (!isCtrlWDeleteWord && keyEv->matches(QKeySequence::Close));
        if (!isWindowClose) {
            ev->accept();
            return true;
        }
    }
    return QAbstractScrollArea::event(ev);
}

void TncTerminalWidget::resizeEvent(QResizeEvent* event)
{
    QAbstractScrollArea::resizeEvent(event);
    const bool pinned = isPinnedToBottom();
    updateFontAndMetrics();
    updateScrollBar(pinned);
    viewport()->update();
}

void TncTerminalWidget::keyPressEvent(QKeyEvent* event)
{
    const Qt::KeyboardModifiers mods = event->modifiers();
    const int key = event->key();

    // A layout can put text on the same physical keys as terminal
    // shortcuts. In particular AltGr+C and AltGr+L must not cancel or clear.
    const QString text = event->text();
#ifdef Q_OS_MACOS
    const bool layoutKey = (mods & Qt::AltModifier)
        && !(mods & (Qt::ControlModifier | Qt::MetaModifier));
#else
    constexpr auto altGr = Qt::ControlModifier | Qt::AltModifier;
    const bool layoutKey = !(mods & Qt::MetaModifier)
        && ((mods & altGr) == altGr || (mods & Qt::GroupSwitchModifier));
#endif
    if (layoutKey && !text.isEmpty() && std::ranges::all_of(text, [](QChar ch) {
            return ch.isPrint();
        })) {
        stageText(text);
        return;
    }

    // Standard Copy / Paste shortcuts.
    if (event->matches(QKeySequence::Copy)) {
        if (m_hasSelection) {
            copySelection();
            return;
        }
#ifndef Q_OS_MACOS
        // On Linux/Windows Ctrl+C doubles as terminal escape/cancel when no
        // text is selected.
        if (m_mode == TncTerminal::Mode::Converse) {
            m_input.clear();
            m_inputCursor = 0;
            emit escapeRequested();
        } else if (!m_input.isEmpty()) {
            m_buffer.ensureLineStart();
            m_buffer.writeLocalText(QStringLiteral("cmd: "), kSemanticPrompt);
            m_buffer.writeLocalText(m_input + QStringLiteral("^C\n"), kSemanticMonitor);
            m_input.clear();
            m_inputCursor = 0;
            updateGhostCompletion();
            syncEvictions(true);
            updateScrollBar(true);
        }
        resetCursorBlink();
        viewport()->update();
        return;
#endif
    }
    if (event->matches(QKeySequence::Paste)
        || ((mods & (Qt::ControlModifier | Qt::ShiftModifier)) == (Qt::ControlModifier | Qt::ShiftModifier)
            && key == Qt::Key_V)) {
        pasteClipboard();
        return;
    }
    if ((mods & (Qt::ControlModifier | Qt::ShiftModifier)) == (Qt::ControlModifier | Qt::ShiftModifier)
        && key == Qt::Key_C) {
        copySelection();
        return;
    }

    // Physical Ctrl key: on macOS Qt maps physical Control to Qt::MetaModifier
    // and Command to Qt::ControlModifier.
#ifdef Q_OS_MACOS
    const bool ctrlKey = (mods & Qt::MetaModifier) != 0;
#else
    const bool ctrlKey = (mods & Qt::ControlModifier) != 0;
#endif

    if (ctrlKey && key == Qt::Key_C) {
        if (m_mode == TncTerminal::Mode::Converse) {
            m_input.clear();
            m_inputCursor = 0;
            emit escapeRequested();
        } else {
            m_buffer.ensureLineStart();
            m_buffer.writeLocalText(QStringLiteral("cmd: "), kSemanticPrompt);
            m_buffer.writeLocalText(m_input + QStringLiteral("^C\n"), kSemanticMonitor);
            m_input.clear();
            m_inputCursor = 0;
            updateGhostCompletion();
            syncEvictions(true);
            updateScrollBar(true);
        }
        resetCursorBlink();
        viewport()->update();
        return;
    }

    if ((ctrlKey || (mods & Qt::ControlModifier)) && key == Qt::Key_L) {
        clearTerminal();
        emit clearRequested();
        resetCursorBlink();
        return;
    }

    if (ctrlKey && key == Qt::Key_A) {
        m_inputCursor = 0;
        updateGhostCompletion();
        resetCursorBlink();
        viewport()->update();
        return;
    }
    if (ctrlKey && key == Qt::Key_E) {
        m_inputCursor = m_input.size();
        updateGhostCompletion();
        resetCursorBlink();
        viewport()->update();
        return;
    }
    if (ctrlKey && key == Qt::Key_U) {
        m_input.remove(0, m_inputCursor);
        m_inputCursor = 0;
        m_completionMatches.clear();
        m_completionIndex = -1;
        updateGhostCompletion();
        resetCursorBlink();
        viewport()->update();
        return;
    }
    if (ctrlKey && key == Qt::Key_K) {
        m_input.truncate(m_inputCursor);
        m_completionMatches.clear();
        m_completionIndex = -1;
        updateGhostCompletion();
        resetCursorBlink();
        viewport()->update();
        return;
    }
    if (ctrlKey && key == Qt::Key_W) {
        int pos = m_inputCursor;
        while (pos > 0 && m_input.at(pos - 1).isSpace()) {
            --pos;
        }
        while (pos > 0 && !m_input.at(pos - 1).isSpace()) {
            --pos;
        }
        m_input.remove(pos, m_inputCursor - pos);
        m_inputCursor = pos;
        m_completionMatches.clear();
        m_completionIndex = -1;
        updateGhostCompletion();
        resetCursorBlink();
        viewport()->update();
        return;
    }

    // Page scrollback with PageUp / PageDown (or Shift+PageUp/Down).
    if (key == Qt::Key_PageUp || key == Qt::Key_PageDown) {
        if (QScrollBar* sb = verticalScrollBar()) {
            const int delta = std::max(1, m_buffer.rows() - 2);
            sb->setValue(sb->value() + (key == Qt::Key_PageUp ? -delta : delta));
        }
        return;
    }

    // Tab completion (Command mode).
    if (key == Qt::Key_Tab) {
        if (m_mode == TncTerminal::Mode::Command && m_completionProvider) {
            if (m_completionMatches.isEmpty() || m_input != m_completionMatches.value(m_completionIndex)) {
                m_completionSeed = m_input;
                m_completionMatches = m_completionProvider(m_completionSeed);
                m_completionIndex = 0;
            } else {
                m_completionIndex = (m_completionIndex + 1) % m_completionMatches.size();
            }
            if (!m_completionMatches.isEmpty()) {
                m_input = m_completionMatches.at(m_completionIndex);
                m_inputCursor = m_input.size();
                updateGhostCompletion();
                scrollToBottom();
                resetCursorBlink();
                viewport()->update();
            }
        }
        return;
    }

    // Command history (Up / Down).
    if (key == Qt::Key_Up) {
        if (!m_history.isEmpty() && m_historyIndex > 0) {
            if (m_historyIndex == m_history.size()) {
                m_historyDraft = m_input;
            }
            --m_historyIndex;
            m_input = m_history.at(m_historyIndex);
            m_inputCursor = m_input.size();
            m_completionMatches.clear();
            m_completionIndex = -1;
            updateGhostCompletion();
            scrollToBottom();
            resetCursorBlink();
            viewport()->update();
        }
        return;
    }
    if (key == Qt::Key_Down) {
        if (m_historyIndex < m_history.size()) {
            ++m_historyIndex;
            m_input = (m_historyIndex < m_history.size())
                ? m_history.at(m_historyIndex)
                : m_historyDraft;
            m_inputCursor = m_input.size();
            m_completionMatches.clear();
            m_completionIndex = -1;
            updateGhostCompletion();
            scrollToBottom();
            resetCursorBlink();
            viewport()->update();
        }
        return;
    }

    // Line cursor navigation.
    if (key == Qt::Key_Left) {
        if (m_inputCursor > 0) {
            --m_inputCursor;
            updateGhostCompletion();
            resetCursorBlink();
            viewport()->update();
        }
        return;
    }
    if (key == Qt::Key_Right) {
        if (m_inputCursor < m_input.size()) {
            ++m_inputCursor;
            updateGhostCompletion();
        } else if (!m_ghostSuffix.isEmpty()) {
            // Right-arrow at end of line accepts the ghost suggestion (like fish/zsh).
            m_input += m_ghostSuffix;
            m_inputCursor = m_input.size();
            m_completionMatches.clear();
            m_completionIndex = -1;
            updateGhostCompletion();
        }
        resetCursorBlink();
        viewport()->update();
        return;
    }
    if (key == Qt::Key_Home) {
        m_inputCursor = 0;
        updateGhostCompletion();
        resetCursorBlink();
        viewport()->update();
        return;
    }
    if (key == Qt::Key_End) {
        m_inputCursor = m_input.size();
        updateGhostCompletion();
        resetCursorBlink();
        viewport()->update();
        return;
    }

    if (key == Qt::Key_Backspace) {
        if (m_inputCursor > 0) {
            m_input.remove(m_inputCursor - 1, 1);
            --m_inputCursor;
            m_completionMatches.clear();
            m_completionIndex = -1;
            updateGhostCompletion();
            scrollToBottom();
            resetCursorBlink();
            viewport()->update();
        }
        return;
    }
    if (key == Qt::Key_Delete) {
        if (m_inputCursor < m_input.size()) {
            m_input.remove(m_inputCursor, 1);
            m_completionMatches.clear();
            m_completionIndex = -1;
            updateGhostCompletion();
            scrollToBottom();
            resetCursorBlink();
            viewport()->update();
        }
        return;
    }

    if (key == Qt::Key_Return || key == Qt::Key_Enter) {
        clearSelection();
        if (m_mode == TncTerminal::Mode::Converse) {
            const TncTerminal::AirtimeEstimate est = estimateConverseSend(m_input);
            if (est.lines >= kConverseConfirmLines || est.bytes > kConverseConfirmBytes) {
                if (!confirmLargeConverseSend(est)) {
                    resetCursorBlink();
                    viewport()->update();
                    return;
                }
            }
            const QString staged = m_input;
            m_input.clear();
            m_inputCursor = 0;
            m_ghostSuffix.clear();
            m_completionMatches.clear();
            m_completionIndex = -1;
            const QStringList lines = staged.split(QLatin1Char('\n'));
            for (const QString& line : lines) {
                if (m_mode != TncTerminal::Mode::Converse) {
                    break;
                }
                emit lineSubmitted(line);
            }
            updateScrollBar(true);
            scrollToBottom();
            resetCursorBlink();
            viewport()->update();
            notifyAccessibleCursorMoved();
            return;
        }

        const QString line = m_input;
        m_input.clear();
        m_inputCursor = 0;
        m_ghostSuffix.clear();
        m_completionMatches.clear();
        m_completionIndex = -1;

        if (!line.trimmed().isEmpty()
            && (m_history.isEmpty() || m_history.last() != line)) {
            m_history.append(line);
            if (m_history.size() > kMaxHistoryEntries) {
                m_history.removeFirst();
            }
        }
        m_historyIndex = m_history.size();
        m_historyDraft.clear();

        m_buffer.ensureLineStart();
        m_buffer.writeLocalText(QStringLiteral("cmd: "), kSemanticPrompt);
        m_buffer.writeLocalText(line + QLatin1Char('\n'), kSemanticEcho);
        syncEvictions(true);
        updateScrollBar(true);

        emit lineSubmitted(line);
        scrollToBottom();
        resetCursorBlink();
        viewport()->update();
        notifyAccessibleCursorMoved();
        return;
    }

    // Printable character entry.
    if (!text.isEmpty() && !ctrlKey && !(mods & Qt::ControlModifier) && !(mods & Qt::AltModifier)) {
        QString printable;
        for (QChar ch : text) {
            if (ch.unicode() >= 0x20 && ch.unicode() != 0x7F) {
                printable.append(ch);
            }
        }
        if (!printable.isEmpty()) {
            stageText(printable);
            return;
        }
    }

    QAbstractScrollArea::keyPressEvent(event);
}

void TncTerminalWidget::mousePressEvent(QMouseEvent* event)
{
    setFocus(Qt::MouseFocusReason);
    if (event->button() == Qt::LeftButton) {
        m_selecting = true;
        m_hasSelection = false;
        m_selAnchor = pixelToCell(event->pos());
        m_selEnd = m_selAnchor;
        viewport()->update();
        return;
    }
    QAbstractScrollArea::mousePressEvent(event);
}

void TncTerminalWidget::mouseMoveEvent(QMouseEvent* event)
{
    if (m_selecting) {
        const CellPos cur = pixelToCell(event->pos());
        if (cur.virtualRow != m_selAnchor.virtualRow || cur.col != m_selAnchor.col) {
            m_hasSelection = true;
        }
        m_selEnd = cur;
        viewport()->update();
        return;
    }
    QAbstractScrollArea::mouseMoveEvent(event);
}

void TncTerminalWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && m_selecting) {
        m_selecting = false;
        viewport()->update();
        return;
    }
    QAbstractScrollArea::mouseReleaseEvent(event);
}

void TncTerminalWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        const CellPos pos = pixelToCell(event->pos());
        const AnsiTerminalBuffer::Row& row = m_buffer.rowAt(pos.virtualRow);
        if (pos.col < static_cast<int>(row.size())) {
            auto isWordChar = [](char16_t ch) {
                return QChar(ch).isLetterOrNumber() || ch == u'-' || ch == u'_' || ch == u'.';
            };
            int c0 = pos.col;
            int c1 = pos.col;
            while (c0 > 0 && isWordChar(row[static_cast<std::size_t>(c0 - 1)].ch)) {
                --c0;
            }
            while (c1 + 1 < static_cast<int>(row.size())
                   && isWordChar(row[static_cast<std::size_t>(c1 + 1)].ch)) {
                ++c1;
            }
            m_selAnchor = CellPos{pos.virtualRow, c0};
            m_selEnd = CellPos{pos.virtualRow, c1};
            m_hasSelection = true;
            m_selecting = false;
            viewport()->update();
            return;
        }
    }
    QAbstractScrollArea::mouseDoubleClickEvent(event);
}

void TncTerminalWidget::contextMenuEvent(QContextMenuEvent* event)
{
    QMenu menu(this);
    QAction* copyAct = menu.addAction(QStringLiteral("Copy"));
    copyAct->setEnabled(m_hasSelection);
    connect(copyAct, &QAction::triggered, this, &TncTerminalWidget::copySelection);

    QAction* pasteAct = menu.addAction(QStringLiteral("Paste"));
    pasteAct->setProperty("aetherTxKeying", true);
    const QClipboard* cb = QApplication::clipboard();
    pasteAct->setEnabled(cb && !cb->text().isEmpty());
    connect(pasteAct, &QAction::triggered, this, &TncTerminalWidget::pasteClipboard);

    menu.addSeparator();
    QAction* clearAct = menu.addAction(QStringLiteral("Clear"));
    connect(clearAct, &QAction::triggered, this, [this] {
        clearTerminal();
        emit clearRequested();
    });

    QAction* cmdAct = menu.addAction(QStringLiteral("Command Mode (Ctrl+C)"));
    cmdAct->setEnabled(m_mode == TncTerminal::Mode::Converse);
    connect(cmdAct, &QAction::triggered, this, &TncTerminalWidget::escapeRequested);

    menu.exec(event->globalPos());
}

void TncTerminalWidget::focusInEvent(QFocusEvent* event)
{
    QAbstractScrollArea::focusInEvent(event);
    resetCursorBlink();
    emit focusStateChanged(true);
    viewport()->update();
}

void TncTerminalWidget::focusOutEvent(QFocusEvent* event)
{
    QAbstractScrollArea::focusOutEvent(event);
    m_blinkTimer->stop();
    m_cursorVisible = true;
    emit focusStateChanged(false);
    viewport()->update();
}

bool TncTerminalWidget::focusNextPrevChild(bool)
{
    // Keep Tab inside the terminal for TNC verb and heard-station completion.
    return false;
}

} // namespace AetherSDR
