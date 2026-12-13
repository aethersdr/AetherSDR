#pragma once

#include <QByteArray>
#include <QString>

#include <array>
#include <cstdint>
#include <deque>
#include <vector>

namespace AetherSDR {

// Fixed-width (80-column) ANSI-BBS + IBM Code Page 437 terminal screen buffer.
// Lives in libaethercore so byte decoding, ECMA-48/VT100 state transitions,
// scrollback, and selection extraction are unit-testable without QtWidgets.
class AnsiTerminalBuffer {
public:
    static constexpr int kDefaultCols = 80;
    static constexpr int kDefaultRows = 24;
    static constexpr int kMaxScrollback = 5000;

    static constexpr uint8_t kDefaultColor = 255;

    static constexpr uint8_t kFlagBold      = 1u << 0;
    static constexpr uint8_t kFlagDim       = 1u << 1;
    static constexpr uint8_t kFlagUnderline = 1u << 2;
    static constexpr uint8_t kFlagReverse   = 1u << 3;

    enum class Charset : uint8_t {
        Cp437,
        Utf8,
        Latin1,
    };

    struct Cell {
        char16_t ch{u' '};
        uint8_t fg{kDefaultColor};
        uint8_t bg{kDefaultColor};
        uint8_t flags{0};
    };

    using Row = std::vector<Cell>;

    static constexpr char16_t cp437ToUnicode(uint8_t byte) noexcept;
    static uint8_t unicodeToCp437(char16_t ch) noexcept;
    static QByteArray encodeString(const QString& text, Charset charset);
    static QString decodeBytes(const QByteArray& data, Charset charset);

    explicit AnsiTerminalBuffer(int cols = kDefaultCols, int rows = kDefaultRows);

    int cols() const { return m_cols; }
    int rows() const { return m_rows; }
    void setRows(int rows);
    void setSize(int cols, int rows);

    void setAnsiEnabled(bool enabled) { m_ansiEnabled = enabled; }
    bool isAnsiEnabled() const { return m_ansiEnabled; }

    void setCharset(Charset charset);
    Charset charset() const { return m_charset; }

    // Feed raw bytes received from an AX.25 peer (may split ANSI escape
    // sequences or UTF-8 codepoints arbitrarily across frames).
    void feedBytes(const QByteArray& data);

    // Append local Unicode text (TNC responses, prompts, monitor frames)
    // directly with explicit semantic attributes, without touching the peer's
    // saved ANSI SGR state.
    void writeLocalText(const QString& text,
                        uint8_t fg = kDefaultColor,
                        uint8_t bg = kDefaultColor,
                        uint8_t flags = 0);

    // Append local Unicode text containing inline SGR (\x1B[...m) color codes
    // (used for formatted CP437 diagnostic tables), restoring the peer's SGR
    // state afterwards.
    void writeAnsiLocalText(const QString& text);

    // Ensure the cursor starts on column 0 of a fresh line (used before
    // local *** session notices so they never overprint a peer BBS prompt).
    void ensureLineStart();

    // Clear the active viewport and scrollback, resetting cursor and SGR state.
    void clearAll();
    // Clear only the visible screen (ESC[2J), keeping scrollback intact.
    void clearScreen();
    void resetAttributes();

    int scrollbackSize() const { return static_cast<int>(m_scrollback.size()); }
    int totalLines() const { return scrollbackSize() + m_rows; }
    int takeEvictedCount()
    {
        const int count = m_evictedCount;
        m_evictedCount = 0;
        return count;
    }

    // Virtual row index in [0, totalLines()):
    //   [0, scrollbackSize())            -> scrollback history
    //   [scrollbackSize(), totalLines()) -> active screen row (virtualRow - scrollbackSize())
    const Row& rowAt(int virtualRow) const;

    int cursorRow() const { return m_cursorRow; }
    int cursorCol() const { return m_cursorCol; }
    int cursorVirtualRow() const { return scrollbackSize() + m_cursorRow; }

    // Extract plain text for a normalized selection range (inclusive endpoints).
    QString extractText(int startVirtualRow, int startCol,
                        int endVirtualRow, int endCol) const;

private:
    enum class ParseState : uint8_t {
        Ground,
        Escape,
        Csi,
    };

    void processByte(uint8_t byte);
    void processControlOrChar(char16_t ch);
    void putChar(char16_t ch, uint8_t fg, uint8_t bg, uint8_t flags);
    void lineFeed();
    void carriageReturn();
    void backspace();
    void tab();
    void scrollUp();
    void handleCsi(char finalByte);
    void applySgr(const std::vector<int>& params);
    void evictExcessScrollback();
    void clampCursor();
    Cell blankCell() const;
    Row makeBlankRow() const;

    int m_cols{kDefaultCols};
    int m_rows{kDefaultRows};
    std::deque<Row> m_scrollback;
    std::vector<Row> m_screen;

    int m_cursorRow{0};
    int m_cursorCol{0};
    int m_savedRow{0};
    int m_savedCol{0};
    bool m_pendingWrap{false};
    bool m_lastWasCr{false};

    uint8_t m_fg{kDefaultColor};
    uint8_t m_bg{kDefaultColor};
    uint8_t m_flags{0};

