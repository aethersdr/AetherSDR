#pragma once

#include "core/tnc/AnsiTerminalBuffer.h"
#include "core/tnc/TncTerminal.h"

#include <QAbstractScrollArea>
#include <QByteArray>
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
// Renders committed output from AnsiTerminalBuffer plus a live inline prompt
// with block cursor and muted Tab ghost completion.
class TncTerminalWidget : public QAbstractScrollArea {
    Q_OBJECT

public:
    using CompletionProvider = std::function<QStringList(const QString&)>;

    explicit TncTerminalWidget(QWidget* parent = nullptr);

    void setMode(TncTerminal::Mode mode);
    TncTerminal::Mode mode() const { return m_mode; }

    void setAnsiEnabled(bool enabled);
    void setCharset(AnsiTerminalBuffer::Charset charset);

    void setCompletionProvider(CompletionProvider provider) { m_completionProvider = std::move(provider); }

    // Append raw peer bytes (decoded through CP437/UTF-8 + ANSI-BBS parser).
    void appendPeerBytes(const QByteArray& rawBytes);

    // Append semantically styled local TNC text (banner, system notice, table,
    // echo, or on-air monitor frame).
    void appendLocalText(const QString& text, TncTerminal::OutputKind kind);

    // Clear the buffer and scrollback.
    void clearTerminal();

    bool hasSelection() const { return m_hasSelection; }
    QString selectedText() const;
    void copySelection();
    void pasteClipboard();

signals:
    void lineSubmitted(const QString& line);
    void escapeRequested();
    void clearRequested();
    void focusStateChanged(bool focused);

protected:
    bool event(QEvent* ev) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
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

    void updateFontAndMetrics();
    void updateScrollBar(bool followBottom);
    void scrollToBottom();
    bool isPinnedToBottom() const;
    void resetCursorBlink();
    void updateGhostCompletion();
    void clearSelection();
    CellPos pixelToCell(const QPoint& pos) const;
    bool isCellSelected(int virtualRow, int col) const;

    QColor resolveColor(uint8_t colorIdx, bool isForeground, uint8_t flags) const;
    void drawCell(QPainter& painter, int x, int y, const AnsiTerminalBuffer::Cell& cell,
                  bool selected) const;
    bool drawCp437Graphic(QPainter& painter, int x, int y, char16_t ch, const QColor& fg) const;
    void drawLiveInputAndCursor(QPainter& painter, int firstVirtualRow, int visibleRows) const;

    AnsiTerminalBuffer m_buffer;
    TncTerminal::Mode m_mode{TncTerminal::Mode::Command};
    CompletionProvider m_completionProvider;

    QFont m_font;
    QFont m_boldFont;
    int m_cellW{9};
    int m_cellH{18};
    int m_ascent{14};
    int m_originX{16};
    int m_originY{10};

    // Active editable line at the live prompt.
    QString m_input;
    int m_inputCursor{0};
    QString m_ghostSuffix;
    QStringList m_completionMatches;
    int m_completionIndex{-1};
    QString m_completionSeed;

    // Command history (Up / Down).
    QStringList m_history;
    int m_historyIndex{0};
    QString m_historyDraft;

    // Cursor blink timer (respects OS reduced-motion preference).
    QTimer* m_blinkTimer{nullptr};
    bool m_cursorVisible{true};

    // Mouse selection state (in virtual row / column coordinates).
    bool m_selecting{false};
    bool m_hasSelection{false};
    CellPos m_selAnchor;
    CellPos m_selEnd;
};

} // namespace AetherSDR
