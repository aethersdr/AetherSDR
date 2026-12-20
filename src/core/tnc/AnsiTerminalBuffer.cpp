#include "core/tnc/AnsiTerminalBuffer.h"

#include <algorithm>

namespace AetherSDR {

namespace {
constexpr int kMinRows = 6;
constexpr int kMaxRows = 200;
constexpr int kMaxCsiParams = 16;
} // namespace

uint8_t AnsiTerminalBuffer::unicodeToCp437(char16_t ch) noexcept
{
    if (ch >= 0x20 && ch <= 0x7E) {
        return static_cast<uint8_t>(ch);
    }
    for (int b = 0x80; b <= 0xFF; ++b) {
        if (cp437ToUnicode(static_cast<uint8_t>(b)) == ch) {
            return static_cast<uint8_t>(b);
        }
    }
    for (int b = 0x01; b < 0x20; ++b) {
        if (cp437ToUnicode(static_cast<uint8_t>(b)) == ch) {
            return static_cast<uint8_t>(b);
        }
    }
    return static_cast<uint8_t>('?');
}

QByteArray AnsiTerminalBuffer::encodeString(const QString& text, Charset charset)
{
    if (charset == Charset::Utf8) {
        return text.toUtf8();
    }
    if (charset == Charset::Latin1) {
        return text.toLatin1();
    }
    QByteArray out;
    out.reserve(text.size());
    for (QChar ch : text) {
        const char16_t u = ch.unicode();
        if (u == u'\r' || u == u'\n' || u == u'\t' || u == u'\b') {
            out.append(static_cast<char>(u));
        } else {
            out.append(static_cast<char>(unicodeToCp437(u)));
        }
    }
    return out;
}

QString AnsiTerminalBuffer::decodeBytes(const QByteArray& data, Charset charset)
{
    if (charset == Charset::Utf8) {
        return QString::fromUtf8(data);
    }
    if (charset == Charset::Latin1) {
        return QString::fromLatin1(data);
    }
    QString out;
    out.reserve(data.size());
    for (char raw : data) {
        const uint8_t b = static_cast<uint8_t>(raw);
        if (b == '\r' || b == '\n' || b == '\t' || b == '\b' || b == 0x1B) {
            out.append(QLatin1Char(raw));
        } else if (b == 0x00 || b == 0x07 || b == 0x0C || b == 0x7F) {
            continue;
        } else {
            out.append(QChar(cp437ToUnicode(b)));
        }
    }
    return out;
}

AnsiTerminalBuffer::AnsiTerminalBuffer(int cols, int rows)
    : m_cols(std::max(20, cols))
    , m_rows(std::clamp(rows, kMinRows, kMaxRows))
    , m_emptyRow(static_cast<std::size_t>(m_cols), Cell{})
{
    m_screen.resize(static_cast<std::size_t>(m_rows), makeBlankRow());
}

void AnsiTerminalBuffer::setRows(int rows)
{
    const int clamped = std::clamp(rows, kMinRows, kMaxRows);
    if (clamped == m_rows) {
        return;
    }

    if (clamped > m_rows) {
        // Pull back recent scrollback lines when growing, if available, so
        // resizing the window reveals prior history naturally.
        int grow = clamped - m_rows;
        while (grow > 0 && !m_scrollback.empty()) {
            m_screen.insert(m_screen.begin(), std::move(m_scrollback.back()));
            m_scrollback.pop_back();
            ++m_cursorRow;
            --grow;
        }
        while (grow > 0) {
            m_screen.push_back(makeBlankRow());
            --grow;
        }
    } else {
        // When shrinking, preserve lines above the cursor by pushing top rows
        // into scrollback first, then trim blank rows from the bottom.
        int shrink = m_rows - clamped;
        while (shrink > 0 && m_cursorRow > 0 && !m_screen.empty()) {
            m_scrollback.push_back(std::move(m_screen.front()));
            m_screen.erase(m_screen.begin());
            evictExcessScrollback();
            --m_cursorRow;
            --shrink;
        }
        while (shrink > 0 && m_screen.size() > 1) {
            m_screen.pop_back();
            --shrink;
        }
    }

    m_rows = static_cast<int>(m_screen.size());
    clampCursor();
}

void AnsiTerminalBuffer::setSize(int cols, int rows)
{
    const int clampedCols = std::clamp(cols, kDefaultCols, 400);
    if (clampedCols != m_cols) {
        m_cols = clampedCols;
        m_emptyRow.assign(static_cast<std::size_t>(m_cols), Cell{});
        for (Row& row : m_scrollback) {
            row.resize(static_cast<std::size_t>(m_cols), Cell{});
        }
        for (Row& row : m_screen) {
            row.resize(static_cast<std::size_t>(m_cols), Cell{});
        }
        m_pendingWrap = false;
        clampCursor();
    }
    setRows(rows);
}

void AnsiTerminalBuffer::setCharset(Charset charset)
{
    if (m_charset == charset) {
        return;
    }
    m_charset = charset;
    m_utf8Codepoint = 0;
    m_utf8Expected = 0;
    m_evictedCount = 0;
}

void AnsiTerminalBuffer::feedBytes(const QByteArray& data)
{
    for (char raw : data) {
        processByte(static_cast<uint8_t>(raw));
    }
}

void AnsiTerminalBuffer::writeLocalText(const QString& text,
                                        uint8_t fg, uint8_t bg, uint8_t flags)
{
    for (int i = 0; i < text.size(); ++i) {
        const char16_t ch = text.at(i).unicode();
        if (ch == u'\r') {
            if (i + 1 < text.size() && text.at(i + 1).unicode() == u'\n') {
                ++i;
            }
            carriageReturn();
            lineFeed();
        } else if (ch == u'\n') {
            carriageReturn();
            lineFeed();
        } else if (ch == u'\b') {
            backspace();
        } else if (ch == u'\t') {
            tab();
        } else if (ch >= 0x20) {
            putChar(ch, fg, bg, flags);
        }
    }
}

void AnsiTerminalBuffer::writeAnsiLocalText(const QString& text)
{
    const uint8_t savedFg = m_fg;
    const uint8_t savedBg = m_bg;
    const uint8_t savedFlags = m_flags;
    resetAttributes();

    std::vector<int> localParams;
    localParams.reserve(kMaxCsiParams);

    for (int i = 0; i < text.size(); ++i) {
        const char16_t ch = text.at(i).unicode();
        if (ch == 0x1B && i + 1 < text.size() && text.at(i + 1).unicode() == u'[') {
            i += 2;
            localParams.clear();
            int cur = -1;
            while (i < text.size()) {
                const char16_t c = text.at(i).unicode();
                if (c >= u'0' && c <= u'9') {
                    if (cur < 0) {
                        cur = 0;
                    }
                    if (cur < 10000) {
                        cur = cur * 10 + (c - u'0');
                    }
                } else if (c == u';') {
                    if (static_cast<int>(localParams.size()) < kMaxCsiParams) {
                        localParams.push_back(cur < 0 ? 0 : cur);
                    }
                    cur = -1;
                } else if (c >= 0x40 && c <= 0x7E) {
                    if (cur >= 0 && static_cast<int>(localParams.size()) < kMaxCsiParams) {
                        localParams.push_back(cur);
                    }
                    if (c == u'm') {
                        applySgr(localParams);
                    }
                    break;
                }
                ++i;
            }
            continue;
        }
        if (ch == u'\r') {
            if (i + 1 < text.size() && text.at(i + 1).unicode() == u'\n') {
                ++i;
            }
            carriageReturn();
            lineFeed();
        } else if (ch == u'\n') {
            carriageReturn();
            lineFeed();
        } else if (ch == u'\b') {
            backspace();
        } else if (ch == u'\t') {
            tab();
        } else if (ch >= 0x20) {
            putChar(ch, m_fg, m_bg, m_flags);
        }
    }

    m_fg = savedFg;
    m_bg = savedBg;
    m_flags = savedFlags;
}

void AnsiTerminalBuffer::ensureLineStart()
{
    if (m_cursorCol > 0 || m_pendingWrap) {
        carriageReturn();
        lineFeed();
    }
}

void AnsiTerminalBuffer::clearAll()
{
    m_scrollback.clear();
    m_screen.assign(static_cast<std::size_t>(m_rows), makeBlankRow());
    m_cursorRow = 0;
    m_cursorCol = 0;
    m_savedRow = 0;
    m_savedCol = 0;
    m_pendingWrap = false;
    m_lastWasCr = false;
    resetAttributes();
    m_parseState = ParseState::Ground;
    m_csiParams.clear();
    m_csiCurrentParam = -1;
    m_csiPrivate = false;
    m_utf8Codepoint = 0;
    m_utf8Expected = 0;
    m_evictedCount = 0;
}

void AnsiTerminalBuffer::clearScreen()
{
    // Push any non-empty visible rows to scrollback so the operator can scroll
    // back if a BBS clears the screen mid-session.
    int lastNonEmpty = -1;
    for (int r = m_rows - 1; r >= 0; --r) {
        for (const Cell& c : m_screen[static_cast<std::size_t>(r)]) {
            if (c.ch != u' ' || c.bg != kDefaultColor) {
                lastNonEmpty = r;
                break;
            }
        }
        if (lastNonEmpty >= 0) {
            break;
        }
    }
    for (int r = 0; r <= lastNonEmpty; ++r) {
        m_scrollback.push_back(m_screen[static_cast<std::size_t>(r)]);
        evictExcessScrollback();
    }
    m_screen.assign(static_cast<std::size_t>(m_rows), makeBlankRow());
    m_cursorRow = 0;
    m_cursorCol = 0;
    m_pendingWrap = false;
    m_lastWasCr = false;
}

void AnsiTerminalBuffer::resetAttributes()
{
    m_fg = kDefaultColor;
    m_bg = kDefaultColor;
    m_flags = 0;
}

const AnsiTerminalBuffer::Row& AnsiTerminalBuffer::rowAt(int virtualRow) const
{
    const int sb = scrollbackSize();
    if (virtualRow < 0 || virtualRow >= sb + m_rows) {
        return m_emptyRow;
    }
    if (virtualRow < sb) {
        return m_scrollback[static_cast<std::size_t>(virtualRow)];
    }
    return m_screen[static_cast<std::size_t>(virtualRow - sb)];
}

QString AnsiTerminalBuffer::extractText(int startVirtualRow, int startCol,
                                        int endVirtualRow, int endCol) const
{
    const int total = totalLines();
    if (total <= 0) {
        return {};
    }

    int r0 = std::clamp(startVirtualRow, 0, total - 1);
    int c0 = std::clamp(startCol, 0, m_cols - 1);
    int r1 = std::clamp(endVirtualRow, 0, total - 1);
    int c1 = std::clamp(endCol, 0, m_cols - 1);
    if (r0 > r1 || (r0 == r1 && c0 > c1)) {
        std::swap(r0, r1);
        std::swap(c0, c1);
    }

    QString out;
    for (int r = r0; r <= r1; ++r) {
        const Row& row = rowAt(r);
        const int colStart = (r == r0) ? c0 : 0;
        const int colEnd = (r == r1) ? c1 : (m_cols - 1);
        QString line;
        line.reserve(colEnd - colStart + 1);
        for (int c = colStart; c <= colEnd && c < static_cast<int>(row.size()); ++c) {
            line.append(QChar(row[static_cast<std::size_t>(c)].ch));
        }
        // Trim trailing padding spaces on each line.
        while (!line.isEmpty() && line.back() == QLatin1Char(' ')) {
            line.chop(1);
        }
        out.append(line);
        if (r < r1) {
            out.append(QLatin1Char('\n'));
        }
    }
    return out;
}

void AnsiTerminalBuffer::processByte(uint8_t byte)
{
    if (m_ansiEnabled) {
        if (m_parseState == ParseState::Escape) {
            if (byte == '[') {
                m_parseState = ParseState::Csi;
                m_csiParams.clear();
                m_csiCurrentParam = -1;
                m_csiPrivate = false;
                return;
            }
            if (byte == 'c') {
                clearScreen();
                resetAttributes();
                m_parseState = ParseState::Ground;
                return;
            }
            if (byte == '7') {
                m_savedRow = m_cursorRow;
                m_savedCol = m_cursorCol;
                m_parseState = ParseState::Ground;
                return;
            }
            if (byte == '8') {
                m_cursorRow = m_savedRow;
                m_cursorCol = m_savedCol;
                m_pendingWrap = false;
                clampCursor();
                m_parseState = ParseState::Ground;
                return;
            }
            if (byte == 'D') {
                lineFeed();
                m_parseState = ParseState::Ground;
                return;
            }
            if (byte == 'E') {
                carriageReturn();
                lineFeed();
                m_parseState = ParseState::Ground;
                return;
            }
            // Any other 2-byte escape is ignored cleanly.
            m_parseState = ParseState::Ground;
            return;
        }

        if (m_parseState == ParseState::Csi) {
            if (byte >= '0' && byte <= '9') {
                if (m_csiCurrentParam < 0) {
                    m_csiCurrentParam = 0;
                }
                if (m_csiCurrentParam < 10000) {
                    m_csiCurrentParam = m_csiCurrentParam * 10 + (byte - '0');
                }
                return;
            }
            if (byte == ';') {
                if (static_cast<int>(m_csiParams.size()) < kMaxCsiParams) {
                    m_csiParams.push_back(m_csiCurrentParam < 0 ? 0 : m_csiCurrentParam);
                }
                m_csiCurrentParam = -1;
                return;
            }
            if (byte == '?' || byte == '>' || byte == '=') {
                m_csiPrivate = true;
                return;
            }
            if (byte >= 0x20 && byte <= 0x2F) {
                // Intermediate byte — consume silently.
                return;
            }
            if (byte >= 0x40 && byte <= 0x7E) {
                if (m_csiCurrentParam >= 0
                    && static_cast<int>(m_csiParams.size()) < kMaxCsiParams) {
                    m_csiParams.push_back(m_csiCurrentParam);
                }
                handleCsi(static_cast<char>(byte));
                m_parseState = ParseState::Ground;
                return;
            }
            // Unexpected control byte aborts the CSI sequence.
            m_parseState = ParseState::Ground;
            if (byte == 0x1B) {
                m_parseState = ParseState::Escape;
                return;
            }
        }

        if (byte == 0x1B) {
            m_lastWasCr = false;
            m_parseState = ParseState::Escape;
            return;
        }
    }

    // Standard C0 controls shared across CP437 and UTF-8.
    // AX.25 packet BBSes terminate lines with bare CR, CRLF, or LF. Treating
    // CR as CR+LF and collapsing the immediately following LF handles all three
    // without overprinting bare-CR BBS lines or double-spacing CRLF ANSI art.
    if (byte != 0x0A) {
        m_lastWasCr = false;
    }
    switch (byte) {
    case 0x07: // BEL
    case 0x00: // NUL
        return;
    case 0x08: // BS
        backspace();
        return;
    case 0x09: // HT
        tab();
        return;
    case 0x0A: // LF
        if (m_lastWasCr) {
            m_lastWasCr = false;
            return;
        }
        carriageReturn();
        lineFeed();
        return;
    case 0x0C: // FF (classic BBS clear-screen)
        clearScreen();
        return;
    case 0x0D: // CR
        carriageReturn();
        lineFeed();
        m_lastWasCr = true;
        return;
    case 0x7F: // DEL
        backspace();
        return;
    default:
        break;
    }

    if (m_charset == Charset::Cp437) {
        if (byte < 0x20 && !m_ansiEnabled) {
            return;
        }
        processControlOrChar(cp437ToUnicode(byte));
        return;
    }

    if (m_charset == Charset::Latin1) {
        if (byte >= 0x20) {
            processControlOrChar(static_cast<char16_t>(byte));
        }
        return;
    }

    // Charset::Utf8 incremental decoder
    if (byte < 0x80) {
        m_utf8Expected = 0;
        if (byte >= 0x20) {
            processControlOrChar(static_cast<char16_t>(byte));
        }
        return;
    }
    if ((byte & 0xC0) == 0x80) {
        if (m_utf8Expected > 0) {
            m_utf8Codepoint = (m_utf8Codepoint << 6) | (byte & 0x3Fu);
            --m_utf8Expected;
            if (m_utf8Expected == 0) {
                if (m_utf8Codepoint <= 0xFFFF) {
                    processControlOrChar(static_cast<char16_t>(m_utf8Codepoint));
                } else {
                    processControlOrChar(u'\uFFFD');
                }
            }
        }
        return;
    }
    if ((byte & 0xE0) == 0xC0) {
        m_utf8Codepoint = byte & 0x1Fu;
        m_utf8Expected = 1;
    } else if ((byte & 0xF0) == 0xE0) {
        m_utf8Codepoint = byte & 0x0Fu;
        m_utf8Expected = 2;
    } else if ((byte & 0xF8) == 0xF0) {
        m_utf8Codepoint = byte & 0x07u;
        m_utf8Expected = 3;
    } else {
        m_utf8Expected = 0;
        processControlOrChar(u'\uFFFD');
    }
}

void AnsiTerminalBuffer::processControlOrChar(char16_t ch)
{
    putChar(ch, m_fg, m_bg, m_flags);
}

void AnsiTerminalBuffer::putChar(char16_t ch, uint8_t fg, uint8_t bg, uint8_t flags)
{
    if (m_pendingWrap) {
        m_cursorCol = 0;
        lineFeed();
        m_pendingWrap = false;
    }

    Cell& cell = m_screen[static_cast<std::size_t>(m_cursorRow)]
                         [static_cast<std::size_t>(m_cursorCol)];
    cell.ch = ch;
    cell.fg = fg;
    cell.bg = bg;
    cell.flags = flags;

    if (m_cursorCol + 1 >= m_cols) {
        // Stay on the last column until the next printable character arrives so
        // an 80-column ANSI line doesn't force an unwanted blank row below it.
        m_pendingWrap = true;
    } else {
        ++m_cursorCol;
    }
}

void AnsiTerminalBuffer::lineFeed()
{
    m_pendingWrap = false;
    if (m_cursorRow + 1 >= m_rows) {
        scrollUp();
    } else {
        ++m_cursorRow;
    }
}

void AnsiTerminalBuffer::carriageReturn()
{
    m_pendingWrap = false;
    m_cursorCol = 0;
}

void AnsiTerminalBuffer::backspace()
{
    m_pendingWrap = false;
    if (m_cursorCol > 0) {
        --m_cursorCol;
    }
}

void AnsiTerminalBuffer::tab()
{
    m_pendingWrap = false;
    const int nextStop = ((m_cursorCol / 8) + 1) * 8;
    if (nextStop >= m_cols) {
        m_cursorCol = m_cols - 1;
    } else {
        m_cursorCol = nextStop;
    }
}

void AnsiTerminalBuffer::scrollUp()
{
    if (m_screen.empty()) {
        return;
    }
    m_scrollback.push_back(std::move(m_screen.front()));
    evictExcessScrollback();
    m_screen.erase(m_screen.begin());
    m_screen.push_back(makeBlankRow());
}

void AnsiTerminalBuffer::evictExcessScrollback()
{
    while (static_cast<int>(m_scrollback.size()) > kMaxScrollback) {
        m_scrollback.pop_front();
        ++m_evictedCount;
    }
}

void AnsiTerminalBuffer::handleCsi(char finalByte)
{
    if (m_csiPrivate) {
        // Private mode toggles (e.g. ESC[?25h / ESC[?25l) are consumed cleanly.
        return;
    }

    auto param = [this](std::size_t idx, int fallback) -> int {
        if (idx >= m_csiParams.size() || m_csiParams[idx] <= 0) {
            return fallback;
        }
        return m_csiParams[idx];
    };
    auto paramAllowZero = [this](std::size_t idx, int fallback) -> int {
        if (idx >= m_csiParams.size()) {
            return fallback;
        }
        return m_csiParams[idx];
    };

    switch (finalByte) {
    case 'm':
        applySgr(m_csiParams);
        break;
    case 'A': // CUU — Cursor Up
        m_pendingWrap = false;
        m_cursorRow = std::max(0, m_cursorRow - param(0, 1));
        break;
    case 'B': // CUD — Cursor Down
        m_pendingWrap = false;
        m_cursorRow = std::min(m_rows - 1, m_cursorRow + param(0, 1));
        break;
    case 'C': // CUF — Cursor Forward
        m_pendingWrap = false;
        m_cursorCol = std::min(m_cols - 1, m_cursorCol + param(0, 1));
        break;
    case 'D': // CUB — Cursor Back
        m_pendingWrap = false;
        m_cursorCol = std::max(0, m_cursorCol - param(0, 1));
        break;
    case 'E': // CNL — Cursor Next Line
        m_pendingWrap = false;
        m_cursorRow = std::min(m_rows - 1, m_cursorRow + param(0, 1));
        m_cursorCol = 0;
        break;
    case 'F': // CPL — Cursor Previous Line
        m_pendingWrap = false;
        m_cursorRow = std::max(0, m_cursorRow - param(0, 1));
        m_cursorCol = 0;
        break;
    case 'G': // CHA — Cursor Horizontal Absolute (1-based)
        m_pendingWrap = false;
        m_cursorCol = std::clamp(param(0, 1) - 1, 0, m_cols - 1);
        break;
    case 'H':
    case 'f': // CUP / HVP — Cursor Position (1-based row;col)
        m_pendingWrap = false;
        m_cursorRow = std::clamp(param(0, 1) - 1, 0, m_rows - 1);
        m_cursorCol = std::clamp(param(1, 1) - 1, 0, m_cols - 1);
        break;
    case 'J': { // ED — Erase in Display
        const int mode = paramAllowZero(0, 0);
        const Cell blank = blankCell();
        if (mode == 2) {
            clearScreen();
        } else if (mode == 3) {
            m_scrollback.clear();
        } else if (mode == 0) {
            for (int c = m_cursorCol; c < m_cols; ++c) {
                m_screen[static_cast<std::size_t>(m_cursorRow)][static_cast<std::size_t>(c)] = blank;
            }
            for (int r = m_cursorRow + 1; r < m_rows; ++r) {
                std::fill(m_screen[static_cast<std::size_t>(r)].begin(),
                          m_screen[static_cast<std::size_t>(r)].end(), blank);
            }
        } else if (mode == 1) {
            for (int r = 0; r < m_cursorRow; ++r) {
                std::fill(m_screen[static_cast<std::size_t>(r)].begin(),
                          m_screen[static_cast<std::size_t>(r)].end(), blank);
            }
            for (int c = 0; c <= m_cursorCol; ++c) {
                m_screen[static_cast<std::size_t>(m_cursorRow)][static_cast<std::size_t>(c)] = blank;
            }
        }
        break;
    }
    case 'K': { // EL — Erase in Line
        const int mode = paramAllowZero(0, 0);
        const Cell blank = blankCell();
        Row& row = m_screen[static_cast<std::size_t>(m_cursorRow)];
        if (mode == 0) {
            for (int c = m_cursorCol; c < m_cols; ++c) {
                row[static_cast<std::size_t>(c)] = blank;
            }
        } else if (mode == 1) {
            for (int c = 0; c <= m_cursorCol; ++c) {
                row[static_cast<std::size_t>(c)] = blank;
            }
        } else if (mode == 2) {
            std::fill(row.begin(), row.end(), blank);
        }
        break;
    }
    case 's': // SCP — Save Cursor Position (ANSI.SYS / BBS)
        m_savedRow = m_cursorRow;
        m_savedCol = m_cursorCol;
        break;
    case 'u': // RCP — Restore Cursor Position (ANSI.SYS / BBS)
        m_pendingWrap = false;
        m_cursorRow = m_savedRow;
        m_cursorCol = m_savedCol;
        clampCursor();
        break;
    default:
        break;
    }
}

void AnsiTerminalBuffer::applySgr(const std::vector<int>& params)
{
    if (params.empty()) {
        resetAttributes();
        return;
    }

    for (std::size_t i = 0; i < params.size(); ++i) {
        const int p = params[i];
        if (p == 0) {
            resetAttributes();
        } else if (p == 1) {
            m_flags |= kFlagBold;
        } else if (p == 2) {
            m_flags |= kFlagDim;
        } else if (p == 4) {
            m_flags |= kFlagUnderline;
        } else if (p == 7) {
            m_flags |= kFlagReverse;
        } else if (p == 22) {
            m_flags &= static_cast<uint8_t>(~(kFlagBold | kFlagDim));
        } else if (p == 24) {
            m_flags &= static_cast<uint8_t>(~kFlagUnderline);
        } else if (p == 27) {
            m_flags &= static_cast<uint8_t>(~kFlagReverse);
        } else if (p >= 30 && p <= 37) {
            m_fg = static_cast<uint8_t>(p - 30);
        } else if (p == 39) {
            m_fg = kDefaultColor;
        } else if (p >= 40 && p <= 47) {
            m_bg = static_cast<uint8_t>(p - 40);
        } else if (p == 49) {
            m_bg = kDefaultColor;
        } else if (p >= 90 && p <= 97) {
            m_fg = static_cast<uint8_t>(8 + (p - 90));
        } else if (p >= 100 && p <= 107) {
            m_bg = static_cast<uint8_t>(8 + (p - 100));
        } else if ((p == 38 || p == 48) && i + 2 < params.size() && params[i + 1] == 5) {
            const int idx = params[i + 2];
            if (idx >= 0 && idx <= 15) {
                if (p == 38) {
                    m_fg = static_cast<uint8_t>(idx);
                } else {
                    m_bg = static_cast<uint8_t>(idx);
                }
            }
            i += 2;
        } else if ((p == 38 || p == 48) && i + 4 < params.size() && params[i + 1] == 2) {
            i += 4;
        }
    }
}

void AnsiTerminalBuffer::clampCursor()
{
    m_cursorRow = std::clamp(m_cursorRow, 0, std::max(0, m_rows - 1));
    m_cursorCol = std::clamp(m_cursorCol, 0, std::max(0, m_cols - 1));
}

AnsiTerminalBuffer::Cell AnsiTerminalBuffer::blankCell() const
{
    Cell c;
    c.ch = u' ';
    c.fg = kDefaultColor;
    c.bg = m_bg;
    c.flags = 0;
    return c;
}

AnsiTerminalBuffer::Row AnsiTerminalBuffer::makeBlankRow() const
{
    return Row(static_cast<std::size_t>(m_cols), Cell{});
}

} // namespace AetherSDR
