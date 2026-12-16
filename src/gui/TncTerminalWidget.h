#pragma once

#include "core/tnc/AnsiTerminalBuffer.h"
#include "core/tnc/TncTerminal.h"

#include <QAbstractScrollArea>
#include <QByteArray>
#include <QElapsedTimer>
#include <QFont>
#include <QString>
#include <QStringList>

#include <functional>

class QContextMenuEvent;
class QFocusEvent;
class QKeyEvent;
class QMouseEvent;
class QPaintEvent;
class QResizeEvent;
class QTimer;

namespace AetherSDR {

// Direct-typing, fixed 80-column ANSI-BBS + IBM CP437 terminal widget.
class TncTerminalWidget : public QAbstractScrollArea {
    Q_OBJECT
    Q_PROPERTY(QString plainText READ plainText)

public:
    using CompletionProvider = std::function<QStringList(const QString&)>;
    using AirtimeEstimator = std::function<TncTerminal::AirtimeEstimate(const QString&)>;
    using LargeSendConfirmer = std::function<bool(const TncTerminal::AirtimeEstimate&)>;

    static constexpr int kConverseConfirmLines = 4;
    static constexpr int kConverseConfirmBytes = 256;

    explicit TncTerminalWidget(QWidget* parent = nullptr);

    void setMode(TncTerminal::Mode mode);
    TncTerminal::Mode mode() const { return m_mode; }

    void setAnsiEnabled(bool enabled);
    void setCharset(AnsiTerminalBuffer::Charset charset);

    void setCompletionProvider(CompletionProvider provider) { m_completionProvider = std::move(provider); }
    void setAirtimeEstimator(AirtimeEstimator estimator) { m_airtimeEstimator = std::move(estimator); }
    void setLargeSendConfirmer(LargeSendConfirmer confirmer) { m_largeSendConfirmer = std::move(confirmer); }

    void appendPeerBytes(const QByteArray& rawBytes);
    void appendLocalText(const QString& text, TncTerminal::OutputKind kind);
    void clearTerminal();

    QString plainText() const;
    QString inputText() const { return m_input; }
    int inputCursor() const { return m_inputCursor; }

    bool hasSelection() const { return m_hasSelection; }
    QString selectedText() const;
    void copySelection();
    void pasteClipboard();

    // Accessible document snapshot for QAccessibleTextInterface and tests.
    struct AccessibleDocument {
        QString text;
        int editStartOffset{0};
        int cursorOffset{0};
        int selStart{-1};
        int selEnd{-1};
    };
    AccessibleDocument accessibleDocument() const;
    QRect accessibleCharRect(int offset) const;
    int accessibleOffsetAtPoint(const QPoint& globalPos) const;
    void setAccessibleCursorPosition(int offset);
    void setAccessibleSelection(int startOffset, int endOffset);

signals:
    void lineSubmitted(const QString& line);
    void escapeRequested();
    void clearRequested();
    void focusStateChanged(bool focused);

protected:
    bool event(QEvent* ev) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void inputMethodEvent(QInputMethodEvent* event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void keyPressEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    bool focusNextPrevChild(bool next) override;

private:
    struct CellPos {
        int virtualRow{0};
        int col{0};
    };

    void stageText(QString text);
    void updateFontAndMetrics();
    void syncEvictions(bool pinned);
    int liveBaseVirtualRow() const;
    int liveBaseCol() const;
    CellPos liveCellForIndex(int indexWithPrompt) const;
    int liveInputExtraRows() const;
    void updateScrollBar(bool followBottom);
    void scrollToBottom();
    bool isPinnedToBottom() const;
    void resetCursorBlink();
    void updateGhostCompletion();
    void clearSelection();
    CellPos pixelToCell(const QPoint& pos) const;
    bool isCellSelected(int virtualRow, int col) const;

    void queueAccessibilityText(const QString& addedText, int insertOffset);
    void flushAccessibilityAnnouncement();
    void notifyAccessibleCursorMoved();
    TncTerminal::AirtimeEstimate estimateConverseSend(const QString& text) const;
    bool confirmLargeConverseSend(const TncTerminal::AirtimeEstimate& est);

    QColor resolveColor(uint8_t colorIdx, bool isForeground, uint8_t flags) const;
    void drawCell(QPainter& painter, int x, int y, const AnsiTerminalBuffer::Cell& cell,
                  bool selected) const;
    bool drawCp437Graphic(QPainter& painter, int x, int y, char16_t ch, const QColor& fg) const;
    void drawLiveInputAndCursor(QPainter& painter, int firstVirtualRow, int visibleRows) const;

    AnsiTerminalBuffer m_buffer;
    TncTerminal::Mode m_mode{TncTerminal::Mode::Command};
    CompletionProvider m_completionProvider;
    AirtimeEstimator m_airtimeEstimator;
    LargeSendConfirmer m_largeSendConfirmer;

    QFont m_font;
    QFont m_boldFont;
    int m_cellW{9};
    int m_cellH{18};
    int m_ascent{14};
    int m_originX{16};
    int m_originY{10};

    QString m_input;
    int m_inputCursor{0};
    QString m_ghostSuffix;
    QStringList m_completionMatches;
    int m_completionIndex{-1};
    QString m_completionSeed;

    QStringList m_history;
    int m_historyIndex{0};
    QString m_historyDraft;

    QTimer* m_blinkTimer{nullptr};
    bool m_cursorVisible{true};

    QTimer* m_a11yTimer{nullptr};
    QElapsedTimer m_a11yFirstPending;
    QString m_a11yPendingText;
    int m_a11yInsertOffset{-1};

    bool m_selecting{false};
    bool m_hasSelection{false};
    CellPos m_selAnchor;
    CellPos m_selEnd;
};

} // namespace AetherSDR
