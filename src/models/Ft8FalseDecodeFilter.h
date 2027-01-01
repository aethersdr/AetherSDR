// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: WSJT-X v3.0.2's false decode rules (mainwindow.cpp ~6183-6216 "FDR steps"
// 1 and 2, and the ALLCALL7.TXT check at :6276), judging one line of jt9's output as printed, e.g.
//   "235615 -17  0.3 1844 ~  CQ N0ASN DM79"
// A dropped line (shouldDrop) goes nowhere: not ALL.TXT, the display, UDP or PSK Reporter; the tsv log keeps it.
// The ALLCALL7 check only hides a line from Band activity, as WSJT-X's `filtered` does (callsignCheckFails).
// Step 1 also drops a line repeating one already passed in the period when the multithreaded decoder starts at
// 2-Stage or 3-Stage, or above 45 MHz (WSJT-X's earlyDecodes): noteShown() records the passed lines.

#include "Ft8Mode.h"

#include <QString>

namespace AetherSDR {

class Ft8FalseDecodeFilter {
public:
    // The callsign database WSJT-X ships as ALLCALL7.TXT, as one text (WSJT-X
    // searches it as a substring). Empty means not available: the SNR < -20
    // callsign check is then skipped, the other rules still apply.
    void setAllCall(const QString& text) { m_allCall = text; }
    bool hasAllCall() const { return !m_allCall.isEmpty(); }

    // In the data folder of the WSJT-X that the jt9 in use came with.
    static QString allCallPathFor(const QString& jt9Path);
    // Reads that file, once per path (a missing file is logged once, not per
    // decode). Returns hasAllCall().
    bool loadAllCallFor(const QString& jt9Path);

    // What the rules depend on besides the line.
    struct Context {
        bool reduceFalseDecodes = false;   // the Decode menu's "Reduce false decodes"
        Ft8Mode mode = Ft8Mode::Ft8;
        bool specOpNone = true;            // no Special Operating Activity (m_specOp == SpecOp::NONE)
        bool multithread = false;          // the multithreaded FT8 decoder is in use (m_multithreadFT8)
        bool multithreadEarly = false;     // ... and starts at 2-Stage or 3-Stage (m_ft8DecoderStart < 2)
        double dialMhz = 0;                // the period's dial (m_freqNominal)
        qint64 slotStartMs = 0;            // the period the line belongs to
    };

    // True when the decode goes nowhere (mainwindow.cpp:6189-6216). Step 1, whatever "Reduce false decodes" says:
    // with no activity, or with the multithreaded decoder at 2-Stage/3-Stage, an FT8 line repeating one already
    // passed in the period (only at 2-Stage/3-Stage or above 45 MHz), and with no activity the structurally suspect
    // shapes below -12 dB. Step 2: "Reduce false decodes", FT8, no activity.
    // Ft8ReceiveModel has already dropped the same text at the same offset in a slot; this rule looks at the text only.
    bool shouldDrop(const QString& line, const Context& context) const;
    // The same with no activity and the single-threaded decoder (the rules before the context existed).
    bool shouldDrop(const QString& line, bool reduceFalseDecodes, Ft8Mode mode = Ft8Mode::Ft8) const;
    // A line that passed shouldDrop: kept for the repeat check while the check applies (mainwindow.cpp:6945),
    // forgotten when a new period begins (WSJT-X empties it 10 s into each period, :8289).
    void noteShown(const QString& line, const Context& context);
    // The ALLCALL7.TXT check (mainwindow.cpp:6276-6316): FT8, single-threaded decoder, "Reduce false decodes", below
    // -20 dB. True means the line is hidden from Band activity, as WSJT-X's `filtered` (not dropped).
    bool callsignCheckFails(const QString& line, const Context& context) const;

    // jt9 prints an FT8/FT4 line as i6.6,i4,f5.1,i5,' ~ ',1x,a37,1x,a2 (lib/decoder.f90:1755): 63 columns. WSJT-X keys
    // a repeat on line_read.mid(23,19) of that untrimmed line; our lines are trimmed, so they are padded back first.
    static QString repeatKey(const QString& line);

private:
    bool repeatApplies(const Context& context) const;
    QString m_allCall;
    QString m_early;              // WSJT-X's earlyDecodes: this period's passed lines, padded, concatenated
    qint64 m_earlySlotMs = -1;
    QString m_loadedFor;   // the jt9 path whose directory was last tried
    bool m_tried = false;
};

} // namespace AetherSDR
