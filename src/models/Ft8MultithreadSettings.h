// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: the multithreaded FT8 decoder's settings,
// in their own header so Ft8ToolConfig.h can hold them without pulling in jt9's
// shared-memory layout (Ft8StageSchedule.h, Ft8Jt9DecData.h).

namespace AetherSDR {

// The Decoder page's "Multithreaded FT8 decoder" group, WSJT-X's defaults
// (mainwindow.cpp:1907-1955).
struct Ft8MultithreadSettings {
    bool enabled = false;          // "Use multithreaded FT8 decoder"
    int threads = 0;               // 0 = Auto, else 1..12
    int cycles = 3;                // decoding cycles 1..3
    int sensitivity = 3;           // 1 Minimum, 2 Use low thresholds, 3 Use subpass
    int decoderStart = 3;          // 0 2-Stage, 1 3-Stage, 2 Early, 3 Normal, 4 Late
    int rxFreqSensitivity = 3;     // 1 Low, 2 Medium, 3 High
    bool wideDxSearch = true;      // "Wideband DX Call search"
    bool hideDupes = true;         // "Hide FT8 dupe messages"
    bool operator==(const Ft8MultithreadSettings&) const = default;
};

} // namespace AetherSDR
