#pragma once

#include <QString>
#include <QVector>
#include <optional>

namespace AetherSDR { struct ReceiveFilterControl; struct SquelchLevelScale; }

namespace AetherSDR::ModeFilters {

// Per-mode filter ladders and the width → passband-edges rule, shared by the
// VFO filter grid and AetherRX's width row. The rule differs per mode (SSB pins
// the low cut, CW centres on the carrier, DIGU/DIGL on a stored offset, RTTY
// follows the receiver's mark or carrier reference).

// What the slice contributes to the edge calculation. Everything else the rule
// needs is the mode and the width.
struct SliceContext {
    int diguOffset = 1500;
    int diglOffset = 1500;
    int rttyShift = 170;
    std::optional<int> rttyCarrierLowCutHz = std::nullopt;
};

struct Edges {
    int lo = 0;   // Hz relative to the slice's tuned frequency
    int hi = 0;
};

// The ladder for a mode, narrow to wide. Empty for analog FM without a
// declared adjustable-filter capability;
// unknown modes get the SSB ladder, as they always have.
const QVector<int>& widthsForMode(const QString& mode);

// FM defaults above describe fixed radio filters. A receiver which declares
// adjustable FM edges can use the DFM ladder, or the broadcast-width ladder
// for WFM/WBFM, intersected with its declared bounds.
// The conservative headless record does not gate unrelated desktop modes.
QVector<int> widthsForMode(const QString& mode, const ReceiveFilterControl* control);
QVector<int> raiseRttyFloor(const QString& mode, QVector<int> widths,
                            const ReceiveFilterControl* control, int rttyShift);
// Analog FM spellings. DFM retains its existing separate preset behavior.
bool isFmMode(const QString& mode);

// The passband a labelled width means in this mode.
Edges edgesForWidth(const QString& mode, int widthHz, const SliceContext& ctx);
// Convert a positive RX EQ audio range to signed slice offsets.
Edges edgesForAudioCutoffs(const QString& mode, int low, int high, bool rttyMarkRelative);
bool acceptsFmEdges(const QString& mode, const ReceiveFilterControl* control, Edges edges);

// Whether an FM-family passband is operator-adjustable: a declared row for the
// mode (range checked per edit); not if other FM rows are declared or the radio
// owns the filter; otherwise as before.
bool fmFilterAdjustable(const QString& mode, const ReceiveFilterControl* control,
                        bool radioPublishesWidths);
bool acceptsFilterEdges(const QString& mode, const ReceiveFilterControl* control,
                        bool radioPublishesWidths, Edges edges);
// The receive-mode squelch rule shared by controls and panadapter Auto/lines.
// A published scale can exclude controls separately from its display mapping.
bool squelchAvailableInMode(const QString& mode, const SquelchLevelScale* scale,
                            bool modeIndependentSquelch, bool externalReplacement);

// A passband's labelled width, for matching a ladder entry against what the
// slice is actually running. The inverse of edgesForWidth for every mode whose
// rule is a straight span, and close enough for the rest that the highlight
// lands on the right button.
int widthForEdges(const QString& mode, int lo, int hi);

} // namespace AetherSDR::ModeFilters
