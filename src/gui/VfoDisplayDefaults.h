#pragma once

namespace AetherSDR {

// Global defaults for the VFO marker, filter-edge and frequency-size appearance
// (View > VFO Marker Size / VFO Filter Edge / VFO Font Size, #5570); slices
// without a per-slice override (set by the VFO flag buttons) follow these.
// Separate from VfoWidget so it is testable socket-free. Stored as one object
// under root key "VfoDisplayDefaults".
namespace VfoDisplayDefaults {

enum class FrequencySize { Small, Medium, Large };

enum class FlagStyle {
    ChromePrism,
    ClearObsidian,
    FrostedObsidian,
    AnchoredEdgeGlass,
    AdaptiveFrost,
};

// Snap to one of the supported states: 0 (off), 1, 3.
int  normalizeMarkerWidth(int widthPx);

int  markerWidth();
bool filterEdgesHidden();
// `unset` is what an operator who never picked a size gets.
FrequencySize frequencySize(FrequencySize unset = FrequencySize::Small);
double frequencyScale(FrequencySize size);
// Clear Obsidian until the operator picks a style.
FlagStyle flagStyle();

void setMarkerWidth(int widthPx);
void setFilterEdgesHidden(bool hide);
void setFrequencySize(FrequencySize size);
void setFlagStyle(FlagStyle style);

} // namespace VfoDisplayDefaults
} // namespace AetherSDR