    bool m_ansiEnabled{true};
    Charset m_charset{Charset::Cp437};

    ParseState m_parseState{ParseState::Ground};
    std::vector<int> m_csiParams;
    int m_csiCurrentParam{-1};
    bool m_csiPrivate{false};

    // Pending UTF-8 decoder state when Charset::Utf8 is active.
    uint32_t m_utf8Codepoint{0};
    int m_utf8Expected{0};
    int m_evictedCount{0};

    Row m_emptyRow;
};

constexpr char16_t AnsiTerminalBuffer::cp437ToUnicode(uint8_t byte) noexcept
{
    constexpr std::array<char16_t, 256> kTable = {
        // 0x00 - 0x1F: IBM PC control-range display glyphs
        u' ',     u'\u263A', u'\u263B', u'\u2665', u'\u2666', u'\u2663', u'\u2660', u'\u2022',
        u'\u25D8', u'\u25CB', u'\u25D9', u'\u2642', u'\u2640', u'\u266A', u'\u266B', u'\u263C',
        u'\u25BA', u'\u25C4', u'\u2195', u'\u203C', u'\u00B6', u'\u00A7', u'\u25AC', u'\u21A8',
        u'\u2191', u'\u2193', u'\u2192', u'\u2190', u'\u221F', u'\u2194', u'\u25B2', u'\u25BC',
        // 0x20 - 0x7E: Standard ASCII
        u' ', u'!', u'"', u'#', u'$', u'%', u'&', u'\'', u'(', u')', u'*', u'+', u',', u'-', u'.', u'/',
        u'0', u'1', u'2', u'3', u'4', u'5', u'6', u'7',  u'8', u'9', u':', u';', u'<', u'=', u'>', u'?',
        u'@', u'A', u'B', u'C', u'D', u'E', u'F', u'G',  u'H', u'I', u'J', u'K', u'L', u'M', u'N', u'O',
        u'P', u'Q', u'R', u'S', u'T', u'U', u'V', u'W',  u'X', u'Y', u'Z', u'[', u'\\', u']', u'^', u'_',
        u'`', u'a', u'b', u'c', u'd', u'e', u'f', u'g',  u'h', u'i', u'j', u'k', u'l', u'm', u'n', u'o',
        u'p', u'q', u'r', u's', u't', u'u', u'v', u'w',  u'x', u'y', u'z', u'{', u'|', u'}', u'~', u'\u2302',
        // 0x80 - 0xAF: International letters & punctuation
        u'\u00C7', u'\u00FC', u'\u00E9', u'\u00E2', u'\u00E4', u'\u00E0', u'\u00E5', u'\u00E7',
        u'\u00EA', u'\u00EB', u'\u00E8', u'\u00EF', u'\u00EE', u'\u00EC', u'\u00C4', u'\u00C5',
        u'\u00C9', u'\u00E6', u'\u00C6', u'\u00F4', u'\u00F6', u'\u00F2', u'\u00FB', u'\u00F9',
        u'\u00FF', u'\u00D6', u'\u00DC', u'\u00A2', u'\u00A3', u'\u00A5', u'\u20A7', u'\u0192',
        u'\u00E1', u'\u00ED', u'\u00F3', u'\u00FA', u'\u00F1', u'\u00D1', u'\u00AA', u'\u00BA',
        u'\u00BF', u'\u2310', u'\u00AC', u'\u00BD', u'\u00BC', u'\u00A1', u'\u00AB', u'\u00BB',
        // 0xB0 - 0xDF: Shading blocks and single/double box-drawing characters
        u'\u2591', u'\u2592', u'\u2593', u'\u2502', u'\u2524', u'\u2561', u'\u2562', u'\u2556',
        u'\u2555', u'\u2563', u'\u2551', u'\u2557', u'\u255D', u'\u255C', u'\u255B', u'\u2510',
        u'\u2514', u'\u2534', u'\u252C', u'\u251C', u'\u2500', u'\u253C', u'\u255E', u'\u255F',
        u'\u255A', u'\u2554', u'\u2569', u'\u2566', u'\u2560', u'\u2550', u'\u256C', u'\u2567',
        u'\u2568', u'\u2564', u'\u2565', u'\u2559', u'\u2558', u'\u2552', u'\u2553', u'\u256B',
        u'\u256A', u'\u2518', u'\u250C', u'\u2588', u'\u2584', u'\u258C', u'\u2590', u'\u2580',
        // 0xE0 - 0xFF: Greek, math symbols, bullets
        u'\u03B1', u'\u00DF', u'\u0393', u'\u03C0', u'\u03A3', u'\u03C3', u'\u00B5', u'\u03C4',
        u'\u03A6', u'\u0398', u'\u03A9', u'\u03B4', u'\u221E', u'\u03C6', u'\u03B5', u'\u2229',
        u'\u2261', u'\u00B1', u'\u2265', u'\u2264', u'\u2320', u'\u2321', u'\u00F7', u'\u2248',
        u'\u00B0', u'\u2219', u'\u00B7', u'\u221A', u'\u207F', u'\u00B2', u'\u25A0', u'\u00A0',
    };
    return kTable[byte];
}

} // namespace AetherSDR
